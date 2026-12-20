// XAudio2 2.7 endpoint. Packed Win64 layouts and vtable order
// checked against the pinned Recomp-Framework win64/runtime/xaudio2.c.
#include "win.h"
#include <math.h>
#include <time.h>
#include "mix_pcm.h"
#include "aaudio_out.h"

enum { BAD=0x88960001u, ARG=0x80070057u, OOM=0x8007000eu, NOIF=0x80004002u };
enum { ENGINE, METER, VOICE };
static const char *const engine_methods[]={
    "QueryInterface","AddRef","Release","GetDeviceCount","GetDeviceDetails","Initialize",
    "RegisterForCallbacks","UnregisterForCallbacks","CreateSourceVoice","CreateSubmixVoice",
    "CreateMasteringVoice","StartEngine","StopEngine","CommitChanges","GetPerformanceData","SetDebugConfiguration"
};
static const char *const voice_methods[]={
    "GetVoiceDetails","SetOutputVoices","SetEffectChain","EnableEffect","DisableEffect","GetEffectState",
    "SetEffectParameters","GetEffectParameters","SetFilterParameters","GetFilterParameters",
    "SetOutputFilterParameters","GetOutputFilterParameters","SetVolume","GetVolume","SetChannelVolumes",
    "GetChannelVolumes","SetOutputMatrix","GetOutputMatrix","DestroyVoice","Start","Stop","SubmitSourceBuffer",
    "FlushSourceBuffers","Discontinuity","ExitLoop","GetState","SetFrequencyRatio","GetFrequencyRatio",
    "SetSourceSampleRate"
};
static const char unknown[]="00000000-0000-0000-c000-000000000046";
static const char engine_id[]="8bcf1f58-9fe7-4583-8ac6-e2adc465c8bb";
typedef struct {
    uint64_t context, frames, cursor;
    const uint8_t *data;
    bool started, eos;
} Packet;
typedef struct {
    uint64_t *table;
    uint32_t flags, channels, rate, align, samples;
    unsigned format, pairs;
    int16_t coeff[32][2];
    float *decoded;
    const uint8_t *cached;
    unsigned kind, queued, effects, pins, index;
    uint64_t generation;
    RMachine *mixer;
    bool deferred_free;
    uint64_t callback, played, effect[4];
    bool started, destroyed, enabled[4];
    float volume, ratio, max_ratio, channel[8];
    double fraction;
    unsigned param_size[4], outputs;
    unsigned char params[4][256], filter[12];
    struct { uint64_t dest; unsigned channels, flags; float mix[64]; } sends[8];
    Packet queue[64];
    unsigned flushing;
    uint64_t flushed[64];
} Voice;
typedef struct { Voice *voice; uint32_t set, slot; float value; } Change;
typedef struct { uint64_t *table; unsigned refs; bool reverb; } Object;
struct Audio {
    Object engine, effects[512];
    uint64_t tokens[LEN(engine_methods)+3+LEN(voice_methods)];
    unsigned first, registered, voices;
    uint64_t callbacks[8];
    bool initialized, running, worker;
    Voice *master, *voice[1024];
    uint64_t generation;
    unsigned live, peak, created, retired, oom, waits, sources_retired;
    pthread_cond_t idle;
    uint64_t passes, calls, packets, frames;
    Output out;
    unsigned long submitted_frames, formats[4], decode_errors;
    Change changes[1024];
    unsigned pending, commits;
};

static void dispatch(CPU *c);
void w_audio_init(WinProcess *p,RHostBinding *host,unsigned *count) {
    Audio *a=calloc(1,sizeof *a);
    if (!a || *count+2+LEN(a->tokens)>R_MAX_HOST) { free(a); return; }
    if (pthread_cond_init(&a->idle,NULL)) { free(a); return; }
    p->audio=a;
    a->first=*count+2;
    a->engine.table=a->tokens;
    for (unsigned i=0;i<LEN(a->tokens);i++) {
        unsigned group=i<LEN(engine_methods)?ENGINE:i<LEN(engine_methods)+3?METER:VOICE;
        const char *name=group==VOICE?voice_methods[i-LEN(engine_methods)-3]:
                         engine_methods[group==METER?i-LEN(engine_methods):i];
        const char *iface=group==ENGINE?"IXAudio2":group==METER?"AudioEffect":"IXAudio2Voice";
        a->tokens[i]=R_HOST_BASE+16ull*(a->first+i);
        host[(*count)++]=(RHostBinding){iface,name,dispatch};
    }
}

