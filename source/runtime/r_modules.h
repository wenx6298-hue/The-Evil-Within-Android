#pragma once
#include "r_static.h"
#include "r_bridge.h"

#define R_MAX_MODULES 16
#ifdef R_G3
#define R_MAX_HOST 4096
#else
#define R_MAX_HOST 1024
#endif
#define R_HOST_BASE UINT64_C(0x7ff000000000)
#define R_TLS_VECTOR 0x2000u
#define R_TLS_DATA 0x8000u

typedef struct {
    const uint8_t *bytes;
    size_t length;
} RInput;

typedef struct {
    const char *library, *symbol;
    gfn fn;
} RHostBinding;

typedef struct {
    const RModuleSpec *spec;
    uint32_t id, section_table, sections, dirs, pdata, pdata_count;
    uint32_t dependencies, relocations, guest_iat, host_iat, tls_index;
    uint64_t callbacks, tls_block;
    unsigned attached, chains, callback_count;
} RModule;

typedef struct RLoader {
    RModule modules[R_MAX_MODULES];
    RHostBinding host[R_MAX_HOST];
    unsigned count, host_count, tls_count, attach_count, order[R_MAX_MODULES];
    unsigned reverse_calls, host_calls, cross_calls, lookups, unwinds, chain_steps;
    unsigned output_bytes;
    uint64_t current_site, tls_next;
} RLoader;

static inline bool r_in_image(const RModule *module, uint64_t rva, size_t size) {
    return module && rva < module->spec->size && size <= module->spec->size-rva;
}

static inline bool r_in_span(uint64_t va, size_t size, uint64_t lo, uint64_t hi) {
    return va >= lo && va < hi && size <= hi-va;
}

RModule *r_owner(RMachine *m, uint64_t va);
gfn r_resolve(RMachine *m, unsigned id, uint32_t rva);
bool r_guest_range(RMachine *m, uint64_t va, size_t size, bool write);
bool r_modules_open(RMachine *m, RLoader *loader, const RInput *files, unsigned count,
                    const RHostBinding *host, unsigned host_count);
uint64_t r_export(RModule *mod, const char *name, uint16_t ordinal);
uint64_t r_callback(CPU *c, uint64_t address, const uint64_t *argv, unsigned argc);
void r_init_once(CPU *c);
bool r_register_unwind(RModule *mod);
void r_lookup_function_entry(CPU *c);
void r_virtual_unwind(CPU *c);
#ifdef R_G3
void r_capture_context(CPU *c);
void r_unwind_ex(CPU *c);
void r_raise_exception(CPU *c);
void r_throw_cpp(CPU *c);
void r_eh_reset(RMachine *m);
uint64_t r_walk_frame(CPU *c, uint64_t ctx, uint64_t pc, uint64_t *frame, uint64_t *data,
                      uint64_t *row, uint64_t *primary, unsigned flags);
#endif
