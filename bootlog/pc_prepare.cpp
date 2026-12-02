/*
 * SPDX-FileCopyrightText: 2026 Mateus Seiboth
 * SPDX-License-Identifier: Apache-2.0
 *
 * pc-prepare: the screen of the minutes before SurfaceFlinger, when a system starts for the first
 * time (new user data, or an update): APEXes are unpacked and ART compiled then. pc-init runs it
 * from the initrd; it is a static binary, so it needs nothing of Android. The picture
 * (prepare_scene) goes straight to the graphics cards (DRM dumb buffers), on every connected
 * output; the stage and the lines at the bottom come from the kernel's log, where Android's init
 * and apexd write too.
 *
 * The compositor must find the cards free: it is master of a card only for the moment a call needs
 * it, and lets go for good when init starts the compositor. From then on it only writes to the
 * memory of its buffers, until the boot animation starts.
 *
 * Usage: pc-prepare LANGUAGE    (the working folder is the boot log's: /system_ext/etc/pc-bootlog)
 */
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <errno.h>
#include <fcntl.h>
#include <png.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "bootlog_model.h"
#include "bootlog_render.h"
#include "prepare_scene.h"

namespace pc::bootlog {
namespace {

constexpr const char* kFontFiles[] = {"font-12x22.png", "font-17x32.png"};
constexpr const char* kLanguages[] = {"en", "pt", "es"};
constexpr const char* kStageFiles[] = {"starting", "unpacking", "runtime", "graphics"};  // by PrepareStage
constexpr int kCards = 8;
constexpr int64_t kFrameMs = 33;
constexpr int64_t kRescanMs = 500;
// How often a card is asked to show what changed; one that shows its memory needs it no more than that.
constexpr int64_t kPresentMs = 66;
// Looking for what is connected is slow on some cards.
constexpr int64_t kNoOutputMs = 3000;
constexpr int64_t kMaxMs = 30 * 60 * 1000;
constexpr int64_t kAfterAnimationMs = 1500;
constexpr size_t kMaxLines = 200;
constexpr int kNice = 5;

int64_t nowMs() {
    timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return int64_t{ts.tv_sec} * 1000 + ts.tv_nsec / 1000000;
}

int call(int fd, unsigned long request, void* arg) {
    int rc;
    do rc = ioctl(fd, request, arg);
    while (rc && (errno == EINTR || errno == EAGAIN));
    return rc;
}

// ---- the kernel's log ---------------------------------------------------------------------------

// What a line of the log says about the boot: the stage shown and how far the bar may go.
struct Step {
    std::string_view mark;
    PrepareStage stage;
    int progress;
};

constexpr Step kSteps[] = {
        {"starting service 'apexd'", PrepareStage::kUnpacking, 55},
        {"starting service 'odsign'", PrepareStage::kRuntime, 75},
        {"starting service 'zygote'", PrepareStage::kRuntime, 85},
        {"starting service 'surfaceflinger'", PrepareStage::kGraphics, 95},
};
constexpr std::string_view kComposerMark = "starting service 'vendor.hwcomposer";
constexpr std::string_view kAnimationMark = "starting service 'bootanim'";
constexpr int kFirstProgress = 25;

LineKind kindOf(int priority) {
    constexpr LineKind kKinds[] = {LineKind::kError,   LineKind::kError,  LineKind::kError,  LineKind::kError,
                                   LineKind::kWarning, LineKind::kKernel, LineKind::kNormal, LineKind::kNormal};
    return kKinds[priority & 7];
}

class KernelLog {
  public:
    KernelLog() : fd_(open("/dev/kmsg", O_RDONLY | O_NONBLOCK | O_CLOEXEC)) {}

    // A record a read: "priority,sequence,microseconds,flags;message\n" and, after it, lines with keys.
    void readNew() {
        char record[8192];
        for (;;) {
            const ssize_t n = read(fd_, record, sizeof(record) - 1);
            if (n > 0) addRecord({record, static_cast<size_t>(n)});
            // EPIPE: records were overwritten before they were read; the next read goes on.
            if (n <= 0 && errno != EPIPE && errno != EINTR) return;
        }
    }

