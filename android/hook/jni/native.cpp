// LurukaPS local-server hook for Azur Promilia (Android arm64, LSPosed-loaded).
// Port of the essential parts of tools/shell (Windows) from the LurukaPS project.
#include <jni.h>
#include <dlfcn.h>
#include <pthread.h>
#include <unistd.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <android/log.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/prctl.h>
#include <dirent.h>
#include <signal.h>
#include <stdarg.h>
#include <zlib.h>
#include "shadowhook.h"

#define LOG_TAG "LurukaPS"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

// ---------------------------------------------------------------------------
// il2cpp API
// ---------------------------------------------------------------------------
struct Il2CppApi {
    void* (*init_fn)(const char*);
    void* (*domain_get)();
    const void** (*domain_get_assemblies)(const void*, size_t*);
    const void* (*assembly_get_image)(const void*);
    void* (*class_from_name)(const void*, const char*, const char*);
    const void* (*class_get_methods)(void*, void**);
    const void* (*class_get_method_from_name)(void*, const char*, int);
    const char* (*method_get_name)(const void*);
    uint32_t (*method_get_param_count)(const void*);
    const void* (*method_get_param)(const void*, uint32_t);
    const void* (*method_get_return_type)(const void*);
    uint32_t (*method_get_flags)(const void*, uint32_t*);
    char* (*type_get_name)(const void*);
    void (*free_mem)(void*);
    void (*runtime_class_init)(void*);
    void (*field_static_get_value)(void*, void*);
    void (*field_get_value)(void*, void*, void*);
    void* (*field_get_type)(void*);
    size_t (*object_get_size)(void*);
    void* (*object_new)(void*);
    void* (*array_new)(void*, size_t);
    int32_t (*array_length)(void*);
    void* (*runtime_invoke)(const void*, void*, void**, void**);
    uint32_t (*gchandle_new)(void*, bool);
    void* (*gchandle_get_target)(uint32_t);
    void (*gchandle_free)(uint32_t);
    int32_t (*string_length)(void*);
    const uint16_t* (*string_chars)(void*);
    void* (*string_new_utf16)(const uint16_t*, int32_t);
    void* (*object_get_class)(void*);
    void* (*class_get_type)(void*);
    void* (*type_get_object)(const void*);
    void* (*class_get_field_from_name)(void*, const char*);
    size_t (*field_get_offset)(void*);
    const char* (*class_get_name)(void*);
    const char* (*class_get_namespace)(void*);
    void (*gc_wbarrier_set_field)(void*, void**, void*);
    void* (*method_get_class)(const void*);
    size_t (*image_get_class_count)(const void*);
    void* (*image_get_class)(const void*, size_t);
    const void* (*class_get_fields)(void*, void**);
    const char* (*field_get_name)(const void*);
};
static Il2CppApi api;

static void* sym(void* h, const char* name) {
    void* p = dlsym(h, name);
    if (!p) LOGE("missing symbol %s", name);
    return p;
}

static bool load_apis(void* h) {
    memset(&api, 0, sizeof(api));
#define BIND(name) *(void**)(&api.name) = sym(h, "il2cpp_" #name)
    BIND(domain_get);
    BIND(domain_get_assemblies);
    BIND(assembly_get_image);
    BIND(class_from_name);
    BIND(class_get_methods);
    BIND(class_get_method_from_name);
    BIND(method_get_name);
    BIND(method_get_param_count);
    BIND(method_get_param);
    BIND(method_get_return_type);
    BIND(method_get_flags);
    BIND(type_get_name);
    *(void**)(&api.free_mem) = sym(h, "il2cpp_free");
    BIND(runtime_class_init);
    BIND(field_static_get_value);
    BIND(field_get_value);
    BIND(field_get_type);
    BIND(object_get_size);
    BIND(object_new);
    BIND(array_new);
    BIND(array_length);
    BIND(runtime_invoke);
    BIND(gchandle_new);
    BIND(gchandle_get_target);
    BIND(gchandle_free);
    BIND(string_length);
    BIND(string_chars);
    BIND(string_new_utf16);
    BIND(object_get_class);
    BIND(class_get_type);
    BIND(type_get_object);
    BIND(class_get_field_from_name);
    BIND(field_get_offset);
    BIND(class_get_name);
    BIND(class_get_namespace);
    BIND(gc_wbarrier_set_field);
    BIND(method_get_class);
#undef BIND
    return api.domain_get && api.domain_get_assemblies && api.assembly_get_image && api.class_from_name &&
           api.class_get_field_from_name && api.field_get_offset && api.object_new && api.string_new_utf16 &&
           api.string_chars && api.string_length;
}

// ---------------------------------------------------------------------------
// in-memory ELF resolution (independent of linker namespaces)
// ---------------------------------------------------------------------------
struct Ehdr64 {
    unsigned char e_ident[16];
    uint16_t e_type, e_machine;
    uint32_t e_version;
    uint64_t e_entry, e_phoff, e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
};
struct Phdr64 { uint32_t p_type, p_flags; uint64_t p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align; };
struct Dyn64 { int64_t d_tag; uint64_t d_val; };
struct Sym64 { uint32_t st_name; unsigned char st_info, st_other; uint16_t st_shndx; uint64_t st_value, st_size; };

static uintptr_t g_il2cpp_base = 0;
static char g_il2cpp_path[512];

static int resolve_api_from_memory(int verbose) {
    // Locate file path of libil2cpp in maps.
    FILE* f = fopen("/proc/self/maps", "r");
    if (!f) return 0;
    char line[1024];
    g_il2cpp_path[0] = 0;
    while (fgets(line, sizeof(line), f)) {
        if (!strstr(line, "libil2cpp.so")) continue;
        char* p = strchr(line, '/');
        if (p) {
            size_t n = strlen(p);
            while (n && (p[n-1] == '\n' || p[n-1] == ' ')) p[--n] = 0;
            strncpy(g_il2cpp_path, p, sizeof(g_il2cpp_path) - 1);
            g_il2cpp_path[sizeof(g_il2cpp_path) - 1] = 0;
        }
        break;
    }
    fclose(f);
    if (!g_il2cpp_path[0]) { if (verbose) LOGE("libil2cpp.so mapping not found"); return 0; }
    if (verbose) LOGI("libil2cpp path=%s", g_il2cpp_path);
    int fd = open(g_il2cpp_path, O_RDONLY);
    if (fd < 0) { LOGE("open libil2cpp failed errno=%d", errno); return 0; }
    Ehdr64 eh;
    if (pread(fd, &eh, sizeof(eh), 0) != (ssize_t)sizeof(eh)) { LOGE("read ehdr failed"); close(fd); return 0; }
    int phnum = eh.e_phnum > 32 ? 32 : eh.e_phnum;
    Phdr64 ph[32];
    if (pread(fd, ph, sizeof(Phdr64) * phnum, eh.e_phoff) != (ssize_t)(sizeof(Phdr64) * phnum)) {
        LOGE("read phdrs failed"); close(fd); return 0;
    }
    close(fd);
    // Compute load bias from a mapping whose file offset matches a PT_LOAD.
    uintptr_t base = 0;
    f = fopen("/proc/self/maps", "r");
    if (!f) return 0;
    while (fgets(line, sizeof(line), f)) {
        if (!strstr(line, "libil2cpp.so")) continue;
        unsigned long start = 0, end = 0, offset = 0;
        char perms[8] = {0};
        if (sscanf(line, "%lx-%lx %7s %lx", &start, &end, perms, &offset) != 4) continue;
        for (int i = 0; i < phnum; ++i) {
            if (ph[i].p_type != 1) continue;
            unsigned long po = (unsigned long)(ph[i].p_offset & ~0xfffULL);
            if (po == offset && strchr(perms, 'x')) {
                base = start - (uintptr_t)(ph[i].p_vaddr & ~0xfffULL);
            }
        }
        if (base) break;
    }
    fclose(f);
    if (!base) {
        // fallback: first mapping with offset 0
        f = fopen("/proc/self/maps", "r");
        while (f && fgets(line, sizeof(line), f)) {
            if (!strstr(line, "libil2cpp.so")) continue;
            unsigned long start = 0, end = 0, offset = 0;
            char perms[8] = {0};
            if (sscanf(line, "%lx-%lx %7s %lx", &start, &end, perms, &offset) == 4 && offset == 0) {
                base = start; break;
            }
        }
        if (f) fclose(f);
    }
    if (!base) { LOGE("could not compute libil2cpp load bias"); return 0; }
    g_il2cpp_base = base;
    if (verbose) LOGI("libil2cpp load bias=%p", (void*)base);

    // Dynamic section.
    Phdr64* dynph = nullptr;
    for (int i = 0; i < phnum; ++i) if (ph[i].p_type == 2) { dynph = &ph[i]; break; }
    if (!dynph) { LOGE("no PT_DYNAMIC"); return 0; }
    Dyn64* dyn = (Dyn64*)(base + dynph->p_vaddr);
    uint64_t symtab = 0, strtab = 0, hash = 0, strsz = 0, syment = 24;
    for (Dyn64* d = dyn; d->d_tag != 0; ++d) {
        switch (d->d_tag) {
            case 4: hash = d->d_val; break;
            case 5: strtab = d->d_val; break;
            case 6: symtab = d->d_val; break;
            case 10: strsz = d->d_val; break;
            case 11: syment = d->d_val; break;
            default: break;
        }
    }
    if (!symtab || !strtab || !hash) { LOGE("missing dynamic tables sym=%llx str=%llx hash=%llx",
        (unsigned long long)symtab, (unsigned long long)strtab, (unsigned long long)hash); return 0; }
    // On Android the dynamic pointers may be relocated or still vaddrs.
    #define FIXPTR(v) (((v) >= base && (v) < base + 0x80000000ULL) ? (void*)(v) : (void*)(base + (v)))
    Sym64* syms = (Sym64*)FIXPTR(symtab);
    const char* strs = (const char*)FIXPTR(strtab);
    uint32_t* hashp = (uint32_t*)FIXPTR(hash);
    uint32_t nchain = hashp[1];
    if (verbose) LOGI("dynsym=%p strtab=%p nchain=%u syment=%llu", (void*)syms, (const void*)strs, nchain, (unsigned long long)(unsigned)syment);
    // If DT_HASH nchain is corrupted, cap it.
    if (nchain == 0 || nchain > 200000) nchain = 8192;

    struct NameSlot { const char* name; void** slot; };
    NameSlot slots[] = {
        {"il2cpp_init", (void**)&api.init_fn},
        {"il2cpp_domain_get", (void**)&api.domain_get},
        {"il2cpp_domain_get_assemblies", (void**)&api.domain_get_assemblies},
        {"il2cpp_assembly_get_image", (void**)&api.assembly_get_image},
        {"il2cpp_class_from_name", (void**)&api.class_from_name},
        {"il2cpp_class_get_methods", (void**)&api.class_get_methods},
        {"il2cpp_class_get_method_from_name", (void**)&api.class_get_method_from_name},
        {"il2cpp_method_get_name", (void**)&api.method_get_name},
        {"il2cpp_method_get_param_count", (void**)&api.method_get_param_count},
        {"il2cpp_method_get_param", (void**)&api.method_get_param},
        {"il2cpp_method_get_return_type", (void**)&api.method_get_return_type},
        {"il2cpp_method_get_flags", (void**)&api.method_get_flags},
        {"il2cpp_type_get_name", (void**)&api.type_get_name},
        {"il2cpp_free", (void**)&api.free_mem},
        {"il2cpp_runtime_class_init", (void**)&api.runtime_class_init},
        {"il2cpp_field_static_get_value", (void**)&api.field_static_get_value},
        {"il2cpp_field_get_value", (void**)&api.field_get_value},
        {"il2cpp_field_get_type", (void**)&api.field_get_type},
        {"il2cpp_object_get_size", (void**)&api.object_get_size},
        {"il2cpp_object_new", (void**)&api.object_new},
        {"il2cpp_array_new", (void**)&api.array_new},
        {"il2cpp_array_length", (void**)&api.array_length},
        {"il2cpp_runtime_invoke", (void**)&api.runtime_invoke},
        {"il2cpp_gchandle_new", (void**)&api.gchandle_new},
        {"il2cpp_gchandle_get_target", (void**)&api.gchandle_get_target},
        {"il2cpp_gchandle_free", (void**)&api.gchandle_free},
        {"il2cpp_string_length", (void**)&api.string_length},
        {"il2cpp_string_chars", (void**)&api.string_chars},
        {"il2cpp_string_new_utf16", (void**)&api.string_new_utf16},
        {"il2cpp_object_get_class", (void**)&api.object_get_class},
        {"il2cpp_class_get_type", (void**)&api.class_get_type},
        {"il2cpp_type_get_object", (void**)&api.type_get_object},
        {"il2cpp_class_get_field_from_name", (void**)&api.class_get_field_from_name},
        {"il2cpp_field_get_offset", (void**)&api.field_get_offset},
        {"il2cpp_class_get_name", (void**)&api.class_get_name},
        {"il2cpp_class_get_namespace", (void**)&api.class_get_namespace},
        {"il2cpp_gc_wbarrier_set_field", (void**)&api.gc_wbarrier_set_field},
        {"il2cpp_method_get_class", (void**)&api.method_get_class},
        {"il2cpp_image_get_class_count", (void**)&api.image_get_class_count},
        {"il2cpp_image_get_class", (void**)&api.image_get_class},
        {"il2cpp_class_get_fields", (void**)&api.class_get_fields},
        {"il2cpp_field_get_name", (void**)&api.field_get_name},
    };
    const int nslots = (int)(sizeof(slots) / sizeof(slots[0]));
    int named = 0, found = 0;
    char sample[4][64]; int sample_n = 0;
    for (uint32_t i = 1; i < nchain; ++i) {
        Sym64* sm = (Sym64*)((char*)syms + (size_t)i * (size_t)syment);
        if (sm->st_shndx == 0 || sm->st_name == 0 || sm->st_value == 0) continue;
        const char* nm = strs + sm->st_name;
        if (!nm[0]) continue;
        named++;
        if (sample_n < 4) { strncpy(sample[sample_n], nm, 63); sample[sample_n][63] = 0; sample_n++; }
        for (int k = 0; k < nslots; ++k) {
            if (strcmp(nm, slots[k].name) == 0) {
                *slots[k].slot = (void*)(base + sm->st_value);
                found++;
                break;
            }
        }
    }
    if (verbose || found > 0)
        LOGI("in-memory dynsym: named=%d found=%d/%d (biased base=%p)", named, found, nslots, (void*)base);
    return found > 0;
}

// ---------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------
static bool maps_has(const char* needle) {
    FILE* f = fopen("/proc/self/maps", "r");
    if (!f) return false;
    char line[512];
    bool found = false;
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, needle)) { found = true; break; }
    }
    fclose(f);
    return found;
}

