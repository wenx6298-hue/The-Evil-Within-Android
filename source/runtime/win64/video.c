// Synchronous Bink 2 HLE (video + audio). Only the Win64 ABI and pixel storage
// live on the guest heap. Decoder pointers, stream ownership and PCM rings stay here.
#include "win.h"
#include "bink_guest.h"
#include "bink2_internal.h"
#include <math.h>
#include <string.h>

enum { BINK_EXTERNAL=0x400, BINK_FROM_MEMORY=0x04000000, BINK_RING_FRAMES=131072 };

typedef struct BinkAudioStream {
    struct BinkAudioStream *next;
    WinProcess *process;
    uint32_t rate;
    uint32_t read_pos, write_pos;
    double frac;
    bool paused;
    uint64_t pushed_frames, mixed_frames, dropped_frames;
    float ring[BINK_RING_FRAMES][2];
} BinkAudioStream;

typedef struct BinkMovie {
    struct BinkMovie *next;
    BinkGuest *guest;
    BinkFrameBuffersGuest *active;
    bink2 decoder;
    FILE *stream;
    uint32_t last_decoded_frame;
    uint64_t completed_frames, epoch_ns, pause_start_ns, paused_ns;
    bool clock_started, paused, suspended, is_intro;
    atomic_bool skip_requested;
    uint32_t audio_track_count, audio_rate;
    uint8_t audio_mask, audio_ch[BINK2_MAX_AUDIO_TRACKS];
    float track_vol[BINK2_MAX_AUDIO_TRACKS], speaker_vol[BINK2_MAX_AUDIO_TRACKS];
    bool speaker_set[BINK2_MAX_AUDIO_TRACKS];
    BinkAudioStream *audio_stream;
    float *mix_scratch;
    size_t mix_scratch_cap;
    uint32_t volume_track, volume, speaker_track, speaker_count;
    uint32_t speakers[32], volumes[32];
} BinkMovie;

// Serialize the synchronous entry points with Close, without holding the
// process lock across decoding, guest range checks or decoder worker joins.
static pthread_mutex_t movie_lock=PTHREAD_MUTEX_INITIALIZER;
// Leaf lock protecting BinkAudioStream list and ring indices only.
// Never acquire movie_lock or W->lock while holding bink_audio_lock.
static pthread_mutex_t bink_audio_lock=PTHREAD_MUTEX_INITIALIZER;
static BinkAudioStream *bink_audio_streams;

static BinkAudioStream *audio_stream_create(WinProcess *p,uint32_t rate) {
    BinkAudioStream *s=calloc(1,sizeof *s);
    if (!s) return NULL;
    s->process=p;
    s->rate=rate;
    pthread_mutex_lock(&bink_audio_lock);
    s->next=bink_audio_streams;
    bink_audio_streams=s;
    pthread_mutex_unlock(&bink_audio_lock);
    return s;
}

static void audio_stream_destroy(BinkAudioStream *s,uint64_t *pushed,uint64_t *mixed,uint64_t *dropped) {
    if (!s) return;
    pthread_mutex_lock(&bink_audio_lock);
    BinkAudioStream **slot=&bink_audio_streams;
    while (*slot && *slot!=s) slot=&(*slot)->next;
    if (*slot==s) *slot=s->next;
    if (pushed) *pushed=s->pushed_frames;
    if (mixed) *mixed=s->mixed_frames;
    if (dropped) *dropped=s->dropped_frames;
    pthread_mutex_unlock(&bink_audio_lock);
    free(s);
}

static void audio_stream_reset(BinkAudioStream *s) {
    if (!s) return;
    pthread_mutex_lock(&bink_audio_lock);
    s->read_pos=0;
    s->write_pos=0;
    s->frac=0.0;
    pthread_mutex_unlock(&bink_audio_lock);
}

static void audio_stream_pause(BinkAudioStream *s,bool paused) {
    if (!s) return;
    pthread_mutex_lock(&bink_audio_lock);
    s->paused=paused;
    pthread_mutex_unlock(&bink_audio_lock);
}

