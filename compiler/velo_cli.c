#if defined(__linux__) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE 1
#endif
/*
 * velo_cli.c — Unified Hardened CLI Driver for Velo 1.0 & Legacy TimberBench Compatibility
 */
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "velo_ast.h"
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "velo_android.h"

#define VL_MAX_SRC_BYTES (32u * 1024u * 1024u)

static char *cli_read_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "veloc: cannot open '%s': %s\n", path, strerror(errno));
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) == 0) {
        long sz = ftell(f);
        if (sz >= 0) {
            if ((size_t)sz > VL_MAX_SRC_BYTES) {
                fprintf(stderr, "veloc: file '%s' exceeds %u MB limit\n", path, VL_MAX_SRC_BYTES / (1024u * 1024u));
                fclose(f);
                return NULL;
            }
            if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
            char *buf = (char *)malloc((size_t)sz + 1);
            if (!buf) { fclose(f); return NULL; }
            size_t nr = fread(buf, 1, (size_t)sz, f);
            buf[nr] = '\0';
            fclose(f);
            if (out_len) *out_len = nr;
            return buf;
        }
    }
    /* Non-seekable stream (FIFO, pipe, /dev/stdin): bounded chunked read */
    rewind(f);
    size_t cap = 4096, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) { fclose(f); return NULL; }
    for (;;) {
        if (len + 1 >= cap) {
            if (cap >= VL_MAX_SRC_BYTES) { free(buf); fclose(f); return NULL; }
            size_t ncap = cap * 2;
            if (ncap > VL_MAX_SRC_BYTES) ncap = VL_MAX_SRC_BYTES;
            char *nb = (char *)realloc(buf, ncap);
            if (!nb) { free(buf); fclose(f); return NULL; }
            buf = nb;
            cap = ncap;
        }
        size_t nr = fread(buf + len, 1, cap - len - 1, f);
        if (nr == 0) break;
        len += nr;
    }
    buf[len] = '\0';
    fclose(f);
    if (out_len) *out_len = len;
    return buf;
}

