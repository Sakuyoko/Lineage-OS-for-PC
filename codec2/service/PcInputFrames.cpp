/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "PcInputFrames"
#include <log/log.h>

#include "PcInputFrames.h"

#include <sys/stat.h>

#include <algorithm>
#include <iterator>
#include <vector>

#include <ui/GraphicBufferMapper.h>

#include "PcOutputBlocks.h"

namespace android::pc {

namespace {

// More than the buffers a surface or a camera keeps in flight.
constexpr size_t kMaxCachedFrames = 24;

constexpr uint32_t makeFourcc(char a, char b, char c, char d) {
    return static_cast<uint32_t>(a) | static_cast<uint32_t>(b) << 8 |
           static_cast<uint32_t>(c) << 16 | static_cast<uint32_t>(d) << 24;
}

// What gralloc's DRM fourcc means for the encoder. The word order names the bytes backwards: RGBA
// bytes are ABGR8888 and BGRA bytes are ARGB8888. The X formats have a byte nobody reads.
struct FormatRule {
    uint32_t fourcc;
    pc_vaenc_format format;
    size_t planeCount;
    bool isRgb;
};

constexpr FormatRule kRules[] = {
        {makeFourcc('N', 'V', '1', '2'), PC_VAENC_NV12, 2, false},
        {makeFourcc('A', 'B', '2', '4'), PC_VAENC_RGBA, 1, true},
        {makeFourcc('X', 'B', '2', '4'), PC_VAENC_RGBA, 1, true},
        {makeFourcc('A', 'R', '2', '4'), PC_VAENC_BGRA, 1, true},
        {makeFourcc('X', 'R', '2', '4'), PC_VAENC_BGRA, 1, true},
};

const FormatRule *findRule(uint32_t fourcc) {
    const FormatRule *found = std::find_if(std::begin(kRules), std::end(kRules),
                                           [fourcc](const FormatRule &r) { return r.fourcc == fourcc; });
    return found == std::end(kRules) ? nullptr : found;
}

// The dmabuf's inode: the first fd of a gralloc handle is the buffer's.
bool readKey(const C2Block2D &block, uint64_t *key) {
    const C2Handle *handle = block.handle();
    struct stat info = {};
    if (handle == nullptr || handle->numFds < 1 || fstat(handle->data[0], &info) != 0) return false;
    *key = info.st_ino;
    return true;
}

bool readLayout(buffer_handle_t imported, const GrallocMeta &meta, bool isRgbaAllowed,
                pc_vaenc_frame *out) {
    GraphicBufferMapper &mapper = GraphicBufferMapper::get();
    uint32_t fourcc = 0;
    uint64_t modifier = 0;
    std::vector<ui::PlaneLayout> planes;
    if (mapper.getPixelFormatFourCC(imported, &fourcc) != OK ||
        mapper.getPixelFormatModifier(imported, &modifier) != OK ||
        mapper.getPlaneLayouts(imported, &planes) != OK || imported->numFds < 1) {
        ALOGE("gralloc does not describe the input buffer");
        return false;
    }
    const FormatRule *rule = findRule(fourcc);
    if (rule == nullptr || (rule->isRgb && !isRgbaAllowed) || planes.size() != rule->planeCount) {
        ALOGE("the encoder cannot read this buffer without a copy (fourcc 0x%08x, %zu planes)",
              fourcc, planes.size());
        return false;
    }
    if (meta.width < 2 || meta.height < 2 || meta.width % 2 != 0 || meta.height % 2 != 0) {
        ALOGE("the input buffer is %ux%u: the encoder takes even sizes", meta.width, meta.height);
        return false;
    }
    out->fd = imported->data[0];
    out->modifier = modifier;
    out->format = rule->format;
    out->width = meta.width;
    out->height = meta.height;
    for (size_t i = 0; i < rule->planeCount; i++) {
        out->offset[i] = planes[i].offsetInBytes;
        out->stride[i] = planes[i].strideInBytes;
    }
    return true;
}

}  // namespace

InputFrames::~InputFrames() {
    clear();
}

InputFrame *InputFrames::acquire(const C2Block2D &block, bool isRgbaAllowed) {
    uint64_t key = 0;
    if (!readKey(block, &key)) return nullptr;
    auto found = mFrames.find(key);
    if (found != mFrames.end()) {
        found->second.users++;
        return &found->second;
    }

    std::optional<GrallocMeta> meta = readGrallocMeta(block);
    if (!meta) return nullptr;
    InputFrame frame;
    frame.imported = importGrallocBuffer(block, *meta);
    if (frame.imported == nullptr) return nullptr;
    if (!readLayout(frame.imported, *meta, isRgbaAllowed, &frame.layout)) {
        freeImport(frame.imported);
        return nullptr;
    }
    frame.key = key;
    frame.users = 1;
    evictUnused();
    mOrder.push_back(key);
    return &mFrames.emplace(key, frame).first->second;
}

void InputFrames::putBack(const InputFrame *frame) {
    auto found = mFrames.find(frame->key);
    if (found != mFrames.end() && found->second.users > 0) found->second.users--;
}

// Makes room for one more: the oldest imports nobody uses go first.
void InputFrames::evictUnused() {
    for (auto it = mOrder.begin(); it != mOrder.end() && mFrames.size() >= kMaxCachedFrames;) {
        auto found = mFrames.find(*it);
        if (found->second.users != 0) {
            ++it;
            continue;
        }
        freeImport(found->second.imported);
        mFrames.erase(found);
        it = mOrder.erase(it);
    }
}

void InputFrames::clear() {
    for (auto &entry : mFrames) freeImport(entry.second.imported);
    mFrames.clear();
    mOrder.clear();
}

}  // namespace android::pc