static bool is_exec_ptr(uintptr_t p) {
    if (!p) return false;
    FILE* f = fopen("/proc/self/maps", "r");
    if (!f) return false;
    char line[512];
    bool ok = false;
    while (fgets(line, sizeof(line), f)) {
        unsigned long start = 0, end = 0;
        char perms[8] = {0};
        if (sscanf(line, "%lx-%lx %7s", &start, &end, perms) != 3) continue;
        if (p >= start && p < end && perms[2] == 'x') { ok = true; break; }
    }
    fclose(f);
    return ok;
}

static void* find_class(const char* ns, const char* name);
static const void* find_method(void* klass, const char* name, int argc);
static size_t g_method_ptr_offset = (size_t)-1;

static bool calibrate_method_pointer(void) {
    if (g_method_ptr_offset != (size_t)-1) return true;
    if (!api.field_get_value || !api.object_get_class || !api.class_get_field_from_name) return false;
    void* mod = find_class("System.Reflection", "Module");
    if (!mod) return false;
    void* f = api.class_get_field_from_name(mod, "FilterTypeName");
    if (!f) return false;
    void* delegate = nullptr;
    api.field_static_get_value(f, &delegate);
    if (!delegate) return false;
    void* dk = api.object_get_class(delegate);
    void* fptr = api.class_get_field_from_name(dk, "method_ptr");
    void* fmet = api.class_get_field_from_name(dk, "method");
    if (!fptr || !fmet) return false;
    void* code = nullptr; void* method = nullptr;
    api.field_get_value(delegate, fptr, &code);
    api.field_get_value(delegate, fmet, &method);
    if (!code || !method) return false;
    for (size_t off = 0; off < 0x80; off += sizeof(void*)) {
        void* p = *(void* const*)((const char*)method + off);
        if (p == code) {
            g_method_ptr_offset = off;
            LOGI("MethodInfo methodPointer offset calibrated: %zu", off);
            return true;
        }
    }
    return false;
}

static void* method_code_ptr(const void* method, size_t* out_off) {
    if (!method) return nullptr;
    if (g_method_ptr_offset == (size_t)-1) calibrate_method_pointer();
    if (g_method_ptr_offset != (size_t)-1) {
        void* p = *(void* const*)((const char*)method + g_method_ptr_offset);
        if (p && is_exec_ptr((uintptr_t)p)) {
            if (out_off) *out_off = g_method_ptr_offset;
            return p;
        }
    }
    // Heuristic fallback: first executable pointer in the MethodInfo header.
    for (size_t off = 0; off < 0x30; off += sizeof(void*)) {
        void* p = *(void* const*)((const char*)method + off);
        if (p && is_exec_ptr((uintptr_t)p)) {
            if (out_off) *out_off = off;
            return p;
        }
    }
    return nullptr;
}

static void* find_class(const char* ns, const char* name) {
    if (!api.domain_get || !api.domain_get_assemblies || !api.assembly_get_image || !api.class_from_name)
        return nullptr;
    const void* domain = api.domain_get();
    if (!domain) return nullptr;
    size_t count = 0;
    const void** assemblies = api.domain_get_assemblies(domain, &count);
    if (!assemblies || count == 0 || count > 4096) return nullptr;
    for (size_t i = 0; i < count; ++i) {
        const void* image = api.assembly_get_image(assemblies[i]);
        if (!image) continue;
        void* klass = api.class_from_name(image, ns, name);
        if (klass) return klass;
    }
    return nullptr;
}

static const void* find_method(void* klass, const char* name, int argc) {
    if (!klass) return nullptr;
    if (api.class_get_method_from_name) {
        const void* m = api.class_get_method_from_name(klass, name, argc);
        if (m) return m;
    }
    if (!api.class_get_methods || !api.method_get_name || !api.method_get_param_count) return nullptr;
    void* iter = nullptr;
    const void* m = nullptr;
    while ((m = api.class_get_methods(klass, &iter)) != nullptr) {
        const char* mn = api.method_get_name(m);
        if (mn && strcmp(mn, name) == 0 && (int)api.method_get_param_count(m) == argc) return m;
    }
    return nullptr;
}

template <typename T>
static bool install_hook(const char* ns, const char* cls, const char* name, int argc, void* replacement, T* orig) {
    if (*orig) return true;
    void* klass = find_class(ns, cls);
    if (!klass) return false;
    const void* method = find_method(klass, name, argc);
    if (!method) return false;
    size_t off = 0;
    void* code = method_code_ptr(method, &off);
    if (!code) { LOGE("%s.%s has no executable methodPointer", cls, name); return false; }
    void* tramp = nullptr;
    void* handle = shadowhook_hook_func_addr(code, replacement, &tramp);
    if (!handle || !tramp) {
        LOGE("shadowhook failed %s.%s errno=%d", cls, name, shadowhook_get_errno());
        return false;
    }
    memcpy(orig, &tramp, sizeof(void*));
    LOGI("Hooked %s.%s argc=%d code=%p moff=%zu", cls, name, argc, code, off);
    return true;
}

// ---------------------------------------------------------------------------
// mount ride button fix (no diagnostics)
// The stock ModuleMountRideBtnMobile.MountClick relies on a branch that goes
// stale after mount/dismount changes. Let the original MountClick run, but when
// the branch it takes contradicts the live MountManager ride state, redirect to
// the correct native action: riding -> ReqLeaveMount(0,0); not riding ->
// ReqRideMountFromUI(GetEquipMountId(), 0, 0, 1, 0). Long press is untouched.
// Installed lazily from the camera render callback to avoid the il2cpp
// startup-init race (see 12-20 crash notes).
// ---------------------------------------------------------------------------
static int g_mountfix_state = 0;
typedef void (*MountClickFn)(void*, const void*);
typedef uint64_t (*MountU64Fn)(void*, const void*);
typedef void (*MountVoidTwoFn)(void*, uint64_t, uint64_t, const void*);
typedef void (*MountVoidFiveFn)(void*, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, const void*);
static MountClickFn orig_mount_click = nullptr;
static MountVoidTwoFn orig_req_leave = nullptr;
static MountVoidFiveFn orig_req_ride_ui = nullptr;
static MountU64Fn fn_get_ride_mount_id = nullptr;
static MountU64Fn fn_get_equip_mount_id = nullptr;
static const void* g_ride_mount_mi = nullptr;
static const void* g_equip_mount_mi = nullptr;
static const void* g_req_leave_mi = nullptr;
static const void* g_req_ride_ui_mi = nullptr;
static const void* g_mount_click_mi = nullptr;
static int g_mount_click_depth = 0;
static long long g_last_mount_click_ms = -1000000;

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static bool in_click_flow(void) {
    if (g_mount_click_depth > 0) return true;
    long long d = now_ms() - g_last_mount_click_ms;
    return d >= 0 && d < 250;
}

static void hook_mount_click(void* self, const void* mi) {
    bool is_click = (mi && mi == g_mount_click_mi);
    if (is_click) {
        g_last_mount_click_ms = now_ms();
        ++g_mount_click_depth;
    }
    if (orig_mount_click) orig_mount_click(self, mi);
    if (is_click) --g_mount_click_depth;
}

static void hook_req_ride_ui(void* self, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, const void* mi) {
    if (self && in_click_flow() && fn_get_ride_mount_id && g_ride_mount_mi) {
        uint64_t ride = fn_get_ride_mount_id(self, g_ride_mount_mi);
        if (ride != 0) {
            if (orig_req_leave && g_req_leave_mi) orig_req_leave(self, 0, 0, g_req_leave_mi);
            return;
        }
    }
    if (orig_req_ride_ui) orig_req_ride_ui(self, a1, a2, a3, a4, a5, mi);
}

static void hook_req_leave(void* self, uint64_t a1, uint64_t a2, const void* mi) {
    if (self && in_click_flow() && fn_get_ride_mount_id && g_ride_mount_mi) {
        uint64_t ride = fn_get_ride_mount_id(self, g_ride_mount_mi);
        if (ride == 0) {
            uint64_t equip = (fn_get_equip_mount_id && g_equip_mount_mi) ? fn_get_equip_mount_id(self, g_equip_mount_mi) : 0;
            if (equip && orig_req_ride_ui && g_req_ride_ui_mi) {
                orig_req_ride_ui(self, equip, 0, 0, 1, 0, g_req_ride_ui_mi);
                return;
            }
        }
    }
    if (orig_req_leave) orig_req_leave(self, a1, a2, mi);
}

static void try_install_mountfix(void) {
    if (g_mountfix_state != 0) return;
    if (!g_mount_click_mi) {
        void* click_cls = find_class("Lens.Gameplay.UI", "ModuleMountRideBtnMobile");
        g_mount_click_mi = click_cls ? find_method(click_cls, "MountClick", 0) : nullptr;
    }
    if (g_mount_click_mi && !g_ride_mount_mi) {
        void* mm_cls = find_class("Azur.Gameplay.PlayerModule", "MountManager");
        if (mm_cls) {
            g_ride_mount_mi = find_method(mm_cls, "GetRideMountId", 0);
            g_equip_mount_mi = find_method(mm_cls, "GetEquipMountId", 0);
            g_req_leave_mi = find_method(mm_cls, "ReqLeaveMount", 2);
            g_req_ride_ui_mi = find_method(mm_cls, "ReqRideMountFromUI", 5);
            fn_get_ride_mount_id = (MountU64Fn)(g_ride_mount_mi ? method_code_ptr(g_ride_mount_mi, nullptr) : nullptr);
            fn_get_equip_mount_id = (MountU64Fn)(g_equip_mount_mi ? method_code_ptr(g_equip_mount_mi, nullptr) : nullptr);
        }
    }
    if (!g_ride_mount_mi || !g_req_leave_mi || !g_req_ride_ui_mi) return;
    bool all = true;
    all &= install_hook("Lens.Gameplay.UI", "ModuleMountRideBtnMobile", "MountClick", 0, (void*)hook_mount_click, &orig_mount_click);
    all &= install_hook("Azur.Gameplay.PlayerModule", "MountManager", "ReqLeaveMount", 2, (void*)hook_req_leave, &orig_req_leave);
    all &= install_hook("Azur.Gameplay.PlayerModule", "MountManager", "ReqRideMountFromUI", 5, (void*)hook_req_ride_ui, &orig_req_ride_ui);
    if (all) {
        g_mountfix_state = 1;
        LOGI("mountfix installed");
    }
}

// ---------------------------------------------------------------------------
// dorm outfit outer-wear test: XiaoYu (hero 101010)
// Default skin clothingid 101010 -> unit 104018 -> prefab pre_1_07_101010.
// Exclusive dorm look is unit 104030 -> prefab pre_1_07_101019 (not in
// hero_clothing, so the server cannot select it through hero_skin).
// TDUnit.get_model is the same choke point the PC DormOutfit plugin detours.
// The world unit id stays 104018, only the prefab paths change, local only.
// ---------------------------------------------------------------------------
static void* g_system_string_class = nullptr;
static int g_model_hook_calls = 0;
static int g_model_swap_logs = 0;
static int g_swap_enabled = 0;   // world outfits remain default; dorm scene handles its own models

static void* find_class_any(const char* name) {
    if (!api.domain_get || !api.domain_get_assemblies || !api.assembly_get_image ||
        !api.image_get_class_count || !api.image_get_class || !api.class_get_name)
        return nullptr;
    const void* domain = api.domain_get();
    if (!domain) return nullptr;
    size_t count = 0;
    const void** assemblies = api.domain_get_assemblies(domain, &count);
    if (!assemblies || count == 0 || count > 4096) return nullptr;
    for (size_t i = 0; i < count; ++i) {
        const void* image = api.assembly_get_image(assemblies[i]);
        if (!image) continue;
        size_t n = api.image_get_class_count(image);
        if (n == 0 || n > 200000) continue;
        for (size_t c = 0; c < n; ++c) {
            void* klass = api.image_get_class(image, c);
            if (!klass) continue;
            const char* cn = api.class_get_name(klass);
            if (cn && strcmp(cn, name) == 0) return klass;
        }
    }
    return nullptr;
}

static bool utf16_contains_ascii(void* s, const char* needle) {
    if (!s || !needle || !api.string_length || !api.string_chars) return false;
    int len = api.string_length(s);
    int nl = (int)strlen(needle);
    if (len <= 0 || nl <= 0 || len < nl) return false;
    const uint16_t* chars = api.string_chars(s);
    for (int i = 0; i + nl <= len; ++i) {
        int j = 0;
        while (j < nl && chars[i + j] == (uint16_t)(unsigned char)needle[j]) ++j;
        if (j == nl) return true;
    }
    return false;
}

static int string_array_length(void* arr) {
    if (!arr) return 0;
    if (api.array_length) return api.array_length(arr);
    return *(int32_t*)((const char*)arr + 24);
}

static void** string_array_items(void* arr) {
    // Il2CppArray: klass(8) + monitor(8) + bounds(8) + max_length(4+4 pad) = 32
    return (void**)((char*)arr + 32);
}

static void* make_string_array(const char* const* paths, int count) {
    if (!api.array_new || !api.string_new_utf16 || count <= 0) return nullptr;
    if (!g_system_string_class) g_system_string_class = find_class("System", "String");
    if (!g_system_string_class) return nullptr;
    void* arr = api.array_new(g_system_string_class, (size_t)count);
    if (!arr) return nullptr;
    uint32_t root = 0;
    if (api.gchandle_new) root = api.gchandle_new(arr, false);
    void** items = string_array_items(arr);
    for (int i = 0; i < count; ++i) {
        int n = (int)strlen(paths[i]);
        if (n > 240) n = 240;
        uint16_t w[241];
        for (int j = 0; j < n; ++j) w[j] = (uint16_t)(unsigned char)paths[i][j];
        items[i] = api.string_new_utf16(w, n);
    }
    if (root && api.gchandle_free) api.gchandle_free(root);
    return arr;
}

typedef void* (*GetModelFn)(void*, const void*);
static GetModelFn orig_tdunit_get_model = nullptr;

