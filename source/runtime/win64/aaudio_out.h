#pragma once
#include <aaudio/AAudio.h>

// The registered XAudio2 worker owns stream creation, writes and shutdown.
// AAudio only reads this SPSC ring. No game lock, guest code, I/O, allocation
// or Android lifecycle operation is permitted in the data callback.
enum { MIX_RATE=48000, QUANTUM=MIX_RATE/100, RING_FRAMES=8192 };
typedef struct {
    AAudioStream *stream;
    const atomic_bool *muted;
    atomic_uint read, write;
    atomic_int error;
    atomic_ulong rendered, silent, nonzero;
    unsigned long submitted, played, drops;
    int xruns;
    float ring[RING_FRAMES][2], mix[QUANTUM][2];
} Output;
static aaudio_data_callback_result_t audio_read(AAudioStream *stream,void *user,void *data,int32_t frames) {
    (void)stream;
    Output *o=user;
    float (*out)[2]=data;
    // The mixer may still be inside a guest callback when lifecycle changes.
    if (o->muted && atomic_load(o->muted)) {
        memset(out,0,(size_t)frames*sizeof *out);
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    unsigned r=atomic_load_explicit(&o->read,memory_order_relaxed);
    unsigned n=atomic_load_explicit(&o->write,memory_order_acquire)-r;
    if (n>(unsigned)frames) n=frames;
    unsigned audible=0;
    for (unsigned i=0;i<n;i++) {
        const float *src=o->ring[(r+i)&(RING_FRAMES-1)];
        out[i][0]=src[0]; out[i][1]=src[1];
        audible+=fabsf(src[0])+fabsf(src[1])>1e-6f;
    }
    if (n<(unsigned)frames) memset(out+n,0,(frames-n)*sizeof *out);
    atomic_store_explicit(&o->read,r+n,memory_order_release);
    o->rendered+=n; o->nonzero+=audible; o->silent+=frames-n;
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}
static void audio_error(AAudioStream *stream,void *user,aaudio_result_t error) {
    (void)stream;
    Output *o=user;
    atomic_store(&o->error,error);
}
static unsigned audio_queued(Output *o) {
    return atomic_load_explicit(&o->write,memory_order_relaxed)-atomic_load_explicit(&o->read,memory_order_acquire);
}
static void audio_push(Output *o) {
    unsigned w=atomic_load_explicit(&o->write,memory_order_relaxed);
    if (audio_queued(o)>RING_FRAMES-QUANTUM) { o->drops+=QUANTUM; return; }
    for (unsigned i=0;i<QUANTUM;i++) for (unsigned ch=0;ch<2;ch++) {
        float x=o->mix[i][ch];
        o->ring[(w+i)&(RING_FRAMES-1)][ch]=!isfinite(x)?0:x>1?1:x< -1?-1:x;
    }
    atomic_store_explicit(&o->write,w+QUANTUM,memory_order_release);
    o->submitted+=QUANTUM;
}
static void audio_disconnect(Output *o) {
    if (!o->stream) return;
    int64_t read=AAudioStream_getFramesRead(o->stream);
    int xruns=AAudioStream_getXRunCount(o->stream);
    if (read>0) o->played+=read;
    if (xruns>0) o->xruns+=xruns;
    AAudioStream_requestStop(o->stream);
    AAudioStream_close(o->stream);
    o->stream=NULL;
    o->drops+=audio_queued(o);
    o->read=0; o->write=0;
}
static aaudio_result_t audio_connect(Output *o) {
    AAudioStreamBuilder *builder=NULL;
    aaudio_result_t rc=AAudio_createStreamBuilder(&builder);
    if (rc!=AAUDIO_OK) return rc;
    o->error=0;
    AAudioStreamBuilder_setDirection(builder,AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setSharingMode(builder,AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setUsage(builder,AAUDIO_USAGE_GAME);
    AAudioStreamBuilder_setFormat(builder,AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setChannelCount(builder,2);
    AAudioStreamBuilder_setSampleRate(builder,MIX_RATE);
    AAudioStreamBuilder_setDataCallback(builder,audio_read,o);
    AAudioStreamBuilder_setErrorCallback(builder,audio_error,o);
    rc=AAudioStreamBuilder_openStream(builder,&o->stream);
    AAudioStreamBuilder_delete(builder);
    if (rc!=AAUDIO_OK) return rc;
    if (AAudioStream_getSampleRate(o->stream)!=MIX_RATE || AAudioStream_getChannelCount(o->stream)!=2 ||
        AAudioStream_getFormat(o->stream)!=AAUDIO_FORMAT_PCM_FLOAT) rc=AAUDIO_ERROR_INVALID_FORMAT;
    else rc=AAudioStream_requestStart(o->stream);
    if (rc!=AAUDIO_OK) audio_disconnect(o);
    return rc;
}
