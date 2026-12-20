// Stable ABI of generated code. No guest addresses are callable host pointers.
#pragma once
#include "cpu.h"
#include <setjmp.h>
#include <stdint.h>

#define R_RUNTIME_ABI 2
typedef struct {
    uint32_t rva;
    gfn fn;
} RStaticEntry;

typedef struct {
    const char *name, *sha256;
    uint64_t preferred, base;
    uint32_t size, entry_rva, dir64, pdata_count, code_count;
    const RStaticEntry *code;
} RModuleSpec;

extern const RModuleSpec r_catalog[];
extern const unsigned r_catalog_count;
void r_call_ind(CPU *c, uint64_t target, uint64_t source);
uint64_t r_xgetbv(CPU *c, uint32_t index, uint64_t rip);
double r_round_quiet(CPU *c, double value);

// EH is a strong, unresolved host contract until the Phase 3 C++ runtime
// provides it. A scale-only link must retain this dependency.
jmp_buf *rt_eh_prepare(CPU *c);
void rt_eh_resumed(CPU *c);
#define rt_eh_site(c) do { if (_setjmp(*rt_eh_prepare(c))) { rt_eh_resumed(c); return; } } while (0)
