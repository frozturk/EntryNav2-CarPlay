#ifndef CARPLAY_PLATFORM_CARPLAY_AUDIO_SOURCE_HPP
#define CARPLAY_PLATFORM_CARPLAY_AUDIO_SOURCE_HPP

// CarPlay's audio source on the car's vMOST network: AuxiliaryInput, FBlock 0x24 instance 0x70.
//
// The head unit's ConnectionMaster (03.00) only connects 0x315 (music) and 0x31A (prompts) to the
// speakers when this FBlock is registered: otherwise the first request is never answered and later
// ones get ErrorAck [07][01][connection] ("known connection, no source"). Once it is registered the
// ConnectionMaster asks it:
//   0xCE5 RequestConnection  StartResultAck [handle][requester u16][connection u16][class]
//                            -> ResultAck   [handle][requester][1 = yes]
//   0x101 Allocate           StartResult [source] -> the channels are asked of the audio stream
//                            manager (F3.08, 0x200 [24][70][source][width]), then
//                            Result [source][delay 0][channels]
//   0x102 DeAllocate         StartResult [source] -> F3.08 0x201, then Result [source]
//   0x103 SourceActivity     StartResult [source][activity] -> Result, the same two bytes
// vmostd only delivers F3.08's answers to a client that shadow-registers F3.08.
//
// BMW's CARPLAY has a second source for calls: Telephone, FBlock 0x50 instance 4, sources 1..3, mono.
// It is what stands behind 0x317 (call, pcm.proxy_voip: BMW's hands-free processing) and 0x318
// (ringing). Read from its code; 0x317 is confirmed in a car. Only the source functions above are
// answered: carplayd does not take part in the car's telephone functions.
//
// The protocol was worked out and first used in a car by deathwalker80/entry-carplay and
// zukica/Entrynav2-wired-carplay-no-wifi-port; this is an independent implementation.
//
// Pure state machine: no I/O, no threads. One thread calls onMessage() and tick().

#include <stddef.h>
#include <stdint.h>

#include <string>
#include <vector>

#include "carplay/platform/vmost_client.hpp"

namespace carplay {
namespace platform {

static const uint8_t kAuxInFblock = 0x24U;
static const uint8_t kCarPlayAuxInInst = 0x70U;
static const uint8_t kTelephoneFblock = 0x50U;
static const uint8_t kCarPlayTelephoneInst = 0x04U;
static const uint8_t kStreamManagerFblock = 0xF3U;
static const uint8_t kStreamManagerInst = 0x08U;

class CarPlayAudioSourcePort {
public:
    virtual ~CarPlayAudioSourcePort() {}
    /// Sends one vMOST message. `addr` 0xFFFF lets vmostd resolve the FBlock.
    virtual bool send(uint16_t addr, uint8_t fblock, uint8_t inst, uint16_t fkt, uint32_t op,
                      const uint8_t* data, size_t len) = 0;
    virtual void log(const std::string& line) = 0;
};

class CarPlayAudioSource {
public:
    static const unsigned kSources = 9U;
    static const size_t kMaxChannels = 30U;
    static const int64_t kStreamManagerWaitMs = 3000;

    /// The music source 24.70, or with kTelephoneFblock / kCarPlayTelephoneInst the call source.
    explicit CarPlayAudioSource(CarPlayAudioSourcePort& port, uint8_t fblock = kAuxInFblock,
                                uint8_t inst = kCarPlayAuxInInst);

    /// True when the message was for this source (its requests, F3.08 answers about it).
    bool onMessage(const VmostMsgView& v, int64_t now_ms);
    /// Gives up on stream manager answers that never came, so the car is not left waiting.
    void tick(int64_t now_ms);

    bool allocated(unsigned source) const;
    bool active(unsigned source) const;
    /// Connected, but the car plays something else (a call) in front of it: not heard.
    bool paused(unsigned source) const;
    /// Number of 0xCE5 questions answered.
    unsigned connectionRequests() const { return connection_requests_; }
    /// When the car last asked to connect the music (0x315), 0 = never.
    int64_t musicAskedMs() const { return music_asked_ms_; }

private:
    enum State { kFree = 0, kAllocating, kAllocated, kDeallocating };
    struct Source {
        State state;
        uint16_t asker;
        int64_t since;
        bool active;
        bool paused;
        std::vector<uint8_t> channels;
        Source()
            : state(kFree), asker(0U), since(0), active(false), paused(false), channels() {}
    };

    void onRequest(const VmostMsgView& v, int64_t now_ms);
    void onStreamManager(const VmostMsgView& v);
    void allocate(uint16_t from, uint8_t nr, int64_t now_ms);
    void deallocate(uint16_t from, uint8_t nr, int64_t now_ms);
    void reply(uint16_t to, uint16_t fkt, uint32_t op, const uint8_t* data, size_t len);
    void replyError(uint16_t to, uint16_t fkt, uint8_t code, int info);
    void replyAllocated(uint16_t to, uint8_t nr);

    uint8_t width(uint8_t nr) const;

    CarPlayAudioSourcePort& port_;
    const uint8_t fblock_;
    const uint8_t inst_;
    const unsigned count_;  // sources of this block
    Source sources_[kSources];
    unsigned connection_requests_;
    int64_t music_asked_ms_;

    CarPlayAudioSource(const CarPlayAudioSource&);
    CarPlayAudioSource& operator=(const CarPlayAudioSource&);
};

/// Parses a ConnectionMaster 0xC03 Status payload ([0][0] then [connection u16][state] each).
bool parseConnectionTable(const uint8_t* data, size_t len, std::vector<uint16_t>& out);

/// "24.70 0xce5 op 0x6: 01 02" (at most 16 data bytes).
std::string formatVmostLine(uint8_t fblock, uint8_t inst, uint16_t fkt, uint32_t op,
                            const uint8_t* data, size_t len);

}  // namespace platform
}  // namespace carplay

#endif  // CARPLAY_PLATFORM_CARPLAY_AUDIO_SOURCE_HPP
