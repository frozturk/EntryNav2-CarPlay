// Menu "Car speakers": the long-lived audio source helper against a small model of the car's
// ConnectionMaster, the carplayd side of its socket, and both together.

#include "carplay/platform/audio_source_helper.hpp"
#include "carplay/platform/net_compat.hpp"
#include "carplay/platform/thread.hpp"
#include "carplay/platform/vmost_client.hpp"
#include "test_support.hpp"

#include <string.h>

#ifdef __linux__
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <deque>
#include <string>
#include <vector>

#ifdef __linux__

namespace plat = carplay::platform;

namespace {

/// The car: 0x001 (radio) plays until CarPlay's 0x315 is asked for.
struct Car {
    struct Msg {
        uint8_t fblock;
        uint8_t inst;
        uint16_t fkt;
        uint32_t op;
        std::vector<uint8_t> data;
    };

    plat::Mutex mu;
    plat::VmostCallback cb;
    void* user;
    int pipe_fd[2];
    std::deque<Msg> out;
    std::vector<uint16_t> table;
    std::vector<std::string> asked;  // "+315", "-315", "+001"
    unsigned missing_answers;        // 07 01 this many times before granting
    bool refuse;
    bool silent;
    bool registered;
    bool registered_calls;
    int register_failures;
    uint8_t handle[2];
    uint16_t granting;

    Car() : cb(NULL), user(NULL), missing_answers(0U), refuse(false), silent(false),
            registered(false), registered_calls(false),
            register_failures(0), granting(0U) {
        table.push_back(0x001U);
        if (::pipe(pipe_fd) != 0) {
            pipe_fd[0] = pipe_fd[1] = -1;
        }
        ::fcntl(pipe_fd[0], F_SETFL, O_NONBLOCK);
    }
    ~Car() {
        ::close(pipe_fd[0]);
        ::close(pipe_fd[1]);
    }

    void queueLocked(uint8_t fb, uint8_t inst, uint16_t fkt, uint32_t op, const std::string& hex) {
        Msg m;
        m.fblock = fb;
        m.inst = inst;
        m.fkt = fkt;
        m.op = op;
        m.data = test_support::hexToBytes(hex);
        out.push_back(m);
        const char c = 1;
        const ssize_t ignored = ::write(pipe_fd[1], &c, 1);
        (void)ignored;
    }
    std::string handleHex() const {
        static const char kHex[] = "0123456789abcdef";
        std::string s;
        for (int i = 0; i < 2; ++i) {
            s += kHex[handle[i] >> 4];
            s += kHex[handle[i] & 15];
        }
        return s;
    }

