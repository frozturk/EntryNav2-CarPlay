#include "carplay/platform/audio_source_helper.hpp"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __linux__
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <deque>

#include "carplay/platform/evo_process.hpp"
#include "carplay/platform/file_util.hpp"
#include "carplay/platform/log.hpp"
#include "carplay/platform/net_compat.hpp"
#include "carplay/platform/service_contract.hpp"
#include "carplay/platform/vmost_audio_session.hpp"

namespace carplay {
namespace platform {

#ifdef __linux__

namespace {

const char kTag[] = "audio_source";
const int64_t kSettleMs = 3000;        // the audio processor learns about a new source this late
const unsigned kBuildTries = 3U;
const unsigned kRegisterTries = 8U;
const int64_t kTakenCheckMs = 1000;    // after the source was switched off, look at the table
const int kAnswerTimeoutMs = 45000;    // registration, 3 settles, unanswered requests, table reads
const int kStopAnswerMs = 2500;        // while carplayd ends
const int kStopExitMs = 1500;
const unsigned kMaxLogLines = 3000U;

int g_helper_fd = -1;
bool helperStopped() {
    // carplayd went away: end waits early, the clean-up itself is still served.
    struct pollfd p;
    p.fd = g_helper_fd;
    p.events = 0;
    p.revents = 0;
    return ::poll(&p, 1, 0) > 0 && (p.revents & (POLLHUP | POLLERR | POLLNVAL)) != 0;
}

void sendAll(int fd, uint8_t kind, const void* data, size_t len) {
    std::vector<uint8_t> m(1U, kind);
    const uint8_t* b = static_cast<const uint8_t*>(data);
    m.insert(m.end(), b, b + len);
    const ssize_t ignored = ::send(fd, &m[0], m.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
    (void)ignored;
}

struct HelperLog {
    int fd;
    unsigned lines;
    std::deque<std::string> recent;
};

/// iDrive repeats some questions five times a second: a line is only passed on when it is new.
void helperLog(const std::string& line, void* user) {
    HelperLog* l = static_cast<HelperLog*>(user);
    if (std::find(l->recent.begin(), l->recent.end(), line) != l->recent.end() ||
        l->lines >= kMaxLogLines) {
        return;
    }
    ++l->lines;
    l->recent.push_back(line);
    if (l->recent.size() > 12U) {
        l->recent.pop_front();
    }
    sendAll(l->fd, audio_source::kMsgLog, line.data(), std::min<size_t>(line.size(), 400U));
}

class SourceHelper {
public:
    SourceHelper(int fd, const VmostApi* api, const char* car_source_file, bool calls)
        : fd_(fd), log_(), session_(&helperLog, &log_, &helperStopped), registered_ms_(0),
          car_source_file_(car_source_file), noted_ms_(0), calls_(calls) {
        log_.fd = fd;
        log_.lines = 0U;
        g_helper_fd = fd;
        if (api != NULL) {
            session_.setApiOverride(api);
        }
    }

    int loop() {
        bool ready = session_.open();
        // The helper of an earlier carplayd may still be giving the sound back.
        for (unsigned i = 0; ready && !session_.registerSource(); ++i) {
            ready = i + 1U < kRegisterTries && session_.serve(1000, false);
        }
        if (!ready) {
            session_.close();
            sendAll(fd_, audio_source::kMsgNoSource, NULL, 0U);
            // Closing with a request unread would reset the socket and lose that message.
            uint8_t ignored[8];
            ssize_t n;
            do {
                n = ::recv(fd_, ignored, sizeof(ignored), 0);
            } while (n > 0 || (n < 0 && errno == EINTR));
            return 1;
        }
        if (calls_) {
            session_.registerCallSource();
        }
        registered_ms_ = monotonicMillis();
        sendAll(fd_, audio_source::kMsgReady, NULL, 0U);
        bool alive = true;
        while (alive) {
            alive = session_.pump(held_.empty() ? 1000 : 200, fd_);
            noteCarSource();
            if (alive) {
                watchRoutes();
            }
            uint8_t m[8];
            const ssize_t n = ::recv(fd_, m, sizeof(m), MSG_DONTWAIT);
            if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
                break;
            }
            if (n == 3 && alive) {
                const uint16_t route = static_cast<uint16_t>((m[1] << 8) | m[2]);
                const uint8_t r = static_cast<uint8_t>(
                    m[0] == audio_source::kMsgBuild ? build(route) : remove(route));
                noteCarSource();
                sendAll(fd_, audio_source::kMsgAnswer, &r, 1U);
            }
        }
        while (!held_.empty() && session_.connected()) {
            remove(held_[0].route);
        }
        session_.close();
        return alive ? 0 : 1;
    }

private:
    struct Held {
        uint16_t route;
        uint16_t previous;  // the car's source it replaced, 0 = unknown
        unsigned source;    // our source number behind it, 0 = unknown
        bool taken;
        bool paused;        // as told to carplayd
        int64_t quiet_ms;   // since when the source is switched off, 0 = it plays
        Held() : route(0U), previous(0U), source(0U), taken(false), paused(false), quiet_ms(0) {}
    };

    /// The menu plugin needs to know at once, so this does not go through carplayd.
    void noteCarSource() {
        const int64_t asked = session_.source().musicAskedMs();
        if (asked == noted_ms_ || car_source_file_ == NULL) {
            return;
        }
        noted_ms_ = asked;
        char text[32];
        const int n = snprintf(text, sizeof(text), "%ld\n", static_cast<long>(asked));
        const bool ok = writeFileAtomicNoSync(
            car_source_file_, reinterpret_cast<const uint8_t*>(text), static_cast<size_t>(n));
        char line[96];
        snprintf(line, sizeof(line), "the car connects CarPlay's music (at %ld ms)%s",
                 static_cast<long>(asked), ok ? "" : ", but the menu could not be told");
        helperLog(line, &log_);
    }

    std::vector<Held>::iterator find(uint16_t route) {
        std::vector<Held>::iterator it = held_.begin();
        while (it != held_.end() && it->route != route) {
            ++it;
        }
        return it;
    }

    /// Who stands behind `route`.
    const CarPlayAudioSource& sourceOf(uint16_t route) const {
        return route == kAudioRouteCall ? session_.callSource() : session_.source();
    }

    AudioRouteResult build(uint16_t route) {
        const CarPlayAudioSource& source = sourceOf(route);
        const std::vector<Held>::iterator old = find(route);
        Held h;
        if (old != held_.end()) {
            h = *old;
            held_.erase(old);
        }
        std::vector<uint16_t> before;
        session_.readTable(before, false);
        bool was_active[CarPlayAudioSource::kSources + 1U];
        for (unsigned s = 1U; s <= CarPlayAudioSource::kSources; ++s) {
            was_active[s] = source.active(s);
        }
        AudioRouteResult got = kAudioRouteUnavailable;
        for (unsigned i = 0; i < kBuildTries; ++i) {
            const int64_t wait =
                i == 0U ? registered_ms_ + kSettleMs - monotonicMillis() : kSettleMs;
            if (wait > 0 && !session_.serve(wait, false)) {
                return kAudioRouteUnavailable;
            }
            got = session_.request(true, route, false);
            if (got != kAudioRouteRefused || !session_.sourceMissing()) {
                break;
            }
        }
        if (got == kAudioRouteNoAnswer) {
            session_.request(false, route, true);  // it may still be granted late
        }
        if (got != kAudioRouteGranted) {
            return got;
        }
        std::vector<uint16_t> during;
        h.route = route;
        h.taken = false;
        h.quiet_ms = 0;
        if (session_.readTable(during, true)) {
            // A call is laid over what plays: the car goes back to that by itself.
            const uint16_t p =
                route == kAudioRouteCall ? 0U : replacedConnection(before, during, route);
            if (p != 0U) {
                h.previous = p;
            }
        }
        h.source = 0U;
        for (unsigned s = 1U; s <= CarPlayAudioSource::kSources; ++s) {
            if (source.active(s) && !was_active[s]) {
                h.source = s;
            }
        }
        held_.push_back(h);
        return got;
    }

    AudioRouteResult remove(uint16_t route) {
        const std::vector<Held>::iterator it = find(route);
        Held h;
        if (it != held_.end()) {
            h = *it;
            held_.erase(it);
        }
        std::vector<uint16_t> now;
        const bool listed = session_.readTable(now, true);
        if (listed && !hasConnection(now, route)) {
            return kAudioRouteGranted;  // iDrive plays another source: leave it alone
        }
        AudioRouteResult r = kAudioRouteRefused;
        if (h.previous != 0U) {
            // Asking for the earlier source is how iDrive itself ends CarPlay's music.
            r = session_.request(true, h.previous, true);
            session_.serve(500, true);
            if (session_.readTable(now, true) && !hasConnection(now, route)) {
                return r;
            }
        }
        return session_.request(false, route, true);
    }

    /// Tells carplayd when the driver picks another source in iDrive, or CarPlay again.
    void watchRoutes() {
        const int64_t now = monotonicMillis();
        for (size_t i = 0; i < held_.size(); ++i) {
            Held& h = held_[i];
            if (h.source == 0U) {
                continue;
            }
            const CarPlayAudioSource& source = sourceOf(h.route);
            const uint8_t route[2] = {static_cast<uint8_t>(h.route >> 8),
                                      static_cast<uint8_t>(h.route & 0xFFU)};
            if (source.active(h.source)) {
                h.quiet_ms = 0;
                if (h.taken) {
                    h.taken = false;
                    sendAll(fd_, audio_source::kMsgBack, route, 2U);
                }
                const bool paused = source.paused(h.source);
                if (paused != h.paused) {
                    h.paused = paused;
                    sendAll(fd_, paused ? audio_source::kMsgPaused : audio_source::kMsgResumed,
                            route, 2U);
                }
            } else if (h.quiet_ms == 0) {
                h.quiet_ms = now;
            } else if (!h.taken && now - h.quiet_ms >= kTakenCheckMs) {
                std::vector<uint16_t> table;
                if (!session_.readTable(table, false)) {
                    h.quiet_ms = now;
                } else if (!hasConnection(table, h.route)) {
                    h.taken = true;
                    h.paused = false;
                    sendAll(fd_, audio_source::kMsgTaken, route, 2U);
                } else {
                    h.quiet_ms = now;
                }
            }
        }
    }

    int fd_;
    HelperLog log_;
    VmostAudioSession session_;
    int64_t registered_ms_;
    const char* car_source_file_;
    int64_t noted_ms_;  // musicAskedMs() already in the file
    const bool calls_;
    std::vector<Held> held_;
};

struct MutexLock {
    explicit MutexLock(pthread_mutex_t& m) : mutex(m) { pthread_mutex_lock(&mutex); }
    ~MutexLock() { pthread_mutex_unlock(&mutex); }
    pthread_mutex_t& mutex;
};

}  // namespace

int audioSourceHelperLoop(int fd, const VmostApi* api, const char* car_source_file, bool calls) {
    SourceHelper helper(fd, api, car_source_file, calls);
    return helper.loop();
}

int audioSourceHelperMain(const char* fd_text, bool calls) {
    const int fd = fd_text != NULL ? atoi(fd_text) : -1;
    if (fd < 3) {
        return 2;
    }
    prctl(PR_SET_NAME, "cp-audio-source", 0, 0, 0);
    signal(SIGPIPE, SIG_IGN);
    // The socket decides when to leave, so the sound is tidied up when carplayd gets a signal.
    signal(SIGTERM, SIG_IGN);
    signal(SIGINT, SIG_IGN);
    return audioSourceHelperLoop(fd, NULL, contract::kCarSourceFile, calls);
}

struct SourceAudioRouteRunner::Impl {
    AudioRouteRunner* fallback;
    SubprocessAudioRouteRunner default_fallback;
    pthread_mutex_t run_mutex;    // one request at a time, also held by start() / stop()
    pthread_mutex_t event_mutex;  // events
    int fd;
    pid_t pid;
    bool no_source;
    bool calls;
    bool test_socket;
    bool stopped;
    int64_t stop_begun_ms;  // under event_mutex, 0 = not stopping
    std::vector<AudioRouteEvent> events;