void w_audio_close(WinProcess *p) {
    Audio *a=p->audio;
    if (!a) return;
    audio_disconnect(&a->out);
    if (a->worker) w_trace(p->main,"AUDIO_END passes=%lu callbacks=%lu submitted=%lu "
        "frames=%lu voices=%u source_frames=%lu pcm=%lu adpcm=%lu ieee=%lu bad_blocks=%lu "
        "out_frames=%lu rendered=%lu nonzero=%lu device_read=%lu starved=%lu discarded=%lu xruns=%d",
        a->passes,a->calls,a->packets,a->frames,a->live,a->submitted_frames,
        a->formats[1],a->formats[2],a->formats[3],a->decode_errors,a->out.submitted,
        atomic_load(&a->out.rendered),atomic_load(&a->out.nonzero),a->out.played,
        atomic_load(&a->out.silent),a->out.drops,a->out.xruns);
    w_trace(p->main,"VOICE_END created=%u retired=%u live=%u peak=%u oom=%u waits=%u sources_retired=%u total_created=%lu",
            a->created,a->retired,a->live,a->peak,a->oom,a->waits,a->sources_retired,a->generation);
    for (unsigned i=0;i<a->voices;i++) if (a->voice[i]) {
        free(a->voice[i]->decoded);
        free(a->voice[i]);
    }
    pthread_cond_destroy(&a->idle);
    free(a); p->audio=NULL;
}

uint32_t w_audio_create(CPU *c,const char *clsid,const char *iid) {
    Audio *a=W->audio;
    bool engine=!strcmp(clsid,"5a508685-a254-4fba-9b82-9a24b00306af");
    bool reverb=!strcmp(clsid,"6a93130e-1d53-41d1-a9cf-e758800bb179");
    if (!engine && !reverb && strcmp(clsid,"cac1105f-619b-4d04-831a-44e1cbf12d57")) return 0x80040154u;
    if (strcmp(iid,unknown) && (!engine || strcmp(iid,engine_id))) return NOIF;
    if (!a) return OOM;
    Object *o=&a->engine;
    LOCK(W);
    if (!engine) {
        unsigned i=0;
        while (i<LEN(a->effects) && a->effects[i].refs) i++;
        if (i==LEN(a->effects)) { UNLOCK(W); return OOM; }
        o=&a->effects[i];
        *o=(Object){a->tokens+LEN(engine_methods),0,reverb};
    }
    if (engine && o->refs) { UNLOCK(W); return BAD; }
    o->refs++;
    UNLOCK(W);
    wr64(A(4),(uintptr_t)o);
    return 0;
}

static uint32_t chain(CPU *c,Voice *v,uint64_t ptr);

static void release_voice(CPU *c,Voice *v) {
    if (v->effects) chain(c,v,0);
    free(v->decoded);
    free(v);
}

// Pin only the current voice so callbacks can retire a different voice.
static void unpin(CPU *c,Voice *v,bool mix) {
    LOCK(W);
    if (mix) v->mixer=NULL;
    bool dispose=false;
    if (!--v->pins && v->destroyed) {
        dispose=v->deferred_free;
        if (!dispose) pthread_cond_broadcast(&W->audio->idle);
    }
    UNLOCK(W);
    if (dispose) release_voice(c,v);
}

// Enter and leave locked. Unpublish before waiting. The slot can be reused
// immediately, but its old storage and callback owner remain pinned through
// the last buffer read, callback and in-flight guest method.
static void retire_locked(CPU *c,Voice *v) {
    Audio *a=W->audio;
    v->destroyed=true;
    v->started=false;
    a->voice[v->index]=NULL;
    while (a->voices && !a->voice[a->voices-1]) a->voices--;
    a->live--;
    a->retired++;
    if (v->kind==8) a->sources_retired++;
    if (a->master==v) a->master=NULL;
    unsigned keep=0;
    for (unsigned i=0;i<a->pending;i++)
        if (a->changes[i].voice!=v) a->changes[keep++]=a->changes[i];
    a->pending=keep;
    // Source voices cannot be send destinations. Remove incoming edges to
    // a retiring submix or master before its address can ever be recycled.
    if (v->kind!=8) for (unsigned i=0;i<a->voices;i++) {
        Voice *from=a->voice[i];
        if (!from) continue;
        for (unsigned j=0;j<from->outputs;) {
            if (from->sends[j].dest==(uintptr_t)v)
                from->sends[j]=from->sends[--from->outputs];
            else j++;
        }
    }
    if (v->mixer==M) { v->deferred_free=true; return; }
    if (v->pins) a->waits++;
    while (v->pins) pthread_cond_wait(&a->idle,&W->lock);
    UNLOCK(W);
    release_voice(c,v);
    LOCK(W);
}

static uint32_t reference(CPU *c,Object *o,unsigned slot) {
    if (!slot) {
        if (!w_ptr(c,A(1),16,false) || !w_ptr(c,A(2),8,true)) return 0x80004003u;
        char iid[40]; w_guid(iid,A(1)); wr64(A(2),0);
        if (strcmp(iid,unknown) && (o!=&W->audio->engine || strcmp(iid,engine_id))) return NOIF;
        wr64(A(2),(uintptr_t)o);
    }
    LOCK(W);
    unsigned n=slot==2?--o->refs:++o->refs;
    if (!n && o==&W->audio->engine) {
        Audio *a=W->audio;
        a->running=a->initialized=false;
        a->registered=a->pending=0;
        a->master=NULL;
        uint64_t last=a->generation;
        for (unsigned i=0;i<a->voices;i++)
            if (a->voice[i] && a->voice[i]->generation<=last) retire_locked(c,a->voice[i]);
    }
    UNLOCK(W);
    return slot?n:0;
}