void w_video_mix(WinProcess *p,float mix[][2],unsigned frames,unsigned out_rate) {
    if (!frames || !out_rate) return;
    pthread_mutex_lock(&bink_audio_lock);
    for (BinkAudioStream *s=bink_audio_streams;s;s=s->next) {
        if (s->process!=p || s->paused || !s->rate) continue;
        double stride=(double)s->rate/(double)out_rate;
        for (unsigned i=0;i<frames;i++) {
            uint32_t avail=s->write_pos-s->read_pos;
            if (!avail) break;
            const float *lo=s->ring[s->read_pos&(BINK_RING_FRAMES-1)];
            const float *hi=(avail>1 && s->frac>0.0)?
                s->ring[(s->read_pos+1)&(BINK_RING_FRAMES-1)]:lo;
            float t=(float)s->frac;
            mix[i][0]+=lo[0]+(hi[0]-lo[0])*t;
            mix[i][1]+=lo[1]+(hi[1]-lo[1])*t;
            s->mixed_frames++;
            s->frac+=stride;
            uint32_t adv=(uint32_t)s->frac;
            if (adv>avail) adv=avail;
            s->read_pos+=adv;
            s->frac-=adv;
        }
    }
    pthread_mutex_unlock(&bink_audio_lock);
}

static bool ends_with_ci(const char *s,const char *suffix) {
    size_t sl=strlen(s), fl=strlen(suffix);
    return sl>=fl && !strcasecmp(s+sl-fl,suffix);
}

bool w_video_intro_skippable(WinProcess *p) {
    // Require >= 5 decoded frames so startup Deferred CommandList #2
    // (GpuPrtNoiseTexture / GpuPrtSphereTexture) has already executed.
    bool ok=false;
    pthread_mutex_lock(&movie_lock);
    for (BinkMovie *m=p->video.movies;m;m=m->next) {
        if (m->is_intro && m->completed_frames>=5 && !atomic_load(&m->skip_requested)) {
            ok=true;
            break;
        }
    }
    pthread_mutex_unlock(&movie_lock);
    return ok;
}

bool w_video_skip_intro(WinProcess *p) {
    bool skipped=false;
    pthread_mutex_lock(&movie_lock);
    for (BinkMovie *m=p->video.movies;m;m=m->next) {
        if (m->is_intro && m->completed_frames>=5 && !atomic_load(&m->skip_requested)) {
            atomic_store(&m->skip_requested,true);
            audio_stream_reset(m->audio_stream);
            skipped=true;
            w_trace(p->main,"BINK intro_skip frame=%" PRIu64 "/%u",m->completed_frames,
                    m->guest?m->guest->Frames:0);
            break;
        }
    }
    pthread_mutex_unlock(&movie_lock);
    return skipped;
}

static BinkMovie *lock_movie(CPU *c) {
    pthread_mutex_lock(&movie_lock);
    for (BinkMovie *m=W->video.movies;m;m=m->next)
        if ((uintptr_t)m->guest==A(0) && w_ptr(c,A(0),sizeof(BinkGuest),true)) return m;
    pthread_mutex_unlock(&movie_lock);
    return NULL;
}

static void destroy_movie(WinProcess *p,BinkMovie *m,uint64_t *pushed,uint64_t *mixed,uint64_t *dropped) {
    audio_stream_destroy(m->audio_stream,pushed,mixed,dropped);
    m->audio_stream=NULL;
    free(m->mix_scratch);
    bink2_close(m->decoder);
    // bink2_open_filepointer borrows the FILE until bink2_close.
    if (m->stream) fclose(m->stream);
    if (m->guest) w_free(p,w_heap(p),m->guest);
    free(m);
}

void w_video_close(WinProcess *p) {
    pthread_mutex_lock(&movie_lock);
    BinkMovie *list=p->video.movies;
    p->video.movies=NULL;
    pthread_mutex_unlock(&movie_lock);
    while (list) {
        BinkMovie *next=list->next;
        destroy_movie(p,list,NULL,NULL,NULL);
        list=next;
    }
}

// files.c keeps resolve() and its confined, case-insensitive component walk
// private. Use CreateFileA on a copy of the CPU with private stack arguments.
// Only a duplicate of the resulting read-only descriptor escapes the call.
static FILE *open_stream(CPU *c) {
    extern void w_kernel32_CreateFileA(CPU *);
    extern void w_kernel32_CloseHandle(CPU *);
    CPU call=*c;
    uint64_t args[8]={[5]=3}; // OPEN_EXISTING, flags=0, template=NULL
    call.rsp=call.stack_lo=(uintptr_t)args;
    call.stack_hi=call.rsp+sizeof args;
    call.rdx=0x80000000; // GENERIC_READ
    call.r8=1; // FILE_SHARE_READ
    call.r9=0;
    w_kernel32_CreateFileA(&call);
    if (call.rax==INVALID || !call.rax) return NULL;
    call.rcx=call.rax;
    Obj *file=w_get(W,call.rcx,FILE_OBJ);
    w_kernel32_CloseHandle(&call);
    if (!file) return NULL;
    int fd=file->readable && !file->pc_pages ? dup(file->fd) : -1;
    w_put(W,file);
    if (fd<0) return NULL;
    FILE *stream=fdopen(fd,"rb");
    if (!stream) close(fd);
    return stream;
}

