/*
 * velo_codegen_c.c — Velo 1.0 -> Zero-Dependency C11 Header Generator
 */
#include "velo_ast.h"

static void emit_c_esc_str(FILE *f, const char *s) {
    fputc('"', f);
    for (const unsigned char *p = (const unsigned char *)s; p && *p; p++) {
        unsigned char c = *p;
        if (c == '\\') fputs("\\\\", f);
        else if (c == '"') fputs("\\\"", f);
        else if (c == '\n') fputs("\\n", f);
        else if (c == '\r') fputs("\\r", f);
        else if (c == '\t') fputs("\\t", f);
        else if (c == '?') fputs("\\?", f); /* prevent trigraphs */
        else if (c < 0x20 || c == 0x7f) fprintf(f, "\\x%02x", (unsigned)c);
        else fputc(c, f);
    }
    fputc('"', f);
}

static void emit_c_safe_comment(FILE *f, const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; p && *p; p++) {
        unsigned char c = *p;
        if (c == '*' && p[1] == '/') { fputs("* /", f); p++; }
        else if (c < 0x20) fputc(' ', f);
        else fputc(c, f);
    }
}

static bool valid_fmt_spec(const char *s, size_t len) {
    if (len == 0 || len > 12) return false;
    unsigned char conv = (unsigned char)s[len - 1];
    if (!strchr("dfFgGeExXiuos", conv)) return false;
    for (size_t i = 0; i + 1 < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= '0' && c <= '9') || c == '.' || c == '+' || c == '-' || c == ' ')) return false;
    }
    return true;
}

static void emit_c_type_base(FILE *f, const VlType *ty) {
    switch (ty->kind) {
        case TY_VOID: fputs("void", f); break;
        case TY_INT: fputs("int", f); break;
        case TY_FLOAT: fputs("float", f); break;
        case TY_BOOL: fputs("bool", f); break;
        case TY_STRING: fputs("vl_str", f); break;
        case TY_VEC2: fputs("vl_vec2", f); break;
        case TY_VEC3: fputs("vl_vec3", f); break;
        case TY_VEC4:
        case TY_COLOR: fputs("vl_vec4", f); break;
        case TY_STRUCT: fprintf(f, "VlStruct_%s", ty->name); break;
        case TY_ENUM: fprintf(f, "VlEnum_%s", ty->name); break;
        case TY_ARRAY: emit_c_type_base(f, ty->elem); break;
    }
}

static void emit_c_var_decl(FILE *f, const VlType *ty, const char *c_name) {
    if (ty->kind == TY_ARRAY) {
        emit_c_type_base(f, ty->elem);
        fprintf(f, " %s[%d]", c_name, ty->array_len);
    } else {
        emit_c_type_base(f, ty);
        fprintf(f, " %s", c_name);
    }
}

static void emit_c_expr(FILE *f, const VlProgram *prog, const VlExpr *e);

typedef struct {
    const char *name;
    int64_t lo;
    int64_t hi; /* exclusive; hi < 0 means shadowed/unknown */
} VlLoopRange;

static VlLoopRange g_loop_ranges[32];
static int g_loop_range_depth = 0;

static void push_loop_range(const char *name, int64_t lo, int64_t hi) {
    if (g_loop_range_depth < 32) {
        g_loop_ranges[g_loop_range_depth++] = (VlLoopRange){ name, lo, hi };
    }
}

static const VlLoopRange *find_loop_range(const char *name) {
    for (int i = g_loop_range_depth - 1; i >= 0; i--) {
        if (strcmp(g_loop_ranges[i].name, name) == 0) {
            return g_loop_ranges[i].hi >= 0 ? &g_loop_ranges[i] : NULL;
        }
    }
    return NULL;
}

static bool expr_proven_in_range(const VlExpr *idx, int len) {
    if (!idx || len <= 0) return false;
    if (idx->kind == EX_INT) {
        return idx->u.i_val >= 0 && idx->u.i_val < (int64_t)len;
    }
    if (idx->kind == EX_IDENT && idx->u.ident.resolved_kind == 0) {
        const VlLoopRange *lr = find_loop_range(idx->u.ident.name);
        return lr && lr->lo >= 0 && lr->hi <= (int64_t)len;
    }
    if (idx->kind == EX_BINARY && (idx->u.binary.op == TK_PLUS || idx->u.binary.op == TK_MINUS)) {
        const VlExpr *l = idx->u.binary.lhs, *r = idx->u.binary.rhs;
        int64_t off = 0;
        const VlExpr *var = NULL;
        if (l->kind == EX_IDENT && l->u.ident.resolved_kind == 0 && r->kind == EX_INT) {
            var = l;
            off = (idx->u.binary.op == TK_PLUS) ? r->u.i_val : -r->u.i_val;
        } else if (idx->u.binary.op == TK_PLUS && r->kind == EX_IDENT && r->u.ident.resolved_kind == 0 && l->kind == EX_INT) {
            var = r;
            off = l->u.i_val;
        }
        if (var) {
            const VlLoopRange *lr = find_loop_range(var->u.ident.name);
            return lr && (lr->lo + off) >= 0 && (lr->hi + off) <= (int64_t)len;
        }
    }
    return false;
}

static void emit_c_cond(FILE *f, const VlProgram *prog, const VlExpr *e) {
    if (e && e->kind == EX_BINARY && (e->u.binary.op == TK_EQEQ || e->u.binary.op == TK_NEQ) &&
        e->u.binary.lhs->type.kind != TY_STRING &&
        e->u.binary.lhs->type.kind != TY_VEC2 && e->u.binary.lhs->type.kind != TY_VEC3 &&
        e->u.binary.lhs->type.kind != TY_VEC4 && e->u.binary.lhs->type.kind != TY_COLOR) {
        emit_c_expr(f, prog, e->u.binary.lhs);
        fputs(e->u.binary.op == TK_EQEQ ? " == " : " != ", f);
        emit_c_expr(f, prog, e->u.binary.rhs);
        return;
    }
    emit_c_expr(f, prog, e);
}

