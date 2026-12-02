/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Decodes a file through the bridge into buffers of this PC's gralloc, as the Codec2 service does.
 *
 *   pc_vadec_try h264|hevc|vp8|vp9|av1 linear|native FILE
 *
 * H.264 and HEVC are Annex B files; VP8, VP9 and AV1 are IVF files (an AV1 file of OBUs works too).
 * Starts with what the driver says about the codec (pc_vadec_query_caps).
 *
 * linear: buffers the CPU can read; prints the MD5 of each frame as I420.
 * native: buffers laid out as the screen and the GPU like them, which the CPU cannot read. Tells
 *         whether the driver takes that layout, not whether the picture is right.
 * Ends with the engines of the GPU that worked, as the kernel counts them.
 */

#include <dirent.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <map>
#include <string>
#include <vector>

#include <hardware/gralloc.h>
#include <openssl/md5.h>
#include <ui/GraphicBuffer.h>
#include <ui/GraphicBufferMapper.h>

#include "pc_vadec.h"

using android::GraphicBuffer;
using android::GraphicBufferMapper;
using android::sp;

namespace {

constexpr char kNode[] = "/dev/dri/renderD128";
constexpr int kExtraBuffers = 4;
/* android.hardware.graphics.common BufferUsage::VIDEO_DECODER; gralloc.h has no name for it. */
constexpr uint64_t kVideoDecoderUsage = 1ull << 22;
constexpr double kPatienceSeconds = 5;

double now() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

struct Slot {
    sp<GraphicBuffer> buffer;
    pc_vadec_buffer info;
    bool is_free;
};

struct Try {
    uint64_t usage = 0;
    bool is_linear = false;
    pc_vadec *dec = nullptr;
    std::map<uint64_t, Slot> slots;
    uint64_t next_id = 1;
    size_t frames = 0;
    bool is_failed = false;
};

bool describe(const sp<GraphicBuffer> &buffer, pc_vadec_buffer *out) {
    auto &mapper = GraphicBufferMapper::get();
    std::vector<android::ui::PlaneLayout> planes;
    uint64_t modifier = 0;
    if (mapper.getPixelFormatModifier(buffer->handle, &modifier) != android::OK ||
        mapper.getPlaneLayouts(buffer->handle, &planes) != android::OK || planes.size() != 2) {
        fprintf(stderr, "gralloc does not describe the buffer (%zu planes)\n", planes.size());
        return false;
    }
    out->fd = buffer->handle->data[0];
    out->modifier = modifier;
    out->width = buffer->getWidth();
    out->height = buffer->getHeight();
    for (int i = 0; i < 2; i++) {
        out->offset[i] = planes[i].offsetInBytes;
        out->stride[i] = planes[i].strideInBytes;
    }
    return true;
}

bool allocate(Try *t, const pc_vadec_event &e) {
    size_t count = e.min_frames + kExtraBuffers;
    for (size_t i = 0; i < count; i++) {
        Slot slot = {};
        slot.buffer = sp<GraphicBuffer>::make(e.coded_width, e.coded_height,
                                              HAL_PIXEL_FORMAT_YCbCr_420_888, 1u, t->usage,
                                              std::string("pc_vadec_try"));
        if (slot.buffer->initCheck() != android::OK || !describe(slot.buffer, &slot.info)) {
            fprintf(stderr, "gralloc refused %ux%u\n", e.coded_width, e.coded_height);
            return false;
        }
        slot.info.id = t->next_id++;
        slot.is_free = true;
        if (i == 0) {
            fprintf(stderr,
                    "format: coded %ux%u, shown %ux%u, %zu buffers, modifier 0x%016" PRIx64
                    ", offsets %u %u, strides %u %u\n",
                    e.coded_width, e.coded_height, e.display_width, e.display_height, count,
                    slot.info.modifier, slot.info.offset[0], slot.info.offset[1],
                    slot.info.stride[0], slot.info.stride[1]);
        }
        t->slots[slot.info.id] = slot;
    }
    return true;
}

bool on_alloc(void *ctx, pc_vadec_buffer *out) {
    Try *t = static_cast<Try *>(ctx);
    /* The newest size first: buffers from before a change of size are not for new frames. */
    for (auto it = t->slots.rbegin(); it != t->slots.rend(); ++it) {
        if (!it->second.is_free) continue;
        it->second.is_free = false;
        *out = it->second.info;
        return true;
    }
    return false;
}

void on_release(void *ctx, uint64_t id) {
    Try *t = static_cast<Try *>(ctx);
    auto it = t->slots.find(id);
    if (it != t->slots.end()) it->second.is_free = true;
}

void print_md5(Slot &slot, uint32_t width, uint32_t height) {
    android_ycbcr p = {};
    if (slot.buffer->lockYCbCr(GRALLOC_USAGE_SW_READ_OFTEN, &p) != android::OK) {
        printf("lock failed\n");
        return;
    }
    MD5_CTX md5;
    MD5_Init(&md5);
    const uint8_t *y = static_cast<const uint8_t *>(p.y);
    for (uint32_t row = 0; row < height; row++) MD5_Update(&md5, y + row * p.ystride, width);
    const uint8_t *chroma[] = {static_cast<const uint8_t *>(p.cb),
                               static_cast<const uint8_t *>(p.cr)};
    std::vector<uint8_t> line((width + 1) / 2);
    for (const uint8_t *c : chroma) {
        for (uint32_t row = 0; row < (height + 1) / 2; row++) {
            for (size_t x = 0; x < line.size(); x++) {
                line[x] = c[row * p.cstride + x * p.chroma_step];
            }
            MD5_Update(&md5, line.data(), line.size());
        }
    }
    slot.buffer->unlock();
    uint8_t sum[MD5_DIGEST_LENGTH];
    MD5_Final(sum, &md5);
    for (uint8_t b : sum) printf("%02x", b);
    printf("\n");
}

/* Takes every event there is. True when there was at least one. */
bool take_events(Try *t) {
    bool is_any = false;
    for (;;) {
        pc_vadec_event e = {};
        if (pc_vadec_next_event(t->dec, &e) != PC_VADEC_OK) {
            t->is_failed = true;
            return is_any;
        }
        if (e.type == PC_VADEC_NO_EVENT) return is_any;
        is_any = true;
        if (e.type == PC_VADEC_FORMAT) {
            std::erase_if(t->slots, [](const auto &s) { return s.second.is_free; });
            t->is_failed |= !allocate(t, e);
        } else {
            t->frames++;
            auto it = t->slots.find(e.id);
            if (t->is_linear && it != t->slots.end()) {
                print_md5(it->second, e.display_width, e.display_height);
            }
            pc_vadec_put_frame(t->dec, e.id);
        }
        if (t->is_failed) return is_any;
    }
}

bool decode_all(Try *t, uint64_t timestamp, const uint8_t *data, size_t size) {
    double last = now();
    while (size > 0) {
        size_t used = 0;
        pc_vadec_status status = pc_vadec_decode(t->dec, timestamp, data, size, &used);
        if (status == PC_VADEC_ERROR) return false;
        data += used;
        size -= used;
        bool is_any = take_events(t);
        if (t->is_failed) return false;
        if (used > 0 || is_any) {
            last = now();
            continue;
        }
        if (now() - last > kPatienceSeconds) {
            fprintf(stderr, "no progress with %zu bytes left\n", size);
            return false;
        }
        usleep(200);
    }
    return true;
}

uint32_t le32(const uint8_t *p) {
    return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24;
}

bool decode_file(Try *t, const std::vector<uint8_t> &file) {
    bool is_ivf = file.size() > 32 && !memcmp(file.data(), "DKIF", 4);
    if (!is_ivf) return decode_all(t, 0, file.data(), file.size());
    uint64_t n = 0;
    for (size_t at = 32; at + 12 <= file.size();) {
        size_t size = le32(&file[at]);
        at += 12;
        if (size > file.size() - at || !decode_all(t, n++, &file[at], size)) return false;
        at += size;
    }
    return true;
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

bool read_file(const char *path, std::vector<uint8_t> *out) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    uint8_t part[65536];
    for (size_t n; (n = fread(part, 1, sizeof part, f)) > 0;) out->insert(out->end(), part, part + n);
    fclose(f);
    return !out->empty();
}

const std::map<std::string, pc_vadec_codec> kCodecs = {{"h264", PC_VADEC_H264},
                                                       {"hevc", PC_VADEC_HEVC},
                                                       {"vp8", PC_VADEC_VP8},
                                                       {"vp9", PC_VADEC_VP9},
                                                       {"av1", PC_VADEC_AV1}};

/* What the driver says, before anything is opened. A size of 0 is one it does not give. */
void print_caps(const char *name, const pc_vadec_caps &caps) {
    fprintf(stderr, "caps %s: %s, min %ux%u, max %ux%u\n", name,
            caps.is_supported ? "decoded" : "not decoded", caps.min_width, caps.min_height,
            caps.max_width, caps.max_height);
}

}  // namespace

