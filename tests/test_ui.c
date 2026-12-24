#include "editor/state.h"
#include "app/glr_state.h"
#include "app/glr_ctrl.h"
#include "app/glr_overlay_setup.h"
#include "repl/flatten_query.h"   /* repl_flatten_refresh_current_block_highlight */
#define STATUSBAR_H 22
#include "ui/core/metrics.h"
#include "ui/app/state.h"
#include "repl/state_owners.h"
#include "repl/command_store.h"
#include "repl/pipeline.h"                   /* repl_recompute_autonormals */
#include "repl/color_limits.h"
#include "subsystems/replay/replay_state.h"
#include "repl/example_loader.h"
#include "repl/examples.h"                  /* repl_example_name/count */
#include "repl/flatten.h"                   /* repl_flatten_commands */
#include "subsystems/replay/replay.h"       /* replay_walk_user_vertices */
#include "editor/input.h"
#include "editor/help_session.h"
#include "ui/core/tabbed_overlay.h"
#include "support/cpuprof.h"
#include "ui/support/cpuprof.h"
#include "subsystems/color_picker/color_picker_state.h"
#include "ui/subsystems/color_picker.h"
#include "app/glr_pointer_script.h"
#include "ui/app/color_swatch.h"             /* ui_color_picker_render_swatch */
#include "app/glr_color_picker_bridge.h"     /* glr_color_picker_install_host */
#include "ui/app/autocomplete_panel.h"
#include "ui/subsystems/variable_panel.h"
#include "ui/subsystems/tour_hud.h"
#include "ui/app/variable_panel_view.h"
#include "app/glr_actions.h"
#include "ui/app/menu_bar.h"
#include "ui/app/panels.h"
#include "ui/app/snapshot.h"
#include "ui/app/layout.h"
#include "ui/app/repl_code_panel.h"
#include "subsystems/variable_panel/variable_panel_state.h"
#include "subsystems/variable_panel/variable_panel_drag.h"
#include "subsystems/tutorial/tutorial_animation.h"
#include "subsystems/tutorial/tutorial.h"
#include "subsystems/tutorial/tutorial_state.h"
#include "repl/tutorials.h"
#include "support/gl_trace.h"
#include "support/overlay_fixture.h"
#include "support/test_harness.h"
#include <GL/gl_stub_counts.h>
#include "ui/core/gl_2d.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

static const UiMenuBarView *test_menu_bar_view(void) {
    static UiMenuBarView view;
    glr_ctrl_build_menu_bar_view(&view);
    return &view;
}

static TestHarness g_harness = TEST_HARNESS_INIT;

static GLCmd *test_ui_document_cmds(void) {
    ReplCommandStore store = repl_command_store_live();
    return store.cmds;
}

/* Build the variable-panel view from live app state (mirrors the
 * pre-narrowing NULL-snapshot path) so these tests drive rect/hit by count. */
/* -1 = no clock row, so the frame stepper is absent and these helpers see the
 * plain row geometry. Tests that want the stepper build the view themselves. */
#define VP_NO_CLOCK_ROW (-1)

static void vp_rect(int count, int *px, int *py, int *pw, int *ph) {
    UiVariablePanelView v = ui_app_variable_panel_view_live(count, VP_NO_CLOCK_ROW, 0);
    ui_variable_panel_rect(&v, px, py, pw, ph);
}
static int vp_hit_row(int count, int gx, int gy, int *row) {
    UiVariablePanelView v = ui_app_variable_panel_view_live(count, VP_NO_CLOCK_ROW, 0);
    return ui_variable_panel_hit_row(&v, gx, gy, row);
}
static UiHit vp_hit_test(int count, int mx, int my) {
    UiVariablePanelView v = ui_app_variable_panel_view_live(count, VP_NO_CLOCK_ROW, 0);
    return ui_variable_panel_hit_test(&v, mx, my);
}

/* CPU profile panel view at a fixed anchor (the tests only count GL calls,
 * which the panel emits unconditionally when mode != OFF). */
static UiProfilePanelView pp_view(UiProfilePanelMode mode) {
    UiProfilePanelView v = {
        .window_w = 800,
        .window_h = 600,
        .mode = mode,
        .panel_x = 100,
        .panel_y = 400
    };
    return v;
}

#define ASSERT_TRUE(label, cond) do { \
    TEST_ASSERT_TRUE(&g_harness, label, cond); \
} while (0)

#define ASSERT_INT(label, got, expected) do { \
    TEST_ASSERT_INT(&g_harness, label, got, expected); \
} while (0)

#define ASSERT_STR(label, got, expected) do { \
    TEST_ASSERT_STR(&g_harness, label, got, expected); \
} while (0)

#define ASSERT_GL_CALLS(label, counter, min_calls) do { \
    TEST_ASSERT_TRUE(&g_harness, label, gl_stub_counts[counter] >= (min_calls)); \
} while (0)

#define STATUSBAR_TRACE_PATH "build/test_ui_statusbar_trace.txt"

static int statusbar_trace_count_pair(const char *first, const char *second) {
    FILE *trace = fopen(STATUSBAR_TRACE_PATH, "r");
    char previous[128] = "";
    char line[128];
    int count = 0;

    if (!trace)
        return 0;
    while (fgets(line, sizeof(line), trace)) {
        size_t len = strlen(line);
        if (len > 0 && line[len - 1] == '\n')
            line[len - 1] = '\0';
        if (strcmp(previous, first) == 0 && strcmp(line, second) == 0)
            count++;
        snprintf(previous, sizeof previous, "%s", line);
    }
    fclose(trace);
    return count;
}

/* Build a UiRenderSnapshot from the current REPL state for renderer tests. */
static void make_test_ui_snapshot(UiRenderSnapshot *snap) {
    glr_ctrl_build_ui_snapshot(snap);
    glr_ctrl_code_panel_apply_scroll_follow_for_test(snap, NULL, NULL);
    glr_ctrl_build_ui_snapshot(snap);
}

static UiHit ui_panels_hit_test_current_snapshot(int mx, int my,
                                                 int variable_count) {
    UiRenderSnapshot snap;

    make_test_ui_snapshot(&snap);
    return ui_panels_hit_test(&snap, mx, my, variable_count);
}

static void test_statusbar_command_count_overflow_color(void) {
    UiRenderSnapshot snap;
    int normal_error_count_color;
    int normal_primary_count_color;
    int overflow_error_count_color;
    int overflow_primary_count_color;
    const char *count_raster = "glRasterPos2f 10 5";
    const char *error_color = "glColor4f 1 0.557 0.494 1";
    const char *primary_color = "glColor4f 0.847 0.847 0.847 1";

    printf("Testing statusbar command overflow color...\n");
    glr_ctrl_reset_all();
    ui_state_viewport_set_size(800, 600);
    glr_state_presentation_mut()->code_panel_layout = CODE_PANEL_LAYOUT_LEFT;
    glr_ctrl_sync_ui_chrome();
    ui_state_code_panel_mut()->panel_frac = 0.45f;
    make_test_ui_snapshot(&snap);

    snap.flat_program_overflow_count = 0;
    gl_stub_trace_open(STATUSBAR_TRACE_PATH);
    ui_repl_code_panel_render_with_chrome(&snap, NULL);
    gl_stub_trace_close();
    normal_error_count_color = statusbar_trace_count_pair(error_color,
                                                          count_raster);
    normal_primary_count_color = statusbar_trace_count_pair(primary_color,
                                                            count_raster);

    snap.flat_program_overflow_count = MAX_FLAT_COMMANDS + 7;
    gl_stub_trace_open(STATUSBAR_TRACE_PATH);
    ui_repl_code_panel_render_with_chrome(&snap, NULL);
    gl_stub_trace_close();
    overflow_error_count_color = statusbar_trace_count_pair(error_color,
                                                            count_raster);
    overflow_primary_count_color = statusbar_trace_count_pair(primary_color,
                                                              count_raster);

    ASSERT_INT("normal command count uses primary color",
               normal_primary_count_color, 1);
    ASSERT_INT("normal command count does not use error color",
               normal_error_count_color, 0);
    ASSERT_INT("overflow command count uses error color",
               overflow_error_count_color, 1);
    ASSERT_INT("overflow command count does not use primary color",
               overflow_primary_count_color, 0);
}

static int statusbar_trace_count_color_then_raster(const char *color) {
    FILE *trace = fopen(STATUSBAR_TRACE_PATH, "r");
    char previous[128] = "";
    char line[128];
    int count = 0;

    if (!trace)
        return 0;
    while (fgets(line, sizeof(line), trace)) {
        size_t len = strlen(line);
        if (len > 0 && line[len - 1] == '\n')
            line[len - 1] = '\0';
        if (strcmp(previous, color) == 0 &&
            strncmp(line, "glRasterPos2f", 13) == 0)
            count++;
        snprintf(previous, sizeof previous, "%s", line);
    }
    fclose(trace);
    return count;
}

static int statusbar_chip_well_count(void) {
    FILE *trace = fopen(STATUSBAR_TRACE_PATH, "r");
    char line[128];
    int wells = 0;

    if (!trace)
        return 0;
    while (fgets(line, sizeof(line), trace)) {
        float x0, y0, x1, y1;
        if (sscanf(line, "glRectf %f %f %f %f", &x0, &y0, &x1, &y1) != 4)
            continue;
        (void)x0;
        (void)x1;
        {
            float dh = (y1 - y0) - (float)GL2D_CHIP_H;
            if (dh < 0.0f)
                dh = -dh;
            if (dh < 0.5f)
                wells++;
        }
    }
    fclose(trace);
    return wells;
}

static void fill_perf_hint_snap(UiRenderSnapshot *snap, int active) {
    snap->perf_hint_active = active;
    snap->perf_hint_fps = 38;
    snap->perf_hint_culprit = GLR_PERF_CULPRIT_ACCUM;
    snap->perf_hint_culprit_count = 1;
    snap->render.use_accum = 1;
    snap->render.accum_effect = RENDER3D_ACCUM_EFFECT_BLUR;
    snap->render.accum_passes = 8;
}

static void scan_statusbar_hits(const UiRenderSnapshot *snap, int cp_x, int cp_w,
                                int status_my,
                                int *saw_hint, int *saw_fix, int *saw_dismiss) {
    int mx;
    UiHit h;

    *saw_hint = *saw_fix = *saw_dismiss = 0;
    for (mx = cp_x; mx < cp_x + cp_w; mx++) {
        h = ui_repl_code_panel_hit_test(snap, mx, status_my);
        if (h.kind == UI_HIT_CODE_PERF_HINT)
            *saw_hint = 1;
        if (h.kind == UI_HIT_CODE_PERF_HINT_FIX)
            *saw_fix = 1;
        if (h.kind == UI_HIT_CODE_PERF_HINT_DISMISS)
            *saw_dismiss = 1;
    }
}

static void test_statusbar_perf_hint(void) {
    UiRenderSnapshot snap;
    int cp_x, cp_y, cp_w;
    int status_my;
    int saw_hint, saw_fix, saw_dismiss;
    int warn_text;
    int accent_text;
    char warn_color[64];
    char accent_color[64];
    const float *wc = ui_rgba(UI_TOK_STATUS_WARN);
    const float *ac = ui_rgba(UI_TOK_ACCENT);

    snprintf(warn_color, sizeof warn_color, "glColor4f %g %g %g %g",
             (double)wc[0], (double)wc[1], (double)wc[2], (double)wc[3]);
    snprintf(accent_color, sizeof accent_color, "glColor4f %g %g %g %g",
             (double)ac[0], (double)ac[1], (double)ac[2], (double)ac[3]);

    printf("Testing statusbar perf hint...\n");
    glr_ctrl_reset_all();
    ui_state_viewport_set_size(1600, 600);
    glr_state_presentation_mut()->code_panel_layout = CODE_PANEL_LAYOUT_LEFT;
    glr_ctrl_sync_ui_chrome();
    ui_state_code_panel_mut()->panel_frac = 0.45f;
    make_test_ui_snapshot(&snap);
    fill_perf_hint_snap(&snap, 1);
    ui_repl_code_panel_invalidate_row_cache_for_test();
    ui_layout_code_panel_rect(&cp_x, &cp_y, &cp_w, NULL);
    status_my = snap.viewport.window_h - (cp_y + STATUSBAR_H / 2);

    scan_statusbar_hits(&snap, cp_x, cp_w, status_my,
                        &saw_hint, &saw_fix, &saw_dismiss);
    ASSERT_TRUE("readout hit kind at 1600", saw_hint);
    ASSERT_TRUE("[off] hit kind at 1600", saw_fix);
    ASSERT_TRUE("[x] hit kind at 1600", saw_dismiss);

    /* 800x300 left layout, 0.45 frac -> 360 px panel. */
    ui_state_viewport_set_size(800, 300);
    glr_ctrl_sync_ui_chrome();
    make_test_ui_snapshot(&snap);
    fill_perf_hint_snap(&snap, 1);
    ui_repl_code_panel_invalidate_row_cache_for_test();
    ui_layout_code_panel_rect(&cp_x, &cp_y, &cp_w, NULL);
    status_my = snap.viewport.window_h - (cp_y + STATUSBAR_H / 2);
    ASSERT_INT("narrow layout panel is 360 px", cp_w, 360);
    scan_statusbar_hits(&snap, cp_x, cp_w, status_my,
                        &saw_hint, &saw_fix, &saw_dismiss);
    ASSERT_TRUE("readout hittable at 360 px", saw_hint);
    ASSERT_TRUE("[off] hittable at 360 px", saw_fix);
    ASSERT_TRUE("[x] hittable at 360 px", saw_dismiss);

    /* Wide enough that the LEFT warning does not cull the center AA chips. */
    ui_state_viewport_set_size(2000, 400);
    glr_ctrl_sync_ui_chrome();
    ui_state_code_panel_mut()->panel_frac = 0.5f;
    make_test_ui_snapshot(&snap);
    fill_perf_hint_snap(&snap, 1);
    ui_repl_code_panel_invalidate_row_cache_for_test();
    ui_layout_code_panel_rect(&cp_x, &cp_y, &cp_w, NULL);
    status_my = snap.viewport.window_h - (cp_y + STATUSBAR_H / 2);
    gl_stub_trace_open(STATUSBAR_TRACE_PATH);
    ui_repl_code_panel_render_with_chrome(&snap, NULL);
    gl_stub_trace_close();
    warn_text = statusbar_trace_count_color_then_raster(warn_color);
    ASSERT_TRUE("readout and AA emit STATUS_WARN", warn_text >= 2);
    ASSERT_INT("action chips draw no well", statusbar_chip_well_count(), 0);

    fill_perf_hint_snap(&snap, 0);
    snap.perf_hint_culprit = GLR_PERF_CULPRIT_NONE;
    ui_repl_code_panel_invalidate_row_cache_for_test();
    gl_stub_trace_open(STATUSBAR_TRACE_PATH);
    ui_repl_code_panel_render_with_chrome(&snap, NULL);
    gl_stub_trace_close();
    warn_text = statusbar_trace_count_color_then_raster(warn_color);
    accent_text = statusbar_trace_count_color_then_raster(accent_color);
    ASSERT_INT("no STATUS_WARN text when the hint is off", warn_text, 0);
    ASSERT_TRUE("AA readout uses state color when the hint is off",
                accent_text > 0);

    scan_statusbar_hits(&snap, cp_x, cp_w, status_my,
                        &saw_hint, &saw_fix, &saw_dismiss);
    ASSERT_INT("inactive hint draws no readout", saw_hint, 0);
    ASSERT_INT("inactive hint draws no [off]", saw_fix, 0);
    ASSERT_INT("inactive hint draws no [x]", saw_dismiss, 0);
}

static void build_test_code_panel_layout(UiReplCodePanelLayout *layout,
                                         int cp_w, int text_x, int cp_h) {
    UiRenderSnapshot snap;

    make_test_ui_snapshot(&snap);
    ui_repl_code_panel_build_layout(&snap, layout, cp_w, text_x, cp_h);
}

/* Test-side helper: build a fresh ColorPickerView and hit-test against
 * the live viewport height. Mirrors ui_panels_hit_test's inline pattern
 * so legacy tests keep their `(mx, my)` shape. */
static UiHit ui_color_picker_hit_test_helper(int mx, int my) {
    ColorPickerView pv = color_picker_view();
    return ui_color_picker_hit_test(&pv, mx, my, ui_state_viewport().window_h);
}

static UiOverlayState build_help_overlay_input(void) {
    UiOverlayState in = {
        .visible    = ui_state_help().visible,
        .tab_idx    = editor_help_session_view().tab_idx,
        .scroll     = editor_help_session_view().scroll,
        .viewport_w = ui_state_viewport().window_w,
        .viewport_h = ui_state_viewport().window_h,
        .content    = glr_ctrl_help_overlay_content(),
    };
    return in;
}

static void test_help_overlay(void) {
    printf("Testing Help Overlay...\n");
    gl_stub_counts_reset();

    ui_state_help_mut()->visible = 0;
    { UiOverlayState in = build_help_overlay_input(); ui_tabbed_overlay_render(&in); }
    ASSERT_TRUE("help hidden -> no GL calls", gl_stub_counts[GL_STUB_glBegin] == 0);

    ui_state_help_mut()->visible = 1;
    ui_state_viewport_set_size(800, 600);
    editor_help_session_set_tab(0);
    editor_help_session_set_scroll(0);

    gl_stub_counts_reset();
    { UiOverlayState in = build_help_overlay_input(); ui_tabbed_overlay_render(&in); }
    ASSERT_GL_CALLS("help visible -> draws quads", GL_STUB_glBegin, 1);
    ASSERT_GL_CALLS("help visible -> calls glVertex2f", GL_STUB_glVertex2f, 4);
    ASSERT_GL_CALLS("help visible -> draws text", GL_STUB_glRasterPos2f, 10);
    ASSERT_GL_CALLS("help visible -> enables blending", GL_STUB_glEnable, 1);

    /* Switch tabs */
    editor_help_session_set_tab(1);
    gl_stub_counts_reset();
    { UiOverlayState in = build_help_overlay_input(); ui_tabbed_overlay_render(&in); }
    ASSERT_GL_CALLS("help tab 1 -> draws text", GL_STUB_glRasterPos2f, 10);
}

static void test_profile_panel(void) {
    UiProfileCollapseMask all_collapsed = ui_profile_panel_toggle_mask(
        prof_section_set_empty(), UI_PROFILE_PANEL_TOGGLE_ALL);
    UiProfilePanelState panel = ui_state_profile_panel();

    printf("Testing Profile Panel...\n");
    ASSERT_TRUE("profile tree has collapsible branches",
                !prof_section_set_is_empty(&all_collapsed));
    ASSERT_TRUE("profile tree starts with every branch collapsed",
                prof_section_set_equal(
                    &panel.collapsed_sections,
                    &all_collapsed));
    gl_stub_counts_reset();

    { UiProfilePanelView v = pp_view(PROFILE_PANEL_OFF); ui_profile_panel_render(&v); }
    ASSERT_TRUE("profile hidden -> no GL calls", gl_stub_counts[GL_STUB_glBegin] == 0);

    prof_frame_tick();
    prof_begin(PROF_FRAME_TOTAL);
    prof_end(PROF_FRAME_TOTAL);

    gl_stub_counts_reset();
    { UiProfilePanelView v = pp_view(PROFILE_PANEL_SECTIONS); ui_profile_panel_render(&v); }
    ASSERT_GL_CALLS("profile visible -> draws quads", GL_STUB_glBegin, 1);
    ASSERT_GL_CALLS("profile visible -> draws text", GL_STUB_glRasterPos2f, 5);
    ASSERT_GL_CALLS("profile visible -> calls glColor4f", GL_STUB_glColor4f, 1);

    /* Histogram mode keeps the same detailed section listing. */
    gl_stub_counts_reset();
    { UiProfilePanelView v = pp_view(PROFILE_PANEL_HISTOGRAM); ui_profile_panel_render(&v); }
    ASSERT_GL_CALLS("profile histogram -> draws detailed text", GL_STUB_glRasterPos2f, 10);
}

