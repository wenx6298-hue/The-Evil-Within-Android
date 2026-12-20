// Win64 v1 metadata only. The Android loader and the offline Windows audit
// use identical validation and lookup code over a non-executable image view.
// The includer supplies little-endian rd8 and rd32.
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { MAX_CHAIN=32 };

typedef struct {
    uint64_t base;
    uint32_t size, pdata, pdata_count;
} RUnwindTable;

static bool table_span(const RUnwindTable *mod, uint64_t rva, uint64_t bytes) {
    return rva < mod->size && bytes <= mod->size-rva;
}

static unsigned slots(unsigned op, unsigned info) {
    switch (op) {
    case 0: case 2: return 1;                    // PUSH_NONVOL, ALLOC_SMALL
    case 1: return info == 0 ? 2 : info == 1 ? 3 : 0;
    // SET_FPREG OpInfo is reserved. Older producers may duplicate the
    // frame offset there. Only the UNWIND_INFO header supplies that offset.
    case 3: return 1;
    case 4: case 8: return 2;                    // SAVE_NONVOL, SAVE_XMM128
    case 5: case 9: return 3;                    // far forms
    case 10: return info <= 1;                   // PUSH_MACHFRAME
    default: return 0;
    }
}

static uint64_t trailer(uint64_t info) {
    return info + 4 + 2*((rd8(info+2)+1) & ~1u);
}

static bool valid_row(const RUnwindTable *mod, uint64_t row, unsigned depth) {
    uint64_t base = mod->base;
    if (depth >= MAX_CHAIN || !table_span(mod, row-base, 12))
        return false;
    uint32_t start = rd32(row), end = rd32(row+4), uw = rd32(row+8);
    if (!start || start >= end || end > mod->size || (uw & 3) ||
        !table_span(mod, uw, 4))
        return false;
    uint64_t info = base+uw, tail = trailer(info);
    unsigned flags = rd8(info) >> 3, count = rd8(info+2);
    unsigned extra = flags == 4 ? 12 : flags ? 4 : 0;
    if ((rd8(info) & 7) != 1 || flags > 4 ||
        !table_span(mod, uw, tail-info+extra))
        return false;
    for (unsigned i = 0; i < count; ) {
        uint8_t tag = rd8(info+5+2*i);
        unsigned n = slots(tag & 15, tag >> 4);
        if (!n || i+n > count || ((tag & 15) == 3 && !(rd8(info+3) & 15)))
            return false;
        i += n;
    }
    if (flags == 4)
        return valid_row(mod, tail, depth+1);
    return !flags || (rd32(tail) && table_span(mod, rd32(tail), 1));
}

static bool register_rows(const RUnwindTable *mod, unsigned *chains) {
    *chains = 0;
    if (mod->pdata_count && !table_span(mod, mod->pdata, 12ull*mod->pdata_count))
        return false;
    uint64_t base = mod->base;
    uint32_t end = 0;
    for (uint32_t i = 0; i < mod->pdata_count; i++) {
        uint64_t row = base + mod->pdata + 12*i;
        if (!valid_row(mod, row, 0) || rd32(row) < end)
            return false;
        end = rd32(row+4);
        if (rd8(base+rd32(row+8)) & 32)
            ++*chains;
    }
    return true;
}

static uint64_t find_row(const RUnwindTable *mod, uint64_t pc) {
    uint64_t base = mod->base, offset = pc-base;
    uint32_t lo = 0, hi = mod->pdata_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi-lo)/2;
        uint64_t row = base+mod->pdata+12*mid;
        if (offset < rd32(row))
            hi = mid;
        else if (offset >= rd32(row+4))
            lo = mid+1;
        else
            return row;
    }
    return 0;
}
