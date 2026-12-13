/*
 * vl_ui.h — Velo 1.0 Universal Zero-Dependency Flexbox UI Layout, Input & Paint Engine
 */
#ifndef VL_UI_H
#define VL_UI_H

#include "vl_core.h"

#define VL_UI_MAX_PAINT 2048

typedef void (*VlActionDispatchFn)(int action_id, int arg0);
typedef void (*VlCanvasDrawFn)(int fn_idx, float w, float h);

typedef enum {
    VL_PAINT_RECT = 0,
    VL_PAINT_CIRCLE,
    VL_PAINT_LINE,
    VL_PAINT_TEXT,
    VL_PAINT_CLIP_PUSH,
    VL_PAINT_CLIP_POP
} VlPaintKind;

typedef struct {
    VlPaintKind kind;
    float x, y, w, h, r;
    vl_vec4 color;
    bool has_border;
    vl_vec4 border_color;
    float font_size;
    bool bold;
    bool align_center;
    vl_str text;
} VlUiPaintCmd;

typedef struct {
    VlUiPaintCmd cmds[VL_UI_MAX_PAINT];
    int count;
} VlUiPaintList;

typedef struct {
    float mw[VL_UI_MAX_NODES];
    float mh[VL_UI_MAX_NODES];
} VlUiMeasure;

static inline bool vl_ui_is_container_kind(VlUiKind k) {
    return k <= VL_UI_SCROLL;
}

static inline bool vl_ui_is_row_shrinkable(VlUiKind k) {
    return k == VL_UI_TEXT || k == VL_UI_INPUT || k == VL_UI_COLUMN ||
           k == VL_UI_ROW || k == VL_UI_BOX || k == VL_UI_CARD || k == VL_UI_CANVAS;
}

static inline float vl_ui_eff_flex(const VlUiNode *n) {
    if (n->flex > 0.0f) return n->flex;
    if (n->kind == VL_UI_SPACER && n->height < 0.0f && n->width < 0.0f) return 1.0f;
    if ((n->kind == VL_UI_SCROLL || n->kind == VL_UI_VIEWPORT3D) && n->height < 0.0f) return 1.0f;
    return 0.0f;
}

static inline void vl_ui_measure_node(VlUiCtx *ui, int id, VlUiMeasure *m) {
    VlUiNode *n = &ui->nodes[id];
    float cw = 0.0f, ch = 0.0f;
    int child_cnt = 0;

    for (int c = n->first_child; c >= 0; c = ui->nodes[c].next_sibling) {
        vl_ui_measure_node(ui, c, m);
        if (n->kind == VL_UI_ROW) {
            cw += m->mw[c];
            if (m->mh[c] > ch) ch = m->mh[c];
        } else if (n->kind == VL_UI_STACK) {
            if (m->mw[c] > cw) cw = m->mw[c];
            if (m->mh[c] > ch) ch = m->mh[c];
        } else {
            if (m->mw[c] > cw) cw = m->mw[c];
            ch += m->mh[c];
        }
        child_cnt++;
    }
    if (child_cnt > 1 && n->gap > 0.0f) {
        if (n->kind == VL_UI_ROW) cw += n->gap * (float)(child_cnt - 1);
        else if (n->kind != VL_UI_STACK) ch += n->gap * (float)(child_cnt - 1);
    }

    float pad2 = n->padding * 2.0f;
    float est_w = 0.0f, est_h = 0.0f;
    size_t tlen = strlen(n->text.s);

    switch (n->kind) {
        case VL_UI_COLUMN:
        case VL_UI_ROW:
        case VL_UI_STACK:
        case VL_UI_BOX:
        case VL_UI_CARD:
        case VL_UI_SCROLL:
            est_w = cw + pad2;
            est_h = ch + pad2;
            if (n->kind == VL_UI_SCROLL && est_h > 220.0f) est_h = 220.0f;
            break;
        case VL_UI_SPACER:
            est_w = 0.0f; est_h = 0.0f;
            break;
        case VL_UI_TEXT: {
            float cw_est = n->font_size * (n->bold ? 0.61f : 0.55f);
            est_w = (float)tlen * cw_est + 6.0f;
            est_h = n->font_size * 1.40f;
            break;
        }
        case VL_UI_BUTTON:
            est_w = (float)tlen * n->font_size * 0.58f + 30.0f;
            est_h = fmaxf(38.0f, n->font_size * 1.55f + 14.0f);
            break;
        case VL_UI_INPUT:
            est_w = 180.0f;
            est_h = 42.0f;
            break;
        case VL_UI_TOGGLE:
            est_w = 48.0f;
            est_h = 28.0f;
            break;
        case VL_UI_SLIDER:
            est_w = 150.0f;
            est_h = 30.0f;
            break;
        case VL_UI_PROGRESS:
            est_w = 140.0f;
            est_h = 12.0f;
            break;
        case VL_UI_BADGE:
            est_w = (float)tlen * (n->font_size * 0.56f) + 20.0f;
            est_h = fmaxf(26.0f, n->font_size * 1.4f + 8.0f);
            break;
        case VL_UI_CANVAS:
            est_w = 240.0f;
            est_h = 180.0f;
            break;
        case VL_UI_VIEWPORT3D:
            est_w = ui->viewport_w;
            est_h = ui->viewport_h;
            break;
    }
    m->mw[id] = (n->width > 0.0f) ? n->width : est_w;
    m->mh[id] = (n->height > 0.0f) ? n->height : est_h;
}

