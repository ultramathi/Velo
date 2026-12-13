/*
 * velo_parser.c — Velo 1.0 Recursive-Descent & Precedence Parser
 */
#include "velo_ast.h"
#include <stdarg.h>

#define VL_MAX_PARSE_DEPTH 128

typedef struct {
    VlArena *arena;
    const char *path;
    const VlToken *toks;
    int count;
    int pos;
    int depth;
    bool had_error;
    bool disallow_struct_lit;
} Parser;

static void p_err(Parser *p, const VlToken *t, const char *fmt, ...) {
    if (p->had_error) return;
    p->had_error = true;
    fprintf(stderr, "%s:%d:%d: error: ", p->path, t ? t->line : 1, t ? t->col : 1);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
}

static const VlToken *pk(const Parser *p, int off) {
    int idx = p->pos + off;
    if (idx < 0) idx = 0;
    if (idx >= p->count) idx = p->count - 1;
    return &p->toks[idx];
}

static const VlToken *adv(Parser *p) {
    const VlToken *t = pk(p, 0);
    if (p->pos + 1 < p->count) p->pos++;
    return t;
}

static bool match_k(Parser *p, VlTokKind k) {
    if (pk(p, 0)->kind == k) { adv(p); return true; }
    return false;
}

static const VlToken *expect_k(Parser *p, VlTokKind k, const char *what) {
    const VlToken *t = pk(p, 0);
    if (t->kind != k) {
        p_err(p, t, "expected %s, got '%s'", what, t->text);
        return t;
    }
    return adv(p);
}

static const char *expect_ident(Parser *p, const char *what) {
    const VlToken *t = pk(p, 0);
    if (t->kind != TK_IDENT) {
        p_err(p, t, "expected %s, got '%s'", what, t->text);
        return "_err";
    }
    adv(p);
    return t->text;
}

static void skip_sep(Parser *p) {
    while (pk(p, 0)->kind == TK_COMMA || pk(p, 0)->kind == TK_SEMI) adv(p);
}

/* ---------------- Type Parsing ---------------- */
static VlType parse_type(Parser *p) {
    VlType ty = {0};
    const VlToken *t = pk(p, 0);
    if (t->kind == TK_LBRACK) {
        if (++p->depth > VL_MAX_PARSE_DEPTH) {
            p_err(p, t, "maximum type nesting depth (%d) exceeded", VL_MAX_PARSE_DEPTH);
            p->depth--;
            ty.kind = TY_INT;
            return ty;
        }
        adv(p);
        VlType elem = parse_type(p);
        p->depth--;
        expect_k(p, TK_SEMI, "';' in array type [T; N]");
        const VlToken *len_t = expect_k(p, TK_INT, "integer array length");
        expect_k(p, TK_RBRACK, "']'");
        VlType *elem_box = (VlType *)vl_arena_alloc(p->arena, sizeof(VlType));
        *elem_box = elem;
        ty.kind = TY_ARRAY;
        ty.elem = elem_box;
        ty.array_len = (int)len_t->i_val;
        return ty;
    }
    if (t->kind != TK_IDENT) {
        p_err(p, t, "expected type name, got '%s'", t->text);
        ty.kind = TY_INT;
        return ty;
    }
    adv(p);
    if (strcmp(t->text, "void") == 0) ty.kind = TY_VOID;
    else if (strcmp(t->text, "int") == 0) ty.kind = TY_INT;
    else if (strcmp(t->text, "float") == 0) ty.kind = TY_FLOAT;
    else if (strcmp(t->text, "bool") == 0) ty.kind = TY_BOOL;
    else if (strcmp(t->text, "string") == 0) ty.kind = TY_STRING;
    else if (strcmp(t->text, "vec2") == 0) ty.kind = TY_VEC2;
    else if (strcmp(t->text, "vec3") == 0) ty.kind = TY_VEC3;
    else if (strcmp(t->text, "vec4") == 0) ty.kind = TY_VEC4;
    else if (strcmp(t->text, "color") == 0) ty.kind = TY_COLOR;
    else {
        /* Resolved to TY_STRUCT or TY_ENUM in sema */
        ty.kind = TY_STRUCT;
        ty.name = t->text;
        ty.sym_idx = -1;
    }
    return ty;
}

/* ---------------- Expression Parsing ---------------- */
static VlExpr *parse_expr(Parser *p);

static VlExpr *new_expr(Parser *p, VlExprKind kind, const VlToken *t) {
    VlExpr *e = (VlExpr *)vl_arena_alloc(p->arena, sizeof(VlExpr));
    e->kind = kind;
    e->line = t ? t->line : 1;
    e->col = t ? t->col : 1;
    if (kind == EX_CALL) {
        e->u.call.builtin_id = -1;
        e->u.call.fn_idx = -1;
    } else if (kind == EX_MEMBER) {
        e->u.member.member_idx = -1;
        e->u.member.enum_idx = -1;
    } else if (kind == EX_IDENT) {
        e->u.ident.resolved_kind = -1;
    } else if (kind == EX_STRUCT_LIT) {
        e->u.struct_lit.struct_idx = -1;
    }
    return e;
}