static void* hook_tdunit_get_model(void* self, const void* mi) {
    void* arr = orig_tdunit_get_model ? orig_tdunit_get_model(self, mi) : nullptr;
    if (!arr) return arr;
    if (!g_swap_enabled) return arr;
    int n = string_array_length(arr);
    if (g_model_hook_calls < 3) {
        g_model_hook_calls++;
        void** items = string_array_items(arr);
        char first[256] = {0};
        if (n > 0 && items[0] && api.string_length && api.string_chars) {
            int len = api.string_length(items[0]);
            if (len > 240) len = 240;
            const uint16_t* c = api.string_chars(items[0]);
            for (int i = 0; i < len; ++i) first[i] = (c[i] >= 0x20 && c[i] < 0x7f) ? (char)c[i] : '?';
            first[len] = 0;
        }
        LOGI("dorm_outfit: get_model n=%d first=%s", n, first);
    }
    void** items = string_array_items(arr);
    struct OutfitSwap {
        const char* model_a;
        const char* model_b;
        const char* dorm;
        const char* label;
    };
    static const OutfitSwap kSwaps[] = {
        // XiaoYu only: default 101010 (unit 104018) and 桃兔绮乐 101029 (unit 104029)
        {"pre_1_07_101010", "pre_1_07_101029", "pre_1_07_101019", "XiaoYu -> dorm 104030"},
        // Misha and Chiyo stay on their default outfits for this test.
        // {"pre_1_05_107002", nullptr, "pre_1_05_107004", "Misha -> dorm 105008"},
        // {"pre_1_06_104001", "pre_1_06_104001_p1", "pre_1_06_104002", "Chiyo -> dorm 104044"},
    };
    const OutfitSwap* hit = nullptr;
    for (size_t s = 0; s < sizeof(kSwaps) / sizeof(kSwaps[0]) && !hit; ++s) {
        for (int i = 0; i < n; ++i) {
            if (!items[i]) continue;
            if (utf16_contains_ascii(items[i], kSwaps[s].model_a) ||
                (kSwaps[s].model_b && utf16_contains_ascii(items[i], kSwaps[s].model_b))) {
                hit = &kSwaps[s];
                break;
            }
        }
    }
    if (!hit) return arr;
    char p0[128], p1[128];
    snprintf(p0, sizeof(p0), "Character/Prefab/%s.prefab", hit->dorm);
    snprintf(p1, sizeof(p1), "Character/Prefab/%s_instance.prefab", hit->dorm);
    const char* dorm_paths[2] = {p0, p1};
    void* swapped = make_string_array(dorm_paths, 2);
    if (!swapped) return arr;
    if (g_model_swap_logs < 12) {
        LOGI("dorm_outfit: swapped %s (%s)", hit->label, hit->dorm);
        g_model_swap_logs++;
    }
    return swapped;
}

static bool try_install_dorm_outfit_hook(void) {
    if (orig_tdunit_get_model) return true;
    void* klass = find_class("Azur.Gameplay.Table", "TDUnit");
    if (!klass) klass = find_class_any("TDUnit");
    if (!klass) {
        static int not_found_logs = 0;
        if (not_found_logs < 3) { not_found_logs++; LOGI("dorm_outfit: TDUnit class not found yet"); }
        return false;
    }
    const void* method = find_method(klass, "get_model", 0);
    if (!method) {
        static int no_method_logs = 0;
        if (no_method_logs < 3) { no_method_logs++; LOGE("dorm_outfit: TDUnit.get_model not found"); }
        return false;
    }
    size_t off = 0;
    void* code = method_code_ptr(method, &off);
    if (!code) { LOGE("dorm_outfit: get_model has no executable methodPointer"); return false; }
    void* tramp = nullptr;
    void* handle = shadowhook_hook_func_addr(code, (void*)hook_tdunit_get_model, &tramp);
    if (!handle || !tramp) {
        LOGE("dorm_outfit: shadowhook failed errno=%d", shadowhook_get_errno());
        return false;
    }
    memcpy(&orig_tdunit_get_model, &tramp, sizeof(orig_tdunit_get_model));
    LOGI("dorm_outfit: hooked TDUnit.get_model code=%p moff=%zu", code, off);
    return true;
}

// ---------------------------------------------------------------------------
// Remove XiaoYu's stockings from the swapped dorm model only.
// The world avatar of XiaoYu now instantiates pre_1_07_101019; its stockings
// are separate SkinnedMeshRenderers named mesh_clothstock01/02/03.  We scan
// after the game's LateUpdate (the same hook point the PC SpecialDormOutfit
// plugin uses) and disable only the stockings whose hierarchy contains
// 101019, so Misha/Chiyo keep theirs.
// ---------------------------------------------------------------------------
static void managed_string_ascii(void* s, char* out, int cap) {
    if (!out || cap <= 0) return;
    out[0] = 0;
    if (!s || !api.string_length || !api.string_chars) return;
    int len = api.string_length(s);
    if (len > cap - 1) len = cap - 1;
    const uint16_t* c = api.string_chars(s);
    for (int i = 0; i < len; ++i) out[i] = (c[i] >= 0x20 && c[i] < 0x7f) ? (char)c[i] : '?';
    out[len] = 0;
}

static void* g_skinned_mesh_class = nullptr;
static void* g_skinned_mesh_type = nullptr;
static const void* g_find_all_method = nullptr;
static const void* g_get_name_method = nullptr;
static const void* g_get_transform_method = nullptr;
static const void* g_get_parent_method = nullptr;
static const void* g_set_enabled_method = nullptr;
static int g_stock_logs = 0;
static int g_stock_hide_logs = 0;
static int g_stock_frames = 0;
static volatile int g_hide_enabled = 1;   // panel switch: hide dorm clothing
static volatile int g_config_dirty = 0;   // panel changed: apply on next game frame
static uint32_t g_hidden_handles[256];
static void* g_hidden_objects[256];
static int g_hidden_count = 0;

static void remember_hidden_renderer(void* obj) {
    if (!obj || g_hidden_count >= 256 || !api.gchandle_new) return;
    for (int i = 0; i < g_hidden_count; ++i)
        if (g_hidden_objects[i] == obj) return;
    uint32_t h = api.gchandle_new(obj, false);
    if (!h) return;
    g_hidden_objects[g_hidden_count] = obj;
    g_hidden_handles[g_hidden_count] = h;
    g_hidden_count++;
}

static void restore_hidden_renderers(void) {
    if (g_hidden_count <= 0) return;
    if (g_set_enabled_method && api.runtime_invoke) {
        for (int i = 0; i < g_hidden_count; ++i) {
            void* obj = api.gchandle_get_target ? api.gchandle_get_target(g_hidden_handles[i]) : g_hidden_objects[i];
            if (obj) {
                uint8_t enabled = 1;
                void* a[1] = {&enabled};
                void* exc = nullptr;
                api.runtime_invoke(g_set_enabled_method, obj, a, &exc);
            }
            if (api.gchandle_free) api.gchandle_free(g_hidden_handles[i]);
        }
    } else if (api.gchandle_free) {
        for (int i = 0; i < g_hidden_count; ++i) api.gchandle_free(g_hidden_handles[i]);
    }
    LOGI("dorm_outfit: restored %d hidden renderers", g_hidden_count);
    g_hidden_count = 0;
}

static char g_diag_chains[220][512];
static int g_diag_count = 0;
static bool diag_seen(const char* chain) {
    for (int i = 0; i < g_diag_count; ++i)
        if (strcmp(g_diag_chains[i], chain) == 0) return true;
    if (g_diag_count < 220) {
        strncpy(g_diag_chains[g_diag_count], chain, 511);
        g_diag_chains[g_diag_count][511] = 0;
        g_diag_count++;
    }
    return false;
}
static bool is_dorm_model_chain(const char* chain) {
    // XiaoYu 104030/104031, Misha 105008/105012, Chiyo 104044/104043.
    // _t1 default-pajama prefabs share the same prefix, so one match covers both.
    return strstr(chain, "pre_1_07_101019") != nullptr ||
           strstr(chain, "pre_1_05_107004") != nullptr ||
           strstr(chain, "pre_1_06_104002") != nullptr;
}
static bool diag_wanted(const char* chain) {
    return is_dorm_model_chain(chain);
}
// Hide only clothing layers, never every non-body renderer under the dorm
// model. Special interactions attach props (XiaoYu's ball, Chiyo's prop
// weapon, Misha's pillow, etc.) below the same model hierarchy; the old
// blacklist hid those props too. `mesh_cloth` itself is the body skin mesh.
static bool is_dorm_clothing_mesh(const char* name) {
    if (!name || !*name) return false;
    if (strcmp(name, "mesh_cloth") == 0) return false;
    // Keep the tail/body helpers that the previous keep-list preserved.
    if (strstr(name, "tail") || strstr(name, "body") || strstr(name, "skin")) return false;
    // Never hide interaction props even if a future prop shares the cloth prefix.
    if (strstr(name, "weapon") || strstr(name, "ball") || strstr(name, "stick") ||
        strstr(name, "pillow") || strstr(name, "prop") || strstr(name, "toy") || strstr(name, "item"))
        return false;
    if (strncmp(name, "mesh_cloth", 10) == 0) return true; // cloth01/02/trans/stock...
    static const char* const kSpecialClothing[] = {
        "mesh_dorm_sleeves_opaque",          // XiaoYu lace sleeves
        "mesh_special_misha_decor",          // Misha outfit decoration
        "mesh_special_misha_baked_coat",     // Misha coat
        "mesh_special_misha_baked_underwear",// Misha underwear
        "mesh_chiyo_bra",                    // Chiyo bra
    };
    for (size_t i = 0; i < sizeof(kSpecialClothing) / sizeof(kSpecialClothing[0]); ++i)
        if (strcmp(name, kSpecialClothing[i]) == 0) return true;
    return false;
}

static void stocking_tick(void) {
    if (!api.runtime_invoke) return;
    if (!g_hide_enabled) {
        if (g_hidden_count > 0) restore_hidden_renderers();
        return;
    }
    if (!g_skinned_mesh_class) {
        g_skinned_mesh_class = find_class("UnityEngine", "SkinnedMeshRenderer");
        if (g_skinned_mesh_class && api.class_get_type && api.type_get_object) {
            const void* t = api.class_get_type(g_skinned_mesh_class);
            if (t) g_skinned_mesh_type = api.type_get_object(t);
        }
    }
    if (!g_find_all_method) {
        void* rk = find_class("UnityEngine", "Resources");
        g_find_all_method = rk ? find_method(rk, "FindObjectsOfTypeAll", 1) : nullptr;
    }
    if (!g_get_name_method) {
        void* ok = find_class("UnityEngine", "Object");
        g_get_name_method = ok ? find_method(ok, "get_name", 0) : nullptr;
    }
    if (!g_get_transform_method) {
        void* ck = find_class("UnityEngine", "Component");
        g_get_transform_method = ck ? find_method(ck, "get_transform", 0) : nullptr;
    }
    if (!g_get_parent_method) {
        void* tk = find_class("UnityEngine", "Transform");
        g_get_parent_method = tk ? find_method(tk, "get_parent", 0) : nullptr;
    }
    if (!g_set_enabled_method) {
        void* rrk = find_class("UnityEngine", "Renderer");
        g_set_enabled_method = rrk ? find_method(rrk, "set_enabled", 1) : nullptr;
    }
    if (!g_find_all_method || !g_skinned_mesh_type || !g_get_name_method ||
        !g_get_transform_method || !g_get_parent_method || !g_set_enabled_method) {
        static int missing_logs = 0;
        if (missing_logs < 2 && (g_find_all_method || g_get_name_method)) {
            missing_logs++;
            LOGI("dorm_outfit: stocking scan missing find=%p type=%p name=%p tr=%p parent=%p set=%p",
                 g_find_all_method, g_skinned_mesh_type, g_get_name_method, g_get_transform_method,
                 g_get_parent_method, g_set_enabled_method);
        }
        return;
    }
    void* exc = nullptr;
    void* args[1] = {g_skinned_mesh_type};
    void* list = api.runtime_invoke(g_find_all_method, nullptr, args, &exc);
    if (exc || !list) return;
    int n = string_array_length(list);
    if (n > 4000) n = 4000;
    void** items = string_array_items(list);
    for (int i = 0; i < n; ++i) {
        void* obj = items[i];
        if (!obj) continue;
        exc = nullptr;
        void* nm = api.runtime_invoke(g_get_name_method, obj, nullptr, &exc);
        if (exc || !nm) continue;
        char name[96];
        managed_string_ascii(nm, name, sizeof(name));
        // Build the parent chain (current renderer's transform up to root).
        char chain[512];
        chain[0] = 0;
        int used = 0;
        void* tr = api.runtime_invoke(g_get_transform_method, obj, nullptr, &exc);
        if (exc || !tr) continue;
        void* cur = tr;
        for (int depth = 0; depth < 6 && cur && !exc; ++depth) {
            void* pn = api.runtime_invoke(g_get_name_method, cur, nullptr, &exc);
            char part[96];
            managed_string_ascii(pn, part, sizeof(part));
            int plen = (int)strlen(part);
            if (used + plen + 2 < (int)sizeof(chain)) {
                if (used) { chain[used++] = '/'; chain[used] = 0; }
                memcpy(chain + used, part, (size_t)plen);
                used += plen;
                chain[used] = 0;
            }
            cur = api.runtime_invoke(g_get_parent_method, cur, nullptr, &exc);
        }
        if (diag_wanted(chain) && !diag_seen(chain)) {
            LOGI("dorm_diag: renderer=%s chain=%s", name, chain);
        }
        if (!g_hide_enabled) continue;
        if (!is_dorm_model_chain(chain)) continue;
        // Explicit clothing allowlist: keep the body skin mesh, head/hair/face
        // helpers, and any attached props or weapons under the model chain.
        if (!is_dorm_clothing_mesh(name)) continue;
        exc = nullptr;
        uint8_t enabled = 0;
        void* a[1] = {&enabled};
        api.runtime_invoke(g_set_enabled_method, obj, a, &exc);
        if (!exc) {
            remember_hidden_renderer(obj);
            if (g_stock_hide_logs < 80) {
                LOGI("dorm_outfit: hid dorm clothing renderer %s", name);
                g_stock_hide_logs++;
            }
        }
    }
}

typedef void (*RunAfterFn)(const void*);
static RunAfterFn orig_run_after_late_update = nullptr;
static void hook_run_after_late_update(const void* mi) {
    if (orig_run_after_late_update) orig_run_after_late_update(mi);
    if (g_config_dirty) {
        g_config_dirty = 0;
        stocking_tick();
    }
    g_stock_frames++;
    if (g_stock_frames % 45 == 0) stocking_tick();
}

static bool try_install_outfit_tick_hook(void) {
    if (orig_run_after_late_update) return true;
    return install_hook("Lens.Framework", "UpdateSource", "RunAfterLateUpdate", 0,
                        (void*)hook_run_after_late_update, &orig_run_after_late_update);
}

// ---------------------------------------------------------------------------
// Wait for the embedded Node server to come up before the first API request.
// ---------------------------------------------------------------------------
static volatile int g_api_wait_state = 0;
static int lu_port_open(int port);
static void lu_wait_local_api(void) {
    if (g_api_wait_state == 2) return;
    if (__sync_bool_compare_and_swap(&g_api_wait_state, 0, 1)) {
        int waited = 0;
        while (!lu_port_open(20001) && waited < 900) {
            usleep(100000);
            waited++;
            if (waited % 100 == 0) LOGI("waiting for local API (%d s)", waited / 10);
        }
        if (lu_port_open(20001)) LOGI("local API ready after ~%d ms", waited * 100);
        else LOGE("local API not ready after %d s", waited / 10);
        __sync_synchronize();
        g_api_wait_state = 2;
    } else {
        while (g_api_wait_state == 1) usleep(50000);
    }
}

