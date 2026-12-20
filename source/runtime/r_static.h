// Minimal R_STATIC_LOCKED Win64 host. cpu.h and tables.h are the pinned
// Recomp-Framework headers in win64/runtime, included directly from the NDK build.
#pragma once
#include "cpu.h"
#include "tables.h"
#include <setjmp.h>
#include <stdbool.h>
#include <stddef.h>

#if !defined(__ANDROID__) || !defined(__aarch64__) || RT_TSO != 1 || defined(RT_ORDER_RELAXED) || defined(__FAST_MATH__)
#error "This host requires Android ARM64 and ordered guest memory"
#endif
#if RT_LD_ORDER != __ATOMIC_ACQUIRE || RT_ST_ORDER != __ATOMIC_RELEASE
#error "Guest integer and synchronization accesses require acquire/release"
#endif
#if defined(RT_RELAX_FP) && (!defined(__ARM_FEATURE_RCPC) || !defined(__ARM_FEATURE_ATOMICS))
#error "The relaxed FP profile requires the verified RCpc and LSE target"
#endif

#ifdef R_G3
#define R_TAG "TEW1_G3_R"
#define R_EDGE_LIMIT 256
#define R_DATA_BYTES (256u * 1024u)
#elif defined(R_MULTI)
#define R_TAG "TEW1_G2_R"
#define R_EDGE_LIMIT 256
#define R_DATA_BYTES (256u * 1024u)
#else
#define R_TAG "TEW1_G1_R"
#define R_EDGE_LIMIT 16
#define R_DATA_BYTES (64u * 1024u)
#endif
#define R_ROUTE "R_STATIC_LOCKED"
#define R_EXE_LO UINT64_C(0x140000000)
#define R_EXE_HI UINT64_C(0x149ecb000)
#define R_DLL_LO UINT64_C(0x160000000)
#define R_DLL_HI UINT64_C(0x164000000)
#define R_TLS_OFFSET 0x1480u
#define R_IO_CAPACITY 4096u
#ifdef R_G3
#define R_STACK_BYTES (8u * 1024u * 1024u)
#else
#define R_STACK_BYTES (256u * 1024u)
#endif

typedef struct {
    void *base;
    size_t length;
} RMapping;

typedef struct {
    RMapping exe, dll;
} RWindows;

typedef struct {
    uint64_t source, target;
} REdge;

typedef struct {
    // Zero-initialized per run. The locked binary links no JIT or guest code
    // emitter. Audit dispatch, map/protect requests and actual VMA permissions too.
    unsigned guest_jit_calls, gameplay_guest_codegen, recomp_miss_count;
    unsigned guest_map_calls, guest_protect_calls, guest_exec_denied;
    unsigned static_calls, cpuid_calls, xgetbv_calls, edges;
    REdge trace[R_EDGE_LIMIT];
} RStats;

typedef struct {
    CPU cpu;
#ifdef R_MULTI
    struct RLoader *loader;
#endif
#ifdef R_G3
    struct REh *eh;
    struct WinThread *win;
    unsigned eh_resumes, eh_cleanups, eh_throws;
    uint64_t active_token;
#endif
    sigjmp_buf stop;
    const char *module, *context;
    RStats stats;
    RWindows windows;
    RMapping arena;
    size_t page, image_span;
    uint64_t teb, stack_lo, stack_hi;
    uint8_t *io, *aux;
    int overlap_exe, overlap_dll, conflict_error;
    bool rolled_back, dual_reserved, nonexec, guarded;
    char miss[768], error[256];
} RMachine;

enum { R_INVOKE_OK = 0, R_MISS, R_FAULT };

#ifdef R_MULTI
bool r_reserve_machine(RMachine *m);
bool r_activate_image(RMachine *m, uint64_t base, size_t bytes);
bool r_protect_image(RMachine *m, uint64_t base, size_t bytes, bool writable);
long r_wx_pages(RMachine *m);
_Noreturn void r_fault(CPU *c, uint64_t rip, const char *what);
void r_require_guest(CPU *c, uint64_t target, uint64_t source);
#else
bool r_open(RMachine *m, const char *module, const uint8_t *file, size_t size);
#endif
bool r_close(RMachine *m);
long r_vmrss_kib(void);
int r_invoke(RMachine *m, const char *name, uint64_t va, uint64_t arg1, uint64_t arg2, uint64_t arg3);
void r_call_ind(CPU *c, uint64_t target, uint64_t source);
uint64_t r_xgetbv(CPU *c, uint32_t index, uint64_t rip);
double r_round_quiet(CPU *c, double value);