static inline void vl_ui_arrange_node(VlUiCtx *ui, int id, const VlUiMeasure *m,
                                        float x, float y, float w, float h) {
    VlUiNode *n = &ui->nodes[id];
    n->x = x; n->y = y; n->w = w; n->h = h;
    if (!vl_ui_is_container_kind(n->kind) || n->first_child < 0) return;

    float pad = n->padding;
    float ix = x + pad, iy = y + pad;
    float iw = fmaxf(0.0f, w - 2.0f * pad);
    float ih = fmaxf(0.0f, h - 2.0f * pad);

    if (n->kind == VL_UI_STACK) {
        for (int c = n->first_child; c >= 0; c = ui->nodes[c].next_sibling) {
            float cw = (ui->nodes[c].width > 0.0f) ? ui->nodes[c].width : iw;
            float ch = (ui->nodes[c].height > 0.0f) ? ui->nodes[c].height : ih;
            vl_ui_arrange_node(ui, c, m, ix, iy, cw, ch);
        }
        return;
    }

    bool is_row = (n->kind == VL_UI_ROW);
    float main_avail = is_row ? iw : ih;
    float cross_avail = is_row ? ih : iw;

    int cnt = 0;
    float fixed_sum = 0.0f;
    float flex_sum = 0.0f;
    float shrink_pool = 0.0f;
    for (int c = n->first_child; c >= 0; c = ui->nodes[c].next_sibling) {
        float fl = vl_ui_eff_flex(&ui->nodes[c]);
        if (fl > 0.0f) flex_sum += fl;
        else {
            float sz = is_row ? m->mw[c] : m->mh[c];
            fixed_sum += sz;
            if (is_row && vl_ui_is_row_shrinkable(ui->nodes[c].kind)) shrink_pool += sz;
        }
        cnt++;
    }
    float gap_total = (cnt > 1) ? n->gap * (float)(cnt - 1) : 0.0f;
    float raw_extra = main_avail - fixed_sum - gap_total;
    float overflow = (is_row && raw_extra < 0.0f) ? (-raw_extra) : 0.0f;
    float extra = raw_extra > 0.0f ? raw_extra : 0.0f;

    float cur_main = 0.0f;
    float gap = n->gap;
    if (flex_sum <= 0.0f && extra > 0.0f) {
        if (n->justify == VL_JUSTIFY_CENTER) cur_main = extra * 0.5f;
        else if (n->justify == VL_JUSTIFY_END) cur_main = extra;
        else if (n->justify == VL_JUSTIFY_BETWEEN && cnt > 1) gap = n->gap + extra / (float)(cnt - 1);
    }

    if (n->kind == VL_UI_SCROLL) {
        float total_c_h = fixed_sum + gap_total;
        float max_scroll = fmaxf(0.0f, total_c_h - ih);
        if (ui->scroll_y < 0.0f) ui->scroll_y = 0.0f;
        if (ui->scroll_y > max_scroll) ui->scroll_y = max_scroll;
        cur_main -= ui->scroll_y;
    }

    for (int c = n->first_child; c >= 0; c = ui->nodes[c].next_sibling) {
        VlUiNode *cn = &ui->nodes[c];
        float fl = vl_ui_eff_flex(cn);
        float c_main = (fl > 0.0f && flex_sum > 0.0f)
            ? (extra * (fl / flex_sum))
            : (is_row ? m->mw[c] : m->mh[c]);
        if (is_row && fl <= 0.0f && overflow > 0.0f && shrink_pool > 0.0f && vl_ui_is_row_shrinkable(cn->kind)) {
            float cut = overflow * (c_main / shrink_pool);
            c_main = fmaxf(fminf(c_main, 24.0f), c_main - cut);
        }

        float want_cross = is_row ? m->mh[c] : m->mw[c];
        float c_cross = want_cross;
        bool explicit_cross = is_row ? (cn->height > 0.0f) : (cn->width > 0.0f);
        bool auto_stretch = !explicit_cross &&
            (n->align == VL_ALIGN_STRETCH ||
             (!is_row && (cn->kind == VL_UI_COLUMN || cn->kind == VL_UI_ROW || cn->kind == VL_UI_CARD ||
                          cn->kind == VL_UI_BOX || cn->kind == VL_UI_SCROLL || cn->kind == VL_UI_INPUT ||
                          cn->kind == VL_UI_SLIDER || cn->kind == VL_UI_PROGRESS || cn->kind == VL_UI_STACK ||
                          (cn->kind == VL_UI_BUTTON && n->kind == VL_UI_BOX))));
        if (auto_stretch && n->align != VL_ALIGN_CENTER && n->align != VL_ALIGN_END) {
            c_cross = cross_avail;
        }
        if (c_cross > cross_avail && n->kind != VL_UI_SCROLL) c_cross = cross_avail;

        float cross_off = 0.0f;
        if (n->align == VL_ALIGN_CENTER) cross_off = (cross_avail - c_cross) * 0.5f;
        else if (n->align == VL_ALIGN_END) cross_off = cross_avail - c_cross;

        if (is_row) vl_ui_arrange_node(ui, c, m, ix + cur_main, iy + cross_off, c_main, c_cross);
        else        vl_ui_arrange_node(ui, c, m, ix + cross_off, iy + cur_main, c_cross, c_main);
        cur_main += c_main + gap;
    }
}

