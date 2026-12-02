/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

// A VA-API display on a render node, and what the driver behind it can encode.
#pragma once

#include <stdint.h>
#include <va/va.h>

#include <memory>
#include <optional>

#include "H264Headers.h"
#include "pc_vaenc.h"

namespace pcvaenc {

class VaDevice {
public:
    // NULL when the node does not open or libva does not start on it.
    static std::unique_ptr<VaDevice> open(const char *render_node);
    ~VaDevice();

    VaDevice(const VaDevice &) = delete;
    VaDevice &operator=(const VaDevice &) = delete;

    VADisplay display() const { return display_; }
    // Mesa's drivers (radeonsi) say so in the vendor string; they sync across contexts by
    // themselves.
    bool isMesa() const { return is_mesa_; }
    // Neither libva nor the drivers tell the smallest size: radeonsi refuses less than 128 in a
    // side (si_get.c, PIPE_VIDEO_CAP_MIN_WIDTH), and vaCreateContext fails with it.
    uint32_t getMinSize() const;

private:
    VaDevice(int fd, VADisplay display, bool is_mesa)
        : fd_(fd), display_(display), is_mesa_(is_mesa) {}

    int fd_;
    VADisplay display_;
    bool is_mesa_;
};

// The entrypoint, profile and rate control the encoder will use.
struct H264Selection {
    H264Profile profile;
    VAEntrypoint entrypoint;
    enum pc_vaenc_rate_mode rate_mode;
    uint32_t va_rate_control;
    bool is_vbr;
    // VA_ENC_PACKED_HEADER_*: the headers the encoder writes.
    uint32_t packed_headers;
    uint32_t max_width;
    uint32_t max_height;
};

// Whichever of the low power and the normal encoder offers the rate control (or its neighbour:
// CBR and VBR stand in for each other), with the best profile up to the highest asked for. Empty when none does.
std::optional<H264Selection> findH264Selection(const VaDevice &device,
                                               enum pc_vaenc_rate_mode rate_mode,
                                               enum pc_vaenc_profile highest);

// The GPU can convert RGB32 frames to NV12 (VA video processing).
bool hasVideoProcessing(const VaDevice &device);

}  // namespace pcvaenc
