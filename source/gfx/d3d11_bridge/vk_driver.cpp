// Custom open-source Vulkan driver loader for Android 10-16 (Snapdragon Turnip & MediaTek Mali/PanVK).
// Called from DXVK's vulkan_loader.cpp before falling back to system libvulkan.so.
#include <android/dlext.h>
#include <android/log.h>
#include <dirent.h>
#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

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

namespace {

using fn_create_ns = struct android_namespace_t *(*)(
    const char *, const char *, const char *, uint64_t, const char *,
    struct android_namespace_t *, const void *);
using fn_get_exported_ns = struct android_namespace_t *(*)(const char *);
using fn_dlopen_ext = void *(*)(const char *, int, const android_dlextinfo *, const void *);

struct LinkerSyms {
    fn_create_ns create_ns = nullptr;
    fn_get_exported_ns get_ns = nullptr;
    fn_dlopen_ext dlopen_ext = nullptr;
};

int find_linker_cb(struct dl_phdr_info *info, size_t, void *data) {
    if (!info->dlpi_name) return 0;
    size_t len = std::strlen(info->dlpi_name);
    if (len < 8 || std::strcmp(info->dlpi_name + len - 8, "linker64") != 0) return 0;
    auto *out = static_cast<LinkerSyms *>(data);
    const Elf64_Dyn *dyn = nullptr;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        if (info->dlpi_phdr[i].p_type == PT_DYNAMIC) {
            dyn = reinterpret_cast<const Elf64_Dyn *>(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
            break;
        }
    }
    if (!dyn) return 1;
    const Elf64_Sym *symtab = nullptr;
    const char *strtab = nullptr;
    const uint32_t *hash = nullptr;
    const uint32_t *gnu_hash = nullptr;
    for (const Elf64_Dyn *d = dyn; d->d_tag != DT_NULL; d++) {
        if (d->d_tag == DT_SYMTAB) symtab = reinterpret_cast<const Elf64_Sym *>(info->dlpi_addr + d->d_un.d_ptr);
        else if (d->d_tag == DT_STRTAB) strtab = reinterpret_cast<const char *>(info->dlpi_addr + d->d_un.d_ptr);
        else if (d->d_tag == DT_HASH) hash = reinterpret_cast<const uint32_t *>(info->dlpi_addr + d->d_un.d_ptr);
        else if (d->d_tag == DT_GNU_HASH) gnu_hash = reinterpret_cast<const uint32_t *>(info->dlpi_addr + d->d_un.d_ptr);
    }
    if (!symtab || !strtab) return 1;
    size_t nsyms = 0;
    if (hash) {
        nsyms = hash[1];
    } else if (gnu_hash) {
        uint32_t nbuckets = gnu_hash[0], symoffset = gnu_hash[1], bloom_size = gnu_hash[2];
        const auto *bloom = reinterpret_cast<const uint64_t *>(gnu_hash + 4);
        const auto *buckets = reinterpret_cast<const uint32_t *>(bloom + bloom_size);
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
        if (!std::strcmp(name, "__loader_android_create_namespace"))
            out->create_ns = reinterpret_cast<fn_create_ns>(info->dlpi_addr + symtab[i].st_value);
        else if (!std::strcmp(name, "__loader_android_get_exported_namespace"))
            out->get_ns = reinterpret_cast<fn_get_exported_ns>(info->dlpi_addr + symtab[i].st_value);
        else if (!std::strcmp(name, "__loader_android_dlopen_ext"))
            out->dlopen_ext = reinterpret_cast<fn_dlopen_ext>(info->dlpi_addr + symtab[i].st_value);
    }
    return 1;
}

bool read_file_bytes(const char *path, std::vector<uint8_t> &out) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st{};
    if (fstat(fd, &st) != 0 || st.st_size <= 0 || st.st_size > 128 * 1024 * 1024) {
        close(fd);
        return false;
    }
    out.resize(static_cast<size_t>(st.st_size));
    size_t got = 0;
    while (got < out.size()) {
        ssize_t n = read(fd, out.data() + got, out.size() - got);
        if (n <= 0) { close(fd); return false; }
        got += static_cast<size_t>(n);
    }
    close(fd);
    return true;
}

