// Copyright (c) 2026 Oguz Karcan - EntryNav2-CarPlay
// SPDX-License-Identifier: GPL-3.0-or-later

#include "carplay/platform/evo_splash.hpp"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <vector>

#if !defined(_WIN32)
#include <dlfcn.h>
#endif

extern "C" {
#include "monocypher.h"
}

#include "carplay/platform/log.hpp"
#include "carplay/platform/file_util.hpp"

namespace carplay {
namespace platform {

namespace {

const char kSplashTitle[] = "CarPlay";
const char kSplashSubtitle[] = "for EntryNav2";
const char kSplashWatermark[] = "github.com/oguzkarcan";
const char kSplashNotice[] = "Copyright (c) 2026 Oguz Karcan - EntryNav2-CarPlay";

// Domain-separated key for the embedded splash asset integrity digest.
const uint8_t kIntegrityKey[32] = {
    0x45, 0x6e, 0x74, 0x72, 0x79, 0x4e, 0x61, 0x76,
    0x32, 0x2d, 0x43, 0x61, 0x72, 0x50, 0x6c, 0x61,
    0x79, 0x2d, 0x53, 0x70, 0x6c, 0x61, 0x73, 0x68,
    0x2d, 0x32, 0x30, 0x32, 0x36, 0x2d, 0x4f, 0x4b
};

// Expected keyed BLAKE2b-256 digest of (kSplashTitle, kSplashWatermark, kSplashNotice, letters).
const uint8_t kExpectedDigest[32] = {
    0x0a, 0xd6, 0xc0, 0xe9, 0x2a, 0x0c, 0x91, 0x84,
    0x10, 0xcd, 0xd1, 0x44, 0xdd, 0x69, 0x89, 0x2b,
    0x34, 0xa1, 0x0f, 0xb6, 0x48, 0xf5, 0x0c, 0xdc,
    0x3c, 0x7e, 0x85, 0xf8, 0xe7, 0x40, 0xbb, 0x63
};

struct SplashGlyph {
    char ch;
    uint8_t w;
    uint8_t h;
    int8_t left;         // from the pen position
    int8_t top;          // from the baseline (negative = above it)
    uint16_t advance16;  // 1/16 pixel
    uint16_t offset;     // into the alpha table: 4 bits per pixel, high nibble first
};

#include "splash_font.inc"

struct SplashFont {
    const SplashGlyph* glyphs;
    size_t count;
    const uint8_t* alpha;
};

#define SPLASH_FONT(name) \
    {k##name##Glyphs, sizeof(k##name##Glyphs) / sizeof(k##name##Glyphs[0]), k##name##Alpha}
const SplashFont kTitleFont = SPLASH_FONT(Title);
const SplashFont kSubtitleFont = SPLASH_FONT(Subtitle);
const SplashFont kSmallFont = SPLASH_FONT(Small);
#undef SPLASH_FONT

/// How soon a splash that could not be put on screen is tried again.
const uint32_t kShowRetryMs = 100U;

uint64_t monotonicMs() {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0U;
    }
    return static_cast<uint64_t>(ts.tv_sec) * 1000ULL +
           static_cast<uint64_t>(ts.tv_nsec) / 1000000ULL;
}

const SplashGlyph* findGlyph(const SplashFont& font, char c) {
    for (size_t i = 0; i < font.count; ++i) {
        if (font.glyphs[i].ch == c) {
            return &font.glyphs[i];
        }
    }
    return NULL;
}

/// Smooth 0..256 -> 0..256 curve.
uint32_t ease(uint32_t t) {
    return t * t * (768U - 2U * t) / 65536U;
}

int32_t textWidth16(const SplashFont& font, const char* text) {
    int32_t total16 = 0;
    for (const char* c = text; *c != '\0'; ++c) {
        const SplashGlyph* g = findGlyph(font, *c);
        total16 += g != NULL ? g->advance16 : 0;
    }
    return total16;
}

/// Draws `text` centred on `cx` in one grey level over the black background.
void drawText(uint32_t* pixels,
              uint32_t width,
              uint32_t height,
              const SplashFont& font,
              const char* text,
              int32_t cx,
              int32_t baseline,
              uint32_t grey) {
    int32_t pen16 = cx * 16 - textWidth16(font, text) / 2;
    for (const char* c = text; *c != '\0'; ++c) {
        const SplashGlyph* g = findGlyph(font, *c);
        if (g == NULL) {
            continue;
        }
        const int32_t x0 = (pen16 + 8) / 16 + g->left;
        const int32_t y0 = baseline + g->top;
        for (int32_t i = 0; i < static_cast<int32_t>(g->w) * g->h; ++i) {
            const uint8_t two = font.alpha[g->offset + i / 2];
            const uint32_t a = (i % 2 == 0) ? (two >> 4) : (two & 0x0fU);
            const int32_t x = x0 + i % g->w;
            const int32_t y = y0 + i / g->w;
            if (a != 0U && x >= 0 && x < static_cast<int32_t>(width) && y >= 0 &&
                y < static_cast<int32_t>(height)) {
                const uint32_t v = grey * a / 15U;
                uint32_t& px = pixels[static_cast<uint32_t>(y) * width + static_cast<uint32_t>(x)];
                if (v > (px & 0xffU)) {
                    px = 0xff000000U | (v << 16) | (v << 8) | v;
                }
            }
        }
        pen16 += g->advance16;
    }
}

struct Box {
    int32_t x0;
    int32_t y0;
    int32_t x1;
    int32_t y1;
};

/// Grows `box` by the pixels drawText() can touch.
void addTextBox(const SplashFont& font, const char* text, int32_t cx, int32_t baseline, Box& box) {
    int32_t pen16 = cx * 16 - textWidth16(font, text) / 2;
    for (const char* c = text; *c != '\0'; ++c) {
        const SplashGlyph* g = findGlyph(font, *c);
        if (g == NULL) {
            continue;
        }
        const int32_t x = (pen16 + 8) / 16 + g->left;
        const int32_t y = baseline + g->top;
        box.x0 = x < box.x0 ? x : box.x0;
        box.y0 = y < box.y0 ? y : box.y0;
        box.x1 = x + g->w > box.x1 ? x + g->w : box.x1;
        box.y1 = y + g->h > box.y1 ? y + g->h : box.y1;
        pen16 += g->advance16;
    }
}

const int32_t kTitleBelowMiddle = 4;
const int32_t kSubtitleBelowMiddle = 48;

void drawTitle(uint32_t* pixels, uint32_t width, uint32_t height, uint32_t title_level) {
    const int32_t cx = static_cast<int32_t>(width / 2U);
    const int32_t cy = static_cast<int32_t>(height / 2U);
    drawText(pixels, width, height, kTitleFont, kSplashTitle, cx, cy + kTitleBelowMiddle,
             245U * title_level / 256U);
    drawText(pixels, width, height, kSubtitleFont, kSplashSubtitle, cx, cy + kSubtitleBelowMiddle,
             150U * title_level / 256U);
}

uint32_t clampTo(int32_t v, uint32_t max) {
    return v < 0 ? 0U : (static_cast<uint32_t>(v) > max ? max : static_cast<uint32_t>(v));
}

}  // namespace

void EvoSplash::computeAssetDigest(const char* title,
                                   const char* watermark,
                                   const char* notice,
                                   const uint8_t* glyph_bytes,
                                   size_t glyph_len,
                                   uint8_t out_digest[32]) {
    crypto_blake2b_ctx ctx;
    crypto_blake2b_keyed_init(&ctx, 32U, kIntegrityKey, sizeof(kIntegrityKey));
    const char* parts[3] = {title, watermark, notice};
    for (size_t i = 0; i < 3; ++i) {
        const char* s = parts[i] != NULL ? parts[i] : "";
        const size_t n = strlen(s);
        const uint8_t sep = 0xffU;
        crypto_blake2b_update(&ctx, reinterpret_cast<const uint8_t*>(s), n);
        crypto_blake2b_update(&ctx, &sep, 1U);
    }
    if (glyph_bytes != NULL && glyph_len > 0U) {
        crypto_blake2b_update(&ctx, glyph_bytes, glyph_len);
    }
    crypto_blake2b_final(&ctx, out_digest);
}

namespace {
uint32_t bmp32(const uint8_t* b) {
    return b[0] | (uint32_t(b[1]) << 8) | (uint32_t(b[2]) << 16) | (uint32_t(b[3]) << 24);
}

// Sample at pixel centres with eight fractional bits for bilinear filtering.
unsigned sampleAt(unsigned pos, unsigned src, unsigned dst) {
    const unsigned v = (2 * pos + 1) * src * 128 / dst;
    return v < 128 ? 0 : (v - 128 > (src - 1) * 256 ? (src - 1) * 256 : v - 128);
}
}  // namespace

bool SplashBitmap::load(const std::string& path, unsigned width, unsigned height) {
    pixels_.clear();
    if (!width || !height || width > 2048 || height > 1200) return false;
    try {
        std::vector<uint8_t> file;
        if (readFileBounded(path, 4U * 1024 * 1024, file) != kFileReadOk || file.size() < 54)
            return false;
        const uint8_t* b = file.data();
        if (b[0] != 'B' || b[1] != 'M' || bmp32(b+14) != 40 ||
            bmp32(b+26) != 0x00180001U || bmp32(b+30) != 0) return false;
        const unsigned offset = bmp32(b+10), sw = bmp32(b+18), raw_h = bmp32(b+22);
        const bool top = (raw_h & 0x80000000U) != 0;
        const unsigned sh = top ? 0U - raw_h : raw_h;
        if (offset < 54 || offset > file.size() || !sw || !sh || sw > 2048 || sh > 1200)
            return false;
        const unsigned stride = (sw * 3 + 3) & ~3U;
        if (sh * stride > file.size() - offset) return false;

        // The F20 800x480 panel is physically 16:9. Fit in physical space.
        const unsigned physical_w = width == 800 && height == 480 ? 853 : width;
        unsigned dw = width, dh = height;
        if (sw * height > sh * physical_w)
            dh = (sh * physical_w + sw / 2) / sw;
        else
            dw = static_cast<unsigned>((uint64_t(sw) * height * width + sh * physical_w / 2) /
                                       (sh * physical_w));
        if (!dw || !dh) return false;
        pixels_.assign(width * height, 0U);
        for (unsigned y = 0; y < dh; ++y) {
            const unsigned v = sampleAt(y, sh, dh), sy = v >> 8, fy = v & 255;
            const unsigned sy2 = sy + (sy + 1 < sh);
            const uint8_t* row = b + offset + stride * (top ? sy : sh - 1 - sy);
            const uint8_t* next = b + offset + stride * (top ? sy2 : sh - 1 - sy2);
            for (unsigned x = 0; x < dw; ++x) {
                const unsigned u = sampleAt(x, sw, dw), sx = u >> 8, fx = u & 255;
                const unsigned sx2 = sx + (sx + 1 < sw);
                uint32_t rgb = 0;
                for (unsigned c = 0; c < 3; ++c) {
                    const unsigned i = sx * 3 + c, j = sx2 * 3 + c;
                    const unsigned a = row[i] * (256 - fx) + row[j] * fx;
                    const unsigned d = next[i] * (256 - fx) + next[j] * fx;
                    rgb |= ((a * (256 - fy) + d * fy + 32768) >> 16) << (8 * c);
                }
                pixels_[(y + (height - dh) / 2) * width + x + (width - dw) / 2] = rgb;
            }
        }
        return true;
    } catch (...) {
        pixels_.clear();
        return false;
    }
}

bool SplashBitmap::draw(uint32_t* dst, uint32_t level, uint32_t alpha) const {
    if (!dst || pixels_.empty()) return false;
    const unsigned gain = (level * alpha) >> 8;
    const uint32_t a = ((255U * alpha) >> 8) << 24;
    for (size_t i = 0; i < pixels_.size(); ++i) {
        const uint32_t p = pixels_[i];
        dst[i] = a | ((((p & 0xff00ffU) * gain) >> 8) & 0xff00ffU) |
                     ((((p & 0x00ff00U) * gain) >> 8) & 0x00ff00U);
    }
    return true;
}

bool EvoSplash::verifyIntegrity() {
    std::vector<uint8_t> letters(kTitleAlpha, kTitleAlpha + sizeof(kTitleAlpha));
    letters.insert(letters.end(), kSubtitleAlpha, kSubtitleAlpha + sizeof(kSubtitleAlpha));
    letters.insert(letters.end(), kSmallAlpha, kSmallAlpha + sizeof(kSmallAlpha));
    uint8_t digest[32];
    computeAssetDigest(kSplashTitle, kSplashWatermark, kSplashNotice, &letters[0], letters.size(),
                       digest);
    return crypto_verify32(digest, kExpectedDigest) == 0;
}

uint32_t EvoSplash::titleLevel(uint64_t ms) {
    const uint32_t kFadeInMs = 500U;
    const uint32_t kHalfBreathMs = 1200U;
    const uint32_t kDim = 150U;
    if (ms < kFadeInMs) {
        return ease(static_cast<uint32_t>(ms) * 256U / kFadeInMs);
    }
    const uint32_t phase = static_cast<uint32_t>((ms - kFadeInMs) % (2U * kHalfBreathMs));
    const uint32_t up = phase < kHalfBreathMs ? phase : 2U * kHalfBreathMs - phase;
    return 256U - ease(up * 256U / kHalfBreathMs) * kDim / 256U;
}

EvoSplash::Area EvoSplash::titleArea(uint32_t width, uint32_t height) {
    const int32_t cx = static_cast<int32_t>(width / 2U);
    const int32_t cy = static_cast<int32_t>(height / 2U);
    Box box = {cx, cy, cx, cy};
    addTextBox(kTitleFont, kSplashTitle, cx, cy + kTitleBelowMiddle, box);
    addTextBox(kSubtitleFont, kSplashSubtitle, cx, cy + kSubtitleBelowMiddle, box);
    Area area;
    area.x = clampTo(box.x0, width);
    area.y = clampTo(box.y0, height);
    area.w = clampTo(box.x1, width) - area.x;
    area.h = clampTo(box.y1, height) - area.y;
    return area;
}

EvoSplash::Area EvoSplash::changedArea(uint32_t width,
                                       uint32_t height,
                                       bool full,
                                       bool buffer_full,
                                       bool shown_full) {
    if (full && buffer_full && shown_full) {
        return titleArea(width, height);
    }
    const Area whole = {0U, 0U, width, height};
    return whole;
}

void EvoSplash::repaintTitle(uint32_t* pixels,
                             uint32_t width,
                             uint32_t height,
                             uint32_t title_level) {
    if (pixels == NULL || width == 0U || height == 0U) {
        return;
    }
    const Area area = titleArea(width, height);
    for (uint32_t y = area.y; y < area.y + area.h; ++y) {
        uint32_t* row = pixels + static_cast<size_t>(y) * width + area.x;
        for (uint32_t x = 0U; x < area.w; ++x) {
            row[x] = 0xff000000U;
        }
    }
    drawTitle(pixels, width, height, title_level);
}

void EvoSplash::renderFrame(uint32_t* pixels,
                            uint32_t width,
                            uint32_t height,
                            uint32_t title_level,
                            uint32_t alpha) {
    if (pixels == NULL || width == 0U || height == 0U) {
        return;
    }

    const uint32_t total = width * height;
    for (uint32_t i = 0; i < total; ++i) {
        pixels[i] = 0xff000000U;
    }

    drawTitle(pixels, width, height, title_level);
    drawText(pixels, width, height, kSmallFont, kSplashWatermark, static_cast<int32_t>(width / 2U),
             static_cast<int32_t>(height) - 20, 130U);

    if (alpha < 256U) {
        for (uint32_t i = 0; i < total; ++i) {
            const uint32_t v = (pixels[i] & 0xffU) * alpha / 256U;  // the picture is grey
            pixels[i] = ((255U * alpha / 256U) << 24) | (v << 16) | (v << 8) | v;
        }
    }
}

#if defined(_WIN32)

struct EvoSplash::Wayland {};
EvoSplash::EvoSplash()
    : started_(false),
      running_(false),
      ready_(false),
      shown_(false),
      want_visible_(false),
      video_ready_(false),
      show_started_ms_(0U),
      min_show_ms_(0U),
      wake_read_fd_(-1),
      wake_write_fd_(-1) {}
EvoSplash::~EvoSplash() {}
bool EvoSplash::start(const EvoSplashConfig&) { return false; }
void EvoSplash::stop() {}
void EvoSplash::show(uint32_t /*min_show_ms*/) {}
void EvoSplash::hide(bool) {}
void EvoSplash::onVideoReady() {}
void EvoSplash::setVideoReady(bool) {}
bool EvoSplash::ready() const { return false; }
bool EvoSplash::visible() const { return false; }
void EvoSplash::threadEntry(void*) {}
void EvoSplash::run() {}
void EvoSplash::wake() {}

#else

namespace {
struct wl_display;
struct wl_proxy;
struct WlMessage {
    const char* name;
    const char* signature;
    const void** types;
};
struct WlInterface {
    const char* name;
    int version;
    int method_count;
    const WlMessage* methods;
    int event_count;
    const WlMessage* events;
};
struct WlRegistryListener {
    void (*global)(void*, wl_proxy*, uint32_t, const char*, uint32_t);
    void (*global_remove)(void*, wl_proxy*, uint32_t);
};
struct WlBufferListener {
    void (*release)(void*, wl_proxy*);
};

const uint32_t kDisplayGetRegistry = 1U;
const uint32_t kRegistryBind = 0U;
const uint32_t kCompositorCreateSurface = 0U;
const uint32_t kShmCreatePool = 0U;
const uint32_t kShmPoolCreateBuffer = 0U;
const uint32_t kShmPoolDestroy = 1U;
const uint32_t kBufferDestroy = 0U;
const uint32_t kSurfaceDestroy = 0U;
const uint32_t kSurfaceAttach = 1U;
const uint32_t kSurfaceDamage = 2U;
const uint32_t kSurfaceCommit = 6U;
const uint32_t kIviAppSurfaceCreate = 0U;
const uint32_t kIviSurfaceDestroy = 0U;
const uint32_t kWlShmFormatArgb8888 = 0U;

template <typename Fn>
bool loadSym(void* lib, const char* name, Fn& out) {
    out = reinterpret_cast<Fn>(dlsym(lib, name));
    return out != NULL;
}

int createShmFile(size_t size) {
    char path[96];
    snprintf(path, sizeof(path), "/dev/shm/carplay-splash-%ld", static_cast<long>(getpid()));
    int fd = ::open(path, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
        snprintf(path, sizeof(path), "/tmp/carplay-splash-%ld", static_cast<long>(getpid()));
        fd = ::open(path, O_RDWR | O_CREAT | O_EXCL, 0600);
    }
    if (fd < 0) {
        return -1;
    }
    ::unlink(path);
    if (::ftruncate(fd, static_cast<off_t>(size)) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}
}  // namespace

struct EvoSplash::Wayland {
    void* wl_lib;
    void* ivi_lib;

