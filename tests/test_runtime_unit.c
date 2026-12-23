#if defined(__linux__) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE 1
#endif
/*
 * test_runtime_unit.c — Sanitized (ASan+UBSan) Runtime, GLB Fuzzer & Simulation Determinism Suite
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "velo_app_gen.h"
#include "velo_glb.h"
#include "velo_lifecycle.h"
#include "velo_sim.h"
#include "vl_core.h"
#include "vl_ui.h"

/* ---------------- Mock Asset Callbacks ---------------- */
static int g_mock_tex_seq = 0;

static uint8_t *mock_read_asset(const char *filename, size_t *out_size, void *user) {
    (void)user;
    char path[512];
    snprintf(path, sizeof(path), "ModelAssets/%s", filename);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return NULL; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    size_t nr = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    *out_size = nr;
    return buf;
}

static int mock_create_solid(uint8_t r, uint8_t g, uint8_t b, uint8_t a, bool srgb, void *user) {
    (void)r; (void)g; (void)b; (void)a; (void)srgb; (void)user;
    return g_mock_tex_seq++;
}

static int mock_create_tex(const uint8_t *png_bytes, size_t size, bool srgb, void *user) {
    (void)png_bytes; (void)size; (void)srgb; (void)user;
    assert(png_bytes && size > 0);
    return g_mock_tex_seq++;
}

static int mock_create_packed_bcmr(const uint8_t *bc_png, size_t bc_len,
                                   const uint8_t *mr_png, size_t mr_len, void *user) {
    (void)mr_png; (void)mr_len; (void)user;
    assert(bc_png && bc_len > 0);
    return g_mock_tex_seq++;
}

static int mock_create_norm(const uint8_t *nm_png, size_t nm_len, void *user) {
    (void)user;
    assert(nm_png && nm_len > 0);
    return g_mock_tex_seq++;
}

static bool finite_mat4(const velo_mat4_t *m) {
    for (int c = 0; c < 4; c++) {
        for (int r = 0; r < 4; r++) {
            if (!isfinite(m->c[c][r])) return false;
        }
    }
    return true;
}

/* ---------------- 1. Real Blender Asset Parity + Oct Normals ---------------- */
static void test_oct_norm_roundtrip(void) {
    static const float dirs[6][3] = {
        { 1.0f, 0.0f, 0.0f }, { -1.0f, 0.0f, 0.0f },
        { 0.0f, 1.0f, 0.0f }, { 0.0f, -1.0f, 0.0f },
        { 0.57735f, 0.57735f, 0.57735f }, { -0.37139f, 0.55709f, -0.74278f }
    };
    for (int i = 0; i < 6; i++) {
        int16_t oct[2];
        float dec[3];
        velo_encode_oct16(dirs[i][0], dirs[i][1], dirs[i][2], oct);
        velo_decode_oct16(oct, dec);
        float dot = dirs[i][0] * dec[0] + dirs[i][1] * dec[1] + dirs[i][2] * dec[2];
        assert(dot > 0.9999f);
    }
    printf("[UNIT] 4B octahedral normal encoding round-trip: OK\n");
}

