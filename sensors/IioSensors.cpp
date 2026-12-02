/*
 * Copyright (C) 2026 The LineageOS Project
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

#define LOG_TAG "sensors-pc"

#include "IioSensors.h"

#include <android-base/file.h>
#include <android-base/parsedouble.h>
#include <android-base/properties.h>
#include <android-base/strings.h>
#include <log/log.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>

namespace aidl::android::hardware::sensors {

namespace {

using EventPayload = Sensor::EventPayload;
using SensorInfo = Sensor::SensorInfo;

constexpr const char* kIioDevices = "/sys/bus/iio/devices";
constexpr float kStandardGravity = 9.80665f;
constexpr int32_t kMaxDelayUs = 1000 * 1000;

std::optional<double> readNumber(const std::string& path) {
    std::string text;
    if (!::android::base::ReadFileToString(path, &text)) return std::nullopt;
    double value;
    if (!::android::base::ParseDouble(::android::base::Trim(text), &value)) return std::nullopt;
    return value;
}

std::string readName(const std::string& dir) {
    std::string name;
    ::android::base::ReadFileToString(dir + "/name", &name);
    return ::android::base::Trim(name);
}

/** One IIO channel: its value is (raw + offset) * scale, or a processed input as it is. */
struct Channel {
    std::string path;
    double scale = 1;
    double offset = 0;

    std::optional<double> read() const {
        auto raw = readNumber(path);
        if (!raw) return std::nullopt;
        return (*raw + offset) * scale;
    }
};

/** The channel's own scale and offset first (in_accel_x_scale), then the type's (in_accel_scale). */
std::optional<Channel> findChannel(const std::string& dir, const std::string& type,
                                   const std::string& axis) {
    std::string name = axis.empty() ? type : type + "_" + axis;
    std::string base = dir + "/in_" + name;
    std::string typeBase = dir + "/in_" + type;
    if (auto input = readNumber(base + "_input")) return Channel{base + "_input"};
    if (!readNumber(base + "_raw")) return std::nullopt;
    Channel channel{base + "_raw"};
    channel.scale = readNumber(base + "_scale").value_or(readNumber(typeBase + "_scale").value_or(1));
    channel.offset =
            readNumber(base + "_offset").value_or(readNumber(typeBase + "_offset").value_or(0));
    return channel;
}

using Matrix = std::array<float, 9>;
constexpr Matrix kIdentity = {1, 0, 0, 0, 1, 0, 0, 0, 1};

// Overrides the accelerometer's mount matrix, for PCs whose driver or ACPI tables give none or a
// wrong one (e.g. "0, 1, 0; 1, 0, 0; 0, 0, 1" swaps x and y).
constexpr const char* kMountMatrixProperty = "persist.vendor.pc.sensors.accel_mount_matrix";

/** A mount matrix written "x1, y1, z1; x2, y2, z2; x3, y3, z3", if the text is one. */
std::optional<Matrix> parseMountMatrix(const std::string& text) {
    Matrix matrix;
    size_t i = 0;
    for (const auto& row : ::android::base::Split(::android::base::Trim(text), ";")) {
        for (const auto& cell : ::android::base::Split(row, ",")) {
            double value;
            // ParseDouble also takes "nan" and "inf", which SensorService must not get.
            if (i >= matrix.size() ||
                !::android::base::ParseDouble(::android::base::Trim(cell), &value) ||
                !std::isfinite(value)) {
                return std::nullopt;
            }
            matrix[i++] = static_cast<float>(value);
        }
    }
    if (i != matrix.size()) return std::nullopt;
    return matrix;
}

/** The mount matrix the property sets, else the one the driver or ACPI gives, else identity. */
Matrix readMountMatrix(const std::string& dir) {
    std::string text = ::android::base::GetProperty(kMountMatrixProperty, "");
    if (!text.empty()) {
        if (auto matrix = parseMountMatrix(text)) {
            ALOGI("%s: mount matrix from %s: %s", dir.c_str(), kMountMatrixProperty, text.c_str());
            return *matrix;
        }
        ALOGW("ignoring %s: not a 3x3 matrix of finite numbers: %s", kMountMatrixProperty,
              text.c_str());
    }
    for (const char* file : {"/in_accel_mount_matrix", "/mount_matrix"}) {
        if (!::android::base::ReadFileToString(dir + file, &text)) continue;
        if (auto matrix = parseMountMatrix(text)) return *matrix;
    }
    return kIdentity;
}