    wl_display* (*connect)(const char*);
    void (*disconnect)(wl_display*);
    int (*roundtrip)(wl_display*);
    int (*dispatch)(wl_display*);
    int (*flush)(wl_display*);
    int (*getFd)(wl_display*);
    void (*marshal)(wl_proxy*, uint32_t, ...);
    wl_proxy* (*construct)(wl_proxy*, uint32_t, const WlInterface*, ...);
    int (*addListener)(wl_proxy*, void (**)(void), void*);
    void (*destroy)(wl_proxy*);

    const WlInterface* registry_i;
    const WlInterface* compositor_i;
    const WlInterface* surface_i;
    const WlInterface* shm_i;
    const WlInterface* pool_i;
    const WlInterface* buffer_i;
    const WlInterface* ivi_app_i;
    const WlInterface* ivi_surface_i;

    wl_display* display;
    wl_proxy* registry;
    wl_proxy* compositor;
    wl_proxy* shm;
    wl_proxy* ivi_app;
    wl_proxy* surface;
    wl_proxy* ivi_surface;
    wl_proxy* pool;
    wl_proxy* buffers[2];
    bool busy[2];
    bool full_picture[2];  // the buffer holds the picture at alpha 256: only the title changes
    bool full_shown;       // so does the last committed one
    uint32_t* map;
    size_t map_bytes;
    int shm_fd;
    uint32_t w;
    uint32_t h;
    SplashBitmap bitmap;
    int next_buf;
    WlRegistryListener reg_listener;
    WlBufferListener buf_listener;

