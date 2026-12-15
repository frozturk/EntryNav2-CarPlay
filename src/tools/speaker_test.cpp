// speaker-test: can CarPlay's music route (0x315) reach this car's speakers without the CarPlay FSC?
//
// Stand-alone bench tool for issue #13. It installs nothing and changes no file except its own log.
// It registers CarPlay's audio source (24.70) on vMOST, asks the ConnectionMaster for 0x315, plays
// a few quiet beeps on ALSA "entertainment", gives the route back and leaves.
//
//   ./speaker-test            run the test
//   ./speaker-test --check    only look: register nothing, ask for nothing
//
// Exit codes: 0 route granted and beeps written, 1 test ran but failed, 2 not started, 9 hard stop.

#include "carplay/platform/audio_route.hpp"
#include "carplay/platform/carplay_audio_source.hpp"
#include "carplay/platform/evo_audio.hpp"
#include "carplay/platform/vmost_client.hpp"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <string>
#include <vector>

using namespace carplay::platform;

namespace {

const char kLogPath[] = "/tmp/speaker-test.log";
const uint16_t kFktConnectionTable = 0xC03U;
const unsigned kHardStopSec = 150U;
const int64_t kSettleMs = 3000;
const int64_t kTableMs = 2000;
const int64_t kAnswerMs = 15000;
const int64_t kAlsaBusyMs = 6000;
const int kAlsaNonBlock = 1;  // SND_PCM_NONBLOCK
const unsigned kRate = 44100U;
const unsigned kBeepSeconds = 6U;

volatile sig_atomic_t g_stop = 0;
void onSignal(int) { g_stop = 1; }
void onHardStop(int) {
    static const char msg[] = "speaker-test: hard stop, took too long\n";
    const ssize_t ignored = write(2, msg, sizeof(msg) - 1U);
    (void)ignored;
    _exit(9);  // vmostd drops our registrations with the connection
}

int64_t nowMs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

FILE* g_log = NULL;
int64_t g_begin = 0;
unsigned g_lines = 0U;

void say(const std::string& line) {
    if (++g_lines > 2000U) {
        return;
    }
    const double t = static_cast<double>(nowMs() - g_begin) / 1000.0;
    printf("%7.3f %s\n", t, line.c_str());
    fflush(stdout);
    if (g_log != NULL) {
        fprintf(g_log, "%7.3f %s\n", t, line.c_str());
        fflush(g_log);
    }
}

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

std::string firstLine(const char* path) {
    char b[128] = "?";
    FILE* f = fopen(path, "r");
    if (f != NULL) {
        if (fgets(b, sizeof(b), f) == NULL) {
            b[0] = '?';
            b[1] = '\0';
        }
        fclose(f);
    }
    b[strcspn(b, "\r\n")] = '\0';
    return b;
}

bool processRunning(const char* name) {
    DIR* d = opendir("/proc");
    if (d == NULL) {
        return false;
    }
    bool found = false;
    while (struct dirent* e = readdir(d)) {
        if (isdigit(static_cast<unsigned char>(e->d_name[0])) &&
            firstLine((std::string("/proc/") + e->d_name + "/comm").c_str()) == name) {
            found = true;
            break;
        }
    }
    closedir(d);
    return found;
}

// A copied vMOST message: the callback only queues, everything is answered outside of it.
struct Message {
    VmostMsgView v;
    std::vector<uint8_t> data;
};

class Bench : public CarPlayAudioSourcePort {
public:
    Bench()
        : client_(), source_(*this), queue_(), fd_(-1), connected_(false), cm_(false), sm_(false),
          own_(false), tables_(0U), table_(), handle_(0xA5C0U), wait_handle_(0U), wait_fkt_(0U),
          answer_op_(-1), answer_(), processing_(0U) {}