static inline void vl_ui_layout(VlUiCtx *ui) {
    if (ui->count <= 0) return;
    VlUiMeasure m;
    int roots[32], rcnt = 0;
    for (int i = 0; i < ui->count; i++) {
        if (ui->nodes[i].parent < 0) {
            vl_ui_measure_node(ui, i, &m);
            if (rcnt < 32) roots[rcnt++] = i;
        }
    }
    if (rcnt == 1) {
        vl_ui_arrange_node(ui, roots[0], &m, 0.0f, 0.0f, ui->viewport_w, ui->viewport_h);
    } else if (rcnt > 1) {
        float y = 0.0f;
        for (int i = 0; i < rcnt; i++) {
            float rh = m.mh[roots[i]];
            if (i + 1 == rcnt && y + rh < ui->viewport_h) rh = ui->viewport_h - y;
            vl_ui_arrange_node(ui, roots[i], &m, 0.0f, y, ui->viewport_w, rh);
            y += rh;
        }
    }
}

/* ---------------- Paint Emission ---------------- */
static inline void vl_paint_push(VlUiPaintList *pl, VlUiPaintCmd cmd) {
    if (pl->count < VL_UI_MAX_PAINT) pl->cmds[pl->count++] = cmd;
}

static inline void vl_ui_emit_node_paint(const VlUiCtx *ui, int id, VlUiPaintList *pl, VlCanvasDrawFn draw_canvas) {
    const VlUiNode *n = &ui->nodes[id];
    switch (n->kind) {
        case VL_UI_COLUMN:
        case VL_UI_ROW:
        case VL_UI_STACK:
        case VL_UI_BOX:
        case VL_UI_CARD:
        case VL_UI_SCROLL: {
            bool draw_bg = n->has_bg || (n->kind == VL_UI_CARD);
            if (draw_bg) {
                vl_vec4 bg = n->has_bg ? n->bg : vl_rgba(0.10f, 0.14f, 0.22f, 0.88f);
                float rad = n->radius > 0.0f ? n->radius : (n->kind == VL_UI_CARD ? 12.0f : 0.0f);
                vl_paint_push(pl, (VlUiPaintCmd){
                    .kind = VL_PAINT_RECT, .x = n->x, .y = n->y, .w = n->w, .h = n->h, .r = rad,
                    .color = bg, .has_border = (n->kind == VL_UI_CARD),
                    .border_color = vl_rgba(0.58f, 0.65f, 0.78f, 0.18f)
                });
            }
            if (n->kind == VL_UI_SCROLL) {
                vl_paint_push(pl, (VlUiPaintCmd){ .kind = VL_PAINT_CLIP_PUSH, .x = n->x, .y = n->y, .w = n->w, .h = n->h });
            }
            for (int c = n->first_child; c >= 0; c = ui->nodes[c].next_sibling) {
                vl_ui_emit_node_paint(ui, c, pl, draw_canvas);
            }
            if (n->kind == VL_UI_SCROLL) {
                vl_paint_push(pl, (VlUiPaintCmd){ .kind = VL_PAINT_CLIP_POP });
            }
            break;
        }
        case VL_UI_SPACER:
        case VL_UI_VIEWPORT3D:
            break;
        case VL_UI_TEXT: {
            vl_str txt = n->text;
            float char_w = fmaxf(5.0f, n->font_size * (n->bold ? 0.58f : 0.54f));
            size_t tlen = strlen(txt.s);
            if (n->w > 12.0f && (float)tlen * char_w > n->w + 4.0f) {
                size_t keep = (size_t)fmaxf(1.0f, floorf((n->w - char_w * 2.0f) / char_w));
                if (keep + 3 < sizeof(txt.s) && keep < tlen) {
                    txt.s[keep] = '.'; txt.s[keep + 1] = '.'; txt.s[keep + 2] = '.'; txt.s[keep + 3] = '\0';
                }
            }
            vl_paint_push(pl, (VlUiPaintCmd){ .kind = VL_PAINT_CLIP_PUSH, .x = n->x, .y = n->y, .w = n->w, .h = n->h });
            vl_paint_push(pl, (VlUiPaintCmd){
                .kind = VL_PAINT_TEXT, .x = n->x, .y = n->y, .w = n->w, .h = n->h,
                .font_size = n->font_size, .bold = n->bold, .align_center = false,
                .color = n->has_color ? n->color : vl_rgba(0.95f, 0.97f, 1.0f, 1.0f),
                .text = txt
            });
            vl_paint_push(pl, (VlUiPaintCmd){ .kind = VL_PAINT_CLIP_POP });
            break;
        }
        case VL_UI_BUTTON: {
            vl_vec4 bg = n->has_bg ? n->bg : vl_rgba(0.024f, 0.839f, 0.627f, 1.0f);
            if (ui->active_uid == n->widget_uid) {
                bg.x *= 0.82f; bg.y *= 0.82f; bg.z *= 0.82f;
            }
            vl_vec4 fg = n->has_color ? n->color : vl_rgba(0.03f, 0.07f, 0.10f, 1.0f);
            float rad = n->radius > 0.0f ? n->radius : 10.0f;
            vl_paint_push(pl, (VlUiPaintCmd){
                .kind = VL_PAINT_RECT, .x = n->x, .y = n->y, .w = n->w, .h = n->h, .r = rad, .color = bg
            });
            vl_paint_push(pl, (VlUiPaintCmd){
                .kind = VL_PAINT_TEXT, .x = n->x, .y = n->y, .w = n->w, .h = n->h,
                .font_size = n->font_size, .bold = true, .align_center = true, .color = fg, .text = n->text
            });
            break;
        }
        case VL_UI_INPUT: {
            bool foc = (ui->focused_uid == n->widget_uid);
            vl_vec4 bg = n->has_bg ? n->bg : vl_rgba(0.06f, 0.09f, 0.16f, 0.94f);
            vl_vec4 bdr = foc ? vl_rgba(0.024f, 0.839f, 0.627f, 1.0f) : vl_rgba(0.58f, 0.65f, 0.78f, 0.35f);
            float rad = n->radius > 0.0f ? n->radius : 10.0f;
            vl_paint_push(pl, (VlUiPaintCmd){
                .kind = VL_PAINT_RECT, .x = n->x, .y = n->y, .w = n->w, .h = n->h, .r = rad,
                .color = bg, .has_border = true, .border_color = bdr
            });
            bool empty = (n->text.s[0] == '\0');
            vl_str disp = empty ? (foc ? vl_str_from("|") : n->placeholder) : (foc ? vl_str_fmt("%s|", n->text.s) : n->text);
            vl_vec4 tcol = empty ? vl_rgba(0.55f, 0.62f, 0.72f, 1.0f) : (n->has_color ? n->color : vl_rgba(0.96f, 0.98f, 1.0f, 1.0f));
            float tw = fmaxf(0.0f, n->w - 20.0f);
            vl_paint_push(pl, (VlUiPaintCmd){ .kind = VL_PAINT_CLIP_PUSH, .x = n->x + 8.0f, .y = n->y, .w = tw + 4.0f, .h = n->h });
            vl_paint_push(pl, (VlUiPaintCmd){
                .kind = VL_PAINT_TEXT, .x = n->x + 12.0f, .y = n->y, .w = tw, .h = n->h,
                .font_size = n->font_size, .bold = false, .align_center = false, .color = tcol, .text = disp
            });
            vl_paint_push(pl, (VlUiPaintCmd){ .kind = VL_PAINT_CLIP_POP });
            break;
        }
        case VL_UI_TOGGLE: {
            bool on = n->bind_bool ? *n->bind_bool : (n->value_f > 0.5f);
            float bw = fminf(n->w, 48.0f), bh = 26.0f;
            float bx = n->x, by = n->y + (n->h - bh) * 0.5f;
            vl_vec4 tr = on ? (n->has_color ? n->color : vl_rgba(0.024f, 0.839f, 0.627f, 1.0f)) : vl_rgba(0.22f, 0.28f, 0.38f, 1.0f);
            vl_paint_push(pl, (VlUiPaintCmd){
                .kind = VL_PAINT_RECT, .x = bx, .y = by, .w = bw, .h = bh, .r = bh * 0.5f, .color = tr
            });
            vl_paint_push(pl, (VlUiPaintCmd){
                .kind = VL_PAINT_CIRCLE, .x = on ? (bx + bw - 13.0f) : (bx + 13.0f), .y = by + bh * 0.5f, .r = 10.0f,
                .color = vl_rgba(1.0f, 1.0f, 1.0f, 1.0f)
            });
            break;
        }
        case VL_UI_SLIDER: {
            float val = n->bind_float ? *n->bind_float : n->value_f;
            float span = (n->max_val > n->min_val) ? (n->max_val - n->min_val) : 1.0f;
            float t = vl_clamp((val - n->min_val) / span, 0.0f, 1.0f);
            float ty = n->y + n->h * 0.5f - 3.0f;
            vl_paint_push(pl, (VlUiPaintCmd){
                .kind = VL_PAINT_RECT, .x = n->x, .y = ty, .w = n->w, .h = 6.0f, .r = 3.0f,
                .color = vl_rgba(0.24f, 0.30f, 0.40f, 1.0f)
            });
            vl_vec4 fill = n->has_color ? n->color : vl_rgba(0.024f, 0.839f, 0.627f, 1.0f);
            vl_paint_push(pl, (VlUiPaintCmd){
                .kind = VL_PAINT_RECT, .x = n->x, .y = ty, .w = fmaxf(6.0f, n->w * t), .h = 6.0f, .r = 3.0f,
                .color = fill
            });
            vl_paint_push(pl, (VlUiPaintCmd){
                .kind = VL_PAINT_CIRCLE, .x = n->x + n->w * t, .y = ty + 3.0f, .r = 9.0f,
                .color = vl_rgba(0.98f, 0.99f, 1.0f, 1.0f)
            });
            break;
        }
        case VL_UI_PROGRESS: {
            float span = (n->max_val > n->min_val) ? (n->max_val - n->min_val) : 1.0f;
            float t = vl_clamp((n->value_f - n->min_val) / span, 0.0f, 1.0f);
            float ph = fmaxf(8.0f, n->h);
            vl_vec4 fill = n->has_color ? n->color : vl_rgba(0.024f, 0.839f, 0.627f, 1.0f);
            vl_paint_push(pl, (VlUiPaintCmd){
                .kind = VL_PAINT_RECT, .x = n->x, .y = n->y, .w = n->w, .h = ph, .r = ph * 0.5f,
                .color = vl_rgba(0.20f, 0.25f, 0.35f, 0.85f)
            });
            if (t > 0.001f) {
                vl_paint_push(pl, (VlUiPaintCmd){
                    .kind = VL_PAINT_RECT, .x = n->x, .y = n->y, .w = n->w * t, .h = ph, .r = ph * 0.5f, .color = fill
                });
            }
            break;
        }
        case VL_UI_BADGE: {
            vl_vec4 bg = n->has_bg ? n->bg : vl_rgba(0.024f, 0.839f, 0.627f, 1.0f);
            vl_vec4 fg = n->has_color ? n->color : vl_rgba(0.03f, 0.07f, 0.10f, 1.0f);
            vl_paint_push(pl, (VlUiPaintCmd){
                .kind = VL_PAINT_RECT, .x = n->x, .y = n->y, .w = n->w, .h = n->h, .r = n->h * 0.5f, .color = bg
            });
            vl_paint_push(pl, (VlUiPaintCmd){
                .kind = VL_PAINT_TEXT, .x = n->x, .y = n->y, .w = n->w, .h = n->h,
                .font_size = n->font_size, .bold = true, .align_center = true, .color = fg, .text = n->text
            });
            break;
        }
        case VL_UI_CANVAS: {
            vl_paint_push(pl, (VlUiPaintCmd){ .kind = VL_PAINT_CLIP_PUSH, .x = n->x, .y = n->y, .w = n->w, .h = n->h });
            if (n->has_bg) {
                vl_paint_push(pl, (VlUiPaintCmd){
                    .kind = VL_PAINT_RECT, .x = n->x, .y = n->y, .w = n->w, .h = n->h, .r = n->radius, .color = n->bg
                });
            }
            if (draw_canvas) {
                g_vl_scene.draw2d_count = 0;
                draw_canvas(n->action_id, n->w, n->h);
                for (int di = 0; di < g_vl_scene.draw2d_count; di++) {
                    const VlDrawCmd2D *d = &g_vl_scene.draws2d[di];
                    if (d->kind == VL_DRAW2D_RECT) {
                        vl_paint_push(pl, (VlUiPaintCmd){
                            .kind = VL_PAINT_RECT, .x = n->x + d->x, .y = n->y + d->y, .w = d->w, .h = d->h, .color = d->color
                        });
                    } else if (d->kind == VL_DRAW2D_CIRCLE) {
                        vl_paint_push(pl, (VlUiPaintCmd){
                            .kind = VL_PAINT_CIRCLE, .x = n->x + d->x, .y = n->y + d->y, .r = d->r, .color = d->color
                        });
                    } else if (d->kind == VL_DRAW2D_LINE) {
                        vl_paint_push(pl, (VlUiPaintCmd){
                            .kind = VL_PAINT_LINE, .x = n->x + d->x, .y = n->y + d->y, .w = n->x + d->w, .h = n->y + d->h, .r = d->r, .color = d->color
                        });
                    } else if (d->kind == VL_DRAW2D_TEXT) {
                        vl_paint_push(pl, (VlUiPaintCmd){
                            .kind = VL_PAINT_TEXT, .x = n->x + d->x, .y = n->y + d->y, .w = n->w, .h = d->font_size * 1.4f,
                            .font_size = d->font_size, .color = d->color, .text = d->text
                        });
                    }
                }
            }
            vl_paint_push(pl, (VlUiPaintCmd){ .kind = VL_PAINT_CLIP_POP });
            break;
        }
    }
}