static void details(uint64_t d) {
    memset((void *)d,0,1068);
    w_to16("TEW1-AAUDIO-0",(WCHAR16 *)d,256);
    w_to16("Android AAudio stereo",(WCHAR16 *)(d+512),256);
    wr32(d+1024,15);
    uint64_t f=d+1028;
    wr16(f,0xfffe); wr16(f+2,2); wr32(f+4,44100); wr32(f+8,44100*8);
    wr16(f+12,8); wr16(f+14,32); wr16(f+16,22); wr16(f+18,32); wr32(f+20,3);
    const uint8_t ieee[16]={3,0,0,0,0,0,16,0,128,0,0,0xaa,0,0x38,0x9b,0x71};
    memcpy((void *)(f+24),ieee,16);
}

static bool callback_valid(CPU *c,uint64_t obj,unsigned slots) {
    return obj && w_ptr(c,obj,8,false) && w_ptr(c,rd64(obj),8*slots,false);
}

static Object *effect(Audio *a,uint64_t obj) {
    uint64_t offset=obj-(uintptr_t)a->effects;
    if (offset>=sizeof a->effects || offset%sizeof(Object)) return NULL;
    Object *o=&a->effects[offset/sizeof(Object)];
    return o->refs?o:NULL;
}

static void effect_ref(CPU *c,uint64_t obj,bool add) {
    Object *o=effect(W->audio,obj);
    if (o) {
        LOCK(W);
        if (add) o->refs++; else o->refs--;
        UNLOCK(W);
    } else {
        r_callback(c,rd64(rd64(obj)+(add?8:16)),&obj,1);
    }
}

static uint32_t chain(CPU *c,Voice *v,uint64_t ptr) {
    if (ptr && !w_ptr(c,ptr,12,false)) return ARG;
    unsigned count=ptr?rd32(ptr):0;
    uint64_t list=ptr?rd64(ptr+4):0;
    if (count>4 || !w_ptr(c,list,count*16,false)) return ARG;
    uint64_t effects[4]={0};
    for (unsigned i=0;i<count;i++) {
        uint64_t item=list+16*i, obj=rd64(item);
        if (rd32(item+12)!=v->channels || (!effect(W->audio,obj) && !callback_valid(c,obj,3)))
            return ARG;
        effects[i]=obj;
    }
    for (unsigned i=0;i<count;i++) effect_ref(c,effects[i],true);
    for (unsigned i=0;i<v->effects;i++) effect_ref(c,v->effect[i],false);
    v->effects=count;
    for (unsigned i=0;i<count;i++) {
        v->effect[i]=effects[i];
        v->param_size[i]=0;
        v->enabled[i]=rd32(list+i*16+8)!=0;
    }
    w_trace(M,"AUDIO_EFFECTS count=%u dsp=0",count);
    return 0;
}

// Keep the actual Win64 packed send graph, including explicit zero sends.
static uint32_t outputs(CPU *c,Voice *v,uint64_t ptr,bool publish) {
    if (ptr && !w_ptr(c,ptr,12,false)) return ARG;
    unsigned count=v->kind==10?0:ptr?rd32(ptr):1;
    uint64_t list=ptr?rd64(ptr+4):0;
    if (count>LEN(v->sends) || (ptr && count && !w_ptr(c,list,12*count,false))) return ARG;
    Audio *a=W->audio;
    __typeof__(v->sends) sends={0};
    LOCK(W);
    if (v->destroyed || (publish && (!a->initialized || (v->kind==10 && a->master)))) {
        UNLOCK(W); return BAD;
    }
    for (unsigned i=0;i<count;i++) {
        uint64_t addr=ptr?rd64(list+12*i+4):(uintptr_t)a->master;
        Voice *to=NULL;
        for (unsigned j=0;j<a->voices;j++)
            if (addr && (uintptr_t)a->voice[j]==addr) to=a->voice[j];
        if (!to || to==v || to->kind==8) { UNLOCK(W); return BAD; }
        sends[i].dest=addr;
        sends[i].flags=ptr?rd32(list+12*i):0;
        sends[i].channels=to->channels;
        for (unsigned d=0;d<to->channels;d++)
            for (unsigned s=0;s<v->channels;s++)
                sends[i].mix[d*v->channels+s]=v->channels==1 || d==s?1.f:0.f;
    }
    memcpy(v->sends,sends,sizeof sends);
    v->outputs=count;
    if (publish) {
        unsigned i=0;
        while (i<a->voices && a->voice[i]) i++;
        if (i==LEN(a->voice)) { UNLOCK(W); return OOM; }
        if (i==a->voices) a->voices++;
        v->index=i;
        v->generation=++a->generation;
        a->voice[i]=v;
        if (v->kind==10) a->master=v;
        if (v->kind==8) a->created++;
        if (++a->live>a->peak) a->peak=a->live;
    }
    UNLOCK(W);
    return 0;
}

