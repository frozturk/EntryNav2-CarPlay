// Copyright (c) 2026 Oguz Karcan - EntryNav2-CarPlay
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Embedded startup splash screen over Wayland wl_shm + ivi_application
// (surface 0x7ec00003 on LayerManager layer 0x80000000).
//
// The built-in screen is verified on startup. A local 24-bit BMP may
// supply the startup picture on displays with a matching configuration.

#ifndef CARPLAY_PLATFORM_EVO_SPLASH_HPP
#define CARPLAY_PLATFORM_EVO_SPLASH_HPP

#include <stddef.h>
#include <stdint.h>

#include <string>
#include <vector>

#include "carplay/platform/evo_ilm.hpp"
#include "carplay/platform/thread.hpp"

namespace carplay {
namespace platform {

static const uint32_t kSplashMinShowMs = 3000U;

struct EvoSplashConfig {
    uint32_t surface_id;
    uint32_t layer_id;
    uint32_t screen_w;
    uint32_t screen_h;
    std::string ilm_ctl_path;
    std::string compositor_conf_path;
    std::string bitmap_path;

    EvoSplashConfig()
        : surface_id(kDefaultSplashSurfaceId),
          layer_id(kDefaultCarPlayLayerId),
          screen_w(800U),
          screen_h(480U),
          ilm_ctl_path(),
          compositor_conf_path() {}
};

// Decoded once by the splash worker. Failed loads leave the built-in screen selected.
class SplashBitmap {
public:
    bool load(const std::string& path, unsigned width, unsigned height);
    bool draw(uint32_t* dst, uint32_t level, uint32_t alpha) const;
private:
    std::vector<uint32_t> pixels_;
};

class EvoSplash {
public:
    static const uint32_t kDefaultMinShowMs = 3000U;

    EvoSplash();
    ~EvoSplash();

    /// Verifies the embedded splash assets, watermark, and notice strings using
    /// a keyed BLAKE2b-256 digest. Returns false if any embedded byte was altered.
    static bool verifyIntegrity();

    /// Computes the keyed BLAKE2b-256 digest for arbitrary splash asset buffers
    /// (used by verifyIntegrity() and unit tests).
    static void computeAssetDigest(const char* title,
                                   const char* watermark,
                                   const char* notice,
                                   const uint8_t* glyph_bytes,
                                   size_t glyph_len,
                                   uint8_t out_digest[32]);

    /// Brightness of the title (0..256) `ms` after the splash came up: it fades in, then slowly
    /// dims and brightens, so a frozen screen can be told from a waiting one.
    static uint32_t titleLevel(uint64_t ms);

    /// Renders the premultiplied ARGB8888 splash picture into `pixels` (width * height values).
    /// `title_level` and `alpha` (the whole picture) go from 0 to 256.
    static void renderFrame(uint32_t* pixels,
                            uint32_t width,
                            uint32_t height,
                            uint32_t title_level,
                            uint32_t alpha);

    struct Area {
        uint32_t x;
        uint32_t y;
        uint32_t w;
        uint32_t h;
    };
    /// The part of the picture that changes with `title_level`: the title and the subtitle.
    static Area titleArea(uint32_t width, uint32_t height);
    /// Brings a picture drawn by renderFrame(..., alpha 256) to another `title_level` by drawing
    /// only titleArea() again. The rest of the buffer is the cached picture.
    static void repaintTitle(uint32_t* pixels, uint32_t width, uint32_t height, uint32_t title_level);

    /// The part of a buffer the compositor has to read again when it is committed. The car's
    /// compositor behaves as if it kept what it read from each buffer (car video, 2026-12-23), so
    /// the title alone is enough only when that buffer (`buffer_full`), and not just the picture on
    /// screen (`shown_full`), held the picture at alpha 256 before.
    static Area changedArea(uint32_t width,
                            uint32_t height,
                            bool full,
                            bool buffer_full,
                            bool shown_full);

    /// Time between two frames: 25 per second. The CPU draws them while CarPlay is starting.
    static const uint32_t kFrameMs = 40U;
    /// When the frame after the one that was due at `due_ms` is due. Keeps the pace of the clock
    /// however long drawing took; frames that were missed are left out, not caught up.
    static uint64_t nextFrameDue(uint64_t due_ms, uint64_t now_ms) {
        return due_ms + kFrameMs > now_ms ? due_ms + kFrameMs : now_ms + kFrameMs;
    }
    /// The buffer to draw into, `next` if it is free, or -1 while the compositor reads both.
    static int freeBuffer(bool busy0, bool busy1, int next) {
        const bool busy[2] = {busy0, busy1};
        return !busy[next] ? next : (!busy[1 - next] ? 1 - next : -1);
    }

    /// Starts the Wayland/ILM splash worker thread. Refuses to start if
    /// verifyIntegrity() fails or geometry is invalid.
    bool start(const EvoSplashConfig& cfg);
    void stop();

    /// Shows the splash screen until the picture is ready, and for at least `min_show_ms` once it
    /// is on screen. Never covers a picture that is ready before the splash got on screen.
    void show(uint32_t min_show_ms);

    /// Whether a wanted splash stays up.
    static bool staysUp(bool on_screen, bool video_ready, uint64_t elapsed_ms, uint32_t min_show_ms) {
        return !video_ready || (on_screen && elapsed_ms < min_show_ms);
    }

    /// Requests hiding the splash screen once the minimum time has elapsed since show().
    /// If `immediate` is true (e.g. CarPlay stepping aside), hides right away.
    void hide(bool immediate = false);

    /// Notifies that the first CarPlay H.264 video frame is visible.
    void onVideoReady();
    void setVideoReady(bool ready);

    bool ready() const;
    bool visible() const;

private:
    EvoSplash(const EvoSplash&) = delete;
    EvoSplash& operator=(const EvoSplash&) = delete;

    struct Wayland;

    static void threadEntry(void* self);
    void run();
    void wake();

    mutable Mutex mu_;
    Thread thread_;
    bool started_;
    bool running_;
    bool ready_;
    bool shown_;
    bool want_visible_;
    bool video_ready_;
    uint64_t show_started_ms_;
    uint32_t min_show_ms_;
    EvoSplashConfig cfg_;
    int wake_read_fd_;
    int wake_write_fd_;
};

}  // namespace platform
}  // namespace carplay

#endif  // CARPLAY_PLATFORM_EVO_SPLASH_HPP
