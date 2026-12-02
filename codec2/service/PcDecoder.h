/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>

#include <atomic>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <SimpleC2Interface.h>

#include "PcCodecTraits.h"
#include "PcComponentBase.h"
#include "PcDecoderInterface.h"
#include "PcOutputBlocks.h"
#include "pc_vadec.h"

namespace android::pc {

/*
 * Decoding on the GPU through the VA-API bridge: H.264, HEVC, VP8, VP9 and AV1, one class. What
 * differs from codec to codec is in the PcCodecTraits it is made with.
 *
 * Threads: see PcComponentBase. The bridge is opened, used and closed only from the worker thread,
 * and so are the alloc and release callbacks, which the bridge calls from inside its own calls.
 */
class PcDecoder : public PcComponentBase {
public:
    PcDecoder(const PcCodecTraits &traits, c2_node_id_t id,
              const std::shared_ptr<PcDecoderInterface> &intf, std::string renderNode);
    ~PcDecoder() override;

protected:
    c2_status_t onInit() override;
    c2_status_t onStop() override;
    void onReset() override;
    void onRelease() override;
    c2_status_t onFlush_sm() override;
    void process(const std::unique_ptr<C2Work> &work,
                 const std::shared_ptr<C2BlockPool> &pool) override;
    c2_status_t drain(uint32_t drainMode, const std::shared_ptr<C2BlockPool> &pool) override;

private:
    enum class Feed { Done, Interrupted, Failed, TimedOut };

    struct StreamFormat {
        uint32_t codedWidth = 0;
        uint32_t codedHeight = 0;
        bool isKnown() const { return codedWidth != 0 && codedHeight != 0; }
    };

    // A work that expects frames: the bridge gives them back by frameIndex, later and out of order.
    struct Awaiting {
        uint32_t expected = 0;
        uint32_t delivered = 0;
    };

    struct ConfigUpdate {
        C2StreamPictureSizeInfo::output size;
        C2PortActualDelayTuning::output delay;
        C2StreamMaxReferenceCountTuning::output references;
    };

    // Bridge callbacks.
    static bool allocThunk(void *ctx, pc_vadec_buffer *out);
    static void releaseThunk(void *ctx, uint64_t id);
    bool allocBlock(pc_vadec_buffer *out);
    void releaseBlock(uint64_t id);

    // Bridge and pool life.
    c2_status_t ensureOpen();
    void closeBridge();

    // One work.
    void processCurrent(const std::unique_ptr<C2Work> &work);
    Feed feed(uint64_t index, const uint8_t *data, size_t size, uint64_t epoch);
    void endFailedFeed(const std::unique_ptr<C2Work> &work, Feed outcome);
    void keepConfig(const uint8_t *data, size_t size);
    Feed feedKeptConfig(uint64_t index, uint64_t epoch);
    bool recover(const std::unique_ptr<C2Work> &work);
    bool isSkipped();
    void finishCurrent(const std::unique_ptr<C2Work> &work, uint64_t index, bool isEos);
    bool drainBridge();

    // Events.
    static constexpr int kEventsFailed = -1;
    int takeEvents(bool isDelivering);
    void onFormat(const pc_vadec_event &event);
    void onFrame(const pc_vadec_event &event, bool isDelivering);
    void sendConfigUpdate();

    // Who waits for what.
    void expect(uint64_t index, uint32_t pictures);
    void forget(uint64_t index);
    bool isCurrent(uint64_t index) const;
    bool isCurrentEos(uint64_t index) const;
    void deliver(uint64_t index, const std::shared_ptr<C2Buffer> &buffer);
    void sendFrame(uint64_t index, const std::shared_ptr<C2Buffer> &buffer, bool isLast);
    void completeEmpty(uint64_t index);
    void completeLeftovers(uint64_t keep);
    void failAwaiting(c2_status_t status);
    void retireStale();

    const PcCodecTraits &mTraits;
    const std::shared_ptr<PcDecoderInterface> mIntf;
    const std::string mRenderNode;

    // Worker thread only, from here on.
    pc_vadec *mDec = nullptr;
    HeldBlocks mBlocks;
    StreamFormat mFormat;
    uint32_t mOutputDelay = kMaxOutputDelay;
    bool mIsWaitingKey = true;
    bool mIsFailed = false;
    int mFailuresInARow = 0;
    bool mIsRecovering = false;
    int mSkippedInARow = 0;
    // The parameter sets, and whether a decoder just opened has yet to be told them.
    std::vector<uint8_t> mConfig;
    bool mIsConfigDue = false;
    bool mIsAllocFatal = false;
    std::optional<ConfigUpdate> mUpdate;
    std::map<uint64_t, Awaiting> mAwaiting;
    std::deque<uint64_t> mAwaitingOrder;
    const std::unique_ptr<C2Work> *mCurrent = nullptr;
    bool mIsCurrentDone = false;
    // Stands in for the current work when there is none (drain): the base class looks at its index.
    std::unique_ptr<C2Work> mNoWork;
};

}  // namespace android::pc
