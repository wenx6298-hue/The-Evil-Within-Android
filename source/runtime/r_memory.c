#include "r_static.h"
#include <android/log.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

#define DATA_BYTES R_DATA_BYTES

static size_t page_up(size_t n, size_t page) {
    return (n + page - 1) & ~(page - 1);
}

static bool failure(RMachine *m, const char *where, uint64_t va, int error) {
    snprintf(m->error, sizeof m->error, "%s va=0x%" PRIx64 " errno=%d", where, va, error);
    __android_log_print(ANDROID_LOG_ERROR, R_TAG, "%s", m->error);
    return false;
}

static int release(RMapping *map) {
    if (!map->base)
        return 0;
    if (munmap(map->base, map->length))
        return errno;
    *map = (RMapping){0};
    return 0;
}

// All guest mmap calls pass through here, including collision tests. An old
// kernel may ignore NOREPLACE and return a different address. Never accept it.
static int reserve(RMachine *m, RMapping *map, uintptr_t va, size_t size) {
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
    if (va)
        flags |= MAP_FIXED_NOREPLACE;
    ++m->stats.guest_map_calls;
    void *p = mmap((void *)va, size, PROT_NONE, flags, -1, 0);
    if (p == MAP_FAILED)
        return errno;
    *map = (RMapping){p, size};
    if (va && (uintptr_t)p != va) {
        int rc = release(map);
        return rc ? rc : EADDRNOTAVAIL;
    }
    return 0;
}

static int activate(RMachine *m, const RMapping *map, size_t offset, size_t size, int prot) {
    ++m->stats.guest_protect_calls;
    if (prot & PROT_EXEC) {
        ++m->stats.guest_exec_denied;
        return EPERM;
    }
    if (!map->base || offset > map->length || size > map->length - offset ||
        (offset | size) % m->page != 0)
        return EINVAL;
    return mprotect((uint8_t *)map->base + offset, size, prot) ? errno : 0;
}

static int reserve_pair(RMachine *m, uint64_t *failed_at) {
    RWindows *w = &m->windows;
    *failed_at = R_EXE_LO;
    int rc = reserve(m, &w->exe, R_EXE_LO, page_up(R_EXE_HI - R_EXE_LO, m->page));
    if (rc)
        return rc;
    *failed_at = R_DLL_LO;
    rc = reserve(m, &w->dll, R_DLL_LO, page_up(R_DLL_HI - R_DLL_LO, m->page));
    if (rc) {
        int cleanup = release(&w->exe);
        if (cleanup)
            return cleanup;
    }
    return rc;
}

static int overlap(RMachine *m, uintptr_t addr) {
    RMapping attempt = {0};
    int rc = reserve(m, &attempt, addr, m->page);
    int cleanup = release(&attempt);
    return cleanup ? cleanup : rc;
}

// Verify the *entire* range, including any subdivision into multiple VMAs.
static bool permissions(uintptr_t begin, uintptr_t end, const char *want) {
    FILE *f = fopen("/proc/self/maps", "re");
    if (!f)
        return false;
    char line[1024], mode[5];
    uintptr_t lo, hi;
    while (begin < end && fgets(line, sizeof line, f)) {
        if (sscanf(line, "%" SCNxPTR "-%" SCNxPTR " %4s", &lo, &hi, mode) != 3 || hi <= begin)
            continue;
        if (lo > begin || strcmp(mode, want) != 0)
            break;
        begin = hi;
    }
    fclose(f);
    return begin >= end;
}

long r_vmrss_kib(void) {
    FILE *f = fopen("/proc/self/status", "re");
    if (!f)
        return -1;
    char line[256];
    long value = -1;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "VmRSS: %ld kB", &value) == 1)
            break;
    fclose(f);
    return value;
}

