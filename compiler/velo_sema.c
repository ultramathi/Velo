/*
 * velo_sema.c — Velo 1.0 Semantic Analyzer & Type Checker
 */
#include "velo_ast.h"
#include <stdarg.h>

typedef struct {
    const char *name;
    VlType type;
    bool is_mut;
} LocalVar;

typedef struct {
    VlArena *arena;
    VlProgram *prog;
    bool had_error;
    LocalVar locals[256];
    int local_count;
    int scopes[32];
    int scope_depth;
    VlType cur_ret_type;
    int loop_depth;
} Sema;

static void s_err(Sema *s, int line, int col, const char *fmt, ...) {
    if (s->had_error) return;
    s->had_error = true;
    fprintf(stderr, "%s:%d:%d: error: ", s->prog->src_path, line, col);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
}

static bool is_color_vec4(const VlType *t) {
    return t->kind == TY_VEC4 || t->kind == TY_COLOR;
}

static bool is_numeric(const VlType *t) {
    return t->kind == TY_INT || t->kind == TY_FLOAT;
}

static bool type_eq(const VlType *a, const VlType *b) {
    if (a->kind != b->kind) {
        if (is_color_vec4(a) && is_color_vec4(b)) return true;
        return false;
    }
    if (a->kind == TY_STRUCT || a->kind == TY_ENUM) return a->sym_idx == b->sym_idx;
    if (a->kind == TY_ARRAY) return a->array_len == b->array_len && type_eq(a->elem, b->elem);
    return true;
}

static bool type_assignable(const VlType *dst, const VlType *src) {
    if (type_eq(dst, src)) return true;
    if (dst->kind == TY_FLOAT && src->kind == TY_INT) return true;
    return false;
}

static const char *type_str(const VlType *t) {
    switch (t->kind) {
        case TY_VOID: return "void";
        case TY_INT: return "int";
        case TY_FLOAT: return "float";
        case TY_BOOL: return "bool";
        case TY_STRING: return "string";
        case TY_VEC2: return "vec2";
        case TY_VEC3: return "vec3";
        case TY_VEC4: return "vec4";
        case TY_COLOR: return "color";
        case TY_STRUCT:
        case TY_ENUM: return t->name ? t->name : "<named>";
        case TY_ARRAY: return "[array]";
    }
    return "?";
}

static int find_enum(const VlProgram *p, const char *name) {
    for (int i = 0; i < p->enum_count; i++) if (strcmp(p->enums[i].name, name) == 0) return i;
    return -1;
}
static int find_struct(const VlProgram *p, const char *name) {
    for (int i = 0; i < p->struct_count; i++) if (strcmp(p->structs[i].name, name) == 0) return i;
    return -1;
}
static int find_mesh(const VlProgram *p, const char *name) {
    for (int i = 0; i < p->mesh_count; i++) if (strcmp(p->meshes[i].name, name) == 0) return i;
    return -1;
}
static int find_state(const VlProgram *p, const char *name) {
    for (int i = 0; i < p->state_count; i++) if (strcmp(p->states[i].name, name) == 0) return i;
    return -1;
}
static int find_func(const VlProgram *p, const char *name) {
    for (int i = 0; i < p->func_count; i++) if (strcmp(p->funcs[i].name, name) == 0) return i;
    return -1;
}

static bool resolve_type(Sema *s, VlType *t, int line, int col) {
    if (t->kind == TY_ARRAY) {
        if (t->array_len <= 0) {
            s_err(s, line, col, "array length must be > 0");
            return false;
        }
        VlType copy = *t->elem;
        if (!resolve_type(s, &copy, line, col)) return false;
        VlType *nb = (VlType *)vl_arena_alloc(s->arena, sizeof(VlType));
        *nb = copy;
        t->elem = nb;
        return true;
    }
    if (t->kind == TY_STRUCT && t->sym_idx < 0 && t->name) {
        int ei = find_enum(s->prog, t->name);
        if (ei >= 0) { t->kind = TY_ENUM; t->sym_idx = ei; return true; }
        int si = find_struct(s->prog, t->name);
        if (si >= 0) { t->kind = TY_STRUCT; t->sym_idx = si; return true; }
        s_err(s, line, col, "unknown type '%s'", t->name);
        return false;
    }
    return true;
}

static void push_scope(Sema *s) {
    if (s->scope_depth < 32) s->scopes[s->scope_depth++] = s->local_count;
}
static void pop_scope(Sema *s) {
    if (s->scope_depth > 0) s->local_count = s->scopes[--s->scope_depth];
}
static void add_local(Sema *s, const char *name, VlType ty, bool is_mut, int line, int col) {
    int start = (s->scope_depth > 0) ? s->scopes[s->scope_depth - 1] : 0;
    for (int i = start; i < s->local_count; i++) {
        if (strcmp(s->locals[i].name, name) == 0) {
            s_err(s, line, col, "duplicate local variable '%s'", name);
            return;
        }
    }
    if (s->local_count < 256) {
        s->locals[s->local_count++] = (LocalVar){ .name = name, .type = ty, .is_mut = is_mut };
    }
}
static int find_local(const Sema *s, const char *name) {
    for (int i = s->local_count - 1; i >= 0; i--) {
        if (strcmp(s->locals[i].name, name) == 0) return i;
    }
    return -1;
}

static void check_expr(Sema *s, VlExpr *e);

