/*
 * velo_sim.h — Data-Oriented SoA Physics, Early-Z Draw Order, & Benchmark Controller
 */
#ifndef VELO_SIM_H
#define VELO_SIM_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "velo_app_gen.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef struct {
    float c[4][4];
} velo_mat4_t;

typedef struct {
    velo_mat4_t view_proj;
    velo_mat4_t light_view_proj;
    float camera_pos[4];
    float sun_dir[4];
    float sun_color[4];
    float fill_dir[4];
    float fill_color[4];
    float ambient_color[4];
} VeloFrameUniforms;

typedef enum {
    VELO_BENCH_IDLE = 0,
    VELO_BENCH_WARMUP,
    VELO_BENCH_STANDARD,
    VELO_BENCH_MEDIUM,
    VELO_BENCH_HEAVY,
    VELO_BENCH_COMPLETE
} VeloBenchPhase;

static inline bool velo_bench_is_active(VeloBenchPhase p) {
    return p >= VELO_BENCH_WARMUP && p <= VELO_BENCH_HEAVY;
}

static inline bool velo_bench_is_done(VeloBenchPhase p) {
    return p == VELO_BENCH_COMPLETE;
}

static inline const char *velo_bench_phase_label(VeloBenchPhase p) {
    switch (p) {
        case VELO_BENCH_IDLE:     return "INTERACTIVE";
        case VELO_BENCH_WARMUP:   return "WARMUP";
        case VELO_BENCH_STANDARD: return "STANDARD";
        case VELO_BENCH_MEDIUM:   return "MEDIUM";
        case VELO_BENCH_HEAVY:    return "HEAVY";
        case VELO_BENCH_COMPLETE: return "COMPLETE";
    }
    return "INTERACTIVE";
}

typedef enum {
    VELO_AXE_IDLE = 0,
    VELO_AXE_WINDUP,
    VELO_AXE_STRIKE,
    VELO_AXE_RECOVER
} VeloAxePhase;

typedef struct {
    int base;
    int count;
} VeloDrawRange;

typedef struct {
    int cap;
    int count;
    float floor_y;
    float restitution;
    float v_damp;
    float a_damp;
    float b_thresh;
    int cursor_next;
    uint8_t *active;
    uint8_t *asleep;
    velo_mat4_t *cached_mat;
    float *px, *py, *pz;
    float *vx, *vy, *vz;
    float *rx, *ry, *rz;
    float *avx, *avy, *avz;
} VeloSoAPool;

typedef struct {
    VeloSoAPool left_halves;
    VeloSoAPool right_halves;
    VeloSoAPool chips;

    uint32_t rng;
    VeloAxePhase axe_phase;
    float axe_timer;
    float axe_angle;
    bool log_visible;
    float log_respawn;
    uint32_t logs_split;

    VeloBenchPhase bench_phase;
    double bench_elapsed;
    double chop_accum;
    int active_meshes;

    double *std_dts;
    int std_n;
    double *med_dts;
    int med_n;
    double *hvy_dts;
    int hvy_n;

    double fps_accum_t;
    int fps_accum_f;
    double hud_fps;
    double hud_ms;
    char summary[256];

    VeloDrawRange draw_ranges[VELO_MESH_COUNT];
    int total_instances;
    VeloFrameUniforms fu_cached;
    float fu_aspect;
    bool fu_valid;
} VeloSim;

static inline void velo_vec3_norm(float v[3]) {
    float len = sqrtf(v[0]*v[0] + v[1]*v[1] + v[2]*v[2]);
    if (len < 1e-6f) len = 1e-6f;
    v[0] /= len; v[1] /= len; v[2] /= len;
}

static inline velo_mat4_t velo_mat4_identity(void) {
    velo_mat4_t m = {0};
    m.c[0][0] = 1.0f; m.c[1][1] = 1.0f; m.c[2][2] = 1.0f; m.c[3][3] = 1.0f;
    return m;
}

static inline velo_mat4_t velo_mat4_trans(float x, float y, float z) {
    velo_mat4_t m = velo_mat4_identity();
    m.c[3][0] = x; m.c[3][1] = y; m.c[3][2] = z;
    return m;
}