// The guest texture height has 16-row granularity even though the decoder
// can use 32-row macroblocks internally.
static uint32_t y_width(bink2 d) { return (d->width+31)&~31u; }
static uint32_t y_height(bink2 d) { return (d->height+15)&~15u; }

static void buffer_info(bink2 d,BinkFrameBuffersGuest *fb) {
    uint32_t width=y_width(d), height=y_height(d);
    *fb=(BinkFrameBuffersGuest){
        .TotalFrames=d->frame_count==1?1:2,
        .YABufferWidth=width, .YABufferHeight=height,
        .cRcBBufferWidth=width/2, .cRcBBufferHeight=height/2,
    };
    for (unsigned i=0;i<fb->TotalFrames;i++) {
        BinkFrameSetGuest *f=&fb->Frames[i];
        f->Y.Allocate=f->cR.Allocate=f->cB.Allocate=1;
    }
}

static bool create_guest(WinProcess *p,BinkMovie *m,uint32_t flags,uint32_t magic) {
    bink2 d=m->decoder;
    BinkFrameBuffersGuest info;
    buffer_info(d,&info);
    size_t y=(size_t)info.YABufferWidth*info.YABufferHeight, chroma=y/4;
    // libbink2 caps dimensions at 7680 x 4800. One tracked block also
    // covers all interior pointers and makes Close independent of guest edits.
    size_t bytes=sizeof(BinkGuest);
    if (!(flags&BINK_EXTERNAL)) bytes+=sizeof info+2*(y+2*chroma);
    BinkGuest *h=w_alloc(p,w_heap(p),0,bytes);
    if (!h) return false;
    m->guest=h;
    // The pinned container parser retains the original header integers.
    // bink2_info_all's floating-point microseconds would lose the rational.
    *h=(BinkGuest){
        .Width=d->width, .Height=d->height, .Frames=d->frame_count, .FrameNum=1,
        .FrameRate=d->fps_num, .FrameRateDiv=d->fps_den, .OpenFlags=flags,
        .BinkType=magic, .Size=d->file_size, .NumTracks=d->audio_tracks,
    };
    if (!(flags&BINK_EXTERNAL)) {
        BinkFrameBuffersGuest *fb=(void *)(h+1);
        *fb=info;
        uint8_t *pixels=(void *)(fb+1);
        for (unsigned i=0;i<2;i++) {
            BinkFrameSetGuest *f=&fb->Frames[i];
            f->Y.Buffer=(uintptr_t)pixels;
            f->cR.Buffer=(uintptr_t)(pixels+y);
            f->cB.Buffer=(uintptr_t)(pixels+y+chroma);
            f->Y.BufferPitch=info.YABufferWidth;
            f->cR.BufferPitch=f->cB.BufferPitch=info.cRcBBufferWidth;
            memset(pixels,16,y);
            memset(pixels+y,128,2*chroma);
            pixels+=y+2*chroma;
        }
        m->active=fb;
        h->ActiveFrameBuffers=h->InternalFrameBuffers=(uintptr_t)fb;
    }
    return true;
}

static float clamp_gain(uint32_t vol) {
    float g=(float)vol*(1.0f/32768.0f);
    return g<0.0f?0.0f:g>2.0f?2.0f:g;
}

W_API(bink2w64, BinkSetSoundSystem) {
    uint64_t fn=A(0);
    unsigned i=(unsigned)((fn-R_HOST_BASE)/16);
    if (fn!=R_HOST_BASE+16ull*i || i>=M->loader->host_count ||
        strcmp(M->loader->host[i].library,"bink2w64.dll") ||
        strcmp(M->loader->host[i].symbol,"BinkOpenXAudio2")) RET(0);
    LOCK(W);
    W->video.sound_system=fn;
    W->video.sound_param=A(1);
    UNLOCK(W);
    w_trace(M,"BINK sound=XAudio2 decoder_audio=1 result=1");
    RET(1);
}
W_API(bink2w64, BinkOpenXAudio2) { RET(1); }

