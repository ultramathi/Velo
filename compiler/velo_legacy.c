#if defined(__linux__) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE 1
#endif
/*
 * veloc.c — Zero-Dependency Single-Binary Compiler & Build CLI for Velo (.velo)
 * Compiles `.velo` source -> C11 AST header (`velo_app_gen.h`) -> Native Metal (iOS) / Vulkan 1.1 (Android)
 * Build host binary: cc -O3 -Wall -Wextra -std=c11 compiler/veloc.c -o /tmp/veloc
 */
#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "velo_android.h"

#define MAX_TOKS 4096
#define MAX_MESHES 16
#define MAX_ENTITIES 32
#define MAX_POOLS 16
#define MAX_PHASES 8

typedef enum {
    TOK_EOF = 0,
    TOK_IDENT,
    TOK_STRING,
    TOK_NUMBER,
    TOK_LBRACE,
    TOK_RBRACE,
    TOK_LPAREN,
    TOK_RPAREN,
    TOK_COLON,
    TOK_SEMI,
    TOK_COMMA,
    TOK_EQ,
} TokKind;

typedef struct {
    TokKind kind;
    char text[128];
    double num;
    uint32_t u32;
    bool is_hex;
    int line;
    int col;
} Token;

typedef struct {
    char name[64];
    char id[128];
    char version[32];
    char assets_dir[128];
    char manifest[128];
    float clear_color[4];
    int shadow_map;
    int target_fps;
    int max_render_pixels;
    bool dedup_textures;
    bool memoryless_depth;
    bool defined;
} VeloApp;

typedef struct {
    char name[64];
    float fov;
    float near_z;
    float far_z;
    float pos[3];
    float target[3];
    bool defined;
} VeloCamera;

typedef struct {
    char name[64];
    float pos[3];
    float target[3];
    float dir[3];
    float color[3];
    float ortho;
    bool has_pos;
    bool has_dir;
} VeloLight;

typedef struct {
    char name[64];
    char file[128];
} VeloMesh;

typedef struct {
    char name[64];
    char mesh[64];
    int mesh_idx;
    float pos[3];
    float yaw;
    float idle;
    float respawn;
    bool is_pivot;
} VeloEntity;

typedef enum {
    EULER_ZX = 0,
    EULER_YX = 1,
} VeloEuler;

typedef struct {
    char name[64];
    char mesh[64];
    int mesh_idx;
    int cap;
    float floor_y;
    float bounce;
    float v_damp;
    float a_damp;
    float b_thresh;
    VeloEuler euler;
} VeloPool;

typedef struct {
    char name[64];
    float windup;
    float strike;
    float recover;
    char split_entity[64];
    int split_entity_idx;
    char pair_left[64];
    char pair_right[64];
    int pair_left_idx;
    int pair_right_idx;
    int pair_count;
    char chip_pool[64];
    int chip_pool_idx;
    int chip_count;
    bool defined;
} VeloAction;

typedef struct {
    char name[64];
    float end_s;
    float interval_s;
    int target_halves;
    int target_chips;
} VeloPhase;

typedef struct {
    char name[64];
    float duration_s;
    uint32_t seed;
    VeloPhase phases[MAX_PHASES];
    int phase_count;
    bool defined;
} VeloBenchmark;

typedef struct {
    char name[64];
    char title[128];
    char accent[16];
    int refresh_hz;
    char button[64];
    char on_tap[64];
    bool defined;
} VeloHud;

typedef struct {
    VeloApp app;
    VeloCamera camera;
    VeloLight sun;
    VeloLight fill;
    bool has_sun;
    bool has_fill;
    float ambient[3];
    bool has_ambient;
    VeloMesh meshes[MAX_MESHES];
    int mesh_count;
    VeloEntity entities[MAX_ENTITIES];
    int entity_count;
    VeloPool pools[MAX_POOLS];
    int pool_count;
    VeloAction action;
    VeloBenchmark bench;
    VeloHud hud;
} VeloProgram;

static Token g_toks[MAX_TOKS];
static int g_ntoks = 0;
static int g_pos = 0;
static const char *g_src_path = "<input>";

static void die_at(int line, int col, const char *fmt, ...) {
    fprintf(stderr, "%s:%d:%d: error: ", g_src_path, line, col);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

static void die_tok(const Token *t, const char *fmt, ...) {
    fprintf(stderr, "%s:%d:%d: error: ", g_src_path, t->line, t->col);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

static char *read_file_text(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "veloc: cannot open '%s': %s\n", path, strerror(errno));
        exit(1);
    }
    if (fseek(f, 0, SEEK_END) == 0) {
        long sz = ftell(f);
        if (sz >= 0 && (size_t)sz <= 32u * 1024u * 1024u && fseek(f, 0, SEEK_SET) == 0) {
            char *buf = (char *)malloc((size_t)sz + 1);
            if (!buf) exit(1);
            size_t n = fread(buf, 1, (size_t)sz, f);
            buf[n] = '\0';
            fclose(f);
            if (out_len) *out_len = n;
            return buf;
        }
    }
    fclose(f);
    fprintf(stderr, "veloc: cannot read seekable source '%s'\n", path);
    exit(1);
}

