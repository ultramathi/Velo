/*
 * velo_codegen_js.c — Velo 1.0 -> Standalone Zero-Dependency HTML5 / WebGL2 / WebAudio Compiler
 */
#include "velo_ast.h"

static void emit_js_esc_str(FILE *f, const char *s) {
    fputc('"', f);
    for (const unsigned char *p = (const unsigned char *)s; p && *p; p++) {
        unsigned char c = *p;
        if (c == '\\') fputs("\\\\", f);
        else if (c == '"') fputs("\\\"", f);
        else if (c == '\n') fputs("\\n", f);
        else if (c == '\r') fputs("\\r", f);
        else if (c == '\t') fputs("\\t", f);
        else if (c == '<') fputs("\\x3C", f);
        else if (c == '>') fputs("\\x3E", f);
        else if (c == '&') fputs("\\x26", f);
        else if (c < 0x20 || c == 0x7f) fprintf(f, "\\x%02x", (unsigned)c);
        else if (c == 0xE2 && p[1] == 0x80 && (p[2] == 0xA8 || p[2] == 0xA9)) {
            fprintf(f, p[2] == 0xA8 ? "\\u2028" : "\\u2029");
            p += 2;
        } else fputc(c, f);
    }
    fputc('"', f);
}

static void emit_js_html_esc(FILE *f, const char *s) {
    for (const char *p = s; p && *p; p++) {
        if (*p == '<') fputs("&lt;", f);
        else if (*p == '>') fputs("&gt;", f);
        else if (*p == '&') fputs("&amp;", f);
        else if (*p == '"') fputs("&quot;", f);
        else if (*p == '\'') fputs("&#39;", f);
        else fputc(*p, f);
    }
}

static void emit_js_default(FILE *f, const VlProgram *prog, const VlType *ty) {
    switch (ty->kind) {
        case TY_VOID: fputs("undefined", f); break;
        case TY_INT:
        case TY_ENUM: fputs("0", f); break;
        case TY_FLOAT: fputs("0.0", f); break;
        case TY_BOOL: fputs("false", f); break;
        case TY_STRING: fputs("\"\"", f); break;
        case TY_VEC2: fputs("{x:0,y:0}", f); break;
        case TY_VEC3: fputs("{x:0,y:0,z:0}", f); break;
        case TY_VEC4:
        case TY_COLOR: fputs("{x:0,y:0,z:0,w:1}", f); break;
        case TY_STRUCT: {
            const VlStructDecl *sd = &prog->structs[ty->sym_idx];
            fputc('{', f);
            for (int i = 0; i < sd->field_count; i++) {
                if (i > 0) fputc(',', f);
                fprintf(f, "%s:", sd->fields[i].name);
                emit_js_default(f, prog, &sd->fields[i].type);
            }
            fputc('}', f);
            break;
        }
        case TY_ARRAY:
            fprintf(f, "Array.from({length:%d},()=>(", ty->array_len);
            emit_js_default(f, prog, ty->elem);
            fputs("))", f);
            break;
    }
}

static void emit_js_expr(FILE *f, const VlProgram *prog, const VlExpr *e);

static void emit_js_fmt(FILE *f, const VlProgram *prog, const VlExpr *e) {
    const VlExpr *fe = e->u.call.args[0];
    if (fe->kind != EX_STRING) {
        fputs("String(", f); emit_js_expr(f, prog, fe); fputc(')', f);
        return;
    }
    const char *pat = fe->u.s_val;
    int arg_i = 1;
    fputs("_vl_fmt(", f);
    emit_js_esc_str(f, pat);
    while (arg_i < e->u.call.arg_count) {
        fputs(", ", f);
        emit_js_expr(f, prog, e->u.call.args[arg_i++]);
    }
    fputc(')', f);
}