static void test_color_picker(void) {
    printf("Testing Color Picker...\n");

    /* Setup a command to edit */
    repl_state_document_count_set(1);
    test_ui_document_cmds()[0].type = CMD_COLOR3F;
    test_ui_document_cmds()[0].args[0] = 1.0f;
    test_ui_document_cmds()[0].args[1] = 0.0f;
    test_ui_document_cmds()[0].args[2] = 0.0f;
    test_ui_document_cmds()[0].valid = 1;
    test_ui_document_cmds()[0].has_vars = 0;

    ASSERT_TRUE("can edit color cmd", color_picker_can_edit_cmd(0));

    ui_state_viewport_set_size(800, 600);
    color_picker_start(0, 300);
    ASSERT_TRUE("picker is active", color_picker_active_line() == 0);

    gl_stub_counts_reset();
    { UiRenderSnapshot s; make_test_ui_snapshot(&s); ui_color_picker_render(&s.color_picker, s.viewport.window_w, s.viewport.window_h); }
    ASSERT_GL_CALLS("picker render -> draws quads", GL_STUB_glBegin, 1);
    ASSERT_GL_CALLS("picker render -> calls glVertex2f", GL_STUB_glVertex2f, 4);

    ColorPickerView view = color_picker_view();
    int sv_mx = view.rects.sv_x + 10;
    int sv_my = ui_state_viewport().window_h - (view.rects.sv_y + 10);

    /* Press SV square (CP_SV_SZ = 150) */
    color_picker_handle_press(sv_mx, sv_my);
    color_picker_handle_motion(sv_mx + 10, sv_my - 10);
    color_picker_handle_release();

    /* Press Hue bar */
    int hue_mx = view.rects.hue_x + 5;
    int hue_my = ui_state_viewport().window_h - (view.rects.hue_y + 10);
    color_picker_handle_press(hue_mx, hue_my);
    color_picker_handle_motion(hue_mx, hue_my - 10);
    color_picker_handle_release();

    /* Test Alpha support */
    test_ui_document_cmds()[0].type = CMD_COLOR4F;
    test_ui_document_cmds()[0].args[3] = 0.5f;
    color_picker_start(0, 300);

    gl_stub_counts_reset();
    { UiRenderSnapshot s; make_test_ui_snapshot(&s); ui_color_picker_render(&s.color_picker, s.viewport.window_w, s.viewport.window_h); }
    ASSERT_GL_CALLS("picker render with alpha -> draws quads", GL_STUB_glBegin, 1);

    view = color_picker_view();
    /* Press Alpha bar */
    int alp_mx = view.rects.alp_x + 5;
    int alp_my = ui_state_viewport().window_h - (view.rects.alp_y + 10);
    color_picker_handle_press(alp_mx, alp_my);
    color_picker_handle_motion(alp_mx, alp_my - 10);
    color_picker_handle_release();

    /* Test glClearColor limits */
    test_ui_document_cmds()[0].type = CMD_CLEAR_COLOR;
    color_picker_start(0, 300);
    view = color_picker_view();
    int sv_mx2 = view.rects.sv_x + 10;
    int sv_my2 = ui_state_viewport().window_h - (view.rects.sv_y + 10); // High V
    color_picker_handle_press(sv_mx2, sv_my2);
    color_picker_handle_release();

    /* Test CMD_TESS_COLOR writeback */
    test_ui_document_cmds()[0].type = CMD_TESS_COLOR;
    color_picker_start(0, 300);
    view = color_picker_view();
    color_picker_handle_press(view.rects.hue_x + 5, ui_state_viewport().window_h - (view.rects.hue_y + 10));
    color_picker_handle_release();

    /* Test RGB->HSV branches */
    color_picker_stop();
    test_ui_document_cmds()[0].type = CMD_COLOR3F;
    test_ui_document_cmds()[0].args[0] = 0.0f;
    test_ui_document_cmds()[0].args[1] = 1.0f;
    test_ui_document_cmds()[0].args[2] = 0.0f;
    color_picker_start(0, 300);

    test_ui_document_cmds()[0].args[0] = 0.0f;
    test_ui_document_cmds()[0].args[1] = 0.0f;
    test_ui_document_cmds()[0].args[2] = 1.0f;
    color_picker_start(0, 300);

    /* Open an uneditable command to hit coverage */
    test_ui_document_cmds()[0].type = CMD_BEGIN;
    color_picker_start(0, 300);

    /* Test invalid/vars constraints */
    test_ui_document_cmds()[0].type = CMD_COLOR3F;
    test_ui_document_cmds()[0].valid = 0;
    color_picker_can_edit_cmd(0);
    test_ui_document_cmds()[0].valid = 1;
    test_ui_document_cmds()[0].has_vars = 1;
    color_picker_can_edit_cmd(0);
    test_ui_document_cmds()[0].has_vars = 0;

    /* Out of bounds cmd_idx */
    color_picker_can_edit_cmd(-1);

    /* Test clicking outside picker */
    color_picker_start(0, 300);
    color_picker_handle_press(0, 0);

    /* Test clicking inside picker bounds but outside slider rects (consumed-no-op) */
    color_picker_start(0, 300);
    view = color_picker_view();
    int inside_mx = view.rects.sv_x + 5;
    int inside_my = ui_state_viewport().window_h - (view.rects.sv_y - 4);
    ColorPickerInputResult res_inside = color_picker_handle_press(inside_mx, inside_my);
    ASSERT_TRUE("inside click is consumed", res_inside.consumed == 1);
    ASSERT_TRUE("inside click does not close", res_inside.closed == 0);
    ASSERT_TRUE("picker stays open after inside click", color_picker_active_line() == 0);

    /* Test writeback short-circuit (mutated command type underneath) */
    color_picker_start(0, 300);
    view = color_picker_view();
    test_ui_document_cmds()[0].type = CMD_BEGIN;
    color_picker_handle_press(view.rects.sv_x + 10, ui_state_viewport().window_h - (view.rects.sv_y + 10));
    color_picker_handle_release();

    /* Test writeback short-circuit (command deleted underneath) */
    color_picker_start(0, 300);
    view = color_picker_view();
    repl_state_document_count_set(0);
    color_picker_handle_press(view.rects.sv_x + 10, ui_state_viewport().window_h - (view.rects.sv_y + 10));
    color_picker_handle_release();

    color_picker_stop();
    ASSERT_TRUE("picker closed", color_picker_active_line() == -1);

    /* --- Palettes ------------------------------------------------------ */
    color_picker_state_reset();   /* back to CP_TAB_BASIC */
    repl_state_document_count_set(1);
    test_ui_document_cmds()[0].type = CMD_COLOR3F;
    test_ui_document_cmds()[0].args[0] = 0.0f;
    test_ui_document_cmds()[0].args[1] = 0.0f;
    test_ui_document_cmds()[0].args[2] = 1.0f;   /* blue */
    test_ui_document_cmds()[0].valid = 1;
    test_ui_document_cmds()[0].has_vars = 0;
    color_picker_start(0, 300);

    view = color_picker_view();
    ASSERT_TRUE("default tab is Basic", view.palette_tab == CP_TAB_BASIC);
    ASSERT_INT("basic swatch count", view.swatch_count, 10);

    /* Click the Harmony tab segment (rightmost third of the strip). */
    int harm_seg_x = view.tab_x + view.tab_w * 5 / 6;
    int tab_my = ui_state_viewport().window_h - (view.tab_y - view.tab_h / 2);
    ColorPickerInputResult tab_res = color_picker_handle_press(harm_seg_x, tab_my);
    ASSERT_TRUE("tab click consumed", tab_res.consumed == 1);
    ASSERT_TRUE("tab click no writeback", tab_res.changed == 0);
    view = color_picker_view();
    ASSERT_TRUE("switched to Harmony tab", view.palette_tab == CP_TAB_HARMONY);
    ASSERT_INT("harmony swatch count", view.swatch_count, 4);
    /* Swatch 0 of the harmony set is the chosen color (current hue/sat/val). */
    {
        float r0, g0, b0;
        color_picker_hsv_to_rgb(view.hue, view.sat, view.val, &r0, &g0, &b0);
        TEST_ASSERT_FLOAT_DEFAULT(&g_harness, "harmony[0].r == chosen", view.swatches[0][0], r0);
        TEST_ASSERT_FLOAT_DEFAULT(&g_harness, "harmony[0].b == chosen", view.swatches[0][2], b0);
    }
    /* Hit-test reports a swatch hit over the first harmony cell. */
    {
        int sw_mx = view.pal_x + view.pal_cell / 2;
        int sw_my = ui_state_viewport().window_h - (view.pal_y - view.pal_cell / 2);
        UiHit hh = ui_color_picker_hit_test_helper(sw_mx, sw_my);
        ASSERT_TRUE("hit-test over swatch", hh.kind == UI_HIT_COLOR_SWATCH);
    }

    /* Switch back to Basic and click the red swatch (index 3); writeback
     * should land red into the document command. */
    color_picker_state_reset();
    color_picker_start(0, 300);
    view = color_picker_view();
    {
        int idx = 3;                       /* CP_BASIC red */
        int c = idx % view.pal_cols, r = idx / view.pal_cols;
        int sw_mx = view.pal_x + c * (view.pal_cell + view.pal_gap) + view.pal_cell / 2;
        int sw_top = view.pal_y - r * (view.pal_cell + view.pal_gap);
        int sw_my = ui_state_viewport().window_h - (sw_top - view.pal_cell / 2);
        ColorPickerInputResult sr = color_picker_handle_press(sw_mx, sw_my);
        ASSERT_TRUE("basic swatch click consumed", sr.consumed == 1);
        const GLCmd *cmd = repl_state_document_cmd_at(0);
        ASSERT_TRUE("red swatch -> r dominant", cmd->args[0] > 0.6f);
        ASSERT_TRUE("red swatch -> g small", cmd->args[1] < 0.4f);
        ASSERT_TRUE("red swatch -> b small", cmd->args[2] < 0.4f);
    }

    /* glClearColor clamps a bright (white) swatch to REPL_CLEAR_COLOR_MAX_V. */
    color_picker_state_reset();
    test_ui_document_cmds()[0].type = CMD_CLEAR_COLOR;
    test_ui_document_cmds()[0].args[3] = 1.0f;
    color_picker_start(0, 300);
    view = color_picker_view();
    {
        int idx = 1;                       /* CP_BASIC white */
        int sw_mx = view.pal_x + idx * (view.pal_cell + view.pal_gap) + view.pal_cell / 2;
        int sw_my = ui_state_viewport().window_h - (view.pal_y - view.pal_cell / 2);
        color_picker_handle_press(sw_mx, sw_my);
        const GLCmd *cmd = repl_state_document_cmd_at(0);
        ASSERT_TRUE("clearcolor swatch clamps r",
                    cmd->args[0] <= REPL_CLEAR_COLOR_MAX_V + 0.001f);
    }
    color_picker_stop();
    color_picker_state_reset();

    /* --- Hex readout + sticky harmony key ------------------------------ */
    repl_state_document_count_set(1);
    test_ui_document_cmds()[0].type = CMD_COLOR3F;
    test_ui_document_cmds()[0].args[0] = 1.0f;   /* pure red */
    test_ui_document_cmds()[0].args[1] = 0.0f;
    test_ui_document_cmds()[0].args[2] = 0.0f;
    test_ui_document_cmds()[0].valid = 1;
    test_ui_document_cmds()[0].has_vars = 0;
    color_picker_start(0, 300);
    view = color_picker_view();
    ASSERT_TRUE("hex readout for pure red", strcmp(view.hex, "#FF0000FF") == 0);

    /* Enter the Harmony tab -> key auto-seeds from the current (red) color. */
    {
        int harm_x = view.tab_x + view.tab_w * 5 / 6;
        int tab_my = ui_state_viewport().window_h - (view.tab_y - view.tab_h / 2);
        color_picker_handle_press(harm_x, tab_my);
    }
    view = color_picker_view();
    ASSERT_TRUE("harmony key seeded", view.key_set == 1);
    TEST_ASSERT_FLOAT_DEFAULT(&g_harness, "key swatch == red r", view.swatches[0][0], 1.0f);
    TEST_ASSERT_FLOAT_DEFAULT(&g_harness, "key swatch == red g", view.swatches[0][1], 0.0f);

    /* Drag the hue bar to change the current color; the key (swatch 0) must
     * NOT move - the tetrad stays anchored. */
    {
        int hue_mx = view.rects.hue_x + 5;
        int hue_my = ui_state_viewport().window_h - (view.rects.hue_y + 70);
        color_picker_handle_press(hue_mx, hue_my);
        color_picker_handle_release();
    }
    view = color_picker_view();
    TEST_ASSERT_FLOAT_DEFAULT(&g_harness, "key unchanged after hue drag", view.swatches[0][0], 1.0f);

    /* Close and reopen on a *different* command color: the key persists
     * across instances (tab stays Harmony, key not re-seeded). */
    color_picker_stop();
    test_ui_document_cmds()[0].args[0] = 0.0f;   /* green */
    test_ui_document_cmds()[0].args[1] = 1.0f;
    test_ui_document_cmds()[0].args[2] = 0.0f;
    color_picker_start(0, 300);
    view = color_picker_view();
    ASSERT_TRUE("tab persisted as Harmony", view.palette_tab == CP_TAB_HARMONY);
    TEST_ASSERT_FLOAT_DEFAULT(&g_harness, "key carried across instances", view.swatches[0][0], 1.0f);

    /* Hit-test reports the Set-key button, and pressing it re-anchors the
     * key to the current (green) color. */
    {
        int kb_mx = view.key_btn_x + view.key_btn_w / 2;
        int kb_my = ui_state_viewport().window_h - (view.key_btn_y - view.key_btn_h / 2);
        UiHit kh = ui_color_picker_hit_test_helper(kb_mx, kb_my);
        ASSERT_TRUE("hit-test over set-key button", kh.kind == UI_HIT_COLOR_SWATCH);
        ColorPickerInputResult kr = color_picker_handle_press(kb_mx, kb_my);
        ASSERT_TRUE("set-key consumed", kr.consumed == 1);
        ASSERT_TRUE("set-key no writeback", kr.changed == 0);
    }
    view = color_picker_view();
    TEST_ASSERT_FLOAT_DEFAULT(&g_harness, "key re-anchored to green g", view.swatches[0][1], 1.0f);
    TEST_ASSERT_FLOAT_DEFAULT(&g_harness, "key re-anchored to green r", view.swatches[0][0], 0.0f);

    color_picker_stop();
    color_picker_state_reset();

    /* Test swatch rendering - render reads from a transformer entry, not
     * from the document, so build a minimal one for the test. */
    gl_stub_counts_reset();
    {
        UiTransformer t = {
            .line_idx = 0,
            .char_start = -1,
            .char_end = -1,
            .kind = TRANSFORMER_COLOR_PICKER,
            .state.color = {
                .r = 0.5f, .g = 0.5f, .b = 0.5f, .a = 1.0f,
                .has_alpha = 0,
            },
        };
        ui_color_picker_render_swatch(&t, 100, 100, color_picker_active_line());
    }
    ASSERT_GL_CALLS("swatch render -> draws quads", GL_STUB_glBegin, 1);
}

/* Regression: when the color picker edits the line the cursor is parked
 * on, the editor input buffer is a live shadow of that line. The
 * writeback must update the shadow as well as the command store and editor
 * buffer text; otherwise the code panel keeps showing the pre-edit color, and
 * a later navigation re-commits the stale input over the picker's change
 * (commit_before_navigation), silently reverting it. */
static void test_color_picker_active_line_no_revert(void) {
    printf("Testing Color Picker active-line writeback...\n");

    glr_ctrl_reset_all();
    ui_state_viewport_set_size(800, 600);
    repl_load_example(0); /* Lit cube - has glColor3f(1, 1, 1); */

    int ci = -1;
    for (int i = 0; i < repl_state_document_count(); i++)
        if (repl_state_document_cmd_at(i)->type == CMD_COLOR3F) { ci = i; break; }
    ASSERT_TRUE("found a glColor3f line", ci >= 0);

    /* Park the cursor on the color line so its text is loaded into the
     * input buffer (the shadow). This is the precondition for the
     * regression. */
    editor_navigate_to_line(ci);
    ASSERT_INT("cursor parked on color line", editor_state_edit_line(), ci);

    color_picker_start(ci, 300);
    ColorPickerView view = color_picker_view();
    int vp_h = ui_state_viewport().window_h;
    int mx = view.rects.sv_x + 40;
    int my = vp_h - (view.rects.sv_y + 100);
    color_picker_handle_press(mx, my);
    color_picker_handle_motion(mx + 5, my - 5);
    color_picker_handle_release();

    const GLCmd *c = repl_state_document_cmd_at(ci);
    float wr = c->args[0], wg = c->args[1], wb = c->args[2];
    ASSERT_TRUE("picker actually changed the color",
                wr != 1.0f || wg != 1.0f || wb != 1.0f);
    /* The input shadow must track the writeback, not stay at (1,1,1). */
    ASSERT_TRUE("input buffer shadow refreshed (not stale)",
                strstr(editor_state_input().input, "1, 1, 1") == NULL);

    /* Click away: navigate elsewhere, which runs commit_before_navigation.
     * The picker's color must survive (not be reverted by a stale input). */
    color_picker_stop();
    editor_navigate_to_line(ci + 2);
    const GLCmd *c2 = repl_state_document_cmd_at(ci);
    ASSERT_TRUE("color persists after navigating away (r)", c2->args[0] == wr);
    ASSERT_TRUE("color persists after navigating away (g)", c2->args[1] == wg);
    ASSERT_TRUE("color persists after navigating away (b)", c2->args[2] == wb);
}

typedef struct {
    char text[64];
} AcTraceString;

static int capture_ac_trace_strings(const char *path, AcTraceString *out, int cap) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[256];
    int count = 0;
    int len = 0;
    while (fgets(line, sizeof(line), f)) {
        int ch = 0;
        if (strncmp(line, "glRasterPos2f", 13) == 0) {
            if (count < cap) {
                out[count].text[0] = '\0';
            }
            count++;
            len = 0;
        } else if (sscanf(line, "glutBitmapCharacter %d", &ch) == 1 ||
                   sscanf(line, "glutBitmapStringByte %d", &ch) == 1) {
            int slot = count - 1;
            if (slot >= 0 && slot < cap && len < 63) {
                out[slot].text[len++] = (char)ch;
                out[slot].text[len] = '\0';
            }
        }
    }
    fclose(f);
    return count < cap ? count : cap;
}

typedef struct {
    float x1, y1, x2, y2;
} AcTraceRect;

static int capture_ac_trace_rects(const char *path, AcTraceRect *out, int cap) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[256];
    int count = 0;
    while (fgets(line, sizeof(line), f)) {
        float x1, y1, x2, y2;
        if (sscanf(line, "glRectf %f %f %f %f", &x1, &y1, &x2, &y2) == 4) {
            if (count < cap) {
                out[count].x1 = x1;
                out[count].y1 = y1;
                out[count].x2 = x2;
                out[count].y2 = y2;
            }
            count++;
        }
    }
    fclose(f);
    return count < cap ? count : cap;
}

