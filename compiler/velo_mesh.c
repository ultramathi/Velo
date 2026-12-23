/* Bake one object-space GLB mesh into both standalone backends at compile time.
 * Velo's draw_mesh supplies the transform and tint, not a glTF scene graph. */
#include "velo_ast.h"
#include "../runtime/cJSON.h"
#include <math.h>
#include <limits.h>

#define MAX_FILE (32u << 20)
#define MAX_VERTICES 1000000u
#define MAX_INDICES 3000000u

typedef struct {
    const unsigned char *bytes;
    size_t stride, count, width;
} Stream;

static uint32_t le32(const unsigned char *p) {
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static const cJSON *field(const cJSON *o, const char *name) {
    return cJSON_GetObjectItemCaseSensitive(o, name);
}

static int number(const cJSON *o, const char *name, int fallback) {
    const cJSON *v = field(o, name);
    if (!v) return fallback;
    if (!cJSON_IsNumber(v) || !(v->valuedouble >= 0 && v->valuedouble <= INT_MAX) ||
        v->valuedouble != v->valueint)
        return -1;
    return v->valueint;
}

static const cJSON *item(const cJSON *root, const char *name, int i) {
    const cJSON *array = field(root, name);
    return i >= 0 && cJSON_IsArray(array) ? cJSON_GetArrayItem(array, i) : NULL;
}

/* Validate both the view and the final strided element before forming a pointer. */
static bool stream(const cJSON *root, const unsigned char *bin, size_t len, int id, int dims, Stream *out) {
    const cJSON *a = item(root, "accessors", id);
    const cJSON *v = item(root, "bufferViews", number(a, "bufferView", -1));
    const cJSON *type = field(a, "type");
    const char *want = dims == 1 ? "SCALAR" : dims == 2 ? "VEC2" : "VEC3";
    if (!v || number(v, "buffer", -1) != 0 || !cJSON_IsString(type) || strcmp(type->valuestring, want) ||
        field(a, "sparse") || cJSON_IsTrue(field(a, "normalized")))
        return false;
    int component = number(a, "componentType", -1);
    int width = 4 * dims;
    if (dims == 1) {
        if (component == 5121)
            width = 1;
        else if (component == 5123)
            width = 2;
        else if (component != 5125)
            return false;
    } else if (component != 5126)
        return false;
    int base = number(v, "byteOffset", 0), size = number(v, "byteLength", -1);
    int start = number(a, "byteOffset", 0), count = number(a, "count", -1);
    int step = number(v, "byteStride", width);
    if (base < 0 || size < width || (size_t)base > len || (size_t)size > len - base || start < 0 ||
        start > size - width || step < width || step > 252 || count < 1 ||
        count - 1 > (size - start - width) / step)
        return false;
    *out = (Stream){bin + base + start, (size_t)step, (size_t)count, (size_t)width};
    return true;
}

static bool floats(const Stream *s, size_t i, float *dst) {
    for (size_t k = 0; k < s->width / 4; ++k) {
        uint32_t bits = le32(s->bytes + i * s->stride + 4 * k);
        memcpy(&dst[k], &bits, 4);
        if (!isfinite(dst[k])) return false;
    }
    return true;
}

typedef struct {
    Stream pos, normal, uv, index;
} Primitive;

static bool decode(VlArena *arena, VlMeshDecl *mesh, const cJSON *root, const unsigned char *bin, size_t len,
                   size_t *vertices, size_t *indices) {
    const cJSON *buffer = item(root, "buffers", 0);
    int bytes = number(buffer, "byteLength", -1);
    const cJSON *version = field(field(root, "asset"), "version");
    if (!cJSON_IsString(version) || strcmp(version->valuestring, "2.0") || bytes < 1 || (size_t)bytes > len ||
        len - bytes > 3 || field(buffer, "uri") || item(root, "buffers", 1) || item(root, "meshes", 1) ||
        field(root, "extensionsRequired"))
        return false;
    const cJSON *prims = field(item(root, "meshes", 0), "primitives");
    if (!cJSON_IsArray(prims)) return false;
    int count = cJSON_GetArraySize(prims);
    if (count < 1 || count > 1024) return false;
    Primitive *parts = vl_arena_alloc(arena, sizeof(*parts) * (size_t)count);
    int k = 0;
    const cJSON *p;
    cJSON_ArrayForEach(p, prims) {
        Primitive *part = &parts[k++];
        const cJSON *attrs = field(p, "attributes");
        if (number(p, "mode", 4) != 4 || field(p, "targets") ||
            !stream(root, bin, bytes, number(attrs, "POSITION", -1), 3, &part->pos))
            return false;
        size_t nv = part->pos.count;
        if (field(attrs, "NORMAL") &&
            (!stream(root, bin, bytes, number(attrs, "NORMAL", -1), 3, &part->normal) ||
             part->normal.count != nv))
            return false;
        if (field(attrs, "TEXCOORD_0") &&
            (!stream(root, bin, bytes, number(attrs, "TEXCOORD_0", -1), 2, &part->uv) || part->uv.count != nv))
            return false;
        if (field(p, "indices")) {
            if (!stream(root, bin, bytes, number(p, "indices", -1), 1, &part->index)) return false;
        } else
            part->index.count = nv;
        size_t ni = part->index.count;
        if (ni % 3 || nv > MAX_VERTICES - *vertices || ni > MAX_INDICES - *indices) return false;
        *vertices += nv;
        *indices += ni;
        mesh->vertex_count += nv;
        mesh->index_count += ni;
    }
    mesh->vertices = vl_arena_alloc(arena, mesh->vertex_count * 8 * sizeof(float));
    mesh->indices = vl_arena_alloc(arena, mesh->index_count * sizeof(uint32_t));
    size_t first = 0, next = 0;
    for (k = 0; k < count; ++k) {
        Primitive *part = &parts[k];
        for (size_t i = 0; i < part->pos.count; ++i) {
            float *v = mesh->vertices + 8 * (first + i);
            if (!floats(&part->pos, i, v) || !floats(&part->normal, i, v + 3) || !floats(&part->uv, i, v + 6))
                return false;
        }
        for (size_t i = 0; i < part->index.count; ++i) {
            Stream *s = &part->index;
            uint32_t id = (uint32_t)i;
            if (s->bytes) {
                const unsigned char *src = s->bytes + i * s->stride;
                id = s->width == 4 ? le32(src) : s->width == 2 ? src[0] | (uint32_t)src[1] << 8 : src[0];
            }
            if (id >= part->pos.count) return false;
            mesh->indices[next++] = (uint32_t)first + id;
        }
        if (!part->normal.bytes) {
            // Area-weighted vertex normals for meshes without NORMAL.
            for (size_t j = next - part->index.count; j < next; j += 3) {
                float *v[3];
                for (int t = 0; t < 3; ++t)
                    v[t] = mesh->vertices + 8 * mesh->indices[j + t];
                for (int d = 0; d < 3; ++d) {
                    int x = (d + 1) % 3, y = (d + 2) % 3;
                    float cross =
                        (v[1][x] - v[0][x]) * (v[2][y] - v[0][y]) - (v[2][x] - v[0][x]) * (v[1][y] - v[0][y]);
                    for (int t = 0; t < 3; ++t)
                        v[t][3 + d] += cross;
                }
            }
            for (size_t i = 0; i < part->pos.count; ++i) {
                float *n = mesh->vertices + 8 * (first + i) + 3;
                float length = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                if (!isfinite(length)) return false;
                if (length > 0)
                    for (int d = 0; d < 3; ++d)
                        n[d] /= length;
                else
                    n[2] = 1;
            }
        }
        first += part->pos.count;
    }
    return true;
}

static bool load_glb(VlArena *arena, VlMeshDecl *mesh, const char *path, size_t *nv, size_t *ni) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    bool ok = false;
    unsigned char *data = NULL;
    cJSON *root = NULL;
    if (fseek(f, 0, SEEK_END)) goto done;
    long length = ftell(f);
    if (length < 28 || length > MAX_FILE || fseek(f, 0, SEEK_SET)) goto done;
    size_t len = (size_t)length;
    data = malloc(len);
    if (!data || fread(data, 1, len, f) != len || memcmp(data, "glTF", 4) || le32(data + 4) != 2 ||
        le32(data + 8) != len || memcmp(data + 16, "JSON", 4))
        goto done;
    size_t json_len = le32(data + 12);
    if (!json_len || json_len % 4 || json_len > len - 28) goto done;
    unsigned char *chunk = data + 20 + json_len;
    size_t bin_len = le32(chunk);
    if (memcmp(chunk + 4, "BIN\0", 4) || bin_len % 4 || bin_len != len - 28 - json_len) goto done;
    *chunk = 0; // terminate JSON after reading the binary chunk length
    root = cJSON_ParseWithLengthOpts((char *)data + 20, json_len + 1, NULL, 1);
    if (root) ok = decode(arena, mesh, root, chunk + 8, bin_len, nv, ni);
done:
    cJSON_Delete(root);
    free(data);
    fclose(f);
    return ok;
}

bool vl_import_meshes(VlArena *arena, VlProgram *prog) {
    const char *slash = strrchr(prog->src_path, '/');
    int dirlen = slash ? (int)(slash - prog->src_path + 1) : 0;
    size_t nv = 0, ni = 0;
    if (prog->mesh_count > 64) {
        fprintf(stderr, "%s: at most 64 meshes are supported\n", prog->src_path);
        return false;
    }
    for (int i = 0; i < prog->mesh_count; ++i) {
        VlMeshDecl *mesh = &prog->meshes[i];
        if (strcmp(mesh->kind, "glb")) continue;
        char path[4096];
        int n = snprintf(path, sizeof(path), "%.*s%s/%s", dirlen, prog->src_path, prog->assets_dir, mesh->arg);
        if (n < 0 || (size_t)n >= sizeof(path) || !load_glb(arena, mesh, path, &nv, &ni)) {
            fprintf(stderr, "%s:%d:%d: cannot import GLB '%s' (expected one static triangle mesh in '%s')\n",
                    prog->src_path, mesh->line, mesh->col, mesh->arg, prog->assets_dir);
            return false;
        }
    }
    return true;
}
