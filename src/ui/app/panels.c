/*
 * ui_panels.c - Code-panel delegation, scene status banner, and top-level
 * overlay-priority hit routing.
 */
#include "ui/app/panels.h"

#include "config.h"
#include "ui/subsystems/color_picker.h"
#include "ui/subsystems/tour_hud.h"
#include "ui/app/numeric_swatch.h"
#include "ui/app/overlay_layout.h"
#include "ui/core/gl_2d.h"
#include "ui/app/layout.h"
#include "ui/app/menu_bar.h"
#include "ui/core/metrics.h"
#include "ui/app/repl_code_panel.h"
#include "ui/app/scene_tabs.h"
#include "ui/core/theme.h"
#include "ui/subsystems/variable_panel.h"
#include "ui/app/variable_panel_view.h"
#include "ui/support/assign_plot.h"
#include "ui/support/console.h"
#include "ui/support/cpuprof.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* Status / modal-strip surfaces draw from the theme token table
 * (theme.h bucket 1) like the rest of the chrome: neutral RAISED /
 * BORDER surfaces, severity carried by the dot / text / edge stripe
 * (UI_TOK_ACCENT for INFO, UI_TOK_STATUS_ERR[_TEXT] for ERROR) rather
 * than by a colored band. The modal prompt strip rides the
 * accent-derived tokens so it stays visually "modal" but re-tints with
 * the active scheme. */

/* Alpha the translucent bottom-band surfaces render at (banner, bell
 * button, history list) - slightly see-through over the scene, same
 * value the old hardcoded palette used. */
#define STATUS_SURFACE_ALPHA 0.95f
/* Width of the UI_TOK_STATUS_ERR edge stripe on the banner's leading
 * (left) edge - the "unmissable" error cue now that the band itself
 * is neutral. */
#define STATUS_ERR_STRIPE_W 3.0f

void ui_panels_render_code_panel(const UiRenderSnapshot *snap,
                                 UiCodePanelOutput *out) {
    ui_repl_code_panel_render_with_chrome(snap, out);
}

/* Geometry the bottom-bar strip helpers compute once at open. Callers
 * keep it on the stack across the begin / paint / extra-draws / close
 * sequence. Defined here so the three strip clients (modal-prompt
 * bar, status banner) all reach for the same shape. */
typedef struct {
    int sc_x, sc_y, sc_w, sc_h;
    int bar_y, bar_h;
    int text_y;
} StatusStripFrame;

/* Compute the strip geometry, set up gl2d + blend. Returns 0 (no
 * draw) on a degenerate scene rect - callers should bail without
 * a matching close, matching `gl2d_begin` lifetime. */
static int status_strip_begin(const UiRenderSnapshot *snap,
                              StatusStripFrame *f) {
    ui_layout_scene_rect(&f->sc_x, &f->sc_y, &f->sc_w, &f->sc_h);
    if (f->sc_w <= 0 || f->sc_h <= 0)
        return 0;
    f->bar_h  = STATUSBAR_H;
    f->bar_y  = f->sc_y;
    f->text_y = f->bar_y + (f->bar_h - FONT_SMALL_H) / 2 + 1;
    gl2d_begin(snap->viewport.window_w, snap->viewport.window_h);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    return 1;
}

/* Paint the strip background rectangle plus its top rule. Both
 * colors carry their own alpha. Caller can layer text / badges /
 * etc. afterward before `status_strip_end`. */
static void status_strip_paint_bar(const StatusStripFrame *f,
                                   const float bg[4],
                                   const float rule[4]) {
    glColor4fv(bg);
    glRectf((float)f->sc_x, (float)f->bar_y,
            (float)(f->sc_x + f->sc_w), (float)(f->bar_y + f->bar_h));
    glColor4fv(rule);
    glBegin(GL_LINES);
    glVertex2f((float)f->sc_x, (float)(f->bar_y + f->bar_h));
    glVertex2f((float)(f->sc_x + f->sc_w), (float)(f->bar_y + f->bar_h));
    glEnd();
}

static void status_strip_end(void) {
    glDisable(GL_BLEND);
    gl2d_end();
}

static void draw_modal_strip(const UiRenderSnapshot *snap,
                             const char *msg, int msg_len, int max_buf) {
    StatusStripFrame f;
    int tx, max_px, max_chars;
    char trunc[320];

    if (!status_strip_begin(snap, &f))
        return;
    status_strip_paint_bar(&f, ui_rgba(UI_TOK_ACCENT_GLOW_BG),
                           ui_rgba(UI_TOK_ACCENT));

    tx = f.sc_x + CODE_MARGIN_X;
    max_px = f.sc_w - 2 * CODE_MARGIN_X;
    max_chars = max_px / FONT_SMALL_W;
    if (max_chars < 8)
        max_chars = 8;
    if (max_chars > max_buf - 1)
        max_chars = max_buf - 1;
    if (msg_len > max_chars) {
        snprintf(trunc, sizeof(trunc), "%.*s", max_chars, msg);
        msg = trunc;
    }
    ui_clr(UI_TOK_TEXT_ON_HILITE);
    gl2d_draw_string((float)tx, (float)f.text_y, msg, FONT_SMALL);

    status_strip_end();
}

/* --- Recent-message ("messages") button + history list --- */

enum {
    MSGBTN_PAD_X       = 8,    /* button inset each side */
    BELL_ICON_W        = 12,   /* bell glyph footprint */
    BELL_ICON_H        = 13,
    BELL_GAP           = 5,    /* gap between bell and the count */
    MSGLIST_ROW_H      = LINE_H,
    MSGLIST_PAD        = 4,    /* inner padding around the list text block */
    MSGLIST_MAX_ROWS   = UI_STATUS_HISTORY_CAP,   /* visible rows cap, also clamped to fit */
    MSGLIST_MIN_W      = 200,
    MSGLIST_MAX_W      = 460,
};

/* STATUS_ANIM_OPEN_FRAMES / STATUS_ANIM_CLOSE_FRAMES (the telescope-out /
 * collapse-in durations) live beside UI_STATUS_MESSAGE_TTL in
 * ui/app/state_types.h, since they carve up that same ttl window. */

/* Build the bell's count label (number only) into buf. */
static void status_history_button_label(const UiRenderSnapshot *snap,
                                         char *buf, int cap) {
    snprintf(buf, (size_t)cap, "%d", snap->status_history.count);
}

