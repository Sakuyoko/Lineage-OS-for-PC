import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
CXX = shutil.which("g++") or shutil.which("c++")


TEST_HARNESS_CPP = r"""
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "ChargeLimit.h"
#include "FanCurve.h"
#include "Profiles.h"
#include "Sysfs.h"

namespace fs = std::filesystem;

static std::string g_root;

static std::string mapPath(const std::string& p) {
    if (!p.empty() && p[0] == '/') return g_root + p;
    return p;
}

namespace pc::power {

std::string readValue(const std::string& path) {
    std::ifstream f(mapPath(path));
    if (!f) return "";
    std::ostringstream ss;
    ss << f.rdbuf();
    std::string s = ss.str();
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++;
    return s.substr(i);
}

std::vector<std::string> readChoices(const std::string& path) {
    std::istringstream iss(readValue(path));
    std::vector<std::string> out;
    std::string tok;
    while (iss >> tok) {
        if (!tok.empty() && tok.front() == '[' && tok.back() == ']') tok = tok.substr(1, tok.size() - 2);
        if (!tok.empty()) out.push_back(tok);
    }
    return out;
}

std::string readCurrentChoice(const std::string& path) {
    std::istringstream iss(readValue(path));
    std::string tok;
    while (iss >> tok) {
        if (tok.size() >= 2 && tok.front() == '[' && tok.back() == ']') return tok.substr(1, tok.size() - 2);
    }
    return readValue(path);
}

bool writeValue(const std::string& path, const std::string& value) {
    std::string m = mapPath(path);
    if (!fs::exists(m)) return false;
    std::ofstream f(m, std::ios::trunc);
    if (!f) return false;
    f << value;
    return true;
}

bool exists(const std::string& path) {
    return fs::exists(mapPath(path));
}

std::vector<std::string> listDir(const std::string& dir) {
    std::vector<std::string> out;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(mapPath(dir), ec)) {
        out.push_back(entry.path().filename().string());
    }
    return out;
}

std::string firstOffered(const std::vector<std::string>& candidates,
                         const std::vector<std::string>& choices) {
    for (const auto& c : candidates) {
        for (const auto& ch : choices) {
            if (c == ch) return c;
        }
    }
    return "";
}

bool contains(const std::vector<std::string>& list, const std::string& value) {
    for (const auto& v : list) if (v == value) return true;
    return false;
}

}  // namespace pc::power

static void put(const std::string& rel, const std::string& val) {
    fs::path p = g_root + rel;
    fs::create_directories(p.parent_path());
    std::ofstream(p) << val;
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    g_root = argv[1];

    // 1. Ivy Bridge MacBookPro10,1 CPU without EPP/platform_profile -> energy_perf_bias fallback
    put("/sys/devices/system/cpu/cpufreq/policy0/scaling_driver", "intel_cpufreq\n");
    put("/sys/devices/system/cpu/cpu0/power/energy_perf_bias", "6\n");
    put("/sys/devices/system/cpu/cpu1/power/energy_perf_bias", "6\n");

    auto profiles = pc::power::availableProfiles();
    assert(profiles.size() == 3);
    pc::power::applyProfile(pc::power::Profile::kSaving);
    assert(pc::power::readValue("/sys/devices/system/cpu/cpu0/power/energy_perf_bias") == "15");
    assert(pc::power::readValue("/sys/devices/system/cpu/cpu1/power/energy_perf_bias") == "15");
    pc::power::applyProfile(pc::power::Profile::kPerformance);
    assert(pc::power::readValue("/sys/devices/system/cpu/cpu0/power/energy_perf_bias") == "0");
    pc::power::applyProfile(pc::power::Profile::kBalanced);
    assert(pc::power::readValue("/sys/devices/system/cpu/cpu0/power/energy_perf_bias") == "6");

    // 2. Apple SMC dual-fan curves (fan1_min / fan2_min, fanN_manual always forced to 0)
    put("/sys/class/hwmon/hwmon2/name", "applesmc\n");
    put("/sys/class/hwmon/hwmon2/fan1_min", "2000\n");
    put("/sys/class/hwmon/hwmon2/fan1_max", "5900\n");
    put("/sys/class/hwmon/hwmon2/fan1_manual", "1\n");
    put("/sys/class/hwmon/hwmon2/fan2_min", "2000\n");
    put("/sys/class/hwmon/hwmon2/fan2_max", "5500\n");
    put("/sys/class/hwmon/hwmon2/fan2_manual", "1\n");

    assert(pc::power::hasFanCurves());
    pc::power::applyFanCurve(pc::power::FanCurve::kCool);
    assert(pc::power::readValue("/sys/class/hwmon/hwmon2/fan1_manual") == "0");
    assert(pc::power::readValue("/sys/class/hwmon/hwmon2/fan2_manual") == "0");
    assert(pc::power::readValue("/sys/class/hwmon/hwmon2/fan1_min") == "3200");
    assert(pc::power::readValue("/sys/class/hwmon/hwmon2/fan2_min") == "3200");

    pc::power::applyFanCurve(pc::power::FanCurve::kAuto);
    assert(pc::power::readValue("/sys/class/hwmon/hwmon2/fan1_min") == "2000");
    assert(pc::power::readValue("/sys/class/hwmon/hwmon2/fan2_min") == "2000");

    // 3a. AppleSmcLimiter fallback on unpatched kernel (no charge_control_end_threshold yet)
    put("/sys/class/power_supply/BAT0/type", "Battery\n");
    put("/sys/class/power_supply/BAT0/scope", "System\n");
    put("/sys/devices/platform/applesmc.768/light", "(25,0)\n");
    put("/vendor/bin/pc-mbp101-smc", "elf");

    auto limiters_fallback = pc::power::findChargeLimiters();
    assert(limiters_fallback.size() == 1);
    assert(!limiters_fallback[0]->fixedCap().has_value());

    // 3b. Kernel patched with 0009-hwmon-applesmc-charge-limit-through-BCLM.patch
    put("/sys/class/power_supply/BAT0/charge_control_end_threshold", "100\n");
    auto limiters_bclm = pc::power::findChargeLimiters();
    assert(limiters_bclm.size() == 1);
    limiters_bclm[0]->apply(80);
    assert(pc::power::readValue("/sys/class/power_supply/BAT0/charge_control_end_threshold") == "80");
    limiters_bclm[0]->apply(100);
    assert(pc::power::readValue("/sys/class/power_supply/BAT0/charge_control_end_threshold") == "100");

    std::cout << "ALL_POWER_HAL_MBP101_TESTS_PASSED\n";
    return 0;
}
"""