static void check_builtin_call(Sema *s, VlExpr *e) {
    const char *fn = e->u.call.callee;
    int argc = e->u.call.arg_count;
    VlExpr **args = e->u.call.args;

    #define REQ_ARGC(n) do { if (argc != (n)) { s_err(s, e->line, e->col, "'%s' expects %d argument(s), got %d", fn, (n), argc); return; } } while (0)
    #define REQ_ARG_TY(i, k) do { VlType _t = {.kind=(k)}; if (!type_assignable(&_t, &args[i]->type)) { s_err(s, args[i]->line, args[i]->col, "'%s' arg %d expects %s, got %s", fn, (i)+1, type_str(&_t), type_str(&args[i]->type)); return; } } while (0)

    if (strcmp(fn, "vec2") == 0) {
        REQ_ARGC(2); REQ_ARG_TY(0, TY_FLOAT); REQ_ARG_TY(1, TY_FLOAT);
        e->u.call.builtin_id = 1; e->type = (VlType){.kind = TY_VEC2}; return;
    }
    if (strcmp(fn, "vec3") == 0) {
        REQ_ARGC(3); REQ_ARG_TY(0, TY_FLOAT); REQ_ARG_TY(1, TY_FLOAT); REQ_ARG_TY(2, TY_FLOAT);
        e->u.call.builtin_id = 2; e->type = (VlType){.kind = TY_VEC3}; return;
    }
    if (strcmp(fn, "vec4") == 0) {
        REQ_ARGC(4); REQ_ARG_TY(0, TY_FLOAT); REQ_ARG_TY(1, TY_FLOAT); REQ_ARG_TY(2, TY_FLOAT); REQ_ARG_TY(3, TY_FLOAT);
        e->u.call.builtin_id = 3; e->type = (VlType){.kind = TY_VEC4}; return;
    }
    if (strcmp(fn, "rgb") == 0) {
        REQ_ARGC(3); REQ_ARG_TY(0, TY_FLOAT); REQ_ARG_TY(1, TY_FLOAT); REQ_ARG_TY(2, TY_FLOAT);
        e->u.call.builtin_id = 4; e->type = (VlType){.kind = TY_COLOR}; return;
    }
    if (strcmp(fn, "rgba") == 0) {
        REQ_ARGC(4); REQ_ARG_TY(0, TY_FLOAT); REQ_ARG_TY(1, TY_FLOAT); REQ_ARG_TY(2, TY_FLOAT); REQ_ARG_TY(3, TY_FLOAT);
        e->u.call.builtin_id = 5; e->type = (VlType){.kind = TY_COLOR}; return;
    }
    if (strcmp(fn, "sin") == 0 || strcmp(fn, "cos") == 0 || strcmp(fn, "tan") == 0 ||
        strcmp(fn, "sqrt") == 0 || strcmp(fn, "floor") == 0 || strcmp(fn, "ceil") == 0) {
        REQ_ARGC(1); REQ_ARG_TY(0, TY_FLOAT);
        e->u.call.builtin_id = 10; e->type = (VlType){.kind = TY_FLOAT}; return;
    }
    if (strcmp(fn, "pow") == 0 || strcmp(fn, "atan2") == 0) {
        REQ_ARGC(2); REQ_ARG_TY(0, TY_FLOAT); REQ_ARG_TY(1, TY_FLOAT);
        e->u.call.builtin_id = 11; e->type = (VlType){.kind = TY_FLOAT}; return;
    }
    if (strcmp(fn, "abs") == 0) {
        REQ_ARGC(1);
        if (!is_numeric(&args[0]->type)) { s_err(s, e->line, e->col, "'abs' expects int or float"); return; }
        e->u.call.builtin_id = 12; e->type = args[0]->type; return;
    }
    if (strcmp(fn, "min") == 0 || strcmp(fn, "max") == 0) {
        REQ_ARGC(2);
        if (!is_numeric(&args[0]->type) || !is_numeric(&args[1]->type)) {
            s_err(s, e->line, e->col, "'%s' expects numeric arguments", fn); return;
        }
        e->u.call.builtin_id = 13;
        e->type.kind = (args[0]->type.kind == TY_FLOAT || args[1]->type.kind == TY_FLOAT) ? TY_FLOAT : TY_INT;
        return;
    }
    if (strcmp(fn, "min3") == 0) {
        REQ_ARGC(3); REQ_ARG_TY(0, TY_INT); REQ_ARG_TY(1, TY_INT); REQ_ARG_TY(2, TY_INT);
        if (args[0]->type.kind != TY_INT || args[1]->type.kind != TY_INT || args[2]->type.kind != TY_INT) {
            s_err(s, e->line, e->col, "'min3' expects int arguments"); return;
        }
        e->u.call.builtin_id = 18; e->type = (VlType){.kind = TY_INT}; return;
    }
    if (strcmp(fn, "band") == 0 || strcmp(fn, "bor") == 0 || strcmp(fn, "bxor") == 0 ||
        strcmp(fn, "shl") == 0 || strcmp(fn, "shr") == 0) {
        REQ_ARGC(2);
        if (args[0]->type.kind != TY_INT || args[1]->type.kind != TY_INT) {
            s_err(s, e->line, e->col, "'%s' expects int arguments", fn); return;
        }
        e->u.call.builtin_id = 19; e->type = (VlType){.kind = TY_INT}; return;
    }
    if (strcmp(fn, "bnot") == 0 || strcmp(fn, "popcount") == 0) {
        REQ_ARGC(1);
        if (args[0]->type.kind != TY_INT) {
            s_err(s, e->line, e->col, "'%s' expects int argument", fn); return;
        }
        e->u.call.builtin_id = 19; e->type = (VlType){.kind = TY_INT}; return;
    }
    if (strcmp(fn, "clamp") == 0) {
        REQ_ARGC(3);
        if (!is_numeric(&args[0]->type) || !is_numeric(&args[1]->type) || !is_numeric(&args[2]->type)) {
            s_err(s, e->line, e->col, "'clamp' expects numeric arguments"); return;
        }
        e->u.call.builtin_id = 14;
        e->type.kind = (args[0]->type.kind == TY_FLOAT || args[1]->type.kind == TY_FLOAT || args[2]->type.kind == TY_FLOAT) ? TY_FLOAT : TY_INT;
        return;
    }
    if (strcmp(fn, "lerp") == 0) {
        REQ_ARGC(3); REQ_ARG_TY(2, TY_FLOAT);
        if (is_numeric(&args[0]->type) && is_numeric(&args[1]->type)) {
            e->u.call.builtin_id = 15; e->type = (VlType){.kind = TY_FLOAT}; return;
        }
        if (type_eq(&args[0]->type, &args[1]->type) &&
            (args[0]->type.kind == TY_VEC2 || args[0]->type.kind == TY_VEC3 || is_color_vec4(&args[0]->type))) {
            e->u.call.builtin_id = 15; e->type = args[0]->type; return;
        }
        s_err(s, e->line, e->col, "'lerp' expects matching scalar or vector types");
        return;
    }
    if (strcmp(fn, "to_int") == 0) {
        REQ_ARGC(1);
        if (!is_numeric(&args[0]->type) && args[0]->type.kind != TY_BOOL) { s_err(s, e->line, e->col, "'to_int' expects numeric/bool"); return; }
        e->u.call.builtin_id = 16; e->type = (VlType){.kind = TY_INT}; return;
    }
    if (strcmp(fn, "to_float") == 0) {
        REQ_ARGC(1);
        if (!is_numeric(&args[0]->type) && args[0]->type.kind != TY_BOOL) { s_err(s, e->line, e->col, "'to_float' expects numeric/bool"); return; }
        e->u.call.builtin_id = 17; e->type = (VlType){.kind = TY_FLOAT}; return;
    }
    if (strcmp(fn, "dot") == 0) {
        REQ_ARGC(2);
        if ((args[0]->type.kind != TY_VEC2 && args[0]->type.kind != TY_VEC3) || args[0]->type.kind != args[1]->type.kind) {
            s_err(s, e->line, e->col, "'dot' expects matching vec2 or vec3"); return;
        }
        e->u.call.builtin_id = 20; e->type = (VlType){.kind = TY_FLOAT}; return;
    }
    if (strcmp(fn, "cross") == 0) {
        REQ_ARGC(2); REQ_ARG_TY(0, TY_VEC3); REQ_ARG_TY(1, TY_VEC3);
        e->u.call.builtin_id = 21; e->type = (VlType){.kind = TY_VEC3}; return;
    }
    if (strcmp(fn, "length") == 0) {
        REQ_ARGC(1);
        if (args[0]->type.kind != TY_VEC2 && args[0]->type.kind != TY_VEC3) {
            s_err(s, e->line, e->col, "'length' expects vec2 or vec3"); return;
        }
        e->u.call.builtin_id = 22; e->type = (VlType){.kind = TY_FLOAT}; return;
    }
    if (strcmp(fn, "normalize") == 0) {
        REQ_ARGC(1);
        if (args[0]->type.kind != TY_VEC2 && args[0]->type.kind != TY_VEC3) {
            s_err(s, e->line, e->col, "'normalize' expects vec2 or vec3"); return;
        }
        e->u.call.builtin_id = 23; e->type = args[0]->type; return;
    }
    if (strcmp(fn, "srand") == 0) {
        REQ_ARGC(1); REQ_ARG_TY(0, TY_INT);
        e->u.call.builtin_id = 30; e->type = (VlType){.kind = TY_VOID}; return;
    }
    if (strcmp(fn, "rand") == 0) {
        REQ_ARGC(0); e->u.call.builtin_id = 31; e->type = (VlType){.kind = TY_FLOAT}; return;
    }
    if (strcmp(fn, "rand_range") == 0) {
        REQ_ARGC(2); REQ_ARG_TY(0, TY_FLOAT); REQ_ARG_TY(1, TY_FLOAT);
        e->u.call.builtin_id = 32; e->type = (VlType){.kind = TY_FLOAT}; return;
    }
    if (strcmp(fn, "rand_int") == 0) {
        REQ_ARGC(2); REQ_ARG_TY(0, TY_INT); REQ_ARG_TY(1, TY_INT);
        e->u.call.builtin_id = 33; e->type = (VlType){.kind = TY_INT}; return;
    }
    if (strcmp(fn, "aabb_overlap") == 0) {
        REQ_ARGC(4); REQ_ARG_TY(0, TY_VEC3); REQ_ARG_TY(1, TY_VEC3); REQ_ARG_TY(2, TY_VEC3); REQ_ARG_TY(3, TY_VEC3);
        e->u.call.builtin_id = 40; e->type = (VlType){.kind = TY_BOOL}; return;
    }
    if (strcmp(fn, "sphere_overlap") == 0) {
        REQ_ARGC(4); REQ_ARG_TY(0, TY_VEC3); REQ_ARG_TY(1, TY_FLOAT); REQ_ARG_TY(2, TY_VEC3); REQ_ARG_TY(3, TY_FLOAT);
        e->u.call.builtin_id = 41; e->type = (VlType){.kind = TY_BOOL}; return;
    }
    if (strcmp(fn, "ray_plane_hit") == 0) {
        REQ_ARGC(3); REQ_ARG_TY(0, TY_FLOAT); REQ_ARG_TY(1, TY_FLOAT); REQ_ARG_TY(2, TY_FLOAT);
        e->u.call.builtin_id = 42; e->type = (VlType){.kind = TY_VEC3}; return;
    }
    if (strcmp(fn, "fmt") == 0) {
        if (argc < 1) { s_err(s, e->line, e->col, "'fmt' needs format string"); return; }
        REQ_ARG_TY(0, TY_STRING);
        e->u.call.builtin_id = 50; e->type = (VlType){.kind = TY_STRING}; return;
    }
    if (strcmp(fn, "str_len") == 0) {
        REQ_ARGC(1); REQ_ARG_TY(0, TY_STRING);
        e->u.call.builtin_id = 51; e->type = (VlType){.kind = TY_INT}; return;
    }
    if (strcmp(fn, "str_eq") == 0) {
        REQ_ARGC(2); REQ_ARG_TY(0, TY_STRING); REQ_ARG_TY(1, TY_STRING);
        e->u.call.builtin_id = 52; e->type = (VlType){.kind = TY_BOOL}; return;
    }
    if (strcmp(fn, "str_concat") == 0) {
        REQ_ARGC(2); REQ_ARG_TY(0, TY_STRING); REQ_ARG_TY(1, TY_STRING);
        e->u.call.builtin_id = 53; e->type = (VlType){.kind = TY_STRING}; return;
    }
    if (strcmp(fn, "str_byte") == 0) {
        REQ_ARGC(2); REQ_ARG_TY(0, TY_STRING);
        if (args[1]->type.kind != TY_INT) { s_err(s, args[1]->line, args[1]->col, "'str_byte' index expects int"); return; }
        e->u.call.builtin_id = 54; e->type = (VlType){.kind = TY_INT}; return;
    }
    if (strcmp(fn, "str_levenshtein") == 0) {
        REQ_ARGC(2); REQ_ARG_TY(0, TY_STRING); REQ_ARG_TY(1, TY_STRING);
        e->u.call.builtin_id = 55; e->type = (VlType){.kind = TY_INT}; return;
    }
    if (strcmp(fn, "scene_clear") == 0) {
        REQ_ARGC(1); REQ_ARG_TY(0, TY_COLOR); s->prog->uses_3d = true;
        e->u.call.builtin_id = 60; e->type = (VlType){.kind = TY_VOID}; return;
    }
    if (strcmp(fn, "scene_camera") == 0) {
        REQ_ARGC(3); REQ_ARG_TY(0, TY_VEC3); REQ_ARG_TY(1, TY_VEC3); REQ_ARG_TY(2, TY_FLOAT); s->prog->uses_3d = true;
        e->u.call.builtin_id = 61; e->type = (VlType){.kind = TY_VOID}; return;
    }
    if (strcmp(fn, "scene_sun") == 0) {
        REQ_ARGC(4); REQ_ARG_TY(0, TY_VEC3); REQ_ARG_TY(1, TY_VEC3); REQ_ARG_TY(2, TY_COLOR); REQ_ARG_TY(3, TY_FLOAT); s->prog->uses_3d = true;
        e->u.call.builtin_id = 62; e->type = (VlType){.kind = TY_VOID}; return;
    }
    if (strcmp(fn, "scene_fill") == 0) {
        REQ_ARGC(2); REQ_ARG_TY(0, TY_VEC3); REQ_ARG_TY(1, TY_COLOR); s->prog->uses_3d = true;
        e->u.call.builtin_id = 63; e->type = (VlType){.kind = TY_VOID}; return;
    }
    if (strcmp(fn, "scene_ambient") == 0) {
        REQ_ARGC(1); REQ_ARG_TY(0, TY_COLOR); s->prog->uses_3d = true;
        e->u.call.builtin_id = 64; e->type = (VlType){.kind = TY_VOID}; return;
    }
    if (strcmp(fn, "draw_mesh") == 0) {
        REQ_ARGC(5); REQ_ARG_TY(0, TY_INT); REQ_ARG_TY(1, TY_VEC3); REQ_ARG_TY(2, TY_VEC3); REQ_ARG_TY(3, TY_VEC3); REQ_ARG_TY(4, TY_COLOR);
        s->prog->uses_3d = true;
        e->u.call.builtin_id = 65; e->type = (VlType){.kind = TY_VOID}; return;
    }
    if (strcmp(fn, "canvas_rect") == 0) {
        REQ_ARGC(5); REQ_ARG_TY(0, TY_FLOAT); REQ_ARG_TY(1, TY_FLOAT); REQ_ARG_TY(2, TY_FLOAT); REQ_ARG_TY(3, TY_FLOAT); REQ_ARG_TY(4, TY_COLOR);
        e->u.call.builtin_id = 70; e->type = (VlType){.kind = TY_VOID}; return;
    }
    if (strcmp(fn, "canvas_circle") == 0) {
        REQ_ARGC(4); REQ_ARG_TY(0, TY_FLOAT); REQ_ARG_TY(1, TY_FLOAT); REQ_ARG_TY(2, TY_FLOAT); REQ_ARG_TY(3, TY_COLOR);
        e->u.call.builtin_id = 71; e->type = (VlType){.kind = TY_VOID}; return;
    }
    if (strcmp(fn, "canvas_line") == 0) {
        REQ_ARGC(6); REQ_ARG_TY(0, TY_FLOAT); REQ_ARG_TY(1, TY_FLOAT); REQ_ARG_TY(2, TY_FLOAT); REQ_ARG_TY(3, TY_FLOAT); REQ_ARG_TY(4, TY_FLOAT); REQ_ARG_TY(5, TY_COLOR);
        e->u.call.builtin_id = 72; e->type = (VlType){.kind = TY_VOID}; return;
    }
    if (strcmp(fn, "canvas_text") == 0) {
        REQ_ARGC(5); REQ_ARG_TY(0, TY_STRING); REQ_ARG_TY(1, TY_FLOAT); REQ_ARG_TY(2, TY_FLOAT); REQ_ARG_TY(3, TY_FLOAT); REQ_ARG_TY(4, TY_COLOR);
        e->u.call.builtin_id = 73; e->type = (VlType){.kind = TY_VOID}; return;
    }
    if (strcmp(fn, "audio_beep") == 0) {
        REQ_ARGC(2); REQ_ARG_TY(0, TY_FLOAT); REQ_ARG_TY(1, TY_FLOAT);
        e->u.call.builtin_id = 80; e->type = (VlType){.kind = TY_VOID}; return;
    }
    if (strcmp(fn, "audio_sfx") == 0) {
        REQ_ARGC(1); REQ_ARG_TY(0, TY_STRING);
        e->u.call.builtin_id = 81; e->type = (VlType){.kind = TY_VOID}; return;
    }
    if (strcmp(fn, "store_set_str") == 0) {
        REQ_ARGC(2); REQ_ARG_TY(0, TY_STRING); REQ_ARG_TY(1, TY_STRING);
        e->u.call.builtin_id = 82; e->type = (VlType){.kind = TY_VOID}; return;
    }
    if (strcmp(fn, "store_get_str") == 0) {
        REQ_ARGC(2); REQ_ARG_TY(0, TY_STRING); REQ_ARG_TY(1, TY_STRING);
        e->u.call.builtin_id = 83; e->type = (VlType){.kind = TY_STRING}; return;
    }
    if (strcmp(fn, "store_set_int") == 0) {
        REQ_ARGC(2); REQ_ARG_TY(0, TY_STRING); REQ_ARG_TY(1, TY_INT);
        e->u.call.builtin_id = 84; e->type = (VlType){.kind = TY_VOID}; return;
    }
    if (strcmp(fn, "store_get_int") == 0) {
        REQ_ARGC(2); REQ_ARG_TY(0, TY_STRING); REQ_ARG_TY(1, TY_INT);
        e->u.call.builtin_id = 85; e->type = (VlType){.kind = TY_INT}; return;
    }
    if (strcmp(fn, "http_get") == 0) {
        REQ_ARGC(1); REQ_ARG_TY(0, TY_STRING);
        e->u.call.builtin_id = 86; e->type = (VlType){.kind = TY_INT}; return;
    }
    if (strcmp(fn, "time_now") == 0) {
        REQ_ARGC(0); e->u.call.builtin_id = 87; e->type = (VlType){.kind = TY_FLOAT}; return;
    }
    if (strcmp(fn, "screen_width") == 0 || strcmp(fn, "screen_height") == 0) {
        REQ_ARGC(0); e->u.call.builtin_id = 88; e->type = (VlType){.kind = TY_FLOAT}; return;
    }
    if (strcmp(fn, "haptic_tap") == 0) {
        REQ_ARGC(0); e->u.call.builtin_id = 89; e->type = (VlType){.kind = TY_VOID}; return;
    }
    if (strcmp(fn, "log_info") == 0) {
        REQ_ARGC(1); REQ_ARG_TY(0, TY_STRING);
        e->u.call.builtin_id = 90; e->type = (VlType){.kind = TY_VOID}; return;
    }
    if (strcmp(fn, "fs_pick_file") == 0 || strcmp(fn, "fs_pick_folder") == 0 || strcmp(fn, "fs_drop_path") == 0) {
        REQ_ARGC(0); e->u.call.builtin_id = 91; e->type = (VlType){.kind = TY_STRING}; return;
    }
    if (strcmp(fn, "fs_open_in_finder") == 0) {
        REQ_ARGC(1); REQ_ARG_TY(0, TY_STRING);
        e->u.call.builtin_id = 92; e->type = (VlType){.kind = TY_VOID}; return;
    }
    if (strcmp(fn, "fs_file_size_mb") == 0) {
        REQ_ARGC(1); REQ_ARG_TY(0, TY_STRING);
        e->u.call.builtin_id = 93; e->type = (VlType){.kind = TY_FLOAT}; return;
    }
    if (strcmp(fn, "fs_copy_start") == 0) {
        REQ_ARGC(3); REQ_ARG_TY(0, TY_STRING); REQ_ARG_TY(1, TY_STRING); REQ_ARG_TY(2, TY_INT);
        e->u.call.builtin_id = 94; e->type = (VlType){.kind = TY_INT}; return;
    }
    if (strcmp(fn, "fs_bench_cp") == 0) {
        REQ_ARGC(2); REQ_ARG_TY(0, TY_STRING); REQ_ARG_TY(1, TY_STRING);
        e->u.call.builtin_id = 95; e->type = (VlType){.kind = TY_INT}; return;
    }
    if (strcmp(fn, "fs_copy_cancel") == 0) {
        REQ_ARGC(0); e->u.call.builtin_id = 96; e->type = (VlType){.kind = TY_VOID}; return;
    }
    if (strcmp(fn, "fs_copy_state") == 0) {
        REQ_ARGC(0); e->u.call.builtin_id = 97; e->type = (VlType){.kind = TY_INT}; return;
    }
    if (strcmp(fn, "fs_copy_progress") == 0 || strcmp(fn, "fs_copy_speed_mbs") == 0 ||
        strcmp(fn, "fs_copy_elapsed_ms") == 0 || strcmp(fn, "fs_copy_write_ms") == 0 ||
        strcmp(fn, "fs_copy_done_mb") == 0 || strcmp(fn, "fs_copy_total_mb") == 0) {
        REQ_ARGC(0); e->u.call.builtin_id = 98; e->type = (VlType){.kind = TY_FLOAT}; return;
    }
    if (strcmp(fn, "fs_copy_mode") == 0 || strcmp(fn, "fs_copy_error") == 0) {
        REQ_ARGC(0); e->u.call.builtin_id = 99; e->type = (VlType){.kind = TY_STRING}; return;
    }

    int ufi = find_func(s->prog, fn);
    if (ufi < 0) {
        s_err(s, e->line, e->col, "undefined function '%s'", fn);
        return;
    }
    const VlFuncDecl *uf = &s->prog->funcs[ufi];
    if (argc != uf->param_count) {
        s_err(s, e->line, e->col, "function '%s' expects %d argument(s), got %d", fn, uf->param_count, argc);
        return;
    }
    for (int i = 0; i < argc; i++) {
        if (!type_assignable(&uf->params[i].type, &args[i]->type)) {
            s_err(s, args[i]->line, args[i]->col, "function '%s' param '%s' expects %s, got %s",
                  fn, uf->params[i].name, type_str(&uf->params[i].type), type_str(&args[i]->type));
            return;
        }
    }
    e->u.call.fn_idx = ufi;
    e->type = uf->ret_type;

    #undef REQ_ARGC
    #undef REQ_ARG_TY
}