static void test_autocomplete_panel(void) {
    printf("Testing Autocomplete Panel...\n");
    gl_stub_counts_reset();

    /* 1. Hidden when match_count == 0 */
    editor_state_autocomplete_mut()->match_count = 0;
    { UiRenderSnapshot s; make_test_ui_snapshot(&s); ui_autocomplete_panel_render(&s, 100, 100); }
    ASSERT_TRUE("ac hidden -> no GL calls", gl_stub_counts[GL_STUB_glBegin] == 0);

    /* 2. Visible with 2 items (<= MAX_AC_VISIBLE, no scrollbar) */
    editor_state_autocomplete_mut()->match_count = 2;
    editor_state_autocomplete_mut()->matches[0] = "glVertex3f";
    editor_state_autocomplete_mut()->matches[1] = "glVertex2f";
    editor_state_autocomplete_mut()->selected_idx = 0;
    editor_state_autocomplete_mut()->scroll_top = 0;

    gl_stub_counts_reset();
    { UiRenderSnapshot s; make_test_ui_snapshot(&s); ui_autocomplete_panel_render(&s, 100, 100); }
    ASSERT_INT("ac 2 rows -> 2 text rows + 1 hint = 3 text draws",
               gl_stub_counts[GL_STUB_glRasterPos2f], 3);
    ASSERT_INT("ac 2 rows -> 1 panel rect + 1 selection rect = 2 rects",
               gl_stub_counts[GL_STUB_glRectf], 2);

    /* 3. 10/11 item scrollbar boundary test */
    static const char *k_twelve_items[12] = {
        "item0", "item1", "item2", "item3", "item4", "item5",
        "item6", "item7", "item8", "item9", "item10", "item11"
    };
    /* Exactly 10 items (fits without scrollbar) */
    editor_state_autocomplete_mut()->match_count = 10;
    for (int i = 0; i < 10; i++) {
        editor_state_autocomplete_mut()->matches[i] = k_twelve_items[i];
    }
    editor_state_autocomplete_mut()->selected_idx = 0;
    editor_state_autocomplete_mut()->scroll_top = 0;

    gl_stub_counts_reset();
    { UiRenderSnapshot s; make_test_ui_snapshot(&s); ui_autocomplete_panel_render(&s, 100, 100); }
    ASSERT_INT("ac 10 items (boundary) -> 10 text rows + 1 hint = 11 text draws",
               gl_stub_counts[GL_STUB_glRasterPos2f], 11);
    ASSERT_INT("ac 10 items (boundary) -> no scrollbar (2 rects)",
               gl_stub_counts[GL_STUB_glRectf], 2);

    /* Exactly 11 items (first count with scrollbar) */
    editor_state_autocomplete_mut()->match_count = 11;
    editor_state_autocomplete_mut()->matches[10] = k_twelve_items[10];

    gl_stub_counts_reset();
    { UiRenderSnapshot s; make_test_ui_snapshot(&s); ui_autocomplete_panel_render(&s, 100, 100); }
    ASSERT_INT("ac 11 items (boundary) -> 10 visible text rows + 1 hint = 11 text draws",
               gl_stub_counts[GL_STUB_glRasterPos2f], 11);
    ASSERT_INT("ac 11 items (boundary) -> scrollbar present (4 rects)",
               gl_stub_counts[GL_STUB_glRectf], 4);

    /* 4. Visible with 12 items (> MAX_AC_VISIBLE, windowed to 10 rows + scrollbar) */
    editor_state_autocomplete_mut()->match_count = 12;
    editor_state_autocomplete_mut()->matches[11] = k_twelve_items[11];
    editor_state_autocomplete_mut()->selected_idx = 0;
    editor_state_autocomplete_mut()->scroll_top = 0;

    gl_stub_counts_reset();
    gl_stub_trace_open("build/test_ac_trace_top.txt");
    { UiRenderSnapshot s; make_test_ui_snapshot(&s); ui_autocomplete_panel_render(&s, 100, 100); }
    gl_stub_trace_close();

    ASSERT_INT("ac 12 rows at scroll_top 0 -> exactly 10 visible text rows + 1 hint = 11 text draws",
               gl_stub_counts[GL_STUB_glRasterPos2f], 11);
    ASSERT_INT("ac 12 rows -> 2 panel/selection rects + 2 scrollbar rects = 4 rects",
               gl_stub_counts[GL_STUB_glRectf], 4);

    AcTraceRect rects_top[8];
    int n_rects_top = capture_ac_trace_rects("build/test_ac_trace_top.txt", rects_top, 8);
    ASSERT_INT("captured 4 rects at scroll_top 0", n_rects_top, 4);

    /* 5. Offset rendering at scroll_top = 2 & thumb movement */
    editor_state_autocomplete_mut()->selected_idx = 11;
    editor_state_autocomplete_mut()->scroll_top = 2;

    gl_stub_counts_reset();
    gl_stub_trace_open("build/test_ac_trace_bot.txt");
    { UiRenderSnapshot s; make_test_ui_snapshot(&s); ui_autocomplete_panel_render(&s, 100, 100); }
    gl_stub_trace_close();

    AcTraceString captured[16];
    int n_captured = capture_ac_trace_strings("build/test_ac_trace_bot.txt", captured, 16);
    ASSERT_INT("captured 11 text rows", n_captured, 11);
    ASSERT_STR("first drawn string is matches[2]", captured[0].text, "item2");
    ASSERT_STR("tenth drawn string is matches[11]", captured[9].text, "item11");
    ASSERT_STR("hint string is Tab to accept", captured[10].text, "Tab to accept");

    AcTraceRect rects_bot[8];
    int n_rects_bot = capture_ac_trace_rects("build/test_ac_trace_bot.txt", rects_bot, 8);
    ASSERT_INT("captured 4 rects at scroll_top 2", n_rects_bot, 4);

    /* Verify thumb moved downward between scroll_top 0 and scroll_top 2 */
    ASSERT_TRUE("scrollbar thumb top moved down when scrolled",
                rects_bot[3].y2 < rects_top[3].y2);
    ASSERT_TRUE("scrollbar thumb bot moved down when scrolled",
                rects_bot[3].y1 < rects_top[3].y1);

    /* 6. Geometry & hit testing */
    int rx, ry, rw, rh;
    ui_autocomplete_panel_rect(editor_state_autocomplete(), 100, 100, &rx, &ry, &rw, &rh);
    ASSERT_TRUE("popup rect has positive dimensions", rw > 0 && rh > 0);
    ASSERT_TRUE("hit test inside popup rect",
                ui_autocomplete_panel_hit_test(editor_state_autocomplete(), 100, 100, rx + 10, ry + 10));
    ASSERT_TRUE("hit test outside popup rect",
                !ui_autocomplete_panel_hit_test(editor_state_autocomplete(), 100, 100, rx - 20, ry));
}

static void test_variable_panel(void) {
    printf("Testing Variable Panel...\n");
    gl_stub_counts_reset();

    variable_panel_state_mut()->visible = 0;
    { UiRenderSnapshot s; make_test_ui_snapshot(&s); UiVariablePanelView v = ui_app_variable_panel_view(&s); ui_variable_panel_render(&v); }
    ASSERT_TRUE("var panel hidden -> no GL calls", gl_stub_counts[GL_STUB_glBegin] == 0);

    variable_panel_state_mut()->visible = 1;
    g_num_predef_vars_mut = 1;
    strcpy(g_predef_vars_mut[0].name, "x");
    g_predef_vars_mut[0].value = 1.0f;

    gl_stub_counts_reset();
    { UiRenderSnapshot s; make_test_ui_snapshot(&s); UiVariablePanelView v = ui_app_variable_panel_view(&s); ui_variable_panel_render(&v); }
    ASSERT_GL_CALLS("var panel visible -> draws quads", GL_STUB_glBegin, 1);
    ASSERT_GL_CALLS("var panel visible -> draws text", GL_STUB_glRasterPos2f, 2);
    ASSERT_GL_CALLS("var panel visible -> calls glColor4f", GL_STUB_glColor4f, 1);

    {
        float bool_value = 1.0f;
        UiVariable bool_var = {
            .name = "flag",
            .value = &bool_value,
            .tuned = 0,
            .is_bool = 1,
            .written = 0
        };
        UiVariablePanelView bool_view = {
            .visible = 1,
            .window_w = 800,
            .window_h = 600,
            .panel_x = 100,
            .panel_y = 100,
            .vars = &bool_var,
            .var_count = 1,
            .drag_active_var = -1,
            .drag_coarse = 0,
            .collapsed = 0,
            .time_row = -1,
            .time_playing = 0
        };
        AcTraceString text[8];
        int n;
        int found_bracket;
        int found_label;

        gl_stub_trace_open("build/test_variable_panel_bool_yes.txt");
        ui_variable_panel_render(&bool_view);
        gl_stub_trace_close();
        n = capture_ac_trace_strings(
            "build/test_variable_panel_bool_yes.txt", text, 8);
        found_label = 0;
        found_bracket = 0;
        for (int i = 0; i < n; i++) {
            if (strstr(text[i].text, "YES") != NULL)
                found_label = 1;
            if (strstr(text[i].text, "[x]") != NULL)
                found_bracket = 1;
        }
        ASSERT_TRUE("bool panel displays YES", found_label);
        ASSERT_TRUE("bool panel omits [x]", !found_bracket);

        bool_value = 0.0f;
        gl_stub_trace_open("build/test_variable_panel_bool_no.txt");
        ui_variable_panel_render(&bool_view);
        gl_stub_trace_close();
        n = capture_ac_trace_strings(
            "build/test_variable_panel_bool_no.txt", text, 8);
        found_label = 0;
        found_bracket = 0;
        for (int i = 0; i < n; i++) {
            if (strstr(text[i].text, "NO") != NULL)
                found_label = 1;
            if (strstr(text[i].text, "[ ]") != NULL)
                found_bracket = 1;
        }
        ASSERT_TRUE("bool panel displays NO", found_label);
        ASSERT_TRUE("bool panel omits [ ]", !found_bracket);
    }

    /* Test hit testing */
    int row = -1;
    ui_state_viewport_set_size(800, 600);
    int px, py, pw, ph;
    vp_rect(1, &px, &py, &pw, &ph);
    ASSERT_TRUE("hit test in panel",
                vp_hit_row(1, px + 10,
                           ui_state_viewport().window_h - (py + 10), &row));
    ASSERT_TRUE("hit test outside panel",
                !vp_hit_row(1, 0, 0, &row));
}

static void test_ui_clamp_panel_y_honors_edge_pad(void) {
    ASSERT_INT("4px edge pad clamps above status inset",
               ui_clamp_panel_y(0, 120, 20, 0, 0,
                                STATUSBAR_H, 4),
               STATUSBAR_H + 4);
    ASSERT_INT("custom edge pad is preserved",
               ui_clamp_panel_y(0, 120, 20, 0, 0,
                                STATUSBAR_H, 12),
               STATUSBAR_H + 12);
    ASSERT_INT("top layout overflow parks at scene top with pad",
               ui_clamp_panel_y(0, 40, 30, 100, 1,
                                STATUSBAR_H, 8),
               40 - 30 - 8);
    ASSERT_INT("non-top overflow parks above bottom inset",
               ui_clamp_panel_y(0, 40, 30, 100, 0,
                                STATUSBAR_H, 8),
               STATUSBAR_H + 8);
}

static void test_menu_bar(void) {
    printf("Testing Menu Bar...\n");
    gl_stub_counts_reset();

    ui_state_viewport_set_size(800, 600);
    glr_state_presentation_mut()->code_panel_layout = CODE_PANEL_LAYOUT_LEFT; glr_ctrl_sync_ui_chrome();
    ui_state_code_panel_mut()->panel_frac = 0.5f;

    gl_stub_counts_reset();
    { UiRenderSnapshot s; make_test_ui_snapshot(&s); ui_menu_bar_render(&s); }
    ASSERT_GL_CALLS("menu bar render -> draws quads", GL_STUB_glBegin, 1);
    ASSERT_GL_CALLS("menu bar render -> draws text", GL_STUB_glRasterPos2f, 2);

    /* Test hits */
    ASSERT_TRUE("menu hit", ui_menu_bar_hit_test(test_menu_bar_view(), 20, 10).kind == UI_HIT_MENU_BUTTON);
    /* Pins are on the right side of the code panel.
     * With CP LEFT and frac 0.5, cp_w = 400.
     */
    ASSERT_TRUE("pin hit", ui_menu_bar_hit_test(test_menu_bar_view(), 380, 10).kind == UI_HIT_PIN_BUTTON);

    /* Test dropdown. Web build exempt: menu_visible() hides menu 0 (File)
     * under __EMSCRIPTEN__, so it never opens and renders no rows. */
#if !defined(__EMSCRIPTEN__)
    ui_menu_bar_set_open_menu(0, 0.0f); // File menu
    ASSERT_TRUE("dropdown open", ui_menu_bar_menu_dropdown_is_open());

    gl_stub_counts_reset();
    { UiRenderSnapshot s; make_test_ui_snapshot(&s); ui_menu_bar_render_example_dropdown(&s); }
    ASSERT_GL_CALLS("dropdown render -> draws quads", GL_STUB_glBegin, 1);

    /* Dropdown item hit */
    ASSERT_TRUE("dropdown item hit", ui_menu_bar_hit_test(test_menu_bar_view(), 20, 100).kind == UI_HIT_MENU_ITEM);
#endif

    /* Test config menu */
    ui_menu_bar_open_config(0.0f);
    ASSERT_TRUE("config menu open", ui_menu_bar_open_menu_id() == GLR_MENU_CONFIG);

    /* Test search overlay */
    editor_state_search_mut()->active = 1;
    gl_stub_counts_reset();
    { UiRenderSnapshot s; make_test_ui_snapshot(&s); ui_menu_bar_render_search_overlay(&s); }
    ASSERT_GL_CALLS("search overlay -> draws quads", GL_STUB_glBegin, 1);

    ui_menu_bar_close();
    ASSERT_TRUE("menu closed", !ui_menu_bar_menu_dropdown_is_open());
}

/* ui_panels_hit_test classifies pointer location
 * as a UiHit without mutating state.
 *
 * Layout-agnostic: every probe point is derived from the live
 * ui_layout_*_rect() geometry (the code-text row is found by scanning,
 * not hand-computed), and the layout + panel fraction are pinned
 * explicitly. The test therefore does not depend on
 * CFG_DEFAULT_CODE_PANEL_LAYOUT / CFG_DEFAULT_PANEL_FRAC and is run
 * across all three split layouts so a defaults change can't silently
 * shift the regions out from under it. */
static void test_ui_panels_hit_test(void) {
    const int layouts[3] = {
        CODE_PANEL_LAYOUT_TOP,
        CODE_PANEL_LAYOUT_BOTTOM,
        CODE_PANEL_LAYOUT_LEFT,
    };

    for (int li = 0; li < 3; li++) {
        const char *tag = layouts[li] == CODE_PANEL_LAYOUT_TOP    ? " [top]"
                        : layouts[li] == CODE_PANEL_LAYOUT_BOTTOM ? " [bottom]"
                                                                  : " [left]";
        char lbl[80];
        int linenum_w = 4 * FONT_W;
        int idx_col_w = 6 * FONT_W;
        int text_x = CODE_MARGIN_X + linenum_w + FONT_W + idx_col_w;
        int sx, sy, sw, sh;
        int cp_x, cp_y, cp_w, cp_h;
        int win_h;
        int row_my = -1;
        UiReplCodePanelLayout layout;
        UiHit h;

        glr_ctrl_reset_all();
        glr_state_presentation_mut()->code_panel_layout = layouts[li];
        glr_ctrl_sync_ui_chrome();
        ui_state_viewport_set_size(1200, 600);
        ui_state_code_panel_mut()->panel_frac = 0.45f;
        editor_scroll_follow_cursor_set(0);
        editor_feed_line("glBegin(GL_POINTS);");

        win_h = ui_state_viewport().window_h;
        ui_layout_scene_rect(&sx, &sy, &sw, &sh);
        ui_layout_code_panel_rect(&cp_x, &cp_y, &cp_w, &cp_h);
        build_test_code_panel_layout(&layout, cp_w, text_x, cp_h);
        editor_scroll_set(ui_repl_code_panel_rows_before_cmd(&layout, 0));  /* skip chrome */

        /* Scene: centre of the scene rect (GL -> GLUT my). */
        snprintf(lbl, sizeof lbl, "scene hit kind%s", tag);
        h = ui_panels_hit_test_current_snapshot(sx + sw / 2,
                                                win_h - (sy + sh / 2), 0);
        ASSERT_TRUE(lbl, h.kind == UI_HIT_SCENE);

        /* Code text: first my (top-down) at the text column that the
         * panel classifies as CODE_TEXT - found by scan so no row-y
         * math leaks layout/scroll/chrome assumptions in. */
        {
            int mx = cp_x + text_x + 2 * FONT_W;
            for (int my = 0; my < win_h; my++) {
                h = ui_panels_hit_test_current_snapshot(mx, my, 0);
                if (h.kind == UI_HIT_CODE_TEXT) { row_my = my; break; }
            }
        }
        snprintf(lbl, sizeof lbl, "code-panel text hit kind%s", tag);
        ASSERT_TRUE(lbl, row_my >= 0);

        if (row_my >= 0) {
            /* Gutter: same row, mx left of text_x. */
            snprintf(lbl, sizeof lbl, "code-panel gutter hit kind%s", tag);
            h = ui_panels_hit_test_current_snapshot(cp_x + CODE_MARGIN_X + 1,
                                                    row_my, 0);
            ASSERT_TRUE(lbl, h.kind == UI_HIT_CODE_GUTTER);

            /* Help overlay takes priority over the same panel point. */
            ui_state_help_mut()->visible = 1;
            snprintf(lbl, sizeof lbl, "help overlay takes priority%s", tag);
            h = ui_panels_hit_test_current_snapshot(cp_x + text_x + 2 * FONT_W,
                                                    row_my, 0);
            ASSERT_TRUE(lbl, h.kind == UI_HIT_HELP_PANEL);
            ui_state_help_mut()->visible = 0;
        }

        /* Statusbar strip (bottom STATUSBAR_H of the panel) consumes
         * clicks as panel chrome. Probed over the leading "N/M cmds"
         * readout: the strip's actionable segments (the right-hand chip
         * cluster, the AA readout at the end of the left cluster) own
         * their own kinds, so an arbitrary strip pixel is not a chrome
         * control point. */
        snprintf(lbl, sizeof lbl, "statusbar consumes clicks%s", tag);
        h = ui_panels_hit_test_current_snapshot(
                cp_x + CODE_MARGIN_X, win_h - (cp_y + STATUSBAR_H / 2), 0);
        ASSERT_TRUE(lbl, h.kind == UI_HIT_CODE_PANEL_CHROME);

        if (cp_w >= 700) {
            UiRenderSnapshot status_snap;
            int saw_clear = 0;
            int saw_copy = 0;
            int saw_cut = 0;
            int saw_paste = 0;
            int saw_undo = 0;
            int saw_redo = 0;
            int saw_aa = 0;
            int saw_aa_passes = 0;
            int saw_vlabels = 0;
            int saw_scope = 0;
            int saw_poly = 0;
            int status_my = win_h - (cp_y + STATUSBAR_H / 2);
            int mx;

            make_test_ui_snapshot(&status_snap);
            for (mx = cp_x; mx < cp_x + cp_w; mx++) {
                h = ui_panels_hit_test(&status_snap, mx, status_my, 0);
                if (h.kind == UI_HIT_CODE_CLEAR_ALL) saw_clear = 1;
                if (h.kind == UI_HIT_CODE_COPY)      saw_copy = 1;
                if (h.kind == UI_HIT_CODE_CUT)       saw_cut = 1;
                if (h.kind == UI_HIT_CODE_PASTE)     saw_paste = 1;
                if (h.kind == UI_HIT_CODE_UNDO)      saw_undo = 1;
                if (h.kind == UI_HIT_CODE_REDO)      saw_redo = 1;
                if (h.kind == UI_HIT_CODE_AA_STATUS)
                    saw_aa = 1;
                if (h.kind == UI_HIT_CODE_AA_PASSES_STATUS)
                    saw_aa_passes = 1;
                if (h.kind == UI_HIT_CODE_VERTEX_LABELS_STATUS)
                    saw_vlabels = 1;
                if (h.kind == UI_HIT_CODE_OVERLAY_SCOPE_STATUS)
                    saw_scope = 1;
                if (h.kind == UI_HIT_CODE_POLY_HIGHLIGHT_STATUS)
                    saw_poly = 1;
            }
            snprintf(lbl, sizeof lbl, "statusbar trash hit kind%s", tag);
            ASSERT_TRUE(lbl, saw_clear);
            snprintf(lbl, sizeof lbl, "statusbar copy hit kind%s", tag);
            ASSERT_TRUE(lbl, saw_copy);
            snprintf(lbl, sizeof lbl, "statusbar cut hit kind%s", tag);
            ASSERT_TRUE(lbl, saw_cut);
            snprintf(lbl, sizeof lbl, "statusbar paste hit kind%s", tag);
            ASSERT_TRUE(lbl, saw_paste);
            snprintf(lbl, sizeof lbl, "statusbar undo hit kind%s", tag);
            ASSERT_TRUE(lbl, saw_undo);
            snprintf(lbl, sizeof lbl, "statusbar redo hit kind%s", tag);
            ASSERT_TRUE(lbl, saw_redo);
            snprintf(lbl, sizeof lbl, "statusbar AA mode hit kind%s", tag);
            ASSERT_TRUE(lbl, saw_aa);
            snprintf(lbl, sizeof lbl, "statusbar AA passes hit kind%s", tag);
            ASSERT_TRUE(lbl, saw_aa_passes);
            snprintf(lbl, sizeof lbl, "statusbar vertex labels hit kind%s", tag);
            ASSERT_TRUE(lbl, saw_vlabels);
            snprintf(lbl, sizeof lbl, "statusbar overlay scope hit kind%s", tag);
            ASSERT_TRUE(lbl, saw_scope);
            snprintf(lbl, sizeof lbl, "statusbar polygon highlight hit kind%s", tag);
            ASSERT_TRUE(lbl, saw_poly);
        }
    }
}

/* Hit-test entry points for ui_menu_bar,
 * ui_color_picker, ui_variable_panel return passive UiHit
 * classifications without mutating state. ui_panels_hit_test
 * dispatches to them in priority order. */
static void test_ui_menu_bar_hit_test(void) {
    glr_ctrl_reset_all();
    ui_state_viewport_set_size(800, 600);
    glr_state_presentation_mut()->code_panel_layout = CODE_PANEL_LAYOUT_LEFT; glr_ctrl_sync_ui_chrome();
    ui_state_code_panel_mut()->panel_frac = 0.5f;

    /* Outside menu bar entirely (well below it). */
    UiHit h_none = ui_menu_bar_hit_test(test_menu_bar_view(), 20, 400);
    ASSERT_TRUE("menu bar miss -> NONE", h_none.kind == UI_HIT_NONE);

    /* Top-level menu button (File at left edge, my within bar). The
     * J2.1 split emits UI_HIT_MENU_BUTTON for top-level labels with
     * cmd_idx = menu_id; the controller does not read ui_menu_bar
     * state to distinguish a top-level click from a dropdown row. */
    ui_menu_bar_close();
    UiHit h_menu = ui_menu_bar_hit_test(test_menu_bar_view(), 20, 10);
    ASSERT_TRUE("menu top-level hit kind",
                h_menu.kind == UI_HIT_MENU_BUTTON);
    ASSERT_TRUE("menu top-level cmd_idx is menu_id",
                h_menu.cmd_idx >= 0 && h_menu.cmd_idx < 3);

    /* Pin button (right side, mx near right edge). */
    UiHit h_pin = ui_menu_bar_hit_test(test_menu_bar_view(), 380, 10);
    ASSERT_TRUE("pin hit kind", h_pin.kind == UI_HIT_PIN_BUTTON);
    ASSERT_TRUE("pin item_idx populated", h_pin.item_idx >= 0);

    /* Open a menu, then a click on a dropdown row reports
     * UI_HIT_MENU_ITEM with cmd_idx = open_menu_id and item_idx =
     * row. */
#if !defined(__EMSCRIPTEN__)  /* menu 0 (File) is hidden on the web build */
    ui_menu_bar_set_open_menu(0, 0.0f); /* File menu */
    UiHit h_row = ui_menu_bar_hit_test(test_menu_bar_view(), 20, 100);
    ASSERT_TRUE("dropdown row hit kind",
                h_row.kind == UI_HIT_MENU_ITEM);
    ASSERT_TRUE("dropdown row cmd_idx is menu_id",
                h_row.cmd_idx == 0);
    ASSERT_TRUE("dropdown row item_idx populated", h_row.item_idx >= 0);
    ui_menu_bar_close();
#endif
}

