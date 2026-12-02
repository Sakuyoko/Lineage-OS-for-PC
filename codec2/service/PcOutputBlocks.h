/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>

#include <memory>
#include <optional>
#include <unordered_map>

#include <C2Buffer.h>
#include <cutils/native_handle.h>

#include "pc_vadec.h"

namespace android::pc {

/* What the Codec2 handle of a framework's graphic block says about its gralloc buffer. */
struct GrallocMeta {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t format = 0;
    uint32_t stride = 0;
    uint64_t usage = 0;
};

std::optional<GrallocMeta> readGrallocMeta(const C2Block2D &block);

/*
 * Imports the block's gralloc buffer, which the caller frees with freeImport. Null when gralloc
 * refuses it. The fds stay the block's: importBuffer clones them.
 */
buffer_handle_t importGrallocBuffer(const C2Block2D &block, const GrallocMeta &meta);

/* A pool block seen through gralloc: where its planes are, for the bridge. */
struct ImportedBlock {
    pc_vadec_buffer info = {};
    /* The gralloc import info.fd belongs to; freed with freeBuffer. */
    buffer_handle_t imported = nullptr;
};

/*
 * Imports the block's gralloc buffer and reads fd, modifier, offsets and strides from it. info.id is
 * gralloc's id of the buffer: the same for every block the pool makes from one buffer, which is how a
 * recycled buffer is told from a new one.
 */
std::optional<ImportedBlock> importBlock(const C2GraphicBlock &block);

void freeImport(buffer_handle_t imported);

struct HeldBlock {
    /* Keeps the buffer out of the pool while the decoder can still read it. */
    std::shared_ptr<C2GraphicBlock> block;
    buffer_handle_t imported = nullptr;
};

/*
 * The blocks the decoder holds, by id. One block is in here from the alloc callback until the release
 * callback; the C2Buffer the framework gets shares the block's pool data, so the buffer goes back to
 * the pool only when both are done with it.
 */
class HeldBlocks {
public:
    HeldBlocks() = default;
    HeldBlocks(const HeldBlocks &) = delete;
    HeldBlocks &operator=(const HeldBlocks &) = delete;
    ~HeldBlocks();

    bool contains(uint64_t id) const { return mBlocks.count(id) != 0; }
    void insert(uint64_t id, std::shared_ptr<C2GraphicBlock> block, buffer_handle_t imported);
    const HeldBlock *find(uint64_t id) const;
    void erase(uint64_t id);
    void clear();
    size_t size() const { return mBlocks.size(); }

private:
    std::unordered_map<uint64_t, HeldBlock> mBlocks;
};

}  // namespace android::pc