static uint32_t create_voice(CPU *c,unsigned kind) {
    Audio *a=W->audio;
    if (!w_ptr(c,A(1),8,true)) return ARG;
    wr64(A(1),0);
    unsigned channels=D(2),rate=D(3),flags=D(4),align=0,samples=1,format=0,pairs=0;
    int16_t coeff[32][2]={{256,0},{512,-256},{0,0},{192,64},{240,0},{460,-208},{392,-232}};
    uint64_t callback=0,fx=A(kind==10?6:7);
    float ratio=1;
    if (kind==10) {
        if (D(5)) return BAD;
        if (!channels) channels=2;
        if (!rate) rate=44100;
    } else if (kind==8) {
        uint64_t f=A(2);
        if (!w_ptr(c,f,18,false)) return ARG;
        format=rd16(f);
        channels=rd16(f+2); rate=rd32(f+4); align=rd16(f+12);
        if (format==0xfffe && rd16(f+16)>=22 && w_ptr(c,f,40,false)) format=rd16(f+24);
        if (format==2 && (channels==1 || channels==2) && rd16(f+14)==4 &&
            rd16(f+16)>=2 && w_ptr(c,f,20,false) && align>=7*channels &&
            rd16(f+18)==2+(align-7*channels)*2/channels) {
            samples=rd16(f+18);
            if (samples>4096) return BAD;
            pairs=7;
            if (rd16(f+16)>=4) {
                if (!w_ptr(c,f,22,false)) return ARG;
                pairs=rd16(f+20);
                if (!pairs || pairs>LEN(coeff) || rd16(f+16)<4+4*pairs ||
                    !w_ptr(c,f+22,4*pairs,false)) return BAD;
                memcpy(coeff,(void *)(f+22),4*pairs);
            }
            w_trace(M,"AUDIO_ADPCM channels=%u rate=%u align=%u samples=%u",
                    channels,rate,align,samples);
        } else if ((format!=1 && format!=3) || !align || align*8!=channels*rd16(f+14) ||
                   (format==3 && rd16(f+14)!=32) || rd16(f+14)%8 || rd16(f+14)>32) {
            w_trace(M,"AUDIO_FORMAT unsupported=%#x align=%u",format,align); return BAD;
        }
        flags=D(3); callback=A(5);
        if (callback && !callback_valid(c,callback,7)) return ARG;
        unsigned bits=D(4); memcpy(&ratio,&bits,4);
        if (!isfinite(ratio) || ratio<=0) return ARG;
    }
    if (!channels || channels>8 || rate<1000 || rate>200000) return ARG;
    Voice *v=calloc(1,sizeof *v);
    if (!v) return OOM;
    v->format=format;
    v->pairs=pairs;
    memcpy(v->coeff,coeff,sizeof coeff);
    v->table=a->tokens+LEN(engine_methods)+3;
    v->flags=flags; v->channels=channels; v->rate=rate; v->align=align; v->samples=samples;
    v->callback=callback; v->volume=1; v->ratio=1; v->max_ratio=ratio; v->kind=kind;
    for (unsigned i=0;i<channels;i++) v->channel[i]=1;
    if (fx && chain(c,v,fx)) { free(v); return ARG; }
    if (format==2 && !(v->decoded=calloc(samples*channels,sizeof(float)))) {
        chain(c,v,0); free(v); return OOM;
    }
    uint32_t rc=outputs(c,v,kind==10?0:A(6),true);
    if (rc) { release_voice(c,v); return rc; }
    if (kind==10 && !a->worker) {
        if (!w_audio_worker(c)) { LOCK(W); retire_locked(c,v); UNLOCK(W); return OOM; }
        a->worker=true;
    }
    w_trace(M,"AUDIO_VOICE kind=%u channels=%u rate=%u align=%u callback=%#lx format=%u",
            kind,channels,rate,align,callback,format);
    wr64(A(1),(uintptr_t)v);
    return 0;
}

static void apply_change(Change op) {
    Voice *v=op.voice;
    if (v->destroyed) return;
    if (op.slot==12) v->volume=op.value;
    else if (op.slot==26) v->ratio=op.value;
    else v->started=op.slot==19;
}
static uint32_t change(CPU *c,Voice *v,unsigned slot,float value) {
    Change op={v,D(2),slot,value};
    Audio *a=W->audio;
    if (op.set==UINT32_MAX) return BAD;
    LOCK(W);
    if (v->destroyed) { UNLOCK(W); return BAD; }
    if (!op.set) apply_change(op);
    else if (a->pending==LEN(a->changes)) { UNLOCK(W); return OOM; }
    else a->changes[a->pending++]=op;
    UNLOCK(W);
    return 0;
}

