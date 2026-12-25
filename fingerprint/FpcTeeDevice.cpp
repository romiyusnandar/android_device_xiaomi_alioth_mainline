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
constexpr uint32_t GK_CMD_V2_ENROLL = 0x1501u;
constexpr uint32_t GK_CMD_V2_VERIFY = 0x1502u;
constexpr uint32_t GK_CMD_V2_DELETE_USER = 0x1503u;
constexpr uint32_t GK_CMD_V1_ENROLL = 0x1001u;
constexpr uint32_t GK_CMD_V1_VERIFY = 0x1002u;
constexpr uint32_t GK_CMD_V1_DELETE_USER = 0x1003u;
constexpr size_t GK_CREDENTIAL_BYTES = 32;
constexpr size_t GK_AUTH_TOKEN_BYTES = 69;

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

    // 1. Gatekeeper enroll temporary user (try SM8250 v2 0x1501, then v1 0x1001)
    uint32_t enrollCmd = GK_CMD_V2_ENROLL;
    uint32_t verifyCmd = GK_CMD_V2_VERIFY;
    uint32_t deleteCmd = GK_CMD_V2_DELETE_USER;

    auto doEnroll = [&](uint32_t cmdId, int32_t* outRes, uint32_t* outOff, uint32_t* outLen) {
        memset(req, 0, sizeof(req));
        memset(rsp, 0, sizeof(rsp));
        uint32_t hdr[8] = {cmdId, tempUser, 0, 0, 0, 0, 32, GK_CREDENTIAL_BYTES};
        memcpy(req, hdr, sizeof(hdr));
        memcpy(req + 32, credential, GK_CREDENTIAL_BYTES);
        if (!sendKmRaw(req, 32 + GK_CREDENTIAL_BYTES, rsp, sizeof(rsp))) {
            return false;
        }
        memcpy(outRes, rsp, sizeof(int32_t));
        memcpy(outOff, rsp + 4, sizeof(uint32_t));
        memcpy(outLen, rsp + 8, sizeof(uint32_t));
        return true;
    };

    int32_t gkRes = -1;
    uint32_t handleOff = 0, handleLen = 0;
    if (!doEnroll(GK_CMD_V2_ENROLL, &gkRes, &handleOff, &handleLen) || gkRes != 0) {
        ALOGW("authorizeEnrollment: GK v2 enroll (0x1501) returned res=%d, trying v1 (0x1001)",
              gkRes);
        enrollCmd = GK_CMD_V1_ENROLL;
        verifyCmd = GK_CMD_V1_VERIFY;
        deleteCmd = GK_CMD_V1_DELETE_USER;
        if (!doEnroll(GK_CMD_V1_ENROLL, &gkRes, &handleOff, &handleLen) || gkRes != 0) {
            ALOGE("authorizeEnrollment: GK v1 enroll (0x1001) failed (res=%d off=%u len=%u)", gkRes,
                  handleOff, handleLen);
            return false;
        }
    }
    (void)enrollCmd;

    if (handleOff < 12 || handleLen == 0 || handleOff + handleLen > sizeof(rsp) ||
        handleLen > 512) {
        ALOGE("authorizeEnrollment: invalid GK handle (off=%u len=%u)", handleOff, handleLen);
        return false;
    }
    uint8_t handle[512] = {};
    memcpy(handle, rsp + handleOff, handleLen);

    // 2. Gatekeeper verify with fpcali's enrollment challenge -> signed 69-byte hw_auth_token_t
    bool authorized = false;
    memset(req, 0, sizeof(req));
    memset(rsp, 0, sizeof(rsp));
    uint32_t pwOff = 32 + handleLen;
    memcpy(req + 0, &verifyCmd, 4);
    memcpy(req + 4, &tempUser, 4);
    memcpy(req + 8, &challenge, 8);
    uint32_t hOff = 32;
    uint32_t pwLen = GK_CREDENTIAL_BYTES;
    memcpy(req + 16, &hOff, 4);
    memcpy(req + 20, &handleLen, 4);
    memcpy(req + 24, &pwOff, 4);
    memcpy(req + 28, &pwLen, 4);
    memcpy(req + 32, handle, handleLen);
    memcpy(req + pwOff, credential, GK_CREDENTIAL_BYTES);

    if (sendKmRaw(req, pwOff + GK_CREDENTIAL_BYTES, rsp, sizeof(rsp))) {
        int32_t verRes = -1;
        uint32_t tokOff = 0, tokLen = 0;
        memcpy(&verRes, rsp, 4);
        memcpy(&tokOff, rsp + 4, 4);
        memcpy(&tokLen, rsp + 8, 4);
        if (verRes == 0 && tokLen == GK_AUTH_TOKEN_BYTES && tokOff >= 12 &&
            tokOff + tokLen <= sizeof(rsp)) {
            uint8_t authPayload[sizeof(uint32_t) + GK_AUTH_TOKEN_BYTES] = {};
            memcpy(authPayload, &tokLen, sizeof(tokLen));
            memcpy(authPayload + sizeof(tokLen), rsp + tokOff, GK_AUTH_TOKEN_BYTES);
            int32_t st = -1;
            if (exchange(FPC_TEE_GROUP_HW_AUTH, 3, authPayload, sizeof(authPayload), nullptr, 0,
                         &st) &&
                st == 0) {
                ALOGI("authorizeEnrollment succeeded (cmd=0x%x)", verifyCmd);
                authorized = true;
            } else {
                ALOGE("authorizeEnrollment: fpcali 0x3/3 failed (st=%d 0x%x)", st, st);
            }
        } else {
            ALOGE("authorizeEnrollment: GK verify failed (res=%d off=%u len=%u)", verRes, tokOff,
                  tokLen);
        }
    } else {
        ALOGE("authorizeEnrollment: GK verify send failed");
    }

    // 3. Delete temporary Gatekeeper user
    memset(req, 0, 16);
    memset(rsp, 0, 64);
    uint32_t delReq[2] = {deleteCmd, tempUser};
    memcpy(req, delReq, sizeof(delReq));
    (void)sendKmRaw(req, sizeof(delReq), rsp, 64);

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