static void test_real_glb_assets(void) {
    FILE *probe = fopen("ModelAssets/manifest.json", "rb");
    if (!probe) {
        printf("[UNIT] Real Blender GLB parity: SKIP (optional ModelAssets benchmark GLBs not bundled)\n");
        return;
    }
    fclose(probe);
    VeloSceneAssets sa;
    g_mock_tex_seq = 0;
    bool ok = velo_load_scene_assets_ex(&sa, mock_read_asset, mock_create_solid, mock_create_tex,
                                        mock_create_packed_bcmr, mock_create_norm, NULL);
    assert(ok);
    assert(strcmp(sa.manifest_sha256, "cb4c4e8deb8765cb9b689027d7775ba5843f3d3f65790615442670a86bce68c4") == 0);
    uint32_t total_idx = sa.index16_count + sa.index32_count;
    assert(total_idx == 22626u);
    assert(sa.vert_count > 0 && sa.vert_count <= 65535u);
    assert(sa.dedup_hits > 0);
    assert(sa.prim_count > 0 && sa.prim_count <= VELO_MAX_PRIMS_TOTAL);

    for (uint32_t i = 0; i < sa.vert_count; i++) {
        const VeloPosVertex *p = &sa.pos_verts[i];
        const VeloAttrVertex *a = &sa.attr_verts[i];
        assert(isfinite(p->pos[0]) && isfinite(p->pos[1]) && isfinite(p->pos[2]));
        float u = velo_f16_to_float(a->uv[0]);
        float v = velo_f16_to_float(a->uv[1]);
        assert(isfinite(u) && isfinite(v));
        float on[3] = { a->norm[0] / 32767.0f, a->norm[1] / 32767.0f, a->norm[2] / 32767.0f };
        float ol = sqrtf(on[0]*on[0] + on[1]*on[1] + on[2]*on[2]);
        if (ol > 1e-4f) {
            on[0] /= ol; on[1] /= ol; on[2] /= ol;
            float dec[3];
            velo_decode_oct16(sa.norm_oct[i].oct, dec);
            assert(on[0]*dec[0] + on[1]*dec[1] + on[2]*dec[2] > 0.9999f);
        }
        float tx = (float)a->tang[0] / 127.0f;
        float ty = (float)a->tang[1] / 127.0f;
        float tz = (float)a->tang[2] / 127.0f;
        float tw = (float)a->tang[3] / 127.0f;
        float tlen = sqrtf(tx * tx + ty * ty + tz * tz);
        assert(fabsf(tlen - 1.0f) < 0.05f);
        assert(fabsf(fabsf(tw) - 1.0f) < 0.02f);
    }
    for (int pi = 0; pi < sa.prim_count; pi++) {
        const VeloPrimDesc *pd = &sa.prims[pi];
        uint32_t m_sum = 0, s_sum = 0;
        for (uint32_t ci = 0; ci < pd->cluster_count; ci++) m_sum += sa.clusters[pd->cluster_offset + ci].index_count;
        for (uint32_t ci = 0; ci < pd->sh_cluster_count; ci++) s_sum += sa.sh_clusters[pd->sh_cluster_offset + ci].index_count;
        assert(m_sum == pd->index_count);
        assert(s_sum == pd->sh_index_count);
    }
    velo_free_cpu_geometry(&sa);
    velo_free_clusters(&sa);
    assert(sa.pos_verts == NULL && sa.norm_oct == NULL && sa.attr_verts == NULL &&
           sa.indices16 == NULL && sa.sh_pos_verts == NULL && sa.sh_indices16 == NULL &&
           sa.clusters == NULL && sa.sh_clusters == NULL);
    printf("[UNIT] Real Blender PBR GLB parity: OK (verts=%u indices=%u sh_verts=%u clusters=%u/%u dedup=%d)\n",
           sa.vert_count, total_idx, sa.sh_vert_count, sa.cluster_count, sa.sh_cluster_count, sa.dedup_hits);
}

/* ---------------- 2. Malicious GLB Binary Fuzzer ---------------- */
static void write_u32_le(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

static void test_glb_binary_fuzzer(void) {
    uint32_t seed = 0xCAFEBABEu;
    VeloSceneAssets sa;

    for (int c = 0; c < 250; c++) {
        memset(&sa, 0, sizeof(sa));
        g_mock_tex_seq = 0;
        sa.white_srgb_tex = 0; sa.white_lin_tex = 1; sa.flat_norm_tex = 2;

        uint8_t buf[512];
        memset(buf, 0, sizeof(buf));
        size_t len = sizeof(buf);

        if (c == 0) {
            len = 4; /* truncated magic */
        } else if (c == 1) {
            write_u32_le(buf, 0x46546C67u);
            write_u32_le(buf + 4, 2u);
            write_u32_le(buf + 8, 128u);
            write_u32_le(buf + 12, 0xFFFFFFFFu); /* u32 overflow json_len */
            write_u32_le(buf + 16, 0x4E4F534Au);
        } else if (c == 2) {
            const char *js = "{\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1},\"indices\":2}]}],"
                             "\"accessors\":[{\"bufferView\":0,\"count\":999999,\"componentType\":5126,\"type\":\"VEC3\"},"
                             "{\"bufferView\":0,\"count\":3,\"componentType\":5126,\"type\":\"VEC3\"},"
                             "{\"bufferView\":0,\"count\":3,\"componentType\":5123,\"type\":\"SCALAR\"}],"
                             "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":12}]}";
            uint32_t jl = (uint32_t)strlen(js);
            write_u32_le(buf, 0x46546C67u);
            write_u32_le(buf + 4, 2u);
            write_u32_le(buf + 8, 28u + jl);
            write_u32_le(buf + 12, jl);
            write_u32_le(buf + 16, 0x4E4F534Au);
            memcpy(buf + 20, js, jl);
            write_u32_le(buf + 20 + jl, 4u);
            write_u32_le(buf + 24 + jl, 0x004E4942u);
            len = 28u + jl + 4u;
        } else {
            len = 8u + (size_t)(c % 240);
            for (size_t k = 0; k < len; k++) {
                seed = seed * 1664525u + 1013904223u;
                buf[k] = (uint8_t)(seed >> 24);
            }
            if ((c % 3) == 0 && len >= 20) {
                write_u32_le(buf, 0x46546C67u);
                write_u32_le(buf + 4, 2u);
            }
        }
        (void)velo_load_one_glb(&sa, 0, buf, len, mock_create_tex, mock_create_packed_bcmr, mock_create_norm, NULL);
        velo_free_cpu_geometry(&sa);
    }
    printf("[UNIT] GLB binary fuzzer (250 malformed/overflow payloads): OK\n");
}