int main(int argc, char **argv) {
    auto codec = argc == 4 ? kCodecs.find(argv[1]) : kCodecs.end();
    std::vector<uint8_t> file;
    if (codec == kCodecs.end() || !read_file(argv[3], &file)) {
        fprintf(stderr, "usage: pc_vadec_try h264|hevc|vp8|vp9|av1 linear|native FILE\n");
        return 2;
    }
    Try t;
    t.is_linear = !strcmp(argv[2], "linear");
    t.usage = kVideoDecoderUsage |
              (t.is_linear ? GRALLOC_USAGE_SW_READ_OFTEN
                           : GRALLOC_USAGE_HW_TEXTURE | GRALLOC_USAGE_HW_COMPOSER);
    pc_vadec_caps caps = {};
    pc_vadec_query_caps(kNode, codec->second, &caps);
    print_caps(argv[1], caps);
    pc_vadec_callbacks callbacks = {.ctx = &t, .alloc = on_alloc, .release = on_release};
    t.dec = pc_vadec_open(kNode, codec->second, &callbacks);
    if (!t.dec) {
        fprintf(stderr, "the driver does not decode %s\n", argv[1]);
        return 1;
    }
    double start = now();
    bool is_ok = decode_file(&t, file) && pc_vadec_flush(t.dec) == PC_VADEC_OK;
    for (double last = now(); is_ok && !t.is_failed && now() - last < 0.5; usleep(200)) {
        if (take_events(&t)) last = now();
    }
    is_ok &= !t.is_failed;
    double seconds = now() - start;
    print_engines();
    pc_vadec_close(t.dec);
    size_t held = std::erase_if(t.slots, [](const auto &s) { return !s.second.is_free; });
    fprintf(stderr, "%s: %zu frames in %.2f s, %zu buffers not given back\n",
            is_ok ? "done" : "FAILED", t.frames, seconds, held);
    return is_ok && held == 0 ? 0 : 1;
}