static inline bool vl_ui_pt_in(const VlUiNode *n, float px, float py) {
    return px >= n->x && px <= (n->x + n->w) && py >= n->y && py <= (n->y + n->h);
}

static inline void vl_ui_emit_tooltip(const VlUiCtx *ui, VlUiPaintList *pl) {
    if (ui->hover_magic != VL_UI_HOVER_MAGIC) return;
    const VlUiNode *hit = NULL;
    for (int i = ui->count - 1; i >= 0; i--) {
        const VlUiNode *n = &ui->nodes[i];
        if (n->tooltip.s[0] != '\0' && vl_ui_pt_in(n, ui->hover_x, ui->hover_y)) {
            hit = n;
            break;
        }
    }
    if (!hit) return;

    vl_str lines[4];
    int lcnt = 0;
    size_t max_chars = 0;
    const char *p = hit->tooltip.s;
    while (lcnt < 4) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len >= sizeof(lines[0].s)) len = sizeof(lines[0].s) - 1;
        memcpy(lines[lcnt].s, p, len);
        lines[lcnt].s[len] = '\0';
        if (len > max_chars) max_chars = len;
        lcnt++;
        if (!nl || nl[1] == '\0') break;
        p = nl + 1;
    }
    if (lcnt == 0) return;

    float max_tw = fminf(440.0f, ui->viewport_w - 24.0f);
    if (max_tw < 160.0f) max_tw = 160.0f;
    float tw = (float)max_chars * 6.5f + 24.0f;
    if (tw < 160.0f) tw = 160.0f;
    if (tw > max_tw) tw = max_tw;

    float line_h = 17.0f;
    float pad_y = 9.0f;
    float th = (float)lcnt * line_h + pad_y * 2.0f + (lcnt > 1 ? 2.0f : 0.0f);

    float tx = hit->x + hit->w * 0.5f - tw * 0.5f;
    float max_tx = ui->viewport_w - tw - 12.0f;
    if (tx > max_tx) tx = max_tx;
    if (tx < 12.0f) tx = 12.0f;

    float ty = hit->y + hit->h + 8.0f;
    if (ty + th > ui->viewport_h - 12.0f) {
        ty = hit->y - th - 8.0f;
        if (ty < 12.0f) ty = 12.0f;
    }

    vl_paint_push(pl, (VlUiPaintCmd){
        .kind = VL_PAINT_RECT, .x = tx + 2.0f, .y = ty + 3.0f, .w = tw, .h = th, .r = 9.0f,
        .color = vl_rgba(0.0f, 0.0f, 0.0f, 0.45f)
    });
    vl_paint_push(pl, (VlUiPaintCmd){
        .kind = VL_PAINT_RECT, .x = tx, .y = ty, .w = tw, .h = th, .r = 8.0f,
        .color = vl_rgba(0.059f, 0.090f, 0.165f, 0.98f),
        .has_border = true, .border_color = vl_rgba(0.220f, 0.741f, 0.973f, 0.55f)
    });

    for (int li = 0; li < lcnt; li++) {
        bool is_title = (li == 0 && lcnt > 1);
        vl_paint_push(pl, (VlUiPaintCmd){
            .kind = VL_PAINT_TEXT,
            .x = tx + 12.0f,
            .y = ty + pad_y + (float)li * line_h + (li > 0 ? 2.0f : 0.0f),
            .w = tw - 24.0f,
            .h = line_h,
            .font_size = is_title ? 12.0f : 11.5f,
            .bold = is_title,
            .color = is_title ? vl_rgba(0.973f, 0.980f, 0.988f, 1.0f) : vl_rgba(0.796f, 0.835f, 0.882f, 1.0f),
            .text = lines[li]
        });
    }
}