static VlExpr *parse_primary(Parser *p) {
    const VlToken *t = pk(p, 0);
    if (t->kind == TK_INT) {
        adv(p);
        VlExpr *e = new_expr(p, EX_INT, t);
        e->u.i_val = t->i_val;
        return e;
    }
    if (t->kind == TK_FLOAT) {
        adv(p);
        VlExpr *e = new_expr(p, EX_FLOAT, t);
        e->u.f_val = t->f_val;
        return e;
    }
    if (t->kind == TK_TRUE || t->kind == TK_FALSE) {
        adv(p);
        VlExpr *e = new_expr(p, EX_BOOL, t);
        e->u.b_val = (t->kind == TK_TRUE);
        return e;
    }
    if (t->kind == TK_STRING) {
        adv(p);
        VlExpr *e = new_expr(p, EX_STRING, t);
        e->u.s_val = t->text;
        return e;
    }
    if (t->kind == TK_COLOR) {
        adv(p);
        VlExpr *e = new_expr(p, EX_COLOR, t);
        e->u.color_rgba = t->u32_val;
        return e;
    }
    if (t->kind == TK_LPAREN) {
        adv(p);
        bool saved = p->disallow_struct_lit;
        p->disallow_struct_lit = false;
        VlExpr *inner = parse_expr(p);
        p->disallow_struct_lit = saved;
        expect_k(p, TK_RPAREN, "')'");
        return inner;
    }
    if (t->kind == TK_IDENT) {
        adv(p);
        /* Struct literal: Name { field: val, ... } */
        if (!p->disallow_struct_lit && pk(p, 0)->kind == TK_LBRACE) {
            adv(p);
            int cap = 8, cnt = 0;
            VlFieldInit *inits = (VlFieldInit *)malloc((size_t)cap * sizeof(VlFieldInit));
            while (pk(p, 0)->kind != TK_RBRACE && pk(p, 0)->kind != TK_EOF && !p->had_error) {
                const char *fn = expect_ident(p, "struct field name");
                expect_k(p, TK_COLON, "':'");
                VlExpr *fv = parse_expr(p);
                if (cnt >= cap) { cap *= 2; inits = (VlFieldInit *)realloc(inits, (size_t)cap * sizeof(VlFieldInit)); }
                inits[cnt++] = (VlFieldInit){ .field = fn, .value = fv };
                if (!match_k(p, TK_COMMA)) break;
            }
            expect_k(p, TK_RBRACE, "'}'");
            VlExpr *e = new_expr(p, EX_STRUCT_LIT, t);
            e->u.struct_lit.struct_name = t->text;
            e->u.struct_lit.struct_idx = -1;
            e->u.struct_lit.init_count = cnt;
            if (cnt > 0) {
                e->u.struct_lit.inits = (VlFieldInit *)vl_arena_alloc(p->arena, (size_t)cnt * sizeof(VlFieldInit));
                memcpy(e->u.struct_lit.inits, inits, (size_t)cnt * sizeof(VlFieldInit));
            }
            free(inits);
            return e;
        }
        VlExpr *e = new_expr(p, EX_IDENT, t);
        e->u.ident.name = t->text;
        e->u.ident.resolved_kind = -1;
        return e;
    }

    p_err(p, t, "unexpected token '%s' in expression", t->text);
    adv(p);
    return new_expr(p, EX_INT, t);
}

static VlExpr *parse_postfix(Parser *p) {
    VlExpr *e = parse_primary(p);
    while (!p->had_error) {
        const VlToken *t = pk(p, 0);
        if (t->kind == TK_LPAREN) {
            if (e->kind != EX_IDENT) {
                p_err(p, t, "function call target must be an identifier");
                return e;
            }
            const char *cname = e->u.ident.name;
            adv(p);
            int cap = 8, cnt = 0;
            VlExpr **args = (VlExpr **)malloc((size_t)cap * sizeof(VlExpr *));
            bool saved = p->disallow_struct_lit;
            p->disallow_struct_lit = false;
            while (pk(p, 0)->kind != TK_RPAREN && pk(p, 0)->kind != TK_EOF && !p->had_error) {
                if (cnt >= cap) { cap *= 2; args = (VlExpr **)realloc(args, (size_t)cap * sizeof(VlExpr *)); }
                args[cnt++] = parse_expr(p);
                if (!match_k(p, TK_COMMA)) break;
            }
            p->disallow_struct_lit = saved;
            expect_k(p, TK_RPAREN, "')'");

            VlExpr *ce = new_expr(p, EX_CALL, t);
            ce->u.call.callee = cname;
            ce->u.call.arg_count = cnt;
            if (cnt > 0) {
                ce->u.call.args = (VlExpr **)vl_arena_alloc(p->arena, (size_t)cnt * sizeof(VlExpr *));
                memcpy(ce->u.call.args, args, (size_t)cnt * sizeof(VlExpr *));
            }
            free(args);
            e = ce;
        } else if (t->kind == TK_LBRACK) {
            adv(p);
            bool saved = p->disallow_struct_lit;
            p->disallow_struct_lit = false;
            VlExpr *idx = parse_expr(p);
            p->disallow_struct_lit = saved;
            expect_k(p, TK_RBRACK, "']'");
            VlExpr *ie = new_expr(p, EX_INDEX, t);
            ie->u.index.base = e;
            ie->u.index.index = idx;
            e = ie;
        } else if (t->kind == TK_DOT) {
            adv(p);
            const char *mem = expect_ident(p, "member name");
            VlExpr *me = new_expr(p, EX_MEMBER, t);
            me->u.member.base = e;
            me->u.member.member = mem;
            me->u.member.member_idx = -1;
            me->u.member.enum_idx = -1;
            e = me;
        } else {
            break;
        }
    }
    return e;
}