int ui_panels_status_history_button_rect(const UiRenderSnapshot *snap,
                                          int *x, int *y, int *w, int *h) {
    int sc_x, sc_y, sc_w, sc_h;
    int bw, bh;
    char label[32];

    if (!snap)
        return 0;
    /* Nothing to show until at least one message has been recorded; the
     * ring is session-retained, so once it appears the button stays. */
    if (snap->status_history.count <= 0)
        return 0;
    /* The modal prompt strips own the bottom band; no button while active. */
    if (snap->rename_active || snap->file_prompt_active || snap->app_modal_active)
        return 0;

    ui_layout_scene_rect(&sc_x, &sc_y, &sc_w, &sc_h);
    if (sc_w <= 0 || sc_h <= 0)
        return 0;

    status_history_button_label(snap, label, (int)sizeof(label));
    bw = 2 * MSGBTN_PAD_X + BELL_ICON_W + BELL_GAP
         + (int)strlen(label) * FONT_SMALL_W;
    bh = STATUSBAR_H;
    if (bw > sc_w)
        bw = sc_w;

    if (x) *x = sc_x + sc_w - bw;     /* flush to the scene's right edge */
    if (y) *y = sc_y;                 /* sits in the status-bar band */
    if (w) *w = bw;
    if (h) *h = bh;
    return 1;
}

/* List rect (OpenGL bottom-left coords), grown upward from the button.
 * Returns the number of visible rows (0 when empty / no room). */
static int status_history_list_rect(const UiRenderSnapshot *snap,
                                     int *x, int *y, int *w, int *h,
                                     int *visible_rows) {
    int bx, by, bw, bh;
    int sc_x, sc_y, sc_w, sc_h;
    int count, vis, room_rows, lw, lh, lx, ly;

    if (!ui_panels_status_history_button_rect(snap, &bx, &by, &bw, &bh))
        return 0;
    ui_layout_scene_rect(&sc_x, &sc_y, &sc_w, &sc_h);

    count = snap->status_history.count;
    if (count <= 0)
        return 0;

    vis = count;
    if (vis > MSGLIST_MAX_ROWS)
        vis = MSGLIST_MAX_ROWS;
    /* Clamp to the space above the bar so the list never grows off-screen. */
    room_rows = (sc_y + sc_h - (by + bh) - 2 * MSGLIST_PAD) / MSGLIST_ROW_H;
    if (room_rows < 1)
        room_rows = 1;
    if (vis > room_rows)
        vis = room_rows;

    lw = MSGLIST_MAX_W;
    if (lw > sc_w - 2 * CODE_MARGIN_X)
        lw = sc_w - 2 * CODE_MARGIN_X;
    if (lw < MSGLIST_MIN_W)
        lw = MSGLIST_MIN_W;
    lh = vis * MSGLIST_ROW_H + 2 * MSGLIST_PAD;

    lx = bx + bw - lw;                /* right-align list under the button */
    if (lx < sc_x)
        lx = sc_x;
    ly = by + bh;                     /* directly above the button */

    if (x) *x = lx;
    if (y) *y = ly;
    if (w) *w = lw;
    if (h) *h = lh;
    if (visible_rows) *visible_rows = vis;
    return vis;
}

/* Transient-banner animation state, derived from the live status ttl.
 * `ext` is the eased telescope factor (0 = collapsed into the bell, 1 =
 * fully extended); `pulse` peaks while the bell is actively emitting /
 * swallowing a message; `tilt` is the damped ring-wiggle in degrees. */
typedef struct {
    int   active;
    float ext;
    float pulse;
    float tilt;
} StatusAnim;

static float status_smoothstep(float x) {
    if (x <= 0.0f) return 0.0f;
    if (x >= 1.0f) return 1.0f;
    return x * x * (3.0f - 2.0f * x);
}

static StatusAnim status_anim_from(const UiStatusState *s) {
    StatusAnim a = { 0, 0.0f, 0.0f, 0.0f };
    float open_t, close_t, w_open, w_close;
    const float PI = 3.14159265f;

    if (s->ttl <= 0 || !s->text[0])
        return a;
    a.active = 1;

    /* Open is driven by `age` (frames since the message first appeared,
     * refresh-stable) and close by the remaining `ttl`, so a re-emitted
     * message stays fully extended instead of restarting the animation. */
    open_t  = (float)s->age  / (float)STATUS_ANIM_OPEN_FRAMES;
    close_t = (float)s->ttl  / (float)STATUS_ANIM_CLOSE_FRAMES;
    if (open_t  > 1.0f) open_t  = 1.0f;
    if (close_t > 1.0f) close_t = 1.0f;

    /* Extension is gated by whichever phase is mid-transition. */
    a.ext   = status_smoothstep(open_t < close_t ? open_t : close_t);
    /* Pulse: strong right as the bar leaves (open_t~0) and re-enters
     * (close_t~0) the bell, quiet during the hold. */
    a.pulse = (1.0f - open_t) > (1.0f - close_t)
                  ? (1.0f - open_t) : (1.0f - close_t);
    /* Damped sinusoid wiggle over each transition. */
    w_open  = sinf(open_t * 4.0f * PI) * (1.0f - open_t);
    w_close = sinf(close_t * 4.0f * PI) * (1.0f - close_t);
    a.tilt  = (w_open + w_close) * 9.0f;
    return a;
}

/* Draw a small bell glyph filled in the current GL color, body centered on
 * cx with its rim at ry, height h. The bell is rotated by `tilt` degrees
 * about its top crown to fake a ring. */
static void status_draw_bell(float cx, float ry, float w, float h,
                             float tilt) {
    /* Silhouette, rim -> up the right side -> crown -> down the left. */
    const float ox[11] = { 0.62f, 0.62f, 0.50f, 0.42f, 0.30f,
                           0.00f, -0.30f, -0.42f, -0.50f, -0.62f, -0.62f };
    const float oy[11] = { 0.00f, 0.06f, 0.18f, 0.55f, 0.92f,
                           1.00f, 0.92f, 0.55f, 0.18f, 0.06f, 0.00f };
    float px[11], py[11];
    int i;

    glPushMatrix();
    glTranslatef(cx, ry + h, 0.0f);   /* pivot at the crown */
    glRotatef(tilt, 0.0f, 0.0f, 1.0f);
    glTranslatef(-cx, -(ry + h), 0.0f);

    for (i = 0; i < 11; i++) {
        px[i] = cx + ox[i] * (w * 0.5f);
        py[i] = ry + oy[i] * h;
    }

    /* Filled body: fan from a point inside the silhouette (star-shaped). */
    glBegin(GL_TRIANGLE_FAN);
    glVertex2f(cx, ry + 0.35f * h);
    for (i = 0; i < 11; i++)
        glVertex2f(px[i], py[i]);
    glVertex2f(px[0], py[0]);
    glEnd();

    /* Crown knob + clapper dot. */
    glRectf(cx - 1.0f, ry + h - 1.0f, cx + 1.0f, ry + h + 1.5f);
    glRectf(cx - 1.5f, ry - 2.5f, cx + 1.5f, ry - 0.5f);

    glPopMatrix();
}