static void emit_js_expr(FILE *f, const VlProgram *prog, const VlExpr *e) {
    if (!e) return;
    switch (e->kind) {
        case EX_INT: fprintf(f, "%lld", (long long)e->u.i_val); return;
        case EX_FLOAT: fprintf(f, "%.7g", e->u.f_val); return;
        case EX_BOOL: fputs(e->u.b_val ? "true" : "false", f); return;
        case EX_STRING: emit_js_esc_str(f, e->u.s_val); return;
        case EX_COLOR: fprintf(f, "_vl_hex(0x%08X)", e->u.color_rgba); return;
        case EX_IDENT:
            if (e->u.ident.resolved_kind == 0) fprintf(f, "v_%s", e->u.ident.name);
            else if (e->u.ident.resolved_kind == 1) fprintf(f, "g_st.%s", e->u.ident.name);
            else if (e->u.ident.resolved_kind == 3) fprintf(f, "%d", e->u.ident.sym_idx);
            else fprintf(f, "%s", e->u.ident.name);
            return;
        case EX_UNARY:
            if (e->u.unary.op == TK_BANG) {
                fputs("(!(", f); emit_js_expr(f, prog, e->u.unary.rhs); fputs("))", f);
            } else if (e->type.kind == TY_VEC2 || e->type.kind == TY_VEC3 || e->type.kind == TY_VEC4 || e->type.kind == TY_COLOR) {
                int dim = (e->type.kind == TY_VEC2) ? 2 : ((e->type.kind == TY_VEC3) ? 3 : 4);
                fprintf(f, "_vl_v%d_scale(", dim); emit_js_expr(f, prog, e->u.unary.rhs); fputs(", -1)", f);
            } else {
                fputs("(-(", f); emit_js_expr(f, prog, e->u.unary.rhs); fputs("))", f);
            }
            return;
        case EX_BINARY: {
            const VlType *lt = &e->u.binary.lhs->type;
            const VlType *rt = &e->u.binary.rhs->type;
            VlTokKind op = e->u.binary.op;
            bool lvec = (lt->kind == TY_VEC2 || lt->kind == TY_VEC3 || lt->kind == TY_VEC4 || lt->kind == TY_COLOR);
            bool rvec = (rt->kind == TY_VEC2 || rt->kind == TY_VEC3 || rt->kind == TY_VEC4 || rt->kind == TY_COLOR);
            if (lvec || rvec) {
                if (op == TK_EQEQ || op == TK_NEQ) {
                    fputs(op == TK_NEQ ? "!(_vl_veq(" : "_vl_veq(", f);
                    emit_js_expr(f, prog, e->u.binary.lhs); fputs(",", f); emit_js_expr(f, prog, e->u.binary.rhs);
                    fputs(op == TK_NEQ ? "))" : ")", f);
                    return;
                }
                int dim = (e->type.kind == TY_VEC2) ? 2 : ((e->type.kind == TY_VEC3) ? 3 : 4);
                if (lvec && rvec) {
                    const char *opn = (op == TK_PLUS) ? "add" : ((op == TK_MINUS) ? "sub" : "mul");
                    fprintf(f, "_vl_v%d_%s(", dim, opn);
                    emit_js_expr(f, prog, e->u.binary.lhs); fputs(",", f); emit_js_expr(f, prog, e->u.binary.rhs); fputc(')', f);
                } else if (lvec) {
                    fprintf(f, "_vl_v%d_scale(", dim);
                    emit_js_expr(f, prog, e->u.binary.lhs);
                    fputs(op == TK_SLASH ? ", 1.0/(" : ", ", f);
                    emit_js_expr(f, prog, e->u.binary.rhs);
                    if (op == TK_SLASH) fputc(')', f);
                    fputc(')', f);
                } else {
                    fprintf(f, "_vl_v%d_scale(", dim);
                    emit_js_expr(f, prog, e->u.binary.rhs); fputs(", ", f);
                    emit_js_expr(f, prog, e->u.binary.lhs); fputc(')', f);
                }
                return;
            }
            const char *ops = "+";
            switch (op) {
                case TK_PLUS: ops = "+"; break;
                case TK_MINUS: ops = "-"; break;
                case TK_STAR: ops = "*"; break;
                case TK_SLASH: ops = "/"; break;
                case TK_PERCENT: ops = "%"; break;
                case TK_EQEQ: ops = "==="; break;
                case TK_NEQ: ops = "!=="; break;
                case TK_LT: ops = "<"; break;
                case TK_LE: ops = "<="; break;
                case TK_GT: ops = ">"; break;
                case TK_GE: ops = ">="; break;
                case TK_ANDAND: ops = "&&"; break;
                case TK_OROR: ops = "||"; break;
                default: break;
            }
            bool int_div = (op == TK_SLASH && lt->kind == TY_INT && rt->kind == TY_INT);
            if (int_div) fputs("Math.trunc(", f);
            fputc('(', f);
            emit_js_expr(f, prog, e->u.binary.lhs);
            fprintf(f, " %s ", ops);
            emit_js_expr(f, prog, e->u.binary.rhs);
            fputc(')', f);
            if (int_div) fputc(')', f);
            return;
        }
        case EX_TERNARY:
            fputc('(', f); emit_js_expr(f, prog, e->u.ternary.cond);
            fputs(" ? ", f); emit_js_expr(f, prog, e->u.ternary.then_e);
            fputs(" : ", f); emit_js_expr(f, prog, e->u.ternary.else_e);
            fputc(')', f);
            return;
        case EX_CALL: {
            const char *fn = e->u.call.callee;
            if (e->u.call.builtin_id >= 0) {
                if (strcmp(fn, "fmt") == 0) { emit_js_fmt(f, prog, e); return; }
                fprintf(f, "vl_%s(", fn);
            } else {
                fprintf(f, "vlfn_%s(", fn);
            }
            for (int i = 0; i < e->u.call.arg_count; i++) {
                if (i > 0) fputs(", ", f);
                const VlExpr *a = e->u.call.args[i];
                if (a->type.kind == TY_STRUCT || a->type.kind == TY_VEC2 || a->type.kind == TY_VEC3 ||
                    a->type.kind == TY_VEC4 || a->type.kind == TY_COLOR) {
                    fputs("_vl_cp(", f); emit_js_expr(f, prog, a); fputc(')', f);
                } else {
                    emit_js_expr(f, prog, a);
                }
            }
            fputc(')', f);
            return;
        }
        case EX_INDEX:
            emit_js_expr(f, prog, e->u.index.base);
            fputc('[', f);
            if (e->u.index.base->type.kind == TY_ARRAY && e->u.index.base->type.array_len > 0) {
                fprintf(f, "_vl_idx("); emit_js_expr(f, prog, e->u.index.index);
                fprintf(f, ", %d)", e->u.index.base->type.array_len);
            } else {
                emit_js_expr(f, prog, e->u.index.index);
            }
            fputc(']', f);
            return;
        case EX_MEMBER:
            if (e->u.member.is_enum_access) {
                fprintf(f, "%d", e->u.member.member_idx);
                return;
            }
            emit_js_expr(f, prog, e->u.member.base);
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
        case EX_STRUCT_LIT: {
            const VlStructDecl *sd = &prog->structs[e->u.struct_lit.struct_idx];
            fputc('{', f);
            for (int fi = 0; fi < sd->field_count; fi++) {
                if (fi > 0) fputs(", ", f);
                fprintf(f, "%s: ", sd->fields[fi].name);
                const VlExpr *found = NULL;
                for (int ii = 0; ii < e->u.struct_lit.init_count; ii++) {
                    if (strcmp(e->u.struct_lit.inits[ii].field, sd->fields[fi].name) == 0) {
                        found = e->u.struct_lit.inits[ii].value; break;
                    }
                }
                if (found) { fputs("_vl_cp(", f); emit_js_expr(f, prog, found); fputc(')', f); }
                else emit_js_default(f, prog, &sd->fields[fi].type);
            }
            fputc('}', f);
            return;
        }
    }
}

static void js_ind(FILE *f, int d) { for (int i = 0; i < d; i++) fputs("  ", f); }

static void emit_js_stmt(FILE *f, const VlProgram *prog, const VlStmt *st, int d) {
    if (!st) return;
    switch (st->kind) {
        case ST_BLOCK:
            js_ind(f, d); fputs("{\n", f);
            for (int i = 0; i < st->u.block.count; i++) emit_js_stmt(f, prog, st->u.block.items[i], d + 1);
            js_ind(f, d); fputs("}\n", f);
            return;
        case ST_LET:
            js_ind(f, d);
            fprintf(f, "let v_%s = ", st->u.let_s.name);
            if (st->u.let_s.init) {
                fputs("_vl_cp(", f); emit_js_expr(f, prog, st->u.let_s.init); fputs(");\n", f);
            } else {
                emit_js_default(f, prog, &st->u.let_s.resolved_type);
                fputs(";\n", f);
            }
            return;
        case ST_ASSIGN: {
            const VlType *tt = &st->u.assign.target->type;
            js_ind(f, d);
            if (st->u.assign.op != TK_EQ &&
                (tt->kind == TY_VEC2 || tt->kind == TY_VEC3 || tt->kind == TY_VEC4 || tt->kind == TY_COLOR)) {
                int dim = (tt->kind == TY_VEC2) ? 2 : ((tt->kind == TY_VEC3) ? 3 : 4);
                bool rvec = (st->u.assign.value->type.kind == tt->kind ||
                             ((tt->kind == TY_VEC4 || tt->kind == TY_COLOR) &&
                              (st->u.assign.value->type.kind == TY_VEC4 || st->u.assign.value->type.kind == TY_COLOR)));
                emit_js_expr(f, prog, st->u.assign.target);
                fputs(" = ", f);
                if (rvec) {
                    const char *opn = (st->u.assign.op == TK_PLUSEQ) ? "add" : ((st->u.assign.op == TK_MINUSEQ) ? "sub" : "mul");
                    fprintf(f, "_vl_v%d_%s(", dim, opn);
                    emit_js_expr(f, prog, st->u.assign.target); fputs(",", f); emit_js_expr(f, prog, st->u.assign.value);
                    fputs(");\n", f);
                } else {
                    fprintf(f, "_vl_v%d_scale(", dim);
                    emit_js_expr(f, prog, st->u.assign.target);
                    fputs(st->u.assign.op == TK_SLASHEQ ? ", 1.0/(" : ", ", f);
                    emit_js_expr(f, prog, st->u.assign.value);
                    if (st->u.assign.op == TK_SLASHEQ) fputc(')', f);
                    fputs(");\n", f);
                }
                return;
            }
            const char *ops = "=";
            if (st->u.assign.op == TK_PLUSEQ) ops = "+=";
            else if (st->u.assign.op == TK_MINUSEQ) ops = "-=";
            else if (st->u.assign.op == TK_STAREQ) ops = "*=";
            else if (st->u.assign.op == TK_SLASHEQ) ops = "/=";
            emit_js_expr(f, prog, st->u.assign.target);
            fprintf(f, " %s _vl_cp(", ops);
            emit_js_expr(f, prog, st->u.assign.value);
            fputs(");\n", f);
            return;
        }
        case ST_EXPR:
            js_ind(f, d); emit_js_expr(f, prog, st->u.expr_s.expr); fputs(";\n", f); return;
        case ST_IF:
            js_ind(f, d); fputs("if (", f); emit_js_expr(f, prog, st->u.if_s.cond); fputs(")\n", f);
            emit_js_stmt(f, prog, st->u.if_s.then_b, d);
            if (st->u.if_s.else_b) { js_ind(f, d); fputs("else\n", f); emit_js_stmt(f, prog, st->u.if_s.else_b, d); }
            return;
        case ST_WHILE:
            js_ind(f, d); fputs("while (", f); emit_js_expr(f, prog, st->u.while_s.cond); fputs(")\n", f);
            emit_js_stmt(f, prog, st->u.while_s.body, d);
            return;
        case ST_FOR_RANGE:
            js_ind(f, d);
            fprintf(f, "for (let v_%s = ", st->u.for_s.var_name);
            emit_js_expr(f, prog, st->u.for_s.start_e);
            fprintf(f, ", _end_%d = ", st->line);
            emit_js_expr(f, prog, st->u.for_s.end_e);
            fprintf(f, "; v_%s < _end_%d; v_%s++)\n", st->u.for_s.var_name, st->line, st->u.for_s.var_name);
            emit_js_stmt(f, prog, st->u.for_s.body, d);
            return;
        case ST_BREAK: js_ind(f, d); fputs("break;\n", f); return;
        case ST_CONTINUE: js_ind(f, d); fputs("continue;\n", f); return;
        case ST_RETURN:
            js_ind(f, d);
            if (st->u.ret_s.value) { fputs("return _vl_cp(", f); emit_js_expr(f, prog, st->u.ret_s.value); fputs(");\n", f); }
            else fputs("return;\n", f);
            return;
    }
}

