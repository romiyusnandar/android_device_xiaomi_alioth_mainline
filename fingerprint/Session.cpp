/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "FpcTeeSession"

#include "Session.h"

#include <aidl/android/hardware/biometrics/fingerprint/AcquiredInfo.h>
#include <aidl/android/hardware/biometrics/fingerprint/Error.h>
#include <aidl/android/hardware/keymaster/HardwareAuthenticatorType.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <log/log.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace aidl::android::hardware::biometrics::fingerprint {

namespace {

constexpr const char* kBaseStorageDir = "/data/vendor/fpc";
constexpr int32_t kMaxEnrollments = 5;

bool ensureDir(const std::string& path) {
    if (::mkdir(path.c_str(), 0700) == 0 || errno == EEXIST) {
        return true;
    }
    ALOGE("mkdir(%s) failed: %s", path.c_str(), strerror(errno));
    return false;
}

}  // namespace

Session::Session(FpcTeeDevice* device, int32_t userId, std::shared_ptr<ISessionCallback> cb)
    : mDevice(device), mUserId(userId), mCb(std::move(cb)) {
    if (::pipe2(mCancelPipe, O_NONBLOCK | O_CLOEXEC) != 0) {
        ALOGE("pipe2 failed: %s", strerror(errno));
    }
    ensureDir(kBaseStorageDir);
    ensureDir(userDir());
}

Session::~Session() {
    stopWorker();
    if (mCancelPipe[0] >= 0) ::close(mCancelPipe[0]);
    if (mCancelPipe[1] >= 0) ::close(mCancelPipe[1]);
}

void Session::signalCancel() {
    mCancel.store(true);
    if (mCancelPipe[1] >= 0) {
        uint8_t b = 1;
        (void)::write(mCancelPipe[1], &b, 1);
    }
}

void Session::drainCancel() {
    mCancel.store(false);
    if (mCancelPipe[0] >= 0) {
        uint8_t buf[32];
        while (::read(mCancelPipe[0], buf, sizeof(buf)) > 0) {
        }
    }
}

void Session::stopWorker() {
    std::lock_guard<std::mutex> lock(mWorkerLock);
    signalCancel();
    if (mWorker.joinable()) {
        mWorker.join();
    }
    drainCancel();
}

void Session::cancelCurrentOp() {
    ALOGI("cancelCurrentOp");
    signalCancel();
}

std::string Session::userDir() const {
    return std::string(kBaseStorageDir) + "/u" + std::to_string(mUserId);
}

std::string Session::fingerPath(int32_t id) const {
    return userDir() + "/finger_" + std::to_string(id) + ".db";
}

std::vector<int32_t> Session::listEnrolledIds() const {
    std::vector<int32_t> ids;
    DIR* dir = ::opendir(userDir().c_str());
    if (!dir) return ids;
    struct dirent* ent;
    while ((ent = ::readdir(dir)) != nullptr) {
        int32_t id = 0;
        if (std::sscanf(ent->d_name, "finger_%d.db", &id) == 1 && id > 0) {
            ids.push_back(id);
        }
    }
    ::closedir(dir);
    std::sort(ids.begin(), ids.end());
    return ids;
}

int32_t Session::allocateFingerId() const {
    auto ids = listEnrolledIds();
    for (int32_t candidate = 1; candidate <= 100; ++candidate) {
        if (std::find(ids.begin(), ids.end(), candidate) == ids.end()) {
            return candidate;
        }
    }
    return 1;
}

bool Session::loadFingerDb(int32_t id, std::vector<uint8_t>* out) const {
    std::ifstream f(fingerPath(id), std::ios::binary | std::ios::ate);
    if (!f.is_open()) return false;
    auto sz = f.tellg();
    if (sz <= 0) return false;
    out->resize(static_cast<size_t>(sz));
    f.seekg(0, std::ios::beg);
    return static_cast<bool>(f.read(reinterpret_cast<char*>(out->data()), sz));
}

bool Session::saveFingerDb(int32_t id, const std::vector<uint8_t>& data) const {
    ensureDir(kBaseStorageDir);
    ensureDir(userDir());
    std::string tmp = fingerPath(id) + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f.is_open()) return false;
        f.write(reinterpret_cast<const char*>(data.data()), data.size());
        if (!f.good()) return false;
    }
    ::chmod(tmp.c_str(), 0600);
    return ::rename(tmp.c_str(), fingerPath(id).c_str()) == 0;
}