    Impl()
        : fallback(NULL), default_fallback(), fd(-1), pid(-1), no_source(false), calls(false), test_socket(false),
          stopped(false), stop_begun_ms(0) {
        pthread_mutex_init(&run_mutex, NULL);
        pthread_mutex_init(&event_mutex, NULL);
    }
    ~Impl() {
        pthread_mutex_destroy(&run_mutex);
        pthread_mutex_destroy(&event_mutex);
    }

    int64_t stopBegun() {
        MutexLock lock(event_mutex);
        return stop_begun_ms;
    }

    bool spawnLocked() {
        closeLocked();
        std::string why;
        const std::string exe = selfHelperExecutable(&why);
        int sv[2];
        if (exe.empty() || ::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) != 0) {
            CARPLAY_LOG_WARN(kTag, "cannot start the audio source helper: %s",
                             exe.empty() ? why.c_str() : strerror(errno));
            return false;
        }
        char name[] = "cp-audio-source";
        char flag[32];
        strncpy(flag, audio_source::kHelperFlag, sizeof(flag) - 1U);
        flag[sizeof(flag) - 1U] = '\0';
        char number[] = "3";
        char extra[16];
        strncpy(extra, audio_source::kCallSourceArg, sizeof(extra) - 1U);
        extra[sizeof(extra) - 1U] = '\0';
        char* const argv[] = {name, flag, number, calls ? extra : NULL, NULL};
        const pid_t child = ::fork();
        if (child == 0) {
            // Only async-signal-safe calls: carplayd has threads.
            if (sv[1] == 3) {
                if (::fcntl(3, F_SETFD, 0) != 0) {
                    ::_exit(127);
                }
            } else if (::dup2(sv[1], 3) < 0) {
                ::_exit(127);
            }
            for (int f = 4; f < 1024; ++f) {
                ::close(f);
            }
            ::execv(exe.c_str(), argv);
            ::_exit(127);
        }
        ::close(sv[1]);
        if (child < 0) {
            CARPLAY_LOG_WARN(kTag, "cannot start the audio source helper: %s", strerror(errno));
            ::close(sv[0]);
            return false;
        }
        fd = sv[0];
        pid = child;
        no_source = false;
        return true;
    }

