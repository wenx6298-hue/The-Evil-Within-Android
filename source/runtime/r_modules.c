// Identity-map verified PE data, never its machine code as executable memory.
// The fixed slot plan is part of the offline catalog because lifted RIP-relative
// constants must agree with the DIR64 values produced by this loader.
#include "r_modules.h"
#include <inttypes.h>
#include <stdio.h>
#include <strings.h>
#ifdef R_HLE
#include "win64/win.h"
#include "fh3_additions.inc"
#endif

#define PE_WRITE UINT32_C(0x80000000)
#define PE_EXEC UINT32_C(0x20000000)

static bool fail(RMachine *m, const char *what, const char *name) {
    snprintf(m->error, sizeof m->error, "%s: %.128s", what, name);
    return false;
}

RModule *r_owner(RMachine *m, uint64_t va) {
    RLoader *l = m->loader;
    for (unsigned i = 0; i < l->count; i++) {
        RModule *mod = &l->modules[i];
        if (va - mod->spec->base < mod->spec->size)
            return mod;
    }
    return NULL;
}

gfn r_resolve(RMachine *m, unsigned id, uint32_t rva) {
    if (id >= m->loader->count)
        return NULL;
    const RModuleSpec *s = m->loader->modules[id].spec;
    uint32_t lo = 0, hi = s->code_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi-lo)/2;
        if (s->code[mid].rva < rva)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo < s->code_count && s->code[lo].rva == rva) return s->code[lo].fn;
#ifdef R_HLE
    if (!id) {
        lo=0; hi=LEN(fh3_additions);
        while (lo<hi) {
            uint32_t mid=lo+(hi-lo)/2;
            if (fh3_additions[mid].rva<rva) lo=mid+1;
            else hi=mid;
        }
        if (lo<LEN(fh3_additions) && fh3_additions[lo].rva==rva) return fh3_additions[lo].fn;
    }
#endif
    return NULL;
}

static bool section_range(RModule *mod, uint64_t va, size_t n, uint32_t flag) {
    uint64_t base = mod->spec->base;
    for (unsigned j = 0; j < mod->sections; j++) {
        uint64_t s = base + mod->section_table + 40*j;
        uint64_t start = base + rd32(s+12);
        if ((rd32(s+36) & flag) && r_in_span(va, n, start, start + rd32(s+8)))
            return true;
    }
    return false;
}

bool r_guest_range(RMachine *m, uint64_t va, size_t size, bool write) {
    if (r_in_span(va, size, m->stack_lo, m->stack_hi) ||
        r_in_span(va, size, m->teb, m->teb + R_DATA_BYTES))
        return true;
    RModule *mod = r_owner(m, va);
#ifdef R_HLE
    if (!mod) return w_contains(m, va, size, write);
#endif
    return mod && r_in_image(mod, va - mod->spec->base, size) &&
           (!write || section_range(mod, va, size, PE_WRITE));
}

static bool directory(RModule *mod, unsigned i, uint32_t *rva, uint32_t *size) {
    uint64_t dir = mod->spec->base + mod->dirs + 8*i;
    *rva = rd32(dir);
    *size = rd32(dir+4);
    return (!*rva && !*size) || (*rva && *size && r_in_image(mod, *rva, *size));
}