static void check_expr(Sema *s, VlExpr *e) {
    if (!e || s->had_error) return;
    switch (e->kind) {
        case EX_INT: e->type = (VlType){.kind = TY_INT}; return;
        case EX_FLOAT: e->type = (VlType){.kind = TY_FLOAT}; return;
        case EX_BOOL: e->type = (VlType){.kind = TY_BOOL}; return;
        case EX_STRING: e->type = (VlType){.kind = TY_STRING}; return;
        case EX_COLOR: e->type = (VlType){.kind = TY_COLOR}; return;

        case EX_IDENT: {
            int li = find_local(s, e->u.ident.name);
            if (li >= 0) {
                e->u.ident.resolved_kind = 0;
                e->u.ident.sym_idx = li;
                e->type = s->locals[li].type;
                e->is_lvalue = true;
                e->is_mutable = s->locals[li].is_mut;
                return;
            }
            int si = find_state(s->prog, e->u.ident.name);
            if (si >= 0) {
                e->u.ident.resolved_kind = 1;
                e->u.ident.sym_idx = si;
                e->type = s->prog->states[si].type;
                e->is_lvalue = true;
                e->is_mutable = true;
                return;
            }
            int mi = find_mesh(s->prog, e->u.ident.name);
            if (mi >= 0) {
                e->u.ident.resolved_kind = 3;
                e->u.ident.sym_idx = mi;
                e->type = (VlType){.kind = TY_INT};
                return;
            }
            s_err(s, e->line, e->col, "undefined identifier '%s'", e->u.ident.name);
            return;
        }

        case EX_UNARY: {
            check_expr(s, e->u.unary.rhs);
            if (s->had_error) return;
            if (e->u.unary.op == TK_BANG) {
                if (e->u.unary.rhs->type.kind != TY_BOOL) s_err(s, e->line, e->col, "'!' requires bool");
                e->type = (VlType){.kind = TY_BOOL};
            } else {
                const VlType *rt = &e->u.unary.rhs->type;
                if (!is_numeric(rt) && rt->kind != TY_VEC2 && rt->kind != TY_VEC3 && !is_color_vec4(rt)) {
                    s_err(s, e->line, e->col, "unary '-' requires numeric or vector type");
                }
                e->type = *rt;
            }
            return;
        }

        case EX_BINARY: {
            check_expr(s, e->u.binary.lhs);
            check_expr(s, e->u.binary.rhs);
            if (s->had_error) return;
            const VlType *lt = &e->u.binary.lhs->type;
            const VlType *rt = &e->u.binary.rhs->type;
            VlTokKind op = e->u.binary.op;

            if (op == TK_ANDAND || op == TK_OROR) {
                if (lt->kind != TY_BOOL || rt->kind != TY_BOOL) s_err(s, e->line, e->col, "logical operator requires bool");
                e->type = (VlType){.kind = TY_BOOL};
                return;
            }
            if (op == TK_EQEQ || op == TK_NEQ) {
                bool ok = type_eq(lt, rt) || (is_numeric(lt) && is_numeric(rt));
                if (!ok) s_err(s, e->line, e->col, "cannot compare %s and %s", type_str(lt), type_str(rt));
                e->type = (VlType){.kind = TY_BOOL};
                return;
            }
            if (op == TK_LT || op == TK_LE || op == TK_GT || op == TK_GE) {
                if (!is_numeric(lt) || !is_numeric(rt)) s_err(s, e->line, e->col, "comparison requires numeric operands");
                e->type = (VlType){.kind = TY_BOOL};
                return;
            }
            if (op == TK_PERCENT) {
                if (lt->kind != TY_INT || rt->kind != TY_INT) s_err(s, e->line, e->col, "'%%' requires int operands");
                e->type = (VlType){.kind = TY_INT};
                return;
            }
            if (op == TK_PLUS && lt->kind == TY_STRING && rt->kind == TY_STRING) {
                e->type = (VlType){.kind = TY_STRING};
                return;
            }
            if (is_numeric(lt) && is_numeric(rt)) {
                e->type.kind = (lt->kind == TY_FLOAT || rt->kind == TY_FLOAT) ? TY_FLOAT : TY_INT;
                return;
            }
            if ((lt->kind == TY_VEC2 || lt->kind == TY_VEC3 || is_color_vec4(lt)) && type_eq(lt, rt)) {
                e->type = *lt;
                return;
            }
            if ((op == TK_STAR || op == TK_SLASH) &&
                (lt->kind == TY_VEC2 || lt->kind == TY_VEC3 || is_color_vec4(lt)) && is_numeric(rt)) {
                e->type = *lt;
                return;
            }
            if (op == TK_STAR && is_numeric(lt) &&
                (rt->kind == TY_VEC2 || rt->kind == TY_VEC3 || is_color_vec4(rt))) {
                e->type = *rt;
                return;
            }
            s_err(s, e->line, e->col, "invalid binary operation between %s and %s", type_str(lt), type_str(rt));
            return;
        }

        case EX_TERNARY: {
            check_expr(s, e->u.ternary.cond);
            check_expr(s, e->u.ternary.then_e);
            check_expr(s, e->u.ternary.else_e);
            if (s->had_error) return;
            if (e->u.ternary.cond->type.kind != TY_BOOL) {
                s_err(s, e->u.ternary.cond->line, e->u.ternary.cond->col, "ternary condition must be bool");
                return;
            }
            if (type_eq(&e->u.ternary.then_e->type, &e->u.ternary.else_e->type)) {
                e->type = e->u.ternary.then_e->type;
            } else if (is_numeric(&e->u.ternary.then_e->type) && is_numeric(&e->u.ternary.else_e->type)) {
                e->type = (VlType){.kind = TY_FLOAT};
            } else {
                s_err(s, e->line, e->col, "ternary branches mismatch (%s vs %s)",
                      type_str(&e->u.ternary.then_e->type), type_str(&e->u.ternary.else_e->type));
            }
            return;
        }

        case EX_CALL:
            for (int i = 0; i < e->u.call.arg_count; i++) {
                check_expr(s, e->u.call.args[i]);
                if (s->had_error) return;
            }
            check_builtin_call(s, e);
            return;

        case EX_INDEX:
            check_expr(s, e->u.index.base);
            check_expr(s, e->u.index.index);
            if (s->had_error) return;
            if (e->u.index.base->type.kind != TY_ARRAY) {
                s_err(s, e->line, e->col, "cannot index non-array type %s", type_str(&e->u.index.base->type));
                return;
            }
            if (e->u.index.index->type.kind != TY_INT) {
                s_err(s, e->u.index.index->line, e->u.index.index->col, "array index must be int");
                return;
            }
            e->type = *e->u.index.base->type.elem;
            e->is_lvalue = e->u.index.base->is_lvalue;
            e->is_mutable = e->u.index.base->is_mutable;
            return;

        case EX_MEMBER: {
            if (e->u.member.base->kind == EX_IDENT) {
                int ei = find_enum(s->prog, e->u.member.base->u.ident.name);
                if (ei >= 0) {
                    const VlEnumDecl *ed = &s->prog->enums[ei];
                    for (int vi = 0; vi < ed->variant_count; vi++) {
                        if (strcmp(ed->variants[vi], e->u.member.member) == 0) {
                            e->u.member.is_enum_access = true;
                            e->u.member.enum_idx = ei;
                            e->u.member.member_idx = vi;
                            e->type = (VlType){ .kind = TY_ENUM, .name = ed->name, .sym_idx = ei };
                            return;
                        }
                    }
                    s_err(s, e->line, e->col, "enum '%s' has no variant '%s'", ed->name, e->u.member.member);
                    return;
                }
            }
            check_expr(s, e->u.member.base);
            if (s->had_error) return;
            const VlType *bt = &e->u.member.base->type;
            const char *m = e->u.member.member;
            if (bt->kind == TY_VEC2 || bt->kind == TY_VEC3 || is_color_vec4(bt)) {
                bool ok = (strcmp(m, "x") == 0 || strcmp(m, "y") == 0);
                if ((bt->kind == TY_VEC3 || is_color_vec4(bt)) && strcmp(m, "z") == 0) ok = true;
                if (is_color_vec4(bt) && (strcmp(m, "w") == 0 || strcmp(m, "r") == 0 ||
                                          strcmp(m, "g") == 0 || strcmp(m, "b") == 0 || strcmp(m, "a") == 0)) ok = true;
                if (!ok) { s_err(s, e->line, e->col, "invalid vector component '.%s'", m); return; }
                e->type = (VlType){.kind = TY_FLOAT};
                e->is_lvalue = e->u.member.base->is_lvalue;
                e->is_mutable = e->u.member.base->is_mutable;
                return;
            }
            if (bt->kind == TY_STRUCT) {
                const VlStructDecl *sd = &s->prog->structs[bt->sym_idx];
                for (int fi = 0; fi < sd->field_count; fi++) {
                    if (strcmp(sd->fields[fi].name, m) == 0) {
                        e->u.member.member_idx = fi;
                        e->type = sd->fields[fi].type;
                        e->is_lvalue = e->u.member.base->is_lvalue;
                        e->is_mutable = e->u.member.base->is_mutable;
                        return;
                    }
                }
                s_err(s, e->line, e->col, "struct '%s' has no field '%s'", sd->name, m);
                return;
            }
            s_err(s, e->line, e->col, "type %s has no member '%s'", type_str(bt), m);
            return;
        }

        case EX_STRUCT_LIT: {
            int si = find_struct(s->prog, e->u.struct_lit.struct_name);
            if (si < 0) {
                s_err(s, e->line, e->col, "unknown struct '%s'", e->u.struct_lit.struct_name);
                return;
            }
            const VlStructDecl *sd = &s->prog->structs[si];
            e->u.struct_lit.struct_idx = si;
            for (int i = 0; i < e->u.struct_lit.init_count; i++) {
                check_expr(s, e->u.struct_lit.inits[i].value);
                if (s->had_error) return;
                int found = -1;
                for (int fi = 0; fi < sd->field_count; fi++) {
                    if (strcmp(sd->fields[fi].name, e->u.struct_lit.inits[i].field) == 0) { found = fi; break; }
                }
                if (found < 0) {
                    s_err(s, e->line, e->col, "struct '%s' has no field '%s'", sd->name, e->u.struct_lit.inits[i].field);
                    return;
                }
                if (!type_assignable(&sd->fields[found].type, &e->u.struct_lit.inits[i].value->type)) {
                    s_err(s, e->line, e->col, "field '%s' expects %s, got %s",
                          sd->fields[found].name, type_str(&sd->fields[found].type),
                          type_str(&e->u.struct_lit.inits[i].value->type));
                    return;
                }
            }
            e->type = (VlType){ .kind = TY_STRUCT, .name = sd->name, .sym_idx = si };
            return;
        }
    }
}

