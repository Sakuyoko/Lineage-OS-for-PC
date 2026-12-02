/*
 * SPDX-FileCopyrightText: 2026 Mateus Seiboth
 * SPDX-License-Identifier: Apache-2.0
 */
#include "prepare_scene.h"

#include <algorithm>
#include <cmath>

namespace pc::bootlog {

namespace {

// Sizes on a 1080-line screen; the pictures are made at twice them (prepare/make_assets.py).
constexpr double kReferenceHeight = 1080, kReferenceWidth = 1500;
constexpr double kMinScale = 0.45;
constexpr double kArt = 300, kRingRadius = 208, kRingWidth = 9, kGlowRadius = 520;
constexpr double kBarWidth = 560, kBarHeight = 10;
constexpr double kFloat = 5, kFloatSeconds = 4.2;
constexpr double kRingSeconds = 1.6, kLightSeconds = 2.4;
constexpr double kPi = 3.14159265358979323846;

constexpr Rgb kTop = {24, 12, 52}, kBottom = {9, 4, 22}, kGlow = {92, 48, 190};
constexpr Rgb kPurple = {150, 92, 255}, kOrange = {250, 150, 45}, kTrack = {44, 26, 92};

uint8_t toByte(double value) { return static_cast<uint8_t>(std::clamp(value, 0.0, 255.0) + 0.5 > 255 ? 255 : std::clamp(value, 0.0, 255.0) + 0.5); }

Rgb mixColor(Rgb a, Rgb b, double t) {
    const double k = std::clamp(t, 0.0, 1.0);
    return {toByte(a.r + (b.r - a.r) * k), toByte(a.g + (b.g - a.g) * k), toByte(a.b + (b.b - a.b) * k)};
}

// The picture at `factor` of its own size.
Image resize(const Image& source, double factor) {
    return scaleToFit(source, static_cast<int>(std::lround(std::max(source.width, source.height) * factor)));
}

// How much of a pixel a pill (a bar with round ends) covers, by its distance to the pill's axis.
double pillCoverage(const Rect& r, double x, double y) {
    const double radius = r.height() / 2.0, middle = (r.top + r.bottom) / 2.0;
    const double nearest = std::clamp(x, r.left + radius, std::max(r.left + radius, r.right - radius));
    return std::clamp(radius - std::hypot(x - nearest, y - middle) + 0.5, 0.0, 1.0);
}

}  // namespace

int PrepareScene::scaled(double size) const { return static_cast<int>(std::lround(size * scale_)); }

PrepareScene::PrepareScene(const PrepareAssets& assets, int width, int height)
    : width_(width),
      height_(height),
      scale_(std::max(kMinScale, std::min(height / kReferenceHeight, width / kReferenceWidth))),
      pixels_(static_cast<size_t>(width) * static_cast<size_t>(height)) {
    std::vector<int> cells;
    for (const GrayImage& strip : assets.fonts) cells.push_back(strip.height / 2);
    if (!cells.empty()) {
        const FontChoice choice = chooseFont(width, height, 0, cells);
        font_ = Font::fromStrip(assets.fonts[choice.index], choice.scale);
    }
    art_ = scaleToFit(assets.art, scaled(kArt));
    for (size_t i = 0; i < stages_.size(); ++i) stages_[i] = resize(assets.stages[i], scale_ / 2);
    const Image title = resize(assets.title, scale_ / 2), note = resize(assets.note, scale_ / 2);

    const int cell = font_ ? font_->cellHeight() : 0;
    const int ring = scaled(2 * kRingRadius + kRingWidth), gap = scaled(26);
    const int total = ring + gap + title.height + scaled(8) + note.height + scaled(40) + scaled(kBarHeight) +
                      scaled(20) + stages_[0].height;
    const int logHeight = kLogRows * cell + cell;
    const int top = std::max(scaled(16), (height - logHeight - total) / 2);
    ringX_ = width / 2;
    ringY_ = top + ring / 2;
    artX_ = ringX_ - art_.width / 2;
    artY_ = ringY_ - art_.height / 2;
    const int titleY = top + ring + gap, noteY = titleY + title.height + scaled(8);
    const int barY = noteY + note.height + scaled(40);
    bar_ = {width / 2 - scaled(kBarWidth) / 2, barY, width / 2 + scaled(kBarWidth) / 2,
            barY + std::max(4, scaled(kBarHeight))};
    stageY_ = bar_.bottom + scaled(20);
    log_ = {scaled(40), height - logHeight, width - scaled(40), height - cell};

    still_.resize(pixels_.size());
    Canvas canvas(still_.data(), width, height, width);
    drawBackground(canvas);
    drawImage(canvas, title, (width - title.width) / 2, titleY);
    drawImage(canvas, note, (width - note.width) / 2, noteY);
    pixels_ = still_;
    makeRing();

    const int half = ring / 2 + 2, rise = scaled(kFloat) + 2;
    const int stageHalf = std::max(scaled(kBarWidth) / 2, 1) + scaled(80);
    animated_ = {{ringX_ - half, std::max(0, ringY_ - half - rise), ringX_ + half, ringY_ + half + rise},
                 {std::max(0, width / 2 - stageHalf), bar_.top - 2, std::min(width, width / 2 + stageHalf),
                  std::min(height, stageY_ + stages_[0].height)},
                 {0, std::clamp(log_.top, 0, height), width, height}};
    for (Rect& r : animated_) r = {std::max(0, r.left), r.top, std::min(width, r.right), std::min(height, r.bottom)};
}

// From a lighter top to a darker bottom, with a glow behind the capybara.
void PrepareScene::drawBackground(Canvas& canvas) const {
    const double radius = kGlowRadius * scale_;
    for (int y = 0; y < height_; ++y) {
        const Rgb base = mixColor(kTop, kBottom, static_cast<double>(y) / height_);
        for (int x = 0; x < width_; ++x) {
            const double d = std::hypot(x - ringX_, y - ringY_) / radius;
            const double glow = d < 1 ? (1 - d) * (1 - d) * 0.42 : 0;
            canvas.fill({x, y, x + 1, y + 1}, mixColor(base, kGlow, glow));
        }
    }
}

void PrepareScene::makeRing() {
    const double radius = kRingRadius * scale_, half = std::max(1.5, kRingWidth * scale_ / 2);
    const int reach = static_cast<int>(radius + half) + 2;
    for (int dy = -reach; dy <= reach; ++dy)
        for (int dx = -reach; dx <= reach; ++dx) {
            const double cover = std::clamp(half - std::abs(std::hypot(dx, dy) - radius) + 0.5, 0.0, 1.0);
            if (cover <= 0) continue;
            const double turn = std::atan2(dy, dx) / (2 * kPi) + 0.5;
            ring_.push_back({ringX_ + dx, ringY_ + dy, static_cast<float>(turn), toByte(cover * 255)});
        }
}

// Two lights chasing each other, each with a tail that fades out, over a dim circle.
void PrepareScene::drawRing(Canvas& canvas, double turns) const {
    for (const RingPixel& p : ring_) {
        double behind = turns - p.turn;
        behind -= std::floor(behind);
        const double half = behind * 2 - std::floor(behind * 2);
        const double tail = half < 0.8 ? (1 - half / 0.8) * (1 - half / 0.8) : 0;
        const Rgb color = mixColor(kPurple, kOrange, behind < 0.5 ? tail : tail * 0.15);
        canvas.blend(p.x, p.y, kTrack, static_cast<uint8_t>(p.coverage * 0.55));
        canvas.blend(p.x, p.y, color, toByte(p.coverage * tail));
    }
}

void PrepareScene::drawBar(Canvas& canvas, double progress, double light) const {
    const int filled = std::max(bar_.height(), static_cast<int>(bar_.width() * std::clamp(progress, 0.0, 100.0) / 100));
    const Rect fill = {bar_.left, bar_.top, bar_.left + filled, bar_.bottom};
    const double center = bar_.left + light * (bar_.width() + 2 * scaled(120)) - scaled(120);
    for (int y = bar_.top - 1; y <= bar_.bottom; ++y)
        for (int x = bar_.left - 1; x <= bar_.right; ++x) {
            const double track = pillCoverage(bar_, x + 0.5, y + 0.5);
            if (track <= 0) continue;
            canvas.blend(x, y, kTrack, toByte(track * 200));
            const double done = pillCoverage(fill, x + 0.5, y + 0.5);
            if (done <= 0) continue;
            const double shine = std::exp(-std::pow((x - center) / scaled(60), 2));
            const Rgb base = mixColor(kPurple, kOrange, static_cast<double>(x - bar_.left) / bar_.width());
            canvas.blend(x, y, mixColor(base, {255, 255, 255}, shine * 0.6), toByte(done * 255));
        }
}

// The newest line at the bottom; the older ones fade into the background.
void PrepareScene::drawLog(Canvas& canvas, const std::vector<Line>& log) const {
    if (!font_) return;
    const int cols = log_.width() / font_->cellWidth();
    const size_t shown = std::min<size_t>(log.size(), kLogRows);
    for (size_t i = 0; i < shown; ++i) {
        const Line& line = log[log.size() - 1 - i];
        const double strength = 0.62 * (1 - static_cast<double>(i) / kLogRows);
        font_->draw(canvas, log_.left, log_.bottom - static_cast<int>(i + 1) * font_->cellHeight(), line.text,
                    mixColor(kBottom, defaultPalette().forKind(line.kind), strength), Weight::kRegular, cols);
    }
}

void PrepareScene::draw(const PrepareState& state, int64_t elapsedMs) {
    for (const Rect& r : animated_)
        for (int y = r.top; y < r.bottom; ++y) {
            const auto from = still_.begin() + static_cast<ptrdiff_t>(y) * width_ + r.left;
            std::copy(from, from + r.width(), pixels_.begin() + static_cast<ptrdiff_t>(y) * width_ + r.left);
        }
    Canvas canvas(pixels_.data(), width_, height_, width_);
    const double seconds = static_cast<double>(elapsedMs) / 1000.0;
    const double turns = seconds / kRingSeconds / 2;
    const double light = seconds / kLightSeconds - std::floor(seconds / kLightSeconds);
    drawRing(canvas, turns);
    const int rise = static_cast<int>(std::lround(std::sin(seconds * 2 * kPi / kFloatSeconds) * kFloat * scale_));
    drawImage(canvas, art_, artX_, artY_ + rise);
    drawBar(canvas, state.progress, light);
    const Image& stage = stages_[static_cast<size_t>(state.stage)];
    drawImage(canvas, stage, (width_ - stage.width) / 2, stageY_);
    drawLog(canvas, state.log);
}

}  // namespace pc::bootlog