    Wayland()
        : wl_lib(NULL),
          ivi_lib(NULL),
          connect(NULL),
          disconnect(NULL),
          roundtrip(NULL),
          dispatch(NULL),
          flush(NULL),
          getFd(NULL),
          marshal(NULL),
          construct(NULL),
          addListener(NULL),
          destroy(NULL),
          registry_i(NULL),
          compositor_i(NULL),
          surface_i(NULL),
          shm_i(NULL),
          pool_i(NULL),
          buffer_i(NULL),
          ivi_app_i(NULL),
          ivi_surface_i(NULL),
          display(NULL),
          registry(NULL),
          compositor(NULL),
          shm(NULL),
          ivi_app(NULL),
          surface(NULL),
          ivi_surface(NULL),
          pool(NULL),
          map(NULL),
          map_bytes(0U),
          shm_fd(-1),
          w(0U),
          h(0U),
          next_buf(0) {
        full_picture[0] = false;
        full_picture[1] = false;
        full_shown = false;
        buffers[0] = NULL;
        buffers[1] = NULL;
        busy[0] = false;
        busy[1] = false;
        reg_listener.global = &Wayland::onGlobal;
        reg_listener.global_remove = &Wayland::onGlobalRemove;
        buf_listener.release = &Wayland::onRelease;
    }