static inline void vl_ui_emit_paint(const VlUiCtx *ui, VlUiPaintList *pl, VlCanvasDrawFn draw_canvas) {
    pl->count = 0;
    for (int i = 0; i < ui->count; i++) {
        if (ui->nodes[i].parent < 0) vl_ui_emit_node_paint(ui, i, pl, draw_canvas);
    }
    vl_ui_emit_tooltip(ui, pl);
}

/* ---------------- Interactive Hit-Testing ---------------- */

static inline bool vl_ui_pointer_down(VlUiCtx *ui, float px, float py, VlActionDispatchFn dispatch) {
    ui->active_uid = 0;
    bool hit_input = false;
    for (int i = ui->count - 1; i >= 0; i--) {
        VlUiNode *n = &ui->nodes[i];
        if (!vl_ui_pt_in(n, px, py)) continue;
        if (n->kind == VL_UI_BUTTON && n->has_action) {
            ui->active_uid = n->widget_uid;
            ui->focused_uid = 0;
            if (dispatch) dispatch(n->action_id, n->action_arg);
            return true;
        }
        if (n->kind == VL_UI_TOGGLE && n->bind_bool) {
            *n->bind_bool = !(*n->bind_bool);
            ui->focused_uid = 0;
            return true;
        }
        if (n->kind == VL_UI_SLIDER && n->bind_float) {
            ui->active_uid = n->widget_uid;
            ui->focused_uid = 0;
            float t = vl_clamp((px - n->x) / fmaxf(n->w, 1.0f), 0.0f, 1.0f);
            *n->bind_float = n->min_val + t * (n->max_val - n->min_val);
            return true;
        }
        if (n->kind == VL_UI_INPUT) {
            ui->focused_uid = n->widget_uid;
            hit_input = true;
            return true;
        }
    }
    if (!hit_input) ui->focused_uid = 0;
    return false;
}