bool bytes_contain(const std::vector<uint8_t> &buf, const char *needle) {
    size_t nlen = std::strlen(needle);
    if (buf.size() < nlen) return false;
    for (size_t i = 0; i + nlen <= buf.size(); i++) {
        if (buf[i] == static_cast<uint8_t>(needle[0]) &&
            std::memcmp(buf.data() + i, needle, nlen) == 0)
            return true;
    }
    return false;
}

int write_memfd(const std::vector<uint8_t> &buf, const char *label) {
    int fd = static_cast<int>(syscall(__NR_memfd_create, label, MFD_CLOEXEC));
    if (fd < 0) return -1;
    size_t off = 0;
    while (off < buf.size()) {
        ssize_t w = write(fd, buf.data() + off, buf.size() - off);
        if (w <= 0) { close(fd); return -1; }
        off += static_cast<size_t>(w);
    }
    lseek(fd, 0, SEEK_SET);
    return fd;
}

void *open_bytes_in_ns(const LinkerSyms &ls, struct android_namespace_t *ns,
                       const std::vector<uint8_t> &buf, const char *soname, int flags) {
    int fd = write_memfd(buf, soname);
    if (fd < 0) return nullptr;
    android_dlextinfo ext{};
    ext.flags = ANDROID_DLEXT_USE_LIBRARY_FD | (ns ? ANDROID_DLEXT_USE_NAMESPACE : 0);
    ext.library_fd = fd;
    ext.library_namespace = ns;
    const void *caller = reinterpret_cast<const void *>(&dlopen);
    void *h = ls.dlopen_ext ? ls.dlopen_ext(soname, flags, &ext, caller)
                            : android_dlopen_ext(soname, flags, &ext);
    close(fd);
    return h;
}

// Inspect ARM64 ELF .dynsym for HAL_MODULE_INFO_SYM ("HMI").
bool elf_has_hmi_symbol(const std::vector<uint8_t> &elf) {
    if (elf.size() < sizeof(Elf64_Ehdr)) return false;
    const auto *eh = reinterpret_cast<const Elf64_Ehdr *>(elf.data());
    if (std::memcmp(eh->e_ident, ELFMAG, SELFMAG) != 0 ||
        eh->e_ident[EI_CLASS] != ELFCLASS64 || eh->e_machine != EM_AARCH64)
        return false;
    if (eh->e_shoff == 0 || eh->e_shnum == 0 ||
        eh->e_shoff + static_cast<size_t>(eh->e_shnum) * eh->e_shentsize > elf.size())
        return bytes_contain(elf, "HMI");
    const auto *sh = reinterpret_cast<const Elf64_Shdr *>(elf.data() + eh->e_shoff);
    for (uint16_t i = 0; i < eh->e_shnum; i++) {
        if (sh[i].sh_type != SHT_DYNSYM || sh[i].sh_link >= eh->e_shnum) continue;
        const auto &str = sh[sh[i].sh_link];
        if (sh[i].sh_offset + sh[i].sh_size > elf.size() || str.sh_offset + str.sh_size > elf.size())
            continue;
        const char *strtab = reinterpret_cast<const char *>(elf.data() + str.sh_offset);
        const auto *syms = reinterpret_cast<const Elf64_Sym *>(elf.data() + sh[i].sh_offset);
        size_t count = sh[i].sh_size / sizeof(Elf64_Sym);
        for (size_t s = 0; s < count; s++) {
            if (syms[s].st_shndx == SHN_UNDEF || syms[s].st_name >= str.sh_size) continue;
            if (std::strcmp(strtab + syms[s].st_name, "HMI") == 0) return true;
        }
    }
    return false;
}

} // namespace