void fillInfo(SensorInfo& info, int32_t handle, Sensor::SensorType type, const std::string& name) {
    info.sensorHandle = handle;
    info.name = name;
    info.vendor = "Linux IIO";
    info.version = 1;
    info.type = type;
    info.typeAsString = "";
    info.power = 0.1f;  // mA
    info.maxDelayUs = kMaxDelayUs;
    info.fifoReservedEventCount = 0;
    info.fifoMaxEventCount = 0;
    info.requiredPermission = "";
}

class IioAccelerometer : public Sensor {
  public:
    IioAccelerometer(int32_t handle, ISensorsEventCallback* callback, const std::string& iioName,
                     std::array<Channel, 3> axes, Matrix mount)
        : Sensor(callback), mAxes(std::move(axes)), mMount(mount) {
        fillInfo(mSensorInfo, handle, SensorType::ACCELEROMETER, "Accelerometer (" + iioName + ")");
        mSensorInfo.maxRange = 4 * kStandardGravity;
        mSensorInfo.resolution = static_cast<float>(mAxes[0].scale);
        // HID sensor hubs answer each read with a report of their own: 20 reads a second is plenty
        // for the screen's rotation and keeps the hub quiet.
        mSensorInfo.minDelayUs = 50 * 1000;
        mSensorInfo.flags = 0;
    }

  protected:
    void readEventPayload(EventPayload& payload) override {
        std::array<float, 3> in = mLast;
        for (size_t i = 0; i < in.size(); i++) {
            if (auto value = mAxes[i].read()) in[i] = static_cast<float>(*value);
        }
        // IIO reports the gravity vector (an upright tablet reads -g on y), Android the force that
        // holds the device up (+g on y): the axes are the same, the sign is the opposite.
        std::array<float, 3> out;
        for (size_t row = 0; row < 3; row++) {
            out[row] = -(mMount[row * 3] * in[0] + mMount[row * 3 + 1] * in[1] +
                         mMount[row * 3 + 2] * in[2]);
        }
        mLast = in;
        payload.set<EventPayload::Tag::vec3>(EventPayload::Vec3{
                .x = out[0],
                .y = out[1],
                .z = out[2],
                .status = SensorStatus::ACCURACY_HIGH,
        });
    }

  private:
    std::array<Channel, 3> mAxes;
    Matrix mMount;
    std::array<float, 3> mLast = {0, 0, 0};
};

class IioLight : public OnChangeSensor {
  public:
    IioLight(int32_t handle, ISensorsEventCallback* callback, const std::string& iioName,
             Channel channel)
        : OnChangeSensor(callback), mChannel(std::move(channel)) {
        fillInfo(mSensorInfo, handle, SensorType::LIGHT, "Light (" + iioName + ")");
        mSensorInfo.maxRange = 100000.0f;
        mSensorInfo.resolution = 1.0f;
        mSensorInfo.minDelayUs = 200 * 1000;
        mSensorInfo.flags = static_cast<uint32_t>(SensorInfo::SENSOR_FLAG_BITS_ON_CHANGE_MODE);
    }

  protected:
    void readEventPayload(EventPayload& payload) override {
        if (auto lux = mChannel.read()) mLast = static_cast<float>(std::max(0.0, *lux));
        payload.set<EventPayload::Tag::scalar>(mLast);
    }

  private:
    Channel mChannel;
    float mLast = 0;
};

class AppleSmcLight : public OnChangeSensor {
  public:
    static constexpr const char* kLightPath = "/sys/devices/platform/applesmc.768/light";

