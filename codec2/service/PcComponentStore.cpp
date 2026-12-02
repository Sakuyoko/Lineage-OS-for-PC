/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "PcComponentStore"
#include <log/log.h>

#include "PcComponentStore.h"

#include <string.h>

#include <algorithm>

#include <C2Config.h>
#include <cutils/properties.h>
#include <util/C2InterfaceUtils.h>

#include "PcComponentFactory.h"
#include "PcProber.h"
#include "PcRenderNodes.h"

namespace android::pc {

namespace {

// The software codecs are 512 (C2Store.cpp), and a smaller number comes first: apps get the hardware.
// Not AV1's: its 10-bit streams have the profile of the 8-bit ones, and the bridge refuses them, so it is
// only picked by name. persist.vendor.pc.hwvideo=0 (and a restart) puts the software first again, for a PC whose
// driver turns out not to work.
constexpr C2Component::rank_t kRankFirst = 128;
constexpr C2Component::rank_t kRankLast = 1024;
constexpr char kSwitch[] = "persist.vendor.pc.hwvideo";
constexpr char kAv1Decoder[] = "c2.pc.av1.decoder";

C2Component::rank_t findRank(const std::string &component) {
    const bool isFirst = component != kAv1Decoder && property_get_bool(kSwitch, true);
    return isFirst ? kRankFirst : kRankLast;
}

}  // namespace

// The parameters every store has, as the example service declares them.
class PcComponentStore::Interface : public C2InterfaceHelper {
public:
    explicit Interface(const std::shared_ptr<C2ReflectorHelper> &helper)
        : C2InterfaceHelper(helper) {
        setDerivedInstance(this);

        addParameter(DefineParam(mIonUsageInfo, "ion-usage")
                             .withDefault(new C2StoreIonUsageInfo())
                             .withFields({C2F(mIonUsageInfo, usage)
                                                  .flags({C2MemoryUsage::CPU_READ |
                                                          C2MemoryUsage::CPU_WRITE}),
                                          C2F(mIonUsageInfo, capacity).inRange(0, UINT32_MAX, 1024),
                                          C2F(mIonUsageInfo, heapMask).any(),
                                          C2F(mIonUsageInfo, allocFlags).flags({}),
                                          C2F(mIonUsageInfo, minAlignment).equalTo(0)})
                             .withSetter(SetIonUsage)
                             .build());

        addParameter(DefineParam(mDmaBufUsageInfo, "dmabuf-usage")
                             .withDefault(C2StoreDmaBufUsageInfo::AllocShared(128))
                             .withFields({
                                     C2F(mDmaBufUsageInfo, m.usage)
                                             .flags({C2MemoryUsage::CPU_READ |
                                                     C2MemoryUsage::CPU_WRITE}),
                                     C2F(mDmaBufUsageInfo, m.capacity).inRange(0, UINT32_MAX, 1024),
                                     C2F(mDmaBufUsageInfo, m.allocFlags).flags({}),
                                     C2F(mDmaBufUsageInfo, m.heapName).any(),
                             })
                             .withSetter(SetDmaBufUsage)
                             .build());
    }

private:
    static C2R SetIonUsage(bool /* mayBlock */, C2P<C2StoreIonUsageInfo> &me) {
        me.set().heapMask = ~0;
        me.set().allocFlags = 0;
        me.set().minAlignment = 0;
        return C2R::Ok();
    }

    static C2R SetDmaBufUsage(bool /* mayBlock */, C2P<C2StoreDmaBufUsageInfo> &me) {
        strncpy(me.set().m.heapName, "system", me.v.flexCount());
        me.set().m.allocFlags = 0;
        return C2R::Ok();
    }

