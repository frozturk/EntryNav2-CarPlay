#ifndef CARPLAY_PLATFORM_AUDIO_SOURCE_HELPER_HPP
#define CARPLAY_PLATFORM_AUDIO_SOURCE_HELPER_HPP

// CarPlay sound through the car's own speakers without the CarPlay FSC (menu "Car speakers").
//
// The ConnectionMaster only connects CarPlay's routes while somebody is registered as their source
// (24.70, see carplay_audio_source.hpp). libvmostclient keeps one connection per process, so a
// helper process `carplayd --audio-source <fd>` owns the registration for as long as carplayd runs
// and also makes the route requests. It ends, and vmostd drops the registration, when its socket
// closes. Confirmed on two cars without the FSC with speaker-test (issue #13).
//
// When 24.70 cannot be registered (BMW's own CarPlay owns it on cars with the FSC), requests go
// through the one-shot helper of audio_route.hpp, as before.

#include <stddef.h>
#include <stdint.h>

#include <string>
#include <vector>

#include "carplay/platform/audio_route.hpp"

namespace carplay {
namespace platform {

namespace audio_source {

static const char* const kHelperFlag = "--audio-source";
// Second argument: also be the source of calls (50.04), for 0x317.
static const char* const kCallSourceArg = "calls";
// carplayd -> helper: [verb][route u16 BE].
static const uint8_t kMsgBuild = 'B';
static const uint8_t kMsgRemove = 'R';
// Helper -> carplayd, first byte.
static const uint8_t kMsgReady = 'G';   // registered
static const uint8_t kMsgNoSource = 'N';  // cannot be the source; the helper ends
static const uint8_t kMsgAnswer = 'A';  // + AudioRouteResult
static const uint8_t kMsgTaken = 'T';   // + route u16: iDrive switched to another source
static const uint8_t kMsgBack = 'K';    // + route u16: iDrive switched back to CarPlay
static const uint8_t kMsgPaused = 'P';  // + route u16: connected but paused, e.g. for a call
static const uint8_t kMsgResumed = 'U';  // + route u16: plays again after a pause
static const uint8_t kMsgLog = 'L';     // + text

}  // namespace audio_source

/// Event from the car about a route that was granted before.
struct AudioRouteEvent {
    enum Kind {
        kTaken,   // another source plays now
        kBack,    // CarPlay plays again
        kPaused,  // still connected, but not heard (the car's telephone)
        kResumed  // heard again after a pause
    };
    Kind kind;
    uint16_t route;
};

/// Serves `fd` (SOCK_SEQPACKET) until it closes. `api` NULL = the real libvmostclient.
/// `car_source_file` (NULL = none) gets the time whenever the car connects CarPlay's music. iDrive
/// then opens Media/Radio, and it does so by itself when the source comes back after a restart.
/// `calls` also registers the source of calls (0x317).
int audioSourceHelperLoop(int fd, const VmostApi* api = NULL, const char* car_source_file = NULL,
                          bool calls = false);
/// `carplayd --audio-source FD [calls]`.
int audioSourceHelperMain(const char* fd_text, bool calls);

/// Runs requests through the long-lived helper. run() is called by the AudioRouteManager worker,
/// the rest by the daemon's thread.
class SourceAudioRouteRunner : public AudioRouteRunner {
public:
    /// `fallback` NULL = SubprocessAudioRouteRunner.
    explicit SourceAudioRouteRunner(AudioRouteRunner* fallback = NULL);
    virtual ~SourceAudioRouteRunner();

    /// Before start(): the helper is also the source of calls (0x317).
    void setCallSource(bool on);
    /// Starts the helper (again). False when it cannot be started.
    bool start();
    void stop();
    /// carplayd is ending: an unfinished build is dropped and nothing waits long any more (iDrive
    /// kills carplayd after 8 s). The helper is its own process and finishes tidying up by itself.
    void beginStop();
    /// For tests: use this socket instead of a helper process. Takes ownership.
    void attachForTest(int fd);

    virtual AudioRouteResult run(bool build, uint16_t route, std::string& detail);
    /// Events since the last call. Never blocks; also logs what the helper said.
    void poll(std::vector<AudioRouteEvent>& out);

private:
    struct Impl;
    Impl* impl_;

    SourceAudioRouteRunner(const SourceAudioRouteRunner&);
    SourceAudioRouteRunner& operator=(const SourceAudioRouteRunner&);
};

}  // namespace platform
}  // namespace carplay

#endif  // CARPLAY_PLATFORM_AUDIO_SOURCE_HELPER_HPP