/* Draw the persistent messages bell + count. While a message is animating
 * the bell glows in the message hue and rings. At rest it stays error-red
 * while an unread ERROR is in the ring (so a buried failure remains
 * visible after the banner collapses); opening the list marks it read
 * and the bell returns to muted. */
static void status_history_render_button(const UiRenderSnapshot *snap,
                                         StatusAnim anim) {
    int bx, by, bw, bh;
    char label[32];
    const float *rest;
    float cx, ry, glow;
    float bell[3];
    int text_x, text_y, i;
    int hist_err;

    if (!ui_panels_status_history_button_rect(snap, &bx, &by, &bw, &bh))
        return;

    status_history_button_label(snap, label, (int)sizeof(label));
    ui_clr_a((snap->status_history.open || anim.active)
                 ? UI_TOK_MENU_LABEL_HOVER_BG : UI_TOK_RAISED,
             STATUS_SURFACE_ALPHA);
    glRectf((float)bx, (float)by, (float)(bx + bw), (float)(by + bh));
    ui_clr(UI_TOK_BORDER);
    glBegin(GL_LINE_LOOP);
    glVertex2f((float)bx + 0.5f, (float)by + 0.5f);
    glVertex2f((float)(bx + bw) - 0.5f, (float)by + 0.5f);
    glVertex2f((float)(bx + bw) - 0.5f, (float)(by + bh) - 0.5f);
    glVertex2f((float)bx + 0.5f, (float)(by + bh) - 0.5f);
    glEnd();

    /* Bell hue: rest muted, or error-red while an unread ERROR is in
     * the ring. Warm toward the live message color while it animates
     * (accent for INFO, error red for ERROR), brightened by the pulse. */
    int ry_i = by + (bh - BELL_ICON_H) / 2 + 1;
    cx = (float)(bx + MSGBTN_PAD_X) + BELL_ICON_W * 0.5f;
    ry = (float)ry_i;
    glow = anim.active ? (0.45f + 0.55f * anim.pulse) : 0.0f;
    hist_err = ui_status_history_has_unread_error(&snap->status_history);
    rest = hist_err ? ui_rgba(UI_TOK_STATUS_ERR_TEXT)
                    : ui_rgba(UI_TOK_TEXT_MUTED);
    {
        const float *hue = (snap->status.kind == UI_STATUS_ERROR)
                               ? ui_rgba(UI_TOK_STATUS_ERR_TEXT)
                               : ui_rgba(UI_TOK_ACCENT);
        for (i = 0; i < 3; i++)
            bell[i] = rest[i] + (hue[i] - rest[i]) * glow;
    }

    /* Sound ring when the bell is emitting: a faint arc expanding off the
     * crown, alpha tracking the pulse. */
    if (anim.pulse > 0.02f) {
        float r = 5.0f + 6.0f * (1.0f - anim.pulse);
        glColor4f(bell[0], bell[1], bell[2], 0.5f * anim.pulse);
        glBegin(GL_LINE_STRIP);
        for (i = 0; i <= 8; i++) {
            float ang = (-0.35f + 1.4f * (float)i / 8.0f) * 3.14159265f;
            glVertex2f(cx + cosf(ang) * r, ry + BELL_ICON_H * 0.55f + sinf(ang) * r);
        }
        glEnd();
    }

    glColor4f(bell[0], bell[1], bell[2], 1.0f);
    status_draw_bell(cx, ry, (float)BELL_ICON_W, (float)BELL_ICON_H, anim.tilt);

    text_x = bx + MSGBTN_PAD_X + BELL_ICON_W + BELL_GAP;
    text_y = by + (bh - FONT_SMALL_H) / 2 + 1;
    ui_clr(hist_err ? UI_TOK_STATUS_ERR_TEXT : UI_TOK_TEXT_MUTED);
    gl2d_draw_string((float)text_x, (float)text_y, label, FONT_SMALL);
}

/* Draw the inline history list when the toggle is open. Newest entry sits
 * at the bottom (just above the button); older rows stack upward, dimmed
 * by age. ERROR entries take the error text hue, INFO the primary. */
static void status_history_render_list(const UiRenderSnapshot *snap) {
    const UiStatusHistory *hist = &snap->status_history;
    int lx, ly, lw, lh, vis;
    int max_chars, r;

    if (!hist->open)
        return;
    vis = status_history_list_rect(snap, &lx, &ly, &lw, &lh, NULL);
    if (vis <= 0)
        return;

    ui_clr_a(UI_TOK_RAISED, STATUS_SURFACE_ALPHA);
    glRectf((float)lx, (float)ly, (float)(lx + lw), (float)(ly + lh));
    ui_clr(UI_TOK_BORDER);
    glBegin(GL_LINE_LOOP);
    glVertex2f((float)lx + 0.5f, (float)ly + 0.5f);
    glVertex2f((float)(lx + lw) - 0.5f, (float)ly + 0.5f);
    glVertex2f((float)(lx + lw) - 0.5f, (float)(ly + lh) - 0.5f);
    glVertex2f((float)lx + 0.5f, (float)(ly + lh) - 0.5f);
    glEnd();

    max_chars = (lw - 2 * MSGLIST_PAD) / FONT_SMALL_W;
    if (max_chars < 8)
        max_chars = 8;
    if (max_chars > REPL_STATUS_TEXT_MAX - 16)
        max_chars = REPL_STATUS_TEXT_MAX - 16;

    /* r = 0 is the newest, drawn on the bottom row just above the button. */
    for (r = 0; r < vis; r++) {
        int ordinal = hist->count - 1 - r;
        int idx = ui_status_history_index(hist, ordinal);
        const UiStatusEntry *e;
        const float *fg;
        float dim;
        int ty;
        char line[REPL_STATUS_TEXT_MAX];

        if (idx < 0)
            continue;
        e = &hist->entries[idx];
        fg = (e->kind == UI_STATUS_ERROR) ? ui_rgba(UI_TOK_STATUS_ERR_TEXT)
                                          : ui_rgba(UI_TOK_TEXT_PRIMARY);
        /* Newest at full strength; older rows fade toward 0.45 alpha. */
        dim = 1.0f - 0.55f * ((float)r / (float)(vis > 1 ? vis - 1 : 1));

        if (e->dup_count > 1)
            snprintf(line, sizeof(line), "%.*s (x%u)",
                     max_chars - 8, e->text, e->dup_count);
        else
            snprintf(line, sizeof(line), "%.*s", max_chars, e->text);

        ty = ly + MSGLIST_PAD + (vis - 1 - r) * MSGLIST_ROW_H
             + (MSGLIST_ROW_H - FONT_SMALL_H) / 2;
        glColor4f(fg[0], fg[1], fg[2], dim);
        gl2d_draw_string((float)(lx + MSGLIST_PAD), (float)ty, line, FONT_SMALL);
    }
}