// ---------------------------------------------------------------------------
// URL routing
// ---------------------------------------------------------------------------
static const char* kApiBase = "http://127.0.0.1:20001";
static const char* kEndpoints[] = {
    "/version/client/patchV1", "/version/client/getCdnV1", "/version/client/preDownloadConfV1",
    "/version/client/getAccountV1", "/version/client/cdntoken",
    "/version/client/v1_0/patch", "/version/client/v1_0/getcdn",
    "/version/client/v1_0/predownloadconf", "/version/client/v1_0/getaccount",
};

static bool eq16ascii(const uint16_t* s, const char* a, int n) {
    for (int i = 0; i < n; ++i)
        if ((uint16_t)(unsigned char)a[i] != s[i]) return false;
    return true;
}

static bool rewrite_chars(const uint16_t* s, int len, uint16_t* out, int cap, int* outlen) {
    int start;
    if (len >= 7 && eq16ascii(s, "http://", 7)) start = 7;
    else if (len >= 8 && eq16ascii(s, "https://", 8)) start = 8;
    else return false;
    int slash = -1;
    for (int i = start; i < len; ++i) {
        if (s[i] == '/') { slash = i; break; }
        if (s[i] == '?' || s[i] == '#' || s[i] == ':') return false;
    }
    if (slash < 0) return false;
    int pe = slash;
    while (pe < len && s[pe] != '?' && s[pe] != '#') ++pe;
    int path_len = pe - slash;
    bool matched = false;
    for (size_t e = 0; e < sizeof(kEndpoints) / sizeof(kEndpoints[0]); ++e) {
        int el = (int)strlen(kEndpoints[e]);
        if (el == path_len && eq16ascii(s + slash, kEndpoints[e], el)) { matched = true; break; }
    }
    if (!matched) return false;
    lu_wait_local_api();
    int base_len = (int)strlen(kApiBase);
    if (slash == base_len && eq16ascii(s, kApiBase, base_len)) return false;
    int total = base_len + (len - slash);
    if (total >= cap) return false;
    for (int i = 0; i < base_len; ++i) out[i] = (uint16_t)(unsigned char)kApiBase[i];
    for (int i = slash; i < len; ++i) out[base_len + i - slash] = s[i];
    *outlen = total;
    return true;
}

static int g_url_log_count = 0;
static void* rewrite_url(void* url, bool* changed) {
    *changed = false;
    if (!url || !api.string_length || !api.string_chars || !api.string_new_utf16) return url;
    int len = api.string_length(url);
    if (len <= 0 || len > 8192) return url;
    const uint16_t* chars = api.string_chars(url);
    if (g_url_log_count < 200) {
        char dbg[400];
        int n = len < 380 ? len : 380;
        for (int i = 0; i < n; ++i) dbg[i] = (chars[i] >= 0x20 && chars[i] < 0x7f) ? (char)chars[i] : '?';
        dbg[n] = 0;
        if (!strstr(dbg, "/announcement/") && !strstr(dbg, "/playerdata/")) {
            LOGI("URL: %s", dbg);
            g_url_log_count++;
        }
    }
    uint16_t buf[8192];
    int outlen = 0;
    if (!rewrite_chars(chars, len, buf, 8192, &outlen)) return url;
    void* s = api.string_new_utf16(buf, outlen);
    if (!s) { LOGE("string_new_utf16 failed"); return url; }
    *changed = true;
    LOGI("redirected allowlisted /version/client/ endpoint to local API");
    return s;
}

// RequestUrlByTask / RequestUrlByTaskTT2
typedef void (*ReqFn)(void*, void*, void*, void*, void*, int32_t, int32_t, void*, const void*);
static ReqFn orig_request, orig_request_tt2;
static void hook_request(void* url, void* method, void* headers, void* body, void* complete,
                         int32_t timeout, int32_t retry, void* backups, const void* mi) {
    bool changed = false;
    void* u = rewrite_url(url, &changed);
    if (orig_request) orig_request(u, method, headers, body, complete, timeout, retry, changed ? nullptr : backups, mi);
}
static void hook_request_tt2(void* url, void* method, void* headers, void* body, void* complete,
                             int32_t timeout, int32_t retry, void* backups, const void* mi) {
    bool changed = false;
    void* u = rewrite_url(url, &changed);
    if (orig_request_tt2) orig_request_tt2(u, method, headers, body, complete, timeout, retry, changed ? nullptr : backups, mi);
}

// HttpManager.GetJson
typedef void* (*GetJsonFn)(void*, void*, void*, const void*);
static GetJsonFn orig_get_json;
static void* hook_get_json(void* url, void* success, void* failure, const void* mi) {
    bool changed = false;
    void* u = rewrite_url(url, &changed);
    return orig_get_json ? orig_get_json(u, success, failure, mi) : nullptr;
}

// System.Uri..ctor(string)
typedef void (*UriCtorFn)(void*, void*, const void*);
static UriCtorFn orig_uri_ctor;
static void hook_uri_ctor(void* self, void* url, const void* mi) {
    bool changed = false;
    void* u = rewrite_url(url, &changed);
    if (orig_uri_ctor) orig_uri_ctor(self, u, mi);
}

// UnityEngine.Networking.UnityWebRequest.InternalSetUrl(string)
typedef void (*UnityUrlFn)(void*, void*, const void*);
static UnityUrlFn orig_unity_url;
static void hook_unity_url(void* self, void* url, const void* mi) {
    bool changed = false;
    void* u = rewrite_url(url, &changed);
    if (orig_unity_url) orig_unity_url(self, u, mi);
}

// ---------------------------------------------------------------------------
// constant getters
// ---------------------------------------------------------------------------
static uint8_t hook_false_info_sdk(const void*) { return 0; }
static uint8_t hook_false_app_sdk(const void*) { return 0; }
static uint8_t hook_false_info_tls(const void*) { return 0; }
static uint8_t hook_false_info_kcp(const void*) { return 0; }
static uint8_t hook_false_net_kcp(const void*) { return 0; }
static uint8_t hook_false_net_ssl(const void*) { return 0; }
static void* hook_empty_log_url(const void*) {
    return api.string_new_utf16((const uint16_t*)"", 0);
}
static void* dummy_info_sdk, *dummy_app_sdk, *dummy_info_tls, *dummy_info_kcp, *dummy_net_kcp, *dummy_net_ssl,
    *dummy_log1, *dummy_log2;

// ---------------------------------------------------------------------------
// local SDK adapter (port of tools/shell/local_sdk.h)
// ---------------------------------------------------------------------------
enum {
    LOCAL_STRATEGY = 0, LOCAL_DATA, LOCAL_INIT_DATA, LOCAL_LOGIN_DATA, LOCAL_USER, LOCAL_TYPE_COUNT
};
static const char* kLocalTypeNames[LOCAL_TYPE_COUNT] = {
    "MJSDKStrategy", "MJSDKData", "MJSDKInitData", "MJSDKLoginData", "MJSDKUserInfo"
};
static void* g_local_classes[LOCAL_TYPE_COUNT];
static const void* g_ctors[LOCAL_TYPE_COUNT];
static void* g_handler_class;
static void* g_field_handler;      // MJSDKStrategy.m_Handler
static void* g_field_userinfo;     // MJSDKLoginData.userInfo
static void* g_field_openid;       // MJSDKUserInfo.openId
static int32_t g_login_event = -1, g_init_event = -1, g_begin_event = -1, g_logout_event = -1;
static int g_local_sdk_enabled = 0;
static int g_local_sdk_failed = 0;

static int32_t enum_literal(void* enum_klass, const char* name) {
    if (!enum_klass || !api.class_get_field_from_name || !api.field_static_get_value) return -1;
    void* f = api.class_get_field_from_name(enum_klass, name);
    if (!f) return -1;
    int32_t v = -1;
    api.field_static_get_value(f, &v);
    return v;
}

static bool is_local_strategy(void* self) {
    return g_local_sdk_enabled && self && api.object_get_class && api.object_get_class(self) == g_local_classes[LOCAL_STRATEGY];
}

static void set_ref_field(void* obj, void* field, void* value) {
    if (!obj || !field) return;
    size_t off = api.field_get_offset(field);
    void* slot = (char*)obj + off;
    if (api.gc_wbarrier_set_field) api.gc_wbarrier_set_field(obj, (void**)slot, value);
    else *(void**)slot = value;
}

static void* local_new(int type, uint32_t* root) {
    *root = 0;
    void* klass = g_local_classes[type];
    if (!klass) return nullptr;
    if (api.runtime_class_init) api.runtime_class_init(klass);
    void* obj = api.object_new(klass);
    if (!obj) return nullptr;
    uint32_t h = api.gchandle_new ? api.gchandle_new(obj, false) : 0;
    void* exc = nullptr;
    if (api.runtime_invoke && g_ctors[type]) api.runtime_invoke(g_ctors[type], obj, nullptr, &exc);
    obj = h ? api.gchandle_get_target(h) : obj;
    if (exc || !obj || (g_local_classes[type] && api.object_get_class && api.object_get_class(obj) != g_local_classes[type])) {
        if (h && api.gchandle_free) api.gchandle_free(h);
        return nullptr;
    }
    *root = h;
    return obj;
}

static void* get_handler(void* self) {
    void* handler = nullptr;
    if (g_field_handler && api.field_get_value) api.field_get_value(self, g_field_handler, &handler);
    return handler;
}

typedef void (*TriggerFn)(void*, int32_t, void*, const void*);
static TriggerFn orig_trigger;
static const void* g_trigger_method = nullptr;
static const void* g_register_method = nullptr;
typedef void (*RegisterFn)(void*, int32_t, void*, uint8_t, const void*);
static RegisterFn orig_register;
typedef void (*InitializeFn)(void*, void*, void*, const void*);
static InitializeFn orig_initialize;
typedef void (*SdkInitFn)(void*, void*, const void*);
static SdkInitFn orig_sdk_init;
typedef void (*SdkLoginFn)(void*, void*, void*, const void*);
static SdkLoginFn orig_sdk_login, orig_sdk_logout;
typedef void* (*SdkGetFn)(void*, int32_t, void*, const void*);
static SdkGetFn orig_sdk_get;
typedef uint8_t (*SdkSetFn)(void*, int32_t, void*, const void*);
static SdkSetFn orig_sdk_set;

static void fill_user_identity(void* user) {
    if (!user || !g_field_openid || !api.string_new_utf16) return;
    void* s = api.string_new_utf16((const uint16_t*)L"luruka-local-0001", 17);
    if (!s) return;
    set_ref_field(user, g_field_openid, s);
}

static void fill_login_identity(void* data) {
    if (!data || !g_field_userinfo || !api.field_get_value) return;
    void* user = nullptr;
    api.field_get_value(data, g_field_userinfo, &user);
    if (user) fill_user_identity(user);
}

static void hook_trigger(void* self, int32_t type, void* data, const void* mi) {
    // If this is a login callback with success code, force our local identity.
    if (data && type == g_login_event && g_field_userinfo && api.field_get_value) {
        void* user = nullptr;
        api.field_get_value(data, g_field_userinfo, &user);
        if (user) fill_user_identity(user);
    }
    if (orig_trigger) orig_trigger(self, type, data, mi);
}

static void local_register(void* self, int32_t event, void* callback) {
    if (callback && orig_register)
        orig_register(self, event, callback, (uint8_t)1, g_register_method);
}

static void local_emit(void* self, int32_t event, int type) {
    uint32_t root = 0;
    void* data = local_new(type, &root);
    if (!data) { LOGE("local_sdk: failed to create %s", kLocalTypeNames[type]); return; }
    void* handler = get_handler(self);
    if (handler) {
        if (orig_trigger) orig_trigger(handler, event, data, g_trigger_method);
        else LOGI("local_sdk: trigger original missing");
    } else LOGI("local_sdk: no handler for event %d", event);
    if (root && api.gchandle_free) api.gchandle_free(root);
}

static void hook_sdk_initialize(void* self, void* go, void* handler, const void* mi) {
    if (is_local_strategy(self)) {
        if (handler && g_field_handler) set_ref_field(self, g_field_handler, handler);
        LOGI("local_sdk: Initialize handler stored");
        return;
    }
    if (orig_initialize) orig_initialize(self, go, handler, mi);
}

static void hook_sdk_init(void* self, void* callback, const void* mi) {
    if (is_local_strategy(self)) {
        local_register(self, g_init_event, callback);
        LOGI("local_sdk: Init event");
        local_emit(self, g_init_event, LOCAL_INIT_DATA);
        return;
    }
    if (orig_sdk_init) orig_sdk_init(self, callback, mi);
}

static void hook_sdk_login(void* self, void* param, void* callback, const void* mi) {
    if (is_local_strategy(self)) {
        local_emit(self, g_begin_event, LOCAL_DATA);
        local_register(self, g_login_event, callback);
        uint32_t data_root = 0, user_root = 0;
        void* data = local_new(LOCAL_LOGIN_DATA, &data_root);
        void* user = local_new(LOCAL_USER, &user_root);
        if (data && user) {
            if (g_field_userinfo) set_ref_field(data, g_field_userinfo, user);
            fill_user_identity(user);
            void* handler = get_handler(self);
            if (handler && orig_trigger) orig_trigger(handler, g_login_event, data, g_trigger_method);
            LOGI("local_sdk: Login event dispatched");
        } else LOGE("local_sdk: failed to build login data");
        if (user_root && api.gchandle_free) api.gchandle_free(user_root);
        if (data_root && api.gchandle_free) api.gchandle_free(data_root);
        return;
    }
    if (orig_sdk_login) orig_sdk_login(self, param, callback, mi);
}

static void hook_sdk_logout(void* self, void* param, void* callback, const void* mi) {
    if (is_local_strategy(self)) {
        local_register(self, g_logout_event, callback);
        local_emit(self, g_logout_event, LOCAL_DATA);
        return;
    }
    if (orig_sdk_logout) orig_sdk_logout(self, param, callback, mi);
}

static void* hook_sdk_get_data(void* self, int32_t type, void* args, const void* mi) {
    if (is_local_strategy(self)) {
        return api.string_new_utf16((const uint16_t*)"", 0);
    }
    return orig_sdk_get ? orig_sdk_get(self, type, args, mi) : nullptr;
}

static uint8_t hook_sdk_set_data(void* self, int32_t type, void* args, const void* mi) {
    if (is_local_strategy(self)) return 0;
    return orig_sdk_set ? orig_sdk_set(self, type, args, mi) : 0;
}

typedef void* (*FactoryFn)(int32_t, uint8_t, uint8_t, const void*);
static FactoryFn orig_factory, orig_region_factory;
static void* hook_sdk_factory(int32_t platform, uint8_t enable_sdk, uint8_t enable_virtual, const void* mi) {
    if (enable_sdk || !g_local_sdk_enabled) {
        return orig_factory ? orig_factory(platform, enable_sdk, enable_virtual, mi) : nullptr;
    }
    uint32_t root = 0;
    void* obj = local_new(LOCAL_STRATEGY, &root);
    if (root && api.gchandle_free) api.gchandle_free(root);
    LOGI("local_sdk: created local strategy");
    return obj;
}