    void closeLocked() {
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
        if (pid > 0) {
            // The helper gives back what it holds first; its own waits are bounded.
            const bool stopping = stopBegun() != 0;
            const int64_t end = monotonicMillis() + (stopping ? kStopExitMs : 20000);
            while (::waitpid(pid, NULL, WNOHANG) == 0) {
                if (monotonicMillis() > end) {
                    if (stopping) {
                        break;  // it goes on without us
                    }
                    ::kill(pid, SIGKILL);
                    ::waitpid(pid, NULL, 0);
                    break;
                }
                ::usleep(20000);
            }
            pid = -1;
        }
    }

    /// Handles one waiting message. 1 = answer (in `r`), 0 = other message, -1 = nothing there,
    /// -2 = the helper is gone.
    int receiveLocked(AudioRouteResult& r) {
        uint8_t b[512];
        const ssize_t n = ::recv(fd, b, sizeof(b), MSG_DONTWAIT);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
            return -1;
        }
        if (n <= 0) {
            return -2;
        }
        switch (b[0]) {
            case audio_source::kMsgLog:
                CARPLAY_LOG_INFO(kTag, "%s", std::string(b + 1, b + n).c_str());
                break;
            case audio_source::kMsgReady:
                break;
            case audio_source::kMsgNoSource:
                no_source = true;
                break;
            case audio_source::kMsgAnswer:
                if (n == 2 && b[1] <= static_cast<uint8_t>(kAudioRouteHelperFailed)) {
                    r = static_cast<AudioRouteResult>(b[1]);
                    return 1;
                }
                break;
            case audio_source::kMsgTaken:
            case audio_source::kMsgBack:
            case audio_source::kMsgPaused:
            case audio_source::kMsgResumed:
                if (n == 3) {
                    AudioRouteEvent e;
                    e.kind = b[0] == audio_source::kMsgTaken    ? AudioRouteEvent::kTaken
                             : b[0] == audio_source::kMsgBack   ? AudioRouteEvent::kBack
                             : b[0] == audio_source::kMsgPaused ? AudioRouteEvent::kPaused
                                                                : AudioRouteEvent::kResumed;
                    e.route = static_cast<uint16_t>((b[1] << 8) | b[2]);
                    MutexLock lock(event_mutex);
                    events.push_back(e);
                }
                break;
            default:
                break;
        }
        return 0;
    }
};

