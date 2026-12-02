/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "PcComponentBase"
#include <log/log.h>

#include "PcComponentBase.h"

#include <vector>

#include <C2PlatformSupport.h>

namespace android::pc {

bool isTransient(c2_status_t err) {
    return err == C2_BLOCKING || err == C2_TIMED_OUT || err == C2_NO_MEMORY;
}

void failWork(const std::unique_ptr<C2Work> &work, c2_status_t status) {
    work->result = status;
    work->workletsProcessed = 1u;
}

void fillEmptyWork(const std::unique_ptr<C2Work> &work) {
    uint32_t flags = 0;
    if (work->input.flags & C2FrameData::FLAG_END_OF_STREAM) flags |= C2FrameData::FLAG_END_OF_STREAM;
    work->worklets.front()->output.flags = static_cast<C2FrameData::flags_t>(flags);
    work->worklets.front()->output.buffers.clear();
    work->worklets.front()->output.ordinal = work->input.ordinal;
    work->workletsProcessed = 1u;
    work->result = C2_OK;
}

PcComponentBase::PcComponentBase(const std::shared_ptr<C2ComponentInterface> &intf,
                                 C2BlockPool::local_id_t defaultPoolId)
    : SimpleC2Component(intf), mDefaultPoolId(defaultPoolId) {}

// ---------------------------------------------------------------------------------------------
// Calls from other threads: let a work that waits for buffers go.

c2_status_t PcComponentBase::flush_sm(flush_mode_t mode,
                                      std::list<std::unique_ptr<C2Work>> *const flushedWork) {
    interrupt();
    return SimpleC2Component::flush_sm(mode, flushedWork);
}

c2_status_t PcComponentBase::stop() {
    interrupt();
    return SimpleC2Component::stop();
}

c2_status_t PcComponentBase::reset() {
    interrupt();
    return SimpleC2Component::reset();
}

c2_status_t PcComponentBase::release() {
    interrupt();
    return SimpleC2Component::release();
}

// ---------------------------------------------------------------------------------------------
// Worker thread.

C2BlockPool::local_id_t PcComponentBase::readOutputPoolId() {
    std::vector<std::unique_ptr<C2Param>> params;
    c2_status_t err = intf()->query_vb({}, {C2PortBlockPoolsTuning::output::PARAM_TYPE},
                                       C2_DONT_BLOCK, &params);
    if (err != C2_OK && err != C2_BAD_INDEX) ALOGD("query err = %d", err);
    if (params.empty()) return mDefaultPoolId;
    auto *pools = C2PortBlockPoolsTuning::output::From(params[0].get());
    return pools != nullptr && pools->flexCount() >= 1 ? pools->m.values[0] : mDefaultPoolId;
}

// SimpleC2Component only hands process() a pool that waits forever when it has no buffer, so the
// component asks for the same pool itself and keeps the non-blocking one.
c2_status_t PcComponentBase::ensurePool() {
    if (mPool != nullptr) return C2_OK;
    return GetCodec2BlockPool(readOutputPoolId(), shared_from_this(), &mPool);
}

}  // namespace android::pc
