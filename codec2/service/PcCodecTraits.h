/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>

#include <string>
#include <vector>

#include "PcInputScanner.h"
#include "pc_vadec.h"

namespace android::pc {

/*
 * What differs between the codecs the component decodes: one row each, so the component and its
 * interface have no codec of their own. The profiles are 8-bit 4:2:0 ones only (HEVC Main10, VP9
 * profile 2 and AV1 10-bit are not declared; the bridge refuses such a stream too).
 */
struct PcCodecTraits {
    const char *name;
    const char *mime;
    // For the log.
    const char *label;
    pc_vadec_codec codec;
    // Frames leave in another order than their data came (H.264, HEVC), and some data brings none or
    // two; VP8, VP9 and AV1 show a frame as soon as its data is decoded.
    bool isReordering;
    // The work with the codec config (csd) is for the decoder: parameter sets. VP8, VP9 and AV1 ignore
    // it, as the platform's decoders do.
    bool hasConfigData;
    // How the data of a work is read (see PcInputScanner).
    InputScanner scan;
    // The step of the picture sizes: H.264 and HEVC sizes are even, the others any.
    uint32_t sizeStep;
    // C2Config::profile_t and level_t values (the field type is their underlying type).
    uint32_t defaultProfile;
    uint32_t defaultLevel;
    std::vector<uint32_t> profiles;
    std::vector<uint32_t> levels;
};

const std::vector<PcCodecTraits> &listCodecTraits();

// Null when no component of the store has this name.
const PcCodecTraits *findCodecTraits(const std::string &name);

}  // namespace android::pc