static void emit_ui_nodes_js(FILE *f, const VlProgram *prog, VlUiNodeAst *const *nodes, int count, int d, int *seq) {
    for (int i = 0; i < count; i++) {
        const VlUiNodeAst *n = nodes[i];
        if (n->kind == UIAST_IF) {
            js_ind(f, d); fputs("if (", f); emit_js_expr(f, prog, n->u.if_n.cond); fputs(") {\n", f);
            emit_ui_nodes_js(f, prog, n->u.if_n.then_nodes, n->u.if_n.then_count, d + 1, seq);
            js_ind(f, d); fputs("}", f);
            if (n->u.if_n.else_count > 0) {
                fputs(" else {\n", f);
                emit_ui_nodes_js(f, prog, n->u.if_n.else_nodes, n->u.if_n.else_count, d + 1, seq);
                js_ind(f, d); fputs("}\n", f);
            } else fputc('\n', f);
        } else if (n->kind == UIAST_FOR) {
            js_ind(f, d);
            fprintf(f, "for (let v_%s = ", n->u.for_n.var_name);
            emit_js_expr(f, prog, n->u.for_n.start_e);
            fprintf(f, ", _ue_%d = ", *seq);
            emit_js_expr(f, prog, n->u.for_n.end_e);
            fprintf(f, "; v_%s < _ue_%d; v_%s++) {\n", n->u.for_n.var_name, *seq, n->u.for_n.var_name);
            (*seq)++;
            emit_ui_nodes_js(f, prog, n->u.for_n.body, n->u.for_n.body_count, d + 1, seq);
            js_ind(f, d); fputs("}\n", f);
        } else {
            int wk = n->u.widget.ui_kind_id;
            bool is_cont = (wk <= 5);
            int id = (*seq)++;
            js_ind(f, d); fputs("{\n", f);
            js_ind(f, d + 1);
            fprintf(f, "const nd = { kind: %d, uid: %d, width: -1, height: -1, flex: 0, padding: 0, gap: 0, radius: 0, size: 15, bold: false, min: 0, max: 1, value: 0, text: '', placeholder: '', children: [] };\n", wk, id);
            if (n->u.widget.pos_arg) {
                js_ind(f, d + 1);
                if (wk == 9) { fputs("nd.placeholder = ", f); emit_js_expr(f, prog, n->u.widget.pos_arg); fputs(";\n", f); }
                else if (wk == 11 || wk == 12) { fputs("nd.value = ", f); emit_js_expr(f, prog, n->u.widget.pos_arg); fputs(";\n", f); }
                else { fputs("nd.text = String(", f); emit_js_expr(f, prog, n->u.widget.pos_arg); fputs(");\n", f); }
            }
            for (int pi = 0; pi < n->u.widget.prop_count; pi++) {
                const VlUiPropAst *pr = &n->u.widget.props[pi];
                const char *k = pr->key;
                if (strcmp(k, "on_click") == 0) {
                    js_ind(f, d + 1);
                    if (n->u.widget.action_arg) {
                        fputs("const _aarg = ", f); emit_js_expr(f, prog, n->u.widget.action_arg);
                        fprintf(f, "; nd.onClick = () => vl_app_dispatch(%d, _aarg);\n", n->u.widget.action_id);
                    } else {
                        fprintf(f, "nd.onClick = () => vl_app_dispatch(%d, 0);\n", n->u.widget.action_id);
                    }
                } else if (strcmp(k, "on_draw") == 0) {
                    js_ind(f, d + 1); fprintf(f, "nd.drawFnIdx = %d;\n", n->u.widget.draw_fn_idx);
                } else if (strcmp(k, "bind") == 0) {
                    js_ind(f, d + 1); fputs("nd.value = ", f); emit_js_expr(f, prog, pr->value); fputs(";\n", f);
                    js_ind(f, d + 1); fputs("nd.onBind = (v) => { ", f); emit_js_expr(f, prog, pr->value); fputs(" = v; };\n", f);
                } else if (strcmp(k, "align") == 0 || strcmp(k, "justify") == 0) {
                    const char *av = (pr->value->kind == EX_IDENT) ? pr->value->u.ident.name :
                                     ((pr->value->kind == EX_STRING) ? pr->value->u.s_val : "start");
                    js_ind(f, d + 1); fprintf(f, "nd.%s = ", k); emit_js_esc_str(f, av); fputs(";\n", f);
                } else {
                    js_ind(f, d + 1); fprintf(f, "nd.%s = ", k); emit_js_expr(f, prog, pr->value); fputs(";\n", f);
                }
            }
            js_ind(f, d + 1); fputs("_cur.children.push(nd);\n", f);
            if (is_cont && n->u.widget.child_count > 0) {
                js_ind(f, d + 1); fputs("const _prev = _cur; _cur = nd;\n", f);
                emit_ui_nodes_js(f, prog, n->u.widget.children, n->u.widget.child_count, d + 1, seq);
                js_ind(f, d + 1); fputs("_cur = _prev;\n", f);
            }
            js_ind(f, d); fputs("}\n", f);
        }
    }
}