static bool load_pe(RMachine *m, RModule *mod, const RInput *input) {
    const RModuleSpec *spec = mod->spec;
    const uint64_t base = spec->base, file = (uintptr_t)input->bytes;
    const size_t n = input->length;
    if (n < 0x100 || rd16(file) != 0x5a4d)
        return false;
    uint32_t nt = rd32(file+60);
    if (nt > n-24 || rd32(file+nt) != 0x4550 || rd16(file+nt+4) != 0x8664)
        return false;
    uint32_t opt = nt + 24, opt_size = rd16(file+nt+20);
    if (opt_size < 224 || opt > n || opt_size > n-opt || rd16(file+opt) != 0x20b ||
        rd32(file+opt+108) < 14 || rd64(file+opt+24) != spec->preferred ||
        rd32(file+opt+16) != spec->entry_rva || rd32(file+opt+56) != spec->size)
        return false;
    uint32_t headers = rd32(file+opt+60);
    mod->dirs = opt+112;
    mod->sections = rd16(file+nt+6);
    mod->section_table = opt+opt_size;
    if (!mod->sections || headers > n || headers > spec->size ||
        mod->section_table > headers || mod->sections > (headers-mod->section_table)/40 ||
        !r_activate_image(m, base, spec->size))
        return false;
    memcpy((void *)base, input->bytes, headers);
    uint64_t previous = headers;
    for (unsigned i = 0; i < mod->sections; i++) {
        uint64_t section = base + mod->section_table + 40*i;
        uint32_t vsize = rd32(section+8), start = rd32(section+12);
        uint32_t raw = rd32(section+16), offset = rd32(section+20);
        if (start < previous || !r_in_image(mod, start, vsize) || offset > n || raw > n-offset)
            return false;
        memcpy((void *)(base+start), input->bytes+offset, raw < vsize ? raw : vsize);
        previous = (uint64_t)start + vsize;
    }
    uint32_t size, delay;
    if (!directory(mod, 13, &delay, &size) || delay || !directory(mod, 3, &mod->pdata, &size) ||
        size % 12 || size/12 != spec->pdata_count)
        return false;
    mod->pdata_count = size/12;
    for (unsigned i = 0; i < spec->code_count; i++) {
        const RStaticEntry *f = &spec->code[i];
        if (!f->fn || (i && spec->code[i-1].rva >= f->rva) ||
            !section_range(mod, base+f->rva, 1, PE_EXEC))
            return false;
    }
#ifdef R_HLE
    if (!mod->id) for (unsigned i=0;i<LEN(fh3_additions);i++) {
        const RStaticEntry *entry=&fh3_additions[i];
        if (!entry->fn || (i && fh3_additions[i-1].rva>=entry->rva) ||
            !section_range(mod,base+entry->rva,1,PE_EXEC)) return false;
    }
#endif
    return true;
}

static bool relocate(RModule *mod) {
    const RModuleSpec *s = mod->spec;
    uint64_t delta = s->base - s->preferred;
    uint32_t dir, size;
    if (!directory(mod, 5, &dir, &size) || (delta && !size))
        return false;
    for (uint32_t off = 0; off < size;) {
        if (size-off < 8)
            return false;
        uint64_t block = s->base + dir + off;
        uint32_t page = rd32(block), bytes = rd32(block+4);
        if ((page & 4095) || bytes < 8 || bytes > size-off || (bytes & 1))
            return false;
        for (unsigned j = 8; j < bytes; j += 2) {
            uint16_t item = rd16(block+j);
            if (!(item >> 12))
                continue;
            uint64_t slot = (uint64_t)page + (item & 4095);
            if ((item >> 12) != 10 || !r_in_image(mod, slot, 8))
                return false;
            if (delta)
                wr64(s->base+slot, rd64(s->base+slot)+delta);
            ++mod->relocations;
        }
        off += bytes;
    }
    return mod->relocations == s->dir64;
}

static const char *image_string(RModule *mod, uint64_t rva) {
    if (!r_in_image(mod, rva, 1))
        return NULL;
    const char *p = (const char *)(mod->spec->base+rva);
    return memchr(p, 0, mod->spec->size-rva) ? p : NULL;
}

uint64_t r_export(RModule *mod, const char *name, uint16_t ordinal) {
    uint32_t dir, size;
    if (!directory(mod, 0, &dir, &size) || size < 40)
        return 0;
    uint64_t base = mod->spec->base, d = base + dir;
    uint32_t n = rd32(d+20), nn = rd32(d+24), eat = rd32(d+28);
    uint32_t names = rd32(d+32), ords = rd32(d+36);
    if (!r_in_image(mod, eat, 4ull*n) ||
        (nn && (!r_in_image(mod, names, 4ull*nn) || !r_in_image(mod, ords, 2ull*nn))))
        return 0;
    uint32_t index = ordinal - rd32(d+16);
    if (name) {
        index = n;
        for (uint32_t i = 0; i < nn; i++) {
            const char *candidate = image_string(mod, rd32(base+names+4*i));
            if (candidate && !strcmp(name, candidate)) {
                index = rd16(base+ords+2*i);
                break;
            }
        }
    }
    if (index >= n)
        return 0;
    uint32_t rva = rd32(base+eat+4*index);
    // Forwarder strings require explicit validation of the next module.
    if (!rva || !r_in_image(mod, rva, 1) || (rva >= dir && rva-dir < size))
        return 0;
    return base+rva;
}

