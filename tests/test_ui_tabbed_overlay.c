/*
 * test_ui_tabbed_overlay.c - pure geometry/hit-test for the modal
 * tabbed overlay, plus the help-overlay over-scroll clamp regression.
 *
 * Over-scroll bug (fixed): the help session scroll offset was only
 * clamped for *display* inside the renderer, never written back. So
 * scrolling past the end accumulated an unbounded offset that had to
 * be "unwound" before an upward scroll moved anything visible. The
 * controller now clamps the session via glr_ctrl_help_scroll_by().
 *
 * Also covers word wrap: no text may run past the panel, the scroll
 * bound must count wrapped rows, and items alternate gray.
 *
 * Core test (runs under `make test`).
 */
#include "app/glr_ctrl.h"
#include "app/glr_state.h"
#include "editor/help_session.h"
#include "repl/command_spec.h"
#include "repl/eval.h"
#include "ui/core/metrics.h"
#include "ui/app/state.h"
#include "ui/core/tabbed_overlay.h"
#include "support/test_harness.h"

#include <stdio.h>
#include <string.h>

static TestHarness g_harness = TEST_HARNESS_INIT;

#define ASSERT_TRUE(label, cond)   TEST_ASSERT_TRUE(&g_harness, label, cond)
#define ASSERT_INT_EQ(label, g, e) TEST_ASSERT_INT(&g_harness, label, g, e)

/* --- Synthetic content so geometry math is deterministic ---------- */

static const char *k_lines_100[101];
static const char *k_lines_5[6];

static void init_synthetic_lines(void) {
    for (int i = 0; i < 100; i++)
        k_lines_100[i] = "row";
    k_lines_100[100] = 0;
    for (int i = 0; i < 5; i++)
        k_lines_5[i] = "row";
    k_lines_5[5] = 0;
}

static UiOverlayContent make_content(const UiOverlayTab *tabs, int n) {
    UiOverlayContent c;
    c.title = "TEST";
    c.tabs = tabs;
    c.tab_count = n;
    return c;
}

/* overlay_compute_geom() math, mirrored here so the test pins the
 * exact bounds the renderer derives (LINE_H from ui/metrics.h). */
static int expected_max_scroll(int win_w, int win_h, int n_lines) {
    (void)win_w;
    int hh = win_h * 5 / 6;
    int pad_top = (LINE_H + 4) + (LINE_H + 2) + 6;
    int content_h = hh - pad_top - 20;
    int visible = content_h / LINE_H;
    if (visible < 1) visible = 1;
    int ms = n_lines - visible;
    return ms < 0 ? 0 : ms;
}

static void test_max_scroll_bounds(void) {
    UiOverlayTab tabs[1] = { { "Big", k_lines_100 } };
    UiOverlayContent content = make_content(tabs, 1);
    UiOverlayState st = {
        .visible = 1, .tab_idx = 0, .scroll = 0,
        .viewport_w = 1000, .viewport_h = 600, .content = &content,
    };
    ASSERT_INT_EQ("max_scroll 100 lines @1000x600",
                  ui_tabbed_overlay_max_scroll(&st),
                  expected_max_scroll(1000, 600, 100));

    /* Content that fits entirely => no scroll room. */
    UiOverlayTab small[1] = { { "Small", k_lines_5 } };
    UiOverlayContent sc = make_content(small, 1);
    st.content = &sc;
    ASSERT_INT_EQ("max_scroll clamps to 0 when content fits",
                  ui_tabbed_overlay_max_scroll(&st), 0);

    /* NULL / empty content must be safe and yield 0. */
    UiOverlayState empty = { 1, 0, 0, 800, 600, 0 };
    ASSERT_INT_EQ("max_scroll 0 for NULL content",
                  ui_tabbed_overlay_max_scroll(&empty), 0);
}