static inline velo_mat4_t velo_mat4_mul(velo_mat4_t a, velo_mat4_t b) {
    velo_mat4_t o = {0};
    for (int col = 0; col < 4; col++) {
        for (int row = 0; row < 4; row++) {
            o.c[col][row] = a.c[0][row]*b.c[col][0] + a.c[1][row]*b.c[col][1]
                          + a.c[2][row]*b.c[col][2] + a.c[3][row]*b.c[col][3];
        }
    }
    return o;
}

static inline velo_mat4_t velo_mat4_perspective_rh(float fovy_rad, float aspect, float near_z, float far_z) {
    float ys = 1.0f / tanf(fovy_rad * 0.5f);
    float xs = ys / (aspect > 1e-4f ? aspect : 1e-4f);
    float zs = far_z / (near_z - far_z);
    velo_mat4_t m = {0};
    m.c[0][0] = xs;
    m.c[1][1] = ys;
    m.c[2][2] = zs;
    m.c[2][3] = -1.0f;
    m.c[3][2] = near_z * zs;
    return m;
}

static inline velo_mat4_t velo_mat4_ortho_rh(float l, float r, float b, float t, float n, float f) {
    velo_mat4_t m = {0};
    m.c[0][0] = 2.0f / (r - l);
    m.c[1][1] = 2.0f / (t - b);
    m.c[2][2] = -1.0f / (f - n);
    m.c[3][0] = -(r + l) / (r - l);
    m.c[3][1] = -(t + b) / (t - b);
    m.c[3][2] = -n / (f - n);
    m.c[3][3] = 1.0f;
    return m;
}

static inline velo_mat4_t velo_mat4_look_at_rh(const float eye[3], const float tgt[3], const float up[3]) {
    float z[3] = { eye[0]-tgt[0], eye[1]-tgt[1], eye[2]-tgt[2] };
    velo_vec3_norm(z);
    float x[3] = { up[1]*z[2] - up[2]*z[1], up[2]*z[0] - up[0]*z[2], up[0]*z[1] - up[1]*z[0] };
    velo_vec3_norm(x);
    float y[3] = { z[1]*x[2] - z[2]*x[1], z[2]*x[0] - z[0]*x[2], z[0]*x[1] - z[1]*x[0] };
    velo_mat4_t m = velo_mat4_identity();
    m.c[0][0] = x[0]; m.c[1][0] = x[1]; m.c[2][0] = x[2];
    m.c[0][1] = y[0]; m.c[1][1] = y[1]; m.c[2][1] = y[2];
    m.c[0][2] = z[0]; m.c[1][2] = z[1]; m.c[2][2] = z[2];
    m.c[3][0] = -(x[0]*eye[0] + x[1]*eye[1] + x[2]*eye[2]);
    m.c[3][1] = -(y[0]*eye[0] + y[1]*eye[1] + y[2]*eye[2]);
    m.c[3][2] = -(z[0]*eye[0] + z[1]*eye[1] + z[2]*eye[2]);
    return m;
}

static inline void velo_sincosf(float a, float *s, float *c) {
#if defined(__APPLE__)
    __sincosf(a, s, c);
#elif defined(_GNU_SOURCE) && (defined(__linux__) || defined(__ANDROID__))
    sincosf(a, s, c);
#else
    *s = sinf(a);
    *c = cosf(a);
#endif
}

static inline velo_mat4_t velo_mat4_axe(float x, float y, float z, float ay, float az) {
    float cy, sy, cz, sz;
    velo_sincosf(ay, &sy, &cy);
    velo_sincosf(az, &sz, &cz);
    velo_mat4_t m = {0};
    m.c[0][0] = cy * cz;  m.c[0][1] = sz; m.c[0][2] = -sy * cz;
    m.c[1][0] = -cy * sz; m.c[1][1] = cz; m.c[1][2] = sy * sz;
    m.c[2][0] = sy;       m.c[2][2] = cy;
    m.c[3][0] = x; m.c[3][1] = y; m.c[3][2] = z; m.c[3][3] = 1.0f;
    return m;
}

