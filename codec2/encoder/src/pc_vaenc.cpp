/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

// The C interface of pc_vaenc.h: it only hands the calls to the encoder.

#include "pc_vaenc.h"

#include <iterator>
#include <memory>

#include "VaDevice.h"
#include "VaEncoder.h"

using pcvaenc::VaDevice;
using pcvaenc::VaEncoder;

struct pc_vaenc {
    std::unique_ptr<VaEncoder> encoder;
};

namespace {

// What each codec has: HEVC is declared, not written.
bool queryH264(const VaDevice &device, pc_vaenc_caps *caps) {
    auto selection = pcvaenc::findH264Selection(device, PC_VAENC_CBR, PC_VAENC_PROFILE_BEST);
    if (!selection) return false;
    caps->is_supported = true;
    caps->is_rgba_input = pcvaenc::hasVideoProcessing(device);
    caps->is_vbr = selection->is_vbr;
    caps->is_low_power = selection->entrypoint == VAEntrypointEncSliceLP;
    caps->min_width = device.getMinSize();
    caps->min_height = device.getMinSize();
    caps->max_width = selection->max_width;
    caps->max_height = selection->max_height;
    return true;
}

bool queryUnsupported(const VaDevice &, pc_vaenc_caps *) {
    return false;
}

using QueryFn = bool (*)(const VaDevice &, pc_vaenc_caps *);

// Indexed by pc_vaenc_codec.
const QueryFn kQueries[] = {queryH264, queryUnsupported};

}  // namespace

bool pc_vaenc_query(const char *render_node, enum pc_vaenc_codec codec,
                    struct pc_vaenc_caps *caps) {
    *caps = {};
    if (!render_node || static_cast<size_t>(codec) >= std::size(kQueries)) return false;
    auto device = VaDevice::open(render_node);
    return device && kQueries[codec](*device, caps);
}

struct pc_vaenc *pc_vaenc_open(const char *render_node, const struct pc_vaenc_config *config,
                               const struct pc_vaenc_callbacks *callbacks) {
    if (!render_node || !config || !callbacks) return nullptr;
    auto device = VaDevice::open(render_node);
    if (!device) return nullptr;
    auto encoder = VaEncoder::create(std::move(device), *config, *callbacks);
    if (!encoder) return nullptr;
    return new pc_vaenc{std::move(encoder)};
}

void pc_vaenc_get_csd(const struct pc_vaenc *enc, const uint8_t **data, size_t *size) {
    enc->encoder->getCsd(data, size);
}

enum pc_vaenc_status pc_vaenc_submit(struct pc_vaenc *enc, const struct pc_vaenc_frame *frame,
                                     uint64_t timestamp, bool is_force_idr) {
    return enc->encoder->submit(*frame, timestamp, is_force_idr);
}

enum pc_vaenc_status pc_vaenc_next_packet(struct pc_vaenc *enc, struct pc_vaenc_packet *packet) {
    return enc->encoder->nextPacket(packet);
}

enum pc_vaenc_status pc_vaenc_set_bitrate(struct pc_vaenc *enc, uint32_t bitrate) {
    return enc->encoder->setBitrate(bitrate);
}

enum pc_vaenc_status pc_vaenc_flush(struct pc_vaenc *enc) {
    return enc->encoder->flush();
}

void pc_vaenc_close(struct pc_vaenc *enc) {
    delete enc;
}
