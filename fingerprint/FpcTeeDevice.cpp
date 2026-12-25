/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "FpcTeeDevice"

#include "FpcTeeDevice.h"

#include <errno.h>
#include <fcntl.h>
#include <log/log.h>
#include <poll.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>

namespace aidl::android::hardware::biometrics::fingerprint {

namespace {

constexpr const char* kFpcTeePath = "/dev/fpc_tee";

struct fpc_tee_cmd {
    uint64_t buf;
    uint32_t len;
    int32_t status;
};

struct fpc_tee_km_cmd {
    uint64_t req;
    uint32_t req_len;
    uint32_t rsp_len;
    uint64_t rsp;
};

constexpr uint8_t FPC_TEE_IOC_MAGIC = 0xBB;
#define FPC_TEE_IOC_POWER _IOW(FPC_TEE_IOC_MAGIC, 0, uint32_t)
#define FPC_TEE_IOC_RESET _IO(FPC_TEE_IOC_MAGIC, 1)
#define FPC_TEE_IOC_CMD _IOWR(FPC_TEE_IOC_MAGIC, 2, struct fpc_tee_cmd)
#define FPC_TEE_IOC_IRQ_CLEAR _IO(FPC_TEE_IOC_MAGIC, 3)
#define FPC_TEE_IOC_KM_CMD _IOWR(FPC_TEE_IOC_MAGIC, 4, struct fpc_tee_km_cmd)

constexpr uint32_t KM_CMD_GET_AUTH_TOKEN_KEY = 0x205u;
constexpr uint32_t GK_CMD_ENROLL = 0x00021001u;
constexpr uint32_t GK_CMD_VERIFY = 0x00021002u;
constexpr uint32_t GK_CMD_DELETE_USER = 0x00021003u;
constexpr size_t GK_CREDENTIAL_BYTES = 32;
constexpr size_t GK_AUTH_TOKEN_BYTES = 69;

class CborWriter {
  public:
    CborWriter(uint8_t* buf, size_t cap) : mBuf(buf), mCap(cap) {}
    size_t size() const { return mPos; }

    bool head(uint8_t major, uint64_t val) {
        uint8_t m = static_cast<uint8_t>(major << 5);
        if (val < 24) {
            return putByte(static_cast<uint8_t>(m | val));
        } else if (val <= 0xffu) {
            return putByte(static_cast<uint8_t>(m | 24)) && putByte(static_cast<uint8_t>(val));
        } else if (val <= 0xffffu) {
            uint8_t b[2] = {static_cast<uint8_t>(val >> 8), static_cast<uint8_t>(val)};
            return putByte(static_cast<uint8_t>(m | 25)) && putBytes(b, 2);
        } else if (val <= 0xffffffffu) {
            uint8_t b[4] = {static_cast<uint8_t>(val >> 24), static_cast<uint8_t>(val >> 16),
                            static_cast<uint8_t>(val >> 8), static_cast<uint8_t>(val)};
            return putByte(static_cast<uint8_t>(m | 26)) && putBytes(b, 4);
        } else {
            uint8_t b[8];
            for (int i = 0; i < 8; ++i) b[i] = static_cast<uint8_t>(val >> (56 - i * 8));
            return putByte(static_cast<uint8_t>(m | 27)) && putBytes(b, 8);
        }
    }
    bool uintVal(uint64_t v) { return head(0, v); }
    bool bytesVal(const uint8_t* data, size_t len) { return head(2, len) && putBytes(data, len); }

  private:
    bool putByte(uint8_t b) {
        if (mPos >= mCap) return false;
        mBuf[mPos++] = b;
        return true;
    }
    bool putBytes(const uint8_t* p, size_t n) {
        if (n > mCap - mPos) return false;
        memcpy(mBuf + mPos, p, n);
        mPos += n;
        return true;
    }
    uint8_t* mBuf;
    size_t mCap;
    size_t mPos = 0;
};

class CborReader {
  public:
    CborReader(const uint8_t* buf, size_t len) : mBuf(buf), mLen(len) {}
    bool complete() const { return mPos == mLen; }

