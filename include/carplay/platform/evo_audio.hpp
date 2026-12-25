#ifndef CARPLAY_PLATFORM_EVO_AUDIO_HPP
#define CARPLAY_PLATFORM_EVO_AUDIO_HPP

// BMW HU_ENTRYNAV2 ALSA audio playback sinks and runtime libasound.so.2 loader.
//
// Zero link-time dependency on libasound: AlsaLoader resolves libasound.so.2 entry points at
// runtime via dlopen/dlsym (using memcpy for pedantic ISO C++ safety). Tests can inject a custom
// AlsaApi struct directly.
//
// Non-blocking reactor seam:
//   * onAudioStarted / onAudioPcm / onAudioPacketLost / onAudioStopped / onAudioDuck never block
//     on ALSA I/O. PCM frames are copied into a bounded per-stream ring buffer and consumed by a
//     dedicated playback worker thread.
//   * Target ALSA devices (/etc/asound.conf):
//       - stream.type == 101                                       -> "carplay_alt" (1ch mono)
//       - audio_type == "telephony" or "speechrecognition"         -> "tel_out1" (1ch mono)
//       - otherwise (100/102 "media", "default", "alert", ...)     -> "entertainment" (2ch stereo)
//   * Device-level exclusivity & ownership:
//       - Target dshare PCMs fail a second concurrent open with -EBUSY, so EvoAudioSink enforces
//         at most one open (or opening) ALSA handle per device name, always closing the previous
//         handle before opening the next.
//       - When a stream starts on a device that already has an owner, the most recently started
//         stream becomes the owner and the previous owner is parked (its ALSA handle is closed,
//         queued PCM is cleared, incoming PCM is discarded and counted in
//         Stats::parked_frames_discarded, and the stream is neither destroyed nor marked failed).
//       - Ownership changes happen only on stream start (including the first implicit start of an
//         unknown AudioStreamId via onAudioPcm) and stream stop/failure events, never because PCM
//         arrived for an already-known parked stream.
//       - When the owner stops (onAudioStopped), is replaced by a format change of the same ID, or
//         fails, the most recently started parked stream on that device (if any) resumes as owner
//         and reopens with its own format and fresh audio (stale queued PCM is not replayed).
//       - Software mixing of multiple streams into a single ALSA handle is out of scope and is
//         not implemented.
//   * Stereo -> mono downmix ((L + R) / 2) and mono -> stereo upmix are applied automatically when
//     a stream's source channel count differs from the target ALSA channel count.
//   * Ducking attenuates main media ("entertainment") streams with a configurable linear per-frame
//     Q15 gain ramp while leaving "carplay_alt" and "tel_out1" at full unity volume. A parked
//     "carplay_alt" stream is inaudible and does not count as active for duck_on_alt_stream.
//   * Call gain: in "Car speakers" mode calls share the car's entertainment volume with music, but
//     speech is usually much quieter than mastered music. call_gain_db raises audio_type
//     "telephony" only (not Siri, prompts or music): level control, speech filter and soft
//     limiter (CallGain). Every call logs one level summary.
//   * With call_device (menu "BMW call microphone") a call is played into BMW's hands-free
//     processing instead, unchanged and under its own route 0x317, as BMW's own CarPlay does. Only
//     then does the processing know the caller's voice and can take it out of the microphone.

#include <stddef.h>
#include <stdint.h>

#include <string>
#include <vector>

#include "carplay/audio_rtp.hpp"
#include "carplay/platform/audio_route.hpp"
#include "carplay/platform/media_engine.hpp"