static inline velo_mat4_t velo_mat4_euler_zx(float x, float y, float z, float rx, float rz) {
    float cx, sx, cz, sz;
    velo_sincosf(rx, &sx, &cx);
    velo_sincosf(rz, &sz, &cz);
    velo_mat4_t m = {0};
    m.c[0][0] = cz;       m.c[0][1] = sz;
    m.c[1][0] = -cx * sz; m.c[1][1] = cx * cz;  m.c[1][2] = sx;
    m.c[2][0] = sx * sz;  m.c[2][1] = -sx * cz; m.c[2][2] = cx;
    m.c[3][0] = x; m.c[3][1] = y; m.c[3][2] = z; m.c[3][3] = 1.0f;
    return m;
}

static inline velo_mat4_t velo_mat4_euler_yx(float x, float y, float z, float rx, float ry) {
    float cx, sx, cy, sy;
    velo_sincosf(rx, &sx, &cx);
    velo_sincosf(ry, &sy, &cy);
    velo_mat4_t m = {0};
    m.c[0][0] = cy;      m.c[0][2] = -sy;
    m.c[1][0] = sy * sx; m.c[1][1] = cx; m.c[1][2] = cy * sx;
    m.c[2][0] = sy * cx; m.c[2][1] = -sx; m.c[2][2] = cy * cx;
    m.c[3][0] = x; m.c[3][1] = y; m.c[3][2] = z; m.c[3][3] = 1.0f;
    return m;
}

static void velo_soa_init(VeloSoAPool *p, int cap, float fl, float rest, float vd, float ad, float bt) {
    p->cap = cap; p->count = 0; p->cursor_next = 0;
    p->floor_y = fl; p->restitution = rest; p->v_damp = vd; p->a_damp = ad; p->b_thresh = bt;
    p->active = (uint8_t *)calloc((size_t)cap, 1);
    p->asleep = (uint8_t *)calloc((size_t)cap, 1);
    p->cached_mat = (velo_mat4_t *)calloc((size_t)cap, sizeof(velo_mat4_t));
    float *blk = (float *)calloc((size_t)cap * 12, sizeof(float));
    p->px = blk + 0 * cap; p->py = blk + 1 * cap; p->pz = blk + 2 * cap;
    p->vx = blk + 3 * cap; p->vy = blk + 4 * cap; p->vz = blk + 5 * cap;
    p->rx = blk + 6 * cap; p->ry = blk + 7 * cap; p->rz = blk + 8 * cap;
    p->avx = blk + 9 * cap; p->avy = blk + 10 * cap; p->avz = blk + 11 * cap;
}

static void velo_soa_free(VeloSoAPool *p) {
    free(p->active); p->active = NULL;
    free(p->asleep); p->asleep = NULL;
    free(p->cached_mat); p->cached_mat = NULL;
    free(p->px);
    p->px = p->py = p->pz = p->vx = p->vy = p->vz = NULL;
    p->rx = p->ry = p->rz = p->avx = p->avy = p->avz = NULL;
}

static void velo_sim_free(VeloSim *s) {
    velo_soa_free(&s->left_halves);
    velo_soa_free(&s->right_halves);
    velo_soa_free(&s->chips);
    free(s->std_dts); s->std_dts = NULL;
    free(s->med_dts); s->med_dts = NULL;
    free(s->hvy_dts); s->hvy_dts = NULL;
}

static void velo_sim_init(VeloSim *s) {
    memset(s, 0, sizeof(*s));
    velo_soa_init(&s->left_halves, VELO_HALF_CAP, VELO_HALF_FLOOR, VELO_HALF_BOUNCE, VELO_HALF_VDAMP, VELO_HALF_ADAMP, VELO_HALF_BTHRESH);
    velo_soa_init(&s->right_halves, VELO_HALF_CAP, VELO_HALF_FLOOR, VELO_HALF_BOUNCE, VELO_HALF_VDAMP, VELO_HALF_ADAMP, VELO_HALF_BTHRESH);
    velo_soa_init(&s->chips, VELO_CHIP_CAP, VELO_CHIP_FLOOR, VELO_CHIP_BOUNCE, VELO_CHIP_VDAMP, VELO_CHIP_ADAMP, VELO_CHIP_BTHRESH);
    s->rng = VELO_BENCH_SEED;
    s->axe_angle = VELO_AXE_IDLE_ANGLE;
    s->log_visible = true;
    s->bench_phase = VELO_BENCH_IDLE;
    s->active_meshes = 4;
    s->std_dts = (double *)malloc(4096 * sizeof(double));
    s->med_dts = (double *)malloc(4096 * sizeof(double));
    s->hvy_dts = (double *)malloc(4096 * sizeof(double));
}