static void check_stmt(Sema *s, VlStmt *st) {
    if (!st || s->had_error) return;
    switch (st->kind) {
        case ST_BLOCK:
            push_scope(s);
            for (int i = 0; i < st->u.block.count; i++) {
                check_stmt(s, st->u.block.items[i]);
                if (s->had_error) break;
            }
            pop_scope(s);
            return;

        case ST_LET: {
            if (st->u.let_s.has_type) {
                if (!resolve_type(s, &st->u.let_s.declared_type, st->line, st->col)) return;
            }
            if (st->u.let_s.init) {
                check_expr(s, st->u.let_s.init);
                if (s->had_error) return;
            }
            if (st->u.let_s.has_type && st->u.let_s.init) {
                if (!type_assignable(&st->u.let_s.declared_type, &st->u.let_s.init->type)) {
                    s_err(s, st->line, st->col, "cannot initialize '%s' (%s) with %s",
                          st->u.let_s.name, type_str(&st->u.let_s.declared_type), type_str(&st->u.let_s.init->type));
                    return;
                }
                st->u.let_s.resolved_type = st->u.let_s.declared_type;
            } else if (st->u.let_s.has_type) {
                st->u.let_s.resolved_type = st->u.let_s.declared_type;
            } else {
                st->u.let_s.resolved_type = st->u.let_s.init->type;
            }
            if (st->u.let_s.resolved_type.kind == TY_VOID) {
                s_err(s, st->line, st->col, "cannot bind void expression to '%s'", st->u.let_s.name);
                return;
            }
            add_local(s, st->u.let_s.name, st->u.let_s.resolved_type, st->u.let_s.is_mut, st->line, st->col);
            return;
        }

        case ST_ASSIGN: {
            check_expr(s, st->u.assign.target);
            check_expr(s, st->u.assign.value);
            if (s->had_error) return;
            if (!st->u.assign.target->is_lvalue) {
                s_err(s, st->line, st->col, "assignment target is not assignable"); return;
            }
            if (!st->u.assign.target->is_mutable) {
                s_err(s, st->line, st->col, "cannot assign to immutable 'let' variable"); return;
            }
            if (!type_assignable(&st->u.assign.target->type, &st->u.assign.value->type)) {
                /* Also allow vec *= float or vec /= float */
                const VlType *tt = &st->u.assign.target->type;
                const VlType *vt = &st->u.assign.value->type;
                bool ok_scale = (st->u.assign.op == TK_STAREQ || st->u.assign.op == TK_SLASHEQ) &&
                                (tt->kind == TY_VEC2 || tt->kind == TY_VEC3 || is_color_vec4(tt)) && is_numeric(vt);
                if (!ok_scale) {
                    s_err(s, st->line, st->col, "cannot assign %s to %s", type_str(vt), type_str(tt));
                    return;
                }
            }
            return;
        }

        case ST_EXPR:
            check_expr(s, st->u.expr_s.expr);
            return;

        case ST_IF:
            check_expr(s, st->u.if_s.cond);
            if (s->had_error) return;
            if (st->u.if_s.cond->type.kind != TY_BOOL) {
                s_err(s, st->u.if_s.cond->line, st->u.if_s.cond->col, "'if' condition must be bool");
                return;
            }
            check_stmt(s, st->u.if_s.then_b);
            if (st->u.if_s.else_b) check_stmt(s, st->u.if_s.else_b);
            return;

        case ST_WHILE:
            check_expr(s, st->u.while_s.cond);
            if (s->had_error) return;
            if (st->u.while_s.cond->type.kind != TY_BOOL) {
                s_err(s, st->u.while_s.cond->line, st->u.while_s.cond->col, "'while' condition must be bool");
                return;
            }
            s->loop_depth++;
            check_stmt(s, st->u.while_s.body);
            s->loop_depth--;
            return;

        case ST_FOR_RANGE:
            check_expr(s, st->u.for_s.start_e);
            check_expr(s, st->u.for_s.end_e);
            if (s->had_error) return;
            if (st->u.for_s.start_e->type.kind != TY_INT || st->u.for_s.end_e->type.kind != TY_INT) {
                s_err(s, st->line, st->col, "'for ..' range bounds must be int");
                return;
            }
            push_scope(s);
            add_local(s, st->u.for_s.var_name, (VlType){.kind = TY_INT}, false, st->line, st->col);
            s->loop_depth++;
            check_stmt(s, st->u.for_s.body);
            s->loop_depth--;
            pop_scope(s);
            return;

        case ST_BREAK:
        case ST_CONTINUE:
            if (s->loop_depth <= 0) s_err(s, st->line, st->col, "break/continue outside loop");
            return;

        case ST_RETURN:
            if (st->u.ret_s.value) {
                check_expr(s, st->u.ret_s.value);
                if (s->had_error) return;
                if (!type_assignable(&s->cur_ret_type, &st->u.ret_s.value->type)) {
                    s_err(s, st->line, st->col, "return expects %s, got %s",
                          type_str(&s->cur_ret_type), type_str(&st->u.ret_s.value->type));
                }
            } else if (s->cur_ret_type.kind != TY_VOID) {
                s_err(s, st->line, st->col, "non-void function must return a value");
            }
            return;
    }
}

