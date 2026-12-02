// The CPU's turbo and its idle states (C-states), as Settings chooses them.
#pragma once

#include <string>

namespace pc::power {

// Whether this PC can switch turbo: intel_pstate's no_turbo or cpufreq's boost (acpi-cpufreq,
// amd-pstate).
bool hasTurboControl();
void applyTurbo(bool enabled);

// How deep the CPU may sleep when idle: every state, the light ones, or only the shallow ones
// (lower latency, more power). Stored in persist.sys.pc.power.cstates.
enum class CStates { kAll, kLight, kShallow };

const char* cstatesName(CStates states);
// Unknown or empty names allow every state.
CStates parseCStates(const std::string& name);
// Whether the CPUs have idle states to limit.
bool hasCStates();
void applyCStates(CStates states);

}  // namespace pc::power