static void test_ui_color_picker_hit_test(void) {
    glr_ctrl_reset_all();
    ui_state_viewport_set_size(800, 600);

    /* No picker active -> miss. */
    UiHit h_closed = ui_color_picker_hit_test_helper(400, 300);
    ASSERT_TRUE("closed picker -> NONE", h_closed.kind == UI_HIT_NONE);

    /* Open a picker on a color command. The picker positions itself
     * relative to the code-panel rect, so probe the actual rect by
     * sweeping mx / my for the click coordinate that hits SV (region 1). */
    repl_state_document_count_set(1);
    test_ui_document_cmds()[0].type = CMD_COLOR3F;
    test_ui_document_cmds()[0].args[0] = 1.0f;
    test_ui_document_cmds()[0].args[1] = 0.0f;
    test_ui_document_cmds()[0].args[2] = 0.0f;
    test_ui_document_cmds()[0].valid = 1;
    test_ui_document_cmds()[0].has_vars = 0;
    color_picker_start(0, 300);

    int win_h = ui_state_viewport().window_h;
    int sv_mx = -1, sv_my = -1;
    int hue_mx = -1, hue_my = -1;
    for (int my = 0; my < win_h; my += 4) {
        for (int mx = 0; mx < ui_state_viewport().window_w; mx += 4) {
            UiHit h = ui_color_picker_hit_test_helper(mx, my);
            if (h.kind == UI_HIT_COLOR_SWATCH && h.item_idx == 1 && sv_mx < 0) {
                sv_mx = mx; sv_my = my;
            }
            if (h.kind == UI_HIT_COLOR_SWATCH && h.item_idx == 2 && hue_mx < 0) {
                hue_mx = mx; hue_my = my;
            }
        }
    }
    ASSERT_TRUE("SV rect probed", sv_mx >= 0);
    ASSERT_TRUE("hue rect probed", hue_mx >= 0);

    UiHit h_sv = ui_color_picker_hit_test_helper(sv_mx, sv_my);
    ASSERT_TRUE("SV hit kind", h_sv.kind == UI_HIT_COLOR_SWATCH);
    ASSERT_TRUE("SV cmd_idx is 0", h_sv.cmd_idx == 0);
    ASSERT_TRUE("SV item_idx is 1", h_sv.item_idx == 1);

    UiHit h_hue = ui_color_picker_hit_test_helper(hue_mx, hue_my);
    ASSERT_TRUE("hue hit kind", h_hue.kind == UI_HIT_COLOR_SWATCH);
    ASSERT_TRUE("hue item_idx is 2", h_hue.item_idx == 2);

    /* Click far outside picker -> NONE. */
    UiHit h_miss = ui_color_picker_hit_test_helper(0, 0);
    ASSERT_TRUE("picker miss -> NONE", h_miss.kind == UI_HIT_NONE);
    color_picker_stop();
}

/* Build a view with a clock row so the frame stepper is present. The panel
 * helpers above deliberately pass VP_NO_CLOCK_ROW; this one is the stepper's. */
static UiHit vp_hit_test_clock(int count, int time_row, int time_playing,
                               int mx, int my) {
    UiVariablePanelView v =
        ui_app_variable_panel_view_live(count, time_row, time_playing);
    return ui_variable_panel_hit_test(&v, mx, my);
}

static void test_ui_variable_panel_hit_test(void) {
    glr_ctrl_reset_all();
    ui_state_viewport_set_size(800, 600);

    /* Panel hidden -> always miss. */
    variable_panel_state_mut()->visible = 0;
    UiHit h_off = vp_hit_test(0, 700, 100);
    ASSERT_TRUE("hidden panel -> NONE", h_off.kind == UI_HIT_NONE);

    /* Visible panel with one declared variable. */
    variable_panel_state_mut()->visible = 1;
    g_num_predef_vars_mut = 1;
    strcpy(g_predef_vars_mut[0].name, "x");
    g_predef_vars_mut[0].value = 1.0f;

    int px, py, pw, ph;
    vp_rect(1, &px, &py, &pw, &ph);
    int my = ui_state_viewport().window_h - (py + 10);

    UiHit h_row = vp_hit_test(1, px + 10, my);
    ASSERT_TRUE("row hit kind", h_row.kind == UI_HIT_VARIABLE_SLIDER);
    ASSERT_TRUE("row item_idx populated",
                h_row.item_idx >= 0 && h_row.item_idx < g_num_predef_vars);

    /* Click outside the panel rect -> NONE. */
    UiHit h_out = vp_hit_test(1, 0, 0);
    ASSERT_TRUE("outside panel -> NONE", h_out.kind == UI_HIT_NONE);

    /* The collapse chip's hit cell must cover the glyphs that are actually
     * drawn - the top text row of the panel, right-aligned - and not the
     * empty lower part of the nominal title band. Sizing the cell to
     * VAR_TITLE_H would put the clickable area below the visible "[-]". */
    int chip_mx = px + pw - 10;               /* inside the 3-char chip column */
    int glyph_my = ui_state_viewport().window_h - (py + ph - 8);
    UiHit h_chip = vp_hit_test(1, chip_mx, glyph_my);
    ASSERT_TRUE("chip glyph row hits collapse toggle",
                h_chip.kind == UI_HIT_VARIABLE_COLLAPSE_TOGGLE);

    int below_my = ui_state_viewport().window_h - (py + ph - 24);
    UiHit h_below = vp_hit_test(1, chip_mx, below_my);
    ASSERT_TRUE("below the chip glyphs is not the toggle",
                h_below.kind != UI_HIT_VARIABLE_COLLAPSE_TOGGLE);

    /* Left of the chip column, on the title text itself, is not the toggle. */
    UiHit h_title = vp_hit_test(1, px + 10, glyph_my);
    ASSERT_TRUE("title text is not the toggle",
                h_title.kind != UI_HIT_VARIABLE_COLLAPSE_TOGGLE);
}

/* The clock row's frame stepper: it lives inside a slider row's rect, so the
 * only thing keeping it clickable is that the panel tests it before the row.
 * These assertions pin that ordering, the +1/-1 direction, and the two states
 * that make it inert. */
static void test_ui_variable_panel_time_stepper(void) {
    glr_ctrl_reset_all();
    ui_state_viewport_set_size(800, 600);

    variable_panel_state_mut()->visible = 1;
    g_num_predef_vars_mut = 2;
    strcpy(g_predef_vars_mut[0].name, "t");
    g_predef_vars_mut[0].value = 0.0f;
    strcpy(g_predef_vars_mut[1].name, "x");
    g_predef_vars_mut[1].value = 1.0f;

    int px, py, pw, ph;
    vp_rect(2, &px, &py, &pw, &ph);
    int win_h = ui_state_viewport().window_h;

    /* Row 0's vertical centre, and the gutter the stepper is drawn in: the
     * pair is centred on the row, so up is above centre and down below. */
    int inner_top = py + ph - 6 /* VAR_PANEL_PAD */ - 20 /* VAR_TITLE_H */;
    int row0_center = inner_top - 20 /* VAR_ROW_H */ + 10;
    int step_mx = px + pw - 8 /* VAR_TRACK_PAD_RIGHT */ - 7; /* mid-button */
    int up_my   = win_h - (row0_center + 5);
    int down_my = win_h - (row0_center - 5);

    UiHit h_up = vp_hit_test_clock(2, 0, 0, step_mx, up_my);
    ASSERT_TRUE("stepper up hit kind",
                h_up.kind == UI_HIT_VARIABLE_TIME_STEP);
    ASSERT_INT("stepper up is +1", h_up.item_idx, 1);

    UiHit h_dn = vp_hit_test_clock(2, 0, 0, step_mx, down_my);
    ASSERT_TRUE("stepper down hit kind",
                h_dn.kind == UI_HIT_VARIABLE_TIME_STEP);
    ASSERT_INT("stepper down is -1", h_dn.item_idx, -1);

    /* Same pixels are inside row 0, so a row-first dispatch would have
     * classified them as a slider drag. */
    UiHit h_row = vp_hit_test(2, step_mx, up_my);
    ASSERT_TRUE("without a clock row the same pixels are the slider",
                h_row.kind == UI_HIT_VARIABLE_SLIDER);

    /* Inert while the clock runs: drawn, but not clickable. */
    UiHit h_playing = vp_hit_test_clock(2, 0, 1, step_mx, up_my);
    ASSERT_TRUE("running clock -> stepper inert",
                h_playing.kind == UI_HIT_VARIABLE_SLIDER);

    /* The stepper belongs to the clock row alone: row 1's gutter is slider. */
    {
        int row1_center = inner_top - 2 * 20 + 10;
        UiHit h_other = vp_hit_test_clock(2, 0, 0, step_mx,
                                          win_h - (row1_center + 5));
        ASSERT_TRUE("non-clock row gutter is still the slider",
                    h_other.kind == UI_HIT_VARIABLE_SLIDER);
    }

    /* Collapsed: no rows, so no stepper. */
    variable_panel_state_mut()->collapsed = 1;
    UiHit h_collapsed = vp_hit_test_clock(2, 0, 0, step_mx, up_my);
    ASSERT_TRUE("collapsed panel has no stepper",
                h_collapsed.kind != UI_HIT_VARIABLE_TIME_STEP);
    variable_panel_state_mut()->collapsed = 0;
}

/* Verify ui_panels_hit_test routes to the floating-overlay
 * hit-testers in priority order before falling through to the
 * code panel and scene. */
static void test_ui_panels_hit_test_dispatch(void) {
    glr_ctrl_reset_all();
    ui_state_viewport_set_size(800, 600);
    glr_state_presentation_mut()->code_panel_layout = CODE_PANEL_LAYOUT_LEFT; glr_ctrl_sync_ui_chrome();
    ui_state_code_panel_mut()->panel_frac = 0.5f;

    /* Variable panel should win over the scene-region fallback when
     * a click lands on its rect. */
    variable_panel_state_mut()->visible = 1;
    g_num_predef_vars_mut = 1;
    strcpy(g_predef_vars_mut[0].name, "x");
    g_predef_vars_mut[0].value = 1.0f;
    int px, py, pw, ph;
    vp_rect(1, &px, &py, &pw, &ph);
    int my_var = ui_state_viewport().window_h - (py + 10);
    UiHit h_var = ui_panels_hit_test_current_snapshot(px + 10, my_var, 1);
    ASSERT_TRUE("var panel routed via panels_hit_test",
                h_var.kind == UI_HIT_VARIABLE_SLIDER);

    /* The open recent-messages list grows upward from the bell and overlaps
     * the panel's lower-right rows. Because it renders after the variable
     * panel, the overlay should win that shared hit area. */
    ui_state_status_set("seed");
    ui_state_status_history_set_open(1);
    {
        UiRenderSnapshot snap;
        int bx, by, bw, bh;
        int overlap_mx;
        int overlap_my;
        UiHit h_overlap_panel;
        UiHit h_overlap_status;

        make_test_ui_snapshot(&snap);
        ASSERT_TRUE("status history button exists",
                    ui_panels_status_history_button_rect(&snap, &bx, &by, &bw, &bh));
        (void)by;
        (void)bh;

        overlap_mx = bx + bw / 2;
        overlap_my = ui_state_viewport().window_h - (py + 10);

        h_overlap_panel = vp_hit_test(1, overlap_mx, overlap_my);
        ASSERT_TRUE("overlap probe reaches variable row",
                    h_overlap_panel.kind == UI_HIT_VARIABLE_SLIDER);

        h_overlap_status = ui_panels_hit_test(&snap, overlap_mx, overlap_my, 1);
        ASSERT_TRUE("status history overlay wins over variable panel",
                    h_overlap_status.kind == UI_HIT_STATUS_HISTORY);
        ASSERT_TRUE("overlap click targets open list body",
                    h_overlap_status.item_idx == 0);
    }
    ui_state_status_history_set_open(0);
    variable_panel_state_mut()->visible = 0;

    /* Menu pin button click should resolve as UI_HIT_PIN_BUTTON. */
    ui_menu_bar_close();
    UiHit h_pin = ui_panels_hit_test_current_snapshot(380, 10, 0);
    ASSERT_TRUE("pin routed via panels_hit_test",
                h_pin.kind == UI_HIT_PIN_BUTTON);

    /* Color picker, when open, beats menu / variable / code panel.
     * Probe for an SV-rect coordinate so we don't depend on the
     * picker's internal placement math. */
    repl_state_document_count_set(1);
    test_ui_document_cmds()[0].type = CMD_COLOR3F;
    test_ui_document_cmds()[0].args[0] = 1.0f;
    test_ui_document_cmds()[0].args[1] = 0.0f;
    test_ui_document_cmds()[0].args[2] = 0.0f;
    test_ui_document_cmds()[0].valid = 1;
    test_ui_document_cmds()[0].has_vars = 0;
    color_picker_start(0, 300);

    int sv_mx = -1, sv_my = -1;
    for (int my = 0; my < ui_state_viewport().window_h && sv_mx < 0; my += 4) {
        for (int mx = 0; mx < ui_state_viewport().window_w; mx += 4) {
            UiHit h = ui_color_picker_hit_test_helper(mx, my);
            if (h.kind == UI_HIT_COLOR_SWATCH && h.item_idx == 1) {
                sv_mx = mx; sv_my = my;
                break;
            }
        }
    }
    ASSERT_TRUE("dispatch SV rect probed", sv_mx >= 0);
    UiHit h_pick = ui_panels_hit_test_current_snapshot(sv_mx, sv_my, 0);
    ASSERT_TRUE("picker routed via panels_hit_test",
                h_pick.kind == UI_HIT_COLOR_SWATCH);
    color_picker_stop();
}

static void test_tour_hud_compact_expand_hit_routing(void) {
    const char *lines[] = { "move 100 100", "move 200 200" };
    UiRenderSnapshot snap;
    UiHit hit;
    int x, y, w, h;
    int mx, my;
    unsigned long long compact_rects;

    glr_ctrl_reset_all();
    ui_state_viewport_set_size(800, 600);
    glr_state_presentation_mut()->code_panel_layout = CODE_PANEL_LAYOUT_HIDDEN;
    glr_ctrl_sync_ui_chrome();
    ASSERT_INT("test tour starts",
               glr_pointer_script_start_tour(
                   "Authorship Tour", "authorship.pointer", lines, 2), 1);

    make_test_ui_snapshot(&snap);
    ASSERT_INT("compact snapshot flag", snap.tour.hud_expanded, 0);
    ASSERT_TRUE("compact HUD has a rect",
                tour_ui_hud_rect(&snap, &x, &y, &w, &h));
    ASSERT_INT("compact HUD height", h, TOUR_HUD_COMPACT_HEIGHT);
    ASSERT_TRUE("compact HUD does not span whole scene", w < 764);
    gl_stub_counts_reset();
    tour_ui_hud_render(&snap);
    compact_rects = gl_stub_counts[GL_STUB_glRectf];
    ASSERT_TRUE("compact HUD renders its panel", compact_rects > 0);

    mx = x + w / 2;
    my = snap.viewport.window_h - (y + h / 2);
    hit = tour_ui_hud_hit_test(&snap, mx, my);
    ASSERT_INT("direct compact HUD hit", hit.kind, UI_HIT_TOUR_HUD);
    hit = ui_panels_hit_test(&snap, mx, my, 0);
    ASSERT_INT("canonical compact HUD hit", hit.kind, UI_HIT_TOUR_HUD);
    ASSERT_INT("host pre-cancel probe recognizes HUD",
               glr_ctrl_router_point_on_tour_hud(mx, my), 1);

    /* The ordinary controller mouse route owns the actual toggle. */
    glr_ctrl_mouse(GLUT_LEFT_BUTTON, GLUT_DOWN, mx, my);
    glr_ctrl_mouse(GLUT_LEFT_BUTTON, GLUT_UP, mx, my);
    make_test_ui_snapshot(&snap);
    ASSERT_INT("click expands HUD", snap.tour.hud_expanded, 1);
    ASSERT_TRUE("expanded HUD has a rect",
                tour_ui_hud_rect(&snap, &x, &y, &w, &h));
    ASSERT_INT("expanded HUD height", h, TOUR_HUD_EXPANDED_HEIGHT);
    ASSERT_INT("expanded HUD spans available scene", w, 764);
    gl_stub_counts_reset();
    tour_ui_hud_render(&snap);
    ASSERT_TRUE("expanded HUD adds progress geometry",
                gl_stub_counts[GL_STUB_glRectf] > compact_rects);

    mx = x + w - 5;
    my = snap.viewport.window_h - (y + h / 2);
    hit = tour_ui_hud_hit_test(&snap, mx, my);
    ASSERT_INT("whole expanded surface is clickable",
               hit.kind, UI_HIT_TOUR_HUD);
    glr_ctrl_mouse(GLUT_LEFT_BUTTON, GLUT_DOWN, mx, my);
    glr_ctrl_mouse(GLUT_LEFT_BUTTON, GLUT_UP, mx, my);
    ASSERT_INT("expanded click collapses HUD",
               glr_pointer_script_tour_view().hud_expanded, 0);

    make_test_ui_snapshot(&snap);
    ASSERT_INT("outside direct HUD is none",
               tour_ui_hud_hit_test(&snap, 0, 0).kind, UI_HIT_NONE);
    ASSERT_INT("outside canonical hit remains scene",
               ui_panels_hit_test(&snap, 400, 300, 0).kind, UI_HIT_SCENE);
    glr_pointer_script_stop();
}

/* Sweep both sides of a divider edge one pixel past the grab band and
 * assert the click classification and the hover-cursor predicate agree at
 * every pixel. This pins the case where the code panel's statusbar strip
 * runs along the same edge as the divider in the default TOP layout (and
 * across it in LEFT). Classifying the strip first would send the band's
 * panel-interior half to the statusbar: the resize cursor would appear over
 * ~3px that starts no drag, and the effective grab area collapses to the
 * outermost pixel or two.
 *
 * `vertical` selects the sweep axis; `edge` is the divider coordinate on
 * that axis (window x, or GL bottom-left y); `fixed` is the other axis's
 * coordinate (window x, or GL y). */
static void assert_divider_band_agrees(const char *label, int vertical,
                                       int edge, int fixed) {
    int win_h = ui_state_viewport().window_h;
    int d;

    for (d = -(UI_PANEL_DIVIDER_GRAB_PX + 1);
         d <= UI_PANEL_DIVIDER_GRAB_PX + 1; d++) {
        int in_band = (d >= -UI_PANEL_DIVIDER_GRAB_PX &&
                       d <= UI_PANEL_DIVIDER_GRAB_PX);
        int mx = vertical ? edge + d : fixed;
        int my = vertical ? win_h - fixed : win_h - (edge + d);
        UiHit hit = ui_panels_hit_test_current_snapshot(mx, my, 0);
        int is_divider = (hit.kind == UI_HIT_PANEL_DIVIDER);
        char msg[128];

        snprintf(msg, sizeof(msg), "%s: hit at edge%+d", label, d);
        ASSERT_TRUE(msg, is_divider == in_band);

        snprintf(msg, sizeof(msg), "%s: hover matches hit at edge%+d",
                 label, d);
        ASSERT_TRUE(msg,
                    (editor_input_point_on_code_panel_divider(mx, my) != 0)
                        == is_divider);
    }
}

/* J2.1: ui_panels_hit_test emits UI_HIT_PANEL_DIVIDER for the
 * code-panel splitter strip. */