static VlExpr *parse_unary(Parser *p) {
    const VlToken *t = pk(p, 0);
    if (t->kind == TK_MINUS || t->kind == TK_BANG || t->kind == TK_PLUS) {
        if (++p->depth > VL_MAX_PARSE_DEPTH) {
            p_err(p, t, "maximum unary nesting depth (%d) exceeded", VL_MAX_PARSE_DEPTH);
            p->depth--;
            return new_expr(p, EX_INT, t);
        }
        adv(p);
        VlExpr *rhs = parse_unary(p);
        p->depth--;
        if (t->kind == TK_PLUS) return rhs;
        VlExpr *e = new_expr(p, EX_UNARY, t);
        e->u.unary.op = t->kind;
        e->u.unary.rhs = rhs;
        return e;
    }
    return parse_postfix(p);
}

static VlExpr *parse_mul(Parser *p) {
    VlExpr *e = parse_unary(p);
    while (pk(p, 0)->kind == TK_STAR || pk(p, 0)->kind == TK_SLASH || pk(p, 0)->kind == TK_PERCENT) {
        const VlToken *t = adv(p);
        VlExpr *rhs = parse_unary(p);
        VlExpr *b = new_expr(p, EX_BINARY, t);
        b->u.binary.op = t->kind; b->u.binary.lhs = e; b->u.binary.rhs = rhs;
        e = b;
    }
    return e;
}

static VlExpr *parse_add(Parser *p) {
    VlExpr *e = parse_mul(p);
    while (pk(p, 0)->kind == TK_PLUS || pk(p, 0)->kind == TK_MINUS) {
        const VlToken *t = adv(p);
        VlExpr *rhs = parse_mul(p);
        VlExpr *b = new_expr(p, EX_BINARY, t);
        b->u.binary.op = t->kind; b->u.binary.lhs = e; b->u.binary.rhs = rhs;
        e = b;
    }
    return e;
}

static VlExpr *parse_rel(Parser *p) {
    VlExpr *e = parse_add(p);
    while (pk(p, 0)->kind == TK_LT || pk(p, 0)->kind == TK_LE || pk(p, 0)->kind == TK_GT || pk(p, 0)->kind == TK_GE) {
        const VlToken *t = adv(p);
        VlExpr *rhs = parse_add(p);
        VlExpr *b = new_expr(p, EX_BINARY, t);
        b->u.binary.op = t->kind; b->u.binary.lhs = e; b->u.binary.rhs = rhs;
        e = b;
    }
    return e;
}

static VlExpr *parse_eq(Parser *p) {
    VlExpr *e = parse_rel(p);
    while (pk(p, 0)->kind == TK_EQEQ || pk(p, 0)->kind == TK_NEQ) {
        const VlToken *t = adv(p);
        VlExpr *rhs = parse_rel(p);
        VlExpr *b = new_expr(p, EX_BINARY, t);
        b->u.binary.op = t->kind; b->u.binary.lhs = e; b->u.binary.rhs = rhs;
        e = b;
    }
    return e;
}

static VlExpr *parse_and(Parser *p) {
    VlExpr *e = parse_eq(p);
    while (pk(p, 0)->kind == TK_ANDAND) {
        const VlToken *t = adv(p);
        VlExpr *rhs = parse_eq(p);
        VlExpr *b = new_expr(p, EX_BINARY, t);
        b->u.binary.op = t->kind; b->u.binary.lhs = e; b->u.binary.rhs = rhs;
        e = b;
    }
    return e;
}

static VlExpr *parse_or(Parser *p) {
    VlExpr *e = parse_and(p);
    while (pk(p, 0)->kind == TK_OROR) {
        const VlToken *t = adv(p);
        VlExpr *rhs = parse_and(p);
        VlExpr *b = new_expr(p, EX_BINARY, t);
        b->u.binary.op = t->kind; b->u.binary.lhs = e; b->u.binary.rhs = rhs;
        e = b;
    }
    return e;
}

static VlExpr *parse_expr(Parser *p) {
    if (++p->depth > VL_MAX_PARSE_DEPTH) {
        p_err(p, pk(p, 0), "maximum expression nesting depth (%d) exceeded", VL_MAX_PARSE_DEPTH);
        p->depth--;
        return new_expr(p, EX_INT, pk(p, 0));
    }
    VlExpr *e = parse_or(p);
    if (pk(p, 0)->kind == TK_QUESTION) {
        const VlToken *t = adv(p);
        VlExpr *th = parse_expr(p);
        expect_k(p, TK_COLON, "':' in ternary expression");
        VlExpr *el = parse_expr(p);
        VlExpr *te = new_expr(p, EX_TERNARY, t);
        te->u.ternary.cond = e;
        te->u.ternary.then_e = th;
        te->u.ternary.else_e = el;
        p->depth--;
        return te;
    }
    p->depth--;
    return e;
}

/* ---------------- Statement Parsing ---------------- */
static VlStmt *parse_stmt(Parser *p);

static VlStmt *new_stmt(Parser *p, VlStmtKind k, const VlToken *t) {
    VlStmt *s = (VlStmt *)vl_arena_alloc(p->arena, sizeof(VlStmt));
    s->kind = k;
    s->line = t ? t->line : 1;
    s->col = t ? t->col : 1;
    return s;
}

