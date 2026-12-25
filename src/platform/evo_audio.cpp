#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#include <pthread.h>
#include <time.h>
#endif

#include "carplay/platform/evo_audio.hpp"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <string>
#include <vector>

#include "carplay/platform/log.hpp"
#include "carplay/platform/net_compat.hpp"
#include "carplay/platform/thread.hpp"

namespace carplay {
namespace platform {

namespace {

static const char* const kTag = "evo_audio";
static const int32_t kUnityGainQ15 = 32768;

std::string toLowerAscii(const std::string& s) {
    std::string out(s);
    for (size_t i = 0; i < out.size(); ++i) {
        if (out[i] >= 'A' && out[i] <= 'Z') {
            out[i] = static_cast<char>(out[i] - 'A' + 'a');
        }
    }
    return out;
}

enum StreamRole {
    kRoleMedia = 0,
    kRoleAlt = 1,
    kRoleTelephony = 2,  // calls and Siri
    kRoleCall = 3        // a call that goes into BMW's hands-free processing
};

const int64_t kTakenPauseMs = 1500;
const uint32_t kTelephonyRouteHoldMs = 1500U;
const uint32_t kCallRouteHoldMs = 500U;
const int64_t kCallAltOpenMs = 3000;  // then the call goes back to the main source
const int64_t kRoutePollMs = 50;     // how often a stream looks whether its route is granted
// A prebuffering stream fed in real time needs about media_prebuffer_ms to fill, so the "play what
// is queued" deadline is that plus this margin: it only cuts short a sound that never reaches the
// threshold (shorter than the prebuffer), not a healthy one that is a little slow.
const int64_t kPrebufferDeadlineMarginMs = 250;

// Mean square of -50 dBFS: quieter blocks count as a pause in the conversation.
const uint64_t kCallActiveMeanSquare = 10737ULL;

// CallGain. Powers are mean squares with full scale = 1.
const double kCallHighPassHz = 150.0;
const double kCallShelfHz = 1500.0;
const double kCallShelfDb = 2.0;
const float kCallSliceMs = 5.0f;
const float kCallAttackMs = 80.0f;
const float kCallReleaseMs = 400.0f;
const float kCallGainUpDb = 0.075f;     // per slice: 15 dB/s
const float kCallGainDownDb = 0.4f;     // per slice: 80 dB/s
const float kCallGatePower = 3.16e-5f;  // -45 dBFS: anything quieter is not speech
const float kCallFloorMin = 1e-5f;      // -50 dBFS
const float kCallFloorRise = 1.00346f;  // per slice: 3 dB/s
const float kCallOverFloor = 8.0f;      // speech is at least 9 dB above the background
const double kCallLimitReleaseMs = 60.0;
const float kLimitedGain = 0.891f;      // -1 dB

// Music level: 20 ms blocks, averaged over about 10 s.
const unsigned kMusicLevelBlocks = 500U;

float dbToPower(float db) { return powf(10.0f, db / 10.0f); }

float clampDb(float v, float low, float high) { return v < low ? low : (v > high ? high : v); }

unsigned levelBin(uint64_t sum_sq, size_t samples) {
    const double db = 10.0 * log10((static_cast<double>(sum_sq) + 1.0) /
                                   (static_cast<double>(samples) * 32768.0 * 32768.0));
    const int bin = static_cast<int>((db + 50.0) / 2.0);
    const int last = static_cast<int>(CallLevels::kBins) - 1;
    return static_cast<unsigned>(bin < 0 ? 0 : (bin > last ? last : bin));
}

double dbfs(double amplitude) {
    return amplitude < 1.0 ? -99.0 : 20.0 * log10(amplitude / 32768.0);
}

double rmsOf(uint64_t sum_sq, uint64_t samples) {
    return samples == 0U ? 0.0 : sqrt(static_cast<double>(sum_sq) / static_cast<double>(samples));
}

// A call, not Siri (which shares the telephony role).
bool isCallStream(const AudioStreamId& id) { return toLowerAscii(id.audio_type) == "telephony"; }

StreamRole classifyStreamRole(const AudioStreamId& id, const EvoAudioConfig& cfg) {
    if (id.type == audio::kStreamTypeAltAudio) {
        return kRoleAlt;
    }
    if (isCallStream(id) && !cfg.call_device.empty()) {
        return kRoleCall;
    }
    const std::string lower = toLowerAscii(id.audio_type);
    if (lower == "telephony" || lower == "speechrecognition") {
        return kRoleTelephony;
    }
    return kRoleMedia;
}

#ifndef _WIN32
template <typename Fn>
bool resolveSymbol(void* lib, const char* name, Fn& out, std::string& error_out) {
    typedef char CheckFnSize[sizeof(Fn) == sizeof(void*) ? 1 : -1];
    (void)sizeof(CheckFnSize);
    (void)dlerror();
    void* sym = dlsym(lib, name);
    const char* err = dlerror();
    if (sym == NULL || err != NULL) {
        error_out = std::string("missing ALSA symbol ") + name +
                    (err != NULL ? (std::string(": ") + err) : std::string());
        out = NULL;
        return false;
    }
    memcpy(&out, &sym, sizeof(out));
    return true;
}
#endif

// Portable mutex + condition variable pair (pthread on POSIX, Win32 CRITICAL_SECTION +
// CONDITION_VARIABLE on Windows).
struct SyncLockCond {
#ifdef _WIN32
    CRITICAL_SECTION cs;
    CONDITION_VARIABLE cv;
    SyncLockCond() {
        InitializeCriticalSection(&cs);
        InitializeConditionVariable(&cv);
    }
    ~SyncLockCond() { DeleteCriticalSection(&cs); }
    void lock() { EnterCriticalSection(&cs); }
    void unlock() { LeaveCriticalSection(&cs); }
    void wait() { SleepConditionVariableCS(&cv, &cs, INFINITE); }
    void waitMs(uint32_t ms) { SleepConditionVariableCS(&cv, &cs, ms); }
    void signal() { WakeConditionVariable(&cv); }
    void broadcast() { WakeAllConditionVariable(&cv); }
#else
    pthread_mutex_t mu;
    pthread_cond_t cv;
    SyncLockCond() {
        pthread_mutex_init(&mu, NULL);
        pthread_condattr_t attr;
        pthread_condattr_init(&attr);
#ifdef __linux__
        pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
#endif
        pthread_cond_init(&cv, &attr);
        pthread_condattr_destroy(&attr);
    }
    ~SyncLockCond() {
        pthread_cond_destroy(&cv);
        pthread_mutex_destroy(&mu);
    }
    void lock() { pthread_mutex_lock(&mu); }
    void unlock() { pthread_mutex_unlock(&mu); }
    void wait() { pthread_cond_wait(&cv, &mu); }
    void waitMs(uint32_t ms) {
        struct timespec ts;
#ifdef __linux__
        clock_gettime(CLOCK_MONOTONIC, &ts);
#else
        clock_gettime(CLOCK_REALTIME, &ts);
#endif
        ts.tv_sec += static_cast<time_t>(ms / 1000U);
        ts.tv_nsec += static_cast<long>(ms % 1000U) * 1000000L;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec += 1;
            ts.tv_nsec -= 1000000000L;
        }
        pthread_cond_timedwait(&cv, &mu, &ts);
    }
    void signal() { pthread_cond_signal(&cv); }
    void broadcast() { pthread_cond_broadcast(&cv); }
#endif

private:
    SyncLockCond(const SyncLockCond&) = delete;
    SyncLockCond& operator=(const SyncLockCond&) = delete;
};

struct ScopedSyncLock {
    explicit ScopedSyncLock(SyncLockCond& s) : s_(s) { s_.lock(); }
    ~ScopedSyncLock() { s_.unlock(); }

private:
    ScopedSyncLock(const ScopedSyncLock&) = delete;
    ScopedSyncLock& operator=(const ScopedSyncLock&) = delete;
    SyncLockCond& s_;
};

// Bounded frame-aligned ring buffer for interleaved int16 PCM samples.
struct PcmRingBuffer {
    std::vector<int16_t> buf;
    size_t head;
    size_t count;

    PcmRingBuffer() : head(0), count(0) {}

    void reset(size_t capacity_samples) {
        buf.assign(capacity_samples, 0);
        head = 0;
        count = 0;
    }

    void clear() {
        head = 0;
        count = 0;
    }

    bool empty() const { return count == 0; }

    // Drops oldest whole frames on overflow; returns number of dropped frames.
    size_t pushFrames(const int16_t* samples, size_t frame_count, unsigned int channels) {
        if (samples == NULL || frame_count == 0 || channels == 0 || buf.empty()) {
            return 0;
        }
        const size_t cap = buf.size();
        const size_t cap_frames = cap / channels;
        if (cap_frames == 0) {
            return frame_count;
        }
        size_t dropped_frames = 0;
        size_t to_write_frames = frame_count;
        const int16_t* src = samples;
        if (to_write_frames > cap_frames) {
            dropped_frames += (to_write_frames - cap_frames);
            src += (to_write_frames - cap_frames) * channels;
            to_write_frames = cap_frames;
        }
        const size_t incoming_samples = to_write_frames * channels;
        const size_t max_usable_samples = cap_frames * channels;
        if (count + incoming_samples > max_usable_samples) {
            const size_t need_drop_samples = (count + incoming_samples) - max_usable_samples;
            const size_t drop_frames = (need_drop_samples + channels - 1U) / channels;
            const size_t drop_samples = drop_frames * channels;
            if (drop_samples >= count) {
                dropped_frames += count / channels;
                head = 0;
                count = 0;
            } else {
                dropped_frames += drop_frames;
                head = (head + drop_samples) % cap;
                count -= drop_samples;
            }
        }
        const size_t tail = (head + count) % cap;
        size_t first = cap - tail;
        if (first > incoming_samples) {
            first = incoming_samples;
        }
        memcpy(&buf[tail], src, first * sizeof(int16_t));
        if (incoming_samples > first) {
            memcpy(&buf[0], src + first, (incoming_samples - first) * sizeof(int16_t));
        }
        count += incoming_samples;
        return dropped_frames;
    }

