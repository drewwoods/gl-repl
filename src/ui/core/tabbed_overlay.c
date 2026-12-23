/*
 * ui_tabbed_overlay.c -- Modal tabbed text overlay renderer.
 *
 * Generic two-column tabbed reference card. See ui_tabbed_overlay.h
 * for the input struct and column-split convention.
 */
#include "ui/core/tabbed_overlay.h"
#include "ui/core/gl_2d.h"
#include "ui/core/metrics.h"
#include "ui/core/theme.h"

#include "config.h"

#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Row layout: source lines -> word-wrapped visual rows                */

/* Items alternate between two grays: the base text tokens, and those
 * tokens lifted this far toward white (0 = no striping, 1 = white). */
#define OVERLAY_STRIPE_LEFT_LIFT  1.00f
#define OVERLAY_STRIPE_RIGHT_LIFT 0.40f

/* Blank columns between an item's left text and its description. */
#define OVERLAY_COL_GAP  2
/* A span is copied to a NUL-terminated stack buffer to draw it. */
#define OVERLAY_MAX_COLS (MAX_LINE_LEN - 1)

typedef enum {
    OVERLAY_ROW_BLANK = 0,
    OVERLAY_ROW_DIVIDER,  /* leading 0x13: accent label + rule */
    OVERLAY_ROW_HEADER,   /* starts in column 0 */
    OVERLAY_ROW_PROSE,    /* 1-3 space indent, no '\t' */
    OVERLAY_ROW_CODE,     /* 4+ space indent, no '\t' */
    OVERLAY_ROW_ITEM      /* has a '\t': left text + description */
} OverlayRowKind;

typedef struct {
    const char *text;
    int         len;
    int         col;
} OverlaySpan;

typedef struct {
    OverlayRowKind kind;
    int            stripe;       /* 0/1, alternates per ITEM */
    OverlaySpan    left, right;  /* len 0 = nothing on this side */
} OverlayRow;

/* Yields the visual rows of one tab in order. This is the only place a
 * source line turns into rows, so the scroll bound counts exactly what
 * the renderer draws. */
typedef struct {
    const char *const *lines;    /* next unread source line */
    int                cols, tab_stop;
    OverlayRowKind     kind;
    int                stripe;
    int                left_col;
    const char        *left, *left_end;    /* not yet placed */
    const char        *right, *right_end;
} OverlayRowWalk;

/* Length of s[0..len) without its trailing spaces. */
static int overlay_rtrim(const char *s, int len) {
    while (len > 0 && s[len - 1] == ' ') len--;
    return len;
}

/* Column where descriptions start: just past the widest left text, so
 * they align down the whole tab. Capped so one long signature cannot
 * squeeze every description; a left text past the cap gets its
 * description on the row below instead. */
static int overlay_tab_stop(const char *const *lines, int cols) {
    int widest = 0;
    int cap = cols * 2 / 5;
    for (; *lines; lines++) {
        const char *tab = strchr(*lines, '\t');
        if (!tab) continue;
        int len = overlay_rtrim(*lines, (int)(tab - *lines));
        if (len > widest) widest = len;
    }
    widest += OVERLAY_COL_GAP;
    return widest < cap ? widest : cap;
}

/* Take the next wrapped piece of [*p, end), at most `cols` wide. Breaks
 * at spaces; a single word wider than that (a URL) is split. This is
 * prose wrapping - text_layout.c's breaks prefer commas, for code. */
static OverlaySpan overlay_take_span(const char **p, const char *end,
                                     int cols, int col) {
    OverlaySpan span = { *p, (int)(end - *p), col };
    if (cols < 1) cols = 1;
    if (span.len > cols) {
        int brk = cols;
        while (brk > 0 && span.text[brk] != ' ') brk--;
        span.len = brk > 0 ? brk : cols;
    }
    *p += span.len;
    while (*p != end && **p == ' ') (*p)++;
    span.len = overlay_rtrim(span.text, span.len);
    return span;
}

