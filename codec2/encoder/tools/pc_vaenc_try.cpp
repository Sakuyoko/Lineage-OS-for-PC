/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Encodes a moving synthetic picture through the bridge, from buffers of this PC's gralloc, as the
 * Codec2 service will.
 *
 *   pc_vaenc_try nv12|nv12-aligned|rgba|bgra WIDTH HEIGHT FRAMES BITRATE FILE [cbr|vbr|cqp]
 *
 * nv12:         NV12 buffers of exactly WIDTH x HEIGHT (the GPU copies them when the height is not
 * a multiple of 16). nv12-aligned: NV12 buffers as high as the encoder's coded height: no
 * conversion, no copy. rgba, bgra:   RGB buffers; the GPU converts them to NV12. FILE: Annex B,
 * .h264. Play it with ffplay or vlc, or decode it with pc_vadec_try. cqp:          BITRATE is read
 * as the quantizer (1 to 51). Frame 40 is forced to be an IDR frame and the bitrate is cut in half
 * at the middle of the run. Ends with the engines of the GPU that worked, as the kernel counts
 * them.
 */

#include <dirent.h>
#include <hardware/gralloc.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ui/GraphicBuffer.h>
#include <ui/GraphicBufferMapper.h>
#include <unistd.h>

#include <map>
#include <string>
#include <vector>

#include "pc_vaenc.h"

using android::GraphicBuffer;
using android::GraphicBufferMapper;
using android::sp;

