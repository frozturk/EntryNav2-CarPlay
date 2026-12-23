#include "carplay/platform/factory_voice.hpp"
#include "carplay/platform/log.hpp"
#include "carplay/platform/thread.hpp"

#ifdef __linux__
#include <fcntl.h>
#include <poll.h>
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
#ifdef __linux__
bool factoryVoiceEnabled() {
    const char* v = getenv("ENTRYNAV2_FACTORY_CALL");
    return v && !strcmp(v, "mic");
}
void factoryVoicePause() { usleep(5000); }

bool FactoryVoice::begin() {
    if (!factoryVoiceEnabled() || child_ >= 0) return false;
    char path[1024];
    ssize_t n=readlink("/proc/self/exe",path,sizeof(path)-1);
    if (n<=0 || n>=static_cast<ssize_t>(sizeof(path)-1)) return false;
    path[n]=0;
    char* slash=strrchr(path,'/');
    if (!slash) return false;
    slash[1]=0;
    std::string helper=std::string(path)+"bmw_voice";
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
        n=read(response[0],buf,sizeof(buf));
        if (n<=0) break;
        reply.append(buf,n);
        if (reply.find("FACTORY_READY\n")!=std::string::npos) {
            close(response[0]);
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
    close(control_); control_=-1;
    int status=0;
    pid_t done=0;
    for (int i=0;i<80;++i) {
        done=waitpid(child_,&status,WNOHANG);
        if (done==child_ || (done<0 && errno!=EINTR)) break;
        usleep(50000);
    }
    if (done==child_ && WIFEXITED(status) && WEXITSTATUS(status)==0) {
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
