#if defined(_WIN32) && !defined(__USE_MINGW_ANSI_STDIO)
#define __USE_MINGW_ANSI_STDIO 1
#endif

#include "carplay/platform/evo_video.hpp"

#include <cerrno>
#include <cstring>
#include <ctime>

#include "carplay/platform/log.hpp"
#include "carplay/platform/net_compat.hpp"

#ifndef _WIN32
#include <dlfcn.h>
#include <poll.h>
#endif

namespace carplay {
namespace platform {

namespace {

static const int32_t kMainScreenStreamType = 110;

bool xsvCommand(const char* name, int result) {
    if (result < 0) {
        CARPLAY_LOG_ERROR("video", "%s failed (result=%d)", name, result);
        return false;
    }
    CARPLAY_LOG_DEBUG("video", "%s accepted (result=%d)", name, result);
    return true;
}

#ifndef _WIN32
template <typename Fn>
bool loadXsvSym(void* handle, const char* symbol, Fn& out) {
    dlerror();
    void* sym = dlsym(handle, symbol);
    const char* err = dlerror();
    if (err != NULL || sym == NULL) {
        CARPLAY_LOG_ERROR("video", "dlsym(%s) failed: %s", symbol,
                          err != NULL ? err : "NULL symbol");
        return false;
    }
    std::memcpy(&out, &sym, sizeof(out));
    return true;
}
#endif

}  // namespace

EvoVideo::EvoVideo()
    : xsv_handle_(NULL),
      use_test_xsv_api_(false),
      h_(NULL),
      initialized_(false),
      running_(false),
      visible_(false),
      opacity_(1.0f),
      ready_(false),
      started_(false),
      config_sent_(false),
      seen_first_frame_(false),
      aborted_(false),
      abort_reported_(false),
      frames_in_(0),
      frames_dropped_(0),
      idr_seen_(0),
      frames_at_start_(0),
      stall_(),
      pacer_(),
      queued_bytes_(0U),
      submitting_(false),
      stall_pending_(false),
      lost_pending_(false),
      chain_broken_(false),
      waiting_idr_(false),
      idr_wait_since_ms_(0U),
      loss_reported_ms_(0U),
      show_uncertain_(false),
      show_backoff_ms_(0U),
      next_show_ms_(0) {
#ifndef _WIN32
    pthread_mutex_init(&mu_, NULL);
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&cv_, &attr);
    pthread_condattr_destroy(&attr);
#endif
}

EvoVideo::~EvoVideo() {
    stop();
    unloadXsvLibrary();
#ifndef _WIN32
    pthread_cond_destroy(&cv_);
    pthread_mutex_destroy(&mu_);
#endif
}

void EvoVideo::setXsvApiForTest(const XsvApi& api) {
    stop();
    unloadXsvLibrary();
    xsv_ = api;
    use_test_xsv_api_ = true;
}

void EvoVideo::clearXsvApiForTest() {
    stop();
    unloadXsvLibrary();
    xsv_ = XsvApi();
    use_test_xsv_api_ = false;
}

void EvoVideo::setDrmOmapApiForTest(const DrmOmapApi& api) {
    pool_.setApiForTest(api);
}

void EvoVideo::clearDrmOmapApiForTest() {
    pool_.clearApiForTest();
}

bool EvoVideo::loadXsvLibrary() {
    if (use_test_xsv_api_) {
        if (!xsv_.complete()) {
            CARPLAY_LOG_ERROR("video", "injected XsvApi is incomplete");
            return false;
        }
        return true;
    }

#ifdef _WIN32
    CARPLAY_LOG_ERROR("video", "dlopen of libxsvideo is not supported on Windows");
    return false;
#else
    if (xsv_handle_ != NULL && xsv_.complete()) {
        return true;
    }
    unloadXsvLibrary();

    const char* path = cfg_.xsv_lib_path.empty() ? "libxsvideo.so.4" : cfg_.xsv_lib_path.c_str();
    xsv_handle_ = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (xsv_handle_ == NULL) {
        CARPLAY_LOG_ERROR("video", "dlopen(%s) failed: %s", path, dlerror());
        return false;
    }

    const bool ok =
        loadXsvSym(xsv_handle_, "xsv_open", xsv_.xsv_open) &&
        loadXsvSym(xsv_handle_, "xsv_close", xsv_.xsv_close) &&
        loadXsvSym(xsv_handle_, "xsv_configure_stream", xsv_.xsv_configure_stream) &&
        loadXsvSym(xsv_handle_, "xsv_set_output_dimension", xsv_.xsv_set_output_dimension) &&
        loadXsvSym(xsv_handle_, "xsv_set_input_viewport", xsv_.xsv_set_input_viewport) &&
        loadXsvSym(xsv_handle_, "xsv_decode_video_frame", xsv_.xsv_decode_video_frame) &&
        loadXsvSym(xsv_handle_, "xsv_start", xsv_.xsv_start) &&
        loadXsvSym(xsv_handle_, "xsv_stop", xsv_.xsv_stop) &&
        loadXsvSym(xsv_handle_, "xsv_pause", xsv_.xsv_pause) &&
        loadXsvSym(xsv_handle_, "xsv_update", xsv_.xsv_update) &&
        loadXsvSym(xsv_handle_, "xsv_enable_frame_events", xsv_.xsv_enable_frame_events) &&
        loadXsvSym(xsv_handle_, "xsv_disable_frame_events", xsv_.xsv_disable_frame_events) &&
        loadXsvSym(xsv_handle_, "xsv_receive_event", xsv_.xsv_receive_event) &&
        loadXsvSym(xsv_handle_, "xsv_get_event_queue_fd", xsv_.xsv_get_event_queue_fd);

    if (!ok || !xsv_.complete()) {
        unloadXsvLibrary();
        return false;
    }
    return true;
#endif
}

void EvoVideo::unloadXsvLibrary() {
    if (!use_test_xsv_api_) {
        xsv_ = XsvApi();
    }
#ifndef _WIN32
    if (xsv_handle_ != NULL) {
        dlclose(xsv_handle_);
        xsv_handle_ = NULL;
    }
#endif
}

bool EvoVideo::init(const EvoVideoConfig& cfg) {
    if (isStarted()) {
        return false;
    }
    const bool inset = (cfg.dst_x > 0U);
    const bool dims_invalid =
        cfg.width == 0U || cfg.height == 0U || cfg.width > 1920U || cfg.height > 1080U ||
        cfg.display_width == 0U || cfg.display_height == 0U ||
        cfg.display_width > 1920U || cfg.display_height > 1080U ||
        (inset
             ? (cfg.dst_x >= cfg.display_width ||
                cfg.width > (cfg.display_width - cfg.dst_x) ||
                cfg.height > cfg.display_height)
             : (cfg.display_width > cfg.width || cfg.display_height > cfg.height));
    if (dims_invalid ||
        cfg.pool_count == 0U || cfg.pool_count > 16U ||
        cfg.pool_buf_size < 65536U || cfg.pool_buf_size > (4U << 20)) {
        CARPLAY_LOG_ERROR("video",
                          "REFUSED: invalid EvoVideoConfig dimensions or pool bounds "
                          "(canvas=%ux%u display=%ux%u dst_x=%u pool=%ux%u)",
                          cfg.width, cfg.height, cfg.display_width, cfg.display_height,
                          cfg.dst_x, cfg.pool_count, cfg.pool_buf_size);
        return false;
    }

    EvoIlm ilm(cfg.ilm_ctl_path, cfg.compositor_conf_path);
    if (!ilm.validateTarget(cfg.surface_id, cfg.layer_id, cfg.display_width, cfg.display_height)) {
        CARPLAY_LOG_ERROR("video",
                          "REFUSED: ILM target invalid (surface=0x%x layer=0x%x %ux%u)",
                          cfg.surface_id, cfg.layer_id, cfg.display_width, cfg.display_height);
        return false;
    }

    pool_.destroy();
    if (!pool_.hasTestApi()) {
        pool_.setDrmLibrariesForTest(cfg.drm_lib_path.c_str(), cfg.omap_lib_path.c_str());
    }
    if (!pool_.init(cfg.pool_count, cfg.pool_buf_size)) {
        return false;
    }

    cfg_ = cfg;
    ilm_ = ilm;
    initialized_ = true;
    CARPLAY_LOG_INFO("video", "init %ux%u (display %ux%u dst_x=%u) surface=0x%x layer=0x%x pool=%ux%u",
                     cfg_.width, cfg_.height, cfg_.display_width, cfg_.display_height,
                     cfg_.dst_x, cfg_.surface_id, cfg_.layer_id, cfg_.pool_count, cfg_.pool_buf_size);
    return true;
}

bool EvoVideo::start() {
    if (isStarted()) {
        return true;
    }
    if (!initialized_) {
        return false;
    }
    if (!ilm_.validateTarget(cfg_.surface_id, cfg_.layer_id, cfg_.display_width, cfg_.display_height)) {
        CARPLAY_LOG_ERROR("video", "layer unreadable or surface 0x%x already taken", cfg_.surface_id);
        return false;
    }
    if (pool_.size() == 0U && !pool_.init(cfg_.pool_count, cfg_.pool_buf_size)) {
        return false;
    }
    if (!loadXsvLibrary()) {
        return false;
    }

    const char* title = cfg_.title.empty() ? "carplay" : cfg_.title.c_str();
    h_ = xsv_.xsv_open(XSV_TYPE_DIGITAL_CAM, cfg_.surface_id, title);
    if (h_ == NULL) {
        CARPLAY_LOG_ERROR("video", "xsv_open(type=%d, surface=0x%x) failed",
                          XSV_TYPE_DIGITAL_CAM, cfg_.surface_id);
        return false;
    }

    if (!xsvCommand("xsv_configure_stream",
                    xsv_.xsv_configure_stream(h_, cfg_.width, cfg_.height, cfg_.fps)) ||
        !xsvCommand("xsv_set_output_dimension",
                    xsv_.xsv_set_output_dimension(h_, cfg_.width, cfg_.height)) ||
        !xsvCommand("xsv_enable_frame_events", xsv_.xsv_enable_frame_events(h_)) ||
        !xsvCommand("xsv_update", xsv_.xsv_update(h_)) ||
        !xsvCommand("xsv_start", xsv_.xsv_start(h_))) {
        xsv_.xsv_close(h_);
        h_ = NULL;
        return false;
    }

#ifdef _WIN32
    {
        LockGuard lock(mu_);
        running_ = true;
        started_ = true;
        config_sent_ = false;
        seen_first_frame_ = false;
        aborted_ = false;
        abort_reported_ = false;
        frames_at_start_ = frames_in_;
        opacity_ = 1.0f;
        visible_ = false;
        ready_ = false;
        stall_.restart();
        pacer_.setIntervalMs(cfg_.frame_pacing_ms);
        pacer_.reset();
        resetQueueStateLocked();
        show_uncertain_ = false;
        show_backoff_ms_ = 0U;
        next_show_ms_ = 0;
    }
#else
    pthread_mutex_lock(&mu_);
    running_ = true;
    started_ = true;
    config_sent_ = false;
    seen_first_frame_ = false;
    aborted_ = false;
    abort_reported_ = false;
    frames_at_start_ = frames_in_;
    opacity_ = 1.0f;
    visible_ = false;
    ready_ = false;
    stall_.restart();
    pacer_.setIntervalMs(cfg_.frame_pacing_ms);
    pacer_.reset();
    resetQueueStateLocked();
    show_uncertain_ = false;
    show_backoff_ms_ = 0U;
    next_show_ms_ = 0;
    pthread_mutex_unlock(&mu_);
#endif

    if (!ev_thread_.start(&EvoVideo::eventStub, this)) {
        CARPLAY_LOG_ERROR("video", "failed to start libxsvideo event thread");
        stop();
        return false;
    }
#ifndef _WIN32
    if (!submit_thread_.start(&EvoVideo::submitStub, this)) {
        CARPLAY_LOG_ERROR("video", "failed to start video submit thread");
        stop();
        return false;
    }
#endif

    const bool inset_overlay =
        (cfg_.dst_x > 0U || cfg_.width < cfg_.display_width || cfg_.height < cfg_.display_height);
    const bool attached = inset_overlay
        ? ilm_.attachOverlay(cfg_.surface_id, cfg_.layer_id, cfg_.dst_x, 0U, cfg_.width, cfg_.height)
        : ilm_.attachSurface(cfg_.surface_id, cfg_.layer_id, cfg_.display_width, cfg_.display_height);
    if (!attached || !ilm_.setSurfaceVisibility(cfg_.surface_id, false)) {
        stop();
        return false;
    }

#ifdef _WIN32
    {
        LockGuard lock(mu_);
        ready_ = true;
    }
#else
    pthread_mutex_lock(&mu_);
    ready_ = true;
    pthread_mutex_unlock(&mu_);
#endif

    CARPLAY_LOG_INFO("video", "started (handle=%p surface=0x%x)", h_, cfg_.surface_id);
    return true;
}

void EvoVideo::stop() {
    if (!isStarted()) {
        pool_.destroy();
        return;
    }

#ifdef _WIN32
    {
        LockGuard lock(mu_);
        running_ = false;
    }
#else
    pthread_mutex_lock(&mu_);
    running_ = false;
    pthread_cond_broadcast(&cv_);
    pthread_mutex_unlock(&mu_);
#endif

    submit_thread_.join();  // from here on nothing uses h_ or the pool
    ev_thread_.join();

    ilm_.setSurfaceVisibility(cfg_.surface_id, false);
    ilm_.detachSurface(cfg_.surface_id, cfg_.layer_id);

    if (h_ != NULL && xsv_.xsv_stop != NULL && xsv_.xsv_close != NULL) {
        xsv_.xsv_stop(h_);
        xsv_.xsv_close(h_);
        h_ = NULL;
    }
    pool_.destroy();

    uint64_t rx = 0;
    uint64_t dropped = 0;
    uint64_t idrs = 0;
#ifdef _WIN32
    {
        LockGuard lock(mu_);
        started_ = false;
        visible_ = false;
        ready_ = false;
        seen_first_frame_ = false;
        rx = frames_in_;
        dropped = frames_dropped_;
        idrs = idr_seen_;
    }
#else
    pthread_mutex_lock(&mu_);
    clearQueueLocked();  // keeps the newest SPS/PPS for the next start()
    started_ = false;
    visible_ = false;
    ready_ = false;
    seen_first_frame_ = false;
    rx = frames_in_;
    dropped = frames_dropped_;
    idrs = idr_seen_;
    pthread_mutex_unlock(&mu_);
#endif

    CARPLAY_LOG_INFO("video", "stopped (received=%llu dropped=%llu idr=%llu)",
                     static_cast<unsigned long long>(rx),
                     static_cast<unsigned long long>(dropped),
                     static_cast<unsigned long long>(idrs));
}

void EvoVideo::setVisible(bool visible) {
    bool cur_visible = false;
#ifdef _WIN32
    {
        LockGuard lock(mu_);
        if (!started_ || (visible && !ready_)) {
            return;
        }
        cur_visible = visible_ || (!visible && show_uncertain_);
    }
#else
    pthread_mutex_lock(&mu_);
    if (!started_ || (visible && !ready_)) {
        pthread_mutex_unlock(&mu_);
        return;
    }
    cur_visible = visible_ || (!visible && show_uncertain_);
    pthread_mutex_unlock(&mu_);
#endif

    if (!visible) {
        // Hiding (reversing camera) is always tried at once, and the next show starts afresh.
        show_backoff_ms_ = 0U;
        next_show_ms_ = 0;
    }
    if (visible == cur_visible) {
        return;
    }
    if (visible && monotonicMillis() < next_show_ms_) {
        return;
    }
    if (visible) {
        // Ensure CarPlay sits above any other surface attached to layer_id meanwhile
        // (e.g. a coexisting projection app or transient overlay).
        ilm_.raiseSurface(cfg_.surface_id, cfg_.layer_id);
    }
    if (ilm_.setSurfaceVisibility(cfg_.surface_id, visible)) {
#ifdef _WIN32
        LockGuard lock(mu_);
        visible_ = visible;
#else
        pthread_mutex_lock(&mu_);
        visible_ = visible;
        pthread_mutex_unlock(&mu_);
#endif
        show_uncertain_ = false;
        show_backoff_ms_ = 0U;
        next_show_ms_ = 0;
    } else if (visible) {
        // A command that timed out may still have shown the surface.
        show_uncertain_ = true;
        show_backoff_ms_ = show_backoff_ms_ == 0U ? 250U : show_backoff_ms_ * 2U;
        if (show_backoff_ms_ > 2000U) {
            show_backoff_ms_ = 2000U;
        }
        next_show_ms_ = monotonicMillis() + show_backoff_ms_;
    }
}

bool EvoVideo::isVisible() const {
#ifdef _WIN32
    LockGuard lock(mu_);
    return visible_;
#else
    pthread_mutex_lock(&mu_);
    const bool v = visible_;
    pthread_mutex_unlock(&mu_);
    return v;
#endif
}

bool EvoVideo::setOpacity(float opacity) {
    if (opacity < 0.0f) {
        opacity = 0.0f;
    }
    if (opacity > 1.0f) {
        opacity = 1.0f;
    }

    float cur_opacity = 1.0f;
#ifdef _WIN32
    {
        LockGuard lock(mu_);
        if (!started_) {
            return false;
        }
        cur_opacity = opacity_;
    }
#else
    pthread_mutex_lock(&mu_);
    if (!started_) {
        pthread_mutex_unlock(&mu_);
        return false;
    }
    cur_opacity = opacity_;
    pthread_mutex_unlock(&mu_);
#endif

    if (opacity == cur_opacity) {
        return true;
    }
    if (!ilm_.setSurfaceOpacity(cfg_.surface_id, opacity)) {
        return false;
    }
#ifdef _WIN32
    {
        LockGuard lock(mu_);
        opacity_ = opacity;
    }
#else
    pthread_mutex_lock(&mu_);
    opacity_ = opacity;
    pthread_mutex_unlock(&mu_);
#endif
    return true;
}

float EvoVideo::opacity() const {
#ifdef _WIN32
    LockGuard lock(mu_);
    return opacity_;
#else
    pthread_mutex_lock(&mu_);
    const float o = opacity_;
    pthread_mutex_unlock(&mu_);
    return o;
#endif
}

bool EvoVideo::isReady() const {
#ifdef _WIN32
    LockGuard lock(mu_);
    return ready_;
#else
    pthread_mutex_lock(&mu_);
    const bool r = ready_;
    pthread_mutex_unlock(&mu_);
    return r;
#endif
}

bool EvoVideo::isStarted() const {
#ifdef _WIN32
    LockGuard lock(mu_);
    return started_;
#else
    pthread_mutex_lock(&mu_);
    const bool s = started_;
    pthread_mutex_unlock(&mu_);
    return s;
#endif
}

bool EvoVideo::isRunning() const {
#ifdef _WIN32
    LockGuard lock(mu_);
    return running_;
#else
    pthread_mutex_lock(&mu_);
    const bool r = running_;
    pthread_mutex_unlock(&mu_);
    return r;
#endif
}

bool EvoVideo::firstFrameSeen() const {
#ifdef _WIN32
    LockGuard lock(mu_);
    return seen_first_frame_;
#else
    pthread_mutex_lock(&mu_);
    const bool seen = seen_first_frame_;
    pthread_mutex_unlock(&mu_);
    return seen;
#endif
}

void EvoVideo::setFramePacingMs(uint32_t ms) {
#ifdef _WIN32
    LockGuard lock(mu_);
    cfg_.frame_pacing_ms = ms;
    pacer_.setIntervalMs(ms);
#else
    pthread_mutex_lock(&mu_);
    cfg_.frame_pacing_ms = ms;
    pacer_.setIntervalMs(ms);
    pthread_mutex_unlock(&mu_);
#endif
}

uint32_t EvoVideo::framePacingMs() const {
#ifdef _WIN32
    LockGuard lock(mu_);
    return pacer_.intervalMs();
#else
    pthread_mutex_lock(&mu_);
    const uint32_t ms = pacer_.intervalMs();
    pthread_mutex_unlock(&mu_);
    return ms;
#endif
}

uint64_t EvoVideo::framesReceived() const {
#ifdef _WIN32
    LockGuard lock(mu_);
    return frames_in_;
#else
    pthread_mutex_lock(&mu_);
    const uint64_t n = frames_in_;
    pthread_mutex_unlock(&mu_);
    return n;
#endif
}

bool EvoVideo::hasPicture() const {
#ifdef _WIN32
    LockGuard lock(mu_);
    return started_ && frames_in_ > frames_at_start_;
#else
    pthread_mutex_lock(&mu_);
    const bool has = started_ && frames_in_ > frames_at_start_;
    pthread_mutex_unlock(&mu_);
    return has;
#endif
}

uint64_t EvoVideo::framesDropped() const {
#ifdef _WIN32
    LockGuard lock(mu_);
    return frames_dropped_;
#else
    pthread_mutex_lock(&mu_);
    const uint64_t n = frames_dropped_;
    pthread_mutex_unlock(&mu_);
    return n;
#endif
}

uint64_t EvoVideo::idrCount() const {
#ifdef _WIN32
    LockGuard lock(mu_);
    return idr_seen_;
#else
    pthread_mutex_lock(&mu_);
    const uint64_t n = idr_seen_;
    pthread_mutex_unlock(&mu_);
    return n;
#endif
}

void EvoVideo::postCodecConfig(const uint8_t* data, size_t len) {
    if (data == NULL || len == 0U) {
        return;
    }
#ifdef _WIN32
    {
        LockGuard lock(mu_);
        codec_cfg_.assign(data, data + len);
        config_sent_ = false;
    }
#else
    pthread_mutex_lock(&mu_);
    if (queue_.empty()) {
        codec_cfg_.assign(data, data + len);
        config_sent_ = false;
    } else {
        // Frames still queued belong to the old SPS/PPS; switch when the last of them is gone.
        queue_.back().next_cfg.assign(data, data + len);
    }
    pthread_mutex_unlock(&mu_);
#endif
    CARPLAY_LOG_INFO("video", "codec config (SPS/PPS) %zu B cached", len);
}

bool EvoVideo::isIdr(const uint8_t* data, size_t len) {
    if (data == NULL || len < 4U) {
        return false;
    }
    for (size_t i = 0; i + 3U < len; ++i) {
        // A 4-byte start code ends in a 3-byte one, so this finds both.
        if (data[i] == 0x00U && data[i + 1U] == 0x00U && data[i + 2U] == 0x01U) {
            const unsigned type = data[i + 3U] & 0x1FU;
            if (type >= 1U && type <= 5U) {
                return type == 5U;  // the first slice decides for the whole picture
            }
            i += 2U;
        }
    }
    return false;
}

VideoFrameFate EvoVideo::postVideoFrameDetailed(const uint8_t* data, size_t len, uint64_t pts) {
    (void)pts;
    if (data == NULL || len == 0U) {
        return kFrameLost;
    }

#ifdef _WIN32
    (void)data;
    (void)len;
    return kFrameNoStream;
#else
    const bool idr = isIdr(data, len);
    pthread_mutex_lock(&mu_);
    if (!running_ || !started_) {
        pthread_mutex_unlock(&mu_);
        return kFrameNoStream;
    }
    if (aborted_) {
        // libxsvideo gave up its stream (XSV_EVENT_ABORTED, e.g. started while the reversing
        // camera held the shared hardware decoder). Stop feeding it; while hidden drop frames,
        // and once visible report kFrameStalled once so CarPlayDaemon restarts the decoder
        // cleanly (EntryNav2-AA 0.13.0-rc.20 #324).
        ++frames_dropped_;
        const bool report = visible_ && !abort_reported_;
        if (report) {
            abort_reported_ = true;
        }
        pthread_mutex_unlock(&mu_);
        return report ? kFrameStalled : kFrameLost;
    }

    const uint32_t now_ms = static_cast<uint32_t>(monotonicMillis());
    if (idr) {
        ++idr_seen_;
    }
    // Checked here too: after an overflow the queue may be empty while the decoder still holds
    // every buffer, and then the submit thread has nothing to wait with.
    if (pool_.acquireFree() < 0) {
        noteStarvedLocked(now_ms);
    }
    VideoFrameFate fate = enqueueLocked(data, len, idr, now_ms);
    if (stall_pending_) {
        stall_pending_ = false;
        if (visible_) {
            fate = kFrameStalled;
        } else {
            stall_.restart();  // hidden meanwhile: never restart the decoder behind the camera
        }
    }
    if (fate == kFrameDecoding &&
        (lost_pending_ ||
         (chain_broken_ &&
          static_cast<uint32_t>(now_ms - loss_reported_ms_) >= kLossRepeatMs))) {
        fate = kFrameLost;
    }
    if (fate == kFrameLost) {
        lost_pending_ = false;
        loss_reported_ms_ = now_ms;
    }
    pthread_cond_broadcast(&cv_);
    pthread_mutex_unlock(&mu_);
    return fate;
#endif
}

void EvoVideo::resetQueueStateLocked() {
    stall_pending_ = false;
    lost_pending_ = false;
    chain_broken_ = false;
    waiting_idr_ = false;
}

// Every frame leaves the queue through here (or hands next_cfg on), so SPS/PPS become current
// exactly between the frames they arrived between, also when those frames are dropped.
void EvoVideo::popFrontLocked(std::vector<uint8_t>* data) {
    QueuedFrame& front = queue_.front();
    queued_bytes_ -= front.data.size();
    if (!front.next_cfg.empty()) {
        codec_cfg_.swap(front.next_cfg);
        config_sent_ = false;
    }
    if (data != NULL) {
        data->swap(front.data);
    }
    queue_.pop_front();
}

size_t EvoVideo::clearQueueLocked() {
    const size_t n = queue_.size();
    while (!queue_.empty()) {
        popFrontLocked(NULL);
    }
    return n;
}

#ifndef _WIN32
void EvoVideo::waitMsLocked(uint32_t ms) {
    struct timespec until;
    clock_gettime(CLOCK_MONOTONIC, &until);
    until.tv_sec += static_cast<time_t>(ms / 1000U);
    until.tv_nsec += static_cast<long>(ms % 1000U) * 1000000L;
    if (until.tv_nsec >= 1000000000L) {
        until.tv_sec += 1;
        until.tv_nsec -= 1000000000L;
    }
    pthread_cond_timedwait(&cv_, &mu_, &until);
}

// Smooths bursts without adding lasting delay: 60 fps input is faster than the 25 ms default
// interval, so pacing is skipped once a backlog forms and never holds a frame for longer than
// one interval after it arrived.
uint32_t EvoVideo::paceWaitLocked(uint32_t now_ms) const {
    if (queue_.size() > kPacedQueueFrames) {
        return 0U;
    }
    const QueuedFrame& front = queue_.front();
    const uint32_t interval = pacer_.intervalMs();
    const uint32_t age = static_cast<uint32_t>(now_ms - front.queued_ms);
    if (age >= interval) {
        return 0U;
    }
    const uint32_t wait = pacer_.waitBeforeFrameMs(now_ms, front.idr);
    return wait < interval - age ? wait : interval - age;
}

void EvoVideo::noteStarvedLocked(uint32_t now_ms) {
    if (stall_.starved(now_ms, visible_)) {
        stall_pending_ = true;
        CARPLAY_LOG_ERROR("video",
                          "no buffer back from decoder for %u ms (all %u out): decoder stalled",
                          static_cast<unsigned>(DecoderStall::kLimitMs), cfg_.pool_count);
    }
}

void EvoVideo::noteLossLocked() {
    ++frames_dropped_;
    lost_pending_ = true;
    for (size_t i = 0; i < queue_.size(); ++i) {
        if (queue_[i].idr) {
            return;  // an IDR behind the lost frame already repairs the picture
        }
    }
    chain_broken_ = true;
}

bool EvoVideo::fitsLocked(size_t len) const {
    return queue_.size() < kMaxQueuedFrames && queued_bytes_ + len <= kMaxQueuedBytes;
}

// Overflow: P frames depend on earlier ones, so a single frame cannot be dropped cleanly. Skips
// ahead to an IDR if there is one; otherwise empties the backlog and waits briefly for a new one.
bool EvoVideo::makeRoomLocked(size_t len, bool idr, uint32_t now_ms) {
    if (fitsLocked(len)) {
        return true;
    }
    const size_t before = queue_.size();
    size_t drop = before;
    if (!idr) {
        for (size_t i = before; i > 0U; --i) {
            if (queue_[i - 1U].idr) {
                drop = i - 1U;  // the newest queued IDR needs nothing before it
                break;
            }
        }
    }
    for (; drop > 0U; --drop) {
        popFrontLocked(NULL);
    }
    const bool resumed = idr || (!queue_.empty() && fitsLocked(len));
    if (!resumed) {
        while (queue_.size() > 1U) {
            QueuedFrame& back = queue_.back();
            queued_bytes_ -= back.data.size();
            if (!back.next_cfg.empty()) {
                queue_[queue_.size() - 2U].next_cfg.swap(back.next_cfg);
            }
            queue_.pop_back();
        }
        chain_broken_ = true;
        waiting_idr_ = true;
        idr_wait_since_ms_ = now_ms;
    }
    const size_t dropped = before - queue_.size();
    frames_dropped_ += dropped;
    CARPLAY_LOG_WARN("video", "decoder fell behind: dropped %u queued frames, %s",
                     static_cast<unsigned>(dropped),
                     resumed ? "continuing at a keyframe" : "waiting for a keyframe");
    return resumed;
}

VideoFrameFate EvoVideo::enqueueLocked(const uint8_t* data, size_t len, bool idr,
                                       uint32_t now_ms) {
    if (len > cfg_.pool_buf_size) {
        noteLossLocked();
        CARPLAY_LOG_WARN("video", "frame %zu B > dma-buf %u B", len, cfg_.pool_buf_size);
        return kFrameLost;
    }
    if (waiting_idr_ &&
        (idr || static_cast<uint32_t>(now_ms - idr_wait_since_ms_) >= kIdrWaitMs)) {
        // No IDR in time (the daemon limits keyframe requests): a damaged picture that moves is
        // better than a frozen one.
        waiting_idr_ = false;
    }
    if (waiting_idr_ || !makeRoomLocked(len, idr, now_ms)) {
        ++frames_dropped_;
        return kFrameLost;
    }
    queue_.push_back(QueuedFrame());
    QueuedFrame& frame = queue_.back();
    frame.data.assign(data, data + len);
    frame.idr = idr;
    frame.queued_ms = now_ms;
    queued_bytes_ += len;
    if (idr) {
        chain_broken_ = false;
    }
    return kFrameDecoding;
}

void EvoVideo::submitStub(void* self) {
    static_cast<EvoVideo*>(self)->submitLoop();
}

// The front frame stays queued while it waits, and everything is checked again after each wakeup,
// so stop(), reconfigureStream() and an abort can take the queue away at any time.
void EvoVideo::submitLoop() {
    pthread_mutex_lock(&mu_);
    while (running_) {
        if (queue_.empty() || aborted_) {
            pthread_cond_wait(&cv_, &mu_);
            continue;
        }
        const uint32_t now_ms = static_cast<uint32_t>(monotonicMillis());
        const uint32_t pace_ms = paceWaitLocked(now_ms);
        if (pace_ms > 0U) {
            waitMsLocked(pace_ms);
            continue;
        }
        const int bi = pool_.acquireFree();
        if (bi < 0) {
            noteStarvedLocked(now_ms);
            waitMsLocked(cfg_.acquire_timeout_ms > 0
                             ? static_cast<uint32_t>(cfg_.acquire_timeout_ms)
                             : 20U);
            continue;
        }
        submitFrontLocked(bi);
    }
    pthread_mutex_unlock(&mu_);
}

// Called and returns with mu_ held, but releases it for the copy and the decoder call.
void EvoVideo::submitFrontLocked(int bi) {
    stall_.bufferBack();
    DmaBufPool::Buf& buf = pool_.at(bi);
    const bool idr = queue_.front().idr;
    const bool prepend_cfg = idr && !config_sent_ && !codec_cfg_.empty();
    std::vector<uint8_t> cfg;
    if (prepend_cfg) {
        cfg = codec_cfg_;
    }
    const size_t need = queue_.front().data.size() + cfg.size();
    const bool too_big = need > buf.size;
    if (prepend_cfg && !too_big) {
        config_sent_ = true;
    }
    std::vector<uint8_t> data;
    popFrontLocked(&data);
    if (too_big) {
        noteLossLocked();
        CARPLAY_LOG_WARN("video", "frame %zu B > dma-buf %u B", need, buf.size);
        return;
    }
    buf.in_flight = true;
    submitting_ = true;
    ++frames_in_;
    pacer_.noteSubmitted(static_cast<uint32_t>(monotonicMillis()));
    pthread_mutex_unlock(&mu_);

    if (prepend_cfg) {
        std::memcpy(buf.map, &cfg[0], cfg.size());
    }
    std::memcpy(buf.map + cfg.size(), &data[0], data.size());
    const int rc = xsv_.xsv_decode_video_frame(h_, buf.fd, static_cast<uint32_t>(need));

    pthread_mutex_lock(&mu_);
    submitting_ = false;
    if (rc < 0) {
        buf.in_flight = false;
        stall_.bufferBack();
        if (prepend_cfg) {
            config_sent_ = false;
        }
        noteLossLocked();
    }
    pthread_cond_broadcast(&cv_);
}
#endif

bool EvoVideo::postVideoFrame(const uint8_t* data, size_t len, uint64_t pts) {
    return postVideoFrameDetailed(data, len, pts) == kFrameDecoding;
}

void EvoVideo::eventStub(void* self) {
    static_cast<EvoVideo*>(self)->eventLoop();
}

void EvoVideo::eventLoop() {
    int evt[5];
#ifndef _WIN32
    const int queue_fd =
        (xsv_.xsv_get_event_queue_fd != NULL) ? xsv_.xsv_get_event_queue_fd(h_) : -1;
#endif
    while (isRunning()) {
#ifndef _WIN32
        if (queue_fd >= 0) {
            struct pollfd p;
            p.fd = queue_fd;
            p.events = POLLIN;
            p.revents = 0;
            const int ready = poll(&p, 1, 100);
            if (ready < 0 && errno != EINTR) {
                CARPLAY_LOG_ERROR("video", "libxsvideo event queue poll error (%d); stopping event thread", errno);
                return;
            }
            if (ready <= 0) {
                continue;
            }
            if ((p.revents & POLLIN) == 0) {
                CARPLAY_LOG_ERROR("video", "libxsvideo event queue closed (poll 0x%x); stopping event thread",
                                  static_cast<unsigned>(p.revents));
                return;
            }
        }
        std::memset(evt, 0, sizeof(evt));
        const int rrc = xsv_.xsv_receive_event(h_, evt, queue_fd >= 0 ? 0 : 100);
        if (queue_fd >= 0 && rrc < 0 && errno != EINTR) {
            CARPLAY_LOG_ERROR("video", "libxsvideo event queue read error (%d); stopping event thread", errno);
            return;
        }
#else
        std::memset(evt, 0, sizeof(evt));
        xsv_.xsv_receive_event(h_, evt, 100);
#endif
        switch (evt[0]) {
            case 0:
                break;
            case XSV_EVENT_PLAYING:
                CARPLAY_LOG_INFO("video", "libxsvideo PLAYING; waiting for H.264 frames");
                break;
            case XSV_EVENT_FRAME: {
                bool first = false;
#ifdef _WIN32
                {
                    LockGuard lock(mu_);
                    first = !seen_first_frame_ && frames_in_ > frames_at_start_;
                    if (first) {
                        seen_first_frame_ = true;
                    }
                }
#else
                pthread_mutex_lock(&mu_);
                first = !seen_first_frame_ && frames_in_ > frames_at_start_;
                if (first) {
                    seen_first_frame_ = true;
                }
                pthread_mutex_unlock(&mu_);
#endif
                if (first) {
                    CARPLAY_LOG_INFO("video", "first compositor frame callback after H.264");
                }
                break;
            }
            case XSV_EVENT_DMABUF_COMPLETE: {
#ifndef _WIN32
                pthread_mutex_lock(&mu_);
                const int bi = pool_.find(evt[1]);
                if (bi >= 0) {
                    pool_.at(bi).in_flight = false;
                    stall_.bufferBack();
                    if (stall_pending_) {
                        stall_pending_ = false;  // recovered before anyone was told
                        stall_.restart();
                    }
                    pthread_cond_broadcast(&cv_);
                }
                pthread_mutex_unlock(&mu_);
#endif
                break;
            }
            case XSV_EVENT_STOPPED:
                CARPLAY_LOG_INFO("video", "libxsvideo stream stopped");
                break;
            case XSV_EVENT_ERROR:
                CARPLAY_LOG_ERROR("video", "libxsvideo decode error: %d", evt[1]);
                break;
            case XSV_EVENT_WATCHDOG_ERROR:
                CARPLAY_LOG_ERROR("video", "libxsvideo watchdog error");
                break;
            case XSV_EVENT_ABORTED:
#ifdef _WIN32
                {
                    LockGuard lock(mu_);
                    aborted_ = true;
                }
#else
                pthread_mutex_lock(&mu_);
                aborted_ = true;
                frames_dropped_ += clearQueueLocked();
                pthread_cond_broadcast(&cv_);
                pthread_mutex_unlock(&mu_);
#endif
                CARPLAY_LOG_ERROR("video", "libxsvideo stream aborted");
                break;
            default:
                CARPLAY_LOG_DEBUG("video", "libxsvideo event %d (%d)", evt[0], evt[1]);
                break;
        }
    }
}

bool EvoVideo::reconfigureStream(uint32_t new_width, uint32_t new_height) {
    const bool inset = (cfg_.dst_x > 0U);
    const bool dims_invalid =
        new_width == 0U || new_height == 0U || new_width > 1920U || new_height > 1080U ||
        (inset
             ? (cfg_.dst_x >= cfg_.display_width ||
                new_width > (cfg_.display_width - cfg_.dst_x) ||
                new_height > cfg_.display_height)
             : (new_width < cfg_.display_width || new_height < cfg_.display_height));
    if (dims_invalid) {
        return false;
    }
    if (new_width == cfg_.width && new_height == cfg_.height) {
        return true;
    }
    // The cached SPS/PPS describes the old resolution; never prepend it to an
    // IDR of the new one. onVideoConfig() re-posts the new parameter sets.
#ifdef _WIN32
    {
        LockGuard lock(mu_);
        codec_cfg_.clear();
        config_sent_ = false;
    }
#else
    pthread_mutex_lock(&mu_);
    // Queued frames have the old resolution too: drop them, and let the submit thread finish the
    // one it holds, so that it does not use h_ while the stream is configured below.
    frames_dropped_ += clearQueueLocked();
    while (submitting_) {
        pthread_cond_wait(&cv_, &mu_);
    }
    resetQueueStateLocked();
    codec_cfg_.clear();
    config_sent_ = false;
    pthread_mutex_unlock(&mu_);
#endif
    // Keyframes above 720p need the 2 MiB buffers; a pool sized for the old
    // resolution has to be reallocated, which the in-place path cannot do.
    const bool grow_pool =
        (new_width > 1280U || new_height > 720U) && cfg_.pool_buf_size < (2U << 20);
    if (!isStarted()) {
        cfg_.width = new_width;
        cfg_.height = new_height;
        if (grow_pool) {
            cfg_.pool_buf_size = (2U << 20);
            pool_.destroy();  // start() re-creates it at the new size
        }
        return true;
    }

    CARPLAY_LOG_INFO("video", "reconfiguring stream resolution %ux%u -> %ux%u",
                     cfg_.width, cfg_.height, new_width, new_height);
    if (!grow_pool && !inset && h_ != NULL &&
        xsvCommand("xsv_configure_stream",
                   xsv_.xsv_configure_stream(h_, new_width, new_height, cfg_.fps)) &&
        xsvCommand("xsv_set_output_dimension",
                   xsv_.xsv_set_output_dimension(h_, new_width, new_height)) &&
        xsvCommand("xsv_update", xsv_.xsv_update(h_))) {
        cfg_.width = new_width;
        cfg_.height = new_height;
        return true;
    }

    const bool was_visible = isVisible();
    stop();
    cfg_.width = new_width;
    cfg_.height = new_height;
    if ((new_width > 1280U || new_height > 720U) && cfg_.pool_buf_size < (2U << 20)) {
        cfg_.pool_buf_size = (2U << 20);
    }
    if (!start()) {
        return false;
    }
    if (was_visible) {
        setVisible(true);
    }
    return true;
}

void EvoVideo::onScreenStreamActive(int32_t type, bool active) {
    if (type != kMainScreenStreamType) {
        return;
    }
    if (active) {
        if (initialized_ && !isStarted()) {
            start();
        }
    } else {
        if (isStarted()) {
            stop();
        }
    }
}

void EvoVideo::onVideoConfig(int32_t type,
                             stream::VideoCodecType codec,
                             const uint8_t* annexb_data,
                             size_t annexb_len,
                             const uint8_t* raw_config,
                             size_t raw_len,
                             float width_px,
                             float height_px) {
    if (type != kMainScreenStreamType) {
        return;
    }
    if (codec != stream::CODEC_H264_AVCC && codec != stream::CODEC_ANNEX_B) {
        CARPLAY_LOG_WARN("video", "unsupported video codec %d", static_cast<int>(codec));
        return;
    }

    if (width_px >= 1.0f && width_px <= 1920.0f &&
        height_px >= 1.0f && height_px <= 1080.0f) {
        const uint32_t new_w = static_cast<uint32_t>(width_px + 0.5f);
        const uint32_t new_h = static_cast<uint32_t>(height_px + 0.5f);
        if (new_w != cfg_.width || new_h != cfg_.height) {
            reconfigureStream(new_w, new_h);
        }
    }

    if (annexb_data != NULL && annexb_len > 0U) {
        postCodecConfig(annexb_data, annexb_len);
    } else if (codec == stream::CODEC_ANNEX_B && raw_config != NULL && raw_len > 0U) {
        postCodecConfig(raw_config, raw_len);
    }
}

VideoFrameFate EvoVideo::onVideoFrameDetailed(int32_t type,
                                              const uint8_t* annexb_data,
                                              size_t len,
                                              uint64_t sender_nanos,
                                              int64_t arrival_mono_nanos) {
    (void)arrival_mono_nanos;
    if (type != kMainScreenStreamType) {
        return kFrameNoStream;
    }
    return postVideoFrameDetailed(annexb_data, len, sender_nanos);
}

void EvoVideo::onVideoFrame(int32_t type,
                            const uint8_t* annexb_data,
                            size_t len,
                            uint64_t sender_nanos,
                            int64_t arrival_mono_nanos) {
    onVideoFrameDetailed(type, annexb_data, len, sender_nanos, arrival_mono_nanos);
}

EvoVideoSink::EvoVideoSink(EvoVideo& video, int32_t stream_type, bool auto_show)
    : video_(video), stream_type_(stream_type), auto_show_(auto_show) {}

void EvoVideoSink::onScreenStreamActive(int32_t type, bool active) {
    if (type != stream_type_) {
        return;
    }
    video_.onScreenStreamActive(kMainScreenStreamType, active);
}

void EvoVideoSink::onVideoConfig(int32_t type,
                                 stream::VideoCodecType codec,
                                 const uint8_t* annexb_data,
                                 size_t annexb_len,
                                 const uint8_t* raw_config,
                                 size_t raw_len,
                                 float width_px,
                                 float height_px) {
    if (type != stream_type_) {
        return;
    }
    video_.onVideoConfig(kMainScreenStreamType, codec, annexb_data, annexb_len,
                         raw_config, raw_len, width_px, height_px);
}

void EvoVideoSink::onVideoFrame(int32_t type,
                                const uint8_t* annexb_data,
                                size_t len,
                                uint64_t sender_nanos,
                                int64_t arrival_mono_nanos) {
    if (type != stream_type_) {
        return;
    }
    video_.onVideoFrame(kMainScreenStreamType, annexb_data, len, sender_nanos, arrival_mono_nanos);
    if (auto_show_ && video_.firstFrameSeen() && !video_.isVisible()) {
        video_.setVisible(true);
    }
}

}  // namespace platform
}  // namespace carplay