static void emit_fmt_call(FILE *f, const VlProgram *prog, const VlExpr *e) {
    if (e->u.call.arg_count < 1) { fputs("vl_str_from(\"\")", f); return; }
    const VlExpr *fmt_e = e->u.call.args[0];
    if (fmt_e->kind != EX_STRING) {
        fputs("vl_str_from(\"\")", f);
        return;
    }
    const char *pat = fmt_e->u.s_val;
    int arg_i = 1;
    fputs("vl_str_fmt(\"", f);
    for (const char *p = pat; *p; p++) {
        if (p[0] == '{' && arg_i < e->u.call.arg_count) {
            const char *close = strchr(p, '}');
            if (close) {
                const VlType *at = &e->u.call.args[arg_i]->type;
                if (close > p + 1 && p[1] == ':' && valid_fmt_spec(p + 2, (size_t)(close - (p + 2)))) {
                    fputc('%', f);
                    for (const char *q = p + 2; q < close; q++) fputc(*q, f);
                } else if (at->kind == TY_INT || at->kind == TY_ENUM) {
                    fputs("%d", f);
                } else if (at->kind == TY_FLOAT) {
                    fputs("%g", f);
                } else if (at->kind == TY_BOOL || at->kind == TY_STRING) {
                    fputs("%s", f);
                } else if (at->kind == TY_VEC2) {
                    fputs("(%.2f,%.2f)", f);
                } else if (at->kind == TY_VEC3) {
                    fputs("(%.2f,%.2f,%.2f)", f);
                } else {
                    fputs("(%.2f,%.2f,%.2f,%.2f)", f);
                }
                arg_i++;
                p = close;
                continue;
            }
        }
        unsigned char c = (unsigned char)*p;
        if (c == '%') fputs("%%", f);
        else if (c == '\\') fputs("\\\\", f);
        else if (c == '"') fputs("\\\"", f);
        else if (c == '\n') fputs("\\n", f);
        else if (c == '\r') fputs("\\r", f);
        else if (c == '\t') fputs("\\t", f);
        else if (c == '?') fputs("\\?", f);
        else if (c < 0x20 || c == 0x7f) fprintf(f, "\\x%02x", (unsigned)c);
        else fputc(c, f);
    }
    fputc('"', f);
    for (int i = 1; i < e->u.call.arg_count && i < arg_i; i++) {
        const VlExpr *ae = e->u.call.args[i];
        fputs(", ", f);
        if (ae->type.kind == TY_STRING) {
            emit_c_expr(f, prog, ae);
            fputs(".s", f);
        } else if (ae->type.kind == TY_BOOL) {
            fputs("(", f); emit_c_expr(f, prog, ae); fputs(" ? \"true\" : \"false\")", f);
        } else if (ae->type.kind == TY_VEC2) {
            fputs("(", f); emit_c_expr(f, prog, ae); fputs(").x, (", f); emit_c_expr(f, prog, ae); fputs(").y", f);
        } else if (ae->type.kind == TY_VEC3) {
            fputs("(", f); emit_c_expr(f, prog, ae); fputs(").x, (", f); emit_c_expr(f, prog, ae);
            fputs(").y, (", f); emit_c_expr(f, prog, ae); fputs(").z", f);
        } else if (ae->type.kind == TY_VEC4 || ae->type.kind == TY_COLOR) {
            fputs("(", f); emit_c_expr(f, prog, ae); fputs(").x, (", f); emit_c_expr(f, prog, ae);
            fputs(").y, (", f); emit_c_expr(f, prog, ae); fputs(").z, (", f); emit_c_expr(f, prog, ae); fputs(").w", f);
        } else if (ae->type.kind == TY_FLOAT) {
            fputs("(double)(", f); emit_c_expr(f, prog, ae); fputs(")", f);
        } else {
            emit_c_expr(f, prog, ae);
        }
    }
    fputc(')', f);
}

static void emit_vec_binop(FILE *f, const VlProgram *prog, const VlExpr *e) {
    const VlType *lt = &e->u.binary.lhs->type;
    const VlType *rt = &e->u.binary.rhs->type;
    VlTokKind op = e->u.binary.op;

    if (op == TK_EQEQ || op == TK_NEQ) {
        if (lt->kind == TY_VEC2) {
            fputs(op == TK_NEQ ? "!(" : "(", f);
            fputs("((", f); emit_c_expr(f, prog, e->u.binary.lhs); fputs(").x == (", f); emit_c_expr(f, prog, e->u.binary.rhs); fputs(").x && (", f);
            emit_c_expr(f, prog, e->u.binary.lhs); fputs(").y == (", f); emit_c_expr(f, prog, e->u.binary.rhs); fputs(").y))", f);
        } else if (lt->kind == TY_VEC3) {
            fputs(op == TK_NEQ ? "!(" : "(", f);
            fputs("((", f); emit_c_expr(f, prog, e->u.binary.lhs); fputs(").x == (", f); emit_c_expr(f, prog, e->u.binary.rhs); fputs(").x && (", f);
            emit_c_expr(f, prog, e->u.binary.lhs); fputs(").y == (", f); emit_c_expr(f, prog, e->u.binary.rhs); fputs(").y && (", f);
            emit_c_expr(f, prog, e->u.binary.lhs); fputs(").z == (", f); emit_c_expr(f, prog, e->u.binary.rhs); fputs(").z))", f);
        } else {
            fputs(op == TK_NEQ ? "!(" : "(", f);
            fputs("((", f); emit_c_expr(f, prog, e->u.binary.lhs); fputs(").x == (", f); emit_c_expr(f, prog, e->u.binary.rhs); fputs(").x))", f);
        }
        return;
    }

    int dim = (e->type.kind == TY_VEC2) ? 2 : ((e->type.kind == TY_VEC3) ? 3 : 4);
    const char *vfn = NULL;
    bool lvec = (lt->kind == TY_VEC2 || lt->kind == TY_VEC3 || lt->kind == TY_VEC4 || lt->kind == TY_COLOR);
    bool rvec = (rt->kind == TY_VEC2 || rt->kind == TY_VEC3 || rt->kind == TY_VEC4 || rt->kind == TY_COLOR);

    if (lvec && rvec) {
        const char *opn = (op == TK_PLUS) ? "add" : ((op == TK_MINUS) ? "sub" : "mul");
        fprintf(f, "vl_vec%d_%s(", dim, opn);
        emit_c_expr(f, prog, e->u.binary.lhs);
        fputs(", ", f);
        emit_c_expr(f, prog, e->u.binary.rhs);
        fputc(')', f);
    } else if (lvec && !rvec) {
        vfn = "scale";
        fprintf(f, "vl_vec%d_%s(", dim, vfn);
        emit_c_expr(f, prog, e->u.binary.lhs);
        fputs(op == TK_SLASH ? ", 1.0f / (float)(" : ", (float)(", f);
        emit_c_expr(f, prog, e->u.binary.rhs);
        fputs("))", f);
    } else {
        fprintf(f, "vl_vec%d_scale(", dim);
        emit_c_expr(f, prog, e->u.binary.rhs);
        fputs(", (float)(", f);
        emit_c_expr(f, prog, e->u.binary.lhs);
        fputs("))", f);
    }
}