static void engine_call(CPU *c,unsigned slot) {
    Audio *a=W->audio;
    switch (slot) {
    case 3:
        if (!w_ptr(c,A(1),4,true)) RET(ARG);
        wr32(A(1),1); RET(0);
    case 4:
        if (D(1) || !w_ptr(c,A(2),1068,true)) RET(ARG);
        details(A(2)); RET(0);
    case 5:
        if (a->initialized || D(1) || !D(2)) RET(BAD);
        LOCK(W); a->running=true; a->initialized=true; UNLOCK(W);
        w_trace(M,"AUDIO_INIT version=2.7 quantum_ms=10 output=AAudio dsp=0");
        RET(0);
    case 6: case 7: {
        uint64_t obj=A(1);
        if (!callback_valid(c,obj,3)) RET(ARG);
        LOCK(W);
        unsigned i=0;
        while (i<a->registered && a->callbacks[i]!=obj) i++;
        if (slot==6 && i==a->registered) {
            if (i==LEN(a->callbacks)) { UNLOCK(W); RET(OOM); }
            a->callbacks[a->registered++]=obj;
        } else if (slot==7 && i<a->registered) a->callbacks[i]=a->callbacks[--a->registered];
        UNLOCK(W); RET(0);
    }
    case 8: case 9: case 10: {
        if (!a->initialized) RET(BAD);
        uint32_t rc=create_voice(c,slot);
        if (rc==OOM) { LOCK(W); a->oom++; UNLOCK(W); }
        RET(rc);
    }
    case 11: case 12:
        LOCK(W); a->running=slot==11; UNLOCK(W); RET(0);
    case 13: {
        unsigned set=D(1), left=0;
        if (!a->initialized || set==UINT32_MAX) RET(BAD);
        LOCK(W);
        for (unsigned i=0;i<a->pending;i++) {
            Change op=a->changes[i];
            if (!set || set==op.set) apply_change(op);
            else a->changes[left++]=op;
        }
        unsigned applied=a->pending-left,n=++a->commits;
        a->pending=left;
        UNLOCK(W);
        if (!(n&(n-1))) w_trace(M,"AUDIO_COMMIT set=%u applied=%u count=%u",set,applied,n);
        RET(!set || applied?0:BAD);
    }
    case 14: {
        uint64_t out=A(1);
        if (!w_ptr(c,out,60,true)) w_stop(c,"performance data pointer");
        uint32_t active=0,sources=0,submix=0;
        LOCK(W);
        for (unsigned i=0;i<a->voices;i++) {
            Voice *v=a->voice[i];
            if (!v) continue;
            if (v->kind==8) { sources++; active+=v->started; }
            if (v->kind==9) submix++;
        }
        // The queue is measured at the mix rate. DSP cost is not measured.
        memset((void *)out,0,60);
        wr32(out+24,sizeof *a+a->live*sizeof(Voice));
        wr32(out+28,audio_queued(&a->out));
        wr32(out+36,active); wr32(out+40,sources); wr32(out+44,submix);
        UNLOCK(W);
        w_trace(M,"AUDIO_PERF active=%u sources=%u submix=%u",active,sources,submix);
        return;
    }
    default: w_stop(c,"XAudio2 engine contract");
    }
}

static uint32_t submit(CPU *c,Voice *v) {
    uint64_t b=A(1);
    if (A(2) || !w_ptr(c,b,44,false) || !v->align) return ARG;
    uint32_t size=rd32(b+4),begin=rd32(b+16),length=rd32(b+20);
    if (!size || size%v->align || !w_ptr(c,rd64(b+8),size,false)) return ARG;
    uint64_t n=(uint64_t)(size/v->align)*v->samples;
    if (n>UINT32_MAX) return ARG;
    if (begin>=n || length>n-begin) return ARG;
    if (!length) length=n-begin;
    if (rd32(b+32)) w_stop(c,"XAudio2 loop region");
    Packet item={.context=rd64(b+36),.frames=length,.cursor=begin,
                 .data=(const uint8_t *)rd64(b+8),.eos=(rd32(b)&64)!=0};
    LOCK(W);
    if (v->destroyed || v->queued+v->flushing>=LEN(v->queue)) { UNLOCK(W); return BAD; }
    v->queue[v->queued++]=item;
    W->audio->packets++;
    W->audio->submitted_frames+=length;
    W->audio->formats[v->format]++;
    UNLOCK(W);
    return 0;
}