W_API(bink2w64, BinkSetSoundTrack) {
    unsigned n=D(0);
    if (n>LEN(W->video.track) || !w_ptr(c,A(1),4*n,false)) RET(0);
    LOCK(W);
    if (n) memcpy(W->video.track,PTR(1),4*n);
    W->video.tracks=n;
    UNLOCK(W);
    w_trace(M,"BINK requested_tracks=%u",n);
    RET(0);
}
W_API(bink2w64, BinkSetIOSize) {
    LOCK(W);
    W->video.io_size=D(0);
    UNLOCK(W);
    w_trace(M,"BINK io_bytes=%u",D(0));
    RET(0);
}

W_API(bink2w64, BinkOpen) {
    uint64_t input=A(0);
    uint32_t flags=D(1), header[11]={0};
    char name[PATH_MAX]="<memory>";
    if (!w_ptr(c,input,4,false)) {
        w_trace(M,"BINK open=failed reason=invalid-input");
        RET(0);
    }
    BinkMovie *m=calloc(1,sizeof *m);
    if (!m) RET(0);
    const char *reason="invalid-header";
    bool memory=(flags&BINK_FROM_MEMORY) || !memcmp(PTR(0),"KB2",3) || !memcmp(PTR(0),"BIK",3);
    if (memory) {
        if (!w_ptr(c,input,sizeof header,false)) goto fail;
        memcpy(header,PTR(0),sizeof header);
    } else {
        reason="path";
        if (!w_string(c,input,false,name,sizeof name)) goto fail;
        reason="file-open";
        m->stream=open_stream(c);
        if (!m->stream) goto fail;
        reason="short-header";
        if (fread(header,1,sizeof header,m->stream)!=sizeof header) goto fail;
    }
    reason="unsupported";
    if (memcmp(header,"KB2",3)) goto fail;
    reason="invalid-size";
    if (header[1]<sizeof header-8 || header[1]>UINT32_MAX-8) goto fail;
    size_t bytes=header[1]+8;
    if (memory) {
        if (!w_ptr(c,input,bytes,false)) goto fail;
        m->decoder=bink2_open_memory(PTR(0),bytes);
    } else {
        m->decoder=bink2_open_filepointer(m->stream,BINK2_MODE_DISK);
    }
    bink2 d=m->decoder;
    reason="invalid-container";
    if (!d || d->file_size>d->actual_size || bink2_enable_video(d,1)!=BINK2_OK) goto fail;
    // A truncated index can otherwise look like BINK2_LAST without a picture.
    for (unsigned long i=0;i<d->frame_count;i++)
        if (!d->frame_sizes[i] || d->frame_offsets[i]+d->frame_sizes[i]>d->file_size) goto fail;
    // Enable all valid Bink2 audio tracks and attach a stereo PCM ring.
    unsigned char mask=0, ch[BINK2_MAX_AUDIO_TRACKS]={0}, bits[BINK2_MAX_AUDIO_TRACKS]={0};
    unsigned long rates[BINK2_MAX_AUDIO_TRACKS]={0};
    if (bink2_info_audio(d,&mask,ch,bits,rates)==BINK2_OK && mask) {
        for (int t=0;t<BINK2_MAX_AUDIO_TRACKS;t++) {
            m->track_vol[t]=1.0f;
            m->speaker_vol[t]=1.0f;
            if (!(mask&(1u<<t))) continue;
            if (bink2_enable_audio(d,(unsigned char)t,1)==BINK2_OK && ch[t]>=1 && ch[t]<=2 && rates[t]>=8000 && rates[t]<=192000) {
                if (!m->audio_rate) m->audio_rate=(uint32_t)rates[t];
                if ((uint32_t)rates[t]==m->audio_rate) {
                    m->audio_mask|=(uint8_t)(1u<<t);
                    m->audio_ch[t]=ch[t];
                    m->audio_track_count++;
                }
            }
        }
        if (m->audio_track_count && m->audio_rate)
            m->audio_stream=audio_stream_create(W,m->audio_rate);
    }
    reason="guest-allocation";
    if (!create_guest(W,m,flags,header[0])) goto fail;
    m->is_intro=!(flags&BINK_EXTERNAL) && ends_with_ci(name,"tango_logo.bk2");
    BinkGuest *h=m->guest;
    w_trace(M,"BINK open=ok name=%.512s magic=%.4s size=%ux%u frames=%u rate=%u/%u mode=%s audio_tracks=%u audio_rate=%u",
            name,(char *)header,h->Width,h->Height,h->Frames,h->FrameRate,h->FrameRateDiv,
            (flags&BINK_EXTERNAL)?"ext":"int",m->audio_track_count,m->audio_rate);
    pthread_mutex_lock(&movie_lock);
    m->next=W->video.movies;
    W->video.movies=m;
    pthread_mutex_unlock(&movie_lock);
    RET((uintptr_t)h);
fail:
    w_trace(M,"BINK open=failed name=%.512s magic=%.4s reason=%s",name,(char *)header,reason);
    destroy_movie(W,m,NULL,NULL,NULL);
    RET(0);
}

