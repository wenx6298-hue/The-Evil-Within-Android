// Rootless Android 10-16 Vulkan HAL redirector (Snapdragon Turnip / Adreno & MediaTek Mali / PanVK).
// Replaces libvndksupport.so in an isolated memfd copy of /system/lib64/libvulkan.so so
// Android's own WSI (VK_KHR_android_surface / SurfaceFlinger) remains intact while
// android_load_sphal_library("vulkan.*.so") loads the user-imported open-source driver.
#define _GNU_SOURCE
#include <android/dlext.h>
#include <android/log.h>
#include <dirent.h>
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#define TAG "TEW1_G3_R"

#ifndef ANDROID_NAMESPACE_TYPE_ISOLATED
#define ANDROID_NAMESPACE_TYPE_ISOLATED 1
#endif
#ifndef ANDROID_NAMESPACE_TYPE_SHARED
#define ANDROID_NAMESPACE_TYPE_SHARED 2
#endif
#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001U
#endif

typedef struct android_namespace_t *(*fn_create_ns)(
    const char *name, const char *ld_library_path, const char *default_library_path,
    uint64_t type, const char *permitted_when_isolated_path,
    struct android_namespace_t *parent, const void *caller_addr);
typedef struct android_namespace_t *(*fn_get_exported_ns)(const char *name);
typedef void *(*fn_dlopen_ext)(
    const char *filename, int flags, const android_dlextinfo *extinfo, const void *caller_addr);

struct LinkerSyms {
    fn_create_ns create_ns;
    fn_get_exported_ns get_ns;
    fn_dlopen_ext dlopen_ext;
};

static int find_linker_cb(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    if (!info->dlpi_name) return 0;
    size_t len = strlen(info->dlpi_name);
    if (len < 8 || strcmp(info->dlpi_name + len - 8, "linker64") != 0) return 0;
    struct LinkerSyms *out = (struct LinkerSyms *)data;
    const Elf64_Dyn *dyn = NULL;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        if (info->dlpi_phdr[i].p_type == PT_DYNAMIC) {
            dyn = (const Elf64_Dyn *)(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
            break;
        }
    }
    if (!dyn) return 1;
    const Elf64_Sym *symtab = NULL;
    const char *strtab = NULL;
    const uint32_t *hash = NULL;
    const uint32_t *gnu_hash = NULL;
    for (const Elf64_Dyn *d = dyn; d->d_tag != DT_NULL; d++) {
        if (d->d_tag == DT_SYMTAB) symtab = (const Elf64_Sym *)(info->dlpi_addr + d->d_un.d_ptr);
        else if (d->d_tag == DT_STRTAB) strtab = (const char *)(info->dlpi_addr + d->d_un.d_ptr);
        else if (d->d_tag == DT_HASH) hash = (const uint32_t *)(info->dlpi_addr + d->d_un.d_ptr);
        else if (d->d_tag == DT_GNU_HASH) gnu_hash = (const uint32_t *)(info->dlpi_addr + d->d_un.d_ptr);
    }
    if (!symtab || !strtab) return 1;
    size_t nsyms = 0;
    if (hash) {
        nsyms = hash[1];
    } else if (gnu_hash) {
        uint32_t nbuckets = gnu_hash[0], symoffset = gnu_hash[1], bloom_size = gnu_hash[2];
        const uint64_t *bloom = (const uint64_t *)(gnu_hash + 4);
        const uint32_t *buckets = (const uint32_t *)(bloom + bloom_size);
        const uint32_t *chains = buckets + nbuckets;
        uint32_t max_idx = 0;
        for (uint32_t b = 0; b < nbuckets; b++)
            if (buckets[b] > max_idx) max_idx = buckets[b];
        if (max_idx >= symoffset) {
            while (!(chains[max_idx - symoffset] & 1u)) max_idx++;
            nsyms = max_idx + 1;
        }
    }
    for (size_t i = 0; i < nsyms; i++) {
        const char *name = strtab + symtab[i].st_name;
        if (!strcmp(name, "__loader_android_create_namespace"))
            out->create_ns = (fn_create_ns)(info->dlpi_addr + symtab[i].st_value);
        else if (!strcmp(name, "__loader_android_get_exported_namespace"))
            out->get_ns = (fn_get_exported_ns)(info->dlpi_addr + symtab[i].st_value);
        else if (!strcmp(name, "__loader_android_dlopen_ext"))
            out->dlopen_ext = (fn_dlopen_ext)(info->dlpi_addr + symtab[i].st_value);
    }
    return 1;
}

static int file_to_memfd(const char *path, const char *label) {
    int src = open(path, O_RDONLY | O_CLOEXEC);
    if (src < 0) return -1;
    struct stat st;
    if (fstat(src, &st) != 0 || st.st_size <= 0) { close(src); return -1; }
    int fd = (int)syscall(__NR_memfd_create, label, MFD_CLOEXEC);
    if (fd < 0) { close(src); return -1; }
    uint8_t buf[65536];
    ssize_t n;
    while ((n = read(src, buf, sizeof buf)) > 0) {
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(fd, buf + off, (size_t)(n - off));
            if (w <= 0) { close(src); close(fd); return -1; }
            off += w;
        }
    }
    close(src);
    lseek(fd, 0, SEEK_SET);
    return fd;
}

