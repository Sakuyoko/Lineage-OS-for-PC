// The CPU package's power limits: sustained (PL1) and boost (PL2), one value on AC and another on
// battery, as Settings chooses them. Firmware attributes of ASUS laptops (asus-armoury) come first,
// Intel RAPL (powercap) after; AMD laptops of other brands have neither.
#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pc::power {

enum class Limit { kSustained, kBoost };

struct WattRange {
    int min;
    int max;
};

// One way to set a limit. The firmware's value is the one found when the HAL first looked; it comes
// back when Settings chooses the default.
class PowerLimitControl {
  public:
    virtual ~PowerLimitControl() = default;
    virtual std::string name() const = 0;
    virtual std::optional<WattRange> range(Limit limit) const = 0;
    virtual std::optional<int> current(Limit limit) const = 0;
    virtual bool set(Limit limit, int watts) = 0;
};

// The first control this PC has, or none.
std::unique_ptr<PowerLimitControl> findPowerLimitControl();

}  // namespace pc::power
