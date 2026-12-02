/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>

#include <functional>
#include <optional>
#include <string>

namespace android::pc {

/* What a driver says about the work a component asks of it. A size it does not give is 0. */
struct PcNodeCaps {
    uint32_t minWidth = 0;
    uint32_t minHeight = 0;
    uint32_t maxWidth = 0;
    uint32_t maxHeight = 0;
    // Encoders only: a real VBR, and RGBA or BGRA frames converted on the GPU.
    bool isVbr = false;
    bool isRgbaInput = false;
};

struct PcRenderNode {
    std::string path;
    // What its driver says about the codec it was found for.
    PcNodeCaps caps;
};

// Nothing for a missing node, a driver without VA-API and one that does not do the work.
using PcNodeProbe = std::function<std::optional<PcNodeCaps>(const char *node)>;

/*
 * The first of /dev/dri/renderD128..135 the probe accepts, or nothing. TODO: with two GPUs the
 * component and gralloc may pick different ones, and the buffers then cannot be imported.
 */
std::optional<PcRenderNode> findRenderNode(const PcNodeProbe &probe);

}  // namespace android::pc
