// Win64 FH3 dispatch for the static lifter. Only the native frame containing
// rt_eh_site may receive the nonlocal transfer. All guest calls, including
// destructors and continuations, still require immutable catalog entries.
#include "r_modules.h"
#include <android/log.h>
#include <inttypes.h>
#include <stdlib.h>

enum { LIMIT = 256, NEST = 16, CTX = 1232, SP = 152, IP = 248, X0 = 416, G0 = 120 };
typedef struct { _Alignas(16) uint8_t bytes[CTX]; } Context;
typedef struct {
    jmp_buf jump;
    uint64_t entry, sp, ret, site, token;
    unsigned active;
} Site;
typedef struct {
    uint64_t object, info, frame, fi;
    Context above;
} Active;
typedef struct REh {
    Site sites[LIMIT];
    Active caught[NEST];
    unsigned count, depth;
    uint64_t target, source;
    Context resume;
} Eh;
typedef struct {
    uint64_t base, pc, row, primary, frame, handler, data, fi, entry_sp;
    int state, down;
} Frame;
typedef struct {
    uint64_t handler, type;
    int low;
} Match;

static Eh *local(CPU *c) {
    RMachine *m = c->thread;
    if (!m->eh) m->eh = calloc(1, sizeof(Eh));
    if (!m->eh) r_fault(c, c->fn, "EH storage exhausted");
    return m->eh;
}

void r_eh_reset(RMachine *m) {
    free(m->eh);
    m->eh = NULL;
}

jmp_buf *rt_eh_prepare(CPU *c) {
    RMachine *m = c->thread;
    Eh *e = local(c);
    if (!r_in_span(c->rsp, 8, c->stack_lo, c->stack_hi))
        r_fault(c, c->fn, "EH outside stack");
    while (e->count && e->sites[e->count-1].sp <= c->rsp) e->count--;
    if (e->count == LIMIT) r_fault(c, c->fn, "EH site depth");
    Site *s = &e->sites[e->count++];
    s->sp = c->rsp;
    s->ret = rd64(c->rsp);
    s->entry = c->fn;
    s->site = m->loader->current_site;
    s->token = m->active_token;
    s->active = e->depth;
    return &s->jump;
}

static void capture(CPU *c, uint64_t ctx) {
    if (!r_in_span(c->rsp, 8, c->stack_lo, c->stack_hi))
        r_fault(c, c->fn, "context return slot");
    memset((void *)ctx, 0, CTX);
    wr32(ctx+48, 0x10000b); // AMD64 CONTROL | INTEGER | FLOATING_POINT
    wr32(ctx+52, c->mxcsr);
    wr16(ctx+56, 0x33);
    wr16(ctx+66, 0x2b);
    wr32(ctx+68, 0x202 | (c->carried_cf & 1) | ((c->carried_zf & 1) << 6) |
         ((c->carried_sf & 1) << 7) | ((c->carried_of & 1) << 11));
    memcpy((void *)(ctx+G0), &c->rax, 16*8);
    wr64(ctx+SP, c->rsp+8);
    wr64(ctx+IP, rd64(c->rsp));
    wr16(ctx+256, c->fcw);
    wr16(ctx+258, c->fsw | ((c->top & 7) << 11));
    wr32(ctx+280, c->mxcsr);
    memcpy((void *)(ctx+X0), c->xmm, sizeof c->xmm);
}

void r_capture_context(CPU *c) {
    if (!r_guest_range(c->thread, c->rcx, CTX, true)) r_fault(c, c->fn, "RtlCaptureContext buffer");
    capture(c, c->rcx);
}

void rt_eh_resumed(CPU *c) {
    RMachine *m = c->thread;
    Eh *e = local(c);
    if (!e->count || !e->target) r_fault(c, c->fn, "unscheduled EH resume");
    Site *s = &e->sites[e->count-1];
    uint64_t ctx = (uintptr_t)&e->resume, target = e->target;
    e->target = 0;
    m->loader->current_site = s->site;
    m->active_token = s->token;
    e->depth = s->active;
    memcpy(&c->rax, (void *)(ctx+G0), 16*8);
    memcpy(c->xmm, (void *)(ctx+X0), sizeof c->xmm);
    c->mxcsr = rd32(ctx+52);
    c->fcw = rd16(ctx+256);
    c->fn = s->entry;
    m->eh_resumes++;
    __android_log_print(ANDROID_LOG_INFO, R_TAG, "EH resume entry=%#" PRIx64 " ip=%#" PRIx64
                        " sp=%#" PRIx64, c->fn, target, c->rsp);
    r_require_guest(c, target, e->source);
    r_call_ind(c, target, e->source);
}

