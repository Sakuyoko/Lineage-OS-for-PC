/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <SimpleC2Interface.h>

#include "PcComponentBase.h"
#include "PcEncoderInterface.h"
#include "PcInputFrames.h"
#include "pc_vaenc.h"

namespace android::pc {

/*
 * H.264 encoding on the GPU through libpc_vaenc. The pictures are read where gralloc put them (a
 * dmabuf), never copied by the CPU: a buffer the library cannot read that way is refused (see
 * InputFrames), so a surface or a ByteBuffer client that hands over something else gets an error of
 * this component, not a slow copy. What is copied is the bitstream, from the library's coded buffer
 * into the framework's output block.
 *
 * Latency: pc_vaenc_next_packet waits only for the engine to finish the frame it returns, and the
 * engine takes a few milliseconds a frame (about 570 fps at 720p on a Ryzen 5600G). So process() asks
 * for the packet of the frame it has just submitted, and the work leaves in the same call: the
 * pipeline is one frame deep, the frame being encoded, and nothing waits in the component for the
 * next one. A deeper pipeline would add a frame of latency to screen casting and video calls for a
 * gain of a few milliseconds of overlap. Packets still come out by frame index, so a packet that is
 * not the current work's goes to its pending work as the library may give it later.
 *
 * Threads: see PcComponentBase. The library is opened, used and closed only from the worker
 * thread, and so is its release callback, which it calls from inside its own calls.
 */
class PcEncoder : public PcComponentBase {
public:
    PcEncoder(const char *name, c2_node_id_t id, const std::shared_ptr<PcEncoderInterface> &intf,
              std::string renderNode);
    ~PcEncoder() override;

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
    using FillWork = std::function<void(const std::unique_ptr<C2Work> &)>;

    // A frame the library has not given back: the framework's buffer stays held until it does.
    struct HeldFrame {
        std::shared_ptr<C2Buffer> buffer;
        InputFrame *frame = nullptr;
    };

    // Library callback.
    static void releaseThunk(void *ctx, uint64_t id);
    void releaseFrame(uint64_t id);

    // Library life.
    c2_status_t ensureOpen(const PcEncoderConfig &config);
    bool isReopenNeeded(const PcEncoderConfig &config) const;
    void applyBitrate(const PcEncoderConfig &config);
    void closeEncoder();
    void discardInFlight();

    // One work.
    void processCurrent(const std::unique_ptr<C2Work> &work);
    c2_status_t submitFrame(const std::unique_ptr<C2Work> &work, const PcEncoderConfig &config);
    pc_vaenc_status submitToLibrary(const pc_vaenc_frame &layout, uint64_t index, bool isIdr);
    bool decideIdr(const PcEncoderConfig &config);
    void clearSyncRequest();
    void endFailed(const std::unique_ptr<C2Work> &work, c2_status_t status);

    // Packets.
    bool takePackets();
    bool flushPackets();
    c2_status_t deliver(const pc_vaenc_packet &packet);
    std::shared_ptr<C2StreamInitDataInfo::output> takeCsd(const pc_vaenc_packet &packet);
    c2_status_t fetchBlock(uint32_t size, std::shared_ptr<C2LinearBlock> *block);
    void completeWork(uint64_t index, const FillWork &fillWork);

    const std::shared_ptr<PcEncoderInterface> mIntf;
    const std::string mRenderNode;

    // Worker thread only, from here on.
    pc_vaenc *mEnc = nullptr;
    PcEncoderConfig mOpened;
    uint32_t mBitrate = 0;
    bool mIsCsdSent = false;
    bool mIsPrependHeader = false;
    bool mIsFailed = false;
    // The next frame is an IDR frame: the first, and the first after a flush or a lost packet.
    bool mIsIdrNext = true;
    uint64_t mWorkEpoch = 0;
    uint64_t mLastFrameId = 0;
    InputFrames mFrames;
    std::unordered_map<uint64_t, HeldFrame> mHeld;
    const std::unique_ptr<C2Work> *mCurrent = nullptr;
    bool mIsCurrentDone = false;
};

}  // namespace android::pc
