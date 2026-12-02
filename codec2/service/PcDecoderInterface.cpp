/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "PcDecoderInterface"
#include <log/log.h>

#include "PcDecoderInterface.h"

#include <algorithm>

#include <media/stagefright/foundation/MediaDefs.h>
#include <system/graphics.h>

namespace android::pc {

namespace {

constexpr size_t kMinInputBufferSize = 2 * 1024 * 1024;

}  // namespace

PcDecoderInterface::PcDecoderInterface(const std::shared_ptr<C2ReflectorHelper> &helper,
                                       const PcCodecTraits &traits, uint32_t maxWidth,
                                       uint32_t maxHeight)
    : SimpleInterface<void>::BaseParams(helper, traits.name, C2Component::KIND_DECODER,
                                        C2Component::DOMAIN_VIDEO, traits.mime) {
    const uint32_t sideWidth = clampSide(maxWidth);
    const uint32_t sideHeight = clampSide(maxHeight);
    const uint32_t step = traits.sizeStep;

    noPrivateBuffers();
    noInputReferences();
    noInputLatency();
    noTimeStretch();

    // How many frames the decoder holds before it shows the first one. It is raised to the stream's
    // real need when the bridge reports the format; until then the worst case, so the framework never
    // sizes its buffer queue below what the first frames need. A codec that shows a frame as soon as
    // its data is decoded holds none.
    addParameter(DefineParam(mActualOutputDelay, C2_PARAMKEY_OUTPUT_DELAY)
                         .withDefault(new C2PortActualDelayTuning::output(
                                 traits.isReordering ? kMaxOutputDelay : 0))
                         .withFields({C2F(mActualOutputDelay, value).inRange(0, kMaxOutputDelay)})
                         .withSetter(Setter<decltype(*mActualOutputDelay)>::StrictValueWithNoDeps)
                         .build());

    // The decoder reads its output blocks as reference frames: up to the whole DPB at once, and a
    // long-term reference for as long as the stream wants.
    addParameter(DefineParam(mMaxOutputReferenceAge, C2_PARAMKEY_OUTPUT_MAX_REFERENCE_AGE)
                         .withConstValue(new C2StreamMaxReferenceAgeTuning::output(0u, UINT32_MAX))
                         .build());

    addParameter(
            DefineParam(mMaxOutputReferenceCount, C2_PARAMKEY_OUTPUT_MAX_REFERENCE_COUNT)
                    .withDefault(new C2StreamMaxReferenceCountTuning::output(0u, kMaxOutputDelay))
                    .withFields({C2F(mMaxOutputReferenceCount, value).inRange(0, kMaxOutputDelay)})
                    .withSetter(Setter<decltype(*mMaxOutputReferenceCount)>::StrictValueWithNoDeps)
                    .build());

    addParameter(DefineParam(mAttrib, C2_PARAMKEY_COMPONENT_ATTRIBUTES)
                         .withConstValue(new C2ComponentAttributesSetting(
                                 C2Component::ATTRIB_IS_TEMPORAL))
                         .build());

    // The coded size is rounded up to whole blocks; this is the part that is shown.
    addParameter(DefineParam(mSize, C2_PARAMKEY_PICTURE_SIZE)
                         .withDefault(new C2StreamPictureSizeInfo::output(0u, 320, 240))
                         .withFields({
                                 C2F(mSize, width).inRange(2, sideWidth, step),
                                 C2F(mSize, height).inRange(2, sideHeight, step),
                         })
                         .withSetter(SizeSetter)
                         .build());

    addParameter(DefineParam(mMaxSize, C2_PARAMKEY_MAX_PICTURE_SIZE)
                         .withDefault(new C2StreamMaxPictureSizeTuning::output(0u, 320, 240))
                         .withFields({
                                 C2F(mMaxSize, width).inRange(2, sideWidth, step),
                                 C2F(mMaxSize, height).inRange(2, sideHeight, step),
                         })
                         .withSetter(MaxPictureSizeSetter, mSize)
                         .build());

    // The profiles and levels of the table: vaQueryConfigProfiles says which profiles a driver has,
    // not which levels, so these are the ones the codec's hardware decoders have in common.
    addParameter(DefineParam(mProfileLevel, C2_PARAMKEY_PROFILE_LEVEL)
                         .withDefault(new C2StreamProfileLevelInfo::input(
                                 0u, static_cast<C2Config::profile_t>(traits.defaultProfile),
                                 static_cast<C2Config::level_t>(traits.defaultLevel)))
                         .withFields({C2F(mProfileLevel, profile).oneOf(traits.profiles),
                                      C2F(mProfileLevel, level).oneOf(traits.levels)})
                         .withSetter(ProfileLevelSetter, mSize)
                         .build());

    addParameter(DefineParam(mMaxInputSize, C2_PARAMKEY_INPUT_MAX_BUFFER_SIZE)
                         .withDefault(new C2StreamMaxBufferSizeInfo::input(0u, kMinInputBufferSize))
                         .withFields({C2F(mMaxInputSize, value).any()})
                         .calculatedAs(MaxInputSizeSetter, mMaxSize)
                         .build());

    helper->addStructDescriptors<C2ChromaOffsetStruct>();
    std::shared_ptr<C2StreamColorInfo::output> defaultColorInfo =
            C2StreamColorInfo::output::AllocShared({C2ChromaOffsetStruct::ITU_YUV_420_0()}, 0u,
                                                   8u /* bitDepth */, C2Color::YUV_420);
    addParameter(DefineParam(mColorInfo, C2_PARAMKEY_CODED_COLOR_INFO)
                         .withConstValue(defaultColorInfo)
                         .build());

    addParameter(
            DefineParam(mDefaultColorAspects, C2_PARAMKEY_DEFAULT_COLOR_ASPECTS)
                    .withDefault(new C2StreamColorAspectsTuning::output(
                            0u, C2Color::RANGE_UNSPECIFIED, C2Color::PRIMARIES_UNSPECIFIED,
                            C2Color::TRANSFER_UNSPECIFIED, C2Color::MATRIX_UNSPECIFIED))
                    .withFields({C2F(mDefaultColorAspects, range)
                                         .inRange(C2Color::RANGE_UNSPECIFIED, C2Color::RANGE_OTHER),
                                 C2F(mDefaultColorAspects, primaries)
                                         .inRange(C2Color::PRIMARIES_UNSPECIFIED,
                                                  C2Color::PRIMARIES_OTHER),
                                 C2F(mDefaultColorAspects, transfer)
                                         .inRange(C2Color::TRANSFER_UNSPECIFIED,
                                                  C2Color::TRANSFER_OTHER),
                                 C2F(mDefaultColorAspects, matrix)
                                         .inRange(C2Color::MATRIX_UNSPECIFIED,
                                                  C2Color::MATRIX_OTHER)})
                    .withSetter(ClampAspectsSetter)
                    .build());

    // TODO: fill this from the stream's colour description (VUI, AV1 sequence header). The bridge does
    // not report it, so the stream's aspects stay unspecified and the defaults above apply, as the
    // platform's decoders do when a stream has none.
    addParameter(
            DefineParam(mCodedColorAspects, C2_PARAMKEY_VUI_COLOR_ASPECTS)
                    .withDefault(new C2StreamColorAspectsInfo::input(
                            0u, C2Color::RANGE_LIMITED, C2Color::PRIMARIES_UNSPECIFIED,
                            C2Color::TRANSFER_UNSPECIFIED, C2Color::MATRIX_UNSPECIFIED))
                    .withFields({C2F(mCodedColorAspects, range)
                                         .inRange(C2Color::RANGE_UNSPECIFIED, C2Color::RANGE_OTHER),
                                 C2F(mCodedColorAspects, primaries)
                                         .inRange(C2Color::PRIMARIES_UNSPECIFIED,
                                                  C2Color::PRIMARIES_OTHER),
                                 C2F(mCodedColorAspects, transfer)
                                         .inRange(C2Color::TRANSFER_UNSPECIFIED,
                                                  C2Color::TRANSFER_OTHER),
                                 C2F(mCodedColorAspects, matrix)
                                         .inRange(C2Color::MATRIX_UNSPECIFIED,
                                                  C2Color::MATRIX_OTHER)})
                    .withSetter(ClampCodedAspectsSetter)
                    .build());

    addParameter(
            DefineParam(mColorAspects, C2_PARAMKEY_COLOR_ASPECTS)
                    .withDefault(new C2StreamColorAspectsInfo::output(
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
                    .withSetter(ColorAspectsSetter, mDefaultColorAspects, mCodedColorAspects)
                    .build());

    // CCodec sets CPU_READ here when the app reads the frames itself instead of showing them.
    addParameter(DefineParam(mUsage, C2_PARAMKEY_OUTPUT_STREAM_USAGE)
                         .withDefault(new C2StreamUsageTuning::output(0u, 0u))
                         .withFields({C2F(mUsage, value).any()})
                         .withSetter(Setter<decltype(*mUsage)>::NonStrictValueWithNoDeps)
                         .build());

    // The bridge decodes into NV12, which the flexible format covers.
    addParameter(DefineParam(mPixelFormat, C2_PARAMKEY_PIXEL_FORMAT)
                         .withConstValue(new C2StreamPixelFormatInfo::output(
                                 0u, HAL_PIXEL_FORMAT_YCBCR_420_888))
                         .build());
}

uint64_t PcDecoderInterface::getOutputUsage() {
    Lock lock = this->lock();
    return mUsage->value;
}

C2R PcDecoderInterface::SizeSetter(bool mayBlock, const C2P<C2StreamPictureSizeInfo::output> &oldMe,
                               C2P<C2StreamPictureSizeInfo::output> &me) {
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

C2R PcDecoderInterface::MaxPictureSizeSetter(bool mayBlock,
                                         C2P<C2StreamMaxPictureSizeTuning::output> &me,
                                         const C2P<C2StreamPictureSizeInfo::output> &size) {
    (void)mayBlock;
    me.set().width = c2_min(c2_max(me.v.width, size.v.width), kMaxSide);
    me.set().height = c2_min(c2_max(me.v.height, size.v.height), kMaxSide);
    return C2R::Ok();
}

C2R PcDecoderInterface::MaxInputSizeSetter(bool mayBlock, C2P<C2StreamMaxBufferSizeInfo::input> &me,
                                       const C2P<C2StreamMaxPictureSizeTuning::output> &maxSize) {
    (void)mayBlock;
    // A compression ratio of 2, as the platform's decoders assume.
    me.set().value = c2_max(
            (((maxSize.v.width + 63) / 64) * ((maxSize.v.height + 63) / 64) * 3072),
            kMinInputBufferSize);
    return C2R::Ok();
}

C2R PcDecoderInterface::ProfileLevelSetter(bool mayBlock, C2P<C2StreamProfileLevelInfo::input> &me,
                                       const C2P<C2StreamPictureSizeInfo::output> &size) {
    (void)mayBlock;
    (void)size;
    (void)me;
    return C2R::Ok();
}

C2R PcDecoderInterface::ClampAspectsSetter(bool mayBlock, C2P<C2StreamColorAspectsTuning::output> &me) {
    (void)mayBlock;
    me.set().range = c2_min(me.v.range, C2Color::RANGE_OTHER);
    me.set().primaries = c2_min(me.v.primaries, C2Color::PRIMARIES_OTHER);
    me.set().transfer = c2_min(me.v.transfer, C2Color::TRANSFER_OTHER);
    me.set().matrix = c2_min(me.v.matrix, C2Color::MATRIX_OTHER);
    return C2R::Ok();
}

C2R PcDecoderInterface::ClampCodedAspectsSetter(bool mayBlock,
                                            C2P<C2StreamColorAspectsInfo::input> &me) {
    (void)mayBlock;
    me.set().range = c2_min(me.v.range, C2Color::RANGE_OTHER);
    me.set().primaries = c2_min(me.v.primaries, C2Color::PRIMARIES_OTHER);
    me.set().transfer = c2_min(me.v.transfer, C2Color::TRANSFER_OTHER);
    me.set().matrix = c2_min(me.v.matrix, C2Color::MATRIX_OTHER);
    return C2R::Ok();
}

C2R PcDecoderInterface::ColorAspectsSetter(bool mayBlock, C2P<C2StreamColorAspectsInfo::output> &me,
                                       const C2P<C2StreamColorAspectsTuning::output> &def,
                                       const C2P<C2StreamColorAspectsInfo::input> &coded) {
    (void)mayBlock;
    // The stream's value where it gave one, the default for the rest.
    me.set().range = coded.v.range == C2Color::RANGE_UNSPECIFIED ? def.v.range : coded.v.range;
    me.set().primaries = coded.v.primaries == C2Color::PRIMARIES_UNSPECIFIED
                                 ? def.v.primaries
                                 : coded.v.primaries;
    me.set().transfer = coded.v.transfer == C2Color::TRANSFER_UNSPECIFIED ? def.v.transfer
                                                                          : coded.v.transfer;
    me.set().matrix =
            coded.v.matrix == C2Color::MATRIX_UNSPECIFIED ? def.v.matrix : coded.v.matrix;
    return C2R::Ok();
}

}  // namespace android::pc