    std::vector<Line> lastLines(size_t count) const {
        return {lines_.end() - static_cast<ptrdiff_t>(std::min(count, lines_.size())), lines_.end()};
    }
    PrepareStage stage() const { return stage_; }
    int progress() const { return progress_; }
    bool composerStarted() const { return composer_; }
    bool animationStarted() const { return animation_; }

  private:
    void addRecord(std::string_view record) {
        const size_t semicolon = record.find(';');
        if (semicolon == std::string_view::npos) return;
        const std::string header(record.substr(0, semicolon));
        std::string_view message = record.substr(semicolon + 1);
        message = message.substr(0, message.find('\n'));
        int priority = 6;
        unsigned long long sequence = 0, micros = 0;
        sscanf(header.c_str(), "%d,%llu,%llu", &priority, &sequence, &micros);
        char stamp[32];
        snprintf(stamp, sizeof(stamp), "[%5llu.%03llu] ", micros / 1000000, micros / 1000 % 1000);
        lines_.push_back({stamp + std::string(message), kindOf(priority)});
        if (lines_.size() > kMaxLines) lines_.pop_front();
        for (const Step& step : kSteps) {
            if (message.find(step.mark) == std::string_view::npos || step.progress <= progress_) continue;
            stage_ = step.stage;
            progress_ = step.progress;
        }
        composer_ = composer_ || message.find(kComposerMark) != std::string_view::npos;
        animation_ = animation_ || message.find(kAnimationMark) != std::string_view::npos;
    }

    PrepareStage stage_ = PrepareStage::kStarting;
    int fd_;
    int progress_ = kFirstProgress;
    bool composer_ = false, animation_ = false;
    std::deque<Line> lines_;
};

// ---- assets -------------------------------------------------------------------------------------

struct Decoded {
    int width = 0, height = 0;
    std::vector<uint8_t> bytes;
};

Decoded readPng(const char* path, png_uint_32 format) {
    png_image image;
    memset(&image, 0, sizeof(image));
    image.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_file(&image, path)) return {};
    image.format = format;
    Decoded out{static_cast<int>(image.width), static_cast<int>(image.height),
                std::vector<uint8_t>(PNG_IMAGE_SIZE(image))};
    if (!png_image_finish_read(&image, nullptr, out.bytes.data(), 0, nullptr)) return {};
    return out;
}

Image readImage(const std::string& path) {
    Decoded png = readPng(path.c_str(), PNG_FORMAT_RGBA);
    return {png.width, png.height, std::move(png.bytes)};
}

// False when there is nothing to show: pc-init then writes its text on the console.
bool loadAssets(const std::string& language, PrepareAssets& assets) {
    for (const char* file : kFontFiles) {
        Decoded png = readPng(file, PNG_FORMAT_GRAY);
        if (!png.bytes.empty()) assets.fonts.push_back({png.width, png.height, std::move(png.bytes)});
    }
    const std::string end = "-" + language + ".png";
    assets.art = readImage("prepare/art.png");
    assets.title = readImage("prepare/title" + end);
    assets.note = readImage("prepare/note" + end);
    for (size_t i = 0; i < assets.stages.size(); ++i)
        assets.stages[i] = readImage(std::string("prepare/") + kStageFiles[i] + end);
    return !assets.art.rgba.empty() && !assets.title.rgba.empty();
}

// Every size of screen has its scene, drawn in memory: a card's buffer is slow to read, and blending reads.
class Scenes {
  public:
    explicit Scenes(const PrepareAssets& assets) : assets_(assets) {}

    PrepareScene& find(int width, int height) {
        std::unique_ptr<PrepareScene>& scene = scenes_[{width, height}];
        if (!scene) {
            scene = std::make_unique<PrepareScene>(assets_, width, height);
            scene->draw(state_, elapsed_);
        }
        return *scene;
    }

