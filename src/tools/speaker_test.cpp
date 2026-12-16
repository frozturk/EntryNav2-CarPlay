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
#include "carplay/platform/vmost_audio_session.hpp"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <math.h>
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
const unsigned kHardStopSec = 150U;
const int64_t kSettleMs = 3000;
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

void sayLine(const std::string& line, void*) { say(line); }
bool stopWanted() { return g_stop != 0; }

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

bool playBeeps(VmostAudioSession& bench, const AlsaApi& api) {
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
    VmostAudioSession bench(&sayLine, NULL, &stopWanted);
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
            previous = replacedConnection(before, during, kAudioRouteMedia);
        }
        played = playBeeps(bench, alsa_lib.api());
        if (previous == 0U && bench.readTable(during, true)) {
            previous = replacedConnection(before, during, kAudioRouteMedia);  // it may have left the list a little later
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
        if (bench.readTable(after, true) && hasConnection(after, kAudioRouteMedia)) {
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