static uint64_t image(CPU *c, uint64_t base, uint32_t rva, size_t n) {
    RModule *mod = r_owner(c->thread, base);
    if (!mod || mod->spec->base != base || !rva || !r_in_image(mod, rva, n))
        r_fault(c, c->fn, "EH metadata bounds");
    return base+rva;
}

static uint64_t memory(CPU *c, uint64_t p, size_t n, bool write) {
    if (!r_guest_range(c->thread, p, n, write)) r_fault(c, c->fn, "EH object bounds");
    return p;
}

static int state_at(CPU *c, Frame *f, uint64_t pc) {
    uint32_t n = rd32(f->fi+20);
    int state = -1;
    if (!n) return state;
    uint64_t table = image(c, f->base, rd32(f->fi+24), 8ull*n);
    for (uint32_t i = 0; i < n && rd32(table+8*i) <= pc-f->base; ++i)
        state = (int32_t)rd32(table+8*i+4);
    if (state < -1 || state >= (int32_t)rd32(f->fi+4)) r_fault(c, pc, "FH3 invalid state");
    return state;
}

static void step(CPU *c, Frame *f, Context *next) {
    uint64_t ctx = (uintptr_t)next, sp = rd64(ctx+SP);
    *f = (Frame){.pc=rd64(ctx+IP), .state=-1, .down=-1};
    RModule *mod = r_owner(c->thread, f->pc-1);
    if (!mod) r_fault(c, f->pc, "unwind boundary");
    f->base = mod->spec->base;
    f->handler = r_walk_frame(c, ctx, f->pc-1, &f->frame, &f->data, &f->row, &f->primary, 3);
    f->entry_sp = rd64(ctx+SP)-8;
    if (f->entry_sp < sp || !r_in_span(f->entry_sp, 8, c->stack_lo, c->stack_hi))
        r_fault(c, f->pc, "unwind made no progress");
    if (f->data && r_in_image(mod, f->data-f->base, 4)) {
        uint32_t off = rd32(f->data);
        if (off && r_in_image(mod, off, 40) && rd32(f->base+off)-0x19930520u <= 2) {
            f->fi = f->base+off;
            f->state = state_at(c, f, f->pc);
        }
    }
}

static const char *name(CPU *c, uint64_t base, uint32_t off) {
    uint64_t p = image(c, base, off, 17)+16;
    size_t left = r_owner(c->thread, base)->spec->size - off - 16;
    if (!memchr((void *)p, 0, left)) r_fault(c, c->fn, "EH unterminated name");
    return (const char *)p;
}

// Match MSVC TypeDescriptors by identity or by decorated name across modules.
// ThrowInfo and CatchableType RVAs are relative to the throwing module.
static bool match(CPU *c, Frame *f, uint64_t base, uint64_t info, Match *out) {
    if (!f->fi || f->state < 0 || !rd32(f->fi+12)) return false;
    uint32_t count = rd32(f->fi+12);
    uint64_t map = image(c, f->base, rd32(f->fi+16), 20ull*count);
    for (uint32_t t = 0; t < count; ++t) {
        uint64_t tb = map+20*t;
        int low = (int32_t)rd32(tb);
        if (f->state < low || f->state > (int32_t)rd32(tb+4)) continue;
        uint32_t n = rd32(tb+12);
        uint64_t handlers = image(c, f->base, rd32(tb+16), 20ull*n);
        for (uint32_t i = 0; i < n; i++) {
            uint64_t h = handlers+20*i;
            uint32_t type = rd32(h+4);
            *out = (Match){.handler=h, .low=low};
            if (!type || !*name(c, f->base, type)) return true;
            uint64_t types = image(c, base, rd32(info+12), 4);
            uint32_t nt = rd32(types);
            image(c, base, rd32(info+12), 4+4ull*nt);
            for (uint32_t k = 0; k < nt; ++k) {
                uint64_t ct = image(c, base, rd32(types+4+4*k), 28);
                if ((rd32(ct)&2) && !(rd32(h)&8)) continue;
                if ((rd32(info)&3) & ~rd32(h)) continue;
                if (!strcmp(name(c, base, rd32(ct+4)), name(c, f->base, type))) {
                    out->type = ct;
                    return true;
                }
            }
        }
    }
    return false;
}

static uint64_t adjust(CPU *c, uint64_t p, uint64_t ct) {
    int vb = (int32_t)rd32(ct+12);
    uint64_t dest = p+(int32_t)rd32(ct+8);
    if (vb >= 0) {
        uint64_t table = rd64(memory(c, p+vb, 8, false));
        dest += vb+(int64_t)(int32_t)rd32(memory(c, table+(int32_t)rd32(ct+16), 4, false));
    }
    return dest;
}