static int resolve_widget_kind(const char *w) {
    static const char *names[] = {
        "column", "row", "stack", "box", "card", "scroll", "spacer",
        "text", "button", "input", "toggle", "slider", "progress", "badge",
        "canvas", "viewport3d"
    };
    for (int i = 0; i < 16; i++) {
        if (strcmp(w, names[i]) == 0) return i;
    }
    return -1;
}

static int register_action(Sema *s, VlArena *arena, const char *fn_name, int fn_idx, bool has_arg) {
    for (int i = 0; i < s->prog->action_count; i++) {
        if (s->prog->actions[i].fn_idx == fn_idx && s->prog->actions[i].has_arg == has_arg) {
            return s->prog->actions[i].action_id;
        }
    }
    int n = s->prog->action_count;
    VlUiActionEntry *nw = (VlUiActionEntry *)vl_arena_alloc(arena, (size_t)(n + 1) * sizeof(VlUiActionEntry));
    if (n > 0) memcpy(nw, s->prog->actions, (size_t)n * sizeof(VlUiActionEntry));
    nw[n] = (VlUiActionEntry){ .action_id = n, .fn_name = fn_name, .fn_idx = fn_idx, .has_arg = has_arg };
    s->prog->actions = nw;
    s->prog->action_count = n + 1;
    return n;
}