static void voice_call(CPU *c,Voice *v,unsigned slot) {
    if (slot>=19 && v->kind!=8) w_stop(c,"source command on non-source");
    uint64_t out=A(1);
    switch (slot) {
    case 0:
        if (!w_ptr(c,out,12,true)) w_stop(c,"voice details pointer");
        wr32(out,v->flags); wr32(out+4,v->channels); wr32(out+8,v->rate); return;
    case 1: RET(outputs(c,v,out,false));
    case 2: RET(chain(c,v,out));
    case 3: case 4:
        if (D(1)>=v->effects || D(2)) RET(BAD);
        v->enabled[D(1)]=slot==3; RET(0);
    case 5:
        if (D(1)>=v->effects || !w_ptr(c,A(2),4,true)) w_stop(c,"effect state");
        wr32(A(2),v->enabled[D(1)]); return;
    case 6: case 7: {
        unsigned i=D(1),n=D(3);
        if (i>=v->effects || !n || n>sizeof v->params[i] ||
            !w_ptr(c,A(2),n,slot==7) || (slot==6 && D(4))) RET(ARG);
        Object *o=effect(W->audio,v->effect[i]);
        if (o && !o->reverb) {
            // XAUDIO2FX_VOLUMEMETER_LEVELS in a silent endpoint.
            if (slot!=7 || n<20 || rd32(A(2)+16)!=v->channels) RET(BAD);
            for (unsigned k=0;k<2;k++) {
                uint64_t data=rd64(A(2)+k*8);
                if (data && !w_ptr(c,data,v->channels*4,true)) RET(ARG);
                if (data) memset((void *)data,0,v->channels*4);
            }
        } else if (slot==6) {
            if (o && n!=52) RET(ARG);
            v->param_size[i]=n;
            memcpy(v->params[i],PTR(2),n);
        } else {
            if (n!=v->param_size[i]) RET(BAD);
            memcpy(PTR(2),v->params[i],n);
        }
        RET(0);
    }
    case 8: case 9:
        if (!w_ptr(c,out,12,slot==9) || (slot==8 && D(2))) RET(ARG);
        if (slot==8) memcpy(v->filter,PTR(1),12);
        else memcpy(PTR(1),v->filter,12);
        RET(0);
    case 12: case 26: {
        float f=c->xmm[1].f[0];
        if (!isfinite(f) || (slot==26 && (f<=0 || f>v->max_ratio))) RET(BAD);
        RET(change(c,v,slot,f));
    }
    case 13: case 27:
        if (!w_ptr(c,out,4,true)) w_stop(c,"volume or ratio pointer");
        LOCK(W); memcpy((void *)out,slot==13?&v->volume:&v->ratio,4); UNLOCK(W); return;
    case 14: case 15:
        if (D(1)!=v->channels || !w_ptr(c,A(2),4*v->channels,slot==15)) RET(BAD);
        LOCK(W);
        if (slot==14) memcpy(v->channel,PTR(2),4*v->channels);
        else memcpy(PTR(2),v->channel,4*v->channels);
        UNLOCK(W);
        RET(0);
    case 16: case 17: {
        LOCK(W);
        unsigned i=0;
        if (out) while (i<v->outputs && v->sends[i].dest!=out) i++;
        if ((!out && v->outputs!=1) || i>=v->outputs || D(2)!=v->channels ||
            D(3)!=v->sends[i].channels || (slot==16 && D(5))) { UNLOCK(W); RET(BAD); }
        unsigned n=4*D(2)*D(3);
        UNLOCK(W);
        if (!w_ptr(c,A(4),n,slot==17)) RET(ARG);
        LOCK(W);
        if (i>=v->outputs || (out && v->sends[i].dest!=out) ||
            (!out && v->outputs!=1) || v->sends[i].channels!=D(3)) { UNLOCK(W); RET(BAD); }
        if (slot==16) memcpy(v->sends[i].mix,PTR(4),n);
        else memcpy(PTR(4),v->sends[i].mix,n);
        UNLOCK(W);
        RET(0);
    }
    case 19: case 20:
        if (D(1)) RET(BAD);
        RET(change(c,v,slot,0));
    case 21: RET(submit(c,v));
    case 22: {
        // Keep the active buffer while playing. Each discarded buffer must
        // receive OnBufferEnd (no StreamEnd) on the audio processing thread.
        LOCK(W);
        unsigned keep=v->started && v->queued && v->queue[0].started;
        unsigned count=v->queued-keep;
        if (v->callback)
            for (unsigned i=keep;i<v->queued;i++) v->flushed[v->flushing++]=v->queue[i].context;
        v->queued=keep;
        UNLOCK(W);
        if (count) w_trace(M,"AUDIO_FLUSH dropped=%u active=%u callback=%#lx",count,keep,v->callback);
        RET(0);
    }
    case 25:
        if (!w_ptr(c,out,20,true)) w_stop(c,"source state");
        LOCK(W);
        wr64(out,v->queued && v->queue[0].started?v->queue[0].context:0);
        wr32(out+8,v->queued+v->flushing); wr64(out+12,v->played);
        UNLOCK(W); return;
    case 28:
        if (D(1)<1000 || D(1)>200000) RET(ARG);
        LOCK(W);
        if (v->queued) { UNLOCK(W); RET(BAD); }
        v->rate=D(1); UNLOCK(W); RET(0);
    default: w_stop(c,"XAudio2 voice contract");
    }
}

static void dispatch(CPU *c) {
    Audio *a=W->audio;
    unsigned slot=M->active_token-a->first;
    if (slot<LEN(engine_methods)+3) {
        bool meter=slot>=LEN(engine_methods);
        Object *o=meter?effect(a,A(0)):&a->engine;
        if (!o || (uintptr_t)o!=A(0) || !o->refs) w_stop(c,"invalid audio object");
        if (meter) slot-=LEN(engine_methods);
        if (slot<3) RET(reference(c,o,slot));
        engine_call(c,slot);
        return;
    }
    LOCK(W);
    Voice *v=NULL;
    for (unsigned i=0;i<a->voices;i++)
        if ((uintptr_t)a->voice[i]==A(0)) { v=a->voice[i]; break; }
    slot-=LEN(engine_methods)+3;
    if (v && slot==18) { retire_locked(c,v); UNLOCK(W); return; }
    if (v) v->pins++;
    UNLOCK(W);
    if (!v) w_stop(c,"invalid audio voice");
    voice_call(c,v,slot);
    unpin(c,v,false);
}