static bool bind(RMachine *m, RModule *mod) {
    RLoader *l = m->loader;
    uint64_t base = mod->spec->base;
    uint32_t dir, size;
    if (!directory(mod, 1, &dir, &size))
        return false;
    if (!size)
        return true;
    for (uint32_t k = 0; k+20 <= size; k += 20) {
        uint64_t desc = base+dir+k;
        uint32_t oft = rd32(desc), first = rd32(desc+16);
        if (!rd32(desc+12) && !oft && !first)
            return true;
        const char *dll = image_string(mod, rd32(desc+12));
        if (!dll || !first)
            return false;
        RModule *dep = NULL;
        for (unsigned i = 0; i < l->count; i++)
            if (!strcasecmp(dll, l->modules[i].spec->name))
                dep = &l->modules[i];
        if (dep)
            mod->dependencies |= 1u << dep->id;
        uint64_t lookup = oft ? oft : first;
        for (uint64_t offset = 0; ; offset += 8) {
            if (!r_in_image(mod, lookup+offset, 8) || !r_in_image(mod, first+offset, 8))
                return false;
            uint64_t hint = rd64(base+lookup+offset);
            if (!hint)
                break;
            const char *symbol = NULL;
            char number[16];
            if (hint >> 63) {
                snprintf(number, sizeof number, "#%u", (unsigned)(uint16_t)hint);
            } else {
                symbol = image_string(mod, hint+2);
                if (!symbol)
                    return false;
            }
            uint64_t target = 0;
            if (dep) {
                target = r_export(dep, symbol, (uint16_t)hint);
                ++mod->guest_iat;
            } else {
                for (unsigned i = 0; i < l->host_count; i++)
                    if (!strcasecmp(dll, l->host[i].library) &&
                        !strcmp(symbol ? symbol : number, l->host[i].symbol)) {
                        target = R_HOST_BASE + 16*i;
                        break;
                    }
                ++mod->host_iat;
            }
            if (!target) {
                snprintf(m->error, sizeof m->error, "unresolved %.80s!%.120s",
                         dll, symbol ? symbol : number);
                return false;
            }
            wr64(base+first+offset, target);
        }
    }
    return false;
}

static bool install_tls(RMachine *m, RModule *mod) {
    uint32_t dir, size;
    if (!directory(mod, 9, &dir, &size))
        return false;
    mod->tls_index = UINT32_MAX;
    if (!size)
        return true;
    if (size < 40)
        return false;
    uint64_t base = mod->spec->base, d = base+dir;
    uint64_t start = rd64(d), end = rd64(d+8), index = rd64(d+16);
    uint32_t zero = rd32(d+32), align_bits = (rd32(d+36) >> 20) & 15;
    mod->callbacks = rd64(d+24);
    if (end < start || (end > start && !r_in_image(mod, start-base, end-start)) ||
        !r_in_image(mod, index-base, 4) || align_bits > 14)
        return false;
    RLoader *l = m->loader;
    uint64_t align = align_bits ? 1ull << (align_bits-1) : 16;
    uint64_t data = (l->tls_next + align-1) & ~(align-1);
    size_t total = end-start+zero;
    if (!r_in_span(data, total, m->teb+R_TLS_DATA, m->teb+R_DATA_BYTES))
        return false;
    if (end != start)
        memcpy((void *)data, (void *)start, end-start);
    memset((void *)(data+end-start), 0, zero);
    l->tls_next = data + (total ? total : 1);
    mod->tls_index = l->tls_count++;
    mod->tls_block = data;
    wr32(index, mod->tls_index);
    wr64(m->teb+R_TLS_VECTOR+mod->tls_index*8, data);
    return true;
}