/* Classify a pointer over the messages button / open list. item_idx == 1
 * is the button (toggle); item_idx == 0 is the open list body (consume so
 * the click doesn't fall through to the scene behind it). */
static UiHit status_history_hit_test(const UiRenderSnapshot *snap,
                                     int mx, int my) {
    UiHit h = ui_hit_none();
    int win_h = snap->viewport.window_h;
    int ry = win_h - my;
    int bx, by, bw, bh;

    if (ui_panels_status_history_button_rect(snap, &bx, &by, &bw, &bh) &&
        mx >= bx && mx < bx + bw && ry >= by && ry < by + bh) {
        h.kind = UI_HIT_STATUS_HISTORY;
        h.item_idx = 1;
        return h;
    }

    if (snap->status_history.open) {
        int lx, ly, lw, lh;
        if (status_history_list_rect(snap, &lx, &ly, &lw, &lh, NULL) > 0 &&
            mx >= lx && mx < lx + lw && ry >= ly && ry < ly + lh) {
            h.kind = UI_HIT_STATUS_HISTORY;
            h.item_idx = 0;
            return h;
        }
    }
    return h;
}

/* 8x13 eighth-note pixel glyph, drawn via glBitmap in the current GL
 * color: GLUT bitmap fonts are ASCII-only, so a literal UTF-8 note in
 * the message text would render as multi-byte garbage. Rows are
 * bottom-first (OpenGL bitmap order), MSB = leftmost pixel; the cell
 * matches the FONT_SMALL 8x13 metrics so it sits inline with the text.
 * (x, y) is the bottom-left of the cell, like a glRasterPos'd glyph. */
static void status_draw_note_bitmap(float x, float y) {
    static const GLubyte k_note_bits[13] = {
        0x60, /* row 0 .##..... */
        0xF0, /* row 1 ####.... */
        0xF0, /* row 2 ####.... */
        0xF0, /* row 3 ####.... */
        0x70, /* row 4 .###.... */
        0x10, /* row 5 ...#.... */
        0x10, /* row 6 ...#.... */
        0x10, /* row 7 ...#.... */
        0x12, /* row 8 ...#..#. */
        0x12, /* row 9 ...#..#. */
        0x14, /* row 10 ...#.#.. */
        0x18, /* row 11 ...##... */
        0x10  /* row 12 ...#.... */
    };
    GLint align;
    /* Bitmap rows honor GL_UNPACK_ALIGNMENT (default 4 would read the
     * 1-byte rows on a 4-byte stride); pin to 1 and restore. */
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glRasterPos2f(x, y);
    glBitmap(8, 13, 0.0f, 0.0f, 0.0f, 0.0f, k_note_bits);
    glPixelStorei(GL_UNPACK_ALIGNMENT, align);
}

/* Telescoping transient status banner. It grows out of the bell's left
 * edge toward the scene's left edge as `anim.ext` rises; the leading (left)
 * edge alpha lerps with the extension so the strip appears to stream out of
 * the bell and, on expiry, collapse back into it. */