extern "C" void *tew_load_custom_vulkan(void **outHandle) {
    if (outHandle) *outHandle = nullptr;
    const char *driverPath = std::getenv("TEW1_VK_DRIVER_PATH");
    if (!driverPath || !driverPath[0]) return nullptr;
    const char *driverDir = std::getenv("TEW1_VK_DRIVER_DIR");
    const char *apkLibDir = std::getenv("TEW1_VK_APK_LIB_DIR");

    std::vector<uint8_t> drvBytes;
    if (!read_file_bytes(driverPath, drvBytes)) {
        __android_log_print(ANDROID_LOG_WARN, TAG,
                            "VK_DRIVER fallback=system reason=cannot-read path=%s", driverPath);
        return nullptr;
    }

    LinkerSyms ls;
    dl_iterate_phdr(find_linker_cb, &ls);
    const bool isHal = elf_has_hmi_symbol(drvBytes);

    if (isHal) {
        std::vector<uint8_t> vkBytes;
        if (read_file_bytes("/system/lib64/libvulkan.so", vkBytes)) {
            static constexpr char kOldDep[] = "libvndksupport.so";
            static constexpr char kNewDep[] = "libtew1_vkhook.so";
            static_assert(sizeof(kOldDep) == sizeof(kNewDep));
            size_t patched = 0;
            for (size_t i = 0; i + sizeof(kOldDep) <= vkBytes.size(); i++) {
                if (std::memcmp(vkBytes.data() + i, kOldDep, sizeof(kOldDep)) == 0) {
                    std::memcpy(vkBytes.data() + i, kNewDep, sizeof(kNewDep));
                    patched++;
                }
            }
            if (patched > 0 && ls.create_ns) {
                std::string ldp;
                if (apkLibDir && apkLibDir[0]) { ldp += apkLibDir; ldp += ":"; }
                if (driverDir && driverDir[0]) { ldp += driverDir; ldp += ":"; }
                ldp += "/vendor/lib64:/vendor/lib64/hw:/system/lib64";
                struct android_namespace_t *parent = ls.get_ns ? ls.get_ns("default") : nullptr;
                struct android_namespace_t *ns = ls.create_ns(
                    "tew1_vk_loader", ldp.c_str(), nullptr,
                    ANDROID_NAMESPACE_TYPE_ISOLATED | ANDROID_NAMESPACE_TYPE_SHARED,
                    "/data:/vendor:/system:/apex", parent, reinterpret_cast<const void *>(&dlopen));
                void *vkHandle = open_bytes_in_ns(ls, ns, vkBytes, "libvulkan_tew1.so", RTLD_NOW);
                if (vkHandle) {
                    void *proc = dlsym(vkHandle, "vkGetInstanceProcAddr");
                    if (proc) {
                        if (outHandle) *outHandle = vkHandle;
                        __android_log_print(ANDROID_LOG_INFO, TAG,
                                            "VK_DRIVER mode=hal_hook driver=%s patched=%zu handle=%p proc=%p",
                                            driverPath, patched, vkHandle, proc);
                        return proc;
                    }
                    dlclose(vkHandle);
                }
                __android_log_print(ANDROID_LOG_WARN, TAG,
                                    "VK_DRIVER hal_hook_failed driver=%s err=%s",
                                    driverPath, dlerror() ? dlerror() : "unknown");
            }
        }
    }

    // Fallback Path B: Direct Vulkan ICD (.so exporting vkGetInstanceProcAddr / vk_icdGetInstanceProcAddr)
    struct android_namespace_t *icdNs = nullptr;
    if (ls.create_ns) {
        std::string ldp;
        if (driverDir && driverDir[0]) { ldp += driverDir; ldp += ":"; }
        ldp += "/vendor/lib64:/vendor/lib64/hw:/system/lib64";
        struct android_namespace_t *parent = ls.get_ns ? ls.get_ns("sphal") : nullptr;
        if (!parent && ls.get_ns) parent = ls.get_ns("default");
        icdNs = ls.create_ns("tew1_vk_icd", ldp.c_str(), nullptr,
                             ANDROID_NAMESPACE_TYPE_ISOLATED | ANDROID_NAMESPACE_TYPE_SHARED,
                             "/data:/vendor:/system:/apex", parent,
                             reinterpret_cast<const void *>(&dlopen));
    }
    const char *base = std::strrchr(driverPath, '/');
    base = base ? base + 1 : driverPath;
    void *h = open_bytes_in_ns(ls, icdNs, drvBytes, base, RTLD_NOW);
    if (h) {
        void *proc = dlsym(h, "vkGetInstanceProcAddr");
        if (!proc) proc = dlsym(h, "vk_icdGetInstanceProcAddr");
        if (proc) {
            if (outHandle) *outHandle = h;
            __android_log_print(ANDROID_LOG_INFO, TAG,
                                "VK_DRIVER mode=direct_icd driver=%s handle=%p proc=%p",
                                driverPath, h, proc);
            return proc;
        }
        dlclose(h);
    }
    __android_log_print(ANDROID_LOG_WARN, TAG,
                        "VK_DRIVER fallback=system reason=load-failed driver=%s err=%s",
                        driverPath, dlerror() ? dlerror() : "unknown");
    return nullptr;
}
