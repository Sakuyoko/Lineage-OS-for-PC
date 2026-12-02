// Fan curves of laptops whose firmware takes one (asus-wmi's asus_custom_fan_curve): the firmware's
// automatic curve or one of ours, as Settings chooses (persist.sys.pc.power.fan_curve).
#pragma once

#include <string>

namespace pc::power {

enum class FanCurve { kAuto, kQuiet, kCool };

const char* fanCurveName(FanCurve curve);
// Unknown or empty names are the firmware's curve.
FanCurve parseFanCurve(const std::string& name);
bool hasFanCurves();
// The firmware keeps a curve per platform profile: applied again after the profile changes.
void applyFanCurve(FanCurve curve);

}  // namespace pc::power
