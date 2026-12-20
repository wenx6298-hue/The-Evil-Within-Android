#include "r_modules.h"

static bool preserved(const CPU *old, const CPU *now) {
    return old->rbx == now->rbx && old->rbp == now->rbp &&
           old->rdi == now->rdi && old->rsi == now->rsi &&
           old->r12 == now->r12 && old->r13 == now->r13 &&
           old->r14 == now->r14 && old->r15 == now->r15 &&
           old->gsbase == now->gsbase && old->fcw == now->fcw &&
           !((old->mxcsr ^ now->mxcsr) & 0xffc0) &&
           !memcmp(&old->xmm[6], &now->xmm[6], 10*sizeof(XMM));
}

// Synchronous integer/pointer Win64 callback. Never cast a guest pointer to
// a native function. Restore the enclosing host-call CPU even for nested calls.
uint64_t r_callback(CPU *c, uint64_t address, const uint64_t *argv, unsigned argc) {
    RMachine *m = c->thread;
    uint64_t source = m->loader->current_site;
    r_require_guest(c, address, source);
    if (argc > 64 || (argc && !argv))
        r_fault(c, source, "invalid callback");
    CPU saved = *c;
    size_t bytes = (argc < 4 ? 4 : argc)*8;
    uint64_t home = (c->rsp-bytes) & ~UINT64_C(15);
    if (!r_in_span(home-8, bytes+8, c->stack_lo, c->stack_hi))
        r_fault(c, source, "callback stack guard");
    c->rsp = home;
    memset((void *)home, 0, 32);
    c->rcx = argc > 0 ? argv[0] : 0;
    c->rdx = argc > 1 ? argv[1] : 0;
    c->r8 = argc > 2 ? argv[2] : 0;
    c->r9 = argc > 3 ? argv[3] : 0;
    for (unsigned i = 4; i < argc; ++i)
        wr64(home+i*8, argv[i]);
    const uint64_t sentinel = UINT64_C(0x43414c4c4241434b);
    PUSH(c, sentinel);
    ++m->loader->reverse_calls;
    r_call_ind(c, address, source);
    if (!preserved(&saved, c) || c->rsp != home || rd64(home-8) != sentinel)
        r_fault(c, source, "callback ABI restoration");
    uint64_t result = c->rax;
    *c = saved;
    return result;
}

// Single guest thread, synchronous InitOnceExecuteOnce. A reentrant attempt
// on the same pending object is a diagnostic stop, never a pretend success.
void r_init_once(CPU *c) {
    RMachine *m = c->thread;
    uint64_t slot = c->rcx, callback = c->rdx, context = c->r9;
    uint64_t site = m->loader->current_site;
    if ((slot & 7) || !r_guest_range(m, slot, 8, true) ||
        (context && !r_guest_range(m, context, 8, true)))
        r_fault(c, site, "InitOnce pointer");
    uint64_t state = rd64(slot);
    if (!state) {
        wr64(slot, 1);
        uint64_t args[] = {slot, c->r8, context};
        if (!(uint32_t)r_callback(c, callback, args, 3)) {
            wr64(slot, 0);
            c->rax = 0;
            return;
        }
        uint64_t value = context ? rd64(context) : 0;
        if (value & 3)
            r_fault(c, site, "InitOnce reserved bits");
        wr64(slot, value | 2);
    } else if ((state & 3) == 2) {
        if (context)
            wr64(context, state & ~UINT64_C(3));
    } else {
        r_fault(c, site, "pending or invalid InitOnce");
    }
    c->rax = 1;
}