// Only the registered callback worker enters game code. Never call back with
// the process mutex held. Misses propagate through the normal worker stop.
static int event(RMachine *m,uint64_t obj,unsigned slot,uint64_t arg) {
    if (!obj) return 0;
    WinProcess *p=m->win->process;
    p->audio->calls++;
    return r_invoke(m,"XAudio2Callback",rd64(rd64(obj)+slot*8),obj,arg,0);
}

// Collapse the active linear send graph to a channel -> stereo matrix for
// this quantum. XAPO reverb and filters remain outside this dry mix.
static void gain(Voice *v,float matrix[8][2],Voice **path,unsigned depth) {
    if (v->destroyed || depth==16) return;
    for (unsigned i=0;i<depth;i++) if (path[i]==v) return;
    path[depth]=v;
    if (v->kind==10) {
        for (unsigned i=0;i<2;i++) {
            unsigned c=v->channels==1?0:i;
            matrix[c][i]=v->volume*v->channel[c];
        }
        return;
    }
    for (unsigned i=0;i<v->outputs;i++) {
        Voice *to=(Voice *)v->sends[i].dest;
        float next[8][2]={0};
        gain(to,next,path,depth+1);
        for (unsigned d=0;d<to->channels;d++) for (unsigned s=0;s<v->channels;s++) {
            float k=v->volume*v->channel[s]*v->sends[i].mix[d*v->channels+s];
            matrix[s][0]+=k*next[d][0];
            matrix[s][1]+=k*next[d][1];
        }
    }
}

static void source_frame(Audio *a,Voice *v,const Packet *q,uint64_t cursor,float *samples) {
    const uint8_t *src=q->data+(cursor/v->samples)*v->align;
    if (v->format==2) {
        if (src!=v->cached) {
            if (!pcm_adpcm(src,v->channels,v->samples,v->coeff,v->pairs,v->decoded)) {
                a->decode_errors++;
                memset(v->decoded,0,v->channels*v->samples*sizeof(float));
            }
            v->cached=src;
        }
        memcpy(samples,v->decoded+cursor%v->samples*v->channels,v->channels*sizeof(float));
    } else {
        unsigned bytes=v->align/v->channels;
        for (unsigned i=0;i<v->channels;i++) samples[i]=pcm_value(src+i*bytes,bytes,v->format==3);
    }
}

static int voice_event(RMachine *m,Voice *v,unsigned slot,uint64_t context) {
    WinProcess *p=m->win->process;
    LOCK(p);
    uint64_t cb=v->destroyed?0:v->callback;
    UNLOCK(p);
    return event(m,cb,slot,context);
}

static int consume(RMachine *m,Voice *v) {
    WinProcess *p=m->win->process;
    LOCK(p);
    while (v->flushing && !v->destroyed) {
        uint64_t context=v->flushed[0];
        memmove(v->flushed,v->flushed+1,--v->flushing*sizeof(uint64_t));
        UNLOCK(p);
        int result=voice_event(m,v,4,context);
        if (result) return result;
        LOCK(p);
    }
    if (!v->started || v->destroyed) { UNLOCK(p); return 0; }
    double stride=v->rate*(double)v->ratio/MIX_RATE;
    uint64_t step=(uint64_t)(stride*QUANTUM+v->fraction), available=0;
    for (unsigned i=0;i<v->queued;i++) available+=v->queue[i].frames;
    uint64_t need=step>available?(step-available+v->samples-1)/v->samples*v->align:0;
    UNLOCK(p);
    int rc=voice_event(m,v,0,need);
    if (rc) return rc;
    unsigned frame=0;
    while (frame<QUANTUM) {
        LOCK(p);
        if (!v->queued || !v->started || v->destroyed) { UNLOCK(p); break; }
        Packet *q=v->queue;
        bool start=!q->started;
        q->started=true;
        uint64_t ctx=q->context;
        if (start) {
            v->cached=NULL;
            UNLOCK(p);
            if ((rc=voice_event(m,v,3,ctx))) return rc;
            continue;
        }
        float matrix[8][2]={0};
        Voice *path[16];
        gain(v,matrix,path,0);
        // The guest owns pAudioData until OnBufferEnd. Serialize reads with
        // destruction/flush, then drop the lock before guest callbacks.
        while (frame<QUANTUM && q->frames) {
            if (v->fraction<1) {
                float lo[8],hi[8];
                source_frame(p->audio,v,q,q->cursor,lo);
                if (q->frames>1 && v->fraction>0)
                    source_frame(p->audio,v,q,q->cursor+1,hi);
                else memcpy(hi,lo,v->channels*sizeof(float));
                for (unsigned c=0;c<v->channels;c++) {
                    float value=lo[c]+(hi[c]-lo[c])*(float)v->fraction;
                    p->audio->out.mix[frame][0]+=matrix[c][0]*value;
                    p->audio->out.mix[frame][1]+=matrix[c][1]*value;
                }
                frame++;
                v->fraction+=stride;
            }
            uint64_t n=v->fraction>=q->frames?q->frames:(uint64_t)v->fraction;
            v->fraction-=n;
            q->frames-=n; q->cursor+=n;
            v->played+=n; p->audio->frames+=n;
        }
        bool end=!q->frames, eos=q->eos;
        if (end) {
            memmove(q,q+1,--v->queued*sizeof *q);
            v->cached=NULL;
            if (eos) { v->played=0; v->fraction=0; }
        }
        UNLOCK(p);
        if (end && (rc=voice_event(m,v,4,ctx))) return rc;
        if (end && eos && (rc=voice_event(m,v,2,0))) return rc;
    }
    return voice_event(m,v,1,0);
}