int64_t Session::computeAuthenticatorId() const {
    auto ids = listEnrolledIds();
    if (ids.empty()) return 0;
    uint64_t h = 0x517cc1b727220a95ULL ^ static_cast<uint64_t>(mUserId);
    for (int32_t id : ids) {
        h ^= static_cast<uint64_t>(id) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    }
    return static_cast<int64_t>(h ? h : 1);
}

bool Session::prepareSensor() {
    if (!mDevice->openDevice()) return false;
    if (!mDevice->power(true)) return false;
    if (!mDevice->reset()) return false;
    if (!mDevice->sensorInit()) {
        ALOGE("sensorInit failed");
        mDevice->power(false);
        return false;
    }
    if (!mDevice->bioInit()) {
        ALOGE("bioInit failed");
        mDevice->sensorRelease();
        mDevice->power(false);
        return false;
    }
    return true;
}

void Session::shutdownSensor() {
    mDevice->sensorRelease();
    mDevice->power(false);
}

bool Session::waitFingerDown(int cancelFd) {
    while (!mCancel.load()) {
        mDevice->clearIrq();
        if (!mDevice->armFingerDown()) {
            ::usleep(50000);
            continue;
        }
        int r = mDevice->waitIrq(500, cancelFd);
        if (r < 0) return false;  // cancelled
        if (r == 0) continue;     // timeout
        bool present = false;
        if (mDevice->qualifyFingerDown(&present) && present) {
            return true;
        }
    }
    return false;
}

void Session::waitFingerUp(int cancelFd) {
    for (int i = 0; i < 60 && !mCancel.load(); ++i) {
        bool released = false;
        if (mDevice->checkFingerUp(&released) && released) {
            return;
        }
        mDevice->clearIrq();
        mDevice->armFingerUp();
        int r = mDevice->waitIrq(100, cancelFd);
        if (r < 0) return;
    }
}

void Session::runEnroll() {
    ALOGI("runEnroll start (user=%d)", mUserId);
    if (static_cast<int32_t>(listEnrolledIds().size()) >= kMaxEnrollments) {
        mCb->onError(Error::NO_SPACE, 0);
        return;
    }

    if (!prepareSensor()) {
        mCb->onError(Error::HW_UNAVAILABLE, 0);
        return;
    }

    bool ok = mDevice->setGid(0) && mDevice->loadEmptyDatabase() && mDevice->setActiveGroup() &&
              mDevice->loadInstanceData() && mDevice->authorizeEnrollment() &&
              mDevice->beginEnrol();
    if (!ok) {
        ALOGE("Failed to start TA enrollment");
        shutdownSensor();
        mCb->onError(Error::UNABLE_TO_PROCESS, 0);
        return;
    }

    int32_t newId = allocateFingerId();
    bool completed = false;

    while (!mCancel.load()) {
        if (!waitFingerDown(mCancelPipe[0])) {
            break;
        }

        int32_t capSt = -1;
        if (!mDevice->captureImage(&capSt) || capSt != 0) {
            mCb->onAcquired(AcquiredInfo::INSUFFICIENT, 0);
            waitFingerUp(mCancelPipe[0]);
            continue;
        }

        int32_t enrolSt = -1;
        uint32_t remaining = 0;
        if (!mDevice->enrol(&enrolSt, &remaining)) {
            ALOGE("enrol ioctl failed");
            break;
        }
        ALOGI("enrol: status=%d remaining=%u", enrolSt, remaining);

        if (enrolSt == FPC_ERROR_NONE) {
            uint32_t taFingerId = 0;
            std::vector<uint8_t> db;
            bool ended = mDevice->endEnrol(&taFingerId);
            bool exported = ended && mDevice->exportDatabase(&db);
            bool saved = exported && saveFingerDb(newId, db);
            if (saved) {
                ALOGI("Enrollment succeeded: id=%d (taId=%u, db=%zu bytes)", newId, taFingerId,
                      db.size());
                mCb->onAcquired(AcquiredInfo::GOOD, 0);
                mCb->onEnrollmentProgress(newId, 0);
                completed = true;
            } else {
                ALOGE("Failed to save enrolled template (ended=%d exported=%d saved=%d dbSize=%zu)",
                      ended, exported, saved, db.size());
                mCb->onError(Error::UNABLE_TO_PROCESS, 0);
            }
            break;
        } else if (enrolSt == FPC_STATUS_ENROLL_PROGRESS) {
            mCb->onAcquired(AcquiredInfo::GOOD, 0);
            mCb->onEnrollmentProgress(newId, static_cast<int32_t>(remaining));
        } else if (enrolSt == FPC_STATUS_ENROLL_TOO_SIMILAR ||
                   enrolSt == FPC_STATUS_ENROLL_LOW_MOBILITY) {
            mCb->onAcquired(AcquiredInfo::IMMOBILE, 0);
        } else if (enrolSt == FPC_STATUS_ENROLL_LOW_COVERAGE) {
            mCb->onAcquired(AcquiredInfo::PARTIAL, 0);
        } else {
            mCb->onAcquired(AcquiredInfo::INSUFFICIENT, 0);
        }

        waitFingerUp(mCancelPipe[0]);
    }

    if (!completed && mCancel.load()) {
        uint32_t dummy = 0;
        mDevice->endEnrol(&dummy);
        mCb->onError(Error::CANCELED, 0);
    }

    shutdownSensor();
    ALOGI("runEnroll end (completed=%d)", completed);
}