ANDROID_BASE_LOGGING_H = """#pragma once
#include <sstream>
namespace android::base {
struct NullLog {
    std::ostringstream ss;
    template <typename T> NullLog& operator<<(const T& v) { ss << v; return *this; }
};
}
#define LOG(level) ::android::base::NullLog()
"""

ANDROID_BASE_PARSEINT_H = """#pragma once
#include <cstdlib>
#include <string>
namespace android::base {
template <typename T>
inline bool ParseInt(const std::string& s, T* out) {
    if (s.empty()) return false;
    char* end = nullptr;
    long long v = std::strtoll(s.c_str(), &end, 10);
    if (end == s.c_str() || *end != '\\0') return false;
    *out = static_cast<T>(v);
    return true;
}
}
"""

ANDROID_BASE_STRINGS_H = """#pragma once
#include <string>
#include <string_view>
namespace android::base {
inline bool StartsWith(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}
}
"""


@unittest.skipUnless(CXX, "needs C++ compiler")
class PowerHalMbp101Test(unittest.TestCase):
    def test_power_hal_mbp101_profiles_fancurve_and_chargelimit(self):
        with tempfile.TemporaryDirectory(prefix="power-hal-test-") as tmp:
            tmp_path = Path(tmp)
            inc = tmp_path / "include/android-base"
            inc.mkdir(parents=True)
            (inc / "logging.h").write_text(ANDROID_BASE_LOGGING_H)
            (inc / "parseint.h").write_text(ANDROID_BASE_PARSEINT_H)
            (inc / "strings.h").write_text(ANDROID_BASE_STRINGS_H)

            harness = tmp_path / "harness.cpp"
            harness.write_text(TEST_HARNESS_CPP)
            exe = tmp_path / "power_test"

            subprocess.run(
                [
                    CXX, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{HERE}", f"-I{tmp_path / 'include'}",
                    str(harness),
                    str(HERE / "ChargeLimit.cpp"),
                    str(HERE / "FanCurve.cpp"),
                    str(HERE / "Profiles.cpp"),
                    str(HERE / "PowerSupply.cpp"),
                    "-o", str(exe),
                ],
                check=True,
            )

            sysroot = tmp_path / "sysroot"
            sysroot.mkdir()
            res = subprocess.run([str(exe), str(sysroot)], capture_output=True, text=True, check=True)
            self.assertIn("ALL_POWER_HAL_MBP101_TESTS_PASSED", res.stdout)


if __name__ == "__main__":
    unittest.main()