    void onSend(const plat::VmostMsgOut& m) {
        plat::LockGuard lock(mu);
        const std::vector<uint8_t> d(m.data, m.data + m.len);
        if (m.fblock == 0x03U && m.fkt == 0xC03U) {
            std::string hex = "0000";
            for (size_t i = 0; i < table.size(); ++i) {
                hex += table[i] == 0x315U ? "031503" : table[i] == 0x317U ? "031703" : "000103";
            }
            queueLocked(0x03U, 0x00U, 0xC03U, plat::kMostOpStatus, hex);
        } else if (m.fblock == 0x03U && d.size() == 4U) {
            const uint16_t route = static_cast<uint16_t>((d[2] << 8) | d[3]);
            handle[0] = d[0];
            handle[1] = d[1];
            const bool build = m.fkt == plat::kFktBuildHighSyncConnection;
            asked.push_back(std::string(build ? "+" : "-") + (route == 0x315U ? "315" : route == 0x317U ? "317" : "001"));
            if (silent) {
                return;
            }
            if (route == 0x317U) {
                callLocked(build, m.fkt);
            } else if (!build) {
                table.clear();
                queueLocked(0x03U, 0x00U, m.fkt, plat::kMostOpResultAck, handleHex());
            } else if (route == 0x001U) {
                pickRadioLocked();
                queueLocked(0x03U, 0x00U, m.fkt, plat::kMostOpResultAck, handleHex() + "0001");
            } else if (refuse) {
                queueLocked(0x03U, 0x00U, m.fkt, plat::kMostOpErrorAck, handleHex() + "07020315");
            } else if (missing_answers > 0U || !registered) {
                missing_answers -= missing_answers > 0U ? 1U : 0U;
                queueLocked(0x03U, 0x00U, m.fkt, plat::kMostOpErrorAck, handleHex() + "07010315");
            } else {
                granting = 0x315U;
                queueLocked(0x24U, 0x70U, 0x101U, 2U, "02");
            }
        } else if (m.fblock == 0xF3U && !d.empty() && d[0] == 0x50U) {
            queueLocked(0xF3U, 0x08U, m.fkt, 0xCU, m.fkt == 0x200U ? "500401020809" : "500401");
        } else if (m.fblock == 0x50U && m.fkt == 0x101U && m.op == 0xCU) {
            queueLocked(0x50U, 0x04U, 0x103U, 2U, "0102");
        } else if (m.fblock == 0x50U && m.fkt == 0x103U && m.op == 0xCU && d[1] == 2U) {
            table.push_back(0x317U);
            queueLocked(0x03U, 0x00U, plat::kFktBuildHighSyncConnection, plat::kMostOpResultAck,
                        handleHex() + "0317");
        } else if (m.fblock == 0xF3U && m.fkt == 0x200U) {
            queueLocked(0xF3U, 0x08U, 0x200U, 0xCU, "2470020400010203");
        } else if (m.fblock == 0xF3U && m.fkt == 0x201U) {
            queueLocked(0xF3U, 0x08U, 0x201U, 0xCU, "247002");
        } else if (m.fblock == 0x24U && m.fkt == 0x101U && m.op == 0xCU && granting != 0U) {
            queueLocked(0x24U, 0x70U, 0x103U, 2U, "0202");
        } else if (m.fblock == 0x24U && m.fkt == 0x103U && granting != 0U) {
            granting = 0U;
            table.assign(1U, 0x315U);
            queueLocked(0x03U, 0x00U, plat::kFktBuildHighSyncConnection, plat::kMostOpResultAck,
                        handleHex() + "0315");
        }
    }
    /// A call lies over what plays: that is paused, and comes back by itself.
    void callLocked(bool build, uint16_t fkt) {
        const bool under = table[0] == 0x315U;
        if (build && !registered_calls) {
            queueLocked(0x03U, 0x00U, fkt, plat::kMostOpErrorAck, handleHex() + "07010317");
            return;
        }
        if (under) {
            queueLocked(0x24U, 0x70U, 0x103U, 2U, build ? "0201" : "0202");
        }
        if (build) {
            queueLocked(0x50U, 0x04U, 0x101U, 2U, "01");
            return;
        }
        table.resize(1U);
        queueLocked(0x50U, 0x04U, 0x103U, 2U, "0100");
        queueLocked(0x50U, 0x04U, 0x102U, 2U, "01");
        queueLocked(0x03U, 0x00U, fkt, plat::kMostOpResultAck, handleHex());
    }
    void pickRadioLocked() {
        table.assign(1U, 0x001U);
        queueLocked(0x24U, 0x70U, 0x103U, 2U, "0200");
        queueLocked(0x24U, 0x70U, 0x102U, 2U, "02");
    }
    void pickRadio() {
        plat::LockGuard lock(mu);
        pickRadioLocked();
    }
    void pickCarPlay() {
        plat::LockGuard lock(mu);
        table.assign(1U, 0x315U);
        queueLocked(0x24U, 0x70U, 0x101U, 2U, "02");
        queueLocked(0x24U, 0x70U, 0x103U, 2U, "0202");
    }
    /// A call: CarPlay stays connected but is not heard.
    void pauseCarPlay(bool on) {
        plat::LockGuard lock(mu);
        queueLocked(0x24U, 0x70U, 0x103U, 2U, on ? "0201" : "0202");
    }
    std::string askedText() {
        plat::LockGuard lock(mu);
        std::string s;
        for (size_t i = 0; i < asked.size(); ++i) {
            s += (i != 0U ? " " : "") + asked[i];
        }
        return s;
    }
    bool plays(uint16_t route) {
        plat::LockGuard lock(mu);
        return table.size() == 1U && table[0] == route;
    }
    bool isRegistered() {
        plat::LockGuard lock(mu);
        return registered;
    }
};

Car* g_car = NULL;

int carConnect(plat::VmostCallback cb, void* user, int) {
    g_car->cb = cb;
    g_car->user = user;
    return 0;
}
int carOk(uint8_t, uint8_t) { return 0; }
int carFd(int* fd) {
    *fd = g_car->pipe_fd[0];
    return 0;
}
int carProcess() {
    for (;;) {
        Car::Msg m;
        {
            plat::LockGuard lock(g_car->mu);
            char c[64];
            const ssize_t ignored = ::read(g_car->pipe_fd[0], c, sizeof(c));
            (void)ignored;
            if (g_car->out.empty()) {
                return 0;
            }
            m = g_car->out.front();
            g_car->out.pop_front();
        }
        uint8_t raw[48];
        memset(raw, 0, sizeof(raw));
        const uint16_t addr = 0x0100U;
        const uint16_t len = static_cast<uint16_t>(m.data.size());
        const uint8_t* dp = m.data.empty() ? NULL : &m.data[0];
        memcpy(raw + 0, &addr, 2);
        raw[2] = m.fblock;
        raw[3] = m.inst;
        memcpy(raw + 4, &m.fkt, 2);
        memcpy(raw + 8, &m.op, 4);
        memcpy(raw + 12, &len, 2);
        memcpy(raw + 16, &dp, sizeof(dp));
        g_car->cb(raw, g_car->user);
    }
}
int carDisconnect() { return 0; }
int carSend(void* msg) {
    g_car->onSend(*static_cast<const plat::VmostMsgOut*>(msg));
    return 0;
}
int carRegister(uint8_t fb, uint8_t inst) {
    plat::LockGuard lock(g_car->mu);
    if (fb == 0x50U && inst == 0x04U) {
        g_car->registered_calls = true;
        return 0;
    }
    if (g_car->register_failures > 0) {
        --g_car->register_failures;
        return -1;
    }
    g_car->registered = fb == 0x24U && inst == 0x70U;
    return 0;
}
int carDeregister(uint8_t fb, uint8_t) {
    plat::LockGuard lock(g_car->mu);
    (fb == 0x50U ? g_car->registered_calls : g_car->registered) = false;
    return 0;
}

plat::VmostApi carApi() {
    plat::VmostApi a;
    a.connect = &carConnect;
    a.shadowRegister = &carOk;
    a.shadowDeregister = &carOk;
    a.fileDescriptorGet = &carFd;
    a.processMessages = &carProcess;
    a.disconnect = &carDisconnect;
    a.send = &carSend;
    a.fblockRegister = &carRegister;
    a.fblockDeregister = &carDeregister;
    return a;
}

/// The helper in a thread, with the runner at the other end of its socket.
struct Rig {
    Car car;
    plat::VmostApi api;
    plat::SourceAudioRouteRunner* runner;
    plat::Thread thread;
    int helper_fd;
    std::string car_source_file;
    bool calls;