static int vl_exec_argv(const char *const argv[], const char *cwd) {
    pid_t pid = fork();
    if (pid < 0) {
        perror("veloc: fork");
        return -1;
    }
    if (pid == 0) {
        if (cwd && cwd[0]) {
            if (chdir(cwd) != 0) {
                perror("veloc: chdir");
                _exit(127);
            }
        }
        execvp(argv[0], (char *const *)argv);
        fprintf(stderr, "veloc: exec '%s': %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void vl_rm_rf(const char *path) {
    if (!path || !path[0] || strcmp(path, "/") == 0) return;
    const char *argv[] = { "rm", "-rf", "--", path, NULL };
    (void)vl_exec_argv(argv, NULL);
}

static bool vl_make_temp_dir(const char *prefix, char *out, size_t cap) {
    if (snprintf(out, cap, "/tmp/%s_XXXXXX", prefix) >= (int)cap) return false;
    return mkdtemp(out) != NULL;
}

static bool vl_valid_bundle_id(const char *s) {
    if (!s || !s[0] || strlen(s) > 120) return false;
    unsigned char c0 = (unsigned char)s[0];
    if (!((c0 >= 'a' && c0 <= 'z') || (c0 >= 'A' && c0 <= 'Z'))) return false;
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return false;
        if (p[0] == '.' && p[1] == '.') return false;
    }
    return true;
}

static bool vl_valid_version(const char *s) {
    if (!s || !s[0] || strlen(s) > 32) return false;
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        bool ok = (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

static void vl_sanitize_stem(const char *path, char *out, size_t cap) {
    const char *sl = strrchr(path, '/');
    const char *base = sl ? sl + 1 : path;
    size_t j = 0;
    for (size_t i = 0; base[i] && base[i] != '.' && j + 1 < cap; i++) {
        unsigned char c = (unsigned char)base[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-') {
            out[j++] = (char)c;
        }
    }
    out[j] = '\0';
    if (j == 0) snprintf(out, cap, "velo_app");
}

static void vl_fprint_xml_esc(FILE *f, const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; p && *p; p++) {
        unsigned char c = *p;
        if (c == '&') fputs("&amp;", f);
        else if (c == '<') fputs("&lt;", f);
        else if (c == '>') fputs("&gt;", f);
        else if (c == '"') fputs("&quot;", f);
        else if (c == '\'') fputs("&apos;", f);
        else if (c < 0x20 && c != '\t' && c != '\n') fputc(' ', f);
        else fputc(c, f);
    }
}

static const char *host_cc(void) {
    const char *cc = getenv("CC");
    return cc && *cc ? cc : "cc";
}

static void find_velo_root(const char *argv0, char *out, size_t cap) {
    char bin_abs[PATH_MAX];
#ifdef __linux__
    // argv[0] can be a bare command name when invoked through PATH.
    if (argv0 && !strchr(argv0, '/')) argv0 = "/proc/self/exe";
#endif
    if (argv0 && realpath(argv0, bin_abs)) {
        char *slash = strrchr(bin_abs, '/');
        if (slash) {
            *slash = '\0';
            char *parent = strrchr(bin_abs, '/');
            if (parent && strcmp(parent, "/bin") == 0) *parent = '\0';
            char probe[PATH_MAX];
            snprintf(probe, sizeof(probe), "%s/runtime/vl_core.h", bin_abs);
            if (access(probe, R_OK) == 0) {
                snprintf(out, cap, "%s", bin_abs);
                return;
            }
        }
    }
    if (getcwd(out, cap)) {
        char probe[PATH_MAX];
        snprintf(probe, sizeof(probe), "%s/runtime/vl_core.h", out);
        if (access(probe, R_OK) == 0) return;
    }
    const char *env_root = getenv("VELO_ROOT");
    if (env_root && env_root[0]) {
        snprintf(out, cap, "%s", env_root);
        return;
    }
    snprintf(out, cap, ".");
}

static int ensure_dir_p(const char *path) {
    char tmp[PATH_MAX];
    if (!path || !path[0]) return -1;
    if (snprintf(tmp, sizeof(tmp), "%s", path) >= (int)sizeof(tmp)) return -1;
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    return mkdir(tmp, 0755) == 0 || errno == EEXIST ? 0 : -1;
}

static int cmd_new(const char *dir, const char *tmpl) {
    if (ensure_dir_p(dir) != 0) {
        fprintf(stderr, "veloc: cannot create directory '%s': %s\n", dir, strerror(errno));
        return 1;
    }
    char out_file[PATH_MAX];
    snprintf(out_file, sizeof(out_file), "%s/app.velo", dir);
    FILE *f = fopen(out_file, "wb");
    if (!f) {
        fprintf(stderr, "veloc: cannot write '%s': %s\n", out_file, strerror(errno));
        return 1;
    }

    if (strcmp(tmpl, "game3d") == 0) {
        fputs(
            "app \"My Velo 3D Game\" {\n"
            "    id: \"com.velo.game3d\",\n"
            "    version: \"1.0.0\",\n"
            "    width: 1280,\n"
            "    height: 800,\n"
            "    target_fps: 90,\n"
            "    dark: true,\n"
            "}\n\n"
            "mesh hero = primitive(\"cube\")\n"
            "mesh floor_mesh = primitive(\"plane\")\n\n"
            "state {\n"
            "    angle: float = 0.0,\n"
            "    score: int = 0,\n"
            "}\n\n"
            "fn reset_game() {\n"
            "    score = 0\n"
            "    angle = 0.0\n"
            "}\n\n"
            "on init {\n"
            "    scene_clear(#0b1220)\n"
            "    scene_camera(vec3(0.0, 4.0, 7.0), vec3(0.0, 0.5, 0.0), 45.0)\n"
            "}\n\n"
            "on update(dt: float) {\n"
            "    angle += dt * 1.8\n"
            "}\n\n"
            "on tap(x: float, y: float) {\n"
            "    score += 1\n"
            "    audio_beep(520.0, 0.06)\n"
            "}\n\n"
            "on draw3d {\n"
            "    draw_mesh(floor_mesh, vec3(0.0, 0.0, 0.0), vec3(0.0, 0.0, 0.0), vec3(10.0, 1.0, 10.0), #1e293b)\n"
            "    draw_mesh(hero, vec3(0.0, 1.0, 0.0), vec3(0.0, angle, 0.0), vec3(1.2, 1.2, 1.2), #06d6a0)\n"
            "}\n\n"
            "ui {\n"
            "    column(padding: 20, gap: 10) {\n"
            "        row(justify: between, align: center) {\n"
            "            text(\"Velo 3D\", size: 22, bold: true)\n"
            "            badge(fmt(\"Score {}\", score), bg: #06d6a0, color: #041014)\n"
            "        }\n"
            "        spacer()\n"
            "        button(\"Reset\", on_click: reset_game)\n"
            "    }\n"
            "}\n", f);
    } else if (strcmp(tmpl, "game2d") == 0) {
        fputs(
            "app \"My Velo 2D Game\" {\n"
            "    id: \"com.velo.game2d\",\n"
            "    version: \"1.0.0\",\n"
            "    width: 960,\n"
            "    height: 640,\n"
            "    target_fps: 60,\n"
            "    dark: true,\n"
            "}\n\n"
            "state {\n"
            "    pos: vec2 = vec2(240.0, 200.0),\n"
            "    vel: vec2 = vec2(180.0, 140.0),\n"
            "    hits: int = 0,\n"
            "}\n\n"
            "fn draw_board(w: float, h: float) {\n"
            "    canvas_rect(0.0, 0.0, w, h, #0f172a)\n"
            "    canvas_circle(pos.x, pos.y, 18.0, #06d6a0)\n"
            "    canvas_text(fmt(\"Hits: {}\", hits), 16.0, 28.0, 18.0, #f8fafc)\n"
            "}\n\n"
            "on update(dt: float) {\n"
            "    pos += vel * dt\n"
            "    if pos.x < 20.0 || pos.x > 620.0 { vel.x = -vel.x; hits += 1 }\n"
            "    if pos.y < 20.0 || pos.y > 400.0 { vel.y = -vel.y; hits += 1 }\n"
            "}\n\n"
            "ui {\n"
            "    column(padding: 16, gap: 12) {\n"
            "        text(\"Velo 2D Canvas\", size: 20, bold: true)\n"
            "        canvas(width: 640, height: 420, on_draw: draw_board)\n"
            "    }\n"
            "}\n", f);
    } else {
        fputs(
            "app \"My Velo App\" {\n"
            "    id: \"com.velo.app\",\n"
            "    version: \"1.0.0\",\n"
            "    width: 800,\n"
            "    height: 600,\n"
            "    target_fps: 60,\n"
            "    dark: true,\n"
            "}\n\n"
            "state {\n"
            "    count: int = 0,\n"
            "    draft: string = \"\",\n"
            "}\n\n"
            "fn increment() {\n"
            "    count += 1\n"
            "    log_info(fmt(\"Count = {}\", count))\n"
            "}\n\n"
            "fn reset_count() {\n"
            "    count = 0\n"
            "}\n\n"
            "ui {\n"
            "    column(padding: 24, gap: 16) {\n"
            "        text(\"Hello, Velo 1.0!\", size: 28, bold: true)\n"
            "        card(padding: 16, gap: 12, bg: #1e293b, radius: 12) {\n"
            "            text(fmt(\"Counter: {}\", count), size: 20)\n"
            "            input(\"Type something...\", bind: draft)\n"
            "            row(gap: 10) {\n"
            "                button(\"+1\", on_click: increment)\n"
            "                button(\"Reset\", on_click: reset_count, bg: #334155, color: #f8fafc)\n"
            "            }\n"
            "        }\n"
            "    }\n"
            "}\n", f);
    }
    fclose(f);
    printf("veloc: created %s (template=%s)\n", out_file, tmpl);
    return 0;
}

static bool compile_v1_frontend(VlArena *arena, const char *path, const char *src, VlProgram *prog) {
    VlToken *toks = NULL;
    int tok_cnt = 0;
    if (!vl_lex_all(arena, path, src, &toks, &tok_cnt)) return false;
    if (!vl_parse_program(arena, path, toks, tok_cnt, prog)) return false;
    if (!vl_sema_check(arena, prog)) return false;
    return vl_import_meshes(arena, prog);
}

static int cmd_build_macos(const char *velo_root, const VlProgram *prog, const char *velo_path,
                           const char *out_dir, char *out_bin_path, size_t cap) {
    if (ensure_dir_p(out_dir) != 0) return 1;
    char hdr[PATH_MAX], stem[128], bin_p[PATH_MAX], inc_rt[PATH_MAX], src_m[PATH_MAX];
    vl_sanitize_stem(velo_path, stem, sizeof(stem));
    snprintf(hdr, sizeof(hdr), "%s/vl_user_app.h", out_dir);
    snprintf(bin_p, sizeof(bin_p), "%s/%s", out_dir, stem);
    snprintf(inc_rt, sizeof(inc_rt), "%s/runtime", velo_root);
    snprintf(src_m, sizeof(src_m), "%s/runtime/vl_platform_apple.m", velo_root);
    if (!vl_codegen_c(prog, hdr)) return 1;

    const char *argv[] = {
        "clang", "-fobjc-arc", "-O2", "-Wall", "-Wextra",
        "-I", out_dir, "-I", inc_rt, src_m,
        "-framework", "Cocoa", "-framework", "Metal", "-framework", "QuartzCore",
        "-framework", "AudioToolbox", "-framework", "Foundation", "-framework", "CoreText",
        "-o", bin_p, NULL
    };
    int rc = vl_exec_argv(argv, NULL);
    remove(hdr);
    if (rc == 0 && out_bin_path) snprintf(out_bin_path, cap, "%s", bin_p);
    if (rc == 0) printf("veloc: built macOS app -> %s\n", bin_p);
    return rc == 0 ? 0 : 1;
}

static int ensure_v1_spirv_header(const char *velo_root, const char *glslc) {
    char out_h[PATH_MAX], gen_dir[PATH_MAX], spv_tmp_dir[PATH_MAX];
    snprintf(gen_dir, sizeof(gen_dir), "%s/gen", velo_root);
    snprintf(out_h, sizeof(out_h), "%s/vl_v1_shaders_spv.h", gen_dir);
    ensure_dir_p(gen_dir);
    if (!vl_make_temp_dir("vl_spv", spv_tmp_dir, sizeof(spv_tmp_dir))) return 1;

    const char *names[4] = { "u_shadow.vert", "u_shadow.frag", "u_pbr.vert", "u_pbr.frag" };
    const char *vars[4]  = { "VL_V1_SPV_SHADOW_VERT", "VL_V1_SPV_SHADOW_FRAG", "VL_V1_SPV_PBR_VERT", "VL_V1_SPV_PBR_FRAG" };

    FILE *hf = fopen(out_h, "wb");
    if (!hf) { vl_rm_rf(spv_tmp_dir); return 1; }
    fprintf(hf, "/* AUTO-GENERATED BY veloc v1 via NDK glslc -O */\n#ifndef VL_V1_SHADERS_SPV_H\n#define VL_V1_SHADERS_SPV_H\n#include <stdint.h>\n#include <stddef.h>\n\n");

    int ok = 1;
    for (int i = 0; i < 4; i++) {
        char src_p[PATH_MAX], spv_p[PATH_MAX];
        snprintf(src_p, sizeof(src_p), "%s/runtime/shaders_v1/%s", velo_root, names[i]);
        snprintf(spv_p, sizeof(spv_p), "%s/%s.spv", spv_tmp_dir, names[i]);
        const char *argv[] = { glslc, "-O", src_p, "-o", spv_p, NULL };
        if (vl_exec_argv(argv, NULL) != 0) { ok = 0; break; }
        size_t len = 0;
        char *raw = cli_read_file(spv_p, &len);
        if (!raw || len == 0 || (len % 4) != 0) { free(raw); ok = 0; break; }
        fprintf(hf, "static const uint32_t %s[] = {\n", vars[i]);
        size_t words = len / 4;
        const uint32_t *wptr = (const uint32_t *)(const void *)raw;
        for (size_t w = 0; w < words; w++) {
            fprintf(hf, "0x%08xu%s", wptr[w], (w + 1 < words) ? (((w % 8) == 7) ? ",\n" : ",") : "");
        }
        fprintf(hf, "\n};\nstatic const size_t %s_SIZE = %zu;\n\n", vars[i], len);
        free(raw);
    }
    fprintf(hf, "#endif\n");
    fclose(hf);
    vl_rm_rf(spv_tmp_dir);
    return ok ? 0 : 1;
}

static int cmd_build_android(const char *velo_root, const VlProgram *prog, const char *velo_path, const char *out_dir) {
    if (!vl_valid_bundle_id(prog->id)) {
        fprintf(stderr, "veloc: invalid app id '%s' (allowed [A-Za-z0-9._-])\n", prog->id);
        return 1;
    }
    const char *ver = prog->version[0] ? prog->version : "1.0.0";
    if (!vl_valid_version(ver)) {
        fprintf(stderr, "veloc: invalid app version '%s' (allowed [0-9._-])\n", ver);
        return 1;
    }
    const char *home = getenv("HOME");
    if (!home) { fprintf(stderr, "veloc: HOME not set\n"); return 1; }
    VlAndroidPaths paths;
    if (!vl_android_paths(&paths, home)) return 1;
    if (ensure_v1_spirv_header(velo_root, paths.glslc) != 0) {
        fprintf(stderr, "veloc: failed compiling Vulkan SPIR-V shaders\n");
        return 1;
    }

    ensure_dir_p(out_dir);
    char out_abs[PATH_MAX];
    if (!realpath(out_dir, out_abs)) snprintf(out_abs, sizeof(out_abs), "%s", out_dir);

    char stem[128];
    vl_sanitize_stem(velo_path, stem, sizeof(stem));

    char stage[PATH_MAX], hdr[PATH_MAX], mf[PATH_MAX];
    if (!vl_make_temp_dir("vl_apk", stage, sizeof(stage))) return 1;
    char d_lib[PATH_MAX], d_cls[PATH_MAX], d_dex[PATH_MAX];
    snprintf(d_lib, sizeof(d_lib), "%s/lib/arm64-v8a", stage);
    snprintf(d_cls, sizeof(d_cls), "%s/classes", stage);
    snprintf(d_dex, sizeof(d_dex), "%s/dex", stage);
    ensure_dir_p(d_lib); ensure_dir_p(d_cls); ensure_dir_p(d_dex);

    snprintf(hdr, sizeof(hdr), "%s/vl_user_app.h", stage);
    if (!vl_codegen_c(prog, hdr)) { vl_rm_rf(stage); return 1; }

    snprintf(mf, sizeof(mf), "%s/AndroidManifest.xml", stage);
    FILE *mfp = fopen(mf, "wb");
    if (!mfp) { vl_rm_rf(stage); return 1; }
    fprintf(mfp,
            "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
            "<manifest xmlns:android=\"http://schemas.android.com/apk/res/android\"\n"
            "    package=\"%s\"\n"
            "    android:versionCode=\"1\"\n"
            "    android:versionName=\"%s\">\n"
            "    <uses-sdk android:minSdkVersion=\"29\" android:targetSdkVersion=\"35\" />\n"
            "    <uses-feature android:name=\"android.hardware.vulkan.version\" android:version=\"0x401000\" android:required=\"true\" />\n"
            "    <uses-permission android:name=\"android.permission.INTERNET\" />\n"
            "    <uses-permission android:name=\"android.permission.VIBRATE\" />\n"
            "    <application android:label=\"", prog->id, ver);
    vl_fprint_xml_esc(mfp, prog->name[0] ? prog->name : stem);
    fprintf(mfp, "\" android:hasCode=\"true\" android:usesCleartextTraffic=\"true\"\n"
            "        android:theme=\"@android:style/Theme.DeviceDefault.NoActionBar\">\n"
            "        <activity android:name=\"com.velo.runtime.VeloUniversalActivity\"\n"
            "            android:exported=\"true\"\n"
            "            android:windowSoftInputMode=\"adjustResize\"\n"
            "            android:configChanges=\"orientation|screenSize|screenLayout|keyboardHidden\">\n"
            "            <intent-filter>\n"
            "                <action android:name=\"android.intent.action.MAIN\" />\n"
            "                <category android:name=\"android.intent.category.LAUNCHER\" />\n"
            "            </intent-filter>\n"
            "        </activity>\n"
            "    </application>\n"
            "</manifest>\n");
    fclose(mfp);

    const char *bt = paths.tools, *plat = paths.platform, *clang = paths.clang;
    const char *sysroot = paths.sysroot;
    char sys_arg[600], apk_out[PATH_MAX];
    snprintf(sys_arg, sizeof(sys_arg), "--sysroot=%s", sysroot);
    snprintf(apk_out, sizeof(apk_out), "%s/%s.apk", out_abs, stem);

    char inc_gen[PATH_MAX], inc_rt[PATH_MAX], src_an[PATH_MAX], so_out[PATH_MAX];
    char java_src[PATH_MAX], d8_bin[PATH_MAX], aapt2_bin[PATH_MAX], unaligned[PATH_MAX];
    char dex_f[PATH_MAX], zipalign_bin[PATH_MAX], aligned[PATH_MAX], apksigner_bin[PATH_MAX], ks_p[PATH_MAX];
    snprintf(inc_gen, sizeof(inc_gen), "%s/gen", velo_root);
    snprintf(inc_rt, sizeof(inc_rt), "%s/runtime", velo_root);
    snprintf(src_an, sizeof(src_an), "%s/runtime/vl_platform_android.c", velo_root);
    snprintf(so_out, sizeof(so_out), "%s/lib/arm64-v8a/libvelov1.so", stage);
    snprintf(java_src, sizeof(java_src), "%s/android/src/com/velo/runtime/VeloUniversalActivity.java", velo_root);
    snprintf(d8_bin, sizeof(d8_bin), "%s/d8", bt);
    snprintf(aapt2_bin, sizeof(aapt2_bin), "%s/aapt2", bt);
    snprintf(unaligned, sizeof(unaligned), "%s/unaligned.apk", stage);
    snprintf(dex_f, sizeof(dex_f), "%s/dex/classes.dex", stage);
    snprintf(zipalign_bin, sizeof(zipalign_bin), "%s/zipalign", bt);
    snprintf(aligned, sizeof(aligned), "%s/aligned.apk", stage);
    snprintf(apksigner_bin, sizeof(apksigner_bin), "%s/apksigner", bt);
    snprintf(ks_p, sizeof(ks_p), "%s/.android/debug.keystore", home);

    int rc = 1;
    const char *cc_argv[] = {
        clang, sys_arg, "-shared", "-fPIC", "-O3", "-flto", "-std=c11", "-Wall", "-Wextra",
        "-I", stage, "-I", inc_gen, "-I", inc_rt, src_an,
        "-lvulkan", "-landroid", "-llog", "-lm", "-s", "-Wl,--gc-sections", "-o", so_out, NULL
    };
    if (vl_exec_argv(cc_argv, NULL) != 0) goto done;

    const char *jc_argv[] = { "javac", "--release", "11", "-classpath", plat, "-d", d_cls, java_src, NULL };
    if (vl_exec_argv(jc_argv, NULL) != 0) goto done;

    char pkg_dir[PATH_MAX];
    snprintf(pkg_dir, sizeof(pkg_dir), "%s/com/velo/runtime", d_cls);
    DIR *dirp = opendir(pkg_dir);
    if (!dirp) goto done;
    const char *d8_argv[48];
    char class_paths[32][PATH_MAX];
    int n_d8 = 0, n_cls = 0;
    d8_argv[n_d8++] = d8_bin;
    d8_argv[n_d8++] = "--min-api"; d8_argv[n_d8++] = "29";
    d8_argv[n_d8++] = "--lib"; d8_argv[n_d8++] = plat;
    d8_argv[n_d8++] = "--output"; d8_argv[n_d8++] = d_dex;
    struct dirent *de;
    while ((de = readdir(dirp)) != NULL && n_cls < 32 && n_d8 < 46) {
        size_t nl = strlen(de->d_name);
        if (nl > 6 && strcmp(de->d_name + nl - 6, ".class") == 0) {
            snprintf(class_paths[n_cls], sizeof(class_paths[n_cls]), "%s/%s", pkg_dir, de->d_name);
            d8_argv[n_d8++] = class_paths[n_cls++];
        }
    }
    closedir(dirp);
    d8_argv[n_d8] = NULL;
    if (n_cls == 0 || vl_exec_argv(d8_argv, NULL) != 0) goto done;

    const char *aa_argv[] = { aapt2_bin, "link", "-o", unaligned, "--manifest", mf, "-I", plat, NULL };
    if (vl_exec_argv(aa_argv, NULL) != 0) goto done;

    const char *py_argv[] = {
        "python3", "-c",
        "import sys, zipfile; z=zipfile.ZipFile(sys.argv[1],'a'); "
        "z.write(sys.argv[2],'classes.dex',zipfile.ZIP_DEFLATED); "
        "z.write(sys.argv[3],'lib/arm64-v8a/libvelov1.so',zipfile.ZIP_DEFLATED); z.close()",
        unaligned, dex_f, so_out, NULL
    };
    if (vl_exec_argv(py_argv, NULL) != 0) goto done;

    const char *za_argv[] = { zipalign_bin, "-f", "-p", "4", unaligned, aligned, NULL };
    if (vl_exec_argv(za_argv, NULL) != 0) goto done;

    // Fresh SDK installations may never have run Android Studio or Gradle.
    // Keep the fallback key inside the private staging directory.
    if (access(ks_p, F_OK) != 0) {
        if (errno != ENOENT) { perror(ks_p); goto done; }
        if (snprintf(ks_p, sizeof(ks_p), "%s/debug.keystore", stage) >= (int)sizeof(ks_p)) goto done;
        fprintf(stderr, "veloc: using a temporary Android debug key for this build\n");
        const char *key_argv[] = {
            "keytool", "-genkeypair", "-keystore", ks_p, "-alias", "androiddebugkey",
            "-storepass", "android", "-keypass", "android", "-keyalg", "RSA", "-keysize", "2048",
            "-validity", "10000", "-dname", "CN=Android Debug,O=Android,C=US", "-noprompt", NULL
        };
        if (vl_exec_argv(key_argv, NULL) != 0) goto done;
    }
    const char *as_argv[] = {
        apksigner_bin, "sign", "--ks", ks_p, "--ks-pass", "pass:android",
        "--key-pass", "pass:android", "--out", apk_out, aligned, NULL
    };
    if (vl_exec_argv(as_argv, NULL) != 0) goto done;
    const char *verify_argv[] = { apksigner_bin, "verify", apk_out, NULL };
    if (vl_exec_argv(verify_argv, NULL) == 0) rc = 0;

done:
    vl_rm_rf(stage);
    if (rc == 0) {
        struct stat st;
        if (stat(apk_out, &st) == 0) {
            printf("veloc: built signed Android APK -> %s (%.1f KB)\n", apk_out, (double)st.st_size / 1024.0);
        } else {
            printf("veloc: built signed Android APK -> %s\n", apk_out);
        }
    }
    return rc;
}

static int cmd_build_ios(const char *velo_root, const VlProgram *prog, const char *velo_path, const char *out_dir) {
    if (!vl_valid_bundle_id(prog->id)) {
        fprintf(stderr, "veloc: invalid iOS bundle id '%s' (allowed [A-Za-z0-9._-])\n", prog->id);
        return 1;
    }
    const char *ver = prog->version[0] ? prog->version : "1.0.0";
    if (!vl_valid_version(ver)) {
        fprintf(stderr, "veloc: invalid app version '%s' (allowed [0-9._-])\n", ver);
        return 1;
    }

    ensure_dir_p(out_dir);
    char out_abs[PATH_MAX];
    if (!realpath(out_dir, out_abs)) snprintf(out_abs, sizeof(out_abs), "%s", out_dir);

    char stem[128];
    vl_sanitize_stem(velo_path, stem, sizeof(stem));

    char stage[PATH_MAX], hdr[PATH_MAX], plist[PATH_MAX], yml[PATH_MAX];
    if (!vl_make_temp_dir("vl_ios", stage, sizeof(stage))) return 1;

    snprintf(hdr, sizeof(hdr), "%s/vl_user_app.h", stage);
    if (!vl_codegen_c(prog, hdr)) { vl_rm_rf(stage); return 1; }

    snprintf(plist, sizeof(plist), "%s/Info.plist", stage);
    FILE *pf = fopen(plist, "wb");
    if (!pf) { vl_rm_rf(stage); return 1; }
    fprintf(pf,
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
            "<plist version=\"1.0\">\n"
            "<dict>\n"
            "    <key>CFBundleDevelopmentRegion</key><string>en</string>\n"
            "    <key>CFBundleDisplayName</key><string>");
    vl_fprint_xml_esc(pf, prog->name[0] ? prog->name : stem);
    fprintf(pf,
            "</string>\n"
            "    <key>CFBundleExecutable</key><string>$(EXECUTABLE_NAME)</string>\n"
            "    <key>CFBundleIdentifier</key><string>$(PRODUCT_BUNDLE_IDENTIFIER)</string>\n"
            "    <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>\n"
            "    <key>CFBundleName</key><string>$(PRODUCT_NAME)</string>\n"
            "    <key>CFBundlePackageType</key><string>APPL</string>\n"
            "    <key>CFBundleShortVersionString</key><string>%s</string>\n"
            "    <key>CFBundleVersion</key><string>1</string>\n"
            "    <key>LSRequiresIPhoneOS</key><true/>\n"
            "    <key>NSAppTransportSecurity</key>\n"
            "    <dict><key>NSAllowsArbitraryLoads</key><true/></dict>\n"
            "    <key>UIApplicationSceneManifest</key>\n"
            "    <dict>\n"
            "        <key>UIApplicationSupportsMultipleScenes</key><false/>\n"
            "        <key>UISceneConfigurations</key>\n"
            "        <dict>\n"
            "            <key>UIWindowSceneSessionRoleApplication</key>\n"
            "            <array><dict>\n"
            "                <key>UISceneConfigurationName</key><string>Default Configuration</string>\n"
            "                <key>UISceneDelegateClassName</key><string>VeloAppSceneDelegate</string>\n"
            "            </dict></array>\n"
            "        </dict>\n"
            "    </dict>\n"
            "    <key>UILaunchScreen</key><dict/>\n"
            "    <key>UISupportedInterfaceOrientations</key>\n"
            "    <array>\n"
            "        <string>UIInterfaceOrientationPortrait</string>\n"
            "        <string>UIInterfaceOrientationLandscapeLeft</string>\n"
            "        <string>UIInterfaceOrientationLandscapeRight</string>\n"
            "    </array>\n"
            "</dict>\n"
            "</plist>\n", ver);
    fclose(pf);

    snprintf(yml, sizeof(yml), "%s/project.yml", stage);
    FILE *yf = fopen(yml, "wb");
    if (!yf) { vl_rm_rf(stage); return 1; }
    const char *team = getenv("VELO_IOS_TEAM");
    if (!team || !team[0]) team = getenv("DEVELOPMENT_TEAM");
    fprintf(yf,
            "name: VeloApp\n"
            "options:\n"
            "  bundleIdPrefix: com.velo\n"
            "  deploymentTarget:\n"
            "    iOS: \"16.0\"\n"
            "settings:\n"
            "  base:\n"
            "    CODE_SIGN_STYLE: Automatic\n"
            "    IPHONEOS_DEPLOYMENT_TARGET: \"16.0\"\n"
            "    TARGETED_DEVICE_FAMILY: \"1,2\"\n"
            "    CLANG_ENABLE_OBJC_ARC: YES\n");
    if (team && team[0]) {
        fprintf(yf, "    DEVELOPMENT_TEAM: %s\n", team);
    }
    fprintf(yf,
            "targets:\n"
            "  VeloApp:\n"
            "    type: application\n"
            "    platform: iOS\n"
            "    sources:\n"
            "      - path: \"%s/runtime/vl_platform_apple.m\"\n"
            "    settings:\n"
            "      base:\n"
            "        PRODUCT_NAME: \"%s\"\n"
            "        PRODUCT_BUNDLE_IDENTIFIER: \"%s\"\n"
            "        INFOPLIST_FILE: \"%s/Info.plist\"\n"
            "        HEADER_SEARCH_PATHS:\n"
            "          - \"%s\"\n"
            "          - \"%s/runtime\"\n"
            "    dependencies:\n"
            "      - sdk: Metal.framework\n"
            "      - sdk: QuartzCore.framework\n"
            "      - sdk: UIKit.framework\n"
            "      - sdk: CoreGraphics.framework\n"
            "      - sdk: CoreText.framework\n"
            "      - sdk: Foundation.framework\n"
            "      - sdk: AudioToolbox.framework\n",
            velo_root, stem, prog->id, stage, stage, velo_root);
    fclose(yf);

    char dd_dir[PATH_MAX], built_app[PATH_MAX], dst_app[PATH_MAX];
    snprintf(dd_dir, sizeof(dd_dir), "%s/dd", stage);
    snprintf(built_app, sizeof(built_app), "%s/Build/Products/Release-iphoneos/%s.app", dd_dir, stem);
    snprintf(dst_app, sizeof(dst_app), "%s/%s.app", out_abs, stem);

    int rc = 1;
    const char *xg_argv[] = { "xcodegen", "generate", NULL };
    if (vl_exec_argv(xg_argv, stage) != 0) goto done;

    const char *xb_argv[] = {
        "xcodebuild", "-project", "VeloApp.xcodeproj", "-scheme", "VeloApp",
        "-configuration", "Release", "-destination", "generic/platform=iOS",
        "-derivedDataPath", dd_dir, "-allowProvisioningUpdates", "build", NULL
    };
    if (vl_exec_argv(xb_argv, stage) != 0) goto done;

    vl_rm_rf(dst_app);
    const char *cp_argv[] = { "cp", "-R", built_app, dst_app, NULL };
    if (vl_exec_argv(cp_argv, NULL) == 0) rc = 0;

done:
    vl_rm_rf(stage);
    if (rc == 0) printf("veloc: built signed iOS app -> %s\n", dst_app);
    return rc;
}

static int cmd_headless(const char *velo_root, const VlProgram *prog, int frames) {
    char tmp_dir[PATH_MAX];
    if (!vl_make_temp_dir("vl_hd", tmp_dir, sizeof(tmp_dir))) return 1;

    char hdr[PATH_MAX], main_c[PATH_MAX], bin_p[PATH_MAX], inc_rt[PATH_MAX];
    snprintf(hdr, sizeof(hdr), "%s/vl_user_app.h", tmp_dir);
    snprintf(main_c, sizeof(main_c), "%s/vl_headless.c", tmp_dir);
    snprintf(bin_p, sizeof(bin_p), "%s/vl_headless", tmp_dir);
    snprintf(inc_rt, sizeof(inc_rt), "%s/runtime", velo_root);

    if (!vl_codegen_c(prog, hdr)) { vl_rm_rf(tmp_dir); return 1; }

    FILE *mf = fopen(main_c, "wb");
    if (!mf) { vl_rm_rf(tmp_dir); return 1; }
    fprintf(mf,
            "#define VELO_HEADLESS 1\n"
            "#include \"vl_user_app.h\"\n\n"
            "int main(void) {\n"
            "    VlUiCtx ui;\n"
            "    vl_app_init();\n"
            "    for (int f = 0; f < %d; f++) {\n"
            "        vl_scene_begin_frame();\n"
            "        vl_app_update(1.0f / 60.0f);\n"
            "        vl_app_draw3d();\n"
            "        vl_app_build_ui(&ui);\n"
            "    }\n"
            "    printf(\"VELO_HEADLESS_OK frames=%d draw3d=%%d ui_nodes=%%d\\n\", g_vl_scene.draw3d_count, ui.count);\n"
            "    return 0;\n"
            "}\n",
            frames, frames);
    fclose(mf);

    int rc = 1;
    const char *cc_argv[] = {
        host_cc(), "-O3", "-Wall", "-Wextra", "-Werror", "-std=c11",
        "-I", tmp_dir, "-I", inc_rt, main_c, "-lm", "-o", bin_p, NULL
    };
    if (vl_exec_argv(cc_argv, NULL) == 0) {
        const char *run_argv[] = { bin_p, NULL };
        if (vl_exec_argv(run_argv, NULL) == 0) rc = 0;
    }
    vl_rm_rf(tmp_dir);
    return rc;
}

static int cmd_build_cli(const char *velo_root, const VlProgram *prog, const char *velo_path, const char *out_dir) {
    ensure_dir_p(out_dir);
    char stem[128];
    vl_sanitize_stem(velo_path, stem, sizeof(stem));

    char tmp_dir[PATH_MAX];
    if (!vl_make_temp_dir("vl_cli", tmp_dir, sizeof(tmp_dir))) return 1;

    char hdr[PATH_MAX], main_c[PATH_MAX], bin_p[PATH_MAX], inc_rt[PATH_MAX];
    snprintf(hdr, sizeof(hdr), "%s/vl_user_app.h", tmp_dir);
    snprintf(main_c, sizeof(main_c), "%s/vl_cli_main.c", tmp_dir);
    snprintf(bin_p, sizeof(bin_p), "%s/%s", out_dir, stem);
    snprintf(inc_rt, sizeof(inc_rt), "%s/runtime", velo_root);

    if (!vl_codegen_c(prog, hdr)) { vl_rm_rf(tmp_dir); return 1; }

    FILE *mf = fopen(main_c, "wb");
    if (!mf) { vl_rm_rf(tmp_dir); return 1; }
    fprintf(mf,
            "#define VELO_HEADLESS 1\n"
            "#include \"vl_user_app.h\"\n\n"
            "int main(void) {\n"
            "    vl_app_init();\n"
            "    return 0;\n"
            "}\n");
    fclose(mf);

    int rc = 1;
    const char *cc_argv[] = {
        host_cc(), "-O3", "-Wall", "-Wextra", "-Werror", "-std=c11",
        "-I", tmp_dir, "-I", inc_rt, main_c, "-lm", "-o", bin_p, NULL
    };
    if (vl_exec_argv(cc_argv, NULL) == 0) {
        rc = 0;
        printf("veloc: built native CLI -> %s\n", bin_p);
    }
    vl_rm_rf(tmp_dir);
    return rc;
}

static void print_usage(void) {
    fprintf(stderr,
            "Velo 1.0 Compiler & Build CLI\n"
            "Usage:\n"
            "  veloc version\n"
            "  veloc new <dir> [--template app|game3d|game2d]\n"
            "  veloc check <file.velo>\n"
            "  veloc emit <file.velo> -o <out.h>\n"
            "  veloc build <file.velo> --target <web|macos|ios|android|cli> [-o <out_dir>]\n"
            "  veloc run <file.velo> --headless [--frames N]\n"
            "  veloc test\n");
}

int main(int argc, char **argv) {
    if (argc < 2) { print_usage(); return 1; }
    const char *cmd = argv[1];
    char velo_root[PATH_MAX];
    find_velo_root(argv[0], velo_root, sizeof(velo_root));

    if (strcmp(cmd, "version") == 0 || strcmp(cmd, "--version") == 0) {
        printf("Velo 1.0.0 (targets: macos, ios, android, web, cli, headless)\n");
        return 0;
    }

    if (strcmp(cmd, "test") == 0) {
        const char *t_argv[] = { "./tests/run_tests.sh", NULL };
        return vl_exec_argv(t_argv, velo_root) == 0 ? 0 : 1;
    }

    if (strcmp(cmd, "new") == 0) {
        if (argc < 3) { print_usage(); return 1; }
        const char *tmpl = "app";
        for (int i = 3; i + 1 < argc; i++) {
            if (strcmp(argv[i], "--template") == 0) tmpl = argv[i + 1];
        }
        return cmd_new(argv[2], tmpl);
    }

    if (argc < 3) { print_usage(); return 1; }
    const char *velo_path = argv[2];
    size_t src_len = 0;
    char *src = cli_read_file(velo_path, &src_len);
    if (!src) return 1;

    if (velo_is_legacy_source(src)) {
        free(src);
        return velo_legacy_main(argc, argv);
    }

    VlArena arena = {0};
    VlProgram prog;
    bool ok = compile_v1_frontend(&arena, velo_path, src, &prog);
    free(src);
    if (!ok) {
        vl_arena_free(&arena);
        return 1;
    }

    int rc = 0;
    if (strcmp(cmd, "check") == 0) {
        printf("veloc: OK '%s' (%s) — %d enums, %d structs, %d meshes, %d states, %d fns, %d hooks, %d ui_roots\n",
               prog.name, prog.id, prog.enum_count, prog.struct_count, prog.mesh_count,
               prog.state_count, prog.func_count, prog.hook_count, prog.ui_root_count);
    } else if (strcmp(cmd, "emit") == 0) {
        const char *out_h = "gen/vl_user_app.h";
        for (int i = 3; i + 1 < argc; i++) {
            if (strcmp(argv[i], "-o") == 0) out_h = argv[i + 1];
        }
        rc = vl_codegen_c(&prog, out_h) ? 0 : 1;
        if (rc == 0) printf("veloc: emitted %s\n", out_h);
    } else if (strcmp(cmd, "run") == 0) {
        bool headless = false;
        int frames = 5;
        for (int i = 3; i < argc; i++) {
            if (strcmp(argv[i], "--headless") == 0) headless = true;
            else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) frames = atoi(argv[++i]);
        }
        if (headless) {
            rc = cmd_headless(velo_root, &prog, frames > 0 ? frames : 5);
        } else {
            char tmp_dir[PATH_MAX], bin_p[PATH_MAX];
            if (!vl_make_temp_dir("vl_run", tmp_dir, sizeof(tmp_dir))) { rc = 1; }
            else {
                rc = cmd_build_macos(velo_root, &prog, velo_path, tmp_dir, bin_p, sizeof(bin_p));
                if (rc == 0) {
                    const char *r_argv[] = { bin_p, NULL };
                    rc = vl_exec_argv(r_argv, NULL) == 0 ? 0 : 1;
                }
                vl_rm_rf(tmp_dir);
            }
        }
    } else if (strcmp(cmd, "build") == 0) {
        const char *target = NULL;
        const char *out_dir = NULL;
        for (int i = 3; i + 1 < argc; i++) {
            if (strcmp(argv[i], "--target") == 0) target = argv[i + 1];
            else if (strcmp(argv[i], "-o") == 0) out_dir = argv[i + 1];
        }
        if (!target) { fprintf(stderr, "veloc: --target <web|macos|ios|android|cli> required\n"); rc = 1; }
        else if (strcmp(target, "web") == 0) {
            char dir_buf[PATH_MAX];
            snprintf(dir_buf, sizeof(dir_buf), "%s", out_dir ? out_dir : "./dist_web");
            ensure_dir_p(dir_buf);
            char html_p[PATH_MAX];
            snprintf(html_p, sizeof(html_p), "%s/index.html", dir_buf);
            rc = vl_codegen_js(&prog, html_p) ? 0 : 1;
            if (rc == 0) printf("veloc: built standalone web app -> %s\n", html_p);
        } else if (strcmp(target, "macos") == 0) {
            rc = cmd_build_macos(velo_root, &prog, velo_path, out_dir ? out_dir : "./dist_macos", NULL, 0);
        } else if (strcmp(target, "cli") == 0) {
            rc = cmd_build_cli(velo_root, &prog, velo_path, out_dir ? out_dir : "./dist_cli");
        } else if (strcmp(target, "android") == 0) {
            rc = cmd_build_android(velo_root, &prog, velo_path, out_dir ? out_dir : "./dist_android");
        } else if (strcmp(target, "ios") == 0) {
            rc = cmd_build_ios(velo_root, &prog, velo_path, out_dir ? out_dir : "./dist_ios");
        } else {
            fprintf(stderr, "veloc: unknown target '%s' (expected web|macos|ios|android|cli)\n", target);
            rc = 1;
        }
    } else {
        print_usage();
        rc = 1;
    }

    vl_arena_free(&arena);
    return rc;
}