static void test_ui_panels_hit_test_panel_divider(void) {
    glr_ctrl_reset_all();
    ui_state_viewport_set_size(800, 600);
    ui_state_code_panel_mut()->panel_frac = 0.5f;
    /* The editor's hover predicate reads the layout through the
     * controller's provider hook, installed by glr_ctrl_init in
     * production - which this harness skips. Without it every layout
     * below would read as LEFT. Uninstalled again at the end so the
     * rest of the suite keeps the harness default. */
    editor_input_set_code_panel_layout_provider(
        glr_ctrl_code_panel_layout_provider);

    /* LEFT layout: divider sits at x = panel_w. */
    glr_state_presentation_mut()->code_panel_layout = CODE_PANEL_LAYOUT_LEFT; glr_ctrl_sync_ui_chrome();
    int cp_x, cp_y, cp_w, cp_h;
    ui_layout_code_panel_rect(&cp_x, &cp_y, &cp_w, &cp_h);
    UiHit h_left = ui_panels_hit_test_current_snapshot(cp_x + cp_w, cp_y + 20, 0);
    ASSERT_TRUE("LEFT divider hit kind",
                h_left.kind == UI_HIT_PANEL_DIVIDER);
    /* gl_y = 20 puts the sweep inside the statusbar strip, which spans the
     * full panel width and so crosses the divider column. */
    assert_divider_band_agrees("LEFT", 1, cp_x + cp_w, cp_y + 20);

    /* TOP layout: divider sits at gl_y = cp_y. The hit is at
     * my == window_h - cp_y. */
    glr_state_presentation_mut()->code_panel_layout = CODE_PANEL_LAYOUT_TOP; glr_ctrl_sync_ui_chrome();
    ui_layout_code_panel_rect(&cp_x, &cp_y, &cp_w, &cp_h);
    int my_top = ui_state_viewport().window_h - cp_y;
    UiHit h_top = ui_panels_hit_test_current_snapshot(cp_x + 100, my_top, 0);
    ASSERT_TRUE("TOP divider hit kind",
                h_top.kind == UI_HIT_PANEL_DIVIDER);
    /* The statusbar strip sits directly above this edge. */
    assert_divider_band_agrees("TOP", 0, cp_y, cp_x + 100);

    /* ...and its keycaps outrank the divider inside their own boxes. The
     * chips are drawn UI_PANEL_DIVIDER_GRAB_PX in from the strip edge, so
     * their bottom row lands on the band's inner edge: the divider must not
     * shave a row off the toolbar buttons, and must still own the panel edge
     * itself in the same column. */
    {
        UiRenderSnapshot status_snap;
        int win_h = ui_state_viewport().window_h;
        int chip_mx = -1;
        int mx;

        make_test_ui_snapshot(&status_snap);
        for (mx = cp_x; mx < cp_x + cp_w; mx++) {
            if (ui_panels_hit_test(&status_snap, mx,
                                   win_h - (cp_y + STATUSBAR_H / 2), 0).kind
                    == UI_HIT_CODE_COPY) {
                chip_mx = mx;
                break;
            }
        }
        ASSERT_TRUE("TOP: copy keycap column found", chip_mx >= 0);
        if (chip_mx >= 0) {
            ASSERT_INT("TOP: copy keycap keeps its bottom row",
                       ui_panels_hit_test(&status_snap, chip_mx,
                                          win_h - (cp_y +
                                                   UI_PANEL_DIVIDER_GRAB_PX),
                                          0).kind,
                       UI_HIT_CODE_COPY);
            ASSERT_INT("TOP: divider owns the panel edge under a keycap",
                       ui_panels_hit_test(&status_snap, chip_mx,
                                          win_h - cp_y, 0).kind,
                       UI_HIT_PANEL_DIVIDER);
        }
    }

    /* BOTTOM layout: divider sits at gl_y = cp_y + cp_h. */
    glr_state_presentation_mut()->code_panel_layout = CODE_PANEL_LAYOUT_BOTTOM; glr_ctrl_sync_ui_chrome();
    ui_layout_code_panel_rect(&cp_x, &cp_y, &cp_w, &cp_h);
    int my_bot = ui_state_viewport().window_h - (cp_y + cp_h);
    UiHit h_bot = ui_panels_hit_test_current_snapshot(cp_x + 100, my_bot, 0);
    ASSERT_TRUE("BOTTOM divider hit kind",
                h_bot.kind == UI_HIT_PANEL_DIVIDER);
    assert_divider_band_agrees("BOTTOM", 0, cp_y + cp_h, cp_x + 100);

    /* HIDDEN layout: no divider. */
    glr_state_presentation_mut()->code_panel_layout = CODE_PANEL_LAYOUT_HIDDEN; glr_ctrl_sync_ui_chrome();
    UiHit h_hidden = ui_panels_hit_test_current_snapshot(400, 300, 0);
    ASSERT_TRUE("HIDDEN layout has no divider hit",
                h_hidden.kind != UI_HIT_PANEL_DIVIDER);

    glr_state_presentation_mut()->code_panel_layout = CODE_PANEL_LAYOUT_LEFT; glr_ctrl_sync_ui_chrome();
    editor_input_set_code_panel_layout_provider(NULL);
}

/* Compute the GLUT-space (mx, my) for the first code-panel text row
 * that resolves to a real document line, derived from the same layout
 * helpers production uses (no baked-in magic coordinates).
 *
 * Production math:
 *   vis = (line_y_start + LINE_H - 3 - gl_y) / LINE_H, where
 *   line_y_start = panel_top - CODE_MARGIN_Y - 2*LINE_H.
 *   doc_line = editor_scroll() + vis.
 *   target_for_doc_line(doc_line) requires doc_line >= header_rows
 *   to resolve a row.
 *
 * The header section (workspace metadata, render-state setup, camera
 * setup) typically takes more rows than fit in the panel at the
 * default panel_frac. Setting editor_scroll() = layout.header_rows
 * makes the first user / insert-line row land at vis=0, regardless
 * of how the header section grows.
 *
 * Caller is responsible for restoring editor_scroll() after the test
 * if it cares (the per-test glr_ctrl_reset_all() calls do this). */
static void code_panel_first_row_text_click(int *out_mx, int *out_my) {
    UiRenderSnapshot snap;
    int mx = 0, my = 0;

    make_test_ui_snapshot(&snap);

    /* Resolve the row through the panel's own row model instead of
     * re-deriving its y from panel geometry. The derived-C chrome is no
     * longer all above the document: `void display(void) {` is spliced at
     * the display-body boundary and `}` follows the trailing row, so
     * "scroll past header_rows, take vis 0" does not name a document
     * row - and when the whole panel fits, editor_scroll clamps to 0 and
     * that scroll cannot happen at all.
     *
     * The first eligible row for edit_line is what the tests want in both
     * shapes: the live input row for an empty document, and the insert
     * ghost (emitted before its command) in insert mode. */
    if (ui_repl_code_panel_source_line_point(&snap, editor_state_edit_line(),
                                             &mx, &my)) {
        /* One column past the row's first character, so the segment math
         * has a real seg_x to clamp against. */
        mx += FONT_W;
    }

    if (out_mx) *out_mx = mx;
    if (out_my) *out_my = my;
}

/* J2.1: ui_panels_hit_test populates char_idx for code-text clicks
 * with the input-cursor target derived from the wrap / indent /
 * segment math the legacy press helper used. */
static void test_ui_panels_hit_test_code_text_cursor(void) {
    glr_ctrl_reset_all();
    ui_state_viewport_set_size(800, 600);

    int mx, my;
    code_panel_first_row_text_click(&mx, &my);

    /* Empty input -> click resolves char_idx == 0 regardless of mx. */
    {
        EditorInputState *inp = editor_state_input_mut();
        inp->input[0] = '\0';
        inp->input_len = 0;
    }
    UiHit h_empty = ui_panels_hit_test_current_snapshot(mx, my, 0);
    ASSERT_TRUE("empty input code-text kind",
                h_empty.kind == UI_HIT_CODE_TEXT ||
                h_empty.kind == UI_HIT_CODE_INSERT_LINE);
    ASSERT_INT("empty input char_idx == 0", h_empty.char_idx, 0);

    /* Populate input "abcdef"; click 4 chars right of mx -> char_idx
     * is non-zero and within the input length. Exact column depends
     * on segment / indent math but the property holds: clicking
     * further right yields a higher char_idx (capped at input_len). */
    {
        EditorInputState *inp = editor_state_input_mut();
        strcpy(inp->input, "abcdef");
        inp->input_len = 6;
    }
    UiHit h_mid = ui_panels_hit_test_current_snapshot(mx + 4 * FONT_W, my, 0);
    ASSERT_TRUE("mid-input code-text kind",
                h_mid.kind == UI_HIT_CODE_TEXT ||
                h_mid.kind == UI_HIT_CODE_INSERT_LINE);
    ASSERT_TRUE("mid-input char_idx in range",
                h_mid.char_idx >= 0 && h_mid.char_idx <= 6);
    ASSERT_TRUE("mid-input char_idx past start", h_mid.char_idx > 0);
}

/* J2.1: in insert mode, clicking on the insertion virtual rows
 * (the extra "ghost" row above the edit-line where the user is
 * typing the next command) surfaces UI_HIT_CODE_INSERT_LINE - the
 * controller's route_code_insert_line_hit skips editor_navigate_to_line
 * for these clicks, matching the legacy on_insert_line=1 path. */
static void test_ui_panels_hit_test_insert_line(void) {
    glr_ctrl_reset_all();
    ui_state_viewport_set_size(800, 600);

    /* Commit one line so insert mode at edit_line=0 produces an
     * insertion ghost row above it. */
    editor_feed_line("glBegin(GL_POINTS);");
    editor_state_edit_line_set(0);
    editor_insert_mode_set(1);

    /* The insert ghost row sits at doc_line == header_rows (the
     * first row inside the document section). Use the same helper
     * that scrolls past the header so vis=0 maps there. */
    int mx, my;
    code_panel_first_row_text_click(&mx, &my);

    UiHit h = ui_panels_hit_test_current_snapshot(mx, my, 0);
    ASSERT_TRUE("insert-mode ghost row hit kind",
                h.kind == UI_HIT_CODE_INSERT_LINE);
    ASSERT_INT("insert-line line_idx == edit_line",
               h.line_idx, editor_state_edit_line());

    editor_insert_mode_set(0);
}

static void test_ui_panels_hit_test_overwrite_row_kind(void) {
    glr_ctrl_reset_all();
    ui_state_viewport_set_size(800, 600);

    editor_feed_line("glBegin(GL_POINTS);");
    editor_state_edit_line_set(0);
    editor_insert_mode_set(0);

    int mx, my;
    code_panel_first_row_text_click(&mx, &my);

    UiHit h = ui_panels_hit_test_current_snapshot(mx, my, 0);
    ASSERT_TRUE("overwrite active row hit kind",
                h.kind == UI_HIT_CODE_TEXT);
}

/* Scan the text column for the first on-screen row that hit-tests to
 * UI_HIT_CODE_TEXT for `want_line`. When `want_char_neg1` is set the
 * row must also report char_idx == -1 (the virtual-row marker, which
 * distinguishes a virtual row from the real text row of the same
 * source line). Scanning instead of hand-computing the target row's y
 * makes the assertion independent of chrome height and the scroll
 * clamp, so it holds whether code-focus is on or off. */
static int find_code_panel_text_row(int want_line, int want_char_neg1,
                                     UiHit *out, int *out_mx, int *out_my) {
    int cp_x, cp_y, cp_w, cp_h;
    int linenum_w = 4 * FONT_W;
    int idx_col_w = 6 * FONT_W;
    int text_x = CODE_MARGIN_X + linenum_w + FONT_W + idx_col_w;
    int mx;

    ui_layout_code_panel_rect(&cp_x, &cp_y, &cp_w, &cp_h);
    mx = cp_x + text_x + 2 * FONT_W;          /* mid-text: crosses every row */
    for (int my = 0; my < ui_state_viewport().window_h; my++) {
        UiHit h = ui_panels_hit_test_current_snapshot(mx, my, 0);
        if (h.kind == UI_HIT_CODE_TEXT && h.line_idx == want_line &&
            (!want_char_neg1 || h.char_idx == -1)) {
            if (out)    *out = h;
            if (out_mx) *out_mx = mx;
            if (out_my) *out_my = my;
            return 1;
        }
    }
    return 0;
}

static void test_ui_panels_hit_test_trailing_blank_row_kind(void) {
    /* Both code-focus modes, pinned explicitly: the trailing blank row
     * must resolve to UI_HIT_CODE_TEXT @ document_count regardless of
     * CFG_DEFAULT_CODE_FOCUS. The row's y is hand-computed, and the scroll
     * clamps differently once focus collapses the header chrome, so a flip of
     * that default (b472592) breaks this. */
    for (int cf = 0; cf <= 1; cf++) {
        const char *mode = cf ? " [focus]" : " [full]";
        char lbl[96];
        int linenum_w = 4 * FONT_W;
        int idx_col_w = 6 * FONT_W;
        int text_x = CODE_MARGIN_X + linenum_w + FONT_W + idx_col_w;
        int cp_x, cp_y, cp_w, cp_h;
        UiReplCodePanelLayout layout;

        glr_ctrl_reset_all();
        glr_state_presentation_mut()->code_focus = cf; glr_ctrl_sync_ui_chrome();
        ui_state_viewport_set_size(800, 600);
        editor_scroll_follow_cursor_set(0);

        editor_feed_line("glBegin(GL_POINTS);");
        editor_feed_line("glEnd();");
        editor_state_edit_line_set(0);
        editor_insert_mode_set(0);

        ui_layout_code_panel_rect(&cp_x, &cp_y, &cp_w, &cp_h);
        build_test_code_panel_layout(&layout, cp_w, text_x, cp_h);
        editor_scroll_set(ui_repl_code_panel_rows_before_cmd(&layout, 0));   /* skip chrome */

        snprintf(lbl, sizeof lbl,
                 "trailing blank row -> CODE_TEXT @ document_count%s", mode);
        ASSERT_TRUE(lbl,
            find_code_panel_text_row(repl_state_document_count(), 0,
                                     NULL, NULL, NULL));
    }
}

static void test_ui_panels_hit_test_virtual_row_routes_to_source(void) {
    /* Both code-focus modes, pinned explicitly (same default-flip hazard as
     * the trailing-blank-row test above). */
    for (int cf = 0; cf <= 1; cf++) {
        const char *mode = cf ? " [focus]" : " [full]";
        char lbl[96];
        int linenum_w = 4 * FONT_W;
        int idx_col_w = 6 * FONT_W;
        int text_x = CODE_MARGIN_X + linenum_w + FONT_W + idx_col_w;
        int cp_x, cp_y, cp_w, cp_h;
        UiReplCodePanelLayout layout;
        UiHit h;
        int mx = 0, my = 0;
        int found;

        glr_ctrl_reset_all();
        glr_state_presentation_mut()->code_focus = cf; glr_ctrl_sync_ui_chrome();
        ui_state_viewport_set_size(800, 600);
        editor_scroll_follow_cursor_set(0);

        editor_feed_line("glBegin(GL_POINTS);");
        editor_feed_line("glEnd();");
        editor_state_virtual_lines_append(0, VIRTUAL_STYLE_REPLAY_EVAL,
                                          "replay eval", "");
        editor_state_edit_line_set(1);

        ui_layout_code_panel_rect(&cp_x, &cp_y, &cp_w, &cp_h);
        build_test_code_panel_layout(&layout, cp_w, text_x, cp_h);
        editor_scroll_set(ui_repl_code_panel_rows_before_cmd(&layout, 0));   /* skip chrome */

        /* line 0 + char_idx == -1 uniquely identifies the virtual row;
         * the real glBegin row is line 0 with char_idx >= 0. This one
         * predicate covers the "hit kind", "rewrites to source line", and
         * "clears char index" assertions together. */
        found = find_code_panel_text_row(0, 1, &h, &mx, &my);
        snprintf(lbl, sizeof lbl,
                 "virtual row -> CODE_TEXT, src line 0, char -1%s", mode);
        ASSERT_TRUE(lbl, found);

        if (found) {
            glr_ctrl_router_handle_code_panel_hit(h, mx, my);
            snprintf(lbl, sizeof lbl,
                     "virtual row click navigates to source line%s", mode);
            ASSERT_TRUE(lbl, editor_state_edit_line() == 0);
        }
    }
}

/* Regression: glVertex2f commands should generate gutter vertex-index labels
 * (v0, v1, ...) just like glVertex3f.
 *
 * The vertex-index column is always present (there is no show_vertex_indices
 * toggle outside the tests), so the label is read off the built row. That
 * pins the label text rather than merely that one more string was drawn. */
static void test_vertex2f_gutter_labels(void) {
    UiRenderSnapshot snap;
    char label[8];

    printf("Testing glVertex2f gutter labels...\n");

    for (int use_2f = 1; use_2f >= 0; use_2f--) {
        glr_ctrl_reset_all();
        ui_state_viewport_set_size(4000, 600);
        glr_state_presentation_mut()->code_panel_layout = CODE_PANEL_LAYOUT_LEFT;
        glr_ctrl_sync_ui_chrome();
        ui_state_code_panel_mut()->panel_frac = 0.4f;

        /* Commit a real program so both the document array and editor buffer
         * are populated - the wrap iterator needs non-empty display text to
         * produce rows, which is required for the gutter to draw. */
        editor_feed_line("glBegin(GL_TRIANGLES);");
        editor_feed_line(use_2f ? "glVertex2f(1, 2);" : "glVertex3f(1, 2, 0);");
        editor_feed_line("glEnd();");
        /* Cursor on glEnd so the vertex is a non-edit row, and so the label
         * scope (the cursor's own glBegin block) covers it. */
        editor_state_edit_line_set(2);
        repl_flatten_commands(2);   /* the frame flattens before the snapshot */

        ui_repl_code_panel_invalidate_row_cache_for_test();
        make_test_ui_snapshot(&snap);
        ui_repl_code_panel_render_with_chrome(&snap, NULL);

        ASSERT_TRUE(use_2f ? "vertex2f row found" : "vertex3f row found",
                    ui_repl_code_panel_row_aux_label_for_test(1, label));
        ASSERT_TRUE(use_2f ? "vertex2f gutter label drawn"
                           : "vertex3f gutter label consistent with vertex2f",
                    strcmp(label, "v0") == 0);
    }
}

static void test_vertex_gutter_labels_follow_cursor_begin_block(void) {
    UiRenderSnapshot snap;
    char label[8];

    printf("Testing cursor-scoped vertex gutter labels...\n");

    glr_ctrl_reset_all();
    ui_state_viewport_set_size(4000, 600);
    glr_state_presentation_mut()->code_panel_layout = CODE_PANEL_LAYOUT_LEFT;
    glr_ctrl_sync_ui_chrome();
    ui_state_code_panel_mut()->panel_frac = 0.4f;

    editor_feed_line("glBegin(GL_TRIANGLES);");
    editor_feed_line("glVertex3f(0, 0, 0);");
    editor_feed_line("glEnd();");
    editor_feed_line("glBegin(GL_TRIANGLES);");
    editor_feed_line("glVertex3f(1, 0, 0);");
    editor_feed_line("glEnd();");

    editor_state_edit_line_set(4);
    repl_flatten_commands(4);
    ui_repl_code_panel_invalidate_row_cache_for_test();
    make_test_ui_snapshot(&snap);
    ui_repl_code_panel_render_with_chrome(&snap, NULL);
    ASSERT_TRUE("first block vertex row found",
                ui_repl_code_panel_row_aux_label_for_test(1, label));
    ASSERT_TRUE("first block vertex not labelled while cursor is in second block",
                label[0] == '\0');
    ASSERT_TRUE("second block vertex row found",
                ui_repl_code_panel_row_aux_label_for_test(4, label));
    ASSERT_TRUE("second block vertex labelled",
                strcmp(label, "v0") == 0);

    editor_state_edit_line_set(2);
    repl_flatten_commands(2);
    ui_repl_code_panel_invalidate_row_cache_for_test();
    make_test_ui_snapshot(&snap);
    ui_repl_code_panel_render_with_chrome(&snap, NULL);
    ASSERT_TRUE("first block vertex row found at glEnd cursor",
                ui_repl_code_panel_row_aux_label_for_test(1, label));
    ASSERT_TRUE("first block vertex labelled when cursor is on its glEnd",
                strcmp(label, "v0") == 0);
    ASSERT_TRUE("second block vertex row found at glEnd cursor",
                ui_repl_code_panel_row_aux_label_for_test(4, label));
    ASSERT_TRUE("second block vertex not labelled when cursor is in first block",
                label[0] == '\0');
}

/* Shared setup for the tessellator gutter tests below: a wide left code
 * panel, so every row of the short test programs is built. */
static void tess_gutter_reset(void) {
    glr_ctrl_reset_all();
    ui_state_viewport_set_size(4000, 600);
    glr_state_presentation_mut()->code_panel_layout = CODE_PANEL_LAYOUT_LEFT;
    glr_ctrl_sync_ui_chrome();
    ui_state_code_panel_mut()->panel_frac = 0.4f;
}

/* The gutter reads the flat program's vertex numbering, so flatten first, as
 * the frame does before it builds the snapshot. */
static void tess_gutter_render_at(int edit_line) {
    UiRenderSnapshot snap;

    editor_state_edit_line_set(edit_line);
    repl_flatten_commands(edit_line);
    ui_repl_code_panel_invalidate_row_cache_for_test();
    make_test_ui_snapshot(&snap);
    ui_repl_code_panel_render_with_chrome(&snap, NULL);
}

/* `want` is the expected gutter label, "" for none. */
static void tess_gutter_expect(int line_idx, const char *want,
                               const char *what) {
    char label[8];
    char msg[160];
    int found = ui_repl_code_panel_row_aux_label_for_test(line_idx, label);

    snprintf(msg, sizeof msg, "%s: row %d built", what, line_idx);
    ASSERT_TRUE(msg, found);
    snprintf(msg, sizeof msg, "%s: row %d label '%s' (got '%s')", what,
             line_idx, want, found ? label : "?");
    ASSERT_TRUE(msg, found && strcmp(label, want) == 0);
}

/* Regression: gluBegin(GLU_POLYGON) ... gluEnd() is a block for the gutter's
 * vertex numbers exactly as glBegin/glEnd is. A gate that recognizes only
 * CMD_BEGIN/CMD_END never shows v0, v1, ... on a tessellated polygon (the
 * glu-concave-arrow and -cutout examples). Numbering runs on across contours,
 * matching the 3D vertex labels: the polygon is one block, the contours are
 * not separate ones. */