    void draw(const PrepareState& state, int64_t elapsed) {
        state_ = state;
        elapsed_ = elapsed;
        for (auto& [size, scene] : scenes_) scene->draw(state, elapsed);
    }

  private:
    const PrepareAssets& assets_;
    PrepareState state_;
    int64_t elapsed_ = 0;
    std::map<std::pair<int, int>, std::unique_ptr<PrepareScene>> scenes_;
};

// The canvas is RGBX, as Android's surfaces; a DRM buffer of depth 24 is XRGB.
void copyRect(const PrepareScene& scene, const Rect& rect, uint8_t* out, uint32_t pitch) {
    std::vector<uint32_t> row(static_cast<size_t>(std::max(0, rect.width())));
    for (int y = rect.top; y < rect.bottom; ++y) {
        const uint32_t* in = &scene.pixels()[static_cast<size_t>(y) * static_cast<size_t>(scene.width()) + rect.left];
        std::transform(in, in + row.size(), row.begin(), [](uint32_t p) {
            return (p & 0xff00ff00u) | (p & 0xffu) << 16 | (p >> 16 & 0xffu);
        });
        memcpy(out + static_cast<size_t>(y) * pitch + static_cast<size_t>(rect.left) * 4, row.data(),
               row.size() * sizeof(uint32_t));
    }
}

// ---- the cards ----------------------------------------------------------------------------------

struct Output {
    uint32_t connector = 0, crtc = 0, fb = 0;
    drm_mode_modeinfo mode = {};
    uint8_t* pixels = nullptr;
    uint64_t size = 0;
    uint32_t pitch = 0;
    bool isDrawn = false;  // the still parts are in the buffer
};

class Card {
  public:
    static std::unique_ptr<Card> open(const std::string& path, Scenes& scenes) {
        const int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) return nullptr;
        std::unique_ptr<Card> card(new Card(fd));
        card->findOutputs();
        card->copy(scenes);
        card->show();
        card->letGo();
        return card;
    }

    ~Card() {
        for (const Output& out : outputs_) munmap(out.pixels, out.size);
        close(fd_);
    }

    bool hasOutputs() const { return !outputs_.empty(); }

    // A driver that takes over the firmware's screen unplugs the card that was on it.
    bool isAlive() const {
        drm_version version = {};
        return !call(fd_, DRM_IOCTL_VERSION, &version);
    }

    void copy(Scenes& scenes) {
        for (Output& out : outputs_) {
            const PrepareScene& scene = scenes.find(out.mode.hdisplay, out.mode.vdisplay);
            const std::vector<Rect> all = {{0, 0, scene.width(), scene.height()}};
            for (const Rect& rect : out.isDrawn ? scene.animated() : all) copyRect(scene, rect, out.pixels, out.pitch);
            out.isDrawn = true;
        }
    }

    // False when somebody else is the card's master: the compositor is here.
    bool present() {
        if (call(fd_, DRM_IOCTL_SET_MASTER, nullptr)) return errno == ENODEV;
        for (const Output& out : outputs_) {
            drm_mode_crtc crtc = {};
            crtc.crtc_id = out.crtc;
            // The kernel's console may have put its own picture back.
            if (!call(fd_, DRM_IOCTL_MODE_GETCRTC, &crtc) && crtc.fb_id != out.fb) setOutput(out);
            drm_mode_fb_dirty_cmd dirty = {};
            dirty.fb_id = out.fb;
            call(fd_, DRM_IOCTL_MODE_DIRTYFB, &dirty);
        }
        letGo();
        return true;
    }

  private:
    explicit Card(int fd) : fd_(fd) {}

    void letGo() { call(fd_, DRM_IOCTL_DROP_MASTER, nullptr); }

    void setOutput(const Output& out) {
        uint32_t connector = out.connector;
        drm_mode_crtc crtc = {};
        crtc.crtc_id = out.crtc;
        crtc.fb_id = out.fb;
        crtc.set_connectors_ptr = reinterpret_cast<uintptr_t>(&connector);
        crtc.count_connectors = 1;
        crtc.mode = out.mode;
        crtc.mode_valid = 1;
        call(fd_, DRM_IOCTL_MODE_SETCRTC, &crtc);
    }

