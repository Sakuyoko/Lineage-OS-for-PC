/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "PcCodecTraits.h"

#include <C2Config.h>
#include <media/stagefright/foundation/MediaDefs.h>

namespace android::pc {

namespace {

PcCodecTraits makeAvcTraits() {
    return {
            .name = "c2.pc.avc.decoder",
            .mime = MEDIA_MIMETYPE_VIDEO_AVC,
            .label = "H.264",
            .codec = PC_VADEC_H264,
            .isReordering = true,
            .hasConfigData = true,
            .scan = &scanAvc,
            .sizeStep = 2,
            .defaultProfile = C2Config::PROFILE_AVC_CONSTRAINED_BASELINE,
            .defaultLevel = C2Config::LEVEL_AVC_5_1,
            // The ones H.264 hardware decoders have in common (vaQueryConfigProfiles names the
            // profiles but not the levels).
            .profiles = {C2Config::PROFILE_AVC_CONSTRAINED_BASELINE, C2Config::PROFILE_AVC_BASELINE,
                         C2Config::PROFILE_AVC_MAIN, C2Config::PROFILE_AVC_CONSTRAINED_HIGH,
                         C2Config::PROFILE_AVC_PROGRESSIVE_HIGH, C2Config::PROFILE_AVC_HIGH},
            .levels = {C2Config::LEVEL_AVC_1, C2Config::LEVEL_AVC_1B, C2Config::LEVEL_AVC_1_1,
                       C2Config::LEVEL_AVC_1_2, C2Config::LEVEL_AVC_1_3, C2Config::LEVEL_AVC_2,
                       C2Config::LEVEL_AVC_2_1, C2Config::LEVEL_AVC_2_2, C2Config::LEVEL_AVC_3,
                       C2Config::LEVEL_AVC_3_1, C2Config::LEVEL_AVC_3_2, C2Config::LEVEL_AVC_4,
                       C2Config::LEVEL_AVC_4_1, C2Config::LEVEL_AVC_4_2, C2Config::LEVEL_AVC_5,
                       C2Config::LEVEL_AVC_5_1},
    };
}

// As C2SoftHevcDec declares it. Main 10 is left out: the bridge decodes 8-bit only.
PcCodecTraits makeHevcTraits() {
    return {
            .name = "c2.pc.hevc.decoder",
            .mime = MEDIA_MIMETYPE_VIDEO_HEVC,
            .label = "HEVC",
            .codec = PC_VADEC_HEVC,
            .isReordering = true,
            .hasConfigData = true,
            .scan = &scanHevc,
            .sizeStep = 2,
            .defaultProfile = C2Config::PROFILE_HEVC_MAIN,
            .defaultLevel = C2Config::LEVEL_HEVC_MAIN_5_1,
            .profiles = {C2Config::PROFILE_HEVC_MAIN, C2Config::PROFILE_HEVC_MAIN_STILL},
            .levels = {C2Config::LEVEL_HEVC_MAIN_1, C2Config::LEVEL_HEVC_MAIN_2,
                       C2Config::LEVEL_HEVC_MAIN_2_1, C2Config::LEVEL_HEVC_MAIN_3,
                       C2Config::LEVEL_HEVC_MAIN_3_1, C2Config::LEVEL_HEVC_MAIN_4,
                       C2Config::LEVEL_HEVC_MAIN_4_1, C2Config::LEVEL_HEVC_MAIN_5,
                       C2Config::LEVEL_HEVC_MAIN_5_1, C2Config::LEVEL_HEVC_MAIN_5_2,
                       C2Config::LEVEL_HEVC_HIGH_4, C2Config::LEVEL_HEVC_HIGH_4_1,
                       C2Config::LEVEL_HEVC_HIGH_5, C2Config::LEVEL_HEVC_HIGH_5_1,
                       C2Config::LEVEL_HEVC_HIGH_5_2},
    };
}

// As C2SoftVpxDec declares VP8: one profile and no levels.
PcCodecTraits makeVp8Traits() {
    return {
            .name = "c2.pc.vp8.decoder",
            .mime = MEDIA_MIMETYPE_VIDEO_VP8,
            .label = "VP8",
            .codec = PC_VADEC_VP8,
            .isReordering = false,
            .hasConfigData = false,
            .scan = &scanVp8,
            .sizeStep = 1,
            .defaultProfile = C2Config::PROFILE_VP8_0,
            .defaultLevel = C2Config::LEVEL_UNUSED,
            .profiles = {C2Config::PROFILE_VP8_0},
            .levels = {C2Config::LEVEL_UNUSED},
    };
}

// As C2SoftVpxDec declares VP9, without profile 2 (10-bit).
PcCodecTraits makeVp9Traits() {
    return {
            .name = "c2.pc.vp9.decoder",
            .mime = MEDIA_MIMETYPE_VIDEO_VP9,
            .label = "VP9",
            .codec = PC_VADEC_VP9,
            .isReordering = false,
            .hasConfigData = false,
            .scan = &scanVp9,
            .sizeStep = 1,
            .defaultProfile = C2Config::PROFILE_VP9_0,
            .defaultLevel = C2Config::LEVEL_VP9_5,
            .profiles = {C2Config::PROFILE_VP9_0},
            .levels = {C2Config::LEVEL_VP9_1, C2Config::LEVEL_VP9_1_1, C2Config::LEVEL_VP9_2,
                       C2Config::LEVEL_VP9_2_1, C2Config::LEVEL_VP9_3, C2Config::LEVEL_VP9_3_1,
                       C2Config::LEVEL_VP9_4, C2Config::LEVEL_VP9_4_1, C2Config::LEVEL_VP9_5},
    };
}

// As C2SoftDav1dDec declares AV1, without profile 1 (4:4:4). Profile 0 also covers 10-bit streams,
// which the framework cannot tell apart before the stream starts: the bridge refuses them.
PcCodecTraits makeAv1Traits() {
    return {
            .name = "c2.pc.av1.decoder",
            .mime = MEDIA_MIMETYPE_VIDEO_AV1,
            .label = "AV1",
            .codec = PC_VADEC_AV1,
            .isReordering = false,
            .hasConfigData = false,
            .scan = &scanAv1,
            .sizeStep = 1,
            .defaultProfile = C2Config::PROFILE_AV1_0,
            .defaultLevel = C2Config::LEVEL_AV1_2_1,
            .profiles = {C2Config::PROFILE_AV1_0},
            .levels = {C2Config::LEVEL_AV1_2, C2Config::LEVEL_AV1_2_1, C2Config::LEVEL_AV1_2_2,
                       C2Config::LEVEL_AV1_2_3, C2Config::LEVEL_AV1_3, C2Config::LEVEL_AV1_3_1,
                       C2Config::LEVEL_AV1_3_2, C2Config::LEVEL_AV1_3_3, C2Config::LEVEL_AV1_4,
                       C2Config::LEVEL_AV1_4_1, C2Config::LEVEL_AV1_4_2, C2Config::LEVEL_AV1_4_3,
                       C2Config::LEVEL_AV1_5, C2Config::LEVEL_AV1_5_1, C2Config::LEVEL_AV1_5_2,
                       C2Config::LEVEL_AV1_5_3},
    };
}

}  // namespace

// Built on first use: the mime types are variables of libstagefright_foundation, not constants.
const std::vector<PcCodecTraits> &listCodecTraits() {
    static const std::vector<PcCodecTraits> kTraits = {makeAvcTraits(), makeHevcTraits(),
                                                       makeVp8Traits(), makeVp9Traits(),
                                                       makeAv1Traits()};
    return kTraits;
}

const PcCodecTraits *findCodecTraits(const std::string &name) {
    for (const PcCodecTraits &traits : listCodecTraits()) {
        if (name == traits.name) return &traits;
    }
    return nullptr;
}

}  // namespace android::pc