    size_t popFrames(size_t max_frames, unsigned int channels, std::vector<int16_t>& out) {
        out.clear();
        if (channels == 0 || count < channels || max_frames == 0) {
            return 0;
        }
        const size_t avail_frames = count / channels;
        const size_t take_frames = (max_frames < avail_frames) ? max_frames : avail_frames;
        const size_t take_samples = take_frames * channels;
        const size_t cap = buf.size();
        out.resize(take_samples);
        size_t first = cap - head;
        if (first > take_samples) {
            first = take_samples;
        }
        memcpy(&out[0], &buf[head], first * sizeof(int16_t));
        if (take_samples > first) {
            memcpy(&out[first], &buf[0], (take_samples - first) * sizeof(int16_t));
        }
        head = (head + take_samples) % cap;
        count -= take_samples;
        return take_frames;
    }
};

}  // namespace

// =================================================================================================
// AlsaApi / AlsaLoader
// =================================================================================================

AlsaApi::AlsaApi()
    : snd_pcm_open(NULL),
      snd_pcm_set_params(NULL),
      snd_pcm_writei(NULL),
      snd_pcm_readi(NULL),
      snd_pcm_recover(NULL),
      snd_pcm_prepare(NULL),
      snd_pcm_drop(NULL),
      snd_pcm_drain(NULL),
      snd_pcm_close(NULL),
      snd_strerror(NULL) {}

bool AlsaApi::isCompletePlayback() const {
    return snd_pcm_open != NULL && snd_pcm_set_params != NULL && snd_pcm_writei != NULL &&
           snd_pcm_recover != NULL && snd_pcm_drop != NULL && snd_pcm_close != NULL &&
           snd_strerror != NULL;
}

bool AlsaApi::isCompleteCapture() const {
    return snd_pcm_open != NULL && snd_pcm_set_params != NULL && snd_pcm_readi != NULL &&
           snd_pcm_recover != NULL && snd_pcm_close != NULL && snd_strerror != NULL;
}

bool AlsaApi::isComplete() const {
    return isCompletePlayback() && isCompleteCapture() && snd_pcm_prepare != NULL &&
           snd_pcm_drain != NULL;
}

const char* const AlsaLoader::kDefaultLibrary = "libasound.so.2";

AlsaLoader::AlsaLoader() : lib_(NULL), loaded_(false) {}

AlsaLoader::~AlsaLoader() { unload(); }

bool AlsaLoader::load(const char* library_path, std::string* error_out) {
    unload();
    if (library_path == NULL || library_path[0] == '\0') {
        last_error_ = "empty ALSA library path";
        if (error_out != NULL) {
            *error_out = last_error_;
        }
        return false;
    }
#ifdef _WIN32
    (void)library_path;
    last_error_ = "ALSA is not supported on Windows";
    if (error_out != NULL) {
        *error_out = last_error_;
    }
    return false;
#else
    (void)dlerror();
    lib_ = dlopen(library_path, RTLD_NOW | RTLD_LOCAL);
    if (lib_ == NULL) {
        const char* err = dlerror();
        last_error_ = std::string("dlopen(") + library_path + ") failed" +
                      (err != NULL ? (std::string(": ") + err) : std::string());
        if (error_out != NULL) {
            *error_out = last_error_;
        }
        return false;
    }

    AlsaApi resolved;
    std::string sym_err;
    const bool ok =
        resolveSymbol(lib_, "snd_pcm_open", resolved.snd_pcm_open, sym_err) &&
        resolveSymbol(lib_, "snd_pcm_set_params", resolved.snd_pcm_set_params, sym_err) &&
        resolveSymbol(lib_, "snd_pcm_writei", resolved.snd_pcm_writei, sym_err) &&
        resolveSymbol(lib_, "snd_pcm_readi", resolved.snd_pcm_readi, sym_err) &&
        resolveSymbol(lib_, "snd_pcm_recover", resolved.snd_pcm_recover, sym_err) &&
        resolveSymbol(lib_, "snd_pcm_prepare", resolved.snd_pcm_prepare, sym_err) &&
        resolveSymbol(lib_, "snd_pcm_drop", resolved.snd_pcm_drop, sym_err) &&
        resolveSymbol(lib_, "snd_pcm_drain", resolved.snd_pcm_drain, sym_err) &&
        resolveSymbol(lib_, "snd_pcm_close", resolved.snd_pcm_close, sym_err) &&
        resolveSymbol(lib_, "snd_strerror", resolved.snd_strerror, sym_err);
    if (!ok) {
        dlclose(lib_);
        lib_ = NULL;
        last_error_ = sym_err;
        if (error_out != NULL) {
            *error_out = last_error_;
        }
        return false;
    }

    api_ = resolved;
    loaded_ = true;
    last_error_.clear();
    if (error_out != NULL) {
        error_out->clear();
    }
    return true;
#endif
}

void AlsaLoader::unload() {
#ifndef _WIN32
    if (lib_ != NULL) {
        dlclose(lib_);
        lib_ = NULL;
    }
#endif
    api_ = AlsaApi();
    loaded_ = false;
}

// =================================================================================================
// Config & Helpers
// =================================================================================================

EvoAudioConfig::EvoAudioConfig()
    : media_device("entertainment"),
      alt_device("carplay_alt"),
      telephony_device("tel_out1"),
      media_channels(2U),
      alt_channels(1U),
      telephony_channels(1U),
      latency_us(100000U),
      soft_resample(1),
      max_queue_ms(500U),
      media_prebuffer_ms(0U),
      duck_gain_q15(8192),
      duck_on_alt_stream(false),
      duck_ramp_ms(15U),
      conceal_packet_loss(false),
      call_gain_db(0U),
      call_device(),
      call_ready(NULL),
      media_fallback_devices(1U, std::string("plug:7ch")),
      alt_fallback_devices(),
      route_open_retry_ms(6000U),
      route_settle_ms(200U),
      alt_route_hold_ms(2000U),
      media_route_hold_ms(0U) {}

std::string selectAlsaDevice(const AudioStreamId& id, const EvoAudioConfig& cfg) {
    switch (classifyStreamRole(id, cfg)) {
        case kRoleAlt:
            return cfg.alt_device;
        case kRoleTelephony:
            return cfg.telephony_device;
        case kRoleCall:
            return cfg.call_device;
        case kRoleMedia:
        default:
            return cfg.media_device;
    }
}

unsigned int selectAlsaChannels(const AudioStreamId& id,
                                const audio::AudioFormat& format,
                                const EvoAudioConfig& cfg) {
    unsigned int configured = 0;
    switch (classifyStreamRole(id, cfg)) {
        case kRoleAlt:
            configured = cfg.alt_channels;
            break;
        case kRoleTelephony:
            configured = cfg.telephony_channels;
            break;
        case kRoleCall:
            configured = 1U;
            break;
        case kRoleMedia:
        default:
            configured = cfg.media_channels;
            break;
    }
    if (configured > 0) {
        return configured;
    }
    return format.channels > 0 ? format.channels : 2U;
}

size_t adaptChannelsS16(const int16_t* samples,
                        size_t frame_count,
                        unsigned int src_channels,
                        unsigned int dst_channels,
                        std::vector<int16_t>& out) {
    out.clear();
    if (samples == NULL || frame_count == 0 || src_channels == 0 || dst_channels == 0) {
        return 0;
    }
    if (src_channels == dst_channels) {
        const size_t total = frame_count * src_channels;
        out.assign(samples, samples + total);
        return frame_count;
    }
    if (src_channels == 2U && dst_channels == 1U) {
        out.resize(frame_count);
        for (size_t i = 0; i < frame_count; ++i) {
            const int32_t l = samples[i * 2U];
            const int32_t r = samples[i * 2U + 1U];
            out[i] = static_cast<int16_t>((l + r) / 2);
        }
        return frame_count;
    }
    if (src_channels == 1U && dst_channels == 2U) {
        out.resize(frame_count * 2U);
        for (size_t i = 0; i < frame_count; ++i) {
            const int16_t m = samples[i];
            out[i * 2U] = m;
            out[i * 2U + 1U] = m;
        }
        return frame_count;
    }
    // Generic fallback for >2 channels: copy up to min(src, dst), zero-pad remaining channels.
    out.assign(frame_count * dst_channels, 0);
    const unsigned int copy_ch = (src_channels < dst_channels) ? src_channels : dst_channels;
    for (size_t f = 0; f < frame_count; ++f) {
        for (unsigned int c = 0; c < copy_ch; ++c) {
            out[f * dst_channels + c] = samples[f * src_channels + c];
        }
    }
    return frame_count;
}

void applyGainQ15S16(int16_t* samples, size_t sample_count, int32_t gain_q15) {
    if (samples == NULL || sample_count == 0 || gain_q15 == kUnityGainQ15) {
        return;
    }
    for (size_t i = 0; i < sample_count; ++i) {
        // 64-bit product: INT16_MIN * gain overflows int32 once |gain| > 65536.
        int64_t v = (static_cast<int64_t>(samples[i]) * gain_q15) / kUnityGainQ15;
        if (v > 32767) {
            v = 32767;
        } else if (v < -32768) {
            v = -32768;
        }
        samples[i] = static_cast<int16_t>(v);
    }
}

CallLevels::CallLevels()
    : peak_in(0),
      peak_out(0),
      sum_sq_in(0),
      sum_sq_out(0),
      samples(0),
      active_samples(0),
      limited_samples(0),
      gain_min_db(0.0f),
      gain_max_db(0.0f),
      gain_sum_db(0.0) {
    memset(bins_in, 0, sizeof(bins_in));
    memset(bins_out, 0, sizeof(bins_out));
}

void CallLevels::addBlock(uint64_t sum_in, uint64_t sum_out, size_t sample_count, float gain_db) {
    samples += sample_count;
    if (sample_count == 0U || sum_in < kCallActiveMeanSquare * sample_count) {
        return;
    }
    gain_min_db = active_samples == 0U || gain_db < gain_min_db ? gain_db : gain_min_db;
    gain_max_db = active_samples == 0U || gain_db > gain_max_db ? gain_db : gain_max_db;
    gain_sum_db += static_cast<double>(gain_db) * static_cast<double>(sample_count);
    sum_sq_in += sum_in;
    sum_sq_out += sum_out;
    active_samples += sample_count;
    bins_in[levelBin(sum_in, sample_count)] += sample_count;
    bins_out[levelBin(sum_out, sample_count)] += sample_count;
}

double CallLevels::medianDb(const uint64_t* bins) {
    uint64_t total = 0U;
    for (unsigned i = 0; i < kBins; ++i) {
        total += bins[i];
    }
    uint64_t seen = 0U;
    for (unsigned i = 0; i < kBins; ++i) {
        seen += bins[i];
        if (total > 0U && seen * 2U >= total) {
            return -49.0 + 2.0 * i;
        }
    }
    return -99.0;
}

CallGain::CallGain(unsigned int gain_db, unsigned int sample_rate, unsigned int channels)
    : base_db_(static_cast<float>(gain_db < kMaxCallGainDb ? gain_db : kMaxCallGainDb)),
      channels_(channels > 0U ? channels : 1U),
      slice_samples_((sample_rate >= 8000U ? sample_rate / 200U : 40U) * channels_),
      attack_(1.0f - expf(-kCallSliceMs / kCallAttackMs)),
      release_(1.0f - expf(-kCallSliceMs / kCallReleaseMs)),
      level_(dbToPower(kCallNominalLowDb)),
      floor_(kCallFloorMin),
      gain_db_(base_db_),
      gain_(powf(10.0f, base_db_ / 20.0f)),
      gain_step_(0.0f),
      slice_sum_(0.0f),
      slice_pos_(0U),
      limit_block_(channels_ <= 2U ? std::max<size_t>(1U, std::min<size_t>(sample_rate / 1000U,
                                                                          kLimitMaxBlock / 2U)) *
                                         channels_
                                   : kLimitMaxBlock / channels_ * channels_),
      limit_release_(static_cast<float>(exp(1.0 / kCallLimitReleaseMs))),
      limit_peak_(0.0f),
      limit_gain_(1.0f),
      limit_step_(0.0f),
      limit_next_(1.0f),
      limit_slot_(0U),
      limit_pos_(0U) {
    memset(state_, 0, sizeof(state_));
    memset(delay_, 0, sizeof(delay_));
    for (size_t i = 0; i < kLimitSlots; ++i) {
        limit_bound_[i] = 1.0f;
    }
    // Audio EQ Cookbook filters, Q = 1/sqrt(2). Below the high-pass there is no speech worth the
    // headroom; the shelf raises the consonants, which the ear and the road noise favour.
    const double rate = sample_rate >= 8000U ? sample_rate : 8000.0;
    const double pi = 3.14159265358979323846;
    double w = 2.0 * pi * kCallHighPassHz / rate;
    double cw = cos(w);
    double alpha = sin(w) / sqrt(2.0);
    double a0 = 1.0 + alpha;
    filter_[0].b0 = static_cast<float>((1.0 + cw) / 2.0 / a0);
    filter_[0].b1 = static_cast<float>(-(1.0 + cw) / a0);
    filter_[0].b2 = filter_[0].b0;
    filter_[0].a1 = static_cast<float>(-2.0 * cw / a0);
    filter_[0].a2 = static_cast<float>((1.0 - alpha) / a0);
    const double a = pow(10.0, kCallShelfDb / 40.0);
    w = 2.0 * pi * kCallShelfHz / rate;
    cw = cos(w);
    alpha = sin(w) / sqrt(2.0);
    const double s = 2.0 * sqrt(a) * alpha;
    a0 = (a + 1.0) - (a - 1.0) * cw + s;
    filter_[1].b0 = static_cast<float>(a * ((a + 1.0) + (a - 1.0) * cw + s) / a0);
    filter_[1].b1 = static_cast<float>(-2.0 * a * ((a - 1.0) + (a + 1.0) * cw) / a0);
    filter_[1].b2 = static_cast<float>(a * ((a + 1.0) + (a - 1.0) * cw - s) / a0);
    filter_[1].a1 = static_cast<float>(2.0 * ((a - 1.0) - (a + 1.0) * cw) / a0);
    filter_[1].a2 = static_cast<float>(((a + 1.0) - (a - 1.0) * cw - s) / a0);
}

/// One block is complete. `limit_bound_[i]` belongs to the border i blocks after the one that the
/// output reaches now; the new block lies between the last two borders.
void CallGain::updateLimiter() {
    const float ceiling = static_cast<float>(kCallLimitCeiling);
    const float need = limit_peak_ > ceiling ? ceiling / limit_peak_ : 1.0f;
    limit_peak_ = 0.0f;
    if (need < 1.0f) {
        // The way down to this peak is spread over the blocks before it (evenly in dB).
        const float need_log = logf(need);
        for (size_t i = 1U; i < kLimitSlots; ++i) {
            const float part = static_cast<float>(i) / static_cast<float>(kLimitAhead);
            const float bound = part >= 1.0f ? need : expf(need_log * part);
            limit_bound_[i - 1U] = std::min(limit_bound_[i - 1U], bound);
        }
        limit_bound_[kLimitSlots - 1U] = need;
    }
    limit_gain_ = limit_next_;
    limit_next_ = std::min(limit_bound_[0], limit_gain_ * limit_release_);
    limit_step_ = (limit_next_ - limit_gain_) / static_cast<float>(limit_block_);
    for (size_t i = 1U; i < kLimitSlots; ++i) {
        limit_bound_[i - 1U] = limit_bound_[i];
    }
    limit_bound_[kLimitSlots - 1U] = 1.0f;
    limit_pos_ = 0U;
    limit_slot_ = (limit_slot_ + 1U) % kLimitSlots;
}

void CallGain::updateGain() {
    const float power = slice_sum_ / (static_cast<float>(slice_samples_) * 32768.0f * 32768.0f);
    // The background is what remains between the words: down at once, up slowly.
    if (power < floor_) {
        floor_ = power > kCallFloorMin ? power : kCallFloorMin;
    } else {
        floor_ *= kCallFloorRise;
    }
    if (power > kCallGatePower && power > floor_ * kCallOverFloor) {
        level_ += (power - level_) * (power > level_ ? attack_ : release_);
    }
    const float level_db = 10.0f * log10f(level_);
    // Never more than twice call_gain_db and never an attenuation.
    const float range = base_db_ < kCallExtraGainDb ? base_db_ : kCallExtraGainDb;
    float extra = 0.0f;
    if (level_db < kCallNominalLowDb) {
        extra = clampDb(kCallNominalLowDb - level_db, 0.0f, range);
    } else if (level_db > kCallNominalHighDb) {
        extra = -clampDb(level_db - kCallNominalHighDb, 0.0f, range);
    }
    const float change = base_db_ + extra - gain_db_;
    gain_db_ += clampDb(change, -kCallGainDownDb, kCallGainUpDb);
    gain_step_ =
        (powf(10.0f, gain_db_ / 20.0f) - gain_) / static_cast<float>(slice_samples_);
    slice_sum_ = 0.0f;
    slice_pos_ = 0U;
    // Keeps the filters out of denormal numbers in digital silence.
    for (size_t i = 0; i < sizeof(state_) / sizeof(float); ++i) {
        float& z = (&state_[0][0][0])[i];
        if (z < 1e-6f && z > -1e-6f) {
            z = 0.0f;
        }
    }
}

void CallGain::process(int16_t* samples, size_t sample_count, CallLevels& levels) {
    if (samples == NULL || sample_count == 0U) {
        return;
    }
    const bool unity = base_db_ <= 0.0f;
    uint64_t sum_in = 0U;
    uint64_t sum_out = 0U;
    for (size_t i = 0; i < sample_count; ++i) {
        const int32_t in = samples[i];
        const int32_t mag = in < 0 ? -in : in;
        int32_t out = mag;
        if (!unity) {
            float v = static_cast<float>(in);
            slice_sum_ += v * v;
            const size_t ch = slice_pos_ % channels_;
            if (ch < 2U) {
                for (size_t f = 0; f < 2U; ++f) {
                    const Biquad& q = filter_[f];
                    float* z = state_[ch][f];
                    const float y = q.b0 * v + z[0];
                    z[0] = q.b1 * v - q.a1 * y + z[1];
                    z[1] = q.b2 * v - q.a2 * y;
                    v = y;
                }
            }
            v *= gain_;
            gain_ += gain_step_;
            const float level = v < 0.0f ? -v : v;
            limit_peak_ = level > limit_peak_ ? level : limit_peak_;
            float& slot = delay_[limit_slot_][limit_pos_];
            const float played = slot * limit_gain_;
            slot = v;
            if (limit_gain_ < kLimitedGain) {
                levels.limited_samples += 1U;
            }
            limit_gain_ += limit_step_;
            out = static_cast<int32_t>((played < 0.0f ? -played : played) + 0.5f);
            out = out > kCallLimitCeiling ? kCallLimitCeiling : out;  // rounding only
            samples[i] = static_cast<int16_t>(played < 0.0f ? -out : out);
            if (++limit_pos_ == limit_block_) {
                updateLimiter();
            }
            if (++slice_pos_ == slice_samples_) {
                updateGain();
            }
        }
        levels.peak_in = mag > levels.peak_in ? mag : levels.peak_in;
        levels.peak_out = out > levels.peak_out ? out : levels.peak_out;
        sum_in += static_cast<uint32_t>(mag) * static_cast<uint32_t>(mag);
        sum_out += static_cast<uint32_t>(out) * static_cast<uint32_t>(out);
    }
    levels.addBlock(sum_in, sum_out, sample_count, gain_db_);
}

// =================================================================================================
// EvoAudioSink
// =================================================================================================

struct EvoAudioSink::Impl {
    enum EntryState {
        kNeedOpen = 0,
        kOpening,
        kOpen,
        kParked,
        kTaken,  // the car plays another source on this stream's route
        kFailed
    };

