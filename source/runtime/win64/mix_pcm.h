#pragma once
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

// Little-endian WAVE_FORMAT_ADPCM. A stereo byte carries L then R,
// a mono byte carries successive samples. History is stored newest first.
static int16_t pcm_s16(const uint8_t *p) {
    return (int16_t)(p[0] | p[1]<<8);
}
static bool pcm_adpcm(const uint8_t *src,unsigned channels,unsigned frames,
                      const int16_t coeff[][2],unsigned pairs,float *dst) {
    static const int scale[16]={230,230,230,230,307,409,512,614,768,614,512,409,307,230,230,230};
    int old[2],last[2],delta[2];
    if (!channels || channels>2 || frames<2) return false;
    for (unsigned c=0;c<channels;c++) {
        if (src[c]>=pairs) return false;
        delta[c]=(uint16_t)pcm_s16(src+channels+2*c);
        last[c]=pcm_s16(src+3*channels+2*c);
        old[c]=pcm_s16(src+5*channels+2*c);
        dst[c]=old[c]*(1.f/32768);
        dst[channels+c]=last[c]*(1.f/32768);
    }
    const uint8_t *data=src+7*channels;
    for (unsigned i=0;i<(frames-2)*channels;i++) {
        unsigned c=i%channels;
        int code=(data[i/2]>>(i&1?0:4))&15;
        const int16_t *pair=coeff[src[c]];
        int64_t sample=((int64_t)last[c]*pair[0]+(int64_t)old[c]*pair[1])/256+
                       (int64_t)(code<8?code:code-16)*delta[c];
        old[c]=last[c];
        last[c]=sample>32767?32767:sample< -32768?-32768:(int)sample;
        int64_t step=(int64_t)scale[code]*delta[c]/256;
        delta[c]=step<16?16:step>INT32_MAX?INT32_MAX:(int)step;
        dst[2*channels+i]=last[c]*(1.f/32768);
    }
    return true;
}
static float pcm_value(const uint8_t *p,unsigned bytes,bool ieee) {
    if (ieee) {
        float v;
        memcpy(&v,p,sizeof v);
        return isfinite(v)?v:0;
    }
    if (bytes==1) return ((int)p[0]-128)*(1.f/128);
    if (bytes==2) return pcm_s16(p)*(1.f/32768);
    if (bytes==3) return ((int32_t)((uint32_t)p[2]<<24|p[1]<<16|p[0]<<8))*(1.f/2147483648.f);
    int32_t sample;
    memcpy(&sample,p,sizeof sample);
    return sample*(1.f/2147483648.f);
}
