/*
 * velo_glb.h — Zero-Overhead GLB v2 Loader with Mega-Buffer Packing & 64-bit Texture Deduplication
 */
#ifndef VELO_GLB_H
#define VELO_GLB_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "velo_app_gen.h"

#define VELO_MAX_PRIMS_TOTAL 32
#define VELO_MAX_TEX_CACHE 64

typedef struct {
    float pos[3];
} VeloPosVertex;

typedef struct {
    int16_t oct[2]; // R16G16_SNORM octahedral normal
} VeloNormOct;

typedef struct {
    int16_t norm[4]; // R16G16B16A16_SNORM
    uint16_t uv[2];  // R16G16_SFLOAT
    int8_t tang[4];  // R8G8B8A8_SNORM (xyz = tangent, w = handedness)
} VeloAttrVertex;

typedef struct {
    uint32_t index_offset;
    uint32_t index_count;
    float center[3];
    float radius;
    float cone_axis[3];
    float cone_cutoff; // sin(half_angle); >= 1.0f disables cone culling
} VeloCluster;

typedef struct {
    float base_color[4];
    float metallic;
    float roughness;
    uint32_t has_normal_map; // bit 0: hasNormalMap, bit 1: doubleSided
    float pad;
} VeloMaterialUniform;

typedef struct {
    uint32_t vertex_offset;
    uint32_t index_offset;
    uint32_t index_count;
    bool use_idx16;

    uint32_t sh_vertex_offset;
    uint32_t sh_index_offset;
    uint32_t sh_index_count;
    bool sh_use_idx16;

    uint32_t cluster_offset;
    uint32_t cluster_count;
    uint32_t sh_cluster_offset;
    uint32_t sh_cluster_count;

    bool double_sided;
    bool is_untextured;

    int bc_tex;
    int mr_tex;
    int nm_tex;
    VeloMaterialUniform mat;
} VeloPrimDesc;

typedef struct {
    int prim_offset;
    int prim_count;
} VeloMeshDesc;

typedef struct {
    uint64_t fnv_hash;
    uint64_t head8;
    uint64_t tail8;
    uint32_t byte_len;
    bool srgb;
    int tex_id;
} VeloTexCacheEntry;

typedef struct {
    VeloMeshDesc meshes[VELO_MESH_COUNT];
    VeloPrimDesc prims[VELO_MAX_PRIMS_TOTAL];
    int prim_count;

    VeloPosVertex *pos_verts;
    VeloNormOct *norm_oct;
    VeloAttrVertex *attr_verts;
    uint32_t vert_count;
    uint32_t vert_cap;

    bool has_textured_prims;

    VeloCluster *clusters;
    uint32_t cluster_count;
    uint32_t cluster_cap;

    VeloCluster *sh_clusters;
    uint32_t sh_cluster_count;
    uint32_t sh_cluster_cap;

    uint16_t *indices16;
    uint32_t index16_count;
    uint32_t index16_cap;

    uint32_t *indices32;
    uint32_t index32_count;
    uint32_t index32_cap;

    VeloPosVertex *sh_pos_verts;
    uint32_t sh_vert_count;
    uint32_t sh_vert_cap;

    uint16_t *sh_indices16;
    uint32_t sh_index16_count;
    uint32_t sh_index16_cap;

    VeloTexCacheEntry tex_cache[VELO_MAX_TEX_CACHE];
    int tex_cache_count;
    int dedup_hits;

    int white_srgb_tex;
    int white_lin_tex;
    int flat_norm_tex;
    int unique_tex_count;

    char manifest_sha256[128];
} VeloSceneAssets;

typedef uint8_t *(*VeloReadAssetFn)(const char *filename, size_t *out_size, void *user);
typedef int (*VeloCreateTexFn)(const uint8_t *png_bytes, size_t size, bool srgb, void *user);
typedef int (*VeloCreateSolidTexFn)(uint8_t r, uint8_t g, uint8_t b, uint8_t a, bool srgb, void *user);
typedef int (*VeloCreatePackedBcMrFn)(const uint8_t *bc_png, size_t bc_len,
                                      const uint8_t *mr_png, size_t mr_len, void *user);
typedef int (*VeloCreateNormTexFn)(const uint8_t *nm_png, size_t nm_len, void *user);

