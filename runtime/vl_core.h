#if defined(__linux__) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE 1
#endif
/*
 * vl_core.h — Velo 1.0 Universal Zero-Dependency C11 Runtime Core
 * Shared by headless runner, macOS Metal, iOS Metal, and Android Vulkan backends.
 */
#ifndef VL_CORE_H
#define VL_CORE_H

#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ---------------- Core Value Types ---------------- */
typedef struct { float x, y; } vl_vec2;
typedef struct { float x, y, z; } vl_vec3;
typedef struct { float x, y, z, w; } vl_vec4;
typedef vl_vec4 vl_color;
typedef struct { float c[4][4]; } vl_mat4;
#define VL_STR_CAP 512
typedef struct { char s[VL_STR_CAP]; } vl_str;

/* ---------------- Vector & Color Helpers ---------------- */
static inline vl_vec2 vl_vec2_make(float x, float y) { return (vl_vec2){x, y}; }
static inline vl_vec3 vl_vec3_make(float x, float y, float z) { return (vl_vec3){x, y, z}; }
static inline vl_vec4 vl_vec4_make(float x, float y, float z, float w) { return (vl_vec4){x, y, z, w}; }
static inline vl_vec4 vl_rgb(float r, float g, float b) { return (vl_vec4){r, g, b, 1.0f}; }
static inline vl_vec4 vl_rgba(float r, float g, float b, float a) { return (vl_vec4){r, g, b, a}; }
static inline vl_vec4 vl_color_hex(uint32_t rgba) {
    return (vl_vec4){
        (float)((rgba >> 24) & 0xFFu) / 255.0f,
        (float)((rgba >> 16) & 0xFFu) / 255.0f,
        (float)((rgba >>  8) & 0xFFu) / 255.0f,
        (float)(rgba & 0xFFu) / 255.0f
    };
}