static void status_banner_render(const UiRenderSnapshot *snap,
                                 StatusAnim anim) {
    int sc_x, sc_y, sc_w, sc_h;
    int bx, by, bw, bh;
    const float *bg_rgb, *edge_rgb, *fg_rgb, *dot_rgb;
    float right, left_full, rev_left, y0, y1;
    float bg_a, lead_a, ta;
    int tx, text_y, dot_cx, dot_cy, max_px, max_chars, n, i;
    int is_err;
    char msg[REPL_STATUS_TEXT_MAX];

    if (!anim.active || anim.ext <= 0.002f)
        return;
    if (!ui_panels_status_history_button_rect(snap, &bx, &by, &bw, &bh))
        return;
    ui_layout_scene_rect(&sc_x, &sc_y, &sc_w, &sc_h);
    if (sc_w <= 0 || sc_h <= 0)
        return;

    /* Neutral band in every severity; the dot / text (and, for ERROR,
     * the leading-edge stripe) carry the semantic hue. */
    is_err   = snap->status.kind == UI_STATUS_ERROR;
    bg_rgb   = ui_rgba(UI_TOK_RAISED);
    edge_rgb = ui_rgba(UI_TOK_BORDER);
    fg_rgb   = is_err ? ui_rgba(UI_TOK_STATUS_ERR_TEXT)
                      : ui_rgba(UI_TOK_TEXT_PRIMARY);
    dot_rgb  = is_err ? ui_rgba(UI_TOK_STATUS_ERR_TEXT)
                      : ui_rgba(UI_TOK_ACCENT);

    right     = (float)bx;                       /* banner abuts the bell */
    left_full = (float)sc_x;
    rev_left  = right - anim.ext * (right - left_full);
    y0 = (float)sc_y;
    y1 = (float)(sc_y + STATUSBAR_H);

    bg_a   = 0.82f;
    lead_a = bg_a * anim.ext;                    /* faint moving leading edge */
    ta     = anim.ext;                           /* whole-bar fade-in */

    /* Background: horizontal alpha gradient - faint at the leading edge,
     * solid where it meets the bell. */
    glBegin(GL_QUADS);
    glColor4f(bg_rgb[0], bg_rgb[1], bg_rgb[2], lead_a);
    glVertex2f(rev_left, y0);
    glVertex2f(rev_left, y1);
    glColor4f(bg_rgb[0], bg_rgb[1], bg_rgb[2], bg_a);
    glVertex2f(right, y1);
    glVertex2f(right, y0);
    glEnd();

    /* Top rule, matching the gradient. */
    glBegin(GL_LINES);
    glColor4f(edge_rgb[0], edge_rgb[1], edge_rgb[2], anim.ext * anim.ext);
    glVertex2f(rev_left, y1);
    glColor4f(edge_rgb[0], edge_rgb[1], edge_rgb[2], anim.ext);
    glVertex2f(right, y1);
    glEnd();

    /* ERROR: solid stripe on the leading edge so failures stay
     * unmissable on the neutral band. Rides the telescope with the
     * leading edge's alpha. */
    if (is_err) {
        const float *st = ui_rgba(UI_TOK_STATUS_ERR);
        glColor4f(st[0], st[1], st[2], lead_a);
        glRectf(rev_left, y0, rev_left + STATUS_ERR_STRIPE_W, y1);
    }

    /* Severity dot at the text's left margin; MUSIC swaps it for the
     * eighth-note glyph on the text baseline. */
    tx     = sc_x + CODE_MARGIN_X + 10;
    text_y = sc_y + (STATUSBAR_H - FONT_SMALL_H) / 2 + 1;
    dot_cx = sc_x + CODE_MARGIN_X + 3;
    dot_cy = sc_y + STATUSBAR_H / 2;
    glColor4f(dot_rgb[0], dot_rgb[1], dot_rgb[2], ta);
    if (snap->status.kind == UI_STATUS_MUSIC) {
        status_draw_note_bitmap((float)(dot_cx - 4), (float)text_y);
    } else {
        glBegin(GL_TRIANGLE_FAN);
        glVertex2f((float)dot_cx, (float)dot_cy);
        for (i = 0; i <= 12; i++) {
            float ang = (float)i * (6.2831853f / 12.0f);
            glVertex2f((float)dot_cx + cosf(ang) * 3.0f,
                       (float)dot_cy + sinf(ang) * 3.0f);
        }
        glEnd();
    }

    /* Message text, truncated to the room left of the bell. */
    max_px = bx - 8 - tx;
    max_chars = max_px / FONT_SMALL_W;
    if (max_chars < 8)
        max_chars = 8;
    if (max_chars > 255)
        max_chars = 255;
    n = (int)strlen(snap->status.text);
    if (n > max_chars)
        snprintf(msg, sizeof(msg), "%.*s...", max_chars - 3, snap->status.text);
    else
        snprintf(msg, sizeof(msg), "%s", snap->status.text);
    glColor4f(fg_rgb[0], fg_rgb[1], fg_rgb[2], ta);
    gl2d_draw_string((float)tx, (float)text_y, msg, FONT_SMALL);
}

void ui_panels_render_scene_status(const UiRenderSnapshot *snap) {
    if (snap->app_modal_active) {
        int n = (int)strlen(snap->app_modal_message);
        draw_modal_strip(snap, snap->app_modal_message, n,
                         (int)sizeof(snap->app_modal_message));
        return;
    }
    if (snap->rename_active) {
        char msg[REPL_STATUS_TEXT_MAX];
        int n = snprintf(msg, sizeof(msg),
                         "Rename: %s_   [Enter] save   [Esc] cancel",
                         snap->rename_text);
        draw_modal_strip(snap, msg, n, (int)sizeof(msg));
        return;
    }

    if (snap->file_prompt_active) {
        char msg[320];
        int n;
        if (snap->file_prompt_error[0])
            n = snprintf(msg, sizeof(msg),
                         "Load scene: %s_   %s   [Esc] cancel",
                         snap->file_prompt_text, snap->file_prompt_error);
        else
            n = snprintf(msg, sizeof(msg),
                         "Load scene: %s_   [Enter] load   [Esc] cancel",
                         snap->file_prompt_text);
        draw_modal_strip(snap, msg, n, (int)sizeof(msg));
        return;
    }

    /* One 2D pass: the transient banner telescopes out of the bell, the
     * recent-message list (when open) stacks above it, and the persistent
     * bell paints on top. The banner emanates from the bell and collapses
     * back into it on expiry instead of fading in place. */
    {
        StatusAnim anim = status_anim_from(&snap->status);
        gl2d_begin(snap->viewport.window_w, snap->viewport.window_h);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        status_banner_render(snap, anim);
        status_history_render_list(snap);
        status_history_render_button(snap, anim);
        glDisable(GL_BLEND);
        gl2d_end();
    }
}

static int point_in_gl_rect(int mx, int my, int win_h,
                            int x, int y, int w, int h) {
    int gl_y = win_h - my;
    return w > 0 && h > 0 &&
           mx >= x && mx < x + w && gl_y >= y && gl_y < y + h;
}

static UiHit overlay_chrome_hit(int mx, int my, int win_h,
                                int x, int y) {
    UiHit hit = ui_hit_none();
    hit.kind = UI_HIT_OVERLAY_CHROME;
    hit.local_x = (float)(mx - x);
    hit.local_y = (float)(win_h - my - y);
    return hit;
}

/* The status renderer paints more than its two actionable history surfaces:
 * modal prompt strips and the transient telescope banner are visible chrome
 * too. Classify the exact painted footprint so those pixels cannot leak to a
 * lower z-layer. */
static UiHit status_surface_hit_test(const UiRenderSnapshot *snap,
                                     int mx, int my) {
    UiHit hit = status_history_hit_test(snap, mx, my);
    int win_h = snap->viewport.window_h;
    int sc_x, sc_y, sc_w, sc_h;

    if (hit.kind != UI_HIT_NONE)
        return hit;

    ui_layout_scene_rect(&sc_x, &sc_y, &sc_w, &sc_h);
    if (snap->rename_active || snap->file_prompt_active || snap->app_modal_active) {
        if (point_in_gl_rect(mx, my, win_h, sc_x, sc_y,
                             sc_w, STATUSBAR_H))
            return overlay_chrome_hit(mx, my, win_h, sc_x, sc_y);
        return hit;
    }

    {
        StatusAnim anim = status_anim_from(&snap->status);
        int bx, by, bw, bh;
        if (anim.active && anim.ext > 0.002f &&
            ui_panels_status_history_button_rect(snap, &bx, &by, &bw, &bh)) {
            int left = bx - (int)(anim.ext * (float)(bx - sc_x));
            if (point_in_gl_rect(mx, my, win_h, left, sc_y,
                                 bx - left, STATUSBAR_H))
                return overlay_chrome_hit(mx, my, win_h, left, sc_y);
        }
    }
    return hit;
}