static void test_vertex_gutter_labels_tess_polygon(void) {
    printf("Testing tessellated-polygon vertex gutter labels...\n");

    tess_gutter_reset();
    editor_feed_line("gluBegin(GLU_POLYGON);");   /* 0 */
    editor_feed_line("gluBegin(GLU_CONTOUR);");   /* 1 */
    editor_feed_line("gluVertex(0, 0, 0);");      /* 2 */
    editor_feed_line("gluVertex(1, 0, 0);");      /* 3 */
    editor_feed_line("gluVertex(0, 1, 0);");      /* 4 */
    editor_feed_line("gluEnd();");                /* 5 */
    editor_feed_line("gluBegin(GLU_CONTOUR);");   /* 6 */
    editor_feed_line("gluVertex(0.2, 0.2, 0);");  /* 7 */
    editor_feed_line("gluVertex(0.4, 0.2, 0);");  /* 8 */
    editor_feed_line("gluVertex(0.2, 0.4, 0);");  /* 9 */
    editor_feed_line("gluEnd();");                /* 10 */
    editor_feed_line("gluEnd();");                /* 11 */
    editor_feed_line("glBegin(GL_POINTS);");      /* 12 */
    editor_feed_line("glVertex3f(5, 5, 5);");     /* 13 */
    editor_feed_line("glEnd();");                 /* 14 */

    /* Cursor on the polygon's closing gluEnd: every vertex is a plain
     * command row, and both contours are in scope. */
    tess_gutter_render_at(11);
    tess_gutter_expect(2, "v0", "outer contour, cursor on polygon gluEnd");
    tess_gutter_expect(3, "v1", "outer contour, cursor on polygon gluEnd");
    tess_gutter_expect(4, "v2", "outer contour, cursor on polygon gluEnd");
    tess_gutter_expect(7, "v3", "inner contour continues the numbering");
    tess_gutter_expect(8, "v4", "inner contour continues the numbering");
    tess_gutter_expect(9, "v5", "inner contour continues the numbering");
    tess_gutter_expect(13, "", "glBegin block outside the cursor's polygon");

    /* Cursor on the first contour's gluEnd: a contour's gluEnd must not be
     * mistaken for the polygon's, or the second contour would drop out. */
    tess_gutter_render_at(5);
    tess_gutter_expect(2, "v0", "cursor on a contour gluEnd");
    tess_gutter_expect(9, "v5", "cursor on a contour gluEnd keeps later contour");

    /* Cursor on an inner-contour vertex: the edit row carries its own label
     * and the outer contour stays labelled. */
    tess_gutter_render_at(8);
    tess_gutter_expect(8, "v4", "edit row inside inner contour");
    tess_gutter_expect(2, "v0", "outer contour while editing inner contour");

    /* Cursor in the following glBegin block: the polygon is out of scope. */
    tess_gutter_render_at(14);
    tess_gutter_expect(2, "", "polygon vertex with cursor in later glBegin");
    tess_gutter_expect(9, "", "polygon vertex with cursor in later glBegin");
    tess_gutter_expect(13, "v0", "glBegin vertex with cursor on its glEnd");
}

#define PARITY_MAX_LINES 512

static void parity_record_vertex(const ReplayVertexWalkState *state,
                                 float x, float y, float z, void *user) {
    int *labels = (int *)user;
    (void)x; (void)y; (void)z;
    if (state->src_cmd_idx >= 0 && state->src_cmd_idx < PARITY_MAX_LINES)
        labels[state->src_cmd_idx] = state->vertex_idx_in_block;
}

/* glVertex and gluVertex share one run, owned by the innermost open head -
 * the numbering the 3D vertex labels use, so a row and its vertex in the
 * scene read the same. The extrusion example nests a glBegin(GL_QUAD_STRIP)
 * inside a tess contour and interleaves both families: the strip owns every
 * vertex row inside it, so its gluVertex rows continue the strip's run, and
 * a gluVertex before the strip opens belongs to the polygon's own run. */
static void test_vertex_gutter_labels_glbegin_inside_tess_polygon(void) {
    printf("Testing interleaved glVertex/gluVertex gutter labels...\n");

    tess_gutter_reset();
    editor_feed_line("gluBegin(GLU_POLYGON);");   /* 0 */
    editor_feed_line("gluBegin(GLU_CONTOUR);");   /* 1 */
    editor_feed_line("gluVertex(0, 0, 0);");      /* 2  polygon run v0 */
    editor_feed_line("glBegin(GL_QUAD_STRIP);");  /* 3  strip run restarts */
    editor_feed_line("glVertex3f(0, 0, 0);");     /* 4  v0 */
    editor_feed_line("glVertex3f(0, 0, 1);");     /* 5  v1 */
    editor_feed_line("gluVertex(0, 0, 0);");      /* 6  v2 */
    editor_feed_line("glVertex3f(1, 0, 0);");     /* 7  v3 */
    editor_feed_line("glVertex3f(1, 0, 1);");     /* 8  v4 */
    editor_feed_line("gluVertex(1, 0, 0);");      /* 9  v5 */
    editor_feed_line("glEnd();");                 /* 10 */
    editor_feed_line("gluVertex(1, 1, 0);");      /* 11 polygon run resumes at v1 */
    editor_feed_line("gluEnd();");                /* 12 */
    editor_feed_line("gluEnd();");                /* 13 */

    /* Cursor on glEnd: inside the strip and the polygon. */
    tess_gutter_render_at(10);
    tess_gutter_expect(4, "v0", "strip vertex");
    tess_gutter_expect(5, "v1", "strip vertex");
    tess_gutter_expect(6, "v2", "gluVertex inside the strip continues its run");
    tess_gutter_expect(7, "v3", "strip run counts the gluVertex row");
    tess_gutter_expect(9, "v5", "gluVertex inside the strip continues its run");
    tess_gutter_expect(2, "v0", "gluVertex before the strip, polygon run");
    tess_gutter_expect(11, "v1", "polygon numbering resumes after the nested strip");

    /* Cursor in the polygon but outside the strip: the polygon's own rows
     * label, the strip's do not (the scene selects the strip separately). */
    tess_gutter_render_at(13);
    tess_gutter_expect(2, "v0", "polygon row with cursor on polygon gluEnd");
    tess_gutter_expect(4, "", "strip row with cursor outside the strip");
    tess_gutter_expect(6, "", "strip-owned gluVertex with cursor outside strip");
    tess_gutter_expect(11, "v1", "polygon tail remains selected after the strip");

    int scene[PARITY_MAX_LINES];
    for (int r = 0; r < PARITY_MAX_LINES; r++) scene[r] = -1;
    ReplayVertexWalkContext walk = {0};
    const ReplayVertexWalkCallbacks cb = {.on_vertex = parity_record_vertex};
    repl_flatten_commands(13);
    walk.program = repl_state_flat_program_view();
    repl_flatten_refresh_current_block_highlight(13);
    glr_overlay_fill_cursor_block_state(13, &walk.cursor);
    walk.selected_block_only = 1;
    replay_walk_user_vertices(&walk, &cb, scene);
    ASSERT_INT("scene polygon head keeps v0", scene[2], 0);
    ASSERT_INT("scene polygon tail resumes v1", scene[11], 1);
    ASSERT_INT("scene leaves the unselected nested strip out", scene[4], -1);
}

/* The gutter's vertex numbers ARE the scene's, in every overlay scope the
 * contract ("Overlay scope contract", docs/ARCHITECTURE.md) says they must be.
 * Swept over every cursor row of the three GLU concave-arrow examples (a plain
 * polygon, a polygon with a hole, a glBegin strip nested in a contour), with
 * the walk context the frame fills (overlay_fixture_fill).
 *
 * The scene side runs the real 3D label pass and reads the numbers it draws,
 * in draw order, so the placement-dependent numbering is the production
 * formula and not a copy of it. What the contract requires of each scope:
 *
 *   Last instance      the gutter's numbers, exactly, at vertex; decluttered,
 *                      some of them (a crowded label may be omitted, none is
 *                      renumbered).
 *   All instances      the same at vertex; decluttered labels take a global
 *                      run so unrolled copies stay distinguishable.
 *   Whole scene        every authored vertex, whatever the cursor: at vertex,
 *                      the gutter's numbers are among them; decluttered, a
 *                      global run.
 *   Single polygon     the cursor's primitive and contour only, numbered as
 *                      the block is: a subsequence of the gutter's numbers.
 *
 * A global run is one increasing sequence with no repeats. These scenes hold
 * one instance of every block, so All instances at vertex equals Last
 * instance. The Last-instance default is also checked row by row against the
 * vertex walker. Every consumer reads the flat program's one numbering, so
 * they cannot disagree with each other; parity_contract_runs() restates the
 * display rule independently and pins the numbers themselves. */
static int find_example_by_name(const char *name) {
    for (int i = 0; i < repl_example_count(); i++) {
        const char *n = repl_example_name(i);
        if (n && strcmp(n, name) == 0)
            return i;
    }
    return -1;
}

typedef struct {
    int n;
    int num[PARITY_MAX_LINES];
} ParitySeq;

#define PARITY_TRACE_PATH "build/test_ui_parity_trace.txt"

/* The numbers the label pass draws for `walk`, in draw order. The pass writes
 * each label as bitmap characters (" v12"), which the stub traces one per
 * line. */
static void parity_scene_numbers(const OverlayWalkCtx *walk, OverlayScope scope,
                                 OverlayLabelPlacement placement, ParitySeq *out) {
    char text[4096];
    size_t used = 0;
    char line[160];
    FILE *trace;

    out->n = 0;
    gl_stub_counts_reset();
    gl_stub_trace_open(PARITY_TRACE_PATH);
    edit_overlays_render_vertex_numbers(walk, OVERLAY_VERTEX_LABEL_INDEX, 0,
                                        scope, placement, NULL);
    gl_stub_trace_close();

    trace = fopen(PARITY_TRACE_PATH, "r");
    if (!trace)
        return;
    while (fgets(line, sizeof line, trace) && used + 1 < sizeof text) {
        int ch;
        if (sscanf(line, "glutBitmapCharacter %d", &ch) == 1)
            text[used++] = (char)ch;
    }
    fclose(trace);
    text[used] = '\0';

    for (size_t i = 0; i + 1 < used; i++) {
        if (text[i] == 'v' && text[i + 1] >= '0' && text[i + 1] <= '9' &&
            out->n < PARITY_MAX_LINES)
            out->num[out->n++] = atoi(&text[i + 1]);
    }
}

static int parity_seq_equal(const ParitySeq *a, const ParitySeq *b) {
    if (a->n != b->n)
        return 0;
    for (int i = 0; i < a->n; i++)
        if (a->num[i] != b->num[i])
            return 0;
    return 1;
}

/* Is `part` in `whole`, in order? */
static int parity_seq_within(const ParitySeq *part, const ParitySeq *whole) {
    int at = 0;
    for (int i = 0; i < part->n; i++) {
        while (at < whole->n && whole->num[at] != part->num[i])
            at++;
        if (at == whole->n)
            return 0;
        at++;
    }
    return 1;
}

static int parity_seq_global_run(const ParitySeq *s) {
    for (int i = 1; i < s->n; i++)
        if (s->num[i] <= s->num[i - 1])
            return 0;
    return 1;
}

typedef enum {
    PARITY_EQUAL,            /* the scene draws the gutter's numbers */
    PARITY_SCENE_IN_GUTTER,  /* the scene draws some of the gutter's numbers */
    PARITY_GUTTER_IN_SCENE,  /* the scene draws all of them, and more */
    PARITY_GLOBAL_RUN        /* decluttered copies: a global run, not the gutter's */
} ParityRule;

static ParityRule parity_rule(OverlayScope scope, OverlayLabelPlacement placement) {
    int copies_share_index = placement == OVERLAY_LABEL_PLACEMENT_AT_VERTEX;

    switch (scope) {
    case OVERLAY_SCOPE_ALL_INSTANCES:
        return copies_share_index ? PARITY_EQUAL : PARITY_GLOBAL_RUN;
    case OVERLAY_SCOPE_WHOLE_SCENE:
        return copies_share_index ? PARITY_GUTTER_IN_SCENE : PARITY_GLOBAL_RUN;
    case OVERLAY_SCOPE_SINGLE_POLYGON:
        return PARITY_SCENE_IN_GUTTER;
    case OVERLAY_SCOPE_LAST_INSTANCE:
    default:
        /* Decluttering may omit a crowded label; it never renumbers one. */
        return copies_share_index ? PARITY_EQUAL : PARITY_SCENE_IN_GUTTER;
    }
}

static const char *parity_scope_name(OverlayScope scope) {
    switch (scope) {
    case OVERLAY_SCOPE_LAST_INSTANCE:  return "last instance";
    case OVERLAY_SCOPE_ALL_INSTANCES:  return "all instances";
    case OVERLAY_SCOPE_WHOLE_SCENE:    return "whole scene";
    case OVERLAY_SCOPE_SINGLE_POLYGON: return "single polygon";
    default:                           return "?";
    }
}

/* An independent statement of the contract's display-index rule, over the
 * source rows: one zero-based run per innermost head (glBegin or
 * gluBegin(GLU_POLYGON), never a contour), counting glVertex and gluVertex
 * together; a glBegin strip inside a polygon owns the run while open, and its
 * glEnd() resumes the polygon's. The consumers all read one numbering, so they
 * cannot disagree with each other - this is what pins the numbering itself.
 * Valid for scenes with one instance of every block (no loops or functions),
 * where source order is flat order. out[row] = -1 for a row that is no vertex. */
static void parity_contract_runs(const GLCmd *doc, int rows, int *out) {
    int run = 0, polygon_run = 0, tess_depth = 0, in_strip = 0;

    for (int r = 0; r < rows; r++) {
        out[r] = -1;
        if (!doc[r].valid)
            continue;
        switch (doc[r].type) {
        case CMD_BEGIN:
            if (tess_depth > 0 && !in_strip)
                polygon_run = run;
            in_strip = 1;
            run = 0;
            break;
        case CMD_END:
            if (tess_depth > 0 && in_strip)
                run = polygon_run;
            in_strip = 0;
            break;
        case CMD_TESS_BEGIN_POLYGON:
            run = polygon_run = 0;
            tess_depth = repl_tess_advance_depth(doc[r].type, tess_depth);
            break;
        case CMD_TESS_BEGIN_CONTOUR:
        case CMD_TESS_END:
            tess_depth = repl_tess_advance_depth(doc[r].type, tess_depth);
            break;
        default:
            if (repl_cmd_emits_vertex(doc[r].type))
                out[r] = run++;
            break;
        }
    }
}

/* The catalog's GLU examples nest the whole contour inside the strip, so none
 * has a polygon-owned vertex beside the strip; this scene does, before it and
 * after its glEnd(), and a second contour after the strip, so the resume rule
 * is swept too.
 *
 * The label pass's Last instance and Single polygon scopes recognise "a new
 * copy of the block" by a display number of 0, which a strip nested beside
 * polygon-owned vertices also produces: they drop the labels collected before
 * it. That is a property of those two scopes' instance detection, not of the
 * numbering, so this scene is compared with the label pass under All instances
 * and Whole scene (which keep every copy) and with the gutter and the walker
 * everywhere. */
static const char *const k_parity_nested_rows[] = {
    "gluBegin(GLU_POLYGON);",           /* 0 */
    "gluBegin(GLU_CONTOUR);",           /* 1 */
    "gluVertex(0, 0, 0);",              /* 2  polygon run v0 */
    "glBegin(GL_QUAD_STRIP);",          /* 3  the strip restarts the run */
    "glVertex3f(0, 0, 0);",             /* 4  v0 */
    "glVertex3f(0, 0, 1);",             /* 5  v1 */
    "gluVertex(0, 0, 0);",              /* 6  v2 */
    "glVertex3f(1, 0, 0);",             /* 7  v3 */
    "glVertex3f(1, 0, 1);",             /* 8  v4 */
    "gluVertex(1, 0, 0);",              /* 9  v5 */
    "glEnd();",                         /* 10 */
    "gluVertex(1, 1, 0);",              /* 11 the polygon's run resumes: v1 */
    "gluEnd();",                        /* 12 */
    "gluBegin(GLU_CONTOUR);",           /* 13 */
    "gluVertex(0.5, 0.5, 0);",          /* 14 v2 */
    "gluVertex(0.6, 0.5, 0);",          /* 15 v3 */
    "gluEnd();",                        /* 16 */
    "gluEnd();",                        /* 17 */
};

typedef struct {
    const char *name;
    const char *const *rows;    /* NULL: a catalog example by this name */
    int row_count;
    int instance_scopes;        /* compare Last instance / Single polygon with the label pass */
} ParityScene;

static void test_vertex_gutter_labels_match_scene_labels(void) {
    static const ParityScene scenes[] = {
        { "GLU concave arrow", NULL, 0, 1 },
        { "GLU concave arrow cutout", NULL, 0, 1 },
        { "GLU concave arrow extrusion", NULL, 0, 1 },
        { "nested strip with polygon-owned vertices", k_parity_nested_rows,
          (int)(sizeof k_parity_nested_rows / sizeof k_parity_nested_rows[0]), 0 },
    };
    static const OverlayScope scopes[] = {
        OVERLAY_SCOPE_LAST_INSTANCE, OVERLAY_SCOPE_ALL_INSTANCES,
        OVERLAY_SCOPE_WHOLE_SCENE, OVERLAY_SCOPE_SINGLE_POLYGON,
    };
    static const OverlayLabelPlacement placements[] = {
        OVERLAY_LABEL_PLACEMENT_AT_VERTEX, OVERLAY_LABEL_PLACEMENT_DECLUTTERED,
    };
    extern float g_gl_stub_modelview_matrix[16];
    /* The stub projection is the identity, so scale the examples (vertices out
     * to +-1.3) into the unit cube or the pass drops their labels as off-screen. */
    static const float scaled[16] = { 0.2f,0,0,0, 0,0.2f,0,0, 0,0,0.2f,0, 0,0,0,1 };

    printf("Testing gutter vertex labels match the scene's...\n");

    for (size_t e = 0; e < sizeof scenes / sizeof scenes[0]; e++) {
        const char *name = scenes[e].name;
        int idx = scenes[e].rows ? 0 : find_example_by_name(name);
        int doc_count;
        int mismatches = 0;
        int labelled_rows = 0;
        int scene_labels[4] = { 0, 0, 0, 0 };
        int contract[PARITY_MAX_LINES];
        ParitySeq whole_scene;
        ParitySeq all_vertices;
        char msg[200];

        snprintf(msg, sizeof msg, "%s: example in catalog", name);
        ASSERT_TRUE(msg, idx >= 0);
        if (idx < 0)
            continue;

        tess_gutter_reset();
        if (scenes[e].rows) {
            for (int r = 0; r < scenes[e].row_count; r++)
                editor_feed_line(scenes[e].rows[r]);
        } else {
            repl_load_example(idx);
        }
        repl_flatten_commands(editor_state_edit_line());
        memcpy(g_gl_stub_modelview_matrix, scaled, sizeof scaled);
        doc_count = repl_state_document_count();
        snprintf(msg, sizeof msg, "%s: document fits the parity table",
                 name);
        ASSERT_TRUE(msg, doc_count > 0 && doc_count <= PARITY_MAX_LINES);
        if (doc_count <= 0 || doc_count > PARITY_MAX_LINES)
            continue;
        whole_scene.n = -1;
        parity_contract_runs(repl_state_document_cmds(), doc_count, contract);
        all_vertices.n = 0;
        for (int r = 0; r < doc_count; r++)
            if (contract[r] >= 0)
                all_vertices.num[all_vertices.n++] = contract[r];

        for (int cursor = 0; cursor < doc_count; cursor++) {
            int scene[PARITY_MAX_LINES];
            ParitySeq gutter;
            OverlayWalkCtx ctx;
            ReplayVertexWalkContext walk;
            static const ReplayVertexWalkCallbacks cb = {
                .on_vertex = parity_record_vertex,
            };

            /* The Last-instance default, row by row against the walker. */
            for (int r = 0; r < doc_count; r++)
                scene[r] = -1;
            overlay_fixture_fill(cursor, OVERLAY_SCOPE_LAST_INSTANCE, &ctx);
            memset(&walk, 0, sizeof walk);
            walk.program = ctx.program;
            walk.cursor = ctx.cursor;
            walk.selected_block_only = 1;
            replay_walk_user_vertices(&walk, &cb, scene);

            tess_gutter_render_at(cursor);
            gutter.n = 0;
            for (int r = 0; r < doc_count; r++) {
                char want[8] = "";
                char got[8];

                if (scene[r] >= 0)
                    snprintf(want, sizeof want, "v%d", scene[r]);
                if (!ui_repl_code_panel_row_aux_label_for_test(r, got))
                    continue;
                if (got[0])
                    labelled_rows++;
                if (got[0] == 'v' && got[1] >= '0' && got[1] <= '9') {
                    gutter.num[gutter.n++] = atoi(got + 1);
                    if (atoi(got + 1) != contract[r] && mismatches++ < 5) {
                        snprintf(msg, sizeof msg,
                                 "%s: cursor %d, row %d: gutter '%s' is the contract's v%d",
                                 name, cursor, r, got, contract[r]);
                        ASSERT_TRUE(msg, 0);
                    }
                }
                if (strcmp(want, got) != 0) {
                    if (mismatches++ < 5) {
                        snprintf(msg, sizeof msg,
                                 "%s: cursor %d, row %d: gutter '%s' == scene '%s'",
                                 name, cursor, r, got, want);
                        ASSERT_TRUE(msg, 0);
                    }
                }
            }

            /* Every scope, at both placements, by the contract's rule. */
            for (size_t s = 0; s < sizeof scopes / sizeof scopes[0]; s++) {
                int instance_keyed = scopes[s] == OVERLAY_SCOPE_LAST_INSTANCE ||
                                     scopes[s] == OVERLAY_SCOPE_SINGLE_POLYGON;

                if (instance_keyed && !scenes[e].instance_scopes)
                    continue;
                overlay_fixture_fill(cursor, scopes[s], &ctx);
                for (size_t p = 0; p < sizeof placements / sizeof placements[0]; p++) {
                    ParitySeq seq;
                    ParityRule rule = parity_rule(scopes[s], placements[p]);
                    int ok = 0;

                    parity_scene_numbers(&ctx, scopes[s], placements[p], &seq);
                    scene_labels[s] += seq.n;
                    switch (rule) {
                    case PARITY_EQUAL:
                        ok = parity_seq_equal(&seq, &gutter);
                        break;
                    case PARITY_SCENE_IN_GUTTER:
                        ok = parity_seq_within(&seq, &gutter);
                        break;
                    case PARITY_GUTTER_IN_SCENE:
                        ok = parity_seq_within(&gutter, &seq);
                        /* Whole scene is not anchored to the cursor: every
                         * cursor row draws the same labels. */
                        if (whole_scene.n < 0)
                            whole_scene = seq;
                        else
                            ok = ok && parity_seq_equal(&seq, &whole_scene);
                        /* ...and each is the contract's number for its row. */
                        ok = ok && parity_seq_equal(&seq, &all_vertices);
                        break;
                    case PARITY_GLOBAL_RUN:
                        ok = parity_seq_global_run(&seq);
                        break;
                    }
                    if (!ok && mismatches++ < 5) {
                        snprintf(msg, sizeof msg,
                                 "%s: cursor %d, %s, %s: scene numbers follow the contract (%d scene, %d gutter)",
                                 name, cursor, parity_scope_name(scopes[s]),
                                 placements[p] == OVERLAY_LABEL_PLACEMENT_AT_VERTEX
                                     ? "at vertex" : "decluttered",
                                 seq.n, gutter.n);
                        ASSERT_TRUE(msg, 0);
                    }
                }
            }
        }
        snprintf(msg, sizeof msg, "%s: gutter matches scene on every row and scope",
                 name);
        ASSERT_INT(msg, mismatches, 0);
        snprintf(msg, sizeof msg, "%s: the sweep labelled something",
                 name);
        ASSERT_TRUE(msg, labelled_rows > 0);
        for (size_t s = 0; s < sizeof scopes / sizeof scopes[0]; s++) {
            if (!scenes[e].instance_scopes &&
                (scopes[s] == OVERLAY_SCOPE_LAST_INSTANCE ||
                 scopes[s] == OVERLAY_SCOPE_SINGLE_POLYGON))
                continue;
            snprintf(msg, sizeof msg, "%s: %s drew labels", name,
                     parity_scope_name(scopes[s]));
            ASSERT_TRUE(msg, scene_labels[s] > 0);
        }
    }
    {
        static const float identity[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };
        memcpy(g_gl_stub_modelview_matrix, identity, sizeof identity);
    }
}