static VlStmt *parse_block(Parser *p) {
    const VlToken *t = expect_k(p, TK_LBRACE, "'{'");
    if (++p->depth > VL_MAX_PARSE_DEPTH) {
        p_err(p, t, "maximum block nesting depth (%d) exceeded", VL_MAX_PARSE_DEPTH);
        p->depth--;
        return new_stmt(p, ST_BLOCK, t);
    }
    int cap = 16, cnt = 0;
    VlStmt **items = (VlStmt **)malloc((size_t)cap * sizeof(VlStmt *));
    while (pk(p, 0)->kind != TK_RBRACE && pk(p, 0)->kind != TK_EOF && !p->had_error) {
        if (cnt >= cap) { cap *= 2; items = (VlStmt **)realloc(items, (size_t)cap * sizeof(VlStmt *)); }
        items[cnt++] = parse_stmt(p);
        match_k(p, TK_SEMI);
    }
    expect_k(p, TK_RBRACE, "'}'");
    p->depth--;
    VlStmt *b = new_stmt(p, ST_BLOCK, t);
    b->u.block.count = cnt;
    if (cnt > 0) {
        b->u.block.items = (VlStmt **)vl_arena_alloc(p->arena, (size_t)cnt * sizeof(VlStmt *));
        memcpy(b->u.block.items, items, (size_t)cnt * sizeof(VlStmt *));
    }
    free(items);
    return b;
}

static VlStmt *parse_stmt(Parser *p) {
    const VlToken *t = pk(p, 0);
    if (t->kind == TK_LBRACE) return parse_block(p);

    if (t->kind == TK_LET || t->kind == TK_MUT) {
        bool is_mut = (t->kind == TK_MUT);
        adv(p);
        if (is_mut && pk(p, 0)->kind == TK_LET) adv(p);
        const char *name = expect_ident(p, "variable name");
        bool has_ty = false;
        VlType ty = {0};
        if (match_k(p, TK_COLON)) {
            has_ty = true;
            ty = parse_type(p);
        }
        VlExpr *init = NULL;
        if (match_k(p, TK_EQ)) {
            init = parse_expr(p);
        } else if (!has_ty) {
            p_err(p, pk(p, 0), "variable '%s' needs either a type annotation or '=' initializer", name);
        }
        match_k(p, TK_SEMI);
        VlStmt *s = new_stmt(p, ST_LET, t);
        s->u.let_s.name = name;
        s->u.let_s.is_mut = is_mut;
        s->u.let_s.has_type = has_ty;
        s->u.let_s.declared_type = ty;
        s->u.let_s.init = init;
        return s;
    }

    if (t->kind == TK_IF) {
        adv(p);
        bool saved = p->disallow_struct_lit;
        p->disallow_struct_lit = true;
        VlExpr *cond = parse_expr(p);
        p->disallow_struct_lit = saved;
        VlStmt *tb = parse_block(p);
        VlStmt *eb = NULL;
        if (match_k(p, TK_ELSE)) {
            if (pk(p, 0)->kind == TK_IF) eb = parse_stmt(p);
            else eb = parse_block(p);
        }
        VlStmt *s = new_stmt(p, ST_IF, t);
        s->u.if_s.cond = cond;
        s->u.if_s.then_b = tb;
        s->u.if_s.else_b = eb;
        return s;
    }

    if (t->kind == TK_WHILE) {
        adv(p);
        bool saved = p->disallow_struct_lit;
        p->disallow_struct_lit = true;
        VlExpr *cond = parse_expr(p);
        p->disallow_struct_lit = saved;
        VlStmt *body = parse_block(p);
        VlStmt *s = new_stmt(p, ST_WHILE, t);
        s->u.while_s.cond = cond;
        s->u.while_s.body = body;
        return s;
    }

    if (t->kind == TK_FOR) {
        adv(p);
        const char *var = expect_ident(p, "loop variable");
        expect_k(p, TK_IN, "'in'");
        bool saved = p->disallow_struct_lit;
        p->disallow_struct_lit = true;
        VlExpr *start_e = parse_expr(p);
        expect_k(p, TK_DOTDOT, "'..'");
        VlExpr *end_e = parse_expr(p);
        p->disallow_struct_lit = saved;
        VlStmt *body = parse_block(p);
        VlStmt *s = new_stmt(p, ST_FOR_RANGE, t);
        s->u.for_s.var_name = var;
        s->u.for_s.start_e = start_e;
        s->u.for_s.end_e = end_e;
        s->u.for_s.body = body;
        return s;
    }

    if (t->kind == TK_BREAK) {
        adv(p);
        match_k(p, TK_SEMI);
        return new_stmt(p, ST_BREAK, t);
    }

    if (t->kind == TK_CONTINUE) {
        adv(p);
        match_k(p, TK_SEMI);
        return new_stmt(p, ST_CONTINUE, t);
    }

    if (t->kind == TK_RETURN) {
        adv(p);
        VlExpr *v = NULL;
        if (pk(p, 0)->kind != TK_RBRACE && pk(p, 0)->kind != TK_SEMI && pk(p, 0)->kind != TK_EOF) {
            v = parse_expr(p);
        }
        match_k(p, TK_SEMI);
        VlStmt *s = new_stmt(p, ST_RETURN, t);
        s->u.ret_s.value = v;
        return s;
    }

    VlExpr *lhs = parse_expr(p);
    const VlToken *nt = pk(p, 0);
    if (nt->kind == TK_EQ || nt->kind == TK_PLUSEQ || nt->kind == TK_MINUSEQ ||
        nt->kind == TK_STAREQ || nt->kind == TK_SLASHEQ) {
        adv(p);
        VlExpr *rhs = parse_expr(p);
        match_k(p, TK_SEMI);
        VlStmt *s = new_stmt(p, ST_ASSIGN, nt);
        s->u.assign.op = nt->kind;
        s->u.assign.target = lhs;
        s->u.assign.value = rhs;
        return s;
    }

    match_k(p, TK_SEMI);
    VlStmt *s = new_stmt(p, ST_EXPR, t);
    s->u.expr_s.expr = lhs;
    return s;
}