static inline float velo_rand(VeloSim *s) {
    s->rng = s->rng * 1664525u + 1013904223u;
    return (float)(s->rng & 0x00FFFFFFu) / 16777216.0f;
}

static void velo_trigger_chop(VeloSim *s) {
    if (s->axe_phase == VELO_AXE_IDLE || s->axe_phase == VELO_AXE_RECOVER) {
        s->axe_phase = VELO_AXE_WINDUP;
        s->axe_timer = 0.0f;
    }
}

static void velo_spawn_half_pair(VeloSim *s, bool wide) {
    int pair = s->left_halves.cursor_next % s->left_halves.cap;
    s->left_halves.cursor_next = (s->left_halves.cursor_next + 1) % s->left_halves.cap;
    float spread = wide ? 0.45f : 0.0f;
    for (int side_i = 0; side_i < 2; side_i++) {
        VeloSoAPool *p = (side_i == 0) ? &s->left_halves : &s->right_halves;
        float side = (side_i == 0) ? -1.0f : 1.0f;
        float r1 = velo_rand(s), r2 = velo_rand(s), r3 = velo_rand(s), r4 = velo_rand(s), r5 = velo_rand(s);
        float r6 = velo_rand(s), r7 = velo_rand(s), r8 = velo_rand(s), r9 = velo_rand(s), r10 = velo_rand(s);
        if (!p->active[pair]) { p->active[pair] = 1; p->count++; }
        p->asleep[pair] = 0;
        p->px[pair] = side * (0.06f + spread * r1);
        p->py[pair] = 0.87f + 0.1f * r2;
        p->pz[pair] = (r3 - 0.5f) * 0.2f;
        p->vx[pair] = side * (1.3f + 0.9f * r4);
        p->vy[pair] = 1.5f + 1.0f * r5;
        p->vz[pair] = (r6 - 0.5f) * 1.1f;
        p->rx[pair] = 0.0f;
        p->ry[pair] = (r7 - 0.5f) * 0.5f;
        p->rz[pair] = 0.0f;
        p->avx[pair] = (r8 - 0.5f) * 8.0f;
        p->avy[pair] = (r9 - 0.5f) * 6.0f;
        p->avz[pair] = -side * (4.0f + 4.0f * r10);
    }
}

static void velo_spawn_chip(VeloSim *s, bool wide) {
    VeloSoAPool *p = &s->chips;
    int idx = p->cursor_next % p->cap;
    p->cursor_next = (p->cursor_next + 1) % p->cap;
    float r_off = wide ? 0.35f : 0.05f;
    float r1 = velo_rand(s), r2 = velo_rand(s), r3 = velo_rand(s), r4 = velo_rand(s);
    float r5 = velo_rand(s), r6 = velo_rand(s), r7 = velo_rand(s), r8 = velo_rand(s);
    float r9 = velo_rand(s), r10 = velo_rand(s), r11 = velo_rand(s), r12 = velo_rand(s);
    if (!p->active[idx]) { p->active[idx] = 1; p->count++; }
    p->asleep[idx] = 0;
    p->px[idx] = (r1 - 0.5f) * r_off;
    p->py[idx] = 0.86f + 0.15f * r2;
    p->pz[idx] = (r3 - 0.5f) * r_off;
    p->vx[idx] = (r4 - 0.5f) * 3.6f;
    p->vy[idx] = 1.8f + 2.0f * r5;
    p->vz[idx] = (r6 - 0.5f) * 3.2f;
    p->rx[idx] = r7 * 6.28f;
    p->ry[idx] = r8 * 6.28f;
    p->rz[idx] = r9 * 6.28f;
    p->avx[idx] = (r10 - 0.5f) * 18.0f;
    p->avy[idx] = (r11 - 0.5f) * 18.0f;
    p->avz[idx] = (r12 - 0.5f) * 18.0f;
}

static void velo_on_impact(VeloSim *s) {
    s->log_visible = false;
    s->log_respawn = VELO_LOG_RESPAWN;
    s->logs_split++;
    velo_spawn_half_pair(s, false);
    for (int i = 0; i < VELO_CHIPS_PER_IMPACT; i++) velo_spawn_chip(s, false);
}