static void check_ui_list(Sema *s, VlUiNodeAst **nodes, int count) {
    for (int i = 0; i < count && !s->had_error; i++) {
        VlUiNodeAst *n = nodes[i];
        if (n->kind == UIAST_IF) {
            check_expr(s, n->u.if_n.cond);
            if (!s->had_error && n->u.if_n.cond->type.kind != TY_BOOL) {
                s_err(s, n->line, n->col, "UI 'if' condition must be bool"); return;
            }
            check_ui_list(s, n->u.if_n.then_nodes, n->u.if_n.then_count);
            check_ui_list(s, n->u.if_n.else_nodes, n->u.if_n.else_count);
        } else if (n->kind == UIAST_FOR) {
            check_expr(s, n->u.for_n.start_e);
            check_expr(s, n->u.for_n.end_e);
            if (!s->had_error && (n->u.for_n.start_e->type.kind != TY_INT || n->u.for_n.end_e->type.kind != TY_INT)) {
                s_err(s, n->line, n->col, "UI 'for' bounds must be int"); return;
            }
            push_scope(s);
            add_local(s, n->u.for_n.var_name, (VlType){.kind = TY_INT}, false, n->line, n->col);
            check_ui_list(s, n->u.for_n.body, n->u.for_n.body_count);
            pop_scope(s);
        } else {
            int wk = resolve_widget_kind(n->u.widget.widget);
            if (wk < 0) {
                s_err(s, n->line, n->col, "unknown UI widget '%s'", n->u.widget.widget);
                return;
            }
            n->u.widget.ui_kind_id = wk;
            if (wk == 15) s->prog->uses_3d = true; /* viewport3d */

            if (n->u.widget.pos_arg) {
                check_expr(s, n->u.widget.pos_arg);
                if (s->had_error) return;
            }
            for (int pi = 0; pi < n->u.widget.prop_count; pi++) {
                VlUiPropAst *pr = &n->u.widget.props[pi];
                if (strcmp(pr->key, "on_click") == 0) {
                    const char *fn_name = NULL;
                    VlExpr *arg_e = NULL;
                    if (pr->value->kind == EX_IDENT) {
                        fn_name = pr->value->u.ident.name;
                    } else if (pr->value->kind == EX_CALL) {
                        fn_name = pr->value->u.call.callee;
                        if (pr->value->u.call.arg_count > 1) {
                            s_err(s, pr->line, pr->col, "on_click supports 0 or 1 int argument"); return;
                        }
                        if (pr->value->u.call.arg_count == 1) {
                            arg_e = pr->value->u.call.args[0];
                            check_expr(s, arg_e);
                            if (s->had_error) return;
                            if (arg_e->type.kind != TY_INT) {
                                s_err(s, arg_e->line, arg_e->col, "on_click argument must be int"); return;
                            }
                        }
                    } else {
                        s_err(s, pr->line, pr->col, "on_click must be function name or fn(arg)"); return;
                    }
                    int fi = find_func(s->prog, fn_name);
                    if (fi < 0) { s_err(s, pr->line, pr->col, "undefined on_click handler '%s'", fn_name); return; }
                    int expected = arg_e ? 1 : 0;
                    if (s->prog->funcs[fi].param_count != expected) {
                        s_err(s, pr->line, pr->col, "handler '%s' expects %d param(s)", fn_name, s->prog->funcs[fi].param_count);
                        return;
                    }
                    n->u.widget.action_id = register_action(s, s->arena, fn_name, fi, arg_e != NULL);
                    n->u.widget.action_arg = arg_e;
                } else if (strcmp(pr->key, "on_draw") == 0) {
                    if (pr->value->kind != EX_IDENT) {
                        s_err(s, pr->line, pr->col, "on_draw must be a function name"); return;
                    }
                    int fi = find_func(s->prog, pr->value->u.ident.name);
                    if (fi < 0) { s_err(s, pr->line, pr->col, "undefined on_draw function '%s'", pr->value->u.ident.name); return; }
                    n->u.widget.draw_fn_idx = fi;
                } else if (strcmp(pr->key, "align") == 0 || strcmp(pr->key, "justify") == 0) {
                    if (pr->value->kind != EX_IDENT && pr->value->kind != EX_STRING) {
                        s_err(s, pr->line, pr->col, "'%s' expects identifier (start/center/end/between/stretch)", pr->key);
                        return;
                    }
                } else {
                    check_expr(s, pr->value);
                    if (s->had_error) return;
                }
            }
            check_ui_list(s, n->u.widget.children, n->u.widget.child_count);
        }
    }
}

