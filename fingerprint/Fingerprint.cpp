/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.biometrics.fingerprint-service.alioth"

#include "Fingerprint.h"

#include <aidl/android/hardware/biometrics/common/CommonProps.h>
#include <aidl/android/hardware/biometrics/common/ComponentInfo.h>
#include <aidl/android/hardware/biometrics/common/SensorStrength.h>
#include <aidl/android/hardware/biometrics/fingerprint/FingerprintSensorType.h>
#include <aidl/android/hardware/biometrics/fingerprint/SensorLocation.h>
#include <log/log.h>

namespace aidl::android::hardware::biometrics::fingerprint {

Fingerprint::Fingerprint() {
    if (!mDevice.openDevice()) {
        ALOGW("FPC TEE device not ready at startup; will retry on session use");
    }
}

ndk::ScopedAStatus Fingerprint::getSensorProps(std::vector<SensorProps>* out) {
    std::vector<common::ComponentInfo> componentInfo = {
        {"fingerprintSensor", "FPC1540", "fpcali", "00000001", ""},
        {"matchingAlgorithms", "", "", "", "fpcali-tee"},
    };

    // CONVENIENCE/WEAK allows lockscreen unlock without requiring TrustZone Keymaster HAT signing.
    common::CommonProps commonProps = {
        0 /* sensorId */,
        common::SensorStrength::WEAK,
        5 /* maxEnrollmentsPerUser */,
        componentInfo,
    };

    // POCO F3 right-side power button fingerprint sensor location (1080x2400, display local:0)
    std::vector<SensorLocation> locations = {
        {.sensorLocationX = 1080,
         .sensorLocationY = 965,
         .sensorRadius = 115,
         .display = "local:0"},
    };

    *out = {{
        commonProps,
        FingerprintSensorType::POWER_BUTTON,
        locations,
        false /* supportsNavigationGestures */,
        true /* supportsDetectInteraction */,
        false /* halHandlesDisplayTouches */,
        false /* halControlsIllumination */,
        std::nullopt /* touchDetectionParameters */,
    }};
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Fingerprint::createSession(int32_t /*sensorId*/, int32_t userId,
                                              const std::shared_ptr<ISessionCallback>& cb,
                                              std::shared_ptr<ISession>* out) {
    if (mSession && !mSession->isClosed()) {
        mSession->close();
    }
    mSession = ndk::SharedRefBase::make<Session>(&mDevice, userId, cb);
    *out = mSession;
    return ndk::ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::biometrics::fingerprint
