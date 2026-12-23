#ifndef VELO_ANDROID_H
#define VELO_ANDROID_H
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The V1 and legacy drivers must agree about the host tools and target ABI. */
typedef struct {
    char tools[512], platform[512], clang[512], sysroot[512], glslc[512];
} VlAndroidPaths;

static inline const char *vl_setting(const char *key, const char *fallback) {
    const char *v = getenv(key);
    return v && *v ? v : fallback;
}

static inline bool vl_android_paths(VlAndroidPaths *p, const char *home) {
#ifdef __APPLE__
    const char *tag = "darwin-x86_64", *suffix = "/Library/Android/sdk";
#else
    const char *tag = "linux-x86_64", *suffix = "/Android/Sdk";
#endif
    const char *sdk = vl_setting("ANDROID_HOME", vl_setting("ANDROID_SDK_ROOT", NULL));
    const char *ndk = vl_setting("ANDROID_NDK_HOME", vl_setting("ANDROID_NDK_ROOT", NULL));
    char sdk_default[512], ndk_default[512];
    if (!home) return false;
    if (!sdk) {
        if (snprintf(sdk_default, sizeof(sdk_default), "%s%s", home, suffix) >= (int)sizeof(sdk_default))
            return false;
        sdk = sdk_default;
    }
    if (!ndk) {
        if (snprintf(ndk_default, sizeof(ndk_default), "%s/ndk/%s", sdk,
                     vl_setting("VELO_NDK_VERSION", "28.2.13676358")) >= (int)sizeof(ndk_default))
            return false;
        ndk = ndk_default;
    }
    if (snprintf(p->tools, sizeof(p->tools), "%s/build-tools/%s", sdk,
                 vl_setting("VELO_BUILD_TOOLS", "36.0.0")) >= (int)sizeof(p->tools) ||
        snprintf(p->platform, sizeof(p->platform), "%s/platforms/android-%s/android.jar", sdk,
                 vl_setting("VELO_ANDROID_API", "35")) >= (int)sizeof(p->platform) ||
        snprintf(p->clang, sizeof(p->clang), "%s/toolchains/llvm/prebuilt/%s/bin/aarch64-linux-android29-clang",
                 ndk, tag) >= (int)sizeof(p->clang) ||
        snprintf(p->sysroot, sizeof(p->sysroot), "%s/toolchains/llvm/prebuilt/%s/sysroot", ndk, tag) >=
            (int)sizeof(p->sysroot) ||
        snprintf(p->glslc, sizeof(p->glslc), "%s/shader-tools/%s/glslc", ndk, tag) >= (int)sizeof(p->glslc)) {
        fprintf(stderr, "veloc: Android tool path too long\n");
        return false;
    }
    const char *paths[] = {p->glslc, p->clang, p->tools, p->sysroot, p->platform};
    for (int i = 0; i < 5; ++i) {
        if (access(paths[i], i < 2 ? X_OK : R_OK)) {
            fprintf(stderr,
                    "veloc: missing Android tool or SDK path '%s' (check ANDROID_HOME and ANDROID_NDK_HOME)\n",
                    paths[i]);
            return false;
        }
    }
    return true;
}
#endif
