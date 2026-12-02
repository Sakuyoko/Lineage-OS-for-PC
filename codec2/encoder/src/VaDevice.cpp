/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "pc_vaenc"

#include "VaDevice.h"

#include <fcntl.h>
#include <log/log.h>
#include <string.h>
#include <unistd.h>
#include <va/va_drm.h>

#include <iterator>
#include <vector>

namespace pcvaenc {

namespace {

constexpr uint32_t kMesaMinSize = 128;
constexpr uint32_t kOtherMinSize = 64;
constexpr uint32_t kDefaultMaxSize = 4096;
constexpr uint32_t kWantedPackedHeaders =
        VA_ENC_PACKED_HEADER_SEQUENCE | VA_ENC_PACKED_HEADER_PICTURE;

struct RateModeInfo {
    uint32_t va_bit;
    // The mode that can stand in for it.
    enum pc_vaenc_rate_mode neighbour;
};

// Indexed by pc_vaenc_rate_mode.
const RateModeInfo kRateModes[] = {
        {VA_RC_CBR, PC_VAENC_VBR},
        {VA_RC_VBR, PC_VAENC_CBR},
        {VA_RC_CQP, PC_VAENC_CQP},
};

// The low power encoder first: it is the one Intel built for this. radeonsi has only EncSlice.
const VAEntrypoint kEntrypoints[] = {VAEntrypointEncSliceLP, VAEntrypointEncSlice};

bool hasEntrypoint(VADisplay display, VAProfile profile, VAEntrypoint entrypoint) {
    std::vector<VAEntrypoint> list(vaMaxNumEntrypoints(display));
    int count = 0;
    if (vaQueryConfigEntrypoints(display, profile, list.data(), &count) != VA_STATUS_SUCCESS) {
        return false;
    }
    for (int i = 0; i < count; i++) {
        if (list[i] == entrypoint) return true;
    }
    return false;
}

std::optional<enum pc_vaenc_rate_mode> pickRateMode(enum pc_vaenc_rate_mode wanted, uint32_t mask) {
    for (enum pc_vaenc_rate_mode mode : {wanted, kRateModes[wanted].neighbour}) {
        if (mask & kRateModes[mode].va_bit) return mode;
    }
    return std::nullopt;
}

bool isValue(uint32_t value) {
    return value != VA_ATTRIB_NOT_SUPPORTED;
}

}  // namespace

std::unique_ptr<VaDevice> VaDevice::open(const char *render_node) {
    int fd = ::open(render_node, O_RDWR | O_CLOEXEC);
    if (fd < 0) return nullptr;
    VADisplay display = vaGetDisplayDRM(fd);
    int major = 0;
    int minor = 0;
    if (!display || vaInitialize(display, &major, &minor) != VA_STATUS_SUCCESS) {
        ALOGE("libva does not start on %s", render_node);
        close(fd);
        return nullptr;
    }
    const char *vendor = vaQueryVendorString(display);
    bool is_mesa = vendor && strstr(vendor, "Mesa");
    ALOGI("libva %d.%d on %s: %s", major, minor, render_node, vendor ? vendor : "?");
    return std::unique_ptr<VaDevice>(new VaDevice(fd, display, is_mesa));
}

VaDevice::~VaDevice() {
    vaTerminate(display_);
    close(fd_);
}

uint32_t VaDevice::getMinSize() const {
    return is_mesa_ ? kMesaMinSize : kOtherMinSize;
}

std::optional<H264Selection> findH264Selection(const VaDevice &device,
                                               enum pc_vaenc_rate_mode rate_mode,
                                               enum pc_vaenc_profile highest) {
    VADisplay display = device.display();
    for (VAEntrypoint entrypoint : kEntrypoints) {
        for (const H264Profile &profile : getH264Profiles()) {
            if (profile.rank < highest) continue;
            if (!hasEntrypoint(display, profile.va, entrypoint)) continue;
            VAConfigAttrib attribs[] = {
                    {VAConfigAttribRTFormat, 0},         {VAConfigAttribRateControl, 0},
                    {VAConfigAttribEncPackedHeaders, 0}, {VAConfigAttribMaxPictureWidth, 0},
                    {VAConfigAttribMaxPictureHeight, 0},
            };
            if (vaGetConfigAttributes(display, profile.va, entrypoint, attribs,
                                      std::size(attribs)) != VA_STATUS_SUCCESS) {
                continue;
            }
            bool is_nv12 = isValue(attribs[0].value) && (attribs[0].value & VA_RT_FORMAT_YUV420);
            bool has_headers = isValue(attribs[2].value) &&
                               (attribs[2].value & kWantedPackedHeaders) == kWantedPackedHeaders;
            auto mode = isValue(attribs[1].value) ? pickRateMode(rate_mode, attribs[1].value)
                                                  : std::nullopt;
            if (!is_nv12 || !has_headers || !mode) continue;
            return H264Selection{
                    profile,
                    entrypoint,
                    *mode,
                    kRateModes[*mode].va_bit,
                    (attribs[1].value & VA_RC_VBR) != 0,
                    attribs[2].value & (kWantedPackedHeaders | VA_ENC_PACKED_HEADER_SLICE),
                    isValue(attribs[3].value) ? attribs[3].value : kDefaultMaxSize,
                    isValue(attribs[4].value) ? attribs[4].value : kDefaultMaxSize,
            };
        }
    }
    return std::nullopt;
}

bool hasVideoProcessing(const VaDevice &device) {
    VAConfigAttrib attrib = {VAConfigAttribRTFormat, 0};
    VADisplay display = device.display();
    if (vaGetConfigAttributes(display, VAProfileNone, VAEntrypointVideoProc, &attrib, 1) !=
        VA_STATUS_SUCCESS) {
        return false;
    }
    uint32_t needed = VA_RT_FORMAT_RGB32 | VA_RT_FORMAT_YUV420;
    return isValue(attrib.value) && (attrib.value & needed) == needed;
}

}  // namespace pcvaenc
