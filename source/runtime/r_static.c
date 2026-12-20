#include "r_static.h"
#include <android/log.h>
#include <inttypes.h>
#include <stdio.h>
#ifdef R_HLE
#include "win64/win.h"
#endif

#ifdef R_MULTI
#include "r_modules.h"
static gfn lookup(RMachine *m, uint64_t target) {
    RModule *module = r_owner(m, target);
    return module ? r_resolve(m, module->id, (uint32_t)(target - module->spec->base)) : NULL;
}
#else
// No callback to a raw guest VA. The only destinations are immutable NDK
// function pointers emitted in tables.c. All failures leave the invocation.
static gfn lookup(RMachine *m, uint64_t target) {
    (void)m;
    int lower = 0, upper = ngfuncs;
    while (lower < upper) {
        int mid = lower + (upper - lower) / 2;
        if (gfuncs[mid].addr < target)
            lower = mid + 1;
        else
            upper = mid;
    }
    return lower < ngfuncs && gfuncs[lower].addr == target ? gfuncs[lower].fn : NULL;
}
#endif

_Noreturn void r_fault(CPU *c, uint64_t rip, const char *what) {
    RMachine *m = c->thread;
    snprintf(m->error, sizeof m->error, "%s rip=0x%" PRIx64, what, rip);
#ifdef R_HLE
    w_trace(m, "STOP %s fn=%#" PRIx64 " rsp=%#" PRIx64, m->error, c->fn, c->rsp);
#endif
    __android_log_print(ANDROID_LOG_ERROR, R_TAG, "guest stopped %s", m->error);
    siglongjmp(m->stop, R_FAULT);
}

static _Noreturn void miss(CPU *c, uint64_t target, uint64_t source) {
    RMachine *m = c->thread;
    ++m->stats.recomp_miss_count;
    char rva[32] = "null";
    const char *name = m->module;
    char origin[160] = "";
#ifdef R_MULTI
    RModule *dst = r_owner(m, target), *src = r_owner(m, source);
    name = dst ? dst->spec->name : "unmapped";
    if (dst)
        snprintf(rva, sizeof rva, "\"0x%" PRIx64 "\"", target - dst->spec->base);
    if (src)
        snprintf(origin, sizeof origin, "\"source_module\":\"%s\",\"source_rva\":\"0x%" PRIx64 "\",",
                 src->spec->name, source - src->spec->base);
#else
    if (target - gimage_base < gimage_size)
        snprintf(rva, sizeof rva, "\"0x%" PRIx64 "\"", target - gimage_base);
#endif
    uint64_t ret = c->rsp >= c->stack_lo && c->rsp <= c->stack_hi - 8 ? rds64(c->rsp) : 0;
    int len = snprintf(m->miss, sizeof m->miss,
        "{\"module\":\"%s\",\"target_va\":\"0x%" PRIx64 "\",\"target_rva\":%s,"
        "%s\"source_rip\":\"0x%" PRIx64 "\",\"context\":\"%s\",\"route\":\"" R_ROUTE "\","
        "\"function\":\"0x%" PRIx64 "\",\"rsp\":\"0x%" PRIx64 "\",\"return_va\":\"0x%" PRIx64 "\","
        "\"rcx\":\"0x%" PRIx64 "\",\"rdx\":\"0x%" PRIx64 "\"}",
        name, target, rva, origin, source, m->context, c->fn, c->rsp, ret, c->rcx, c->rdx);
    if (len <= 0 || (size_t)len >= sizeof m->miss)
        r_fault(c, source, "miss formatting failed");
    __android_log_print(ANDROID_LOG_ERROR, R_TAG, "[RECOMP_MISS] %s", m->miss);
#ifdef R_HLE
    w_trace(m, "[RECOMP_MISS] %s", m->miss);
#endif
    siglongjmp(m->stop, R_MISS);
}

void bad_jump(CPU *c, uint64_t target, uint64_t from) {
    miss(c, target, from);
}

#ifdef R_MULTI
void r_require_guest(CPU *c, uint64_t target, uint64_t source) {
    if (!lookup(c->thread, target))
        miss(c, target, source);
}

void missing_func(CPU *c, uint64_t target, uint64_t from) {
    miss(c, target, from);
}

void bad_insn(CPU *c, uint64_t rip, const char *what) {
    (void)what;
    r_fault(c, rip, "guest instruction trap");
}

void cpu_syscall_trap(CPU *c, uint64_t rip) {
    r_fault(c, rip, "guest system trap");
}
#endif