static void velo_ensure_pool_target(VeloSim *s, int th, int tc) {
    int ah = s->left_halves.count + s->right_halves.count;
    while (ah < th) { velo_spawn_half_pair(s, true); ah += 2; }
    while (s->chips.count < tc) { velo_spawn_chip(s, true); }
}

static void velo_sim_start_bench(VeloSim *s) {
    if (velo_bench_is_active(s->bench_phase)) return;
    memset(s->left_halves.active, 0, (size_t)s->left_halves.cap);
    memset(s->right_halves.active, 0, (size_t)s->right_halves.cap);
    memset(s->chips.active, 0, (size_t)s->chips.cap);
    memset(s->left_halves.asleep, 0, (size_t)s->left_halves.cap);
    memset(s->right_halves.asleep, 0, (size_t)s->right_halves.cap);
    memset(s->chips.asleep, 0, (size_t)s->chips.cap);
    s->left_halves.count = 0; s->left_halves.cursor_next = 0;
    s->right_halves.count = 0; s->right_halves.cursor_next = 0;
    s->chips.count = 0; s->chips.cursor_next = 0;
    s->rng = VELO_BENCH_SEED;
    s->bench_elapsed = 0.0;
    s->chop_accum = 0.0;
    s->std_n = 0; s->med_n = 0; s->hvy_n = 0;
    s->logs_split = 0;
    s->bench_phase = VELO_BENCH_WARMUP;
    velo_trigger_chop(s);
}

static int velo_step_pool_soa(VeloSoAPool * __restrict p, float dt, bool yx, velo_mat4_t * __restrict out, int cursor) {
    const int start = cursor;
    const int n = p->cap;
    const float g = 9.81f * dt;
    const float fy = p->floor_y;
    const float rest = p->restitution;
    const float vd = p->v_damp;
    const float ad = p->a_damp;
    const float bt = p->b_thresh;

    for (int i = 0; i < n; i++) {
        if (!p->active[i]) continue;
        if (p->asleep[i]) {
            out[cursor++] = p->cached_mat[i];
            continue;
        }
        float vy = p->vy[i] - g;
        float px = p->px[i] + p->vx[i] * dt;
        float py = p->py[i] + vy * dt;
        float pz = p->pz[i] + p->vz[i] * dt;
        float rx = p->rx[i] + p->avx[i] * dt;
        float ry = p->ry[i] + p->avy[i] * dt;
        float rz = p->rz[i] + p->avz[i] * dt;

        if (py < fy) {
            py = fy;
            if (vy < bt) {
                vy = -vy * rest;
                p->vx[i] *= vd; p->vz[i] *= vd;
                p->avx[i] *= ad; p->avy[i] *= ad; p->avz[i] *= ad;
            } else {
                vy = 0.0f;
                p->vx[i] *= 0.86f; p->vz[i] *= 0.86f;
                p->avx[i] *= 0.78f; p->avy[i] *= 0.78f; p->avz[i] *= 0.78f;
                if ((p->vx[i]*p->vx[i] + p->vz[i]*p->vz[i]) < 1e-5f &&
                    (p->avx[i]*p->avx[i] + p->avy[i]*p->avy[i] + p->avz[i]*p->avz[i]) < 1e-4f) {
                    p->vx[i] = 0.0f; p->vz[i] = 0.0f;
                    p->avx[i] = 0.0f; p->avy[i] = 0.0f; p->avz[i] = 0.0f;
                    p->asleep[i] = 1;
                }
            }
        }
        p->px[i] = px; p->py[i] = py; p->pz[i] = pz;
        p->vy[i] = vy;
        p->rx[i] = rx; p->ry[i] = ry; p->rz[i] = rz;
        velo_mat4_t m = yx ? velo_mat4_euler_yx(px, py, pz, rx, ry)
                           : velo_mat4_euler_zx(px, py, pz, rx, rz);
        p->cached_mat[i] = m;
        out[cursor++] = m;
    }
    return cursor - start;
}