static void bind_object(CPU *c, Frame *f, Match *cl, uint64_t base, uint64_t object) {
    uint64_t ct = cl->type, h = cl->handler;
    if (!ct || !rd32(h+8)) return;
    uint64_t dest = f->frame+(int32_t)rd32(h+8);
    unsigned size = rd32(ct+20), prop = rd32(ct);
    if (rd32(h)&8) {
        wr64(memory(c, dest, 8, true), adjust(c, object, ct));
        return;
    }
    memory(c, dest, size, true);
    uint64_t source = (prop&1) ? object : adjust(c, object, ct);
    memory(c, source, size, false);
    if (!(prop&1) && rd32(ct+24)) {
        uint64_t args[] = {dest, source, 1};
        r_callback(c, base+rd32(ct+24), args, (prop&4) ? 3 : 2);
    } else {
        memmove((void *)dest, (void *)source, size);
        if ((prop&1) && size == 8 && rd64(dest) && !strncmp(name(c, base, rd32(ct+4)), ".P", 2))
            wr64(dest, adjust(c, rd64(dest), ct));
    }
}

static void cleanup(CPU *c, Frame *f) {
    if (!f->fi || f->state <= f->down) return;
    uint64_t actions = image(c, f->base, rd32(f->fi+8), 8ull*rd32(f->fi+4));
    int state = f->state;
    while (state > f->down) {
        uint64_t action = actions+8*state;
        int next = (int32_t)rd32(action);
        if (next < -1 || next >= state) r_fault(c, f->pc, "FH3 unwind cycle");
        if (rd32(action+4)) {
            uint64_t args[] = {0, f->frame};
            r_callback(c, f->base+rd32(action+4), args, 2);
            ((RMachine *)c->thread)->eh_cleanups++;
        }
        state = next;
    }
}

static _Noreturn void transfer(CPU *c, Frame *f, Context *target, uint64_t ip) {
    Eh *e = local(c);
    r_require_guest(c, ip, f->pc);
    while (e->count && e->sites[e->count-1].sp < f->entry_sp) e->count--;
    if (!e->count) r_fault(c, ip, "EH target has no live site");
    Site *s = &e->sites[e->count-1];
    if (s->sp != f->entry_sp || s->entry != f->primary || rd64(s->sp) != s->ret)
        r_fault(c, ip, "EH site/return identity mismatch");
    e->resume = *target;
    e->target = ip;
    e->source = f->pc;
    _longjmp(s->jump, 1);
}

// Pass language-specific SEH handlers a real guest DISPATCHER_CONTEXT and
// EXCEPTION_RECORD below the throwing stack. Neither may alias host memory.
static void seh(CPU *c, Frame *f, Context *ctx, uint64_t rec, uint64_t ip, unsigned flags) {
    if (!f->handler || f->fi) return;
    uint64_t old = c->rsp;
    uint64_t p = (old-CTX-256) & ~15ull;
    if (!r_in_span(p, CTX+256, c->stack_lo, c->stack_hi)) r_fault(c, f->pc, "SEH stack");
    c->rsp = p;
    memset((void *)p, 0, CTX+256);
    uint64_t record = p+80, context = p+256;
    if (rec) memcpy((void *)record, (void *)memory(c, rec, 152, false), 152);
    else {
        wr32(record, 0xc0000027);
        wr64(record+16, f->pc);
    }
    wr32(record+4, rd32(record+4) | flags);
    memcpy((void *)context, ctx, CTX);
    uint64_t fields[] = {f->pc, f->base, f->row, f->frame, ip, context, f->handler, f->data, 0, 0};
    memcpy((void *)p, fields, sizeof fields);
    uint64_t args[] = {record, f->frame, context, p};
    uint32_t disposition = r_callback(c, f->handler, args, 4);
    c->rsp = old;
    if (disposition != 1) r_fault(c, f->pc, "SEH unsupported disposition");
}