static bool windows(RMachine *m) {
    // Rehearse a real collision part-way through DLL reservation. The EXE
    // must unwind, and neither the preexisting page nor its owner is replaced.
    RMapping blocker = {0};
    const uintptr_t conflict = R_DLL_LO + m->page;
    int rc = reserve(m, &blocker, conflict, m->page);
    if (rc)
        return failure(m, "reserve collision page", conflict, rc);
    uint64_t failed_at;
    m->conflict_error = reserve_pair(m, &failed_at);
    m->rolled_back = failed_at == R_DLL_LO && m->conflict_error == EEXIST &&
                     !m->windows.exe.base && !m->windows.dll.base &&
                     permissions(conflict, conflict + m->page, "---p");
    rc = release(&blocker);
    if (rc || !m->rolled_back)
        return failure(m, "pair rollback", failed_at, rc ? rc : m->conflict_error);

    rc = reserve_pair(m, &failed_at);
    if (rc)
        return failure(m, "dual reservation", failed_at, rc);
    m->overlap_exe = overlap(m, R_EXE_LO + m->page);
    m->overlap_dll = overlap(m, R_DLL_LO + m->page);
    m->dual_reserved = m->overlap_exe == EEXIST && m->overlap_dll == EEXIST &&
                       permissions(R_EXE_LO, R_EXE_HI, "---p") &&
                       permissions(R_DLL_LO, R_DLL_HI, "---p");
    __android_log_print(ANDROID_LOG_INFO, R_TAG,
                        "dual=%d EXE=%p+0x%zx DLL=%p+0x%zx overlap=%d,%d rollback=%d",
                        m->dual_reserved, m->windows.exe.base, m->windows.exe.length,
                        m->windows.dll.base, m->windows.dll.length, m->overlap_exe,
                        m->overlap_dll, m->rolled_back);
    return m->dual_reserved || failure(m, "window permissions/overlap", R_EXE_LO, EINVAL);
}

#ifndef R_MULTI
static bool load_image(RMachine *m, const uint8_t *file, size_t size) {
    if (gimage_base != R_EXE_LO || gimage_size > R_EXE_HI - R_EXE_LO || gimage_size < 4096 ||
        size < 4096 || ngimports || ngfuncs <= 0 || ngsections <= 0 || gtls_index)
        return failure(m, "unsupported primary image", gimage_base, EINVAL);
    for (int i = 0; i < ngfuncs; ++i) {
        if (!gfuncs[i].fn || gfuncs[i].addr - gimage_base >= gimage_size ||
            (i && gfuncs[i-1].addr >= gfuncs[i].addr))
            return failure(m, "invalid function table", gfuncs[i].addr, EINVAL);
    }
    m->image_span = page_up(gimage_size, m->page);
    int rc = activate(m, &m->windows.exe, 0, m->image_span, PROT_READ | PROT_WRITE);
    if (rc)
        return failure(m, "activate image", gimage_base, rc);
    // The caller verified the exact input file digest. Copy PE headers and
    // section data at the preferred VA. Anonymous virtual tails start zeroed.
    uint32_t nt = 0, header_size = 0;
    memcpy(&nt, file + 0x3c, 4);
    if (memcmp(file, "MZ", 2) || nt > size - 88 || memcmp(file + nt, "PE\0\0", 4))
        return failure(m, "PE header", gimage_base, EINVAL);
    memcpy(&header_size, file + nt + 24 + 60, 4);
    if (header_size > size || header_size > gimage_size)
        return failure(m, "PE header length", gimage_base, EINVAL);
    memcpy((void *)gimage_base, file, header_size);
    uint64_t end = gimage_base + header_size;
    for (int i = 0; i < ngsections; ++i) {
        const GSection *s = &gsections[i];
        size_t n = s->fsize < s->vsize ? s->fsize : s->vsize;
        if (s->va < end || s->va > gimage_base + gimage_size ||
            s->vsize > gimage_base + gimage_size - s->va || s->fo > size || n > size - s->fo)
            return failure(m, "PE section bounds", s->va, EINVAL);
        memcpy((void *)s->va, file + s->fo, n);
        end = s->va + s->vsize;
    }
    return true;
}
#endif

