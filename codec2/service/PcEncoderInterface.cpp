/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "PcEncoderInterface"
#include <log/log.h>

#include "PcEncoderInterface.h"

#include <algorithm>
#include <iterator>
#include <numeric>
#include <vector>

#include <C2Buffer.h>
#include <system/graphics.h>

#include "PcSizeLimits.h"

namespace android::pc {

namespace {

constexpr uint32_t kDefaultWidth = 320;
constexpr uint32_t kDefaultHeight = 240;
constexpr float kDefaultFrameRate = 30.f;
constexpr float kMinFrameRate = 1.f;
constexpr float kMaxFrameRate = 240.f;
constexpr uint32_t kDefaultBitrate = 1000000;
constexpr uint32_t kMaxBitrate = 240000000;
constexpr int64_t kDefaultSyncIntervalUs = 1000000;
// The frame rate goes to the library as a fraction; thousandths cover 29.97 and 59.94.
constexpr uint32_t kFrameRateDenominator = 1000;

// What the library writes, as H264Headers.cpp has it (Table A-1): a level is the smallest that holds
// the size and the rate, so the interface says the same level the stream will have.
struct LevelRow {
    C2Config::level_t level;
    uint32_t maxFrameMbs;
    uint32_t maxMbsPerSecond;
};

constexpr LevelRow kLevels[] = {
        {C2Config::LEVEL_AVC_3, 1620, 40500},    {C2Config::LEVEL_AVC_3_1, 3600, 108000},
        {C2Config::LEVEL_AVC_3_2, 5120, 216000}, {C2Config::LEVEL_AVC_4, 8192, 245760},
        {C2Config::LEVEL_AVC_4_2, 8704, 522240}, {C2Config::LEVEL_AVC_5, 22080, 589824},
        {C2Config::LEVEL_AVC_5_1, 36864, 983040}, {C2Config::LEVEL_AVC_5_2, 36864, 2073600},
};

struct RateModeRow {
    uint32_t c2Mode;
    pc_vaenc_rate_mode mode;
};

// CQ is left out: the library's CQP takes a quantizer, and the framework's quality has no honest
// mapping to it.
constexpr RateModeRow kRateModes[] = {
        {C2Config::BITRATE_VARIABLE, PC_VAENC_VBR},
        {C2Config::BITRATE_CONST, PC_VAENC_CBR},
};

void splitFrameRate(float fps, uint32_t *num, uint32_t *den) {
    const uint32_t scaled = static_cast<uint32_t>(fps * kFrameRateDenominator + 0.5f);
    const uint32_t divisor = std::gcd(scaled, kFrameRateDenominator);
    *num = scaled / divisor;
    *den = kFrameRateDenominator / divisor;
}

C2Config::level_t findLevel(uint32_t width, uint32_t height, float fps) {
    uint32_t num = 0;
    uint32_t den = 1;
    splitFrameRate(fps, &num, &den);
    const uint64_t frameMbs = static_cast<uint64_t>((width + 15) / 16) * ((height + 15) / 16);
    const uint64_t mbsPerSecond = frameMbs * num / den;
    for (const LevelRow &row : kLevels) {
        if (frameMbs <= row.maxFrameMbs && mbsPerSecond <= row.maxMbsPerSecond) return row.level;
    }
    return kLevels[std::size(kLevels) - 1].level;
}

pc_vaenc_rate_mode findRateMode(uint32_t c2Mode) {
    for (const RateModeRow &row : kRateModes) {
        if (row.c2Mode == c2Mode) return row.mode;
    }
    return PC_VAENC_CBR;
}

// A negative value or INT64_MAX is no interval; 0 is every frame.
uint32_t countSyncFrames(int64_t intervalUs, float fps) {
    if (intervalUs < 0 || intervalUs == INT64_MAX) return 0;
    const double frames = intervalUs / 1e6 * fps + 0.5;
    return static_cast<uint32_t>(std::clamp(frames, 1.0, static_cast<double>(UINT32_MAX)));
}

uint32_t alignUpToEven(uint32_t value) {
    return (value + 1) & ~1u;
}

struct ProfileRow {
    uint32_t profile;
    pc_vaenc_profile highest;
};

constexpr ProfileRow kProfiles[] = {
        {C2Config::PROFILE_AVC_HIGH, PC_VAENC_PROFILE_BEST},
        {C2Config::PROFILE_AVC_MAIN, PC_VAENC_PROFILE_MAIN},
        {C2Config::PROFILE_AVC_CONSTRAINED_BASELINE, PC_VAENC_PROFILE_BASELINE},
        {C2Config::PROFILE_AVC_BASELINE, PC_VAENC_PROFILE_BASELINE},
};

std::vector<uint32_t> listProfiles() {
    std::vector<uint32_t> profiles;
    for (const ProfileRow &row : kProfiles) profiles.push_back(row.profile);
    return profiles;
}

pc_vaenc_profile findProfile(uint32_t profile) {
    for (const ProfileRow &row : kProfiles) {
        if (row.profile == profile) return row.highest;
    }
    return PC_VAENC_PROFILE_BEST;
}

}  // namespace

PcEncoderInterface::PcEncoderInterface(const std::shared_ptr<C2ReflectorHelper> &helper,
                                       const char *name, const char *mime, const PcNodeCaps &caps)
    : SimpleInterface<void>::BaseParams(helper, name, C2Component::KIND_ENCODER,
                                        C2Component::DOMAIN_VIDEO, mime),
      mIsRgbaInput(caps.isRgbaInput) {
    const uint32_t minWidth = alignUpToEven(std::max(caps.minWidth, 2u));
    const uint32_t minHeight = alignUpToEven(std::max(caps.minHeight, 2u));
    const uint32_t maxWidth = clampSide(caps.maxWidth);
    const uint32_t maxHeight = clampSide(caps.maxHeight);

    noPrivateBuffers();
    noInputReferences();
    noOutputReferences();
    noInputLatency();
    noOutputLatency();
    noTimeStretch();

    // Pictures are read in the GPU, never by the CPU: the buffers the framework (or a surface)
    // allocates must be ones the video engine and the GPU can read, and that is all.
    addParameter(DefineParam(mUsage, C2_PARAMKEY_INPUT_STREAM_USAGE)
                         .withConstValue(new C2StreamUsageTuning::input(
                                 0u, C2AndroidMemoryUsage::HW_CODEC_READ |
                                             C2AndroidMemoryUsage::HW_TEXTURE_READ))
                         .build());

    addParameter(DefineParam(mAttrib, C2_PARAMKEY_COMPONENT_ATTRIBUTES)
                         .withConstValue(new C2ComponentAttributesSetting(
                                 C2Component::ATTRIB_IS_TEMPORAL))
                         .build());

    addParameter(DefineParam(mSize, C2_PARAMKEY_PICTURE_SIZE)
                         .withDefault(new C2StreamPictureSizeInfo::input(
                                 0u, std::clamp(kDefaultWidth, minWidth, maxWidth),
                                 std::clamp(kDefaultHeight, minHeight, maxHeight)))
                         .withFields({
                                 C2F(mSize, width).inRange(minWidth, maxWidth, 2u),
                                 C2F(mSize, height).inRange(minHeight, maxHeight, 2u),
                         })
                         .withSetter(SizeSetter)
                         .build());

    // What a surface (SurfaceFlinger's virtual display, screenrecord, the camera, WebRTC) or a
    // ByteBuffer client hands over. Anything else is refused when the frame comes (PcInputFrames).
    std::vector<uint32_t> pixelFormats = {HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED,
                                          HAL_PIXEL_FORMAT_YCBCR_420_888};
    if (mIsRgbaInput) pixelFormats.push_back(HAL_PIXEL_FORMAT_RGBA_8888);
    addParameter(DefineParam(mPixelFormat, C2_PARAMKEY_PIXEL_FORMAT)
                         .withDefault(new C2StreamPixelFormatInfo::input(
                                 0u, HAL_PIXEL_FORMAT_YCBCR_420_888))
                         .withFields({C2F(mPixelFormat, value).oneOf(pixelFormats)})
                         .withSetter(Setter<decltype(*mPixelFormat)>::StrictValueWithNoDeps)
                         .build());

    addParameter(DefineParam(mFrameRate, C2_PARAMKEY_FRAME_RATE)
                         .withDefault(new C2StreamFrameRateInfo::output(0u, kDefaultFrameRate))
                         .withFields({C2F(mFrameRate, value).greaterThan(0.)})
                         .withSetter(FrameRateSetter)
                         .build());

    // The library runs a real VBR only when the driver has one; otherwise it runs CBR for both.
    std::vector<uint32_t> bitrateModes = {C2Config::BITRATE_CONST};
    if (caps.isVbr) bitrateModes.push_back(C2Config::BITRATE_VARIABLE);
    addParameter(DefineParam(mBitrateMode, C2_PARAMKEY_BITRATE_MODE)
                         .withDefault(new C2StreamBitrateModeTuning::output(
                                 0u, caps.isVbr ? C2Config::BITRATE_VARIABLE
                                                : C2Config::BITRATE_CONST))
                         .withFields({C2F(mBitrateMode, value).oneOf(bitrateModes)})
                         .withSetter(Setter<decltype(*mBitrateMode)>::StrictValueWithNoDeps)
                         .build());

    addParameter(DefineParam(mBitrate, C2_PARAMKEY_BITRATE)
                         .withDefault(new C2StreamBitrateInfo::output(0u, kDefaultBitrate))
                         .withFields({C2F(mBitrate, value).inRange(1, kMaxBitrate)})
                         .withSetter(Setter<decltype(*mBitrate)>::NonStrictValueWithNoDeps)
                         .build());

    // The library writes the profile that is asked for, or a lower one the driver has, and its level
    // follows the size and the rate: the level is the one that fits, whatever is asked for.
    std::vector<uint32_t> levels;
    for (const LevelRow &row : kLevels) levels.push_back(row.level);
    addParameter(DefineParam(mProfileLevel, C2_PARAMKEY_PROFILE_LEVEL)
                         .withDefault(new C2StreamProfileLevelInfo::output(
                                 0u, C2Config::PROFILE_AVC_HIGH,
                                 findLevel(kDefaultWidth, kDefaultHeight, kDefaultFrameRate)))
                         .withFields({C2F(mProfileLevel, profile).oneOf(listProfiles()),
                                      C2F(mProfileLevel, level).oneOf(levels)})
                         .withSetter(ProfileLevelSetter, mSize, mFrameRate)
                         .build());

    // The encoder takes it as the request for the next frame to be an IDR frame, and clears it.
    addParameter(DefineParam(mRequestSync, C2_PARAMKEY_REQUEST_SYNC_FRAME)
                         .withDefault(new C2StreamRequestSyncFrameTuning::output(0u, C2_FALSE))
                         .withFields({C2F(mRequestSync, value).oneOf({C2_FALSE, C2_TRUE})})
                         .withSetter(Setter<decltype(*mRequestSync)>::NonStrictValueWithNoDeps)
                         .build());

    addParameter(DefineParam(mSyncFramePeriod, C2_PARAMKEY_SYNC_FRAME_INTERVAL)
                         .withDefault(new C2StreamSyncFrameIntervalTuning::output(
                                 0u, kDefaultSyncIntervalUs))
                         .withFields({C2F(mSyncFramePeriod, value).any()})
                         .withSetter(Setter<decltype(*mSyncFramePeriod)>::StrictValueWithNoDeps)
                         .build());

    // The library puts the SPS and PPS in front of every IDR frame; without the request, the
    // component takes them off the front and the stream carries them in the csd only.
    addParameter(DefineParam(mPrependHeader, C2_PARAMKEY_PREPEND_HEADER_MODE)
                         .withDefault(new C2PrependHeaderModeSetting(C2Config::PREPEND_HEADER_TO_NONE))
                         .withFields({C2F(mPrependHeader, value)
                                              .oneOf({C2Config::PREPEND_HEADER_TO_NONE,
                                                      C2Config::PREPEND_HEADER_TO_ALL_SYNC})})
                         .withSetter(Setter<decltype(*mPrependHeader)>::StrictValueWithNoDeps)
                         .build());

    // What the app says the pictures are. The library converts RGB with BT.709 limited range
    // whatever it is told, and writes that in the stream.
    addParameter(
            DefineParam(mColorAspects, C2_PARAMKEY_COLOR_ASPECTS)
                    .withDefault(new C2StreamColorAspectsInfo::input(
                            0u, C2Color::RANGE_UNSPECIFIED, C2Color::PRIMARIES_UNSPECIFIED,
                            C2Color::TRANSFER_UNSPECIFIED, C2Color::MATRIX_UNSPECIFIED))
                    .withFields({C2F(mColorAspects, range)
                                         .inRange(C2Color::RANGE_UNSPECIFIED, C2Color::RANGE_OTHER),
                                 C2F(mColorAspects, primaries)
                                         .inRange(C2Color::PRIMARIES_UNSPECIFIED,
                                                  C2Color::PRIMARIES_OTHER),
                                 C2F(mColorAspects, transfer)
                                         .inRange(C2Color::TRANSFER_UNSPECIFIED,
                                                  C2Color::TRANSFER_OTHER),
                                 C2F(mColorAspects, matrix)
                                         .inRange(C2Color::MATRIX_UNSPECIFIED,
                                                  C2Color::MATRIX_OTHER)})
                    .withSetter(ColorAspectsSetter)
                    .build());

    addParameter(DefineParam(mCodedColorAspects, C2_PARAMKEY_VUI_COLOR_ASPECTS)
                         .withConstValue(new C2StreamColorAspectsInfo::output(
                                 0u, C2Color::RANGE_LIMITED, C2Color::PRIMARIES_BT709,
                                 C2Color::TRANSFER_170M, C2Color::MATRIX_BT709))
                         .build());
}

PcEncoderConfig PcEncoderInterface::readConfig() const {
    Lock lock = this->lock();
    PcEncoderConfig config;
    config.width = mSize->width;
    config.height = mSize->height;
    config.bitrate = mBitrate->value;
    config.rateMode = findRateMode(mBitrateMode->value);
    splitFrameRate(mFrameRate->value, &config.fpsNum, &config.fpsDen);
    config.syncFrames = countSyncFrames(mSyncFramePeriod->value, mFrameRate->value);
    config.isPrependHeader = mPrependHeader->value == C2Config::PREPEND_HEADER_TO_ALL_SYNC;
    config.profile = findProfile(mProfileLevel->profile);
    config.isSyncRequested = mRequestSync->value == C2_TRUE;
    return config;
}

C2R PcEncoderInterface::SizeSetter(bool mayBlock,
                                   const C2P<C2StreamPictureSizeInfo::input> &oldMe,
                                   C2P<C2StreamPictureSizeInfo::input> &me) {
    (void)mayBlock;
    C2R res = C2R::Ok();
    if (!me.F(me.v.width).supportsAtAll(me.v.width)) {
        res = res.plus(C2SettingResultBuilder::BadValue(me.F(me.v.width)));
        me.set().width = oldMe.v.width;
    }
    if (!me.F(me.v.height).supportsAtAll(me.v.height)) {
        res = res.plus(C2SettingResultBuilder::BadValue(me.F(me.v.height)));
        me.set().height = oldMe.v.height;
    }
    return res;
}

C2R PcEncoderInterface::FrameRateSetter(bool mayBlock, C2P<C2StreamFrameRateInfo::output> &me) {
    (void)mayBlock;
    me.set().value = std::clamp(me.v.value, kMinFrameRate, kMaxFrameRate);
    return C2R::Ok();
}

C2R PcEncoderInterface::ProfileLevelSetter(bool mayBlock,
                                           C2P<C2StreamProfileLevelInfo::output> &me,
                                           const C2P<C2StreamPictureSizeInfo::input> &size,
                                           const C2P<C2StreamFrameRateInfo::output> &frameRate) {
    (void)mayBlock;
    if (!me.F(me.v.profile).supportsAtAll(me.v.profile)) me.set().profile = C2Config::PROFILE_AVC_HIGH;
    me.set().level = findLevel(size.v.width, size.v.height, frameRate.v.value);
    return C2R::Ok();
}

C2R PcEncoderInterface::ColorAspectsSetter(bool mayBlock, C2P<C2StreamColorAspectsInfo::input> &me) {
    (void)mayBlock;
    me.set().range = c2_min(me.v.range, C2Color::RANGE_OTHER);
    me.set().primaries = c2_min(me.v.primaries, C2Color::PRIMARIES_OTHER);
    me.set().transfer = c2_min(me.v.transfer, C2Color::TRANSFER_OTHER);
    me.set().matrix = c2_min(me.v.matrix, C2Color::MATRIX_OTHER);
    return C2R::Ok();
}

}  // namespace android::pc