/* ---------------- UI Parsing ---------------- */
static VlUiNodeAst *parse_ui_node(Parser *p);

static void parse_ui_block_children(Parser *p, VlUiNodeAst ***out_arr, int *out_cnt) {
    expect_k(p, TK_LBRACE, "'{'");
    int cap = 16, cnt = 0;
    VlUiNodeAst **arr = (VlUiNodeAst **)malloc((size_t)cap * sizeof(VlUiNodeAst *));
    while (pk(p, 0)->kind != TK_RBRACE && pk(p, 0)->kind != TK_EOF && !p->had_error) {
        if (cnt >= cap) { cap *= 2; arr = (VlUiNodeAst **)realloc(arr, (size_t)cap * sizeof(VlUiNodeAst *)); }
        arr[cnt++] = parse_ui_node(p);
        match_k(p, TK_COMMA);
        match_k(p, TK_SEMI);
    }
    expect_k(p, TK_RBRACE, "'}'");
    *out_cnt = cnt;
    if (cnt > 0) {
        *out_arr = (VlUiNodeAst **)vl_arena_alloc(p->arena, (size_t)cnt * sizeof(VlUiNodeAst *));
        memcpy(*out_arr, arr, (size_t)cnt * sizeof(VlUiNodeAst *));
    } else {
        *out_arr = NULL;
    }
    free(arr);
}

static VlUiNodeAst *parse_ui_node(Parser *p) {
    const VlToken *t = pk(p, 0);
    if (++p->depth > VL_MAX_PARSE_DEPTH) {
        p_err(p, t, "maximum UI nesting depth (%d) exceeded", VL_MAX_PARSE_DEPTH);
        p->depth--;
        VlUiNodeAst *dummy = (VlUiNodeAst *)vl_arena_alloc(p->arena, sizeof(VlUiNodeAst));
        dummy->kind = UIAST_WIDGET;
        dummy->u.widget.widget = "spacer";
        return dummy;
    }
    if (t->kind == TK_IF) {
        adv(p);
        bool saved = p->disallow_struct_lit;
        p->disallow_struct_lit = true;
        VlExpr *cond = parse_expr(p);
        p->disallow_struct_lit = saved;
        VlUiNodeAst *n = (VlUiNodeAst *)vl_arena_alloc(p->arena, sizeof(VlUiNodeAst));
        n->kind = UIAST_IF;
        n->line = t->line; n->col = t->col;
        n->u.if_n.cond = cond;
        parse_ui_block_children(p, &n->u.if_n.then_nodes, &n->u.if_n.then_count);
        if (match_k(p, TK_ELSE)) {
            if (pk(p, 0)->kind == TK_IF) {
                n->u.if_n.else_count = 1;
                n->u.if_n.else_nodes = (VlUiNodeAst **)vl_arena_alloc(p->arena, sizeof(VlUiNodeAst *));
                n->u.if_n.else_nodes[0] = parse_ui_node(p);
            } else {
                parse_ui_block_children(p, &n->u.if_n.else_nodes, &n->u.if_n.else_count);
            }
        }
        p->depth--;
        return n;
    }

    if (t->kind == TK_FOR) {
        adv(p);
        const char *var = expect_ident(p, "UI loop variable");
        expect_k(p, TK_IN, "'in'");
        bool saved = p->disallow_struct_lit;
        p->disallow_struct_lit = true;
        VlExpr *se = parse_expr(p);
        expect_k(p, TK_DOTDOT, "'..'");
        VlExpr *ee = parse_expr(p);
        p->disallow_struct_lit = saved;
        VlUiNodeAst *n = (VlUiNodeAst *)vl_arena_alloc(p->arena, sizeof(VlUiNodeAst));
        n->kind = UIAST_FOR;
        n->line = t->line; n->col = t->col;
        n->u.for_n.var_name = var;
        n->u.for_n.start_e = se;
        n->u.for_n.end_e = ee;
        parse_ui_block_children(p, &n->u.for_n.body, &n->u.for_n.body_count);
        p->depth--;
        return n;
    }

    const char *wname = expect_ident(p, "UI widget name");
    VlUiNodeAst *n = (VlUiNodeAst *)vl_arena_alloc(p->arena, sizeof(VlUiNodeAst));
    n->kind = UIAST_WIDGET;
    n->line = t->line; n->col = t->col;
    n->u.widget.widget = wname;
    n->u.widget.ui_kind_id = -1;
    n->u.widget.action_id = -1;
    n->u.widget.draw_fn_idx = -1;

    if (match_k(p, TK_LPAREN)) {
        int cap = 8, cnt = 0;
        VlUiPropAst *props = (VlUiPropAst *)malloc((size_t)cap * sizeof(VlUiPropAst));
        bool saved = p->disallow_struct_lit;
        p->disallow_struct_lit = false;
        while (pk(p, 0)->kind != TK_RPAREN && pk(p, 0)->kind != TK_EOF && !p->had_error) {
            if (pk(p, 0)->kind == TK_IDENT && pk(p, 1)->kind == TK_COLON) {
                const VlToken *kt = adv(p);
                adv(p); /* ':' */
                VlExpr *val = parse_expr(p);
                if (cnt >= cap) { cap *= 2; props = (VlUiPropAst *)realloc(props, (size_t)cap * sizeof(VlUiPropAst)); }
                props[cnt++] = (VlUiPropAst){
                    .key = kt->text, .line = kt->line, .col = kt->col,
                    .value = val, .is_ident_ref = (val->kind == EX_IDENT)
                };
            } else if (!n->u.widget.pos_arg) {
                n->u.widget.pos_arg = parse_expr(p);
            } else {
                p_err(p, pk(p, 0), "expected 'prop: value' in UI widget '%s'", wname);
                break;
            }
            if (!match_k(p, TK_COMMA)) break;
        }
        p->disallow_struct_lit = saved;
        expect_k(p, TK_RPAREN, "')'");
        n->u.widget.prop_count = cnt;
        if (cnt > 0) {
            n->u.widget.props = (VlUiPropAst *)vl_arena_alloc(p->arena, (size_t)cnt * sizeof(VlUiPropAst));
            memcpy(n->u.widget.props, props, (size_t)cnt * sizeof(VlUiPropAst));
        }
        free(props);
    }

    if (pk(p, 0)->kind == TK_LBRACE) {
        parse_ui_block_children(p, &n->u.widget.children, &n->u.widget.child_count);
    }
    p->depth--;
    return n;
}

