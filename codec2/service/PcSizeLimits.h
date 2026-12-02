/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>

#include <algorithm>

namespace android::pc {

/* Largest picture side a component declares, whatever the driver can do. */
constexpr uint32_t kMaxSide = 4096;

/* The driver's own limit when it says one (0 when it does not), at most kMaxSide. */
inline uint32_t clampSide(uint32_t driverSide) {
    return driverSide == 0 ? kMaxSide : std::min(driverSide, kMaxSide);
}

}  // namespace android::pc
