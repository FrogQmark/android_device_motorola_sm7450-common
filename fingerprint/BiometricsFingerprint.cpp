/*
 * Copyright (C) 2017 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "BiometricsFingerprint.h"

#include <android-base/file.h>
#include <android-base/logging.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <chrono>
#include <thread>

#include <display/drm/sde_drm.h>

#define NOTIFY_FINGER_UP IMotFodEventType::FINGER_UP
#define NOTIFY_FINGER_DOWN IMotFodEventType::FINGER_DOWN

namespace {
constexpr auto kPollInterval = std::chrono::milliseconds(2);
constexpr auto kSettleAfterOn = std::chrono::milliseconds(10);
constexpr auto kMaxPanelWait = std::chrono::milliseconds(600);
constexpr const char* kBlPowerPath = "/sys/class/backlight/panel0-backlight/bl_power";
constexpr const char* kDpmsPath = "/sys/class/drm/card0-DSI-1/dpms";

int readSysfsBuf(int& cachedFd, const char* path, char* buf, size_t cap) {
    if (cachedFd < 0) {
        cachedFd = open(path, O_RDONLY | O_CLOEXEC);
        if (cachedFd < 0) {
            return -1;
        }
    }
    ssize_t n = pread(cachedFd, buf, cap - 1, 0);
    if (n <= 0) {
        return -1;
    }
    buf[n] = '\0';
    return static_cast<int>(n);
}
}  // namespace

enum HBM_STATE { OFF = 0, ON = 2 };

void setHbmState(int state) {
    struct panel_param_info param_info;
    int32_t node = open("/dev/dri/card0", O_RDWR);
    int32_t ret = 0;

    if (node < 0) {
        LOG(ERROR) << "Failed to get card0!";
        return;
    }

    param_info.param_idx = PARAM_HBM;
    param_info.value = state;

    ret = ioctl(node, DRM_IOCTL_SET_PANEL_FEATURE, &param_info);
    if (ret < 0) {
        LOG(ERROR) << "IOCTL call failed with ret = " << ret;
    } else {
        LOG(INFO) << "HBM state set successfully. New state: " << state;
    }

    close(node);
}

namespace android {
namespace hardware {
namespace biometrics {
namespace fingerprint {
namespace V2_3 {
namespace implementation {

bool BiometricsFingerprint::isPanelLit() {
    char buf[16];
    if (readSysfsBuf(mFdBlPower, kBlPowerPath, buf, sizeof(buf)) <= 0) {
        return true;  // Fail-open
    }
    if (buf[0] != '0') {
        return false;
    }
    if (readSysfsBuf(mFdDpms, kDpmsPath, buf, sizeof(buf)) <= 0) {
        return true;  // Fail-open
    }
    return buf[0] == 'O' && buf[1] == 'n';
}

void BiometricsFingerprint::fodSyncWorkerLoop() {
    while (true) {
        uint64_t mySeq = 0;
        {
            std::unique_lock<std::mutex> syncLock(mFodSyncMutex);
            mFodSyncCv.wait(syncLock, [this]() { return mFodWorkerStop.load() || mFodPending; });
            if (mFodWorkerStop.load()) {
                return;
            }
            mySeq = mFodSeq.load();
        }

        const auto tStart = std::chrono::steady_clock::now();
        bool lit = false;
        bool timedOut = false;
        bool canceled = false;

        while (true) {
            if (mFodWorkerStop.load() || mFodSeq.load() != mySeq) {
                canceled = true;
                break;
            }
            if (isPanelLit()) {
                lit = true;
                break;
            }
            if (std::chrono::steady_clock::now() - tStart >= kMaxPanelWait) {
                timedOut = true;
                break;
            }
            std::this_thread::sleep_for(kPollInterval);
        }

        if (canceled) {
            continue;
        }

        if (lit) {
            std::this_thread::sleep_for(kSettleAfterOn);
            if (mFodWorkerStop.load() || mFodSeq.load() != mySeq) {
                continue;
            }
        }

        // Lock order invariant: always mSetHbmFodMutex BEFORE mFodSyncMutex.
        std::lock_guard<std::mutex> lock(mSetHbmFodMutex);
        bool valid = false;
        {
            std::lock_guard<std::mutex> syncLock(mFodSyncMutex);
            valid = mFodPending && (mFodSeq.load() == mySeq) && hbmFodEnabled;
            if (valid) {
                mFodPending = false;
                mFodDownSent = true;
            }
        }

        if (valid) {
            const auto waitedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                      std::chrono::steady_clock::now() - tStart)
                                      .count();
            if (timedOut) {
                LOG(WARNING) << "FodSync: panel wait timeout (" << waitedMs << "ms, seq=" << mySeq
                             << "); firing NOTIFY_FINGER_DOWN";
            } else {
                LOG(INFO) << "FodSync: panel lit+settled in " << waitedMs << "ms (seq=" << mySeq
                          << "); firing NOTIFY_FINGER_DOWN";
            }
            setHbmState(ON);
            if (mMotoFingerprint == nullptr) {
                mMotoFingerprint = IMotoFingerPrint::getService();
            }
            if (mMotoFingerprint != nullptr) {
                LOG(INFO) << "Sending NOTIFY_FINGER_DOWN to mMotoFingerprint";
                mMotoFingerprint->sendFodEvent(
                    NOTIFY_FINGER_DOWN, {},
                    [](IMotFodEventResult, const hidl_vec<signed char> &) {});
            } else {
                LOG(WARNING) << "mMotoFingerprint service is null when sending NOTIFY_FINGER_DOWN";
            }
        }
    }
}

void BiometricsFingerprint::disableHighBrightFod() {
    std::lock_guard<std::mutex> lock(mSetHbmFodMutex);

    if (!hbmFodEnabled)
        return;

    bool wasSent = false;
    uint64_t seq = 0;
    {
        std::lock_guard<std::mutex> syncLock(mFodSyncMutex);
        seq = ++mFodSeq;
        mFodPending = false;
        wasSent = mFodDownSent;
        mFodDownSent = false;
    }

    if (wasSent) {
        if (mMotoFingerprint == nullptr) {
            mMotoFingerprint = IMotoFingerPrint::getService();
        }

        if (mMotoFingerprint != nullptr) {
            LOG(INFO) << "Sending NOTIFY_FINGER_UP to mMotoFingerprint";
            mMotoFingerprint->sendFodEvent(
                NOTIFY_FINGER_UP, {}, [](IMotFodEventResult, const hidl_vec<signed char> &) {});
        } else {
            LOG(WARNING) << "mMotoFingerprint service is null when sending NOTIFY_FINGER_UP";
        }
        setHbmState(OFF);
    } else {
        LOG(INFO) << "FodSync: canceled deferred NOTIFY_FINGER_DOWN on finger-up (seq=" << seq
                  << ")";
    }

    hbmFodEnabled = false;
}

void BiometricsFingerprint::enableHighBrightFod() {
    std::lock_guard<std::mutex> lock(mSetHbmFodMutex);

    if (hbmFodEnabled)
        return;

    bool runSync = true;
    uint64_t seq = 0;
    {
        std::lock_guard<std::mutex> syncLock(mFodSyncMutex);
        seq = ++mFodSeq;
        if (isPanelLit()) {
            mFodPending = false;
            mFodDownSent = true;
            runSync = true;
        } else {
            if (!mFodWorkerStarted) {
                mFodWorkerStarted = true;
                mFodWorkerThread = std::thread(&BiometricsFingerprint::fodSyncWorkerLoop, this);
            }
            mFodPending = true;
            mFodDownSent = false;
            runSync = false;
            mFodSyncCv.notify_one();
        }
    }

    hbmFodEnabled = true;

    if (!runSync) {
        LOG(INFO) << "FodSync: panel off at onFingerDown; deferred NOTIFY_FINGER_DOWN (seq="
                  << seq << ")";
        return;
    }

    setHbmState(ON);
    if (mMotoFingerprint == nullptr) {
        mMotoFingerprint = IMotoFingerPrint::getService();
    }

    if (mMotoFingerprint != nullptr) {
        LOG(INFO) << "Sending NOTIFY_FINGER_DOWN to mMotoFingerprint";
        mMotoFingerprint->sendFodEvent(NOTIFY_FINGER_DOWN, {},
                                       [](IMotFodEventResult, const hidl_vec<signed char> &) {});
    } else {
        LOG(WARNING) << "mMotoFingerprint service is null when sending NOTIFY_FINGER_DOWN";
    }
}

FingerprintClientCallbackProxy::FingerprintClientCallbackProxy(
    sp<BiometricsFingerprint> parent,
    sp<IBiometricsFingerprintClientCallback> clientCallback)
    : mParent(parent), mClientCallback(clientCallback) {}

Return<void> FingerprintClientCallbackProxy::onEnrollResult(uint64_t deviceId, uint32_t fingerId,
                                                            uint32_t groupId, uint32_t remaining) {
    if (mParent != nullptr) {
        mParent->disableHighBrightFod();
    }
    if (mClientCallback != nullptr) {
        return mClientCallback->onEnrollResult(deviceId, fingerId, groupId, remaining);
    }
    return Void();
}

Return<void> FingerprintClientCallbackProxy::onAcquired(uint64_t deviceId,
                                                        FingerprintAcquiredInfo acquiredInfo,
                                                        int32_t vendorCode) {
    if (acquiredInfo == FingerprintAcquiredInfo::ACQUIRED_GOOD && mParent != nullptr) {
        mParent->disableHighBrightFod();
    }
    if (mClientCallback != nullptr) {
        return mClientCallback->onAcquired(deviceId, acquiredInfo, vendorCode);
    }
    return Void();
}

Return<void> FingerprintClientCallbackProxy::onAuthenticated(uint64_t deviceId, uint32_t fingerId,
                                                             uint32_t groupId,
                                                             const hidl_vec<uint8_t> &token) {
    if (mParent != nullptr) {
        mParent->disableHighBrightFod();
    }
    if (mClientCallback != nullptr) {
        return mClientCallback->onAuthenticated(deviceId, fingerId, groupId, token);
    }
    return Void();
}

Return<void> FingerprintClientCallbackProxy::onError(uint64_t deviceId, FingerprintError error,
                                                     int32_t vendorCode) {
    if (mParent != nullptr) {
        mParent->disableHighBrightFod();
    }
    if (mClientCallback != nullptr) {
        return mClientCallback->onError(deviceId, error, vendorCode);
    }
    return Void();
}

Return<void> FingerprintClientCallbackProxy::onRemoved(uint64_t deviceId, uint32_t fingerId,
                                                       uint32_t groupId, uint32_t remaining) {
    if (mClientCallback != nullptr) {
        return mClientCallback->onRemoved(deviceId, fingerId, groupId, remaining);
    }
    return Void();
}

Return<void> FingerprintClientCallbackProxy::onEnumerate(uint64_t deviceId, uint32_t fingerId,
                                                         uint32_t groupId, uint32_t remaining) {
    if (mClientCallback != nullptr) {
        return mClientCallback->onEnumerate(deviceId, fingerId, groupId, remaining);
    }
    return Void();
}

BiometricsFingerprint::BiometricsFingerprint() {
    biometrics_2_1_service = IBiometricsFingerprint_2_1::getService();
    mMotoFingerprint = IMotoFingerPrint::getService();

    hbmFodEnabled = false;
}

BiometricsFingerprint::~BiometricsFingerprint() {
    {
        std::lock_guard<std::mutex> syncLock(mFodSyncMutex);
        mFodWorkerStop.store(true);
    }
    mFodSyncCv.notify_all();
    if (mFodWorkerThread.joinable()) {
        mFodWorkerThread.join();
    }
    if (mFdBlPower >= 0) {
        close(mFdBlPower);
        mFdBlPower = -1;
    }
    if (mFdDpms >= 0) {
        close(mFdDpms);
        mFdDpms = -1;
    }
}

Return<uint64_t> BiometricsFingerprint::setNotify(
    const sp<IBiometricsFingerprintClientCallback> &clientCallback) {
    if (!biometrics_2_1_service) {
        biometrics_2_1_service = IBiometricsFingerprint_2_1::getService();
        if (!biometrics_2_1_service) return 0;
    }
    mProxyCallback = new FingerprintClientCallbackProxy(this, clientCallback);
    return biometrics_2_1_service->setNotify(mProxyCallback);
}

Return<uint64_t> BiometricsFingerprint::preEnroll() {
    if (!biometrics_2_1_service) {
        biometrics_2_1_service = IBiometricsFingerprint_2_1::getService();
        if (!biometrics_2_1_service) return 0;
    }
    return biometrics_2_1_service->preEnroll();
}

Return<RequestStatus> BiometricsFingerprint::enroll(const hidl_array<uint8_t, 69> &hat,
                                                    uint32_t gid, uint32_t timeoutSec) {
    if (!biometrics_2_1_service) {
        biometrics_2_1_service = IBiometricsFingerprint_2_1::getService();
        if (!biometrics_2_1_service) return RequestStatus::SYS_EINVAL;
    }
    return biometrics_2_1_service->enroll(hat, gid, timeoutSec);
}

Return<RequestStatus> BiometricsFingerprint::postEnroll() {
    if (!biometrics_2_1_service) {
        biometrics_2_1_service = IBiometricsFingerprint_2_1::getService();
        if (!biometrics_2_1_service) return RequestStatus::SYS_EINVAL;
    }
    return biometrics_2_1_service->postEnroll();
}

Return<uint64_t> BiometricsFingerprint::getAuthenticatorId() {
    if (!biometrics_2_1_service) {
        biometrics_2_1_service = IBiometricsFingerprint_2_1::getService();
        if (!biometrics_2_1_service) return 0;
    }
    return biometrics_2_1_service->getAuthenticatorId();
}

Return<RequestStatus> BiometricsFingerprint::cancel() {
    if (!biometrics_2_1_service) {
        biometrics_2_1_service = IBiometricsFingerprint_2_1::getService();
        if (!biometrics_2_1_service) return RequestStatus::SYS_EINVAL;
    }
    auto ret = biometrics_2_1_service->cancel();
    BiometricsFingerprint::onFingerUp();
    return ret;
}

Return<RequestStatus> BiometricsFingerprint::enumerate() {
    if (!biometrics_2_1_service) {
        biometrics_2_1_service = IBiometricsFingerprint_2_1::getService();
        if (!biometrics_2_1_service) return RequestStatus::SYS_EINVAL;
    }
    return biometrics_2_1_service->enumerate();
}

Return<RequestStatus> BiometricsFingerprint::remove(uint32_t gid, uint32_t fid) {
    if (!biometrics_2_1_service) {
        biometrics_2_1_service = IBiometricsFingerprint_2_1::getService();
        if (!biometrics_2_1_service) return RequestStatus::SYS_EINVAL;
    }
    return biometrics_2_1_service->remove(gid, fid);
}

Return<RequestStatus> BiometricsFingerprint::setActiveGroup(uint32_t gid,
                                                            const hidl_string &storePath) {
    if (!biometrics_2_1_service) {
        biometrics_2_1_service = IBiometricsFingerprint_2_1::getService();
        if (!biometrics_2_1_service) return RequestStatus::SYS_EINVAL;
    }
    return biometrics_2_1_service->setActiveGroup(gid, storePath);
}

Return<RequestStatus> BiometricsFingerprint::authenticate(uint64_t operationId, uint32_t gid) {
    if (!biometrics_2_1_service) {
        biometrics_2_1_service = IBiometricsFingerprint_2_1::getService();
        if (!biometrics_2_1_service) return RequestStatus::SYS_EINVAL;
    }
    auto ret = biometrics_2_1_service->authenticate(operationId, gid);
    BiometricsFingerprint::onFingerUp();
    return ret;
}

Return<bool> BiometricsFingerprint::isUdfps(uint32_t) {
    return true;
}

Return<void> BiometricsFingerprint::onFingerDown(uint32_t, uint32_t, float, float) {
    BiometricsFingerprint::enableHighBrightFod();
    return Void();
}

Return<void> BiometricsFingerprint::onFingerUp() {
    BiometricsFingerprint::disableHighBrightFod();
    return Void();
}

}  // namespace implementation
}  // namespace V2_3
}  // namespace fingerprint
}  // namespace biometrics
}  // namespace hardware
}  // namespace android
