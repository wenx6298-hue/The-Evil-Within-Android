// Windows AMD64 exception directory and UNWIND_INFO v1, independent of the
// host's AArch64 unwinder. Addresses returned to the guest point into its own PE.
#include "r_modules.h"

#include "r_unwind_registry.h"

enum { CTX_SIZE=1232, GPR=120, RIP=248, XMM0=416, RSP=4 };

static RUnwindTable table_of(const RModule *mod) {
    return (RUnwindTable){mod->spec->base, mod->spec->size, mod->pdata, mod->pdata_count};
}

bool r_register_unwind(RModule *mod) {
    RUnwindTable table = table_of(mod);
    return register_rows(&table, &mod->chains);
}

void r_lookup_function_entry(CPU *c) {
    RMachine *m = c->thread;
    RModule *mod = r_owner(m, c->rcx);
    ++m->loader->lookups;
    RUnwindTable table = mod ? table_of(mod) : (RUnwindTable){0};
    c->rax = find_row(&table, c->rcx);
    if (c->rax) {
        if (!r_guest_range(m, c->rdx, 8, true))
            r_fault(c, m->loader->current_site, "lookup image-base pointer");
        wr64(c->rdx, mod->spec->base);
    }
}

typedef struct {
    CPU *c;
    uint64_t ctx, locations, rsp, frame, pc;
    bool machine_frame;
} Walk;

static uint64_t reg(Walk *w, unsigned id) {
    return rd64(w->ctx+GPR+id*8);
}

static uint64_t stack(Walk *w, uint64_t ptr, size_t size) {
    if (!r_in_span(ptr, size, w->c->stack_lo, w->c->stack_hi))
        r_fault(w->c, w->pc, "unwind outside guest stack");
    return ptr;
}

static void restore(Walk *w, unsigned id, uint64_t addr, bool xmm) {
    unsigned size = xmm ? 16 : 8;
    uint64_t target = w->ctx+(xmm ? XMM0 : GPR)+id*size;
    memmove((void *)target, (void *)stack(w, addr, size), size);
    if (w->locations)
        wr64(w->locations + (id+(xmm ? 0 : 16))*8, addr);
}

static void pop_return(Walk *w, unsigned cleanup) {
    wr64(w->ctx+RIP, rd64(stack(w, w->rsp, 8)));
    w->rsp += 8+cleanup;
}

// Recognize a constrained AMD64 epilogue for unwind metadata purposes only.
// First match the entire sequence. Do not change CONTEXT on a partial match.
static bool epilogue(Walk *w, uint64_t begin, uint64_t end, unsigned frame_reg) {
    uint64_t p = w->pc, rsp = w->rsp;
    unsigned pops[16], n = 0, cleanup = 0;
    if (p+4 <= end && rd8(p) == 0x48 && rd8(p+1) == 0x83 && rd8(p+2) == 0xc4) {
        rsp += (int8_t)rd8(p+3);
        p += 4;
    } else if (p+7 <= end && rd8(p) == 0x48 && rd8(p+1) == 0x81 && rd8(p+2) == 0xc4) {
        rsp += (int32_t)rd32(p+3);
        p += 7;
    } else if (frame_reg && p+4 <= end && (rd8(p) & 0xfe) == 0x48 && rd8(p+1) == 0x8d) {
        unsigned modrm = rd8(p+2), base = (modrm & 7) | ((rd8(p) & 1) << 3);
        if ((modrm & 56) != 32 || base != frame_reg || (base & 7) == 4)
            return false;
        if ((modrm >> 6) == 1) {
            rsp = reg(w, base)+(int8_t)rd8(p+3);
            p += 4;
        } else if ((modrm >> 6) == 2 && p+7 <= end) {
            rsp = reg(w, base)+(int32_t)rd32(p+3);
            p += 7;
        } else {
            return false;
        }
    }
    while (p < end && n < 16) {
        unsigned prefix = (rd8(p) & 0xf0) == 0x40;
        if (p+prefix >= end || (rd8(p+prefix) & 0xf8) != 0x58)
            break;
        pops[n++] = (rd8(p+prefix) & 7) + (prefix ? (rd8(p) & 1)*8 : 0);
        p += 1+prefix;
    }
    if (p >= end)
        return false;
    uint8_t op = rd8(p);
    if (op == 0xc2 && p+3 <= end) {
        cleanup = rd16(p+1);
    } else if ((op == 0xe9 && p+5 <= end) || (op == 0xeb && p+2 <= end)) {
        uint64_t target = op == 0xe9 ? p+5+(int32_t)rd32(p+1) : p+2+(int8_t)rd8(p+1);
        if (p == w->pc || (target >= begin && target < end))
            return false;
    } else if (!(op == 0xc3 || (op == 0xf3 && p+2 <= end && rd8(p+1) == 0xc3) ||
                 (op == 0xff && p+6 <= end && rd8(p+1) == 0x25) ||
                 ((op & 0xfe) == 0x48 && p+3 <= end && rd8(p+1) == 0xff &&
                  (rd8(p+2) & 0xf8) == 0xe0))) {
        return false;
    }
    w->rsp = rsp;
    for (unsigned i = 0; i < n; i++) {
        restore(w, pops[i], w->rsp, false);
        w->rsp += 8;
    }
    pop_return(w, cleanup);
    return true;
}

static uint64_t establisher(Walk *w, uint64_t info, uint64_t offset) {
    unsigned id = rd8(info+3) & 15;
    if (!id)
        return w->rsp;
    bool established = offset >= rd8(info+1) || (rd8(info) & 32);
    for (unsigned i = 0; !established && i < rd8(info+2); ) {
        uint64_t p = info+4+2*i;
        unsigned tag = rd8(p+1);
        established = (tag & 15) == 3 && rd8(p) <= offset;
        i += slots(tag & 15, tag >> 4);
    }
    return established ? reg(w, id) - (rd8(info+3) & 0xf0) : w->rsp;
}

