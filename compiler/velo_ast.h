/*
 * velo_ast.h — Shared Lexer Tokens, Type System, Arena & AST for Velo 1.0 Compiler
 */
#ifndef VELO_AST_H
#define VELO_AST_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Token Stream ---------------- */
typedef enum {
    TK_EOF = 0,
    TK_IDENT,
    TK_INT,
    TK_FLOAT,
    TK_STRING,
    TK_COLOR, /* #RRGGBB or #RRGGBBAA -> u32_val is RGBA8 */

    /* Keywords */
    TK_APP,
    TK_ENUM,
    TK_STRUCT,
    TK_STATE,
    TK_MESH,
    TK_FN,
    TK_ON,
    TK_UI,
    TK_LET,
    TK_MUT,
    TK_IF,
    TK_ELSE,
    TK_WHILE,
    TK_FOR,
    TK_IN,
    TK_BREAK,
    TK_CONTINUE,
    TK_RETURN,
    TK_TRUE,
    TK_FALSE,

    /* Operators & Punctuation */
    TK_PLUS,
    TK_MINUS,
    TK_STAR,
    TK_SLASH,
    TK_PERCENT,
    TK_EQ,
    TK_PLUSEQ,
    TK_MINUSEQ,
    TK_STAREQ,
    TK_SLASHEQ,
    TK_EQEQ,
    TK_NEQ,
    TK_LT,
    TK_LE,
    TK_GT,
    TK_GE,
    TK_ANDAND,
    TK_OROR,
    TK_BANG,
    TK_QUESTION,
    TK_DOTDOT,
    TK_ARROW,
    TK_LPAREN,
    TK_RPAREN,
    TK_LBRACE,
    TK_RBRACE,
    TK_LBRACK,
    TK_RBRACK,
    TK_COLON,
    TK_SEMI,
    TK_COMMA,
    TK_DOT
} VlTokKind;

typedef struct {
    VlTokKind kind;
    const char *text; /* arena-interned null-terminated */
    int text_len;
    int64_t i_val;
    double f_val;
    uint32_t u32_val;
    int line;
    int col;
} VlToken;

/* ---------------- Type System ---------------- */
typedef enum {
    TY_VOID = 0,
    TY_INT,
    TY_FLOAT,
    TY_BOOL,
    TY_STRING,
    TY_VEC2,
    TY_VEC3,
    TY_VEC4,
    TY_COLOR,
    TY_STRUCT,
    TY_ENUM,
    TY_ARRAY
} VlTypeKind;

typedef struct VlType VlType;
struct VlType {
    VlTypeKind kind;
    const char *name;     /* for struct / enum */
    int sym_idx;          /* struct/enum index */
    const VlType *elem;   /* for TY_ARRAY */
    int array_len;        /* for TY_ARRAY */
};

/* ---------------- Expressions & Statements ---------------- */
typedef enum {
    EX_INT = 0,
    EX_FLOAT,
    EX_BOOL,
    EX_STRING,
    EX_COLOR,
    EX_IDENT,
    EX_UNARY,
    EX_BINARY,
    EX_TERNARY,
    EX_CALL,
    EX_INDEX,
    EX_MEMBER,
    EX_STRUCT_LIT
} VlExprKind;

typedef struct VlExpr VlExpr;
typedef struct VlStmt VlStmt;
typedef struct VlUiNodeAst VlUiNodeAst;

typedef struct {
    const char *field;
    VlExpr *value;
} VlFieldInit;

struct VlExpr {
    VlExprKind kind;
    int line, col;
    VlType type;          /* resolved by sema */
    bool is_lvalue;
    bool is_mutable;

    union {
        int64_t i_val;
        double f_val;
        bool b_val;
        const char *s_val;
        uint32_t color_rgba;
        struct {
            const char *name;
            int resolved_kind; /* 0=local/param, 1=state, 2=enum_member, 3=mesh, 4=fn */
            int sym_idx;
            int member_idx;
        } ident;
        struct {
            VlTokKind op;
            VlExpr *rhs;
        } unary;
        struct {
            VlTokKind op;
            VlExpr *lhs;
            VlExpr *rhs;
        } binary;
        struct {
            VlExpr *cond;
            VlExpr *then_e;
            VlExpr *else_e;
        } ternary;
        struct {
            const char *callee;
            VlExpr **args;
            int arg_count;
            int builtin_id; /* >=0 if stdlib, -1 if user fn */
            int fn_idx;
        } call;
        struct {
            VlExpr *base;
            VlExpr *index;
        } index;
        struct {
            VlExpr *base;
            const char *member;
            int member_idx;
            bool is_enum_access;
            int enum_idx;
        } member;
        struct {
            const char *struct_name;
            int struct_idx;
            VlFieldInit *inits;
            int init_count;
        } struct_lit;
    } u;
};

typedef enum {
    ST_BLOCK = 0,
    ST_LET,
    ST_ASSIGN,
    ST_EXPR,
    ST_IF,
    ST_WHILE,
    ST_FOR_RANGE,
    ST_BREAK,
    ST_CONTINUE,
    ST_RETURN
} VlStmtKind;

struct VlStmt {
    VlStmtKind kind;
    int line, col;
    union {
        struct { VlStmt **items; int count; } block;
        struct {
            const char *name;
            bool is_mut;
            bool has_type;
            VlType declared_type;
            VlType resolved_type;
            VlExpr *init;
        } let_s;
        struct {
            VlTokKind op;
            VlExpr *target;
            VlExpr *value;
        } assign;
        struct { VlExpr *expr; } expr_s;
        struct {
            VlExpr *cond;
            VlStmt *then_b;
            VlStmt *else_b;
        } if_s;
        struct {
            VlExpr *cond;
            VlStmt *body;
        } while_s;
        struct {
            const char *var_name;
            VlExpr *start_e;
            VlExpr *end_e;
            VlStmt *body;
        } for_s;
        struct { VlExpr *value; } ret_s;
    } u;
};