static void *load_so_in_ns(const struct LinkerSyms *ls, struct android_namespace_t *ns,
                           const char *path, const char *soname, int flag) {
    const void *caller = (const void *)&dlopen;
    int fd = file_to_memfd(path, soname ? soname : "custom_vk.so");
    if (fd >= 0) {
        android_dlextinfo ext;
        memset(&ext, 0, sizeof ext);
        ext.flags = ANDROID_DLEXT_USE_LIBRARY_FD | (ns ? ANDROID_DLEXT_USE_NAMESPACE : 0);
        ext.library_fd = fd;
        ext.library_namespace = ns;
        void *h = ls->dlopen_ext ? ls->dlopen_ext(soname ? soname : path, flag, &ext, caller)
                                 : android_dlopen_ext(soname ? soname : path, flag, &ext);
        close(fd);
        if (h) return h;
    }
    android_dlextinfo ext;
    memset(&ext, 0, sizeof ext);
    if (ns) {
        ext.flags = ANDROID_DLEXT_USE_NAMESPACE;
        ext.library_namespace = ns;
        void *h = ls->dlopen_ext ? ls->dlopen_ext(path, flag, &ext, caller)
                                 : android_dlopen_ext(path, flag, &ext);
        if (h) return h;
    }
    return dlopen(path, flag);
}

static void *real_vndk_load(const char *name, int flag) {
    typedef void *(*fn_sphal)(const char *, int);
    static fn_sphal real_fn = NULL;
    if (!real_fn) {
        void *lib = dlopen("/system/lib64/libvndksupport.so", RTLD_LAZY);
        if (lib) real_fn = (fn_sphal)dlsym(lib, "android_load_sphal_library");
    }
    if (real_fn) return real_fn(name, flag);
    return dlopen(name, flag);
}

__attribute__((visibility("default")))
int android_is_in_vendor_process(void) {
    return 0;
}

__attribute__((visibility("default")))
int android_unload_sphal_library(void *handle) {
    return handle ? dlclose(handle) : 0;
}

__attribute__((visibility("default")))
void *android_load_sphal_library(const char *name, int flag) {
    const char *custom_path = getenv("TEW1_VK_DRIVER_PATH");
    const char *custom_dir = getenv("TEW1_VK_DRIVER_DIR");
    if (name && strstr(name, "vulkan.") && custom_path && custom_path[0]) {
        struct LinkerSyms ls;
        memset(&ls, 0, sizeof ls);
        dl_iterate_phdr(find_linker_cb, &ls);
        struct android_namespace_t *ns = NULL;
        if (ls.create_ns) {
            struct android_namespace_t *parent = ls.get_ns ? ls.get_ns("sphal") : NULL;
            if (!parent && ls.get_ns) parent = ls.get_ns("default");
            char ldp[2048];
            snprintf(ldp, sizeof ldp, "%s:/vendor/lib64:/vendor/lib64/hw:/system/lib64",
                     (custom_dir && custom_dir[0]) ? custom_dir : "/vendor/lib64");
            ns = ls.create_ns("tew1_vk_drv", ldp, NULL,
                              ANDROID_NAMESPACE_TYPE_ISOLATED | ANDROID_NAMESPACE_TYPE_SHARED,
                              "/data:/vendor:/system:/apex", parent, (const void *)&dlopen);
        }
        // Preload any companion .so libraries bundled in the driver zip into the same namespace.
        if (custom_dir && custom_dir[0]) {
            const char *base = strrchr(custom_path, '/');
            base = base ? base + 1 : custom_path;
            DIR *dir = opendir(custom_dir);
            if (dir) {
                struct dirent *ent;
                while ((ent = readdir(dir)) != NULL) {
                    size_t nlen = strlen(ent->d_name);
                    if (nlen < 4 || strcmp(ent->d_name + nlen - 3, ".so") != 0) continue;
                    if (!strcmp(ent->d_name, base)) continue;
                    char sub[1024];
                    snprintf(sub, sizeof sub, "%s/%s", custom_dir, ent->d_name);
                    load_so_in_ns(&ls, ns, sub, ent->d_name, RTLD_NOW | RTLD_GLOBAL);
                }
                closedir(dir);
            }
        }
        const char *soname = strrchr(custom_path, '/');
        soname = soname ? soname + 1 : custom_path;
        void *handle = load_so_in_ns(&ls, ns, custom_path, soname, flag ? flag : RTLD_NOW);
        if (handle) {
            __android_log_print(ANDROID_LOG_INFO, TAG,
                                "VK_HOOK intercepted=%s custom=%s handle=%p",
                                name, custom_path, handle);
            return handle;
        }
        __android_log_print(ANDROID_LOG_WARN, TAG,
                            "VK_HOOK failed intercepted=%s custom=%s err=%s fallback=system",
                            name, custom_path, dlerror() ? dlerror() : "unknown");
    }
    return real_vndk_load(name, flag);
}