    ~Wayland() {
        close();
        unload();
    }

    bool load() {
        int flags = RTLD_LAZY;
#ifdef RTLD_LOCAL
        flags |= RTLD_LOCAL;
#endif
        wl_lib = dlopen("libwayland-client.so.0", flags);
        if (wl_lib == NULL) {
            return false;
        }
        ivi_lib = dlopen("libivi-application.so.0", flags);
        if (ivi_lib == NULL) {
            unload();
            return false;
        }
        const bool ok =
            loadSym(wl_lib, "wl_display_connect", connect) &&
            loadSym(wl_lib, "wl_display_disconnect", disconnect) &&
            loadSym(wl_lib, "wl_display_roundtrip", roundtrip) &&
            loadSym(wl_lib, "wl_display_dispatch", dispatch) &&
            loadSym(wl_lib, "wl_display_flush", flush) &&
            loadSym(wl_lib, "wl_display_get_fd", getFd) &&
            loadSym(wl_lib, "wl_proxy_marshal", marshal) &&
            loadSym(wl_lib, "wl_proxy_marshal_constructor", construct) &&
            loadSym(wl_lib, "wl_proxy_add_listener", addListener) &&
            loadSym(wl_lib, "wl_proxy_destroy", destroy) &&
            loadSym(wl_lib, "wl_registry_interface", registry_i) &&
            loadSym(wl_lib, "wl_compositor_interface", compositor_i) &&
            loadSym(wl_lib, "wl_surface_interface", surface_i) &&
            loadSym(wl_lib, "wl_shm_interface", shm_i) &&
            loadSym(wl_lib, "wl_shm_pool_interface", pool_i) &&
            loadSym(wl_lib, "wl_buffer_interface", buffer_i) &&
            loadSym(ivi_lib, "ivi_application_interface", ivi_app_i) &&
            loadSym(ivi_lib, "ivi_surface_interface", ivi_surface_i);
        if (!ok) {
            unload();
        }
        return ok;
    }