typedef void* (*RegionFactoryFn)(void*, int32_t, uint8_t, uint8_t, const void*);
static RegionFactoryFn orig_region;
static void* hook_sdk_region_factory(void* factory, int32_t platform, uint8_t enable_sdk, uint8_t enable_virtual, const void* mi) {
    if (enable_sdk || !g_local_sdk_enabled) {
        return orig_region ? orig_region(factory, platform, enable_sdk, enable_virtual, mi) : nullptr;
    }
    uint32_t root = 0;
    void* obj = local_new(LOCAL_STRATEGY, &root);
    if (root && api.gchandle_free) api.gchandle_free(root);
    LOGI("local_sdk: created local strategy (region factory)");
    return obj;
}

typedef void* (*UserInfoFn)(const void*);
static UserInfoFn orig_user_info;
static void* hook_manager_userinfo(const void* mi) {
    void* user = orig_user_info ? orig_user_info(mi) : nullptr;
    if (user) fill_user_identity(user);
    return user;
}

static void try_init_local_sdk(void) {
    if (g_local_sdk_enabled || g_local_sdk_failed) return;
    void* handler_klass = find_class("MJUnionSDK", "MJSDKHandler");
    if (!handler_klass) return; // assemblies may still be loading
    if (find_class("MJUnionSDK", "EditorStrategy")) {
        LOGI("local_sdk: EditorStrategy present; keeping original SDK");
        g_local_sdk_failed = 1;
        return;
    }
    for (int i = 0; i < LOCAL_TYPE_COUNT; ++i) {
        g_local_classes[i] = find_class("MJUnionSDK", kLocalTypeNames[i]);
        if (!g_local_classes[i]) { LOGI("local_sdk: missing class %s", kLocalTypeNames[i]); return; }
        g_ctors[i] = find_method(g_local_classes[i], ".ctor", 0);
        if (!g_ctors[i]) { LOGI("local_sdk: missing ctor %s", kLocalTypeNames[i]); return; }
    }
    g_handler_class = handler_klass;
    g_field_handler = api.class_get_field_from_name(g_local_classes[LOCAL_STRATEGY], "m_Handler");
    g_field_userinfo = api.class_get_field_from_name(g_local_classes[LOCAL_LOGIN_DATA], "userInfo");
    g_field_openid = api.class_get_field_from_name(g_local_classes[LOCAL_USER], "openId");
    if (!g_field_handler || !g_field_userinfo || !g_field_openid) {
        LOGE("local_sdk: field mismatch handler=%p userinfo=%p openid=%p", g_field_handler, g_field_userinfo, g_field_openid);
        g_local_sdk_failed = 1;
        return;
    }
    void* enum_klass = find_class("MJUnionSDK", "EMJSDKType");
    g_init_event = enum_literal(enum_klass, "Init");
    g_begin_event = enum_literal(enum_klass, "BeginLogin");
    g_logout_event = enum_literal(enum_klass, "Logout");
    g_login_event = enum_literal(enum_klass, "Login");
    if (g_init_event < 0 || g_begin_event < 0 || g_logout_event < 0 || g_login_event < 0) {
        LOGE("local_sdk: enum mismatch %d %d %d %d", g_init_event, g_begin_event, g_logout_event, g_login_event);
        g_local_sdk_failed = 1;
        return;
    }
    if (!api.runtime_invoke || !api.object_new || !api.gchandle_new) {
        LOGE("local_sdk: missing runtime invoke/new/gchandle");
        g_local_sdk_failed = 1;
        return;
    }
    g_local_sdk_enabled = 1;
    LOGI("local_sdk: enabled (events login=%d init=%d begin=%d logout=%d)", g_login_event, g_init_event, g_begin_event, g_logout_event);
}

// ---------------------------------------------------------------------------
// install loop
// ---------------------------------------------------------------------------
static void* (*orig_il2cpp_init)(const char*) = nullptr;
static volatile int g_il2cpp_init_done = 0;
static void* hook_il2cpp_init(const char* name) {
    void* r = orig_il2cpp_init ? orig_il2cpp_init(name) : nullptr;
    g_il2cpp_init_done = 1;
    LOGI("il2cpp_init returned %p", r);
    return r;
}

static volatile int g_installed_count = 0;

// ---------------------------------------------------------------------------
// anti-blur (global camera fade, layer==9 -> 1.0) — default enabled
// Target: libil2cpp.so + 0xdfaa624, signature (void* self, float value,
// int layer, void* method).  Port of FJ-Glass "反虚化".
// ---------------------------------------------------------------------------
#define CAMERA_FADE_RVA 0xdfaa624ULL
static const unsigned char kCameraFingerprint[32] = {
    0xff,0x83,0x02,0xd1,0xe8,0x3b,0x00,0xfd,0xfe,0x3f,0x00,0xf9,0xf6,0x57,0x08,0xa9,
    0xf4,0x4f,0x09,0xa9,0x35,0x3f,0x07,0x90,0x16,0xcb,0x06,0xb0,0xa8,0x3e,0x5b,0x39
};
typedef int (*CameraFadeFn)(void*, float, int, void*);
static CameraFadeFn orig_camera_fade = nullptr;
static int g_camera_hook_state = 0;
static int g_camera_fade_logs = 0;
static volatile int g_camera_fade_enabled = 1;
static int camera_fade_replacement(void* self, float value, int layer, void* method) {
    // Lazy install of the dorm outfit tick hook. Wait until the game is clearly
    // rendering so UpdateSource is already initialized by its own main thread.
    static unsigned int cam_calls = 0;
    if ((++cam_calls % 300u) == 0u) {
        if (!orig_run_after_late_update) try_install_outfit_tick_hook();
        if (g_mountfix_state == 0) try_install_mountfix();
    }
    if (g_camera_fade_enabled && layer == 9) {
        if (value < 1.0f && g_camera_fade_logs < 12) {
            LOGI("camera_fade: layer=9 value=%f -> 1.0", (double)value);
            g_camera_fade_logs++;
        }
        value = 1.0f;
    }
    return orig_camera_fade ? orig_camera_fade(self, value, layer, method) : 0;
}
static void try_install_camera_fade(void) {
    if (g_camera_hook_state != 0) return;
    if (!g_il2cpp_base) return;
    void* target = (void*)(g_il2cpp_base + CAMERA_FADE_RVA);
    if (memcmp(target, kCameraFingerprint, sizeof(kCameraFingerprint)) != 0) {
        g_camera_hook_state = -1;
        LOGE("camera_fade fingerprint mismatch at %p (libil2cpp base=%p)", target, (void*)g_il2cpp_base);
        return;
    }
    void* tramp = nullptr;
    void* handle = shadowhook_hook_func_addr(target, (void*)camera_fade_replacement, &tramp);
    if (handle && tramp) {
        memcpy(&orig_camera_fade, &tramp, sizeof(orig_camera_fade));
        g_camera_hook_state = 1;
        LOGI("camera_fade hook installed at %p (layer 9 -> 1.0)", target);
    } else {
        g_camera_hook_state = -1;
        LOGE("camera_fade hook failed errno=%d target=%p", shadowhook_get_errno(), target);
    }
}


// ---------------------------------------------------------------------------
// login path: skip the server-selection view and use the launch response's
// releaseServer (our local LurukaPS server) directly, like a regular user.
// ---------------------------------------------------------------------------
typedef uint8_t (*BoolMethodFn)(const void*);
static BoolMethodFn orig_is_white_user = nullptr;
static BoolMethodFn orig_is_show_all_users = nullptr;
static int g_login_flag_logs = 0;
static uint8_t hook_is_white_user(const void* mi) {
    uint8_t orig = orig_is_white_user ? orig_is_white_user(mi) : 0;
    if (g_login_flag_logs < 6) {
        LOGI("IsWhiteUser orig=%u -> 0 (force normal login path)", (unsigned)orig);
        g_login_flag_logs++;
    }
    return 0;
}
static uint8_t hook_is_show_all_users(const void* mi) {
    uint8_t orig = orig_is_show_all_users ? orig_is_show_all_users(mi) : 0;
    if (g_login_flag_logs < 12) {
        LOGI("IsShowAllServerUser orig=%u -> 0 (force normal login path)", (unsigned)orig);
        g_login_flag_logs++;
    }
    return 0;
}
static void try_install_login_path_hooks(void) {
    static bool done = false;
    if (done) return;
    bool all = true;
    all &= install_hook("Azur.VersionCheck", "VersionCheckHelper", "IsWhiteUser", 0,
                        (void*)hook_is_white_user, &orig_is_white_user);
    all &= install_hook("Azur.VersionCheck", "VersionCheckHelper", "IsShowAllServerUser", 0,
                        (void*)hook_is_show_all_users, &orig_is_show_all_users);
    if (all) {
        done = true;
        g_installed_count++;
        LOGI("login path hooks installed: skip select-server view (use releaseServer)");
    }
}


static void try_install_all(void) {
    try_install_camera_fade();
    try_install_login_path_hooks();
    // Dorm clothing test: keep world models default; only hide clothing in dorm.
    // try_install_dorm_outfit_hook();
    // Do NOT resolve Lens.Framework.UpdateSource from this watcher thread:
    // during FsmClearPackageCache -> FsmInitGameDll the game is initializing
    // il2cpp classes on its main thread; a concurrent class_get_method_from_name
    // from here aborts libil2cpp. The hook is installed lazily from the camera
    // render hook instead (after the game is rendering safely).
    static bool done_const = false, done_urls = false, done_extra = false;
    if (!done_const) {
        bool all = true;
        all &= install_hook("Lens.Framework.Managers", "InfoManager", "get_EnableSdk", 0, (void*)hook_false_info_sdk, &dummy_info_sdk);
        all &= install_hook("Lens.Framework.Managers", "AppConfigManager", "get_IsEnableSDK", 0, (void*)hook_false_app_sdk, &dummy_app_sdk);
        all &= install_hook("Lens.Framework.Managers", "InfoManager", "get_EnableTLS", 0, (void*)hook_false_info_tls, &dummy_info_tls);
        all &= install_hook("Lens.Framework.Managers", "InfoManager", "get_EnableKcp", 0, (void*)hook_false_info_kcp, &dummy_info_kcp);
        all &= install_hook("Azur.Gameplay.Core.Net", "NetManager", "get_EnableKcp", 0, (void*)hook_false_net_kcp, &dummy_net_kcp);
        all &= install_hook("Azur.Gameplay.Core.Net", "NetManager", "get_EnableSsl", 0, (void*)hook_false_net_ssl, &dummy_net_ssl);
        all &= install_hook("Lens.Framework.Managers", "InfoManager", "get_LogUrl", 0, (void*)hook_empty_log_url, &dummy_log1);
        all &= install_hook("Lens.Framework.Managers", "AppConfigManager", "get_LogUrl", 0, (void*)hook_empty_log_url, &dummy_log2);
        if (all) { done_const = true; g_installed_count++; LOGI("constant/flag hooks installed"); }
    }
    if (!done_urls) {
        bool all = true;
        all &= install_hook("Azur.Gameplay.Core.Net", "NetSupport", "RequestUrlByTask", 8, (void*)hook_request, &orig_request);
        all &= install_hook("Azur.Gameplay.Core.Net", "NetSupport", "RequestUrlByTaskTT2", 8, (void*)hook_request_tt2, &orig_request_tt2);
        all &= install_hook("Lens.Framework.Managers", "HttpManager", "GetJson", 3, (void*)hook_get_json, &orig_get_json);
        all &= install_hook("System", "Uri", ".ctor", 1, (void*)hook_uri_ctor, &orig_uri_ctor);
        all &= install_hook("UnityEngine.Networking", "UnityWebRequest", "InternalSetUrl", 1, (void*)hook_unity_url, &orig_unity_url);
        if (all) { done_urls = true; g_installed_count++; LOGI("URL routing hooks installed"); }
    }
    if (!done_extra) {
        try_init_local_sdk();
        bool all = true;
        all &= install_hook("MJUnionSDK", "MJSDKHandler", "Trigger", 2, (void*)hook_trigger, &orig_trigger);
        if (!orig_register) {
            void* rk = find_class("MJUnionSDK", "MJSDKStrategy");
            const void* rm = rk ? find_method(rk, "RegisterEvent", 3) : nullptr;
            void* rc = method_code_ptr(rm, nullptr);
            if (rc) { memcpy(&orig_register, &rc, sizeof(void*)); g_register_method = rm; LOGI("captured RegisterEvent at %p", rc); }
        }
        if (!g_trigger_method) {
            void* hk = find_class("MJUnionSDK", "MJSDKHandler");
            const void* tm = hk ? find_method(hk, "Trigger", 2) : nullptr;
            if (tm) g_trigger_method = tm;
        }
        if (all) all &= install_hook("MJUnionSDK", "SDKStrategyFactory", "Create", 3, (void*)hook_sdk_factory, &orig_factory);
        if (all) all &= install_hook("MJUnionSDK", "ChinaSDKFactory", "CreateStrategy", 3, (void*)hook_sdk_region_factory, &orig_region);
        if (g_local_sdk_enabled) {
            all &= install_hook("MJUnionSDK", "MJSDKStrategy", "Initialize", 2, (void*)hook_sdk_initialize, &orig_initialize);
            all &= install_hook("MJUnionSDK", "MJSDKStrategy", "SDKInit", 1, (void*)hook_sdk_init, &orig_sdk_init);
            all &= install_hook("MJUnionSDK", "MJSDKStrategy", "Login", 2, (void*)hook_sdk_login, &orig_sdk_login);
            all &= install_hook("MJUnionSDK", "MJSDKStrategy", "Logout", 2, (void*)hook_sdk_logout, &orig_sdk_logout);
            all &= install_hook("MJUnionSDK", "MJSDKStrategy", "GetSDKData", 2, (void*)hook_sdk_get_data, &orig_sdk_get);
            all &= install_hook("MJUnionSDK", "MJSDKStrategy", "SetSDKData", 2, (void*)hook_sdk_set_data, &orig_sdk_set);
            all &= install_hook("MJUnionSDK", "MJSDKManager", "get_userInfo", 0, (void*)hook_manager_userinfo, &orig_user_info);
        }
        if (all) {
            done_extra = true;
            g_installed_count++;
            LOGI("SDK hooks installed (local_sdk=%d)", g_local_sdk_enabled);
        }
    }
}

// ---------------------------------------------------------------------------
// Native-only Java fix (no LSPosed): prepend a small dex that contains the
// patched UnityAdapter (null Context -> UnityPlayer.currentActivity) as the
// first dex element of the game's PathClassLoader.
// ---------------------------------------------------------------------------
static const char* LU_UNITY_PATCH_DEX =
    "/data/user/0/com.manjuu.promilia/files/lurukaps/unityadapter_patch.dex";
static const char* LU_UNITY_PATCH_OPT =
    "/data/user/0/com.manjuu.promilia/files/lurukaps/dex_patch_opt";
