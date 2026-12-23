// File/null loopback test. Run only on a PC with QEMU and a local copy of libasound.
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <math.h>
extern "C" {
int snd_pcm_open(void**,const char*,int,int);
int snd_pcm_set_params(void*,int,int,unsigned,unsigned,int,unsigned);
long snd_pcm_writei(void*,const void*,unsigned long);
int snd_pcm_drain(void*);
int snd_pcm_close(void*);
}
int main(int argc,char** argv){
    if (argc!=2 || !getenv("ALSA_CONFIG_PATH")) return 1;
    unsigned src=atoi(argv[1]);
    if(src!=16000 && src!=44100) return 2;
    void* pcm=NULL;
    int err=snd_pcm_open(&pcm,"bmw_call",0,1);
    if(err<0){printf("open %d\n",err);return 3;}
    err=snd_pcm_set_params(pcm,2,3,1,src,1,100000);
    if(err<0){printf("params %d\n",err);return 4;}
    int16_t samples[882];
    for(unsigned i=0;i<src/50;++i) samples[i]=3000*sin(2*3.141592653589793*500*i/src);
    for (int n=0;n<50;++n) {
        long written=snd_pcm_writei(pcm,samples,src/50);
        if(written!=long(src/50)) {printf("write %ld\n",written);return 5;}
    }
    snd_pcm_drain(pcm);snd_pcm_close(pcm);
    return 0;
}