static void test_hit_test_regions(void) {
    UiOverlayTab tabs[3] = {
        { "A", k_lines_100 }, { "B", k_lines_100 }, { "C", k_lines_100 },
    };
    UiOverlayContent content = make_content(tabs, 3);
    UiOverlayState st = {
        .visible = 1, .tab_idx = 0, .scroll = 0,
        .viewport_w = 1000, .viewport_h = 600, .content = &content,
    };

    /* Panel rect: hx=166 hw=666 hy=50 hh=500 (GL y-up). Tab band:
     * tab_y = 50+500-22-20 = 508, height 20 -> gy in [508,528].
     * tab_w = 666/3 = 222. GLUT my = 600 - gy. */
    UiOverlayHit out = ui_tabbed_overlay_hit_test(&st, 5, 5);
    ASSERT_INT_EQ("far corner is OUTSIDE", out.kind, UI_OVERLAY_HIT_OUTSIDE);

    UiOverlayHit tab1 = ui_tabbed_overlay_hit_test(&st, 166 + 222 + 10,
                                                   600 - 515);
    ASSERT_INT_EQ("tab band -> TAB", tab1.kind, UI_OVERLAY_HIT_TAB);
    ASSERT_INT_EQ("tab band -> middle tab index", tab1.tab, 1);

    UiOverlayHit body = ui_tabbed_overlay_hit_test(&st, 400, 600 - 300);
    ASSERT_INT_EQ("panel interior -> BODY", body.kind, UI_OVERLAY_HIT_BODY);

    /* Not visible => always OUTSIDE even over the panel. */
    st.visible = 0;
    UiOverlayHit hidden = ui_tabbed_overlay_hit_test(&st, 400, 300);
    ASSERT_INT_EQ("hidden overlay -> OUTSIDE",
                  hidden.kind, UI_OVERLAY_HIT_OUTSIDE);
}

static void test_five_tab_help_exposes_about(void) {
    const UiOverlayContent *content = glr_ctrl_help_overlay_content();
    ASSERT_TRUE("help adapter exposes all five tabs", content != 0 &&
                content->tab_count == 5);
    ASSERT_TRUE("help adapter keeps About as the trailing tab",
                content != 0 && content->tab_count == 5 &&
                content->tabs[4].label != 0 &&
                strcmp(content->tabs[4].label, "About") == 0);

    UiOverlayState st = {
        .visible = 1, .tab_idx = 0, .scroll = 0,
        .viewport_w = 1000, .viewport_h = 600, .content = content,
    };
    int mx = -1;
    int my = -1;
    ASSERT_TRUE("wider five-tab card resolves the About target",
                ui_tabbed_overlay_tab_point(&st, 4, &mx, &my));
    UiOverlayHit hit = ui_tabbed_overlay_hit_test(&st, mx, my);
    ASSERT_INT_EQ("About target lands on a tab", hit.kind,
                  UI_OVERLAY_HIT_TAB);
    ASSERT_INT_EQ("About target lands on tab index 4", hit.tab, 4);

    /* Five-tab geometry is 3/4 of the viewport: x=125..875 at 1000px. */
    ASSERT_INT_EQ("five-tab help uses the wider panel", mx, 800);
}

/* The regression: over-scrolling must NOT accumulate past the end,
 * so a single upward scroll is immediately visible (no unwind). */
static void test_help_scroll_clamp_regression(void) {
    glr_ctrl_reset_all();
    /* Small viewport guarantees the help text overflows -> max>0. */
    ui_state_viewport_set_size(420, 320);
    ui_state_help_mut()->visible = 1;
    editor_help_session_set_tab(0);
    editor_help_session_set_scroll(0);

    /* Recreate the controller's overlay-state to learn the bound. */
    UiViewportState vp = ui_state_viewport();
    EditorHelpSession s = editor_help_session_view();
    UiOverlayState st = {
        .visible = 1, .tab_idx = s.tab_idx, .scroll = s.scroll,
        .viewport_w = vp.window_w, .viewport_h = vp.window_h,
        .content = glr_ctrl_help_overlay_content(),
    };
    int max_scroll = ui_tabbed_overlay_max_scroll(&st);
    ASSERT_TRUE("help content overflows at small viewport",
                max_scroll > 0);

    /* Hammer the scroll way past the end many times. */
    for (int i = 0; i < 50; i++)
        glr_ctrl_help_scroll_by(100);
    ASSERT_INT_EQ("over-scroll pins at max (no runaway offset)",
                  editor_help_session_scroll(), max_scroll);

    /* One step up must move immediately - the bug made this a no-op
     * until the accumulated overshoot had been unwound. */
    glr_ctrl_help_scroll_by(-1);
    ASSERT_INT_EQ("single scroll-up responds immediately",
                  editor_help_session_scroll(), max_scroll - 1);

    /* Symmetric lower bound: cannot go negative. */
    for (int i = 0; i < 50; i++)
        glr_ctrl_help_scroll_by(-100);
    ASSERT_INT_EQ("scroll clamps at 0",
                  editor_help_session_scroll(), 0);
}