/* The assignment-value plot is the one overlay panel painted *before* the
 * floating OpenGL-state popup, so it is the one that cannot ride the pass
 * above. Same classification, its own entry point, consulted by the router
 * only once the popup has declined the point. */
UiHit ui_panels_hit_test_assign_plot(const UiRenderSnapshot *snap,
                                     int mx, int my) {
    UiHit hit = ui_hit_none();
    UiOverlayLayoutIn layout_in;
    const UiOverlayPanelReq *panel;
    UiAssignPlotPanelView plot_view;
    int win_w, win_h, px, py, plot_hit;

    if (!snap)
        return hit;
    win_w = snap->viewport.window_w;
    win_h = snap->viewport.window_h;
    if (win_w <= 0 || win_h <= 0)
        return hit;

    layout_in = ui_overlay_layout_inputs((UiOverlayLayoutInputs){
        .var_visible                = snap->variable_panel.visible,
        .var_count                  = snap->variable_panel_vars.count,
        .var_collapsed              = snap->variable_panel.collapsed,
        .profile_mode               = snap->profile_panel.mode,
        .profile_collapsed_sections = snap->profile_panel.collapsed_sections,
        .memory_mode                = snap->memory_panel.mode,
        .assign_plot_visible        = snap->assign_plot.open,
        .assign_plot_expanded       = snap->assign_plot.expanded,
        .assign_plot_series_count   = snap->assign_plot.series_count,
        .band_h                     = ui_overlay_layout_last_band_h(),
    });
    panel = &layout_in.panels[UI_OVERLAY_PANEL_ASSIGN_PLOT];
    if (!panel->visible)
        return hit;
    ui_overlay_layout_panel_pos(&layout_in, UI_OVERLAY_PANEL_ASSIGN_PLOT,
                                &px, &py);

    /* Only the geometry fields matter to the hit test; zeroing the rest
     * keeps the presentation-only ones (the replay markers) from being read
     * uninitialized if that ever changes. */
    memset(&plot_view, 0, sizeof(plot_view));
    plot_view.window_w = win_w;
    plot_view.window_h = win_h;
    plot_view.visible  = panel->visible;
    plot_view.panel_x  = px;
    plot_view.panel_y  = py;
    for (int s = 0; s < MAX_ASSIGN_PLOT_SERIES; s++)
        plot_view.titles[s] = snap->assign_plot_titles[s];
    plot_view.pointer_x = mx;
    plot_view.pointer_y = my;
    plot_view.plot     = snap->assign_plot;
    plot_hit = ui_assign_plot_panel_hit_test(&plot_view, mx, my);
    /* A legend entry (a non-negative result) is hover-only: it selects whose
     * statistics the panel shows and has no click action, so it is consumed
     * as inert chrome rather than routed. */
    if (plot_hit >= 0)
        return overlay_chrome_hit(mx, my, win_h, px, py);
    if (plot_hit != UI_ASSIGN_PLOT_HIT_NONE) {
        switch (plot_hit) {
            case UI_ASSIGN_PLOT_HIT_CLOSE:
                hit.kind = UI_HIT_ASSIGN_PLOT_CLOSE;  break;
            case UI_ASSIGN_PLOT_HIT_RATE:
                hit.kind = UI_HIT_ASSIGN_PLOT_RATE;   break;
            case UI_ASSIGN_PLOT_HIT_YSCALE:
                hit.kind = UI_HIT_ASSIGN_PLOT_YSCALE; break;
            case UI_ASSIGN_PLOT_HIT_EXPAND:
                hit.kind = UI_HIT_ASSIGN_PLOT_EXPAND; break;
            default:
                hit.kind = UI_HIT_ASSIGN_PLOT_RESET;  break;
        }
        hit.local_x = (float)(mx - px);
        hit.local_y = (float)(win_h - my - py);
        return hit;
    }
    if (point_in_gl_rect(mx, my, win_h, px, py, panel->w, panel->h))
        return overlay_chrome_hit(mx, my, win_h, px, py);
    return hit;
}

UiHit ui_panels_hit_test_console(const UiRenderSnapshot *snap,
                                 int mx, int my) {
    UiHit hit = ui_hit_none();
    UiOverlayLayoutIn layout_in;
    const UiOverlayPanelReq *panel;
    UiConsolePanelView console_view;
    int win_w, win_h, px, py, console_hit;

    if (!snap)
        return hit;
    win_w = snap->viewport.window_w;
    win_h = snap->viewport.window_h;
    if (win_w <= 0 || win_h <= 0)
        return hit;

    layout_in = ui_overlay_layout_inputs((UiOverlayLayoutInputs){
        .var_visible                = snap->variable_panel.visible,
        .var_count                  = snap->variable_panel_vars.count,
        .var_collapsed              = snap->variable_panel.collapsed,
        .profile_mode               = snap->profile_panel.mode,
        .profile_collapsed_sections = snap->profile_panel.collapsed_sections,
        .memory_mode                = snap->memory_panel.mode,
        .assign_plot_visible        = snap->assign_plot.open,
        .assign_plot_expanded       = snap->assign_plot.expanded,
        .assign_plot_series_count   = snap->assign_plot.series_count,
        .console_visible            = snap->console.open,
        .console_line_count         = snap->console.count,
        .band_h                     = ui_overlay_layout_last_band_h(),
    });
    panel = &layout_in.panels[UI_OVERLAY_PANEL_CONSOLE];
    if (!panel->visible)
        return hit;
    ui_overlay_layout_panel_pos(&layout_in, UI_OVERLAY_PANEL_CONSOLE,
                                &px, &py);

    memset(&console_view, 0, sizeof(console_view));
    console_view.window_w = win_w;
    console_view.window_h = win_h;
    console_view.visible  = panel->visible;
    console_view.panel_x  = px;
    console_view.panel_y  = py;
    console_view.console  = snap->console;
    console_hit = ui_console_panel_hit_test(&console_view, mx, my);

    if (console_hit == UI_CONSOLE_HIT_CLOSE) {
        hit.kind = UI_HIT_CONSOLE_CLOSE;
        hit.local_x = (float)(mx - px);
        hit.local_y = (float)(win_h - my - py);
        return hit;
    }
    if (console_hit == UI_CONSOLE_HIT_PANEL ||
        point_in_gl_rect(mx, my, win_h, px, py, panel->w, panel->h)) {
        return overlay_chrome_hit(mx, my, win_h, px, py);
    }
    return hit;
}

