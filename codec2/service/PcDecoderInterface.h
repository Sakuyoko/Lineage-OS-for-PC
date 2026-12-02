/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>

#include <memory>

#include <C2Config.h>
#include <SimpleC2Interface.h>

#include "PcCodecTraits.h"
#include "PcSizeLimits.h"

namespace android::pc {

/*
 * H.264 and HEVC keep up to 16 frames in the DPB; cros-codecs asks for four more on top of the
 * stream's. VP8, VP9 and AV1 ask for 7, 12 and 16 in all.
 */
constexpr uint32_t kMaxDpbFrames = 16;
constexpr uint32_t kBridgeSpareFrames = 4;
constexpr uint32_t kMaxOutputDelay = kMaxDpbFrames + kBridgeSpareFrames;

/*
 * The parameters of a decoder component of the table in PcCodecTraits. maxWidth and maxHeight are
 * what the driver takes (0 when it does not say), at most kMaxSide.
 */
class PcDecoderInterface : public SimpleInterface<void>::BaseParams {
public:
    PcDecoderInterface(const std::shared_ptr<C2ReflectorHelper> &helper,
                       const PcCodecTraits &traits, uint32_t maxWidth, uint32_t maxHeight);

    std::shared_ptr<C2StreamColorAspectsInfo::output> getColorAspects_l() const {
        return mColorAspects;
    }

    /* What the framework will do with the output, as C2MemoryUsage bits: CPU_READ without a surface. */
    uint64_t getOutputUsage();

private:
    static C2R SizeSetter(bool mayBlock, const C2P<C2StreamPictureSizeInfo::output> &oldMe,
                          C2P<C2StreamPictureSizeInfo::output> &me);
    static C2R MaxPictureSizeSetter(bool mayBlock, C2P<C2StreamMaxPictureSizeTuning::output> &me,
                                    const C2P<C2StreamPictureSizeInfo::output> &size);
    static C2R MaxInputSizeSetter(bool mayBlock, C2P<C2StreamMaxBufferSizeInfo::input> &me,
                                  const C2P<C2StreamMaxPictureSizeTuning::output> &maxSize);
    static C2R ProfileLevelSetter(bool mayBlock, C2P<C2StreamProfileLevelInfo::input> &me,
                                  const C2P<C2StreamPictureSizeInfo::output> &size);
    static C2R ClampAspectsSetter(bool mayBlock, C2P<C2StreamColorAspectsTuning::output> &me);
    static C2R ClampCodedAspectsSetter(bool mayBlock, C2P<C2StreamColorAspectsInfo::input> &me);
    static C2R ColorAspectsSetter(bool mayBlock, C2P<C2StreamColorAspectsInfo::output> &me,
                                  const C2P<C2StreamColorAspectsTuning::output> &def,
                                  const C2P<C2StreamColorAspectsInfo::input> &coded);

    std::shared_ptr<C2StreamProfileLevelInfo::input> mProfileLevel;
    std::shared_ptr<C2StreamPictureSizeInfo::output> mSize;
    std::shared_ptr<C2StreamMaxPictureSizeTuning::output> mMaxSize;
    std::shared_ptr<C2StreamMaxBufferSizeInfo::input> mMaxInputSize;
    std::shared_ptr<C2StreamColorInfo::output> mColorInfo;
    std::shared_ptr<C2StreamColorAspectsInfo::input> mCodedColorAspects;
    std::shared_ptr<C2StreamColorAspectsTuning::output> mDefaultColorAspects;
    std::shared_ptr<C2StreamColorAspectsInfo::output> mColorAspects;
    std::shared_ptr<C2StreamPixelFormatInfo::output> mPixelFormat;
    std::shared_ptr<C2StreamUsageTuning::output> mUsage;
};

}  // namespace android::pc
