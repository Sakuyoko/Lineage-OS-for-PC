/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * cros-codecs' stateless VA-API decoder behind a C interface.
 *
 * A decoder belongs to the thread that opened it (libva's display is not shared between threads):
 * every call, and every callback, happens on that thread. pc_vadec_next_event waits for the hardware
 * to finish the frame it returns; nothing else blocks.
 *
 * Android builds Rust with panic=abort: a panic inside cros-codecs ends the process.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct pc_vadec;

enum pc_vadec_codec {
    PC_VADEC_H264 = 0,
    PC_VADEC_HEVC = 1,
    PC_VADEC_VP8 = 2,
    PC_VADEC_VP9 = 3,
    PC_VADEC_AV1 = 4,
};

enum pc_vadec_status {
    PC_VADEC_OK = 0,
    /* Take the pending events, or give frames back, and call again with the same data. */
    PC_VADEC_AGAIN = 1,
    /* The stream, or the driver, cannot go on: close the decoder. */
    PC_VADEC_ERROR = 2,
};

enum pc_vadec_event_type {
    PC_VADEC_NO_EVENT = 0,
    PC_VADEC_FRAME = 1,
    PC_VADEC_FORMAT = 2,
};

/* An NV12 frame in one dmabuf. The decoder duplicates fd; the caller keeps its own. */
struct pc_vadec_buffer {
    int fd;
    uint64_t modifier;
    uint32_t width;
    uint32_t height;
    uint32_t offset[2];
    uint32_t stride[2];
    /* The caller's name for the buffer, given back in events and in release. */
    uint64_t id;
};

struct pc_vadec_event {
    enum pc_vadec_event_type type;
    /*
     * FRAME: the buffer, and the timestamp of the data that made it come out. For H.264 and HEVC
     * that is the data it was decoded from. For VP8, VP9 and AV1, which show a frame as soon as its
     * data is decoded, it is the data of the last pc_vadec_decode that took data, so a frame shown
     * again (VP9, AV1) comes with the timestamp of the data that shows it: take the events after
     * each call.
     */
    uint64_t id;
    uint64_t timestamp;
    /* FORMAT and FRAME. */
    uint32_t display_width;
    uint32_t display_height;
    /* FORMAT only. */
    uint32_t coded_width;
    uint32_t coded_height;
    uint32_t min_frames;
};

struct pc_vadec_callbacks {
    void *ctx;
    /* A buffer to decode into, or false when there is none now. */
    bool (*alloc)(void *ctx, struct pc_vadec_buffer *out);
    /* The decoder will not read or write the buffer again (it is no longer a reference). */
    void (*release)(void *ctx, uint64_t id);
};

/*
 * What the driver of a render node says about a codec: from vaQueryConfigEntrypoints (VLD),
 * vaGetConfigAttributes (RTFormat, MaxPictureWidth, MaxPictureHeight) and vaQuerySurfaceAttributes
 * (the surface sizes). A size the driver does not give is 0.
 */
struct pc_vadec_caps {
    /*
     * The driver decodes the codec (8-bit 4:2:0 only: HEVC Main, VP9 profile 0, AV1 profile 0) and
     * pc_vadec_open will take it. cros-codecs sets up an H.264 context first for every codec, so a
     * driver without H.264 is not supported for any.
     */
    bool is_supported;
    uint32_t min_width;
    uint32_t min_height;
    uint32_t max_width;
    uint32_t max_height;
};

/*
 * Fills *caps (all zero when the node or the driver is not usable) and returns caps->is_supported.
 * Opens and closes the node; it does not need a decoder.
 */
bool pc_vadec_query_caps(const char *render_node, enum pc_vadec_codec codec,
                         struct pc_vadec_caps *caps);

/* pc_vadec_query_caps without the sizes. */
bool pc_vadec_is_supported(const char *render_node, enum pc_vadec_codec codec);

/* NULL when pc_vadec_query_caps says the driver does not decode the codec. */
struct pc_vadec *pc_vadec_open(const char *render_node, enum pc_vadec_codec codec,
                               const struct pc_vadec_callbacks *callbacks);

/*
 * *used is how much of data was taken: when less than size, call again with the rest.
 *
 * What the decoder takes in a call: one NAL unit (H.264, HEVC), one OBU (AV1), one frame or
 * superframe (VP8, VP9; used is then size). Data that starts with a stream the bridge does not
 * decode (10-bit, 4:2:2 or 4:4:4, an HEVC profile other than Main, VP9 profile 1 to 3, AV1 profile
 * 1 and 2, an AV1 OBU without a size or longer than the data) is PC_VADEC_ERROR, not a wrong
 * picture.
 */
enum pc_vadec_status pc_vadec_decode(struct pc_vadec *dec, uint64_t timestamp, const uint8_t *data,
                                     size_t size, size_t *used);

/* Finishes what was sent; its frames come as events. A key frame has to follow. */
enum pc_vadec_status pc_vadec_flush(struct pc_vadec *dec);

/*
 * A FRAME event means the hardware finished it. There is no event for data that produced no frame
 * (cros-codecs does not say which timestamp that is): VP8, VP9 and AV1 never reorder, so once the
 * events of a call are taken the data has no frame coming; H.264 and HEVC have to count the
 * pictures in the data.
 */
enum pc_vadec_status pc_vadec_next_event(struct pc_vadec *dec, struct pc_vadec_event *event);

/*
 * The caller is done with one FRAME event's buffer (a frame can be shown more than once). Release
 * comes when the decoder is done with it too.
 */
void pc_vadec_put_frame(struct pc_vadec *dec, uint64_t id);

void pc_vadec_close(struct pc_vadec *dec);

#ifdef __cplusplus
}
#endif