    AppleSmcLight(int32_t handle, ISensorsEventCallback* callback, std::string path)
        : OnChangeSensor(callback), mPath(std::move(path)) {
        fillInfo(mSensorInfo, handle, SensorType::LIGHT, "Light (Apple SMC)");
        mSensorInfo.vendor = "Apple SMC";
        mSensorInfo.maxRange = 10000.0f;
        mSensorInfo.resolution = 1.0f;
        mSensorInfo.minDelayUs = 250 * 1000;
        mSensorInfo.flags = static_cast<uint32_t>(SensorInfo::SENSOR_FLAG_BITS_ON_CHANGE_MODE);
    }

    static std::optional<float> readLux(const std::string& path) {
        std::string text;
        if (!::android::base::ReadFileToString(path, &text)) return std::nullopt;
        int left = 0, right = 0;
        if (std::sscanf(::android::base::Trim(text).c_str(), "(%d,%d)", &left, &right) < 1) {
            return std::nullopt;
        }
        int raw = std::max(0, std::max(left, right));
        return static_cast<float>(raw * 6);
    }

  protected:
    void readEventPayload(EventPayload& payload) override {
        if (auto lux = readLux(mPath)) mLast = *lux;
        payload.set<EventPayload::Tag::scalar>(mLast);
    }

  private:
    std::string mPath;
    float mLast = 0;
};

using NextHandle = std::function<int32_t()>;
using Factory = std::function<std::shared_ptr<Sensor>(const std::string& dir, const std::string& name,
                                                      const NextHandle&, ISensorsEventCallback*)>;

// A factory takes a handle only for a sensor it makes, so handles stay 1, 2, 3...
std::shared_ptr<Sensor> makeAccelerometer(const std::string& dir, const std::string& name,
                                          const NextHandle& nextHandle,
                                          ISensorsEventCallback* callback) {
    auto x = findChannel(dir, "accel", "x");
    auto y = findChannel(dir, "accel", "y");
    auto z = findChannel(dir, "accel", "z");
    if (!x || !y || !z) return nullptr;
    return std::make_shared<IioAccelerometer>(nextHandle(), callback, name,
                                              std::array<Channel, 3>{*x, *y, *z},
                                              readMountMatrix(dir));
}

std::shared_ptr<Sensor> makeLight(const std::string& dir, const std::string& name,
                                  const NextHandle& nextHandle, ISensorsEventCallback* callback) {
    auto channel = findChannel(dir, "illuminance", "");
    if (!channel) return nullptr;
    return std::make_shared<IioLight>(nextHandle(), callback, name, *channel);
}

// One entry per kind of sensor: a device that has its channels gets one.
const std::array<std::pair<const char*, Factory>, 2> kFactories = {{
        {"accelerometer", makeAccelerometer},
        {"light", makeLight},
}};

}  // namespace

std::vector<std::shared_ptr<Sensor>> makeIioSensors(const std::function<int32_t()>& nextHandle,
                                                    ISensorsEventCallback* callback) {
    std::vector<std::shared_ptr<Sensor>> sensors;
    bool hasLight = false;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(kIioDevices, error)) {
        std::string dir = entry.path().string();
        if (entry.path().filename().string().rfind("iio:device", 0) != 0) continue;
        std::string name = readName(dir);
        for (const auto& [kind, factory] : kFactories) {
            auto sensor = factory(dir, name, nextHandle, callback);
            if (!sensor) continue;
            if (std::string(kind) == "light") hasLight = true;
            sensors.push_back(std::move(sensor));
            ALOGI("%s: %s (%s)", dir.c_str(), kind, name.c_str());
        }
    }
    if (!hasLight && AppleSmcLight::readLux(AppleSmcLight::kLightPath)) {
        sensors.push_back(std::make_shared<AppleSmcLight>(
                nextHandle(), callback, AppleSmcLight::kLightPath));
        ALOGI("%s: light (applesmc)", AppleSmcLight::kLightPath);
    }
    if (sensors.empty()) ALOGI("no IIO accelerometer or light sensor");
    return sensors;
}

}  // namespace aidl::android::hardware::sensors