    struct CarVolume {
        bool known;
        unsigned value;
        unsigned max;
        CarVolume() : known(false), value(0U), max(0U) {}
    };

    struct StreamEntry {
        AudioStreamId id;
        audio::AudioFormat format;
        StreamRole role;
        std::string device_name;
        unsigned int src_channels;
        unsigned int target_channels;
        unsigned int target_rate;
        EntryState state;
        bool closing;
        uint64_t start_seq;
        void* pcm;
        PcmRingBuffer ring;

        // alpha.9 vMOST route wait: primary PCM retries while the route is being built.
        int64_t retry_at_ms;        // 0 = open now
        int64_t route_deadline_ms;  // 0 = not started
        unsigned route_retries;
        bool route_wait_logged;     // "waits for the car" was logged for this open
        bool taken;                 // kTaken, or parked while taken
        int64_t last_loud_ms;       // kTaken: when the phone last sent sound
        bool on_alt;                // telephony moved to the alt route, the main one is paused
        bool alt_refused;           // telephony: the alt route did not work, not tried again

        // Per-stream ducking ramp state (accessed only by the worker thread after creation).
        int32_t duck_gain_cur_q15;
        int32_t ramp_start_q15;
        int32_t ramp_target_q15;
        size_t ramp_step;
        size_t ramp_total_frames;
        size_t prebuffer_samples;
        bool prebuffering;
        int64_t prebuffer_deadline_ms;  // 0 = clock not started; set while open and holding PCM

        const bool is_call;             // audio_type "telephony": call gain and level summary
        const bool is_music;            // audio_type "media": level measured, samples untouched
        CallGain call_gain;             // worker thread only, new for every call
        CallLevels levels;              // worker thread only
        CarVolume volume_start[2];      // main, other