static bool velo_sim_step_frame(VeloSim *s, double raw_dt, velo_mat4_t *inst_out, VeloFrameUniforms *fu, float aspect) {
    float dt = (float)raw_dt;
    switch (s->axe_phase) {
        case VELO_AXE_IDLE: s->axe_angle = VELO_AXE_IDLE_ANGLE; break;
        case VELO_AXE_WINDUP: {
            s->axe_timer += dt;
            float p = s->axe_timer / VELO_WINDUP_S; if (p > 1.0f) p = 1.0f;
            s->axe_angle = VELO_AXE_IDLE_ANGLE - 0.25f * p;
            if (p >= 1.0f) { s->axe_phase = VELO_AXE_STRIKE; s->axe_timer = 0.0f; }
            break;
        }
        case VELO_AXE_STRIKE: {
            s->axe_timer += dt;
            float p = s->axe_timer / VELO_STRIKE_S; if (p > 1.0f) p = 1.0f;
            s->axe_angle = 0.20f + 1.15f * p * p;
            if (p >= 1.0f) { velo_on_impact(s); s->axe_phase = VELO_AXE_RECOVER; s->axe_timer = 0.0f; }
            break;
        }
        case VELO_AXE_RECOVER: {
            s->axe_timer += dt;
            float p = s->axe_timer / VELO_RECOVER_S; if (p > 1.0f) p = 1.0f;
            s->axe_angle = 1.35f - 0.90f * p;
            if (p >= 1.0f) { s->axe_phase = VELO_AXE_IDLE; s->axe_angle = VELO_AXE_IDLE_ANGLE; }
            break;
        }
    }
    if (!s->log_visible) {
        s->log_respawn -= dt;
        if (s->log_respawn <= 0.0f) s->log_visible = true;
    }

    int cursor = 0;
    s->draw_ranges[VELO_MESH_axe].base = cursor;
    inst_out[cursor++] = velo_mat4_axe(VELO_AXE_POS_X, VELO_AXE_POS_Y, VELO_AXE_POS_Z, VELO_AXE_YAW, s->axe_angle);
    s->draw_ranges[VELO_MESH_axe].count = 1;

    s->draw_ranges[VELO_MESH_log_whole].base = cursor;
    int log_cnt = 0;
    if (s->log_visible) { inst_out[cursor++] = velo_mat4_trans(VELO_LOG_POS_X, VELO_LOG_POS_Y, VELO_LOG_POS_Z); log_cnt = 1; }
    s->draw_ranges[VELO_MESH_log_whole].count = log_cnt;

    s->draw_ranges[VELO_MESH_stump].base = cursor;
    inst_out[cursor++] = velo_mat4_identity();
    s->draw_ranges[VELO_MESH_stump].count = 1;

    s->draw_ranges[VELO_MESH_half_left].base = cursor;
    int lc = velo_step_pool_soa(&s->left_halves, dt, false, inst_out, cursor); cursor += lc;
    s->draw_ranges[VELO_MESH_half_left].count = lc;

    s->draw_ranges[VELO_MESH_half_right].base = cursor;
    int rc = velo_step_pool_soa(&s->right_halves, dt, false, inst_out, cursor); cursor += rc;
    s->draw_ranges[VELO_MESH_half_right].count = rc;

    s->draw_ranges[VELO_MESH_chip].base = cursor;
    int cc = velo_step_pool_soa(&s->chips, dt, true, inst_out, cursor); cursor += cc;
    s->draw_ranges[VELO_MESH_chip].count = cc;

    s->draw_ranges[VELO_MESH_clearing].base = cursor;
    inst_out[cursor++] = velo_mat4_identity();
    s->draw_ranges[VELO_MESH_clearing].count = 1;

    s->total_instances = cursor;
    s->active_meshes = (s->log_visible ? 4 : 3) + lc + rc + cc;

    if (!s->fu_valid || fabsf(aspect - s->fu_aspect) > 1e-5f) {
        float cam_pos[3] = { VELO_CAM_POS_X, VELO_CAM_POS_Y, VELO_CAM_POS_Z };
        float cam_tgt[3] = { VELO_CAM_TGT_X, VELO_CAM_TGT_Y, VELO_CAM_TGT_Z };
        float up[3]      = { 0.0f, 1.0f, 0.0f };
        float sun_pos[3] = { VELO_SUN_POS_X, VELO_SUN_POS_Y, VELO_SUN_POS_Z };
        float sun_tgt[3] = { VELO_SUN_TGT_X, VELO_SUN_TGT_Y, VELO_SUN_TGT_Z };
        float sun_dir[3] = { sun_pos[0]-sun_tgt[0], sun_pos[1]-sun_tgt[1], sun_pos[2]-sun_tgt[2] };
        float fill_dir[3] = { VELO_FILL_DIR_X, VELO_FILL_DIR_Y - 0.5f, VELO_FILL_DIR_Z };
        velo_vec3_norm(sun_dir);
        velo_vec3_norm(fill_dir);

        s->fu_cached.view_proj = velo_mat4_mul(
            velo_mat4_perspective_rh(VELO_CAM_FOV_DEG * (float)M_PI / 180.0f, aspect, VELO_CAM_NEAR, VELO_CAM_FAR),
            velo_mat4_look_at_rh(cam_pos, cam_tgt, up));
        s->fu_cached.light_view_proj = velo_mat4_mul(
            velo_mat4_ortho_rh(-VELO_SUN_ORTHO, VELO_SUN_ORTHO, -VELO_SUN_ORTHO, VELO_SUN_ORTHO, 0.5f, 24.0f),
            velo_mat4_look_at_rh(sun_pos, sun_tgt, up));
        s->fu_cached.camera_pos[0] = cam_pos[0]; s->fu_cached.camera_pos[1] = cam_pos[1]; s->fu_cached.camera_pos[2] = cam_pos[2]; s->fu_cached.camera_pos[3] = 1.0f;
        s->fu_cached.sun_dir[0] = sun_dir[0]; s->fu_cached.sun_dir[1] = sun_dir[1]; s->fu_cached.sun_dir[2] = sun_dir[2]; s->fu_cached.sun_dir[3] = 0.0f;
        s->fu_cached.sun_color[0] = VELO_SUN_COL_R; s->fu_cached.sun_color[1] = VELO_SUN_COL_G; s->fu_cached.sun_color[2] = VELO_SUN_COL_B; s->fu_cached.sun_color[3] = 1.0f;
        s->fu_cached.fill_dir[0] = fill_dir[0]; s->fu_cached.fill_dir[1] = fill_dir[1]; s->fu_cached.fill_dir[2] = fill_dir[2]; s->fu_cached.fill_dir[3] = 0.0f;
        s->fu_cached.fill_color[0] = VELO_FILL_COL_R; s->fu_cached.fill_color[1] = VELO_FILL_COL_G; s->fu_cached.fill_color[2] = VELO_FILL_COL_B; s->fu_cached.fill_color[3] = 1.0f;
        s->fu_cached.ambient_color[0] = VELO_AMB_COL_R; s->fu_cached.ambient_color[1] = VELO_AMB_COL_G; s->fu_cached.ambient_color[2] = VELO_AMB_COL_B; s->fu_cached.ambient_color[3] = 1.0f;
        s->fu_aspect = aspect;
        s->fu_valid = true;
    }
    *fu = s->fu_cached;

    s->fps_accum_t += raw_dt;
    s->fps_accum_f++;
    if (s->fps_accum_t >= (1.0 / (double)VELO_HUD_REFRESH_HZ)) {
        s->hud_fps = (double)s->fps_accum_f / s->fps_accum_t;
        s->hud_ms = (s->fps_accum_t / (double)s->fps_accum_f) * 1000.0;
        s->fps_accum_t = 0.0;
        s->fps_accum_f = 0;
    }

    if (velo_bench_is_active(s->bench_phase)) {
        s->bench_elapsed += raw_dt;
        int pidx = 3;
        for (int i = 0; i < 4; i++) {
            if (s->bench_elapsed < VELO_PHASES[i].end_s) { pidx = i; break; }
        }
        static const VeloBenchPhase phases[4] = {
            VELO_BENCH_WARMUP, VELO_BENCH_STANDARD, VELO_BENCH_MEDIUM, VELO_BENCH_HEAVY
        };
        s->bench_phase = phases[pidx];
        VeloPhaseDef spec = VELO_PHASES[pidx];
        velo_ensure_pool_target(s, spec.halves, spec.chips);
        s->chop_accum += raw_dt;
        if (s->chop_accum >= spec.interval_s) {
            s->chop_accum = 0.0;
            if (s->axe_phase == VELO_AXE_IDLE || s->axe_phase == VELO_AXE_RECOVER) velo_trigger_chop(s);
            else velo_on_impact(s);
        }
        if (pidx == 1 && s->std_n < 4096) s->std_dts[s->std_n++] = raw_dt;
        else if (pidx == 2 && s->med_n < 4096) s->med_dts[s->med_n++] = raw_dt;
        else if (pidx == 3 && s->hvy_n < 4096) s->hvy_dts[s->hvy_n++] = raw_dt;

        if (s->bench_elapsed >= VELO_BENCH_DURATION_S) {
            s->bench_phase = VELO_BENCH_COMPLETE;
            return true; /* caller finalizes & outputs JSON */
        }
    }
    return false;
}