    std::shared_ptr<C2StoreIonUsageInfo> mIonUsageInfo;
    std::shared_ptr<C2StoreDmaBufUsageInfo> mDmaBufUsageInfo;
};

PcComponentStore::PcComponentStore(bool isEnabled)
    : mIsEnabled(isEnabled), mReflectorHelper(std::make_shared<C2ReflectorHelper>()),
      mInterface(std::make_shared<Interface>(mReflectorHelper)) {}

C2String PcComponentStore::getName() const {
    return "pc";
}

const std::optional<PcRenderNode> &PcComponentStore::renderNodeFor(
        const PcComponentFactory &factory) const {
    std::lock_guard<std::mutex> lock(mProbeLock);
    auto found = mRenderNodes.find(factory.getName());
    if (found != mRenderNodes.end()) return found->second;
    found = mRenderNodes.emplace(factory.getName(), askNode(factory)).first;
    const std::optional<PcRenderNode> &node = found->second;
    ALOGI("%s on the GPU: %s", factory.getLabel(),
          node ? node->path.c_str() : "no render node does it");
    return node;
}

std::optional<PcRenderNode> PcComponentStore::askNode(const PcComponentFactory &factory) const {
    if (!mIsEnabled) return std::nullopt;
    const PcComponentFactoryList &factories = listComponentFactories();
    const auto found = std::find_if(factories.begin(), factories.end(),
                                    [&factory](const auto &f) { return f.get() == &factory; });
    return PcProber::get().ask(static_cast<size_t>(found - factories.begin()));
}

c2_status_t PcComponentStore::createComponent(C2String name,
                                              std::shared_ptr<C2Component> *const component) {
    component->reset();
    const PcComponentFactory *factory = findComponentFactory(name);
    if (factory == nullptr) return C2_NOT_FOUND;
    const std::optional<PcRenderNode> &node = renderNodeFor(*factory);
    if (!node) return C2_NOT_FOUND;
    *component = factory->createComponent(mReflectorHelper, *node);
    return C2_OK;
}

c2_status_t PcComponentStore::createInterface(
        C2String name, std::shared_ptr<C2ComponentInterface> *const interface) {
    interface->reset();
    const PcComponentFactory *factory = findComponentFactory(name);
    if (factory == nullptr) return C2_NOT_FOUND;
    const std::optional<PcRenderNode> &node = renderNodeFor(*factory);
    if (!node) return C2_NOT_FOUND;
    *interface = factory->createInterface(mReflectorHelper, *node);
    return C2_OK;
}

std::vector<std::shared_ptr<const C2Component::Traits>> PcComponentStore::listComponents() {
    std::vector<std::shared_ptr<const C2Component::Traits>> list;
    for (const auto &factory : listComponentFactories()) {
        std::shared_ptr<C2ComponentInterface> interface;
        if (createInterface(factory->getName(), &interface) != C2_OK) continue;
        auto traits = std::make_shared<C2Component::Traits>();
        if (!C2InterfaceUtils::FillTraitsFromInterface(traits.get(), interface)) continue;
        traits->rank = findRank(factory->getName());
        list.push_back(traits);
    }
    return list;
}

c2_status_t PcComponentStore::copyBuffer(std::shared_ptr<C2GraphicBuffer>,
                                         std::shared_ptr<C2GraphicBuffer>) {
    return C2_OMITTED;
}

c2_status_t PcComponentStore::query_sm(
        const std::vector<C2Param *> &stackParams,
        const std::vector<C2Param::Index> &heapParamIndices,
        std::vector<std::unique_ptr<C2Param>> *const heapParams) const {
    return mInterface->query(stackParams, heapParamIndices, C2_MAY_BLOCK, heapParams);
}

c2_status_t PcComponentStore::config_sm(
        const std::vector<C2Param *> &params,
        std::vector<std::unique_ptr<C2SettingResult>> *const failures) {
    return mInterface->config(params, C2_MAY_BLOCK, failures);
}

std::shared_ptr<C2ParamReflector> PcComponentStore::getParamReflector() const {
    return mReflectorHelper;
}

c2_status_t PcComponentStore::querySupportedParams_nb(
        std::vector<std::shared_ptr<C2ParamDescriptor>> *const params) const {
    return mInterface->querySupportedParams(params);
}

c2_status_t PcComponentStore::querySupportedValues_sm(
        std::vector<C2FieldSupportedValuesQuery> &fields) const {
    return mInterface->querySupportedValues(fields, C2_MAY_BLOCK);
}

}  // namespace android::pc