        StreamEntry(const AudioStreamId& sid,
                    const audio::AudioFormat& fmt,
                    StreamRole r,
                    const std::string& dev,
                    unsigned int src_ch,
                    unsigned int dst_ch,
                    unsigned int rate,
                    size_t ring_samples,
                    size_t prebuf_samples,
                    uint64_t seq,
                    int32_t initial_gain_q15,
                    unsigned int call_gain_db)
            : id(sid),
              format(fmt),
              role(r),
              device_name(dev),
              src_channels(src_ch),
              target_channels(dst_ch),
              target_rate(rate),
              state(kNeedOpen),
              closing(false),
              start_seq(seq),
              pcm(NULL),
              retry_at_ms(0),
              route_deadline_ms(0),
              route_retries(0U),
              route_wait_logged(false),
              taken(false),
              last_loud_ms(0),
              on_alt(false),
              alt_refused(false),
              duck_gain_cur_q15(initial_gain_q15),
              ramp_start_q15(initial_gain_q15),
              ramp_target_q15(initial_gain_q15),
              ramp_step(0U),
              ramp_total_frames(0U),
              prebuffer_samples(prebuf_samples),
              prebuffering(prebuf_samples > 0U),
              prebuffer_deadline_ms(0),
              is_call(isCallStream(sid)),
              is_music(toLowerAscii(sid.audio_type) == "media"),
              call_gain(r == kRoleCall ? 0U : call_gain_db, rate, src_ch),
              levels() {
            ring.reset(ring_samples);
        }

        void resetGain(int32_t gain_q15) {
            duck_gain_cur_q15 = gain_q15;
            ramp_start_q15 = gain_q15;
            ramp_target_q15 = gain_q15;
            ramp_step = 0U;
            ramp_total_frames = 0U;
        }
    };

    EvoAudioConfig config;
    AlsaLoader loader;
    AlsaApi api;
    bool has_injected_api;

    SyncLockCond sync;
    Thread worker;
    bool started;
    bool quit;
    bool ducked;
    size_t rr_cursor;
    uint64_t next_start_seq;
    std::vector<StreamEntry*> active_streams;
    std::vector<StreamEntry*> closing_streams;
    std::vector<void*> pending_close_pcms;
    Stats stats;
    double music_mean_square;  // of the last seconds of music; worker thread only
    unsigned music_blocks;     // in it, up to kMusicLevelBlocks
    CarVolume car_volume[2];  // main, other; as last reported by the car

    // alpha.9 vMOST routes (non-owning; NULL = none).
    AudioRouteManager* routes;
    uint16_t media_route;
    uint16_t alt_route;
    uint16_t call_route;
    bool telephony_on_media_route;
    bool media_route_paused;         // connected but silent: the car's telephone is in front
    bool media_used_route;           // since the media route was asked for, music played on it
    int64_t route_release_at_ms[3];  // media, alt, call; 0 = none scheduled
    bool release_all_routes;         // stopAll(): give back every route after the closes

    explicit Impl(const EvoAudioConfig& cfg)
        : config(cfg),
          has_injected_api(false),
          started(false),
          quit(false),
          ducked(false),
          rr_cursor(0),
          next_start_seq(0),
          music_mean_square(0.0),
          music_blocks(0U),
          routes(NULL),
          media_route(0U),
          alt_route(0U),
          call_route(0U),
          telephony_on_media_route(false),
          media_route_paused(false),
          media_used_route(false),
          release_all_routes(false) {
        route_release_at_ms[0] = 0;
        route_release_at_ms[1] = 0;
        route_release_at_ms[2] = 0;
    }

    uint16_t routeForRole(StreamRole role) const {
        if (routes == NULL) {
            return 0U;
        }
        if (role == kRoleMedia || (role == kRoleTelephony && telephony_on_media_route)) {
            return media_route;
        }
        if (role == kRoleAlt) {
            return alt_route;
        }
        if (role == kRoleCall) {
            return call_route;
        }
        return 0U;
    }

    static const char* roleName(StreamRole role) {
        return role == kRoleAlt ? "alt" : role == kRoleCall ? "call" : "main";
    }

    /// The role whose route and PCM the stream uses now.
    static StreamRole outputRole(const StreamEntry* e) { return e->on_alt ? kRoleAlt : e->role; }

    bool telephonyCanUseAltLocked() const {
        return routes != NULL && telephony_on_media_route && alt_route != 0U &&
               config.alt_device != config.telephony_device;
    }

    /// A call on the alt PCM: a prompt must not cut it off.
    bool callOnAltLocked() const {
        for (size_t i = 0; i < active_streams.size(); ++i) {
            const StreamEntry* e = active_streams[i];
            if (!e->closing && e->on_alt && e->state != kFailed && e->state != kParked) {
                return true;
            }
        }
        return false;
    }

    void moveTelephonyLocked(StreamEntry* e, bool to_alt) {
        const std::string old_dev = e->device_name;
        if (e->pcm != NULL) {
            pending_close_pcms.push_back(e->pcm);
            e->pcm = NULL;
        }
        e->on_alt = to_alt;
        e->alt_refused = e->alt_refused || !to_alt;
        e->device_name = to_alt ? config.alt_device : config.telephony_device;
        const unsigned int ch = to_alt ? config.alt_channels : config.telephony_channels;
        e->target_channels = ch > 0U ? ch : e->src_channels;
        e->state = kParked;  // not an owner while the others are sorted out
        parkDeviceOwnersLocked(e->device_name);
        reopenTakenLocked(e);
        if (to_alt) {
            e->route_deadline_ms = monotonicMillis() + kCallAltOpenMs;
        }
        promoteParkedOwnerLocked(old_dev);
        CARPLAY_LOG_INFO(kTag, "audio route: call sound now on ALSA %s (%s)", e->device_name.c_str(),
                         to_alt ? "the car paused the main source" : "the other source did not work");
    }

    bool roleLiveLocked(StreamRole role) const {
        for (size_t i = 0; i < active_streams.size(); ++i) {
            const StreamEntry* e = active_streams[i];
            if (!e->closing && (e->role == role || outputRole(e) == role) &&
                e->state != kFailed && !e->taken) {
                return true;
            }
        }
        return false;
    }

    // Decides which routes go back now (appended to `out`) and when the next one is due
    // (`next_due_ms`, 0 = none). A role with live streams keeps its route; the media route is kept
    // for the session unless media_route_hold_ms > 0.
    void reconcileRoutesLocked(int64_t now, std::vector<uint16_t>& out, int64_t& next_due_ms) {
        next_due_ms = 0;
        if (routes == NULL) {
            return;
        }
        for (int r = 0; r < 3; ++r) {
            const StreamRole role = r == 0 ? kRoleMedia : r == 1 ? kRoleAlt : kRoleCall;
            const uint16_t route = routeForRole(role);
            if (route == 0U) {
                continue;
            }
            uint32_t hold = role == kRoleMedia ? config.media_route_hold_ms
                            : role == kRoleAlt ? config.alt_route_hold_ms
                                               : kCallRouteHoldMs;
            bool live = roleLiveLocked(role);
            if (role == kRoleMedia && telephony_on_media_route) {
                live = live || roleLiveLocked(kRoleTelephony);
                if (!media_used_route) {
                    hold = kTelephonyRouteHoldMs;  // only Siri or a call: give the radio back
                }
            }
            if (live || (role == kRoleMedia && hold == 0U) ||
                !routes->isAsked(route)) {
                route_release_at_ms[r] = 0;
                continue;
            }
            if (route_release_at_ms[r] == 0) {
                route_release_at_ms[r] = now + static_cast<int64_t>(hold);
            }
            if (now >= route_release_at_ms[r]) {
                route_release_at_ms[r] = 0;
                out.push_back(route);
            } else if (next_due_ms == 0 || route_release_at_ms[r] < next_due_ms) {
                next_due_ms = route_release_at_ms[r];
            }
        }
    }

    void releaseRoutes(const std::vector<uint16_t>& list, const char* why) {
        for (size_t i = 0; i < list.size(); ++i) {
            CARPLAY_LOG_INFO(kTag, "audio route: giving back vMOST route 0x%x (%s)",
                             static_cast<unsigned>(list[i]), why);
            routes->release(list[i]);
            ScopedSyncLock lock(sync);
            if (list[i] == media_route) {
                media_route_paused = false;
            }
            stats.route_releases += 1U;
        }
    }

    // Every route the sink can hold that the manager still counts as asked.
    void collectAskedRoutesLocked(std::vector<uint16_t>& out) {
        route_release_at_ms[0] = 0;
        route_release_at_ms[1] = 0;
        route_release_at_ms[2] = 0;
        if (routes == NULL) {
            return;
        }
        const uint16_t list[3] = {call_route, media_route, alt_route};
        for (int i = 0; i < 3; ++i) {
            if (list[i] != 0U && routes->isAsked(list[i])) {
                out.push_back(list[i]);
            }
        }
    }

    ~Impl() {
        stop();
        // Clean up any entries created when worker was never started (or already joined).
        for (size_t i = 0; i < closing_streams.size(); ++i) {
            delete closing_streams[i];
        }
        closing_streams.clear();
        for (size_t i = 0; i < active_streams.size(); ++i) {
            delete active_streams[i];
        }
        active_streams.clear();
    }

    static void workerEntry(void* arg) { static_cast<Impl*>(arg)->workerLoop(); }

    bool start() {
        ScopedSyncLock lock(sync);
        if (started) {
            return true;
        }
        if (!has_injected_api) {
            std::string err;
            if (!loader.load(AlsaLoader::kDefaultLibrary, &err)) {
                CARPLAY_LOG_ERROR(kTag, "cannot load ALSA: %s", err.c_str());
                return false;
            }
            api = loader.api();
        }
        if (!api.isCompletePlayback()) {
            CARPLAY_LOG_ERROR(kTag, "ALSA playback API incomplete");
            return false;
        }
        quit = false;
        if (!worker.start(&Impl::workerEntry, this)) {
            CARPLAY_LOG_ERROR(kTag, "cannot start audio playback thread");
            return false;
        }
        started = true;
        return true;
    }

    void stop() {
        {
            ScopedSyncLock lock(sync);
            if (!started) {
                return;
            }
            quit = true;
            moveAllToClosingLocked();
            sync.broadcast();
        }
        worker.join();
        std::vector<uint16_t> give_back;
        {
            ScopedSyncLock lock(sync);
            started = false;
            release_all_routes = false;
            collectAskedRoutesLocked(give_back);
        }
        if (!give_back.empty()) {
            releaseRoutes(give_back, "audio stopped");
        }
    }

    StreamEntry* findActiveLocked(const AudioStreamId& id) {
        for (size_t i = 0; i < active_streams.size(); ++i) {
            if (active_streams[i]->id == id && !active_streams[i]->closing) {
                return active_streams[i];
            }
        }
        return NULL;
    }

    bool hasActiveAltStreamLocked() const {
        for (size_t i = 0; i < active_streams.size(); ++i) {
            const StreamEntry* e = active_streams[i];
            // A parked alt stream is inaudible and does not duck media.
            if (!e->closing && e->role == kRoleAlt && e->state != kFailed &&
                e->state != kParked) {
                return true;
            }
        }
        return false;
    }