namespace {

constexpr char kNode[] = "/dev/dri/renderD128";
constexpr int kBuffers = 6;
constexpr size_t kInFlight = 3;
constexpr uint32_t kForcedIdrFrame = 40;
constexpr uint32_t kFpsNum = 30;

double now() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

struct Kind {
    int32_t hal_format;
    pc_vaenc_format format;
    bool is_aligned;
};

const std::map<std::string, Kind> kKinds = {
        {"nv12", {HAL_PIXEL_FORMAT_YCbCr_420_888, PC_VAENC_NV12, false}},
        {"nv12-aligned", {HAL_PIXEL_FORMAT_YCbCr_420_888, PC_VAENC_NV12, true}},
        {"rgba", {HAL_PIXEL_FORMAT_RGBA_8888, PC_VAENC_RGBA, false}},
        {"bgra", {HAL_PIXEL_FORMAT_BGRA_8888, PC_VAENC_BGRA, false}},
};

const std::map<std::string, pc_vaenc_rate_mode> kRateModes = {
        {"cbr", PC_VAENC_CBR}, {"vbr", PC_VAENC_VBR}, {"cqp", PC_VAENC_CQP}};

struct Slot {
    sp<GraphicBuffer> buffer;
    pc_vaenc_frame info;
    bool is_free;
};

struct Try {
    Kind kind;
    std::vector<Slot> slots;
    FILE *out = nullptr;
    size_t frames = 0;
    size_t bytes = 0;
    size_t keys = 0;
    bool has_csd_in_stream = false;
};

bool describe(const sp<GraphicBuffer> &buffer, const Kind &kind, pc_vaenc_frame *out) {
    auto &mapper = GraphicBufferMapper::get();
    std::vector<android::ui::PlaneLayout> planes;
    uint64_t modifier = 0;
    size_t expected = kind.format == PC_VAENC_NV12 ? 2 : 1;
    if (mapper.getPixelFormatModifier(buffer->handle, &modifier) != android::OK ||
        mapper.getPlaneLayouts(buffer->handle, &planes) != android::OK ||
        planes.size() != expected) {
        fprintf(stderr, "gralloc does not describe the buffer (%zu planes)\n", planes.size());
        return false;
    }
    out->fd = buffer->handle->data[0];
    out->modifier = modifier;
    out->format = kind.format;
    out->width = buffer->getWidth();
    out->height = buffer->getHeight();
    for (size_t i = 0; i < expected; i++) {
        out->offset[i] = planes[i].offsetInBytes;
        out->stride[i] = planes[i].strideInBytes;
    }
    return true;
}

bool allocate(Try *t, uint32_t width, uint32_t height) {
    uint64_t usage = GRALLOC_USAGE_SW_WRITE_OFTEN | GRALLOC_USAGE_HW_VIDEO_ENCODER |
                     GRALLOC_USAGE_HW_TEXTURE;
    uint32_t buffer_height = t->kind.is_aligned ? (height + 15) & ~15u : height;
    for (int i = 0; i < kBuffers; i++) {
        Slot slot = {};
        slot.buffer = sp<GraphicBuffer>::make(width, buffer_height, t->kind.hal_format, 1u, usage,
                                              std::string("pc_vaenc_try"));
        if (slot.buffer->initCheck() != android::OK ||
            !describe(slot.buffer, t->kind, &slot.info)) {
            fprintf(stderr, "gralloc refused %ux%u\n", width, buffer_height);
            return false;
        }
        slot.info.id = i;
        slot.is_free = true;
        if (i == 0) {
            fprintf(stderr,
                    "buffers: %ux%u, modifier 0x%016" PRIx64 ", offsets %u %u, strides %u %u\n",
                    slot.info.width, slot.info.height, slot.info.modifier, slot.info.offset[0],
                    slot.info.offset[1], slot.info.stride[0], slot.info.stride[1]);
        }
        t->slots.push_back(slot);
    }
    return true;
}

// A diagonal ramp that slides, and a square that moves across it.
uint8_t get_luma(uint32_t x, uint32_t y, uint32_t frame, uint32_t width, uint32_t height) {
    uint32_t box_x = (frame * 7) % (width - 64);
    uint32_t box_y = (frame * 3) % (height - 64);
    bool is_box = x >= box_x && x < box_x + 64 && y >= box_y && y < box_y + 64;
    return is_box ? 235 : static_cast<uint8_t>(40 + ((x + y + frame * 4) & 0x7f));
}

bool fill_nv12(Slot &slot, uint32_t frame) {
    android_ycbcr p = {};
    if (slot.buffer->lockYCbCr(GRALLOC_USAGE_SW_WRITE_OFTEN, &p) != android::OK) return false;
    uint32_t width = slot.info.width;
    uint32_t height = slot.info.height;
    uint8_t *y = static_cast<uint8_t *>(p.y);
    for (uint32_t row = 0; row < height; row++) {
        for (uint32_t x = 0; x < width; x++) {
            y[row * p.ystride + x] = get_luma(x, row, frame, width, height);
        }
    }
    uint8_t *cb = static_cast<uint8_t *>(p.cb);
    uint8_t *cr = static_cast<uint8_t *>(p.cr);
    for (uint32_t row = 0; row < height / 2; row++) {
        for (uint32_t x = 0; x < width / 2; x++) {
            cb[row * p.cstride + x * p.chroma_step] = static_cast<uint8_t>(96 + (x + frame) % 64);
            cr[row * p.cstride + x * p.chroma_step] =
                    static_cast<uint8_t>(160 - (row + frame) % 64);
        }
    }
    slot.buffer->unlock();
    return true;
}

bool fill_rgba(Slot &slot, uint32_t frame, bool is_bgra) {
    void *data = nullptr;
    if (slot.buffer->lock(GRALLOC_USAGE_SW_WRITE_OFTEN, &data) != android::OK) return false;
    uint32_t width = slot.info.width;
    uint32_t height = slot.info.height;
    for (uint32_t row = 0; row < height; row++) {
        uint8_t *line = static_cast<uint8_t *>(data) + row * slot.info.stride[0];
        for (uint32_t x = 0; x < width; x++) {
            uint8_t luma = get_luma(x, row, frame, width, height);
            uint8_t red = luma;
            uint8_t green = static_cast<uint8_t>(luma / 2 + (x * 255 / width) / 2);
            uint8_t blue = static_cast<uint8_t>(255 - luma);
            line[x * 4 + 0] = is_bgra ? blue : red;
            line[x * 4 + 1] = green;
            line[x * 4 + 2] = is_bgra ? red : blue;
            line[x * 4 + 3] = 255;
        }
    }
    slot.buffer->unlock();
    return true;
}

bool fill_frame(Try *t, Slot &slot, uint32_t frame) {
    if (t->kind.format == PC_VAENC_NV12) return fill_nv12(slot, frame);
    return fill_rgba(slot, frame, t->kind.format == PC_VAENC_BGRA);
}

void on_release(void *ctx, uint64_t id) {
    Try *t = static_cast<Try *>(ctx);
    t->slots[id].is_free = true;
}

// A start code, then the NAL header of an SPS (type 7).
bool starts_with_sps(const uint8_t *data, size_t size) {
    return size > 5 && !memcmp(data, "\0\0\0\1", 4) && (data[4] & 0x1f) == 7;
}

bool take_packet(Try *t, pc_vaenc *enc) {
    pc_vaenc_packet packet;
    if (pc_vaenc_next_packet(enc, &packet) != PC_VAENC_OK) return false;
    if (!packet.data) return true;
    fwrite(packet.data, 1, packet.size, t->out);
    t->frames++;
    t->bytes += packet.size;
    if (packet.is_key) {
        t->keys++;
        t->has_csd_in_stream = starts_with_sps(packet.data, packet.size);
    }
    return true;
}

// The slot a new frame can be written in: waits for the encoder to give one back.
Slot *find_free_slot(Try *t, pc_vaenc *enc) {
    for (;;) {
        for (Slot &slot : t->slots) {
            if (slot.is_free) return &slot;
        }
        if (!take_packet(t, enc)) return nullptr;
    }
}

void print_engines() {
    DIR *dir = opendir("/proc/self/fdinfo");
    std::map<std::string, std::string> engines;
    for (dirent *e; dir && (e = readdir(dir));) {
        FILE *f = fopen((std::string("/proc/self/fdinfo/") + e->d_name).c_str(), "r");
        char line[256];
        while (f && fgets(line, sizeof line, f)) {
            char *value = strchr(line, ':');
            if (strncmp(line, "drm-engine-", 11) || !value || !strtoull(value + 1, nullptr, 10))
                continue;
            *value = 0;
            engines[line] = value + 1;
        }
        if (f) fclose(f);
    }
    if (dir) closedir(dir);
    for (auto &[name, value] : engines) fprintf(stderr, "%s:%s", name.c_str(), value.c_str());
    if (engines.empty()) fprintf(stderr, "the kernel counted no engine\n");
}

void print_caps(const pc_vaenc_caps &caps) {
    fprintf(stderr, "caps: %s, rgba input %s, vbr %s, low power %s, sizes %ux%u to %ux%u\n",
            caps.is_supported ? "supported" : "NOT supported", caps.is_rgba_input ? "yes" : "no",
            caps.is_vbr ? "yes" : "no", caps.is_low_power ? "yes" : "no", caps.min_width,
            caps.min_height, caps.max_width, caps.max_height);
}

bool encode_frames(Try *t, pc_vaenc *enc, uint32_t count, uint32_t bitrate) {
    uint32_t sent = 0;
    for (uint32_t n = 0; n < count; n++) {
        Slot *slot = find_free_slot(t, enc);
        if (!slot || !fill_frame(t, *slot, n)) return false;
        if (n == count / 2) pc_vaenc_set_bitrate(enc, bitrate / 2);
        slot->is_free = false;
        pc_vaenc_status status;
        while ((status = pc_vaenc_submit(enc, &slot->info, n * 1000000ull / kFpsNum,
                                         n == kForcedIdrFrame)) == PC_VAENC_AGAIN) {
            if (!take_packet(t, enc)) return false;
        }
        if (status != PC_VAENC_OK) return false;
        sent++;
        if (sent - t->frames >= kInFlight && !take_packet(t, enc)) return false;
    }
    return pc_vaenc_flush(enc) == PC_VAENC_OK;
}

}  // namespace

