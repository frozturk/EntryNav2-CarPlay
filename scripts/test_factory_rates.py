"""Local-only rate test. The slave is an ALSA file device backed by null."""
import ctypes as C
import math, os, struct, tempfile, pathlib
lib=C.CDLL('libasound.so.2')
pcm=C.c_void_p()
def ok(n):
    if n<0: raise RuntimeError(n)
    return n
def test(rate, dest):
    with tempfile.TemporaryDirectory() as d:
        path=pathlib.Path(d)/'s16.raw'
        config=pathlib.Path(d)/'test.conf'
        cfg=pathlib.Path("scripts/bmw-call.conf").read_text()
        cfg=cfg.replace('pcm "proxy_voip"', 'pcm { type file slave.pcm "null" file "' + str(path) + '" format "raw" }')
        assert 'proxy_voip' not in cfg
        config.write_text(cfg.replace('rate 44100','rate '+str(dest)))
        os.environ['ALSA_CONFIG_PATH']=str(config)
        lib.snd_config_update_free_global()
        ok(lib.snd_pcm_open(C.byref(pcm),b'bmw_call',0,0))
        ok(lib.snd_pcm_set_params(pcm,2,3,1,rate,1,100000))
        block=rate//50
        samples=(C.c_int16*block)(*[int(3000*math.sin(2*math.pi*500*i/rate)) for i in range(block)])
        for _ in range(50):
            assert ok(lib.snd_pcm_writei(pcm,samples,block))==block
        ok(lib.snd_pcm_drain(pcm))
        ok(lib.snd_pcm_close(pcm))
        data=path.read_bytes()
        s=struct.unpack('<'+'h'*(len(data)//2),data)
        hz=sum(x<=0<y for x,y in zip(s,s[1:]))*dest/len(s)
        print(rate,dest,len(s),'frames, measured',round(hz,2),'Hz, peak',max(s))
        assert abs(len(s)-dest)<dest*0.02 and abs(hz-500)<5 and 2200<max(s)<4500
test(16000,44100)
test(44100,16000)
test(44100,44100)
