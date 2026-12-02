// Ties the Power HAL's pieces together: Settings' choices (persist.sys.pc.power.*), Android's battery
// saver (Mode::LOW_POWER), the power source and the devices present. Everything runs under one lock,
// from the binder thread, the property watcher and the uevent watcher.
#pragma once

#include "ChargeLimit.h"
#include "CpuTuning.h"
#include "DeviceTuning.h"
#include "FanCurve.h"
#include "PowerLimits.h"
#include "Profiles.h"

#include <array>

#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace pc::power {

// Set by Settings (system_ext policy: pc_power_settings_prop), read here.
constexpr char kProfileProp[] = "persist.sys.pc.power.profile";
constexpr char kChargeLimitProp[] = "persist.sys.pc.power.charge_limit";
// 1 or 0; unset leaves the firmware's turbo as it is.
constexpr char kTurboProp[] = "persist.sys.pc.power.turbo";
constexpr char kCStatesProp[] = "persist.sys.pc.power.cstates";
constexpr char kFanCurveProp[] = "persist.sys.pc.power.fan_curve";
// Watts; 0 or unset is the firmware's limit.
constexpr char kSustainedAcProp[] = "persist.sys.pc.power.pl1_ac";
constexpr char kSustainedBatteryProp[] = "persist.sys.pc.power.pl1_battery";
constexpr char kBoostAcProp[] = "persist.sys.pc.power.pl2_ac";
constexpr char kBoostBatteryProp[] = "persist.sys.pc.power.pl2_battery";

// Every choice above: a change to any of them runs the Controller.
constexpr std::array<const char*, 9> kSettingsProps = {
        kProfileProp,          kChargeLimitProp,  kTurboProp,
        kCStatesProp,          kFanCurveProp,     kSustainedAcProp,
        kSustainedBatteryProp, kBoostAcProp,      kBoostBatteryProp,
};

// Set here (vendor policy: vendor_pc_power_prop), read by Settings.
constexpr char kProfilesProp[] = "vendor.pc.power.profiles";
constexpr char kChargeLimitSupportedProp[] = "vendor.pc.power.charge_limit";
constexpr char kChargeLimitFixedProp[] = "vendor.pc.power.charge_limit_fixed";
// 1 when this PC has the control.
constexpr char kTurboSupportedProp[] = "vendor.pc.power.turbo";
constexpr char kCStatesSupportedProp[] = "vendor.pc.power.cstates";
constexpr char kFanCurveSupportedProp[] = "vendor.pc.power.fan_curve";
// "min,max" in watts, empty without a control.
constexpr char kSustainedRangeProp[] = "vendor.pc.power.pl1";
constexpr char kBoostRangeProp[] = "vendor.pc.power.pl2";
// The firmware's limits, as found the first time this boot: what the default puts back.
constexpr char kSustainedFirmwareProp[] = "vendor.pc.power.pl1_firmware";
constexpr char kBoostFirmwareProp[] = "vendor.pc.power.pl2_firmware";
// Only for this HAL: the device knobs hold battery values. It outlives a crash of the HAL, not a
// reboot, and tells the next run that the values it finds are not the kernel's.
constexpr char kBatteryTunedProp[] = "vendor.pc.power.battery_tuned";

class Controller {
  public:
    Controller();

    // Applies whatever changed since the last call: Settings' choices, the power source, knobs that
    // showed up. devicesChanged: devices or drivers came up, so their knobs get the current values.
    void update(bool devicesChanged);

    void setLowPower(bool enabled);

    // Whether battery saver has a profile to switch to on this PC.
    bool canSave();

  private:
    // Returns whether the profiles this PC can apply changed (a driver with a platform profile
    // came up), so the profile is applied again.
    bool updateCapabilities();
    // Returns whether the profile was applied (the firmware then has the profile's fan curve).
    bool updateProfile(bool force);
    void updateDeviceTuning(bool force);
    void updateChargeLimit();
    void updateTurbo();
    void updateCStates();
    void updateFanCurve(bool force);
    void updatePowerLimits();
    void publishPowerLimits();

    std::mutex mutex_;
    bool lowPower_ = false;
    std::vector<Profile> profiles_;
    std::vector<std::unique_ptr<ChargeLimiter>> limiters_;
    std::optional<Profile> appliedProfile_;
    std::optional<bool> onBattery_;
    std::string appliedChargeLimit_;
    std::string appliedTurbo_;
    std::optional<CStates> appliedCStates_;
    std::optional<FanCurve> appliedFanCurve_;
    std::string appliedPowerLimits_;
    std::unique_ptr<PowerLimitControl> powerLimits_;
    DeviceTuning tuning_;
};

}  // namespace pc::power