static inline bool vl_ui_pointer_move(VlUiCtx *ui, float px, float py) {
    (void)py;
    if (ui->active_uid == 0) return false;
    for (int i = ui->count - 1; i >= 0; i--) {
        VlUiNode *n = &ui->nodes[i];
        if (n->widget_uid == ui->active_uid && n->kind == VL_UI_SLIDER && n->bind_float) {
            float t = vl_clamp((px - n->x) / fmaxf(n->w, 1.0f), 0.0f, 1.0f);
            *n->bind_float = n->min_val + t * (n->max_val - n->min_val);
            return true;
        }
    }
    return false;
}

static inline void vl_ui_pointer_up(VlUiCtx *ui) {
    ui->active_uid = 0;
}

static inline void vl_ui_pointer_hover(VlUiCtx *ui, float px, float py) {
    ui->hover_magic = VL_UI_HOVER_MAGIC;
    ui->hover_x = px;
    ui->hover_y = py;
}

static inline void vl_ui_pointer_leave(VlUiCtx *ui) {
    ui->hover_magic = 0;
}

static inline VlUiNode *vl_ui_find_focused_input(VlUiCtx *ui) {
    if (ui->focused_uid <= 0) return NULL;
    for (int i = 0; i < ui->count; i++) {
        if (ui->nodes[i].widget_uid == ui->focused_uid && ui->nodes[i].kind == VL_UI_INPUT) {
            return &ui->nodes[i];
        }
    }
    return NULL;
}

static inline bool vl_ui_handle_text_char(VlUiCtx *ui, int ch) {
    VlUiNode *n = vl_ui_find_focused_input(ui);
    if (!n || !n->bind_str) return false;
    size_t len = strlen(n->bind_str->s);
    if (ch == 8 || ch == 127) { /* Backspace / Delete */
        if (len > 0) n->bind_str->s[len - 1] = '\0';
        return true;
    }
    if (ch >= 32 && ch < 127 && len + 1 < sizeof(n->bind_str->s)) {
        n->bind_str->s[len] = (char)ch;
        n->bind_str->s[len + 1] = '\0';
        return true;
    }
    return false;
}

#endif /* VL_UI_H */