W_API(bink2w64, BinkGetFrameBuffersInfo) {
    if (!w_ptr(c,A(1),sizeof(BinkFrameBuffersGuest),true)) RET(0);
    BinkMovie *m=lock_movie(c);
    if (!m) RET(0);
    buffer_info(m->decoder,PTR(1));
    pthread_mutex_unlock(&movie_lock);
    RET(0);
}

W_API(bink2w64, BinkRegisterFrameBuffers) {
    if (!w_ptr(c,A(1),sizeof(BinkFrameBuffersGuest),true)) RET(0);
    BinkMovie *m=lock_movie(c);
    if (!m) RET(0);
    m->active=PTR(1);
    m->guest->ActiveFrameBuffers=A(1);
    pthread_mutex_unlock(&movie_lock);
    RET(0);
}

// Only write the aligned image rectangle, leaving any extra row pitch alone.
static bool plane_valid(CPU *c,BinkPlaneGuest p,size_t width,size_t height) {
    return p.BufferPitch>=width &&
           w_ptr(c,p.Buffer,(height-1)*p.BufferPitch+width,true);
}

static void copy_plane(bink2 d,int plane,BinkPlaneGuest p,size_t width,size_t height) {
    const uint8_t *src=bink2_get_plane(d,plane);
    size_t stride=bink2_get_stride(d,plane);
    size_t w=plane==BINK2_PLANE_Y ? d->width : (d->width+1)/2;
    size_t h=plane==BINK2_PLANE_Y ? d->height : (d->height+1)/2;
    uint8_t *dst=(void *)(uintptr_t)p.Buffer;
    for (size_t row=0;row<h;row++) {
        uint8_t *line=dst+row*p.BufferPitch;
        memcpy(line,src+row*stride,w);
        memset(line+w,line[w-1],width-w);
    }
    const uint8_t *bottom=dst+(h-1)*p.BufferPitch;
    for (size_t row=h;row<height;row++) memcpy(dst+row*p.BufferPitch,bottom,width);
}

