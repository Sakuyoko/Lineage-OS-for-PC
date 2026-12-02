/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "PcDecoder"
#include <log/log.h>

#include "PcDecoder.h"

#include <inttypes.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <vector>

#include <C2Debug.h>
#include <C2PlatformSupport.h>
#include <hardware/gralloc.h>
#include <system/graphics.h>

namespace android::pc {

namespace {

using Clock = std::chrono::steady_clock;

// How long a decode may wait for the framework to give output buffers back before the work fails.
// A slow display holds a few frames for a few vsyncs; two seconds is far past that.
constexpr auto kAllocPatience = std::chrono::seconds(2);
constexpr useconds_t kRetrySleepUs = 1000;
// Buffers the pool may hand back that the decoder still reads, tried before giving up for now.
constexpr int kMaxRejectedBlocks = 8;
constexpr uint64_t kNoIndex = UINT64_MAX;
// Broken data makes the decoder start again at the next key frame; this many times in a row without a
// frame is not broken data but a stream, or a driver, that does not work.
constexpr int kMaxFailuresInARow = 8;
// Pictures skipped while looking for that key frame. Some streams have none (they refresh a part of the
// picture at a time): past this the decoder is given what comes.
constexpr int kMaxSkippedInARow = 300;
// Parameter sets take a few hundred bytes: past this they are not parameter sets.
constexpr size_t kMaxConfigBytes = 64 * 1024;

// gralloc.h has no decoder usage; this is android.hardware.graphics.common BufferUsage::VIDEO_DECODER,
// which minigbm turns into BO_USE_HW_VIDEO_DECODER.
constexpr uint64_t kVideoDecoderUsage = 1ull << 22;
constexpr uint64_t kBlockUsage =
        kVideoDecoderUsage | GRALLOC_USAGE_HW_TEXTURE | GRALLOC_USAGE_HW_COMPOSER;

}  // namespace

PcDecoder::PcDecoder(const PcCodecTraits &traits, c2_node_id_t id,
                     const std::shared_ptr<PcDecoderInterface> &intf, std::string renderNode)
    : PcComponentBase(
              std::make_shared<SimpleInterface<PcDecoderInterface>>(traits.name, id, intf),
              C2BlockPool::BASIC_GRAPHIC),
      mTraits(traits),
      mIntf(intf),
      mRenderNode(std::move(renderNode)),
      mNoWork(std::make_unique<C2Work>()) {
    mNoWork->input.ordinal.frameIndex = c2_cntr64_t(kNoIndex);
}

PcDecoder::~PcDecoder() {
    // release() closes the bridge on the worker thread; this is only for a component dropped without it.
    closeBridge();
}

// ---------------------------------------------------------------------------------------------
// Worker thread: life cycle.

c2_status_t PcDecoder::onInit() {
    return ensureOpen();
}

c2_status_t PcDecoder::onStop() {
    closeBridge();
    mPool.reset();
    mConfig.clear();
    mIsFailed = false;
    mIsRecovering = false;
    mFailuresInARow = 0;
    return C2_OK;
}

void PcDecoder::onReset() {
    (void)onStop();
}

void PcDecoder::onRelease() {
    (void)onStop();
}

c2_status_t PcDecoder::onFlush_sm() {
    // The base class has already given every queued and pending work back.
    mAwaiting.clear();
    mAwaitingOrder.clear();
    mIsFailed = false;
    mIsWaitingKey = true;
    if (mDec == nullptr) return C2_OK;
    if (pc_vadec_flush(mDec) != PC_VADEC_OK || takeEvents(false) == kEventsFailed) {
        // The next work opens it again.
        closeBridge();
        return C2_OK;
    }
    ALOGV("flushed, the decoder still holds %zu buffers", mBlocks.size());
    return C2_OK;
}

c2_status_t PcDecoder::ensureOpen() {
    if (mDec != nullptr) return C2_OK;
    pc_vadec_callbacks callbacks = {.ctx = this, .alloc = &allocThunk, .release = &releaseThunk};
    mDec = pc_vadec_open(mRenderNode.c_str(), mTraits.codec, &callbacks);
    if (mDec == nullptr) {
        ALOGE("%s does not open a %s decoder", mRenderNode.c_str(), mTraits.label);
        return C2_CORRUPTED;
    }
    mIsWaitingKey = true;
    mIsAllocFatal = false;
    mIsConfigDue = !mConfig.empty();
    return C2_OK;
}

void PcDecoder::closeBridge() {
    if (mDec != nullptr) {
        pc_vadec_close(mDec);  // gives back every buffer through the release callback
        mDec = nullptr;
    }
    mBlocks.clear();
    mFormat = {};
    mIsWaitingKey = true;
    mAwaiting.clear();
    mAwaitingOrder.clear();
}

// ---------------------------------------------------------------------------------------------
// Worker thread: the bridge's callbacks.

bool PcDecoder::allocThunk(void *ctx, pc_vadec_buffer *out) {
    return static_cast<PcDecoder *>(ctx)->allocBlock(out);
}

void PcDecoder::releaseThunk(void *ctx, uint64_t id) {
    static_cast<PcDecoder *>(ctx)->releaseBlock(id);
}

bool PcDecoder::allocBlock(pc_vadec_buffer *out) {
    // Before the FORMAT event there is no size to ask for: the bridge answers AGAIN, the events come,
    // and the next call has it.
    if (!mFormat.isKnown() || mPool == nullptr) return false;
    const C2MemoryUsage usage(kBlockUsage | mIntf->getOutputUsage());
    // A buffer the pool recycles while the decoder still reads it is held here until a free one
    // comes, so the pool cannot hand the same one out again meanwhile.
    std::vector<std::shared_ptr<C2GraphicBlock>> rejected;
    for (int attempt = 0; attempt <= kMaxRejectedBlocks; attempt++) {
        std::shared_ptr<C2GraphicBlock> block;
        c2_status_t err = mPool->fetchGraphicBlock(mFormat.codedWidth, mFormat.codedHeight,
                                                   HAL_PIXEL_FORMAT_YCBCR_420_888, usage, &block);
        if (err != C2_OK) {
            mIsAllocFatal = !isTransient(err);
            return false;
        }
        std::optional<ImportedBlock> imported = importBlock(*block);
        if (!imported) {
            mIsAllocFatal = true;
            return false;
        }
        if (mBlocks.contains(imported->info.id)) {
            freeImport(imported->imported);
            rejected.push_back(std::move(block));
            continue;
        }
        *out = imported->info;
        mBlocks.insert(out->id, std::move(block), imported->imported);
        return true;
    }
    return false;
}

void PcDecoder::releaseBlock(uint64_t id) {
    mBlocks.erase(id);
}

// ---------------------------------------------------------------------------------------------
// Worker thread: one work.

void PcDecoder::process(const std::unique_ptr<C2Work> &work,
                        const std::shared_ptr<C2BlockPool> &) {
    mCurrent = &work;
    mIsCurrentDone = false;
    processCurrent(work);
    mCurrent = nullptr;
}

void PcDecoder::processCurrent(const std::unique_ptr<C2Work> &work) {
    const uint64_t epoch = mInterruptEpoch.load();
    work->result = C2_OK;
    work->workletsProcessed = 0u;
    work->worklets.front()->output.flags = work->input.flags;
    if (mIsFailed) return failWork(work, C2_BAD_VALUE);

    C2ReadView readView = mDummyReadView;
    size_t size = 0;
    if (!work->input.buffers.empty()) {
        readView = work->input.buffers[0]->data().linearBlocks().front().map().get();
        size = readView.capacity();
        if (size != 0 && readView.error() != C2_OK) {
            work->result = readView.error();
            return;
        }
    }
    const uint8_t *data = size != 0 ? readView.data() : nullptr;

    const bool isConfig = (work->input.flags & C2FrameData::FLAG_CODEC_CONFIG) != 0;
    // VP8, VP9 and AV1 carry everything in the frames: the config work has nothing for the decoder.
    if (isConfig && !mTraits.hasConfigData) return fillEmptyWork(work);

    c2_status_t err = ensureOpen();
    if (err == C2_OK) err = ensurePool();
    if (err != C2_OK) return failWork(work, err);

    sendConfigUpdate();
    const uint64_t index = work->input.ordinal.frameIndex.peeku();
    const bool isEos = (work->input.flags & C2FrameData::FLAG_END_OF_STREAM) != 0;
    if (isConfig) keepConfig(data, size);
    const Feed restored = isConfig ? Feed::Done : feedKeptConfig(index, epoch);
    if (restored != Feed::Done) return endFailedFeed(work, restored);
    const InputSummary input = mTraits.scan(data, size, mIsWaitingKey);
    mIsWaitingKey = input.isWaitingKey;
    if (!isConfig && isSkipped()) {
        if (isEos) completeLeftovers(index);
        return fillEmptyWork(work);
    }
    expect(index, isConfig ? 0 : input.pictures);

    const Feed outcome = input.isFeedable ? feed(index, data, size, epoch) : Feed::Done;
    if (outcome != Feed::Done) return endFailedFeed(work, outcome);
    if (isEos && !drainBridge()) return endFailedFeed(work, Feed::Failed);
    if (isEos) completeLeftovers(index);
    finishCurrent(work, index, isEos);
    retireStale();
}

// Sends the data unit by unit (the bridge takes a NAL unit or an OBU a call). The bridge answers AGAIN
// while it has no output buffer: events are taken (they give frames back), and the same data is
// offered again for as long as anything moves or the patience lasts. Nothing in here waits for
// anything but a short sleep.
PcDecoder::Feed PcDecoder::feed(uint64_t index, const uint8_t *data, size_t size,
                                uint64_t epoch) {
    Clock::time_point deadline = Clock::now() + kAllocPatience;
    while (size > 0) {
        if (mInterruptEpoch.load() != epoch) return Feed::Interrupted;
        size_t used = 0;
        if (pc_vadec_decode(mDec, index, data, size, &used) == PC_VADEC_ERROR) return Feed::Failed;
        data += used;
        size -= used;
        const int events = takeEvents(true);
        if (events == kEventsFailed || mIsAllocFatal) return Feed::Failed;
        if (used > 0 || events > 0) {
            deadline = Clock::now() + kAllocPatience;
            continue;
        }
        if (Clock::now() > deadline) return Feed::TimedOut;
        usleep(kRetrySleepUs);
    }
    return Feed::Done;
}

void PcDecoder::endFailedFeed(const std::unique_ptr<C2Work> &work, Feed outcome) {
    if (outcome == Feed::Interrupted) {
        // A flush or stop wants the thread; the work goes back as one that was not done.
        return failWork(work, C2_NOT_FOUND);
    }
    if (outcome == Feed::Failed && recover(work)) return;
    const c2_status_t status = outcome == Feed::TimedOut ? C2_TIMED_OUT : C2_CORRUPTED;
    ALOGE("decoding failed (%d), closing the decoder", status);
    mIsFailed = true;
    failAwaiting(status);
    if (!mIsCurrentDone) failWork(work, status);
    closeBridge();
}

// What the decoder had to be told before the first picture, for when it is opened again: a file gives
// it once, at its beginning.
void PcDecoder::keepConfig(const uint8_t *data, size_t size) {
    mIsConfigDue = false;
    const bool isKept = std::search(mConfig.begin(), mConfig.end(), data, data + size) != mConfig.end();
    if (size == 0 || isKept) return;
    if (mConfig.size() + size > kMaxConfigBytes) mConfig.clear();
    mConfig.insert(mConfig.end(), data, data + size);
}

PcDecoder::Feed PcDecoder::feedKeptConfig(uint64_t index, uint64_t epoch) {
    if (!mIsConfigDue) return Feed::Done;
    mIsConfigDue = false;
    return feed(index, mConfig.data(), mConfig.size(), epoch);
}

// Broken data: the works that wait get no frame, as if the decoder had skipped them, and a new decoder
// goes on at the next key frame. False when that has been tried enough.
bool PcDecoder::recover(const std::unique_ptr<C2Work> &work) {
    if (mIsAllocFatal || ++mFailuresInARow > kMaxFailuresInARow) return false;
    ALOGW("broken data, starting again at the next key frame");
    completeLeftovers(work->input.ordinal.frameIndex.peeku());
    closeBridge();
    mIsRecovering = true;
    mSkippedInARow = 0;
    if (!mIsCurrentDone) fillEmptyWork(work);
    return true;
}

// The pictures after broken data lean on it: until a key frame they only make the decoder fail again.
bool PcDecoder::isSkipped() {
    if (!mIsRecovering) return false;
    mIsRecovering = mIsWaitingKey && ++mSkippedInARow <= kMaxSkippedInARow;
    return mIsRecovering;
}

void PcDecoder::finishCurrent(const std::unique_ptr<C2Work> &work, uint64_t index, bool isEos) {
    if (isEos) {
        // Its frames went out as incomplete ones; this one carries the end of the stream.
        forget(index);
        return fillEmptyWork(work);
    }
    if (mIsCurrentDone) return;
    // Waits in the base class's pending list until its frame comes out.
    if (mTraits.isReordering && mAwaiting.count(index) != 0) return;
    // A codec that shows a frame as soon as its data is decoded has given every frame this data has
    // by now, as the platform's software decoders do: no frame means a work with no output.
    forget(index);
    fillEmptyWork(work);
}

// Everything sent comes out as events, then the decoder wants a key frame again.
bool PcDecoder::drainBridge() {
    if (mDec == nullptr) return true;
    if (pc_vadec_flush(mDec) != PC_VADEC_OK) return false;
    if (takeEvents(true) == kEventsFailed) return false;
    mIsWaitingKey = true;
    return true;
}

c2_status_t PcDecoder::drain(uint32_t drainMode, const std::shared_ptr<C2BlockPool> &) {
    if (drainMode == NO_DRAIN) return C2_OK;
    if (drainMode == DRAIN_CHAIN) return C2_OMITTED;
    if (!drainBridge()) {
        mIsFailed = true;
        failAwaiting(C2_CORRUPTED);
        closeBridge();
        return C2_CORRUPTED;
    }
    completeLeftovers(kNoIndex);
    return C2_OK;
}

// ---------------------------------------------------------------------------------------------
// Worker thread: events.

int PcDecoder::takeEvents(bool isDelivering) {
    int count = 0;
    for (;;) {
        pc_vadec_event event = {};
        if (pc_vadec_next_event(mDec, &event) != PC_VADEC_OK) return kEventsFailed;
        if (event.type == PC_VADEC_NO_EVENT) return count;
        count++;
        if (event.type == PC_VADEC_FORMAT) {
            onFormat(event);
        } else {
            onFrame(event, isDelivering);
        }
    }
}

// New blocks are asked for at the new size from here on; the ones of the old size go back as the
// decoder drops them.
void PcDecoder::onFormat(const pc_vadec_event &event) {
    mFormat.codedWidth = event.coded_width;
    mFormat.codedHeight = event.coded_height;
    // The frames the decoder can hold before it shows one are what the framework has to allow for,
    // and the ones it keeps as references are what it has to leave alone. A codec without reordering
    // shows each frame at once: it holds none before showing, only references.
    const uint32_t references = std::min(event.min_frames, kMaxOutputDelay);
    mOutputDelay = mTraits.isReordering ? references : 0;

    ConfigUpdate update = {
            C2StreamPictureSizeInfo::output(0u, event.display_width, event.display_height),
            C2PortActualDelayTuning::output(mOutputDelay),
            C2StreamMaxReferenceCountTuning::output(0u, references),
    };
    std::vector<std::unique_ptr<C2SettingResult>> failures;
    c2_status_t err =
            mIntf->config({&update.size, &update.delay, &update.references}, C2_MAY_BLOCK, &failures);
    if (err != C2_OK) ALOGE("the format %ux%u is not accepted (%d)", event.display_width,
                            event.display_height, err);
    mUpdate = update;
    sendConfigUpdate();
}

void PcDecoder::onFrame(const pc_vadec_event &event, bool isDelivering) {
    const HeldBlock *held = mBlocks.find(event.id);
    std::shared_ptr<C2Buffer> buffer;
    if (held == nullptr) {
        ALOGE("the decoder shows buffer %" PRIu64 ", which is not held", event.id);
    } else if (isDelivering) {
        buffer = createGraphicBuffer(held->block,
                                     C2Rect(event.display_width, event.display_height));
        PcDecoderInterface::Lock lock = mIntf->lock();
        buffer->setInfo(mIntf->getColorAspects_l());
    }
    // The C2Buffer shares the block's pool data, so the framework's hold on the buffer does not
    // depend on the one in mBlocks; the decoder may drop the frame as soon as it likes.
    pc_vadec_put_frame(mDec, event.id);
    if (buffer == nullptr) return;
    mFailuresInARow = 0;
    deliver(event.timestamp, buffer);
}

// An update for the framework (picture size, output delay, references) rides on a work of its own
// that carries no frame, as the platform's software decoders do, so it is not held back by a frame
// still to come.
void PcDecoder::sendConfigUpdate() {
    if (!mUpdate || mCurrent == nullptr) return;
    const ConfigUpdate update = *mUpdate;
    mUpdate.reset();
    auto fillWork = [update](const std::unique_ptr<C2Work> &work) {
        C2FrameData &out = work->worklets.front()->output;
        out.flags = C2FrameData::FLAG_INCOMPLETE;
        out.buffers.clear();
        out.configUpdate.push_back(C2Param::Copy(update.size));
        out.configUpdate.push_back(C2Param::Copy(update.delay));
        out.configUpdate.push_back(C2Param::Copy(update.references));
        out.ordinal = work->input.ordinal;
        work->workletsProcessed = 1u;
        work->result = C2_OK;
    };
    cloneAndSend((*mCurrent)->input.ordinal.frameIndex.peeku(), *mCurrent, fillWork);
}

// ---------------------------------------------------------------------------------------------
// Worker thread: who waits for what.

void PcDecoder::expect(uint64_t index, uint32_t pictures) {
    forget(index);
    if (pictures == 0) return;
    mAwaiting[index] = {pictures, 0};
    mAwaitingOrder.push_back(index);
}

void PcDecoder::forget(uint64_t index) {
    if (mAwaiting.erase(index) == 0) return;
    std::erase(mAwaitingOrder, index);
}

bool PcDecoder::isCurrent(uint64_t index) const {
    return mCurrent != nullptr && (*mCurrent)->input.ordinal.frameIndex.peeku() == index;
}

bool PcDecoder::isCurrentEos(uint64_t index) const {
    return isCurrent(index) && ((*mCurrent)->input.flags & C2FrameData::FLAG_END_OF_STREAM) != 0;
}

// The bridge gives the frames in display order, each with the index it was sent with. A work with
// several pictures gets all but the last as incomplete outputs; the last one completes it.
void PcDecoder::deliver(uint64_t index, const std::shared_ptr<C2Buffer> &buffer) {
    auto it = mAwaiting.find(index);
    if (it == mAwaiting.end()) {
        ALOGW("a frame for work %" PRIu64 ", which waits for none", index);
        return;
    }
    it->second.delivered++;
    const bool isLast = it->second.delivered >= it->second.expected && !isCurrentEos(index);
    sendFrame(index, buffer, isLast);
    if (isLast) forget(index);

    // A work that got a frame but not all it expected (a field pair is two pictures and one frame)
    // is complete once the display order has moved on to another work.
    std::vector<uint64_t> partial;
    for (const auto &[other, awaiting] : mAwaiting) {
        if (other != index && awaiting.delivered > 0 && !isCurrentEos(other)) {
            partial.push_back(other);
        }
    }
    for (uint64_t other : partial) completeEmpty(other);
}

void PcDecoder::sendFrame(uint64_t index, const std::shared_ptr<C2Buffer> &buffer,
                          bool isLast) {
    auto fillWork = [buffer, isLast](const std::unique_ptr<C2Work> &work) {
        C2FrameData &out = work->worklets.front()->output;
        out.flags = isLast ? static_cast<C2FrameData::flags_t>(0) : C2FrameData::FLAG_INCOMPLETE;
        out.buffers.clear();
        out.buffers.push_back(buffer);
        out.ordinal = work->input.ordinal;
        work->workletsProcessed = 1u;
        work->result = C2_OK;
    };
    if (!isLast) return cloneAndSend(index, mCurrent != nullptr ? *mCurrent : mNoWork, fillWork);
    if (!isCurrent(index)) return finish(index, fillWork);
    fillWork(*mCurrent);
    mIsCurrentDone = true;
}

void PcDecoder::completeEmpty(uint64_t index) {
    forget(index);
    if (!isCurrent(index)) return finish(index, fillEmptyWork);
    fillEmptyWork(*mCurrent);
    mIsCurrentDone = true;
}

void PcDecoder::completeLeftovers(uint64_t keep) {
    const std::deque<uint64_t> indices = mAwaitingOrder;
    for (uint64_t index : indices) {
        if (index != keep) completeEmpty(index);
    }
}

void PcDecoder::failAwaiting(c2_status_t status) {
    auto fillWork = [status](const std::unique_ptr<C2Work> &work) {
        work->worklets.front()->output.buffers.clear();
        work->worklets.front()->output.ordinal = work->input.ordinal;
        failWork(work, status);
    };
    const std::deque<uint64_t> indices = mAwaitingOrder;
    for (uint64_t index : indices) {
        forget(index);
        if (!isCurrent(index)) {
            finish(index, fillWork);
            continue;
        }
        fillWork(*mCurrent);
        mIsCurrentDone = true;
    }
}

// Frames the decoder drops (a stream that starts off a key frame, a broken picture) never come out;
// without this the framework would wait for them until its pipeline was full and then stall. The
// legitimate wait is the decoder's reorder depth, always below the delay reported to the framework.
// A bridge event for the drop would not do better: cros-codecs does not say which timestamp it
// dropped. (Codecs without reordering never wait: finishCurrent completes their work at once.)
void PcDecoder::retireStale() {
    while (mAwaitingOrder.size() > mOutputDelay) completeEmpty(mAwaitingOrder.front());
}

}  // namespace android::pc