static void lex(const char *src) {
    g_ntoks = 0;
    g_pos = 0;
    int line = 1, col = 1;
    size_t i = 0;
    while (src[i]) {
        char c = src[i];
        if (c == ' ' || c == '\t' || c == '\r') {
            i++; col++;
            continue;
        }
        if (c == '\n') {
            i++; line++; col = 1;
            continue;
        }
        if (c == '/' && src[i + 1] == '/') {
            while (src[i] && src[i] != '\n') i++;
            continue;
        }
        if (g_ntoks >= MAX_TOKS - 1) die_at(line, col, "token limit exceeded");
        Token *t = &g_toks[g_ntoks++];
        memset(t, 0, sizeof(*t));
        t->line = line;
        t->col = col;

        if (c == '{') { t->kind = TOK_LBRACE; strcpy(t->text, "{"); i++; col++; continue; }
        if (c == '}') { t->kind = TOK_RBRACE; strcpy(t->text, "}"); i++; col++; continue; }
        if (c == '(') { t->kind = TOK_LPAREN; strcpy(t->text, "("); i++; col++; continue; }
        if (c == ')') { t->kind = TOK_RPAREN; strcpy(t->text, ")"); i++; col++; continue; }
        if (c == ':') { t->kind = TOK_COLON;  strcpy(t->text, ":"); i++; col++; continue; }
        if (c == ';') { t->kind = TOK_SEMI;   strcpy(t->text, ";"); i++; col++; continue; }
        if (c == ',') { t->kind = TOK_COMMA;  strcpy(t->text, ","); i++; col++; continue; }
        if (c == '=') { t->kind = TOK_EQ;     strcpy(t->text, "="); i++; col++; continue; }

        if (c == '"') {
            i++; col++;
            size_t len = 0;
            while (src[i] && src[i] != '"' && src[i] != '\n') {
                if (len + 1 >= sizeof(t->text)) die_at(line, col, "string literal too long");
                t->text[len++] = src[i++];
                col++;
            }
            if (src[i] != '"') die_at(line, col, "unterminated string literal");
            t->text[len] = '\0';
            t->kind = TOK_STRING;
            i++; col++;
            continue;
        }

        if (isdigit((unsigned char)c) || (c == '-' && isdigit((unsigned char)src[i + 1]))) {
            size_t start = i;
            if (src[i] == '0' && (src[i + 1] == 'x' || src[i + 1] == 'X')) {
                i += 2; col += 2;
                while (isxdigit((unsigned char)src[i])) { i++; col++; }
                size_t len = i - start;
                if (len >= sizeof(t->text)) len = sizeof(t->text) - 1;
                memcpy(t->text, src + start, len);
                t->text[len] = '\0';
                t->u32 = (uint32_t)strtoul(t->text, NULL, 16);
                t->num = (double)t->u32;
                t->is_hex = true;
                t->kind = TOK_NUMBER;
                continue;
            }
            if (src[i] == '-') { i++; col++; }
            while (isdigit((unsigned char)src[i])) { i++; col++; }
            if (src[i] == '.' && isdigit((unsigned char)src[i + 1])) {
                i++; col++;
                while (isdigit((unsigned char)src[i])) { i++; col++; }
            }
            size_t len = i - start;
            if (len >= sizeof(t->text)) len = sizeof(t->text) - 1;
            memcpy(t->text, src + start, len);
            t->text[len] = '\0';
            t->num = strtod(t->text, NULL);
            t->u32 = (t->num >= 0.0) ? (uint32_t)t->num : (uint32_t)(int32_t)t->num;
            t->kind = TOK_NUMBER;
            continue;
        }

        if (isalpha((unsigned char)c) || c == '_') {
            size_t start = i;
            while (isalnum((unsigned char)src[i]) || src[i] == '_') { i++; col++; }
            size_t len = i - start;
            if (len >= sizeof(t->text)) die_at(line, col, "identifier too long");
            memcpy(t->text, src + start, len);
            t->text[len] = '\0';
            t->kind = TOK_IDENT;
            continue;
        }

        die_at(line, col, "unexpected character '%c'", c);
    }
    Token *eof = &g_toks[g_ntoks++];
    memset(eof, 0, sizeof(*eof));
    eof->kind = TOK_EOF;
    eof->line = line;
    eof->col = col;
}

static const Token *peek(void) { return &g_toks[g_pos < g_ntoks ? g_pos : g_ntoks - 1]; }
static const Token *next(void) {
    const Token *t = peek();
    if (g_pos < g_ntoks - 1) g_pos++;
    return t;
}

static void expect_kind(TokKind k, const char *what) {
    const Token *t = next();
    if (t->kind != k) die_tok(t, "expected %s, got '%s'", what, t->text);
}

static void expect_ident_val(const char *kw) {
    const Token *t = next();
    if (t->kind != TOK_IDENT || strcmp(t->text, kw) != 0) {
        die_tok(t, "expected '%s', got '%s'", kw, t->text);
    }
}

static const char *parse_ident(void) {
    const Token *t = next();
    if (t->kind != TOK_IDENT) die_tok(t, "expected identifier, got '%s'", t->text);
    if (strncmp(t->text, "vl_", 3) == 0 || strncmp(t->text, "velo_", 5) == 0) {
        die_tok(t, "identifier '%s' uses reserved prefix 'vl_' or 'velo_'", t->text);
    }
    return t->text;
}

static const char *parse_string(void) {
    const Token *t = next();
    if (t->kind != TOK_STRING) die_tok(t, "expected string literal, got '%s'", t->text);
    return t->text;
}

static double parse_number(void) {
    const Token *t = next();
    if (t->kind != TOK_NUMBER) die_tok(t, "expected number, got '%s'", t->text);
    return t->num;
}

static bool parse_bool(void) {
    const Token *t = next();
    if (t->kind != TOK_IDENT) die_tok(t, "expected true/false, got '%s'", t->text);
    if (strcmp(t->text, "true") == 0) return true;
    if (strcmp(t->text, "false") == 0) return false;
    die_tok(t, "expected boolean true/false, got '%s'", t->text);
    return false;
}

static void parse_vec3(float out[3]) {
    expect_ident_val("vec3");
    expect_kind(TOK_LPAREN, "'('");
    out[0] = (float)parse_number();
    expect_kind(TOK_COMMA, "','");
    out[1] = (float)parse_number();
    expect_kind(TOK_COMMA, "','");
    out[2] = (float)parse_number();
    expect_kind(TOK_RPAREN, "')'");
}

static void parse_rgb(float out[3]) {
    expect_ident_val("rgb");
    expect_kind(TOK_LPAREN, "'('");
    out[0] = (float)parse_number();
    expect_kind(TOK_COMMA, "','");
    out[1] = (float)parse_number();
    expect_kind(TOK_COMMA, "','");
    out[2] = (float)parse_number();
    expect_kind(TOK_RPAREN, "')'");
}

static void parse_rgba(float out[4]) {
    expect_ident_val("rgba");
    expect_kind(TOK_LPAREN, "'('");
    out[0] = (float)parse_number();
    expect_kind(TOK_COMMA, "','");
    out[1] = (float)parse_number();
    expect_kind(TOK_COMMA, "','");
    out[2] = (float)parse_number();
    expect_kind(TOK_COMMA, "','");
    out[3] = (float)parse_number();
    expect_kind(TOK_RPAREN, "')'");
}

static void skip_optional_comma(void) {
    if (peek()->kind == TOK_COMMA || peek()->kind == TOK_SEMI) next();
}

static int find_mesh(const VeloProgram *p, const char *name) {
    for (int i = 0; i < p->mesh_count; i++) {
        if (strcmp(p->meshes[i].name, name) == 0) return i;
    }
    return -1;
}

static int find_entity(const VeloProgram *p, const char *name) {
    for (int i = 0; i < p->entity_count; i++) {
        if (strcmp(p->entities[i].name, name) == 0) return i;
    }
    return -1;
}