#ifdef GL_STUBS
static void test_short_lines_render_no_overflow(void) {
    const char *short_lines[] = {
        "",
        " ",
        "  ",
        "   ",
        "    ",
        "\t",
        "left\tright",
        0
    };
    UiOverlayTab tab[1] = { { "Short", short_lines } };
    UiOverlayContent content = make_content(tab, 1);
    UiOverlayState st = {
        .visible = 1, .tab_idx = 0, .scroll = 0,
        .viewport_w = 800, .viewport_h = 600, .content = &content,
    };

    /* Call render - under ASan/UBSan this will crash if we read past the NUL terminator. */
    ui_tabbed_overlay_render(&st);
    ASSERT_TRUE("rendered short lines without crash", 1);
}
#endif

/* A paragraph longer than the panel takes several rows, and the scroll
 * bound has to count them or the tail of the tab is unreachable. */
static void test_scroll_bound_counts_wrapped_rows(void) {
    static const char *lines[41];
    for (int i = 0; i < 40; i++)
        lines[i] = "  key\tone two three four five six seven eight nine ten "
                   "eleven twelve thirteen fourteen fifteen sixteen seventeen";
    lines[40] = 0;
    UiOverlayTab tabs[1] = { { "Wrap", lines } };
    UiOverlayContent content = make_content(tabs, 1);
    UiOverlayState st = {
        .visible = 1, .tab_idx = 0, .scroll = 0,
        .viewport_w = 2400, .viewport_h = 600, .content = &content,
    };
    int wide = ui_tabbed_overlay_max_scroll(&st);
    ASSERT_INT_EQ("one row each when it fits", wide,
                  expected_max_scroll(2400, 600, 40));
    st.viewport_w = 1000;   /* 666px card: 79 columns, 72 for the text */
    ASSERT_INT_EQ("two rows each when it wraps",
                  ui_tabbed_overlay_max_scroll(&st),
                  expected_max_scroll(1000, 600, 80));
}

/* The Commands tab must carry every description whole: the builder copies
 * them through a fixed line buffer that would cut a long paragraph. */
static void test_help_descriptions_are_not_truncated(void) {
    const UiOverlayContent *content = glr_ctrl_help_overlay_content();
    const ReplFuncCompletion *c = repl_func_completions();
    int missing = 0;
    for (; c->insert_text; c++) {
        const char *p = c->help_desc;
        if (c->help_group == REPL_HELP_GROUP_NONE) continue;
        while (p && *p) {
            size_t len = strcspn(p, "\n");
            int found = 0;
            for (const char *const *l = content->tabs[1].lines; *l; l++) {
                const char *tab = strchr(*l, '\t');
                if (tab && strlen(tab + 1) == len &&
                    memcmp(tab + 1, p, len) == 0) { found = 1; break; }
            }
            if (!found) {
                printf("missing from Commands tab: %s: %.*s\n",
                       c->display_text, (int)len, p);
                missing++;
            }
            p += len;
            if (*p == '\n') p++;
        }
    }
    ASSERT_INT_EQ("every description paragraph is intact", missing, 0);
}

static float eval_text(const char *expr) {
    ExprCtx ctx = { .p = expr, .vars = NULL, .num_vars = 0 };
    return repl_eval_expr(&ctx);
}

