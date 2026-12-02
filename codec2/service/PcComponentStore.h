/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <C2Component.h>
#include <util/C2InterfaceHelper.h>

#include "PcComponentFactory.h"
#include "PcRenderNodes.h"

namespace android::pc {

/*
 * The components this PC's GPU runs: the decoders of PcCodecTraits and the H.264 encoder, each one
 * listed only when the driver of some render node can do its work (the table is in
 * PcComponentFactory). Which GPU is looked at when the framework first asks, not at start, so the
 * service is up for the service manager at once; with a GPU that does none of them (NVIDIA without a
 * VA-API driver, VMware, no driver) the list is empty and the service just idles.
 */
class PcComponentStore : public C2ComponentStore {
public:
    /* Not enabled: the service is there, for who waits for it, with no component. */
    explicit PcComponentStore(bool isEnabled);
    ~PcComponentStore() override = default;

    C2String getName() const override;
    c2_status_t createComponent(C2String name,
                                std::shared_ptr<C2Component> *const component) override;
    c2_status_t createInterface(C2String name,
                                std::shared_ptr<C2ComponentInterface> *const interface) override;
    std::vector<std::shared_ptr<const C2Component::Traits>> listComponents() override;
    c2_status_t copyBuffer(std::shared_ptr<C2GraphicBuffer> src,
                           std::shared_ptr<C2GraphicBuffer> dst) override;
    c2_status_t query_sm(const std::vector<C2Param *> &stackParams,
                         const std::vector<C2Param::Index> &heapParamIndices,
                         std::vector<std::unique_ptr<C2Param>> *const heapParams) const override;
    c2_status_t config_sm(const std::vector<C2Param *> &params,
                          std::vector<std::unique_ptr<C2SettingResult>> *const failures) override;
    std::shared_ptr<C2ParamReflector> getParamReflector() const override;
    c2_status_t querySupportedParams_nb(
            std::vector<std::shared_ptr<C2ParamDescriptor>> *const params) const override;
    c2_status_t querySupportedValues_sm(
            std::vector<C2FieldSupportedValuesQuery> &fields) const override;

private:
    class Interface;

    // The render node whose driver can run the component, found once for each component.
    const std::optional<PcRenderNode> &renderNodeFor(const PcComponentFactory &factory) const;

    std::optional<PcRenderNode> askNode(const PcComponentFactory &factory) const;

    const bool mIsEnabled;
    std::shared_ptr<C2ReflectorHelper> mReflectorHelper;
    std::shared_ptr<Interface> mInterface;
    mutable std::mutex mProbeLock;
    mutable std::map<std::string, std::optional<PcRenderNode>> mRenderNodes;
};

}  // namespace android::pc