/* A loop inside the polygon makes the source-order count a guess, so the
 * tess vertices it touches read "vn" - the same rule as a glBegin block. */
static void test_vertex_gutter_labels_tess_polygon_loop(void) {
    printf("Testing loop-expanded tess vertex gutter labels...\n");

    tess_gutter_reset();
    editor_feed_line("gluBegin(GLU_POLYGON);");   /* 0 */
    editor_feed_line("gluVertex(0, 0, 0);");      /* 1 */
    editor_feed_line("for(i, 0, 3) {");           /* 2 */
    editor_feed_line("gluVertex(i, 1, 0);");      /* 3 */
    editor_feed_line("}");                        /* 4 */
    editor_feed_line("gluVertex(0, 2, 0);");      /* 5 */
    editor_feed_line("gluEnd();");                /* 6 */

    tess_gutter_render_at(6);
    tess_gutter_expect(1, "v0", "tess vertex before the loop is exact");
    tess_gutter_expect(3, "vn", "tess vertex inside the loop");
    tess_gutter_expect(5, "vn", "tess vertex after the loop");
}

/* Auto-generated normals must be distinguishable from hand-typed ones. The
 * signal is entirely render-side (is_auto rides the document command; nothing
 * is written into the source text, which the autonormal pass rewrites on
 * every recompute), so it is asserted on the built rows.
 *
 * The dim is asserted as a relationship against the hand-typed row rather
 * than against REPL_CODE_PANEL_AUTO_{ROW,LABEL}_ALPHA, so retuning either
 * constant does not break the test - only collapsing the distinction does. */
static void test_auto_normal_rows_are_labelled_and_dimmed(void) {
    UiRenderSnapshot snap;
    char label[8];
    float auto_text_a = -1.0f, auto_aux_a = -1.0f;
    float manual_text_a = -1.0f;
    int auto_row = -1;

    printf("Testing auto-normal row labels...\n");

    glr_ctrl_reset_all();
    ui_state_viewport_set_size(4000, 600);
    glr_state_presentation_mut()->code_panel_layout = CODE_PANEL_LAYOUT_LEFT;
    glr_state_presentation_mut()->autonormal = REPL_AUTONORMAL_FACE;
    glr_ctrl_sync_ui_chrome();
    ui_state_code_panel_mut()->panel_frac = 0.4f;

    /* A hand-written normal owns its block, so put the generated one in a
     * second block: the document then holds one of each to compare. */
    editor_feed_line("glBegin(GL_TRIANGLES);");
    editor_feed_line("glNormal3f(0, 0, 1);");
    editor_feed_line("glVertex3f(0, 0, 0);");
    editor_feed_line("glVertex3f(1, 0, 0);");
    editor_feed_line("glVertex3f(0, 1, 0);");
    editor_feed_line("glEnd();");
    editor_feed_line("glBegin(GL_TRIANGLES);");
    editor_feed_line("glVertex3f(0, 0, 2);");
    editor_feed_line("glVertex3f(1, 0, 2);");
    editor_feed_line("glVertex3f(0, 1, 2);");
    editor_feed_line("glEnd();");

    repl_recompute_autonormals(REPL_AUTONORMAL_FACE, NULL);

    for (int i = 0; i < repl_state_document_count(); i++) {
        if (repl_state_document_cmds()[i].type == CMD_NORMAL3F &&
            repl_state_document_cmds()[i].is_auto) {
            auto_row = i;
            break;
        }
    }
    ASSERT_TRUE("autonormal pass generated a normal row", auto_row >= 0);

    ui_repl_code_panel_invalidate_row_cache_for_test();
    make_test_ui_snapshot(&snap);
    ui_repl_code_panel_render_with_chrome(&snap, NULL);

    ASSERT_TRUE("auto normal row found",
                ui_repl_code_panel_row_aux_label_for_test(auto_row, label));
    ASSERT_TRUE("auto normal row carries the auto label",
                strcmp(label, "auto") == 0);
    ASSERT_TRUE("hand-typed normal row found",
                ui_repl_code_panel_row_aux_label_for_test(1, label));
    ASSERT_TRUE("hand-typed normal row carries no label", label[0] == '\0');

    ASSERT_TRUE("auto row alphas readable",
                ui_repl_code_panel_row_alphas_for_test(auto_row, &auto_text_a,
                                                       &auto_aux_a));
    ASSERT_TRUE("hand-typed row alphas readable",
                ui_repl_code_panel_row_alphas_for_test(1, &manual_text_a, NULL));
    ASSERT_TRUE("hand-typed normal renders at full strength",
                manual_text_a == 1.0f);
    ASSERT_TRUE("auto normal row text is dimmed against the hand-typed row",
                auto_text_a < manual_text_a);
    ASSERT_TRUE("auto label recedes further than the row text it annotates",
                auto_aux_a > 0.0f && auto_aux_a < auto_text_a);

    glr_state_presentation_mut()->autonormal = CFG_DEFAULT_AUTONORMAL;
    glr_ctrl_sync_ui_chrome();
}

static void test_statusbar_action_tooltips(void) {
    static const int kinds[] = {
        UI_HIT_CODE_UNDO,
        UI_HIT_CODE_REDO,
        UI_HIT_CODE_COPY,
        UI_HIT_CODE_CUT,
        UI_HIT_CODE_PASTE,
        UI_HIT_CODE_CLEAR_ALL,
        UI_HIT_CODE_FOCUS_TOGGLE,
        UI_HIT_HELP_TOGGLE,
        UI_HIT_CODE_AA_STATUS,
        UI_HIT_CODE_AA_PASSES_STATUS,
        UI_HIT_CODE_VERTEX_LABELS_STATUS,
        UI_HIT_CODE_OVERLAY_SCOPE_STATUS,
        UI_HIT_CODE_POLY_HIGHLIGHT_STATUS,
    };
    static const char *const names[] = {
        "undo", "redo", "copy", "cut", "paste", "clear", "focus", "help",
        "AA readout", "AA passes readout", "Vertex labels readout", "Overlay scope readout",
        "Polygon highlight readout",
    };
    UiRenderSnapshot snap;
    int hit_x[sizeof(kinds) / sizeof(kinds[0])];
    int cp_x, cp_y, cp_w;
    int status_my;
    int i;
    int mx;
    unsigned long long base_raster_calls;

    printf("Testing statusbar action tooltips...\n");

    glr_ctrl_reset_all();
    ui_state_viewport_set_size(2000, 400);
    glr_state_presentation_mut()->code_panel_layout = CODE_PANEL_LAYOUT_LEFT;
    glr_ctrl_sync_ui_chrome();
    ui_state_code_panel_mut()->panel_frac = 0.5f;
    editor_feed_line("glBegin(GL_POINTS);");
    editor_feed_line("glEnd();");
    make_test_ui_snapshot(&snap);
    ui_repl_code_panel_invalidate_row_cache_for_test();
    ui_layout_code_panel_rect(&cp_x, &cp_y, &cp_w, NULL);
    status_my = snap.viewport.window_h - (cp_y + STATUSBAR_H / 2);

    for (i = 0; i < (int)(sizeof(hit_x) / sizeof(hit_x[0])); i++)
        hit_x[i] = -1;
    for (mx = cp_x; mx < cp_x + cp_w; mx++) {
        UiHit hit = ui_repl_code_panel_hit_test(&snap, mx, status_my);
        for (i = 0; i < (int)(sizeof(kinds) / sizeof(kinds[0])); i++) {
            if (hit.kind == kinds[i] && hit_x[i] < 0)
                hit_x[i] = mx;
        }
    }

    for (i = 0; i < (int)(sizeof(kinds) / sizeof(kinds[0])); i++) {
        char label[80];
        snprintf(label, sizeof label, "%s statusbar icon is hittable", names[i]);
        ASSERT_TRUE(label, hit_x[i] >= 0);
    }

    /* A non-action statusbar pixel is the no-tooltip control render. */
    snap.pointer.mouse_x = cp_x + CODE_MARGIN_X;
    snap.pointer.mouse_y = status_my;
    ASSERT_INT("tooltip control point is inert statusbar chrome",
               ui_repl_code_panel_hit_test(&snap,
                                            snap.pointer.mouse_x,
                                            snap.pointer.mouse_y).kind,
               UI_HIT_CODE_PANEL_CHROME);
    gl_stub_counts_reset();
    ui_repl_code_panel_render_with_chrome(&snap, NULL);
    base_raster_calls = gl_stub_counts[GL_STUB_glRasterPos2f];

    /* Each icon hover contributes exactly one tooltip text draw. The
     * assertion uses > rather than == so bitmap-font implementation
     * details cannot make the test brittle. */
    for (i = 0; i < (int)(sizeof(kinds) / sizeof(kinds[0])); i++) {
        char label[80];
        snap.pointer.mouse_x = hit_x[i];
        snap.pointer.mouse_y = status_my;
        gl_stub_counts_reset();
        ui_repl_code_panel_render_with_chrome(&snap, NULL);
        snprintf(label, sizeof label, "%s hover draws tooltip text", names[i]);
        ASSERT_TRUE(label,
                    gl_stub_counts[GL_STUB_glRasterPos2f] > base_raster_calls);
    }
}

static void test_tutorial_fade_math_uses_snapshot_view(void) {
    UiRenderSnapshot s;
    const char *line;
    int line_idx;
    int line_len;

    glr_ctrl_reset_all();
    ui_state_viewport_set_size(800, 600);
    glr_state_presentation_mut()->code_panel_layout = CODE_PANEL_LAYOUT_LEFT;
    glr_ctrl_sync_ui_chrome();
    ui_state_code_panel_mut()->panel_frac = 0.4f;

    tutorial_start(0);
    make_test_ui_snapshot(&s);

    line_idx = s.tutorial_fade.fade_line_idx;
    line = editor_buffer_view_line(s.editor_buffer, line_idx);
    line_len = line ? (int)strlen(line) : 0;

    /* The first instruction comment lands below the fixed scene-clear
     * prelude; the fade animates that freshly-inserted row. */
    ASSERT_INT("snapshot fade line is the first instruction row", line_idx,
               TUTORIAL_SCENE_PRELUDE_ROWS);
    ASSERT_TRUE("snapshot fade line text present", line_len > 0);
    ASSERT_TRUE("snapshot fade active just after start",
                tutorial_fade_line_active(&s.tutorial_fade, line_idx,
                                          s.tutorial_fade.fade_start_t + 0.01f));
    ASSERT_INT("snapshot fade front starts at first char",
               tutorial_fade_front(&s.tutorial_fade, line_idx, line_len,
                                   s.tutorial_fade.fade_start_t),
               0);
    TEST_ASSERT_FLOAT_DEFAULT(&g_harness, "snapshot char zero starts transparent",
                              tutorial_fade_alpha(&s.tutorial_fade, line_idx, 0,
                                                  line_len,
                                                  s.tutorial_fade.fade_start_t),
                              0.0f);
    TEST_ASSERT_FLOAT_DEFAULT(&g_harness, "snapshot last char finishes opaque",
                              tutorial_fade_alpha(&s.tutorial_fade, line_idx,
                                                  line_len - 1, line_len,
                                                  s.tutorial_fade.fade_start_t +
                                                      s.tutorial_fade.fade_duration),
                              1.0f);
    TEST_ASSERT_FLOAT_DEFAULT(&g_harness, "snapshot settle starts at white",
                              tutorial_fade_settle(&s.tutorial_fade, line_idx, 0,
                                                   line_len,
                                                   s.tutorial_fade.fade_start_t),
                              0.0f);
    TEST_ASSERT_FLOAT_DEFAULT(&g_harness, "snapshot last char settles to base",
                              tutorial_fade_settle(&s.tutorial_fade, line_idx,
                                                   line_len - 1, line_len,
                                                   s.tutorial_fade.fade_start_t +
                                                       s.tutorial_fade.fade_duration),
                              1.0f);
    ASSERT_TRUE("snapshot fade stops after duration",
                !tutorial_fade_line_active(&s.tutorial_fade, line_idx,
                                           s.tutorial_fade.fade_start_t +
                                               s.tutorial_fade.fade_duration));
}

static void test_tutorial_fade_render_uses_per_char_path(void) {
    unsigned long long fading_raster_calls;
    unsigned long long settled_raster_calls;
    unsigned long long fading_alpha_calls;
    unsigned long long settled_alpha_calls;
    unsigned long long fading_solid_color_calls;
    unsigned long long settled_solid_color_calls;
    unsigned long long fading_blend_func_calls;
    unsigned long long settled_blend_func_calls;
    unsigned long long fading_enable_calls;
    unsigned long long settled_enable_calls;
    TutorialRuntimeState tutorial;

    printf("Testing tutorial fade render...\n");

    glr_ctrl_reset_all();
    ui_state_viewport_set_size(4000, 600);
    glr_state_presentation_mut()->code_panel_layout = CODE_PANEL_LAYOUT_LEFT;
    glr_ctrl_sync_ui_chrome();
    ui_state_code_panel_mut()->panel_frac = 0.4f;

    tutorial_start(0);
    tutorial = tutorial_state_view();

    editor_scroll_follow_cursor_set(1);
    {
        UiRenderSnapshot s;
        make_test_ui_snapshot(&s);
        ui_panels_render_code_panel(&s, NULL);
    }

    {
        UiRenderSnapshot s;
        make_test_ui_snapshot(&s);
        /* Sample mid-fade so the reveal head, the white->base settle
         * window, and any fully-settled prefix all contribute
         * per-char segments. Sampling at +0.01s would only show the
         * actively-revealing head char on the slower default
         * fade_duration. */
        s.anim_time = tutorial.fade_start_t + tutorial.fade_duration * 0.5f;
        gl_stub_counts_reset();
        ui_panels_render_code_panel(&s, NULL);
        fading_raster_calls = gl_stub_counts[GL_STUB_glRasterPos2f];
        fading_alpha_calls = gl_stub_counts[GL_STUB_glColor4f];
        fading_solid_color_calls = gl_stub_counts[GL_STUB_glColor3f];
        fading_blend_func_calls = gl_stub_counts[GL_STUB_glBlendFunc];
        fading_enable_calls = gl_stub_counts[GL_STUB_glEnable];
    }

    {
        UiRenderSnapshot s;
        make_test_ui_snapshot(&s);
        s.anim_time = tutorial.fade_start_t + tutorial.fade_duration + 0.1f;
        gl_stub_counts_reset();
        ui_panels_render_code_panel(&s, NULL);
        settled_raster_calls = gl_stub_counts[GL_STUB_glRasterPos2f];
        settled_alpha_calls = gl_stub_counts[GL_STUB_glColor4f];
        settled_solid_color_calls = gl_stub_counts[GL_STUB_glColor3f];
        settled_blend_func_calls = gl_stub_counts[GL_STUB_glBlendFunc];
        settled_enable_calls = gl_stub_counts[GL_STUB_glEnable];
    }

    ASSERT_TRUE("tutorial fade increases raster ops",
                fading_raster_calls > settled_raster_calls);
    ASSERT_TRUE("tutorial fade increases alpha color ops",
                fading_alpha_calls > settled_alpha_calls);
    /* Settled path uses glColor3f for the body row; fade path replaces
     * it with per-char glColor4f. Pin both to confirm neither path
     * silently drifts into the other. */
    ASSERT_TRUE("settled path uses solid color body draw",
                settled_solid_color_calls > fading_solid_color_calls);
    /* Without an extra glBlendFunc / glEnable call inside the fade
     * path, glColor4f's alpha is dropped on the floor because the
     * panel chrome disables GL_BLEND before body rows render. */
    ASSERT_TRUE("tutorial fade enables blending",
                fading_blend_func_calls > settled_blend_func_calls);
    ASSERT_TRUE("tutorial fade re-enables GL_BLEND",
                fading_enable_calls > settled_enable_calls);
}

static void test_tutorial_fade_handles_wrapped_lines(void) {
    /* Force the comment row to wrap by shrinking the code panel until
     * the instruction text spans multiple wrap segments. The fade path
     * must still emit per-char raster ops across every visible segment
     * - line_len is computed from the full display_text so the per-
     * char delay spans the wrapped line, but every visible char on
     * every wrap row should still get a raster + alpha call. */
    unsigned long long fading_raster_calls;
    unsigned long long fading_alpha_calls;
    TutorialRuntimeState tutorial;
    int code_panel_w;

    printf("Testing tutorial fade render across wrap rows...\n");

    glr_ctrl_reset_all();
    ui_state_viewport_set_size(220, 600);
    glr_state_presentation_mut()->code_panel_layout = CODE_PANEL_LAYOUT_LEFT;
    glr_ctrl_sync_ui_chrome();
    ui_state_code_panel_mut()->panel_frac = 1.0f;

    tutorial_start(0);
    tutorial = tutorial_state_view();

    {
        int cp_x;
        int cp_y;
        int cp_h;
        ui_layout_code_panel_rect(&cp_x, &cp_y, &code_panel_w, &cp_h);
    }

    editor_scroll_follow_cursor_set(1);
    {
        UiRenderSnapshot s;
        make_test_ui_snapshot(&s);
        ui_panels_render_code_panel(&s, NULL);
    }

    {
        UiRenderSnapshot s;
        make_test_ui_snapshot(&s);
        s.anim_time = tutorial.fade_start_t + tutorial.fade_duration * 0.5f;
        gl_stub_counts_reset();
        ui_panels_render_code_panel(&s, NULL);
        fading_raster_calls = gl_stub_counts[GL_STUB_glRasterPos2f];
        fading_alpha_calls = gl_stub_counts[GL_STUB_glColor4f];
    }

    /* The first tutorial comment is ~25 chars and the panel is narrow
     * enough that it must wrap. The per-char fade emits a raster +
     * glColor4f per visible glyph across every wrap row. */
    ASSERT_TRUE("wrap-row fade emits raster ops",
                fading_raster_calls > 0);
    ASSERT_TRUE("wrap-row fade emits alpha color ops",
                fading_alpha_calls > 0);
}

