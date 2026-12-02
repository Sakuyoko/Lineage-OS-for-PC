/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>

#include <deque>
#include <memory>
#include <unordered_map>

#include <C2Buffer.h>
#include <cutils/native_handle.h>

#include "pc_vaenc.h"

namespace android::pc {

/* A framework's graphic block seen through gralloc: where its planes are, for the encoder. */
struct InputFrame {
    // fd, modifier, format, size, offsets and strides. id is the caller's to set for each submit.
    pc_vaenc_frame layout = {};
    // The gralloc import layout.fd belongs to.
    buffer_handle_t imported = nullptr;
    // How many frames in flight use it.
    uint32_t users = 0;
    // What the cache knows it by.
    uint64_t key = 0;
};

/*
 * The graphic blocks the encoder reads. Surface input hands over the same few gralloc buffers again
 * and again, so each one is imported once, and told from its dmabuf's inode: that costs one fstat
 * for a frame instead of the calls to the gralloc mapper. An import keeps its dmabuf alive, so the
 * inode cannot be given to another buffer meanwhile.
 */
class InputFrames {
public:
    InputFrames() = default;
    InputFrames(const InputFrames &) = delete;
    InputFrames &operator=(const InputFrames &) = delete;
    ~InputFrames();

    /*
     * The block's layout, with one more user, or null for a buffer the encoder cannot read with no
     * CPU copy (the reason is in the log): a format other than NV12, RGBA or BGRA family, a
     * planes layout that is not one dmabuf, an odd size, RGB when the GPU does not convert it.
     */
    InputFrame *acquire(const C2Block2D &block, bool isRgbaAllowed);
    void putBack(const InputFrame *frame);
    // Frees every import, whoever uses it: for when the encoder is closed.
    void clear();

private:
    void evictUnused();

    std::unordered_map<uint64_t, InputFrame> mFrames;
    // Oldest first.
    std::deque<uint64_t> mOrder;
};

}  // namespace android::pc
