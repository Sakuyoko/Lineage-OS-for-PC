/*
 * SPDX-FileCopyrightText: 2026 Mateus Seiboth
 * SPDX-License-Identifier: Apache-2.0
 *
 * The preparation screen's picture, free of Android and of the graphics cards: the capybara with a
 * ring turning around it, the title, the stage, a bar with a light running along it and the last
 * lines of the kernel's log. What does not move is drawn once; a frame only touches what does.
 */
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "bootlog_model.h"
#include "bootlog_render.h"

namespace pc::bootlog {

enum class PrepareStage { kStarting, kUnpacking, kRuntime, kGraphics };

struct PrepareAssets {
    std::vector<GrayImage> fonts;
    Image art, title, note;
    std::array<Image, 4> stages;  // indexed by PrepareStage
};

struct PrepareState {
    PrepareStage stage = PrepareStage::kStarting;
    double progress = 0;  // 0..100
    std::vector<Line> log;
};

class PrepareScene {
  public:
    PrepareScene(const PrepareAssets& assets, int width, int height);

    void draw(const PrepareState& state, int64_t elapsedMs);

    int width() const { return width_; }
    int height() const { return height_; }
    // RGBX, as the boot log's canvas.
    const std::vector<uint32_t>& pixels() const { return pixels_; }
    // The parts a frame changes; the rest is the same since the first one.
    const std::vector<Rect>& animated() const { return animated_; }
    static constexpr int kLogRows = 7;

  private:
    struct RingPixel {
        int x, y;
        float turn;      // 0..1 around the circle
        uint8_t coverage;
    };

    int scaled(double size) const;
    void drawBackground(Canvas& canvas) const;
    void makeRing();
    void drawRing(Canvas& canvas, double turns) const;
    void drawBar(Canvas& canvas, double progress, double light) const;
    void drawLog(Canvas& canvas, const std::vector<Line>& log) const;

    int width_, height_;
    double scale_;
    std::optional<Font> font_;
    Image art_;
    std::array<Image, 4> stages_;
    int artX_ = 0, artY_ = 0, ringX_ = 0, ringY_ = 0, stageY_ = 0;
    Rect bar_{}, log_{};
    std::vector<RingPixel> ring_;
    std::vector<Rect> animated_;
    std::vector<uint32_t> still_, pixels_;
};

}  // namespace pc::bootlog