static void emit_c_expr(FILE *f, const VlProgram *prog, const VlExpr *e) {
    if (!e) return;
    switch (e->kind) {
        case EX_INT:
            fprintf(f, "%lld", (long long)e->u.i_val);
            return;
        case EX_FLOAT:
            fprintf(f, "%.7ff", (float)e->u.f_val);
            return;
        case EX_BOOL:
            fputs(e->u.b_val ? "true" : "false", f);
            return;
        case EX_STRING:
            fputs("vl_str_from(", f);
            emit_c_esc_str(f, e->u.s_val);
            fputc(')', f);
            return;
        case EX_COLOR:
            fprintf(f, "vl_color_hex(0x%08Xu)", e->u.color_rgba);
            return;
        case EX_IDENT:
            if (e->u.ident.resolved_kind == 0) fprintf(f, "v_%s", e->u.ident.name);
            else if (e->u.ident.resolved_kind == 1) fprintf(f, "g_st.%s", e->u.ident.name);
            else if (e->u.ident.resolved_kind == 3) fprintf(f, "VL_MESH_%s", e->u.ident.name);
            else fprintf(f, "%s", e->u.ident.name);
            return;
        case EX_UNARY:
            if (e->u.unary.op == TK_BANG) {
                fputs("(!(", f); emit_c_expr(f, prog, e->u.unary.rhs); fputs("))", f);
            } else if (e->type.kind == TY_VEC2 || e->type.kind == TY_VEC3 || e->type.kind == TY_VEC4 || e->type.kind == TY_COLOR) {
                int dim = (e->type.kind == TY_VEC2) ? 2 : ((e->type.kind == TY_VEC3) ? 3 : 4);
                fprintf(f, "vl_vec%d_scale(", dim);
                emit_c_expr(f, prog, e->u.unary.rhs);
                fputs(", -1.0f)", f);
            } else {
                fputs("(-(", f); emit_c_expr(f, prog, e->u.unary.rhs); fputs("))", f);
            }
            return;
        case EX_BINARY: {
            const VlType *lt = &e->u.binary.lhs->type;
            const VlType *rt = &e->u.binary.rhs->type;
            VlTokKind op = e->u.binary.op;
            if (lt->kind == TY_STRING && rt->kind == TY_STRING) {
                if (op == TK_PLUS) {
                    fputs("vl_str_concat(", f); emit_c_expr(f, prog, e->u.binary.lhs);
                    fputs(", ", f); emit_c_expr(f, prog, e->u.binary.rhs); fputc(')', f);
                } else {
                    fputs(op == TK_NEQ ? "(!vl_str_eq(" : "vl_str_eq(", f);
                    emit_c_expr(f, prog, e->u.binary.lhs);
                    fputs(", ", f); emit_c_expr(f, prog, e->u.binary.rhs);
                    fputs(op == TK_NEQ ? "))" : ")", f);
                }
                return;
            }
            if (lt->kind == TY_VEC2 || lt->kind == TY_VEC3 || lt->kind == TY_VEC4 || lt->kind == TY_COLOR ||
                rt->kind == TY_VEC2 || rt->kind == TY_VEC3 || rt->kind == TY_VEC4 || rt->kind == TY_COLOR) {
                emit_vec_binop(f, prog, e);
                return;
            }
            const char *ops = "+";
            switch (op) {
                case TK_PLUS: ops = "+"; break;
                case TK_MINUS: ops = "-"; break;
                case TK_STAR: ops = "*"; break;
                case TK_SLASH: ops = "/"; break;
                case TK_PERCENT: ops = "%"; break;
                case TK_EQEQ: ops = "=="; break;
                case TK_NEQ: ops = "!="; break;
                case TK_LT: ops = "<"; break;
                case TK_LE: ops = "<="; break;
                case TK_GT: ops = ">"; break;
                case TK_GE: ops = ">="; break;
                case TK_ANDAND: ops = "&&"; break;
                case TK_OROR: ops = "||"; break;
                default: break;
            }
            fputc('(', f);
            emit_c_expr(f, prog, e->u.binary.lhs);
            fprintf(f, " %s ", ops);
            emit_c_expr(f, prog, e->u.binary.rhs);
            fputc(')', f);
            return;
        }
        case EX_TERNARY:
            fputc('(', f);
            emit_c_expr(f, prog, e->u.ternary.cond);
            fputs(" ? ", f);
            emit_c_expr(f, prog, e->u.ternary.then_e);
            fputs(" : ", f);
            emit_c_expr(f, prog, e->u.ternary.else_e);
            fputc(')', f);
            return;
        case EX_CALL: {
            const char *fn = e->u.call.callee;
            bool ptr_str = false;
            if (e->u.call.builtin_id >= 0) {
                if (strcmp(fn, "fmt") == 0) {
                    emit_fmt_call(f, prog, e);
                    return;
                }
                if ((strcmp(fn, "str_len") == 0 || strcmp(fn, "str_byte") == 0) &&
                    e->u.call.arg_count >= 1 &&
                    e->u.call.args[0]->is_lvalue && e->u.call.args[0]->type.kind == TY_STRING) {
                    fprintf(f, "vl_%s_p", fn);
                    ptr_str = true;
                } else if ((strcmp(fn, "str_eq") == 0 || strcmp(fn, "str_levenshtein") == 0) &&
                           e->u.call.arg_count == 2 &&
                           e->u.call.args[0]->is_lvalue && e->u.call.args[0]->type.kind == TY_STRING &&
                           e->u.call.args[1]->is_lvalue && e->u.call.args[1]->type.kind == TY_STRING) {
                    fprintf(f, "vl_%s_p", fn);
                    ptr_str = true;
                } else if (strcmp(fn, "vec2") == 0) fputs("vl_vec2_make", f);
                else if (strcmp(fn, "vec3") == 0) fputs("vl_vec3_make", f);
                else if (strcmp(fn, "vec4") == 0) fputs("vl_vec4_make", f);
                else if (strcmp(fn, "abs") == 0) fputs(e->type.kind == TY_INT ? "vl_iabs" : "vl_abs", f);
                else if (strcmp(fn, "min") == 0) fputs(e->type.kind == TY_INT ? "vl_imin" : "vl_min", f);
                else if (strcmp(fn, "min3") == 0) fputs("vl_imin3", f);
                else if (strcmp(fn, "max") == 0) fputs(e->type.kind == TY_INT ? "vl_imax" : "vl_max", f);
                else if (strcmp(fn, "clamp") == 0) fputs(e->type.kind == TY_INT ? "vl_iclamp" : "vl_clamp", f);
                else if (strcmp(fn, "lerp") == 0) {
                    if (e->type.kind == TY_VEC2) fputs("vl_vec2_lerp", f);
                    else if (e->type.kind == TY_VEC3) fputs("vl_vec3_lerp", f);
                    else if (e->type.kind == TY_VEC4 || e->type.kind == TY_COLOR) fputs("vl_vec4_lerp", f);
                    else fputs("vl_lerp", f);
                } else if (strcmp(fn, "dot") == 0 && e->u.call.arg_count >= 1) {
                    fputs(e->u.call.args[0]->type.kind == TY_VEC2 ? "vl_vec2_dot" : "vl_vec3_dot", f);
                } else if (strcmp(fn, "cross") == 0) fputs("vl_vec3_cross", f);
                else if (strcmp(fn, "length") == 0 && e->u.call.arg_count >= 1) {
                    fputs(e->u.call.args[0]->type.kind == TY_VEC2 ? "vl_vec2_len" : "vl_vec3_len", f);
                } else if (strcmp(fn, "normalize") == 0 && e->u.call.arg_count >= 1) {
                    fputs(e->u.call.args[0]->type.kind == TY_VEC2 ? "vl_vec2_norm" : "vl_vec3_norm", f);
                } else {
                    fprintf(f, "vl_%s", fn);
                }
            } else {
                fprintf(f, "vlfn_%s", fn);
            }
            fputc('(', f);
            for (int i = 0; i < e->u.call.arg_count; i++) {
                if (i > 0) fputs(", ", f);
                if (ptr_str && e->u.call.args[i]->type.kind == TY_STRING) {
                    fputs("&(", f);
                    emit_c_expr(f, prog, e->u.call.args[i]);
                    fputc(')', f);
                } else {
                    emit_c_expr(f, prog, e->u.call.args[i]);
                }
            }
            fputc(')', f);
            return;
        }
        case EX_INDEX:
            emit_c_expr(f, prog, e->u.index.base);
            fputc('[', f);
            if (e->u.index.base->type.kind == TY_ARRAY && e->u.index.base->type.array_len > 0 &&
                !expr_proven_in_range(e->u.index.index, e->u.index.base->type.array_len)) {
                fprintf(f, "vl_idx((int)(");
                emit_c_expr(f, prog, e->u.index.index);
                fprintf(f, "), %d)", e->u.index.base->type.array_len);
            } else {
                emit_c_expr(f, prog, e->u.index.index);
            }
            fputc(']', f);
            return;
        case EX_MEMBER:
            if (e->u.member.is_enum_access) {
                fprintf(f, "VlEnum_%s_%s", prog->enums[e->u.member.enum_idx].name, e->u.member.member);
                return;
            }
            emit_c_expr(f, prog, e->u.member.base);
            fputc('.', f);
            if (e->u.member.base->type.kind == TY_VEC4 || e->u.member.base->type.kind == TY_COLOR) {
                const char *m = e->u.member.member;
                if (strcmp(m, "r") == 0) fputc('x', f);
                else if (strcmp(m, "g") == 0) fputc('y', f);
                else if (strcmp(m, "b") == 0) fputc('z', f);
                else if (strcmp(m, "a") == 0) fputc('w', f);
                else fputs(m, f);
            } else {
                fputs(e->u.member.member, f);
            }
            return;
        case EX_STRUCT_LIT:
            fprintf(f, "(VlStruct_%s){", e->u.struct_lit.struct_name);
            if (e->u.struct_lit.init_count == 0) {
                fputs("0", f);
            } else {
                for (int i = 0; i < e->u.struct_lit.init_count; i++) {
                    if (i > 0) fputs(", ", f);
                    fprintf(f, ".%s = ", e->u.struct_lit.inits[i].field);
                    emit_c_expr(f, prog, e->u.struct_lit.inits[i].value);
                }
            }
            fputc('}', f);
            return;
    }
}

