/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "PcRenderNodes.h"

namespace android::pc {

namespace {

constexpr int kFirstRenderMinor = 128;
constexpr int kLastRenderMinor = 135;

}  // namespace

std::optional<PcRenderNode> findRenderNode(const PcNodeProbe &probe) {
    for (int minor = kFirstRenderMinor; minor <= kLastRenderMinor; minor++) {
        const std::string node = "/dev/dri/renderD" + std::to_string(minor);
        std::optional<PcNodeCaps> caps = probe(node.c_str());
        if (caps) return PcRenderNode{node, *caps};
    }
    return std::nullopt;
}

}  // namespace android::pc