SourceAudioRouteRunner::SourceAudioRouteRunner(AudioRouteRunner* fallback) : impl_(new Impl()) {
    impl_->fallback = fallback != NULL ? fallback : &impl_->default_fallback;
}

SourceAudioRouteRunner::~SourceAudioRouteRunner() {
    stop();
    delete impl_;
}

void SourceAudioRouteRunner::setCallSource(bool on) {
    MutexLock lock(impl_->run_mutex);
    impl_->calls = on;
}

void SourceAudioRouteRunner::beginStop() {
    MutexLock lock(impl_->event_mutex);
    if (impl_->stop_begun_ms == 0) {
        impl_->stop_begun_ms = monotonicMillis();
    }
}

bool SourceAudioRouteRunner::start() {
    MutexLock lock(impl_->run_mutex);
    {
        MutexLock events(impl_->event_mutex);
        impl_->stop_begun_ms = 0;
    }
    impl_->stopped = false;
    return impl_->spawnLocked();
}

void SourceAudioRouteRunner::stop() {
    beginStop();
    MutexLock lock(impl_->run_mutex);
    impl_->stopped = true;
    impl_->closeLocked();
}

void SourceAudioRouteRunner::attachForTest(int fd) {
    MutexLock lock(impl_->run_mutex);
    impl_->closeLocked();
    impl_->fd = fd;
    impl_->test_socket = true;
}

