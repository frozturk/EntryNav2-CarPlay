#include "carplay/platform/carplay_audio_source.hpp"

#include <stdio.h>

namespace carplay {
namespace platform {

namespace {

const uint16_t kFktAllocate = 0x101U;
const uint16_t kFktDeAllocate = 0x102U;
const uint16_t kFktSourceActivity = 0x103U;
const uint16_t kFktRequestConnection = 0xCE5U;
const uint16_t kFktStreamAllocate = 0x200U;
const uint16_t kFktStreamDeAllocate = 0x201U;
const int kMusicConnection = 0x315;
const uint32_t kOpResult = kMostOpStatus;  // 0xC is Status for properties, Result for methods
const uint32_t kOpLastRequest = 0x8U;

const uint8_t kErrFunction = 0x03U;
const uint8_t kErrOpType = 0x04U;
const uint8_t kErrLength = 0x05U;
const uint8_t kErrParameter = 0x06U;
const uint8_t kErrBusy = 0x40U;

// Bytes per frame (16-bit stereo = 4, mono = 2) of CarPlay's sources 1..9.
const uint8_t kWidth[CarPlayAudioSource::kSources] = {4, 4, 4, 2, 2, 4, 2, 4, 4};
const uint8_t kCallWidth = 2;
const unsigned kCallSources = 3U;

}  // namespace

std::string formatVmostLine(uint8_t fblock, uint8_t inst, uint16_t fkt, uint32_t op,
                            const uint8_t* data, size_t len) {
    char b[64];
    snprintf(b, sizeof(b), "%02x.%02x 0x%03x op 0x%x:", static_cast<unsigned>(fblock),
             static_cast<unsigned>(inst), static_cast<unsigned>(fkt), static_cast<unsigned>(op));
    std::string out = b;
    for (size_t i = 0; i < len && i < 16U; ++i) {
        snprintf(b, sizeof(b), " %02x", static_cast<unsigned>(data[i]));
        out += b;
    }
    if (len > 16U) {
        out += " ...";
    }
    return out;
}

bool parseConnectionTable(const uint8_t* data, size_t len, std::vector<uint16_t>& out) {
    if (data == NULL || len < 2U || data[0] != 0U) {
        return false;
    }
    out.clear();
    for (size_t i = 2U; i + 3U <= len; i += 3U) {
        out.push_back(static_cast<uint16_t>((data[i] << 8) | data[i + 1U]));
    }
    return true;
}

CarPlayAudioSource::CarPlayAudioSource(CarPlayAudioSourcePort& port, uint8_t fblock, uint8_t inst)
    : port_(port), fblock_(fblock), inst_(inst),
      count_(fblock == kTelephoneFblock ? kCallSources : kSources), connection_requests_(0U),
      music_asked_ms_(0) {}

uint8_t CarPlayAudioSource::width(uint8_t nr) const {
    return fblock_ == kTelephoneFblock ? kCallWidth : kWidth[nr - 1U];
}

bool CarPlayAudioSource::allocated(unsigned source) const {
    return source >= 1U && source <= kSources && sources_[source - 1U].state == kAllocated;
}

bool CarPlayAudioSource::active(unsigned source) const {
    return source >= 1U && source <= kSources && sources_[source - 1U].active;
}

bool CarPlayAudioSource::paused(unsigned source) const {
    return source >= 1U && source <= kSources && sources_[source - 1U].paused;
}

void CarPlayAudioSource::reply(uint16_t to, uint16_t fkt, uint32_t op, const uint8_t* data,
                               size_t len) {
    const bool ok = port_.send(to, fblock_, inst_, fkt, op, data, len);
    port_.log("answer " + formatVmostLine(fblock_, inst_, fkt, op, data, len) +
              (ok ? "" : " (NOT SENT)"));
}

void CarPlayAudioSource::replyError(uint16_t to, uint16_t fkt, uint8_t code, int info) {
    uint8_t d[2];
    d[0] = code;
    d[1] = static_cast<uint8_t>(info & 0xFF);
    reply(to, fkt, kMostOpError, d, info >= 0 ? 2U : 1U);
}

void CarPlayAudioSource::replyAllocated(uint16_t to, uint8_t nr) {
    std::vector<uint8_t> d;
    d.push_back(nr);
    d.push_back(0U);  // source delay
    const std::vector<uint8_t>& ch = sources_[nr - 1U].channels;
    d.insert(d.end(), ch.begin(), ch.end());
    reply(to, kFktAllocate, kOpResult, &d[0], d.size());
}

void CarPlayAudioSource::allocate(uint16_t from, uint8_t nr, int64_t now_ms) {
    Source& s = sources_[nr - 1U];
    if (s.state == kAllocated) {
        replyAllocated(from, nr);
        return;
    }
    if (s.state != kFree) {
        replyError(from, kFktAllocate, kErrBusy, 0);
        return;
    }
    const uint8_t d[4] = {fblock_, inst_, nr, width(nr)};
    s.state = kAllocating;
    s.asker = from;
    s.since = now_ms;
    const bool ok = port_.send(0xFFFFU, kStreamManagerFblock, kStreamManagerInst,
                               kFktStreamAllocate, kMostOpStartResult, d, sizeof(d));
    port_.log(std::string("ask the audio stream manager for channels") + (ok ? "" : " (NOT SENT)"));
}

void CarPlayAudioSource::deallocate(uint16_t from, uint8_t nr, int64_t now_ms) {
    Source& s = sources_[nr - 1U];
    s.active = false;
    s.paused = false;
    if (s.state != kAllocated) {
        s.state = kFree;
        reply(from, kFktDeAllocate, kOpResult, &nr, 1U);
        return;
    }
    std::vector<uint8_t> d;
    d.push_back(fblock_);
    d.push_back(inst_);
    d.push_back(nr);
    d.insert(d.end(), s.channels.begin(), s.channels.end());
    s.state = kDeallocating;
    s.asker = from;
    s.since = now_ms;
    const bool ok = port_.send(0xFFFFU, kStreamManagerFblock, kStreamManagerInst,
                               kFktStreamDeAllocate, kMostOpStartResult, &d[0], d.size());
    port_.log(std::string("give the channels back") + (ok ? "" : " (NOT SENT)"));
}

void CarPlayAudioSource::onRequest(const VmostMsgView& v, int64_t now_ms) {
    port_.log("car asks " + formatVmostLine(v.fblock, v.inst, v.fkt, v.op, v.data, v.len));
    if (v.fkt == kFktRequestConnection && v.op == kMostOpStartResultAck && v.len >= 7U) {
        const uint8_t yes[5] = {v.data[0], v.data[1], v.data[2], v.data[3], 1U};
        ++connection_requests_;
        if (((v.data[4] << 8) | v.data[5]) == kMusicConnection) {
            music_asked_ms_ = now_ms;
        }
        reply(v.addr, v.fkt, kMostOpResultAck, yes, sizeof(yes));
        return;
    }
    const bool source_fkt =
        v.fkt == kFktAllocate || v.fkt == kFktDeAllocate || v.fkt == kFktSourceActivity;
    if (source_fkt && v.op == kMostOpStartResult) {
        if (v.len < (v.fkt == kFktSourceActivity ? 2U : 1U)) {
            replyError(v.addr, v.fkt, kErrLength, -1);
            return;
        }
        const uint8_t nr = v.data[0];
        if (nr < 1U || nr > count_) {
            replyError(v.addr, v.fkt, kErrParameter, nr);
        } else if (v.fkt == kFktAllocate) {
            allocate(v.addr, nr, now_ms);
        } else if (v.fkt == kFktDeAllocate) {
            deallocate(v.addr, nr, now_ms);
        } else {
            sources_[nr - 1U].active = v.data[1] != 0U;  // 0 off, 1 pause, 2 on
            sources_[nr - 1U].paused = v.data[1] == 1U;
            reply(v.addr, v.fkt, kOpResult, v.data, 2U);
        }
        return;
    }
    // Everything else (iDrive asking about tracks, devices, ...): not available here. Operations
    // with a sender handle get it back in an ErrorAck.
    const uint8_t code = source_fkt ? kErrOpType : kErrFunction;
    if (v.op >= kMostOpStartResultAck && v.len >= 2U) {
        const uint8_t d[3] = {v.data[0], v.data[1], code};
        reply(v.addr, v.fkt, kMostOpErrorAck, d, sizeof(d));
    } else {
        replyError(v.addr, v.fkt, code, -1);
    }
}

void CarPlayAudioSource::onStreamManager(const VmostMsgView& v) {
    const uint8_t nr = v.data[2];
    Source& s = sources_[nr - 1U];
    port_.log("stream manager " + formatVmostLine(v.fblock, v.inst, v.fkt, v.op, v.data, v.len));
    if (v.fkt == kFktStreamAllocate && s.state == kAllocating) {
        if (v.op == kOpResult && v.len > 4U) {
            size_t n = v.len - 4U;
            if (n > kMaxChannels) {
                n = kMaxChannels;
            }
            s.channels.assign(v.data + 4, v.data + 4 + n);
            s.state = kAllocated;
            replyAllocated(s.asker, nr);
        } else if (v.op == kOpResult || v.op == kMostOpError) {
            s.state = kFree;
            replyError(s.asker, kFktAllocate, kErrBusy, 0);
        }
    } else if (v.fkt == kFktStreamDeAllocate && s.state == kDeallocating &&
               (v.op == kOpResult || v.op == kMostOpError)) {
        s.state = kFree;
        s.channels.clear();
        reply(s.asker, kFktDeAllocate, kOpResult, &nr, 1U);
    }
}

bool CarPlayAudioSource::onMessage(const VmostMsgView& v, int64_t now_ms) {
    if (v.fblock == fblock_ && v.inst == inst_ && v.op <= kOpLastRequest) {
        onRequest(v, now_ms);
        return true;
    }
    if (v.fblock == kStreamManagerFblock && v.inst == kStreamManagerInst && v.op > kOpLastRequest &&
        (v.fkt == kFktStreamAllocate || v.fkt == kFktStreamDeAllocate) && v.len >= 3U &&
        v.data[0] == fblock_ && v.data[1] == inst_ && v.data[2] >= 1U && v.data[2] <= count_) {
        onStreamManager(v);
        return true;
    }
    return false;
}

void CarPlayAudioSource::tick(int64_t now_ms) {
    for (unsigned i = 0; i < kSources; ++i) {
        Source& s = sources_[i];
        if ((s.state != kAllocating && s.state != kDeallocating) ||
            now_ms - s.since <= kStreamManagerWaitMs) {
            continue;
        }
        const uint8_t nr = static_cast<uint8_t>(i + 1U);
        port_.log("the audio stream manager did not answer");
        const State was = s.state;
        s.state = kFree;
        s.channels.clear();
        if (was == kAllocating) {
            replyError(s.asker, kFktAllocate, kErrBusy, 0);
        } else {
            reply(s.asker, kFktDeAllocate, kOpResult, &nr, 1U);
        }
    }
}

}  // namespace platform
}  // namespace carplay