    bool isMediaDuckedLocked() const {
        return ducked || (config.duck_on_alt_stream && hasActiveAltStreamLocked());
    }

    void moveAllToClosingLocked() {
        for (size_t i = 0; i < active_streams.size(); ++i) {
            StreamEntry* e = active_streams[i];
            e->closing = true;
            e->ring.clear();
            closing_streams.push_back(e);
        }
        active_streams.clear();
    }

    void retireActiveByIndexLocked(size_t idx) {
        StreamEntry* e = active_streams[idx];
        active_streams.erase(active_streams.begin() + static_cast<ptrdiff_t>(idx));
        e->closing = true;
        e->ring.clear();
        closing_streams.push_back(e);
    }

    void reopenTakenLocked(StreamEntry* e) {
        e->ring.clear();
        e->taken = false;
        e->state = kNeedOpen;
        e->retry_at_ms = 0;
        e->route_deadline_ms = 0;
        e->route_retries = 0U;
        e->route_wait_logged = false;
    }

    void parkDeviceOwnersLocked(const std::string& dev) {
        for (size_t i = 0; i < active_streams.size(); ++i) {
            StreamEntry* e = active_streams[i];
            if (e->closing || e->device_name != dev ||
                e->state == kFailed || e->state == kParked) {
                continue;
            }
            if (e->pcm != NULL) {
                pending_close_pcms.push_back(e->pcm);
                e->pcm = NULL;
            }
            e->ring.clear();
            e->state = kParked;
        }
    }

    void promoteParkedOwnerLocked(const std::string& dev) {
        StreamEntry* best = NULL;
        for (size_t i = 0; i < active_streams.size(); ++i) {
            StreamEntry* e = active_streams[i];
            if (e->closing || e->device_name != dev || e->state == kFailed) {
                continue;
            }
            if (e->state != kParked) {
                return;
            }
            if (best == NULL || e->start_seq > best->start_seq) {
                best = e;
            }
        }
        if (best != NULL && best->taken) {
            best->state = kTaken;
            best->last_loud_ms = monotonicMillis();
        } else if (best != NULL) {
            best->ring.clear();
            best->state = kNeedOpen;
            best->retry_at_ms = 0;
            best->route_deadline_ms = 0;
            best->route_retries = 0U;
            best->route_wait_logged = false;
            const int32_t resume_gain =
                (best->role == kRoleMedia && isMediaDuckedLocked()) ? config.duck_gain_q15
                                                                    : kUnityGainQ15;
            best->resetGain(resume_gain);
        }
    }

    StreamEntry* createStreamLocked(const AudioStreamId& id, const audio::AudioFormat& format) {
        if (format.codec != audio::kCodecLpcm || format.sample_rate == 0 ||
            format.channels == 0 || format.channels > 2) {
            return NULL;
        }
        for (size_t i = 0; i < active_streams.size(); ++i) {
            if (active_streams[i]->id == id) {
                retireActiveByIndexLocked(i);
                break;
            }
        }
        const StreamRole role = classifyStreamRole(id, config);
        const bool on_alt =
            role == kRoleTelephony && media_route_paused && telephonyCanUseAltLocked();
        const bool behind_call = role == kRoleAlt && callOnAltLocked();
        const std::string dev = on_alt ? config.alt_device : selectAlsaDevice(id, config);
        if (!behind_call) {
            parkDeviceOwnersLocked(dev);
        }
        const unsigned int dst_ch = on_alt && config.alt_channels > 0U
                                        ? config.alt_channels
                                        : selectAlsaChannels(id, format, config);
        uint64_t cap_frames =
            (static_cast<uint64_t>(format.sample_rate) * config.max_queue_ms) / 1000ULL;
        if (cap_frames == 0) {
            cap_frames = 1ULL;
        }
        const size_t ring_samples = static_cast<size_t>(cap_frames) * format.channels;
        size_t prebuf_samples = 0U;
        if (role == kRoleMedia && config.media_prebuffer_ms > 0U) {
            uint64_t pre_frames =
                (static_cast<uint64_t>(format.sample_rate) * config.media_prebuffer_ms) / 1000ULL;
            if (pre_frames > cap_frames) {
                pre_frames = cap_frames;
            }
            prebuf_samples = static_cast<size_t>(pre_frames) * format.channels;
        }
        const int32_t init_gain =
            (role == kRoleMedia && isMediaDuckedLocked()) ? config.duck_gain_q15 : kUnityGainQ15;
        next_start_seq += 1ULL;
        StreamEntry* entry = new StreamEntry(id, format, role, dev, format.channels, dst_ch,
                                             format.sample_rate, ring_samples, prebuf_samples,
                                             next_start_seq, init_gain,
                                             config.call_gain_db);
        if (on_alt) {
            entry->on_alt = true;
            entry->route_deadline_ms = monotonicMillis() + kCallAltOpenMs;
            CARPLAY_LOG_INFO(kTag, "audio route: call sound on ALSA %s (the car paused the main "
                             "source)", dev.c_str());
        } else if (behind_call) {
            entry->state = kParked;
        }
        entry->volume_start[0] = car_volume[0];
        entry->volume_start[1] = car_volume[1];
        active_streams.push_back(entry);
        return entry;
    }

    // For the call summary only: how loud the music is that the call competes with.
    void measureMusic(const int16_t* samples, size_t sample_count) {
        uint64_t sum = 0U;
        for (size_t i = 0; i < sample_count; ++i) {
            const int32_t v = samples[i];
            sum += static_cast<uint32_t>(v * v);
        }
        if (sample_count == 0U || sum < kCallActiveMeanSquare * sample_count) {
            return;
        }
        if (music_blocks < kMusicLevelBlocks) {
            music_blocks += 1U;
        }
        const double mean = static_cast<double>(sum) / static_cast<double>(sample_count);
        music_mean_square += (mean - music_mean_square) / music_blocks;
    }

    static std::string volumeText(const CarVolume& from, const CarVolume& to) {
        if (!from.known || !to.known) {
            return "unknown";
        }
        char buf[64];
        snprintf(buf, sizeof(buf), "%u -> %u of %u", from.value, to.value, to.max);
        return buf;
    }

    // One line per call: levels only, nothing about who or what.
    void logCallSummary(const StreamEntry* e) {
        CarVolume now[2];
        uint16_t route = 0U;
        {
            ScopedSyncLock lock(sync);
            now[0] = car_volume[0];
            now[1] = car_volume[1];
            route = routeForRole(outputRole(e));
        }
        const CallLevels& l = e->levels;
        const double per_sec = static_cast<double>(e->target_rate) * e->src_channels;
        const double active =
            l.active_samples > 0U ? static_cast<double>(l.active_samples) : 1.0;
        CARPLAY_LOG_INFO(kTag,
                         "call sound: type %d, %u Hz, %u ch -> ALSA %s (%u ch, route 0x%x), gain "
                         "%u dB (applied %.1f, %.1f..%.1f), played %.1f s (speech %.1f s); in peak "
                         "%.1f rms %.1f median %.0f dBFS, out peak %.1f rms %.1f median %.0f dBFS, "
                         "limited %llu samples (%.1f%%); music before rms %.1f dBFS; car volume "
                         "%s, other %s",
                         static_cast<int>(e->id.type), e->target_rate, e->src_channels,
                         e->device_name.c_str(), e->target_channels, static_cast<unsigned>(route),
                         e->role == kRoleCall ? 0U : std::min(config.call_gain_db, kMaxCallGainDb),
                         l.gain_sum_db / active, static_cast<double>(l.gain_min_db),
                         static_cast<double>(l.gain_max_db),
                         static_cast<double>(l.samples) / per_sec,
                         static_cast<double>(l.active_samples) / per_sec, dbfs(l.peak_in),
                         dbfs(rmsOf(l.sum_sq_in, l.active_samples)),
                         CallLevels::medianDb(l.bins_in), dbfs(l.peak_out),
                         dbfs(rmsOf(l.sum_sq_out, l.active_samples)),
                         CallLevels::medianDb(l.bins_out),
                         static_cast<unsigned long long>(l.limited_samples),
                         100.0 * static_cast<double>(l.limited_samples) / active,
                         dbfs(sqrt(music_mean_square)),
                         volumeText(e->volume_start[0], now[0]).c_str(),
                         volumeText(e->volume_start[1], now[1]).c_str());
    }

    void closeAndDeleteList(std::vector<StreamEntry*>& list) {
        for (size_t i = 0; i < list.size(); ++i) {
            StreamEntry* e = list[i];
            if (e->pcm != NULL) {
                api.snd_pcm_drop(e->pcm);
                api.snd_pcm_close(e->pcm);
                e->pcm = NULL;
                ScopedSyncLock lock(sync);
                stats.streams_closed += 1;
            }
            if (e->is_call) {
                logCallSummary(e);
            }
            delete e;
        }
        list.clear();
    }

    void closePcmList(std::vector<void*>& pcms) {
        for (size_t i = 0; i < pcms.size(); ++i) {
            void* pcm = pcms[i];
            if (pcm != NULL) {
                api.snd_pcm_drop(pcm);
                api.snd_pcm_close(pcm);
                ScopedSyncLock lock(sync);
                stats.streams_closed += 1;
            }
        }
        pcms.clear();
    }

    static void applyDuckGainToChunk(int16_t* samples,
                                     size_t frame_count,
                                     unsigned int channels,
                                     bool want_duck,
                                     int32_t target_duck_gain_q15,
                                     unsigned int sample_rate,
                                     uint32_t ramp_ms,
                                     StreamEntry& entry) {
        if (samples == NULL || frame_count == 0U || channels == 0U || entry.role != kRoleMedia) {
            return;
        }
        const int32_t desired_gain = want_duck ? target_duck_gain_q15 : kUnityGainQ15;

        if (ramp_ms == 0U || sample_rate == 0U) {
            entry.resetGain(desired_gain);
            applyGainQ15S16(samples, frame_count * channels, desired_gain);
            return;
        }

        const int32_t active_target =
            (entry.ramp_total_frames > 0U) ? entry.ramp_target_q15 : entry.duck_gain_cur_q15;
        if (desired_gain != active_target) {
            if (desired_gain == entry.duck_gain_cur_q15) {
                entry.resetGain(desired_gain);
            } else {
                uint64_t total = (static_cast<uint64_t>(sample_rate) * ramp_ms) / 1000ULL;
                if (total == 0ULL) {
                    total = 1ULL;
                }
                entry.ramp_start_q15 = entry.duck_gain_cur_q15;
                entry.ramp_target_q15 = desired_gain;
                entry.ramp_step = 0U;
                entry.ramp_total_frames = static_cast<size_t>(total);
            }
        }

        if (entry.ramp_total_frames == 0U) {
            applyGainQ15S16(samples, frame_count * channels, entry.duck_gain_cur_q15);
            return;
        }

        size_t f = 0U;
        while (f < frame_count && entry.ramp_total_frames > 0U) {
            entry.ramp_step += 1U;
            int32_t g = entry.ramp_target_q15;
            if (entry.ramp_step >= entry.ramp_total_frames) {
                entry.resetGain(entry.ramp_target_q15);
            } else {
                const int64_t diff =
                    static_cast<int64_t>(entry.ramp_target_q15) -
                    static_cast<int64_t>(entry.ramp_start_q15);
                g = entry.ramp_start_q15 +
                    static_cast<int32_t>((diff * static_cast<int64_t>(entry.ramp_step)) /
                                         static_cast<int64_t>(entry.ramp_total_frames));
                entry.duck_gain_cur_q15 = g;
            }
            applyGainQ15S16(samples + f * channels, channels, g);
            ++f;
        }

        if (f < frame_count) {
            applyGainQ15S16(samples + f * channels, (frame_count - f) * channels,
                            entry.duck_gain_cur_q15);
        }
    }

