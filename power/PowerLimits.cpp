#include "PowerLimits.h"

#include <array>
#include <functional>

#include <android-base/logging.h>
#include <android-base/parseint.h>

#include "Sysfs.h"

namespace pc::power {
namespace {

std::optional<int> readInt(const std::string& path) {
    int value = 0;
    if (!android::base::ParseInt(readValue(path), &value)) return std::nullopt;
    return value;
}

// ASUS laptops (asus-armoury): watts in firmware attributes with their own minimum and maximum.
class AsusArmouryLimits : public PowerLimitControl {
  public:
    static constexpr char kAttributes[] = "/sys/class/firmware-attributes/asus-armoury/attributes";

    static std::unique_ptr<PowerLimitControl> find() {
        if (!exists(attribute(Limit::kSustained) + "/current_value")) return nullptr;
        return std::make_unique<AsusArmouryLimits>();
    }

    std::string name() const override { return "asus-armoury"; }

    std::optional<WattRange> range(Limit limit) const override {
        const auto min = readInt(attribute(limit) + "/min_value");
        const auto max = readInt(attribute(limit) + "/max_value");
        if (!min || !max || *max <= *min) return std::nullopt;
        return WattRange{*min, *max};
    }

    std::optional<int> current(Limit limit) const override {
        return readInt(attribute(limit) + "/current_value");
    }

    bool set(Limit limit, int watts) override {
        return writeValue(attribute(limit) + "/current_value", std::to_string(watts));
    }

  private:
    static std::string attribute(Limit limit) {
        return std::string(kAttributes) + (limit == Limit::kSustained ? "/ppt_pl1_spl" : "/ppt_pl2_sppt");
    }
};

// Intel RAPL: microwatts in the package domain's long term (PL1) and short term (PL2) constraints.
// Firmware may lock them; a refused write is logged and the limit stays where it was.
class RaplLimits : public PowerLimitControl {
  public:
    static constexpr char kPackage[] = "/sys/class/powercap/intel-rapl:0";
    static constexpr int kMinWatts = 5;

    static std::unique_ptr<PowerLimitControl> find() {
        if (readValue(std::string(kPackage) + "/constraint_0_name") != "long_term") return nullptr;
        return std::make_unique<RaplLimits>();
    }

    std::string name() const override { return "intel-rapl"; }

    std::optional<WattRange> range(Limit limit) const override {
        // Without a maximum from the firmware, up to twice what it set (a PL2 is often that).
        const auto maxMicro = readInt(constraint(limit) + "_max_power_uw");
        const auto now = current(limit);
        const int max = maxMicro && *maxMicro > 0 ? *maxMicro / 1000000 : (now ? *now * 2 : 0);
        if (max <= kMinWatts) return std::nullopt;
        return WattRange{kMinWatts, max};
    }

    std::optional<int> current(Limit limit) const override {
        const auto micro = readInt(constraint(limit) + "_power_limit_uw");
        if (!micro) return std::nullopt;
        return *micro / 1000000;
    }

    bool set(Limit limit, int watts) override {
        return writeValue(constraint(limit) + "_power_limit_uw", std::to_string(watts * 1000000LL));
    }

  private:
    static std::string constraint(Limit limit) {
        return std::string(kPackage) + (limit == Limit::kSustained ? "/constraint_0" : "/constraint_1");
    }
};

using Finder = std::function<std::unique_ptr<PowerLimitControl>()>;
const std::array<Finder, 2> kFinders = {AsusArmouryLimits::find, RaplLimits::find};

}  // namespace

std::unique_ptr<PowerLimitControl> findPowerLimitControl() {
    for (const Finder& find : kFinders) {
        if (auto control = find()) return control;
    }
    return nullptr;
}

}  // namespace pc::power
