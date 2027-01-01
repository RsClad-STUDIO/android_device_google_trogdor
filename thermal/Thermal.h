/*
 * Copyright (C) 2027 The RsClad-STUDIO Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <aidl/android/hardware/thermal/BnThermal.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <cstdint>
#include <optional>
#include <thread>
#include <vector>

namespace aidl::android::hardware::thermal::impl::trogdor {

class Thermal final : public BnThermal {
  public:
    Thermal();
    ~Thermal() override;

    ndk::ScopedAStatus getCoolingDevices(std::vector<CoolingDevice>* out_devices) override;
    ndk::ScopedAStatus getCoolingDevicesWithType(
            CoolingType in_type, std::vector<CoolingDevice>* out_devices) override;
    ndk::ScopedAStatus getTemperatures(std::vector<Temperature>* out_temperatures) override;
    ndk::ScopedAStatus getTemperaturesWithType(
            TemperatureType in_type, std::vector<Temperature>* out_temperatures) override;
    ndk::ScopedAStatus getTemperatureThresholds(
            std::vector<TemperatureThreshold>* out_thresholds) override;
    ndk::ScopedAStatus getTemperatureThresholdsWithType(
            TemperatureType in_type, std::vector<TemperatureThreshold>* out_thresholds) override;
    ndk::ScopedAStatus registerThermalChangedCallback(
            const std::shared_ptr<IThermalChangedCallback>& in_callback) override;
    ndk::ScopedAStatus registerThermalChangedCallbackWithType(
            const std::shared_ptr<IThermalChangedCallback>& in_callback,
            TemperatureType in_type) override;
    ndk::ScopedAStatus unregisterThermalChangedCallback(
            const std::shared_ptr<IThermalChangedCallback>& in_callback) override;
    ndk::ScopedAStatus registerCoolingDeviceChangedCallbackWithType(
            const std::shared_ptr<ICoolingDeviceChangedCallback>& in_callback,
            CoolingType in_type) override;
    ndk::ScopedAStatus unregisterCoolingDeviceChangedCallback(
            const std::shared_ptr<ICoolingDeviceChangedCallback>& in_callback) override;
    ndk::ScopedAStatus forecastSkinTemperature(int32_t forecast_seconds,
                                               float* out_temperature) override;

  private:
    struct ThermalCallback {
        std::shared_ptr<IThermalChangedCallback> callback;
        std::optional<TemperatureType> type;
    };

    struct CoolingCallback {
        std::shared_ptr<ICoolingDeviceChangedCallback> callback;
        CoolingType type;
    };

    void pollLoop();

    std::atomic<bool> running_{true};
    std::thread poll_thread_;
    std::mutex callback_mutex_;
    std::vector<ThermalCallback> thermal_callbacks_;
    std::vector<CoolingCallback> cooling_callbacks_;
};

}  // namespace aidl::android::hardware::thermal::impl::trogdor