static void indent(FILE *f, int d) {
    for (int i = 0; i < d; i++) fputs("    ", f);
}

static void emit_c_stmt(FILE *f, const VlProgram *prog, const VlStmt *st, int d) {
    if (!st) return;
    switch (st->kind) {
        case ST_BLOCK: {
            int saved_rng = g_loop_range_depth;
            indent(f, d); fputs("{\n", f);
            for (int i = 0; i < st->u.block.count; i++) emit_c_stmt(f, prog, st->u.block.items[i], d + 1);
            indent(f, d); fputs("}\n", f);
            g_loop_range_depth = saved_rng;
            return;
        }
        case ST_LET: {
            char vn[160];
            snprintf(vn, sizeof(vn), "v_%s", st->u.let_s.name);
            indent(f, d);
            emit_c_var_decl(f, &st->u.let_s.resolved_type, vn);
            if (st->u.let_s.init) {
                fputs(" = ", f);
                emit_c_expr(f, prog, st->u.let_s.init);
                fputs(";\n", f);
            } else {
                fputs(" = {0};\n", f);
            }
            fprintf(f, "%*s(void)%s;\n", d * 4, "", vn);
            push_loop_range(st->u.let_s.name, 0, -1);
            return;
        }
        case ST_ASSIGN: {
            const VlType *tt = &st->u.assign.target->type;
            indent(f, d);
            if (st->u.assign.op != TK_EQ &&
                (tt->kind == TY_VEC2 || tt->kind == TY_VEC3 || tt->kind == TY_VEC4 || tt->kind == TY_COLOR)) {
                int dim = (tt->kind == TY_VEC2) ? 2 : ((tt->kind == TY_VEC3) ? 3 : 4);
                bool rvec = (st->u.assign.value->type.kind == tt->kind ||
                             ((tt->kind == TY_VEC4 || tt->kind == TY_COLOR) &&
                              (st->u.assign.value->type.kind == TY_VEC4 || st->u.assign.value->type.kind == TY_COLOR)));
                emit_c_expr(f, prog, st->u.assign.target);
                fputs(" = ", f);
                if (rvec) {
                    const char *opn = (st->u.assign.op == TK_PLUSEQ) ? "add" : ((st->u.assign.op == TK_MINUSEQ) ? "sub" : "mul");
                    fprintf(f, "vl_vec%d_%s(", dim, opn);
                    emit_c_expr(f, prog, st->u.assign.target);
                    fputs(", ", f);
                    emit_c_expr(f, prog, st->u.assign.value);
                    fputs(");\n", f);
                } else {
                    fprintf(f, "vl_vec%d_scale(", dim);
                    emit_c_expr(f, prog, st->u.assign.target);
                    fputs(st->u.assign.op == TK_SLASHEQ ? ", 1.0f / (float)(" : ", (float)(", f);
                    emit_c_expr(f, prog, st->u.assign.value);
                    fputs("));\n", f);
                }
                return;
            }
            const char *ops = "=";
            if (st->u.assign.op == TK_PLUSEQ) ops = "+=";
            else if (st->u.assign.op == TK_MINUSEQ) ops = "-=";
            else if (st->u.assign.op == TK_STAREQ) ops = "*=";
            else if (st->u.assign.op == TK_SLASHEQ) ops = "/=";
            emit_c_expr(f, prog, st->u.assign.target);
            fprintf(f, " %s ", ops);
            emit_c_expr(f, prog, st->u.assign.value);
            fputs(";\n", f);
            return;
        }
        case ST_EXPR:
            indent(f, d);
            emit_c_expr(f, prog, st->u.expr_s.expr);
            fputs(";\n", f);
            return;
        case ST_IF:
            indent(f, d);
            fputs("if (", f);
            emit_c_cond(f, prog, st->u.if_s.cond);
            fputs(")\n", f);
            emit_c_stmt(f, prog, st->u.if_s.then_b, d);
            if (st->u.if_s.else_b) {
                indent(f, d);
                fputs("else\n", f);
                emit_c_stmt(f, prog, st->u.if_s.else_b, d);
            }
            return;
        case ST_WHILE:
            indent(f, d);
            fputs("while (", f);
            emit_c_cond(f, prog, st->u.while_s.cond);
            fputs(")\n", f);
            emit_c_stmt(f, prog, st->u.while_s.body, d);
            return;
        case ST_FOR_RANGE: {
            int saved_rng = g_loop_range_depth;
            indent(f, d);
            fprintf(f, "for (int v_%s = ", st->u.for_s.var_name);
            emit_c_expr(f, prog, st->u.for_s.start_e);
            fprintf(f, ", _end_%d = ", st->line);
            emit_c_expr(f, prog, st->u.for_s.end_e);
            fprintf(f, "; v_%s < _end_%d; v_%s++)\n", st->u.for_s.var_name, st->line, st->u.for_s.var_name);
            if (st->u.for_s.start_e->kind == EX_INT && st->u.for_s.end_e->kind == EX_INT &&
                st->u.for_s.start_e->u.i_val >= 0 && st->u.for_s.end_e->u.i_val >= st->u.for_s.start_e->u.i_val) {
                push_loop_range(st->u.for_s.var_name, st->u.for_s.start_e->u.i_val, st->u.for_s.end_e->u.i_val);
            } else {
                push_loop_range(st->u.for_s.var_name, 0, -1);
            }
            emit_c_stmt(f, prog, st->u.for_s.body, d);
            g_loop_range_depth = saved_rng;
            return;
        }
        case ST_BREAK:
            indent(f, d); fputs("break;\n", f); return;
        case ST_CONTINUE:
            indent(f, d); fputs("continue;\n", f); return;
        case ST_RETURN:
            indent(f, d);
            if (st->u.ret_s.value) {
                fputs("return ", f);
                emit_c_expr(f, prog, st->u.ret_s.value);
                fputs(";\n", f);
            } else {
                fputs("return;\n", f);
            }
            return;
    }
}