/* The help quotes smoothstep's formula, so hold it to the evaluator. */
static void test_smoothstep_help_matches_evaluator(void) {
    const ReplFuncCompletion *c = repl_func_completions();
    while (c->insert_text && strcmp(c->insert_text, "smoothstep(") != 0) c++;
    ASSERT_TRUE("smoothstep help quotes the formula",
                c->insert_text && c->help_desc &&
                strstr(c->help_desc, "u = clamp((x - e0) / (e1 - e0), 0, 1)\n") &&
                strstr(c->help_desc, "smoothstep = u*u*(3 - 2*u)\n"));

    int bad = 0;
    for (int i = -4; i <= 14; i++) {
        char builtin[96], quoted[160];
        char u[48];
        double x = i * 0.5;
        snprintf(u, sizeof(u), "clamp((%g - 1) / (5 - 1), 0, 1)", x);
        snprintf(builtin, sizeof(builtin), "smoothstep(1, 5, %g)", x);
        snprintf(quoted, sizeof(quoted), "%s*%s*(3 - 2*%s)", u, u, u);
        /* Written so a NaN counts as bad. */
        float diff = eval_text(builtin) - eval_text(quoted);
        if (!(diff < 1e-5f && diff > -1e-5f))
            bad++;
    }
    ASSERT_INT_EQ("quoted formula equals smoothstep()", bad, 0);
}

#ifdef GL_STUBS
#define TRACE_PATH "build/test_ui_tabbed_overlay_trace.txt"
#define MAX_DRAWN  256

/* One drawn string: where, in what colour, and what it says. */
typedef struct {
    float x, y, rgb[3];
    char  text[512];
} DrawnText;

static DrawnText g_drawn[MAX_DRAWN];

static int capture_drawn_text(const UiOverlayState *st) {
    char line[256];
    float rgb[3] = { 0, 0, 0 }, a;
    int n = 0, byte;
    gl_stub_trace_open(TRACE_PATH);
    ui_tabbed_overlay_render(st);
    gl_stub_trace_close();
    FILE *f = fopen(TRACE_PATH, "r");
    if (!f) return 0;
    while (fgets(line, sizeof(line), f)) {
        float x, y;
        if (sscanf(line, "glColor4f %f %f %f %f", &rgb[0], &rgb[1], &rgb[2], &a) == 4)
            continue;
        if (sscanf(line, "glRasterPos2f %f %f", &x, &y) == 2 && n < MAX_DRAWN) {
            DrawnText *d = &g_drawn[n++];
            memset(d, 0, sizeof(*d));
            d->x = x;
            d->y = y;
            memcpy(d->rgb, rgb, sizeof(rgb));
        } else if (n > 0 && sscanf(line, "glutBitmapStringByte %d", &byte) == 1) {
            size_t len = strlen(g_drawn[n - 1].text);
            if (len + 1 < sizeof(g_drawn[0].text))
                g_drawn[n - 1].text[len] = (char)byte;
        }
    }
    fclose(f);
    remove(TRACE_PATH);
    return n;
}

static const DrawnText *find_drawn(int n, const char *text) {
    for (int i = 0; i < n; i++)
        if (strcmp(g_drawn[i].text, text) == 0) return &g_drawn[i];
    return NULL;
}

/* The reported bug: descriptions ran off the right edge and were cut. */
static void test_help_text_stays_inside_the_panel(void) {
    static const int widths[] = { 420, 640, 905, 1200, 1920, 3840 };
    const UiOverlayContent *content = glr_ctrl_help_overlay_content();
    for (size_t w = 0; w < sizeof(widths) / sizeof(widths[0]); w++) {
        int overflow = 0, drawn = 0;
        UiOverlayState st = {
            .visible = 1, .viewport_w = widths[w], .viewport_h = 700,
            .content = content,
        };
        int hx = widths[w] / 8, hw = widths[w] * 3 / 4;
        for (st.tab_idx = 0; st.tab_idx < content->tab_count; st.tab_idx++) {
            int max = ui_tabbed_overlay_max_scroll(&st);
            for (st.scroll = 0; ; st.scroll += 10) {
                if (st.scroll > max) st.scroll = max;
                int n = capture_drawn_text(&st);
                /* Skip the title, nav hint and tab labels. */
                for (int i = 2 + content->tab_count; i < n; i++) {
                    float right = g_drawn[i].x +
                        (float)strlen(g_drawn[i].text) * FONT_SMALL_W;
                    drawn++;
                    if (g_drawn[i].x < (float)hx || right > (float)(hx + hw - 8)) {
                        printf("w=%d past the edge: %s\n", widths[w], g_drawn[i].text);
                        overflow++;
                    }
                }
                if (st.scroll >= max) break;
            }
        }
        ASSERT_TRUE("help drew text", drawn > 100);
        ASSERT_INT_EQ("no help text runs past the panel", overflow, 0);
    }
}

