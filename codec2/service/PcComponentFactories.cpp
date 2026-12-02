/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "PcComponentFactory.h"

#include <C2Config.h>
#include <SimpleC2Interface.h>
#include <media/stagefright/foundation/MediaDefs.h>

#include "PcCodecTraits.h"
#include "PcDecoder.h"
#include "PcDecoderInterface.h"
#include "PcEncoder.h"
#include "PcEncoderInterface.h"
#include "pc_vadec.h"
#include "pc_vaenc.h"

namespace android::pc {

namespace {

constexpr c2_node_id_t kNodeId = 0;

class PcDecoderFactory : public PcComponentFactory {
public:
    explicit PcDecoderFactory(const PcCodecTraits &traits) : mTraits(traits) {}

    const char *getName() const override { return mTraits.name; }
    const char *getLabel() const override { return mTraits.label; }

    std::optional<PcNodeCaps> probe(const char *node) const override {
        pc_vadec_caps caps = {};
        // False for a missing node, a driver without VA-API and one that does not decode the codec.
        if (!pc_vadec_query_caps(node, mTraits.codec, &caps)) return std::nullopt;
        PcNodeCaps result;
        result.minWidth = caps.min_width;
        result.minHeight = caps.min_height;
        result.maxWidth = caps.max_width;
        result.maxHeight = caps.max_height;
        return result;
    }

    std::shared_ptr<C2Component> createComponent(const std::shared_ptr<C2ReflectorHelper> &helper,
                                                 const PcRenderNode &node) const override {
        return std::make_shared<PcDecoder>(mTraits, kNodeId, makeInterface(helper, node), node.path);
    }

    std::shared_ptr<C2ComponentInterface> createInterface(
            const std::shared_ptr<C2ReflectorHelper> &helper,
            const PcRenderNode &node) const override {
        return std::make_shared<SimpleInterface<PcDecoderInterface>>(
                mTraits.name, kNodeId, makeInterface(helper, node));
    }

private:
    std::shared_ptr<PcDecoderInterface> makeInterface(
            const std::shared_ptr<C2ReflectorHelper> &helper, const PcRenderNode &node) const {
        return std::make_shared<PcDecoderInterface>(helper, mTraits, node.caps.maxWidth,
                                                    node.caps.maxHeight);
    }

    const PcCodecTraits &mTraits;
};

// The H.264 encoder; the library has no other codec yet (HEVC is declared, not written).
class PcAvcEncoderFactory : public PcComponentFactory {
public:
    const char *getName() const override { return "c2.pc.avc.encoder"; }
    const char *getLabel() const override { return "H.264 encoding"; }

    std::optional<PcNodeCaps> probe(const char *node) const override {
        pc_vaenc_caps caps = {};
        if (!pc_vaenc_query(node, PC_VAENC_H264, &caps) || !caps.is_supported) return std::nullopt;
        PcNodeCaps result;
        result.minWidth = caps.min_width;
        result.minHeight = caps.min_height;
        result.maxWidth = caps.max_width;
        result.maxHeight = caps.max_height;
        result.isVbr = caps.is_vbr;
        result.isRgbaInput = caps.is_rgba_input;
        return result;
    }

    std::shared_ptr<C2Component> createComponent(const std::shared_ptr<C2ReflectorHelper> &helper,
                                                 const PcRenderNode &node) const override {
        return std::make_shared<PcEncoder>(getName(), kNodeId, makeInterface(helper, node),
                                           node.path);
    }

    std::shared_ptr<C2ComponentInterface> createInterface(
            const std::shared_ptr<C2ReflectorHelper> &helper,
            const PcRenderNode &node) const override {
        return std::make_shared<SimpleInterface<PcEncoderInterface>>(
                getName(), kNodeId, makeInterface(helper, node));
    }

private:
    std::shared_ptr<PcEncoderInterface> makeInterface(
            const std::shared_ptr<C2ReflectorHelper> &helper, const PcRenderNode &node) const {
        return std::make_shared<PcEncoderInterface>(helper, getName(), MEDIA_MIMETYPE_VIDEO_AVC,
                                                    node.caps);
    }
};

PcComponentFactoryList makeFactories() {
    PcComponentFactoryList list;
    for (const PcCodecTraits &traits : listCodecTraits()) {
        list.push_back(std::make_unique<PcDecoderFactory>(traits));
    }
    list.push_back(std::make_unique<PcAvcEncoderFactory>());
    return list;
}

}  // namespace

// Built on first use: the mime types are variables of libstagefright_foundation, not constants.
const PcComponentFactoryList &listComponentFactories() {
    static const PcComponentFactoryList kFactories = makeFactories();
    return kFactories;
}

const PcComponentFactory *findComponentFactory(const std::string &name) {
    for (const auto &factory : listComponentFactories()) {
        if (name == factory->getName()) return factory.get();
    }
    return nullptr;
}

}  // namespace android::pc