static bool seal(RMachine *m, RModule *mod) {
    // A 16 KiB host page may contain more than one 4 KiB PE section.
    uint64_t base = mod->spec->base;
    if (!r_protect_image(m, base, mod->spec->size, false))
        return false;
    for (unsigned i = 0; i < mod->sections; i++) {
        uint64_t s = base + mod->section_table + 40*i;
        if (rd32(s+36) & PE_WRITE) {
            uint64_t start = base + rd32(s+12);
            uint64_t lo = start & ~(m->page-1);
            if (!r_protect_image(m, lo, start-lo+rd32(s+8), true))
                return false;
        }
    }
    return true;
}

static bool attach(RMachine *m, RModule *mod) {
    RLoader *l = m->loader;
    if (mod->attached)
        return mod->attached == 2;
    mod->attached = 1;
    for (unsigned i = 0; i < l->count; i++)
        if ((mod->dependencies & (1u<<i)) && !attach(m, &l->modules[i]))
            return false;
    uint64_t base = mod->spec->base;
    if (mod->callbacks) {
        for (uint64_t slot = mod->callbacks;; slot += 8) {
            if (!r_in_image(mod, slot-base, 8))
                return false;
            uint64_t fn = rd64(slot);
            if (!fn)
                break;
            if (r_owner(m, fn) != mod || r_invoke(m, "TLS_PROCESS_ATTACH", fn, base, 1, 0))
                return false;
            ++mod->callback_count;
        }
    }
    if (mod->id && mod->spec->entry_rva) {
        if (r_invoke(m, "DllMain", base+mod->spec->entry_rva, base, 1, 0) ||
            !(uint32_t)m->cpu.rax)
            return false;
    }
    l->order[l->attach_count++] = mod->id;
    mod->attached = 2;
    return true;
}

bool r_modules_open(RMachine *m, RLoader *l, const RInput *files, unsigned count,
                    const RHostBinding *host, unsigned host_count) {
    static const RHostBinding builtin[] = {
#ifndef R_HLE
        {"kernel32.dll", "InitOnceExecuteOnce", r_init_once},
#endif
        {"kernel32.dll", "RtlLookupFunctionEntry", r_lookup_function_entry},
        {"kernel32.dll", "RtlVirtualUnwind", r_virtual_unwind},
    };
    unsigned n = sizeof builtin / sizeof builtin[0];
    if (!count || count != r_catalog_count || count > R_MAX_MODULES || host_count > R_MAX_HOST-n)
        return fail(m, "registry size", "invalid");
    m->loader = l;
    m->module = r_catalog[0].name;
    memcpy(l->host, builtin, sizeof builtin);
    if (host_count)
        memcpy(l->host+n, host, host_count*sizeof *host);
    l->host_count = n + host_count;
    if (!r_reserve_machine(m))
        return false;
#ifdef R_HLE
    w_init_teb(m);
#endif
    wr64(m->teb+0x58, m->teb+R_TLS_VECTOR);
    l->tls_next = m->teb+R_TLS_DATA;
    uint64_t slot = R_DLL_LO;
    for (unsigned i = 0; i < count; i++) {
        const RModuleSpec *s = &r_catalog[i];
        RModule *mod = &l->modules[i];
        mod->id = i;
        mod->spec = s;
        uint64_t expected = i ? slot : R_EXE_LO;
        if (!s->size || s->base != expected || s->size > (i ? R_DLL_HI : R_EXE_HI)-expected ||
            !load_pe(m, mod, &files[i]) || !relocate(mod) || !r_register_unwind(mod))
            return fail(m, "PE slot, DIR64 or unwind", s->name);
        if (i)
            slot += ((uint64_t)s->size+65535) & ~UINT64_C(65535);
        l->count++;
    }
    for (unsigned i = 0; i < count; i++) {
        RModule *mod = &l->modules[i];
        if (!bind(m, mod) || !install_tls(m, mod) || !seal(m, mod))
            return m->error[0] ? false : fail(m, "IAT, TLS or page seal", mod->spec->name);
    }
    if (!attach(m, &l->modules[0]) || l->attach_count != count)
        return m->error[0] ? false : fail(m, "dependency or attach", m->module);
    return true;
}