static int velo_cmp_double(const void *a, const void *b) {
    double da = *(const double *)a, db = *(const double *)b;
    return (da > db) - (da < db);
}

typedef struct {
    double duration_s;
    int frame_count;
    double avg_fps;
    double p1_low_fps;
    double avg_frame_ms;
    double p95_frame_ms;
    double p99_frame_ms;
    int active_halves;
    int active_chips;
    int active_meshes;
} VeloPhaseStats;

static VeloPhaseStats velo_compute_phase_stats(const double *dts, int n, VeloPhaseDef spec) {
    int cnt = n > 0 ? n : 1;
    double total = 0.0;
    double *ms = (double *)malloc((size_t)cnt * sizeof(double));
    for (int i = 0; i < n; i++) { total += dts[i]; ms[i] = dts[i] * 1000.0; }
    if (n == 0) { total = 0.01; ms[0] = 16.67; }
    qsort(ms, (size_t)cnt, sizeof(double), velo_cmp_double);
    double avg_dt = total / (double)cnt;
    double p95 = ms[(cnt * 95) / 100 < cnt ? (cnt * 95) / 100 : cnt - 1];
    double p99 = ms[(cnt * 99) / 100 < cnt ? (cnt * 99) / 100 : cnt - 1];
    free(ms);
    double avg_fps = round((1.0 / (avg_dt > 1e-5 ? avg_dt : 1e-5)) * 100.0) / 100.0;
    double p1 = round((1000.0 / (p99 > 0.01 ? p99 : 0.01)) * 100.0) / 100.0;
    return (VeloPhaseStats){
        .duration_s = round(total * 100.0) / 100.0,
        .frame_count = n,
        .avg_fps = avg_fps,
        .p1_low_fps = p1,
        .avg_frame_ms = round((avg_dt * 1000.0) * 100.0) / 100.0,
        .p95_frame_ms = round(p95 * 100.0) / 100.0,
        .p99_frame_ms = round(p99 * 100.0) / 100.0,
        .active_halves = spec.halves,
        .active_chips = spec.chips,
        .active_meshes = 4 + spec.halves + spec.chips,
    };
}

