#include "FanCurve.h"

#include <algorithm>
#include <array>

#include <android-base/logging.h>
#include <android-base/parseint.h>

#include "Sysfs.h"

namespace pc::power {
namespace {

constexpr char kHwmon[] = "/sys/class/hwmon";
constexpr char kCurveDriver[] = "asus_custom_fan_curve";
constexpr char kAppleSmcDriver[] = "applesmc";
constexpr int kPoints = 8;
// asus-wmi: 1 runs the custom curve, 2 puts the firmware's curve of the current profile back.
constexpr char kCustom[] = "1";
constexpr char kFirmware[] = "2";
// applesmc: keep fanN_manual=0 so Apple's SMC hardware thermal loop always ramps up under load,
// while raising fanN_min in "cool" mode to pre-cool sustained quad-core workloads.
constexpr int kAppleSmcDefaultMinRpm = 2000;
constexpr int kAppleSmcCoolMinRpm = 3200;

struct CurveValues {
    FanCurve curve;
    const char* name;
    // Eight points: temperature in degrees Celsius, fan duty from 0 to 255.
    std::array<int, kPoints> temps;
    std::array<int, kPoints> duty;
};

const std::array<CurveValues, 3>& curveTable() {
    static const std::array<CurveValues, 3> table = {{
            {FanCurve::kAuto, "auto", {}, {}},
            // Quiet: fans off up to 45 degrees, slow until 70, full only near the limit.
            {FanCurve::kQuiet, "quiet", {35, 45, 55, 62, 70, 78, 86, 95}, {0, 0, 40, 64, 90, 128, 180, 255}},
            // Cool: fans early and fast, for long loads.
            {FanCurve::kCool, "cool", {30, 40, 50, 58, 65, 72, 80, 90}, {50, 70, 100, 128, 160, 200, 235, 255}},
    }};
    return table;
}

const CurveValues& valuesOf(FanCurve curve) {
    for (const CurveValues& values : curveTable()) {
        if (values.curve == curve) return values;
    }
    return curveTable()[0];
}

std::string hwmonByName(const char* driverName) {
    for (const std::string& hwmon : listDir(kHwmon)) {
        const std::string dir = std::string(kHwmon) + "/" + hwmon;
        if (readValue(dir + "/name") == driverName) return dir;
    }
    return "";
}

std::string curveDevice() {
    return hwmonByName(kCurveDriver);
}

std::string appleSmcDevice() {
    return hwmonByName(kAppleSmcDriver);
}

std::vector<std::string> appleSmcFans(const std::string& device) {
    std::vector<std::string> found;
    for (int fan = 1; fan <= 3; fan++) {
        const std::string base = device + "/fan" + std::to_string(fan);
        if (exists(base + "_min")) found.push_back(base);
    }
    return found;
}

// pwm1 is the CPU fan, pwm2 the GPU's, pwm3 a third one where the laptop has it.
std::vector<std::string> fans(const std::string& device) {
    std::vector<std::string> found;
    for (int fan = 1; fan <= 3; fan++) {
        const std::string pwm = device + "/pwm" + std::to_string(fan);
        if (exists(pwm + "_enable")) found.push_back(pwm);
    }
    return found;
}

void writeCurve(const std::string& pwm, const CurveValues& values) {
    for (int point = 0; point < kPoints; point++) {
        const std::string prefix = pwm + "_auto_point" + std::to_string(point + 1);
        writeValue(prefix + "_temp", std::to_string(values.temps[point]));
        writeValue(prefix + "_pwm", std::to_string(values.duty[point]));
    }
    writeValue(pwm + "_enable", kCustom);
}

}  // namespace

const char* fanCurveName(FanCurve curve) {
    return valuesOf(curve).name;
}

FanCurve parseFanCurve(const std::string& name) {
    for (const CurveValues& values : curveTable()) {
        if (name == values.name) return values.curve;
    }
    return FanCurve::kAuto;
}

bool hasFanCurves() {
    const std::string device = curveDevice();
    if (!device.empty() && !fans(device).empty()) return true;
    const std::string smc = appleSmcDevice();
    return !smc.empty() && !appleSmcFans(smc).empty();
}

void applyFanCurve(FanCurve curve) {
    const CurveValues& values = valuesOf(curve);
    const std::string device = curveDevice();
    if (!device.empty()) {
        LOG(INFO) << "fan curve " << values.name;
        for (const std::string& pwm : fans(device)) {
            if (curve == FanCurve::kAuto) {
                writeValue(pwm + "_enable", kFirmware);
                continue;
            }
            writeCurve(pwm, values);
        }
        return;
    }
    const std::string smc = appleSmcDevice();
    if (smc.empty()) return;
    LOG(INFO) << "applesmc fan curve " << values.name;
    const int targetRpm = curve == FanCurve::kCool ? kAppleSmcCoolMinRpm : kAppleSmcDefaultMinRpm;
    for (const std::string& fan : appleSmcFans(smc)) {
        int maxRpm = 5900;
        android::base::ParseInt(readValue(fan + "_max"), &maxRpm);
        const int clamped = std::clamp(targetRpm, kAppleSmcDefaultMinRpm, std::max(kAppleSmcDefaultMinRpm, maxRpm));
        if (exists(fan + "_manual")) writeValue(fan + "_manual", "0");
        writeValue(fan + "_min", std::to_string(clamped));
    }
}

}  // namespace pc::power