static volatile int g_unity_patch_done = 0;
static pthread_mutex_t g_unity_patch_mu = PTHREAD_MUTEX_INITIALIZER;
static JavaVM* g_lu_jvm = NULL;

typedef jint (*LuJniGetVms)(JavaVM**, jsize, jsize*);

static int lu_jni_exc(JNIEnv* env, const char* where) {
    if (env->ExceptionCheck()) {
        env->ExceptionDescribe();
        env->ExceptionClear();
        LOGE("unity patch: JNI exception at %s", where);
        return 1;
    }
    return 0;
}

static int lu_is_path_classloader(JNIEnv* env, jobject cl) {
    if (!cl) return 0;
    jclass cls = env->GetObjectClass(cl);
    jclass classCls = env->FindClass("java/lang/Class");
    if (!cls || !classCls) return 0;
    jmethodID getName = env->GetMethodID(classCls, "getName", "()Ljava/lang/String;");
    if (!getName || lu_jni_exc(env, "Class.getName id")) return 0;
    jstring jname = (jstring)env->CallObjectMethod(cls, getName);
    if (lu_jni_exc(env, "Class.getName call")) return 0;
    char buf[160] = {0};
    if (jname) {
        const char* p = env->GetStringUTFChars(jname, NULL);
        if (p) {
            snprintf(buf, sizeof(buf), "%s", p);
            env->ReleaseStringUTFChars(jname, p);
        }
    }
    LOGI("unity patch: candidate classloader=%s", buf);
    return strstr(buf, "PathClassLoader") != NULL;
}

static jobject lu_get_app_classloader(JNIEnv* env) {
    jclass ath = env->FindClass("android/app/ActivityThread");
    if (!ath || lu_jni_exc(env, "FindClass ActivityThread")) return NULL;
    jmethodID cur = env->GetStaticMethodID(ath, "currentActivityThread",
                                           "()Landroid/app/ActivityThread;");
    if (!cur || lu_jni_exc(env, "currentActivityThread id")) return NULL;
    jobject th = env->CallStaticObjectMethod(ath, cur);
    if (!th || lu_jni_exc(env, "currentActivityThread call")) return NULL;
    jmethodID ga = env->GetMethodID(ath, "getApplication",
                                    "()Landroid/app/Application;");
    if (!ga || lu_jni_exc(env, "getApplication id")) return NULL;
    jobject app = env->CallObjectMethod(th, ga);
    if (lu_jni_exc(env, "getApplication call")) return NULL;
    if (!app) return NULL;
    jclass ctxCls = env->FindClass("android/content/Context");
    jmethodID gcl = ctxCls ? env->GetMethodID(ctxCls, "getClassLoader",
                                              "()Ljava/lang/ClassLoader;") : NULL;
    if (!gcl || lu_jni_exc(env, "Context.getClassLoader id")) return NULL;
    jobject cl = env->CallObjectMethod(app, gcl);
    if (lu_jni_exc(env, "Context.getClassLoader call")) return NULL;
    if (cl) LOGI("unity patch: classloader from Application");
    return cl;
}

static int lu_unity_already_loaded(JNIEnv* env, jobject cl) {
    jclass clCls = env->FindClass("java/lang/ClassLoader");
    if (!clCls) return -1;
    jmethodID m = env->GetMethodID(clCls, "findLoadedClass",
                                   "(Ljava/lang/String;)Ljava/lang/Class;");
    if (!m) { lu_jni_exc(env, "findLoadedClass id"); return -1; }
    jstring name = env->NewStringUTF("com.manjuu.unionsdk.engine.unity.UnityAdapter");
    if (!name) return -1;
    jobject c = env->CallObjectMethod(cl, m, name);
    if (lu_jni_exc(env, "findLoadedClass call")) return -1;
    return c ? 1 : 0;
}

static int lu_try_install_unity_patch(void) {
    pthread_mutex_lock(&g_unity_patch_mu);
    if (g_unity_patch_done) {
        pthread_mutex_unlock(&g_unity_patch_mu);
        return 1;
    }
    int ok = 0;
    JNIEnv* env = NULL;
    JavaVM* vm = NULL;
    JavaVM* vms[1] = {NULL};
    jsize nvm = 0;
    int attached = 0;
    jobject cl = NULL, dexLoader = NULL, appPl = NULL, appElems = NULL, ourElem = NULL;
    jstring jdex = NULL, jopt = NULL;
    jobjectArray newElems = NULL;
    void* art = NULL;
    LuJniGetVms getvms = NULL;
    jclass dexCls = NULL, baseDexCls = NULL, dplCls = NULL, elemCls = NULL;
    jmethodID dexCtor = NULL;
    jfieldID fPathList = NULL, fDexElements = NULL;
    jobject ourPl = NULL, ourElems = NULL;
    jsize appLen = 0, i = 0;
    jobject e = NULL;
    jint er = 0;
    int pushed = 0;

    if (access(LU_UNITY_PATCH_DEX, R_OK) != 0) {
        LOGE("unity patch: dex missing at %s (%s)", LU_UNITY_PATCH_DEX, strerror(errno));
        goto done;
    }
    if (!g_lu_jvm) {
        art = dlopen("libart.so", RTLD_NOW);
        if (!art) art = dlopen("/apex/com.android.art/lib64/libart.so", RTLD_NOW);
        if (!art) art = dlopen("/apex/com.android.runtime/lib64/libart.so", RTLD_NOW);
        if (!art) LOGE("unity patch: dlopen libart failed: %s", dlerror());
        getvms = art ? (LuJniGetVms)dlsym(art, "JNI_GetCreatedJavaVMs") : NULL;
        if (!getvms) getvms = (LuJniGetVms)dlsym(RTLD_DEFAULT, "JNI_GetCreatedJavaVMs");
        if (getvms && getvms(vms, 1, &nvm) == 0 && nvm >= 1 && vms[0]) g_lu_jvm = vms[0];
    }
    vm = g_lu_jvm;
    if (!vm) {
        LOGE("unity patch: JavaVM not available yet");
        goto done;
    }
    er = vm->GetEnv((void**)&env, JNI_VERSION_1_6);
    if (er == JNI_EDETACHED) {
        if (vm->AttachCurrentThread(&env, NULL) != JNI_OK) {
            LOGE("unity patch: AttachCurrentThread failed");
            goto done;
        }
        attached = 1;
    } else if (er != JNI_OK || !env) {
        LOGE("unity patch: GetEnv failed %d", er);
        goto done;
    }
    if (env->PushLocalFrame(64) == 0) pushed = 1;
    cl = lu_get_app_classloader(env);
    if (!cl || !lu_is_path_classloader(env, cl)) {
        LOGE("unity patch: app PathClassLoader not ready yet (cl=%p)", cl);
        goto done;
    }
    LOGI("unity patch: UnityAdapter already loaded=%d", lu_unity_already_loaded(env, cl));
    mkdir(LU_UNITY_PATCH_OPT, 0700);
    dexCls = env->FindClass("dalvik/system/DexClassLoader");
    dexCtor = dexCls ? env->GetMethodID(dexCls, "<init>",
            "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/ClassLoader;)V") : NULL;
    if (!dexCls || !dexCtor || lu_jni_exc(env, "DexClassLoader ctor id")) {
        LOGE("unity patch: DexClassLoader unavailable");
        goto done;
    }
    jdex = env->NewStringUTF(LU_UNITY_PATCH_DEX);
    jopt = env->NewStringUTF(LU_UNITY_PATCH_OPT);
    dexLoader = env->NewObject(dexCls, dexCtor, jdex, jopt, NULL, cl);
    if (!dexLoader || lu_jni_exc(env, "DexClassLoader create")) {
        LOGE("unity patch: DexClassLoader create failed");
        goto done;
    }
    baseDexCls = env->FindClass("dalvik/system/BaseDexClassLoader");
    dplCls = env->FindClass("dalvik/system/DexPathList");
    fPathList = baseDexCls ? env->GetFieldID(baseDexCls, "pathList",
            "Ldalvik/system/DexPathList;") : NULL;
    fDexElements = dplCls ? env->GetFieldID(dplCls, "dexElements",
            "[Ldalvik/system/DexPathList$Element;") : NULL;
    if (!fPathList || !fDexElements || lu_jni_exc(env, "dex fields")) {
        LOGE("unity patch: dexElements fields unavailable");
        goto done;
    }
    ourPl = env->GetObjectField(dexLoader, fPathList);
    ourElems = ourPl ? env->GetObjectField(ourPl, fDexElements) : NULL;
    if (!ourElems || env->GetArrayLength((jarray)ourElems) < 1) {
        LOGE("unity patch: our dex element missing");
        goto done;
    }
    ourElem = env->GetObjectArrayElement((jobjectArray)ourElems, 0);
    appPl = env->GetObjectField(cl, fPathList);
    appElems = appPl ? env->GetObjectField(appPl, fDexElements) : NULL;
    if (!appElems) {
        LOGE("unity patch: app dexElements missing");
        goto done;
    }
    appLen = env->GetArrayLength((jarray)appElems);
    elemCls = env->FindClass("dalvik/system/DexPathList$Element");
    if (!elemCls || lu_jni_exc(env, "Element class")) goto done;
    newElems = env->NewObjectArray(appLen + 1, elemCls, ourElem);
    if (!newElems || lu_jni_exc(env, "NewObjectArray")) goto done;
    for (i = 0; i < appLen; i++) {
        e = env->GetObjectArrayElement((jobjectArray)appElems, i);
        env->SetObjectArrayElement(newElems, i + 1, e);
        if (e) env->DeleteLocalRef(e);
        e = NULL;
    }
    if (lu_jni_exc(env, "array copy")) goto done;
    env->SetObjectField(appPl, fDexElements, (jobject)newElems);
    if (lu_jni_exc(env, "SetObjectField dexElements")) goto done;
    LOGI("unity patch: injected patched UnityAdapter dex at front of app classloader (old=%d)", (int)appLen);
    g_unity_patch_done = 1;
    ok = 1;

done:
    if (pushed && env) env->PopLocalFrame(NULL);
    if (attached && vm) vm->DetachCurrentThread();
    pthread_mutex_unlock(&g_unity_patch_mu);
    return ok;
}

extern "C" __attribute__((visibility("default"))) void lu_on_jni_load(JavaVM* vm) {
    LOGI("lu_on_jni_load vm=%p", (void*)vm);
    if (vm) g_lu_jvm = vm;
    lu_try_install_unity_patch();
}

static void* watch_thread(void* arg) {
    (void)arg;
    LOGI("watcher thread started");
    for (int i = 0; i < 200 && !g_unity_patch_done; ++i) {
        if (lu_try_install_unity_patch()) break;
        usleep(50 * 1000);
    }
    if (!g_unity_patch_done) LOGE("unity patch: not injected; continuing without Java patch");
    for (int i = 0; i < 600 && !maps_has("libil2cpp.so"); ++i) usleep(200 * 1000);
    if (!maps_has("libil2cpp.so")) { LOGE("libil2cpp.so not loaded, giving up"); return nullptr; }
    // The protector restores dynsym names in memory a short time after mapping.
    int resolved = 0;
    for (int i = 0; i < 1200; ++i) {
        if (resolve_api_from_memory(i == 0) && api.domain_get && api.class_from_name && api.string_new_utf16) {
            resolved = 1;
            break;
        }
        memset(&api, 0, sizeof(api));
        usleep(100 * 1000);
    }
    if (!resolved) {
        LOGE("il2cpp API unavailable after retries");
        return nullptr;
    }
    LOGI("il2cpp API resolved from memory; domain_get=%p class_from_name=%p string_new_utf16=%p",
         (void*)api.domain_get, (void*)api.class_from_name, (void*)api.string_new_utf16);
    if (shadowhook_init(SHADOWHOOK_MODE_UNIQUE, false) != 0) {
        LOGE("shadowhook_init failed errno=%d", shadowhook_get_errno());
        return nullptr;
    }
    if (api.init_fn) {
        void* tramp = nullptr;
        void* h = shadowhook_hook_func_addr((void*)api.init_fn, (void*)hook_il2cpp_init, &tramp);
        if (h && tramp) {
            memcpy(&orig_il2cpp_init, &tramp, sizeof(void*));
            LOGI("hooked il2cpp_init at %p", api.init_fn);
        } else LOGE("il2cpp_init hook failed errno=%d", shadowhook_get_errno());
    } else LOGI("il2cpp_init symbol missing");
    // Never call il2cpp_domain_get() before runtime init: it lazily creates a domain.
    for (int i = 0; i < 150 && !g_il2cpp_init_done; ++i) usleep(100 * 1000);
    if (!g_il2cpp_init_done) LOGI("il2cpp_init not observed after 15s; probing domain");
    int domain_ok = 0;
    for (int i = 0; i < 600; ++i) {
        if (g_il2cpp_init_done && api.domain_get && api.domain_get()) { domain_ok = 1; break; }
        usleep(100 * 1000);
    }
    if (!domain_ok && api.domain_get && api.domain_get()) domain_ok = 1;
    if (!domain_ok) { LOGE("il2cpp domain not ready"); return nullptr; }
    LOGI("il2cpp runtime ready");
    LOGI("il2cpp domain ready, starting install loop");
    for (int round = 0; round < 1200; ++round) {
        try_install_all();
        if (round == 10 || (round % 100) == 0)
            LOGI("install round %d installed=%d local_sdk=%d", round, g_installed_count, g_local_sdk_enabled);
        usleep(100 * 1000);
    }
    LOGI("install loop finished installed=%d local_sdk=%d", g_installed_count, g_local_sdk_enabled);
    return nullptr;
}

extern "C" JNIEXPORT void JNICALL
Java_com_lurukaps_Hook_nativeSetConfig(JNIEnv* env, jclass clazz, jboolean anti_blur, jboolean dorm_hide) {
    (void)env; (void)clazz;
    g_camera_fade_enabled = anti_blur ? 1 : 0;
    g_hide_enabled = dorm_hide ? 1 : 0;
    g_config_dirty = 1;
    LOGI("panel config: anti_blur=%d dorm_hide=%d", anti_blur ? 1 : 0, dorm_hide ? 1 : 0);
}

// ---------------------------------------------------------------------------
// Embedded/standalone mode: config file + node server bootstrap.
// This library is loaded as a DT_NEEDED dependency of the game's libmain.so,
// so JNI_OnLoad is never called; everything starts from a constructor.
// ---------------------------------------------------------------------------
static const char* LU_ROOT = "/data/user/0/com.manjuu.promilia/files/lurukaps";
// App-readable external files dir: scoped storage allows the app to read/write its own
// files/ directory without MANAGE_EXTERNAL_STORAGE, so both the special config and
// imported form zips live there.
static const char* LU_FORM_DIR =
    "/storage/emulated/0/Android/data/com.manjuu.promilia/files/清单配置更新";
static const char* LU_SPECIAL_CFG =
    "/storage/emulated/0/Android/data/com.manjuu.promilia/files/清单配置更新/特殊配置.txt";

