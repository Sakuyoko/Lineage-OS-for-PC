/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace android::pc {

struct InputSummary {
    // Pictures the decoder will output for this data, once it is decoding.
    uint32_t pictures = 0;
    // False after a key frame: before one, the decoder throws data away.
    bool isWaitingKey = true;
    // False for data the decoder must not get: it cannot throw it away by itself.
    bool isFeedable = true;
};

using InputScanner = InputSummary (*)(const uint8_t *data, size_t size, bool isWaitingKey);

/*
 * What is in the data of one work, which the bridge does not say: it reports a frame only when it is
 * output, so the component has to know up front which works can produce one and how many, or a work
 * with only a parameter set would wait for a frame that never comes. One scanner for each way a
 * codec splits its input (see PcCodecTraits).
 */

// Annex B NAL units, several to a work.
InputSummary scanAvc(const uint8_t *data, size_t size, bool isWaitingKey);
InputSummary scanHevc(const uint8_t *data, size_t size, bool isWaitingKey);

// One frame (VP8, VP9: a superframe is one too) or one temporal unit (AV1) to a work.
InputSummary scanVp8(const uint8_t *data, size_t size, bool isWaitingKey);
InputSummary scanVp9(const uint8_t *data, size_t size, bool isWaitingKey);
InputSummary scanAv1(const uint8_t *data, size_t size, bool isWaitingKey);

}  // namespace android::pc
