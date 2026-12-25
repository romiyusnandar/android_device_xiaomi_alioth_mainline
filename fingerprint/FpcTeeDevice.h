/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

namespace aidl::android::hardware::biometrics::fingerprint {

// FPC1540 QSEE TA status codes
constexpr int32_t FPC_ERROR_NONE = 0;
constexpr int32_t FPC_STATUS_ENROLL_PROGRESS = 6;
constexpr int32_t FPC_STATUS_ENROLL_LOW_COVERAGE = 7;
constexpr int32_t FPC_STATUS_ENROLL_TOO_SIMILAR = 8;
constexpr int32_t FPC_STATUS_ENROLL_LOW_QUALITY = 9;
constexpr int32_t FPC_STATUS_ENROLL_LOW_MOBILITY = 10;
constexpr int32_t FPC_STATUS_IDENTIFY_NO_MATCH = 12;

class FpcTeeDevice {
  public:
    FpcTeeDevice();
    ~FpcTeeDevice();

    bool openDevice();
    void closeDevice();
    bool isOpen() const { return mFd >= 0; }

    bool power(bool on);
    bool reset();
    bool clearIrq();
    // Returns: 1 = IRQ arrived, 0 = timeout, -1 = cancelled or error
    int waitIrq(int timeoutMs, int cancelFd);

    bool sensorInit();
    bool sensorRelease();
    bool bioInit();
    bool initHardwareAuth();
    bool authorizeEnrollment();
    bool loadEmptyDatabase();
    bool setGid(uint32_t gid);
    bool setActiveGroup();
    bool loadInstanceData();
    bool getEnrolChallenge(uint64_t* challenge);

    bool armFingerDown();
    bool armFingerUp();
    bool qualifyFingerDown(bool* present);
    bool checkFingerUp(bool* released);
    bool captureImage(int32_t* taStatus);

    bool beginEnrol();
    bool enrol(int32_t* taStatus, uint32_t* remaining);
    bool endEnrol(uint32_t* fingerId);
    bool identify(int32_t* taStatus, uint32_t* fingerId);

    bool exportDatabase(std::vector<uint8_t>* out);
    bool importDatabase(const std::vector<uint8_t>& data);

  private:
    bool exchange(uint32_t group, uint32_t sub, const void* inPayload, size_t inLen,
                  void* outPayload, size_t outLen, int32_t* taStatus);
    bool sendRaw(void* buf, uint32_t len, int32_t* taStatus);
    bool sendKmRaw(const void* req, uint32_t reqLen, void* rsp, uint32_t rspLen);
    bool transferDatabase(bool isImport, uint8_t* data, uint32_t bytes);

    int mFd = -1;
    bool mBioInitialized = false;
    bool mHwAuthInitialized = false;
    std::mutex mLock;
};

}  // namespace aidl::android::hardware::biometrics::fingerprint