namespace carplay {
namespace platform {

// ALSA ABI constants (from <alsa/asoundlib.h>).
namespace alsa {
static const int kStreamPlayback = 0;       // SND_PCM_STREAM_PLAYBACK
static const int kStreamCapture = 1;        // SND_PCM_STREAM_CAPTURE
static const int kFormatS16Le = 2;          // SND_PCM_FORMAT_S16_LE
static const int kAccessRwInterleaved = 3;  // SND_PCM_ACCESS_RW_INTERLEAVED
static const int kOpenBlock = 0;            // blocking mode
}  // namespace alsa

/// Function table for libasound.so.2 symbols resolved at runtime (or mocked in unit tests).
struct AlsaApi {
    typedef int (*OpenFn)(void** pcm, const char* name, int stream, int mode);
    typedef int (*SetParamsFn)(void* pcm,
                               int format,
                               int access,
                               unsigned int channels,
                               unsigned int rate,
                               int soft_resample,
                               unsigned int latency_us);
    typedef long (*WriteiFn)(void* pcm, const void* buffer, unsigned long size);
    typedef long (*ReadiFn)(void* pcm, void* buffer, unsigned long size);
    typedef int (*RecoverFn)(void* pcm, int err, int silent);
    typedef int (*PrepareFn)(void* pcm);
    typedef int (*DropFn)(void* pcm);
    typedef int (*DrainFn)(void* pcm);
    typedef int (*CloseFn)(void* pcm);
    typedef const char* (*StrerrorFn)(int errnum);

    OpenFn snd_pcm_open;
    SetParamsFn snd_pcm_set_params;
    WriteiFn snd_pcm_writei;
    ReadiFn snd_pcm_readi;
    RecoverFn snd_pcm_recover;
    PrepareFn snd_pcm_prepare;
    DropFn snd_pcm_drop;
    DrainFn snd_pcm_drain;
    CloseFn snd_pcm_close;
    StrerrorFn snd_strerror;

    AlsaApi();

    bool isCompletePlayback() const;
    bool isCompleteCapture() const;
    bool isComplete() const;
};

/// Loads libasound.so.2 at runtime via dlopen/dlsym (no-op stub returning false on _WIN32).
class AlsaLoader {
public:
    static const char* const kDefaultLibrary;  // "libasound.so.2"

    AlsaLoader();
    ~AlsaLoader();

    bool load(const char* library_path = kDefaultLibrary, std::string* error_out = NULL);
    void unload();

    bool loaded() const { return loaded_; }
    const AlsaApi& api() const { return api_; }
    const std::string& lastError() const { return last_error_; }

private:
    AlsaLoader(const AlsaLoader&) = delete;
    AlsaLoader& operator=(const AlsaLoader&) = delete;

    void* lib_;
    AlsaApi api_;
    bool loaded_;
    std::string last_error_;
};

/// Configuration for ALSA playback routing, channel adaptation, buffering, and ducking.
struct EvoAudioConfig {
    std::string media_device;      // default "entertainment"
    std::string alt_device;        // default "carplay_alt"
    std::string telephony_device;  // default "tel_out1"

    /// Target ALSA channel count per role (0 = match incoming stream format.channels).
    unsigned int media_channels;      // default 2
    unsigned int alt_channels;        // default 1
    unsigned int telephony_channels;  // default 1

    unsigned int latency_us;          // default 100000 (100 ms)
    int soft_resample;                // default 1
    uint32_t max_queue_ms;            // default 500 ms bounded queue per stream
    uint32_t media_prebuffer_ms;      // default 0 ms (500 ms in Car speakers mode to absorb jitter)
    int32_t duck_gain_q15;            // default 8192 (~0.25, -12 dB; 32768 = unity)
    bool duck_on_alt_stream;          // default false: auto-duck media when alt stream is active owner
    uint32_t duck_ramp_ms;            // default 15 ms linear per-frame Q15 ramp on duck change (0 = instant)
    bool conceal_packet_loss;         // default false: queue 20 ms silence on onAudioPacketLost
    /// Gain for audio_type "telephony", 0..kMaxCallGainDb dB (clamped). Default 0 = samples
    /// untouched; carplayd sets it from `call_gain_db` in "Car speakers" mode only.
    unsigned int call_gain_db;
    /// PCM into BMW's hands-free processing for calls; empty (default) = calls use
    /// telephony_device. Opened once `call_ready` (any thread; NULL = always) says that the
    /// processing runs: it does not start while somebody uses its devices.
    std::string call_device;
    bool (*call_ready)();