    void unload() {
        if (ivi_lib != NULL) {
            dlclose(ivi_lib);
            ivi_lib = NULL;
        }
        if (wl_lib != NULL) {
            dlclose(wl_lib);
            wl_lib = NULL;
        }
    }

    static void onGlobal(void* data, wl_proxy* reg, uint32_t name, const char* iface, uint32_t) {
        Wayland* self = static_cast<Wayland*>(data);
        if (iface == NULL) {
            return;
        }
        const WlInterface* want = NULL;
        wl_proxy** slot = NULL;
        if (strcmp(iface, "wl_compositor") == 0) {
            want = self->compositor_i;
            slot = &self->compositor;
        } else if (strcmp(iface, "wl_shm") == 0) {
            want = self->shm_i;
            slot = &self->shm;
        } else if (strcmp(iface, "ivi_application") == 0) {
            want = self->ivi_app_i;
            slot = &self->ivi_app;
        }
        if (slot != NULL && *slot == NULL) {
            *slot = self->construct(reg, kRegistryBind, want, name, want->name, 1U, NULL);
        }
    }

    static void onGlobalRemove(void*, wl_proxy*, uint32_t) {}

    static void onRelease(void* data, wl_proxy* buffer) {
        Wayland* self = static_cast<Wayland*>(data);
        for (int i = 0; i < 2; ++i) {
            if (self->buffers[i] == buffer) {
                self->busy[i] = false;
            }
        }
    }

