// A separate process owns one call at a time and releases its temporary
// hands-free scenario. No DSP tuning writes, gain changes or microphone recording.
#include <dlfcn.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>
#include <poll.h>
#include <errno.h>

namespace {
volatile sig_atomic_t stopped = 0;
void stop(int) { stopped = 1; }
typedef int (*Connect)(const char*, void**);
typedef int (*Scenario)(void*, const char*);
typedef int (*Disconnect)(void**);
typedef int (*Mute)(void*, int);
const char* const device[] = {"card0/pcm0c","card0/pcm1c","card0/pcm1p",
                              "card9/pcm1c","card9/pcm1p","card9/pcm0c","card9/pcm0p"};
int inspect(int n, bool report) {
    char path[128], line[200];
    snprintf(path,sizeof path,"/proc/asound/%s/sub0/hw_params",device[n]);
    FILE* f = fopen(path,"r");
    if (!f) return -1;
    int rate = 0, channels = 0;
    while (fgets(line,sizeof line,f)) {
        sscanf(line,"rate: %d",&rate);
        sscanf(line,"channels: %d",&channels);
    }
    fclose(f);
    if (report) printf("%s %d Hz %d channels\n",device[n],rate,channels);
    return rate;
}
bool idle() {
    for (int i=0;i<7;++i) if (inspect(i,false)!=0) return false;
    return true;
}
bool ready(bool report) {
    int a=inspect(0,report), b=inspect(3,report), c=inspect(4,report);
    return a==44100 && b==44100 && c==44100;
}
}
int main(int argc, char** argv) {
    setbuf(stdout,NULL);
    if (argc!=2 || (strcmp(argv[1],"--probe") && strcmp(argv[1],"--call"))) return 2;
    const bool call = !strcmp(argv[1],"--call");
    signal(SIGPIPE,SIG_IGN); signal(SIGTERM,stop); signal(SIGINT,stop); signal(SIGHUP,stop);
    if (!idle()) { puts("BUSY or device unavailable"); return 3; }
    void* lib=dlopen("/opt/isp/speech/lib/libhandsfree_c_api.so",RTLD_NOW|RTLD_LOCAL);
    if (!lib) { puts(dlerror()); return 4; }
    Connect connectHF=(Connect)dlsym(lib,"HandsFree_Connect");
    Disconnect disconnectHF=(Disconnect)dlsym(lib,"HandsFree_Disconnect");
    Scenario activate=(Scenario)dlsym(lib,"HandsFree_activateScenario");
    Scenario release=(Scenario)dlsym(lib,"HandsFree_deActivateScenario");
    if (!connectHF || !disconnectHF || !activate || !release) return 5;
    void* handle=NULL;
    int ret=connectHF("localhost|6010|TCP_NODELAY",&handle);
    printf("Connect %d\n",ret);
    if (ret || !handle) return 6;
    const char* profile="Carplay_Handsfree_WB_1mic";
    int result=7;
    if (!stopped && idle()) {
        ret=activate(handle,profile);
        printf("Activate %d\n",ret);
        if (!ret) {
            for (int i=0;i<25 && !stopped && !ready(false);++i) usleep(100000);
            if (ready(true) && !stopped) {
                // Neither the driver nor the caller may start muted. In this library 1 is the normal
                // state and 0 mutes: it sets sse_SendMuteSwitch or sse_RecvMuteSwitch to the opposite.
                Mute send=(Mute)dlsym(lib,"HandsFree_SetMuteStateSendSignal");
                Mute receive=(Mute)dlsym(lib,"HandsFree_SetMuteStateReceiveSignal");
                printf("Unmute %d %d\n",send?send(handle,1):-1,receive?receive(handle,1):-1);
                puts("FACTORY_READY");
                result=0;
                // The supervising process closes stdin after the single call.
                if (call) {
                    unsigned int ticks=0;
                    while (!stopped) {
                        struct pollfd fd={0,POLLIN,0};
                        int rc=poll(&fd,1,100);
                        if (rc<0 && errno==EINTR) continue;
                        if (rc!=0) break;
                        if (ticks++%10==0 && !ready(false)) { result=10; break; }
                    }
                }
            }
            ret=release(handle,profile);
            printf("Deactivate %d\n",ret);
            if (ret) result=8;
        }
    }
    ret=disconnectHF(&handle);
    printf("Disconnect %d\n",ret);
    if (ret) result=9;
    for (int i=0;i<25 && !idle();++i) usleep(100000);
    printf("Devices idle %s\n",idle()?"yes":"no");
    return result;
}
