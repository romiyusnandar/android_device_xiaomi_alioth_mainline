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

constexpr uint8_t FPC_TEE_IOC_MAGIC = 0xBB;
#define FPC_TEE_IOC_POWER _IOW(FPC_TEE_IOC_MAGIC, 0, uint32_t)
#define FPC_TEE_IOC_RESET _IO(FPC_TEE_IOC_MAGIC, 1)
#define FPC_TEE_IOC_CMD _IOWR(FPC_TEE_IOC_MAGIC, 2, struct fpc_tee_cmd)
#define FPC_TEE_IOC_IRQ_CLEAR _IO(FPC_TEE_IOC_MAGIC, 3)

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