static void push_decoded_audio(BinkMovie *m) {
    if (!m->audio_stream || !m->audio_mask) return;
    bink2 d=m->decoder;
    size_t max_frames=0;
    for (int t=0;t<BINK2_MAX_AUDIO_TRACKS;t++) {
        if (!(m->audio_mask&(1u<<t))) continue;
        unsigned long sz=bink2_get_audio_size(d,(unsigned char)t);
        size_t nf=sz/(2u*m->audio_ch[t]);
        if (nf>max_frames) max_frames=nf;
    }
    if (!max_frames) return;
    if (max_frames>m->mix_scratch_cap) {
        float *grown=realloc(m->mix_scratch,max_frames*2*sizeof(float));
        if (!grown) return;
        m->mix_scratch=grown;
        m->mix_scratch_cap=max_frames;
    }
    memset(m->mix_scratch,0,max_frames*2*sizeof(float));
    bool layout_51=(m->audio_track_count==4 && m->audio_ch[0]==2 &&
                    m->audio_ch[1]==2 && m->audio_ch[2]==1 && m->audio_ch[3]==1);
    float headroom=layout_51?0.78f:(m->audio_track_count>1?0.75f:1.0f);
    for (int t=0;t<BINK2_MAX_AUDIO_TRACKS;t++) {
        if (!(m->audio_mask&(1u<<t))) continue;
        const int16_t *pcm=(const int16_t *)bink2_get_audio(d,(unsigned char)t);
        unsigned long sz=bink2_get_audio_size(d,(unsigned char)t);
        size_t nf=sz/(2u*m->audio_ch[t]);
        if (!pcm || !nf) continue;
        float gain=m->track_vol[t]*m->speaker_vol[t]*headroom*(1.0f/32768.0f);
        if (!m->speaker_set[t]) {
            if (layout_51) {
                if (t==1 || t==2) gain*=0.70710678f;
                else if (t==3) gain*=0.5f;
            } else if (m->audio_ch[t]==1) {
                gain*=0.70710678f;
            }
        }
        if (gain<=0.0f) continue;
        if (m->audio_ch[t]==2) {
            for (size_t i=0;i<nf;i++) {
                m->mix_scratch[2*i]+=pcm[2*i]*gain;
                m->mix_scratch[2*i+1]+=pcm[2*i+1]*gain;
            }
        } else {
            for (size_t i=0;i<nf;i++) {
                float v=pcm[i]*gain;
                m->mix_scratch[2*i]+=v;
                m->mix_scratch[2*i+1]+=v;
            }
        }
    }
    BinkAudioStream *s=m->audio_stream;
    pthread_mutex_lock(&bink_audio_lock);
    uint32_t queued=s->write_pos-s->read_pos;
    if (max_frames>=BINK_RING_FRAMES) {
        size_t skip=max_frames-(BINK_RING_FRAMES-1);
        s->read_pos=s->write_pos;
        s->dropped_frames+=queued+skip;
        max_frames-=skip;
        const float *src=m->mix_scratch+2*skip;
        for (size_t i=0;i<max_frames;i++) {
            float *dst=s->ring[(s->write_pos+(uint32_t)i)&(BINK_RING_FRAMES-1)];
            dst[0]=src[2*i]; dst[1]=src[2*i+1];
        }
        s->write_pos+=(uint32_t)max_frames;
        s->pushed_frames+=max_frames;
    } else {
        if (max_frames>BINK_RING_FRAMES-queued) {
            uint32_t drop=(uint32_t)max_frames-(BINK_RING_FRAMES-queued);
            s->read_pos+=drop;
            s->dropped_frames+=drop;
        }
        for (size_t i=0;i<max_frames;i++) {
            float *dst=s->ring[(s->write_pos+(uint32_t)i)&(BINK_RING_FRAMES-1)];
            dst[0]=m->mix_scratch[2*i];
            dst[1]=m->mix_scratch[2*i+1];
        }
        s->write_pos+=(uint32_t)max_frames;
        s->pushed_frames+=max_frames;
    }
    pthread_mutex_unlock(&bink_audio_lock);
}

// Guest numbers start at one, libbink2's cursor starts at zero. It returns
// MORE/LAST for successful pictures, and plain char may be unsigned on ARM.
static bool decode_to(BinkMovie *m,uint32_t frame) {
    bink2 d=m->decoder;
    unsigned long target=frame-1;
    int rc;
    if (!target) rc=bink2_first(d);
    else if (m->last_decoded_frame==target) rc=bink2_next(d);
    else {
        audio_stream_reset(m->audio_stream);
        rc=bink2_seek_keyframe(d,target);
    }
    while (rc==BINK2_MORE && d->current_frame<target) rc=bink2_next(d);
    return (rc==BINK2_MORE || rc==BINK2_LAST) && d->current_frame==target;
}