static bool thread_memory(RMachine *m) {
    // guard | TEB, TLS and I/O | guard | stack | guard
    size_t page = m->page;
    int rc = reserve(m, &m->arena, 0, DATA_BYTES + R_STACK_BYTES + 3 * page);
    if (!rc)
        rc = activate(m, &m->arena, page, DATA_BYTES, PROT_READ | PROT_WRITE);
    if (!rc)
        rc = activate(m, &m->arena, DATA_BYTES + 2 * page, R_STACK_BYTES, PROT_READ | PROT_WRITE);
    if (rc)
        return failure(m, "thread arena", (uintptr_t)m->arena.base, rc);
    m->teb = (uintptr_t)m->arena.base + page;
    m->stack_lo = m->teb + DATA_BYTES + page;
    m->stack_hi = m->stack_lo + R_STACK_BYTES;
    m->io = (uint8_t *)m->teb + 0x4000 + 16;
    m->aux = (uint8_t *)m->teb + 0x6000 + 16;
    wr64(m->teb + 8, m->stack_hi);
    wr64(m->teb + 16, m->stack_lo);
    wr64(m->teb + 0x30, m->teb);
    m->guarded = permissions(m->teb - page, m->teb, "---p") &&
                 permissions(m->stack_lo - page, m->stack_lo, "---p") &&
                 permissions(m->stack_hi, m->stack_hi + page, "---p");
    m->nonexec = permissions(m->teb, m->teb + DATA_BYTES, "rw-p") &&
                 permissions(m->stack_lo, m->stack_hi, "rw-p") &&
                 (!m->windows.exe.base || (
                 permissions(R_EXE_LO, R_EXE_LO + m->image_span, "rw-p") &&
                 permissions(R_EXE_LO + m->image_span, R_EXE_HI, "---p") &&
                 permissions(R_DLL_LO, R_DLL_HI, "---p")));
    return (m->guarded && m->nonexec) || failure(m, "guest VMA protections", m->teb, EACCES);
}

#ifdef R_MULTI
#ifdef R_HLE
bool r_thread_arena(RMachine *m) {
    m->page = (size_t)sysconf(_SC_PAGESIZE);
    return (m->page == 4096 || m->page == 16384) && thread_memory(m);
}
#endif
bool r_reserve_machine(RMachine *m) {
    m->page = (size_t)sysconf(_SC_PAGESIZE);
    if (m->page != 4096 && m->page != 16384)
        return failure(m, "page size", m->page, EINVAL);
    if (windows(m) && thread_memory(m))
        return true;
    r_close(m);
    return false;
}

bool r_protect_image(RMachine *m, uint64_t base, size_t bytes, bool writable) {
    RMapping *map = base >= R_DLL_LO ? &m->windows.dll : &m->windows.exe;
    size_t size = page_up(bytes, m->page);
    int rc = activate(m, map, base - (uintptr_t)map->base, size,
                      PROT_READ | (writable ? PROT_WRITE : 0));
    return (!rc && permissions(base, base + size, writable ? "rw-p" : "r--p")) ||
           failure(m, "image page protection", base, rc);
}

bool r_activate_image(RMachine *m, uint64_t base, size_t bytes) {
    return r_protect_image(m, base, bytes, true);
}

long r_wx_pages(RMachine *m) {
    FILE *f = fopen("/proc/self/maps", "re");
    if (!f)
        return -1;
    long pages = 0;
    unsigned lines = 0;
    char line[4096], mode[5];
    uintptr_t lo, hi;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "%" SCNxPTR "-%" SCNxPTR " %4s", &lo, &hi, mode) != 3 || hi <= lo) {
            pages = -1;
            break;
        }
        ++lines;
        if (mode[2] != 'x')
            continue;
        if (mode[1] == 'w')
            pages += (long)((hi-lo) / m->page);
        if ((lo < R_EXE_HI && hi > R_EXE_LO) || (lo < R_DLL_HI && hi > R_DLL_LO) ||
            (lo < (uintptr_t)m->arena.base + m->arena.length && hi > (uintptr_t)m->arena.base))
            m->nonexec = false;
    }
    bool ok = !ferror(f) && lines;
    fclose(f);
    return ok ? pages : -1;
}
#else
bool r_open(RMachine *m, const char *module, const uint8_t *file, size_t size) {
    m->module = module;
    m->page = (size_t)sysconf(_SC_PAGESIZE);
    if (m->page != 4096 && m->page != 16384)
        return failure(m, "page size", m->page, EINVAL);
    if (windows(m) && load_image(m, file, size) && thread_memory(m))
        return true;
    r_close(m);
    return false;
}
#endif

bool r_close(RMachine *m) {
    int arena = release(&m->arena);
    int dll = release(&m->windows.dll);
    int exe = release(&m->windows.exe);
    return !(arena || dll || exe) || failure(m, "munmap", 0, arena ? arena : dll ? dll : exe);
}