/* ---------------- Top-Level Parsing ---------------- */
bool vl_parse_program(VlArena *arena, const char *path, const VlToken *toks, int tok_count, VlProgram *out_prog) {
    memset(out_prog, 0, sizeof(*out_prog));
    out_prog->src_path = path;
    out_prog->name = "VeloApp";
    out_prog->id = "com.velo.app";
    out_prog->version = "1.0.0";
    out_prog->width = 1280;
    out_prog->height = 800;
    out_prog->target_fps = 60;
    out_prog->assets_dir = "assets";
    out_prog->dark = true;

    Parser p = { .arena = arena, .path = path, .toks = toks, .count = tok_count, .pos = 0 };

    int ec = 8, sc = 8, mc = 8, stc = 16, fc = 16, hc = 8;
    VlEnumDecl *enums = (VlEnumDecl *)malloc((size_t)ec * sizeof(VlEnumDecl));
    VlStructDecl *structs = (VlStructDecl *)malloc((size_t)sc * sizeof(VlStructDecl));
    VlMeshDecl *meshes = (VlMeshDecl *)malloc((size_t)mc * sizeof(VlMeshDecl));
    VlStateDecl *states = (VlStateDecl *)malloc((size_t)stc * sizeof(VlStateDecl));
    VlFuncDecl *funcs = (VlFuncDecl *)malloc((size_t)fc * sizeof(VlFuncDecl));
    VlFuncDecl *hooks = (VlFuncDecl *)malloc((size_t)hc * sizeof(VlFuncDecl));

    while (pk(&p, 0)->kind != TK_EOF && !p.had_error) {
        const VlToken *kw = pk(&p, 0);
        if (kw->kind == TK_APP) {
            adv(&p);
            if (out_prog->app_defined) { p_err(&p, kw, "duplicate 'app' declaration"); break; }
            const VlToken *nt = expect_k(&p, TK_STRING, "app name string");
            out_prog->name = nt->text;
            expect_k(&p, TK_LBRACE, "'{'");
            while (pk(&p, 0)->kind != TK_RBRACE && pk(&p, 0)->kind != TK_EOF && !p.had_error) {
                const char *k = expect_ident(&p, "app field");
                expect_k(&p, TK_COLON, "':'");
                if (strcmp(k, "id") == 0) out_prog->id = expect_k(&p, TK_STRING, "id string")->text;
                else if (strcmp(k, "version") == 0) out_prog->version = expect_k(&p, TK_STRING, "version string")->text;
                else if (strcmp(k, "assets") == 0) out_prog->assets_dir = expect_k(&p, TK_STRING, "assets string")->text;
                else if (strcmp(k, "width") == 0) out_prog->width = (int)expect_k(&p, TK_INT, "width integer")->i_val;
                else if (strcmp(k, "height") == 0) out_prog->height = (int)expect_k(&p, TK_INT, "height integer")->i_val;
                else if (strcmp(k, "target_fps") == 0) out_prog->target_fps = (int)expect_k(&p, TK_INT, "target_fps integer")->i_val;
                else if (strcmp(k, "dark") == 0) {
                    const VlToken *bt = adv(&p);
                    out_prog->dark = (bt->kind == TK_TRUE);
                    if (bt->kind != TK_TRUE && bt->kind != TK_FALSE) p_err(&p, bt, "expected true or false");
                } else {
                    p_err(&p, pk(&p, 0), "unknown app field '%s'", k);
                }
                skip_sep(&p);
            }
            expect_k(&p, TK_RBRACE, "'}'");
            out_prog->app_defined = true;
        } else if (kw->kind == TK_ENUM) {
            adv(&p);
            const char *en = expect_ident(&p, "enum name");
            expect_k(&p, TK_LBRACE, "'{'");
            int vc = 8, vn = 0;
            const char **vars = (const char **)malloc((size_t)vc * sizeof(const char *));
            while (pk(&p, 0)->kind != TK_RBRACE && pk(&p, 0)->kind != TK_EOF && !p.had_error) {
                if (vn >= vc) { vc *= 2; vars = (const char **)realloc(vars, (size_t)vc * sizeof(const char *)); }
                vars[vn++] = expect_ident(&p, "enum variant");
                skip_sep(&p);
            }
            expect_k(&p, TK_RBRACE, "'}'");
            if (out_prog->enum_count >= ec) { ec *= 2; enums = (VlEnumDecl *)realloc(enums, (size_t)ec * sizeof(VlEnumDecl)); }
            VlEnumDecl ed = { .name = en, .variant_count = vn, .line = kw->line, .col = kw->col };
            if (vn > 0) {
                ed.variants = (const char **)vl_arena_alloc(arena, (size_t)vn * sizeof(const char *));
                memcpy(ed.variants, vars, (size_t)vn * sizeof(const char *));
            }
            free(vars);
            enums[out_prog->enum_count++] = ed;
        } else if (kw->kind == TK_STRUCT) {
            adv(&p);
            const char *sn = expect_ident(&p, "struct name");
            expect_k(&p, TK_LBRACE, "'{'");
            int fc2 = 8, fn2 = 0;
            VlFieldDecl *fds = (VlFieldDecl *)malloc((size_t)fc2 * sizeof(VlFieldDecl));
            while (pk(&p, 0)->kind != TK_RBRACE && pk(&p, 0)->kind != TK_EOF && !p.had_error) {
                const VlToken *ft = pk(&p, 0);
                const char *fn = expect_ident(&p, "field name");
                expect_k(&p, TK_COLON, "':'");
                VlType fty = parse_type(&p);
                if (fn2 >= fc2) { fc2 *= 2; fds = (VlFieldDecl *)realloc(fds, (size_t)fc2 * sizeof(VlFieldDecl)); }
                fds[fn2++] = (VlFieldDecl){ .name = fn, .type = fty, .line = ft->line, .col = ft->col };
                skip_sep(&p);
            }
            expect_k(&p, TK_RBRACE, "'}'");
            if (out_prog->struct_count >= sc) { sc *= 2; structs = (VlStructDecl *)realloc(structs, (size_t)sc * sizeof(VlStructDecl)); }
            VlStructDecl sd = { .name = sn, .field_count = fn2, .line = kw->line, .col = kw->col };
            if (fn2 > 0) {
                sd.fields = (VlFieldDecl *)vl_arena_alloc(arena, (size_t)fn2 * sizeof(VlFieldDecl));
                memcpy(sd.fields, fds, (size_t)fn2 * sizeof(VlFieldDecl));
            }
            free(fds);
            structs[out_prog->struct_count++] = sd;
        } else if (kw->kind == TK_MESH) {
            adv(&p);
            const char *mn = expect_ident(&p, "mesh name");
            expect_k(&p, TK_EQ, "'='");
            const char *mk = expect_ident(&p, "mesh kind ('primitive' or 'glb')");
            expect_k(&p, TK_LPAREN, "'('");
            const char *ma = expect_k(&p, TK_STRING, "mesh asset/primitive string")->text;
            expect_k(&p, TK_RPAREN, "')'");
            match_k(&p, TK_SEMI);
            if (out_prog->mesh_count >= mc) { mc *= 2; meshes = (VlMeshDecl *)realloc(meshes, (size_t)mc * sizeof(VlMeshDecl)); }
            meshes[out_prog->mesh_count++] = (VlMeshDecl){ .name = mn, .kind = mk, .arg = ma, .line = kw->line, .col = kw->col };
            out_prog->uses_3d = true;
        } else if (kw->kind == TK_STATE) {
            adv(&p);
            if (match_k(&p, TK_LBRACE)) {
                while (pk(&p, 0)->kind != TK_RBRACE && pk(&p, 0)->kind != TK_EOF && !p.had_error) {
                    const VlToken *vt = pk(&p, 0);
                    const char *vn = expect_ident(&p, "state field name");
                    expect_k(&p, TK_COLON, "':'");
                    VlType vty = parse_type(&p);
                    VlExpr *init = match_k(&p, TK_EQ) ? parse_expr(&p) : NULL;
                    if (out_prog->state_count >= stc) { stc *= 2; states = (VlStateDecl *)realloc(states, (size_t)stc * sizeof(VlStateDecl)); }
                    states[out_prog->state_count++] = (VlStateDecl){ .name = vn, .type = vty, .init = init, .line = vt->line, .col = vt->col };
                    skip_sep(&p);
                }
                expect_k(&p, TK_RBRACE, "'}'");
            } else {
                const char *vn = expect_ident(&p, "state variable name");
                expect_k(&p, TK_COLON, "':'");
                VlType vty = parse_type(&p);
                VlExpr *init = match_k(&p, TK_EQ) ? parse_expr(&p) : NULL;
                match_k(&p, TK_SEMI);
                if (out_prog->state_count >= stc) { stc *= 2; states = (VlStateDecl *)realloc(states, (size_t)stc * sizeof(VlStateDecl)); }
                states[out_prog->state_count++] = (VlStateDecl){ .name = vn, .type = vty, .init = init, .line = kw->line, .col = kw->col };
            }
        } else if (kw->kind == TK_FN) {
            adv(&p);
            const char *fn = expect_ident(&p, "function name");
            expect_k(&p, TK_LPAREN, "'('");
            int pc = 8, pn = 0;
            VlParamDecl *params = (VlParamDecl *)malloc((size_t)pc * sizeof(VlParamDecl));
            while (pk(&p, 0)->kind != TK_RPAREN && pk(&p, 0)->kind != TK_EOF && !p.had_error) {
                const VlToken *pt = pk(&p, 0);
                const char *pm = expect_ident(&p, "parameter name");
                expect_k(&p, TK_COLON, "':'");
                VlType pty = parse_type(&p);
                if (pn >= pc) { pc *= 2; params = (VlParamDecl *)realloc(params, (size_t)pc * sizeof(VlParamDecl)); }
                params[pn++] = (VlParamDecl){ .name = pm, .type = pty, .line = pt->line, .col = pt->col };
                if (!match_k(&p, TK_COMMA)) break;
            }
            expect_k(&p, TK_RPAREN, "')'");
            VlType rty = { .kind = TY_VOID };
            if (match_k(&p, TK_ARROW)) rty = parse_type(&p);
            VlStmt *body = parse_block(&p);
            if (out_prog->func_count >= fc) { fc *= 2; funcs = (VlFuncDecl *)realloc(funcs, (size_t)fc * sizeof(VlFuncDecl)); }
            VlFuncDecl fd = { .name = fn, .param_count = pn, .ret_type = rty, .body = body, .line = kw->line, .col = kw->col };
            if (pn > 0) {
                fd.params = (VlParamDecl *)vl_arena_alloc(arena, (size_t)pn * sizeof(VlParamDecl));
                memcpy(fd.params, params, (size_t)pn * sizeof(VlParamDecl));
            }
            free(params);
            funcs[out_prog->func_count++] = fd;
        } else if (kw->kind == TK_ON) {
            adv(&p);
            const char *hn = expect_ident(&p, "hook name (init/update/draw3d/tap/drag/key/http)");
            int pc = 8, pn = 0;
            VlParamDecl *params = (VlParamDecl *)malloc((size_t)pc * sizeof(VlParamDecl));
            if (match_k(&p, TK_LPAREN)) {
                while (pk(&p, 0)->kind != TK_RPAREN && pk(&p, 0)->kind != TK_EOF && !p.had_error) {
                    const VlToken *pt = pk(&p, 0);
                    const char *pm = expect_ident(&p, "hook parameter name");
                    expect_k(&p, TK_COLON, "':'");
                    VlType pty = parse_type(&p);
                    if (pn >= pc) { pc *= 2; params = (VlParamDecl *)realloc(params, (size_t)pc * sizeof(VlParamDecl)); }
                    params[pn++] = (VlParamDecl){ .name = pm, .type = pty, .line = pt->line, .col = pt->col };
                    if (!match_k(&p, TK_COMMA)) break;
                }
                expect_k(&p, TK_RPAREN, "')'");
            }
            VlStmt *body = parse_block(&p);
            if (out_prog->hook_count >= hc) { hc *= 2; hooks = (VlFuncDecl *)realloc(hooks, (size_t)hc * sizeof(VlFuncDecl)); }
            VlFuncDecl hd = {
                .name = hn, .param_count = pn, .ret_type = { .kind = TY_VOID },
                .body = body, .is_hook = true, .hook_name = hn, .line = kw->line, .col = kw->col
            };
            if (pn > 0) {
                hd.params = (VlParamDecl *)vl_arena_alloc(arena, (size_t)pn * sizeof(VlParamDecl));
                memcpy(hd.params, params, (size_t)pn * sizeof(VlParamDecl));
            }
            free(params);
            hooks[out_prog->hook_count++] = hd;
            if (strcmp(hn, "draw3d") == 0 || strcmp(hn, "draw") == 0) out_prog->uses_3d = true;
        } else if (kw->kind == TK_UI) {
            adv(&p);
            if (out_prog->ui_root_count > 0) { p_err(&p, kw, "duplicate 'ui' block"); break; }
            parse_ui_block_children(&p, &out_prog->ui_roots, &out_prog->ui_root_count);
            out_prog->uses_ui = true;
        } else {
            p_err(&p, kw, "unexpected top-level token '%s'", kw->text);
            break;
        }
    }

    if (out_prog->enum_count > 0) {
        out_prog->enums = (VlEnumDecl *)vl_arena_alloc(arena, (size_t)out_prog->enum_count * sizeof(VlEnumDecl));
        memcpy(out_prog->enums, enums, (size_t)out_prog->enum_count * sizeof(VlEnumDecl));
    }
    if (out_prog->struct_count > 0) {
        out_prog->structs = (VlStructDecl *)vl_arena_alloc(arena, (size_t)out_prog->struct_count * sizeof(VlStructDecl));
        memcpy(out_prog->structs, structs, (size_t)out_prog->struct_count * sizeof(VlStructDecl));
    }
    if (out_prog->mesh_count > 0) {
        out_prog->meshes = (VlMeshDecl *)vl_arena_alloc(arena, (size_t)out_prog->mesh_count * sizeof(VlMeshDecl));
        memcpy(out_prog->meshes, meshes, (size_t)out_prog->mesh_count * sizeof(VlMeshDecl));
    }
    if (out_prog->state_count > 0) {
        out_prog->states = (VlStateDecl *)vl_arena_alloc(arena, (size_t)out_prog->state_count * sizeof(VlStateDecl));
        memcpy(out_prog->states, states, (size_t)out_prog->state_count * sizeof(VlStateDecl));
    }
    if (out_prog->func_count > 0) {
        out_prog->funcs = (VlFuncDecl *)vl_arena_alloc(arena, (size_t)out_prog->func_count * sizeof(VlFuncDecl));
        memcpy(out_prog->funcs, funcs, (size_t)out_prog->func_count * sizeof(VlFuncDecl));
    }
    if (out_prog->hook_count > 0) {
        out_prog->hooks = (VlFuncDecl *)vl_arena_alloc(arena, (size_t)out_prog->hook_count * sizeof(VlFuncDecl));
        memcpy(out_prog->hooks, hooks, (size_t)out_prog->hook_count * sizeof(VlFuncDecl));
    }

    free(enums); free(structs); free(meshes); free(states); free(funcs); free(hooks);
    return !p.had_error;
}