    void show() {
        for (const Output& out : outputs_) setOutput(out);
    }

    void findOutputs() {
        drm_mode_card_res res = {};
        if (call(fd_, DRM_IOCTL_MODE_GETRESOURCES, &res)) return;
        std::vector<uint32_t> crtcs(res.count_crtcs), connectors(res.count_connectors);
        res.count_fbs = res.count_encoders = 0;
        res.crtc_id_ptr = reinterpret_cast<uintptr_t>(crtcs.data());
        res.connector_id_ptr = reinterpret_cast<uintptr_t>(connectors.data());
        if (call(fd_, DRM_IOCTL_MODE_GETRESOURCES, &res)) return;
        crtcs.resize(std::min<size_t>(crtcs.size(), res.count_crtcs));
        connectors.resize(std::min<size_t>(connectors.size(), res.count_connectors));
        uint32_t used = 0;
        for (const uint32_t connector : connectors) addOutput(connector, crtcs, used);
    }

    void addOutput(uint32_t connector, const std::vector<uint32_t>& crtcs, uint32_t& used) {
        drm_mode_get_connector conn = {};
        conn.connector_id = connector;
        if (call(fd_, DRM_IOCTL_MODE_GETCONNECTOR, &conn) || conn.connection != 1 || !conn.count_modes) return;
        std::vector<drm_mode_modeinfo> modes(conn.count_modes);
        std::vector<uint32_t> encoders(conn.count_encoders);
        conn.count_props = 0;
        conn.modes_ptr = reinterpret_cast<uintptr_t>(modes.data());
        conn.encoders_ptr = reinterpret_cast<uintptr_t>(encoders.data());
        if (call(fd_, DRM_IOCTL_MODE_GETCONNECTOR, &conn) || !conn.count_modes) return;
        modes.resize(std::min<size_t>(modes.size(), conn.count_modes));
        encoders.resize(std::min<size_t>(encoders.size(), conn.count_encoders));
        const std::optional<size_t> index = findCrtc(encoders, crtcs, used);
        if (!index) return;
        Output out;
        out.connector = connector;
        out.crtc = crtcs[*index];
        const auto preferred = std::find_if(modes.begin(), modes.end(), [](const drm_mode_modeinfo& mode) {
            return (mode.type & DRM_MODE_TYPE_PREFERRED) != 0;
        });
        out.mode = preferred == modes.end() ? modes.front() : *preferred;
        if (!makeBuffer(out)) return;
        used |= 1u << *index;
        outputs_.push_back(out);
    }

    std::optional<size_t> findCrtc(const std::vector<uint32_t>& encoders, const std::vector<uint32_t>& crtcs,
                                   uint32_t used) const {
        for (const uint32_t id : encoders) {
            drm_mode_get_encoder enc = {};
            enc.encoder_id = id;
            if (call(fd_, DRM_IOCTL_MODE_GETENCODER, &enc)) continue;
            for (size_t i = 0; i < std::min<size_t>(crtcs.size(), 32); ++i)
                if ((enc.possible_crtcs & ~used) >> i & 1) return i;
        }
        return std::nullopt;
    }

    bool makeBuffer(Output& out) {
        drm_mode_create_dumb dumb = {};
        dumb.width = out.mode.hdisplay;
        dumb.height = out.mode.vdisplay;
        dumb.bpp = 32;
        if (call(fd_, DRM_IOCTL_MODE_CREATE_DUMB, &dumb)) return false;
        drm_mode_fb_cmd fb = {};
        fb.width = dumb.width;
        fb.height = dumb.height;
        fb.pitch = dumb.pitch;
        fb.bpp = 32;
        fb.depth = 24;
        fb.handle = dumb.handle;
        drm_mode_map_dumb map = {};
        map.handle = dumb.handle;
        if (call(fd_, DRM_IOCTL_MODE_ADDFB, &fb) || call(fd_, DRM_IOCTL_MODE_MAP_DUMB, &map)) return false;
        void* pixels = mmap(nullptr, dumb.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, static_cast<off_t>(map.offset));
        if (pixels == MAP_FAILED) return false;
        out.fb = fb.fb_id;
        out.pixels = static_cast<uint8_t*>(pixels);
        out.size = dumb.size;
        out.pitch = dumb.pitch;
        return true;
    }