bool vl_codegen_js(const VlProgram *prog, const char *out_html_path) {
    FILE *f = fopen(out_html_path, "wb");
    if (!f) { fprintf(stderr, "veloc: cannot write '%s'\n", out_html_path); return false; }

    fputs("<!doctype html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n"
          "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1,maximum-scale=1,user-scalable=no\">\n<title>", f);
    emit_js_html_esc(f, prog->name);
    fputs("</title>\n<style>\n"
          "*{box-sizing:border-box;margin:0;padding:0;font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,sans-serif;}\n"
          "html,body,#vl-root{width:100%;height:100%;overflow:hidden;background:#0b1019;color:#f1f5f9;user-select:none;}\n"
          "#vl-stage{position:relative;width:100%;height:100%;}\n"
          "#vl-gl{position:absolute;inset:0;width:100%;height:100%;display:block;}\n"
          "#vl-ui{position:absolute;inset:0;width:100%;height:100%;pointer-events:auto;display:flex;flex-direction:column;}\n"
          ".vl-col{display:flex;flex-direction:column;}.vl-row{display:flex;flex-direction:row;}.vl-stack{position:relative;}\n"
          ".vl-stack>*{position:absolute;inset:0;}.vl-scroll{overflow-y:auto;display:flex;flex-direction:column;}\n"
          ".vl-btn{border:none;cursor:pointer;font-weight:600;display:inline-flex;align-items:center;justify-content:center;padding:8px 14px;border-radius:10px;background:#06d6a0;color:#051014;}\n"
          ".vl-btn:active{transform:scale(0.97);}\n"
          ".vl-inp{background:rgba(15,23,42,0.85);color:#f8fafc;border:1px solid rgba(148,163,184,0.3);border-radius:10px;padding:8px 12px;outline:none;font-size:15px;}\n"
          ".vl-tog{width:44px;height:24px;border-radius:99px;background:#334155;position:relative;cursor:pointer;transition:background .15s;}\n"
          ".vl-tog.on{background:#06d6a0;}.vl-tog::after{content:'';position:absolute;width:18px;height:18px;border-radius:50%;background:#fff;top:3px;left:3px;transition:left .15s;}\n"
          ".vl-tog.on::after{left:23px;}\n"
          ".vl-prog{width:100%;height:10px;border-radius:99px;background:rgba(148,163,184,0.2);overflow:hidden;}\n"
          ".vl-prog>div{height:100%;border-radius:99px;background:#06d6a0;}\n"
          ".vl-badge{display:inline-flex;align-items:center;justify-content:center;padding:3px 10px;border-radius:99px;font-weight:700;font-size:12px;}\n"
          "</style>\n</head>\n<body>\n<div id=\"vl-stage\"><canvas id=\"vl-gl\"></canvas><div id=\"vl-ui\"></div></div>\n<script>\n'use strict';\n", f);

    /* Stdlib runtime helpers + WebGL2 + WebAudio */
    fputs("const _vl_cp = (v) => (v && typeof v === 'object') ? (Array.isArray(v) ? v.map(_vl_cp) : {...v}) : v;\n"
          "const _vl_hex = (rgba) => ({ x: ((rgba>>>24)&255)/255, y: ((rgba>>>16)&255)/255, z: ((rgba>>>8)&255)/255, w: (rgba&255)/255 });\n"
          "const _vl_rgba_css = (c) => `rgba(${Math.round((c.x||0)*255)},${Math.round((c.y||0)*255)},${Math.round((c.z||0)*255)},${c.w==null?1:c.w})`;\n"
          "const _vl_veq = (a,b) => a.x===b.x && a.y===b.y && (a.z===b.z) && (a.w===b.w);\n"
          "const _vl_v2_add = (a,b) => ({x:a.x+b.x,y:a.y+b.y}), _vl_v2_sub = (a,b) => ({x:a.x-b.x,y:a.y-b.y}), _vl_v2_mul = (a,b) => ({x:a.x*b.x,y:a.y*b.y}), _vl_v2_scale = (a,s) => ({x:a.x*s,y:a.y*s});\n"
          "const _vl_v3_add = (a,b) => ({x:a.x+b.x,y:a.y+b.y,z:a.z+b.z}), _vl_v3_sub = (a,b) => ({x:a.x-b.x,y:a.y-b.y,z:a.z-b.z}), _vl_v3_mul = (a,b) => ({x:a.x*b.x,y:a.y*b.y,z:a.z*b.z}), _vl_v3_scale = (a,s) => ({x:a.x*s,y:a.y*s,z:a.z*s});\n"
          "const _vl_v4_add = (a,b) => ({x:a.x+b.x,y:a.y+b.y,z:a.z+b.z,w:a.w+b.w}), _vl_v4_sub = (a,b) => ({x:a.x-b.x,y:a.y-b.y,z:a.z-b.z,w:a.w-b.w}), _vl_v4_mul = (a,b) => ({x:a.x*b.x,y:a.y*b.y,z:a.z*b.z,w:a.w*b.w}), _vl_v4_scale = (a,s) => ({x:a.x*s,y:a.y*s,z:a.z*s,w:a.w*s});\n"
          "const vl_vec2 = (x,y) => ({x:+x,y:+y}), vl_vec3 = (x,y,z) => ({x:+x,y:+y,z:+z}), vl_vec4 = (x,y,z,w) => ({x:+x,y:+y,z:+z,w:+w});\n"
          "const vl_rgb = (r,g,b) => ({x:+r,y:+g,z:+b,w:1}), vl_rgba = (r,g,b,a) => ({x:+r,y:+g,z:+b,w:+a});\n"
          "const vl_sin = Math.sin, vl_cos = Math.cos, vl_tan = Math.tan, vl_sqrt = (x) => Math.sqrt(Math.max(0,x)), vl_abs = Math.abs;\n"
          "const vl_min = Math.min, vl_max = Math.max, vl_min3 = (a,b,c) => Math.min(a|0, b|0, c|0), vl_floor = Math.floor, vl_ceil = Math.ceil, vl_pow = Math.pow, vl_atan2 = Math.atan2;\n"
          "const vl_band = (a,b) => ((a|0)&(b|0)), vl_bor = (a,b) => ((a|0)|(b|0)), vl_bxor = (a,b) => ((a|0)^(b|0)), vl_bnot = (a) => (~(a|0));\n"
          "const vl_shl = (a,n) => ((a|0)<<((n|0)&31)), vl_shr = (a,n) => (((a|0)>>>((n|0)&31))|0);\n"
          "const vl_popcount = (a) => { let v=a|0; v=v-((v>>>1)&0x55555555); v=(v&0x33333333)+((v>>>2)&0x33333333); return ((((v+(v>>>4))&0x0F0F0F0F)*0x01010101)>>>24); };\n"
          "const vl_clamp = (x,a,b) => x<a?a:(x>b?b:x), vl_to_int = (x) => Math.trunc(x), vl_to_float = (x) => +x;\n"
          "const vl_lerp = (a,b,t) => typeof a === 'number' ? a+(b-a)*t : (a.z===undefined ? {x:a.x+(b.x-a.x)*t,y:a.y+(b.y-a.y)*t} : {x:a.x+(b.x-a.x)*t,y:a.y+(b.y-a.y)*t,z:a.z+(b.z-a.z)*t});\n"
          "const vl_dot = (a,b) => a.x*b.x+a.y*b.y+(a.z||0)*(b.z||0);\n"
          "const vl_cross = (a,b) => ({x:a.y*b.z-a.z*b.y,y:a.z*b.x-a.x*b.z,z:a.x*b.y-a.y*b.x});\n"
          "const vl_length = (a) => Math.hypot(a.x,a.y,a.z||0);\n"
          "const vl_normalize = (a) => { const l = vl_length(a)||1; return a.z===undefined ? {x:a.x/l,y:a.y/l} : {x:a.x/l,y:a.y/l,z:a.z/l}; };\n"
          "let _vl_rng = 0x13579BDF;\n"
          "const vl_srand = (s) => { _vl_rng = (s>>>0)||0x13579BDF; };\n"
          "const vl_rand = () => { _vl_rng = (Math.imul(_vl_rng,1664525)+1013904223)>>>0; return (_vl_rng & 0xFFFFFF)/16777216; };\n"
          "const vl_rand_range = (a,b) => a+(b-a)*vl_rand();\n"
          "const vl_rand_int = (a,b) => b<=a ? a : a + Math.floor(vl_rand()*(b-a+1));\n"
          "const vl_aabb_overlap = (ap,ah,bp,bh) => Math.abs(ap.x-bp.x)<=(ah.x+bh.x) && Math.abs(ap.y-bp.y)<=(ah.y+bh.y) && Math.abs(ap.z-bp.z)<=(ah.z+bh.z);\n"
          "const vl_sphere_overlap = (a,ra,b,rb) => Math.hypot(a.x-b.x,a.y-b.y,a.z-b.z) <= (ra+rb);\n"
          "const _vl_fmt = (pat, ...args) => { let i = 0; return pat.replace(/\\{([^}]*)\\}/g, (_, spec) => { const v = args[i++]; if (typeof v === 'number' && spec && spec.startsWith(':.') && spec.endsWith('f')) return v.toFixed(parseInt(spec.slice(2,-1),10)||0); if (v && typeof v === 'object') return `(${(v.x||0).toFixed(2)},${(v.y||0).toFixed(2)}${v.z!=null?','+v.z.toFixed(2):''})`; return String(v); }); };\n"
          "const vl_str_len = (s) => String(s).length, vl_str_eq = (a,b) => a===b, vl_str_concat = (a,b) => String(a)+String(b);\n"
          "const vl_str_byte = (s,i) => { const t=String(s), k=i|0; return (k>=0 && k<t.length) ? t.charCodeAt(k) : 0; };\n"
          "const vl_str_levenshtein = (a,b) => { const s=String(a), t=String(b); const m=s.length, n=t.length; if(!m) return n; if(!n) return m; const row=new Int32Array(n+1); for(let j=0;j<=n;j++) row[j]=j; for(let i=1;i<=m;i++){ let prev=row[0]; row[0]=i; const ci=s.charCodeAt(i-1); for(let j=1;j<=n;j++){ const cur=row[j]; row[j]=ci===t.charCodeAt(j-1)?prev:(Math.min(prev,cur,row[j-1])+1); prev=cur; } } return row[n]; };\n"
          "const _vl_kv = typeof localStorage !== 'undefined' ? localStorage : null;\n"
          "const vl_store_set_str = (k,v) => { if (_vl_kv) _vl_kv.setItem('vl_'+k, String(v)); };\n"
          "const vl_store_get_str = (k,d) => { if (!_vl_kv) return d; const v = _vl_kv.getItem('vl_'+k); return v === null ? d : v; };\n"
          "const vl_store_set_int = (k,v) => vl_store_set_str(k, String(Math.trunc(v)));\n"
          "const vl_store_get_int = (k,d) => { const v = vl_store_get_str(k, ''); return v === '' ? d : (parseInt(v,10)||0); };\n"
          "let _vl_actx = null;\n"
          "const vl_audio_beep = (freq, dur) => { if (typeof window === 'undefined') return; try { const AC = window.AudioContext || window.webkitAudioContext; if (!AC) return; if (!_vl_actx) _vl_actx = new AC(); const o = _vl_actx.createOscillator(), g = _vl_actx.createGain(); o.frequency.value = freq; g.gain.setValueAtTime(0.08, _vl_actx.currentTime); g.gain.exponentialRampToValueAtTime(0.001, _vl_actx.currentTime + dur); o.connect(g); g.connect(_vl_actx.destination); o.start(); o.stop(_vl_actx.currentTime + dur); } catch(e){} };\n"
          "const vl_audio_sfx = (n) => vl_audio_beep(n==='hit'?340:(n==='win'?660:220), 0.08);\n"
          "let _vl_http_seq = 1;\n"
          "const _vl_idx = (i, n) => { const k = i | 0; return k < 0 ? 0 : (k >= n ? (n - 1) : k); };\n"
          "const vl_http_get = (url) => { const id = _vl_http_seq++; const u = String(url||''); if (!/^https?:\\/\\//i.test(u)) { Promise.resolve().then(()=>vl_app_on_http(id,0,'blocked_scheme')); return id; } if (typeof fetch !== 'undefined') fetch(u).then(r=>r.text().then(b=>vl_app_on_http(id,r.status,b.slice(0,4096)))).catch(()=>vl_app_on_http(id,0,'')); return id; };\n"
          "const _vl_t0 = performance.now()/1000;\n"
          "const vl_time_now = () => performance.now()/1000 - _vl_t0;\n"
          "const vl_screen_width = () => typeof window !== 'undefined' ? window.innerWidth : 1280;\n"
          "const vl_screen_height = () => typeof window !== 'undefined' ? window.innerHeight : 800;\n"
          "const vl_haptic_tap = () => { if (typeof navigator !== 'undefined' && navigator.vibrate) navigator.vibrate(8); };\n"
          "const vl_log_info = (m) => console.log('[VELO]', m);\n"
          "const _vl_sc = { clear:{x:0.06,y:0.09,z:0.14,w:1}, camPos:{x:0,y:8,z:12}, camTgt:{x:0,y:0,z:0}, camFov:45, draws3d:[], draws2d:[] };\n"
          "const vl_scene_clear = (c) => { _vl_sc.clear = _vl_cp(c); };\n"
          "const vl_scene_camera = (p,t,fov) => { _vl_sc.camPos=_vl_cp(p); _vl_sc.camTgt=_vl_cp(t); _vl_sc.camFov=fov; };\n"
          "const vl_scene_sun = () => {}; const vl_scene_fill = () => {}; const vl_scene_ambient = () => {};\n"
          "const vl_draw_mesh = (m,pos,rot,sc,tint) => { _vl_sc.draws3d.push({m,pos:_vl_cp(pos),rot:_vl_cp(rot),sc:_vl_cp(sc),tint:_vl_cp(tint)}); };\n"
          "const vl_canvas_rect = (x,y,w,h,c) => _vl_sc.draws2d.push({k:0,x,y,w,h,c:_vl_cp(c)});\n"
          "const vl_canvas_circle = (x,y,r,c) => _vl_sc.draws2d.push({k:1,x,y,r,c:_vl_cp(c)});\n"
          "const vl_canvas_line = (x,y,x2,y2,w,c) => _vl_sc.draws2d.push({k:2,x,y,w:x2,h:y2,r:w,c:_vl_cp(c)});\n"
          "const vl_canvas_text = (t,x,y,sz,c) => _vl_sc.draws2d.push({k:3,t,x,y,sz,c:_vl_cp(c)});\n"
          "const vl_ray_plane_hit = (sx,sy,py) => {\n"
          "  const w = vl_screen_width()||1, h = vl_screen_height()||1;\n"
          "  const nx = (2*sx)/w-1, ny = 1-(2*sy)/h;\n"
          "  const f = vl_normalize(_vl_v3_sub(_vl_sc.camTgt, _vl_sc.camPos));\n"
          "  const r = vl_normalize(vl_cross(f, {x:0,y:1,z:0})), u = vl_cross(r, f);\n"
          "  const hh = Math.tan(_vl_sc.camFov*Math.PI/360), hw = hh*(w/h);\n"
          "  const rd = vl_normalize(_vl_v3_add(f, _vl_v3_add(_vl_v3_scale(r, nx*hw), _vl_v3_scale(u, ny*hh))));\n"
          "  if (Math.abs(rd.y)<1e-4) return {x:_vl_sc.camTgt.x,y:py,z:_vl_sc.camTgt.z};\n"
          "  const t = Math.max(0, (py - _vl_sc.camPos.y)/rd.y);\n"
          "  return _vl_v3_add(_vl_sc.camPos, _vl_v3_scale(rd, t));\n"
          "};\n"
          "const vl_fs_pick_file=()=>'', vl_fs_pick_folder=()=>'', vl_fs_drop_path=()=>'', vl_fs_open_in_finder=()=>{}, vl_fs_file_size_mb=()=>-1;\n"
          "const vl_fs_copy_start=()=>0, vl_fs_bench_cp=()=>0, vl_fs_copy_cancel=()=>{}, vl_fs_copy_state=()=>0;\n"
          "const vl_fs_copy_progress=()=>0, vl_fs_copy_speed_mbs=()=>0, vl_fs_copy_elapsed_ms=()=>0, vl_fs_copy_write_ms=()=>0, vl_fs_copy_done_mb=()=>0, vl_fs_copy_total_mb=()=>0;\n"
          "const vl_fs_copy_mode=()=>'Web Stub', vl_fs_copy_error=()=>'Native fs_* requires macOS target';\n", f);

    /* State */
    fputs("const VL_MESH_KINDS = [", f);
    for (int i = 0; i < prog->mesh_count; i++) {
        if (i > 0) fputs(",", f);
        emit_js_esc_str(f, strcmp(prog->meshes[i].kind, "primitive") == 0 ? prog->meshes[i].arg : "cube");
    }
    fputs("];\n", f);
    fputs("const g_st = {};\nfunction vl_app_reset_state() {\n", f);
    for (int i = 0; i < prog->state_count; i++) {
        fprintf(f, "  g_st.%s = ", prog->states[i].name);
        if (prog->states[i].init) { fputs("_vl_cp(", f); emit_js_expr(f, prog, prog->states[i].init); fputc(')', f); }
        else emit_js_default(f, prog, &prog->states[i].type);
        fputs(";\n", f);
    }
    fputs("}\n\n", f);

    /* Functions */
    for (int i = 0; i < prog->func_count; i++) {
        const VlFuncDecl *fn = &prog->funcs[i];
        fprintf(f, "function vlfn_%s(", fn->name);
        for (int pi = 0; pi < fn->param_count; pi++) {
            if (pi > 0) fputs(", ", f);
            fprintf(f, "v_%s", fn->params[pi].name);
        }
        fputs(") {\n", f);
        emit_js_stmt(f, prog, fn->body, 1);
        fputs("}\n\n", f);
    }

    /* Hooks */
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
    fputs("function vl_app_init() { vl_app_reset_state();\n", f);
    if (h_init) emit_js_stmt(f, prog, h_init->body, 1);
    fputs("}\nfunction vl_app_update(dt) {\n", f);
    if (h_upd) {
        if (h_upd->param_count >= 1) fprintf(f, "  const v_%s = dt;\n", h_upd->params[0].name);
        emit_js_stmt(f, prog, h_upd->body, 1);
    }
    fputs("}\nfunction vl_app_draw3d() {\n", f);
    if (h_draw3d) emit_js_stmt(f, prog, h_draw3d->body, 1);
    fputs("}\nfunction vl_app_on_tap(x,y) {\n", f);
    if (h_tap) {
        if (h_tap->param_count >= 2) fprintf(f, "  const v_%s = x, v_%s = y;\n", h_tap->params[0].name, h_tap->params[1].name);
        emit_js_stmt(f, prog, h_tap->body, 1);
    }
    fputs("}\nfunction vl_app_on_drag(x,y,dx,dy) {\n", f);
    if (h_drag) {
        if (h_drag->param_count >= 4) fprintf(f, "  const v_%s = x, v_%s = y, v_%s = dx, v_%s = dy;\n", h_drag->params[0].name, h_drag->params[1].name, h_drag->params[2].name, h_drag->params[3].name);
        emit_js_stmt(f, prog, h_drag->body, 1);
    }
    fputs("}\nfunction vl_app_on_key(code,down) {\n", f);
    if (h_key) {
        if (h_key->param_count >= 2) fprintf(f, "  const v_%s = code, v_%s = down;\n", h_key->params[0].name, h_key->params[1].name);
        emit_js_stmt(f, prog, h_key->body, 1);
    }
    fputs("}\nfunction vl_app_on_http(id,status,body) {\n", f);
    if (h_http) {
        if (h_http->param_count >= 3) fprintf(f, "  const v_%s = id, v_%s = status, v_%s = body;\n", h_http->params[0].name, h_http->params[1].name, h_http->params[2].name);
        emit_js_stmt(f, prog, h_http->body, 1);
    }
    fputs("}\n", f);

    fputs("function vl_app_dispatch(id, arg) {\n  switch (id) {\n", f);
    for (int i = 0; i < prog->action_count; i++) {
        const VlUiActionEntry *a = &prog->actions[i];
        if (a->has_arg) fprintf(f, "    case %d: vlfn_%s(arg); break;\n", a->action_id, a->fn_name);
        else fprintf(f, "    case %d: vlfn_%s(); break;\n", a->action_id, a->fn_name);
    }
    fputs("  }\n}\n", f);

    fputs("function vl_app_draw_canvas(fnIdx, w, h) {\n  switch (fnIdx) {\n", f);
    for (int i = 0; i < prog->func_count; i++) {
        if (prog->funcs[i].ret_type.kind == TY_VOID) {
            if (prog->funcs[i].param_count == 2) fprintf(f, "    case %d: vlfn_%s(w, h); break;\n", i, prog->funcs[i].name);
            else if (prog->funcs[i].param_count == 0) fprintf(f, "    case %d: vlfn_%s(); break;\n", i, prog->funcs[i].name);
        }
    }
    fputs("  }\n}\n", f);

    fputs("function vl_app_build_ui() {\n  const root = { kind: 0, children: [] }; let _cur = root;\n", f);
    int useq = 1;
    emit_ui_nodes_js(f, prog, prog->ui_roots, prog->ui_root_count, 1, &useq);
    fputs("  return root.children;\n}\n", f);

    /* Minimal WebGL2 + Reactive DOM Runtime Loop */
    fputs(
        "if (typeof window !== 'undefined' && typeof document !== 'undefined') {\n"
        "  const _glc = document.getElementById('vl-gl'), _uiEl = document.getElementById('vl-ui');\n"
        "  const _gl = _glc.getContext('webgl2', {antialias:true});\n"
        "  function _mkBox(){ const p=[[-.5,-.5,.5,.5,-.5,.5,.5,.5,.5,-.5,.5,.5],[.5,-.5,.5,.5,-.5,-.5,.5,.5,-.5,.5,.5,.5],[.5,-.5,-.5,-.5,-.5,-.5,-.5,.5,-.5,.5,.5,-.5],[-.5,-.5,-.5,-.5,-.5,.5,-.5,.5,.5,-.5,.5,-.5],[-.5,.5,.5,.5,.5,.5,.5,.5,-.5,-.5,.5,-.5],[-.5,-.5,-.5,.5,-.5,-.5,.5,-.5,.5,-.5,-.5,.5]]; const n=[[0,0,1],[1,0,0],[0,0,-1],[-1,0,0],[0,1,0],[0,-1,0]]; const v=[],idx=[]; for(let f=0;f<6;f++){const b=f*4;for(let k=0;k<4;k++)v.push(p[f][k*3],p[f][k*3+1],p[f][k*3+2],n[f][0],n[f][1],n[f][2]);idx.push(b,b+1,b+2,b,b+2,b+3);} return {v:new Float32Array(v),i:new Uint16Array(idx)}; }\n"
        "  function _mkPlane(){ return {v:new Float32Array([-.5,0,.5,0,1,0,.5,0,.5,0,1,0,.5,0,-.5,0,1,0,-.5,0,-.5,0,1,0]), i:new Uint16Array([0,1,2,0,2,3])}; }\n"
        "  function _mkSphere(){ const st=12,sl=16,v=[],idx=[]; for(let y=0;y<=st;y++){const ph=y/st*Math.PI;for(let x=0;x<=sl;x++){const th=x/sl*Math.PI*2;const nx=Math.sin(ph)*Math.cos(th),ny=Math.cos(ph),nz=Math.sin(ph)*Math.sin(th);v.push(nx*.5,ny*.5,nz*.5,nx,ny,nz);}} const w=sl+1; for(let y=0;y<st;y++)for(let x=0;x<sl;x++){const a=y*w+x,b=a+1,c=a+w,d=c+1;if(y)idx.push(a,b,c);if(y<st-1)idx.push(b,d,c);} return {v:new Float32Array(v),i:new Uint16Array(idx)}; }\n"
        "  function _mkCyl(){ const sg=16,v=[],idx=[]; for(let y=0;y<=1;y++)for(let i=0;i<=sg;i++){const a=i/sg*Math.PI*2,nx=Math.cos(a),nz=Math.sin(a);v.push(nx*.5,y-.5,nz*.5,nx,0,nz);} const w=sg+1; for(let i=0;i<sg;i++){const a=i,b=a+1,c=a+w,d=c+1;idx.push(a,c,b,b,c,d);} return {v:new Float32Array(v),i:new Uint16Array(idx)}; }\n"
        "  function _mkGeom(k){ return k==='plane'?_mkPlane():(k==='sphere'?_mkSphere():(k==='cylinder'?_mkCyl():_mkBox())); }\n"
        "  let _prog=null,_uMvp=null,_uMod=null,_uCol=null,_meshVAOs=[];\n"
        "  if (_gl) {\n"
        "    const vs = `#version 300 es\\nlayout(location=0) in vec3 p; layout(location=1) in vec3 n; uniform mat4 uMvp, uMod; out vec3 vN; void main(){ vN = mat3(uMod)*n; gl_Position = uMvp * vec4(p,1.0); }`;\n"
        "    const fs = `#version 300 es\\nprecision mediump float; in vec3 vN; uniform vec4 uCol; out vec4 o; void main(){ float l = 0.32 + 0.72*max(dot(normalize(vN), normalize(vec3(0.4,0.85,0.5))), 0.0); o = vec4(uCol.rgb * l, uCol.a); }`;\n"
        "    const sh = (ty,src) => { const s=_gl.createShader(ty); _gl.shaderSource(s,src); _gl.compileShader(s); return s; };\n"
        "    _prog = _gl.createProgram(); _gl.attachShader(_prog, sh(_gl.VERTEX_SHADER,vs)); _gl.attachShader(_prog, sh(_gl.FRAGMENT_SHADER,fs)); _gl.linkProgram(_prog);\n"
        "    _uMvp = _gl.getUniformLocation(_prog,'uMvp'); _uMod = _gl.getUniformLocation(_prog,'uMod'); _uCol = _gl.getUniformLocation(_prog,'uCol');\n"
        "    const kinds = VL_MESH_KINDS.length ? VL_MESH_KINDS : ['cube'];\n"
        "    for (const k of kinds) {\n"
        "      const g=_mkGeom(k), vao=_gl.createVertexArray(); _gl.bindVertexArray(vao);\n"
        "      const vb=_gl.createBuffer(); _gl.bindBuffer(_gl.ARRAY_BUFFER,vb); _gl.bufferData(_gl.ARRAY_BUFFER,g.v,_gl.STATIC_DRAW);\n"
        "      const ib=_gl.createBuffer(); _gl.bindBuffer(_gl.ELEMENT_ARRAY_BUFFER,ib); _gl.bufferData(_gl.ELEMENT_ARRAY_BUFFER,g.i,_gl.STATIC_DRAW);\n"
        "      _gl.enableVertexAttribArray(0); _gl.vertexAttribPointer(0,3,_gl.FLOAT,false,24,0); _gl.enableVertexAttribArray(1); _gl.vertexAttribPointer(1,3,_gl.FLOAT,false,24,12);\n"
        "      _meshVAOs.push({vao, icnt: g.i.length});\n"
        "    }\n"
        "    _gl.enable(_gl.DEPTH_TEST);\n"
        "  }\n"
        "  function _m4mul(a,b){const o=new Float32Array(16);for(let c=0;c<4;c++)for(let r=0;r<4;r++)o[c*4+r]=a[r]*b[c*4]+a[4+r]*b[c*4+1]+a[8+r]*b[c*4+2]+a[12+r]*b[c*4+3];return o;}\n"
        "  function _persp(f,a,n,fa){const y=1/Math.tan(f*Math.PI/360),z=fa/(n-fa);return new Float32Array([y/a,0,0,0,0,y,0,0,0,0,(fa+n)/(n-fa),-1,0,0,2*z*n,0]);}\n"
        "  function _look(e,t){let z=vl_normalize(_vl_v3_sub(e,t)),x=vl_normalize(vl_cross({x:0,y:1,z:0},z)),y=vl_cross(z,x);return new Float32Array([x.x,y.x,z.x,0,x.y,y.y,z.y,0,x.z,y.z,z.z,0,-vl_dot(x,e),-vl_dot(y,e),-vl_dot(z,e),1]);}\n"
        "  function _trs(p,r,s){const cx=Math.cos(r.x),sx=Math.sin(r.x),cy=Math.cos(r.y),sy=Math.sin(r.y),cz=Math.cos(r.z),sz=Math.sin(r.z);return new Float32Array([(cy*cz+sy*sx*sz)*s.x,(cx*sz)*s.x,(-sy*cz+cy*sx*sz)*s.x,0,(-cy*sz+sy*sx*cz)*s.y,(cx*cz)*s.y,(sy*sz+cy*sx*cz)*s.y,0,(sy*cx)*s.z,(-sx)*s.z,(cy*cx)*s.z,0,p.x,p.y,p.z,1]);}\n"
        "  let _lastUiKey = '';\n"
        "  function _renderDom(nodes, parent){\n"
        "    for (const nd of nodes) {\n"
        "      let el;\n"
        "      if (nd.kind===8){ el=document.createElement('button'); el.className='vl-btn'; el.textContent=nd.text; if(nd.onClick)el.onclick=nd.onClick; }\n"
        "      else if (nd.kind===7){ el=document.createElement('div'); el.textContent=nd.text; el.style.fontSize=nd.size+'px'; if(nd.bold)el.style.fontWeight='700'; }\n"
        "      else if (nd.kind===9){ el=document.createElement('input'); el.className='vl-inp'; el.value=nd.value||''; el.placeholder=nd.placeholder||''; el.oninput=()=>{ if(nd.onBind)nd.onBind(el.value); }; }\n"
        "      else if (nd.kind===10){ el=document.createElement('div'); el.className='vl-tog'+(nd.value?' on':''); el.onclick=()=>{ if(nd.onBind)nd.onBind(!nd.value); }; }\n"
        "      else if (nd.kind===11){ el=document.createElement('input'); el.type='range'; el.min=nd.min; el.max=nd.max; el.step=(nd.max-nd.min)/100||0.01; el.value=nd.value; el.oninput=()=>{ if(nd.onBind)nd.onBind(parseFloat(el.value)); }; }\n"
        "      else if (nd.kind===12){ el=document.createElement('div'); el.className='vl-prog'; const bar=document.createElement('div'); bar.style.width=Math.max(0,Math.min(100,(nd.value/(nd.max||1))*100))+'%'; if(nd.color)bar.style.background=_vl_rgba_css(nd.color); el.appendChild(bar); }\n"
        "      else if (nd.kind===13){ el=document.createElement('span'); el.className='vl-badge'; el.textContent=nd.text; }\n"
        "      else if (nd.kind===6){ el=document.createElement('div'); el.style.flex='1'; }\n"
        "      else if (nd.kind===14){ el=document.createElement('canvas'); el.width=Math.max(64,nd.width>0?nd.width:300); el.height=Math.max(64,nd.height>0?nd.height:200); if(nd.drawFnIdx>=0){ _vl_sc.draws2d=[]; vl_app_draw_canvas(nd.drawFnIdx,el.width,el.height); const c2=el.getContext('2d'); for(const d of _vl_sc.draws2d){ c2.fillStyle=_vl_rgba_css(d.c); c2.strokeStyle=_vl_rgba_css(d.c); if(d.k===0)c2.fillRect(d.x,d.y,d.w,d.h); else if(d.k===1){c2.beginPath();c2.arc(d.x,d.y,d.r,0,Math.PI*2);c2.fill();} else if(d.k===2){c2.lineWidth=d.r;c2.beginPath();c2.moveTo(d.x,d.y);c2.lineTo(d.w,d.h);c2.stroke();} else if(d.k===3){c2.font=`${d.sz}px sans-serif`;c2.fillText(d.t,d.x,d.y);} } } }\n"
        "      else { el=document.createElement('div'); el.className = nd.kind===1?'vl-row':(nd.kind===2?'vl-stack':(nd.kind===5?'vl-scroll':'vl-col')); _renderDom(nd.children, el); }\n"
        "      if (nd.padding) el.style.padding=nd.padding+'px'; if (nd.gap) el.style.gap=nd.gap+'px'; if (nd.flex) el.style.flex=String(nd.flex);\n"
        "      if (nd.width>0) el.style.width=nd.width+'px'; if (nd.height>0) el.style.height=nd.height+'px'; if (nd.radius) el.style.borderRadius=nd.radius+'px';\n"
        "      if (nd.bg) el.style.background=_vl_rgba_css(nd.bg); if (nd.color && nd.kind!==12) el.style.color=_vl_rgba_css(nd.color);\n"
        "      if (nd.align) el.style.alignItems=nd.align==='end'?'flex-end':(nd.align==='start'?'flex-start':nd.align);\n"
        "      if (nd.justify) el.style.justifyContent=nd.justify==='between'?'space-between':(nd.justify==='end'?'flex-end':(nd.justify==='start'?'flex-start':nd.justify));\n"
        "      if (nd.kind===15) el.style.pointerEvents='none';\n"
        "      if (nd.tooltip) el.title = nd.tooltip;\n"
        "      parent.appendChild(el);\n"
        "    }\n"
        "  }\n"
        "  let _ptrDn=false,_px=0,_py=0;\n"
        "  _uiEl.addEventListener('pointerdown', (e) => { _ptrDn=true; _px=e.clientX; _py=e.clientY; if (e.target === _uiEl || e.target.style.pointerEvents === 'none') vl_app_on_tap(e.clientX, e.clientY); });\n"
        "  window.addEventListener('pointermove', (e) => { if(!_ptrDn)return; const dx=e.clientX-_px,dy=e.clientY-_py; _px=e.clientX;_py=e.clientY; vl_app_on_drag(e.clientX,e.clientY,dx,dy); });\n"
        "  window.addEventListener('pointerup', () => { _ptrDn=false; });\n"
        "  window.addEventListener('keydown', (e) => vl_app_on_key(e.keyCode, true));\n"
        "  window.addEventListener('keyup', (e) => vl_app_on_key(e.keyCode, false));\n"
        "  vl_app_init();\n"
        "  let _lastT = performance.now();\n"
        "  function _frame(now) {\n"
        "    const dt = Math.min(0.05, Math.max(0.001, (now - _lastT)/1000)); _lastT = now;\n"
        "    vl_app_update(dt);\n"
        "    _vl_sc.draws3d = []; vl_app_draw3d();\n"
        "    if (_gl && _prog) {\n"
        "      const dpr = window.devicePixelRatio||1, cw = Math.round(innerWidth*dpr), ch = Math.round(innerHeight*dpr);\n"
        "      if (_glc.width!==cw || _glc.height!==ch){ _glc.width=cw; _glc.height=ch; }\n"
        "      _gl.viewport(0,0,cw,ch); _gl.clearColor(_vl_sc.clear.x,_vl_sc.clear.y,_vl_sc.clear.z,_vl_sc.clear.w); _gl.clear(_gl.COLOR_BUFFER_BIT|_gl.DEPTH_BUFFER_BIT);\n"
        "      const vp = _m4mul(_persp(_vl_sc.camFov, cw/(ch||1), 0.1, 150), _look(_vl_sc.camPos, _vl_sc.camTgt));\n"
        "      _gl.useProgram(_prog);\n"
        "      for (const d of _vl_sc.draws3d) { const mv = _meshVAOs[d.m] || _meshVAOs[0]; _gl.bindVertexArray(mv.vao); const mod = _trs(d.pos, d.rot, d.sc), mvp = _m4mul(vp, mod); _gl.uniformMatrix4fv(_uMvp,false,mvp); _gl.uniformMatrix4fv(_uMod,false,mod); _gl.uniform4f(_uCol,d.tint.x,d.tint.y,d.tint.z,d.tint.w); _gl.drawElements(_gl.TRIANGLES,mv.icnt,_gl.UNSIGNED_SHORT,0); }\n"
        "    }\n"
        "    const tree = vl_app_build_ui();\n"
        "    const key = JSON.stringify(tree, (k,v)=>typeof v==='function'?undefined:v);\n"
        "    if (key !== _lastUiKey && (!document.activeElement || document.activeElement.tagName !== 'INPUT')) {\n"
        "      _lastUiKey = key; _uiEl.innerHTML = ''; _renderDom(tree, _uiEl);\n"
        "    }\n"
        "    requestAnimationFrame(_frame);\n"
        "  }\n"
        "  requestAnimationFrame(_frame);\n"
        "}\n"
        "</script>\n</body>\n</html>\n", f);

    fclose(f);
    return true;
}