// ---------------------------------------------------------------------------
// LSPatch mode: redirect reads of the installed (patched) base.apk to the
// pristine original APK extracted by LSPatch. Covers libc open/openat/fopen
// and syscall(SYS_openat/...) used directly by ACE/TPRT's obfuscated VM.
// ---------------------------------------------------------------------------
static char g_redirect_from[1024];
static char g_redirect_to[1024];
static volatile int g_redirect_hits;
static int (*orig_openat_fn)(int, const char*, int, ...);
static int (*orig_open_fn)(const char*, int, ...);
static FILE* (*orig_fopen_fn)(const char*, const char*);
static FILE* (*orig_fopen64_fn)(const char*, const char*);
static long (*orig_syscall_fn)(long, ...);

static const char* lu_redirect_path(const char* path) {
    if (!path || !g_redirect_to[0] || !g_redirect_from[0]) return path;
    if (strcmp(path, g_redirect_from) == 0) {
        if (__atomic_fetch_add(&g_redirect_hits, 1, __ATOMIC_RELAXED) == 0) {
            LOGI("apk redirect active: %s -> %s", path, g_redirect_to);
        }
        return g_redirect_to;
    }
    return path;
}

static int lu_hook_openat(int dirfd, const char* pathname, int flags, ...) {
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    if (!orig_openat_fn) { errno = ENOSYS; return -1; }
    return orig_openat_fn(dirfd, lu_redirect_path(pathname), flags, mode);
}

static int lu_hook_open(const char* pathname, int flags, ...) {
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    if (!orig_open_fn) { errno = ENOSYS; return -1; }
    return orig_open_fn(lu_redirect_path(pathname), flags, mode);
}

static FILE* lu_hook_fopen(const char* pathname, const char* mode) {
    if (!orig_fopen_fn) { errno = ENOSYS; return NULL; }
    return orig_fopen_fn(lu_redirect_path(pathname), mode);
}

static FILE* lu_hook_fopen64(const char* pathname, const char* mode) {
    if (!orig_fopen64_fn) return lu_hook_fopen(pathname, mode);
    return orig_fopen64_fn(lu_redirect_path(pathname), mode);
}

static long lu_hook_syscall(long number, long a1, long a2, long a3, long a4, long a5, long a6) {
    if (!orig_syscall_fn) { errno = ENOSYS; return -1; }
#if defined(__aarch64__)
    if (number == 56 /* __NR_openat */ || number == 437 /* __NR_openat2 */) {
        a2 = (long)lu_redirect_path((const char*)a2);
    }
#endif
    return orig_syscall_fn(number, a1, a2, a3, a4, a5, a6);
}

static void lu_install_redirect_hooks(void) {
    const char* from = getenv("LURUKAPS_REDIRECT_FROM");
    const char* to = getenv("LURUKAPS_REDIRECT_TO");
    if (!from || !to || !from[0] || !to[0]) {
        LOGI("apk redirect env not set");
        return;
    }
    snprintf(g_redirect_from, sizeof(g_redirect_from), "%s", from);
    snprintf(g_redirect_to, sizeof(g_redirect_to), "%s", to);
    if (shadowhook_init(SHADOWHOOK_MODE_UNIQUE, false) != 0) {
        LOGE("redirect: shadowhook_init failed errno=%d", shadowhook_get_errno());
        return;
    }
    void* tramp = NULL;
    void* h = shadowhook_hook_sym_name("libc.so", "openat", (void*)lu_hook_openat, &tramp);
    if (h && tramp) orig_openat_fn = (int (*)(int, const char*, int, ...))tramp;
    else LOGE("redirect: hook openat failed errno=%d", shadowhook_get_errno());
    tramp = NULL;
    h = shadowhook_hook_sym_name("libc.so", "open", (void*)lu_hook_open, &tramp);
    if (h && tramp) orig_open_fn = (int (*)(const char*, int, ...))tramp;
    else LOGE("redirect: hook open failed errno=%d", shadowhook_get_errno());
    tramp = NULL;
    h = shadowhook_hook_sym_name("libc.so", "fopen", (void*)lu_hook_fopen, &tramp);
    if (h && tramp) orig_fopen_fn = (FILE* (*)(const char*, const char*))tramp;
    else LOGE("redirect: hook fopen failed errno=%d", shadowhook_get_errno());
    tramp = NULL;
    h = shadowhook_hook_sym_name("libc.so", "fopen64", (void*)lu_hook_fopen64, &tramp);
    if (h && tramp) orig_fopen64_fn = (FILE* (*)(const char*, const char*))tramp;
    else LOGI("redirect: hook fopen64 skipped errno=%d", shadowhook_get_errno());
    tramp = NULL;
    h = shadowhook_hook_sym_name("libc.so", "syscall", (void*)lu_hook_syscall, &tramp);
    if (h && tramp) orig_syscall_fn = (long (*)(long, ...))tramp;
    else LOGE("redirect: hook syscall failed errno=%d", shadowhook_get_errno());
    LOGI("apk redirect hooks installed: from=%s to=%s", g_redirect_from, g_redirect_to);
}

static int lu_cfg_value(const char* text, const char* key) {
    if (!text || !key) return -1;
    size_t keyLen = strlen(key);
    const char* p = text;
    while (p && *p) {
        const char* e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        char line[512];
        if (len >= sizeof(line)) len = sizeof(line) - 1;
        memcpy(line, p, len);
        line[len] = 0;
        char* s = line;
        while (*s == ' ' || *s == '\t' || *s == '\r') s++;
        if (!strncmp(s, key, keyLen)) {
            unsigned char c = (unsigned char)s[keyLen];
            if (c == 0 || c == ' ' || c == '\t' || c == '=' || c == ':' || c >= 0x80) {
                char* v = s + keyLen;
                while (*v == ' ' || *v == '\t' || *v == '=' || *v == ':' || *v == '\r') v++;
                if (*v == '1' || *v == 't' || *v == 'T') return 1;
                if (*v == '0' || *v == 'f' || *v == 'F') return 0;
                return -1;
            }
        }
        p = e ? e + 1 : NULL;
    }
    return -1;
}

static void lu_load_config(void) {
    int anti = 1, dorm = 1;
    FILE* f = fopen(LU_SPECIAL_CFG, "re");
    if (f) {
        char buf[4097];
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        buf[n] = 0;
        fclose(f);
        int a = lu_cfg_value(buf, "反虚化");
        int d = lu_cfg_value(buf, "宿舍隐藏衣服");
        if (a >= 0) anti = a;
        if (d >= 0) dorm = d;
        LOGI("special config: anti_blur=%d dorm_hide=%d", anti, dorm);
    } else {
        LOGI("special config unavailable (%s); defaults anti_blur=1 dorm_hide=1", strerror(errno));
    }
    g_camera_fade_enabled = anti;
    g_hide_enabled = dorm;
    g_config_dirty = 1;
}

// --- filesystem helpers -----------------------------------------------------
static void lu_mkdir_p(const char* path) {
    char tmp[1024];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof(tmp)) return;
    memcpy(tmp, path, len + 1);
    for (char* p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

static void lu_mkdir_parent(const char* file) {
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", file);
    char* s = strrchr(tmp, '/');
    if (s) {
        *s = 0;
        lu_mkdir_p(tmp);
    }
}

static void lu_rm_rf(const char* path) {
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR* d = opendir(path);
        if (d) {
            struct dirent* de;
            while ((de = readdir(d))) {
                if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
                char child[1200];
                snprintf(child, sizeof(child), "%s/%s", path, de->d_name);
                lu_rm_rf(child);
            }
            closedir(d);
        }
        rmdir(path);
    } else {
        unlink(path);
    }
}

static int lu_read_small(const char* path, char* buf, size_t cap) {
    FILE* f = fopen(path, "re");
    if (!f) return 0;
    size_t n = fread(buf, 1, cap - 1, f);
    buf[n] = 0;
    fclose(f);
    return 1;
}

static void lu_write_small(const char* path, const char* text) {
    FILE* f = fopen(path, "we");
    if (!f) return;
    fputs(text, f);
    fclose(f);
}

// --- zip reader (APK assets and nested zip archives) ------------------------
struct LuZipEntry {
    char name[512];
    unsigned short flags;
    unsigned short method;
    unsigned int crc;
    unsigned int compSize;
    unsigned int uncompSize;
    unsigned int localOffset;
};

typedef int (*LuZipCallback)(int fd, const LuZipEntry* e, void* user);

static unsigned int lu_u16(const unsigned char* p) {
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8);
}

static unsigned int lu_u32(const unsigned char* p) {
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8) | ((unsigned int)p[2] << 16) |
           ((unsigned int)p[3] << 24);
}

static int lu_pread_full(int fd, void* buf, size_t len, off_t off) {
    size_t done = 0;
    while (done < len) {
        ssize_t n = pread(fd, (char*)buf + done, len - done, off + (off_t)done);
        if (n <= 0) return 0;
        done += (size_t)n;
    }
    return 1;
}