static int find_pool(const VeloProgram *p, const char *name) {
    for (int i = 0; i < p->pool_count; i++) {
        if (strcmp(p->pools[i].name, name) == 0) return i;
    }
    return -1;
}

static void parse_app_block(VeloProgram *p) {
    if (p->app.defined) die_tok(peek(), "duplicate 'app' block");
    snprintf(p->app.name, sizeof(p->app.name), "%s", parse_string());
    expect_kind(TOK_LBRACE, "'{'");
    p->app.shadow_map = 1024;
    p->app.target_fps = 60;
    p->app.max_render_pixels = 0;
    p->app.dedup_textures = true;
    p->app.memoryless_depth = true;
    while (peek()->kind != TOK_RBRACE && peek()->kind != TOK_EOF) {
        const char *k = parse_ident();
        expect_kind(TOK_COLON, "':'");
        if (strcmp(k, "id") == 0) snprintf(p->app.id, sizeof(p->app.id), "%s", parse_string());
        else if (strcmp(k, "version") == 0) snprintf(p->app.version, sizeof(p->app.version), "%s", parse_string());
        else if (strcmp(k, "assets") == 0) snprintf(p->app.assets_dir, sizeof(p->app.assets_dir), "%s", parse_string());
        else if (strcmp(k, "manifest") == 0) snprintf(p->app.manifest, sizeof(p->app.manifest), "%s", parse_string());
        else if (strcmp(k, "clear_color") == 0) parse_rgba(p->app.clear_color);
        else if (strcmp(k, "shadow_map") == 0) p->app.shadow_map = (int)parse_number();
        else if (strcmp(k, "target_fps") == 0) p->app.target_fps = (int)parse_number();
        else if (strcmp(k, "max_render_pixels") == 0) p->app.max_render_pixels = (int)parse_number();
        else if (strcmp(k, "dedup_textures") == 0) p->app.dedup_textures = parse_bool();
        else if (strcmp(k, "memoryless_depth") == 0) p->app.memoryless_depth = parse_bool();
        else die_tok(peek(), "unknown field '%s' in app block", k);
        skip_optional_comma();
    }
    expect_kind(TOK_RBRACE, "'}'");
    p->app.defined = true;
}

static void parse_camera_block(VeloProgram *p) {
    if (p->camera.defined) die_tok(peek(), "duplicate 'camera' block");
    snprintf(p->camera.name, sizeof(p->camera.name), "%s", parse_ident());
    expect_kind(TOK_LBRACE, "'{'");
    while (peek()->kind != TOK_RBRACE && peek()->kind != TOK_EOF) {
        const char *k = parse_ident();
        expect_kind(TOK_COLON, "':'");
        if (strcmp(k, "fov") == 0) p->camera.fov = (float)parse_number();
        else if (strcmp(k, "near") == 0) p->camera.near_z = (float)parse_number();
        else if (strcmp(k, "far") == 0) p->camera.far_z = (float)parse_number();
        else if (strcmp(k, "pos") == 0) parse_vec3(p->camera.pos);
        else if (strcmp(k, "target") == 0) parse_vec3(p->camera.target);
        else die_tok(peek(), "unknown field '%s' in camera block", k);
        skip_optional_comma();
    }
    expect_kind(TOK_RBRACE, "'}'");
    p->camera.defined = true;
}

static void parse_light_block(VeloProgram *p) {
    const Token *nt = peek();
    VeloLight l = {0};
    snprintf(l.name, sizeof(l.name), "%s", parse_ident());
    expect_kind(TOK_LBRACE, "'{'");
    while (peek()->kind != TOK_RBRACE && peek()->kind != TOK_EOF) {
        const char *k = parse_ident();
        expect_kind(TOK_COLON, "':'");
        if (strcmp(k, "pos") == 0) { parse_vec3(l.pos); l.has_pos = true; }
        else if (strcmp(k, "target") == 0) parse_vec3(l.target);
        else if (strcmp(k, "dir") == 0) { parse_vec3(l.dir); l.has_dir = true; }
        else if (strcmp(k, "color") == 0) parse_rgb(l.color);
        else if (strcmp(k, "ortho") == 0) l.ortho = (float)parse_number();
        else die_tok(peek(), "unknown field '%s' in light block", k);
        skip_optional_comma();
    }
    expect_kind(TOK_RBRACE, "'}'");
    if (strcmp(l.name, "sun") == 0) {
        if (p->has_sun) die_tok(nt, "duplicate light 'sun'");
        p->sun = l; p->has_sun = true;
    } else if (strcmp(l.name, "fill") == 0) {
        if (p->has_fill) die_tok(nt, "duplicate light 'fill'");
        p->fill = l; p->has_fill = true;
    } else {
        die_tok(nt, "unsupported light name '%s' (expected 'sun' or 'fill')", l.name);
    }
}

static void parse_entity_block(VeloProgram *p) {
    if (p->entity_count >= MAX_ENTITIES) die_tok(peek(), "too many entities");
    VeloEntity *e = &p->entities[p->entity_count++];
    memset(e, 0, sizeof(*e));
    const Token *nt = peek();
    snprintf(e->name, sizeof(e->name), "%s", parse_ident());
    if (find_entity(p, e->name) != p->entity_count - 1) die_tok(nt, "duplicate entity '%s'", e->name);
    e->mesh_idx = -1;
    expect_kind(TOK_LBRACE, "'{'");
    while (peek()->kind != TOK_RBRACE && peek()->kind != TOK_EOF) {
        const char *k = parse_ident();
        expect_kind(TOK_COLON, "':'");
        if (strcmp(k, "mesh") == 0) {
            const Token *mt = peek();
            snprintf(e->mesh, sizeof(e->mesh), "%s", parse_ident());
            e->mesh_idx = find_mesh(p, e->mesh);
            if (e->mesh_idx < 0) die_tok(mt, "undeclared mesh '%s' referenced by entity '%s'", e->mesh, e->name);
        } else if (strcmp(k, "pos") == 0) {
            parse_vec3(e->pos);
        } else if (strcmp(k, "pivot") == 0) {
            parse_vec3(e->pos);
            e->is_pivot = true;
        } else if (strcmp(k, "yaw") == 0) {
            e->yaw = (float)parse_number();
        } else if (strcmp(k, "idle") == 0) {
            e->idle = (float)parse_number();
        } else if (strcmp(k, "respawn") == 0) {
            e->respawn = (float)parse_number();
        } else {
            die_tok(peek(), "unknown field '%s' in entity block", k);
        }
        skip_optional_comma();
    }
    expect_kind(TOK_RBRACE, "'}'");
    if (e->mesh_idx < 0) die_tok(nt, "entity '%s' missing 'mesh' field", e->name);
}