    bool head(uint8_t* major, uint64_t* val) {
        if (mPos >= mLen) return false;
        uint8_t b = mBuf[mPos++];
        *major = b >> 5;
        uint8_t ai = b & 0x1f;
        if (ai < 24) {
            *val = ai;
            return true;
        } else if (ai == 24 && mLen - mPos >= 1) {
            *val = mBuf[mPos++];
            return true;
        } else if (ai == 25 && mLen - mPos >= 2) {
            *val = (static_cast<uint64_t>(mBuf[mPos]) << 8) | mBuf[mPos + 1];
            mPos += 2;
            return true;
        } else if (ai == 26 && mLen - mPos >= 4) {
            *val = (static_cast<uint64_t>(mBuf[mPos]) << 24) |
                   (static_cast<uint64_t>(mBuf[mPos + 1]) << 16) |
                   (static_cast<uint64_t>(mBuf[mPos + 2]) << 8) | mBuf[mPos + 3];
            mPos += 4;
            return true;
        } else if (ai == 27 && mLen - mPos >= 8) {
            uint64_t v = 0;
            for (int i = 0; i < 8; ++i) v = (v << 8) | mBuf[mPos++];
            *val = v;
            return true;
        }
        return false;
    }
    bool uintVal(uint64_t* v) {
        uint8_t m = 0;
        return head(&m, v) && m == 0;
    }
    bool bytesVal(const uint8_t** out, size_t* outLen) {
        uint8_t m = 0;
        uint64_t n = 0;
        if (!head(&m, &n) || m != 2 || n > mLen - mPos) return false;
        *out = mBuf + mPos;
        *outLen = static_cast<size_t>(n);
        mPos += static_cast<size_t>(n);
        return true;
    }