UiHit ui_panels_hit_test_above_gl_state(const UiRenderSnapshot *snap,
                                        int mx, int my,
                                        int variable_count) {
    static const UiOverlayPanelId k_reverse_render_order[] = {
        UI_OVERLAY_PANEL_MEMORY,
        UI_OVERLAY_PANEL_HISTOGRAM,
        UI_OVERLAY_PANEL_PROFILE,
        UI_OVERLAY_PANEL_FPS
    };
    UiHit hit = ui_hit_none();
    UiOverlayLayoutIn layout_in;
    int win_w;
    int win_h;
    int order_idx;

    if (!snap)
        return hit;
    win_w = snap->viewport.window_w;
    win_h = snap->viewport.window_h;
    if (win_w <= 0 || win_h <= 0)
        return hit;

    /* The message history is the final composited popup layer. Claim its
     * button/list before the telemetry surfaces below, exactly mirroring the
     * render order in glr_ctrl_display_frame(). */
    hit = status_surface_hit_test(snap, mx, my);
    if (hit.kind != UI_HIT_NONE)
        return hit;

    layout_in = ui_overlay_layout_inputs((UiOverlayLayoutInputs){
        .var_visible                = snap->variable_panel.visible,
        .var_count                  = snap->variable_panel_vars.count,
        .var_collapsed              = snap->variable_panel.collapsed,
        .profile_mode               = snap->profile_panel.mode,
        .profile_collapsed_sections = snap->profile_panel.collapsed_sections,
        .memory_mode                = snap->memory_panel.mode,
        .assign_plot_visible        = snap->assign_plot.open,
        .assign_plot_expanded       = snap->assign_plot.expanded,
        .assign_plot_series_count   = snap->assign_plot.series_count,
        .band_h                     = ui_overlay_layout_last_band_h(),
    });

    /* Reverse of the render order after ui_gl_state_panel_render(). Modal
     * help is intentionally handled by the controller before this pass; the
     * telemetry surfaces below are otherwise the topmost floating layers. */
    for (order_idx = 0;
         order_idx < (int)(sizeof(k_reverse_render_order) /
                           sizeof(k_reverse_render_order[0]));
         order_idx++) {
        UiOverlayPanelId id = k_reverse_render_order[order_idx];
        const UiOverlayPanelReq *panel = &layout_in.panels[id];
        int px, py;
        if (!panel->visible)
            continue;
        ui_overlay_layout_panel_pos(&layout_in, id, &px, &py);
        if (id == UI_OVERLAY_PANEL_PROFILE) {
            UiProfilePanelView profile_view;
            int toggle_target;
            profile_view.window_w = win_w;
            profile_view.window_h = win_h;
            profile_view.mode = (UiProfilePanelMode)snap->profile_panel.mode;
            profile_view.collapsed_sections =
                snap->profile_panel.collapsed_sections;
            profile_view.panel_x = px;
            profile_view.panel_y = py;
            toggle_target = ui_profile_panel_hit_test(&profile_view, mx, my);
            if (toggle_target != UI_PROFILE_PANEL_HIT_NONE) {
                hit.kind = UI_HIT_PROFILE_SECTION_TOGGLE;
                hit.item_idx = toggle_target;
                hit.local_x = (float)(mx - px);
                hit.local_y = (float)(win_h - my - py);
                return hit;
            }
        }
        if (id == UI_OVERLAY_PANEL_HISTOGRAM) {
            UiHistogramPanelView hist_view;
            int hist_hit;
            hist_view.window_w = win_w;
            hist_view.window_h = win_h;
            hist_view.visible = panel->visible;
            hist_view.panel_x = px;
            hist_view.panel_y = py;
            hist_view.hidden_series =
                snap->profile_panel.hidden_histogram_series;
            hist_hit = ui_histogram_panel_hit_test(&hist_view, mx, my);
            if (hist_hit == UI_HISTOGRAM_PANEL_HIT_RESET) {
                hit.kind = UI_HIT_HISTOGRAM_RESET;
                hit.local_x = (float)(mx - px);
                hit.local_y = (float)(win_h - my - py);
                return hit;
            }
            if (hist_hit >= 0) {
                hit.kind = UI_HIT_HISTOGRAM_SERIES_TOGGLE;
                hit.item_idx = hist_hit;
                hit.local_x = (float)(mx - px);
                hit.local_y = (float)(win_h - my - py);
                return hit;
            }
        }
        if (point_in_gl_rect(mx, my, win_h, px, py, panel->w, panel->h))
            return overlay_chrome_hit(mx, my, win_h, px, py);
    }

    {
        UiVariablePanelView var_view = ui_app_variable_panel_view(snap);
        int vx, vy, vw, vh;
        var_view.var_count = variable_count;
        hit = ui_variable_panel_hit_test(&var_view, mx, my);
        if (hit.kind != UI_HIT_NONE)
            return hit;
        if (var_view.visible) {
            ui_variable_panel_rect(&var_view, &vx, &vy, &vw, &vh);
            if (point_in_gl_rect(mx, my, win_h, vx, vy, vw, vh))
                return overlay_chrome_hit(mx, my, win_h, vx, vy);
        }
    }

    /* Only the open dropdown/flyout is repainted after the state panel; the
     * menu-bar buttons themselves were drawn earlier as code-panel chrome. */
    if (ui_menu_bar_menu_dropdown_is_open()) {
        UiHit menu_hit = ui_menu_bar_hit_test(&snap->menu_bar, mx, my);
        if (menu_hit.kind == UI_HIT_MENU_ITEM ||
            menu_hit.kind == UI_HIT_SUBMENU_ITEM ||
            menu_hit.kind == UI_HIT_CODE_PANEL_CHROME)
            return menu_hit;
    }

    return ui_hit_none();
}