static void test_items_wrap_and_alternate(void) {
    const char *lines[] = {
        "Section:",
        "  aa\tfirst",
        "  bb\tsecond item description that is certainly long enough to need "
            "wrapping lastword",
        "    \tsecond continued",
        "  cc\tthird",
        "  a_left_column_that_is_far_too_long_to_share_a_row(x, y, z)\tbelow",
        "",
        "Next:",
        "  dd\tfourth",
        0
    };
    UiOverlayTab tab[1] = { { "T", lines } };
    UiOverlayContent content = make_content(tab, 1);
    UiOverlayState st = {
        .visible = 1, .viewport_w = 900, .viewport_h = 900, .content = &content,
    };
    int n = capture_drawn_text(&st);
    const DrawnText *first = find_drawn(n, "first");
    const DrawnText *cont  = find_drawn(n, "second continued");
    const DrawnText *third = find_drawn(n, "third");
    const DrawnText *below = find_drawn(n, "below");
    const DrawnText *next  = find_drawn(n, "fourth");
    const DrawnText *head = NULL, *tail = NULL, *longl = NULL;
    for (int i = 0; i < n; i++) {
        size_t len = strlen(g_drawn[i].text);
        if (strncmp(g_drawn[i].text, "second item", 11) == 0) head = &g_drawn[i];
        if (len >= 8 && strcmp(g_drawn[i].text + len - 8, "lastword") == 0)
            tail = &g_drawn[i];
        if (strncmp(g_drawn[i].text, "a_left", 6) == 0) longl = &g_drawn[i];
    }
    ASSERT_TRUE("all pieces drawn", first && cont && third && below && next &&
                                    head && tail && longl);
    if (!(first && cont && third && below && next && head && tail && longl))
        return;
    ASSERT_TRUE("long description wraps to a later row", tail->y < head->y);
    ASSERT_TRUE("wrapped rows keep the description column", tail->x == head->x &&
                first->x == head->x && cont->x == head->x);
    ASSERT_TRUE("an over-long left text pushes its description down",
                below->y < longl->y && below->x == head->x);
#define SAME_RGB(p, q) (memcmp((p)->rgb, (q)->rgb, sizeof((p)->rgb)) == 0)
    ASSERT_TRUE("neighbouring items differ in shade", !SAME_RGB(first, head));
    ASSERT_TRUE("an item keeps one shade across its rows",
                SAME_RGB(head, tail) && SAME_RGB(head, cont));
    ASSERT_TRUE("the shade alternates back", SAME_RGB(first, third));
    ASSERT_TRUE("each section starts on the same shade", SAME_RGB(first, next));
#define IS_GRAY(p) ((p)->rgb[0] == (p)->rgb[1] && (p)->rgb[1] == (p)->rgb[2])
    ASSERT_TRUE("both shades are neutral gray", IS_GRAY(first) && IS_GRAY(head));
}
#endif

int main(void) {
    printf("--- ui_tabbed_overlay tests ---\n");
    init_synthetic_lines();
    test_max_scroll_bounds();
    test_hit_test_regions();
    test_five_tab_help_exposes_about();
    test_help_scroll_clamp_regression();
    test_scroll_bound_counts_wrapped_rows();
    test_help_descriptions_are_not_truncated();
    test_smoothstep_help_matches_evaluator();
#ifdef GL_STUBS
    test_short_lines_render_no_overflow();
    test_help_text_stays_inside_the_panel();
    test_items_wrap_and_alternate();
#endif
    return test_harness_report(&g_harness, "ui_tabbed_overlay");
}