    int fd_;
    std::vector<Output> outputs_;
};

class Cards {
  public:
    // Opens what appeared and drops what went away. A card without a connected output is tried again.
    void rescan(Scenes& scenes) {
        for (int i = 0; i < kCards; ++i) {
            std::unique_ptr<Card>& card = cards_[i];
            if (card && !card->isAlive()) card.reset();
            if (card || nowMs() < retryAt_[i]) continue;
            card = Card::open("/dev/dri/card" + std::to_string(i), scenes);
            if (!card || card->hasOutputs()) continue;
            card.reset();
            retryAt_[i] = nowMs() + kNoOutputMs;
        }
    }

    void copy(Scenes& scenes) {
        for (const auto& card : cards_)
            if (card) card->copy(scenes);
    }

    bool present() {
        return std::all_of(std::begin(cards_), std::end(cards_),
                           [](const auto& card) { return !card || card->present(); });
    }

  private:
    std::unique_ptr<Card> cards_[kCards];
    int64_t retryAt_[kCards] = {};
};

// ---- the run ------------------------------------------------------------------------------------

class Preparation {
  public:
    explicit Preparation(const PrepareAssets& assets) : scenes_(assets) {}

    void run() {
        int64_t nextScan = 0, animationAt = 0;
        while (elapsed() < kMaxMs) {
            readLog();
            drawScenes();
            if (!released_ && nowMs() >= nextScan) {
                cards_.rescan(scenes_);
                nextScan = nowMs() + kRescanMs;
            }
            cards_.copy(scenes_);
            present();
            if (log_.animationStarted() && !animationAt) animationAt = nowMs();
            if (animationAt && nowMs() - animationAt > kAfterAnimationMs) return;
            usleep(kFrameMs * 1000);
        }
    }

  private:
    int64_t elapsed() const { return nowMs() - start_; }

    void readLog() {
        log_.readNew();
        released_ = released_ || log_.composerStarted();
    }

    // Between two steps the bar slows down on its way to the next one, and never reaches it.
    void drawScenes() {
        const double creep = 1.0 - std::exp(-static_cast<double>(elapsed()) / 45000.0);
        const double target = log_.progress() * (0.3 + 0.7 * creep);
        shown_ += std::max(0.0, target - shown_) * 0.06;
        scenes_.draw({log_.stage(), shown_, log_.lastLines(PrepareScene::kLogRows)}, elapsed());
    }

    void present() {
        if (nowMs() < nextPresent_) return;
        nextPresent_ = nowMs() + kPresentMs;
        // Read again: the compositor may have started while the frame was drawn.
        readLog();
        if (!released_) released_ = !cards_.present();
    }

    const int64_t start_ = nowMs();
    int64_t nextPresent_ = 0;
    KernelLog log_;
    Scenes scenes_;
    Cards cards_;
    bool released_ = false;  // the cards are the compositor's
    double shown_ = 0;
};

}  // namespace
}  // namespace pc::bootlog

int main(int argc, char** argv) {
    using namespace pc::bootlog;
    const std::string_view wanted = argc > 1 ? argv[1] : "";
    const auto language = std::find(std::begin(kLanguages), std::end(kLanguages), wanted);
    static PrepareAssets assets;
    if (!loadAssets(language == std::end(kLanguages) ? kLanguages[0] : *language, assets)) return 1;
    setpriority(PRIO_PROCESS, 0, kNice);
    Preparation(assets).run();
    return 0;
}