static void overlay_walk_load_line(OverlayRowWalk *w, const char *s) {
    const char *tab = strchr(s, '\t');
    const char *end = s + strlen(s);
    int indent = (int)strspn(s, " ");

    w->right = w->right_end = end;
    if ((unsigned char)s[0] == 0x13) {
        w->kind = OVERLAY_ROW_DIVIDER;
        s++;
    } else if (tab) {
        w->kind = OVERLAY_ROW_ITEM;
        w->right = tab + 1 + strspn(tab + 1, " ");
        end = tab;
    } else if (s[indent] == '\0') {
        w->kind = OVERLAY_ROW_BLANK;
    } else if (indent == 0) {
        w->kind = OVERLAY_ROW_HEADER;
    } else {
        w->kind = indent >= 4 ? OVERLAY_ROW_CODE : OVERLAY_ROW_PROSE;
    }
    w->left = s + indent;
    w->left_end = s + overlay_rtrim(s, (int)(end - s));
    if (w->left > w->left_end) w->left = w->left_end;
    w->left_col = indent < w->cols ? indent : 0;

    /* A blank left column continues the item above, so it keeps that
     * item's stripe. Every section starts on the same stripe. */
    if (w->kind == OVERLAY_ROW_ITEM) {
        if (w->left != w->left_end) w->stripe = !w->stripe;
    } else if (w->kind != OVERLAY_ROW_PROSE && w->kind != OVERLAY_ROW_CODE) {
        w->stripe = 1;
    }
}

static OverlayRowWalk overlay_walk_begin(const char *const *lines,
                                         int cols, int tab_stop) {
    OverlayRowWalk w;
    memset(&w, 0, sizeof(w));
    w.lines = lines;
    w.cols = cols;
    w.tab_stop = tab_stop;
    w.stripe = 1;
    return w;
}

static int overlay_walk_next(OverlayRowWalk *w, OverlayRow *row) {
    if (w->left == w->left_end && w->right == w->right_end) {
        if (!*w->lines) return 0;
        overlay_walk_load_line(w, *w->lines++);
    }
    memset(row, 0, sizeof(*row));
    row->kind = w->kind;
    row->stripe = w->stripe;
    if (w->left != w->left_end) {
        row->left = overlay_take_span(&w->left, w->left_end,
                                      w->cols - w->left_col, w->left_col);
        if (w->left != w->left_end ||
            row->left.col + row->left.len + OVERLAY_COL_GAP > w->tab_stop)
            return 1;   /* description starts on the next row */
    }
    if (w->right != w->right_end)
        row->right = overlay_take_span(&w->right, w->right_end,
                                       w->cols - w->tab_stop, w->tab_stop);
    return 1;
}

/* ------------------------------------------------------------------ */

/* Layout geometry derived purely from viewport + active-tab wrapped
 * row count. The renderer and the input hit-test/clamp helpers both go
 * through overlay_compute_geom() so they can never disagree about
 * where the panel, tab bar, and scroll bounds actually are. */
typedef struct {
    int hx, hy, hw, hh;       /* panel rect (GL bottom-left origin) */
    int title_h, tab_bar_h;
    int pad_top, pad_bot;
    int content_h, visible_lines, max_scroll;
    int num_tabs;
    int cols, tab_stop;       /* text columns, description column */
    int n_rows;               /* wrapped rows in the active tab */
    int tab_y, tab_w;         /* tab-bar band + per-tab width */
} OverlayGeom;

static int overlay_active_tab_idx(const UiOverlayState *in) {
    int num_tabs = in->content->tab_count;
    int tab_idx = in->tab_idx;
    if (tab_idx < 0) tab_idx = 0;
    if (tab_idx >= num_tabs) tab_idx = num_tabs - 1;
    return tab_idx;
}

static int overlay_compute_geom(const UiOverlayState *in, OverlayGeom *g) {
    if (!in || !in->content || in->content->tab_count <= 0) return 0;
    int num_tabs = in->content->tab_count;
    const char *const *text =
        in->content->tabs[overlay_active_tab_idx(in)].lines;
    if (!text) return 0;

    int win_w = in->viewport_w;
    int win_h = in->viewport_h;
    /* Five or more tabs get a wider card: this keeps every label and hit
     * target comfortably visible without changing compact overlays. */
    if (num_tabs >= 5) {
        g->hx = win_w / 8;
        g->hw = win_w * 3 / 4;
    } else {
        g->hx = win_w / 6;
        g->hw = win_w * 2 / 3;
    }
    g->hy = win_h / 12;
    g->hh = win_h * 5 / 6;
    g->tab_bar_h = LINE_H + 2;
    g->title_h   = LINE_H + 4;
    g->pad_top   = g->title_h + g->tab_bar_h + 6;
    g->pad_bot   = 20;
    g->content_h = g->hh - g->pad_top - g->pad_bot;
    g->visible_lines = g->content_h / LINE_H;
    if (g->visible_lines < 1) g->visible_lines = 1;
    g->cols = (g->hw - 2 * MENU_TEXT_INSET_X) / FONT_SMALL_W;
    if (g->cols < 1) g->cols = 1;
    if (g->cols > OVERLAY_MAX_COLS) g->cols = OVERLAY_MAX_COLS;
    g->tab_stop = overlay_tab_stop(text, g->cols);
    g->n_rows = 0;
    OverlayRowWalk walk = overlay_walk_begin(text, g->cols, g->tab_stop);
    OverlayRow row;
    while (overlay_walk_next(&walk, &row)) g->n_rows++;
    g->max_scroll = g->n_rows - g->visible_lines;
    if (g->max_scroll < 0) g->max_scroll = 0;
    g->num_tabs = num_tabs;
    g->tab_y = g->hy + g->hh - g->title_h - g->tab_bar_h;
    g->tab_w = g->hw / num_tabs;
    return 1;
}