    virtual bool send(uint16_t addr, uint8_t fblock, uint8_t inst, uint16_t fkt, uint32_t op,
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
    virtual void log(const std::string& line) { say(line); }

    bool open() {
        const VmostClient::Load l = client_.load();
        if (l != VmostClient::kLoaded) {
            say("vMOST is not available: " +
                (l == VmostClient::kNoDaemon ? std::string("vmostd is not running")
                                             : client_.error()));
            return false;
        }
        if (client_.fblockRegister == NULL || client_.fblockDeregister == NULL) {
            say("this libvmostclient cannot register a function block");
            return false;
        }
        if (client_.connect(&Bench::onVmost, this, 0) != 0) {
            say("vmostd refused the connection");
            return false;
        }
        connected_ = true;
        if (client_.fileDescriptorGet(&fd_) != 0 || fd_ < 0) {
            say("no vMOST file descriptor");
            return false;
        }
        cm_ = client_.shadowRegister(kConnectionMasterFblock, kConnectionMasterInst) == 0;
        sm_ = client_.shadowRegister(kStreamManagerFblock, kStreamManagerInst) == 0;
        say(std::string("listening to the connection master: ") + (cm_ ? "yes" : "REFUSED") +
            ", audio stream manager: " + (sm_ ? "yes" : "REFUSED"));
        return cm_ && sm_;
    }

    bool registerSource() {
        const int rc = client_.fblockRegister(kAuxInFblock, kCarPlayAuxInInst);
        own_ = rc == 0;
        say(own_ ? std::string("registered as CarPlay's audio source (24.70)")
                 : "could not register 24.70, rc=" + number(rc) + " (is another program using it?)");
        return own_;
    }

    void close() {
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
        own_ = sm_ = cm_ = connected_ = false;
    }

    /// Serves the car for `ms` milliseconds at most. False when vmostd has gone.
    bool pump(int ms) {
        if (!connected_) {
            return false;
        }
        struct pollfd p;
        p.fd = fd_;
        p.events = POLLIN;
        p.revents = 0;
        const int r = poll(&p, 1, ms);
        bool ok = true;
        if (r > 0 && (p.revents & POLLIN) != 0) {
            ok = client_.processMessages() == 0;
        } else if (r > 0) {
            ok = false;
        }
        std::vector<Message> in;
        in.swap(queue_);
        for (size_t i = 0; i < in.size(); ++i) {
            in[i].v.data = in[i].data.empty() ? NULL : &in[i].data[0];
            handle(in[i].v);
        }
        source_.tick(nowMs());
        if (!ok) {
            say("vmostd closed the connection");
            connected_ = own_ = sm_ = cm_ = false;
        }
        return ok;
    }

    /// Waits without answering a signal late. `during_cleanup` ignores the stop request.
    bool serve(int64_t ms, bool during_cleanup) {
        const int64_t end = nowMs() + ms;
        while (nowMs() < end) {
            if ((g_stop != 0 && !during_cleanup) || !pump(20)) {
                return false;
            }
        }
        return true;
    }

    bool readTable(std::vector<uint16_t>& out, bool during_cleanup) {
        const uint8_t whole[2] = {0U, 0U};
        const unsigned before = tables_;
        if (!send(0xFFFFU, kConnectionMasterFblock, kConnectionMasterInst, kFktConnectionTable,
                  kMostOpGet, whole, sizeof(whole))) {
            return false;
        }
        const int64_t end = nowMs() + kTableMs;
        while (tables_ == before && nowMs() < end) {
            if ((g_stop != 0 && !during_cleanup) || !pump(20)) {
                return false;
            }
        }
        if (tables_ == before) {
            say("the car did not list its audio connections");
            return false;
        }
        out = table_;
        std::string line = "audio connections now:";
        for (size_t i = 0; i < out.size(); ++i) {
            line += " " + hex16(out[i]);
        }
        say(out.empty() ? line + " none" : line);
        return true;
    }

    /// One Build / Remove request, served until the car's final answer.
    AudioRouteResult request(bool build, uint16_t route, bool during_cleanup) {
        wait_handle_ = ++handle_;
        wait_fkt_ = build ? kFktBuildHighSyncConnection : kFktRemoveHighSyncConnection;
        answer_op_ = -1;
        answer_.clear();
        processing_ = 0U;
        uint8_t payload[4];
        buildAudioRoutePayload(payload, wait_handle_, route);
        say(std::string(build ? "ask for " : "give back ") + hex16(route));
        const int64_t t0 = nowMs();
        if (!send(0xFFFFU, kConnectionMasterFblock, kConnectionMasterInst, wait_fkt_,
                  kMostOpStartResultAck, payload, sizeof(payload))) {
            say("request NOT SENT");
            wait_handle_ = 0U;
            return kAudioRouteUnavailable;
        }
        while (answer_op_ < 0 && nowMs() - t0 < kAnswerMs) {
            if ((g_stop != 0 && !during_cleanup) || !pump(20)) {
                break;
            }
        }
        wait_handle_ = 0U;
        const std::string after = " after " + number(static_cast<long>(nowMs() - t0)) + " ms (" +
                                  number(static_cast<long>(processing_)) + " ProcessingAck)";
        if (answer_op_ == static_cast<int>(kMostOpResultAck)) {
            say(hex16(route) + " OK" + after);
            return kAudioRouteGranted;
        }
        if (answer_op_ >= 0) {
            say(hex16(route) + " REFUSED" + after + ": " +
                formatAudioRouteErrorReply(answer_.empty() ? NULL : &answer_[0], answer_.size()));
            return kAudioRouteRefused;
        }
        say(hex16(route) + " no answer" + after);
        return kAudioRouteNoAnswer;
    }

    /// ErrorAck [handle][07][01][route]: a known connection whose source is not there (yet).
    bool sourceMissing() const { return answer_.size() >= 4U && answer_[2] == 0x07U && answer_[3] == 0x01U; }
    bool unknownRoute() const { return answer_.size() >= 4U && answer_[2] == 0x07U && answer_[3] == 0x02U; }
    const CarPlayAudioSource& source() const { return source_; }

private:
    static void onVmost(void* msg, void* user) {
        Message m;
        if (!parseVmostMsg(msg, m.v)) {
            return;
        }
        Bench* self = static_cast<Bench*>(user);
        if (self->queue_.size() < 512U) {
            if (m.v.len > 0U) {
                m.data.assign(m.v.data, m.v.data + m.v.len);
            }
            self->queue_.push_back(m);
        }
    }

    void handle(const VmostMsgView& v) {
        if (source_.onMessage(v, nowMs())) {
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

    VmostClient client_;
    CarPlayAudioSource source_;
    std::vector<Message> queue_;
    int fd_;
    bool connected_;
    bool cm_;
    bool sm_;
    bool own_;
    unsigned tables_;
    std::vector<uint16_t> table_;
    uint16_t handle_;
    uint16_t wait_handle_;
    uint16_t wait_fkt_;
    int answer_op_;
    std::vector<uint8_t> answer_;
    unsigned processing_;
};

/// Three quiet rising beeps, twice. 10 % of full scale, faded in and out.
void makeBeeps(std::vector<int16_t>& pcm) {
    static const double kHz[3] = {440.0, 554.4, 659.3};
    pcm.assign(static_cast<size_t>(kRate) * kBeepSeconds * 2U, 0);
    const double pi = 3.14159265358979;
    const unsigned len = kRate * 6U / 10U;
    const unsigned fade = kRate / 50U;
    for (unsigned b = 0; b < kBeepSeconds; ++b) {
        for (unsigned i = 0; i < len; ++i) {
            double g = 1.0;
            if (i < fade) {
                g = static_cast<double>(i) / fade;
            } else if (len - i < fade) {
                g = static_cast<double>(len - i) / fade;
            }
            const double s = 3276.0 * g * sin(2.0 * pi * kHz[b % 3U] * i / kRate);
            const size_t at = (static_cast<size_t>(b) * kRate + i) * 2U;
            pcm[at] = pcm[at + 1U] = static_cast<int16_t>(s);
        }
    }
}

bool playBeeps(Bench& bench, const AlsaApi& api) {
    void* pcm = NULL;
    int err = 0;
    const int64_t t0 = nowMs();
    for (;;) {
        err = api.snd_pcm_open(&pcm, "entertainment", alsa::kStreamPlayback, kAlsaNonBlock);
        if (err == 0) {
            err = api.snd_pcm_set_params(pcm, alsa::kFormatS16Le, alsa::kAccessRwInterleaved, 2U,
                                         kRate, 1, 200000U);
            if (err == 0) {
                break;
            }
            api.snd_pcm_close(pcm);
            pcm = NULL;
        }
        // The previous source may need a moment to release the output.
        if (nowMs() - t0 > kAlsaBusyMs || !bench.serve(200, false)) {
            say(std::string("could not open the sound output: ") + api.snd_strerror(err));
            return false;
        }
    }
    say("sound output open after " + number(static_cast<long>(nowMs() - t0)) + " ms, beeping now");
    std::vector<int16_t> beeps;
    makeBeeps(beeps);
    const size_t frames = beeps.size() / 2U;
    size_t done = 0U;
    unsigned underruns = 0U;
    const int64_t begin = nowMs();
    bool ok = true;
    while (done < frames && ok) {
        const long n = api.snd_pcm_writei(pcm, &beeps[done * 2U], std::min<size_t>(frames - done, 1024U));
        if (n > 0) {
            done += static_cast<size_t>(n);
            ok = g_stop == 0 && bench.pump(0);
        } else if (n == 0 || n == -EAGAIN) {
            ok = g_stop == 0 && bench.pump(10);
        } else {
            ++underruns;
            ok = underruns < 50U && api.snd_pcm_recover(pcm, static_cast<int>(n), 1) == 0;
        }
        if (nowMs() - begin > (kBeepSeconds + 6) * 1000) {
            say("the sound output is stuck");
            ok = false;
        }
    }
    if (ok) {
        bench.serve(300, false);  // what is still buffered
    }
    api.snd_pcm_drop(pcm);
    api.snd_pcm_close(pcm);
    say("sound: " + number(static_cast<long>(done)) + " of " + number(static_cast<long>(frames)) +
        " frames, " + number(static_cast<long>(underruns)) + " underruns");
    return ok && done == frames;
}

bool has(const std::vector<uint16_t>& t, uint16_t c) { return std::find(t.begin(), t.end(), c) != t.end(); }

/// The car's own source that 0x315 replaced, 0 when that is not clear.
uint16_t replacedBy315(const std::vector<uint16_t>& before, const std::vector<uint16_t>& during) {
    uint16_t found = 0U;
    for (size_t i = 0; i < before.size(); ++i) {
        if (!has(during, before[i]) && before[i] != kAudioRouteMedia) {
            if (found != 0U) {
                return 0U;
            }
            found = before[i];
        }
    }
    return found;
}

int run(bool check_only) {
    say("speaker-test " SPEAKER_TEST_VERSION ", head unit software " + firstLine("/etc/version"));
    if (processRunning("carplayd")) {
        say("Apple CarPlay is running. Choose \"Stop Apple CarPlay\" in iDrive, then try again.");
        return 2;
    }
    AlsaLoader alsa_lib;
    if (!alsa_lib.load() || !alsa_lib.api().isCompletePlayback()) {
        say("ALSA is not available: " + alsa_lib.lastError());
        return 2;
    }
    Bench bench;
    std::vector<uint16_t> before;
    if (!bench.open()) {
        bench.close();
        return 2;
    }
    const bool listed = bench.readTable(before, false);
    if (check_only) {
        bench.close();
        say("check only: nothing was changed");
        return listed ? 0 : 1;
    }
    if (g_stop != 0 || !listed) {
        say("not started: the list is needed to bring your own source back afterwards");
        bench.close();
        return 2;
    }
    if (!bench.registerSource()) {
        bench.close();
        return 2;
    }

    AudioRouteResult got = kAudioRouteUnavailable;
    bool asked = false;
    bool unknown = false;
    for (int attempt = 0; attempt < 3; ++attempt) {
        // The audio processor learns about a new source through the MOST registry.
        if (!bench.serve(kSettleMs, false)) {
            break;
        }
        asked = true;
        got = bench.request(true, kAudioRouteMedia, false);
        unknown = got == kAudioRouteRefused && bench.unknownRoute();
        if (got != kAudioRouteRefused || !bench.sourceMissing()) {
            break;
        }
    }

    std::vector<uint16_t> during;
    uint16_t previous = 0U;
    bool played = false;
    if (got == kAudioRouteGranted) {
        if (bench.readTable(during, false)) {
            previous = replacedBy315(before, during);
        }
        played = playBeeps(bench, alsa_lib.api());
        if (previous == 0U && bench.readTable(during, true)) {
            previous = replacedBy315(before, during);  // it may have left the list a little later
        }
    }

    // Always tidy up, also after Ctrl+C. A request without an answer may still be granted late.
    if (asked && got != kAudioRouteRefused) {
        if (previous != 0U) {
            say("bring the previous source back");
            bench.request(true, previous, true);
        } else {
            bench.request(false, kAudioRouteMedia, true);
        }
        bench.serve(1000, true);
        std::vector<uint16_t> after;
        if (bench.readTable(after, true) && has(after, kAudioRouteMedia)) {
            bench.request(false, kAudioRouteMedia, true);
            bench.serve(1000, true);
            bench.readTable(after, true);
        }
    }
    const unsigned questions = bench.source().connectionRequests();
    bench.close();

    say("----");
    say("car asked our source: " + number(static_cast<long>(questions)) + " time(s)");
    if (played) {
        say("RESULT: 0x315 GRANTED and the beeps were played. Did you hear them?");
        return 0;
    }
    if (got == kAudioRouteGranted) {
        say("RESULT: 0x315 granted, but the beeps could not be played completely.");
    } else if (g_stop != 0) {
        say("RESULT: stopped by you.");
    } else if (unknown) {
        say("RESULT: this head unit software does not know 0x315.");
    } else if (got == kAudioRouteRefused) {
        say("RESULT: 0x315 refused.");
    } else {
        say("RESULT: no answer for 0x315.");
    }
    return 1;
}

}  // namespace

int main(int argc, char** argv) {
    const bool check = argc == 2 && strcmp(argv[1], "--check") == 0;
    if (argc > 1 && !check) {
        printf("usage: %s [--check]\n", argv[0]);
        return 2;
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = onSignal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sa.sa_handler = onHardStop;
    sigaction(SIGALRM, &sa, NULL);
    sa.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &sa, NULL);
    alarm(kHardStopSec);

    g_begin = nowMs();
    g_log = fopen(kLogPath, "w");
    const int rc = run(check);
    if (g_log != NULL) {
        fclose(g_log);
        printf("Log: %s\n", kLogPath);
    }
    return rc;
}
