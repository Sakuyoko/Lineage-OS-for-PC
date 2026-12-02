/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>

#include <memory>

#include <C2Config.h>
#include <SimpleC2Interface.h>

#include "PcRenderNodes.h"
#include "pc_vaenc.h"

namespace android::pc {

/* What the encoder is opened with, read from the interface in one go. */
struct PcEncoderConfig {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t bitrate = 0;
    pc_vaenc_rate_mode rateMode = PC_VAENC_CBR;
    uint32_t fpsNum = 30;
    uint32_t fpsDen = 1;
    // Frames between two sync frames; 0 means only the first and the ones asked for.
    uint32_t syncFrames = 0;
    // Every sync frame starts with the SPS and PPS.
    bool isPrependHeader = false;
    pc_vaenc_profile profile = PC_VAENC_PROFILE_BEST;
    bool isSyncRequested = false;
};

/*
 * The parameters of the H.264 encoder component. The limits are what the render node's driver says
 * (PcNodeCaps); the profile, the level and the bitrate modes are what the library produces.
 */
class PcEncoderInterface : public SimpleInterface<void>::BaseParams {
public:
    PcEncoderInterface(const std::shared_ptr<C2ReflectorHelper> &helper, const char *name,
                       const char *mime, const PcNodeCaps &caps);

    PcEncoderConfig readConfig() const;

    /* The GPU converts RGBA and BGRA frames: the encoder may take them. */
    bool isRgbaInput() const { return mIsRgbaInput; }

private:
    static C2R SizeSetter(bool mayBlock, const C2P<C2StreamPictureSizeInfo::input> &oldMe,
                          C2P<C2StreamPictureSizeInfo::input> &me);
    static C2R FrameRateSetter(bool mayBlock, C2P<C2StreamFrameRateInfo::output> &me);
    static C2R ProfileLevelSetter(bool mayBlock, C2P<C2StreamProfileLevelInfo::output> &me,
                                  const C2P<C2StreamPictureSizeInfo::input> &size,
                                  const C2P<C2StreamFrameRateInfo::output> &frameRate);
    static C2R ColorAspectsSetter(bool mayBlock, C2P<C2StreamColorAspectsInfo::input> &me);

    std::shared_ptr<C2StreamUsageTuning::input> mUsage;
    std::shared_ptr<C2StreamPictureSizeInfo::input> mSize;
    std::shared_ptr<C2StreamPixelFormatInfo::input> mPixelFormat;
    std::shared_ptr<C2StreamFrameRateInfo::output> mFrameRate;
    std::shared_ptr<C2StreamBitrateModeTuning::output> mBitrateMode;
    std::shared_ptr<C2StreamBitrateInfo::output> mBitrate;
    std::shared_ptr<C2StreamProfileLevelInfo::output> mProfileLevel;
    std::shared_ptr<C2StreamRequestSyncFrameTuning::output> mRequestSync;
    std::shared_ptr<C2StreamSyncFrameIntervalTuning::output> mSyncFramePeriod;
    std::shared_ptr<C2PrependHeaderModeSetting> mPrependHeader;
    std::shared_ptr<C2StreamColorAspectsInfo::input> mColorAspects;
    std::shared_ptr<C2StreamColorAspectsInfo::output> mCodedColorAspects;

    const bool mIsRgbaInput;
};

}  // namespace android::pc