static void parse_pool_block(VeloProgram *p) {
    if (p->pool_count >= MAX_POOLS) die_tok(peek(), "too many pools");
    VeloPool *pl = &p->pools[p->pool_count++];
    memset(pl, 0, sizeof(*pl));
    const Token *nt = peek();
    snprintf(pl->name, sizeof(pl->name), "%s", parse_ident());
    if (find_pool(p, pl->name) != p->pool_count - 1) die_tok(nt, "duplicate pool '%s'", pl->name);
    pl->mesh_idx = -1;
    expect_kind(TOK_LBRACE, "'{'");
    while (peek()->kind != TOK_RBRACE && peek()->kind != TOK_EOF) {
        const char *k = parse_ident();
        expect_kind(TOK_COLON, "':'");
        if (strcmp(k, "mesh") == 0) {
            const Token *mt = peek();
            snprintf(pl->mesh, sizeof(pl->mesh), "%s", parse_ident());
            pl->mesh_idx = find_mesh(p, pl->mesh);
            if (pl->mesh_idx < 0) die_tok(mt, "undeclared mesh '%s' in pool '%s'", pl->mesh, pl->name);
        } else if (strcmp(k, "cap") == 0) {
            pl->cap = (int)parse_number();
        } else if (strcmp(k, "floor") == 0) {
            pl->floor_y = (float)parse_number();
        } else if (strcmp(k, "bounce") == 0) {
            pl->bounce = (float)parse_number();
        } else if (strcmp(k, "v_damp") == 0) {
            pl->v_damp = (float)parse_number();
        } else if (strcmp(k, "a_damp") == 0) {
            pl->a_damp = (float)parse_number();
        } else if (strcmp(k, "b_thresh") == 0) {
            pl->b_thresh = (float)parse_number();
        } else if (strcmp(k, "euler") == 0) {
            const Token *et = peek();
            const char *ev = parse_ident();
            if (strcmp(ev, "zx") == 0) pl->euler = EULER_ZX;
            else if (strcmp(ev, "yx") == 0) pl->euler = EULER_YX;
            else die_tok(et, "unknown euler order '%s' (expected zx or yx)", ev);
        } else {
            die_tok(peek(), "unknown field '%s' in pool block", k);
        }
        skip_optional_comma();
    }
    expect_kind(TOK_RBRACE, "'}'");
    if (pl->cap <= 0 || pl->mesh_idx < 0) die_tok(nt, "pool '%s' requires valid mesh and cap > 0", pl->name);
}

static void parse_action_block(VeloProgram *p) {
    if (p->action.defined) die_tok(peek(), "duplicate 'action' block");
    snprintf(p->action.name, sizeof(p->action.name), "%s", parse_ident());
    expect_kind(TOK_LBRACE, "'{'");
    p->action.split_entity_idx = -1;
    p->action.pair_left_idx = -1;
    p->action.pair_right_idx = -1;
    p->action.chip_pool_idx = -1;
    while (peek()->kind != TOK_RBRACE && peek()->kind != TOK_EOF) {
        const char *k = parse_ident();
        if (strcmp(k, "on_impact") == 0) {
            expect_kind(TOK_LBRACE, "'{'");
            while (peek()->kind != TOK_RBRACE && peek()->kind != TOK_EOF) {
                const char *stmt = parse_ident();
                if (strcmp(stmt, "split") == 0) {
                    const Token *et = peek();
                    snprintf(p->action.split_entity, sizeof(p->action.split_entity), "%s", parse_ident());
                    p->action.split_entity_idx = find_entity(p, p->action.split_entity);
                    if (p->action.split_entity_idx < 0) die_tok(et, "undeclared entity '%s' in split", p->action.split_entity);
                } else if (strcmp(stmt, "spawn") == 0) {
                    const Token *p1t = peek();
                    const char *p1 = parse_ident();
                    int idx1 = find_pool(p, p1);
                    if (idx1 < 0) die_tok(p1t, "undeclared pool '%s' in spawn", p1);
                    if (peek()->kind == TOK_COMMA) {
                        next();
                        const Token *p2t = peek();
                        const char *p2 = parse_ident();
                        int idx2 = find_pool(p, p2);
                        if (idx2 < 0) die_tok(p2t, "undeclared pool '%s' in spawn", p2);
                        expect_ident_val("pair");
                        snprintf(p->action.pair_left, sizeof(p->action.pair_left), "%s", p1);
                        snprintf(p->action.pair_right, sizeof(p->action.pair_right), "%s", p2);
                        p->action.pair_left_idx = idx1;
                        p->action.pair_right_idx = idx2;
                        p->action.pair_count = (int)parse_number();
                    } else {
                        expect_ident_val("count");
                        snprintf(p->action.chip_pool, sizeof(p->action.chip_pool), "%s", p1);
                        p->action.chip_pool_idx = idx1;
                        p->action.chip_count = (int)parse_number();
                    }
                } else {
                    die_tok(peek(), "unknown statement '%s' inside on_impact", stmt);
                }
                skip_optional_comma();
            }
            expect_kind(TOK_RBRACE, "'}'");
            skip_optional_comma();
            continue;
        }
        expect_kind(TOK_COLON, "':'");
        if (strcmp(k, "windup") == 0) p->action.windup = (float)parse_number();
        else if (strcmp(k, "strike") == 0) p->action.strike = (float)parse_number();
        else if (strcmp(k, "recover") == 0) p->action.recover = (float)parse_number();
        else die_tok(peek(), "unknown field '%s' in action block", k);
        skip_optional_comma();
    }
    expect_kind(TOK_RBRACE, "'}'");
    p->action.defined = true;
}