void r_call_ind(CPU *c, uint64_t target, uint64_t source) {
    RMachine *m = c->thread;
#ifdef R_HLE
    // Per-thread positive cache. The module catalogue is immutable during a
    // launch. Verify the complete VA and never cache misses or host tokens.
    RLoader *loader = m->loader;
    uint64_t token = target - R_HOST_BASE;
    bool host = !(token & 15) && (token >> 4) < loader->host_count;
    gfn fn;
    if (host) {
        fn=loader->host[token >> 4].fn;
    } else {
        // Wrap at 32 bits before selecting the high 12 hash bits.
        unsigned index=((uint32_t)(target>>4)*2654435761u)>>20;
        if (m->win->dispatch_cache[index].target==target && target)
            fn=m->win->dispatch_cache[index].fn;
        else {
            fn=lookup(m,target);
            if (fn) {
                m->win->dispatch_cache[index].target=target;
                m->win->dispatch_cache[index].fn=fn;
            }
        }
    }
#else
    gfn fn = lookup(m, target);
#ifdef R_MULTI
    RLoader *loader = m->loader;
    uint64_t token = target - R_HOST_BASE;
    bool host = !(token & 15) && (token >> 4) < loader->host_count;
    if (host)
        fn = loader->host[token >> 4].fn;
#endif
#endif
    if (!fn)
        miss(c, target, source);
#ifndef R_MULTI
    if (m->stats.edges >= R_EDGE_LIMIT)
        r_fault(c, source, "diagnostic trace overflow");
#endif
    if (m->stats.edges < R_EDGE_LIMIT)
        m->stats.trace[m->stats.edges++] = (REdge){source, target};
#ifdef R_MULTI
    if (host) {
        if ((c->rsp & 15) != 8 || !r_in_span(c->rsp, 40, c->stack_lo, c->stack_hi))
            r_fault(c, source, "Win64 host frame");
        ++loader->host_calls;
        uint64_t previous = loader->current_site;
        loader->current_site = source;
#ifdef R_HLE
        uint64_t previous_token = m->active_token;
        m->active_token = token >> 4;
        WinThread *t=m->win;
        WinProcess *p=t->process;
        unsigned id=token>>4;
        bool timing=p->profile;
        uint64_t begin=timing && !t->host_depth++ ? w_clock() : 0;
        if (!timing && !p->verbose_api && !p->immediate_count[id] &&
            source!=0x140354a20 && source!=0x140261dac && t->unreported<255) {
            if (atomic_load(&p->stopping)) r_fault(c,source,"process stopping");
            t->last_site=source;
            ++t->local_hits[id];
            ++t->unreported;
        } else w_enter(c);
        unsigned method=id-p->com_base;
        if (method<p->com_count) w_com_call(c,method);
        else fn(c);
        if (timing && !--m->win->host_depth) {
            w_profile_end(c,w_clock()-begin);
        }
        m->active_token = previous_token;
#else
        fn(c);
#endif
        loader->current_site = previous;
        c->rsp += 8;
        return;
    }
    if (r_owner(m, source) != r_owner(m, target))
        ++loader->cross_calls;
#ifdef R_HLE
    w_indirect(m, source, target);
#endif
#endif
    ++m->stats.static_calls;
    fn(c);
}

