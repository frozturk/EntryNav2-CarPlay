#include "carplay/platform/factory_voice.hpp"
#include "carplay/platform/log.hpp"
#include "carplay/platform/thread.hpp"

#include <atomic>

#ifdef __linux__
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <errno.h>
#include <string>
#endif

namespace carplay { namespace platform {
namespace { std::atomic<bool> g_ready(false); }
bool factoryVoiceReady() { return g_ready.load(); }
#ifdef __linux__
bool factoryVoiceEnabled() {
    const char* v = getenv("ENTRYNAV2_FACTORY_CALL");
    return v && !strcmp(v, "mic");
}
void factoryVoicePause() { usleep(5000); }

namespace {
std::string defaultHelper() {
    char path[1024];
    const ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 1);
    if (n <= 0 || n >= static_cast<ssize_t>(sizeof(path) - 1)) return std::string();
    const std::string exe(path, static_cast<size_t>(n));
    const size_t slash = exe.rfind('/');
    return slash == std::string::npos ? std::string() : exe.substr(0, slash + 1) + "bmw_voice";
}

/// True once the child has been reaped (or was never ours to wait for).
bool waitForExit(pid_t child, unsigned timeout_ms, int& status) {
    for (unsigned waited = 0;; waited += 50U) {
        const pid_t done = waitpid(child, &status, WNOHANG);
        if (done == child || (done < 0 && errno != EINTR)) return true;
        if (waited >= timeout_ms) return false;
        usleep(50000);
    }
}
}  // namespace

bool FactoryVoice::begin() {
    if (!factoryVoiceEnabled() || child_ >= 0) return false;
    const std::string helper = helper_.empty() ? defaultHelper() : helper_;
    if (helper.empty()) return false;
    int ctl[2], response[2];
    if (pipe2(ctl,O_CLOEXEC)) return false;
    if (pipe2(response,O_CLOEXEC)) { close(ctl[0]); close(ctl[1]); return false; }
    posix_spawn_file_actions_t actions;
    int err=posix_spawn_file_actions_init(&actions);
    bool init=err==0;
    if (!err) err=posix_spawn_file_actions_adddup2(&actions,ctl[0],0);
    if (!err) err=posix_spawn_file_actions_adddup2(&actions,response[1],1);
    char arg[]="--call";
    char libs[]="LD_LIBRARY_PATH=/opt/isp/speech/lib:/usr/local/lib:/usr/lib:/lib";
    char dirs[]="PATH=/bin:/usr/bin";
    char* args[]={const_cast<char*>(helper.c_str()),arg,NULL};
    char* env[]={libs,dirs,NULL};
    pid_t pid=-1;
    if (!err) err=posix_spawn(&pid,helper.c_str(),&actions,NULL,args,env);
    if (init) posix_spawn_file_actions_destroy(&actions);
    close(ctl[0]); close(response[1]);
    if (err) { close(ctl[1]); close(response[0]); return false; }
    child_=pid; control_=ctl[1];
    // Child keeps the profile open only while the microphone worker owns the pipe.
    std::string reply;
    for (int t=0;t<45;++t) {
        struct pollfd fd={response[0],POLLIN,0};
        int r=poll(&fd,1,100);
        if (!r || (r<0 && errno==EINTR)) continue;
        if (r<0) break;
        char buf[192];
        const ssize_t n=read(response[0],buf,sizeof(buf));
        if (n<=0) break;
        reply.append(buf,n);
        if (reply.find("FACTORY_READY\n")!=std::string::npos) {
            close(response[0]);
            g_ready.store(true);
            CARPLAY_LOG_INFO("factory_voice","BMW hands-free profile ready");
            return true;
        }
    }
    close(response[0]);
    CARPLAY_LOG_ERROR("factory_voice","profile unavailable: %.240s",reply.c_str());
    end();
    return false;
}
void FactoryVoice::end() {
    if (child_<0) return;
    g_ready.store(false);
    close(control_); control_=-1;
    // Closing its input asks the helper to release the profile. SIGTERM asks again. A helper that
    // is stuck inside BMW's library ignores both, and must not outlive the call.
    int status = -1;
    if (!waitForExit(child_, 4000U, status)) {
        CARPLAY_LOG_WARN("factory_voice", "helper still running, sending SIGTERM");
        kill(child_, SIGTERM);
        if (!waitForExit(child_, 1000U, status)) {
            CARPLAY_LOG_ERROR("factory_voice", "helper stuck, killing it");
            kill(child_, SIGKILL);
            while (waitpid(child_, &status, 0) < 0 && errno == EINTR) {
            }
        }
    }
    if (status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        CARPLAY_LOG_INFO("factory_voice","BMW hands-free profile released");
    } else {
        CARPLAY_LOG_WARN("factory_voice","check profile release, status=%d",status);
    }
    child_=-1;
}
#else
bool factoryVoiceEnabled() { return false; }
void factoryVoicePause() {}
bool FactoryVoice::begin() { return false; }
void FactoryVoice::end() {}
#endif
} }
