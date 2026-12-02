#include "Controller.h"

#include "PowerSupply.h"

#include <android-base/logging.h>
#include <android-base/parseint.h>
#include <android-base/properties.h>
#include <android-base/strings.h>

#include <algorithm>
#include <utility>

namespace pc::power {
namespace {

using android::base::GetBoolProperty;
using android::base::GetProperty;

void setIfChanged(const char* name, const std::string& value) {
    if (GetProperty(name, "") != value) android::base::SetProperty(name, value);
}

// A fixed cap only when no control takes a percentage.
std::optional<int> fixedCapOf(const std::vector<std::unique_ptr<ChargeLimiter>>& limiters) {
    if (limiters.empty()) return std::nullopt;
    for (const std::unique_ptr<ChargeLimiter>& limiter : limiters) {
        if (!limiter->fixedCap()) return std::nullopt;
    }
    return limiters.front()->fixedCap();
}

}  // namespace

Controller::Controller() : tuning_(!GetBoolProperty(kBatteryTunedProp, false)) {}

void Controller::update(bool devicesChanged) {
    std::lock_guard<std::mutex> lock(mutex_);
    const bool profilesChanged = updateCapabilities();
    const bool profileApplied = updateProfile(devicesChanged || profilesChanged);
    updateDeviceTuning(devicesChanged);
    updateChargeLimit();
    updateTurbo();
    updateCStates();
    updateFanCurve(profileApplied || devicesChanged);
    updatePowerLimits();
}

void Controller::setLowPower(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    LOG(INFO) << "battery saver " << (enabled ? "on" : "off");
    lowPower_ = enabled;
    updateFanCurve(updateProfile(false));
}

bool Controller::canSave() {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::find(profiles_.begin(), profiles_.end(), Profile::kSaving) != profiles_.end();
}

bool Controller::updateCapabilities() {
    std::vector<Profile> profiles = availableProfiles();
    const bool profilesChanged = profiles != profiles_;
    profiles_ = std::move(profiles);
    limiters_ = findChargeLimiters();

    std::vector<std::string> names;
    for (Profile profile : profiles_) names.emplace_back(profileName(profile));
    setIfChanged(kProfilesProp, android::base::Join(names, ","));
    setIfChanged(kChargeLimitSupportedProp, limiters_.empty() ? "0" : "1");
    // A property cannot be removed; Settings reads 0 like an unset one.
    const std::optional<int> fixedCap = fixedCapOf(limiters_);
    if (fixedCap || !GetProperty(kChargeLimitFixedProp, "").empty()) {
        setIfChanged(kChargeLimitFixedProp, std::to_string(fixedCap.value_or(0)));
    }
    setIfChanged(kTurboSupportedProp, hasTurboControl() ? "1" : "0");
    setIfChanged(kCStatesSupportedProp, hasCStates() ? "1" : "0");
    setIfChanged(kFanCurveSupportedProp, hasFanCurves() ? "1" : "0");
    if (!powerLimits_) powerLimits_ = findPowerLimitControl();
    publishPowerLimits();
    return profilesChanged;
}

bool Controller::updateProfile(bool force) {
    const Profile target =
            lowPower_ ? Profile::kSaving : parseProfile(GetProperty(kProfileProp, ""));
    if (!force && appliedProfile_ == target) return false;
    applyProfile(target);
    appliedProfile_ = target;
    return true;
}

void Controller::updateDeviceTuning(bool force) {
    const bool onBattery = isOnBattery();
    // New devices on battery get the battery values too; on AC they keep the kernel's.
    const bool newDevicesOnBattery = force && onBattery;
    if (onBattery_ == onBattery && !newDevicesOnBattery) return;
    tuning_.apply(onBattery);
    onBattery_ = onBattery;
    setIfChanged(kBatteryTunedProp, onBattery ? "1" : "0");
}

void Controller::updateChargeLimit() {
    const std::string text = GetProperty(kChargeLimitProp, "");
    // Never chosen in Settings: the firmware keeps what it has, which another system on this PC
    // may have set.
    if (text.empty()) return;
    int limit = 0;
    if (!android::base::ParseInt(text, &limit, 0, 100)) return;
    // Applied again when a battery or a control shows up (a laptop driver loading late).
    std::string applied = text;
    for (const std::unique_ptr<ChargeLimiter>& limiter : limiters_) applied += "|" + limiter->path();
    if (applied == appliedChargeLimit_) return;
    LOG(INFO) << "charge limit " << limit << " on " << limiters_.size() << " control(s)";
    for (const std::unique_ptr<ChargeLimiter>& limiter : limiters_) limiter->apply(limit);
    appliedChargeLimit_ = applied;
}

void Controller::updateTurbo() {
    const std::string text = GetProperty(kTurboProp, "");
    // Never chosen in Settings: the firmware's turbo stays.
    if (text.empty() || text == appliedTurbo_ || !hasTurboControl()) return;
    applyTurbo(text != "0");
    appliedTurbo_ = text;
}

void Controller::updateCStates() {
    const CStates target = parseCStates(GetProperty(kCStatesProp, ""));
    // Every state allowed is the kernel's own setting: nothing to undo on a first run.
    if (appliedCStates_ == target || (!appliedCStates_ && target == CStates::kAll)) return;
    applyCStates(target);
    appliedCStates_ = target;
}

void Controller::updateFanCurve(bool force) {
    const FanCurve target = parseFanCurve(GetProperty(kFanCurveProp, ""));
    const bool untouched = !appliedFanCurve_ && target == FanCurve::kAuto;
    if (untouched || (!force && appliedFanCurve_ == target)) return;
    applyFanCurve(target);
    appliedFanCurve_ = target;
}

namespace {

struct LimitProps {
    Limit limit;
    const char* rangeProp;
    const char* firmwareProp;
    const char* acProp;
    const char* batteryProp;
};

constexpr std::array<LimitProps, 2> kLimitProps = {{
        {Limit::kSustained, kSustainedRangeProp, kSustainedFirmwareProp, kSustainedAcProp,
         kSustainedBatteryProp},
        {Limit::kBoost, kBoostRangeProp, kBoostFirmwareProp, kBoostAcProp, kBoostBatteryProp},
}};

}  // namespace

void Controller::publishPowerLimits() {
    for (const LimitProps& props : kLimitProps) {
        const std::optional<WattRange> range =
                powerLimits_ ? powerLimits_->range(props.limit) : std::nullopt;
        if (!range && GetProperty(props.rangeProp, "").empty()) continue;
        setIfChanged(props.rangeProp,
                     range ? std::to_string(range->min) + "," + std::to_string(range->max) : "");
        // The firmware's value, kept for the whole boot even if the HAL restarts after a change.
        const std::optional<int> now = powerLimits_ ? powerLimits_->current(props.limit) : std::nullopt;
        if (now && GetProperty(props.firmwareProp, "").empty()) {
            android::base::SetProperty(props.firmwareProp, std::to_string(*now));
        }
    }
}

void Controller::updatePowerLimits() {
    if (!powerLimits_) return;
    const bool onBattery = isOnBattery();
    std::string applied = onBattery ? "battery" : "ac";
    for (const LimitProps& props : kLimitProps) {
        applied += "|" + GetProperty(onBattery ? props.batteryProp : props.acProp, "");
    }
    if (applied == appliedPowerLimits_) return;
    for (const LimitProps& props : kLimitProps) {
        int watts = 0;
        android::base::ParseInt(GetProperty(onBattery ? props.batteryProp : props.acProp, ""), &watts);
        int firmware = 0;
        android::base::ParseInt(GetProperty(props.firmwareProp, ""), &firmware);
        // The default: the firmware's value, written back only once Settings changed something.
        const int target = watts > 0 ? watts : firmware;
        if (target <= 0 || (watts <= 0 && appliedPowerLimits_.empty())) continue;
        LOG(INFO) << powerLimits_->name() << (props.limit == Limit::kSustained ? " PL1 " : " PL2 ")
                  << target << " W" << (onBattery ? " on battery" : " on AC");
        powerLimits_->set(props.limit, target);
    }
    appliedPowerLimits_ = applied;
}

}  // namespace pc::power