static const char *UI_KIND_ENUM[] = {
    "VL_UI_COLUMN", "VL_UI_ROW", "VL_UI_STACK", "VL_UI_BOX", "VL_UI_CARD", "VL_UI_SCROLL", "VL_UI_SPACER",
    "VL_UI_TEXT", "VL_UI_BUTTON", "VL_UI_INPUT", "VL_UI_TOGGLE", "VL_UI_SLIDER", "VL_UI_PROGRESS", "VL_UI_BADGE",
    "VL_UI_CANVAS", "VL_UI_VIEWPORT3D"
};

static bool is_container_ui(int kind) {
    return kind <= 5; /* column..scroll */
}

static const char *align_enum_c(const char *s) {
    if (strcmp(s, "center") == 0) return "VL_ALIGN_CENTER";
    if (strcmp(s, "end") == 0) return "VL_ALIGN_END";
    if (strcmp(s, "stretch") == 0) return "VL_ALIGN_STRETCH";
    return "VL_ALIGN_START";
}

static const char *justify_enum_c(const char *s) {
    if (strcmp(s, "center") == 0) return "VL_JUSTIFY_CENTER";
    if (strcmp(s, "end") == 0) return "VL_JUSTIFY_END";
    if (strcmp(s, "between") == 0) return "VL_JUSTIFY_BETWEEN";
    return "VL_JUSTIFY_START";
}