int ui_tabbed_overlay_max_scroll(const UiOverlayState *in) {
    OverlayGeom g;
    if (!overlay_compute_geom(in, &g)) return 0;
    return g.max_scroll;
}

UiOverlayHit ui_tabbed_overlay_hit_test(const UiOverlayState *in,
                                        int mx, int my) {
    UiOverlayHit hit = { UI_OVERLAY_HIT_OUTSIDE, -1, 0 };
    OverlayGeom g;
    if (!in || !in->visible) return hit;
    if (!overlay_compute_geom(in, &g)) return hit;
    hit.max_scroll = g.max_scroll;

    /* GLUT mouse is top-left origin; the panel rect is GL y-up. */
    int gy = in->viewport_h - my;
    if (mx < g.hx || mx > g.hx + g.hw || gy < g.hy || gy > g.hy + g.hh)
        return hit;

    if (gy >= g.tab_y && gy <= g.tab_y + g.tab_bar_h && g.tab_w > 0) {
        int t = (mx - g.hx) / g.tab_w;
        if (t >= 0 && t < g.num_tabs) {
            hit.kind = UI_OVERLAY_HIT_TAB;
            hit.tab  = t;
            return hit;
        }
    }
    hit.kind = UI_OVERLAY_HIT_BODY;
    return hit;
}

int ui_tabbed_overlay_tab_point(const UiOverlayState *in, int tab_idx,
                                int *mx, int *my) {
    OverlayGeom g;
    if (!in || !in->visible) return 0;
    if (!overlay_compute_geom(in, &g)) return 0;
    if (tab_idx < 0 || tab_idx >= g.num_tabs || g.tab_w <= 0) return 0;
    if (mx) *mx = g.hx + tab_idx * g.tab_w + g.tab_w / 2;
    if (my) *my = in->viewport_h - (g.tab_y + g.tab_bar_h / 2);
    return 1;
}

static void overlay_draw_span(const OverlaySpan *span, int tx, int ty) {
    char buf[OVERLAY_MAX_COLS + 1];
    if (span->len <= 0) return;
    memcpy(buf, span->text, (size_t)span->len);
    buf[span->len] = '\0';
    gl2d_draw_string((float)(tx + span->col * FONT_SMALL_W), (float)ty,
                     buf, FONT_SMALL);
}

/* Item text colour. Every other item is a lighter gray, so neighbouring
 * items (and which rows belong to one) read apart. */
static void overlay_item_clr(UiThemeToken base, int stripe, float lift) {
    const float *c = ui_rgba(base);
    const float *w = ui_rgba(UI_TOK_TEXT_ON_HILITE);
    float k = stripe ? lift : 0.0f;
    glColor4f(c[0] + (w[0] - c[0]) * k,
              c[1] + (w[1] - c[1]) * k,
              c[2] + (w[2] - c[2]) * k, c[3]);
}