static inline uint64_t velo_fnv1a64(const uint8_t *data, size_t len) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)data[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static inline uint64_t velo_load_u64_safe(const uint8_t *p, size_t len) {
    uint64_t v = 0;
    size_t n = len < 8 ? len : 8;
    memcpy(&v, p, n);
    return v;
}

static inline uint32_t velo_read_u32_le(const uint8_t *p) {
    uint32_t v = 0;
    memcpy(&v, p, 4);
    return v;
}

static inline const uint8_t *velo_get_tex_slice(const cJSON *textures, const cJSON *images,
                                                 const cJSON *bvs, const uint8_t *bin, size_t bin_len,
                                                 int tex_idx, size_t *out_len) {
    *out_len = 0;
    if (tex_idx < 0 || !textures || !images || !bvs || !bin) return NULL;
    const cJSON *tex_obj = cJSON_GetArrayItem(textures, tex_idx);
    if (!tex_obj) return NULL;
    const cJSON *src_obj = cJSON_GetObjectItemCaseSensitive(tex_obj, "source");
    if (!cJSON_IsNumber(src_obj) || src_obj->valueint < 0) return NULL;
    const cJSON *img_obj = cJSON_GetArrayItem(images, src_obj->valueint);
    if (!img_obj) return NULL;
    const cJSON *bv_idx_obj = cJSON_GetObjectItemCaseSensitive(img_obj, "bufferView");
    if (!cJSON_IsNumber(bv_idx_obj) || bv_idx_obj->valueint < 0) return NULL;
    const cJSON *bv = cJSON_GetArrayItem(bvs, bv_idx_obj->valueint);
    if (!bv) return NULL;
    const cJSON *off_o = cJSON_GetObjectItemCaseSensitive(bv, "byteOffset");
    const cJSON *len_o = cJSON_GetObjectItemCaseSensitive(bv, "byteLength");
    double off_d = cJSON_IsNumber(off_o) ? off_o->valuedouble : 0.0;
    double len_d = cJSON_IsNumber(len_o) ? len_o->valuedouble : 0.0;
    if (off_d < 0.0 || len_d <= 0.0) return NULL;
    size_t off = (size_t)off_d;
    size_t len = (size_t)len_d;
    if (off > bin_len || len > bin_len - off) return NULL;
    *out_len = len;
    return bin + off;
}

static int velo_resolve_tex(VeloSceneAssets *sa, const cJSON *textures, const cJSON *images,
                            const cJSON *bvs, const uint8_t *bin, size_t bin_len, int tex_idx, bool srgb,
                            VeloCreateTexFn create_tex, void *user) {
    size_t len = 0;
    const uint8_t *png = velo_get_tex_slice(textures, images, bvs, bin, bin_len, tex_idx, &len);
    if (!png) return -1;

    uint64_t h = velo_fnv1a64(png, len);
    uint64_t head8 = velo_load_u64_safe(png, len);
    uint64_t tail8 = len >= 8 ? velo_load_u64_safe(png + len - 8, 8) : head8;

#if VELO_DEDUP_TEXTURES
    for (int i = 0; i < sa->tex_cache_count; i++) {
        const VeloTexCacheEntry *e = &sa->tex_cache[i];
        if (e->byte_len == (uint32_t)len && e->fnv_hash == h &&
            e->head8 == head8 && e->tail8 == tail8 && e->srgb == srgb) {
            sa->dedup_hits++;
            return e->tex_id;
        }
    }
#endif

    int tid = create_tex(png, len, srgb, user);
    if (tid >= 0) {
        sa->unique_tex_count++;
        if (sa->tex_cache_count < VELO_MAX_TEX_CACHE) {
            sa->tex_cache[sa->tex_cache_count++] = (VeloTexCacheEntry){
                .fnv_hash = h,
                .head8 = head8,
                .tail8 = tail8,
                .byte_len = (uint32_t)len,
                .srgb = srgb,
                .tex_id = tid,
            };
        }
    }
    return tid;
}

static int velo_resolve_packed_bcmr(VeloSceneAssets *sa, const cJSON *textures, const cJSON *images,
                                    const cJSON *bvs, const uint8_t *bin, size_t bin_len, int bc_idx, int mr_idx,
                                    VeloCreatePackedBcMrFn create_packed, void *user) {
    size_t bc_len = 0, mr_len = 0;
    const uint8_t *bc_png = velo_get_tex_slice(textures, images, bvs, bin, bin_len, bc_idx, &bc_len);
    const uint8_t *mr_png = velo_get_tex_slice(textures, images, bvs, bin, bin_len, mr_idx, &mr_len);
    if (!bc_png && !mr_png) return -1;

    uint64_t h_bc = bc_png ? velo_fnv1a64(bc_png, bc_len) : 0ULL;
    uint64_t h_mr = mr_png ? velo_fnv1a64(mr_png, mr_len) : 0ULL;
    uint64_t h = h_bc ^ (h_mr * 0x9e3779b97f4a7c15ULL);
    uint64_t head8 = bc_png ? velo_load_u64_safe(bc_png, bc_len) : velo_load_u64_safe(mr_png, mr_len);
    uint64_t tail8 = mr_png ? (mr_len >= 8 ? velo_load_u64_safe(mr_png + mr_len - 8, 8) : velo_load_u64_safe(mr_png, mr_len))
                            : (bc_len >= 8 ? velo_load_u64_safe(bc_png + bc_len - 8, 8) : head8);
    uint32_t total_len = (uint32_t)(bc_len + mr_len);

#if VELO_DEDUP_TEXTURES
    for (int i = 0; i < sa->tex_cache_count; i++) {
        const VeloTexCacheEntry *e = &sa->tex_cache[i];
        if (e->byte_len == total_len && e->fnv_hash == h &&
            e->head8 == head8 && e->tail8 == tail8 && e->srgb == true) {
            sa->dedup_hits += (bc_png && mr_png) ? 2 : 1;
            return e->tex_id;
        }
    }
#endif

    int tid = create_packed(bc_png, bc_len, mr_png, mr_len, user);
    if (tid >= 0) {
        sa->unique_tex_count++;
        if (sa->tex_cache_count < VELO_MAX_TEX_CACHE) {
            sa->tex_cache[sa->tex_cache_count++] = (VeloTexCacheEntry){
                .fnv_hash = h,
                .head8 = head8,
                .tail8 = tail8,
                .byte_len = total_len,
                .srgb = true,
                .tex_id = tid,
            };
        }
    }
    return tid;
}

static int velo_resolve_norm(VeloSceneAssets *sa, const cJSON *textures, const cJSON *images,
                             const cJSON *bvs, const uint8_t *bin, size_t bin_len, int tex_idx,
                             VeloCreateNormTexFn create_norm, void *user) {
    size_t len = 0;
    const uint8_t *png = velo_get_tex_slice(textures, images, bvs, bin, bin_len, tex_idx, &len);
    if (!png) return -1;

    uint64_t h = velo_fnv1a64(png, len) ^ 0x5555555555555555ULL;
    uint64_t head8 = velo_load_u64_safe(png, len);
    uint64_t tail8 = len >= 8 ? velo_load_u64_safe(png + len - 8, 8) : head8;

#if VELO_DEDUP_TEXTURES
    for (int i = 0; i < sa->tex_cache_count; i++) {
        const VeloTexCacheEntry *e = &sa->tex_cache[i];
        if (e->byte_len == (uint32_t)len && e->fnv_hash == h &&
            e->head8 == head8 && e->tail8 == tail8 && e->srgb == false) {
            sa->dedup_hits++;
            return e->tex_id;
        }
    }
#endif

    int tid = create_norm(png, len, user);
    if (tid >= 0) {
        sa->unique_tex_count++;
        if (sa->tex_cache_count < VELO_MAX_TEX_CACHE) {
            sa->tex_cache[sa->tex_cache_count++] = (VeloTexCacheEntry){
                .fnv_hash = h,
                .head8 = head8,
                .tail8 = tail8,
                .byte_len = (uint32_t)len,
                .srgb = false,
                .tex_id = tid,
            };
        }
    }
    return tid;
}

static inline int16_t velo_snorm16(float v) {
    if (v > 1.0f) v = 1.0f;
    else if (v < -1.0f) v = -1.0f;
    return (int16_t)(v >= 0.0f ? (v * 32767.0f + 0.5f) : (v * 32767.0f - 0.5f));
}

static inline int8_t velo_snorm8(float v) {
    if (v > 1.0f) v = 1.0f;
    else if (v < -1.0f) v = -1.0f;
    return (int8_t)(v >= 0.0f ? (v * 127.0f + 0.5f) : (v * 127.0f - 0.5f));
}

static inline uint16_t velo_float_to_f16(float f) {
    uint32_t x = 0;
    memcpy(&x, &f, 4);
    uint32_t sign = (x >> 16) & 0x8000u;
    int32_t exp = (int32_t)((x >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = x & 0x007FFFFFu;
    if (exp <= 0) {
        if (exp < -10) return (uint16_t)sign;
        mant = (mant | 0x00800000u) >> (1 - exp);
        return (uint16_t)(sign | ((mant + 0x1000u) >> 13));
    } else if (exp >= 31) {
        return (uint16_t)(sign | 0x7BFFu);
    }
    return (uint16_t)(sign | (((uint32_t)exp << 10) + ((mant + 0x1000u) >> 13)));
}

static inline float velo_f16_to_float(uint16_t h) {
    uint32_t sign = ((uint32_t)(h & 0x8000u)) << 16;
    uint32_t exp = (h >> 10) & 0x1Fu;
    uint32_t mant = h & 0x03FFu;
    uint32_t bits = 0;
    if (exp == 0) {
        if (mant == 0) { bits = sign; }
        else {
            exp = 127 - 14;
            while ((mant & 0x0400u) == 0) { mant <<= 1; exp--; }
            mant &= 0x03FFu;
            bits = sign | (exp << 23) | (mant << 13);
        }
    } else if (exp == 31) {
        bits = sign | 0x7F800000u | (mant << 13);
    } else {
        bits = sign | ((exp + 127 - 15) << 23) | (mant << 13);
    }
    float out = 0.0f;
    memcpy(&out, &bits, 4);
    return out;
}

static inline void velo_encode_oct16(float nx, float ny, float nz, int16_t out[2]) {
    float l = sqrtf(nx * nx + ny * ny + nz * nz);
    if (l > 1e-6f) { nx /= l; ny /= l; nz /= l; }
    else { nx = 0.0f; ny = 1.0f; nz = 0.0f; }
    float inv_l1 = 1.0f / (fabsf(nx) + fabsf(ny) + fabsf(nz) + 1e-12f);
    float ox = nx * inv_l1;
    float oy = ny * inv_l1;
    if (nz < 0.0f) {
        float x = (1.0f - fabsf(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
        float y = (1.0f - fabsf(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
        ox = x;
        oy = y;
    }
    out[0] = velo_snorm16(ox);
    out[1] = velo_snorm16(oy);
}

static inline void velo_decode_oct16(const int16_t in[2], float out[3]) {
    float ex = (float)in[0] / 32767.0f;
    float ey = (float)in[1] / 32767.0f;
    float x = ex, y = ey, z = 1.0f - fabsf(ex) - fabsf(ey);
    if (z < 0.0f) {
        float nx = (1.0f - fabsf(y)) * (x >= 0.0f ? 1.0f : -1.0f);
        float ny = (1.0f - fabsf(x)) * (y >= 0.0f ? 1.0f : -1.0f);
        x = nx; y = ny;
    }
    float l = sqrtf(x * x + y * y + z * z);
    if (l > 1e-6f) { x /= l; y /= l; z /= l; } else { x = 0.0f; y = 1.0f; z = 0.0f; }
    out[0] = x; out[1] = y; out[2] = z;
}

static bool velo_ensure_verts_cap(VeloSceneAssets *sa, uint32_t add) {
    if ((size_t)sa->vert_count + add <= sa->vert_cap) return true;
    size_t nc = sa->vert_cap ? (size_t)sa->vert_cap : 4096u;
    while (nc < (size_t)sa->vert_count + add) nc *= 2u;
    VeloPosVertex *np = (VeloPosVertex *)realloc(sa->pos_verts, nc * sizeof(VeloPosVertex));
    if (!np) return false;
    sa->pos_verts = np;
    VeloNormOct *no = (VeloNormOct *)realloc(sa->norm_oct, nc * sizeof(VeloNormOct));
    if (!no) return false;
    sa->norm_oct = no;
    VeloAttrVertex *na = (VeloAttrVertex *)realloc(sa->attr_verts, nc * sizeof(VeloAttrVertex));
    if (!na) return false;
    sa->attr_verts = na;
    sa->vert_cap = (uint32_t)nc;
    return true;
}

static void velo_compute_tangents(const VeloPosVertex *pos_verts, VeloAttrVertex *attr_verts,
                                  uint32_t vbase, uint32_t vcount,
                                  const void *indices, bool use_idx16, uint32_t ibase, uint32_t icount) {
    if (vcount == 0 || icount < 3) return;
    float *tan1 = (float *)calloc((size_t)vcount * 3, sizeof(float));
    float *tan2 = (float *)calloc((size_t)vcount * 3, sizeof(float));
    if (!tan1 || !tan2) { free(tan1); free(tan2); return; }

    const uint16_t *i16 = (const uint16_t *)indices;
    const uint32_t *i32 = (const uint32_t *)indices;

    for (uint32_t t = 0; t + 2 < icount; t += 3) {
        uint32_t l0 = use_idx16 ? i16[ibase + t + 0] : i32[ibase + t + 0];
        uint32_t l1 = use_idx16 ? i16[ibase + t + 1] : i32[ibase + t + 1];
        uint32_t l2 = use_idx16 ? i16[ibase + t + 2] : i32[ibase + t + 2];
        if (l0 >= vcount || l1 >= vcount || l2 >= vcount) continue;

        const VeloPosVertex *p0 = &pos_verts[vbase + l0];
        const VeloPosVertex *p1 = &pos_verts[vbase + l1];
        const VeloPosVertex *p2 = &pos_verts[vbase + l2];
        const VeloAttrVertex *a0 = &attr_verts[vbase + l0];
        const VeloAttrVertex *a1 = &attr_verts[vbase + l1];
        const VeloAttrVertex *a2 = &attr_verts[vbase + l2];

        float x1 = p1->pos[0] - p0->pos[0], y1 = p1->pos[1] - p0->pos[1], z1 = p1->pos[2] - p0->pos[2];
        float x2 = p2->pos[0] - p0->pos[0], y2 = p2->pos[1] - p0->pos[1], z2 = p2->pos[2] - p0->pos[2];
        float u0 = velo_f16_to_float(a0->uv[0]), v0 = velo_f16_to_float(a0->uv[1]);
        float u1 = velo_f16_to_float(a1->uv[0]), v1 = velo_f16_to_float(a1->uv[1]);
        float u2 = velo_f16_to_float(a2->uv[0]), v2 = velo_f16_to_float(a2->uv[1]);
        float s1 = u1 - u0, t1 = v1 - v0;
        float s2 = u2 - u0, t2 = v2 - v0;
        float det = s1 * t2 - s2 * t1;
        if (fabsf(det) <= 1e-8f) continue;

        float r = 1.0f / det;
        float sx = (t2 * x1 - t1 * x2) * r, sy = (t2 * y1 - t1 * y2) * r, sz = (t2 * z1 - t1 * z2) * r;
        float tx = (s1 * x2 - s2 * x1) * r, ty = (s1 * y2 - s2 * y1) * r, tz = (s1 * z2 - s2 * z1) * r;

        uint32_t ids[3] = { l0, l1, l2 };
        for (int k = 0; k < 3; k++) {
            uint32_t vi = ids[k] * 3;
            tan1[vi + 0] += sx; tan1[vi + 1] += sy; tan1[vi + 2] += sz;
            tan2[vi + 0] += tx; tan2[vi + 1] += ty; tan2[vi + 2] += tz;
        }
    }

    for (uint32_t i = 0; i < vcount; i++) {
        VeloAttrVertex *av = &attr_verts[vbase + i];
        float nx = av->norm[0] / 32767.0f;
        float ny = av->norm[1] / 32767.0f;
        float nz = av->norm[2] / 32767.0f;
        float nlen = sqrtf(nx * nx + ny * ny + nz * nz);
        if (nlen > 1e-6f) { nx /= nlen; ny /= nlen; nz /= nlen; } else { nx = 0.0f; ny = 1.0f; nz = 0.0f; }

        const float *t1 = &tan1[i * 3];
        const float *t2 = &tan2[i * 3];
        float ndott = nx * t1[0] + ny * t1[1] + nz * t1[2];
        float tx = t1[0] - nx * ndott;
        float ty = t1[1] - ny * ndott;
        float tz = t1[2] - nz * ndott;
        float tlen = sqrtf(tx * tx + ty * ty + tz * tz);
        if (tlen > 1e-6f) {
            tx /= tlen; ty /= tlen; tz /= tlen;
        } else {
            float ax = (fabsf(nx) < 0.9f) ? 1.0f : 0.0f;
            float ay = (fabsf(nx) < 0.9f) ? 0.0f : 1.0f;
            tx = ay * nz; ty = -ax * nz; tz = ax * ny - ay * nx;
            tlen = sqrtf(tx * tx + ty * ty + tz * tz);
            if (tlen > 1e-6f) { tx /= tlen; ty /= tlen; tz /= tlen; } else { tx = 1.0f; ty = 0.0f; tz = 0.0f; }
        }
        float cx = ny * tz - nz * ty;
        float cy = nz * tx - nx * tz;
        float cz = nx * ty - ny * tx;
        float w = ((cx * t2[0] + cy * t2[1] + cz * t2[2]) < 0.0f) ? -1.0f : 1.0f;
        av->tang[0] = velo_snorm8(tx);
        av->tang[1] = velo_snorm8(ty);
        av->tang[2] = velo_snorm8(tz);
        av->tang[3] = velo_snorm8(w);
    }

    free(tan1);
    free(tan2);
}

static bool velo_push_cluster(VeloCluster **arr, uint32_t *cnt, uint32_t *cap, const VeloCluster *c) {
    if (*cnt >= *cap) {
        size_t nc = *cap ? (size_t)(*cap) * 2u : 64u;
        VeloCluster *na = (VeloCluster *)realloc(*arr, nc * sizeof(VeloCluster));
        if (!na) return false;
        *arr = na;
        *cap = (uint32_t)nc;
    }
    (*arr)[(*cnt)++] = *c;
    return true;
}

static inline uint8_t velo_best_cube_dir(float nx, float ny, float nz) {
    static const float dirs[26][3] = {
        {-0.577350f,-0.577350f,-0.577350f},{-0.707107f,-0.707107f,0.0f},{-0.577350f,-0.577350f,0.577350f},
        {-0.707107f,0.0f,-0.707107f},{-1.0f,0.0f,0.0f},{-0.707107f,0.0f,0.707107f},
        {-0.577350f,0.577350f,-0.577350f},{-0.707107f,0.707107f,0.0f},{-0.577350f,0.577350f,0.577350f},
        {0.0f,-0.707107f,-0.707107f},{0.0f,-1.0f,0.0f},{0.0f,-0.707107f,0.707107f},
        {0.0f,0.0f,-1.0f},{0.0f,0.0f,1.0f},
        {0.0f,0.707107f,-0.707107f},{0.0f,1.0f,0.0f},{0.0f,0.707107f,0.707107f},
        {0.577350f,-0.577350f,-0.577350f},{0.707107f,-0.707107f,0.0f},{0.577350f,-0.577350f,0.577350f},
        {0.707107f,0.0f,-0.707107f},{1.0f,0.0f,0.0f},{0.707107f,0.0f,0.707107f},
        {0.577350f,0.577350f,-0.577350f},{0.707107f,0.707107f,0.0f},{0.577350f,0.577350f,0.577350f}
    };
    uint8_t bi = 0;
    float bd = -2.0f;
    for (uint8_t i = 0; i < 26; i++) {
        float d = nx * dirs[i][0] + ny * dirs[i][1] + nz * dirs[i][2];
        if (d > bd) { bd = d; bi = i; }
    }
    return bi;
}

static void velo_optimize_vc16(uint16_t *idx, uint32_t icount) {
    uint32_t ntris = icount / 3u;
    if (ntris < 4u) return;
    uint32_t max_v = 0;
    for (uint32_t i = 0; i < icount; i++) {
        if (idx[i] > max_v) max_v = idx[i];
    }
    uint32_t vcnt = max_v + 1u;

    uint16_t *valence = (uint16_t *)calloc(vcnt, sizeof(uint16_t));
    uint32_t *tri_off = (uint32_t *)malloc((size_t)(vcnt + 1u) * sizeof(uint32_t));
    int8_t   *cpos    = (int8_t   *)malloc(vcnt * sizeof(int8_t));
    float    *vscore  = (float    *)calloc(vcnt, sizeof(float));
    uint32_t *vtris   = (uint32_t *)malloc(icount * sizeof(uint32_t));
    float    *tscore  = (float    *)malloc(ntris * sizeof(float));
    uint8_t  *emitted = (uint8_t  *)calloc(ntris, sizeof(uint8_t));
    uint16_t *out_idx = (uint16_t *)malloc(icount * sizeof(uint16_t));
    if (!valence || !tri_off || !cpos || !vscore || !vtris || !tscore || !emitted || !out_idx) {
        free(valence); free(tri_off); free(cpos); free(vscore);
        free(vtris); free(tscore); free(emitted); free(out_idx);
        return;
    }

    float c_lut[32], v_lut[16];
    for (int i = 0; i < 32; i++) c_lut[i] = (i < 3) ? 0.75f : powf(1.0f - (float)(i - 3) / 29.0f, 1.5f);
    v_lut[0] = -1.0f;
    for (int i = 1; i < 16; i++) v_lut[i] = 2.0f / sqrtf((float)i);

    for (uint32_t i = 0; i < icount; i++) valence[idx[i]]++;
    tri_off[0] = 0;
    for (uint32_t v = 0; v < vcnt; v++) tri_off[v + 1u] = tri_off[v] + valence[v];
    uint32_t *cursor = (uint32_t *)malloc(vcnt * sizeof(uint32_t));
    if (!cursor) {
        free(valence); free(tri_off); free(cpos); free(vscore);
        free(vtris); free(tscore); free(emitted); free(out_idx);
        return;
    }
    memcpy(cursor, tri_off, vcnt * sizeof(uint32_t));
    for (uint32_t t = 0; t < ntris; t++) {
        for (int k = 0; k < 3; k++) vtris[cursor[idx[t * 3u + k]]++] = t;
    }
    free(cursor);

    memset(cpos, -1, vcnt);
    for (uint32_t v = 0; v < vcnt; v++) {
        uint16_t val = valence[v];
        vscore[v] = (val == 0) ? -1.0f : (val < 16 ? v_lut[val] : 2.0f / sqrtf((float)val));
    }
    for (uint32_t t = 0; t < ntris; t++) {
        tscore[t] = vscore[idx[t * 3u]] + vscore[idx[t * 3u + 1u]] + vscore[idx[t * 3u + 2u]];
    }

    uint16_t cache[36];
    int clen = 0;
    uint32_t scan = 0;
    uint32_t best_t = 0;
    for (uint32_t out_t = 0; out_t < ntris; out_t++) {
        uint32_t t = best_t;
        if (t >= ntris || emitted[t]) {
            while (scan < ntris && emitted[scan]) scan++;
            t = scan;
        }
        emitted[t] = 1;
        uint16_t tv[3] = { idx[t * 3u], idx[t * 3u + 1u], idx[t * 3u + 2u] };
        out_idx[out_t * 3u + 0u] = tv[0];
        out_idx[out_t * 3u + 1u] = tv[1];
        out_idx[out_t * 3u + 2u] = tv[2];

        for (int k = 0; k < 3; k++) {
            uint16_t v = tv[k];
            if (valence[v] > 0) valence[v]--;
            int pos = cpos[v];
            if (pos >= 0) {
                for (int p = pos; p > 0; p--) cache[p] = cache[p - 1];
                cache[0] = v;
            } else {
                for (int p = clen; p > 0; p--) cache[p] = cache[p - 1];
                cache[0] = v;
                clen++;
            }
        }
        if (clen > 32) {
            for (int p = 32; p < clen; p++) cpos[cache[p]] = -1;
            for (int p = 32; p < clen; p++) {
                uint16_t ev = cache[p];
                uint16_t val = valence[ev];
                float ns = (val == 0) ? -1.0f : (val < 16 ? v_lut[val] : 2.0f / sqrtf((float)val));
                float d = ns - vscore[ev];
                vscore[ev] = ns;
                for (uint32_t e = tri_off[ev]; e < tri_off[ev + 1u]; e++) tscore[vtris[e]] += d;
            }
            clen = 32;
        }
        uint32_t next_best = UINT32_MAX;
        float next_sc = -1.0f;
        for (int p = 0; p < clen; p++) {
            uint16_t v = cache[p];
            cpos[v] = (int8_t)p;
            uint16_t val = valence[v];
            float ns = (val == 0) ? -1.0f : (c_lut[p] + (val < 16 ? v_lut[val] : 2.0f / sqrtf((float)val)));
            float d = ns - vscore[v];
            vscore[v] = ns;
            for (uint32_t e = tri_off[v]; e < tri_off[v + 1u]; e++) {
                uint32_t at = vtris[e];
                if (emitted[at]) continue;
                float ts = tscore[at] + d;
                tscore[at] = ts;
                if (ts > next_sc) { next_sc = ts; next_best = at; }
            }
        }
        best_t = next_best;
    }

    memcpy(idx, out_idx, icount * sizeof(uint16_t));
    free(valence); free(tri_off); free(cpos); free(vscore);
    free(vtris); free(tscore); free(emitted); free(out_idx);
}

typedef struct {
    uint32_t i0, i1, i2;
    float cx, cy, cz;
    float nx, ny, nz;
    uint8_t bucket;
} VeloTmpTri;

static void velo_emit_cluster_chunk(const VeloPosVertex *pverts, uint32_t vbase,
                                    VeloTmpTri *tris, uint32_t start, uint32_t count,
                                    uint8_t bucket, void *idx_base, bool use_idx16,
                                    uint32_t write_ibase, uint32_t *write_pos,
                                    bool optimize_vc,
                                    VeloCluster **out_arr, uint32_t *out_cnt, uint32_t *out_cap,
                                    uint32_t *prim_cl_cnt) {
    if (count == 0) return;
    if (count > 4096u) {
        float minx = 1e30f, miny = 1e30f, minz = 1e30f;
        float maxx = -1e30f, maxy = -1e30f, maxz = -1e30f;
        for (uint32_t k = 0; k < count; k++) {
            const VeloTmpTri *tr = &tris[start + k];
            if (tr->cx < minx) minx = tr->cx;
            if (tr->cx > maxx) maxx = tr->cx;
            if (tr->cy < miny) miny = tr->cy;
            if (tr->cy > maxy) maxy = tr->cy;
            if (tr->cz < minz) minz = tr->cz;
            if (tr->cz > maxz) maxz = tr->cz;
        }
        float sx = maxx - minx, sy = maxy - miny, sz = maxz - minz;
        int axis = (sx >= sy && sx >= sz) ? 0 : ((sy >= sz) ? 1 : 2);
        float mid = (axis == 0) ? 0.5f * (minx + maxx) : ((axis == 1) ? 0.5f * (miny + maxy) : 0.5f * (minz + maxz));
        uint32_t l = start, r = start + count - 1u;
        while (l <= r) {
            float cv = (axis == 0) ? tris[l].cx : ((axis == 1) ? tris[l].cy : tris[l].cz);
            if (cv < mid) { l++; }
            else {
                VeloTmpTri tmp = tris[l]; tris[l] = tris[r]; tris[r] = tmp;
                if (r == 0) break;
                r--;
            }
        }
        uint32_t left_cnt = l - start;
        if (left_cnt == 0 || left_cnt == count) left_cnt = count / 2u;
        velo_emit_cluster_chunk(pverts, vbase, tris, start, left_cnt, bucket,
                                idx_base, use_idx16, write_ibase, write_pos, optimize_vc, out_arr, out_cnt, out_cap, prim_cl_cnt);
        velo_emit_cluster_chunk(pverts, vbase, tris, start + left_cnt, count - left_cnt, bucket,
                                idx_base, use_idx16, write_ibase, write_pos, optimize_vc, out_arr, out_cnt, out_cap, prim_cl_cnt);
        return;
    }

    float minp[3] = { 1e30f, 1e30f, 1e30f };
    float maxp[3] = { -1e30f, -1e30f, -1e30f };
    double snx = 0.0, sny = 0.0, snz = 0.0;
    for (uint32_t k = 0; k < count; k++) {
        const VeloTmpTri *tr = &tris[start + k];
        uint32_t ids[3] = { tr->i0, tr->i1, tr->i2 };
        for (int j = 0; j < 3; j++) {
            const float *p = pverts[vbase + ids[j]].pos;
            for (int a = 0; a < 3; a++) {
                if (p[a] < minp[a]) minp[a] = p[a];
                if (p[a] > maxp[a]) maxp[a] = p[a];
            }
        }
        snx += tr->nx; sny += tr->ny; snz += tr->nz;
    }
    float cx = 0.5f * (minp[0] + maxp[0]);
    float cy = 0.5f * (minp[1] + maxp[1]);
    float cz = 0.5f * (minp[2] + maxp[2]);
    float max_r2 = 0.0f;
    for (uint32_t k = 0; k < count; k++) {
        const VeloTmpTri *tr = &tris[start + k];
        uint32_t ids[3] = { tr->i0, tr->i1, tr->i2 };
        for (int j = 0; j < 3; j++) {
            const float *p = pverts[vbase + ids[j]].pos;
            float dx = p[0] - cx, dy = p[1] - cy, dz = p[2] - cz;
            float r2 = dx * dx + dy * dy + dz * dz;
            if (r2 > max_r2) max_r2 = r2;
        }
    }

    VeloCluster cl;
    memset(&cl, 0, sizeof(cl));
    cl.index_offset = write_ibase + (*write_pos);
    cl.index_count = count * 3u;
    cl.center[0] = cx; cl.center[1] = cy; cl.center[2] = cz;
    cl.radius = sqrtf(max_r2) + 1e-4f;
    cl.cone_axis[0] = 0.0f; cl.cone_axis[1] = 1.0f; cl.cone_axis[2] = 0.0f;
    cl.cone_cutoff = 1.0f;

    if (bucket < 26) {
        double al = sqrt(snx * snx + sny * sny + snz * snz);
        if (al > 1e-6) {
            float ax = (float)(snx / al), ay = (float)(sny / al), az = (float)(snz / al);
            float mindot = 1.0f;
            for (uint32_t k = 0; k < count; k++) {
                const VeloTmpTri *tr = &tris[start + k];
                float d = tr->nx * ax + tr->ny * ay + tr->nz * az;
                if (d < mindot) mindot = d;
            }
            if (mindot > 0.05f) {
                cl.cone_axis[0] = ax; cl.cone_axis[1] = ay; cl.cone_axis[2] = az;
                float cut = sqrtf(fmaxf(0.0f, 1.0f - mindot * mindot)) + 5e-4f;
                cl.cone_cutoff = (cut < 0.999f) ? cut : 1.0f;
            }
        }
    }

    if (use_idx16) {
        uint16_t *dst = (uint16_t *)idx_base + cl.index_offset;
        for (uint32_t k = 0; k < count; k++) {
            const VeloTmpTri *tr = &tris[start + k];
            dst[k * 3u + 0u] = (uint16_t)tr->i0;
            dst[k * 3u + 1u] = (uint16_t)tr->i1;
            dst[k * 3u + 2u] = (uint16_t)tr->i2;
        }
        if (optimize_vc) velo_optimize_vc16(dst, cl.index_count);
    } else {
        uint32_t *dst = (uint32_t *)idx_base + cl.index_offset;
        for (uint32_t k = 0; k < count; k++) {
            const VeloTmpTri *tr = &tris[start + k];
            dst[k * 3u + 0u] = tr->i0;
            dst[k * 3u + 1u] = tr->i1;
            dst[k * 3u + 2u] = tr->i2;
        }
    }
    *write_pos += cl.index_count;
    if (velo_push_cluster(out_arr, out_cnt, out_cap, &cl)) (*prim_cl_cnt)++;
}

static bool velo_clusterize_range(const VeloPosVertex *pverts, uint32_t vbase,
                                  void *idx_base, bool use_idx16, uint32_t ibase, uint32_t icount,
                                  bool optimize_vc,
                                  VeloCluster **out_arr, uint32_t *out_cnt, uint32_t *out_cap,
                                  uint32_t *prim_cl_off, uint32_t *prim_cl_cnt) {
    *prim_cl_off = *out_cnt;
    *prim_cl_cnt = 0;
    if (icount < 3u) return true;

    if (icount < 6000u) {
        if (optimize_vc && use_idx16) velo_optimize_vc16((uint16_t *)idx_base + ibase, icount);
        VeloCluster cl;
        memset(&cl, 0, sizeof(cl));
        cl.index_offset = ibase;
        cl.index_count = icount;
        cl.cone_axis[1] = 1.0f;
        cl.cone_cutoff = 1.0f;
        float minp[3] = { 1e30f, 1e30f, 1e30f }, maxp[3] = { -1e30f, -1e30f, -1e30f };
        for (uint32_t k = 0; k < icount; k++) {
            uint32_t vi = use_idx16 ? ((uint16_t *)idx_base)[ibase + k] : ((uint32_t *)idx_base)[ibase + k];
            const float *p = pverts[vbase + vi].pos;
            for (int a = 0; a < 3; a++) {
                if (p[a] < minp[a]) minp[a] = p[a];
                if (p[a] > maxp[a]) maxp[a] = p[a];
            }
        }
        cl.center[0] = 0.5f * (minp[0] + maxp[0]);
        cl.center[1] = 0.5f * (minp[1] + maxp[1]);
        cl.center[2] = 0.5f * (minp[2] + maxp[2]);
        float r2 = 0.0f;
        for (uint32_t k = 0; k < icount; k++) {
            uint32_t vi = use_idx16 ? ((uint16_t *)idx_base)[ibase + k] : ((uint32_t *)idx_base)[ibase + k];
            const float *p = pverts[vbase + vi].pos;
            float dx = p[0] - cl.center[0], dy = p[1] - cl.center[1], dz = p[2] - cl.center[2];
            float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 > r2) r2 = d2;
        }
        cl.radius = sqrtf(r2) + 1e-4f;
        if (!velo_push_cluster(out_arr, out_cnt, out_cap, &cl)) return false;
        *prim_cl_cnt = 1u;
        return true;
    }

    uint32_t ntris = icount / 3u;
    VeloTmpTri *tris = (VeloTmpTri *)malloc((size_t)ntris * sizeof(VeloTmpTri));
    VeloTmpTri *sorted = (VeloTmpTri *)malloc((size_t)ntris * sizeof(VeloTmpTri));
    if (!tris || !sorted) { free(tris); free(sorted); return false; }

    uint32_t bcnt[27] = {0}, boff[27] = {0};
    for (uint32_t t = 0; t < ntris; t++) {
        uint32_t i0 = use_idx16 ? ((uint16_t *)idx_base)[ibase + t * 3u + 0u] : ((uint32_t *)idx_base)[ibase + t * 3u + 0u];
        uint32_t i1 = use_idx16 ? ((uint16_t *)idx_base)[ibase + t * 3u + 1u] : ((uint32_t *)idx_base)[ibase + t * 3u + 1u];
        uint32_t i2 = use_idx16 ? ((uint16_t *)idx_base)[ibase + t * 3u + 2u] : ((uint32_t *)idx_base)[ibase + t * 3u + 2u];
        const float *p0 = pverts[vbase + i0].pos;
        const float *p1 = pverts[vbase + i1].pos;
        const float *p2 = pverts[vbase + i2].pos;
        float e1x = p1[0] - p0[0], e1y = p1[1] - p0[1], e1z = p1[2] - p0[2];
        float e2x = p2[0] - p0[0], e2y = p2[1] - p0[1], e2z = p2[2] - p0[2];
        float nx = e1y * e2z - e1z * e2y;
        float ny = e1z * e2x - e1x * e2z;
        float nz = e1x * e2y - e1y * e2x;
        float nl = sqrtf(nx * nx + ny * ny + nz * nz);
        uint8_t b = 26;
        if (nl > 1e-12f) {
            nx /= nl; ny /= nl; nz /= nl;
            b = velo_best_cube_dir(nx, ny, nz);
        } else {
            nx = 0.0f; ny = 0.0f; nz = 0.0f;
        }
        tris[t] = (VeloTmpTri){
            i0, i1, i2,
            (p0[0] + p1[0] + p2[0]) * (1.0f / 3.0f),
            (p0[1] + p1[1] + p2[1]) * (1.0f / 3.0f),
            (p0[2] + p1[2] + p2[2]) * (1.0f / 3.0f),
            nx, ny, nz, b
        };
        bcnt[b]++;
    }
    uint32_t acc = 0;
    for (int b = 0; b < 27; b++) { boff[b] = acc; acc += bcnt[b]; }
    uint32_t wcur[27];
    memcpy(wcur, boff, sizeof(wcur));
    for (uint32_t t = 0; t < ntris; t++) sorted[wcur[tris[t].bucket]++] = tris[t];
    free(tris);

    uint32_t write_pos = 0;
    for (int b = 0; b < 27; b++) {
        if (bcnt[b] == 0) continue;
        velo_emit_cluster_chunk(pverts, vbase, sorted, boff[b], bcnt[b], (uint8_t)b,
                                idx_base, use_idx16, ibase, &write_pos, optimize_vc,
                                out_arr, out_cnt, out_cap, prim_cl_cnt);
    }
    free(sorted);
    return true;
}

static bool velo_build_shadow_dedup(VeloSceneAssets *sa, VeloPrimDesc *gp, uint32_t vbase, uint32_t vcount) {
    uint32_t icount = gp->index_count;
    const void *src_idx = gp->use_idx16 ? (const void *)sa->indices16 : (const void *)sa->indices32;
    const uint16_t *i16 = (const uint16_t *)src_idx;
    const uint32_t *i32 = (const uint32_t *)src_idx;

    size_t ht_cap = 256u;
    while (ht_cap < (size_t)vcount * 2u) ht_cap *= 2u;
    uint32_t *ht = (uint32_t *)malloc(ht_cap * sizeof(uint32_t));
    uint32_t *remap = (uint32_t *)malloc((size_t)vcount * sizeof(uint32_t));
    VeloPosVertex *uverts = (VeloPosVertex *)malloc((size_t)vcount * sizeof(VeloPosVertex));
    if (!ht || !remap || !uverts) {
        free(ht); free(remap); free(uverts);
        gp->sh_vertex_offset = gp->vertex_offset;
        gp->sh_index_offset = gp->index_offset;
        gp->sh_index_count = gp->index_count;
        gp->sh_use_idx16 = gp->use_idx16;
        return true;
    }
    memset(ht, 0xFF, ht_cap * sizeof(uint32_t));
    memset(remap, 0xFF, (size_t)vcount * sizeof(uint32_t));
    uint32_t u_count = 0;
    size_t mask = ht_cap - 1u;

    for (uint32_t k = 0; k < icount; k++) {
        uint32_t lv = gp->use_idx16 ? i16[gp->index_offset + k] : i32[gp->index_offset + k];
        if (lv >= vcount) lv = 0;
        if (remap[lv] != 0xFFFFFFFFu) continue;

        float p[3];
        memcpy(p, sa->pos_verts[vbase + lv].pos, 12);
        uint32_t b[3];
        memcpy(b, p, 12);
        for (int c = 0; c < 3; c++) {
            if (b[c] == 0x80000000u) { b[c] = 0; p[c] = 0.0f; }
        }
        uint32_t h = b[0] * 0x9E3779B1u ^ b[1] * 0x85EBCA77u ^ b[2] * 0xC2B2AE3Du;
        h ^= h >> 16; h *= 0x7FEB352Du; h ^= h >> 15;
        size_t slot = (size_t)h & mask;
        uint32_t found = 0xFFFFFFFFu;
        while (ht[slot] != 0xFFFFFFFFu) {
            uint32_t uid = ht[slot];
            uint32_t ub[3];
            memcpy(ub, uverts[uid].pos, 12);
            if (ub[0] == b[0] && ub[1] == b[1] && ub[2] == b[2]) {
                found = uid;
                break;
            }
            slot = (slot + 1u) & mask;
        }
        if (found == 0xFFFFFFFFu) {
            found = u_count++;
            memcpy(uverts[found].pos, p, 12);
            ht[slot] = found;
        }
        remap[lv] = found;
    }

    if (u_count <= 65535u) {
        uint32_t sh_vbase = sa->sh_vert_count;
        if ((size_t)sa->sh_vert_count + u_count > sa->sh_vert_cap) {
            size_t nc = sa->sh_vert_cap ? (size_t)sa->sh_vert_cap : 4096u;
            while (nc < (size_t)sa->sh_vert_count + u_count) nc *= 2u;
            VeloPosVertex *nv = (VeloPosVertex *)realloc(sa->sh_pos_verts, nc * sizeof(VeloPosVertex));
            if (!nv) { free(ht); free(remap); free(uverts); return false; }
            sa->sh_pos_verts = nv;
            sa->sh_vert_cap = (uint32_t)nc;
        }
        memcpy(sa->sh_pos_verts + sh_vbase, uverts, (size_t)u_count * sizeof(VeloPosVertex));
        sa->sh_vert_count += u_count;

        uint32_t sh_ibase = sa->sh_index16_count;
        if ((size_t)sa->sh_index16_count + icount > sa->sh_index16_cap) {
            size_t nc = sa->sh_index16_cap ? (size_t)sa->sh_index16_cap : 16384u;
            while (nc < (size_t)sa->sh_index16_count + icount) nc *= 2u;
            uint16_t *ni = (uint16_t *)realloc(sa->sh_indices16, nc * sizeof(uint16_t));
            if (!ni) { free(ht); free(remap); free(uverts); return false; }
            sa->sh_indices16 = ni;
            sa->sh_index16_cap = (uint32_t)nc;
        }
        uint32_t sh_icount = 0;
        for (uint32_t k = 0; k + 2 < icount; k += 3) {
            uint32_t l0 = gp->use_idx16 ? i16[gp->index_offset + k + 0] : i32[gp->index_offset + k + 0];
            uint32_t l1 = gp->use_idx16 ? i16[gp->index_offset + k + 1] : i32[gp->index_offset + k + 1];
            uint32_t l2 = gp->use_idx16 ? i16[gp->index_offset + k + 2] : i32[gp->index_offset + k + 2];
            uint16_t u0 = (uint16_t)remap[l0 < vcount ? l0 : 0];
            uint16_t u1 = (uint16_t)remap[l1 < vcount ? l1 : 0];
            uint16_t u2 = (uint16_t)remap[l2 < vcount ? l2 : 0];
            if (u0 == u1 || u1 == u2 || u2 == u0) continue;
            sa->sh_indices16[sh_ibase + sh_icount + 0] = u0;
            sa->sh_indices16[sh_ibase + sh_icount + 1] = u1;
            sa->sh_indices16[sh_ibase + sh_icount + 2] = u2;
            sh_icount += 3u;
        }
        sa->sh_index16_count += sh_icount;

        gp->sh_vertex_offset = sh_vbase;
        gp->sh_index_offset = sh_ibase;
        gp->sh_index_count = sh_icount;
        gp->sh_use_idx16 = true;
    } else {
        gp->sh_vertex_offset = gp->vertex_offset;
        gp->sh_index_offset = gp->index_offset;
        gp->sh_index_count = gp->index_count;
        gp->sh_use_idx16 = gp->use_idx16;
    }

    free(ht); free(remap); free(uverts);
    return true;
}

static bool velo_load_one_glb(VeloSceneAssets *sa, int mesh_slot, const uint8_t *glb, size_t glb_len,
                              VeloCreateTexFn create_tex, VeloCreatePackedBcMrFn create_packed_bcmr,
                              VeloCreateNormTexFn create_norm, void *user) {
    if (!glb || glb_len < 28) return false;
    if (velo_read_u32_le(glb) != 0x46546C67u || velo_read_u32_le(glb + 4) != 2u) return false;
    uint32_t json_len = velo_read_u32_le(glb + 12);
    uint32_t json_type = velo_read_u32_le(glb + 16);
    if (json_type != 0x4E4F534Au || (size_t)json_len > glb_len - 28u) return false;

    char *jstr = (char *)malloc((size_t)json_len + 1u);
    if (!jstr) return false;
    memcpy(jstr, glb + 20, json_len);
    jstr[json_len] = '\0';
    cJSON *gltf = cJSON_Parse(jstr);
    free(jstr);
    if (!gltf) return false;

    size_t bin_hdr_off = 20u + (size_t)json_len;
    if (bin_hdr_off + 8u > glb_len) { cJSON_Delete(gltf); return false; }
    uint32_t bin_chunk_len = velo_read_u32_le(glb + bin_hdr_off);
    const uint8_t *bin = glb + bin_hdr_off + 8u;
    size_t bin_avail = glb_len - (bin_hdr_off + 8u);
    size_t bin_len = (size_t)bin_chunk_len <= bin_avail ? (size_t)bin_chunk_len : bin_avail;
    const cJSON *accessors = cJSON_GetObjectItemCaseSensitive(gltf, "accessors");
    const cJSON *bvs = cJSON_GetObjectItemCaseSensitive(gltf, "bufferViews");
    const cJSON *materials = cJSON_GetObjectItemCaseSensitive(gltf, "materials");
    const cJSON *textures = cJSON_GetObjectItemCaseSensitive(gltf, "textures");
    const cJSON *images = cJSON_GetObjectItemCaseSensitive(gltf, "images");
    const cJSON *meshes = cJSON_GetObjectItemCaseSensitive(gltf, "meshes");

    sa->meshes[mesh_slot].prim_offset = sa->prim_count;
    sa->meshes[mesh_slot].prim_count = 0;

    int nm_arr = cJSON_GetArraySize(meshes);
    for (int mi = 0; mi < nm_arr; mi++) {
        const cJSON *m = cJSON_GetArrayItem(meshes, mi);
        const cJSON *prims = cJSON_GetObjectItemCaseSensitive(m, "primitives");
        int np = cJSON_GetArraySize(prims);
        for (int pi = 0; pi < np; pi++) {
            if (sa->prim_count >= VELO_MAX_PRIMS_TOTAL) break;
            const cJSON *prim = cJSON_GetArrayItem(prims, pi);
            const cJSON *attrs = cJSON_GetObjectItemCaseSensitive(prim, "attributes");
            const cJSON *pos_acc_o = cJSON_GetObjectItemCaseSensitive(attrs, "POSITION");
            const cJSON *idx_acc_o = cJSON_GetObjectItemCaseSensitive(prim, "indices");
            if (!cJSON_IsNumber(pos_acc_o) || !cJSON_IsNumber(idx_acc_o) ||
                pos_acc_o->valueint < 0 || idx_acc_o->valueint < 0) continue;

            const cJSON *pos_acc = cJSON_GetArrayItem(accessors, pos_acc_o->valueint);
            const cJSON *pos_bv_o = cJSON_GetObjectItemCaseSensitive(pos_acc, "bufferView");
            const cJSON *vcount_o = cJSON_GetObjectItemCaseSensitive(pos_acc, "count");
            if (!cJSON_IsNumber(pos_bv_o) || !cJSON_IsNumber(vcount_o) ||
                pos_bv_o->valueint < 0 || vcount_o->valueint <= 0) continue;
            const cJSON *pos_bv = cJSON_GetArrayItem(bvs, pos_bv_o->valueint);
            if (!pos_bv) continue;

            const cJSON *pos_off_bv = cJSON_GetObjectItemCaseSensitive(pos_bv, "byteOffset");
            const cJSON *pos_off_ac = cJSON_GetObjectItemCaseSensitive(pos_acc, "byteOffset");
            const cJSON *pos_stride_o = cJSON_GetObjectItemCaseSensitive(pos_bv, "byteStride");
            size_t pos_off = (cJSON_IsNumber(pos_off_bv) && pos_off_bv->valuedouble > 0 ? (size_t)pos_off_bv->valuedouble : 0) +
                             (cJSON_IsNumber(pos_off_ac) && pos_off_ac->valuedouble > 0 ? (size_t)pos_off_ac->valuedouble : 0);
            size_t pos_stride = (cJSON_IsNumber(pos_stride_o) && pos_stride_o->valuedouble >= 12.0) ? (size_t)pos_stride_o->valuedouble : 12;
            uint32_t vcount = (uint32_t)vcount_o->valueint;
            if (vcount > 2000000u || pos_off > bin_len ||
                (size_t)(vcount - 1u) * pos_stride + 12u > bin_len - pos_off) { cJSON_Delete(gltf); return false; }

            const cJSON *norm_acc_o = cJSON_GetObjectItemCaseSensitive(attrs, "NORMAL");
            const cJSON *norm_acc = (cJSON_IsNumber(norm_acc_o) && norm_acc_o->valueint >= 0) ? cJSON_GetArrayItem(accessors, norm_acc_o->valueint) : NULL;
            const cJSON *norm_bv_o = norm_acc ? cJSON_GetObjectItemCaseSensitive(norm_acc, "bufferView") : NULL;
            const cJSON *norm_bv = (cJSON_IsNumber(norm_bv_o) && norm_bv_o->valueint >= 0) ? cJSON_GetArrayItem(bvs, norm_bv_o->valueint) : NULL;
            size_t norm_off = 0, norm_stride = 12;
            bool has_norm = false;
            if (norm_acc && norm_bv) {
                const cJSON *ob = cJSON_GetObjectItemCaseSensitive(norm_bv, "byteOffset");
                const cJSON *oa = cJSON_GetObjectItemCaseSensitive(norm_acc, "byteOffset");
                const cJSON *st = cJSON_GetObjectItemCaseSensitive(norm_bv, "byteStride");
                norm_off = (cJSON_IsNumber(ob) && ob->valuedouble > 0 ? (size_t)ob->valuedouble : 0) +
                           (cJSON_IsNumber(oa) && oa->valuedouble > 0 ? (size_t)oa->valuedouble : 0);
                norm_stride = (cJSON_IsNumber(st) && st->valuedouble >= 12.0) ? (size_t)st->valuedouble : 12;
                if (norm_off <= bin_len && (size_t)(vcount - 1u) * norm_stride + 12u <= bin_len - norm_off) has_norm = true;
            }

            const cJSON *uv_acc_o = cJSON_GetObjectItemCaseSensitive(attrs, "TEXCOORD_0");
            const cJSON *uv_acc = (cJSON_IsNumber(uv_acc_o) && uv_acc_o->valueint >= 0) ? cJSON_GetArrayItem(accessors, uv_acc_o->valueint) : NULL;
            const cJSON *uv_bv_o = uv_acc ? cJSON_GetObjectItemCaseSensitive(uv_acc, "bufferView") : NULL;
            const cJSON *uv_bv = (cJSON_IsNumber(uv_bv_o) && uv_bv_o->valueint >= 0) ? cJSON_GetArrayItem(bvs, uv_bv_o->valueint) : NULL;
            size_t uv_off = 0, uv_stride = 8;
            bool has_uv = false;
            if (uv_acc && uv_bv) {
                const cJSON *ob = cJSON_GetObjectItemCaseSensitive(uv_bv, "byteOffset");
                const cJSON *oa = cJSON_GetObjectItemCaseSensitive(uv_acc, "byteOffset");
                const cJSON *st = cJSON_GetObjectItemCaseSensitive(uv_bv, "byteStride");
                uv_off = (cJSON_IsNumber(ob) && ob->valuedouble > 0 ? (size_t)ob->valuedouble : 0) +
                         (cJSON_IsNumber(oa) && oa->valuedouble > 0 ? (size_t)oa->valuedouble : 0);
                uv_stride = (cJSON_IsNumber(st) && st->valuedouble >= 8.0) ? (size_t)st->valuedouble : 8;
                if (uv_off <= bin_len && (size_t)(vcount - 1u) * uv_stride + 8u <= bin_len - uv_off) has_uv = true;
            }

            const cJSON *idx_acc = cJSON_GetArrayItem(accessors, idx_acc_o->valueint);
            const cJSON *idx_bv_o = cJSON_GetObjectItemCaseSensitive(idx_acc, "bufferView");
            const cJSON *idx_cnt_o = cJSON_GetObjectItemCaseSensitive(idx_acc, "count");
            const cJSON *idx_ct_o = cJSON_GetObjectItemCaseSensitive(idx_acc, "componentType");
            if (!cJSON_IsNumber(idx_bv_o) || !cJSON_IsNumber(idx_cnt_o) || !cJSON_IsNumber(idx_ct_o) ||
                idx_bv_o->valueint < 0 || idx_cnt_o->valueint <= 0) continue;
            const cJSON *idx_bv = cJSON_GetArrayItem(bvs, idx_bv_o->valueint);
            if (!idx_bv) continue;
            const cJSON *idx_off_bv = cJSON_GetObjectItemCaseSensitive(idx_bv, "byteOffset");
            const cJSON *idx_off_ac = cJSON_GetObjectItemCaseSensitive(idx_acc, "byteOffset");
            const cJSON *idx_st_o = cJSON_GetObjectItemCaseSensitive(idx_bv, "byteStride");
            size_t idx_off = (cJSON_IsNumber(idx_off_bv) && idx_off_bv->valuedouble > 0 ? (size_t)idx_off_bv->valuedouble : 0) +
                             (cJSON_IsNumber(idx_off_ac) && idx_off_ac->valuedouble > 0 ? (size_t)idx_off_ac->valuedouble : 0);
            uint32_t icount = (uint32_t)idx_cnt_o->valueint;
            int ctype = idx_ct_o->valueint;
            size_t ielem = (ctype == 5125) ? 4u : ((ctype == 5123) ? 2u : 1u);
            size_t idx_st = (cJSON_IsNumber(idx_st_o) && idx_st_o->valuedouble >= (double)ielem) ? (size_t)idx_st_o->valuedouble : ielem;
            if (icount > 6000000u || idx_off > bin_len ||
                (size_t)(icount - 1u) * idx_st + ielem > bin_len - idx_off) { cJSON_Delete(gltf); return false; }

            if ((uint64_t)sa->vert_count + vcount > 4000000ULL ||
                (uint64_t)sa->index16_count + sa->index32_count + icount > 12000000ULL) {
                cJSON_Delete(gltf); return false;
            }

            uint32_t vbase = sa->vert_count;
            if (!velo_ensure_verts_cap(sa, vcount)) { cJSON_Delete(gltf); return false; }
            for (uint32_t i = 0; i < vcount; i++) {
                memcpy(sa->pos_verts[vbase + i].pos, bin + pos_off + (size_t)i * pos_stride, sizeof(float) * 3);
                float n3[3] = { 0.0f, 1.0f, 0.0f };
                if (has_norm) memcpy(n3, bin + norm_off + (size_t)i * norm_stride, sizeof(float) * 3);
                float uv2[2] = { 0.0f, 0.0f };
                if (has_uv) memcpy(uv2, bin + uv_off + (size_t)i * uv_stride, sizeof(float) * 2);

                VeloAttrVertex *av = &sa->attr_verts[vbase + i];
                av->norm[0] = velo_snorm16(n3[0]);
                av->norm[1] = velo_snorm16(n3[1]);
                av->norm[2] = velo_snorm16(n3[2]);
                av->norm[3] = 0;
                av->uv[0] = velo_float_to_f16(uv2[0]);
                av->uv[1] = velo_float_to_f16(uv2[1]);
                av->tang[0] = 127; av->tang[1] = 0; av->tang[2] = 0; av->tang[3] = 127;
                velo_encode_oct16(n3[0], n3[1], n3[2], sa->norm_oct[vbase + i].oct);
            }
            sa->vert_count += vcount;

            bool use16 = (vcount <= 65535u);
            uint32_t ibase = 0;
            if (use16) {
                ibase = sa->index16_count;
                if ((size_t)sa->index16_count + icount > sa->index16_cap) {
                    size_t nc = sa->index16_cap ? (size_t)sa->index16_cap : 16384u;
                    while (nc < (size_t)sa->index16_count + icount) nc *= 2u;
                    uint16_t *ni = (uint16_t *)realloc(sa->indices16, nc * sizeof(uint16_t));
                    if (!ni) { cJSON_Delete(gltf); return false; }
                    sa->indices16 = ni;
                    sa->index16_cap = (uint32_t)nc;
                }
                for (uint32_t i = 0; i < icount; i++) {
                    uint32_t local_idx = 0;
                    const uint8_t *ip = bin + idx_off + (size_t)i * idx_st;
                    if (ctype == 5125) memcpy(&local_idx, ip, 4);
                    else if (ctype == 5123) { uint16_t s = 0; memcpy(&s, ip, 2); local_idx = s; }
                    else local_idx = *ip;
                    if (local_idx >= vcount) local_idx = 0;
                    sa->indices16[ibase + i] = (uint16_t)local_idx;
                }
                sa->index16_count += icount;
            } else {
                ibase = sa->index32_count;
                if ((size_t)sa->index32_count + icount > sa->index32_cap) {
                    size_t nc = sa->index32_cap ? (size_t)sa->index32_cap : 16384u;
                    while (nc < (size_t)sa->index32_count + icount) nc *= 2u;
                    uint32_t *ni = (uint32_t *)realloc(sa->indices32, nc * sizeof(uint32_t));
                    if (!ni) { cJSON_Delete(gltf); return false; }
                    sa->indices32 = ni;
                    sa->index32_cap = (uint32_t)nc;
                }
                for (uint32_t i = 0; i < icount; i++) {
                    uint32_t local_idx = 0;
                    const uint8_t *ip = bin + idx_off + (size_t)i * idx_st;
                    if (ctype == 5125) memcpy(&local_idx, ip, 4);
                    else if (ctype == 5123) { uint16_t s = 0; memcpy(&s, ip, 2); local_idx = s; }
                    else local_idx = *ip;
                    if (local_idx >= vcount) local_idx = 0;
                    sa->indices32[ibase + i] = local_idx;
                }
                sa->index32_count += icount;
            }

            VeloPrimDesc *gp = &sa->prims[sa->prim_count++];
            sa->meshes[mesh_slot].prim_count++;
            memset(gp, 0, sizeof(*gp));
            gp->vertex_offset = vbase;
            gp->index_offset = ibase;
            gp->index_count = icount;
            gp->use_idx16 = use16;
            gp->mat.base_color[0] = 1.0f; gp->mat.base_color[1] = 1.0f;
            gp->mat.base_color[2] = 1.0f; gp->mat.base_color[3] = 1.0f;
            gp->mat.metallic = 0.0f;
            gp->mat.roughness = 0.7f;
            gp->mat.has_normal_map = 0;
            gp->mat.pad = 0.0f;
            gp->bc_tex = sa->white_srgb_tex;
            gp->mr_tex = sa->white_lin_tex;
            gp->nm_tex = sa->flat_norm_tex;

            const cJSON *mat_idx_o = cJSON_GetObjectItemCaseSensitive(prim, "material");
            if (cJSON_IsNumber(mat_idx_o) && materials) {
                const cJSON *mat_o = cJSON_GetArrayItem(materials, mat_idx_o->valueint);
                if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(mat_o, "doubleSided"))) {
                    gp->double_sided = true;
                    gp->mat.has_normal_map |= 2u;
                }
                const cJSON *pbr = cJSON_GetObjectItemCaseSensitive(mat_o, "pbrMetallicRoughness");
                if (pbr) {
                    const cJSON *bcf = cJSON_GetObjectItemCaseSensitive(pbr, "baseColorFactor");
                    if (cJSON_GetArraySize(bcf) >= 4) {
                        for (int c = 0; c < 4; c++) gp->mat.base_color[c] = (float)cJSON_GetArrayItem(bcf, c)->valuedouble;
                    }
                    const cJSON *mf = cJSON_GetObjectItemCaseSensitive(pbr, "metallicFactor");
                    const cJSON *rf = cJSON_GetObjectItemCaseSensitive(pbr, "roughnessFactor");
                    if (cJSON_IsNumber(mf)) gp->mat.metallic = (float)mf->valuedouble;
                    if (cJSON_IsNumber(rf)) gp->mat.roughness = (float)rf->valuedouble;
                    const cJSON *bct = cJSON_GetObjectItemCaseSensitive(pbr, "baseColorTexture");
                    const cJSON *bci = bct ? cJSON_GetObjectItemCaseSensitive(bct, "index") : NULL;
                    const cJSON *mrt = cJSON_GetObjectItemCaseSensitive(pbr, "metallicRoughnessTexture");
                    const cJSON *mri = mrt ? cJSON_GetObjectItemCaseSensitive(mrt, "index") : NULL;
                    if (create_packed_bcmr && cJSON_IsNumber(bci)) {
                        int tid = velo_resolve_packed_bcmr(sa, textures, images, bvs, bin, bin_len,
                                                           bci->valueint, cJSON_IsNumber(mri) ? mri->valueint : -1,
                                                           create_packed_bcmr, user);
                        if (tid >= 0) gp->bc_tex = tid;
                    } else {
                        if (cJSON_IsNumber(bci)) {
                            int tid = velo_resolve_tex(sa, textures, images, bvs, bin, bin_len, bci->valueint, true, create_tex, user);
                            if (tid >= 0) gp->bc_tex = tid;
                        }
                        if (cJSON_IsNumber(mri)) {
                            int tid = velo_resolve_tex(sa, textures, images, bvs, bin, bin_len, mri->valueint, false, create_tex, user);
                            if (tid >= 0) gp->mr_tex = tid;
                        }
                    }
                }
                const cJSON *nmt = cJSON_GetObjectItemCaseSensitive(mat_o, "normalTexture");
                const cJSON *nmi = nmt ? cJSON_GetObjectItemCaseSensitive(nmt, "index") : NULL;
                if (cJSON_IsNumber(nmi)) {
                    int tid = create_norm
                        ? velo_resolve_norm(sa, textures, images, bvs, bin, bin_len, nmi->valueint, create_norm, user)
                        : velo_resolve_tex(sa, textures, images, bvs, bin, bin_len, nmi->valueint, false, create_tex, user);
                    if (tid >= 0) {
                        gp->nm_tex = tid;
                        gp->mat.has_normal_map |= 1u;
                    }
                }
            }
            gp->is_untextured = (gp->bc_tex == sa->white_srgb_tex &&
                                 gp->mr_tex == sa->white_lin_tex &&
                                 gp->nm_tex == sa->flat_norm_tex);
            if (!gp->is_untextured) sa->has_textured_prims = true;
            if ((gp->mat.has_normal_map & 1u) != 0u) {
                velo_compute_tangents(sa->pos_verts, sa->attr_verts, vbase, vcount,
                                      use16 ? (const void *)sa->indices16 : (const void *)sa->indices32,
                                      use16, ibase, icount);
            }
            if (!velo_build_shadow_dedup(sa, gp, vbase, vcount)) { cJSON_Delete(gltf); return false; }
            if (!velo_clusterize_range(sa->pos_verts, gp->vertex_offset,
                                       gp->use_idx16 ? (void *)sa->indices16 : (void *)sa->indices32,
                                       gp->use_idx16, gp->index_offset, gp->index_count,
                                       false,
                                       &sa->clusters, &sa->cluster_count, &sa->cluster_cap,
                                       &gp->cluster_offset, &gp->cluster_count)) {
                cJSON_Delete(gltf); return false;
            }
            if (!velo_clusterize_range(gp->sh_use_idx16 ? sa->sh_pos_verts : sa->pos_verts,
                                       gp->sh_vertex_offset,
                                       gp->sh_use_idx16 ? (void *)sa->sh_indices16 : (void *)sa->indices32,
                                       gp->sh_use_idx16, gp->sh_index_offset, gp->sh_index_count,
                                       true,
                                       &sa->sh_clusters, &sa->sh_cluster_count, &sa->sh_cluster_cap,
                                       &gp->sh_cluster_offset, &gp->sh_cluster_count)) {
                cJSON_Delete(gltf); return false;
            }
        }
    }
    cJSON_Delete(gltf);
    return true;
}

static bool velo_load_scene_assets_ex(VeloSceneAssets *sa, VeloReadAssetFn read_asset,
                                      VeloCreateSolidTexFn create_solid, VeloCreateTexFn create_tex,
                                      VeloCreatePackedBcMrFn create_packed_bcmr, VeloCreateNormTexFn create_norm,
                                      void *user) {
    memset(sa, 0, sizeof(*sa));
    strcpy(sa->manifest_sha256, "unknown");

    size_t mlen = 0;
    uint8_t *mraw = read_asset(VELO_MANIFEST_FILE, &mlen, user);
    if (mraw && mlen > 0) {
        char *mstr = (char *)malloc(mlen + 1);
        memcpy(mstr, mraw, mlen);
        mstr[mlen] = '\0';
        cJSON *mj = cJSON_Parse(mstr);
        free(mstr);
        free(mraw);
        if (mj) {
            const cJSON *sha = cJSON_GetObjectItemCaseSensitive(mj, "manifest_sha256");
            if (cJSON_IsString(sha) && sha->valuestring) {
                snprintf(sa->manifest_sha256, sizeof(sa->manifest_sha256), "%s", sha->valuestring);
            }
            cJSON_Delete(mj);
        }
    }

    sa->white_srgb_tex = create_solid(255, 255, 255, 255, true, user);
    sa->white_lin_tex = create_solid(255, 255, 255, 255, false, user);
    sa->flat_norm_tex = create_solid(128, 128, 255, 255, false, user);

    for (int i = 0; i < VELO_MESH_COUNT; i++) {
        size_t glen = 0;
        uint8_t *graw = read_asset(VELO_MESH_FILES[i], &glen, user);
        bool ok = graw && velo_load_one_glb(sa, i, graw, glen, create_tex, create_packed_bcmr, create_norm, user);
        if (graw) free(graw);
        if (!ok) return false;
    }
    return true;
}

static inline bool velo_load_scene_assets(VeloSceneAssets *sa, VeloReadAssetFn read_asset,
                                          VeloCreateSolidTexFn create_solid, VeloCreateTexFn create_tex, void *user) {
    return velo_load_scene_assets_ex(sa, read_asset, create_solid, create_tex, NULL, NULL, user);
}

static inline bool velo_load_mustang_assets_ex(VeloSceneAssets *sa, VeloReadAssetFn read_asset,
                                        VeloCreateSolidTexFn create_solid, VeloCreateTexFn create_tex,
                                        VeloCreatePackedBcMrFn create_packed_bcmr, VeloCreateNormTexFn create_norm,
                                        void *user) {
    memset(sa, 0, sizeof(*sa));
    snprintf(sa->manifest_sha256, sizeof(sa->manifest_sha256), "%s",
             "c0716ff92fd86320bc114dc7ff502a1714c019ee8695542164f73a2d7ec44a20");

    sa->white_srgb_tex = create_solid(255, 255, 255, 255, true, user);
    sa->white_lin_tex = create_solid(255, 255, 255, 255, false, user);
    sa->flat_norm_tex = create_solid(128, 128, 255, 255, false, user);

    size_t glen = 0;
    uint8_t *graw = read_asset("mustang.glb", &glen, user);
    bool ok = graw && velo_load_one_glb(sa, 0, graw, glen, create_tex, create_packed_bcmr, create_norm, user);
    if (graw) free(graw);
    if (!ok) return false;

    /* Append procedural 70x70m studio floor at meshes[1] (CCW facing +Y) */
    uint32_t vbase = sa->vert_count;
    if (!velo_ensure_verts_cap(sa, 4u)) return false;
    static const float fx[4] = { -35.0f, -35.0f, 35.0f, 35.0f };
    static const float fz[4] = { -35.0f,  35.0f, 35.0f, -35.0f };
    static const float fu[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
    static const float fv[4] = { 0.0f, 1.0f, 1.0f, 0.0f };
    for (int i = 0; i < 4; i++) {
        VeloPosVertex *pv = &sa->pos_verts[vbase + (uint32_t)i];
        pv->pos[0] = fx[i]; pv->pos[1] = 0.0f; pv->pos[2] = fz[i];
        VeloAttrVertex *av = &sa->attr_verts[vbase + (uint32_t)i];
        av->norm[0] = 0; av->norm[1] = 32767; av->norm[2] = 0; av->norm[3] = 0;
        av->uv[0] = velo_float_to_f16(fu[i]);
        av->uv[1] = velo_float_to_f16(fv[i]);
        av->tang[0] = 127; av->tang[1] = 0; av->tang[2] = 0; av->tang[3] = 127;
        velo_encode_oct16(0.0f, 1.0f, 0.0f, sa->norm_oct[vbase + (uint32_t)i].oct);
    }
    sa->vert_count += 4u;

    uint32_t ibase = sa->index16_count;
    if ((size_t)sa->index16_count + 6u > sa->index16_cap) {
        size_t nc = (size_t)sa->index16_cap + 16u;
        uint16_t *ni = (uint16_t *)realloc(sa->indices16, nc * sizeof(uint16_t));
        if (!ni) return false;
        sa->indices16 = ni; sa->index16_cap = (uint32_t)nc;
    }
    static const uint16_t fidx[6] = { 0, 1, 2, 0, 2, 3 };
    for (int i = 0; i < 6; i++) sa->indices16[ibase + (uint32_t)i] = fidx[i];
    sa->index16_count += 6u;

    sa->meshes[1].prim_offset = sa->prim_count;
    sa->meshes[1].prim_count = 1;
    VeloPrimDesc *fp = &sa->prims[sa->prim_count++];
    memset(fp, 0, sizeof(*fp));
    fp->vertex_offset = vbase;
    fp->index_offset = ibase;
    fp->index_count = 6u;
    fp->use_idx16 = true;
    fp->is_untextured = true;
    fp->bc_tex = sa->white_srgb_tex;
    fp->mr_tex = sa->white_lin_tex;
    fp->nm_tex = sa->flat_norm_tex;
    fp->mat.base_color[0] = 0.05f; fp->mat.base_color[1] = 0.06f;
    fp->mat.base_color[2] = 0.08f; fp->mat.base_color[3] = 1.0f;
    fp->mat.metallic = 0.08f;
    fp->mat.roughness = 0.62f;
    fp->mat.has_normal_map = 0;
    fp->mat.pad = 0.0f;
    if (!velo_build_shadow_dedup(sa, fp, vbase, 4u)) return false;
    if (!velo_clusterize_range(sa->pos_verts, fp->vertex_offset, sa->indices16, true,
                               fp->index_offset, fp->index_count, false,
                               &sa->clusters, &sa->cluster_count, &sa->cluster_cap,
                               &fp->cluster_offset, &fp->cluster_count)) return false;
    if (!velo_clusterize_range(sa->sh_pos_verts, fp->sh_vertex_offset, sa->sh_indices16, true,
                               fp->sh_index_offset, fp->sh_index_count, false,
                               &sa->sh_clusters, &sa->sh_cluster_count, &sa->sh_cluster_cap,
                               &fp->sh_cluster_offset, &fp->sh_cluster_count)) return false;
    return true;
}

static inline void velo_free_cpu_geometry(VeloSceneAssets *sa) {
    free(sa->pos_verts);
    free(sa->norm_oct);
    free(sa->attr_verts);
    free(sa->indices16);
    free(sa->indices32);
    free(sa->sh_pos_verts);
    free(sa->sh_indices16);
    sa->pos_verts = NULL;
    sa->norm_oct = NULL;
    sa->attr_verts = NULL;
    sa->indices16 = NULL;
    sa->indices32 = NULL;
    sa->sh_pos_verts = NULL;
    sa->sh_indices16 = NULL;
}

static inline void velo_free_clusters(VeloSceneAssets *sa) {
    free(sa->clusters);
    free(sa->sh_clusters);
    sa->clusters = NULL;
    sa->sh_clusters = NULL;
}

typedef struct {
    float model[16];
    float mvp[16];
} VeloInstMat;

typedef struct {
    float p[6][4];
} VeloFrustum;

static inline void velo_mul_m4_raw(float out[16], const float a[16], const float b[16]) {
    for (int col = 0; col < 4; col++) {
        float b0 = b[col * 4 + 0], b1 = b[col * 4 + 1], b2 = b[col * 4 + 2], b3 = b[col * 4 + 3];
        for (int row = 0; row < 4; row++) {
            out[col * 4 + row] = a[0 * 4 + row] * b0 + a[1 * 4 + row] * b1 + a[2 * 4 + row] * b2 + a[3 * 4 + row] * b3;
        }
    }
}

static inline void velo_extract_frustum_z01(VeloFrustum *f, const float vp[16]) {
    float r0[4] = { vp[0], vp[4], vp[8],  vp[12] };
    float r1[4] = { vp[1], vp[5], vp[9],  vp[13] };
    float r2[4] = { vp[2], vp[6], vp[10], vp[14] };
    float r3[4] = { vp[3], vp[7], vp[11], vp[15] };
    for (int i = 0; i < 4; i++) {
        f->p[0][i] = r3[i] + r0[i];
        f->p[1][i] = r3[i] - r0[i];
        f->p[2][i] = r3[i] + r1[i];
        f->p[3][i] = r3[i] - r1[i];
        f->p[4][i] = r2[i];
        f->p[5][i] = r3[i] - r2[i];
    }
    for (int k = 0; k < 6; k++) {
        float l = sqrtf(f->p[k][0] * f->p[k][0] + f->p[k][1] * f->p[k][1] + f->p[k][2] * f->p[k][2]);
        if (l > 1e-6f) {
            float inv = 1.0f / l;
            f->p[k][0] *= inv; f->p[k][1] *= inv; f->p[k][2] *= inv; f->p[k][3] *= inv;
        }
    }
}

static inline bool velo_cluster_visible_persp(const VeloCluster *c, const float m[16],
                                              const VeloFrustum *fr, const float eye[3]) {
    float wx = m[0] * c->center[0] + m[4] * c->center[1] + m[8]  * c->center[2] + m[12];
    float wy = m[1] * c->center[0] + m[5] * c->center[1] + m[9]  * c->center[2] + m[13];
    float wz = m[2] * c->center[0] + m[6] * c->center[1] + m[10] * c->center[2] + m[14];
    for (int i = 0; i < 6; i++) {
        if (fr->p[i][0] * wx + fr->p[i][1] * wy + fr->p[i][2] * wz + fr->p[i][3] < -c->radius) {
            return false;
        }
    }
    if (c->cone_cutoff < 0.999f) {
        float ax = m[0] * c->cone_axis[0] + m[4] * c->cone_axis[1] + m[8]  * c->cone_axis[2];
        float ay = m[1] * c->cone_axis[0] + m[5] * c->cone_axis[1] + m[9]  * c->cone_axis[2];
        float az = m[2] * c->cone_axis[0] + m[6] * c->cone_axis[1] + m[10] * c->cone_axis[2];
        float dx = wx - eye[0], dy = wy - eye[1], dz = wz - eye[2];
        float dist = sqrtf(dx * dx + dy * dy + dz * dz);
        if ((dx * ax + dy * ay + dz * az) >= c->cone_cutoff * dist + c->radius) {
            return false;
        }
    }
    return true;
}

static inline bool velo_cluster_visible_ortho(const VeloCluster *c, const float m[16], const float light_dir[3]) {
    if (c->cone_cutoff >= 0.999f) return true;
    float ax = m[0] * c->cone_axis[0] + m[4] * c->cone_axis[1] + m[8]  * c->cone_axis[2];
    float ay = m[1] * c->cone_axis[0] + m[5] * c->cone_axis[1] + m[9]  * c->cone_axis[2];
    float az = m[2] * c->cone_axis[0] + m[6] * c->cone_axis[1] + m[10] * c->cone_axis[2];
    return (light_dir[0] * ax + light_dir[1] * ay + light_dir[2] * az) < c->cone_cutoff;
}

#endif /* VELO_GLB_H */