static void emit_ui_nodes_c(FILE *f, const VlProgram *prog, VlUiNodeAst *const *nodes, int count, int d, int *uid_seq) {
    for (int i = 0; i < count; i++) {
        const VlUiNodeAst *n = nodes[i];
        if (n->kind == UIAST_IF) {
            indent(f, d); fputs("if (", f);
            emit_c_cond(f, prog, n->u.if_n.cond);
            fputs(") {\n", f);
            emit_ui_nodes_c(f, prog, n->u.if_n.then_nodes, n->u.if_n.then_count, d + 1, uid_seq);
            indent(f, d); fputs("}", f);
            if (n->u.if_n.else_count > 0) {
                fputs(" else {\n", f);
                emit_ui_nodes_c(f, prog, n->u.if_n.else_nodes, n->u.if_n.else_count, d + 1, uid_seq);
                indent(f, d); fputs("}\n", f);
            } else {
                fputc('\n', f);
            }
        } else if (n->kind == UIAST_FOR) {
            indent(f, d);
            fprintf(f, "for (int v_%s = ", n->u.for_n.var_name);
            emit_c_expr(f, prog, n->u.for_n.start_e);
            fprintf(f, ", _uend_%d = ", *uid_seq);
            emit_c_expr(f, prog, n->u.for_n.end_e);
            fprintf(f, "; v_%s < _uend_%d; v_%s++) {\n", n->u.for_n.var_name, *uid_seq, n->u.for_n.var_name);
            (*uid_seq)++;
            emit_ui_nodes_c(f, prog, n->u.for_n.body, n->u.for_n.body_count, d + 1, uid_seq);
            indent(f, d); fputs("}\n", f);
        } else {
            int wk = n->u.widget.ui_kind_id;
            bool is_cont = is_container_ui(wk);
            int cur_id = (*uid_seq)++;
            indent(f, d);
            fprintf(f, "{\n");
            indent(f, d + 1);
            fprintf(f, "VlUiNode *nd = %s(ui, %s);\n", is_cont ? "vl_ui_begin" : "vl_ui_leaf", UI_KIND_ENUM[wk]);
            indent(f, d + 1);
            fprintf(f, "nd->widget_uid = %d;\n", cur_id);

            if (n->u.widget.pos_arg) {
                indent(f, d + 1);
                if (wk == 9) { /* input */
                    fputs("nd->placeholder = ", f);
                    emit_c_expr(f, prog, n->u.widget.pos_arg);
                    fputs(";\n", f);
                } else if (wk == 11 || wk == 12) { /* slider / progress */
                    fputs("nd->value_f = (float)(", f);
                    emit_c_expr(f, prog, n->u.widget.pos_arg);
                    fputs(");\n", f);
                } else {
                    fputs("nd->text = ", f);
                    emit_c_expr(f, prog, n->u.widget.pos_arg);
                    fputs(";\n", f);
                }
            }

            for (int pi = 0; pi < n->u.widget.prop_count; pi++) {
                const VlUiPropAst *pr = &n->u.widget.props[pi];
                const char *k = pr->key;
                if (strcmp(k, "on_click") == 0) {
                    indent(f, d + 1);
                    fprintf(f, "nd->has_action = true; nd->action_id = %d;\n", n->u.widget.action_id);
                    if (n->u.widget.action_arg) {
                        indent(f, d + 1);
                        fputs("nd->action_arg = ", f);
                        emit_c_expr(f, prog, n->u.widget.action_arg);
                        fputs(";\n", f);
                    }
                } else if (strcmp(k, "on_draw") == 0) {
                    indent(f, d + 1);
                    fprintf(f, "nd->action_id = %d;\n", n->u.widget.draw_fn_idx);
                } else if (strcmp(k, "bind") == 0) {
                    if (wk == 9) {
                        indent(f, d + 1); fputs("nd->bind_str = &(", f); emit_c_expr(f, prog, pr->value); fputs("); nd->text = *nd->bind_str;\n", f);
                    } else if (wk == 10) {
                        indent(f, d + 1); fputs("nd->bind_bool = &(", f); emit_c_expr(f, prog, pr->value); fputs("); nd->value_f = (*nd->bind_bool) ? 1.0f : 0.0f;\n", f);
                    } else {
                        indent(f, d + 1); fputs("nd->bind_float = &(", f); emit_c_expr(f, prog, pr->value); fputs("); nd->value_f = *nd->bind_float;\n", f);
                    }
                } else if (strcmp(k, "padding") == 0 || strcmp(k, "gap") == 0 || strcmp(k, "width") == 0 ||
                           strcmp(k, "height") == 0 || strcmp(k, "flex") == 0 || strcmp(k, "radius") == 0) {
                    indent(f, d + 1); fprintf(f, "nd->%s = (float)(", k); emit_c_expr(f, prog, pr->value); fputs(");\n", f);
                } else if (strcmp(k, "size") == 0) {
                    indent(f, d + 1); fputs("nd->font_size = (float)(", f); emit_c_expr(f, prog, pr->value); fputs(");\n", f);
                } else if (strcmp(k, "bold") == 0) {
                    indent(f, d + 1); fputs("nd->bold = ", f); emit_c_expr(f, prog, pr->value); fputs(";\n", f);
                } else if (strcmp(k, "bg") == 0) {
                    indent(f, d + 1); fputs("nd->has_bg = true; nd->bg = ", f); emit_c_expr(f, prog, pr->value); fputs(";\n", f);
                } else if (strcmp(k, "color") == 0) {
                    indent(f, d + 1); fputs("nd->has_color = true; nd->color = ", f); emit_c_expr(f, prog, pr->value); fputs(";\n", f);
                } else if (strcmp(k, "min") == 0) {
                    indent(f, d + 1); fputs("nd->min_val = (float)(", f); emit_c_expr(f, prog, pr->value); fputs(");\n", f);
                } else if (strcmp(k, "max") == 0) {
                    indent(f, d + 1); fputs("nd->max_val = (float)(", f); emit_c_expr(f, prog, pr->value); fputs(");\n", f);
                } else if (strcmp(k, "value") == 0) {
                    indent(f, d + 1); fputs("nd->value_f = (float)(", f); emit_c_expr(f, prog, pr->value); fputs(");\n", f);
                } else if (strcmp(k, "text") == 0) {
                    indent(f, d + 1); fputs("nd->text = ", f); emit_c_expr(f, prog, pr->value); fputs(";\n", f);
                } else if (strcmp(k, "placeholder") == 0) {
                    indent(f, d + 1); fputs("nd->placeholder = ", f); emit_c_expr(f, prog, pr->value); fputs(";\n", f);
                } else if (strcmp(k, "tooltip") == 0) {
                    indent(f, d + 1); fputs("nd->tooltip = ", f); emit_c_expr(f, prog, pr->value); fputs(";\n", f);
                } else if (strcmp(k, "align") == 0) {
                    const char *av = (pr->value->kind == EX_IDENT) ? pr->value->u.ident.name :
                                     ((pr->value->kind == EX_STRING) ? pr->value->u.s_val : "start");
                    indent(f, d + 1); fprintf(f, "nd->align = %s;\n", align_enum_c(av));
                } else if (strcmp(k, "justify") == 0) {
                    const char *jv = (pr->value->kind == EX_IDENT) ? pr->value->u.ident.name :
                                     ((pr->value->kind == EX_STRING) ? pr->value->u.s_val : "start");
                    indent(f, d + 1); fprintf(f, "nd->justify = %s;\n", justify_enum_c(jv));
                }
            }

            if (is_cont) {
                emit_ui_nodes_c(f, prog, n->u.widget.children, n->u.widget.child_count, d + 1, uid_seq);
                indent(f, d + 1); fputs("vl_ui_end(ui);\n", f);
            }
            indent(f, d); fputs("}\n", f);
        }
    }
}

