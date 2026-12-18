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

#if !defined(_WIN32)
#include <dlfcn.h>
#endif

extern "C" {
#include "monocypher.h"
}

#include "carplay/platform/log.hpp"

namespace carplay {
namespace platform {

namespace {

const char kSplashTitle[] = "CarPlay";
const char kSplashSubtitle[] = "for EntryNav2";
const char kSplashCredit[] = "Developed by Oguz Karcan";
const char kSplashWatermark[] = "github.com/oguzkarcan";
const char kSplashNotice[] = "Copyright (c) 2026 Oguz Karcan - EntryNav2-CarPlay";

// Domain-separated key for the embedded splash asset integrity digest.
const uint8_t kIntegrityKey[32] = {
    0x45, 0x6e, 0x74, 0x72, 0x79, 0x4e, 0x61, 0x76,
    0x32, 0x2d, 0x43, 0x61, 0x72, 0x50, 0x6c, 0x61,
    0x79, 0x2d, 0x53, 0x70, 0x6c, 0x61, 0x73, 0x68,
    0x2d, 0x32, 0x30, 0x32, 0x36, 0x2d, 0x4f, 0x4b
};

// Expected keyed BLAKE2b-256 digest of (kSplashTitle, kSplashWatermark, kSplashNotice, kGlyphs).
const uint8_t kExpectedDigest[32] = {
    0x99, 0x89, 0x91, 0x75, 0x54, 0x2a, 0x6e, 0xa3,
    0xba, 0xd6, 0x32, 0xc4, 0x20, 0x8b, 0x43, 0x0d,
    0x2b, 0x90, 0xe7, 0xa0, 0x99, 0x2b, 0xb1, 0x2e,
    0x57, 0x0a, 0xa2, 0x07, 0xf9, 0xa3, 0x5b, 0x15
};

struct Glyph5x7 {
    char ch;
    uint8_t rows[7];  // 5-bit rows (bit 4 = leftmost pixel, bit 0 = rightmost)
};

// Embedded 5x7 bitmap font for splash title and attribution watermark.
const Glyph5x7 kGlyphs[] = {
    {' ', {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {'.', {0x00, 0x00, 0x00, 0x00, 0x00, 0x0c, 0x0c}},
    {'/', {0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10}},
    {'-', {0x00, 0x00, 0x00, 0x1f, 0x00, 0x00, 0x00}},
    {'2', {0x0e, 0x11, 0x01, 0x06, 0x08, 0x10, 0x1f}},
    {'A', {0x0e, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11}},
    {'C', {0x0e, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0e}},
    {'D', {0x1e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1e}},
    {'E', {0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x1f}},
    {'K', {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}},
    {'N', {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}},
    {'O', {0x0e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e}},
    {'P', {0x1e, 0x11, 0x11, 0x1e, 0x10, 0x10, 0x10}},
    {'a', {0x00, 0x00, 0x0e, 0x01, 0x0f, 0x11, 0x0f}},
    {'b', {0x10, 0x10, 0x1e, 0x11, 0x11, 0x11, 0x1e}},
    {'c', {0x00, 0x00, 0x0e, 0x10, 0x10, 0x10, 0x0e}},
    {'d', {0x01, 0x01, 0x0f, 0x11, 0x11, 0x11, 0x0f}},
    {'e', {0x00, 0x00, 0x0e, 0x11, 0x1f, 0x10, 0x0e}},
    {'f', {0x06, 0x09, 0x08, 0x1e, 0x08, 0x08, 0x08}},
    {'g', {0x00, 0x00, 0x0f, 0x11, 0x0f, 0x01, 0x0e}},
    {'h', {0x10, 0x10, 0x1e, 0x11, 0x11, 0x11, 0x11}},
    {'i', {0x04, 0x00, 0x0c, 0x04, 0x04, 0x04, 0x0e}},
    {'k', {0x10, 0x10, 0x12, 0x14, 0x18, 0x14, 0x12}},
    {'l', {0x0c, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0e}},
    {'m', {0x00, 0x00, 0x1a, 0x15, 0x15, 0x15, 0x15}},
    {'n', {0x00, 0x00, 0x1e, 0x11, 0x11, 0x11, 0x11}},
    {'o', {0x00, 0x00, 0x0e, 0x11, 0x11, 0x11, 0x0e}},
    {'p', {0x00, 0x00, 0x1e, 0x11, 0x1e, 0x10, 0x10}},
    {'r', {0x00, 0x00, 0x16, 0x19, 0x10, 0x10, 0x10}},
    {'s', {0x00, 0x00, 0x0f, 0x10, 0x0e, 0x01, 0x1e}},
    {'t', {0x08, 0x08, 0x1e, 0x08, 0x08, 0x09, 0x06}},
    {'u', {0x00, 0x00, 0x11, 0x11, 0x11, 0x11, 0x0f}},
    {'v', {0x00, 0x00, 0x11, 0x11, 0x11, 0x0a, 0x04}},
    {'y', {0x00, 0x00, 0x11, 0x11, 0x0f, 0x01, 0x0e}},
    {'z', {0x00, 0x00, 0x1f, 0x02, 0x04, 0x08, 0x1f}},
};

uint64_t monotonicMs() {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0U;
    }
    return static_cast<uint64_t>(ts.tv_sec) * 1000ULL +
           static_cast<uint64_t>(ts.tv_nsec) / 1000000ULL;
}

const uint8_t* findGlyph(char c) {
    const size_t count = sizeof(kGlyphs) / sizeof(kGlyphs[0]);
    for (size_t i = 0; i < count; ++i) {
        if (kGlyphs[i].ch == c) {
            return kGlyphs[i].rows;
        }
    }
    return kGlyphs[0].rows;
}

inline uint32_t argb(uint8_t a, uint8_t r, uint8_t g, uint8_t b) {
    return (static_cast<uint32_t>(a) << 24) | (static_cast<uint32_t>(r) << 16) |
           (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
}

inline uint32_t blendPixel(uint32_t bg, uint8_t r, uint8_t g, uint8_t b, uint8_t alpha) {
    if (alpha == 0U) {
        return bg;
    }
    if (alpha == 255U) {
        return argb(255U, r, g, b);
    }
    const uint32_t br = (bg >> 16) & 0xffU;
    const uint32_t bg_g = (bg >> 8) & 0xffU;
    const uint32_t bb = bg & 0xffU;
    const uint32_t inv = 255U - alpha;
    const uint32_t nr = (static_cast<uint32_t>(r) * alpha + br * inv) / 255U;
    const uint32_t ng = (static_cast<uint32_t>(g) * alpha + bg_g * inv) / 255U;
    const uint32_t nb = (static_cast<uint32_t>(b) * alpha + bb * inv) / 255U;
    return argb(255U, static_cast<uint8_t>(nr), static_cast<uint8_t>(ng),
                static_cast<uint8_t>(nb));
}

void drawText(uint32_t* pixels,
              uint32_t width,
              uint32_t height,
              const char* text,
              int32_t cx,
              int32_t top_y,
              int32_t scale,
              uint32_t color) {
    if (text == NULL || scale <= 0) {
        return;
    }
    const int32_t len = static_cast<int32_t>(strlen(text));
    if (len <= 0) {
        return;
    }
    const int32_t advance = 6 * scale;
    const int32_t total_w = len * advance - scale;
    int32_t x0 = cx - total_w / 2;

    for (int32_t i = 0; i < len; ++i) {
        const uint8_t* rows = findGlyph(text[i]);
        for (int32_t ry = 0; ry < 7; ++ry) {
            const uint8_t bits = rows[ry];
            for (int32_t rx = 0; rx < 5; ++rx) {
                if ((bits & (1U << (4 - rx))) == 0U) {
                    continue;
                }
                for (int32_t sy = 0; sy < scale; ++sy) {
                    const int32_t py = top_y + ry * scale + sy;
                    if (py < 0 || py >= static_cast<int32_t>(height)) {
                        continue;
                    }
                    for (int32_t sx = 0; sx < scale; ++sx) {
                        const int32_t px = x0 + rx * scale + sx;
                        if (px >= 0 && px < static_cast<int32_t>(width)) {
                            pixels[static_cast<uint32_t>(py) * width +
                                   static_cast<uint32_t>(px)] = color;
                        }
                    }
                }
            }
        }
        x0 += advance;
    }
}

void fillRoundedRect(uint32_t* pixels,
                     uint32_t width,
                     uint32_t height,
                     int32_t x,
                     int32_t y,
                     int32_t w,
                     int32_t h,
                     int32_t radius,
                     uint32_t color) {
    const int32_t r2 = radius * radius;
    for (int32_t py = y; py < y + h; ++py) {
        if (py < 0 || py >= static_cast<int32_t>(height)) {
            continue;
        }
        for (int32_t px = x; px < x + w; ++px) {
            if (px < 0 || px >= static_cast<int32_t>(width)) {
                continue;
            }
            int32_t dx = 0;
            int32_t dy = 0;
            if (px < x + radius) {
                dx = (x + radius) - px;
            } else if (px >= x + w - radius) {
                dx = px - (x + w - radius - 1);
            }
            if (py < y + radius) {
                dy = (y + radius) - py;
            } else if (py >= y + h - radius) {
                dy = py - (y + h - radius - 1);
            }
            if (dx * dx + dy * dy <= r2) {
                pixels[static_cast<uint32_t>(py) * width + static_cast<uint32_t>(px)] = color;
            }
        }
    }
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

bool EvoSplash::verifyIntegrity() {
    uint8_t digest[32];
    computeAssetDigest(kSplashTitle,
                       kSplashWatermark,
                       kSplashNotice,
                       reinterpret_cast<const uint8_t*>(kGlyphs),
                       sizeof(kGlyphs),
                       digest);
    return crypto_verify32(digest, kExpectedDigest) == 0;
}

void EvoSplash::renderFrame(uint32_t* pixels,
                            uint32_t width,
                            uint32_t height,
                            uint32_t frame_index) {
    if (pixels == NULL || width == 0U || height == 0U) {
        return;
    }

    const int32_t cx = static_cast<int32_t>(width / 2U);
    const int32_t cy = static_cast<int32_t>(height / 2U);

    // Pure black OEM-style background.
    const uint32_t bg = argb(255U, 0U, 0U, 0U);
    const uint32_t total = width * height;
    for (uint32_t i = 0; i < total; ++i) {
        pixels[i] = bg;
    }

    // Center title + subtitle (minimalist OEM aesthetic).
    drawText(pixels, width, height, kSplashTitle, cx, cy - 52, 8, argb(255U, 245U, 245U, 247U));
    drawText(pixels, width, height, kSplashSubtitle, cx, cy + 16, 3,
             argb(255U, 142U, 142U, 147U));

    // Thin, subtle sweeping loading line below the subtitle.
    const int32_t bar_w = 180;
    const int32_t bar_h = 3;
    const int32_t bar_x = cx - bar_w / 2;
    const int32_t bar_y = cy + 50;
    fillRoundedRect(pixels, width, height, bar_x, bar_y, bar_w, bar_h, 1,
                    argb(255U, 36U, 36U, 38U));
    const int32_t seg_w = 54;
    const int32_t travel = bar_w - seg_w;
    const int32_t pos = static_cast<int32_t>((frame_index * 6U) %
                                             static_cast<uint32_t>(travel * 2));
    const int32_t offset = pos <= travel ? pos : (travel * 2 - pos);
    fillRoundedRect(pixels, width, height, bar_x + offset, bar_y, seg_w, bar_h, 1,
                    argb(255U, 174U, 174U, 178U));

    // Bottom attribution.
    const int32_t h = static_cast<int32_t>(height);
    drawText(pixels, width, height, kSplashCredit, cx, h - 56, 2,
             argb(255U, 160U, 160U, 166U));
    drawText(pixels, width, height, kSplashWatermark, cx, h - 30, 2,
             argb(255U, 110U, 110U, 116U));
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
      frame_index_(0U),
      wake_read_fd_(-1),
      wake_write_fd_(-1) {}
EvoSplash::~EvoSplash() {}
bool EvoSplash::start(const EvoSplashConfig&) { return false; }
void EvoSplash::stop() {}
void EvoSplash::show() {}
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
    uint32_t* map;
    size_t map_bytes;
    int shm_fd;
    uint32_t w;
    uint32_t h;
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

    bool present(uint32_t frame_index, bool transparent) {
        if (display == NULL || surface == NULL || map == NULL) {
            return false;
        }
        int idx = next_buf;
        if (busy[idx] && !busy[1 - idx]) {
            idx = 1 - idx;
        }
        next_buf = 1 - idx;
        const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
        uint32_t* dst = map + static_cast<size_t>(idx) * count;
        if (transparent) {
            memset(dst, 0, count * sizeof(uint32_t));
        } else {
            EvoSplash::renderFrame(dst, w, h, frame_index);
        }
        busy[idx] = true;
        marshal(surface, kSurfaceAttach, buffers[idx], 0, 0);
        marshal(surface, kSurfaceDamage, 0, 0, static_cast<int>(w), static_cast<int>(h));
        marshal(surface, kSurfaceCommit);
        return flush(display) >= 0;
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
      frame_index_(0U),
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
    frame_index_ = 0U;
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

void EvoSplash::show() {
    {
        LockGuard lock(mu_);
        if (!started_) {
            return;
        }
        if (!want_visible_) {
            want_visible_ = true;
            video_ready_ = false;
            show_started_ms_ = monotonicMs();
        }
    }
    wake();
}

void EvoSplash::hide(bool immediate) {
    {
        LockGuard lock(mu_);
        if (!started_) {
            return;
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
    EvoIlm ilm(cfg_.ilm_ctl_path, cfg_.compositor_conf_path);
    bool placed = false;

    if (!ilm.surfaceAbsent(cfg_.surface_id)) {
        CARPLAY_LOG_WARN("splash", "surface 0x%x already taken: splash disabled", cfg_.surface_id);
    } else if (w.load() && w.open(cfg_.surface_id, cfg_.screen_w, cfg_.screen_h) &&
               w.present(0U, true)) {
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

    while (placed) {
        bool want = false;
        uint32_t frame = 0U;
        {
            LockGuard lock(mu_);
            if (!running_) {
                break;
            }
            if (want_visible_ && video_ready_ && show_started_ms_ != 0U) {
                const uint64_t elapsed = monotonicMs() - show_started_ms_;
                if (elapsed >= cfg_.min_show_ms) {
                    want_visible_ = false;
                }
            }
            want = want_visible_;
            frame = frame_index_;
            if (want) {
                ++frame_index_;
            }
        }

        if (want) {
            if (w.present(frame, false) && !cur_visible) {
                ilm.raiseSurface(cfg_.surface_id, cfg_.layer_id);
                if (ilm.setSurfaceVisibility(cfg_.surface_id, true)) {
                    cur_visible = true;
                }
            }
        } else if (cur_visible) {
            ilm.setSurfaceVisibility(cfg_.surface_id, false);
            w.present(0U, true);
            cur_visible = false;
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
        const int timeout_ms = cur_visible ? 50 : 100;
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