UiHit ui_panels_hit_test(const UiRenderSnapshot *snap,
                         int mx, int my, int variable_count) {
    UiHit hit = ui_hit_none();
    int win_w;
    int win_h;
    int gl_y;

    if (!snap)
        return hit;

    win_w = snap->viewport.window_w;
    win_h = snap->viewport.window_h;
    if (win_w <= 0 || win_h <= 0)
        return hit;

    gl_y = win_h - my;

    if (snap->help.visible) {
        /* Help is modal, but keep the statusbar "F1 help" keycap live
         * so a second click dismisses the overlay (mirrors pressing
         * F1 again). Everything else stays captured by the panel. */
        UiHit code_hit = ui_repl_code_panel_hit_test(snap, mx, my);
        if (code_hit.kind == UI_HIT_HELP_TOGGLE)
            return code_hit;
        hit.kind = UI_HIT_HELP_PANEL;
        hit.local_x = (float)mx;
        hit.local_y = (float)gl_y;
        return hit;
    }

    {
        UiHit picker_hit = ui_color_picker_hit_test(&snap->color_picker,
                                                    mx, my, win_h);
        if (picker_hit.kind != UI_HIT_NONE)
            return picker_hit;
    }

    /* Find-bar widgets overlap both the search pin slot (match stepper)
     * and the code panel below it (replace row), so claim them before the
     * generic menu-bar hit-test (which would route the pin) and before
     * the panel. */
    {
        UiHit search_hit = ui_menu_bar_search_hit_test(snap, mx, my);
        if (search_hit.kind != UI_HIT_NONE)
            return search_hit;
    }

    {
        UiHit menu_hit = ui_menu_bar_hit_test(&snap->menu_bar, mx, my);
        if (menu_hit.kind != UI_HIT_NONE)
            return menu_hit;
    }

    /* Claim the scene tab strip before the code panel: the band consumes
     * its whole rect (TAB on a tab, CHROME in-band off-tab) so blank-strip
     * clicks never fall through to a code-text/gutter hit. After the
     * menu-bar block so an open dropdown over the band still wins. */
    {
        UiHit tab_hit = ui_scene_tabs_hit_test(snap, mx, my);
        if (tab_hit.kind != UI_HIT_NONE)
            return tab_hit;
    }

    /* The messages overlay is the final floating UI layer, so its button and
     * open-list pixels claim overlaps before telemetry and variable panels. */
    {
        UiHit msg_hit = status_history_hit_test(snap, mx, my);
        if (msg_hit.kind != UI_HIT_NONE)
            return msg_hit;
    }

    {
        UiProfilePanelView profile_view;
        UiOverlayLayoutIn layout_in = ui_overlay_layout_inputs((UiOverlayLayoutInputs){
            .var_visible                = snap->variable_panel.visible,
            .var_count                  = snap->variable_panel_vars.count,
            .var_collapsed              = snap->variable_panel.collapsed,
            .profile_mode               = snap->profile_panel.mode,
            .profile_collapsed_sections = snap->profile_panel.collapsed_sections,
            .memory_mode                = snap->memory_panel.mode,
            .band_h                     = ui_overlay_layout_last_band_h(),
        });
        int toggle_target;

        profile_view.window_w = win_w;
        profile_view.window_h = win_h;
        profile_view.mode = (UiProfilePanelMode)snap->profile_panel.mode;
        profile_view.collapsed_sections =
            snap->profile_panel.collapsed_sections;
        ui_overlay_layout_panel_pos(&layout_in, UI_OVERLAY_PANEL_PROFILE,
                                    &profile_view.panel_x,
                                    &profile_view.panel_y);
        toggle_target = ui_profile_panel_hit_test(&profile_view, mx, my);
        if (toggle_target != UI_PROFILE_PANEL_HIT_NONE) {
            hit.kind = UI_HIT_PROFILE_SECTION_TOGGLE;
            hit.item_idx = toggle_target;
            hit.local_x = (float)(mx - profile_view.panel_x);
            hit.local_y = (float)(gl_y - profile_view.panel_y);
            return hit;
        }
    }

    {
        UiVariablePanelView var_view = ui_app_variable_panel_view(snap);
        var_view.var_count = variable_count;   /* honor the caller's count */
        UiHit variable_hit = ui_variable_panel_hit_test(&var_view, mx, my);
        if (variable_hit.kind != UI_HIT_NONE)
            return variable_hit;
    }

    {
        UiHit swatch_hit = ui_numeric_swatch_hit_test(snap, mx, my);
        if (swatch_hit.kind != UI_HIT_NONE)
            return swatch_hit;
    }

    {
        UiHit code_hit = ui_repl_code_panel_hit_test(snap, mx, my);
        if (code_hit.kind != UI_HIT_NONE)
            return code_hit;
    }

    /* The tour HUD is painted into the scene before later app overlays.
     * Those surfaces have already had first refusal above; claim only the
     * remaining pixels inside the exact compact/expanded HUD bounds. */
    {
        UiHit tour_hit = tour_ui_hud_hit_test(snap, mx, my);
        if (tour_hit.kind != UI_HIT_NONE)
            return tour_hit;
    }

    hit.kind = UI_HIT_SCENE;
    hit.local_x = (float)mx;
    hit.local_y = (float)gl_y;
    return hit;
}

/* The one statement of hit order. mouse_dispatch routes a left press by it;
 * anything that has to *predict* where a press will land - the GLUT host's
 * tour-HUD intercept, the divider's hover cursor - asks the same question
 * here rather than re-walking the passes and speaking for pixels another
 * panel already owns. */
UiPanelsLayeredHit ui_panels_hit_test_layered(const UiRenderSnapshot *snap,
                                              int mx, int my,
                                              int variable_count,
                                              int gl_state_popup_owns_point) {
    UiPanelsLayeredHit out;

    out.hit = ui_panels_hit_test_above_gl_state(snap, mx, my, variable_count);
    if (out.hit.kind != UI_HIT_NONE) {
        out.layer = UI_PANELS_LAYER_FRONT;
        return out;
    }

    if (gl_state_popup_owns_point) {
        out.hit = ui_hit_none();
        out.layer = UI_PANELS_LAYER_GL_STATE_POPUP;
        return out;
    }

    out.hit = ui_panels_hit_test_assign_plot(snap, mx, my);
    if (out.hit.kind != UI_HIT_NONE) {
        out.layer = UI_PANELS_LAYER_ASSIGN_PLOT;
        return out;
    }

    out.hit = ui_panels_hit_test_console(snap, mx, my);
    if (out.hit.kind != UI_HIT_NONE) {
        out.layer = UI_PANELS_LAYER_CONSOLE;
        return out;
    }

    out.hit = ui_panels_hit_test(snap, mx, my, variable_count);
    out.layer = UI_PANELS_LAYER_CANONICAL;
    return out;
}