static void parse_benchmark_block(VeloProgram *p) {
    if (p->bench.defined) die_tok(peek(), "duplicate 'benchmark' block");
    snprintf(p->bench.name, sizeof(p->bench.name), "%s", parse_ident());
    expect_kind(TOK_LBRACE, "'{'");
    while (peek()->kind != TOK_RBRACE && peek()->kind != TOK_EOF) {
        const char *k = parse_ident();
        if (strcmp(k, "phase") == 0) {
            if (p->bench.phase_count >= MAX_PHASES) die_tok(peek(), "too many benchmark phases");
            VeloPhase *ph = &p->bench.phases[p->bench.phase_count++];
            memset(ph, 0, sizeof(*ph));
            const Token *pt = peek();
            snprintf(ph->name, sizeof(ph->name), "%s", parse_ident());
            expect_kind(TOK_LBRACE, "'{'");
            while (peek()->kind != TOK_RBRACE && peek()->kind != TOK_EOF) {
                const char *pk = parse_ident();
                expect_kind(TOK_COLON, "':'");
                if (strcmp(pk, "end") == 0) ph->end_s = (float)parse_number();
                else if (strcmp(pk, "interval") == 0) ph->interval_s = (float)parse_number();
                else if (strcmp(pk, "halves") == 0) ph->target_halves = (int)parse_number();
                else if (strcmp(pk, "chips") == 0) ph->target_chips = (int)parse_number();
                else die_tok(peek(), "unknown phase field '%s'", pk);
                skip_optional_comma();
            }
            expect_kind(TOK_RBRACE, "'}'");
            if (p->bench.phase_count > 1 && ph->end_s <= p->bench.phases[p->bench.phase_count - 2].end_s) {
                die_tok(pt, "phase '%s' end_s must be strictly increasing", ph->name);
            }
            skip_optional_comma();
            continue;
        }
        expect_kind(TOK_COLON, "':'");
        if (strcmp(k, "duration") == 0) p->bench.duration_s = (float)parse_number();
        else if (strcmp(k, "seed") == 0) {
            const Token *st = next();
            if (st->kind != TOK_NUMBER) die_tok(st, "expected integer seed");
            p->bench.seed = st->u32;
        } else {
            die_tok(peek(), "unknown field '%s' in benchmark block", k);
        }
        skip_optional_comma();
    }
    expect_kind(TOK_RBRACE, "'}'");
    p->bench.defined = true;
}

static void parse_hud_block(VeloProgram *p) {
    if (p->hud.defined) die_tok(peek(), "duplicate 'hud' block");
    snprintf(p->hud.name, sizeof(p->hud.name), "%s", parse_ident());
    expect_kind(TOK_LBRACE, "'{'");
    while (peek()->kind != TOK_RBRACE && peek()->kind != TOK_EOF) {
        const char *k = parse_ident();
        expect_kind(TOK_COLON, "':'");
        if (strcmp(k, "title") == 0) snprintf(p->hud.title, sizeof(p->hud.title), "%s", parse_string());
        else if (strcmp(k, "accent") == 0) snprintf(p->hud.accent, sizeof(p->hud.accent), "%s", parse_string());
        else if (strcmp(k, "refresh_hz") == 0) p->hud.refresh_hz = (int)parse_number();
        else if (strcmp(k, "button") == 0) snprintf(p->hud.button, sizeof(p->hud.button), "%s", parse_string());
        else if (strcmp(k, "on_tap") == 0) {
            const Token *at = peek();
            snprintf(p->hud.on_tap, sizeof(p->hud.on_tap), "%s", parse_ident());
            if (!p->action.defined || strcmp(p->hud.on_tap, p->action.name) != 0) {
                die_tok(at, "hud on_tap references undeclared action '%s'", p->hud.on_tap);
            }
        } else {
            die_tok(peek(), "unknown field '%s' in hud block", k);
        }
        skip_optional_comma();
    }
    expect_kind(TOK_RBRACE, "'}'");
    p->hud.defined = true;
}

static void parse_program(VeloProgram *p, const char *velo_path) {
    memset(p, 0, sizeof(*p));
    g_src_path = velo_path;
    char *src = read_file_text(velo_path, NULL);
    lex(src);
    free(src);

    while (peek()->kind != TOK_EOF) {
        const Token *kw = peek();
        const char *s = parse_ident();
        if (strcmp(s, "app") == 0) parse_app_block(p);
        else if (strcmp(s, "camera") == 0) parse_camera_block(p);
        else if (strcmp(s, "light") == 0) parse_light_block(p);
        else if (strcmp(s, "ambient") == 0) {
            if (p->has_ambient) die_tok(kw, "duplicate 'ambient' declaration");
            parse_rgb(p->ambient);
            p->has_ambient = true;
        } else if (strcmp(s, "mesh") == 0) {
            if (p->mesh_count >= MAX_MESHES) die_tok(kw, "too many mesh declarations");
            VeloMesh *m = &p->meshes[p->mesh_count++];
            const Token *nt = peek();
            snprintf(m->name, sizeof(m->name), "%s", parse_ident());
            if (find_mesh(p, m->name) != p->mesh_count - 1) die_tok(nt, "duplicate mesh '%s'", m->name);
            expect_kind(TOK_EQ, "'='");
            snprintf(m->file, sizeof(m->file), "%s", parse_string());
        } else if (strcmp(s, "entity") == 0) parse_entity_block(p);
        else if (strcmp(s, "pool") == 0) parse_pool_block(p);
        else if (strcmp(s, "action") == 0) parse_action_block(p);
        else if (strcmp(s, "benchmark") == 0) parse_benchmark_block(p);
        else if (strcmp(s, "hud") == 0) parse_hud_block(p);
        else die_tok(kw, "unexpected top-level declaration '%s'", s);
    }

    if (!p->app.defined || !p->camera.defined || !p->has_sun || !p->has_fill || !p->has_ambient ||
        !p->action.defined || !p->bench.defined || !p->hud.defined) {
        fprintf(stderr, "%s: semantic error: missing required top-level section (app/camera/sun/fill/ambient/action/benchmark/hud)\n", velo_path);
        exit(1);
    }
    if (p->camera.near_z <= 0.0f || p->camera.near_z >= p->camera.far_z) {
        fprintf(stderr, "%s: semantic error: require 0 < near < far\n", velo_path);
        exit(1);
    }
    if ((p->app.shadow_map & (p->app.shadow_map - 1)) != 0 || p->app.shadow_map < 256 || p->app.shadow_map > 4096) {
        fprintf(stderr, "%s: semantic error: shadow_map must be power-of-two in [256, 4096]\n", velo_path);
        exit(1);
    }
    if (p->bench.phase_count != 4) {
        fprintf(stderr, "%s: semantic error: benchmark requires 4 phases (warmup, standard, medium, heavy)\n", velo_path);
        exit(1);
    }
}