    /// Visit 10: devices tried in order after `media_device` / `alt_device` fails to open
    /// (conf `audio_main_pcm` / `audio_alt_pcm`, comma lists whose first entry is the primary).
    /// Each candidate is opened with the role's channel count and, if that fails for 2 channels,
    /// again with 1 channel (mono dshare slots such as "7ch"). Every attempt is logged.
    /// alpha.9: the default is "plug:7ch" - /etc/asound.conf defines pcm.7ch as a bare dshare
    /// (S32_LE, 8 ch) without a plug wrapper, so bare "7ch" fails S16_LE set_params (Visit 10).
    std::vector<std::string> media_fallback_devices;  // default {"plug:7ch"} (unused dshare slot)
    std::vector<std::string> alt_fallback_devices;    // default empty

    /// alpha.9 vMOST ConnectionMaster audio routes (see audio_route.hpp and
    /// EvoAudioSink::setRouteManager()).
    /// A role's primary PCM is opened once its route is granted, and then retried (250 ms doubling
    /// to 1 s) while it is still busy. This long after the first look the fallback chain is tried
    /// instead; without the route the primary PCM is not part of it.
    uint32_t route_open_retry_ms;     // default 6000
    /// #51: a device with a route is not opened before the car has granted the route (an open
    /// that fails makes the car's alsa-lib remove the semaphore BMW's player shares with us).
    /// The main device is opened this long after the grant, and after the car gave the source
    /// back: BMW's player closes it around that moment. A guess until it is measured in a car.
    uint32_t route_settle_ms;         // default 200
    /// The alt route is given back this long after the last alt stream stops (prompts come in
    /// bursts). The media route is kept for the AirPlay session unless media_route_hold_ms > 0.
    uint32_t alt_route_hold_ms;       // default 2000
    uint32_t media_route_hold_ms;     // default 0 = keep until session end / stop

    EvoAudioConfig();
};

/// Selects the target ALSA PCM device name for a CarPlay audio stream.
std::string selectAlsaDevice(const AudioStreamId& id, const EvoAudioConfig& cfg);

/// Selects the target ALSA channel count for a CarPlay audio stream.
unsigned int selectAlsaChannels(const AudioStreamId& id,
                                const audio::AudioFormat& format,
                                const EvoAudioConfig& cfg);

/// Converts interleaved int16 PCM between mono and stereo (or copies when channel counts match).
/// Stereo -> mono uses (L + R) / 2; mono -> stereo duplicates M -> (M, M).
/// Returns number of frames written to `out`.
size_t adaptChannelsS16(const int16_t* samples,
                        size_t frame_count,
                        unsigned int src_channels,
                        unsigned int dst_channels,
                        std::vector<int16_t>& out);

/// Applies Q15 gain (32768 == 1.0) in-place with int16 saturation.
void applyGainQ15S16(int16_t* samples, size_t sample_count, int32_t gain_q15);

static const unsigned int kMaxCallGainDb = 15U;
/// The call limiter never exceeds this (-1 dBFS).
static const int32_t kCallLimitCeiling = 29204;
/// Speech between these input levels (RMS, dBFS) gets exactly call_gain_db; quieter speech gets
/// up to kCallExtraGainDb more, louder speech gets less.
static const float kCallNominalLowDb = -18.0f;
static const float kCallNominalHighDb = -15.0f;
static const float kCallExtraGainDb = 9.0f;

/// Level counters of one call. The sums cover only blocks above about -50 dBFS, so that the pauses
/// in a conversation do not pull the RMS down.
struct CallLevels {
    static const unsigned kBins = 25U;  // 2 dB each, from -50 dBFS up

