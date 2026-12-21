#include <jni.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <android/log.h>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "LurukaShim", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "LurukaShim", __VA_ARGS__)

extern void lu_on_jni_load(JavaVM* vm);

static jint (*g_orig_onload)(JavaVM*, void*) = NULL;

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void* reserved) {
    LOGI("shim JNI_OnLoad vm=%p", (void*)vm);
    lu_on_jni_load(vm);
    if (!g_orig_onload) {
        Dl_info info;
        char path[1024];
        if (!dladdr((void*)&JNI_OnLoad, &info) || !info.dli_fname) {
            LOGE("dladdr failed");
            return JNI_ERR;
        }
        snprintf(path, sizeof(path), "%s", info.dli_fname);
        char* slash = strrchr(path, '/');
        if (!slash) {
            LOGE("bad path %s", path);
            return JNI_ERR;
        }
        snprintf(slash + 1, sizeof(path) - (size_t)(slash + 1 - path), "libmain_orig.so");
        void* h = dlopen(path, RTLD_NOW);
        if (!h) {
            LOGE("dlopen %s failed: %s", path, dlerror());
            return JNI_ERR;
        }
        g_orig_onload = (jint (*)(JavaVM*, void*))dlsym(h, "JNI_OnLoad");
        if (!g_orig_onload) {
            LOGE("dlsym JNI_OnLoad failed: %s", dlerror());
            return JNI_ERR;
        }
        LOGI("forwarding to original JNI_OnLoad %p", (void*)g_orig_onload);
    }
    return g_orig_onload(vm, reserved);
}