    explicit Rig(plat::AudioRouteRunner* fallback = NULL) : api(carApi()), runner(NULL), helper_fd(-1),
                                                         calls(false) {
        g_car = &car;
        runner = new plat::SourceAudioRouteRunner(fallback);
    }
    bool start() {
        int sv[2];
        if (::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) != 0) {
            return false;
        }
        runner->attachForTest(sv[0]);
        helper_fd = sv[1];
        return thread.start(&Rig::loop, this);
    }
    static void loop(void* arg) {
        Rig* r = static_cast<Rig*>(arg);
        plat::audioSourceHelperLoop(r->helper_fd, &r->api,
                                    r->car_source_file.empty() ? NULL : r->car_source_file.c_str(),
                                    r->calls);
        ::close(r->helper_fd);
    }
    void finish() {
        delete runner;  // closes the socket: the helper tidies up and ends
        runner = NULL;
        thread.join();
    }
    ~Rig() {
        finish();
        g_car = NULL;
    }
    bool waitEvent(plat::AudioRouteEvent::Kind kind, int timeout_ms) {
        const int64_t end = plat::monotonicMillis() + timeout_ms;
        while (plat::monotonicMillis() < end) {
            std::vector<plat::AudioRouteEvent> ev;
            runner->poll(ev);
            for (size_t i = 0; i < ev.size(); ++i) {
                if (ev[i].kind == kind && ev[i].route == 0x315U) {
                    return true;
                }
            }
            ::usleep(10000);
        }
        return false;
    }
};