int r_invoke(RMachine *m, const char *name, uint64_t va, uint64_t arg1, uint64_t arg2, uint64_t arg3) {
#ifdef R_G3
    r_eh_reset(m);
#endif
    m->context = name;
    CPU *c = &m->cpu;
    *c = (CPU){.thread=m, .gsbase=m->teb, .stack_lo=m->stack_lo, .stack_hi=m->stack_hi,
               .rsp=m->stack_hi - 32, .rcx=arg1, .rdx=arg2, .r8=arg3, .mxcsr=0x1f80, .fcw=0x37f,
               .rbx=0xBA5E5EED, .rsi=0xBADC0DE, .rbp=0xF00D};
    PUSH(c, UINT64_C(0x535441544943)); // caller's return slot below Win64 shadow space
    switch (sigsetjmp(m->stop, 1)) {
        case 0: break;
        case R_MISS: return R_MISS;
#ifdef R_HLE
        case W_EXIT: return W_EXIT;
        case W_THREAD_EXIT: return W_THREAD_EXIT;
#endif
        default: return R_FAULT;
    }
    gfn fn = lookup(m, va);
    if (!fn)
        miss(c, va, 0);
    ++m->stats.static_calls;
#ifdef R_HLE
    if (m->win->process->verbose_api || strcmp(name,"XAudio2Callback"))
        w_trace(m, "ENTER context=%s va=%#" PRIx64 " route=" R_ROUTE, name, va);
#endif
    fn(c);
#ifdef R_HLE
    // Win64 x64 calling convention, MXCSR[0:5] are volatile exception
    // status flags. Check every control bit, including DAZ, masks and RC.
    // r_invoke owns this outer CPU and initializes it on every invocation.
    if ((c->mxcsr&0x3fu) && !strcmp(name,"CreateThread"))
        w_trace(m,"THREAD_FP entry=%#lx exit_mxcsr=%#x status=%#x",va,c->mxcsr,c->mxcsr&0x3fu);
    c->mxcsr &= ~0x3fu;
    // The Havok worker sets MXCSR.FTZ at 0x140557f06 and exits with
    // that thread-local mode. A terminating CreateThread entry has no
    // guest caller. Restore the calling environment at this outer boundary
    // only. Nested calls, callbacks and all other control bits stay strict.
    if (va==UINT64_C(0x140542a00) && !strcmp(name,"CreateThread") && c->mxcsr==0x9f80) {
        w_trace(m,"THREAD_FP entry=%#lx exit_mxcsr=%#x restore=0x1f80",va,c->mxcsr);
        c->mxcsr=0x1f80;
    }
    if (c->mxcsr!=0x1f80 || c->rbx!=0xBA5E5EED || c->rsi!=0xBADC0DE || c->rbp!=0xF00D)
        w_trace(m,"ABI_STATE entry=%#lx mxcsr=%#x rbx=%#lx rsi=%#lx rbp=%#lx",
                va,c->mxcsr,c->rbx,c->rsi,c->rbp);
#endif
    if (c->rsp != m->stack_hi - 32 || rds64(c->rsp - 8) != UINT64_C(0x535441544943) ||
        c->rbx != 0xBA5E5EED || c->rsi != 0xBADC0DE || c->rbp != 0xF00D || c->mxcsr != 0x1f80)
        r_fault(c, va, "guest ABI restoration");
    return R_INVOKE_OK;
}

// x87 and SSE state only. XSAVE/OSXSAVE make XGETBV(0) a valid probe.
// Leaf D advertises legacy state plus the 64-byte XSAVE header, no YMM.
#define R_XCR0 3u
void cpu_cpuid(CPU *c) {
    RMachine *m = c->thread;
    ++m->stats.cpuid_calls;
    uint32_t leaf = (uint32_t)c->rax, sub = (uint32_t)c->rcx;
    uint32_t a = 0, b = 0, d = 0, x = 0;
    switch (leaf) {
        case 0:
            a = 13;
            b = 0x756e6547; d = 0x49656e69; x = 0x6c65746e; // GenuineIntel
            break;
        case 1:
            a = 0x000306a9;
            b = (1u << 16) | (8u << 8);
            x = (1u << 0) | (1u << 9) | (1u << 13) | (1u << 19) | (1u << 20) |
                (1u << 23) | (1u << 26) | (1u << 27);
            d = (1u << 0) | (1u << 4) | (1u << 8) | (1u << 15) | (1u << 19) |
                (1u << 23) | (1u << 24) | (1u << 25) | (1u << 26);
            break;
        case 7:
            break;  // no AVX2, AVX-512 or additional subleaves
        case 13:
            if (!sub) {
                a = R_XCR0;
                b = x = 576;
            }
            break;
        default:
            break;
    }
    c->rax = a;
    c->rbx = b;
    c->rcx = x;
    c->rdx = d;
}

uint64_t r_xgetbv(CPU *c, uint32_t index, uint64_t rip) {
    RMachine *m = c->thread;
    ++m->stats.xgetbv_calls;
    if (index)
        r_fault(c, rip, "unsupported XCR");
    return R_XCR0;
}

double r_round_quiet(CPU *c, double value) {
    switch ((c->mxcsr >> 13) & 3u) {
        case 1: return floor(value);
        case 2: return ceil(value);
        case 3: return trunc(value);
        default: return __builtin_roundeven(value);
    }
}

// G1 exercises finite, in-range CVTPS2DQ with masked exceptions.
double sse_round(CPU *c, double value) {
    double rounded = r_round_quiet(c, value);
    if (isfinite(value) && rounded != value)
        c->mxcsr |= 1u << 5;
    return rounded;
}