/* ---------------- UI AST ---------------- */
typedef enum {
    UIAST_WIDGET = 0,
    UIAST_IF,
    UIAST_FOR
} VlUiAstKind;

typedef struct {
    const char *key;
    int line, col;
    VlExpr *value; /* either expression or callback name/call in on_click/on_draw */
    bool is_ident_ref;
} VlUiPropAst;

struct VlUiNodeAst {
    VlUiAstKind kind;
    int line, col;
    union {
        struct {
            const char *widget;
            int ui_kind_id; /* resolved in sema */
            VlExpr *pos_arg;
            VlUiPropAst *props;
            int prop_count;
            VlUiNodeAst **children;
            int child_count;
            int action_id;       /* resolved >= 0 if on_click present */
            VlExpr *action_arg;  /* optional arg expr */
            int draw_fn_idx;     /* resolved >= 0 if canvas on_draw present */
        } widget;
        struct {
            VlExpr *cond;
            VlUiNodeAst **then_nodes;
            int then_count;
            VlUiNodeAst **else_nodes;
            int else_count;
        } if_n;
        struct {
            const char *var_name;
            VlExpr *start_e;
            VlExpr *end_e;
            VlUiNodeAst **body;
            int body_count;
        } for_n;
    } u;
};

/* ---------------- Top-Level Declarations ---------------- */
typedef struct {
    const char *name;
    const char **variants;
    int variant_count;
    int line, col;
} VlEnumDecl;

typedef struct {
    const char *name;
    VlType type;
    int line, col;
} VlFieldDecl;

typedef struct {
    const char *name;
    VlFieldDecl *fields;
    int field_count;
    int line, col;
} VlStructDecl;

typedef struct {
    const char *name;
    VlType type;
    VlExpr *init;
    int line, col;
} VlStateDecl;

typedef struct {
    const char *name;
    const char *kind; /* "primitive" or "glb" */
    const char *arg;
    int line, col;
    float *vertices; /* position.xyz, normal.xyz, uv.xy */
    uint32_t *indices;
    size_t vertex_count, index_count;
} VlMeshDecl;

typedef struct {
    const char *name;
    VlType type;
    int line, col;
} VlParamDecl;

typedef struct {
    const char *name;
    VlParamDecl *params;
    int param_count;
    VlType ret_type;
    VlStmt *body;
    bool is_hook;
    const char *hook_name; /* init, update, draw3d, tap, drag, key, http */
    int line, col;
} VlFuncDecl;

typedef struct {
    int action_id;
    const char *fn_name;
    int fn_idx;
    bool has_arg;
} VlUiActionEntry;

typedef struct {
    const char *src_path;
    const char *name;
    const char *id;
    const char *version;
    int width;
    int height;
    int target_fps;
    const char *assets_dir;
    bool dark;
    bool app_defined;

    VlEnumDecl *enums;
    int enum_count;
    VlStructDecl *structs;
    int struct_count;
    VlMeshDecl *meshes;
    int mesh_count;
    VlStateDecl *states;
    int state_count;
    VlFuncDecl *funcs;
    int func_count;
    VlFuncDecl *hooks;
    int hook_count;
    VlUiNodeAst **ui_roots;
    int ui_root_count;

    /* Resolved by sema for action dispatcher */
    VlUiActionEntry *actions;
    int action_count;
    bool uses_3d;
    bool uses_ui;
} VlProgram;

/* ---------------- Memory Arena ---------------- */
typedef struct VlArenaChunk {
    struct VlArenaChunk *next;
    size_t cap;
    size_t used;
    uint8_t data[];
} VlArenaChunk;

typedef struct {
    VlArenaChunk *head;
} VlArena;

static inline void *vl_arena_alloc(VlArena *a, size_t sz) {
    size_t aligned = (sz + 7u) & ~(size_t)7u;
    if (!a->head || a->head->used + aligned > a->head->cap) {
        size_t cap = aligned > 65536 ? aligned + 4096 : 65536;
        VlArenaChunk *c = (VlArenaChunk *)malloc(sizeof(VlArenaChunk) + cap);
        if (!c) { fprintf(stderr, "veloc: out of memory\n"); exit(1); }
        c->next = a->head;
        c->cap = cap;
        c->used = 0;
        a->head = c;
    }
    void *p = a->head->data + a->head->used;
    a->head->used += aligned;
    memset(p, 0, aligned);
    return p;
}

static inline char *vl_arena_strdup_n(VlArena *a, const char *s, size_t n) {
    char *p = (char *)vl_arena_alloc(a, n + 1);
    if (n > 0) memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

static inline void vl_arena_free(VlArena *a) {
    VlArenaChunk *c = a->head;
    while (c) {
        VlArenaChunk *nx = c->next;
        free(c);
        c = nx;
    }
    a->head = NULL;
}

/* ---------------- Module Entrypoints ---------------- */
bool vl_lex_all(VlArena *arena, const char *path, const char *src, VlToken **out_toks, int *out_count);
bool vl_parse_program(VlArena *arena, const char *path, const VlToken *toks, int tok_count, VlProgram *out_prog);
bool vl_sema_check(VlArena *arena, VlProgram *prog);
bool vl_import_meshes(VlArena *arena, VlProgram *prog);
bool vl_codegen_c(const VlProgram *prog, const char *out_h_path);
bool vl_codegen_js(const VlProgram *prog, const char *out_html_path);

bool velo_is_legacy_source(const char *src);
int velo_legacy_main(int argc, char **argv);

#endif /* VELO_AST_H */