static const char *do_frame(CPU *c,BinkMovie *m) {
    BinkGuest *h=m->guest;
    bink2 d=m->decoder;
    uint32_t frame=h->FrameNum;
    if (h->ReadError || !h->ActiveFrameBuffers) return NULL;
    if (!frame || frame>d->frame_count) return "frame-number";
    if (frame==m->last_decoded_frame) return NULL;
    BinkFrameBuffersGuest *fb=m->active;
    uint32_t width=y_width(d), height=y_height(d);
    if (h->ActiveFrameBuffers!=(uintptr_t)fb || !w_ptr(c,(uintptr_t)fb,sizeof *fb,true) ||
        (fb->TotalFrames!=1 && fb->TotalFrames!=2) ||
        fb->YABufferWidth<width || fb->YABufferHeight<height ||
        fb->cRcBBufferWidth<width/2 || fb->cRcBBufferHeight<height/2)
        return "invalid-framebuffers";
    uint32_t idx=fb->TotalFrames==1 ? 0 : (frame&1);
    // Snapshot the guest descriptors before writing through any plane pointer.
    BinkFrameSetGuest f=fb->Frames[idx];
    if (!plane_valid(c,f.Y,width,height) || !plane_valid(c,f.cR,width/2,height/2) ||
        !plane_valid(c,f.cB,width/2,height/2)) return "plane-range";
    if (atomic_load(&m->skip_requested)) {
        // User skipped the opening CG: never decode remaining 800+ 1080p frames synchronously!
        // Fill Y/Cr/Cb with clean video black (16/128/128) and advance immediately to movie end.
        for (size_t row=0;row<height;row++)
            memset((uint8_t *)(uintptr_t)f.Y.Buffer+row*f.Y.BufferPitch,16,width);
        for (size_t row=0;row<height/2;row++) {
            memset((uint8_t *)(uintptr_t)f.cR.Buffer+row*f.cR.BufferPitch,128,width/2);
            memset((uint8_t *)(uintptr_t)f.cB.Buffer+row*f.cB.BufferPitch,128,width/2);
        }
        audio_stream_reset(m->audio_stream);
        fb->FrameNum=idx;
        h->FrameSize=0;
        h->SndSize=0;
        h->LastFrameNum=m->last_decoded_frame=frame;
        m->completed_frames++;
        return NULL;
    }
    if (d->mem && !w_ptr(c,(uintptr_t)d->mem,d->mem_size,false)) return "input-range";
    if (!decode_to(m,frame)) return "decode";
    // libbink2's RGB converter uses cur[1] as U and cur[2] as V.
    // EvilWithin samples the textures in Y, Cr, Cb order.
    copy_plane(d,BINK2_PLANE_Y,f.Y,width,height);
    copy_plane(d,BINK2_PLANE_V,f.cR,width/2,height/2);
    copy_plane(d,BINK2_PLANE_U,f.cB,width/2,height/2);
    push_decoded_audio(m);
    fb->FrameNum=idx;
    h->FrameSize=d->frame_sizes[frame-1];
    h->SndSize=h->FrameSize-d->video_size;
    h->LastFrameNum=m->last_decoded_frame=frame;
    if (!m->clock_started) {
        m->epoch_ns=w_clock();
        m->clock_started=true;
        if (m->paused) m->pause_start_ns=m->epoch_ns;
    }
    m->completed_frames++;
    return NULL;
}

W_API(bink2w64, BinkDoFrame) {
    BinkMovie *m=lock_movie(c);
    if (!m) RET(0);
    const char *error=do_frame(c,m);
    if (error) {
        m->guest->ReadError=1;
        w_trace(M,"BINK frame=%u error=%s",m->guest->FrameNum,error);
    }
    pthread_mutex_unlock(&movie_lock);
    RET(0);
}

W_API(bink2w64, BinkNextFrame) {
    BinkMovie *m=lock_movie(c);
    if (!m) RET(0);
    BinkGuest *h=m->guest;
    if (atomic_load(&m->skip_requested)) {
        h->FrameNum=h->Frames;
        audio_stream_reset(m->audio_stream);
    } else if (h->FrameNum>=h->Frames) {
        h->FrameNum=1;
        m->last_decoded_frame=0;
        audio_stream_reset(m->audio_stream);
    } else h->FrameNum++;
    pthread_mutex_unlock(&movie_lock);
    RET(0);
}

W_API(bink2w64, BinkWait) {
    BinkMovie *m=lock_movie(c);
    if (!m) RET(0);
    BinkGuest *h=m->guest;
    bool wait=false;
    if (!h->ReadError && !atomic_load(&m->skip_requested) && m->clock_started && h->FrameRate) {
        uint64_t elapsed=w_clock()-m->epoch_ns-m->paused_ns;
        __uint128_t due=(__uint128_t)m->completed_frames*1000000000ull*h->FrameRateDiv/h->FrameRate;
        wait=m->paused || elapsed<due;
    }
    pthread_mutex_unlock(&movie_lock);
    RET(wait);
}

W_API(bink2w64, BinkShouldSkip) { RET(0); }