AudioRouteResult SourceAudioRouteRunner::run(bool build, uint16_t route, std::string& detail) {
    detail.clear();
    MutexLock lock(impl_->run_mutex);
    if (impl_->stopped || (build && impl_->stopBegun() != 0)) {
        return kAudioRouteHelperFailed;
    }
    AudioRouteResult result = kAudioRouteHelperFailed;
    if (!impl_->no_source && impl_->fd < 0 && !impl_->test_socket && build) {
        impl_->spawnLocked();  // it ended, e.g. with vmostd
    }
    if (!impl_->no_source && impl_->fd >= 0) {
        const uint8_t m[3] = {build ? audio_source::kMsgBuild : audio_source::kMsgRemove,
                              static_cast<uint8_t>(route >> 8), static_cast<uint8_t>(route & 0xFFU)};
        bool gone = ::send(impl_->fd, m, sizeof(m), MSG_NOSIGNAL) != static_cast<ssize_t>(sizeof(m));
        const int64_t end = monotonicMillis() + kAnswerTimeoutMs;
        for (;;) {
            const int got = impl_->receiveLocked(result);
            if (got == 1) {
                return result;
            }
            if (impl_->no_source) {
                break;
            }
            if (got == -2) {
                gone = true;
                break;
            }
            if (got == -1) {
                int64_t left = end - monotonicMillis();
                const int64_t stopping = impl_->stopBegun();
                if (stopping != 0) {
                    left = build ? 0
                                 : std::min(left, stopping + kStopAnswerMs - monotonicMillis());
                }
                if (gone || left <= 0) {
                    break;
                }
                struct pollfd p;
                p.fd = impl_->fd;
                p.events = POLLIN;
                p.revents = 0;
                ::poll(&p, 1, static_cast<int>(std::min<int64_t>(left, 200)));
            }
        }
        impl_->closeLocked();
        detail = gone ? "the audio source helper ended" : "the audio source helper did not answer";
    }
    if (impl_->no_source) {
        // BMW's own CarPlay is the source (cars with the FSC).
        return impl_->fallback->run(build, route, detail);
    }
    return kAudioRouteHelperFailed;
}

void SourceAudioRouteRunner::poll(std::vector<AudioRouteEvent>& out) {
    out.clear();
    if (pthread_mutex_trylock(&impl_->run_mutex) == 0) {
        AudioRouteResult ignored;
        for (int i = 0; impl_->fd >= 0 && i < 64; ++i) {
            const int got = impl_->receiveLocked(ignored);
            if (got == -2 || impl_->no_source) {
                impl_->closeLocked();
            }
            if (got < 0) {
                break;
            }
        }
        pthread_mutex_unlock(&impl_->run_mutex);
    }
    MutexLock lock(impl_->event_mutex);
    out.swap(impl_->events);
}

#else

int audioSourceHelperLoop(int, const VmostApi*, const char*, bool) { return 1; }
int audioSourceHelperMain(const char*, bool) { return 1; }

struct SourceAudioRouteRunner::Impl {};
SourceAudioRouteRunner::SourceAudioRouteRunner(AudioRouteRunner*) : impl_(NULL) {}
SourceAudioRouteRunner::~SourceAudioRouteRunner() {}
void SourceAudioRouteRunner::setCallSource(bool) {}
bool SourceAudioRouteRunner::start() { return false; }
void SourceAudioRouteRunner::stop() {}
void SourceAudioRouteRunner::attachForTest(int) {}
AudioRouteResult SourceAudioRouteRunner::run(bool, uint16_t, std::string&) {
    return kAudioRouteHelperFailed;
}
void SourceAudioRouteRunner::poll(std::vector<AudioRouteEvent>& out) { out.clear(); }

#endif

}  // namespace platform
}  // namespace carplay