/* Regression guard for the row-builder cache: ui_repl_code_panel_hit_test
 * caches the row builder from the prior ui_repl_code_panel_render_with_chrome
 * call, keyed on the snapshot pointer. A stale cache (or a cache that
 * doesn't refresh after the document mutates) would silently miss-route
 * clicks. Sweep clicks across the panel after render(A), record which
 * source lines are hit-testable, then add a new line + re-render + re-sweep
 * - the new line must be hit-testable (proves the cache refreshed). */
static int hit_lines_bitmap(const UiRenderSnapshot *snap, int mx) {
    int found_mask = 0;
    for (int my = 0; my < ui_state_viewport().window_h; my++) {
        UiHit h = ui_repl_code_panel_hit_test(snap, mx, my);
        if (h.kind == UI_HIT_CODE_TEXT && h.line_idx >= 0 && h.line_idx < 16)
            found_mask |= (1 << h.line_idx);
    }
    return found_mask;
}

static void test_render_then_hit_test_row_consistency(void) {
    UiRenderSnapshot snap;
    int mx, my;
    int mask_a, mask_b;

    glr_ctrl_reset_all();
    ui_state_viewport_set_size(800, 600);
    glr_state_presentation_mut()->code_panel_layout = CODE_PANEL_LAYOUT_LEFT;
    glr_ctrl_sync_ui_chrome();
    ui_state_code_panel_mut()->panel_frac = 0.45f;
    editor_scroll_follow_cursor_set(0);
    /* Force the row builder cache empty so render(A) is the first call
     * that populates it - without this, prior tests may leave
     * g_builder_cache.snap pointing at a stale stack address that
     * happens to mismatch &snap, causing every hit-test below to take
     * the rebuild path instead of exercising the cache. */
    ui_repl_code_panel_invalidate_row_cache_for_test();

    /* State A: two short source lines. Few rows means the cache from A
     * leaves later row indices unreachable if it doesn't refresh on
     * render B. */
    editor_feed_line("glBegin(GL_POINTS);");
    editor_feed_line("glEnd();");

    /* Use the existing helper to find a known text-row click; that sets
     * editor_scroll to skip chrome and returns mx in the text column. */
    code_panel_first_row_text_click(&mx, &my);
    (void)my;

    /* Render populates the row builder cache for &snap. */
    make_test_ui_snapshot(&snap);
    ui_repl_code_panel_render_with_chrome(&snap, NULL);

    /* Hit-test sweeps reach the same builder via the cache. Both source
     * lines (0, 1) must appear. */
    mask_a = hit_lines_bitmap(&snap, mx);
    ASSERT_TRUE("render-then-hit-test: line 0 hit-testable after A",
                (mask_a & (1 << 0)) != 0);
    ASSERT_TRUE("render-then-hit-test: line 1 hit-testable after A",
                (mask_a & (1 << 1)) != 0);

    /* State B: insert several new source lines between the existing
     * ones so the total row count grows by enough that a stale cache
     * (row_count frozen at A's value) would miss the later lines. */
    editor_navigate_to_line(1);
    editor_feed_line("glColor3f(0.2, 0.4, 0.6);");
    editor_feed_line("glVertex3f(0, 0, 0);");
    editor_feed_line("glVertex3f(1, 0, 0);");
    editor_feed_line("glVertex3f(0, 1, 0);");
    editor_feed_line("glVertex3f(0, 0, 1);");
    editor_feed_line("glVertex3f(1, 1, 0);");
    editor_feed_line("glVertex3f(0, 1, 1);");
    editor_feed_line("glColor3f(0.9, 0.1, 0.1);");

    /* Reuse the same `snap` variable so the cache compares the same
     * pointer - render must overwrite the cache with B's larger row
     * set or hit-test will miss the later rows. */
    make_test_ui_snapshot(&snap);
    ui_repl_code_panel_render_with_chrome(&snap, NULL);

    /* The newly-inserted source lines occupy indices 1..8. If the
     * cache is stale (row_count frozen at A's count, which was 2
     * source + chrome), hit-test won't walk rows past that count and
     * the later lines (say line 8) will not appear. */
    mask_b = hit_lines_bitmap(&snap, mx);
    ASSERT_TRUE("render-then-hit-test: last new line hit-testable after B",
                (mask_b & (1 << 8)) != 0);
    ASSERT_TRUE("render-then-hit-test: middle new line hit-testable after B",
                (mask_b & (1 << 5)) != 0);
}

/* Regression guard for the gutter left-marker color: it comes from an explicit
 * MarkerPriority enum, not from the order of `if (highlight_*) marker = color;`
 * blocks. The order is TUTORIAL_INSERTION > FEEDING_COLOR > FEEDING_NORMAL >
 * REPLAY. Walk
 * the priority matrix: for each pair of overlapping signals on the same
 * line, the marker color must match the higher-priority signal. A revert
 * to assignment-order would silently flip pairs and break this. */
static int rgba_eq(const float a[4], float r, float g, float b, float al) {
    const float eps = 1e-3f;
    return (a[0] > r - eps && a[0] < r + eps) &&
           (a[1] > g - eps && a[1] < g + eps) &&
           (a[2] > b - eps && a[2] < b + eps) &&
           (a[3] > al - eps && a[3] < al + eps);
}

static void marker_for_line(int source_line_idx, int *active, float rgba[4]) {
    UiRenderSnapshot snap;
    ui_repl_code_panel_invalidate_row_cache_for_test();
    make_test_ui_snapshot(&snap);
    ui_repl_code_panel_render_with_chrome(&snap, NULL);
    *active = 0;
    ui_repl_code_panel_row_marker_for_test(source_line_idx, active, rgba);
}

static void test_marker_priority_cascade(void) {
    int active;
    float rgba[4];

    /* The four marker colors from repl_code_panel_apply_command_overlays. */
    const float c_replay[4]    = {0.20f, 0.90f, 0.30f, 0.85f};
    const float c_normal[4]    = {0.40f, 0.80f, 0.95f, 0.85f};
    const float c_color[4]     = {0.95f, 0.85f, 0.30f, 0.85f};
    const float c_tutorial[4]  = {0.95f, 0.45f, 0.85f, 0.90f};

    glr_ctrl_reset_all();
    ui_state_viewport_set_size(800, 600);
    glr_state_presentation_mut()->code_panel_layout = CODE_PANEL_LAYOUT_LEFT;
    glr_ctrl_sync_ui_chrome();
    ui_state_code_panel_mut()->panel_frac = 0.45f;
    editor_scroll_follow_cursor_set(0);
    editor_feed_line("glBegin(GL_POINTS);");
    editor_feed_line("glColor3f(1, 0, 0);");
    editor_feed_line("glEnd();");

    /* Each sub-case clears highlights, sets exactly the signals under
     * test, renders, and asserts the resulting marker color. */

    /* REPLAY alone -> green marker. */
    editor_state_highlights_clear();
    replay_state_mut()->active = 1;
    replay_state_mut()->src_line_idx = 1;
    marker_for_line(1, &active, rgba);
    ASSERT_TRUE("REPLAY alone: marker active", active);
    ASSERT_TRUE("REPLAY alone: green color",
                rgba_eq(rgba, c_replay[0], c_replay[1], c_replay[2], c_replay[3]));

    /* REPLAY + FEEDING_NORMAL -> blue (NORMAL wins over REPLAY). */
    editor_state_highlights_clear();
    editor_state_highlights_append(1, -1, -1, HIGHLIGHT_FEEDING_NORMAL);
    replay_state_mut()->active = 1;
    replay_state_mut()->src_line_idx = 1;
    marker_for_line(1, &active, rgba);
    ASSERT_TRUE("REPLAY+NORMAL: marker active", active);
    ASSERT_TRUE("REPLAY+NORMAL: NORMAL wins (blue)",
                rgba_eq(rgba, c_normal[0], c_normal[1], c_normal[2], c_normal[3]));

    /* REPLAY + FEEDING_COLOR -> yellow (COLOR wins). NORMAL is
     * exclusive-or with COLOR in apply_command_overlays (an
     * `else if`), so we set COLOR alone here. */
    editor_state_highlights_clear();
    editor_state_highlights_append(1, -1, -1, HIGHLIGHT_FEEDING_COLOR);
    replay_state_mut()->active = 1;
    replay_state_mut()->src_line_idx = 1;
    marker_for_line(1, &active, rgba);
    ASSERT_TRUE("REPLAY+COLOR: marker active", active);
    ASSERT_TRUE("REPLAY+COLOR: COLOR wins (yellow)",
                rgba_eq(rgba, c_color[0], c_color[1], c_color[2], c_color[3]));

    /* All three (REPLAY + COLOR + TUTORIAL_INSERTION) -> pink. */
    editor_state_highlights_clear();
    editor_state_highlights_append(1, -1, -1, HIGHLIGHT_FEEDING_COLOR);
    editor_state_highlights_append(1, -1, -1, HIGHLIGHT_TUTORIAL_INSERTION);
    replay_state_mut()->active = 1;
    replay_state_mut()->src_line_idx = 1;
    marker_for_line(1, &active, rgba);
    ASSERT_TRUE("REPLAY+COLOR+TUTORIAL: marker active", active);
    ASSERT_TRUE("REPLAY+COLOR+TUTORIAL: TUTORIAL wins (pink)",
                rgba_eq(rgba, c_tutorial[0], c_tutorial[1], c_tutorial[2], c_tutorial[3]));

    /* TUTORIAL alone (no REPLAY/FEEDING) -> pink. Confirms tutorial wins
     * even without lower-priority signals also being set. */
    editor_state_highlights_clear();
    editor_state_highlights_append(1, -1, -1, HIGHLIGHT_TUTORIAL_INSERTION);
    replay_state_mut()->active = 0;
    replay_state_mut()->src_line_idx = -1;
    marker_for_line(1, &active, rgba);
    ASSERT_TRUE("TUTORIAL alone: marker active", active);
    ASSERT_TRUE("TUTORIAL alone: pink color",
                rgba_eq(rgba, c_tutorial[0], c_tutorial[1], c_tutorial[2], c_tutorial[3]));

    /* No signals -> marker inactive. */
    editor_state_highlights_clear();
    replay_state_mut()->active = 0;
    replay_state_mut()->src_line_idx = -1;
    marker_for_line(1, &active, rgba);
    ASSERT_TRUE("no signals: marker inactive", !active);

    /* CALL_CHAIN + leftover CALL_SITE: the chain bands must win. A
     * priority inversion back to the cyan scalar paints a solid marker
     * and drops the bands even if publication stays exclusive. */
    editor_state_highlights_clear();
    replay_state_mut()->active = 0;
    replay_state_mut()->src_line_idx = -1;
    editor_state_highlights_append_aux(1, -1, -1, HIGHLIGHT_REPLAY_CALL_CHAIN,
                                       (40 << 16) | (80 << 8) | 200);
    editor_state_highlights_append(1, -1, -1, HIGHLIGHT_REPLAY_CALL_SITE);
    {
        int band_count = 0;
        float bands[4][4];
        UiRenderSnapshot snap;
        ui_repl_code_panel_invalidate_row_cache_for_test();
        make_test_ui_snapshot(&snap);
        ui_repl_code_panel_render_with_chrome(&snap, NULL);
        ASSERT_TRUE("CALL_CHAIN+CALL_SITE: bands available",
                    ui_repl_code_panel_row_marker_bands_for_test(
                        1, &active, &band_count, bands, 4));
        ASSERT_TRUE("CALL_CHAIN+CALL_SITE: marker active", active);
        ASSERT_INT("CALL_CHAIN+CALL_SITE: chain bands win", band_count, 1);
        ASSERT_TRUE("CALL_CHAIN+CALL_SITE: band is packed RGB, not CALL_SITE cyan",
                    rgba_eq(bands[0], 40.0f / 255.0f, 80.0f / 255.0f,
                            200.0f / 255.0f, 0.90f));
    }

    /* Reset for follow-on tests. */
    editor_state_highlights_clear();
    replay_state_mut()->active = 0;
    replay_state_mut()->src_line_idx = -1;
}

#define USAGE_TRACE_PATH "build/generated/test_ui_usage.trace"

/* Highest raster y at which the trace draws a string containing `needle`, or
 * -1 if it never does. */
static int trace_text_top(const char *path, const char *needle) {
    char line[128], text[512];
    size_t len = 0;
    float x, y = -1.0f, next_y;
    int best = -1, byte, more;
    FILE *f = fopen(path, "r");

    if (!f)
        return -1;
    do {
        int raster;
        more = fgets(line, sizeof(line), f) != NULL;
        raster = more && sscanf(line, "glRasterPos2f %f %f", &x, &next_y) == 2;
        if (!more || raster) {
            text[len] = '\0';
            if (strstr(text, needle) && (int)y > best)
                best = (int)y;
            len = 0;
            if (raster)
                y = next_y;
        } else if (len < sizeof(text) - 1 &&
                   (sscanf(line, "glutBitmapStringByte %d", &byte) == 1 ||
                    sscanf(line, "glutBitmapCharacter %d", &byte) == 1)) {
            text[len++] = (char)byte;
        }
    } while (more);
    fclose(f);
    return best;
}

static int trace_draws_text(const char *path, const char *needle) {
    return trace_text_top(path, needle) >= 0;
}

/* Usage markers share the strip with whatever else marks the row, and rows
 * scrolled out of view are reported at the end they left by. */
static void test_variable_usage_markers(void) {
    const float c_named[4]    = {1.00f, 1.00f, 1.00f, 0.95f};
    const float c_affected[4] = {0.62f, 0.64f, 0.70f, 0.75f};
    const float c_color[4]    = {0.95f, 0.85f, 0.30f, 0.85f};
    static unsigned char usage[MAX_EDITOR_COMMANDS];
    UiRenderSnapshot snap;
    int active = 0, band_count = 0;
    float rgba[4], bands[4][4];

    printf("Testing variable usage markers...\n");
    glr_ctrl_reset_all();
    ui_state_viewport_set_size(800, 600);
    glr_state_presentation_mut()->code_panel_layout = CODE_PANEL_LAYOUT_LEFT;
    glr_ctrl_sync_ui_chrome();
    ui_state_code_panel_mut()->panel_frac = 0.7f;
    editor_scroll_follow_cursor_set(0);
    for (int i = 0; i < 80; i++)
        editor_feed_line("glPointSize(1);");
    editor_state_highlights_clear();
    editor_state_highlights_append(2, -1, -1, HIGHLIGHT_FEEDING_COLOR);
    for (int i = 0; i < 4; i++)
        editor_state_highlights_append_aux(3, -1, -1,
                                           HIGHLIGHT_REPLAY_CALL_CHAIN,
                                           (40 << 16) | (80 << 8) | (i * 50));

    memset(usage, 0, sizeof(usage));
    usage[0] = UI_VARIABLE_USAGE_NAMED;
    usage[1] = usage[2] = usage[3] = UI_VARIABLE_USAGE_AFFECTED;
    usage[78] = UI_VARIABLE_USAGE_AFFECTED;
    usage[79] = UI_VARIABLE_USAGE_NAMED;

    ui_repl_code_panel_invalidate_row_cache_for_test();
    make_test_ui_snapshot(&snap);
    snap.scroll.scroll = 0;
    snap.variable_usage_rows = usage;
    snap.variable_usage_var = 0;
    gl_stub_trace_open(USAGE_TRACE_PATH);
    ui_repl_code_panel_render_with_chrome(&snap, NULL);
    gl_stub_trace_close();

    ui_repl_code_panel_row_marker_for_test(0, &active, rgba);
    ASSERT_TRUE("a naming row is bright", active &&
                rgba_eq(rgba, c_named[0], c_named[1], c_named[2], c_named[3]));
    ui_repl_code_panel_row_marker_for_test(1, &active, rgba);
    ASSERT_TRUE("an affected row is dim", active &&
                rgba_eq(rgba, c_affected[0], c_affected[1], c_affected[2],
                        c_affected[3]));
    ui_repl_code_panel_row_marker_for_test(4, &active, rgba);
    ASSERT_TRUE("an unrelated row is unmarked", !active);
    ui_repl_code_panel_row_marker_bands_for_test(2, &active, &band_count,
                                                 bands, 4);
    ASSERT_INT("an already marked row gets a second band", band_count, 2);
    ASSERT_TRUE("the first band keeps its meaning",
                rgba_eq(bands[0], c_color[0], c_color[1], c_color[2],
                        c_color[3]));
    ASSERT_TRUE("the second is the usage",
                rgba_eq(bands[1], c_affected[0], c_affected[1], c_affected[2],
                        c_affected[3]));
    ui_repl_code_panel_row_marker_bands_for_test(3, &active, &band_count,
                                                 bands, 4);
    ASSERT_INT("a full strip stays within its bands", band_count, 4);
    ASSERT_TRUE("and still shows the usage",
                rgba_eq(bands[3], c_affected[0], c_affected[1], c_affected[2],
                        c_affected[3]));
    ASSERT_TRUE("the tail is reported below",
                trace_draws_text(USAGE_TRACE_PATH,
                                 "t: 1 use, 1 affected below"));
    ASSERT_TRUE("nothing is reported above",
                !trace_draws_text(USAGE_TRACE_PATH, " above"));

    snap.scroll.scroll = 40;
    gl_stub_trace_open(USAGE_TRACE_PATH);
    ui_repl_code_panel_render_with_chrome(&snap, NULL);
    gl_stub_trace_close();
    ASSERT_TRUE("the head is reported above",
                trace_draws_text(USAGE_TRACE_PATH,
                                 "t: 1 use, 3 affected above"));
    /* The scene tabs are drawn later and right above the first row, so a label
     * placed any higher would be painted over. */
    ASSERT_INT("on the first visible row",
               trace_text_top(USAGE_TRACE_PATH, " above"),
               trace_text_top(USAGE_TRACE_PATH, "glPointSize"));
    ASSERT_TRUE("the tail is still below",
                trace_draws_text(USAGE_TRACE_PATH,
                                 "t: 1 use, 1 affected below"));

    snap.variable_usage_rows = NULL;
    gl_stub_trace_open(USAGE_TRACE_PATH);
    ui_repl_code_panel_render_with_chrome(&snap, NULL);
    gl_stub_trace_close();
    ASSERT_TRUE("no variable, no labels",
                !trace_draws_text(USAGE_TRACE_PATH, " above") &&
                !trace_draws_text(USAGE_TRACE_PATH, " below"));
    remove(USAGE_TRACE_PATH);
    editor_state_highlights_clear();
}

int main(void) {
#ifndef GL_STUBS
    printf("This test requires GL stubs (USE_GL_STUBS=1)\n");
    return 0;
#endif

    glr_ctrl_reset_all();
    /* The color-picker peer reads/writes the document through an installed
     * host; wire the REPL/editor-backed one so the picker tests can open. */
    glr_color_picker_install_host();

    test_help_overlay();
    test_profile_panel();
    test_color_picker();
    test_color_picker_active_line_no_revert();
    test_autocomplete_panel();
    test_variable_panel();
    test_ui_clamp_panel_y_honors_edge_pad();
    test_menu_bar();
    test_ui_panels_hit_test();
    test_ui_menu_bar_hit_test();
    test_tour_hud_compact_expand_hit_routing();
    test_ui_color_picker_hit_test();
    test_ui_variable_panel_hit_test();
    test_ui_variable_panel_time_stepper();
    test_ui_panels_hit_test_dispatch();
    test_ui_panels_hit_test_panel_divider();
    test_ui_panels_hit_test_code_text_cursor();
    test_ui_panels_hit_test_insert_line();
    test_ui_panels_hit_test_overwrite_row_kind();
    test_ui_panels_hit_test_trailing_blank_row_kind();
    test_ui_panels_hit_test_virtual_row_routes_to_source();
    test_statusbar_command_count_overflow_color();
    test_statusbar_perf_hint();
    test_vertex2f_gutter_labels();
    test_vertex_gutter_labels_follow_cursor_begin_block();
    test_vertex_gutter_labels_tess_polygon();
    test_vertex_gutter_labels_glbegin_inside_tess_polygon();
    test_vertex_gutter_labels_tess_polygon_loop();
    test_vertex_gutter_labels_match_scene_labels();
    test_auto_normal_rows_are_labelled_and_dimmed();
    test_statusbar_action_tooltips();
    test_tutorial_fade_math_uses_snapshot_view();
    test_tutorial_fade_render_uses_per_char_path();
    test_tutorial_fade_handles_wrapped_lines();
    test_render_then_hit_test_row_consistency();
    test_marker_priority_cascade();
    test_variable_usage_markers();

    printf("\nUI Tests: %d/%d passed\n", g_harness.passed, g_harness.run);
    return (g_harness.passed == g_harness.run) ? 0 : 1;
}