    // Starts the prebuffer clock of an open stream that holds PCM. Not before kOpen: the route
    // wait can take tens of seconds and must not use up the deadline.
    void startPrebufferClockLocked(StreamEntry* e, int64_t now) {
        if (e->prebuffering && e->state == kOpen && e->prebuffer_deadline_ms == 0 &&
            !e->ring.empty()) {
            e->prebuffer_deadline_ms =
                now + static_cast<int64_t>(config.media_prebuffer_ms) + kPrebufferDeadlineMarginMs;
        }
    }

    // `next_retry_ms` receives the earliest future retry_at_ms of a stream waiting for its route
    // or prebuffering (0 = none), so the worker can sleep until then.
    bool hasWorkLocked(int64_t now, int64_t& next_retry_ms) const {
        next_retry_ms = 0;
        if (quit || !closing_streams.empty() || !pending_close_pcms.empty() || release_all_routes) {
            return true;
        }
        for (size_t i = 0; i < active_streams.size(); ++i) {
            const StreamEntry* e = active_streams[i];
            if (e->closing) {
                continue;
            }
            if (e->state == kNeedOpen) {
                if (e->retry_at_ms == 0 || e->retry_at_ms <= now) {
                    return true;
                }
                if (next_retry_ms == 0 || e->retry_at_ms < next_retry_ms) {
                    next_retry_ms = e->retry_at_ms;
                }
                continue;
            }
            if (e->state == kOpen && !e->ring.empty()) {
                if (!e->prebuffering || e->ring.count >= e->prebuffer_samples) {
                    return true;
                }
                // Still filling: sleep until the prebuffer deadline (a new packet wakes us sooner).
                if (e->prebuffer_deadline_ms != 0) {
                    if (e->prebuffer_deadline_ms <= now) {
                        return true;
                    }
                    if (next_retry_ms == 0 || e->prebuffer_deadline_ms < next_retry_ms) {
                        next_retry_ms = e->prebuffer_deadline_ms;
                    }
                }
            }
        }
        return false;
    }

