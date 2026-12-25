#ifndef CARPLAY_PLATFORM_VMOST_AUDIO_SESSION_HPP
#define CARPLAY_PLATFORM_VMOST_AUDIO_SESSION_HPP

// One vMOST connection that is CarPlay's audio source (24.70, for calls also 50.04) and asks the
// ConnectionMaster (03.00) for its routes. Used by speaker-test and by carplayd's audio source helper
// (audio_source_helper.hpp). Single-threaded: the owner calls pump() or serve() regularly, the car's
// questions are only answered there.

#include <stdint.h>

#include <string>
#include <vector>

#include "carplay/platform/audio_route.hpp"
#include "carplay/platform/carplay_audio_source.hpp"
#include "carplay/platform/vmost_client.hpp"

namespace carplay {
namespace platform {

class VmostAudioSession : public CarPlayAudioSourcePort {
public:
    typedef void (*LogFn)(const std::string& line, void* user);

    /// `stop` (may be NULL) ends waits early once it is true, except during clean-up.
    VmostAudioSession(LogFn log, void* log_user, bool (*stop)());
    ~VmostAudioSession();

    /// For tests: an in-memory vMOST API. Before open().
    void setApiOverride(const VmostApi* api) { client_.setApiOverride(api); }

    bool open();
    bool registerSource();
    /// The source of calls (50.04), for 0x317.
    bool registerCallSource();
    void close();
    bool connected() const { return connected_; }
    int fd() const { return fd_; }

    /// Serves the car for `ms` milliseconds at most, also returning when `wake_fd` (or -1) is
    /// readable. False when vmostd has gone.
    bool pump(int ms, int wake_fd = -1);
    /// Serves the car for the whole time. False when stopped or vmostd has gone.
    bool serve(int64_t ms, bool during_cleanup);
    /// The car's current audio connections.
    bool readTable(std::vector<uint16_t>& out, bool during_cleanup);
    /// One Build / Remove request, served until the car's final answer.
    AudioRouteResult request(bool build, uint16_t route, bool during_cleanup);

    /// ErrorAck [handle][07][01][route]: a known connection whose source is not there (yet).
    bool sourceMissing() const;
    /// ErrorAck [handle][07][02][route]: this software does not have the connection.
    bool unknownRoute() const;
    const CarPlayAudioSource& source() const { return source_; }
    const CarPlayAudioSource& callSource() const { return call_source_; }

    virtual bool send(uint16_t addr, uint8_t fblock, uint8_t inst, uint16_t fkt, uint32_t op,
                      const uint8_t* data, size_t len);
    virtual void log(const std::string& line);

private:
    // A copied vMOST message: the callback only queues, everything is answered outside of it.
    struct Message {
        VmostMsgView v;
        std::vector<uint8_t> data;
    };

    static void onVmost(void* msg, void* user);
    void handle(const VmostMsgView& v);
    bool stopped() const { return stop_ != NULL && stop_(); }

    LogFn log_;
    void* log_user_;
    bool (*stop_)();
    VmostClient client_;
    CarPlayAudioSource source_;
    CarPlayAudioSource call_source_;
    std::vector<Message> queue_;
    int fd_;
    bool connected_;
    bool cm_;
    bool sm_;
    bool own_;
    bool own_call_;
    unsigned tables_;
    std::vector<uint16_t> table_;
    uint16_t handle_;
    uint16_t wait_handle_;
    uint16_t wait_fkt_;
    int answer_op_;
    std::vector<uint8_t> answer_;
    unsigned processing_;

    VmostAudioSession(const VmostAudioSession&);
    VmostAudioSession& operator=(const VmostAudioSession&);
};

bool hasConnection(const std::vector<uint16_t>& table, uint16_t connection);

/// The car's own source that `route` replaced, 0 when that is not clear.
uint16_t replacedConnection(const std::vector<uint16_t>& before, const std::vector<uint16_t>& during,
                            uint16_t route);

}  // namespace platform
}  // namespace carplay

#endif  // CARPLAY_PLATFORM_VMOST_AUDIO_SESSION_HPP