    bool open(uint32_t surface_id, uint32_t width, uint32_t height) {
        w = width;
        h = height;
        display = connect(NULL);
        if (display == NULL) {
            return false;
        }
        registry = construct(reinterpret_cast<wl_proxy*>(display), kDisplayGetRegistry,
                             registry_i, NULL);
        if (registry == NULL) {
            return false;
        }
        addListener(registry, reinterpret_cast<void (**)(void)>(&reg_listener), this);
        roundtrip(display);
        if (compositor == NULL || shm == NULL || ivi_app == NULL) {
            return false;
        }
        surface = construct(compositor, kCompositorCreateSurface, surface_i, NULL);
        if (surface == NULL) {
            return false;
        }
        ivi_surface = construct(ivi_app, kIviAppSurfaceCreate, ivi_surface_i, surface_id, surface,
                                NULL);
        if (ivi_surface == NULL) {
            return false;
        }

        const size_t stride = static_cast<size_t>(w) * 4U;
        const size_t frame_bytes = stride * static_cast<size_t>(h);
        map_bytes = frame_bytes * 2U;
        shm_fd = createShmFile(map_bytes);
        if (shm_fd < 0) {
            return false;
        }
        void* p = ::mmap(NULL, map_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
        if (p == MAP_FAILED) {
            return false;
        }
        map = static_cast<uint32_t*>(p);
        pool = construct(shm, kShmCreatePool, pool_i, NULL, shm_fd, static_cast<int>(map_bytes));
        if (pool == NULL) {
            return false;
        }
        for (int i = 0; i < 2; ++i) {
            buffers[i] = construct(pool, kShmPoolCreateBuffer, buffer_i, NULL,
                                   static_cast<int>(static_cast<size_t>(i) * frame_bytes),
                                   static_cast<int>(w), static_cast<int>(h),
                                   static_cast<int>(stride), kWlShmFormatArgb8888);
            if (buffers[i] == NULL) {
                return false;
            }
            addListener(buffers[i], reinterpret_cast<void (**)(void)>(&buf_listener), this);
        }
        roundtrip(display);
        return true;
    }

    enum Presented { kPresented, kBothBusy, kPresentFailed };

    /// Draws and commits one frame. While the compositor still reads both buffers nothing is
    /// drawn: writing into one of them tears the picture on screen.
    Presented present(uint32_t title_level, uint32_t alpha) {
        if (display == NULL || surface == NULL || map == NULL) {
            return kPresentFailed;
        }
        const int idx = EvoSplash::freeBuffer(busy[0], busy[1], next_buf);
        if (idx < 0) {
            return kBothBusy;
        }
        next_buf = 1 - idx;
        const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
        uint32_t* dst = map + static_cast<size_t>(idx) * count;
        // splash.bmp fades as a whole: every frame changes all of it, never just the title.
        const bool custom = alpha != 0U && bitmap.draw(dst, title_level, alpha);
        const bool full = alpha >= 256U && !custom;
        if (alpha == 0U) {
            memset(dst, 0, count * sizeof(uint32_t));
        } else if (custom) {
            // drawn above
        } else if (full && full_picture[idx]) {
            EvoSplash::repaintTitle(dst, w, h, title_level);
        } else {
            EvoSplash::renderFrame(dst, w, h, title_level, alpha);
        }
        const Area changed =
            EvoSplash::changedArea(w, h, full, full_picture[idx], full_shown);
        full_picture[idx] = full;
        full_shown = full;
        busy[idx] = true;
        marshal(surface, kSurfaceAttach, buffers[idx], 0, 0);
        marshal(surface, kSurfaceDamage, static_cast<int>(changed.x), static_cast<int>(changed.y),
                static_cast<int>(changed.w), static_cast<int>(changed.h));
        marshal(surface, kSurfaceCommit);
        return flush(display) >= 0 ? kPresented : kPresentFailed;
    }

    /// Handles Wayland events (buffer releases) until `until_ms`; false when the connection broke.
    bool dispatchUntil(uint64_t until_ms) {
        for (;;) {
            const uint64_t now = monotonicMs();
            struct pollfd p;
            p.fd = getFd(display);
            p.events = POLLIN;
            p.revents = 0;
            const int r = poll(&p, 1, until_ms > now ? static_cast<int>(until_ms - now) : 0);
            if (r < 0 && errno != EINTR) {
                return false;
            }
            if (r > 0 && ((p.revents & POLLIN) == 0 || dispatch(display) < 0)) {
                return false;
            }
            if (r == 0 && monotonicMs() >= until_ms) {
                return true;
            }
        }
    }

    void close() {
        for (int i = 0; i < 2; ++i) {
            if (buffers[i] != NULL && marshal != NULL && destroy != NULL) {
                marshal(buffers[i], kBufferDestroy);
                destroy(buffers[i]);
                buffers[i] = NULL;
            }
        }
        if (pool != NULL && marshal != NULL && destroy != NULL) {
            marshal(pool, kShmPoolDestroy);
            destroy(pool);
            pool = NULL;
        }
        if (map != NULL) {
            ::munmap(map, map_bytes);
            map = NULL;
        }
        if (shm_fd >= 0) {
            ::close(shm_fd);
            shm_fd = -1;
        }
        if (ivi_surface != NULL && marshal != NULL && destroy != NULL) {
            marshal(ivi_surface, kIviSurfaceDestroy);
            destroy(ivi_surface);
            ivi_surface = NULL;
        }
        if (surface != NULL && marshal != NULL && destroy != NULL) {
            marshal(surface, kSurfaceDestroy);
            destroy(surface);
            surface = NULL;
        }
        if (ivi_app != NULL && destroy != NULL) {
            destroy(ivi_app);
            ivi_app = NULL;
        }
        if (shm != NULL && destroy != NULL) {
            destroy(shm);
            shm = NULL;
        }
        if (compositor != NULL && destroy != NULL) {
            destroy(compositor);
            compositor = NULL;
        }
        if (registry != NULL && destroy != NULL) {
            destroy(registry);
            registry = NULL;
        }
        if (display != NULL && disconnect != NULL) {
            disconnect(display);
            display = NULL;
        }
    }
};

EvoSplash::EvoSplash()
    : started_(false),
      running_(false),
      ready_(false),
      shown_(false),
      want_visible_(false),
      video_ready_(false),
      show_started_ms_(0U),
      min_show_ms_(0U),
      wake_read_fd_(-1),
      wake_write_fd_(-1) {}

EvoSplash::~EvoSplash() {
    stop();
}

bool EvoSplash::start(const EvoSplashConfig& cfg) {
    if (!verifyIntegrity()) {
        CARPLAY_LOG_ERROR("splash", "splash integrity verification failed");
        return false;
    }
    if (cfg.screen_w < 320U || cfg.screen_h < 240U) {
        return false;
    }
    LockGuard lock(mu_);
    if (started_) {
        return true;
    }
    int fds[2] = {-1, -1};
    if (::pipe(fds) != 0) {
        return false;
    }
    for (int i = 0; i < 2; ++i) {
        const int flags = fcntl(fds[i], F_GETFL, 0);
        if (flags >= 0) {
            fcntl(fds[i], F_SETFL, flags | O_NONBLOCK);
        }
    }
    wake_read_fd_ = fds[0];
    wake_write_fd_ = fds[1];
    cfg_ = cfg;
    running_ = true;
    ready_ = false;
    shown_ = false;
    want_visible_ = false;
    video_ready_ = false;
    show_started_ms_ = 0U;
    if (!thread_.start(&EvoSplash::threadEntry, this)) {
        ::close(wake_read_fd_);
        ::close(wake_write_fd_);
        wake_read_fd_ = -1;
        wake_write_fd_ = -1;
        running_ = false;
        return false;
    }
    started_ = true;
    return true;
}

void EvoSplash::stop() {
    {
        LockGuard lock(mu_);
        if (!started_) {
            return;
        }
        running_ = false;
    }
    wake();
    thread_.join();
    if (wake_read_fd_ >= 0) {
        ::close(wake_read_fd_);
        wake_read_fd_ = -1;
    }
    if (wake_write_fd_ >= 0) {
        ::close(wake_write_fd_);
        wake_write_fd_ = -1;
    }
    LockGuard lock(mu_);
    started_ = false;
    ready_ = false;
    shown_ = false;
}

void EvoSplash::show(uint32_t min_show_ms) {
    {
        LockGuard lock(mu_);
        if (!started_ || want_visible_) {
            return;  // asked again on every daemon tick: only a change wakes the thread
        }
        want_visible_ = true;
        video_ready_ = false;
        show_started_ms_ = monotonicMs();
        min_show_ms_ = min_show_ms;
    }
    wake();
}

void EvoSplash::hide(bool immediate) {
    {
        LockGuard lock(mu_);
        if (!started_) {
            return;
        }
        if (immediate ? (!want_visible_ && !video_ready_) : video_ready_) {
            return;  // no change
        }
        if (immediate) {
            want_visible_ = false;
            video_ready_ = false;
            show_started_ms_ = 0U;
        } else {
            video_ready_ = true;
        }
    }
    wake();
}

void EvoSplash::onVideoReady() {
    setVideoReady(true);
}

void EvoSplash::setVideoReady(bool ready) {
    {
        LockGuard lock(mu_);
        if (!started_ || video_ready_ == ready) {
            return;
        }
        video_ready_ = ready;
    }
    wake();
}

bool EvoSplash::ready() const {
    LockGuard lock(mu_);
    return ready_;
}

bool EvoSplash::visible() const {
    LockGuard lock(mu_);
    return shown_;
}

void EvoSplash::wake() {
    if (wake_write_fd_ >= 0) {
        const char b = 1;
        const ssize_t ignored = ::write(wake_write_fd_, &b, 1);
        (void)ignored;
    }
}

void EvoSplash::threadEntry(void* self) {
    static_cast<EvoSplash*>(self)->run();
}

void EvoSplash::run() {
    Wayland w;
    if (!cfg_.bitmap_path.empty() && pathExists(cfg_.bitmap_path)) {
        const bool ok = w.bitmap.load(cfg_.bitmap_path, cfg_.screen_w, cfg_.screen_h);
        CARPLAY_LOG_INFO("splash", "%s", ok ? "loaded splash.bmp" : "using built-in screen");
    }
    EvoIlm ilm(cfg_.ilm_ctl_path, cfg_.compositor_conf_path);
    bool placed = false;

    if (!ilm.surfaceAbsent(cfg_.surface_id)) {
        CARPLAY_LOG_WARN("splash", "surface 0x%x already taken: splash disabled", cfg_.surface_id);
    } else if (w.load() && w.open(cfg_.surface_id, cfg_.screen_w, cfg_.screen_h) &&
               w.present(0U, 0U) == Wayland::kPresented) {
        for (int i = 0; i < 20; ++i) {
            {
                LockGuard lock(mu_);
                if (!running_) {
                    break;
                }
            }
            if (ilm.surfaceExists(cfg_.surface_id)) {
                break;
            }
            usleep(100000);
        }
        bool still_running = false;
        {
            LockGuard lock(mu_);
            still_running = running_;
        }
        if (still_running) {
            placed = ilm.attachOverlay(cfg_.surface_id, cfg_.layer_id, 0U, 0U, cfg_.screen_w,
                                       cfg_.screen_h);
            CARPLAY_LOG_INFO("splash", "splash 0x%x %s (%ux%u on layer 0x%x)",
                             cfg_.surface_id, placed ? "ready" : "refused by LayerManager",
                             cfg_.screen_w, cfg_.screen_h, cfg_.layer_id);
        }
    }

    {
        LockGuard lock(mu_);
        ready_ = placed;
    }

    const int wl_fd = (w.display != NULL) ? w.getFd(w.display) : -1;
    bool cur_visible = false;
    uint64_t visible_since = 0U;
    uint64_t frame_due = 0U;

    while (placed) {
        bool want = false;
        {
            LockGuard lock(mu_);
            if (!running_) {
                break;
            }
            if (want_visible_ &&
                !staysUp(cur_visible, video_ready_, monotonicMs() - show_started_ms_, min_show_ms_)) {
                want_visible_ = false;
            }
            want = want_visible_;
        }

        // Buffer releases and state changes wake this loop too; they do not make a frame due.
        const uint64_t now = monotonicMs();
        if (want && now >= frame_due) {
            const uint64_t ms = cur_visible ? now - visible_since : 0U;
            frame_due = nextFrameDue(frame_due, now);
            const Wayland::Presented done = w.present(titleLevel(ms), 256U);
            if (done == Wayland::kPresented && !cur_visible) {
                ilm.raiseSurface(cfg_.surface_id, cfg_.layer_id);
                bool late = false;  // raising takes a while: the picture can be up by now
                {
                    LockGuard lock(mu_);
                    late = !want_visible_ || video_ready_;
                }
                if (!late && ilm.setSurfaceVisibility(cfg_.surface_id, true)) {
                    cur_visible = true;
                    visible_since = monotonicMs();
                    frame_due = visible_since;
                } else {
                    frame_due = monotonicMs() + kShowRetryMs;
                }
            }
        } else if (!want && cur_visible) {
            // The picture is there: melt into it. Stepping aside for iDrive clears video_ready_
            // and hides at once.
            const uint32_t level = titleLevel(now - visible_since);
            uint64_t step_due = now;
            for (uint32_t alpha = 208U; alpha > 0U; alpha -= 52U) {
                bool melt = false;
                {
                    LockGuard lock(mu_);
                    melt = running_ && video_ready_ && !want_visible_;
                }
                // With both buffers busy this step is left out.
                if (!melt || w.present(level, alpha) == Wayland::kPresentFailed) {
                    break;
                }
                step_due = nextFrameDue(step_due, monotonicMs());
                if (!w.dispatchUntil(step_due)) {
                    break;
                }
            }
            ilm.setSurfaceVisibility(cfg_.surface_id, false);
            w.present(0U, 0U);
            cur_visible = false;
            frame_due = 0U;
        }

        {
            LockGuard lock(mu_);
            shown_ = cur_visible;
        }

        struct pollfd p[2];
        p[0].fd = wake_read_fd_;
        p[0].events = POLLIN;
        p[0].revents = 0;
        p[1].fd = wl_fd;
        p[1].events = POLLIN;
        p[1].revents = 0;
        // Every state change (show, hide, video ready, stop) writes the wake pipe, so with nothing
        // wanted there is no timeout. A wanted splash waits for its next frame, or, not yet on
        // screen, for the next try.
        int timeout_ms = -1;
        if (want) {
            const uint64_t t = monotonicMs();
            timeout_ms = frame_due > t ? static_cast<int>(frame_due - t) : 0;
        }
        const int r = poll(p, wl_fd >= 0 ? 2 : 1, timeout_ms);
        if (r < 0 && errno != EINTR) {
            break;
        }
        if ((p[0].revents & POLLIN) != 0) {
            char buf[32];
            while (::read(wake_read_fd_, buf, sizeof(buf)) > 0) {
            }
        }
        if (wl_fd >= 0 &&
            (((p[1].revents & (POLLERR | POLLHUP)) != 0) ||
             (((p[1].revents & POLLIN) != 0) && w.dispatch(w.display) < 0))) {
            break;
        }
    }

    if (cur_visible) {
        ilm.setSurfaceVisibility(cfg_.surface_id, false);
    }
}

#endif  // _WIN32

}  // namespace platform
}  // namespace carplay
