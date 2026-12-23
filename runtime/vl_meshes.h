/*
 * vl_meshes.h — Velo 1.0 Procedural 3D Mesh Builder (Mega VBO/IBO)
 */
#ifndef VL_MESHES_H
#define VL_MESHES_H

#include "vl_core.h"

typedef struct {
    float pos[3];
    float norm[3];
    float uv[2];
} VlVert3D;

typedef struct {
    uint32_t index_offset;
    uint32_t index_count;
} VlMeshRange;

typedef struct {
    VlVert3D *verts;
    uint32_t vert_count;
    uint32_t vert_cap;

    uint32_t *indices;
    uint32_t index_count;
    uint32_t index_cap;

    VlMeshRange ranges[VL_MAX_MESHES];
    int count;
} VlMeshBank;

static inline uint32_t vl_mb_push_vert(VlMeshBank *b, float px, float py, float pz,
                                       float nx, float ny, float nz, float u, float v) {
    if (b->vert_count >= b->vert_cap) {
        b->vert_cap = b->vert_cap ? b->vert_cap * 2 : 1024;
        b->verts = (VlVert3D *)realloc(b->verts, (size_t)b->vert_cap * sizeof(VlVert3D));
    }
    uint32_t id = b->vert_count++;
    b->verts[id] = (VlVert3D){ .pos = {px, py, pz}, .norm = {nx, ny, nz}, .uv = {u, v} };
    return id;
}

static inline void vl_mb_push_tri(VlMeshBank *b, uint32_t a, uint32_t b0, uint32_t c) {
    if (b->index_count + 3 > b->index_cap) {
        b->index_cap = b->index_cap ? b->index_cap * 2 : 2048;
        b->indices = (uint32_t *)realloc(b->indices, (size_t)b->index_cap * sizeof(uint32_t));
    }
    b->indices[b->index_count++] = a;
    b->indices[b->index_count++] = b0;
    b->indices[b->index_count++] = c;
}

static inline void vl_gen_cube(VlMeshBank *b) {
    static const float p[6][12] = {
        {-.5f,-.5f, .5f,  .5f,-.5f, .5f,  .5f, .5f, .5f, -.5f, .5f, .5f}, /* +Z */
        { .5f,-.5f, .5f,  .5f,-.5f,-.5f,  .5f, .5f,-.5f,  .5f, .5f, .5f}, /* +X */
        { .5f,-.5f,-.5f, -.5f,-.5f,-.5f, -.5f, .5f,-.5f,  .5f, .5f,-.5f}, /* -Z */
        {-.5f,-.5f,-.5f, -.5f,-.5f, .5f, -.5f, .5f, .5f, -.5f, .5f,-.5f}, /* -X */
        {-.5f, .5f, .5f,  .5f, .5f, .5f,  .5f, .5f,-.5f, -.5f, .5f,-.5f}, /* +Y */
        {-.5f,-.5f,-.5f,  .5f,-.5f,-.5f,  .5f,-.5f, .5f, -.5f,-.5f, .5f}, /* -Y */
    };
    static const float n[6][3] = {
        {0,0,1}, {1,0,0}, {0,0,-1}, {-1,0,0}, {0,1,0}, {0,-1,0}
    };
    static const float uv[4][2] = { {0,1}, {1,1}, {1,0}, {0,0} };
    for (int f = 0; f < 6; f++) {
        uint32_t base = b->vert_count;
        for (int k = 0; k < 4; k++) {
            vl_mb_push_vert(b, p[f][k * 3 + 0], p[f][k * 3 + 1], p[f][k * 3 + 2],
                            n[f][0], n[f][1], n[f][2], uv[k][0], uv[k][1]);
        }
        vl_mb_push_tri(b, base + 0, base + 1, base + 2);
        vl_mb_push_tri(b, base + 0, base + 2, base + 3);
    }
}

static inline void vl_gen_plane(VlMeshBank *b) {
    uint32_t base = b->vert_count;
    vl_mb_push_vert(b, -0.5f, 0.0f,  0.5f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f);
    vl_mb_push_vert(b,  0.5f, 0.0f,  0.5f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f);
    vl_mb_push_vert(b,  0.5f, 0.0f, -0.5f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f);
    vl_mb_push_vert(b, -0.5f, 0.0f, -0.5f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f);
    vl_mb_push_tri(b, base + 0, base + 1, base + 2);
    vl_mb_push_tri(b, base + 0, base + 2, base + 3);
}