static int lu_zip_scan(const char* zipPath, LuZipCallback cb, void* user) {
    int fd = open(zipPath, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    off_t size = lseek(fd, 0, SEEK_END);
    if (size < 22) {
        close(fd);
        return -1;
    }
    size_t tailLen = size < 65557 ? (size_t)size : 65557;
    unsigned char* tail = (unsigned char*)malloc(tailLen);
    if (!tail) {
        close(fd);
        return -1;
    }
    if (!lu_pread_full(fd, tail, tailLen, size - (off_t)tailLen)) {
        free(tail);
        close(fd);
        return -1;
    }
    ssize_t eocd = -1;
    for (ssize_t i = (ssize_t)tailLen - 22; i >= 0; i--) {
        if (lu_u32(tail + i) == 0x06054b50u) {
            eocd = i;
            break;
        }
    }
    if (eocd < 0) {
        free(tail);
        close(fd);
        return -1;
    }
    unsigned int entries = lu_u16(tail + eocd + 10);
    unsigned int cdSize = lu_u32(tail + eocd + 12);
    unsigned int cdOff = lu_u32(tail + eocd + 16);
    free(tail);
    if (cdOff == 0xffffffffu || cdSize == 0xffffffffu || entries == 0xffffu) {
        close(fd);
        return -1;
    }
    unsigned char* cd = (unsigned char*)malloc(cdSize ? cdSize : 1);
    if (!cd) {
        close(fd);
        return -1;
    }
    if (!lu_pread_full(fd, cd, cdSize, (off_t)cdOff)) {
        free(cd);
        close(fd);
        return -1;
    }
    size_t p = 0;
    int rc = 0;
    for (unsigned int idx = 0; idx < entries; idx++) {
        if (p + 46 > cdSize || lu_u32(cd + p) != 0x02014b50u) break;
        LuZipEntry e;
        memset(&e, 0, sizeof(e));
        e.flags = (unsigned short)lu_u16(cd + p + 8);
        e.method = (unsigned short)lu_u16(cd + p + 10);
        e.crc = lu_u32(cd + p + 16);
        e.compSize = lu_u32(cd + p + 20);
        e.uncompSize = lu_u32(cd + p + 24);
        unsigned int nl = lu_u16(cd + p + 28);
        unsigned int el = lu_u16(cd + p + 30);
        unsigned int cl = lu_u16(cd + p + 32);
        e.localOffset = lu_u32(cd + p + 42);
        if (p + 46 + nl + el + cl > cdSize) break;
        size_t copy = nl < sizeof(e.name) - 1 ? nl : sizeof(e.name) - 1;
        memcpy(e.name, cd + p + 46, copy);
        e.name[copy] = 0;
        p += 46 + nl + el + cl;
        if (cb) {
            int r = cb(fd, &e, user);
            if (r > 0) break;
            if (r < 0) rc = -1;
        }
    }
    free(cd);
    close(fd);
    return rc;
}

static int lu_zip_entry_data(int fd, const LuZipEntry* e, off_t* dataOff) {
    unsigned char h[30];
    if (!lu_pread_full(fd, h, sizeof(h), (off_t)e->localOffset)) return 0;
    if (lu_u32(h) != 0x04034b50u) return 0;
    unsigned int nl = lu_u16(h + 26), el = lu_u16(h + 28);
    *dataOff = (off_t)e->localOffset + 30 + nl + el;
    return 1;
}

static int lu_zip_extract_entry(int fd, const LuZipEntry* e, const char* destPath) {
    if (!e->name[0] || e->name[strlen(e->name) - 1] == '/' || e->name[0] == '/') return 1;
    if (strstr(e->name, "..")) return 1;
    off_t dataOff = 0;
    if (!lu_zip_entry_data(fd, e, &dataOff)) return 0;
    lu_mkdir_parent(destPath);
    int out = open(destPath, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (out < 0) return 0;
    int ok = 1;
    if (e->method == 0) {
        unsigned char buf[65536];
        unsigned int remaining = e->compSize;
        off_t off = dataOff;
        while (remaining > 0) {
            unsigned int take = remaining > sizeof(buf) ? sizeof(buf) : remaining;
            if (!lu_pread_full(fd, buf, take, off)) { ok = 0; break; }
            off += take;
            remaining -= take;
            size_t done = 0;
            while (done < take) {
                ssize_t w = write(out, buf + done, take - done);
                if (w <= 0) { ok = 0; break; }
                done += (size_t)w;
            }
            if (!ok) break;
        }
    } else if (e->method == 8) {
        z_stream zs;
        memset(&zs, 0, sizeof(zs));
        if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
            close(out);
            return 0;
        }
        unsigned char inbuf[65536], outbuf[65536];
        unsigned int remaining = e->compSize;
        off_t off = dataOff;
        int zret = Z_OK;
        while (remaining > 0) {
            unsigned int take = remaining > sizeof(inbuf) ? sizeof(inbuf) : remaining;
            if (!lu_pread_full(fd, inbuf, take, off)) { zret = Z_DATA_ERROR; break; }
            off += take;
            remaining -= take;
            zs.next_in = inbuf;
            zs.avail_in = take;
            while (zs.avail_in > 0) {
                zs.next_out = outbuf;
                zs.avail_out = sizeof(outbuf);
                zret = inflate(&zs, Z_NO_FLUSH);
                if (zret != Z_OK && zret != Z_STREAM_END) break;
                size_t have = sizeof(outbuf) - zs.avail_out;
                size_t done = 0;
                while (done < have) {
                    ssize_t w = write(out, outbuf + done, have - done);
                    if (w <= 0) { zret = Z_ERRNO; break; }
                    done += (size_t)w;
                }
                if (zret == Z_STREAM_END || zret == Z_ERRNO) break;
            }
            if (zret == Z_STREAM_END || zret == Z_ERRNO || zret == Z_DATA_ERROR) break;
        }
        inflateEnd(&zs);
        ok = (zret == Z_STREAM_END);
    } else {
        ok = 0;
    }
    close(out);
    if (ok) {
        if (!strcmp(e->name, "node") || !strncmp(e->name, "libs/", 5) || strstr(e->name, ".node")) {
            chmod(destPath, 0755);
        }
    } else {
        unlink(destPath);
    }
    return ok;
}

struct LuFindCtx {
    const char* want;
    const char* dest;
    int found;
    int haveMeta;
    unsigned int crc;
    unsigned int size;
};

static int lu_find_meta_cb(int fd, const LuZipEntry* e, void* user) {
    (void)fd;
    LuFindCtx* c = (LuFindCtx*)user;
    if (!strcmp(e->name, c->want)) {
        c->found = 1;
        c->crc = e->crc;
        c->size = e->uncompSize;
        if (c->dest) c->found = lu_zip_extract_entry(fd, e, c->dest) ? 1 : 0;
        return 1;
    }
    return 0;
}

static int lu_asset_meta(const char* apk, const char* entry, unsigned int* crc, unsigned int* size) {
    LuFindCtx c;
    memset(&c, 0, sizeof(c));
    c.want = entry;
    c.dest = NULL;
    lu_zip_scan(apk, lu_find_meta_cb, &c);
    if (!c.found) return 0;
    if (crc) *crc = c.crc;
    if (size) *size = c.size;
    return 1;
}

static int lu_extract_asset(const char* apk, const char* entry, const char* dest) {
    LuFindCtx c;
    memset(&c, 0, sizeof(c));
    c.want = entry;
    c.dest = dest;
    lu_mkdir_parent(dest);
    lu_zip_scan(apk, lu_find_meta_cb, &c);
    return c.found;
}

static int lu_unzip_entry_cb(int fd, const LuZipEntry* e, void* user) {
    const char* destRoot = (const char*)user;
    if (!e->name[0] || e->name[strlen(e->name) - 1] == '/') return 0;
    if (e->name[0] == '/' || strstr(e->name, "..")) return 0;
    char dest[1400];
    snprintf(dest, sizeof(dest), "%s/%s", destRoot, e->name);
    if (!lu_zip_extract_entry(fd, e, dest)) return 0;
    return 0;
}

static int lu_unzip_to(const char* zipPath, const char* destRoot) {
    int r = lu_zip_scan(zipPath, lu_unzip_entry_cb, (void*)destRoot);
    return r;
}

// --- APK path / embedded payload extraction --------------------------------
static int lu_find_apk(char* out, size_t cap) {
    Dl_info info;
    if (dladdr((void*)&lu_find_apk, &info) && info.dli_fname) {
        const char* bang = strstr(info.dli_fname, "!/");
        if (bang) {
            size_t n = (size_t)(bang - info.dli_fname);
            if (n < cap) {
                memcpy(out, info.dli_fname, n);
                out[n] = 0;
                return access(out, R_OK) == 0;
            }
        }
        char tmp[1024];
        snprintf(tmp, sizeof(tmp), "%s", info.dli_fname);
        char* a = strrchr(tmp, '/');
        if (a) {
            *a = 0;
            char* b = strrchr(tmp, '/');
            if (b) {
                *b = 0;
                char* c = strrchr(tmp, '/');
                if (c) {
                    *c = 0;
                    // lib dirs may be lib/arm64 or lib/arm64-v8a; strip one more if needed
                    char candidate[1200];
                    snprintf(candidate, sizeof(candidate), "%s/base.apk", tmp);
                    if (access(candidate, R_OK) == 0) {
                        snprintf(out, cap, "%s", candidate);
                        return 1;
                    }
                }
            }
        }
    }
    return 0;
}

static int lu_ensure_runtime(const char* apk) {
    char runtime[700], marker[740], want[64], sig[80];
    snprintf(runtime, sizeof(runtime), "%s/runtime", LU_ROOT);
    snprintf(marker, sizeof(marker), "%s/.bundle_sig", runtime);
    char node[760], mainjs[760];
    snprintf(node, sizeof(node), "%s/node", runtime);
    snprintf(mainjs, sizeof(mainjs), "%s/server/src/main.js", runtime);
    // Standalone/LSPatch deployments may prepopulate the runtime without APK assets.
    if (access(node, X_OK) == 0 && access(mainjs, R_OK) == 0 && access(marker, F_OK) == 0) {
        LOGI("using existing embedded runtime at %s", runtime);
        return 1;
    }
    unsigned int crc = 0, size = 0;
    if (!lu_asset_meta(apk, "assets/lurukaps/server_bundle.zip", &crc, &size)) {
        LOGE("embedded runtime asset missing in %s", apk);
        return 0;
    }
    snprintf(want, sizeof(want), "%u:%u", crc, size);
    int have = lu_read_small(marker, sig, sizeof(sig)) && !strcmp(sig, want) && access(node, X_OK) == 0 &&
               access(mainjs, R_OK) == 0;
    if (have) return 1;
    LOGI("extracting embedded server runtime (this may take a moment)...");
    lu_rm_rf(runtime);
    lu_mkdir_p(runtime);
    char bundle[760];
    snprintf(bundle, sizeof(bundle), "%s/server_bundle.zip", runtime);
    if (!lu_extract_asset(apk, "assets/lurukaps/server_bundle.zip", bundle)) {
        LOGE("failed to extract server_bundle.zip asset");
        return 0;
    }
    int r = lu_unzip_to(bundle, runtime);
    unlink(bundle);
    if (r != 0) {
        LOGE("failed to unpack server runtime zip");
        return 0;
    }
    chmod(node, 0755);
    lu_write_small(marker, want);
    LOGI("embedded server runtime ready at %s", runtime);
    return 1;
}

static int lu_ensure_data(const char* apk) {
    char data[700], idx[760], tmpz[760], exp[760], db[760], sd[760];
    snprintf(data, sizeof(data), "%s/data", LU_ROOT);
    lu_mkdir_p(data);
    snprintf(idx, sizeof(idx), "%s/export/tables_index.json", data);
    if (access(idx, R_OK) != 0) {
        LOGI("extracting embedded baseline forms...");
        snprintf(tmpz, sizeof(tmpz), "%s/.baseline.zip", data);
        if (lu_extract_asset(apk, "assets/lurukaps/form_baseline.zip", tmpz)) {
            snprintf(exp, sizeof(exp), "%s/export", data);
            lu_mkdir_p(exp);
            int r = lu_unzip_to(tmpz, exp);
            unlink(tmpz);
            if (r != 0) LOGE("baseline form unzip failed");
            else LOGI("baseline forms ready at %s", exp);
        } else {
            LOGE("baseline form asset missing");
        }
    }
    snprintf(db, sizeof(db), "%s/azur.sqlite", data);
    if (access(db, R_OK) != 0) {
        if (lu_extract_asset(apk, "assets/lurukaps/seed_azur.sqlite", db)) LOGI("seed player database extracted");
        else LOGE("seed database asset missing");
    }
    snprintf(sd, sizeof(sd), "%s/runtime/server/data", LU_ROOT);
    lu_mkdir_p(sd);
    return access(idx, R_OK) == 0;
}

// --- server process ---------------------------------------------------------
static int lu_port_open(int port) {
    int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) return 0;
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int flags = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, flags | O_NONBLOCK);
    int ok = 0;
    int r = connect(s, (struct sockaddr*)&a, sizeof(a));
    if (r == 0) ok = 1;
    else if (errno == EINPROGRESS) {
        fd_set wf;
        FD_ZERO(&wf);
        FD_SET(s, &wf);
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 200000;
        if (select(s + 1, NULL, &wf, NULL, &tv) > 0) {
            int err = 0;
            socklen_t len = sizeof(err);
            if (getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0) ok = 1;
        }
    }
    close(s);
    return ok;
}

static int lu_env_overridden(const char* entry) {
    const char* eq = strchr(entry, '=');
    if (!eq) return 0;
    size_t n = (size_t)(eq - entry);
    static const char* keys[] = {
        "LD_LIBRARY_PATH", "LURUKAPS_TABLES", "LURUKAPS_DB", "LURUKAPS_FORM_DIR", "LURUKAPS_HOST",
        "LURUKAPS_PUBLIC_HOST", "LURUKAPS_GAME_PORT", "LURUKAPS_HTTP_PORT", "LURUKAPS_ADMIN_PORT",
        "LURUKAPS_ADMIN_HOST", "LURUKAPS_ADMIN_KEY", "LURUKAPS_ENABLE_GM", "LURUKAPS_OFFLINE_PAYMENTS",
        "LURUKAPS_ADMIN_ENABLED", "LURUKAPS_VERSION",
    };
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        if (strlen(keys[i]) == n && !strncmp(entry, keys[i], n)) return 1;
    }
    return 0;
}

static void lu_env_add(char** env, int* out, const char* key, const char* value) {
    size_t n = strlen(key) + strlen(value) + 2;
    char* s = (char*)malloc(n);
    if (!s) return;
    snprintf(s, n, "%s=%s", key, value);
    env[(*out)++] = s;
}

static char** lu_build_env(void) {
    extern char** environ;
    int total = 0;
    while (environ && environ[total]) total++;
    char** env = (char**)calloc((size_t)total + 32, sizeof(char*));
    if (!env) return NULL;
    int out = 0;
    for (int i = 0; i < total; i++)
        if (environ[i] && !lu_env_overridden(environ[i])) env[out++] = environ[i];
    char buf[1024];
    snprintf(buf, sizeof(buf), "%s/runtime/libs", LU_ROOT);
    lu_env_add(env, &out, "LD_LIBRARY_PATH", buf);
    snprintf(buf, sizeof(buf), "%s/data/export/Tables", LU_ROOT);
    lu_env_add(env, &out, "LURUKAPS_TABLES", buf);
    snprintf(buf, sizeof(buf), "%s/data/azur.sqlite", LU_ROOT);
    lu_env_add(env, &out, "LURUKAPS_DB", buf);
    lu_env_add(env, &out, "LURUKAPS_FORM_DIR", LU_FORM_DIR);
    lu_env_add(env, &out, "LURUKAPS_HOST", "127.0.0.1");
    lu_env_add(env, &out, "LURUKAPS_PUBLIC_HOST", "127.0.0.1");
    lu_env_add(env, &out, "LURUKAPS_GAME_PORT", "20002");
    lu_env_add(env, &out, "LURUKAPS_HTTP_PORT", "20001");
    lu_env_add(env, &out, "LURUKAPS_ADMIN_PORT", "20003");
    lu_env_add(env, &out, "LURUKAPS_ADMIN_HOST", "127.0.0.1");
    lu_env_add(env, &out, "LURUKAPS_ADMIN_KEY", "luruka-admin-key-2026-local-panel-0001");
    lu_env_add(env, &out, "LURUKAPS_ENABLE_GM", "1");
    lu_env_add(env, &out, "LURUKAPS_OFFLINE_PAYMENTS", "1");
    lu_env_add(env, &out, "LURUKAPS_ADMIN_ENABLED", "1");
    lu_env_add(env, &out, "LURUKAPS_VERSION", "1.0.1.66");
    env[out] = NULL;
    return env;
}

static void* lu_server_thread(void* arg) {
    (void)arg;
    char apk[1024];
    const char* apkOverride = getenv("LURUKAPS_APK_OVERRIDE");
    if (apkOverride && apkOverride[0] && access(apkOverride, R_OK) == 0) {
        snprintf(apk, sizeof(apk), "%s", apkOverride);
    } else if (!lu_find_apk(apk, sizeof(apk))) {
        LOGE("cannot locate game apk path for embedded server");
        return NULL;
    }
    LOGI("embedded server: apk=%s", apk);
    if (!lu_ensure_runtime(apk)) return NULL;
    if (!lu_ensure_data(apk)) LOGE("embedded server: baseline form data unavailable (a zip in %s will be imported)", LU_FORM_DIR);
    if (lu_port_open(20001)) {
        LOGI("local API already listening on 20001; not starting another server");
        return NULL;
    }
    char nodePath[760], serverDir[760], logPath[760], pidPath[760];
    snprintf(nodePath, sizeof(nodePath), "%s/runtime/node", LU_ROOT);
    snprintf(serverDir, sizeof(serverDir), "%s/runtime/server", LU_ROOT);
    snprintf(logPath, sizeof(logPath), "%s/runtime/server.log", LU_ROOT);
    snprintf(pidPath, sizeof(pidPath), "%s/runtime/server.pid", LU_ROOT);
    char* argv[4];
    argv[0] = (char*)"/system/bin/linker64";
    argv[1] = nodePath;
    argv[2] = (char*)"src/main.js";
    argv[3] = NULL;
    char** envp = lu_build_env();
    pid_t pid = fork();
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() == 1) _exit(0);
        int lf = open(logPath, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (lf >= 0) {
            dup2(lf, 1);
            dup2(lf, 2);
            if (lf > 2) close(lf);
        }
        int dn = open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (dn >= 0) {
            dup2(dn, 0);
            if (dn > 0) close(dn);
        }
        chdir(serverDir);
        execve("/system/bin/linker64", argv, envp ? envp : environ);
        _exit(127);
    } else if (pid > 0) {
        char pidbuf[32];
        snprintf(pidbuf, sizeof(pidbuf), "%d\n", (int)pid);
        lu_write_small(pidPath, pidbuf);
        LOGI("embedded server started, pid=%d", (int)pid);
        // Must stay alive so PR_SET_PDEATHSIG fires when the game process dies.
        for (;;) pause();
    } else {
        LOGE("fork for embedded server failed: %s", strerror(errno));
    }
    return NULL;
}

static pthread_once_t lu_start_once = PTHREAD_ONCE_INIT;

static void lu_start_all(void) {
    lu_load_config();
    pthread_t t;
    if (pthread_create(&t, NULL, watch_thread, NULL) == 0) pthread_detach(t);
    else LOGE("watch_thread create failed");
    // Embedded server disabled: the standalone LurukaPS server app owns node
    // start/stop. The game-side hook only keeps URL rewriting / SDK / Java patch.
}

static void lu_signal_guard(int sig, siginfo_t* info, void* uctx) {
    (void)uctx;
    LOGI("caught signal %d (code=%d addr=%p) - ignored by embedded guard", sig, info ? info->si_code : 0,
         info ? info->si_addr : NULL);
}

static void lu_install_signal_guards(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = lu_signal_guard;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGTRAP, &sa, NULL);
    LOGI("embedded signal guards installed (SIGBUS/SIGILL/SIGTRAP ignored)");
}

__attribute__((constructor)) static void lu_constructor(void) {
    LOGI("luruka embedded native library loaded (constructor)");
    // Do not call shadowhook_init here: ShadowHook's own static initializers may not have
    // run yet when this constructor executes via System.load, which poisons init with
    // SHADOWHOOK_ERRNO_INIT_ERRNO. The watcher thread initializes ShadowHook later.
    lu_install_signal_guards();
    pthread_once(&lu_start_once, lu_start_all);
}

extern "C" JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void* reserved) {
    (void)reserved;
    if (vm) g_lu_jvm = vm;
    LOGI("JNI_OnLoad: starting watcher");
    pthread_once(&lu_start_once, lu_start_all);
    return JNI_VERSION_1_6;
}
