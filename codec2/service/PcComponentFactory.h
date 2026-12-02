/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <C2Component.h>
#include <util/C2InterfaceHelper.h>

#include "PcRenderNodes.h"

namespace android::pc {

/*
 * One component of the store: what it is called, which render node can run it, and how it is made.
 * The store knows no codec and no direction; each row of the table (see listComponentFactories)
 * brings its own.
 */
class PcComponentFactory {
public:
    virtual ~PcComponentFactory() = default;

    virtual const char *getName() const = 0;
    // For the log.
    virtual const char *getLabel() const = 0;

    // What the driver of the node says about this component's work, or nothing when it cannot do it.
    virtual std::optional<PcNodeCaps> probe(const char *node) const = 0;

    virtual std::shared_ptr<C2Component> createComponent(
            const std::shared_ptr<C2ReflectorHelper> &helper, const PcRenderNode &node) const = 0;
    virtual std::shared_ptr<C2ComponentInterface> createInterface(
            const std::shared_ptr<C2ReflectorHelper> &helper, const PcRenderNode &node) const = 0;
};

using PcComponentFactoryList = std::vector<std::unique_ptr<const PcComponentFactory>>;

// The decoders of PcCodecTraits, then the encoders.
const PcComponentFactoryList &listComponentFactories();

// Null when no component of the store has this name.
const PcComponentFactory *findComponentFactory(const std::string &name);

}  // namespace android::pc