static void emit_header(const VeloProgram *p, const char *out_path) {
    FILE *f = fopen(out_path, "wb");
    if (!f) {
        fprintf(stderr, "veloc: cannot write '%s': %s\n", out_path, strerror(errno));
        exit(1);
    }
    fprintf(f, "/* AUTO-GENERATED BY veloc from %s — DO NOT EDIT */\n", g_src_path);
    fprintf(f, "#ifndef VELO_APP_GEN_H\n#define VELO_APP_GEN_H\n\n");
    fprintf(f, "#include <stdbool.h>\n#include <stdint.h>\n\n");
    fprintf(f, "#define VELO_APP_NAME \"%s\"\n", p->app.name);
    fprintf(f, "#define VELO_APP_ID \"%s\"\n", p->app.id);
    fprintf(f, "#define VELO_APP_VERSION \"%s\"\n", p->app.version);
    fprintf(f, "#define VELO_ASSETS_DIR \"%s\"\n", p->app.assets_dir);
    fprintf(f, "#define VELO_MANIFEST_FILE \"%s\"\n", p->app.manifest);
    fprintf(f, "#define VELO_SHADOW_SIZE %d\n", p->app.shadow_map);
    fprintf(f, "#define VELO_TARGET_FPS %d\n", p->app.target_fps);
    fprintf(f, "#define VELO_MAX_RENDER_PIXELS %d\n", p->app.max_render_pixels);
    fprintf(f, "#define VELO_DEDUP_TEXTURES %d\n", p->app.dedup_textures ? 1 : 0);
    fprintf(f, "#define VELO_MEMORYLESS_DEPTH %d\n", p->app.memoryless_depth ? 1 : 0);
    fprintf(f, "#define VELO_CLEAR_R %.6ff\n#define VELO_CLEAR_G %.6ff\n#define VELO_CLEAR_B %.6ff\n#define VELO_CLEAR_A %.6ff\n",
            p->app.clear_color[0], p->app.clear_color[1], p->app.clear_color[2], p->app.clear_color[3]);
    fprintf(f, "#define VELO_CAM_FOV_DEG %.6ff\n#define VELO_CAM_NEAR %.6ff\n#define VELO_CAM_FAR %.6ff\n",
            p->camera.fov, p->camera.near_z, p->camera.far_z);
    fprintf(f, "#define VELO_CAM_POS_X %.6ff\n#define VELO_CAM_POS_Y %.6ff\n#define VELO_CAM_POS_Z %.6ff\n",
            p->camera.pos[0], p->camera.pos[1], p->camera.pos[2]);
    fprintf(f, "#define VELO_CAM_TGT_X %.6ff\n#define VELO_CAM_TGT_Y %.6ff\n#define VELO_CAM_TGT_Z %.6ff\n",
            p->camera.target[0], p->camera.target[1], p->camera.target[2]);
    fprintf(f, "#define VELO_SUN_POS_X %.6ff\n#define VELO_SUN_POS_Y %.6ff\n#define VELO_SUN_POS_Z %.6ff\n",
            p->sun.pos[0], p->sun.pos[1], p->sun.pos[2]);
    fprintf(f, "#define VELO_SUN_TGT_X %.6ff\n#define VELO_SUN_TGT_Y %.6ff\n#define VELO_SUN_TGT_Z %.6ff\n",
            p->sun.target[0], p->sun.target[1], p->sun.target[2]);
    fprintf(f, "#define VELO_SUN_ORTHO %.6ff\n", p->sun.ortho);
    fprintf(f, "#define VELO_SUN_COL_R %.6ff\n#define VELO_SUN_COL_G %.6ff\n#define VELO_SUN_COL_B %.6ff\n",
            p->sun.color[0], p->sun.color[1], p->sun.color[2]);
    fprintf(f, "#define VELO_FILL_DIR_X %.6ff\n#define VELO_FILL_DIR_Y %.6ff\n#define VELO_FILL_DIR_Z %.6ff\n",
            p->fill.dir[0], p->fill.dir[1], p->fill.dir[2]);
    fprintf(f, "#define VELO_FILL_COL_R %.6ff\n#define VELO_FILL_COL_G %.6ff\n#define VELO_FILL_COL_B %.6ff\n",
            p->fill.color[0], p->fill.color[1], p->fill.color[2]);
    fprintf(f, "#define VELO_AMB_COL_R %.6ff\n#define VELO_AMB_COL_G %.6ff\n#define VELO_AMB_COL_B %.6ff\n\n",
            p->ambient[0], p->ambient[1], p->ambient[2]);

    fprintf(f, "#define VELO_MESH_COUNT %d\n", p->mesh_count);
    for (int i = 0; i < p->mesh_count; i++) {
        fprintf(f, "#define VELO_MESH_%s %d\n", p->meshes[i].name, i);
    }
    fprintf(f, "static const char *const VELO_MESH_FILES[VELO_MESH_COUNT] = {\n");
    for (int i = 0; i < p->mesh_count; i++) {
        fprintf(f, "    \"%s\"%s\n", p->meshes[i].file, i + 1 < p->mesh_count ? "," : "");
    }
    fprintf(f, "};\n\n");

    const VeloEntity *log_e = NULL, *tool_e = NULL;
    for (int i = 0; i < p->entity_count; i++) {
        if (strcmp(p->entities[i].name, "log") == 0) log_e = &p->entities[i];
        if (strcmp(p->entities[i].name, "tool") == 0) tool_e = &p->entities[i];
    }
    fprintf(f, "#define VELO_LOG_POS_X %.6ff\n#define VELO_LOG_POS_Y %.6ff\n#define VELO_LOG_POS_Z %.6ff\n",
            log_e ? log_e->pos[0] : 0.0f, log_e ? log_e->pos[1] : 0.65f, log_e ? log_e->pos[2] : 0.0f);
    fprintf(f, "#define VELO_LOG_RESPAWN %.6ff\n", log_e ? log_e->respawn : 0.22f);
    fprintf(f, "#define VELO_AXE_POS_X %.6ff\n#define VELO_AXE_POS_Y %.6ff\n#define VELO_AXE_POS_Z %.6ff\n",
            tool_e ? tool_e->pos[0] : 0.68f, tool_e ? tool_e->pos[1] : 0.86f, tool_e ? tool_e->pos[2] : 0.08f);
    fprintf(f, "#define VELO_AXE_YAW %.6ff\n#define VELO_AXE_IDLE_ANGLE %.6ff\n",
            tool_e ? tool_e->yaw : -0.18f, tool_e ? tool_e->idle : 0.45f);

    fprintf(f, "#define VELO_WINDUP_S %.6ff\n#define VELO_STRIKE_S %.6ff\n#define VELO_RECOVER_S %.6ff\n",
            p->action.windup, p->action.strike, p->action.recover);
    fprintf(f, "#define VELO_CHIPS_PER_IMPACT %d\n\n", p->action.chip_count > 0 ? p->action.chip_count : 8);

    const VeloPool *hl = &p->pools[p->action.pair_left_idx >= 0 ? p->action.pair_left_idx : 0];
    const VeloPool *ch = &p->pools[p->action.chip_pool_idx >= 0 ? p->action.chip_pool_idx : (p->pool_count > 2 ? 2 : 0)];
    int max_inst = 4 + (p->pool_count >= 2 ? p->pools[0].cap + p->pools[1].cap : 90) + ch->cap + 10;
    fprintf(f, "#define VELO_HALF_CAP %d\n", hl->cap);
    fprintf(f, "#define VELO_HALF_FLOOR %.6ff\n#define VELO_HALF_BOUNCE %.6ff\n#define VELO_HALF_VDAMP %.6ff\n#define VELO_HALF_ADAMP %.6ff\n#define VELO_HALF_BTHRESH %.6ff\n",
            hl->floor_y, hl->bounce, hl->v_damp, hl->a_damp, hl->b_thresh);
    fprintf(f, "#define VELO_CHIP_CAP %d\n", ch->cap);
    fprintf(f, "#define VELO_CHIP_FLOOR %.6ff\n#define VELO_CHIP_BOUNCE %.6ff\n#define VELO_CHIP_VDAMP %.6ff\n#define VELO_CHIP_ADAMP %.6ff\n#define VELO_CHIP_BTHRESH %.6ff\n",
            ch->floor_y, ch->bounce, ch->v_damp, ch->a_damp, ch->b_thresh);
    fprintf(f, "#define VELO_MAX_INSTANCES %d\n\n", max_inst);

    fprintf(f, "#define VELO_BENCH_DURATION_S %.6f\n", (double)p->bench.duration_s);
    fprintf(f, "#define VELO_BENCH_SEED 0x%08Xu\n", p->bench.seed);
    fprintf(f, "typedef struct { const char *name; double end_s; double interval_s; int halves; int chips; } VeloPhaseDef;\n");
    fprintf(f, "static const VeloPhaseDef VELO_PHASES[4] = {\n");
    for (int i = 0; i < 4; i++) {
        fprintf(f, "    { \"%s\", %.6f, %.6f, %d, %d }%s\n",
                p->bench.phases[i].name, (double)p->bench.phases[i].end_s,
                (double)p->bench.phases[i].interval_s, p->bench.phases[i].target_halves,
                p->bench.phases[i].target_chips, i < 3 ? "," : "");
    }
    fprintf(f, "};\n\n");
    fprintf(f, "#define VELO_HUD_TITLE \"%s\"\n", p->hud.title);
    fprintf(f, "#define VELO_HUD_ACCENT \"%s\"\n", p->hud.accent);
    fprintf(f, "#define VELO_HUD_REFRESH_HZ %d\n", p->hud.refresh_hz > 0 ? p->hud.refresh_hz : 4);
    fprintf(f, "#define VELO_HUD_BUTTON \"%s\"\n\n", p->hud.button);
    fprintf(f, "#endif /* VELO_APP_GEN_H */\n");
    fclose(f);
}

