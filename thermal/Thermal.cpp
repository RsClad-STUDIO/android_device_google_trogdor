/*
 * Copyright (C) 2027 The RsClad-STUDIO Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "thermal_service_trogdor"

#include "Thermal.h"

#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/strings.h>

#include <algorithm>
#include <chrono>
#include <iterator>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <dirent.h>
#include <limits>
#include <map>
#include <string>
#include <thread>
#include <utility>

namespace aidl::android::hardware::thermal::impl::trogdor {
namespace {

constexpr const char* kThermalRoot = "/sys/class/thermal";
constexpr size_t kSeverityCount = 7;
constexpr auto kPollInterval = std::chrono::seconds(1);

struct SensorConfig {
    std::string name;
    TemperatureType type;
    std::string zone;
    std::array<float, kSeverityCount> hot;
};

struct CoolingConfig {
    std::string name;
    CoolingType type;
};

float NaN() {
    return std::numeric_limits<float>::quiet_NaN();
}

const std::vector<SensorConfig>& Sensors() {
    static const std::vector<SensorConfig> sensors = [] {
        std::vector<SensorConfig> result;
        for (int i = 0; i < 10; ++i) {
            std::array<float, kSeverityCount> thresholds;
            thresholds.fill(NaN());
            // SC7180 CPU DTS trips: 90/95 C passive, 110 C critical.
            // Map the two passive trip levels to MODERATE/SEVERE and the
            // critical shutdown trip to SHUTDOWN in the AIDL severity array.
            thresholds[2] = 90.0f;
            thresholds[3] = 95.0f;
            thresholds[6] = 110.0f;
            result.push_back({"cpu" + std::to_string(i), TemperatureType::CPU,
                              "cpu" + std::to_string(i) + "-thermal", thresholds});
        }

        for (int i = 0; i < 2; ++i) {
            std::array<float, kSeverityCount> thresholds;
            thresholds.fill(NaN());
            // SC7180 GPU DTS trips: 95 C passive, 110 C critical.
            thresholds[2] = 95.0f;
            thresholds[6] = 110.0f;
            result.push_back({"gpuss" + std::to_string(i), TemperatureType::GPU,
                              "gpuss" + std::to_string(i) + "-thermal", thresholds});
        }

        std::array<float, kSeverityCount> skinThresholds;
        skinThresholds.fill(NaN());
        // Homestar skin trips from sc7180-trogdor-homestar.dtsi:
        // 55/58 C passive and 73 C critical.
        skinThresholds[2] = 55.0f;
        skinThresholds[3] = 58.0f;
        skinThresholds[6] = 73.0f;
        result.push_back({"skin", TemperatureType::SKIN, "skin-temp-thermal", skinThresholds});

        std::array<float, kSeverityCount> unavailable;
        unavailable.fill(NaN());
        result.push_back({"battery", TemperatureType::BATTERY, "", unavailable});
        return result;
    }();
    return sensors;
}

const std::vector<CoolingConfig>& CoolingDevices() {
    static const std::vector<CoolingConfig> devices = {
            {"cpufreq-cpu0", CoolingType::CPU},
            {"cpufreq-cpu6", CoolingType::CPU},
            {"devfreq-5000000.gpu", CoolingType::GPU},
    };
    return devices;
}

bool ReadString(const std::string& path, std::string* value) {
    if (!android::base::ReadFileToString(path, value)) {
        return false;
    }
    *value = android::base::Trim(*value);
    return true;
}

bool ReadInt(const std::string& path, int64_t* value) {
    std::string text;
    if (!ReadString(path, &text) || text.empty()) {
        return false;
    }

    char* end = nullptr;
    errno = 0;
    const long long parsed = std::strtoll(text.c_str(), &end, 10);
    if (errno != 0 || end == text.c_str() || *end != '\0') {
        return false;
    }
    *value = parsed;
    return true;
}

std::map<std::string, std::string> FindThermalZones() {
    std::map<std::string, std::string> zones;
    DIR* dir = opendir(kThermalRoot);
    if (dir == nullptr) {
        return zones;
    }

    std::vector<std::string> entries;
    while (dirent* entry = readdir(dir)) {
        const std::string name(entry->d_name);
        if (name.rfind("thermal_zone", 0) == 0) {
            entries.push_back(name);
        }
    }
    closedir(dir);
    std::sort(entries.begin(), entries.end());

    for (const auto& entry : entries) {
        const std::string zone = std::string(kThermalRoot) + "/" + entry;
        std::string type;
        if (ReadString(zone + "/type", &type)) {
            zones.emplace(type, zone);
        }
    }
    return zones;
}

bool ReadSensorValue(const SensorConfig& sensor,
                     const std::map<std::string, std::string>& zones, float* value) {
    if (sensor.type == TemperatureType::BATTERY) {
        int64_t raw = 0;
        if (!ReadInt("/sys/class/power_supply/battery/temp", &raw)) {
            return false;
        }
        // Linux power_supply temperature is reported in 0.1 degree Celsius.
        *value = static_cast<float>(raw) / 10.0f;
        return true;
    }

    const auto zone = zones.find(sensor.zone);
    if (zone == zones.end()) {
        return false;
    }

    int64_t raw = 0;
    if (!ReadInt(zone->second + "/temp", &raw)) {
        return false;
    }
    // Linux thermal-zone temperatures are reported in millidegrees Celsius.
    *value = static_cast<float>(raw) / 1000.0f;
    return true;
}

Temperature MakeTemperature(const SensorConfig& sensor,
                            const std::map<std::string, std::string>& zones) {
    float value = NaN();
    ReadSensorValue(sensor, zones, &value);

    ThrottlingSeverity status = ThrottlingSeverity::NONE;
    if (std::isfinite(value)) {
        for (size_t i = 1; i < sensor.hot.size(); ++i) {
            if (std::isfinite(sensor.hot[i]) && value >= sensor.hot[i]) {
                status = static_cast<ThrottlingSeverity>(i);
            }
        }
    }

    return Temperature{
            .type = sensor.type,
            .name = sensor.name,
            .value = value,
            .throttlingStatus = status,
    };
}

TemperatureThreshold MakeThreshold(const SensorConfig& sensor) {
    return TemperatureThreshold{
            .type = sensor.type,
            .name = sensor.name,
            .hotThrottlingThresholds =
                    std::vector<float>(sensor.hot.begin(), sensor.hot.end()),
            .coldThrottlingThresholds = std::vector<float>(kSeverityCount, NaN()),
    };
}

std::map<std::string, std::string> FindCoolingDevices() {
    std::map<std::string, std::string> devices;
    DIR* dir = opendir(kThermalRoot);
    if (dir == nullptr) {
        return devices;
    }

    std::vector<std::string> entries;
    while (dirent* entry = readdir(dir)) {
        const std::string name(entry->d_name);
        if (name.rfind("cooling_device", 0) == 0) {
            entries.push_back(name);
        }
    }
    closedir(dir);
    std::sort(entries.begin(), entries.end());

    for (const auto& entry : entries) {
        const std::string device = std::string(kThermalRoot) + "/" + entry;
        std::string type;
        if (ReadString(device + "/type", &type)) {
            devices.emplace(type, device);
        }
    }
    return devices;
}

CoolingDevice MakeCoolingDevice(const CoolingConfig& config,
                                const std::map<std::string, std::string>& devices) {
    long value = 0;
    const auto path = devices.find(config.name);
    if (path != devices.end()) {
        int64_t state = 0;
        if (ReadInt(path->second + "/cur_state", &state) && state >= 0) {
            value = static_cast<long>(state);
        }
    }

    return CoolingDevice{
            .type = config.type,
            .name = config.name,
            .value = value,
            .powerLimitMw = 0,
            .powerMw = 0,
            .timeWindowMs = 0,
    };
}

bool InterfacesEqual(const std::shared_ptr<::ndk::ICInterface>& left,
                     const std::shared_ptr<::ndk::ICInterface>& right) {
    if (left == nullptr || right == nullptr || !left->isRemote() || !right->isRemote()) {
        return left == right;
    }
    return left->asBinder() == right->asBinder();
}

}  // namespace

Thermal::Thermal() {
    poll_thread_ = std::thread(&Thermal::pollLoop, this);
}

Thermal::~Thermal() {
    running_.store(false);
    if (poll_thread_.joinable()) {
        poll_thread_.join();
    }
}

ndk::ScopedAStatus Thermal::getCoolingDevices(std::vector<CoolingDevice>* out_devices) {
    out_devices->clear();
    const auto devices = FindCoolingDevices();
    for (const auto& config : CoolingDevices()) {
        out_devices->push_back(MakeCoolingDevice(config, devices));
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Thermal::getCoolingDevicesWithType(
        CoolingType in_type, std::vector<CoolingDevice>* out_devices) {
    std::vector<CoolingDevice> all;
    getCoolingDevices(&all);
    out_devices->clear();
    std::copy_if(all.begin(), all.end(), std::back_inserter(*out_devices),
                 [in_type](const CoolingDevice& device) { return device.type == in_type; });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Thermal::getTemperatures(std::vector<Temperature>* out_temperatures) {
    out_temperatures->clear();
    const auto zones = FindThermalZones();
    for (const auto& sensor : Sensors()) {
        out_temperatures->push_back(MakeTemperature(sensor, zones));
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Thermal::getTemperaturesWithType(
        TemperatureType in_type, std::vector<Temperature>* out_temperatures) {
    std::vector<Temperature> all;
    getTemperatures(&all);
    out_temperatures->clear();
    std::copy_if(all.begin(), all.end(), std::back_inserter(*out_temperatures),
                 [in_type](const Temperature& temperature) {
                     return temperature.type == in_type;
                 });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Thermal::getTemperatureThresholds(
        std::vector<TemperatureThreshold>* out_thresholds) {
    out_thresholds->clear();
    for (const auto& sensor : Sensors()) {
        out_thresholds->push_back(MakeThreshold(sensor));
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Thermal::getTemperatureThresholdsWithType(
        TemperatureType in_type, std::vector<TemperatureThreshold>* out_thresholds) {
    std::vector<TemperatureThreshold> all;
    getTemperatureThresholds(&all);
    out_thresholds->clear();
    std::copy_if(all.begin(), all.end(), std::back_inserter(*out_thresholds),
                 [in_type](const TemperatureThreshold& threshold) {
                     return threshold.type == in_type;
                 });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Thermal::registerThermalChangedCallback(
        const std::shared_ptr<IThermalChangedCallback>& in_callback) {
    return registerThermalChangedCallbackWithType(in_callback, TemperatureType::UNKNOWN);
}

ndk::ScopedAStatus Thermal::registerThermalChangedCallbackWithType(
        const std::shared_ptr<IThermalChangedCallback>& in_callback, TemperatureType in_type) {
    if (in_callback == nullptr) {
        return ndk::ScopedAStatus::fromExceptionCodeWithMessage(
                EX_ILLEGAL_ARGUMENT, "Invalid nullptr thermal callback");
    }

    std::lock_guard<std::mutex> lock(callback_mutex_);
    if (std::any_of(thermal_callbacks_.begin(), thermal_callbacks_.end(),
                    [&](const ThermalCallback& callback) {
                        return InterfacesEqual(callback.callback, in_callback);
                    })) {
        return ndk::ScopedAStatus::fromExceptionCodeWithMessage(
                EX_ILLEGAL_ARGUMENT, "Thermal callback already registered");
    }

    std::optional<TemperatureType> filter;
    if (in_type != TemperatureType::UNKNOWN) {
        filter = in_type;
    }
    thermal_callbacks_.push_back({in_callback, filter});
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Thermal::unregisterThermalChangedCallback(
        const std::shared_ptr<IThermalChangedCallback>& in_callback) {
    if (in_callback == nullptr) {
        return ndk::ScopedAStatus::fromExceptionCodeWithMessage(
                EX_ILLEGAL_ARGUMENT, "Invalid nullptr thermal callback");
    }

    std::lock_guard<std::mutex> lock(callback_mutex_);
    const auto old_size = thermal_callbacks_.size();
    thermal_callbacks_.erase(
            std::remove_if(thermal_callbacks_.begin(), thermal_callbacks_.end(),
                           [&](const ThermalCallback& callback) {
                               return InterfacesEqual(callback.callback, in_callback);
                           }),
            thermal_callbacks_.end());
    if (thermal_callbacks_.size() == old_size) {
        return ndk::ScopedAStatus::fromExceptionCodeWithMessage(
                EX_ILLEGAL_ARGUMENT, "Thermal callback was not registered");
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Thermal::registerCoolingDeviceChangedCallbackWithType(
        const std::shared_ptr<ICoolingDeviceChangedCallback>& in_callback, CoolingType in_type) {
    if (in_callback == nullptr) {
        return ndk::ScopedAStatus::fromExceptionCodeWithMessage(
                EX_ILLEGAL_ARGUMENT, "Invalid nullptr cooling callback");
    }

    std::lock_guard<std::mutex> lock(callback_mutex_);
    if (std::any_of(cooling_callbacks_.begin(), cooling_callbacks_.end(),
                    [&](const CoolingCallback& callback) {
                        return InterfacesEqual(callback.callback, in_callback);
                    })) {
        return ndk::ScopedAStatus::fromExceptionCodeWithMessage(
                EX_ILLEGAL_ARGUMENT, "Cooling callback already registered");
    }
    cooling_callbacks_.push_back({in_callback, in_type});
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Thermal::unregisterCoolingDeviceChangedCallback(
        const std::shared_ptr<ICoolingDeviceChangedCallback>& in_callback) {
    if (in_callback == nullptr) {
        return ndk::ScopedAStatus::fromExceptionCodeWithMessage(
                EX_ILLEGAL_ARGUMENT, "Invalid nullptr cooling callback");
    }

    std::lock_guard<std::mutex> lock(callback_mutex_);
    const auto old_size = cooling_callbacks_.size();
    cooling_callbacks_.erase(
            std::remove_if(cooling_callbacks_.begin(), cooling_callbacks_.end(),
                           [&](const CoolingCallback& callback) {
                               return InterfacesEqual(callback.callback, in_callback);
                           }),
            cooling_callbacks_.end());
    if (cooling_callbacks_.size() == old_size) {
        return ndk::ScopedAStatus::fromExceptionCodeWithMessage(
                EX_ILLEGAL_ARGUMENT, "Cooling callback was not registered");
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Thermal::forecastSkinTemperature(int32_t, float*) {
    return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

void Thermal::pollLoop() {
    std::map<std::string, ThrottlingSeverity> previous_temperatures;
    std::map<std::string, long> previous_cooling;
    bool initialized = false;

    while (running_.load()) {
        std::vector<Temperature> temperatures;
        std::vector<CoolingDevice> cooling;
        getTemperatures(&temperatures);
        getCoolingDevices(&cooling);

        if (initialized) {
            std::vector<Temperature> changed_temperatures;
            for (const auto& temperature : temperatures) {
                const auto previous = previous_temperatures.find(temperature.name);
                if (previous != previous_temperatures.end() &&
                    previous->second != temperature.throttlingStatus) {
                    changed_temperatures.push_back(temperature);
                }
            }

            std::vector<CoolingDevice> changed_cooling;
            for (const auto& device : cooling) {
                const auto previous = previous_cooling.find(device.name);
                if (previous != previous_cooling.end() && previous->second != device.value) {
                    changed_cooling.push_back(device);
                }
            }

            std::vector<ThermalCallback> thermal_callbacks;
            std::vector<CoolingCallback> cooling_callbacks;
            {
                std::lock_guard<std::mutex> lock(callback_mutex_);
                thermal_callbacks = thermal_callbacks_;
                cooling_callbacks = cooling_callbacks_;
            }

            for (const auto& temperature : changed_temperatures) {
                for (const auto& callback : thermal_callbacks) {
                    if (!callback.type.has_value() || callback.type.value() == temperature.type) {
                        const auto status = callback.callback->notifyThrottling(temperature);
                        if (!status.isOk()) {
                            LOG(WARNING) << "Thermal callback failed: " << status.getDescription();
                        }
                    }
                }
            }

            for (const auto& device : changed_cooling) {
                for (const auto& callback : cooling_callbacks) {
                    if (callback.type == device.type) {
                        const auto status = callback.callback->notifyCoolingDeviceChanged(device);
                        if (!status.isOk()) {
                            LOG(WARNING) << "Cooling callback failed: " << status.getDescription();
                        }
                    }
                }
            }
        }

        previous_temperatures.clear();
        for (const auto& temperature : temperatures) {
            previous_temperatures[temperature.name] = temperature.throttlingStatus;
        }
        previous_cooling.clear();
        for (const auto& device : cooling) {
            previous_cooling[device.name] = device.value;
        }
        initialized = true;
        std::this_thread::sleep_for(kPollInterval);
    }
}

}  // namespace aidl::android::hardware::thermal::impl::trogdor