    int32_t peak_in;
    int32_t peak_out;
    uint64_t sum_sq_in;
    uint64_t sum_sq_out;
    uint64_t samples;          // all samples seen
    uint64_t active_samples;   // counted in the sums
    uint64_t limited_samples;  // turned down by the limiter by more than 1 dB
    uint64_t bins_in[kBins];   // active samples per block level
    uint64_t bins_out[kBins];
    float gain_min_db;         // of the active blocks
    float gain_max_db;
    double gain_sum_db;        // weighted with the samples

    CallLevels();
    /// Adds the totals of one block.
    void addBlock(uint64_t sum_in, uint64_t sum_out, size_t sample_count, float gain_db);
    /// Level that half of the active blocks exceed (dBFS, 2 dB steps); a ringing tone or a few
    /// loud words move the RMS but not this. -99 = no active block.
    static double medianDb(const uint64_t* bins);
};

/// Gain of one call: speech filter, automatic level control and limiter, in place. The limiter sees
/// each peak 5 ms ahead and turns the volume down smoothly around it, which delays the call by
/// 6 ms. (Bending the peaks themselves instead distorted a quarter of the speech audibly.) The level control follows the speech only: in a pause the gain stays where it is,
/// so the noise between the words is not pumped up. It moves slowly (at most 15 dB/s up), which
/// also keeps the echo path steady for the phone's echo canceller.
class CallGain {
public:
    /// gain_db is clamped to kMaxCallGainDb; 0 leaves the samples bit-exact.
    CallGain(unsigned int gain_db, unsigned int sample_rate, unsigned int channels);
    /// Processes one interleaved block and adds it to `levels`.
    void process(int16_t* samples, size_t sample_count, CallLevels& levels);

private:
    struct Biquad {
        float b0, b1, b2, a1, a2;
    };
    static const size_t kLimitAhead = 5U;                     // blocks of 1 ms
    static const size_t kLimitSlots = kLimitAhead + 1U;
    static const size_t kLimitMaxBlock = 2U * 48U;            // samples

    void updateGain();
    void updateLimiter();

    const float base_db_;
    const unsigned int channels_;
    const size_t slice_samples_;  // 5 ms
    Biquad filter_[2];            // high-pass, presence shelf
    float state_[2][2][2];        // channel, filter, delay
    float attack_;
    float release_;
    float level_;                 // mean square of the speech, full scale = 1
    float floor_;                 // mean square of the background
    float gain_db_;
    float gain_;
    float gain_step_;             // per sample until the end of the slice
    float slice_sum_;
    size_t slice_pos_;

    const size_t limit_block_;       // samples in 1 ms
    const float limit_release_;
    float delay_[kLimitSlots][kLimitMaxBlock];
    float limit_bound_[kLimitSlots];  // highest gain at the next block borders, oldest first
    float limit_peak_;               // of the block being filled
    float limit_gain_;
    float limit_step_;               // per sample until the end of the block
    float limit_next_;               // gain at the end of the block being played
    size_t limit_slot_;
    size_t limit_pos_;
};

/// Non-blocking ALSA playback sink managing concurrent CarPlay audio streams on a worker thread.
class EvoAudioSink {
public:
    struct Stats {
        uint64_t streams_opened;
        uint64_t streams_closed;
        uint64_t open_failures;
        uint64_t frames_written;
        uint64_t overrun_frames;
        uint64_t underrun_recoveries;
        uint64_t write_errors;
        uint64_t packet_loss_events;
        uint64_t parked_frames_discarded;
        uint64_t route_open_retries;  // primary PCM re-opens while a vMOST route was being built
        uint64_t route_releases;      // RemoveHighSyncConnection requests issued by the sink
        size_t active_streams;
        size_t parked_streams;

