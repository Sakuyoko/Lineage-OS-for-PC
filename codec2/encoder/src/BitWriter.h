/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

// Writes bits, most significant first, as the H.264 syntax wants them.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <vector>

namespace pcvaenc {

class BitWriter {
public:
    void putBits(uint32_t value, int count) {
        for (int i = count - 1; i >= 0; i--) putBit((value >> i) & 1);
    }

    void putFlag(bool value) { putBit(value ? 1 : 0); }

    // Exp-Golomb, unsigned.
    void putUe(uint32_t value) {
        uint64_t shifted = static_cast<uint64_t>(value) + 1;
        int length = 64 - __builtin_clzll(shifted);
        putBits(0, length - 1);
        for (int i = length - 1; i >= 0; i--) putBit((shifted >> i) & 1);
    }

    // Exp-Golomb, signed.
    void putSe(int32_t value) {
        putUe(value > 0 ? 2 * static_cast<uint32_t>(value) - 1
                        : 2 * static_cast<uint32_t>(-static_cast<int64_t>(value)));
    }

    // rbsp_trailing_bits: a one, then zeros up to the byte.
    void putTrailing() {
        putBit(1);
        while (used_ != 0) putBit(0);
    }

    const std::vector<uint8_t> &bytes() const { return bytes_; }

    size_t countBits() const { return bytes_.size() * 8 - (used_ == 0 ? 0 : 8 - used_); }

private:
    void putBit(uint32_t bit) {
        if (used_ == 0) bytes_.push_back(0);
        bytes_.back() |= static_cast<uint8_t>(bit << (7 - used_));
        used_ = (used_ + 1) % 8;
    }

    std::vector<uint8_t> bytes_;
    int used_ = 0;
};

}  // namespace pcvaenc