void Session::runAuthenticate(int64_t operationId) {
    ALOGI("runAuthenticate start (user=%d, opId=%lld)", mUserId,
          static_cast<long long>(operationId));
    auto ids = listEnrolledIds();
    if (ids.empty()) {
        ALOGW("No enrolled fingerprints for user %d", mUserId);
        mCb->onError(Error::UNABLE_TO_PROCESS, 0);
        return;
    }

    std::vector<std::pair<int32_t, std::vector<uint8_t>>> templates;
    for (int32_t id : ids) {
        std::vector<uint8_t> db;
        if (loadFingerDb(id, &db)) {
            templates.emplace_back(id, std::move(db));
        }
    }
    if (templates.empty()) {
        mCb->onError(Error::UNABLE_TO_PROCESS, 0);
        return;
    }

    if (!prepareSensor()) {
        mCb->onError(Error::HW_UNAVAILABLE, 0);
        return;
    }
    mDevice->setGid(0);

    bool matched = false;
    while (!mCancel.load()) {
        if (!waitFingerDown(mCancelPipe[0])) {
            break;
        }

        int32_t capSt = -1;
        if (!mDevice->captureImage(&capSt) || capSt != 0) {
            mCb->onAcquired(AcquiredInfo::INSUFFICIENT, 0);
            waitFingerUp(mCancelPipe[0]);
            continue;
        }

        mCb->onAcquired(AcquiredInfo::GOOD, 0);

        int32_t matchedId = 0;
        for (const auto& [id, db] : templates) {
            if (mCancel.load()) break;
            if (!mDevice->importDatabase(db) || !mDevice->setActiveGroup() ||
                !mDevice->loadInstanceData()) {
                ALOGW("Failed to load template id=%d into TA", id);
                continue;
            }
            int32_t idSt = -1;
            uint32_t taFid = 0;
            if (mDevice->identify(&idSt, &taFid) && idSt == FPC_ERROR_NONE && taFid != 0) {
                matchedId = id;
                break;
            }
        }

        if (mCancel.load()) break;

        if (matchedId > 0) {
            ALOGI("Authentication succeeded: id=%d", matchedId);
            keymaster::HardwareAuthToken hat = {};
            hat.challenge = operationId;
            hat.userId = mUserId;
            hat.authenticatorId = computeAuthenticatorId();
            hat.authenticatorType = keymaster::HardwareAuthenticatorType::FINGERPRINT;
            auto now = std::chrono::steady_clock::now().time_since_epoch();
            hat.timestamp.milliSeconds =
                    std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
            mCb->onAuthenticationSucceeded(matchedId, hat);
            matched = true;
            break;
        }

        ALOGI("Authentication failed (no match)");
        mCb->onAuthenticationFailed();
        waitFingerUp(mCancelPipe[0]);
    }

    if (!matched && mCancel.load()) {
        mCb->onError(Error::CANCELED, 0);
    }

    shutdownSensor();
    ALOGI("runAuthenticate end (matched=%d)", matched);
}

