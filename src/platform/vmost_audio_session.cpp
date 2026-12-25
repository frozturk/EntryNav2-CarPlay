#include "carplay/platform/vmost_audio_session.hpp"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#ifndef _WIN32
#include <poll.h>
#endif

#include <algorithm>

#include "carplay/platform/reactor.hpp"

namespace carplay {
namespace platform {

namespace {

const uint16_t kFktConnectionTable = 0xC03U;
const int64_t kTableMs = 2000;
const int64_t kAnswerMs = 15000;

int64_t nowMs() { return monotonicMillis(); }

std::string hex16(uint16_t v) {
    char b[16];
    snprintf(b, sizeof(b), "0x%03x", static_cast<unsigned>(v));
    return b;
}

std::string number(long v) {
    char b[32];
    snprintf(b, sizeof(b), "%ld", v);
    return b;
}

}  // namespace

VmostAudioSession::VmostAudioSession(LogFn log, void* log_user, bool (*stop)())
    : log_(log), log_user_(log_user), stop_(stop), client_(), source_(*this),
      call_source_(*this, kTelephoneFblock, kCarPlayTelephoneInst), queue_(), fd_(-1),
      connected_(false), cm_(false), sm_(false), own_(false), own_call_(false), tables_(0U), table_(),
      handle_(0xA5C0U), wait_handle_(0U), wait_fkt_(0U), answer_op_(-1), answer_(),
      processing_(0U) {}

VmostAudioSession::~VmostAudioSession() { close(); }

void VmostAudioSession::log(const std::string& line) {
    if (log_ != NULL) {
        log_(line, log_user_);
    }
}

bool VmostAudioSession::sourceMissing() const {
    return answer_.size() >= 4U && answer_[2] == 0x07U && answer_[3] == 0x01U;
}

bool VmostAudioSession::unknownRoute() const {
    return answer_.size() >= 4U && answer_[2] == 0x07U && answer_[3] == 0x02U;
}

bool VmostAudioSession::send(uint16_t addr, uint8_t fblock, uint8_t inst, uint16_t fkt, uint32_t op,
                  const uint8_t* data, size_t len) {
    VmostMsgOut m;
    memset(&m, 0, sizeof(m));
    m.addr = addr;
    m.fblock = fblock;
    m.inst = inst;
    m.fkt = fkt;
    m.op = op;
    m.len = static_cast<uint16_t>(len);
    m.data = data;
    return connected_ && client_.send(&m) == 0;
}
bool VmostAudioSession::open() {
    const VmostClient::Load l = client_.load();
    if (l != VmostClient::kLoaded) {
        log("vMOST is not available: " +
            (l == VmostClient::kNoDaemon ? std::string("vmostd is not running")
                                         : client_.error()));
        return false;
    }
    if (client_.fblockRegister == NULL || client_.fblockDeregister == NULL) {
        log("this libvmostclient cannot register a function block");
        return false;
    }
    if (client_.connect(&VmostAudioSession::onVmost, this, 0) != 0) {
        log("vmostd refused the connection");
        return false;
    }
    connected_ = true;
    if (client_.fileDescriptorGet(&fd_) != 0 || fd_ < 0) {
        log("no vMOST file descriptor");
        return false;
    }
    cm_ = client_.shadowRegister(kConnectionMasterFblock, kConnectionMasterInst) == 0;
    sm_ = client_.shadowRegister(kStreamManagerFblock, kStreamManagerInst) == 0;
    log(std::string("listening to the connection master: ") + (cm_ ? "yes" : "REFUSED") +
        ", audio stream manager: " + (sm_ ? "yes" : "REFUSED"));
    return cm_ && sm_;
}

bool VmostAudioSession::registerSource() {
    const int rc = client_.fblockRegister(kAuxInFblock, kCarPlayAuxInInst);
    own_ = rc == 0;
    log(own_ ? std::string("registered as CarPlay's audio source (24.70)")
             : "could not register 24.70, rc=" + number(rc) + " (is another program using it?)");
    return own_;
}

bool VmostAudioSession::registerCallSource() {
    const int rc = client_.fblockRegister(kTelephoneFblock, kCarPlayTelephoneInst);
    own_call_ = rc == 0;
    log(own_call_ ? std::string("registered as CarPlay's call source (50.04)")
                  : "could not register 50.04, rc=" + number(rc) + ": calls will have no sound");
    return own_call_;
}

void VmostAudioSession::close() {
    if (own_call_) {
        client_.fblockDeregister(kTelephoneFblock, kCarPlayTelephoneInst);
    }
    if (own_) {
        client_.fblockDeregister(kAuxInFblock, kCarPlayAuxInInst);
    }
    if (sm_) {
        client_.shadowDeregister(kStreamManagerFblock, kStreamManagerInst);
    }
    if (cm_) {
        client_.shadowDeregister(kConnectionMasterFblock, kConnectionMasterInst);
    }
    if (connected_) {
        client_.disconnect();
    }
    own_ = own_call_ = sm_ = cm_ = connected_ = false;
}

bool VmostAudioSession::pump(int ms, int wake_fd) {
    if (!connected_) {
        return false;
    }
    bool ok = true;
#ifndef _WIN32
    struct pollfd p[2];
    p[0].fd = fd_;
    p[0].events = POLLIN;
    p[0].revents = 0;
    p[1].fd = wake_fd;  // negative: ignored by poll()
    p[1].events = POLLIN;
    p[1].revents = 0;
    poll(p, 2, ms);
    if ((p[0].revents & POLLIN) != 0) {
        ok = client_.processMessages() == 0;
    } else if (p[0].revents != 0) {
        ok = false;
    }
#else
    (void)ms;
    (void)wake_fd;
#endif
    std::vector<Message> in;
    in.swap(queue_);
    for (size_t i = 0; i < in.size(); ++i) {
        in[i].v.data = in[i].data.empty() ? NULL : &in[i].data[0];
        handle(in[i].v);
    }
    source_.tick(nowMs());
    call_source_.tick(nowMs());
    if (!ok) {
        log("vmostd closed the connection");
        connected_ = own_ = own_call_ = sm_ = cm_ = false;
    }
    return ok;
}

bool VmostAudioSession::serve(int64_t ms, bool during_cleanup) {
    const int64_t end = nowMs() + ms;
    while (nowMs() < end) {
        if ((stopped() && !during_cleanup) || !pump(20)) {
            return false;
        }
    }
    return true;
}

bool VmostAudioSession::readTable(std::vector<uint16_t>& out, bool during_cleanup) {
    const uint8_t whole[2] = {0U, 0U};
    const unsigned before = tables_;
    if (!send(0xFFFFU, kConnectionMasterFblock, kConnectionMasterInst, kFktConnectionTable,
              kMostOpGet, whole, sizeof(whole))) {
        return false;
    }
    const int64_t end = nowMs() + kTableMs;
    while (tables_ == before && nowMs() < end) {
        if ((stopped() && !during_cleanup) || !pump(20)) {
            return false;
        }
    }
    if (tables_ == before) {
        log("the car did not list its audio connections");
        return false;
    }
    out = table_;
    std::string line = "audio connections now:";
    for (size_t i = 0; i < out.size(); ++i) {
        line += " " + hex16(out[i]);
    }
    log(out.empty() ? line + " none" : line);
    return true;
}

AudioRouteResult VmostAudioSession::request(bool build, uint16_t route, bool during_cleanup) {
    wait_handle_ = ++handle_;
    wait_fkt_ = build ? kFktBuildHighSyncConnection : kFktRemoveHighSyncConnection;
    answer_op_ = -1;
    answer_.clear();
    processing_ = 0U;
    uint8_t payload[4];
    buildAudioRoutePayload(payload, wait_handle_, route);
    log(std::string(build ? "ask for " : "give back ") + hex16(route));
    const int64_t t0 = nowMs();
    if (!send(0xFFFFU, kConnectionMasterFblock, kConnectionMasterInst, wait_fkt_,
              kMostOpStartResultAck, payload, sizeof(payload))) {
        log("request NOT SENT");
        wait_handle_ = 0U;
        return kAudioRouteUnavailable;
    }
    while (answer_op_ < 0 && nowMs() - t0 < kAnswerMs) {
        if ((stopped() && !during_cleanup) || !pump(20)) {
            break;
        }
    }
    wait_handle_ = 0U;
    const std::string after = " after " + number(static_cast<long>(nowMs() - t0)) + " ms (" +
                              number(static_cast<long>(processing_)) + " ProcessingAck)";
    if (answer_op_ == static_cast<int>(kMostOpResultAck)) {
        log(hex16(route) + " OK" + after);
        return kAudioRouteGranted;
    }
    if (answer_op_ >= 0) {
        log(hex16(route) + " REFUSED" + after + ": " +
            formatAudioRouteErrorReply(answer_.empty() ? NULL : &answer_[0], answer_.size()));
        return kAudioRouteRefused;
    }
    log(hex16(route) + " no answer" + after);
    return kAudioRouteNoAnswer;
}

void VmostAudioSession::onVmost(void* msg, void* user) {
    Message m;
    if (!parseVmostMsg(msg, m.v)) {
        return;
    }
    VmostAudioSession* self = static_cast<VmostAudioSession*>(user);
    if (self->queue_.size() < 512U) {
        if (m.v.len > 0U) {
            m.data.assign(m.v.data, m.v.data + m.v.len);
        }
        self->queue_.push_back(m);
    }
}

void VmostAudioSession::handle(const VmostMsgView& v) {
    if (source_.onMessage(v, nowMs()) || call_source_.onMessage(v, nowMs())) {
        return;
    }
    if (v.fblock != kConnectionMasterFblock || v.inst != kConnectionMasterInst) {
        return;
    }
    if (v.fkt == kFktConnectionTable && v.op == kMostOpStatus) {
        if (parseConnectionTable(v.data, v.len, table_)) {
            ++tables_;
        }
        return;
    }
    if (wait_handle_ == 0U || v.fkt != wait_fkt_ || v.len < 2U ||
        static_cast<uint16_t>((v.data[0] << 8) | v.data[1]) != wait_handle_) {
        return;
    }
    if (v.op == kMostOpProcessingAck) {
        ++processing_;
    } else if (v.op == kMostOpResultAck || v.op == kMostOpErrorAck || v.op == kMostOpError) {
        answer_op_ = static_cast<int>(v.op);
        answer_.assign(v.data, v.data + v.len);
    }
}

bool hasConnection(const std::vector<uint16_t>& t, uint16_t c) {
    return std::find(t.begin(), t.end(), c) != t.end();
}

uint16_t replacedConnection(const std::vector<uint16_t>& before, const std::vector<uint16_t>& during,
                            uint16_t route) {
    uint16_t found = 0U;
    for (size_t i = 0; i < before.size(); ++i) {
        if (!hasConnection(during, before[i]) && before[i] != route) {
            if (found != 0U) {
                return 0U;
            }
            found = before[i];
        }
    }
    return found;
}

}  // namespace platform
}  // namespace carplay