class CountingRunner : public plat::AudioRouteRunner {
public:
    CountingRunner() : calls(0U) {}
    virtual plat::AudioRouteResult run(bool, uint16_t, std::string&) {
        ++calls;
        return plat::kAudioRouteGranted;
    }
    unsigned calls;
};

struct BuildCall {
    plat::SourceAudioRouteRunner* runner;
    plat::AudioRouteResult result;
    static void run(void* arg) {
        BuildCall* b = static_cast<BuildCall*>(arg);
        std::string detail;
        b->result = b->runner->run(true, 0x315U, detail);
    }
};

}  // namespace

TEST_CASE(carPlayReplacesTheRadioAndGivesItBack) {
    Rig rig;
    REQUIRE(rig.start());
    std::string detail;
    CHECK_EQ(plat::kAudioRouteGranted, rig.runner->run(true, 0x315U, detail));
    CHECK(rig.car.plays(0x315U));
    CHECK_EQ(plat::kAudioRouteGranted, rig.runner->run(false, 0x315U, detail));
    CHECK(rig.car.plays(0x001U));
    CHECK_EQ(std::string("+315 +001"), rig.car.askedText());
    rig.finish();
    CHECK(!rig.car.isRegistered());
    CHECK_EQ(std::string("+315 +001"), rig.car.askedText());
}

TEST_CASE(lateRegistrationIsRetried) {
    Rig rig;
    rig.car.missing_answers = 1U;  // the audio processor does not know the new source yet
    rig.car.register_failures = 1;  // an earlier helper still has it
    REQUIRE(rig.start());
    std::string detail;
    CHECK_EQ(plat::kAudioRouteGranted, rig.runner->run(true, 0x315U, detail));
    CHECK_EQ(std::string("+315 +315"), rig.car.askedText());
}

TEST_CASE(refusalIsReportedWithoutRetries) {
    Rig rig;
    rig.car.refuse = true;
    REQUIRE(rig.start());
    std::string detail;
    CHECK_EQ(plat::kAudioRouteRefused, rig.runner->run(true, 0x315U, detail));
    CHECK_EQ(std::string("+315"), rig.car.askedText());
    CHECK(rig.car.plays(0x001U));
}

TEST_CASE(driverPicksRadioAndCarPlayAgain) {
    Rig rig;
    REQUIRE(rig.start());
    std::string detail;
    REQUIRE(rig.runner->run(true, 0x315U, detail) == plat::kAudioRouteGranted);
    rig.car.pickRadio();
    CHECK(rig.waitEvent(plat::AudioRouteEvent::kTaken, 4000));
    rig.car.pickCarPlay();
    CHECK(rig.waitEvent(plat::AudioRouteEvent::kBack, 4000));
    rig.car.pickRadio();
    CHECK(rig.waitEvent(plat::AudioRouteEvent::kTaken, 4000));
    // The end leaves the radio alone.
    rig.finish();
    CHECK(rig.car.plays(0x001U));
    CHECK_EQ(std::string("+315"), rig.car.askedText());
}

TEST_CASE(carConnectingTheMusicIsNoted) {
    // As in the car: 24.70 is back after a restart, and iDrive connects CarPlay's music unasked.
    char path[64];
    snprintf(path, sizeof(path), "/tmp/cp-car-source-%d", static_cast<int>(getpid()));
    ::unlink(path);
    Rig rig;
    rig.car_source_file = path;
    REQUIRE(rig.start());
    const int64_t end = plat::monotonicMillis() + 6000;
    while (!rig.car.isRegistered() && plat::monotonicMillis() < end) {
        ::usleep(10000);
    }
    const long before = static_cast<long>(plat::monotonicMillis());
    {
        plat::LockGuard lock(rig.car.mu);
        rig.car.queueLocked(0x24U, 0x70U, 0xCE5U, plat::kMostOpStartResultAck, "a601a51900850800");
    }
    ::usleep(300000);
    CHECK(::access(path, F_OK) != 0);  // another connection
    {
        plat::LockGuard lock(rig.car.mu);
        rig.car.queueLocked(0x24U, 0x70U, 0xCE5U, plat::kMostOpStartResultAck, "a601a519031500");
    }
    while (::access(path, F_OK) != 0 && plat::monotonicMillis() < end) {
        ::usleep(10000);
    }
    long at = 0;
    FILE* f = fopen(path, "r");
    REQUIRE(f != NULL);
    CHECK_EQ(1, fscanf(f, "%ld", &at));
    fclose(f);
    CHECK(at >= before + 300 && at <= static_cast<long>(plat::monotonicMillis()));
    ::unlink(path);
}