/* ---------------- 3. 50s Benchmark Simulation Determinism & Body Sleeping ---------------- */
static void run_50s_sim_once(uint32_t *out_splits, double *out_fps, int *out_asleep_peak) {
    VeloSim s;
    velo_sim_init(&s);
    velo_sim_start_bench(&s);

    velo_mat4_t *inst = (velo_mat4_t *)calloc(VELO_MAX_INSTANCES, sizeof(velo_mat4_t));
    VeloFrameUniforms fu;
    bool seen_std = false, seen_med = false, seen_hvy = false;
    int asleep_peak = 0;

    for (int f = 0; f < 3010; f++) {
        bool done = velo_sim_step_frame(&s, 1.0 / 60.0, inst, &fu, 1600.0f / 2560.0f);
        if (s.bench_elapsed >= 6.0 && s.bench_elapsed < 19.0 && s.bench_phase == VELO_BENCH_STANDARD) seen_std = true;
        if (s.bench_elapsed >= 21.0 && s.bench_elapsed < 34.0 && s.bench_phase == VELO_BENCH_MEDIUM) seen_med = true;
        if (s.bench_elapsed >= 40.0 && s.bench_phase == VELO_BENCH_HEAVY) {
            seen_hvy = true;
            assert(s.active_meshes >= 593 && s.active_meshes <= 594);
        }
        for (int i = 0; i < s.total_instances; i++) {
            assert(finite_mat4(&inst[i]));
        }
        int ac = 0;
        for (int i = 0; i < s.chips.cap; i++) if (s.chips.asleep[i]) ac++;
        if (ac > asleep_peak) asleep_peak = ac;
        if (done) break;
    }

    assert(seen_std && seen_med && seen_hvy);
    assert(s.bench_phase == VELO_BENCH_COMPLETE);
    assert(velo_bench_is_done(s.bench_phase) && !velo_bench_is_active(s.bench_phase));
    assert(strcmp(velo_bench_phase_label(s.bench_phase), "COMPLETE") == 0);
    assert(asleep_peak > 0);
    VeloPhaseStats ps_std = velo_compute_phase_stats(s.std_dts, s.std_n, VELO_PHASES[1]);
    VeloPhaseStats ps_med = velo_compute_phase_stats(s.med_dts, s.med_n, VELO_PHASES[2]);
    VeloPhaseStats ps_hvy = velo_compute_phase_stats(s.hvy_dts, s.hvy_n, VELO_PHASES[3]);
    assert(ps_std.active_meshes == 96 && ps_med.active_meshes == 264 && ps_hvy.active_meshes == 594);
    double avg_fps = 0.0, p1 = 0.0, ms = 0.0;
    velo_compute_overall_stats(&s, &avg_fps, &p1, &ms);
    assert(avg_fps > 59.0 && avg_fps < 61.0);
    *out_splits = s.logs_split;
    *out_fps = avg_fps;
    *out_asleep_peak = asleep_peak;

    free(inst);
    velo_sim_free(&s);
}

static void test_sim_determinism_and_sleep(void) {
    uint32_t s1 = 0, s2 = 0;
    double f1 = 0.0, f2 = 0.0;
    int a1 = 0, a2 = 0;
    run_50s_sim_once(&s1, &f1, &a1);
    run_50s_sim_once(&s2, &f2, &a2);
    assert(s1 == s2 && s1 > 100u);
    assert(f1 == f2);
    assert(a1 == a2 && a1 > 100);
    printf("[UNIT] 50s simulation determinism & SoA sleeping: OK (splits=%u avg_fps=%.2f asleep_peak=%d/500)\n",
           s1, f1, a1);
}