bool vl_codegen_c(const VlProgram *prog, const char *out_h_path) {
    g_loop_range_depth = 0;
    FILE *f = fopen(out_h_path, "wb");
    if (!f) {
        fprintf(stderr, "veloc: cannot write '%s'\n", out_h_path);
        return false;
    }

    fputs("/* AUTO-GENERATED BY veloc 1.0 from ", f);
    emit_c_safe_comment(f, prog->src_path);
    fputs(" — DO NOT EDIT */\n", f);
    fprintf(f, "#ifndef VL_USER_APP_H\n#define VL_USER_APP_H\n\n");
    fprintf(f, "#include \"vl_core.h\"\n\n");

    fprintf(f, "#define VL_APP_NAME "); emit_c_esc_str(f, prog->name); fputc('\n', f);
    fprintf(f, "#define VL_APP_ID "); emit_c_esc_str(f, prog->id); fputc('\n', f);
    fprintf(f, "#define VL_APP_VERSION "); emit_c_esc_str(f, prog->version); fputc('\n', f);
    fprintf(f, "#define VL_APP_W %d\n", prog->width);
    fprintf(f, "#define VL_APP_H %d\n", prog->height);
    fprintf(f, "#define VL_APP_TARGET_FPS %d\n", prog->target_fps);
    fprintf(f, "#define VL_APP_ASSETS_DIR "); emit_c_esc_str(f, prog->assets_dir); fputc('\n', f);
    fprintf(f, "#define VL_APP_DARK %d\n", prog->dark ? 1 : 0);
    fprintf(f, "#define VL_APP_HAS_3D %d\n", prog->uses_3d ? 1 : 0);
    fprintf(f, "#define VL_APP_HAS_UI %d\n\n", prog->uses_ui ? 1 : 0);

    /* Meshes */
    fprintf(f, "#define VL_MESH_COUNT %d\n", prog->mesh_count);
    for (int i = 0; i < prog->mesh_count; i++) {
        fprintf(f, "#define VL_MESH_%s %d\n", prog->meshes[i].name, i);
    }
    for (int i = 0; i < prog->mesh_count; ++i) {
        const VlMeshDecl *m = &prog->meshes[i];
        if (!m->vertices) continue;
        fprintf(f, "static const float vl_vertices_%d[] = {\n", i);
        for (size_t v = 0; v < m->vertex_count * 8; ++v)
            fprintf(f, "%.9g,%s", m->vertices[v], v % 8 == 7 ? "\n" : "");
        fprintf(f, "};\nstatic const uint32_t vl_indices_%d[] = {\n", i);
        for (size_t j = 0; j < m->index_count; ++j)
            fprintf(f, "%u,%s", m->indices[j], j % 24 == 23 ? "\n" : "");
        fputs("};\n", f);
    }
    fprintf(f, "static const VlMeshSpec VL_MESH_SPECS[%d] = {\n", prog->mesh_count > 0 ? prog->mesh_count : 1);
    if (prog->mesh_count == 0) {
        fprintf(f, "    { \"_none\", VL_MESH_CUBE, \"\", NULL, NULL, 0, 0 }\n");
    } else {
        for (int i = 0; i < prog->mesh_count; i++) {
            const VlMeshDecl *m = &prog->meshes[i];
            const char *kind = "VL_MESH_CUBE";
            const char *glb = "";
            if (strcmp(m->kind, "primitive") == 0) {
                if (strcmp(m->arg, "sphere") == 0) kind = "VL_MESH_SPHERE";
                else if (strcmp(m->arg, "plane") == 0) kind = "VL_MESH_PLANE";
                else if (strcmp(m->arg, "cylinder") == 0) kind = "VL_MESH_CYLINDER";
            } else {
                kind = "VL_MESH_GLB";
                glb = m->arg;
            }
            fputs("    { ", f); emit_c_esc_str(f, m->name); fprintf(f, ", %s, ", kind);
            emit_c_esc_str(f, glb);
            if (m->vertices)
                fprintf(f, ", vl_vertices_%d, vl_indices_%d, %zu, %zu", i, i, m->vertex_count, m->index_count);
            else fputs(", NULL, NULL, 0, 0", f);
            fprintf(f, " }%s\n", i + 1 < prog->mesh_count ? "," : "");
        }
    }
    fprintf(f, "};\n\n");

    /* Enums */
    for (int i = 0; i < prog->enum_count; i++) {
        const VlEnumDecl *ed = &prog->enums[i];
        fprintf(f, "typedef enum {\n");
        for (int vi = 0; vi < ed->variant_count; vi++) {
            fprintf(f, "    VlEnum_%s_%s = %d%s\n", ed->name, ed->variants[vi], vi, vi + 1 < ed->variant_count ? "," : "");
        }
        fprintf(f, "} VlEnum_%s;\n\n", ed->name);
    }

    /* Structs */
    for (int i = 0; i < prog->struct_count; i++) {
        const VlStructDecl *sd = &prog->structs[i];
        fprintf(f, "typedef struct {\n");
        if (sd->field_count == 0) {
            fprintf(f, "    int _dummy;\n");
        } else {
            for (int fi = 0; fi < sd->field_count; fi++) {
                fputs("    ", f);
                emit_c_var_decl(f, &sd->fields[fi].type, sd->fields[fi].name);
                fputs(";\n", f);
            }
        }
        fprintf(f, "} VlStruct_%s;\n\n", sd->name);
    }

    /* State struct */
    fprintf(f, "typedef struct {\n");
    if (prog->state_count == 0) {
        fprintf(f, "    int _dummy;\n");
    } else {
        for (int i = 0; i < prog->state_count; i++) {
            fputs("    ", f);
            emit_c_var_decl(f, &prog->states[i].type, prog->states[i].name);
            fputs(";\n", f);
        }
    }
    fprintf(f, "} VlAppState;\n\nstatic VlAppState g_st = {0};\n\n");

    /* Forward declarations of user functions */
    for (int i = 0; i < prog->func_count; i++) {
        const VlFuncDecl *fn = &prog->funcs[i];
        fputs("static inline ", f);
        emit_c_type_base(f, &fn->ret_type);
        fprintf(f, " vlfn_%s(", fn->name);
        if (fn->param_count == 0) fputs("void", f);
        for (int pi = 0; pi < fn->param_count; pi++) {
            if (pi > 0) fputs(", ", f);
            char pn[160];
            snprintf(pn, sizeof(pn), "v_%s", fn->params[pi].name);
            emit_c_var_decl(f, &fn->params[pi].type, pn);
        }
        fputs(");\n", f);
    }
    fputc('\n', f);

    /* User function definitions */
    for (int i = 0; i < prog->func_count; i++) {
        const VlFuncDecl *fn = &prog->funcs[i];
        fputs("static inline ", f);
        emit_c_type_base(f, &fn->ret_type);
        fprintf(f, " vlfn_%s(", fn->name);
        if (fn->param_count == 0) fputs("void", f);
        for (int pi = 0; pi < fn->param_count; pi++) {
            if (pi > 0) fputs(", ", f);
            char pn[160];
            snprintf(pn, sizeof(pn), "v_%s", fn->params[pi].name);
            emit_c_var_decl(f, &fn->params[pi].type, pn);
        }
        fputs(") {\n", f);
        for (int pi = 0; pi < fn->param_count; pi++) {
            fprintf(f, "    (void)v_%s;\n", fn->params[pi].name);
        }
        emit_c_stmt(f, prog, fn->body, 1);
        fputs("}\n\n", f);
    }

    /* Reset state initializer */
    fprintf(f, "static inline void vl_app_reset_state(void) {\n");
    fprintf(f, "    memset(&g_st, 0, sizeof(g_st));\n");
    for (int i = 0; i < prog->state_count; i++) {
        if (prog->states[i].init) {
            fprintf(f, "    g_st.%s = ", prog->states[i].name);
            emit_c_expr(f, prog, prog->states[i].init);
            fputs(";\n", f);
        }
    }
    fputs("}\n\n", f);

    /* Lifecycle hooks */
    const VlFuncDecl *h_init = NULL, *h_upd = NULL, *h_draw3d = NULL, *h_tap = NULL, *h_drag = NULL, *h_key = NULL, *h_http = NULL;
    for (int i = 0; i < prog->hook_count; i++) {
        const char *hn = prog->hooks[i].hook_name;
        if (strcmp(hn, "init") == 0) h_init = &prog->hooks[i];
        else if (strcmp(hn, "update") == 0) h_upd = &prog->hooks[i];
        else if (strcmp(hn, "draw3d") == 0 || strcmp(hn, "draw") == 0) h_draw3d = &prog->hooks[i];
        else if (strcmp(hn, "tap") == 0) h_tap = &prog->hooks[i];
        else if (strcmp(hn, "drag") == 0) h_drag = &prog->hooks[i];
        else if (strcmp(hn, "key") == 0) h_key = &prog->hooks[i];
        else if (strcmp(hn, "http") == 0) h_http = &prog->hooks[i];
    }

    fprintf(f, "static inline void vl_app_init(void) {\n    vl_app_reset_state();\n");
    if (h_init) emit_c_stmt(f, prog, h_init->body, 1);
    fputs("}\n\n", f);

    fprintf(f, "static inline void vl_app_update(float dt) {\n");
    if (h_upd && h_upd->param_count >= 1) {
        fprintf(f, "    float v_%s = dt;\n    (void)v_%s;\n", h_upd->params[0].name, h_upd->params[0].name);
        emit_c_stmt(f, prog, h_upd->body, 1);
    } else {
        fputs("    (void)dt;\n", f);
        if (h_upd) emit_c_stmt(f, prog, h_upd->body, 1);
    }
    fputs("}\n\n", f);

    fprintf(f, "static inline void vl_app_draw3d(void) {\n");
    if (h_draw3d) emit_c_stmt(f, prog, h_draw3d->body, 1);
    fputs("}\n\n", f);

    fprintf(f, "static inline void vl_app_on_tap(float x, float y) {\n");
    if (h_tap && h_tap->param_count >= 2) {
        fprintf(f, "    float v_%s = x; float v_%s = y; (void)v_%s; (void)v_%s;\n",
                h_tap->params[0].name, h_tap->params[1].name, h_tap->params[0].name, h_tap->params[1].name);
        emit_c_stmt(f, prog, h_tap->body, 1);
    } else {
        fputs("    (void)x; (void)y;\n", f);
        if (h_tap) emit_c_stmt(f, prog, h_tap->body, 1);
    }
    fputs("}\n\n", f);

    fprintf(f, "static inline void vl_app_on_drag(float x, float y, float dx, float dy) {\n");
    if (h_drag && h_drag->param_count >= 4) {
        fprintf(f, "    float v_%s = x; float v_%s = y; float v_%s = dx; float v_%s = dy;\n",
                h_drag->params[0].name, h_drag->params[1].name, h_drag->params[2].name, h_drag->params[3].name);
        fprintf(f, "    (void)v_%s; (void)v_%s; (void)v_%s; (void)v_%s;\n",
                h_drag->params[0].name, h_drag->params[1].name, h_drag->params[2].name, h_drag->params[3].name);
        emit_c_stmt(f, prog, h_drag->body, 1);
    } else {
        fputs("    (void)x; (void)y; (void)dx; (void)dy;\n", f);
        if (h_drag) emit_c_stmt(f, prog, h_drag->body, 1);
    }
    fputs("}\n\n", f);

    fprintf(f, "static inline void vl_app_on_key(int code, bool down) {\n");
    if (h_key && h_key->param_count >= 2) {
        fprintf(f, "    int v_%s = code; bool v_%s = down; (void)v_%s; (void)v_%s;\n",
                h_key->params[0].name, h_key->params[1].name, h_key->params[0].name, h_key->params[1].name);
        emit_c_stmt(f, prog, h_key->body, 1);
    } else {
        fputs("    (void)code; (void)down;\n", f);
        if (h_key) emit_c_stmt(f, prog, h_key->body, 1);
    }
    fputs("}\n\n", f);

    fprintf(f, "static inline void vl_app_on_http(int id, int status, vl_str body) {\n");
    if (h_http && h_http->param_count >= 3) {
        fprintf(f, "    int v_%s = id; int v_%s = status; vl_str v_%s = body; (void)v_%s; (void)v_%s; (void)v_%s;\n",
                h_http->params[0].name, h_http->params[1].name, h_http->params[2].name,
                h_http->params[0].name, h_http->params[1].name, h_http->params[2].name);
        emit_c_stmt(f, prog, h_http->body, 1);
    } else {
        fputs("    (void)id; (void)status; (void)body;\n", f);
        if (h_http) emit_c_stmt(f, prog, h_http->body, 1);
    }
    fputs("}\n\n", f);

    /* Action dispatcher for UI */
    fprintf(f, "static inline void vl_app_dispatch_action(int action_id, int arg0) {\n");
    fprintf(f, "    (void)action_id; (void)arg0;\n");
    fprintf(f, "    switch (action_id) {\n");
    for (int i = 0; i < prog->action_count; i++) {
        const VlUiActionEntry *a = &prog->actions[i];
        if (a->has_arg) fprintf(f, "        case %d: vlfn_%s(arg0); break;\n", a->action_id, a->fn_name);
        else fprintf(f, "        case %d: vlfn_%s(); break;\n", a->action_id, a->fn_name);
    }
    fprintf(f, "        default: break;\n    }\n}\n\n");

    /* Canvas custom draw dispatcher */
    fprintf(f, "static inline void vl_app_draw_canvas(int fn_idx, float w, float h) {\n");
    fprintf(f, "    (void)fn_idx; (void)w; (void)h;\n");
    fprintf(f, "    switch (fn_idx) {\n");
    for (int i = 0; i < prog->func_count; i++) {
        if (prog->funcs[i].ret_type.kind == TY_VOID) {
            if (prog->funcs[i].param_count == 2 &&
                prog->funcs[i].params[0].type.kind == TY_FLOAT &&
                prog->funcs[i].params[1].type.kind == TY_FLOAT) {
                fprintf(f, "        case %d: vlfn_%s(w, h); break;\n", i, prog->funcs[i].name);
            } else if (prog->funcs[i].param_count == 0) {
                fprintf(f, "        case %d: vlfn_%s(); break;\n", i, prog->funcs[i].name);
            }
        }
    }
    fprintf(f, "        default: break;\n    }\n}\n\n");

    /* Declarative UI tree builder */
    fprintf(f, "static inline void vl_app_build_ui(VlUiCtx *ui) {\n");
    fprintf(f, "    vl_ui_reset(ui, vl_screen_width(), vl_screen_height());\n");
    if (prog->ui_root_count > 0) {
        int uid_seq = 1;
        emit_ui_nodes_c(f, prog, prog->ui_roots, prog->ui_root_count, 1, &uid_seq);
    } else {
        fprintf(f, "    (void)ui;\n");
    }
    fprintf(f, "}\n\n");

    fprintf(f, "#endif /* VL_USER_APP_H */\n");
    fclose(f);
    return true;
}