static int run_sh(const char *cmd) {
    fprintf(stderr, "[veloc] + %s\n", cmd);
    int rc = system(cmd);
    int code = (rc == -1) ? 1 : (WIFEXITED(rc) ? WEXITSTATUS(rc) : 1);
    if (code != 0) fprintf(stderr, "[veloc] command exited with status %d\n", code);
    return code;
}

static void emit_spirv_header(const char *root_dir, const char *glslc) {
    char cmd[2048];
    const char *names[5] = { "shadow.vert", "pbr.vert", "pbr.frag", "pbr_notex.vert", "pbr_notex.frag" };
    const char *vars[5]  = { "VELO_SPV_SHADOW_VERT", "VELO_SPV_PBR_VERT", "VELO_SPV_PBR_FRAG", "VELO_SPV_PBR_NOTEX_VERT", "VELO_SPV_PBR_NOTEX_FRAG" };

    char out_h[1024];
    snprintf(out_h, sizeof(out_h), "%s/gen/velo_shaders_spv.h", root_dir);
    FILE *hf = fopen(out_h, "wb");
    if (!hf) { fprintf(stderr, "veloc: cannot write %s\n", out_h); exit(1); }
    fprintf(hf, "/* AUTO-GENERATED BY veloc via NDK glslc -O */\n#ifndef VELO_SHADERS_SPV_H\n#define VELO_SHADERS_SPV_H\n#include <stdint.h>\n#include <stddef.h>\n\n");

    for (int i = 0; i < 5; i++) {
        char spv_path[512];
        snprintf(spv_path, sizeof(spv_path), "/tmp/velo_%s.spv", names[i]);
        snprintf(cmd, sizeof(cmd), "\"%s\" -O \"%s/runtime/shaders/%s\" -o \"%s\"", glslc, root_dir, names[i], spv_path);
        if (run_sh(cmd) != 0) exit(1);
        size_t len = 0;
        uint8_t *raw = (uint8_t *)read_file_text(spv_path, &len);
        fprintf(hf, "static const uint32_t %s[] = {\n", vars[i]);
        size_t words = len / 4;
        const uint32_t *wptr = (const uint32_t *)raw;
        for (size_t w = 0; w < words; w++) {
            fprintf(hf, "0x%08xu%s", wptr[w], (w + 1 < words) ? (((w % 8) == 7) ? ",\n" : ",") : "");
        }
        fprintf(hf, "\n};\nstatic const size_t %s_SIZE = %zu;\n\n", vars[i], len);
        free(raw);
        remove(spv_path);
    }
    fprintf(hf, "#endif\n");
    fclose(hf);
    fprintf(stderr, "[veloc] Embedded 5 SPIR-V shaders -> %s\n", out_h);
}

static int cmd_build_ios(const char *root_dir, const VeloProgram *p) {
    char cmd[4096];
    snprintf(cmd, sizeof(cmd),
             "cd \"%s/ios\" && xcodegen generate && "
             "xcodebuild -project LogCutVelo.xcodeproj -scheme LogCutVelo "
             "-configuration Release -destination 'generic/platform=iOS' "
             "-derivedDataPath /tmp/velo_dd -allowProvisioningUpdates build",
             root_dir);
    (void)p;
    return run_sh(cmd);
}