static inline vl_vec2 vl_vec2_add(vl_vec2 a, vl_vec2 b) { return (vl_vec2){a.x + b.x, a.y + b.y}; }
static inline vl_vec2 vl_vec2_sub(vl_vec2 a, vl_vec2 b) { return (vl_vec2){a.x - b.x, a.y - b.y}; }
static inline vl_vec2 vl_vec2_mul(vl_vec2 a, vl_vec2 b) { return (vl_vec2){a.x * b.x, a.y * b.y}; }
static inline vl_vec2 vl_vec2_scale(vl_vec2 a, float s) { return (vl_vec2){a.x * s, a.y * s}; }
static inline float vl_vec2_dot(vl_vec2 a, vl_vec2 b) { return a.x * b.x + a.y * b.y; }
static inline float vl_vec2_len(vl_vec2 a) { return sqrtf(a.x * a.x + a.y * a.y); }
static inline vl_vec2 vl_vec2_norm(vl_vec2 a) {
    float l = vl_vec2_len(a);
    return (l > 1e-6f) ? vl_vec2_scale(a, 1.0f / l) : (vl_vec2){0.0f, 0.0f};
}
static inline vl_vec2 vl_vec2_lerp(vl_vec2 a, vl_vec2 b, float t) {
    return (vl_vec2){a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
}

static inline vl_vec3 vl_vec3_add(vl_vec3 a, vl_vec3 b) { return (vl_vec3){a.x + b.x, a.y + b.y, a.z + b.z}; }
static inline vl_vec3 vl_vec3_sub(vl_vec3 a, vl_vec3 b) { return (vl_vec3){a.x - b.x, a.y - b.y, a.z - b.z}; }
static inline vl_vec3 vl_vec3_mul(vl_vec3 a, vl_vec3 b) { return (vl_vec3){a.x * b.x, a.y * b.y, a.z * b.z}; }
static inline vl_vec3 vl_vec3_scale(vl_vec3 a, float s) { return (vl_vec3){a.x * s, a.y * s, a.z * s}; }
static inline float vl_vec3_dot(vl_vec3 a, vl_vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline vl_vec3 vl_vec3_cross(vl_vec3 a, vl_vec3 b) {
    return (vl_vec3){a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
static inline float vl_vec3_len(vl_vec3 a) { return sqrtf(a.x * a.x + a.y * a.y + a.z * a.z); }
static inline vl_vec3 vl_vec3_norm(vl_vec3 a) {
    float l = vl_vec3_len(a);
    return (l > 1e-6f) ? vl_vec3_scale(a, 1.0f / l) : (vl_vec3){0.0f, 1.0f, 0.0f};
}
static inline vl_vec3 vl_vec3_lerp(vl_vec3 a, vl_vec3 b, float t) {
    return (vl_vec3){a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
}

static inline vl_vec4 vl_vec4_add(vl_vec4 a, vl_vec4 b) { return (vl_vec4){a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w}; }
static inline vl_vec4 vl_vec4_sub(vl_vec4 a, vl_vec4 b) { return (vl_vec4){a.x - b.x, a.y - b.y, a.z - b.z, a.w - b.w}; }
static inline vl_vec4 vl_vec4_scale(vl_vec4 a, float s) { return (vl_vec4){a.x * s, a.y * s, a.z * s, a.w * s}; }
static inline vl_vec4 vl_vec4_lerp(vl_vec4 a, vl_vec4 b, float t) {
    return (vl_vec4){a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t};
}

/* ---------------- Scalar Math ---------------- */
static inline float vl_sin(float x) { return sinf(x); }
static inline float vl_cos(float x) { return cosf(x); }
static inline float vl_tan(float x) { return tanf(x); }
static inline float vl_sqrt(float x) { return sqrtf(x > 0.0f ? x : 0.0f); }
static inline float vl_abs(float x) { return fabsf(x); }
static inline int vl_iabs(int x) { return x < 0 ? -x : x; }
static inline float vl_min(float a, float b) { return a < b ? a : b; }
static inline float vl_max(float a, float b) { return a > b ? a : b; }
static inline int vl_imin(int a, int b) { return a < b ? a : b; }
static inline int vl_imax(int a, int b) { return a > b ? a : b; }
static inline int vl_imin3(int a, int b, int c) {
    int m = a < b ? a : b;
    return m < c ? m : c;
}
static inline int vl_band(int a, int b) { return (int)((uint32_t)a & (uint32_t)b); }
static inline int vl_bor(int a, int b) { return (int)((uint32_t)a | (uint32_t)b); }
static inline int vl_bxor(int a, int b) { return (int)((uint32_t)a ^ (uint32_t)b); }
static inline int vl_bnot(int a) { return (int)(~(uint32_t)a); }
static inline int vl_shl(int a, int n) { return (int)((uint32_t)a << ((uint32_t)n & 31u)); }
static inline int vl_shr(int a, int n) { return (int)((uint32_t)a >> ((uint32_t)n & 31u)); }
static inline int vl_popcount(int a) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_popcount((uint32_t)a);
#else
    uint32_t v = (uint32_t)a;
    v = v - ((v >> 1) & 0x55555555u);
    v = (v & 0x33333333u) + ((v >> 2) & 0x33333333u);
    return (int)((((v + (v >> 4)) & 0x0F0F0F0Fu) * 0x01010101u) >> 24);
#endif
}
static inline float vl_clamp(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }
static inline int vl_iclamp(int x, int lo, int hi) { return x < lo ? lo : (x > hi ? hi : x); }
static inline int vl_idx(int i, int n) {
#if defined(__GNUC__) || defined(__clang__)
    if (__builtin_expect((unsigned)i < (unsigned)n, 1)) return i;
#else
    if ((unsigned)i < (unsigned)n) return i;
#endif
    fprintf(stderr, "Velo: array index %d out of bounds for length %d\n", i, n);
    exit(EXIT_FAILURE);
}
static inline bool vl_starts_ci(const char *s, const char *pfx) {
    for (size_t i = 0; pfx[i]; i++) {
        unsigned char a = (unsigned char)s[i], b = (unsigned char)pfx[i];
        if (!a) return false;
        if (a >= 'A' && a <= 'Z') a = (unsigned char)(a + ('a' - 'A'));
        if (a != b) return false;
    }
    return true;
}
static inline bool vl_url_is_http(const char *u) {
    if (!u) return false;
    return vl_starts_ci(u, "http://") || vl_starts_ci(u, "https://");
}
static inline float vl_lerp(float a, float b, float t) { return a + (b - a) * t; }
static inline float vl_floor(float x) { return floorf(x); }
static inline float vl_ceil(float x) { return ceilf(x); }
static inline float vl_pow(float a, float b) { return powf(a, b); }
static inline float vl_atan2(float y, float x) { return atan2f(y, x); }
static inline int vl_to_int(float x) { return (int)x; }
static inline float vl_to_float(int x) { return (float)x; }

/* ---------------- String Helpers ---------------- */
// String values are copied into state and UI nodes. Never return a partial UTF-8 sequence.
static inline vl_str vl_string_overflow(void) {
    fprintf(stderr, "Velo: string exceeds %d UTF-8 bytes\n", VL_STR_CAP - 1);
    return (vl_str){0};
}
static inline vl_str vl_str_from(const char *s) {
    vl_str out = {0};
    if (!s) return out;
    size_t len = strlen(s);
    if (len >= sizeof(out.s)) return vl_string_overflow();
    memcpy(out.s, s, len + 1);
    return out;
}
static inline bool vl_str_eq(vl_str a, vl_str b) { return strcmp(a.s, b.s) == 0; }
static inline int vl_str_len(vl_str a) { return (int)strlen(a.s); }
static inline bool vl_str_eq_p(const vl_str *a, const vl_str *b) { return strcmp(a->s, b->s) == 0; }
static inline int vl_str_len_p(const vl_str *a) {
    size_t n = strlen(a->s);
    return n < sizeof(a->s) ? (int)n : (int)(sizeof(a->s) - 1);
}
static inline int vl_str_byte_p(const vl_str *a, int i) {
    if ((unsigned)i >= sizeof(a->s)) return 0;
    return (int)(unsigned char)a->s[i];
}
static inline int vl_str_byte(vl_str a, int i) { return vl_str_byte_p(&a, i); }
static inline int vl_str_levenshtein_p(const vl_str *sa, const vl_str *sb) {
    const unsigned char *p = (const unsigned char *)sa->s;
    const unsigned char *t = (const unsigned char *)sb->s;
    int m = (int)strlen((const char *)p);
    int n = (int)strlen((const char *)t);
    int pre = 0;
    while (pre < m && pre < n && p[pre] == t[pre]) pre++;
    p += pre; t += pre; m -= pre; n -= pre;
    while (m > 0 && n > 0 && p[m - 1] == t[n - 1]) { m--; n--; }
    if (m > n) {
        const unsigned char *tmp_s = p; p = t; t = tmp_s;
        int tmp_n = m; m = n; n = tmp_n;
    }
    if (m == 0) return n;
    if (m <= 64) {
        uint64_t peq[256] = {0};
        for (int i = 0; i < m; i++) peq[p[i]] |= (1ULL << i);
        uint64_t mask = 1ULL << (m - 1);
        uint64_t vp = ~0ULL, vn = 0ULL;
        int score = m;
        for (int j = 0; j < n; j++) {
            uint8_t c = t[j];
            uint64_t eq = peq[c];
            uint64_t xv = eq | vn;
            uint64_t xh = (((eq & vp) + vp) ^ vp) | eq;
            uint64_t ph = vn | ~(xh | vp);
            uint64_t mh = vp & xh;
            if (ph & mask) score++;
            else if (mh & mask) score--;
            ph = (ph << 1) | 1ULL;
            mh = (mh << 1);
            vp = mh | ~(xv | ph);
            vn = ph & xv;
        }
        return score;
    }
    /* Scalar Hirschberg-style single-row DP for longer strings (65 bytes and up) */
    int row[VL_STR_CAP];
    for (int i = 0; i <= m; i++) row[i] = i;
    for (int j = 1; j <= n; j++) {
        uint8_t tc = t[j - 1];
        int prev = row[0];
        row[0] = j;
        for (int i = 1; i <= m; i++) {
            int cur = row[i];
            int cost = (p[i - 1] == tc) ? prev : (vl_imin3(prev, cur, row[i - 1]) + 1);
            row[i] = cost;
            prev = cur;
        }
    }
    return row[m];
}
static inline int vl_str_levenshtein(vl_str a, vl_str b) { return vl_str_levenshtein_p(&a, &b); }
static inline vl_str vl_str_concat(vl_str a, vl_str b) {
    vl_str out = {0};
    size_t la = strlen(a.s), lb = strlen(b.s);
    if (la + lb >= sizeof(out.s)) return vl_string_overflow();
    memcpy(out.s, a.s, la);
    memcpy(out.s + la, b.s, lb + 1);
    return out;
}
#ifdef __GNUC__
__attribute__((format(printf, 1, 2)))
#endif
static inline vl_str vl_str_fmt(const char *fmt, ...) {
    vl_str out = {0};
    va_list ap;
    va_start(ap, fmt);
    int len = vsnprintf(out.s, sizeof(out.s), fmt, ap);
    va_end(ap);
    if (len < 0 || (size_t)len >= sizeof(out.s)) return vl_string_overflow();
    return out;
}

/* ---------------- RNG ---------------- */
static uint32_t g_vl_rng_state = 0x13579BDFu;
static inline void vl_srand(int seed) {
    g_vl_rng_state = seed != 0 ? (uint32_t)seed : 0x13579BDFu;
}
static inline float vl_rand(void) {
    g_vl_rng_state = g_vl_rng_state * 1664525u + 1013904223u;
    return (float)(g_vl_rng_state & 0x00FFFFFFu) / 16777216.0f;
}
static inline float vl_rand_range(float a, float b) { return a + (b - a) * vl_rand(); }
static inline int vl_rand_int(int a, int b) {
    if (b <= a) return a;
    uint64_t span = (uint64_t)(int64_t)b - (uint64_t)(int64_t)a + 1ULL;
    uint64_t off = (uint64_t)((double)vl_rand() * (double)span);
    if (off >= span) off = span - 1ULL;
    return (int)((int64_t)a + (int64_t)off);
}

/* ---------------- 3D Physics & Collision ---------------- */
static inline bool vl_aabb_overlap(vl_vec3 a_pos, vl_vec3 a_half, vl_vec3 b_pos, vl_vec3 b_half) {
    return fabsf(a_pos.x - b_pos.x) <= (a_half.x + b_half.x) &&
           fabsf(a_pos.y - b_pos.y) <= (a_half.y + b_half.y) &&
           fabsf(a_pos.z - b_pos.z) <= (a_half.z + b_half.z);
}
static inline bool vl_sphere_overlap(vl_vec3 a, float ra, vl_vec3 b, float rb) {
    float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    float r = ra + rb;
    return (dx * dx + dy * dy + dz * dz) <= (r * r);
}

/* ---------------- 3D Scene & 2D Canvas State ---------------- */
#define VL_MAX_DRAW3D 4096
#define VL_MAX_DRAW2D 1024
#define VL_MAX_MESHES 64

typedef enum {
    VL_MESH_CUBE = 0,
    VL_MESH_SPHERE,
    VL_MESH_PLANE,
    VL_MESH_CYLINDER,
    VL_MESH_GLB
} VlMeshSourceKind;

typedef struct {
    const char *name;
    VlMeshSourceKind kind;
    const char *glb_path;
    const float *vertices;
    const uint32_t *indices;
    uint32_t vertex_count, index_count;
} VlMeshSpec;

typedef struct {
    int mesh_id;
    vl_vec3 pos;
    vl_vec3 rot;
    vl_vec3 scale;
    vl_vec4 tint;
} VlDrawCmd3D;

typedef enum {
    VL_DRAW2D_RECT = 0,
    VL_DRAW2D_CIRCLE,
    VL_DRAW2D_LINE,
    VL_DRAW2D_TEXT
} VlDraw2DKind;

typedef struct {
    VlDraw2DKind kind;
    float x, y, w, h, r;
    vl_vec4 color;
    vl_str text;
    float font_size;
} VlDrawCmd2D;

typedef struct {
    vl_vec4 clear_color;
    vl_vec3 cam_pos;
    vl_vec3 cam_target;
    float cam_fov;
    float cam_near;
    float cam_far;
    vl_vec3 sun_pos;
    vl_vec3 sun_target;
    vl_vec4 sun_color;
    float sun_ortho;
    vl_vec3 fill_dir;
    vl_vec4 fill_color;
    vl_vec4 ambient_color;

    VlDrawCmd3D draws3d[VL_MAX_DRAW3D];
    int draw3d_count;

    VlDrawCmd2D draws2d[VL_MAX_DRAW2D];
    int draw2d_count;

    float screen_w;
    float screen_h;
} VlSceneState;

static VlSceneState g_vl_scene = {
    .clear_color = {0.06f, 0.09f, 0.14f, 1.0f},
    .cam_pos = {0.0f, 8.0f, 12.0f},
    .cam_target = {0.0f, 0.0f, 0.0f},
    .cam_fov = 45.0f,
    .cam_near = 0.05f,
    .cam_far = 150.0f,
    .sun_pos = {6.0f, 14.0f, 8.0f},
    .sun_target = {0.0f, 0.0f, 0.0f},
    .sun_color = {2.8f, 2.7f, 2.5f, 1.0f},
    .sun_ortho = 16.0f,
    .fill_dir = {-4.0f, 5.0f, -3.0f},
    .fill_color = {0.45f, 0.55f, 0.72f, 1.0f},
    .ambient_color = {0.22f, 0.27f, 0.35f, 1.0f},
    .draw3d_count = 0,
    .draw2d_count = 0,
    .screen_w = 1280.0f,
    .screen_h = 800.0f,
};

static inline void vl_scene_begin_frame(void) {
    g_vl_scene.draw3d_count = 0;
    g_vl_scene.draw2d_count = 0;
}
static inline void vl_scene_clear(vl_vec4 col) { g_vl_scene.clear_color = col; }
static inline void vl_scene_camera(vl_vec3 pos, vl_vec3 target, float fov) {
    g_vl_scene.cam_pos = pos;
    g_vl_scene.cam_target = target;
    g_vl_scene.cam_fov = fov;
}
static inline void vl_scene_sun(vl_vec3 pos, vl_vec3 target, vl_vec4 col, float ortho) {
    g_vl_scene.sun_pos = pos;
    g_vl_scene.sun_target = target;
    g_vl_scene.sun_color = col;
    g_vl_scene.sun_ortho = ortho;
}
static inline void vl_scene_fill(vl_vec3 dir, vl_vec4 col) {
    g_vl_scene.fill_dir = dir;
    g_vl_scene.fill_color = col;
}
static inline void vl_scene_ambient(vl_vec4 col) { g_vl_scene.ambient_color = col; }

static inline void vl_draw_mesh(int mesh_id, vl_vec3 pos, vl_vec3 rot, vl_vec3 scale, vl_vec4 tint) {
    if (g_vl_scene.draw3d_count >= VL_MAX_DRAW3D) return;
    g_vl_scene.draws3d[g_vl_scene.draw3d_count++] = (VlDrawCmd3D){
        .mesh_id = mesh_id, .pos = pos, .rot = rot, .scale = scale, .tint = tint
    };
}

static inline void vl_canvas_rect(float x, float y, float w, float h, vl_vec4 col) {
    if (g_vl_scene.draw2d_count >= VL_MAX_DRAW2D) return;
    g_vl_scene.draws2d[g_vl_scene.draw2d_count++] = (VlDrawCmd2D){
        .kind = VL_DRAW2D_RECT, .x = x, .y = y, .w = w, .h = h, .color = col
    };
}
static inline void vl_canvas_circle(float x, float y, float r, vl_vec4 col) {
    if (g_vl_scene.draw2d_count >= VL_MAX_DRAW2D) return;
    g_vl_scene.draws2d[g_vl_scene.draw2d_count++] = (VlDrawCmd2D){
        .kind = VL_DRAW2D_CIRCLE, .x = x, .y = y, .r = r, .color = col
    };
}
static inline void vl_canvas_line(float x0, float y0, float x1, float y1, float thick, vl_vec4 col) {
    if (g_vl_scene.draw2d_count >= VL_MAX_DRAW2D) return;
    g_vl_scene.draws2d[g_vl_scene.draw2d_count++] = (VlDrawCmd2D){
        .kind = VL_DRAW2D_LINE, .x = x0, .y = y0, .w = x1, .h = y1, .r = thick, .color = col
    };
}
static inline void vl_canvas_text(vl_str txt, float x, float y, float sz, vl_vec4 col) {
    if (g_vl_scene.draw2d_count >= VL_MAX_DRAW2D) return;
    g_vl_scene.draws2d[g_vl_scene.draw2d_count++] = (VlDrawCmd2D){
        .kind = VL_DRAW2D_TEXT, .x = x, .y = y, .font_size = sz, .color = col, .text = txt
    };
}

/* ---------------- Universal Matrix & Raycast Helper ---------------- */
static inline vl_mat4 vl_mat4_model_trs(vl_vec3 p, vl_vec3 r, vl_vec3 s) {
    float cx = cosf(r.x), sx = sinf(r.x);
    float cy = cosf(r.y), sy = sinf(r.y);
    float cz = cosf(r.z), sz = sinf(r.z);
    /* Y * X * Z intrinsic Euler + Scale + Translation */
    vl_mat4 m = {0};
    m.c[0][0] = (cy * cz + sy * sx * sz) * s.x;
    m.c[0][1] = (cx * sz) * s.x;
    m.c[0][2] = (-sy * cz + cy * sx * sz) * s.x;
    m.c[1][0] = (-cy * sz + sy * sx * cz) * s.y;
    m.c[1][1] = (cx * cz) * s.y;
    m.c[1][2] = (sy * sz + cy * sx * cz) * s.y;
    m.c[2][0] = (sy * cx) * s.z;
    m.c[2][1] = (-sx) * s.z;
    m.c[2][2] = (cy * cx) * s.z;
    m.c[3][0] = p.x;
    m.c[3][1] = p.y;
    m.c[3][2] = p.z;
    m.c[3][3] = 1.0f;
    return m;
}

static inline vl_vec3 vl_ray_plane_hit(float sx, float sy, float plane_y) {
    float w = g_vl_scene.screen_w > 1.0f ? g_vl_scene.screen_w : 1.0f;
    float h = g_vl_scene.screen_h > 1.0f ? g_vl_scene.screen_h : 1.0f;
    float ndc_x = (2.0f * sx) / w - 1.0f;
    float ndc_y = 1.0f - (2.0f * sy) / h;

    vl_vec3 f = vl_vec3_norm(vl_vec3_sub(g_vl_scene.cam_target, g_vl_scene.cam_pos));
    vl_vec3 up = {0.0f, 1.0f, 0.0f};
    vl_vec3 r = vl_vec3_norm(vl_vec3_cross(f, up));
    vl_vec3 u = vl_vec3_cross(r, f);

    float half_h = tanf((g_vl_scene.cam_fov * (float)M_PI / 180.0f) * 0.5f);
    float half_w = half_h * (w / h);
    vl_vec3 rd = vl_vec3_norm(vl_vec3_add(f, vl_vec3_add(vl_vec3_scale(r, ndc_x * half_w),
                                                          vl_vec3_scale(u, ndc_y * half_h))));
    if (fabsf(rd.y) < 1e-4f) return (vl_vec3){g_vl_scene.cam_target.x, plane_y, g_vl_scene.cam_target.z};
    float t = (plane_y - g_vl_scene.cam_pos.y) / rd.y;
    if (t < 0.0f) t = 0.0f;
    return vl_vec3_add(g_vl_scene.cam_pos, vl_vec3_scale(rd, t));
}

/* ---------------- Declarative UI AST / Retained Tree ---------------- */
#define VL_UI_MAX_NODES 512
#define VL_UI_MAX_STACK 32

typedef enum {
    VL_UI_COLUMN = 0,
    VL_UI_ROW,
    VL_UI_STACK,
    VL_UI_BOX,
    VL_UI_CARD,
    VL_UI_SCROLL,
    VL_UI_SPACER,
    VL_UI_TEXT,
    VL_UI_BUTTON,
    VL_UI_INPUT,
    VL_UI_TOGGLE,
    VL_UI_SLIDER,
    VL_UI_PROGRESS,
    VL_UI_BADGE,
    VL_UI_CANVAS,
    VL_UI_VIEWPORT3D
} VlUiKind;

typedef enum {
    VL_ALIGN_START = 0,
    VL_ALIGN_CENTER,
    VL_ALIGN_END,
    VL_ALIGN_STRETCH
} VlUiAlign;

typedef enum {
    VL_JUSTIFY_START = 0,
    VL_JUSTIFY_CENTER,
    VL_JUSTIFY_END,
    VL_JUSTIFY_BETWEEN
} VlUiJustify;

typedef struct {
    VlUiKind kind;
    int parent;
    int first_child;
    int last_child;
    int next_sibling;

    /* Computed layout box (logical dp / points) */
    float x, y, w, h;

    /* Style & layout properties */
    float padding;
    float gap;
    float width;    /* >0 fixed, -1 fill/auto */
    float height;   /* >0 fixed, -1 auto */
    float flex;
    float radius;
    bool has_bg;
    vl_vec4 bg;
    bool has_color;
    vl_vec4 color;
    float font_size;
    bool bold;
    VlUiAlign align;
    VlUiJustify justify;

    /* Content & bindings */
    vl_str text;
    vl_str placeholder;
    vl_str tooltip;
    int action_id;
    int action_arg;
    bool has_action;

    vl_str *bind_str;
    bool *bind_bool;
    float *bind_float;
    float min_val;
    float max_val;
    float value_f;
    int widget_uid;
} VlUiNode;

#define VL_UI_HOVER_MAGIC 0x564C4856

typedef struct {
    VlUiNode nodes[VL_UI_MAX_NODES];
    int count;
    int stack[VL_UI_MAX_STACK];
    int depth;
    float viewport_w;
    float viewport_h;
    float scroll_y;
    int focused_uid;
    int active_uid;
    int hover_magic;
    float hover_x;
    float hover_y;
    VlUiNode overflow_sink;
    int overflow_depth;
} VlUiCtx;

static inline void vl_ui_reset(VlUiCtx *ui, float vw, float vh) {
    ui->count = 0;
    ui->depth = 0;
    ui->overflow_depth = 0;
    ui->viewport_w = vw > 0.0f ? vw : 1280.0f;
    ui->viewport_h = vh > 0.0f ? vh : 800.0f;
}

static inline int vl_ui_alloc_node(VlUiCtx *ui, VlUiKind kind) {
    if (ui->count >= VL_UI_MAX_NODES) return -1;
    int id = ui->count++;
    VlUiNode *n = &ui->nodes[id];
    memset(n, 0, sizeof(*n));
    n->kind = kind;
    n->parent = (ui->depth > 0) ? ui->stack[ui->depth - 1] : -1;
    n->first_child = -1;
    n->last_child = -1;
    n->next_sibling = -1;
    n->width = -1.0f;
    n->height = -1.0f;
    n->font_size = 15.0f;
    n->color = vl_rgba(0.95f, 0.97f, 1.0f, 1.0f);
    n->min_val = 0.0f;
    n->max_val = 1.0f;
    n->widget_uid = id + 1;

    if (n->parent >= 0) {
        VlUiNode *p = &ui->nodes[n->parent];
        if (p->first_child < 0) {
            p->first_child = id;
            p->last_child = id;
        } else {
            ui->nodes[p->last_child].next_sibling = id;
            p->last_child = id;
        }
    }
    return id;
}

static inline VlUiNode *vl_ui_begin(VlUiCtx *ui, VlUiKind kind) {
    int id = vl_ui_alloc_node(ui, kind);
    if (id < 0 || ui->depth >= VL_UI_MAX_STACK) {
        ui->overflow_depth++;
        return &ui->overflow_sink;
    }
    ui->stack[ui->depth++] = id;
    return &ui->nodes[id];
}

static inline void vl_ui_end(VlUiCtx *ui) {
    if (ui->overflow_depth > 0) { ui->overflow_depth--; return; }
    if (ui->depth > 0) ui->depth--;
}

static inline VlUiNode *vl_ui_leaf(VlUiCtx *ui, VlUiKind kind) {
    int id = vl_ui_alloc_node(ui, kind);
    if (id < 0) return &ui->overflow_sink;
    return &ui->nodes[id];
}

/* ---------------- Platform Hooks & Built-In KV Store ---------------- */
#define VL_KV_CAP 128

typedef struct {
    bool used;
    char key[VL_STR_CAP];
    bool is_int;
    int ival;
    vl_str sval;
} VlKvEntry;

typedef struct {
    void (*audio_beep)(float freq, float dur);
    void (*audio_sfx)(vl_str name);
    void (*store_set_str)(vl_str key, vl_str val);
    vl_str (*store_get_str)(vl_str key, vl_str defval);
    void (*store_set_int)(vl_str key, int val);
    int (*store_get_int)(vl_str key, int defval);
    int (*http_get)(vl_str url);
    void (*haptic_tap)(void);
    void (*log_info)(vl_str msg);
    vl_str (*pick_file)(void);
    vl_str (*pick_folder)(void);
    void (*open_in_finder)(vl_str path);
    vl_str (*take_drop_path)(void);
} VlPlatformHooks;

static VlKvEntry g_vl_kv[VL_KV_CAP];
static VlPlatformHooks g_vl_hooks = {0};
static double g_vl_t0 = 0.0;
static int g_vl_http_seq = 1;

static inline void vl_kv_set_str(vl_str key, vl_str val) {
    int free_i = -1;
    for (int i = 0; i < VL_KV_CAP; i++) {
        if (g_vl_kv[i].used && strcmp(g_vl_kv[i].key, key.s) == 0) {
            g_vl_kv[i].is_int = false;
            g_vl_kv[i].sval = val;
            return;
        }
        if (!g_vl_kv[i].used && free_i < 0) free_i = i;
    }
    if (free_i >= 0) {
        g_vl_kv[free_i].used = true;
        snprintf(g_vl_kv[free_i].key, sizeof(g_vl_kv[free_i].key), "%s", key.s);
        g_vl_kv[free_i].is_int = false;
        g_vl_kv[free_i].sval = val;
    }
}

static inline vl_str vl_kv_get_str(vl_str key, vl_str defval) {
    for (int i = 0; i < VL_KV_CAP; i++) {
        if (g_vl_kv[i].used && !g_vl_kv[i].is_int && strcmp(g_vl_kv[i].key, key.s) == 0) {
            return g_vl_kv[i].sval;
        }
    }
    return defval;
}

static inline void vl_kv_set_int(vl_str key, int val) {
    int free_i = -1;
    for (int i = 0; i < VL_KV_CAP; i++) {
        if (g_vl_kv[i].used && strcmp(g_vl_kv[i].key, key.s) == 0) {
            g_vl_kv[i].is_int = true;
            g_vl_kv[i].ival = val;
            return;
        }
        if (!g_vl_kv[i].used && free_i < 0) free_i = i;
    }
    if (free_i >= 0) {
        g_vl_kv[free_i].used = true;
        snprintf(g_vl_kv[free_i].key, sizeof(g_vl_kv[free_i].key), "%s", key.s);
        g_vl_kv[free_i].is_int = true;
        g_vl_kv[free_i].ival = val;
    }
}

static inline int vl_kv_get_int(vl_str key, int defval) {
    for (int i = 0; i < VL_KV_CAP; i++) {
        if (g_vl_kv[i].used && g_vl_kv[i].is_int && strcmp(g_vl_kv[i].key, key.s) == 0) {
            return g_vl_kv[i].ival;
        }
    }
    return defval;
}

static inline double vl_time_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    double now = (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
    if (g_vl_t0 == 0.0) g_vl_t0 = now;
    return now - g_vl_t0;
}

static inline float vl_screen_width(void) { return g_vl_scene.screen_w; }
static inline float vl_screen_height(void) { return g_vl_scene.screen_h; }

static inline void vl_audio_beep(float freq, float dur) {
    if (g_vl_hooks.audio_beep) g_vl_hooks.audio_beep(freq, dur);
}
static inline void vl_audio_sfx(vl_str name) {
    if (g_vl_hooks.audio_sfx) g_vl_hooks.audio_sfx(name);
}
static inline void vl_store_set_str(vl_str key, vl_str val) {
    if (g_vl_hooks.store_set_str) g_vl_hooks.store_set_str(key, val);
    else vl_kv_set_str(key, val);
}
static inline vl_str vl_store_get_str(vl_str key, vl_str defval) {
    return g_vl_hooks.store_get_str ? g_vl_hooks.store_get_str(key, defval) : vl_kv_get_str(key, defval);
}
static inline void vl_store_set_int(vl_str key, int val) {
    if (g_vl_hooks.store_set_int) g_vl_hooks.store_set_int(key, val);
    else vl_kv_set_int(key, val);
}
static inline int vl_store_get_int(vl_str key, int defval) {
    return g_vl_hooks.store_get_int ? g_vl_hooks.store_get_int(key, defval) : vl_kv_get_int(key, defval);
}
static inline int vl_http_get(vl_str url) {
    return g_vl_hooks.http_get ? g_vl_hooks.http_get(url) : g_vl_http_seq++;
}
static inline void vl_haptic_tap(void) {
    if (g_vl_hooks.haptic_tap) g_vl_hooks.haptic_tap();
}
static inline void vl_log_info(vl_str msg) {
    if (g_vl_hooks.log_info) g_vl_hooks.log_info(msg);
    else printf("[VELO] %s\n", msg.s);
}

#include "vl_fs.h"

#endif /* VL_CORE_H */