static inline void vl_gen_sphere(VlMeshBank *b) {
    const int stacks = 12, slices = 16;
    uint32_t base = b->vert_count;
    for (int y = 0; y <= stacks; y++) {
        float v = (float)y / (float)stacks;
        float phi = v * (float)M_PI;
        for (int x = 0; x <= slices; x++) {
            float u = (float)x / (float)slices;
            float theta = u * 2.0f * (float)M_PI;
            float nx = sinf(phi) * cosf(theta);
            float ny = cosf(phi);
            float nz = sinf(phi) * sinf(theta);
            vl_mb_push_vert(b, nx * 0.5f, ny * 0.5f, nz * 0.5f, nx, ny, nz, u, v);
        }
    }
    int stride = slices + 1;
    for (int y = 0; y < stacks; y++) {
        for (int x = 0; x < slices; x++) {
            uint32_t a = base + (uint32_t)(y * stride + x);
            uint32_t b0 = a + 1;
            uint32_t c = a + (uint32_t)stride;
            uint32_t d = c + 1;
            if (y != 0) vl_mb_push_tri(b, a, b0, c);
            if (y != stacks - 1) vl_mb_push_tri(b, b0, d, c);
        }
    }
}

static inline void vl_gen_cylinder(VlMeshBank *b) {
    const int segs = 16;
    uint32_t side_base = b->vert_count;
    for (int y = 0; y <= 1; y++) {
        float py = (y == 0) ? -0.5f : 0.5f;
        for (int i = 0; i <= segs; i++) {
            float u = (float)i / (float)segs;
            float ang = u * 2.0f * (float)M_PI;
            float nx = cosf(ang), nz = sinf(ang);
            vl_mb_push_vert(b, nx * 0.5f, py, nz * 0.5f, nx, 0.0f, nz, u, (float)y);
        }
    }
    int stride = segs + 1;
    for (int i = 0; i < segs; i++) {
        uint32_t a = side_base + (uint32_t)i;
        uint32_t b0 = a + 1;
        uint32_t c = a + (uint32_t)stride;
        uint32_t d = c + 1;
        vl_mb_push_tri(b, a, c, b0);
        vl_mb_push_tri(b, b0, c, d);
    }
    uint32_t top_c = vl_mb_push_vert(b, 0.0f, 0.5f, 0.0f, 0.0f, 1.0f, 0.0f, 0.5f, 0.5f);
    uint32_t top_ring = b->vert_count;
    for (int i = 0; i <= segs; i++) {
        float ang = ((float)i / (float)segs) * 2.0f * (float)M_PI;
        vl_mb_push_vert(b, cosf(ang) * 0.5f, 0.5f, sinf(ang) * 0.5f, 0.0f, 1.0f, 0.0f, 0.5f, 0.5f);
    }
    for (int i = 0; i < segs; i++) vl_mb_push_tri(b, top_c, top_ring + (uint32_t)i + 1, top_ring + (uint32_t)i);

    uint32_t bot_c = vl_mb_push_vert(b, 0.0f, -0.5f, 0.0f, 0.0f, -1.0f, 0.0f, 0.5f, 0.5f);
    uint32_t bot_ring = b->vert_count;
    for (int i = 0; i <= segs; i++) {
        float ang = ((float)i / (float)segs) * 2.0f * (float)M_PI;
        vl_mb_push_vert(b, cosf(ang) * 0.5f, -0.5f, sinf(ang) * 0.5f, 0.0f, -1.0f, 0.0f, 0.5f, 0.5f);
    }
    for (int i = 0; i < segs; i++) vl_mb_push_tri(b, bot_c, bot_ring + (uint32_t)i, bot_ring + (uint32_t)i + 1);
}

static inline void vl_build_mesh_bank(VlMeshBank *b, const VlMeshSpec *specs, int count) {
    memset(b, 0, sizeof(*b));
    if (count <= 0) {
        b->count = 1;
        b->ranges[0].index_offset = 0;
        vl_gen_cube(b);
        b->ranges[0].index_count = b->index_count;
        return;
    }
    b->count = count < VL_MAX_MESHES ? count : VL_MAX_MESHES;
    for (int i = 0; i < b->count; i++) {
        uint32_t start = b->index_count;
        b->ranges[i].index_offset = start;
        switch (specs[i].kind) {
            case VL_MESH_PLANE: vl_gen_plane(b); break;
            case VL_MESH_SPHERE: vl_gen_sphere(b); break;
            case VL_MESH_CYLINDER: vl_gen_cylinder(b); break;
            case VL_MESH_GLB: {
                const VlMeshSpec *m = &specs[i];
                uint32_t base = b->vert_count;
                if (!m->vertices || !m->indices || !m->index_count || m->index_count % 3) {
                    fprintf(stderr, "Velo: missing compiled geometry for mesh %d\n", i);
                    exit(EXIT_FAILURE);
                }
                for (uint32_t j = 0; j < m->vertex_count; ++j) {
                    const float *v = m->vertices + j * 8;
                    vl_mb_push_vert(b, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
                }
                for (uint32_t j = 0; j < m->index_count; j += 3) {
                    const uint32_t *tri = m->indices + j;
                    vl_mb_push_tri(b, base + tri[0], base + tri[1], base + tri[2]);
                }
                break;
            }
            case VL_MESH_CUBE: vl_gen_cube(b); break;
        }
        b->ranges[i].index_count = b->index_count - start;
    }
}

static inline void vl_free_mesh_bank(VlMeshBank *b) {
    free(b->verts);
    free(b->indices);
    memset(b, 0, sizeof(*b));
}

#endif /* VL_MESHES_H */
