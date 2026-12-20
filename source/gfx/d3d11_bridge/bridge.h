#pragma once
#include <android/native_window.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    uint64_t args[16];
    float fp[4], value;
    bool floatResult;
    uint64_t result;
    char error[192];
    int captureDir;
    unsigned captureNumber, width, height, format;
    bool captured;
    bool inspect, releaseAfterBind;
    bool profile;
    unsigned frame, gpuFrame;
    uint64_t gpuNs, lockNs, driverNs;
    unsigned commands[12], deferredCalls, deferredContexts;
} GfxCall;
typedef struct { unsigned devices, swaps, presents, live, adds, releases, proxies, states;
                 uint64_t guest_refs, shared; } GfxStats;
enum {
    GFX_PRESENT=1, GFX_DRAW=2, GFX_DISPATCH=4, GFX_FACTORY=8, GFX_SHADER=16,
    GFX_BUFFER=32, GFX_CONTEXT_FAST=64, GFX_BLEND_BIND=128, GFX_RASTER_BIND=256,
    GFX_DEPTH_BIND=512, GFX_BLEND_NEW=1024, GFX_RASTER_NEW=2048, GFX_DEPTH_NEW=4096,
    GFX_FP_ARGS=8192
};
typedef struct GfxMethod { const char *iface, *name; unsigned kind, slot, argc, flags; } Method;
const Method *gfx_methods(unsigned *count);
void *gfx_open(uint64_t base, ANativeWindow *window, float hz);
bool gfx_bind_window(void *opaque, uint64_t hwnd);
typedef void Gfx; // Opaque Bridge, same representation as gfx_open's return value.
void gfx_set_paused(Gfx *g, bool paused);
void gfx_detach_surface(Gfx *g);
void gfx_attach_surface(Gfx *g, ANativeWindow *w, float hz);
void gfx_wake_stop(Gfx *g);
void gfx_close(void *opaque);
void gfx_stats(void *opaque, GfxStats *stats);
bool gfx_invoke(void *opaque, unsigned method, GfxCall *frame);
typedef uint64_t (*ProbeFn)(void *, int, const uint64_t *, unsigned);
bool gfx_probe(void *opaque, ProbeFn call, bool surface, char *out, size_t n);
#ifdef __cplusplus
}
#endif