TEST_CASE(pauseDuringACallIsReported) {
    Rig rig;
    REQUIRE(rig.start());
    std::string detail;
    REQUIRE(rig.runner->run(true, 0x315U, detail) == plat::kAudioRouteGranted);
    // Every call, although the car's lines are the same each time.
    for (int i = 0; i < 2; ++i) {
        rig.car.pauseCarPlay(true);
        CHECK(rig.waitEvent(plat::AudioRouteEvent::kPaused, 4000));
        rig.car.pauseCarPlay(false);
        CHECK(rig.waitEvent(plat::AudioRouteEvent::kResumed, 4000));
    }
}

TEST_CASE(callRouteHasItsOwnSource) {
    Rig rig;
    rig.calls = true;
    REQUIRE(rig.start());
    std::string detail;
    REQUIRE(rig.runner->run(true, 0x315U, detail) == plat::kAudioRouteGranted);
    for (int i = 0; i < 2; ++i) {
        CHECK_EQ(plat::kAudioRouteGranted, rig.runner->run(true, plat::kAudioRouteCall, detail));
        CHECK(rig.waitEvent(plat::AudioRouteEvent::kPaused, 4000));
        CHECK_EQ(plat::kAudioRouteGranted, rig.runner->run(false, plat::kAudioRouteCall, detail));
        CHECK(rig.waitEvent(plat::AudioRouteEvent::kResumed, 4000));
        CHECK(rig.car.plays(0x315U));
    }
    // The music is not asked for again: the car goes back to it by itself.
    CHECK_EQ(std::string("+315 +317 -317 +317 -317"), rig.car.askedText());
    rig.finish();
    plat::LockGuard lock(rig.car.mu);
    CHECK(!rig.car.registered_calls);
}

TEST_CASE(helperGivesTheSoundBackWhenCarplaydDies) {
    Rig rig;
    REQUIRE(rig.start());
    std::string detail;
    REQUIRE(rig.runner->run(true, 0x315U, detail) == plat::kAudioRouteGranted);
    rig.finish();
    CHECK(rig.car.plays(0x001U));
    CHECK(!rig.car.isRegistered());
}

TEST_CASE(withoutTheSourceTheOldWayIsUsed) {
    CountingRunner fallback;
    Rig rig(&fallback);
    rig.car.register_failures = 100;  // BMW's own CarPlay has it
    REQUIRE(rig.start());
    std::string detail;
    CHECK_EQ(plat::kAudioRouteGranted, rig.runner->run(true, 0x315U, detail));
    CHECK_EQ(1U, fallback.calls);
    CHECK_EQ(plat::kAudioRouteGranted, rig.runner->run(false, 0x315U, detail));
    CHECK_EQ(2U, fallback.calls);
    CHECK_EQ(std::string(""), rig.car.askedText());
}

TEST_CASE(stoppingDoesNotWaitForAnUnansweredBuild) {
    Rig rig;
    rig.car.silent = true;
    REQUIRE(rig.start());
    BuildCall call;
    call.runner = rig.runner;
    call.result = plat::kAudioRouteGranted;
    plat::Thread t;
    REQUIRE(t.start(&BuildCall::run, &call));
    const int64_t asked_by = plat::monotonicMillis() + 6000;
    while (rig.car.askedText().empty() && plat::monotonicMillis() < asked_by) {
        ::usleep(10000);
    }
    CHECK_EQ(std::string("+315"), rig.car.askedText());
    const int64_t t0 = plat::monotonicMillis();
    rig.runner->beginStop();
    t.join();
    rig.runner->stop();
    CHECK(plat::monotonicMillis() - t0 < 2000);
    CHECK(call.result != plat::kAudioRouteGranted);
    std::string detail;
    CHECK(rig.runner->run(true, 0x315U, detail) != plat::kAudioRouteGranted);
    {
        plat::LockGuard lock(rig.car.mu);
        rig.car.silent = false;
    }
    rig.finish();
    CHECK(!rig.car.isRegistered());
}

#endif  // __linux__

int main() { return test_support::runAll("test_audio_source_helper"); }