bool vl_sema_check(VlArena *arena, VlProgram *prog) {
    Sema s = { .arena = arena, .prog = prog };

    /* 1. Check unique enums & structs */
    for (int i = 0; i < prog->enum_count; i++) {
        for (int j = i + 1; j < prog->enum_count; j++) {
            if (strcmp(prog->enums[i].name, prog->enums[j].name) == 0) {
                s_err(&s, prog->enums[j].line, prog->enums[j].col, "duplicate enum '%s'", prog->enums[j].name);
                return false;
            }
        }
    }
    for (int i = 0; i < prog->struct_count; i++) {
        if (find_enum(prog, prog->structs[i].name) >= 0) {
            s_err(&s, prog->structs[i].line, prog->structs[i].col, "struct '%s' collides with enum", prog->structs[i].name);
            return false;
        }
        for (int j = i + 1; j < prog->struct_count; j++) {
            if (strcmp(prog->structs[i].name, prog->structs[j].name) == 0) {
                s_err(&s, prog->structs[j].line, prog->structs[j].col, "duplicate struct '%s'", prog->structs[j].name);
                return false;
            }
        }
    }

    /* 2. Resolve struct field types */
    for (int i = 0; i < prog->struct_count; i++) {
        for (int fi = 0; fi < prog->structs[i].field_count; fi++) {
            if (!resolve_type(&s, &prog->structs[i].fields[fi].type, prog->structs[i].fields[fi].line, prog->structs[i].fields[fi].col)) {
                return false;
            }
        }
    }

    /* 3. Validate meshes */
    for (int i = 0; i < prog->mesh_count; i++) {
        const VlMeshDecl *m = &prog->meshes[i];
        if (strcmp(m->kind, "primitive") == 0) {
            if (strcmp(m->arg, "cube") != 0 && strcmp(m->arg, "sphere") != 0 &&
                strcmp(m->arg, "plane") != 0 && strcmp(m->arg, "cylinder") != 0) {
                s_err(&s, m->line, m->col, "unknown primitive mesh '%s' (expected cube/sphere/plane/cylinder)", m->arg);
                return false;
            }
        } else if (strcmp(m->kind, "glb") != 0) {
            s_err(&s, m->line, m->col, "unknown mesh constructor '%s' (expected primitive or glb)", m->kind);
            return false;
        }
    }

    /* 4. Resolve state variables & initializers */
    for (int i = 0; i < prog->state_count; i++) {
        for (int j = i + 1; j < prog->state_count; j++) {
            if (strcmp(prog->states[i].name, prog->states[j].name) == 0) {
                s_err(&s, prog->states[j].line, prog->states[j].col, "duplicate state field '%s'", prog->states[j].name);
                return false;
            }
        }
        if (!resolve_type(&s, &prog->states[i].type, prog->states[i].line, prog->states[i].col)) return false;
        if (prog->states[i].init) {
            check_expr(&s, prog->states[i].init);
            if (s.had_error) return false;
            if (!type_assignable(&prog->states[i].type, &prog->states[i].init->type)) {
                s_err(&s, prog->states[i].line, prog->states[i].col, "state '%s' initializer type mismatch", prog->states[i].name);
                return false;
            }
        }
    }

    /* 5. Resolve function signatures & check duplicate names */
    for (int i = 0; i < prog->func_count; i++) {
        for (int j = i + 1; j < prog->func_count; j++) {
            if (strcmp(prog->funcs[i].name, prog->funcs[j].name) == 0) {
                s_err(&s, prog->funcs[j].line, prog->funcs[j].col, "duplicate function '%s'", prog->funcs[j].name);
                return false;
            }
        }
        for (int pi = 0; pi < prog->funcs[i].param_count; pi++) {
            if (!resolve_type(&s, &prog->funcs[i].params[pi].type, prog->funcs[i].params[pi].line, prog->funcs[i].params[pi].col)) {
                return false;
            }
        }
        if (!resolve_type(&s, &prog->funcs[i].ret_type, prog->funcs[i].line, prog->funcs[i].col)) return false;
    }

    /* 6. Resolve & type-check function bodies */
    for (int i = 0; i < prog->func_count; i++) {
        s.local_count = 0; s.scope_depth = 0; s.loop_depth = 0;
        s.cur_ret_type = prog->funcs[i].ret_type;
        push_scope(&s);
        for (int pi = 0; pi < prog->funcs[i].param_count; pi++) {
            add_local(&s, prog->funcs[i].params[pi].name, prog->funcs[i].params[pi].type, true,
                      prog->funcs[i].params[pi].line, prog->funcs[i].params[pi].col);
        }
        check_stmt(&s, prog->funcs[i].body);
        pop_scope(&s);
        if (s.had_error) return false;
    }

    /* 7. Resolve & type-check lifecycle hooks */
    for (int i = 0; i < prog->hook_count; i++) {
        VlFuncDecl *h = &prog->hooks[i];
        s.local_count = 0; s.scope_depth = 0; s.loop_depth = 0;
        s.cur_ret_type = (VlType){.kind = TY_VOID};
        push_scope(&s);
        for (int pi = 0; pi < h->param_count; pi++) {
            if (!resolve_type(&s, &h->params[pi].type, h->params[pi].line, h->params[pi].col)) return false;
            add_local(&s, h->params[pi].name, h->params[pi].type, false, h->params[pi].line, h->params[pi].col);
        }
        check_stmt(&s, h->body);
        pop_scope(&s);
        if (s.had_error) return false;
    }

    /* 8. Check declarative UI tree */
    s.local_count = 0; s.scope_depth = 0;
    check_ui_list(&s, prog->ui_roots, prog->ui_root_count);
    return !s.had_error;
}