    void workerLoop() {
        std::vector<StreamEntry*> to_close;
        std::vector<void*> to_close_pcms;
        std::vector<int16_t> pop_buf;
        std::vector<int16_t> out_buf;
        // When the worker first saw each route granted (0 = not granted now): the main device is
        // opened route_settle_ms later.
        int64_t media_granted_ms = 0;
        int64_t alt_granted_ms = 0;
        int64_t call_granted_ms = 0;

        for (;;) {
            StreamEntry* to_open = NULL;
            std::string open_dev;
            unsigned int open_ch = 0;
            StreamRole open_role = kRoleMedia;
            unsigned int open_rate = 0;
            int64_t open_deadline_ms = 0;
            unsigned open_retries = 0U;
            bool open_wait_logged = false;

            std::vector<uint16_t> give_back;
            const char* give_back_why = "";

            StreamEntry* to_write = NULL;
            void* write_pcm = NULL;
            std::string write_dev;
            unsigned int write_src_ch = 0;
            unsigned int write_dst_ch = 0;
            unsigned int write_rate = 0;
            bool apply_duck = false;
            int32_t duck_gain = config.duck_gain_q15;
            uint32_t ramp_ms = config.duck_ramp_ms;
            size_t popped_frames = 0;

            {
                ScopedSyncLock lock(sync);
                int64_t now = monotonicMillis();
                for (;;) {
                    now = monotonicMillis();
                    int64_t next_retry = 0;
                    int64_t next_release = 0;
                    reconcileRoutesLocked(now, give_back, next_release);
                    if (!give_back.empty()) {
                        give_back_why = "no stream left on the role";
                        break;
                    }
                    if (hasWorkLocked(now, next_retry)) {
                        break;
                    }
                    int64_t due = next_retry;
                    if (next_release != 0 && (due == 0 || next_release < due)) {
                        due = next_release;
                    }
                    if (due == 0) {
                        sync.wait();
                    } else {
                        sync.waitMs(due > now ? static_cast<uint32_t>(due - now) : 1U);
                    }
                }

                // 1. Always drain closing streams & parked handles first so old ALSA handles close
                //    before any new handle on the same device is opened.
                if (!give_back.empty()) {
                    // Handled below, outside the lock.
                } else if (!closing_streams.empty() || !pending_close_pcms.empty()) {
                    to_close.swap(closing_streams);
                    to_close_pcms.swap(pending_close_pcms);
                } else if (quit) {
                    moveAllToClosingLocked();
                    to_close.swap(closing_streams);
                } else if (release_all_routes) {
                    // stopAll(): the handles are closed (step 1 ran first), now the routes.
                    release_all_routes = false;
                    collectAskedRoutesLocked(give_back);
                    give_back_why = "session ended";
                } else {
                    // 2. Open any stream waiting to be opened (and due, when waiting for a route).
                    for (size_t i = 0; i < active_streams.size(); ++i) {
                        StreamEntry* e = active_streams[i];
                        if (!e->closing && e->state == kNeedOpen &&
                            (e->retry_at_ms == 0 || e->retry_at_ms <= now)) {
                            e->state = kOpening;
                            to_open = e;
                            open_role = outputRole(e);
                            open_dev = e->device_name;
                            open_ch = e->target_channels;
                            open_rate = e->target_rate;
                            if (routeForRole(open_role) != 0U && e->route_deadline_ms == 0) {
                                e->route_deadline_ms =
                                    now + static_cast<int64_t>(config.route_open_retry_ms);
                            }
                            open_deadline_ms = e->route_deadline_ms;
                            open_retries = e->route_retries;
                            open_wait_logged = e->route_wait_logged;
                            break;
                        }
                    }

                    // 3. Otherwise round-robin across open streams with queued PCM frames.
                    if (to_open == NULL && !active_streams.empty()) {
                        const size_t n = active_streams.size();
                        if (rr_cursor >= n) {
                            rr_cursor = 0;
                        }
                        for (size_t off = 0; off < n; ++off) {
                            const size_t idx = (rr_cursor + off) % n;
                            StreamEntry* e = active_streams[idx];
                            if (e->prebuffering &&
                                (e->ring.count >= e->prebuffer_samples || e->closing ||
                                 (e->prebuffer_deadline_ms != 0 &&
                                  e->prebuffer_deadline_ms <= now))) {
                                e->prebuffering = false;
                            }
                            if (!e->closing && e->state == kOpen && e->pcm != NULL &&
                                !e->prebuffering && !e->ring.empty()) {
                                size_t chunk_frames = e->target_rate / 50U;
                                if (chunk_frames < 64U) {
                                    chunk_frames = 64U;
                                }
                                popped_frames =
                                    e->ring.popFrames(chunk_frames, e->src_channels, pop_buf);
                                if (popped_frames > 0) {
                                    to_write = e;
                                    write_pcm = e->pcm;
                                    write_dev = e->device_name;
                                    write_src_ch = e->src_channels;
                                    write_dst_ch = e->target_channels;
                                    write_rate = e->target_rate;
                                    apply_duck = (e->role == kRoleMedia) && isMediaDuckedLocked();
                                    rr_cursor = (idx + 1U) % n;
                                    break;
                                }
                            }
                        }
                    }
                }
            }

            if (!give_back.empty()) {
                releaseRoutes(give_back, give_back_why);
                continue;
            }

            if (!to_close.empty() || !to_close_pcms.empty()) {
                closeAndDeleteList(to_close);
                closePcmList(to_close_pcms);
                ScopedSyncLock lock(sync);
                if (quit && active_streams.empty() && closing_streams.empty() &&
                    pending_close_pcms.empty()) {
                    return;
                }
                continue;
            }

            {
                ScopedSyncLock lock(sync);
                if (quit && active_streams.empty() && closing_streams.empty() &&
                    pending_close_pcms.empty()) {
                    return;
                }
            }

            if (to_open != NULL) {
                void* pcm = NULL;
                int err = -1;
                // alpha.9: ask the car for the role's vMOST route before the first open.
                // #51: the device is not opened before the car has granted the route. Until then
                // another source may have it (`auxbt` on 01ch), and an open that fails makes the
                // car's alsa-lib remove the semaphore all of its dshare devices share: BMW's
                // player then aborts and the head unit restarts.
                const uint16_t route = routeForRole(open_role);
                bool route_wait = false;
                bool waits_for_car = false;  // no open in this pass
                int64_t wait_until_ms = 0;
                AudioRouteState route_state = kRouteIdle;
                if (route != 0U) {
                    if (open_retries == 0U && !open_wait_logged) {
                        CARPLAY_LOG_INFO(kTag, "audio route: %s stream needs vMOST route 0x%x before "
                                         "ALSA %s", roleName(open_role),
                                         static_cast<unsigned>(route), open_dev.c_str());
                    }
                    const bool fresh = !routes->isAsked(route);
                    routes->acquire(route);  // no-op while asked
                    if (open_role == kRoleMedia || (open_role == kRoleTelephony && fresh)) {
                        ScopedSyncLock lock(sync);
                        media_used_route = open_role == kRoleMedia;
                    }
                    route_state = routes->state(route);
                    const int64_t now_ms = monotonicMillis();
                    route_wait = now_ms < open_deadline_ms &&
                                 route_state != kRouteRefused && route_state != kRouteFailed;
                    const bool main_route = open_role != kRoleAlt && open_role != kRoleCall;
                    int64_t& granted_ms = main_route              ? media_granted_ms
                                          : open_role == kRoleAlt ? alt_granted_ms
                                                                  : call_granted_ms;
                    if (route_state != kRouteHeld) {
                        granted_ms = 0;
                    } else if (granted_ms == 0) {
                        granted_ms = now_ms;
                    }
                    // BMW's player has the main device only; nobody else plays on the others.
                    const int64_t settle_ms =
                        main_route ? static_cast<int64_t>(config.route_settle_ms) : 0;
                    if (route_wait && route_state != kRouteHeld) {
                        waits_for_car = true;
                        wait_until_ms = now_ms + kRoutePollMs;
                    } else if (route_wait && now_ms - granted_ms < settle_ms) {
                        waits_for_car = true;
                        wait_until_ms = granted_ms + settle_ms;
                    } else if (route_wait && open_role == kRoleCall &&
                               config.call_ready != NULL && !config.call_ready()) {
                        waits_for_car = true;
                        wait_until_ms = now_ms + kRoutePollMs;
                    }
                }
                // Visit 10: primary device, then the role's fallback chain; 2ch then 1ch.
                // Without the route the primary device is somebody else's: only the others.
                std::vector<std::string> candidates;
                if (route == 0U || route_state == kRouteHeld) {
                    candidates.push_back(open_dev);
                }
                const std::vector<std::string>* extra =
                    route_wait                ? NULL
                    : (open_role == kRoleMedia) ? &config.media_fallback_devices
                    : (open_role == kRoleAlt)   ? &config.alt_fallback_devices
                                                : NULL;
                if (extra != NULL) {
                    for (size_t c = 0; c < extra->size(); ++c) {
                        if ((*extra)[c] != open_dev && !(*extra)[c].empty()) {
                            candidates.push_back((*extra)[c]);
                        }
                    }
                }
                for (size_t c = 0; !waits_for_car && c < candidates.size() && pcm == NULL; ++c) {
                    const unsigned int tries = (open_ch == 2U) ? 2U : 1U;
                    for (unsigned int t = 0; t < tries && pcm == NULL; ++t) {
                        const unsigned int ch = (t == 0U) ? open_ch : 1U;
                        err = api.snd_pcm_open(&pcm, candidates[c].c_str(), alsa::kStreamPlayback,
                                               alsa::kOpenBlock);
                        const bool opened = err >= 0;
                        if (err >= 0) {
                            err = api.snd_pcm_set_params(pcm, alsa::kFormatS16Le,
                                                         alsa::kAccessRwInterleaved, ch, open_rate,
                                                         config.soft_resample, config.latency_us);
                            if (err < 0 && pcm != NULL) {
                                api.snd_pcm_close(pcm);
                                pcm = NULL;
                            }
                        } else {
                            pcm = NULL;
                        }
                        if (pcm != NULL) {
                            if (c > 0U || ch != open_ch) {
                                CARPLAY_LOG_WARN(kTag, "audio route: %s stream -> fallback ALSA %s "
                                                 "(%u ch, primary %s unavailable)",
                                                 roleName(open_role),
                                                 candidates[c].c_str(), ch, open_dev.c_str());
                            }
                            open_dev = candidates[c];
                            open_ch = ch;
                        } else if (route_wait && open_retries > 0U) {
                            CARPLAY_LOG_DEBUG(kTag, "audio route: open ALSA %s (%u Hz, %u ch) retry %u "
                                              "failed: %s", candidates[c].c_str(), open_rate, ch,
                                              open_retries, api.snd_strerror(err));
                        } else {
                            CARPLAY_LOG_WARN(kTag, "audio route: open ALSA %s (%u Hz, %u ch) failed: %s",
                                             candidates[c].c_str(), open_rate, ch,
                                             api.snd_strerror(err));
                        }
                        if (!opened) {
                            break;  // not ours to open: fewer channels change nothing about that
                        }
                    }
                }

                ScopedSyncLock lock(sync);
                if (to_open->closing || quit) {
                    if (pcm != NULL) {
                        stats.streams_opened += 1;
                        // Store on entry so the closing pass drops & closes it cleanly.
                        to_open->pcm = pcm;
                    }
                } else if (to_open->state != kOpening) {
                    // Parked (or parked and re-promoted) while snd_pcm_open was running.
                    if (pcm != NULL) {
                        stats.streams_opened += 1;
                        pending_close_pcms.push_back(pcm);
                    } else if (err < 0) {
                        stats.open_failures += 1;
                    }
                } else if (waits_for_car) {
                    // Nothing was opened. Looked at again shortly; a grant does not wake us.
                    to_open->state = kNeedOpen;
                    to_open->retry_at_ms = wait_until_ms;
                    if (!to_open->route_wait_logged) {
                        to_open->route_wait_logged = true;
                        CARPLAY_LOG_INFO(kTag, "audio route: ALSA %s stays closed until the car has "
                                         "granted vMOST route 0x%x (%s now)", open_dev.c_str(),
                                         static_cast<unsigned>(route),
                                         audioRouteStateName(route_state));
                    }
                } else if (candidates.empty()) {
                    CARPLAY_LOG_ERROR(kTag, "audio route: vMOST route 0x%x is %s: ALSA %s left "
                                      "alone, no other device for the %s stream",
                                      static_cast<unsigned>(route),
                                      audioRouteStateName(route_state), open_dev.c_str(),
                                      roleName(open_role));
                    stats.open_failures += 1;
                    if (to_open->on_alt) {
                        moveTelephonyLocked(to_open, false);
                    } else {
                        to_open->state = kFailed;
                        to_open->ring.clear();
                        promoteParkedOwnerLocked(to_open->device_name);
                    }
                } else if ((err < 0 || pcm == NULL) && route_wait) {
                    // The route is ours, the device not yet: retry the primary PCM (bounded by
                    // route_open_retry_ms, then the fallback chain runs once).
                    to_open->state = kNeedOpen;
                    to_open->route_retries += 1U;
                    const unsigned shift = to_open->route_retries < 3U ? to_open->route_retries - 1U : 2U;
                    to_open->retry_at_ms = monotonicMillis() + static_cast<int64_t>(250U << shift);
                    stats.route_open_retries += 1;
                    if (to_open->route_retries == 1U) {
                        CARPLAY_LOG_WARN(kTag, "audio route: ALSA %s busy (%s); retrying for up to %u ms "
                                         "while vMOST route 0x%x is %s", open_dev.c_str(),
                                         api.snd_strerror(err),
                                         static_cast<unsigned>(config.route_open_retry_ms),
                                         static_cast<unsigned>(route),
                                         audioRouteStateName(route_state));
                    }
                } else if ((err < 0 || pcm == NULL) && to_open->on_alt) {
                    stats.open_failures += 1;
                    moveTelephonyLocked(to_open, false);
                } else if (err < 0 || pcm == NULL) {
                    CARPLAY_LOG_ERROR(kTag, "cannot open ALSA playback %s (%u Hz, %u ch): %s",
                                      open_dev.c_str(), open_rate, open_ch, api.snd_strerror(err));
                    to_open->state = kFailed;
                    to_open->ring.clear();
                    stats.open_failures += 1;
                    promoteParkedOwnerLocked(to_open->device_name);
                } else {
                    to_open->pcm = pcm;
                    to_open->state = kOpen;
                    // A fresh open: drop any old deadline, then time from now if PCM is queued.
                    to_open->prebuffer_deadline_ms = 0;
                    startPrebufferClockLocked(to_open, monotonicMillis());
                    to_open->device_name = open_dev;
                    to_open->target_channels = open_ch;
                    stats.streams_opened += 1;
                    if (route != 0U) {
                        CARPLAY_LOG_INFO(kTag, "opened ALSA playback %s (%u Hz, %u ch) under vMOST "
                                         "route 0x%x (%s, %u retries)", open_dev.c_str(), open_rate,
                                         open_ch, static_cast<unsigned>(route),
                                         audioRouteStateName(route_state), open_retries);
                    } else {
                        CARPLAY_LOG_INFO(kTag, "opened ALSA playback %s (%u Hz, %u ch)",
                                         open_dev.c_str(), open_rate, open_ch);
                    }
                }
                continue;
            }

            if (to_write != NULL && popped_frames > 0) {
                if (to_write->is_call) {
                    to_write->call_gain.process(&pop_buf[0], popped_frames * write_src_ch,
                                                to_write->levels);
                } else if (to_write->is_music) {
                    measureMusic(&pop_buf[0], popped_frames * write_src_ch);
                }
                const size_t out_frames = adaptChannelsS16(
                    &pop_buf[0], popped_frames, write_src_ch, write_dst_ch, out_buf);
                if (out_frames > 0) {
                    applyDuckGainToChunk(&out_buf[0], out_frames, write_dst_ch, apply_duck,
                                         duck_gain, write_rate, ramp_ms, *to_write);
                }

                size_t written_frames = 0;
                uint64_t chunk_written = 0;
                uint64_t chunk_recoveries = 0;
                bool fatal = false;
                int zero_writes = 0;

                while (written_frames < out_frames) {
                    {
                        ScopedSyncLock lock(sync);
                        if (to_write->closing || to_write->state != kOpen ||
                            to_write->pcm != write_pcm || quit) {
                            break;
                        }
                    }
                    const int16_t* ptr = &out_buf[written_frames * write_dst_ch];
                    const unsigned long rem =
                        static_cast<unsigned long>(out_frames - written_frames);
                    const long n = api.snd_pcm_writei(write_pcm, ptr, rem);
                    if (n > 0) {
                        written_frames += static_cast<size_t>(n);
                        chunk_written += static_cast<uint64_t>(n);
                        zero_writes = 0;
                        continue;
                    }
                    if (n == 0) {
                        if (++zero_writes > 8) {
                            fatal = true;
                            break;
                        }
                        continue;
                    }
                    const int err = static_cast<int>(n);
                    const int rec = api.snd_pcm_recover(write_pcm, err, 1);
                    if (rec < 0) {
                        CARPLAY_LOG_ERROR(kTag, "ALSA write/recover failed on %s: %s",
                                          write_dev.c_str(), api.snd_strerror(rec));
                        fatal = true;
                        break;
                    }
                    chunk_recoveries += 1;
                }

                void* drop_pcm = NULL;
                {
                    ScopedSyncLock lock(sync);
                    stats.frames_written += chunk_written;
                    stats.underrun_recoveries += chunk_recoveries;
                    if (fatal) {
                        stats.write_errors += 1;
                        if (!to_write->closing && to_write->pcm == write_pcm) {
                            drop_pcm = to_write->pcm;
                            to_write->pcm = NULL;
                            to_write->state = kFailed;
                            to_write->ring.clear();
                            promoteParkedOwnerLocked(to_write->device_name);
                        }
                    }
                }
                if (drop_pcm != NULL) {
                    api.snd_pcm_drop(drop_pcm);
                    api.snd_pcm_close(drop_pcm);
                    ScopedSyncLock lock(sync);
                    stats.streams_closed += 1;
                }
            }
        }
    }
};

EvoAudioSink::EvoAudioSink(const EvoAudioConfig& config)
    : config_(config), impl_(new Impl(config)) {}

EvoAudioSink::EvoAudioSink(const AlsaApi& api, const EvoAudioConfig& config)
    : config_(config), impl_(new Impl(config)) {
    impl_->api = api;
    impl_->has_injected_api = true;
}

EvoAudioSink::~EvoAudioSink() {
    stop();
    delete impl_;
    impl_ = NULL;
}

void EvoAudioSink::setRouteManager(AudioRouteManager* routes,
                                   uint16_t media_route,
                                   uint16_t alt_route) {
    ScopedSyncLock lock(impl_->sync);
    impl_->routes = routes;
    impl_->media_route = routes != NULL ? media_route : 0U;
    impl_->alt_route = routes != NULL ? alt_route : 0U;
}

void EvoAudioSink::setCallRoute(uint16_t route) {
    ScopedSyncLock lock(impl_->sync);
    impl_->call_route = route;
}

void EvoAudioSink::setTelephonyOnMediaRoute(bool on) {
    ScopedSyncLock lock(impl_->sync);
    impl_->telephony_on_media_route = on;
}

void EvoAudioSink::onRouteTaken(uint16_t route) {
    ScopedSyncLock lock(impl_->sync);
    if (route != 0U && route == impl_->media_route) {
        impl_->media_route_paused = false;
    }
    for (size_t i = 0; i < impl_->active_streams.size(); ++i) {
        Impl::StreamEntry* e = impl_->active_streams[i];
        if (route == 0U || e->closing || e->state == Impl::kFailed ||
            impl_->routeForRole(Impl::outputRole(e)) != route) {
            continue;
        }
        if (e->on_alt) {
            impl_->moveTelephonyLocked(e, false);
            continue;
        }
        e->taken = true;
        if (e->state == Impl::kParked) {
            continue;
        }
        if (e->pcm != NULL) {
            impl_->pending_close_pcms.push_back(e->pcm);
            e->pcm = NULL;
        }
        e->ring.clear();
        e->state = Impl::kTaken;
        e->last_loud_ms = monotonicMillis();
    }
    impl_->sync.signal();
}

void EvoAudioSink::onRouteBack(uint16_t route) {
    ScopedSyncLock lock(impl_->sync);
    for (size_t i = 0; i < impl_->active_streams.size(); ++i) {
        Impl::StreamEntry* e = impl_->active_streams[i];
        if (e->closing || !e->taken ||
            impl_->routeForRole(Impl::outputRole(e)) != route) {
            continue;
        }
        if (e->state == Impl::kTaken) {
            impl_->reopenTakenLocked(e);
            if (Impl::outputRole(e) != kRoleAlt) {
                // #51: BMW's player closes the device around now, not before.
                e->retry_at_ms =
                    monotonicMillis() + static_cast<int64_t>(impl_->config.route_settle_ms);
            }
        }
        e->taken = false;
    }
    impl_->sync.signal();
}

void EvoAudioSink::onRoutePaused(uint16_t route) {
    ScopedSyncLock lock(impl_->sync);
    CARPLAY_LOG_INFO(kTag, "audio route: the car paused vMOST route 0x%x",
                     static_cast<unsigned>(route));
    if (route == 0U || route != impl_->media_route) {
        return;
    }
    impl_->media_route_paused = true;
    if (!impl_->telephonyCanUseAltLocked()) {
        return;
    }
    for (size_t i = 0; i < impl_->active_streams.size(); ++i) {
        Impl::StreamEntry* e = impl_->active_streams[i];
        if (!e->closing && e->role == kRoleTelephony && !e->on_alt && !e->alt_refused &&
            e->state != Impl::kFailed && e->state != Impl::kParked) {
            impl_->moveTelephonyLocked(e, true);
            impl_->sync.signal();
            break;  // one stream at a time owns the main PCM
        }
    }
}

void EvoAudioSink::onRouteResumed(uint16_t route) {
    ScopedSyncLock lock(impl_->sync);
    CARPLAY_LOG_INFO(kTag, "audio route: the car resumed vMOST route 0x%x",
                     static_cast<unsigned>(route));
    if (route != 0U && route == impl_->media_route) {
        impl_->media_route_paused = false;  // a call on the alt route ends there
    }
}

void EvoAudioSink::noteCarVolume(bool main, unsigned value, unsigned max) {
    ScopedSyncLock lock(impl_->sync);
    Impl::CarVolume& v = impl_->car_volume[main ? 0 : 1];
    v.known = true;
    v.value = value;
    v.max = max;
}

void EvoAudioSink::setAlsaApi(const AlsaApi& api) {
    ScopedSyncLock lock(impl_->sync);
    impl_->api = api;
    impl_->has_injected_api = true;
}

bool EvoAudioSink::start() { return impl_->start(); }

void EvoAudioSink::stop() { impl_->stop(); }

bool EvoAudioSink::running() const {
    ScopedSyncLock lock(impl_->sync);
    return impl_->started;
}

void EvoAudioSink::onAudioStarted(const AudioStreamId& id,
                                  const audio::AudioFormat& format,
                                  uint32_t /*first_sample*/) {
    ScopedSyncLock lock(impl_->sync);
    if (!impl_->started || impl_->quit) {
        return;
    }
    if (impl_->createStreamLocked(id, format) != NULL) {
        impl_->sync.signal();
    }
}

void EvoAudioSink::onAudioPcm(const AudioStreamId& id,
                              const audio::AudioFormat& format,
                              const int16_t* samples,
                              size_t sample_count,
                              uint16_t /*sequence*/,
                              uint32_t /*rtp_timestamp*/) {
    if (samples == NULL || sample_count == 0 || format.channels == 0) {
        return;
    }
    const size_t frame_count = sample_count / format.channels;
    if (frame_count == 0) {
        return;
    }

    ScopedSyncLock lock(impl_->sync);
    if (!impl_->started || impl_->quit) {
        return;
    }
    Impl::StreamEntry* e = impl_->findActiveLocked(id);
    if (e != NULL && e->state == Impl::kParked) {
        // Parked streams discard incoming PCM and never trigger reopen or ownership changes.
        impl_->stats.parked_frames_discarded += static_cast<uint64_t>(frame_count);
        return;
    }
    // A format change without a fresh onAudioStarted must reopen the stream:
    // pushFrames() sizes its copy from the entry's channel count, not `format`.
    if (e == NULL || e->src_channels != format.channels || e->target_rate != format.sample_rate) {
        e = impl_->createStreamLocked(id, format);
        if (e == NULL) {
            return;
        }
    }
    if (e->state == Impl::kFailed) {
        return;
    }
    if (e->on_alt && e->state == Impl::kOpen) {
        // The PCM opens before the car has answered; without its route nobody hears it.
        const AudioRouteState st = impl_->routes->state(impl_->alt_route);
        if (st == kRouteRefused || st == kRouteFailed) {
            impl_->moveTelephonyLocked(e, false);
        }
    }
    if (e->state == Impl::kTaken) {
        // The driver chose another source. Only sound after a pause means "play CarPlay again".
        bool loud = false;
        for (size_t i = 0; i < sample_count && !loud; ++i) {
            loud = samples[i] > 8 || samples[i] < -8;
        }
        const int64_t now = monotonicMillis();
        const bool resumed = loud && now - e->last_loud_ms >= kTakenPauseMs;
        if (loud) {
            e->last_loud_ms = now;
        }
        if (!resumed) {
            return;
        }
        impl_->reopenTakenLocked(e);
    }
    const size_t dropped = e->ring.pushFrames(samples, frame_count, e->src_channels);
    impl_->stats.overrun_frames += static_cast<uint64_t>(dropped);
    impl_->startPrebufferClockLocked(e, monotonicMillis());
    impl_->sync.signal();
}

void EvoAudioSink::onAudioPacketLost(const AudioStreamId& id,
                                     const audio::AudioFormat& format,
                                     uint16_t /*lost_sequence*/) {
    ScopedSyncLock lock(impl_->sync);
    impl_->stats.packet_loss_events += 1;
    if (!impl_->started || impl_->quit || !impl_->config.conceal_packet_loss) {
        return;
    }
    if (format.channels == 0 || format.sample_rate == 0) {
        return;
    }
    Impl::StreamEntry* e = impl_->findActiveLocked(id);
    if (e == NULL || e->state == Impl::kFailed || e->state == Impl::kParked ||
        e->state == Impl::kTaken) {
        return;
    }
    size_t conceal_frames = format.sample_rate / 50U;
    if (conceal_frames == 0) {
        conceal_frames = 1U;
    }
    std::vector<int16_t> zeros(conceal_frames * e->src_channels, 0);
    const size_t dropped = e->ring.pushFrames(&zeros[0], conceal_frames, e->src_channels);
    impl_->stats.overrun_frames += static_cast<uint64_t>(dropped);
    impl_->sync.signal();
}

void EvoAudioSink::onAudioStopped(const AudioStreamId& id) {
    ScopedSyncLock lock(impl_->sync);
    for (size_t i = 0; i < impl_->active_streams.size(); ++i) {
        if (impl_->active_streams[i]->id == id) {
            const std::string dev = impl_->active_streams[i]->device_name;
            impl_->retireActiveByIndexLocked(i);
            impl_->promoteParkedOwnerLocked(dev);
            impl_->sync.signal();
            break;
        }
    }
}

void EvoAudioSink::onAudioDuck(bool ducked) { setDucked(ducked); }

void EvoAudioSink::setDucked(bool ducked) {
    ScopedSyncLock lock(impl_->sync);
    impl_->ducked = ducked;
}

bool EvoAudioSink::isDucked() const {
    ScopedSyncLock lock(impl_->sync);
    return impl_->isMediaDuckedLocked();
}

void EvoAudioSink::stopAll() {
    ScopedSyncLock lock(impl_->sync);
    if (!impl_->active_streams.empty()) {
        impl_->moveAllToClosingLocked();
        impl_->sync.signal();
    }
    if (impl_->routes != NULL && impl_->started && !impl_->quit) {
        impl_->release_all_routes = true;
        impl_->sync.signal();
    }
}

EvoAudioSink::Stats EvoAudioSink::stats() const {
    ScopedSyncLock lock(impl_->sync);
    Stats copy = impl_->stats;
    copy.active_streams = impl_->active_streams.size();
    size_t parked = 0U;
    for (size_t i = 0; i < impl_->active_streams.size(); ++i) {
        if (impl_->active_streams[i]->state == Impl::kParked) {
            ++parked;
        }
    }
    copy.parked_streams = parked;
    return copy;
}

}  // namespace platform
}  // namespace carplay
