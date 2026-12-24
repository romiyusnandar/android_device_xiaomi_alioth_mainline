/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <aidl/android/hardware/biometrics/common/BnCancellationSignal.h>
#include <aidl/android/hardware/biometrics/fingerprint/BnSession.h>
#include <aidl/android/hardware/biometrics/fingerprint/ISessionCallback.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "FpcTeeDevice.h"

namespace aidl::android::hardware::biometrics::fingerprint {

class Session : public BnSession {
  public:
    Session(FpcTeeDevice* device, int32_t userId, std::shared_ptr<ISessionCallback> cb);
    ~Session() override;

    ndk::ScopedAStatus generateChallenge() override;
    ndk::ScopedAStatus revokeChallenge(int64_t challenge) override;
    ndk::ScopedAStatus enroll(const keymaster::HardwareAuthToken& hat,
                              std::shared_ptr<common::ICancellationSignal>* out) override;
    ndk::ScopedAStatus authenticate(int64_t operationId,
                                    std::shared_ptr<common::ICancellationSignal>* out) override;
    ndk::ScopedAStatus detectInteraction(
            std::shared_ptr<common::ICancellationSignal>* out) override;
    ndk::ScopedAStatus enumerateEnrollments() override;
    ndk::ScopedAStatus removeEnrollments(const std::vector<int32_t>& enrollmentIds) override;
    ndk::ScopedAStatus getAuthenticatorId() override;
    ndk::ScopedAStatus invalidateAuthenticatorId() override;
    ndk::ScopedAStatus resetLockout(const keymaster::HardwareAuthToken& hat) override;
    ndk::ScopedAStatus close() override;
    ndk::ScopedAStatus onPointerDown(int32_t pointerId, int32_t x, int32_t y, float minor,
                                     float major) override;
    ndk::ScopedAStatus onPointerUp(int32_t pointerId) override;
    ndk::ScopedAStatus onUiReady() override;
    ndk::ScopedAStatus authenticateWithContext(
            int64_t operationId, const common::OperationContext& context,
            std::shared_ptr<common::ICancellationSignal>* out) override;
    ndk::ScopedAStatus enrollWithContext(
            const keymaster::HardwareAuthToken& hat, const common::OperationContext& context,
            std::shared_ptr<common::ICancellationSignal>* out) override;
    ndk::ScopedAStatus detectInteractionWithContext(
            const common::OperationContext& context,
            std::shared_ptr<common::ICancellationSignal>* out) override;
    ndk::ScopedAStatus onPointerDownWithContext(const PointerContext& context) override;
    ndk::ScopedAStatus onPointerUpWithContext(const PointerContext& context) override;
    ndk::ScopedAStatus onContextChanged(const common::OperationContext& context) override;
    ndk::ScopedAStatus onPointerCancelWithContext(const PointerContext& context) override;
    ndk::ScopedAStatus setIgnoreDisplayTouches(bool shouldIgnore) override;

    void cancelCurrentOp();
    bool isClosed() const { return mClosed.load(); }

  private:
    class CancelSignal : public common::BnCancellationSignal {
      public:
        explicit CancelSignal(Session* session) : mSession(session) {}
        ndk::ScopedAStatus cancel() override {
            if (mSession) mSession->cancelCurrentOp();
            return ndk::ScopedAStatus::ok();
        }

      private:
        Session* mSession;
    };

    void stopWorker();
    void signalCancel();
    void drainCancel();

    bool prepareSensor();
    void shutdownSensor();
    bool waitFingerDown(int cancelFd);
    void waitFingerUp(int cancelFd);

    std::string userDir() const;
    std::string fingerPath(int32_t id) const;
    std::vector<int32_t> listEnrolledIds() const;
    int32_t allocateFingerId() const;
    bool loadFingerDb(int32_t id, std::vector<uint8_t>* out) const;
    bool saveFingerDb(int32_t id, const std::vector<uint8_t>& data) const;
    int64_t computeAuthenticatorId() const;

    void runEnroll();
    void runAuthenticate(int64_t operationId);
    void runDetectInteraction();

    FpcTeeDevice* mDevice;
    int32_t mUserId;
    std::shared_ptr<ISessionCallback> mCb;

    std::atomic<bool> mClosed{false};
    std::atomic<bool> mCancel{false};
    int mCancelPipe[2] = {-1, -1};

    std::mutex mWorkerLock;
    std::thread mWorker;
};

}  // namespace aidl::android::hardware::biometrics::fingerprint