static int cmd_build_android(const char *root_dir, const VeloProgram *p) {
    (void)p;
    const char *home = getenv("HOME");
    VlAndroidPaths paths;
    if (!vl_android_paths(&paths, home)) return 1;
    const char *bt = paths.tools, *plat = paths.platform, *clang = paths.clang;
    const char *sysroot = paths.sysroot;
    // This compatibility driver still invokes a shell with double-quoted paths.
    const char *args[] = {root_dir, home, bt, plat, clang, sysroot, paths.glslc};
    for (size_t i = 0; i < sizeof(args)/sizeof(args[0]); ++i) {
        if (strpbrk(args[i], "\"\\$`\n\r")) {
            fprintf(stderr, "veloc: unsupported character in legacy Android path\n");
            return 1;
        }
    }
    emit_spirv_header(root_dir, paths.glslc);
    char res_zip[512];
    snprintf(res_zip, sizeof(res_zip), "/tmp/velo_apk_stage");

    char cmd[4096];
    snprintf(cmd, sizeof(cmd),
             "rm -rf \"%s\" && mkdir -p \"%s/lib/arm64-v8a\" \"%s/dex\" \"%s/classes\" \"%s/assets/ModelAssets\"",
             res_zip, res_zip, res_zip, res_zip, res_zip);
    if (run_sh(cmd) != 0) return 1;

    snprintf(cmd, sizeof(cmd),
             "\"%s\" --sysroot=\"%s\" -shared -fPIC -O3 -fno-math-errno -ffp-contract=fast -flto -std=c11 "
             "-I\"%s/gen\" -I\"%s/runtime\" -I\"%s/../../mustang_bench/shared\" "
             "\"%s/runtime/velo_vulkan.c\" \"%s/runtime/cJSON.c\" "
             "-lvulkan -landroid -llog -lm -s -Wl,--gc-sections "
             "-o \"%s/lib/arm64-v8a/libvelo.so\"",
             clang, sysroot, root_dir, root_dir, root_dir, root_dir, root_dir, res_zip);
    if (run_sh(cmd) != 0) return 1;

    snprintf(cmd, sizeof(cmd),
             "javac --release 11 -classpath \"%s\" -d \"%s/classes\" "
             "\"%s/android/src/com/gameme/logcutter/velo/VeloActivity.java\" && "
             "\"%s/d8\" --min-api 29 --lib \"%s\" --output \"%s/dex\" \"%s/classes\"/com/gameme/logcutter/velo/*.class",
             plat, res_zip, root_dir, bt, plat, res_zip, res_zip);
    if (run_sh(cmd) != 0) return 1;

    snprintf(cmd, sizeof(cmd),
             "cp \"%s/ModelAssets\"/*.glb \"%s/ModelAssets/manifest.json\" \"%s/assets/ModelAssets/\" && "
             "\"%s/aapt2\" link -o \"%s/unaligned.apk\" --manifest \"%s/android/AndroidManifest.xml\" "
             "-I \"%s\" -A \"%s/assets\" && "
             "python3 -c \"import zipfile; z=zipfile.ZipFile('%s/unaligned.apk','a'); "
             "z.write('%s/dex/classes.dex','classes.dex',zipfile.ZIP_DEFLATED); "
             "z.write('%s/lib/arm64-v8a/libvelo.so','lib/arm64-v8a/libvelo.so',zipfile.ZIP_DEFLATED); z.close()\" && "
             "\"%s/zipalign\" -f -p 4 \"%s/unaligned.apk\" \"%s/aligned.apk\" && "
             "mkdir -p \"%s/../../dist/android\" && "
             "\"%s/apksigner\" sign --ks \"%s/.android/debug.keystore\" --ks-pass pass:android --key-pass pass:android "
             "--out \"%s/../../dist/android/LogCutVelo.apk\" \"%s/aligned.apk\" && "
             "rm -rf \"%s\"",
             root_dir, root_dir, res_zip,
             bt, res_zip, root_dir, plat, res_zip,
             res_zip, res_zip, res_zip,
             bt, res_zip, res_zip,
             root_dir,
             bt, home, root_dir, res_zip,
             res_zip);
    return run_sh(cmd);
}

bool velo_is_legacy_source(const char *src) {
    return src && strstr(src, "benchmark ") != NULL && strstr(src, "action ") != NULL
        && strstr(src, "fn ") == NULL && strstr(src, "state ") == NULL && strstr(src, "ui ") == NULL;
}

int velo_legacy_main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "Usage:\n  veloc check <app.velo>\n  veloc emit <app.velo> -o <out.h>\n  veloc build <app.velo> --target <ios|android>\n");
        return 1;
    }
    const char *cmd = argv[1];
    const char *velo_path = argv[2];
    VeloProgram prog;
    parse_program(&prog, velo_path);

    if (strcmp(cmd, "check") == 0) {
        printf("veloc: OK '%s' (%s) — %d meshes, %d entities, %d pools, %d phases, shadow=%d, dedup=%d, memoryless=%d\n",
               prog.app.name, prog.app.id, prog.mesh_count, prog.entity_count, prog.pool_count,
               prog.bench.phase_count, prog.app.shadow_map, prog.app.dedup_textures ? 1 : 0,
               prog.app.memoryless_depth ? 1 : 0);
        return 0;
    }

    char abs_velo[PATH_MAX];
    if (!realpath(velo_path, abs_velo)) snprintf(abs_velo, sizeof(abs_velo), "%s", velo_path);
    char root_dir[PATH_MAX];
    snprintf(root_dir, sizeof(root_dir), "%s", abs_velo);
    char *slash = strrchr(root_dir, '/');
    if (slash) *slash = '\0';
    slash = strrchr(root_dir, '/');
    if (slash && strcmp(slash, "/app") == 0) *slash = '\0';

    if (strcmp(cmd, "emit") == 0) {
        const char *out_h = "gen/velo_app_gen.h";
        for (int i = 3; i + 1 < argc; i++) {
            if (strcmp(argv[i], "-o") == 0) out_h = argv[i + 1];
        }
        emit_header(&prog, out_h);
        printf("veloc: emitted %s\n", out_h);
        return 0;
    }

    if (strcmp(cmd, "build") == 0) {
        const char *target = NULL;
        for (int i = 3; i + 1 < argc; i++) {
            if (strcmp(argv[i], "--target") == 0) target = argv[i + 1];
        }
        if (!target) { fprintf(stderr, "veloc: --target ios|android required\n"); return 1; }
        char out_h[PATH_MAX];
        snprintf(out_h, sizeof(out_h), "%s/gen/velo_app_gen.h", root_dir);
        emit_header(&prog, out_h);
        if (strcmp(target, "ios") == 0) return cmd_build_ios(root_dir, &prog);
        if (strcmp(target, "android") == 0) return cmd_build_android(root_dir, &prog);
        fprintf(stderr, "veloc: unknown target '%s'\n", target);
        return 1;
    }

    fprintf(stderr, "veloc: unknown command '%s'\n", cmd);
    return 1;
}
