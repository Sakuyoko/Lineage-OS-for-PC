/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>

#include <atomic>
#include <list>
#include <memory>

#include <SimpleC2Component.h>

namespace android::pc {

// A pool or allocator that has no buffer for now: wait and ask again.
bool isTransient(c2_status_t err);

// The work goes back with this result and no output.
void failWork(const std::unique_ptr<C2Work> &work, c2_status_t status);

// The work goes back done, with no output but its end of stream flag.
void fillEmptyWork(const std::unique_ptr<C2Work> &work);

/*
 * What the GPU components share. Threads: SimpleC2Component runs onInit, process, drain, onFlush_sm,
 * onStop, onReset and onRelease on its one ALooper thread (a WorkHandler message each; stop, reset
 * and release wait for it), and the GPU library is opened, used and closed only from those. Only
 * flush_sm, stop, reset and release run on the caller's thread: they bump an atomic, which wakes a
 * work that waits for buffers, so the caller is not kept waiting.
 */
class PcComponentBase : public SimpleC2Component {
public:
    c2_status_t flush_sm(flush_mode_t mode,
                         std::list<std::unique_ptr<C2Work>> *const flushedWork) override;
    c2_status_t stop() override;
    c2_status_t reset() override;
    c2_status_t release() override;

protected:
    // defaultPoolId is the output pool when the interface names none.
    PcComponentBase(const std::shared_ptr<C2ComponentInterface> &intf,
                    C2BlockPool::local_id_t defaultPoolId);

    // The output block pool, kept once got (worker thread only).
    c2_status_t ensurePool();
    void interrupt() { mInterruptEpoch.fetch_add(1); }

    std::shared_ptr<C2BlockPool> mPool;

    // Any thread.
    std::atomic<uint64_t> mInterruptEpoch{0};

private:
    C2BlockPool::local_id_t readOutputPoolId();

    const C2BlockPool::local_id_t mDefaultPoolId;
};

}  // namespace android::pc