static _Noreturn void dispatch(CPU *c, uint64_t object, uint64_t info, uint64_t rec) {
    RMachine *m = c->thread;
    Eh *e = local(c);
    m->eh_throws++;
    if (!info) {
        if (!e->depth) r_fault(c, c->fn, "C++ rethrow without an active catch");
        object = e->caught[e->depth-1].object;
        info = e->caught[e->depth-1].info;
    }
    RModule *thrower = r_owner(m, info);
    if (!thrower || !object) r_fault(c, c->fn, "invalid C++ throw");
    uint64_t base = thrower->spec->base;
    image(c, base, info-base, 16);
    Context next, current;
    capture(c, (uintptr_t)&next);
    Frame path[LIMIT];
    Match cl;
    unsigned outer = e->depth;
    for (unsigned i = 0; i < LIMIT; i++) {
        if (!r_owner(m, rd64((uintptr_t)&next+IP)-1)) {
            if (!outer || rd64((uintptr_t)&next+IP) != UINT64_C(0x43414c4c4241434b))
                r_fault(c, c->fn, "uncaught C++ exception");
            next = e->caught[--outer].above;
        }
        current = next;
        Frame *f = &path[i];
        step(c, f, &next);
        if (outer && f->fi && f->fi == e->caught[outer-1].fi &&
            rd64((uintptr_t)&next+IP) == UINT64_C(0x43414c4c4241434b))
            f->frame = e->caught[outer-1].frame;
        if (!match(c, f, base, info, &cl)) {
            if (rec && f->handler && !f->fi) seh(c, f, &current, rec, 0, 0);
            continue;
        }
        f->down = cl.low;
        bind_object(c, f, &cl, base, object);
        for (unsigned j = 0; j <= i; j++) {
            cleanup(c, &path[j]);
            if (rec && path[j].handler && !path[j].fi)
                seh(c, &path[j], &current, rec, 0, 2);
        }
        if (outer == NEST) r_fault(c, f->pc, "nested catch limit");
        e->depth = outer+1;
        e->caught[outer] = (Active){object, info, f->frame, f->fi, next};
        uint64_t args[] = {0, f->frame};
        uint64_t dest = r_callback(c, f->base+rd32(cl.handler+12), args, 2);
        e->depth = outer;
        if (rd32(info+4)) r_callback(c, base+rd32(info+4), &object, 1);
        transfer(c, f, &current, dest);
    }
    r_fault(c, c->fn, "C++ frame limit");
}

void r_throw_cpp(CPU *c) {
    dispatch(c, c->rcx, c->rdx, 0);
}

void r_raise_exception(CPU *c) {
    uint32_t count = c->r8, code = c->rcx;
    uint64_t sp = c->rsp;
    if (count > 15 || !r_in_span(sp-160, 160, c->stack_lo, c->stack_hi))
        r_fault(c, c->fn, "RaiseException bounds");
    uint64_t rec = sp-160;
    memset((void *)rec, 0, 152);
    wr32(rec, code);
    wr32(rec+4, c->rdx & 1);
    wr64(rec+16, rd64(sp));
    wr32(rec+24, count);
    if (count) memcpy((void *)(rec+32), (void *)memory(c, c->r9, count*8, false), count*8);
    // Reserve a record below a copy of the return slot for callbacks. The
    // context itself must start at the actual caller, above the original slot.
    if (code == 0xe06d7363 && count == 4 && rd64(rec+32)-0x19930520ull <= 2) {
        // The record lives inside the TEB's private diagnostic area across
        // nested guest calls, never in shadow space overwritten by cleanup.
        unsigned level = local(c)->depth;
        uint64_t saved = ((RMachine *)c->thread)->teb+0x3000+level*160;
        memcpy((void *)saved, (void *)rec, 152);
        dispatch(c, rd64(saved+40), rd64(saved+48), saved);
    }
    __android_log_print(ANDROID_LOG_ERROR, R_TAG, "RaiseException code=%#x flags=%#x pc=%#" PRIx64,
                        code, (unsigned)c->rdx, rd64(sp));
    r_fault(c, rd64(sp), "[HLE_UNIMPL] KERNEL32.dll!RaiseException (non-C++ SEH)");
}

void r_unwind_ex(CPU *c) {
    RMachine *m = c->thread;
    uint64_t target = c->rcx, ip = c->rdx, record = c->r8, value = c->r9;
    if (!r_in_span(c->rsp, 56, c->stack_lo, c->stack_hi)) r_fault(c, c->fn, "RtlUnwindEx args");
    uint64_t out = memory(c, rd64(c->rsp+40), CTX, true);
    Context next, current;
    capture(c, (uintptr_t)&next);
    for (unsigned i = 0; i < LIMIT; ++i) {
        if (!r_owner(m, rd64((uintptr_t)&next+IP)-1))
            r_fault(c, ip, target ? "RtlUnwindEx missing target" : "RtlUnwindEx exit unwind");
        current = next;
        Frame f;
        step(c, &f, &next);
        bool last = f.frame == target;
        if (target && f.frame > target) r_fault(c, ip, "RtlUnwindEx invalid target");
        if (last && f.fi) f.down = state_at(c, &f, ip);
        cleanup(c, &f);
        seh(c, &f, &current, record, ip, 2 | (last ? 32 : target ? 0 : 4));
        if (last) {
            wr64((uintptr_t)&current+IP, ip);
            wr64((uintptr_t)&current+G0, value);
            memcpy((void *)out, &current, CTX);
            transfer(c, &f, &current, ip);
        }
    }
    r_fault(c, ip, "RtlUnwindEx frame limit");
}