W_API(bink2w64, BinkPause) {
    BinkMovie *m=lock_movie(c);
    if (!m) RET(0);
    bool pause=D(1)!=0;
    if (m->clock_started && pause!=m->paused) {
        uint64_t now=w_clock();
        if (pause) m->pause_start_ns=now;
        else m->paused_ns+=now-m->pause_start_ns;
    }
    m->paused=pause;
    audio_stream_pause(m->audio_stream,pause);
    pthread_mutex_unlock(&movie_lock);
    RET(pause);
}

W_API(bink2w64, BinkControlBackgroundIO) {
    BinkMovie *m=lock_movie(c);
    if (!m) RET(0);
    // Ignore the wait bit. There is no asynchronous reader to drain.
    if (D(1)&1) m->suspended=true;
    if (D(1)&2) m->suspended=false;
    pthread_mutex_unlock(&movie_lock);
    RET(0);
}

W_API(bink2w64, BinkGetRealtime) {
    if (!w_ptr(c,A(1),sizeof(BinkRealtimeGuest),true)) RET(0);
    BinkMovie *m=lock_movie(c);
    if (!m) RET(0);
    BinkGuest *h=m->guest;
    // No prefetch queue. A nonzero ReadBufferSize enters the guest's
    // wait-for-90%-full loop at 0x14025f1a0.
    BinkRealtimeGuest *rt=PTR(1);
    *rt=(BinkRealtimeGuest){
        .FrameNum=h->FrameNum, .FrameRate=h->FrameRate, .FrameRateDiv=h->FrameRateDiv,
        .Frames=h->Frames, .FramesTime=1, .ReadBufferSize=0, .ReadBufferUsed=0,
    };
    pthread_mutex_unlock(&movie_lock);
    RET(0);
}

W_API(bink2w64, BinkSetVolume) {
    BinkMovie *m=lock_movie(c);
    if (!m) RET(0);
    uint32_t track=D(1);
    int32_t sv=(int32_t)D(2);
    uint32_t vol=sv<0?0u:(uint32_t)sv;
    m->volume_track=track;
    m->volume=vol;
    if (track<BINK2_MAX_AUDIO_TRACKS) m->track_vol[track]=clamp_gain(vol);
    w_trace(M,"BINK volume track=%u vol=%u",track,vol);
    pthread_mutex_unlock(&movie_lock);
    RET(0);
}

W_API(bink2w64, BinkSetSpeakerVolumes) {
    uint32_t count=D(4);
    size_t bytes=(size_t)count*sizeof(uint32_t);
    if (!w_ptr(c,A(2),bytes,false) || !w_ptr(c,A(3),bytes,false)) RET(0);
    BinkMovie *m=lock_movie(c);
    if (!m) RET(0);
    if (count<=LEN(m->speakers)) {
        uint32_t track=D(1);
        m->speaker_track=track;
        m->speaker_count=count;
        if (count) {
            memcpy(m->speakers,PTR(2),bytes);
            memcpy(m->volumes,PTR(3),bytes);
            uint32_t max_v=0;
            for (uint32_t i=0;i<count;i++) {
                int32_t sv=(int32_t)m->volumes[i];
                uint32_t av=sv==INT32_MIN?(uint32_t)INT32_MAX:(uint32_t)(sv<0?-sv:sv);
                if (av>max_v) max_v=av;
            }
            if (track<BINK2_MAX_AUDIO_TRACKS) {
                m->speaker_vol[track]=clamp_gain(max_v);
                m->speaker_set[track]=true;
            }
            w_trace(M,"BINK speakers track=%u count=%u max_vol=%u",track,count,max_v);
        }
    }
    pthread_mutex_unlock(&movie_lock);
    RET(0);
}

W_API(bink2w64, BinkClose) {
    pthread_mutex_lock(&movie_lock);
    BinkMovie **slot=&W->video.movies;
    while (*slot && (uintptr_t)(*slot)->guest!=A(0)) slot=&(*slot)->next;
    BinkMovie *m=*slot;
    if (m) *slot=m->next;
    pthread_mutex_unlock(&movie_lock);
    if (m) {
        uint64_t pushed=0, mixed=0, dropped=0;
        uint64_t decoded=m->completed_frames;
        destroy_movie(W,m,&pushed,&mixed,&dropped);
        w_trace(M,"BINK close frames_decoded=%" PRIu64 " audio_pushed=%" PRIu64 " audio_mixed=%" PRIu64 " audio_dropped=%" PRIu64,
                decoded,pushed,mixed,dropped);
    }
    RET(0);
}