/* ---------------- 4. Core & Flexbox UI Tests ---------------- */
static void test_core_and_flexbox_ui(void) {
    vl_srand(42);
    assert(vl_rand_int(INT_MIN, INT_MAX) >= INT_MIN);
    assert(vl_idx(0, 4) == 0 && vl_idx(3, 4) == 3);
    assert(vl_url_is_http("https://example.com"));
    assert(vl_url_is_http("HTTP://localhost:8080/api"));
    assert(!vl_url_is_http("file:///etc/passwd"));
    assert(!vl_url_is_http("javascript:alert(1)"));

    assert(vl_aabb_overlap(vl_vec3_make(0, 0, 0), vl_vec3_make(1, 1, 1),
                           vl_vec3_make(1.5f, 0, 0), vl_vec3_make(1, 1, 1)));
    assert(!vl_aabb_overlap(vl_vec3_make(0, 0, 0), vl_vec3_make(0.5f, 0.5f, 0.5f),
                            vl_vec3_make(2.0f, 0, 0), vl_vec3_make(0.5f, 0.5f, 0.5f)));
    assert(vl_sphere_overlap(vl_vec3_make(0, 0, 0), 1.0f, vl_vec3_make(1.5f, 0, 0), 1.0f));

    VlUiCtx ui = {0};
    vl_ui_reset(&ui, 400.0f, 800.0f);
    VlUiNode *root = vl_ui_begin(&ui, VL_UI_COLUMN);
    root->padding = 16.0f; root->gap = 8.0f;
    VlUiNode *btn = vl_ui_leaf(&ui, VL_UI_BUTTON);
    btn->text = vl_str_from("Click Me"); btn->has_action = true; btn->action_id = 7;
    VlUiNode *row = vl_ui_begin(&ui, VL_UI_ROW);
    row->gap = 8.0f;
    for (int i = 0; i < 600; i++) {
        VlUiNode *t = vl_ui_leaf(&ui, VL_UI_TEXT);
        t->text = vl_str_from("Item");
    }
    vl_ui_end(&ui); /* row */
    vl_ui_end(&ui); /* root */

    assert(ui.count == VL_UI_MAX_NODES);
    assert(strcmp(ui.nodes[VL_UI_MAX_NODES - 1].text.s, "Item") == 0);

    vl_ui_layout(&ui);
    assert(btn->x >= 15.9f && btn->y >= 15.9f && btn->w > 50.0f && btn->h >= 38.0f);

    VlUiPaintList pl;
    vl_ui_emit_paint(&ui, &pl, NULL);
    assert(pl.count > 0 && pl.count <= VL_UI_MAX_PAINT);

    printf("[UNIT] Core safety, URL allowlist & Flexbox UI (overflow sink): OK (nodes=%d paint=%d)\n",
           ui.count, pl.count);
}