void Session::runDetectInteraction() {
    if (!prepareSensor()) {
        mCb->onError(Error::HW_UNAVAILABLE, 0);
        return;
    }
    if (waitFingerDown(mCancelPipe[0])) {
        mCb->onInteractionDetected();
    } else if (mCancel.load()) {
        mCb->onError(Error::CANCELED, 0);
    }
    shutdownSensor();
}

ndk::ScopedAStatus Session::generateChallenge() {
    uint64_t challenge = 0;
    if (mDevice->openDevice() && mDevice->getEnrolChallenge(&challenge)) {
        mCb->onChallengeGenerated(static_cast<int64_t>(challenge));
    } else {
        auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        mCb->onChallengeGenerated(static_cast<int64_t>(now ^ 0x46504331353430ULL));
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::revokeChallenge(int64_t challenge) {
    mCb->onChallengeRevoked(challenge);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::enroll(const keymaster::HardwareAuthToken& /*hat*/,
                                   std::shared_ptr<common::ICancellationSignal>* out) {
    stopWorker();
    {
        std::lock_guard<std::mutex> lock(mWorkerLock);
        mWorker = std::thread(&Session::runEnroll, this);
    }
    *out = ndk::SharedRefBase::make<CancelSignal>(this);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::authenticate(int64_t operationId,
                                         std::shared_ptr<common::ICancellationSignal>* out) {
    stopWorker();
    {
        std::lock_guard<std::mutex> lock(mWorkerLock);
        mWorker = std::thread(&Session::runAuthenticate, this, operationId);
    }
    *out = ndk::SharedRefBase::make<CancelSignal>(this);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::detectInteraction(std::shared_ptr<common::ICancellationSignal>* out) {
    stopWorker();
    {
        std::lock_guard<std::mutex> lock(mWorkerLock);
        mWorker = std::thread(&Session::runDetectInteraction, this);
    }
    *out = ndk::SharedRefBase::make<CancelSignal>(this);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::enumerateEnrollments() {
    mCb->onEnrollmentsEnumerated(listEnrolledIds());
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::removeEnrollments(const std::vector<int32_t>& enrollmentIds) {
    std::vector<int32_t> removed;
    for (int32_t id : enrollmentIds) {
        if (::unlink(fingerPath(id).c_str()) == 0 || errno == ENOENT) {
            removed.push_back(id);
        }
    }
    mCb->onEnrollmentsRemoved(removed);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::getAuthenticatorId() {
    mCb->onAuthenticatorIdRetrieved(computeAuthenticatorId());
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::invalidateAuthenticatorId() {
    mCb->onAuthenticatorIdInvalidated(computeAuthenticatorId());
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::resetLockout(const keymaster::HardwareAuthToken& /*hat*/) {
    mCb->onLockoutCleared();
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::close() {
    stopWorker();
    mClosed.store(true);
    mCb->onSessionClosed();
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::onPointerDown(int32_t, int32_t, int32_t, float, float) {
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::onPointerUp(int32_t) {
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::onUiReady() {
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::authenticateWithContext(
        int64_t operationId, const common::OperationContext& /*context*/,
        std::shared_ptr<common::ICancellationSignal>* out) {
    return authenticate(operationId, out);
}

ndk::ScopedAStatus Session::enrollWithContext(const keymaster::HardwareAuthToken& hat,
                                              const common::OperationContext& /*context*/,
                                              std::shared_ptr<common::ICancellationSignal>* out) {
    return enroll(hat, out);
}

ndk::ScopedAStatus Session::detectInteractionWithContext(
        const common::OperationContext& /*context*/,
        std::shared_ptr<common::ICancellationSignal>* out) {
    return detectInteraction(out);
}

ndk::ScopedAStatus Session::onPointerDownWithContext(const PointerContext&) {
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::onPointerUpWithContext(const PointerContext&) {
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::onContextChanged(const common::OperationContext&) {
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::onPointerCancelWithContext(const PointerContext&) {
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::setIgnoreDisplayTouches(bool) {
    return ndk::ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::biometrics::fingerprint