void ui_tabbed_overlay_render(const UiOverlayState *in) {
    if (!in || !in->visible) return;
    if (!in->content || in->content->tab_count <= 0) return;

    const UiOverlayContent *content = in->content;
    OverlayGeom g;
    if (!overlay_compute_geom(in, &g)) return;

    int tab_idx = overlay_active_tab_idx(in);
    int scroll  = in->scroll;

    const char *const *text = content->tabs[tab_idx].lines;
    if (!text) return;

    int num_tabs      = g.num_tabs;
    int n_rows        = g.n_rows;
    int hx = g.hx, hy = g.hy, hw = g.hw, hh = g.hh;
    int tab_bar_h     = g.tab_bar_h;
    int title_h       = g.title_h;
    int pad_top       = g.pad_top;
    int pad_bot       = g.pad_bot;
    int content_h     = g.content_h;
    int visible_lines = g.visible_lines;
    int max_scroll    = g.max_scroll;

    int win_w = in->viewport_w;
    int win_h = in->viewport_h;
    gl2d_begin(win_w, win_h);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    /* Clamp scroll for display (the session is clamped on input). */
    if (scroll > max_scroll) scroll = max_scroll;
    if (scroll < 0) scroll = 0;

    /* Background - shared raised-panel surface (config menu / dropdown) */
    ui_clr_a(UI_TOK_RAISED, 0.98f);
    glRectf((float)hx, (float)hy, (float)hx + (float)hw, (float)hy + (float)hh);

    /* Border - shared panel border */
    ui_clr(UI_TOK_BORDER);
    glBegin(GL_LINE_LOOP);
    glVertex2f((float)hx,        (float)hy);
    glVertex2f((float)(hx + hw), (float)hy);
    glVertex2f((float)(hx + hw), (float)(hy + hh));
    glVertex2f((float)hx,        (float)(hy + hh));
    glEnd();

    /* --- Title bar --- */
    {
        int title_y = hy + hh - title_h;
        /* Title bar separator */
        ui_clr(UI_TOK_DIVIDER);
        glBegin(GL_LINES);
        glVertex2f((float)hx,        (float)title_y);
        glVertex2f((float)(hx + hw), (float)title_y);
        glEnd();

        /* Title text - dim, left-aligned like config menu section headers */
        const char *title = content->title ? content->title : "";
        ui_clr(UI_TOK_TEXT_SECTION);
        gl2d_draw_string((float)(hx + MENU_TEXT_INSET_X), (float)(title_y + 4), title, FONT_SMALL);

        /* Tab switch hint right-aligned */
        const char *nav_hint = "Left/Right: switch tabs";
        int nh_x = hx + hw - (int)strlen(nav_hint) * FONT_SMALL_W - 14;
        ui_clr_a(UI_TOK_TEXT_MUTED, 0.70f);
        gl2d_draw_string((float)nh_x, (float)(title_y + 4), nav_hint, FONT_SMALL);
    }

    /* --- Tab bar --- */
    {
        /* Use the geom's tab band/width (same formula as
         * overlay_compute_geom) so render and hit-test can't drift -
         * the single-source-of-truth invariant in the OverlayGeom doc. */
        int tab_y  = g.tab_y;
        int tab_w  = g.tab_w;

        /* Tab bar background */
        ui_clr(UI_TOK_SUNKEN);
        glRectf((float)hx, (float)tab_y, (float)hx + (float)hw, (float)tab_y + (float)tab_bar_h);

        for (int t = 0; t < num_tabs; t++) {
            int tx_tab = hx + t * tab_w;
            if (t == tab_idx) {
                /* Active tab: bottom accent bar + bright label */
                ui_clr_a(UI_TOK_ACCENT, 0.85f);
                glRectf((float)tx_tab, (float)tab_y, (float)tx_tab + (float)tab_w, (float)tab_y + 2.0f);
                ui_clr(UI_TOK_TEXT_PRIMARY);
            } else {
                ui_clr(UI_TOK_TEXT_MUTED);
            }
            const char *label = content->tabs[t].label ? content->tabs[t].label : "";
            int lbl_len = (int)strlen(label);
            int lbl_x   = tx_tab + (tab_w - lbl_len * FONT_SMALL_W) / 2;
            gl2d_draw_string((float)lbl_x, (float)(tab_y + 3), label, FONT_SMALL);
        }

        /* Separator line below tab bar */
        ui_clr(UI_TOK_DIVIDER);
        glBegin(GL_LINES);
        glVertex2f((float)hx,        (float)tab_y);
        glVertex2f((float)(hx + hw), (float)tab_y);
        glEnd();
    }

    /* --- Content --- */
    {
        int scissor_x = hx + 1;
        int scissor_y = hy + pad_bot;
        int scissor_w = hw - 2;
        int scissor_h = content_h;
        int have_scissor = (scissor_w > 0 && scissor_h > 0);

        if (scissor_w < 0) scissor_w = 0;
        if (scissor_h < 0) scissor_h = 0;

        if (have_scissor) {
            glEnable(GL_SCISSOR_TEST);
            glScissor(scissor_x, scissor_y, scissor_w, scissor_h);
        } else {
            glDisable(GL_SCISSOR_TEST);
        }
    }
    int tx       = hx + MENU_TEXT_INSET_X;
    int ty_start = hy + hh - pad_top - LINE_H + 3;

    OverlayRowWalk walk = overlay_walk_begin(text, g.cols, g.tab_stop);
    OverlayRow row;
    for (int i = 0; i < scroll + visible_lines + 1 &&
                    overlay_walk_next(&walk, &row); i++) {
        if (i < scroll) continue;
        int ty = ty_start - (i - scroll) * LINE_H;
        if (ty < hy + pad_bot - LINE_H) break;

        switch (row.kind) {
        case OVERLAY_ROW_BLANK:
            break;
        case OVERLAY_ROW_DIVIDER: {
            /* Titled divider: label at the left in accent, then a thin
             * rule out to the right edge. Groups long help tabs into
             * titled sections. */
            char label[OVERLAY_MAX_COLS + 1];
            memcpy(label, row.left.text, (size_t)row.left.len);
            label[row.left.len] = '\0';
            ui_clr_a(UI_TOK_ACCENT, 0.95f);
            gl2d_draw_string((float)tx, (float)ty, label, FONT_MONO);
            /* Rule from just past the label to the right edge, tinted
             * with the accent so it reads as one titled divider. y is
             * the glyph baseline, so nudge up ~1/3 the cap height to
             * cross the label's vertical midline. Label uses the larger
             * FONT_MONO (FONT_W / FONT_H metrics) for extra weight. */
            float rule_x0 = (float)(tx + (row.left.len ? row.left.len * FONT_W + 8 : 0));
            float rule_x1 = (float)(hx + hw - MENU_TEXT_INSET_X);
            float rule_y  = (float)ty + (float)FONT_H * 0.34f;
            if (rule_x1 > rule_x0) {
                ui_clr_a(UI_TOK_ACCENT, 0.35f);
                glRectf(rule_x0, rule_y, rule_x1, rule_y + 1.0f);
            }
            break;
        }
        case OVERLAY_ROW_HEADER:
            /* Section header - dim gray-blue like config menu */
            ui_clr(UI_TOK_TEXT_SECTION);
            overlay_draw_span(&row.left, tx, ty);
            break;
        case OVERLAY_ROW_PROSE:
            ui_clr(UI_TOK_TEXT_PRIMARY);
            overlay_draw_span(&row.left, tx, ty);
            break;
        case OVERLAY_ROW_CODE:
            ui_clr_a(UI_TOK_ACCENT, 0.90f);
            overlay_draw_span(&row.left, tx, ty);
            break;
        case OVERLAY_ROW_ITEM:
            overlay_item_clr(UI_TOK_TEXT_PRIMARY, row.stripe,
                             OVERLAY_STRIPE_LEFT_LIFT);
            overlay_draw_span(&row.left, tx, ty);
            overlay_item_clr(UI_TOK_TEXT_MUTED, row.stripe,
                             OVERLAY_STRIPE_RIGHT_LIFT);
            overlay_draw_span(&row.right, tx, ty);
            break;
        }
    }

    glDisable(GL_SCISSOR_TEST);

    /* Scroll indicator (only if content overflows) */
    if (n_rows > visible_lines) {
        int bar_x   = hx + hw - 8;
        int bar_top = hy + hh - pad_top;
        int bar_h   = content_h;
        float frac  = (float)visible_lines / (float)n_rows;
        float pos   = (float)scroll / (float)n_rows;
        int thumb_h = (int)(bar_h * frac);
        if (thumb_h < 12) thumb_h = 12;
        int thumb_y = bar_top - (int)(bar_h * pos) - thumb_h;

        /* Track */
        ui_clr_a(UI_TOK_DIVIDER, 0.60f);
        glRectf((float)bar_x, (float)(bar_top - bar_h), (float)bar_x + 4.0f, (float)(bar_top - bar_h) + (float)bar_h);

        /* Thumb - #888 */
        ui_clr_a(UI_TOK_TEXT_MUTED, 0.80f);
        glRectf((float)bar_x, (float)thumb_y, (float)bar_x + 4.0f, (float)thumb_y + (float)thumb_h);

        /* Scroll hint at bottom */
        if (scroll < max_scroll) {
            char hint[32];
            snprintf(hint, sizeof(hint), "v %d more v",
                     n_rows - scroll - visible_lines);
            int hint_x = hx + (hw - (int)strlen(hint) * FONT_SMALL_W) / 2;
            ui_clr_a(UI_TOK_TEXT_MUTED, 0.50f);
            gl2d_draw_string((float)hint_x, (float)(hy + 4), hint, FONT_SMALL);
        }
    }

    glDisable(GL_BLEND);
    gl2d_end();
}
