#include "CpuTuning.h"

#include <array>
#include <cctype>
#include <climits>

#include <android-base/logging.h>
#include <android-base/parseint.h>
#include <android-base/strings.h>

#include "Sysfs.h"

namespace pc::power {
namespace {

constexpr char kNoTurbo[] = "/sys/devices/system/cpu/intel_pstate/no_turbo";
constexpr char kBoost[] = "/sys/devices/system/cpu/cpufreq/boost";
constexpr char kCpus[] = "/sys/devices/system/cpu";

// The deepest exit latency each choice allows. Light keeps C1 to about C6 (Intel's package C8 and
// C10 take 200 us and more); shallow keeps polling, C1 and C1E.
struct CStatesValues {
    CStates states;
    const char* name;
    int maxLatencyUs;
};

constexpr std::array<CStatesValues, 3> kCStatesTable = {{
        {CStates::kAll, "all", INT_MAX},
        {CStates::kLight, "light", 200},
        {CStates::kShallow, "shallow", 2},
}};

const CStatesValues& valuesOf(CStates states) {
    for (const CStatesValues& values : kCStatesTable) {
        if (values.states == states) return values;
    }
    return kCStatesTable[0];
}

// cpuN/cpuidle/stateM of every CPU.
std::vector<std::string> idleStates() {
    std::vector<std::string> states;
    for (const std::string& cpu : listDir(kCpus)) {
        if (!android::base::StartsWith(cpu, "cpu") || cpu.size() < 4 || !isdigit(cpu[3])) continue;
        const std::string dir = std::string(kCpus) + "/" + cpu + "/cpuidle";
        for (const std::string& state : listDir(dir)) {
            if (android::base::StartsWith(state, "state")) states.push_back(dir + "/" + state);
        }
    }
    return states;
}

}  // namespace

bool hasTurboControl() {
    return exists(kNoTurbo) || exists(kBoost);
}

void applyTurbo(bool enabled) {
    LOG(INFO) << "turbo " << (enabled ? "on" : "off");
    // intel_pstate ignores cpufreq's boost, and the other drivers have no no_turbo.
    if (exists(kNoTurbo)) {
        writeValue(kNoTurbo, enabled ? "0" : "1");
        return;
    }
    writeValue(kBoost, enabled ? "1" : "0");
}

const char* cstatesName(CStates states) {
    return valuesOf(states).name;
}

CStates parseCStates(const std::string& name) {
    for (const CStatesValues& values : kCStatesTable) {
        if (name == values.name) return values.states;
    }
    return CStates::kAll;
}

bool hasCStates() {
    // State 0 is polling, which every CPU has: limiting needs a real sleep state after it.
    for (const std::string& state : idleStates()) {
        if (!android::base::EndsWith(state, "/state0")) return true;
    }
    return false;
}

void applyCStates(CStates states) {
    const CStatesValues& values = valuesOf(states);
    LOG(INFO) << "C-states " << values.name;
    for (const std::string& state : idleStates()) {
        int latency = 0;
        if (!android::base::ParseInt(readValue(state + "/latency"), &latency)) continue;
        writeValue(state + "/disable", latency > values.maxLatencyUs ? "1" : "0");
    }
}

}  // namespace pc::power