        Stats()
            : streams_opened(0),
              streams_closed(0),
              open_failures(0),
              frames_written(0),
              overrun_frames(0),
              underrun_recoveries(0),
              write_errors(0),
              packet_loss_events(0),
              parked_frames_discarded(0),
              route_open_retries(0),
              route_releases(0),
              active_streams(0),
              parked_streams(0) {}
    };

    explicit EvoAudioSink(const EvoAudioConfig& config = EvoAudioConfig());
    EvoAudioSink(const AlsaApi& api, const EvoAudioConfig& config = EvoAudioConfig());
    ~EvoAudioSink();

    /// Injects a custom AlsaApi (must be called before start()).
    void setAlsaApi(const AlsaApi& api);
    /// alpha.9: attaches the vMOST route manager (non-owning, before start(); NULL = no routes)
    /// with the route per role (0 = none; the daemon uses 0x315 for media on "entertainment" and
    /// 0x31A for alt on "carplay_alt"). Before a media/alt stream's PCM is opened its route is
    /// acquired; routes are released when the role goes idle (alt: after alt_route_hold_ms), on
    /// stopAll() (session end) and on stop().
    void setRouteManager(AudioRouteManager* routes, uint16_t media_route, uint16_t alt_route);

    /// The route of `call_device` (0 = none).
    void setCallRoute(uint16_t route);
    /// Telephony (calls, Siri) also uses the media route: it plays on the media device.
    void setTelephonyOnMediaRoute(bool on);
    /// The car switched `route` to another source (the driver chose the radio): the PCM is closed
    /// so that source can use the output. CarPlay takes it back when a new stream starts, when
    /// sound starts again after a pause, or on onRouteBack().
    void onRouteTaken(uint16_t route);
    void onRouteBack(uint16_t route);
    /// The car paused `route` without taking it away: for a call it opens its own telephone
    /// connection and everything on the main source is silent, also when the iPhone sends the call
    /// to CarPlay. The call then goes over the alt route (prompts) until it ends; when the car
    /// refuses that one, it stays on the main route as before.
    void onRoutePaused(uint16_t route);
    void onRouteResumed(uint16_t route);
    /// Car volume as reported by AudioMaster, only for the per-call log line. `main` = the
    /// entertainment volume (min == 0), otherwise the car's other volume slot.
    void noteCarVolume(bool main, unsigned value, unsigned max);

    /// Starts the playback worker thread. If no AlsaApi was injected, loads libasound.so.2.
    /// Returns false if libasound symbols are unavailable or thread creation fails.
    bool start();
    /// Stops all streams, joins the worker thread, and releases ALSA handles.
    void stop();
    bool running() const;

    /// MediaSink-compatible audio lifecycle (non-blocking; safe to call from the reactor thread).
    void onAudioStarted(const AudioStreamId& id,
                        const audio::AudioFormat& format,
                        uint32_t first_sample);
    void onAudioPcm(const AudioStreamId& id,
                    const audio::AudioFormat& format,
                    const int16_t* samples,
                    size_t sample_count,
                    uint16_t sequence,
                    uint32_t rtp_timestamp);
    void onAudioPacketLost(const AudioStreamId& id,
                           const audio::AudioFormat& format,
                           uint16_t lost_sequence);
    void onAudioStopped(const AudioStreamId& id);
    void onAudioDuck(bool ducked);

    void setDucked(bool ducked);
    bool isDucked() const;

    /// Closes all active streams without stopping the worker thread, then gives back every
    /// vMOST route the sink asked for (after the ALSA handles are closed).
    void stopAll();

    Stats stats() const;
    const EvoAudioConfig& config() const { return config_; }

private:
    EvoAudioSink(const EvoAudioSink&) = delete;
    EvoAudioSink& operator=(const EvoAudioSink&) = delete;

    struct Impl;
    EvoAudioConfig config_;
    Impl* impl_;
};

typedef EvoAudioSink EvoAudioRouter;

}  // namespace platform
}  // namespace carplay

#endif  // CARPLAY_PLATFORM_EVO_AUDIO_HPP