/* ---------------- 5. Explicit Surface Lifecycle & Latched Command Tests ---------------- */
static void test_lifecycle_machine(void) {
    int win1 = 1, win2 = 2;
    VeloLifecycle lc;
    VeloLifecycleActions act;
    velo_lc_init(&lc);
    assert(lc.surf_state == VELO_SURF_NONE && !lc.gfx_ready);

    /* Command posted before surface exists stays latched */
    velo_lc_post_cmd(&lc, VELO_CMD_START_BENCH | VELO_CMD_TAP);
    velo_lc_step(&lc, &act);
    assert(act.consume_cmds == 0u && lc.pending_cmds == (VELO_CMD_START_BENCH | VELO_CMD_TAP));

    /* First surface init consumes latched commands cleanly */
    assert(velo_lc_on_set_surface(&lc, &win1, 1600, 2560) == NULL);
    assert(lc.surf_state == VELO_SURF_PENDING);
    velo_lc_step(&lc, &act);
    assert(act.init_gfx && act.create_swapchain && !act.destroy_swapchain);
    assert(lc.surf_state == VELO_SURF_READY && lc.active_win == &win1);
    assert(act.consume_cmds == (VELO_CMD_START_BENCH | VELO_CMD_TAP));
    assert(lc.pending_cmds == 0u);

    /* Duplicate identical setSurface releases duplicate ref without rebuilding swapchain */
    assert(velo_lc_on_set_surface(&lc, &win1, 1600, 2560) == NULL);
    velo_lc_step(&lc, &act);
    assert(act.release_win == &win1 && !act.destroy_swapchain && !act.create_swapchain);

    /* Backgrounding (clearSurface) + StartBench while LOST stays latched until resume */
    assert(velo_lc_on_clear_surface(&lc) == NULL);
    assert(lc.surf_state == VELO_SURF_LOST);
    velo_lc_post_cmd(&lc, VELO_CMD_START_BENCH);
    velo_lc_step(&lc, &act);
    assert(act.destroy_swapchain && act.destroy_surface && act.release_win == &win1);
    assert(act.consume_cmds == 0u);
    assert(lc.surf_state == VELO_SURF_NONE && lc.pending_cmds == VELO_CMD_START_BENCH);

    /* Resume with win2 recreates surface/swapchain without re-initing Vulkan core and drains cmd */
    assert(velo_lc_on_set_surface(&lc, &win2, 1600, 2560) == NULL);
    velo_lc_step(&lc, &act);
    assert(!act.init_gfx && act.create_surface && act.create_swapchain);
    assert(lc.surf_state == VELO_SURF_READY && lc.active_win == &win2);
    assert(act.consume_cmds == VELO_CMD_START_BENCH && lc.pending_cmds == 0u);

    /* Phase helper sanity */
    assert(!velo_bench_is_active(VELO_BENCH_IDLE) && !velo_bench_is_done(VELO_BENCH_IDLE));
    assert(strcmp(velo_bench_phase_label(VELO_BENCH_IDLE), "INTERACTIVE") == 0);
    printf("[UNIT] Explicit lifecycle & latched command state machine: OK\n");
}

static int ref_lev_dp(const char *a, const char *b) {
    int m = (int)strlen(a), n = (int)strlen(b);
    int row[256];
    for (int j = 0; j <= n; j++) row[j] = j;
    for (int i = 1; i <= m; i++) {
        int prev = row[0];
        row[0] = i;
        for (int j = 1; j <= n; j++) {
            int cur = row[j];
            row[j] = (a[i - 1] == b[j - 1]) ? prev : (vl_imin3(prev, cur, row[j - 1]) + 1);
            prev = cur;
        }
    }
    return row[n];
}

static void test_levenshtein_myers_parity(void) {
    const char *pairs[][2] = {
        {"", ""}, {"", "abc"}, {"abc", ""}, {"abc", "abc"},
        {"kitten", "sitting"}, {"saturday", "sunday"},
        {"supercalifragilisticexpialidocious", "supercomputerizedextraterrestrially"},
    };
    for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
        vl_str sa = vl_str_from(pairs[i][0]), sb = vl_str_from(pairs[i][1]);
        assert(vl_str_levenshtein_p(&sa, &sb) == ref_lev_dp(pairs[i][0], pairs[i][1]));
    }
    uint32_t rng = 0xCAFEBABEu;
    for (int c = 0; c < 400; c++) {
        vl_str sa = {0}, sb = {0};
        rng = rng * 1664525u + 1013904223u;
        int la = (int)((c < 20) ? 0 : (c > 350 ? (70 + (rng % 70)) : (rng % 72)));
        rng = rng * 1664525u + 1013904223u;
        int lb = (int)(c > 350 ? (70 + (rng % 70)) : (rng % 72));
        for (int i = 0; i < la; i++) { rng = rng * 1664525u + 1013904223u; sa.s[i] = (char)('a' + ((rng >> 24) % 8)); }
        for (int i = 0; i < lb; i++) { rng = rng * 1664525u + 1013904223u; sb.s[i] = (char)('a' + ((rng >> 24) % 8)); }
        assert(vl_str_levenshtein_p(&sa, &sb) == ref_lev_dp(sa.s, sb.s));
    }
    printf("[UNIT] Myers-64 & scalar Levenshtein parity (407 pairs): OK\n");
}

int main(void) {
    test_oct_norm_roundtrip();
    test_levenshtein_myers_parity();
    test_real_glb_assets();
    test_glb_binary_fuzzer();
    test_sim_determinism_and_sleep();
    test_core_and_flexbox_ui();
    test_lifecycle_machine();
    printf("ALL RUNTIME UNIT & FUZZ TESTS PASSED!\n");
    return 0;
}