int main(int argc, char **argv) {
    auto kind = argc >= 7 ? kKinds.find(argv[1]) : kKinds.end();
    if (kind == kKinds.end()) {
        fprintf(stderr,
                "usage: pc_vaenc_try nv12|nv12-aligned|rgba|bgra WIDTH HEIGHT FRAMES BITRATE FILE "
                "[cbr|vbr|cqp]\n");
        return 2;
    }
    auto mode = argc >= 8 ? kRateModes.find(argv[7]) : kRateModes.find("cbr");
    if (mode == kRateModes.end()) return 2;

    pc_vaenc_caps caps;
    bool is_supported = pc_vaenc_query(kNode, PC_VAENC_H264, &caps);
    print_caps(caps);
    if (!is_supported) return 1;

    Try t;
    t.kind = kind->second;
    t.out = fopen(argv[6], "wb");
    uint32_t width = atoi(argv[2]);
    uint32_t height = atoi(argv[3]);
    uint32_t count = atoi(argv[4]);
    uint32_t rate = atoi(argv[5]);
    if (!t.out || !allocate(&t, width, height)) return 1;

    pc_vaenc_config config = {};
    config.codec = PC_VAENC_H264;
    config.width = width;
    config.height = height;
    config.bitrate = rate;
    config.rate_mode = mode->second;
    config.fps_num = kFpsNum;
    config.fps_den = 1;
    config.gop = kFpsNum * 2;
    config.qp = rate;
    pc_vaenc_callbacks callbacks = {.ctx = &t, .release = on_release};
    pc_vaenc *enc = pc_vaenc_open(kNode, &config, &callbacks);
    if (!enc) {
        fprintf(stderr, "the driver does not encode %ux%u this way\n", width, height);
        return 1;
    }
    const uint8_t *csd = nullptr;
    size_t csd_size = 0;
    pc_vaenc_get_csd(enc, &csd, &csd_size);
    fprintf(stderr, "csd: %zu bytes\n", csd_size);

    double start = now();
    bool is_ok = encode_frames(&t, enc, count, rate);
    while (is_ok && t.frames < count) is_ok = take_packet(&t, enc);
    double seconds = now() - start;
    print_engines();
    pc_vaenc_close(enc);
    fclose(t.out);
    size_t held = 0;
    for (const Slot &slot : t.slots) held += !slot.is_free;
    fprintf(stderr,
            "%s: %zu frames, %zu key, %zu bytes in %.2f s (%.1f fps), SPS inside key frames: %s, "
            "%zu buffers not given back\n",
            is_ok ? "done" : "FAILED", t.frames, t.keys, t.bytes, seconds,
            seconds > 0 ? t.frames / seconds : 0.0, t.has_csd_in_stream ? "yes" : "no", held);
    return is_ok && held == 0 && t.frames == count ? 0 : 1;
}