static void unwind_codes(Walk *w, uint64_t info, uint64_t offset) {
    for (unsigned i = 0; i < rd8(info+2); ) {
        uint64_t p = info+4+2*i;
        unsigned tag = rd8(p+1), op = tag & 15, arg = tag >> 4;
        unsigned n = slots(op, arg);
        i += n;
        if (rd8(p) > offset)
            continue; // operation has not executed in the interrupted prologue
        uint64_t value = n == 3 ? rd32(p+2) : n == 2 ? rd16(p+2) : 0;
        switch (op) {
        case 0:
            restore(w, arg, w->rsp, false);
            w->rsp += 8;
            break;
        case 1: w->rsp += arg ? value : 8*value; break;
        case 2: w->rsp += 8*(arg+1); break;
        case 3: w->rsp = reg(w, rd8(info+3) & 15) - (rd8(info+3) & 0xf0); break;
        case 4: case 5: restore(w, arg, w->frame + (op == 4 ? 8*value : value), false); break;
        case 8: case 9: restore(w, arg, w->frame + (op == 8 ? 16*value : value), true); break;
        case 10: {
            uint64_t frame = stack(w, w->rsp+8*arg, 40);
            wr64(w->ctx+RIP, rd64(frame));
            w->rsp = rd64(frame+24);
            w->machine_frame = true;
            break;
        }
        default: r_fault(w->c, w->pc, "unknown unwind operation");
        }
    }
}

static uint64_t unwind(CPU *c, uint64_t base, uint64_t pc, uint64_t row, uint64_t ctx,
                       uint64_t data, uint64_t out, uint64_t locations, unsigned mask,
                       uint64_t *primary, bool at_return) {
    RMachine *m = c->thread;
    Walk w = {.c=c, .ctx=ctx, .locations=locations, .pc=pc};
    w.rsp = reg(&w, RSP);
    uint64_t info = base+rd32(row+8), offset = pc-(base+rd32(row));
    w.frame = establisher(&w, info, offset);
    wr64(out, w.frame);
    ++m->loader->unwinds;
    bool prologue = offset < rd8(info+1);
    if (!at_return && !prologue && epilogue(&w, base+rd32(row), base+rd32(row+4), rd8(info+3) & 15)) {
        wr64(ctx+GPR+8*RSP, w.rsp);
        return 0;
    }
    for (unsigned depth = 0; depth < MAX_CHAIN; depth++) {
        unwind_codes(&w, info, offset);
        unsigned flags = rd8(info) >> 3;
        uint64_t tail = trailer(info);
        if (flags != 4) {
            if (!w.machine_frame)
                pop_return(&w, 0);
            wr64(ctx+GPR+8*RSP, w.rsp);
            if (!prologue && (flags & mask & 3)) {
                if (data)
                    wr64(data, tail+4);
                return base+rd32(tail);
            }
            return 0;
        }
        ++m->loader->chain_steps;
        if (primary)
            *primary = base+rd32(tail);
        info = base+rd32(tail+8);
        offset = UINT64_MAX;  // chained parent prologue was already executed
    }
    r_fault(c, pc, "excessive unwind chain");
}

void r_virtual_unwind(CPU *c) {
    RMachine *m = c->thread;
    uint64_t base = c->rdx, pc = c->r8, row = c->r9;
    RModule *mod = r_owner(m, pc);
    RUnwindTable table = mod ? table_of(mod) : (RUnwindTable){0};
    if (!mod || base != table.base || !row || row != find_row(&table, pc) ||
        !valid_row(&table, row, 0) || !r_in_span(c->rsp, 72, c->stack_lo, c->stack_hi))
        r_fault(c, pc, "invalid unwind record");
    uint64_t ctx = rd64(c->rsp+40), data = rd64(c->rsp+48), out = rd64(c->rsp+56);
    uint64_t locations = rd64(c->rsp+64);
    if (!r_guest_range(m, ctx, CTX_SIZE, true) || !r_guest_range(m, out, 8, true) ||
        (data && !r_guest_range(m, data, 8, true)) ||
        (locations && !r_guest_range(m, locations, 256, true)))
        r_fault(c, pc, "invalid unwind output");
    c->rax = unwind(c, base, pc, row, ctx, data, out, locations, c->rcx, NULL, false);
}

#ifdef R_G3
// A saved CALL return address can be just past a function, or point into
// an epilogue that has not run. Look up the calling instruction instead.
uint64_t r_walk_frame(CPU *c, uint64_t ctx, uint64_t pc, uint64_t *frame, uint64_t *data,
                      uint64_t *row, uint64_t *primary, unsigned flags) {
    RMachine *m = c->thread;
    RModule *mod = r_owner(m, pc);
    if (!mod) r_fault(c, pc, "unwind outside loaded modules");
    RUnwindTable table = table_of(mod);
    *row = find_row(&table, pc);
    *data = 0;
    if (!*row) {
        uint64_t sp = rd64(ctx+GPR+RSP*8);
        if (!r_in_span(sp, 8, c->stack_lo, c->stack_hi))
            r_fault(c, pc, "leaf unwind outside stack");
        *frame = sp;
        *primary = 0;
        wr64(ctx+RIP, rd64(sp));
        wr64(ctx+GPR+RSP*8, sp+8);
        return 0;
    }
    if (!valid_row(&table, *row, 0)) r_fault(c, pc, "unwind row changed");
    *primary = table.base+rd32(*row);
    return unwind(c, table.base, pc, *row, ctx, (uintptr_t)data, (uintptr_t)frame, 0,
                  flags, primary, true);
}
#endif