static int mix_voices(RMachine *m,unsigned limit,uint64_t last) {
    WinProcess *p=m->win->process;
    for (unsigned i=0;i<limit;i++) {
        LOCK(p);
        Voice *v=p->audio->voice[i];
        if (!v || v->kind!=8 || v->generation>last) { UNLOCK(p); continue; }
        v->pins++;
        v->mixer=m;
        UNLOCK(p);
        int rc=consume(m,v);
        unpin(&m->cpu,v,true);
        if (rc) return rc;
    }
    return 0;
}

int w_audio_loop(RMachine *m) {
    WinProcess *p=m->win->process;
    Audio *a=p->audio;
    Output *o=&a->out;
    o->muted=&p->audio_paused;
    atomic_store(&p->audio_started,true);
    uint64_t retry=0;
    pthread_setname_np(pthread_self(),"TEW1-XAudio2");
    while (!p->stopping) {
        unsigned epoch=atomic_load(&p->audio_pause_epoch);
        bool paused=atomic_load(&p->audio_paused) || !atomic_load(&p->surface_attached);
        int error=atomic_load(&o->error);
        // Remember very short pause/resume pairs even between two polls.
        bool close_pending=epoch!=atomic_load(&p->audio_closed_epoch);
        if ((paused || close_pending || error) && o->stream) {
            audio_disconnect(o);
            w_trace(m,"AAUDIO closed pause=%d error=%d read=%lu",paused,error,o->played);
        }
        if ((paused || close_pending) && !o->stream) {
            atomic_store(&p->audio_closed_epoch,epoch);
            retry=0;
        }
        if (!paused && !o->stream && w_clock()>=retry) {
            int result=audio_connect(o);
            retry=result?w_clock()+1000000000:0;
            w_trace(m,"AAUDIO start=%d rate=%d channels=2 float=1 burst=%d",result,MIX_RATE,
                    o->stream?AAudioStream_getFramesPerBurst(o->stream):0);
        }
        // Give the mixer two more quanta of headroom during streaming.
        // The callback still reports every missing frame and device xrun.
        if (paused || !o->stream || audio_queued(o)>=8*QUANTUM) {
            nanosleep(&(struct timespec){0,2000000},NULL);
            continue;
        }
        memset(o->mix,0,sizeof o->mix);
        LOCK(p);
        if (!a->running || !a->master || p->stopping) {
            bool stop=p->stopping;
            UNLOCK(p);
            if (!stop) w_video_mix(p,o->mix,QUANTUM,MIX_RATE);
            audio_push(o);
            continue;
        }
        uint64_t cb[8];
        unsigned count=a->registered,voices=a->voices;
        uint64_t last=a->generation;
        memcpy(cb,a->callbacks,count*sizeof *cb);
        a->passes++;
        UNLOCK(p);
        int rc;
        for (unsigned i=0;i<count;i++) if ((rc=event(m,cb[i],0,0))) return rc;
        if ((rc=mix_voices(m,voices,last))) return rc;
        for (unsigned i=0;i<count;i++) if ((rc=event(m,cb[i],1,0))) return rc;
        w_video_mix(p,o->mix,QUANTUM,MIX_RATE);
        audio_push(o);
        if (!(a->passes%500)) {
            LOCK(p);
            unsigned long packets=a->packets,frames=a->submitted_frames;
            unsigned created=a->created,retired=a->retired,live=a->live,peak=a->peak,oom=a->oom;
            UNLOCK(p);
            w_trace(m,"AUDIO_OUT passes=%lu packets=%lu source_frames=%lu mixed=%lu rendered=%lu "
                    "nonzero=%lu read=%ld starved=%lu bad=%lu xruns=%d created=%u retired=%u live=%u peak=%u oom=%u decoded=%lu",
                    a->passes,packets,frames,o->submitted,atomic_load(&o->rendered),atomic_load(&o->nonzero),
                    AAudioStream_getFramesRead(o->stream),atomic_load(&o->silent),a->decode_errors,
                    AAudioStream_getXRunCount(o->stream),created,retired,live,peak,oom,a->frames);
        }
    }
    audio_disconnect(o);
    return 0;
}