static void velo_compute_overall_stats(const VeloSim *s, double *out_avg_fps, double *out_p1_low, double *out_avg_ms) {
    int all_n = s->std_n + s->med_n + s->hvy_n;
    int cnt = all_n > 0 ? all_n : 1;
    double *all_ms = (double *)malloc((size_t)cnt * sizeof(double));
    double total_t = 0.0;
    int k = 0;
    for (int i = 0; i < s->std_n; i++) { total_t += s->std_dts[i]; all_ms[k++] = s->std_dts[i] * 1000.0; }
    for (int i = 0; i < s->med_n; i++) { total_t += s->med_dts[i]; all_ms[k++] = s->med_dts[i] * 1000.0; }
    for (int i = 0; i < s->hvy_n; i++) { total_t += s->hvy_dts[i]; all_ms[k++] = s->hvy_dts[i] * 1000.0; }
    if (all_n == 0) { total_t = 0.01; all_ms[0] = 16.67; }
    qsort(all_ms, (size_t)cnt, sizeof(double), velo_cmp_double);
    double p99 = all_ms[(cnt * 99) / 100 < cnt ? (cnt * 99) / 100 : cnt - 1];
    free(all_ms);
    double avg_dt = total_t / (double)cnt;
    *out_avg_fps = round((1.0 / (avg_dt > 1e-5 ? avg_dt : 1e-5)) * 100.0) / 100.0;
    *out_p1_low = round((1000.0 / (p99 > 0.01 ? p99 : 0.01)) * 100.0) / 100.0;
    *out_avg_ms = round((avg_dt * 1000.0) * 100.0) / 100.0;
}

#endif /* VELO_SIM_H */