  private:
    const uint8_t* mBuf;
    size_t mLen;
    size_t mPos = 0;
};

bool readRandomBytes(uint8_t* out, size_t len) {
    int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    size_t got = 0;
    while (got < len) {
        ssize_t r = ::read(fd, out + got, len - got);
        if (r <= 0) {
            ::close(fd);
            return false;
        }
        got += static_cast<size_t>(r);
    }
    ::close(fd);
    return true;
}

constexpr uint32_t FPC_TEE_GROUP_HW_AUTH = 3;
constexpr uint32_t FPC_TEE_GROUP_STORAGE = 4;
constexpr uint32_t FPC_TEE_GROUP_SENSOR = 0x0a;
constexpr uint32_t FPC_TEE_GROUP_BIO = 0x0b;

constexpr size_t FPC_TEE_MSG_LEN = 0x70;
constexpr size_t FPC_TEE_MAX_PAYLOAD = 0x68;
constexpr size_t FPC_TEE_MAX_DATABASE = 16u * 1024u * 1024u;

}  // namespace

FpcTeeDevice::FpcTeeDevice() = default;

FpcTeeDevice::~FpcTeeDevice() {
    closeDevice();
}

bool FpcTeeDevice::openDevice() {
    std::lock_guard<std::mutex> lock(mLock);
    if (mFd >= 0) return true;
    mFd = ::open(kFpcTeePath, O_RDWR | O_CLOEXEC);
    if (mFd < 0) {
        ALOGE("Failed to open %s: %s", kFpcTeePath, strerror(errno));
        return false;
    }
    ALOGI("Opened %s (fd=%d)", kFpcTeePath, mFd);
    return true;
}

void FpcTeeDevice::closeDevice() {
    std::lock_guard<std::mutex> lock(mLock);
    if (mFd >= 0) {
        uint32_t off = 0;
        ::ioctl(mFd, FPC_TEE_IOC_POWER, &off);
        ::close(mFd);
        mFd = -1;
    }
    mBioInitialized = false;
    mHwAuthInitialized = false;
}

bool FpcTeeDevice::power(bool on) {
    std::lock_guard<std::mutex> lock(mLock);
    if (mFd < 0) return false;
    uint32_t val = on ? 1u : 0u;
    if (::ioctl(mFd, FPC_TEE_IOC_POWER, &val) < 0) {
        ALOGE("FPC_TEE_IOC_POWER(%u) failed: %s", val, strerror(errno));
        return false;
    }
    return true;
}

bool FpcTeeDevice::reset() {
    std::lock_guard<std::mutex> lock(mLock);
    if (mFd < 0) return false;
    if (::ioctl(mFd, FPC_TEE_IOC_RESET) < 0) {
        ALOGE("FPC_TEE_IOC_RESET failed: %s", strerror(errno));
        return false;
    }
    return true;
}

bool FpcTeeDevice::clearIrq() {
    std::lock_guard<std::mutex> lock(mLock);
    if (mFd < 0) return false;
    if (::ioctl(mFd, FPC_TEE_IOC_IRQ_CLEAR) < 0) {
        ALOGE("FPC_TEE_IOC_IRQ_CLEAR failed: %s", strerror(errno));
        return false;
    }
    return true;
}

int FpcTeeDevice::waitIrq(int timeoutMs, int cancelFd) {
    int fd;
    {
        std::lock_guard<std::mutex> lock(mLock);
        fd = mFd;
    }
    if (fd < 0) return -1;

    struct pollfd pfds[2] = {};
    pfds[0].fd = fd;
    pfds[0].events = POLLIN;
    nfds_t nfds = 1;
    if (cancelFd >= 0) {
        pfds[1].fd = cancelFd;
        pfds[1].events = POLLIN;
        nfds = 2;
    }

    int r = ::poll(pfds, nfds, timeoutMs);
    if (r < 0) {
        if (errno == EINTR) return 0;
        ALOGE("poll(/dev/fpc_tee) failed: %s", strerror(errno));
        return -1;
    }
    if (r == 0) return 0;
    if (nfds == 2 && (pfds[1].revents & POLLIN)) {
        return -1;  // cancelled
    }
    if (pfds[0].revents & POLLIN) {
        uint32_t events = 0;
        (void)::read(fd, &events, sizeof(events));
        return 1;
    }
    return 0;
}

bool FpcTeeDevice::sendKmRaw(const void* req, uint32_t reqLen, void* rsp, uint32_t rspLen) {
    std::lock_guard<std::mutex> lock(mLock);
    if (mFd < 0) return false;
    struct fpc_tee_km_cmd cmd = {
        .req = reinterpret_cast<uint64_t>(req),
        .req_len = reqLen,
        .rsp_len = rspLen,
        .rsp = reinterpret_cast<uint64_t>(rsp),
    };
    if (::ioctl(mFd, FPC_TEE_IOC_KM_CMD, &cmd) < 0) {
        ALOGE("FPC_TEE_IOC_KM_CMD failed: %s", strerror(errno));
        return false;
    }
    return true;
}

bool FpcTeeDevice::initHardwareAuth() {
    if (mHwAuthInitialized) return true;

    uint8_t kmReq[64] = {};
    uint8_t kmRsp[0x3c0] = {};
    uint32_t cmd[2] = {KM_CMD_GET_AUTH_TOKEN_KEY, 2};
    memcpy(kmReq, cmd, sizeof(cmd));

    if (!sendKmRaw(kmReq, sizeof(kmReq), kmRsp, sizeof(kmRsp))) {
        ALOGE("initHardwareAuth: KM_CMD_GET_AUTH_TOKEN_KEY failed");
        return false;
    }

    int32_t kmResult = -1;
    uint32_t offset = 0;
    uint32_t length = 0;
    memcpy(&kmResult, kmRsp, sizeof(kmResult));
    memcpy(&offset, kmRsp + 4, sizeof(offset));
    memcpy(&length, kmRsp + 8, sizeof(length));
    if (kmResult != 0 || offset < 12 || offset > sizeof(kmRsp) || length == 0 ||
        length > sizeof(kmRsp) - offset || length > 0x3c0 - 12) {
        ALOGE("initHardwareAuth: invalid KM response (result=%d offset=%u len=%u)", kmResult,
              offset, length);
        return false;
    }

    uint8_t msg[0x3c0] = {};
    uint32_t group = FPC_TEE_GROUP_HW_AUTH;
    uint32_t sub = 5;
    memcpy(msg, &group, sizeof(group));
    memcpy(msg + 4, &sub, sizeof(sub));
    memcpy(msg + 8, &length, sizeof(length));
    memcpy(msg + 12, kmRsp + offset, length);

    int32_t st = -1;
    if (!sendRaw(msg, sizeof(msg), &st) || st != 0) {
        ALOGE("initHardwareAuth: fpcali 0x3/5 failed (st=%d 0x%x)", st, st);
        return false;
    }

    ALOGI("initHardwareAuth succeeded (key=%u bytes)", length);
    mHwAuthInitialized = true;
    return true;
}

bool FpcTeeDevice::authorizeEnrollment() {
    if (!initHardwareAuth()) {
        return false;
    }

    uint64_t challenge = 0;
    if (!getEnrolChallenge(&challenge) || challenge == 0) {
        ALOGE("authorizeEnrollment: getEnrolChallenge failed");
        return false;
    }

    uint8_t credential[GK_CREDENTIAL_BYTES] = {};
    if (!readRandomBytes(credential, sizeof(credential))) {
        return false;
    }
    uint32_t randUser = 0;
    memcpy(&randUser, credential, sizeof(randUser));
    uint32_t tempUser = 0x70000000u | (randUser & 0x0fffffffu);

    uint8_t req[1024] = {};
    uint8_t rsp[0x1000] = {};

    // 1. Gatekeeper enroll temporary user
    memcpy(req, &GK_CMD_ENROLL, sizeof(uint32_t));
    CborWriter enrollW(req + 4, sizeof(req) - 4);
    if (!enrollW.head(5, 2) || !enrollW.uintVal(3) || !enrollW.uintVal(tempUser) ||
        !enrollW.uintVal(8) || !enrollW.bytesVal(credential, sizeof(credential))) {
        return false;
    }
    if (!sendKmRaw(req, static_cast<uint32_t>(4 + enrollW.size()), rsp, sizeof(rsp))) {
        ALOGE("authorizeEnrollment: GK enroll send failed");
        return false;
    }

    int32_t gkRes = -1;
    uint32_t payloadLen = 0;
    memcpy(&gkRes, rsp, sizeof(gkRes));
    memcpy(&payloadLen, rsp + 4, sizeof(payloadLen));
    if (gkRes != 0 || payloadLen == 0 || payloadLen > sizeof(rsp) - 8) {
        ALOGE("authorizeEnrollment: GK enroll failed (res=%d len=%u)", gkRes, payloadLen);
        return false;
    }

    uint8_t handle[512] = {};
    size_t handleLen = 0;
    {
        CborReader r(rsp + 8, payloadLen);
        uint8_t major = 0;
        uint64_t count = 0, key = 0;
        const uint8_t* hPtr = nullptr;
        if (!r.head(&major, &count) || major != 5 || count != 1 || !r.uintVal(&key) || key != 6 ||
            !r.bytesVal(&hPtr, &handleLen) || handleLen == 0 || handleLen > sizeof(handle)) {
            ALOGE("authorizeEnrollment: GK enroll handle decode failed");
            return false;
        }
        memcpy(handle, hPtr, handleLen);
    }

    // 2. Gatekeeper verify with fpcali's enrollment challenge -> signed 69-byte hw_auth_token_t
    bool authorized = false;
    memset(req, 0, sizeof(req));
    memset(rsp, 0, sizeof(rsp));
    memcpy(req, &GK_CMD_VERIFY, sizeof(uint32_t));
    CborWriter verifyW(req + 4, sizeof(req) - 4);
    if (verifyW.head(5, 4) && verifyW.uintVal(3) && verifyW.uintVal(tempUser) &&
        verifyW.uintVal(4) && verifyW.uintVal(challenge) && verifyW.uintVal(6) &&
        verifyW.bytesVal(handle, handleLen) && verifyW.uintVal(9) &&
        verifyW.bytesVal(credential, sizeof(credential)) &&
        sendKmRaw(req, static_cast<uint32_t>(4 + verifyW.size()), rsp, sizeof(rsp))) {
        gkRes = -1;
        payloadLen = 0;
        memcpy(&gkRes, rsp, sizeof(gkRes));
        memcpy(&payloadLen, rsp + 4, sizeof(payloadLen));
        if (gkRes == 0 && payloadLen > 0 && payloadLen <= sizeof(rsp) - 8) {
            uint8_t token[GK_AUTH_TOKEN_BYTES] = {};
            CborReader r(rsp + 8, payloadLen);
            uint8_t major = 0;
            uint64_t count = 0;
            uint32_t seen = 0;
            bool ok = r.head(&major, &count) && major == 5 && count == 7;
            for (uint64_t i = 0; ok && i < 7; ++i) {
                uint64_t key = 0;
                if (!r.uintVal(&key) || (key != 4 && (key < 11 || key > 16))) {
                    ok = false;
                    break;
                }
                uint32_t field = (key == 4) ? 1u : (key == 11) ? 0u : static_cast<uint32_t>(key - 10);
                if (seen & (1u << field)) {
                    ok = false;
                    break;
                }
                seen |= (1u << field);
                if (key == 16) {
                    const uint8_t* mac = nullptr;
                    size_t macLen = 0;
                    if (!r.bytesVal(&mac, &macLen) || macLen != 32) {
                        ok = false;
                        break;
                    }
                    memcpy(token + 37, mac, 32);
                } else {
                    uint64_t val = 0;
                    if (!r.uintVal(&val)) {
                        ok = false;
                        break;
                    }
                    if (key == 11) {
                        token[0] = static_cast<uint8_t>(val);
                    } else if (key == 14) {
                        uint32_t v32 = static_cast<uint32_t>(val);
                        memcpy(token + 25, &v32, 4);
                    } else {
                        size_t off = (key == 4) ? 1 : (key == 12) ? 9 : (key == 13) ? 17 : 29;
                        memcpy(token + off, &val, 8);
                    }
                }
            }
            if (ok && seen == 0x7f) {
                uint8_t authPayload[sizeof(uint32_t) + GK_AUTH_TOKEN_BYTES] = {};
                uint32_t tokLen = GK_AUTH_TOKEN_BYTES;
                memcpy(authPayload, &tokLen, sizeof(tokLen));
                memcpy(authPayload + sizeof(tokLen), token, GK_AUTH_TOKEN_BYTES);
                int32_t st = -1;
                if (exchange(FPC_TEE_GROUP_HW_AUTH, 3, authPayload, sizeof(authPayload), nullptr,
                             0, &st) &&
                    st == 0) {
                    ALOGI("authorizeEnrollment succeeded");
                    authorized = true;
                } else {
                    ALOGE("authorizeEnrollment: fpcali 0x3/3 failed (st=%d 0x%x)", st, st);
                }
            } else {
                ALOGE("authorizeEnrollment: GK token decode failed (ok=%d seen=0x%x)", ok, seen);
            }
        } else {
            ALOGE("authorizeEnrollment: GK verify failed (res=%d len=%u)", gkRes, payloadLen);
        }
    }

    // 3. Delete temporary Gatekeeper user
    memset(req, 0, sizeof(req));
    memset(rsp, 0, 64);
    memcpy(req, &GK_CMD_DELETE_USER, sizeof(uint32_t));
    CborWriter delW(req + 4, sizeof(req) - 4);
    if (delW.head(5, 1) && delW.uintVal(3) && delW.uintVal(tempUser)) {
        (void)sendKmRaw(req, static_cast<uint32_t>(4 + delW.size()), rsp, 64);
    }

    return authorized;
}

bool FpcTeeDevice::sendRaw(void* buf, uint32_t len, int32_t* taStatus) {
    std::lock_guard<std::mutex> lock(mLock);
    if (mFd < 0) return false;
    struct fpc_tee_cmd cmd = {
        .buf = reinterpret_cast<uint64_t>(buf),
        .len = len,
        .status = 0,
    };
    if (::ioctl(mFd, FPC_TEE_IOC_CMD, &cmd) < 0) {
        ALOGE("FPC_TEE_IOC_CMD(len=%u) ioctl failed: %s", len, strerror(errno));
        return false;
    }
    if (taStatus) *taStatus = cmd.status;
    return true;
}

bool FpcTeeDevice::exchange(uint32_t group, uint32_t sub, const void* inPayload, size_t inLen,
                            void* outPayload, size_t outLen, int32_t* taStatus) {
    if (inLen > FPC_TEE_MAX_PAYLOAD || outLen > FPC_TEE_MAX_PAYLOAD) {
        return false;
    }
    uint8_t msg[FPC_TEE_MSG_LEN] = {};
    memcpy(msg, &group, sizeof(group));
    memcpy(msg + 4, &sub, sizeof(sub));
    if (inPayload && inLen > 0) {
        memcpy(msg + 8, inPayload, inLen);
    }

    int32_t status = -1;
    if (!sendRaw(msg, sizeof(msg), &status)) {
        return false;
    }
    if (taStatus) *taStatus = status;

    if (outPayload && outLen > 0) {
        memcpy(outPayload, msg + 8, outLen);
    }
    return true;
}

bool FpcTeeDevice::sensorInit() {
    int32_t st = -1;
    return exchange(FPC_TEE_GROUP_SENSOR, 0, nullptr, 0, nullptr, 0, &st) && st == 0;
}

bool FpcTeeDevice::sensorRelease() {
    int32_t st = -1;
    return exchange(FPC_TEE_GROUP_SENSOR, 5, nullptr, 0, nullptr, 0, &st) && st == 0;
}

bool FpcTeeDevice::bioInit() {
    if (mBioInitialized) return true;
    int32_t st = -1;
    if (!exchange(FPC_TEE_GROUP_BIO, 0, nullptr, 0, nullptr, 0, &st)) {
        return false;
    }
    if (st != 0) {
        ALOGW("bioInit returned st=%d (0x%x); continuing as initialized", st, st);
    }
    mBioInitialized = true;
    return true;
}

bool FpcTeeDevice::loadEmptyDatabase() {
    int32_t st = -1;
    return exchange(FPC_TEE_GROUP_BIO, 7, nullptr, 0, nullptr, 0, &st) && st == 0;
}

bool FpcTeeDevice::setGid(uint32_t gid) {
    int32_t st = -1;
    return exchange(FPC_TEE_GROUP_BIO, 0x14, &gid, sizeof(gid), nullptr, 0, &st) && st == 0;
}

bool FpcTeeDevice::setActiveGroup() {
    int32_t st = -1;
    return exchange(FPC_TEE_GROUP_BIO, 0x0a, nullptr, 0, nullptr, 0, &st) && st == 0;
}

bool FpcTeeDevice::loadInstanceData() {
    int32_t st = -1;
    return exchange(FPC_TEE_GROUP_BIO, 0x13, nullptr, 0, nullptr, 0, &st) && st == 0;
}

bool FpcTeeDevice::getEnrolChallenge(uint64_t* challenge) {
    int32_t st = -1;
    uint64_t val = 0;
    if (!exchange(FPC_TEE_GROUP_HW_AUTH, 2, nullptr, 0, &val, sizeof(val), &st) || st != 0) {
        return false;
    }
    if (challenge) *challenge = val;
    return true;
}

bool FpcTeeDevice::armFingerDown() {
    int32_t st = -1;
    return exchange(FPC_TEE_GROUP_SENSOR, 3, nullptr, 0, nullptr, 0, &st) && st == 0;
}

bool FpcTeeDevice::armFingerUp() {
    int32_t st = -1;
    return exchange(FPC_TEE_GROUP_SENSOR, 2, nullptr, 0, nullptr, 0, &st) && st == 0;
}

bool FpcTeeDevice::qualifyFingerDown(bool* present) {
    int32_t st = -1;
    if (!exchange(FPC_TEE_GROUP_SENSOR, 11, nullptr, 0, nullptr, 0, &st)) {
        return false;
    }
    if (present) *present = (st == 1);
    return (st == 0 || st == 1);
}

bool FpcTeeDevice::checkFingerUp(bool* released) {
    int32_t st = -1;
    if (!exchange(FPC_TEE_GROUP_SENSOR, 1, nullptr, 0, nullptr, 0, &st)) {
        return false;
    }
    if (released) *released = (st == 1);
    return (st == 0 || st == 1);
}

bool FpcTeeDevice::captureImage(int32_t* taStatus) {
    uint32_t params[4] = {0, 0, 0, 1};
    int32_t st = -1;
    if (!exchange(FPC_TEE_GROUP_SENSOR, 4, params, sizeof(params), nullptr, 0, &st)) {
        return false;
    }
    if (taStatus) *taStatus = st;
    return true;
}

bool FpcTeeDevice::beginEnrol() {
    int32_t st = -1;
    return exchange(FPC_TEE_GROUP_BIO, 1, nullptr, 0, nullptr, 0, &st) && st == 0;
}

bool FpcTeeDevice::enrol(int32_t* taStatus, uint32_t* remaining) {
    uint32_t rem = 0;
    int32_t st = -1;
    if (!exchange(FPC_TEE_GROUP_BIO, 2, nullptr, 0, &rem, sizeof(rem), &st)) {
        return false;
    }
    if (taStatus) *taStatus = st;
    if (remaining) *remaining = rem;
    return true;
}

bool FpcTeeDevice::endEnrol(uint32_t* fingerId) {
    uint32_t id = 0;
    int32_t st = -1;
    if (!exchange(FPC_TEE_GROUP_BIO, 3, nullptr, 0, &id, sizeof(id), &st) || st != 0) {
        ALOGE("endEnrol failed: st=%d (0x%x) id=%u", st, st, id);
        return false;
    }
    if (fingerId) *fingerId = id;
    return true;
}

bool FpcTeeDevice::identify(int32_t* taStatus, uint32_t* fingerId) {
    uint32_t id = 0;
    int32_t st = -1;
    if (!exchange(FPC_TEE_GROUP_BIO, 4, nullptr, 0, &id, sizeof(id), &st)) {
        return false;
    }
    if (taStatus) *taStatus = st;
    if (fingerId) *fingerId = (st == 0) ? id : 0;

    // Finalize identify (update template if needed)
    uint32_t updated = 0;
    int32_t finishSt = 0;
    (void)exchange(FPC_TEE_GROUP_BIO, 5, nullptr, 0, &updated, sizeof(updated), &finishSt);
    return true;
}

bool FpcTeeDevice::transferDatabase(bool isImport, uint8_t* data, uint32_t bytes) {
    uint32_t openParams[3] = {0, isImport ? 1u : 0u, bytes};
    int32_t st = -1;
    if (!exchange(FPC_TEE_GROUP_STORAGE, 14, openParams, sizeof(openParams), nullptr, 0, &st) ||
        st != 0) {
        ALOGE("DB open (import=%d, bytes=%u) failed: st=%d", isImport, bytes, st);
        return false;
    }

    constexpr uint32_t kBufSize = 0x1000;
    constexpr uint32_t kMaxChunk = kBufSize - 0x70;
    std::vector<uint8_t> msg(kBufSize, 0);
    const uint32_t cmd = isImport ? 17u : 16u;

    uint32_t offset = 0;
    bool ok = true;
    while (offset < bytes) {
        uint32_t chunk = std::min(bytes - offset, kMaxChunk);
        memset(msg.data(), 0, msg.size());
        memcpy(msg.data(), &FPC_TEE_GROUP_STORAGE, sizeof(uint32_t));
        memcpy(msg.data() + 4, &cmd, sizeof(uint32_t));
        memcpy(msg.data() + 8, &chunk, sizeof(uint32_t));
        if (isImport) {
            memcpy(msg.data() + 12, data + offset, chunk);
        }

        int32_t remaining = -1;
        if (!sendRaw(msg.data(), kBufSize, &remaining)) {
            ok = false;
            break;
        }
        uint32_t expectedRem = bytes - offset - chunk;
        if (remaining < 0 ||
            (remaining != 0 && static_cast<uint32_t>(remaining) != expectedRem)) {
            ALOGE("DB transfer error: status=%d expectedRem=%u (offset=%u chunk=%u total=%u)",
                  remaining, expectedRem, offset, chunk, bytes);
            ok = false;
            break;
        }
        if (!isImport) {
            memcpy(data + offset, msg.data() + 12, chunk);
        }
        offset += chunk;
    }

    int32_t closeSt = 0;
    bool closed =
            exchange(FPC_TEE_GROUP_STORAGE, 15, nullptr, 0, nullptr, 0, &closeSt) && closeSt == 0;
    return ok && closed;
}

bool FpcTeeDevice::exportDatabase(std::vector<uint8_t>* out) {
    if (!out) return false;
    out->clear();
    uint32_t query = 0;
    uint32_t size = 0;
    int32_t st = -1;
    if (!exchange(FPC_TEE_GROUP_STORAGE, 6, &query, sizeof(query), &size, sizeof(size), &st) ||
        st != 0) {
        ALOGE("DB size query failed: st=%d", st);
        return false;
    }
    if (size == 0 || size > FPC_TEE_MAX_DATABASE) {
        ALOGE("Invalid DB size: %u", size);
        return false;
    }
    out->resize(size);
    if (!transferDatabase(false, out->data(), size)) {
        out->clear();
        return false;
    }
    return true;
}

bool FpcTeeDevice::importDatabase(const std::vector<uint8_t>& data) {
    if (data.empty() || data.size() > FPC_TEE_MAX_DATABASE) return false;
    std::vector<uint8_t> copy = data;
    return transferDatabase(true, copy.data(), static_cast<uint32_t>(copy.size()));
}

}  // namespace aidl::android::hardware::biometrics::fingerprint
