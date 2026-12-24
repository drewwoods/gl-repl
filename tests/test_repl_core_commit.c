#include "editor/state.h"
#include "app/glr_state.h"
#include "editor/input.h"
#include "app/glr_ctrl.h"
#include "app/glr_ctrl_replay_annotations.h"
#include <stdbool.h>
#include "repl/pipeline.h"
#include "source_document.h"
#include "repl/executor.h"
#include "repl/flatten.h"
#include "repl/flatten_query.h"
#include "repl/geometry_query.h"
#include "repl/attrib_bits.h"
#include "editor/clipboard.h"
#include "editor/commit.h"
#include "repl/state_views.h"
#include "repl/state_owners.h"
#include "repl/text_helpers.h"
#include "repl/time.h"
#include "subsystems/replay/replay.h"
#include "subsystems/replay/replay_state.h"
#include "ui/app/state.h"
#include "subsystems/replay/replay_annotations.h"
#include "ui/app/panels.h"
#include "ui/app/layout.h"
#include "ui/core/metrics.h"
#include "ui/core/gl_2d.h"
#include "ui/app/repl_code_panel.h"

#define g_status  (ui_state_status_mut()->text)
#define g_scroll  (editor_state_scroll_mut()->scroll)
#define g_t_playing (repl_state_variables_mut()->time_playing)
#define g_ac_ghost  (editor_state_autocomplete_mut()->ghost)
#define g_ac_hint   (editor_state_autocomplete_mut()->hint)
#define g_ac_matches (editor_state_autocomplete_mut()->matches)

#include "support/repl_test_support.h"
#include "support/test_harness.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static TestHarness g_harness = TEST_HARNESS_INIT;

/* Fake EditorClipboardHostBridge, standing in for the OS clipboard that
 * src/app/glr_clipboard.c bridges to on the native builds. `g_bridge_external`
 * is what the "system clipboard" holds that we have not seen before; NULL is
 * the bridge's way of saying nothing outside has changed. */
static char g_bridge_published[4096];
static int  g_bridge_publish_count;
static const char *g_bridge_external;

static void clipboard_bridge_reset(void) {
    g_bridge_published[0] = '\0';
    g_bridge_publish_count = 0;
    g_bridge_external = NULL;
}

static void test_bridge_publish(const char *text) {
    snprintf(g_bridge_published, sizeof(g_bridge_published), "%s",
             text ? text : "");
    g_bridge_publish_count++;
}

static const char *test_bridge_poll_external(void) {
    const char *text = g_bridge_external;
    /* One-shot, like the real bridge: adopting counts as syncing, so the
     * same external text is not re-staged on the next paste. */
    g_bridge_external = NULL;
    return text;
}

static const EditorClipboardHostBridge g_test_clipboard_bridge = {
    test_bridge_publish,
    test_bridge_poll_external,
};

#define ASSERT_TRUE(label, cond) do { \
    TEST_ASSERT_TRUE(&g_harness, label, cond); \
} while (0)

#define ASSERT_INT(label, got, exp) do { \
    TEST_ASSERT_INT(&g_harness, label, got, exp); \
} while (0)

#define ASSERT_FLOAT(label, got, exp) do { \
    TEST_ASSERT_FLOAT_DEFAULT(&g_harness, label, got, exp); \
} while (0)

#define ASSERT_STR(label, got, exp) do { \
    TEST_ASSERT_STR(&g_harness, label, got, exp); \
} while (0)

#define replay_active        (replay_state_mut()->active)
#define replay_state         (replay_state_mut()->state)
#define replay_pc            (replay_state_mut()->pc)
#define replay_src_line      (replay_state_mut()->src_line_idx)


static void declare_test_vars(void) {
    ui_state_viewport_set_size(1200, 800);
    char err[128];
    repl_eval_declare_predef_var("x", err, sizeof(err));
    repl_eval_declare_predef_var("y", err, sizeof(err));
    repl_eval_declare_predef_var("z", err, sizeof(err));
    repl_eval_declare_predef_var("i", err, sizeof(err));
    repl_eval_declare_predef_var("j", err, sizeof(err));
    repl_eval_declare_predef_var("k", err, sizeof(err));
    repl_eval_declare_predef_var("a", err, sizeof(err));
    repl_eval_declare_predef_var("b", err, sizeof(err));
    repl_eval_declare_predef_var("c", err, sizeof(err));
    repl_eval_declare_predef_var("n", err, sizeof(err));
}

static void build_test_ui_snapshot(UiRenderSnapshot *snap) {
    glr_ctrl_build_ui_snapshot(snap);
}

static int apply_code_panel_follow_for_test(int *out_follow_doc_line,
                                            int *out_visible_lines) {
    UiRenderSnapshot snap;

    build_test_ui_snapshot(&snap);
    return glr_ctrl_code_panel_apply_scroll_follow_for_test(
        &snap, out_follow_doc_line, out_visible_lines);
}

static UiHit code_panel_hit_test_current_snapshot(int mx, int my,
                                                  int variable_count) {
    UiRenderSnapshot snap;

    build_test_ui_snapshot(&snap);
    return ui_panels_hit_test(&snap, mx, my, variable_count);
}

static int code_panel_mouse_y_for_cmd(int cmd_idx) {
    UiRenderSnapshot snap;
    UiReplCodePanelLayout layout;
    int cp_y, cp_h, panel_w;
    int linenum_w = 4 * FONT_W;
    int idx_col_w = 6 * FONT_W;
    int text_x = CODE_MARGIN_X + linenum_w + FONT_W + idx_col_w;
    int doc_line;

    /* Mirror the frame path: scroll-follow is applied before the code panel is
     * rendered or hit-tested, so synthetic mouse targets need the same step. */
    (void)apply_code_panel_follow_for_test(NULL, NULL);

    ui_layout_code_panel_rect(NULL, &cp_y, &panel_w, &cp_h);
    build_test_ui_snapshot(&snap);
    ui_repl_code_panel_build_layout(&snap, &layout, panel_w, text_x, cp_h);

    doc_line = ui_repl_code_panel_rows_before_cmd(&layout, cmd_idx);

    {
        int visible_lines = layout.visible_lines;
        if (doc_line < g_scroll)
            g_scroll = doc_line;
        else if (doc_line >= g_scroll + visible_lines)
            g_scroll = doc_line - visible_lines + 1;
    }

    int vis = doc_line - g_scroll;
    int line_y_start = cp_y + cp_h - CODE_MARGIN_Y - 2 * LINE_H;
    int gl_y = line_y_start - vis * LINE_H + 1;
    return ui_state_viewport().window_h - gl_y;
}

static int predef_idx(const char *name) {
    for (int i = 0; i < g_num_predef_vars; i++) {
        if (strcmp(g_predef_vars[i].name, name) == 0)
            return i;
    }
    return -1;
}

static int test_leading_ws_chars(const char *text) {
    int n = 0;

    while (text && text[n] && isspace((unsigned char)text[n]))
        n++;
    return n;
}

/* Resolve source text for a flat command using the editor buffer, mirroring
 * the real executor's execution_flat_text() logic. */
static const char *flat_cmd_text(int pc) {
    int src = repl_state_flat_program_cmds()[pc].src_cmd_idx;
    if (src < 0 || src >= repl_state_document_count())
        return "";
    const char *t = editor_buffer_line(src);
    return (t && t[0]) ? t : "";
}

/*
 * Mirror only the execute-time control-flow pieces that affect variables.
 * This lets the tests exercise the if/assignment replay rules without
 * standing up the real executor.
 */
static void run_flat_control_flow_only(void) {
    int pc = 0;

    while (pc < repl_state_flat_program_count()) {
        if (!repl_state_flat_program_cmds()[pc].valid) {
            pc++;
            continue;
        }

        switch (repl_state_flat_program_cmds()[pc].type) {
        case CMD_VAR_ASSIGN: {
            /* Match the real executor: apply pre-computed args[0]
             * without re-evaluating. Flatten owns the eval. */
            int vi = repl_state_flat_program_cmds()[pc].var_idx;
            float value = repl_state_flat_program_cmds()[pc].args[0];
            if (vi >= 0 && vi < g_num_predef_vars)
                g_predef_vars_mut[vi].value = value;
            break;
        }
        case CMD_IF_BEGIN: {
            float cond = repl_state_flat_program_cmds()[pc].args[0];
            if (repl_state_flat_program_cmds()[pc].has_vars) {
                char cond_text[256];
                if (repl_extract_paren_payload(flat_cmd_text(pc),
                                               cond_text, sizeof(cond_text))) {
                    const ExprVar *eval_vars = g_predef_vars;
                    int eval_num_vars = g_num_predef_vars;
                    if (repl_state_flat_program_local_vars()[pc].num_vars > 0) {
                        eval_vars = repl_state_flat_program_local_vars()[pc].vars;
                        eval_num_vars = repl_state_flat_program_local_vars()[pc].num_vars;
                    }
                    ExprCtx ctx = { cond_text, eval_vars, eval_num_vars };
                    cond = repl_eval_expr(&ctx);
                }
            }
            if (cond == 0.0f) {
                int depth = 1;
                while (depth > 0 && ++pc < repl_state_flat_program_count()) {
                    if (repl_state_flat_program_cmds()[pc].type == CMD_IF_BEGIN) depth++;
                    else if (repl_state_flat_program_cmds()[pc].type == CMD_IF_END) depth--;
                }
            }
            break;
        }
        default:
            break;
        }

        pc++;
    }
}

static int test_count_cmd_type(CmdType type) {
    int count = 0;

    for (int i = 0; i < repl_state_document_count(); i++) {
        if (repl_state_document_cmds()[i].type == type)
            count++;
    }
    return count;
}

static void assert_flat_vertex3_x(const char *label, int flat_idx,
                                  float expected) {
    ASSERT_TRUE(label, flat_idx >= 0 &&
                flat_idx < repl_state_flat_program_count() &&
                repl_state_flat_program_cmds()[flat_idx].type == CMD_VERTEX3F &&
                fabsf(repl_state_flat_program_cmds()[flat_idx].args[0] -
                      expected) < 1e-6f);
}

static void run_program_feed_matrix(void) {
    reset_repl();
    ASSERT_TRUE("feed matrix predef assign: feed",
                feed_program("float n;", "n = 3;"));
    ASSERT_INT("feed matrix predef assign: doc count",
               repl_state_document_count(), 2);
    ASSERT_FLOAT("feed matrix predef assign: n", predef_val("n"), 3.0f);

    reset_repl();
    ASSERT_TRUE("feed matrix one-line for: feed",
                feed_program("float n = 3;",
                             "for(i, 0, n) glVertex3f(i, 0, 0);"));
    ASSERT_INT("feed matrix one-line for: flat count",
               repl_state_flat_count(), 3);
    assert_flat_vertex3_x("feed matrix one-line for: first x", 0, 0.0f);
    assert_flat_vertex3_x("feed matrix one-line for: second x", 1, 1.0f);
    assert_flat_vertex3_x("feed matrix one-line for: third x", 2, 2.0f);

    reset_repl();
    ASSERT_TRUE("feed matrix braced for: feed",
                feed_program("float n = 3;",
                             "for(i, 0, n) {",
                             "glVertex3f(i, 0, 0);",
                             "}"));
    ASSERT_INT("feed matrix braced for: flat count",
               repl_state_flat_count(), 3);
    assert_flat_vertex3_x("feed matrix braced for: first x", 0, 0.0f);
    assert_flat_vertex3_x("feed matrix braced for: second x", 1, 1.0f);
    assert_flat_vertex3_x("feed matrix braced for: third x", 2, 2.0f);

    reset_repl();
    ASSERT_TRUE("feed matrix false if: feed",
                feed_program("float n = 0;",
                             "if(n < 0) {",
                             "glVertex3f(1, 0, 0);",
                             "}"));
    ASSERT_INT("feed matrix false if: flat count",
               repl_state_flat_count(), 0);

    reset_repl();
    ASSERT_TRUE("feed matrix true if: feed",
                feed_program("float n = 1;",
                             "if(n > 0) {",
                             "glVertex3f(n, 0, 0);",
                             "}"));
    ASSERT_INT("feed matrix true if: flat count",
               repl_state_flat_count(), 1);
    assert_flat_vertex3_x("feed matrix true if: x", 0, 1.0f);

    reset_repl();
    ASSERT_TRUE("feed matrix else-if first true: feed",
                feed_program("float n = 2;",
                             "if(n < 0) {",
                             "glVertex3f(-1, 0, 0);",
                             "} else if(n < 1) {",
                             "glVertex3f(1, 0, 0);",
                             "} else if(n < 3) {",
                             "glVertex3f(2, 0, 0);",
                             "} else {",
                             "glVertex3f(9, 0, 0);",
                             "}"));
    ASSERT_INT("feed matrix else-if: else-if source count",
               test_count_cmd_type(CMD_ELSE_IF), 2);
    ASSERT_INT("feed matrix else-if: else source count",
               test_count_cmd_type(CMD_ELSE), 1);
    ASSERT_INT("feed matrix else-if: flat count",
               repl_state_flat_count(), 1);
    assert_flat_vertex3_x("feed matrix else-if: selected x", 0, 2.0f);

    reset_repl();
    ASSERT_TRUE("feed matrix else fallback: feed",
                feed_program("float n = 5;",
                             "if(n < 0) {",
                             "glVertex3f(-1, 0, 0);",
                             "} else if(n < 3) {",
                             "glVertex3f(2, 0, 0);",
                             "} else {",
                             "glVertex3f(9, 0, 0);",
                             "}"));
    ASSERT_INT("feed matrix else fallback: flat count",
               repl_state_flat_count(), 1);
    assert_flat_vertex3_x("feed matrix else fallback: selected x", 0, 9.0f);

    reset_repl();
    ASSERT_TRUE("feed matrix if branch order seed decl",
                editor_feed_line("float n = 1;"));
    ASSERT_TRUE("feed matrix if branch order seed if",
                editor_feed_line("if(n < 0) {"));
    ASSERT_TRUE("feed matrix if branch order seed then body",
                editor_feed_line("glVertex3f(-1, 0, 0);"));
    ASSERT_TRUE("feed matrix if branch order seed else",
                editor_feed_line("} else {"));
    ASSERT_TRUE("feed matrix if branch order seed else body",
                editor_feed_line("glVertex3f(9, 0, 0);"));
    {
        int before = repl_state_document_count();
        editor_state_edit_line_set(repl_state_document_count());
        editor_insert_mode_set(0);
        ASSERT_TRUE("feed matrix else-if after else consumed as error",
                    editor_feed_line("} else if(n > 0) {"));
        ASSERT_INT("feed matrix else-if after else doc unchanged",
                   repl_state_document_count(), before);
    }

    reset_repl();
    ASSERT_TRUE("feed matrix func call: feed",
                feed_program("func0(a) {",
                             "glVertex3f(a, a + 1, 0);",
                             "}",
                             "func0(2);"));
    ASSERT_INT("feed matrix func call: flat count",
               repl_state_flat_count(), 1);
    assert_flat_vertex3_x("feed matrix func call: x", 0, 2.0f);
    ASSERT_FLOAT("feed matrix func call: y",
                 repl_state_flat_program_cmds()[0].args[1], 3.0f);

    reset_repl();
    ASSERT_TRUE("feed matrix nested locals: feed",
                feed_program("func0(n) {",
                             "for(i, 0, n) glVertex3f(i, n, 0);",
                             "}",
                             "func0(3);"));
    ASSERT_INT("feed matrix nested locals: flat count",
               repl_state_flat_count(), 3);
    assert_flat_vertex3_x("feed matrix nested locals: first x", 0, 0.0f);
    assert_flat_vertex3_x("feed matrix nested locals: third x", 2, 2.0f);
    ASSERT_FLOAT("feed matrix nested locals: third y",
                 repl_state_flat_program_cmds()[2].args[1], 3.0f);

    reset_repl();
    ASSERT_TRUE("feed matrix scratch assign: feed",
                feed_program("A[0] = 1;",
                             "A[0] = A[0] + 2;",
                             "glVertex3f(A[0], 0, 0);"));
    ASSERT_FLOAT("feed matrix scratch assign: A[0]",
                 scratch_val("A", 0), 3.0f);
    ASSERT_FLOAT("feed matrix scratch assign: vertex x",
                 repl_state_flat_program_cmds()[2].args[0], 3.0f);
}

typedef enum {
    TEST_COMMIT_ROUTE_FEED_LINE = 0,
    TEST_COMMIT_ROUTE_SEMICOLON_APPEND,
    TEST_COMMIT_ROUTE_ENTER_APPEND,
    TEST_COMMIT_ROUTE_ENTER_INSERT,
    TEST_COMMIT_ROUTE_ENTER_OVERWRITE_PLAIN,
    TEST_COMMIT_ROUTE_NAV_AUTOCOMMIT,
} TestCommitRoute;

static const char *test_commit_route_name(TestCommitRoute route) {
    switch (route) {
    case TEST_COMMIT_ROUTE_FEED_LINE:
        return "feed_line";
    case TEST_COMMIT_ROUTE_SEMICOLON_APPEND:
        return "semicolon_append";
    case TEST_COMMIT_ROUTE_ENTER_APPEND:
        return "enter_append";
    case TEST_COMMIT_ROUTE_ENTER_INSERT:
        return "enter_insert";
    case TEST_COMMIT_ROUTE_ENTER_OVERWRITE_PLAIN:
        return "enter_overwrite_plain";
    case TEST_COMMIT_ROUTE_NAV_AUTOCOMMIT:
        return "nav_autocommit";
    }
    return "unknown";
}

static void test_set_route_input(const char *input) {
    editor_input_set_text(input);
}

static void test_seed_route_document(void) {
    reset_repl();
    ASSERT_TRUE("route matrix seed: n", editor_feed_line("float n = 3;"));
    ASSERT_TRUE("route matrix seed: color",
                editor_feed_line("glColor3f(0, 0, 1);"));
    ASSERT_TRUE("route matrix seed: vertex 0",
                editor_feed_line("glVertex3f(0, 0, 0);"));
    ASSERT_TRUE("route matrix seed: vertex 1",
                editor_feed_line("glVertex3f(1, 0, 0);"));
}

static void test_commit_input_via_route(TestCommitRoute route,
                                        const char *input) {
    switch (route) {
    case TEST_COMMIT_ROUTE_FEED_LINE:
        (void)editor_feed_line(input);
        return;
    case TEST_COMMIT_ROUTE_SEMICOLON_APPEND:
        editor_state_edit_line_set(repl_state_document_count());
        editor_insert_mode_set(0);
        test_set_route_input(input);
        editor_handle_key(';', 0, 0);
        return;
    case TEST_COMMIT_ROUTE_ENTER_APPEND:
        editor_state_edit_line_set(repl_state_document_count());
        editor_insert_mode_set(0);
        test_set_route_input(input);
        editor_handle_key('\r', 0, 0);
        return;
    case TEST_COMMIT_ROUTE_ENTER_INSERT:
        editor_state_edit_line_set(1);
        editor_insert_mode_set(1);
        test_set_route_input(input);
        editor_handle_key('\r', 0, 0);
        return;
    case TEST_COMMIT_ROUTE_ENTER_OVERWRITE_PLAIN:
        editor_state_edit_line_set(2);
        editor_insert_mode_set(0);
        test_set_route_input(input);
        editor_handle_key('\r', 0, 0);
        return;
    case TEST_COMMIT_ROUTE_NAV_AUTOCOMMIT:
        editor_state_edit_line_set(2);
        editor_insert_mode_set(0);
        test_set_route_input(input);
        editor_handle_special(GLUT_KEY_DOWN, 0, 0);
        return;
    }
}

static void run_editor_commit_route_matrix(void) {
    static const TestCommitRoute routes[] = {
        TEST_COMMIT_ROUTE_FEED_LINE,
        TEST_COMMIT_ROUTE_SEMICOLON_APPEND,
        TEST_COMMIT_ROUTE_ENTER_APPEND,
        TEST_COMMIT_ROUTE_ENTER_INSERT,
        TEST_COMMIT_ROUTE_ENTER_OVERWRITE_PLAIN,
        TEST_COMMIT_ROUTE_NAV_AUTOCOMMIT,
    };
    static const struct {
        const char *name;
        const char *input;
        CmdType expected_type;
    } cases[] = {
        { "if",   "if(n > 0) {",       CMD_IF_BEGIN },
        { "for",  "for(i, 0, n) {",    CMD_FOR_BEGIN },
        { "func", "func0(a) {",        CMD_FUNC_DEF },
    };

    int route_count = (int)(sizeof(routes) / sizeof(routes[0]));
    int case_count = (int)(sizeof(cases) / sizeof(cases[0]));

    for (int ri = 0; ri < route_count; ri++) {
        for (int ci = 0; ci < case_count; ci++) {
            char label[192];
            int before;
            int after;

            test_seed_route_document();
            before = test_count_cmd_type(cases[ci].expected_type);
            g_status[0] = '\0';

            test_commit_input_via_route(routes[ri], cases[ci].input);

            after = test_count_cmd_type(cases[ci].expected_type);
            snprintf(label, sizeof(label), "route matrix %s/%s: committed type",
                     test_commit_route_name(routes[ri]), cases[ci].name);
            ASSERT_INT(label, after, before + 1);

            snprintf(label, sizeof(label), "route matrix %s/%s: no GL parser fallthrough",
                     test_commit_route_name(routes[ri]), cases[ci].name);
            ASSERT_TRUE(label, strstr(g_status, "unexpected text after ')'") == NULL);
        }
    }
}

static void run_close_brace_route_matrix(void) {
    static const TestCommitRoute routes[] = {
        TEST_COMMIT_ROUTE_FEED_LINE,
        TEST_COMMIT_ROUTE_SEMICOLON_APPEND,
        TEST_COMMIT_ROUTE_ENTER_INSERT,
        TEST_COMMIT_ROUTE_ENTER_OVERWRITE_PLAIN,
        TEST_COMMIT_ROUTE_NAV_AUTOCOMMIT,
    };
    int route_count = (int)(sizeof(routes) / sizeof(routes[0]));

    for (int ri = 0; ri < route_count; ri++) {
        char label[192];
        int before;
        int after;

        reset_repl();
        ASSERT_TRUE("close route seed: n", editor_feed_line("float n = 3;"));
        ASSERT_TRUE("close route seed: for",
                    editor_feed_line("for(i, 0, n) {"));
        ASSERT_TRUE("close route seed: body",
                    editor_feed_line("glVertex3f(i, 0, 0);"));
        before = test_count_cmd_type(CMD_FOR_END);
        g_status[0] = '\0';

        switch (routes[ri]) {
        case TEST_COMMIT_ROUTE_FEED_LINE:
            editor_state_edit_line_set(2);
            editor_insert_mode_set(0);
            (void)editor_feed_line("}");
            break;
        case TEST_COMMIT_ROUTE_SEMICOLON_APPEND:
            editor_state_edit_line_set(2);
            editor_insert_mode_set(0);
            test_set_route_input("}");
            editor_handle_key(';', 0, 0);
            break;
        case TEST_COMMIT_ROUTE_ENTER_INSERT:
            editor_state_edit_line_set(2);
            editor_insert_mode_set(1);
            test_set_route_input("}");
            editor_handle_key('\r', 0, 0);
            break;
        case TEST_COMMIT_ROUTE_ENTER_OVERWRITE_PLAIN:
            editor_state_edit_line_set(2);
            editor_insert_mode_set(0);
            test_set_route_input("}");
            editor_handle_key('\r', 0, 0);
            break;
        case TEST_COMMIT_ROUTE_NAV_AUTOCOMMIT:
            editor_state_edit_line_set(2);
            editor_insert_mode_set(0);
            test_set_route_input("}");
            editor_handle_special(GLUT_KEY_DOWN, 0, 0);
            break;
        case TEST_COMMIT_ROUTE_ENTER_APPEND:
            break;
        }

        after = test_count_cmd_type(CMD_FOR_END);
        snprintf(label, sizeof(label), "close route %s: committed close",
                 test_commit_route_name(routes[ri]));
        ASSERT_INT(label, after, before + 1);

        snprintf(label, sizeof(label), "close route %s: no unmatched brace",
                 test_commit_route_name(routes[ri]));
        ASSERT_TRUE(label, strstr(g_status, "unmatched") == NULL);
    }
}

static void run_var_statement_route_matrix(void) {
    static const TestCommitRoute routes[] = {
        TEST_COMMIT_ROUTE_FEED_LINE,
        TEST_COMMIT_ROUTE_SEMICOLON_APPEND,
        TEST_COMMIT_ROUTE_ENTER_APPEND,
        TEST_COMMIT_ROUTE_ENTER_OVERWRITE_PLAIN,
        TEST_COMMIT_ROUTE_NAV_AUTOCOMMIT,
    };
    static const struct {
        const char *name;
        const char *input;
        CmdType expected_type;
        const char *predef_name;
        float predef_expected;
        const char *scratch_name;
        int scratch_elem;
        float scratch_expected;
    } cases[] = {
        {
            "float_decl", "float m = 4;", CMD_VAR_DECLARE,
            "m", 4.0f, NULL, -1, 0.0f
        },
        {
            "assign", "n = 4;", CMD_VAR_ASSIGN,
            "n", 4.0f, NULL, -1, 0.0f
        },
        {
            "scratch", "A[0] = 5;", CMD_SCRATCH_ASSIGN,
            NULL, 0.0f, "A", 0, 5.0f
        },
    };
    int route_count = (int)(sizeof(routes) / sizeof(routes[0]));
    int case_count = (int)(sizeof(cases) / sizeof(cases[0]));

    for (int ri = 0; ri < route_count; ri++) {
        for (int ci = 0; ci < case_count; ci++) {
            char label[192];
            int before;
            int after;

            test_seed_route_document();
            before = test_count_cmd_type(cases[ci].expected_type);
            g_status[0] = '\0';

            test_commit_input_via_route(routes[ri], cases[ci].input);

            after = test_count_cmd_type(cases[ci].expected_type);
            repl_refresh_flat_program(repl_state_document_count());
            snprintf(label, sizeof(label), "var route %s/%s: committed type",
                     test_commit_route_name(routes[ri]), cases[ci].name);
            ASSERT_INT(label, after, before + 1);

            if (cases[ci].predef_name) {
                snprintf(label, sizeof(label), "var route %s/%s: predef value",
                         test_commit_route_name(routes[ri]), cases[ci].name);
                ASSERT_FLOAT(label, predef_val(cases[ci].predef_name),
                             cases[ci].predef_expected);
            }
            if (cases[ci].scratch_name) {
                snprintf(label, sizeof(label), "var route %s/%s: scratch value",
                         test_commit_route_name(routes[ri]), cases[ci].name);
                ASSERT_FLOAT(label,
                             scratch_val(cases[ci].scratch_name,
                                         cases[ci].scratch_elem),
                             cases[ci].scratch_expected);
            }
        }
    }
}

static void run_invalid_commit_atomicity_matrix(void) {
    static const TestCommitRoute routes[] = {
        TEST_COMMIT_ROUTE_FEED_LINE,
        TEST_COMMIT_ROUTE_SEMICOLON_APPEND,
        TEST_COMMIT_ROUTE_ENTER_APPEND,
        TEST_COMMIT_ROUTE_ENTER_OVERWRITE_PLAIN,
        TEST_COMMIT_ROUTE_NAV_AUTOCOMMIT,
    };
    static const struct {
        const char *name;
        const char *input;
    } cases[] = {
        { "unknown_assign", "ghost = 1;" },
        { "undefined_call", "func9();" },
        { "unknown_if",     "if(ghost > 0) {" },
    };
    int route_count = (int)(sizeof(routes) / sizeof(routes[0]));
    int case_count = (int)(sizeof(cases) / sizeof(cases[0]));

    for (int ri = 0; ri < route_count; ri++) {
        for (int ci = 0; ci < case_count; ci++) {
            char label[192];
            int before_count;
            int before_ghost_idx;
            float before_scratch;

            test_seed_route_document();
            before_count = repl_state_document_count();
            before_ghost_idx = repl_eval_find_predef_var_idx("ghost");
            before_scratch = scratch_val("A", 0);
            g_status[0] = '\0';

            test_commit_input_via_route(routes[ri], cases[ci].input);

            snprintf(label, sizeof(label), "invalid route %s/%s: doc unchanged",
                     test_commit_route_name(routes[ri]), cases[ci].name);
            ASSERT_INT(label, repl_state_document_count(), before_count);

            snprintf(label, sizeof(label), "invalid route %s/%s: no ghost var",
                     test_commit_route_name(routes[ri]), cases[ci].name);
            ASSERT_INT(label, repl_eval_find_predef_var_idx("ghost"),
                       before_ghost_idx);

            snprintf(label, sizeof(label), "invalid route %s/%s: scratch unchanged",
                     test_commit_route_name(routes[ri]), cases[ci].name);
            ASSERT_FLOAT(label, scratch_val("A", 0), before_scratch);

            snprintf(label, sizeof(label), "invalid route %s/%s: status set",
                     test_commit_route_name(routes[ri]), cases[ci].name);
            ASSERT_TRUE(label, g_status[0] != '\0');
        }
    }
}

static void run_one_line_for_route_matrix(void) {
    static const TestCommitRoute routes[] = {
        TEST_COMMIT_ROUTE_FEED_LINE,
        TEST_COMMIT_ROUTE_SEMICOLON_APPEND,
        TEST_COMMIT_ROUTE_ENTER_APPEND,
        TEST_COMMIT_ROUTE_ENTER_INSERT,
        TEST_COMMIT_ROUTE_ENTER_OVERWRITE_PLAIN,
        TEST_COMMIT_ROUTE_NAV_AUTOCOMMIT,
    };
    int route_count = (int)(sizeof(routes) / sizeof(routes[0]));

    for (int ri = 0; ri < route_count; ri++) {
        char label[192];
        int before_begin;
        int before_body;
        int before_end;

        test_seed_route_document();
        before_begin = test_count_cmd_type(CMD_FOR_BEGIN);
        before_body = test_count_cmd_type(CMD_VERTEX3F);
        before_end = test_count_cmd_type(CMD_FOR_END);
        g_status[0] = '\0';

        test_commit_input_via_route(
            routes[ri], "for(i, 0, n) glVertex3f(i, n, 0);");

        snprintf(label, sizeof(label), "one-line for route %s: begin inserted",
                 test_commit_route_name(routes[ri]));
        ASSERT_INT(label, test_count_cmd_type(CMD_FOR_BEGIN),
                   before_begin + 1);

        snprintf(label, sizeof(label), "one-line for route %s: body inserted",
                 test_commit_route_name(routes[ri]));
        ASSERT_INT(label, test_count_cmd_type(CMD_VERTEX3F),
                   before_body + 1);

        snprintf(label, sizeof(label), "one-line for route %s: end inserted",
                 test_commit_route_name(routes[ri]));
        ASSERT_INT(label, test_count_cmd_type(CMD_FOR_END), before_end + 1);

        snprintf(label, sizeof(label), "one-line for route %s: no body parse error",
                 test_commit_route_name(routes[ri]));
        ASSERT_TRUE(label, strstr(g_status, "for-loop body") == NULL);
    }
}

static void seed_header_replace_case(CmdType type) {
    switch (type) {
    case CMD_IF_BEGIN:
        ASSERT_TRUE("header replace seed if",
                    editor_feed_line("if(n > 0) {"));
        ASSERT_TRUE("header replace seed if body",
                    editor_feed_line("glVertex3f(1, 0, 0);"));
        ASSERT_TRUE("header replace seed if close",
                    editor_feed_line("}"));
        break;
    case CMD_FOR_BEGIN:
        ASSERT_TRUE("header replace seed for",
                    editor_feed_line("for(i, 0, 3) {"));
        ASSERT_TRUE("header replace seed for body",
                    editor_feed_line("glVertex3f(i, 0, 0);"));
        ASSERT_TRUE("header replace seed for close",
                    editor_feed_line("}"));
        break;
    case CMD_FUNC_DEF:
        ASSERT_TRUE("header replace seed func",
                    editor_feed_line("func0(a) {"));
        ASSERT_TRUE("header replace seed func body",
                    editor_feed_line("glVertex3f(a, 0, 0);"));
        ASSERT_TRUE("header replace seed func close",
                    editor_feed_line("}"));
        break;
    default:
        break;
    }
}

static void run_header_replace_route_matrix(void) {
    static const TestCommitRoute routes[] = {
        TEST_COMMIT_ROUTE_FEED_LINE,
        TEST_COMMIT_ROUTE_SEMICOLON_APPEND,
        TEST_COMMIT_ROUTE_ENTER_OVERWRITE_PLAIN,
        TEST_COMMIT_ROUTE_NAV_AUTOCOMMIT,
    };
    static const struct {
        const char *name;
        const char *input;
        CmdType head_type;
        CmdType end_type;
        const char *text_needle;
    } cases[] = {
        { "if",   "if(n < 4) {",    CMD_IF_BEGIN,  CMD_IF_END,   "n < 4" },
        { "for",  "for(i, 1, 4) {", CMD_FOR_BEGIN, CMD_FOR_END,  "i, 1" },
        { "func", "func0(b) {",     CMD_FUNC_DEF,  CMD_FUNC_END, "b" },
    };
    int route_count = (int)(sizeof(routes) / sizeof(routes[0]));
    int case_count = (int)(sizeof(cases) / sizeof(cases[0]));

    for (int ri = 0; ri < route_count; ri++) {
        for (int ci = 0; ci < case_count; ci++) {
            char label[192];
            int before_count;
            int before_heads;
            int before_ends;

            reset_repl();
            ASSERT_TRUE("header replace seed n",
                        editor_feed_line("float n = 3;"));
            seed_header_replace_case(cases[ci].head_type);
            before_count = repl_state_document_count();
            before_heads = test_count_cmd_type(cases[ci].head_type);
            before_ends = test_count_cmd_type(cases[ci].end_type);
            g_status[0] = '\0';

            /* The seed includes a leading declaration, so the block head is
             * source line 1. Header replacement must update that row, not
             * insert a second block head. */
            editor_state_edit_line_set(1);
            editor_insert_mode_set(0);
            test_set_route_input(cases[ci].input);
            switch (routes[ri]) {
            case TEST_COMMIT_ROUTE_FEED_LINE:
                (void)editor_feed_line(cases[ci].input);
                break;
            case TEST_COMMIT_ROUTE_SEMICOLON_APPEND:
                editor_handle_key(';', 0, 0);
                break;
            case TEST_COMMIT_ROUTE_ENTER_OVERWRITE_PLAIN:
                editor_handle_key('\r', 0, 0);
                break;
            case TEST_COMMIT_ROUTE_NAV_AUTOCOMMIT:
                editor_handle_special(GLUT_KEY_DOWN, 0, 0);
                break;
            case TEST_COMMIT_ROUTE_ENTER_APPEND:
            case TEST_COMMIT_ROUTE_ENTER_INSERT:
                break;
            }

            snprintf(label, sizeof(label), "header replace %s/%s: doc count",
                     test_commit_route_name(routes[ri]), cases[ci].name);
            ASSERT_INT(label, repl_state_document_count(), before_count);

            snprintf(label, sizeof(label), "header replace %s/%s: head count",
                     test_commit_route_name(routes[ri]), cases[ci].name);
            ASSERT_INT(label, test_count_cmd_type(cases[ci].head_type),
                       before_heads);

            snprintf(label, sizeof(label), "header replace %s/%s: end count",
                     test_commit_route_name(routes[ri]), cases[ci].name);
            ASSERT_INT(label, test_count_cmd_type(cases[ci].end_type),
                       before_ends);

            snprintf(label, sizeof(label), "header replace %s/%s: text updated",
                     test_commit_route_name(routes[ri]), cases[ci].name);
            ASSERT_TRUE(label,
                        strstr(editor_buffer_line(1) ? editor_buffer_line(1) : "",
                               cases[ci].text_needle) != NULL);
        }
    }
}

/* Document rows carry their scope indent; the assertions here are about the
 * text after it. */
static const char *skip_indent(const char *line) {
    if (!line) return "";
    while (*line == ' ' || *line == '\t') line++;
    return line;
}

/* Read one scratch cell, or a sentinel the assertions can't mistake for a
 * legitimate value if the read itself fails. */
static float scratch_cell(int array_idx, int elem_idx) {
    float v = -12345.0f;
    repl_eval_scratch_get(array_idx, elem_idx, &v);
    return v;
}

/* Count the flat CMD_SCRATCH_ASSIGN rows writing `array_idx`, and record
 * the value each cell ended at. */
static int flat_scratch_writes(int array_idx, float cells[REPL_SCRATCH_ARRAY_LEN]) {
    FlatProgramView prog = repl_state_flat_program_view();
    int flat_count = repl_state_flat_program_count();
    int writes = 0;

    for (int i = 0; i < flat_count; i++) {
        int elem;
        if (prog.cmds[i].type != CMD_SCRATCH_ASSIGN ||
            (int)prog.cmds[i].args[0] != array_idx)
            continue;
        elem = (int)prog.cmds[i].args[1];
        if (elem >= 0 && elem < REPL_SCRATCH_ARRAY_LEN && cells)
            cells[elem] = prog.cmds[i].args[2];
        writes++;
    }
    return writes;
}

/* `A[base] = {e0, ..., eN-1}` - the scratch block assignment. */
static void run_scratch_block_matrix(void) {
    /* --- Shape of the committed row ---------------------------------- */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("A[4] = {1, 2, 3, 4};");
    ASSERT_INT("block cmd count", repl_state_document_count(), 1);
    ASSERT_TRUE("block type",
                repl_state_document_cmds()[0].type == CMD_SCRATCH_BLOCK_ASSIGN);
    {
        const GLCmd *c = &repl_state_document_cmds()[0];
        ASSERT_INT("block array idx", (int)c->args[0], 0);
        ASSERT_INT("block base idx", (int)c->args[1], 4);
        ASSERT_INT("block cell count", (int)c->args[2], 4);
        ASSERT_INT("block num_args", c->num_args, 3);
        ASSERT_TRUE("block payload cell 0",
                    fabsf(c->payload.scratch_block.v[0] - 1.0f) < 1e-6f);
        ASSERT_TRUE("block payload cell 3",
                    fabsf(c->payload.scratch_block.v[3] - 4.0f) < 1e-6f);
        ASSERT_TRUE("constant block has no vars", c->has_vars == 0);
    }
    /* The window is written, and only the window. */
    repl_refresh_flat_program(repl_state_document_count());
    ASSERT_TRUE("block wrote cell 4", fabsf(scratch_cell(0, 4) - 1.0f) < 1e-6f);
    ASSERT_TRUE("block wrote cell 7", fabsf(scratch_cell(0, 7) - 4.0f) < 1e-6f);
    ASSERT_TRUE("block left cell 3 alone", fabsf(scratch_cell(0, 3)) < 1e-6f);
    ASSERT_TRUE("block left cell 8 alone", fabsf(scratch_cell(0, 8)) < 1e-6f);
    /* Canonical text keeps the brace form. */
    ASSERT_TRUE("block canonical text",
                strstr(editor_buffer_line(0) ? editor_buffer_line(0) : "",
                       "A[4] = {1, 2, 3, 4};") != NULL);

    /* Separators are normalised to ", " so the committed row is exactly what
     * a save/load round trip gives back (import rebuilds the list that way).
     * The cell expressions themselves are left as typed. */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("A[0] = {1,2,   3 , 4};");
    ASSERT_TRUE("block separators normalised",
                strcmp(skip_indent(editor_buffer_line(0)),
                       "A[0] = {1, 2, 3, 4};") == 0);
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("A[0] = {max(n, 1), n * 2};");
    ASSERT_TRUE("cell expressions kept as typed",
                strcmp(skip_indent(editor_buffer_line(0)),
                       "A[0] = {max(n, 1), n * 2};") == 0);

    /* --- The subscript is required ----------------------------------- */
    /* `B = {7, 8}` would be the only assignable bare array name in the
     * language, and export cannot preserve it. */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("B = {7, 8};");
    ASSERT_INT("bare array name rejected", repl_state_document_count(), 0);
    editor_feed_line("B[0] = {7, 8};");
    ASSERT_TRUE("subscripted block type",
                repl_state_document_cmds()[0].type == CMD_SCRATCH_BLOCK_ASSIGN);
    ASSERT_INT("block array idx",
               (int)repl_state_document_cmds()[0].args[0], 1);
    ASSERT_INT("block base idx",
               (int)repl_state_document_cmds()[0].args[1], 0);
    repl_refresh_flat_program(repl_state_document_count());
    ASSERT_TRUE("block wrote B[0]", fabsf(scratch_cell(1, 0) - 7.0f) < 1e-6f);
    ASSERT_TRUE("block wrote B[1]", fabsf(scratch_cell(1, 1) - 8.0f) < 1e-6f);

    /* A whole array in one row is the intended top end. */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("C[0] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};");
    ASSERT_TRUE("full-array block type",
                repl_state_document_cmds()[0].type == CMD_SCRATCH_BLOCK_ASSIGN);
    ASSERT_INT("full-array block count",
               (int)repl_state_document_cmds()[0].args[2],
               REPL_SCRATCH_ARRAY_LEN);
    repl_refresh_flat_program(repl_state_document_count());
    ASSERT_TRUE("full-array last cell",
                fabsf(scratch_cell(2, 15) - 15.0f) < 1e-6f);

    /* --- Rejections -------------------------------------------------- */
    {
        static const struct {
            const char *label;
            const char *input;
        } bad[] = {
            { "not a scratch array",   "n[0] = {1, 2};" },
            { "single-cell list",      "A[3] = {5};" },
            /* Expands to ~440 chars of C, past what import will read back. */
            { "exports past the line limit",
              "A[0] = {TAU, TAU, TAU, TAU, TAU, TAU, TAU, TAU, TAU, TAU, "
              "TAU, TAU, TAU, TAU, TAU, TAU};" },
            { "past the array end",    "A[14] = {1, 2, 3};" },
            { "base past the array",   "A[16] = {1};" },
            { "too many values",
              "A[0] = {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};" },
            { "empty cell",            "A[0] = {1, , 3};" },
            { "trailing comma",        "A[0] = {1, 2,};" },
            { "unclosed brace",        "A[0] = {1, 2;" },
            { "text after brace",      "A[0] = {1, 2} 3;" },
            { "nested brace",          "A[0] = {1, {2}};" },
        };
        for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
            char label[128];
            glr_ctrl_reset_all(); declare_test_vars();
            editor_feed_line(bad[i].input);
            snprintf(label, sizeof(label), "rejected: %s", bad[i].label);
            ASSERT_INT(label, repl_state_document_count(), 0);
        }
    }

    /* A computed base is rejected for the block form specifically - the
     * same subscript is fine one cell at a time. */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("for(i, 0, 2) {");
    editor_feed_line("A[i] = {1, 2};");
    ASSERT_INT("computed base rejected", repl_state_document_count(), 2);
    editor_feed_line("A[i] = 1;");
    ASSERT_INT("computed base fine for one cell", repl_state_document_count(), 3);

    /* --- Cells are expressions, and they animate --------------------- */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("A[2] = {n * 2, n + 1};");
    ASSERT_TRUE("expression block type",
                repl_state_document_cmds()[0].type == CMD_SCRATCH_BLOCK_ASSIGN);
    ASSERT_TRUE("expression block has vars",
                repl_state_document_cmds()[0].has_vars == 1);

    /* --- Flatten expands to one CMD_SCRATCH_ASSIGN per cell ---------- */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("A[4] = {10, 11, 12, 13};");
    repl_flatten_commands(editor_state_edit_line());
    {
        float cells[REPL_SCRATCH_ARRAY_LEN];
        int writes;
        for (int i = 0; i < REPL_SCRATCH_ARRAY_LEN; i++)
            cells[i] = -1.0f;
        writes = flat_scratch_writes(0, cells);
        ASSERT_INT("block flattens to one write per cell", writes, 4);
        ASSERT_TRUE("flat cell 4", fabsf(cells[4] - 10.0f) < 1e-6f);
        ASSERT_TRUE("flat cell 5", fabsf(cells[5] - 11.0f) < 1e-6f);
        ASSERT_TRUE("flat cell 6", fabsf(cells[6] - 12.0f) < 1e-6f);
        ASSERT_TRUE("flat cell 7", fabsf(cells[7] - 13.0f) < 1e-6f);
    }
    /* CMD_SCRATCH_BLOCK_ASSIGN is source-only: nothing downstream of
     * flatten should ever see one. */
    {
        FlatProgramView prog = repl_state_flat_program_view();
        int flat_count = repl_state_flat_program_count();
        int leaked = 0;
        for (int i = 0; i < flat_count; i++)
            if (prog.cmds[i].type == CMD_SCRATCH_BLOCK_ASSIGN)
                leaked++;
        ASSERT_INT("block type never reaches the flat program", leaked, 0);
    }

    /* Each cell re-evaluates against its own expression, per frame - the
     * bug a shared expression ordinal would produce is cell 0's value
     * written into all of them, so the cells here are deliberately
     * distinct functions of t. */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("A[0] = {t, t * 2, t * 3, t * 4};");
    {
        int t_idx = predef_idx("t");
        float cells[REPL_SCRATCH_ARRAY_LEN];
        ASSERT_TRUE("t predef exists for block anim", t_idx >= 0);
        g_predef_vars_mut[t_idx].value = 5.0f;
        repl_flatten_commands(editor_state_edit_line());
        for (int i = 0; i < REPL_SCRATCH_ARRAY_LEN; i++)
            cells[i] = -1.0f;
        flat_scratch_writes(0, cells);
        ASSERT_TRUE("animated cell 0", fabsf(cells[0] - 5.0f) < 1e-6f);
        ASSERT_TRUE("animated cell 1", fabsf(cells[1] - 10.0f) < 1e-6f);
        ASSERT_TRUE("animated cell 2", fabsf(cells[2] - 15.0f) < 1e-6f);
        ASSERT_TRUE("animated cell 3", fabsf(cells[3] - 20.0f) < 1e-6f);

        /* Second frame: the warm expression-cache path, which is where a
         * per-cell ordinal mix-up would show up if the first pass got its
         * values from the text path. */
        g_predef_vars_mut[t_idx].value = 7.0f;
        repl_flatten_commands(editor_state_edit_line());
        for (int i = 0; i < REPL_SCRATCH_ARRAY_LEN; i++)
            cells[i] = -1.0f;
        flat_scratch_writes(0, cells);
        ASSERT_TRUE("warm cell 0", fabsf(cells[0] - 7.0f) < 1e-6f);
        ASSERT_TRUE("warm cell 1", fabsf(cells[1] - 14.0f) < 1e-6f);
        ASSERT_TRUE("warm cell 2", fabsf(cells[2] - 21.0f) < 1e-6f);
        ASSERT_TRUE("warm cell 3", fabsf(cells[3] - 28.0f) < 1e-6f);
    }

    /* A block does not cost the program its value-only rebake: each flat
     * cell carries the SCRATCH_RHS ordinal it re-evaluates from. */
    ASSERT_TRUE("var-bearing block keeps rebake",
                repl_state_flat_program_rebake_ok() != 0);

    /* And the rebake route itself must produce per-cell values, not cell
     * 0's value written into every cell. This is the whole reason
     * payload.scratch.block_ordinal exists, so drive the production
     * full-vs-rebake boundary rather than repl_flatten_commands(). */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("A[0] = {t, t * 2, t * 3, t * 4};");
    {
        int t_idx = predef_idx("t");
        ReplExprDepMask t_bit;
        ReplFlatRefreshKind kind;
        float cells[REPL_SCRATCH_ARRAY_LEN];

        ASSERT_TRUE("t predef exists for block rebake", t_idx >= 0);
        t_bit = (ReplExprDepMask)1u << t_idx;

        g_predef_vars_mut[t_idx].value = 2.0f;
        repl_flatten_commands(editor_state_edit_line());
        repl_state_flat_program_clear_dirty();

        /* t must be a value-only dep of this row, so the tick rebakes. */
        ASSERT_TRUE("t is not structural for a block row",
                    (repl_state_flat_program_structural_dep_mask() & t_bit) == 0);

        g_predef_vars_mut[t_idx].value = 3.0f;
        kind = repl_refresh_flat_program_for_deps(editor_state_edit_line(),
                                                  t_bit);
        ASSERT_TRUE("block row takes the rebake route",
                    kind == REPL_FLAT_REFRESH_REBAKE);

        for (int i = 0; i < REPL_SCRATCH_ARRAY_LEN; i++)
            cells[i] = -1.0f;
        flat_scratch_writes(0, cells);
        ASSERT_TRUE("rebaked cell 0", fabsf(cells[0] - 3.0f) < 1e-6f);
        ASSERT_TRUE("rebaked cell 1", fabsf(cells[1] - 6.0f) < 1e-6f);
        ASSERT_TRUE("rebaked cell 2", fabsf(cells[2] - 9.0f) < 1e-6f);
        ASSERT_TRUE("rebaked cell 3", fabsf(cells[3] - 12.0f) < 1e-6f);
        /* The live scratch table is threaded too, so a later
         * glMultMatrixf(A) in the same program sees the new cells. */
        ASSERT_TRUE("rebake threaded the live scratch table",
                    fabsf(scratch_cell(0, 3) - 12.0f) < 1e-6f);
    }

    /* --- Replay annotation, both expansion modes --------------------- */
    /* A block row resolves to N flat rows but the annotation paths pick
     * one - the first. Annotating from it would label the whole row with
     * cell 0's value and say nothing about the other N-1, so both modes
     * must leave the row bare. The scalar row after it proves the
     * suppression is about the form, not about scratch rows. */
    glr_ctrl_reset_all(); declare_test_vars();
    {
        char display[MAX_INPUT_LEN];

        editor_feed_line("A[0] = {n, n * 2, n * 3, n * 4};");
        editor_feed_line("A[8] = n + 1;");
        repl_flatten_commands(editor_state_edit_line());
        replay_start();
        replay_state = REPLAY_PAUSED;
        replay_pc = repl_state_flat_program_count();

        for (int mode = 0; mode < 2; mode++) {
            replay_state_mut()->expand_args = mode == 0
                ? REPLAY_EXPAND_EXPANDED : REPLAY_EXPAND_VERBOSE;

            replay_src_line = 0;
            ASSERT_TRUE("block replay display text",
                        replay_code_panel_get_command_display_text(
                            source_document_view(), 0, display, sizeof(display)));
            ASSERT_STR(mode == 0
                           ? "expanded leaves a block row unannotated"
                           : "verbose leaves a block row unannotated",
                       skip_indent(display), "A[0] = {n, n * 2, n * 3, n * 4};");

            /* No virtual rows for it either (Verbose's own channel). */
            {
                ReplReplayAnnotationOutput ann;
                replay_annotations_prepare(source_document_view(), &ann);
                ASSERT_INT(mode == 0
                               ? "expanded emits no block virtual rows"
                               : "verbose emits no block virtual rows",
                           ann.count, 0);
            }

            /* The scalar scratch row beside it still expands. */
            replay_src_line = 1;
            ASSERT_TRUE("scalar replay display text",
                        replay_code_panel_get_command_display_text(
                            source_document_view(), 1, display, sizeof(display)));
            ASSERT_TRUE(mode == 0
                            ? "expanded still annotates a scalar scratch row"
                            : "verbose still annotates a scalar scratch row",
                        strstr(display, "//") != NULL);
        }
        replay_state_mut()->expand_args = REPLAY_EXPAND_DEFAULT;
        replay_state = REPLAY_OFF;
    }

    /* A scalar row keeps re-evaluating its own index under the rebake -
     * the from_block flag must not blur the two forms. */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("for(i, 0, 4) {");
    editor_feed_line("A[i] = i + t;");
    editor_feed_line("}");
    {
        int t_idx = predef_idx("t");
        ReplExprDepMask t_bit = (ReplExprDepMask)1u << t_idx;
        float cells[REPL_SCRATCH_ARRAY_LEN];

        g_predef_vars_mut[t_idx].value = 0.0f;
        repl_flatten_commands(editor_state_edit_line());
        repl_state_flat_program_clear_dirty();

        g_predef_vars_mut[t_idx].value = 10.0f;
        repl_refresh_flat_program_for_deps(editor_state_edit_line(), t_bit);

        for (int i = 0; i < REPL_SCRATCH_ARRAY_LEN; i++)
            cells[i] = -1.0f;
        flat_scratch_writes(0, cells);
        ASSERT_TRUE("scalar rebake cell 0", fabsf(cells[0] - 10.0f) < 1e-6f);
        ASSERT_TRUE("scalar rebake cell 3", fabsf(cells[3] - 13.0f) < 1e-6f);
    }
}

int main(void) {
    repl_eval_init_predef_vars();

    run_program_feed_matrix();
    run_editor_commit_route_matrix();
    run_close_brace_route_matrix();
    run_var_statement_route_matrix();
    run_invalid_commit_atomicity_matrix();
    run_one_line_for_route_matrix();
    run_header_replace_route_matrix();
    run_scratch_block_matrix();

    glr_ctrl_reset_all(); declare_test_vars();
    {
        int t_idx = predef_idx("t");
        ASSERT_TRUE("t predef exists", t_idx >= 0);
        if (t_idx >= 0) {
            g_predef_vars_mut[t_idx].value = 3.0f;
            g_t_playing = 1;
            repl_advance_time(0.25f);
            ASSERT_TRUE("t advances from current value",
                        fabsf(g_predef_vars[t_idx].value - 3.25f) < 1e-6f);
            g_t_playing = 0;
            repl_advance_time(0.50f);
            ASSERT_TRUE("paused t does not advance",
                        fabsf(g_predef_vars[t_idx].value - 3.25f) < 1e-6f);
            repl_reset_time_to_zero();
            ASSERT_TRUE("reset time sets t to zero",
                        fabsf(g_predef_vars[t_idx].value) < 1e-6f);
        }
    }

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("z = -0.55;");
    ASSERT_TRUE("var assign cmd count", repl_state_document_count() == 1);
    ASSERT_TRUE("var assign type", repl_state_document_cmds()[0].type == CMD_VAR_ASSIGN);
    repl_refresh_flat_program(repl_state_document_count());
    {
        int z_idx = -1;
        for (int i = 0; i < g_num_predef_vars; i++) {
            if (strcmp(g_predef_vars[i].name, "z") == 0) {
                z_idx = i;
                break;
            }
        }
        ASSERT_TRUE("z predef exists", z_idx >= 0);
        if (z_idx >= 0)
            ASSERT_TRUE("z updated", fabsf(g_predef_vars[z_idx].value - (-0.55f)) < 1e-6f);
    }

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("A[0] = 1;");
    ASSERT_TRUE("scratch assign cmd count", repl_state_document_count() == 1);
    ASSERT_TRUE("scratch assign type",
                repl_state_document_cmds()[0].type == CMD_SCRATCH_ASSIGN);
    ASSERT_TRUE("scratch assign normalized text",
              strstr(editor_buffer_line(0) ? editor_buffer_line(0) : "",
                  "A[0] = 1;") != NULL);
    {
        float scratch = -1.0f;
        repl_refresh_flat_program(repl_state_document_count());
        ASSERT_TRUE("scratch assign applied live",
                    repl_eval_scratch_get(0, 0, &scratch) && fabsf(scratch - 1.0f) < 1e-6f);
        ASSERT_TRUE("scratch assign cached array idx",
                    fabsf(repl_state_document_cmds()[0].args[0]) < 1e-6f);
        ASSERT_TRUE("scratch assign cached elem idx",
                    fabsf(repl_state_document_cmds()[0].args[1]) < 1e-6f);
        ASSERT_TRUE("scratch assign cached value",
                    fabsf(repl_state_document_cmds()[0].args[2] - 1.0f) < 1e-6f);
    }

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("for(i, 0, 2) {");
    editor_feed_line("A[i] = A[i] + 1;");
    editor_feed_line("}");
    ASSERT_TRUE("scratch assign in loop cmd count", repl_state_document_count() == 3);
    ASSERT_TRUE("scratch assign in loop type",
                repl_state_document_cmds()[1].type == CMD_SCRATCH_ASSIGN);
    ASSERT_TRUE("scratch assign in loop has vars",
                repl_state_document_cmds()[1].has_vars == 1);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("A[0] = 1;");
    editor_feed_line("func0(depth) {");
    editor_feed_line("if(depth > 0) {");
    editor_feed_line("func0(depth - 1);");
    editor_feed_line("A[depth] = A[depth - 1] + 1;");
    editor_feed_line("}");
    editor_feed_line("}");
    editor_feed_line("func0(3);");
    repl_flatten_commands(editor_state_edit_line());
    repl_execute_commands();
    {
        float scratch = 0.0f;
        ASSERT_TRUE("recursive scratch A[1]",
                    repl_eval_scratch_get(0, 1, &scratch) && fabsf(scratch - 2.0f) < 1e-6f);
        ASSERT_TRUE("recursive scratch A[2]",
                    repl_eval_scratch_get(0, 2, &scratch) && fabsf(scratch - 3.0f) < 1e-6f);
        ASSERT_TRUE("recursive scratch A[3]",
                    repl_eval_scratch_get(0, 3, &scratch) && fabsf(scratch - 4.0f) < 1e-6f);
    }

    /* Var-decl-overwrite cascade: replacing a CMD_VAR_DECLARE with an
     * assign must reject when one of the dropped names is referenced by
     * another line. The diagnostic comes through the compile-error path
     * (commit 43 absorbed the cascade into repl_compile_var_assign), so
     * apply never runs and the document is unchanged. */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("float foo;");
    editor_feed_line("y = foo;");
    ASSERT_TRUE("cascade fixture cmd count", repl_state_document_count() == 2);
    ASSERT_TRUE("cascade fixture line 0 is decl",
                repl_state_document_cmds()[0].type == CMD_VAR_DECLARE);
    ASSERT_TRUE("cascade fixture line 1 is assign",
                repl_state_document_cmds()[1].type == CMD_VAR_ASSIGN);
    {
        editor_state_edit_line_set(0);
        editor_insert_mode_set(0);
        EditorInputState *inp = editor_state_input_mut();
        strcpy(inp->input, "foo = 5");
        inp->input_len = (int)strlen(inp->input);
        editor_cursor_pos_set(inp->input_len);
        g_status[0] = '\0';
        int consumed = editor_try_commit_assign_variable();
        ASSERT_TRUE("cascade in-use rejection consumed", consumed == 1);
        ASSERT_TRUE("cascade in-use status names variable",
                    strstr(g_status, "foo") != NULL &&
                    strstr(g_status, "in use") != NULL);
        ASSERT_TRUE("cascade in-use leaves doc unchanged",
                    repl_state_document_count() == 2 &&
                    repl_state_document_cmds()[0].type == CMD_VAR_DECLARE);
        ASSERT_TRUE("cascade in-use leaves foo declared",
                    repl_eval_find_predef_var_idx("foo") >= 0);
    }

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("for(i, 0, 3) {");
    editor_feed_line("glVertex3f(i, 0, 0);");
    editor_feed_line("}");
    ASSERT_TRUE("for block cmd count", repl_state_document_count() == 3);
    ASSERT_TRUE("for begin", repl_state_document_cmds()[0].type == CMD_FOR_BEGIN);
    ASSERT_TRUE("for body", repl_state_document_cmds()[1].type == CMD_VERTEX3F);
    ASSERT_TRUE("for end", repl_state_document_cmds()[2].type == CMD_FOR_END);
    ASSERT_TRUE("for body keeps i", strstr(editor_buffer_line(1) ? editor_buffer_line(1) : "", "i") != NULL);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glBegin(GL_POINTS);");
    editor_feed_line("glEnd();");
    editor_navigate_to_line(1);
    editor_cursor_pos_set(0);
    editor_handle_key('\r', 0, 0);
    /* Enter at column 0 inserts a real, persistent blank line ABOVE the
     * current line and keeps the cursor on the original content (it
     * follows the text down one row) - standard "newline before cursor"
     * semantics, not a transient empty insert row that vanishes on a
     * same-index click. */
    ASSERT_TRUE("enter at line start inserts blank above (count)", repl_state_document_count() == 3);
    ASSERT_TRUE("enter at line start: blank above is empty", repl_state_document_cmds()[1].type == CMD_EMPTY);
    ASSERT_TRUE("enter at line start: content shifts down", repl_state_document_cmds()[2].type == CMD_END);
    ASSERT_TRUE("enter at line start: cursor follows content down", editor_state_edit_line() == 2);
    ASSERT_TRUE("enter at line start: not insert mode", editor_insert_mode() == 0);
    ASSERT_TRUE("enter at line start: cursor at column 0", editor_cursor_pos() == 0);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glBegin(GL_POINTS);");
    editor_feed_line("glEnd();");
    editor_navigate_to_line(0);
    editor_cursor_pos_set(editor_input_len());
    editor_handle_key('\r', 0, 0);
    ASSERT_TRUE("enter away from line start still inserts after", editor_insert_mode() == 1 && editor_state_edit_line() == 1);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glBegin(GL_POINTS);");
    editor_feed_line("glColor3f(1, 0, 0);");
    editor_feed_line("glEnd();");
    /* J2.2: code-panel mouse press / drag dispatch through the
     * controller's UiHit router. Press resolves the click via
     * ui_panels_hit_test and dispatches via
     * glr_ctrl_router_handle_code_panel_hit; subsequent motion
     * calls glr_ctrl_router_handle_code_panel_drag with the new
     * coords. */
    {
        UiHit hit = code_panel_hit_test_current_snapshot(
            CODE_MARGIN_X + 1,
            code_panel_mouse_y_for_cmd(0),
            g_num_predef_vars);
        glr_ctrl_router_handle_code_panel_hit(hit, CODE_MARGIN_X + 1,
                                                 code_panel_mouse_y_for_cmd(0));
    }
    ASSERT_TRUE("mouse press selects current line for edit", editor_state_edit_line() == 0);
    ASSERT_TRUE("mouse press starts with no selection", !editor_clipboard_sel_active());
    glr_ctrl_router_handle_code_panel_drag(CODE_MARGIN_X + 1,
                                              code_panel_mouse_y_for_cmd(2));
    ASSERT_TRUE("mouse drag activates selection", editor_clipboard_sel_active());
    ASSERT_TRUE("mouse drag selection low", editor_clipboard_sel_lo() == 0);
    ASSERT_TRUE("mouse drag selection high", editor_clipboard_sel_hi() == 2);
    ASSERT_TRUE("mouse drag navigates to drag end", editor_state_edit_line() == 2);
    glr_ctrl_router_reset_code_panel_drag();
    editor_handle_key(8, 0, 0);
    ASSERT_TRUE("backspace deletes selected lines", repl_state_document_count() == 0);
    ASSERT_TRUE("backspace clears selection after delete", !editor_clipboard_sel_active());
    ASSERT_TRUE("backspace keeps edit line at start after delete", editor_state_edit_line() == 0);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glBegin(GL_POINTS);");
    editor_feed_line("glEnd();");
    editor_navigate_to_line(0);
    {
        int linenum_w = 4 * FONT_W;
        int idx_col_w = 6 * FONT_W;
        int text_x = CODE_MARGIN_X + linenum_w + FONT_W + idx_col_w;
        int mx = text_x + 1;
        int my = code_panel_mouse_y_for_cmd(repl_state_document_count());
        UiHit hit = code_panel_hit_test_current_snapshot(mx, my,
                                 g_num_predef_vars);
        ASSERT_TRUE("trailing blank row hit kind", hit.kind == UI_HIT_CODE_TEXT);
        ASSERT_TRUE("trailing blank row targets document end",
                    hit.line_idx == repl_state_document_count());
        glr_ctrl_router_handle_code_panel_hit(hit, mx, my);
        ASSERT_TRUE("clicking trailing blank row navigates to document end",
                    editor_state_edit_line() == repl_state_document_count());
    }

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("if(x > 0) {");
    editor_feed_line("glColor3f(1, 0, 0);");
    editor_feed_line("}");
    {
        int linenum_w = 4 * FONT_W;
        int idx_col_w = 6 * FONT_W;
        int text_x = CODE_MARGIN_X + linenum_w + FONT_W + idx_col_w;
        int indent = test_leading_ws_chars(editor_buffer_line(1) ? editor_buffer_line(1) : "");
        int mx = text_x + indent * FONT_W + 1;
        int my = code_panel_mouse_y_for_cmd(1);
        UiHit hit = code_panel_hit_test_current_snapshot(mx, my,
                                 g_num_predef_vars);
        glr_ctrl_router_handle_code_panel_hit(hit, mx, my);
        ASSERT_TRUE("clicking indented active line keeps cursor at first char",
                    editor_cursor_pos() == 0);
        ASSERT_TRUE("clicking indented active line selects correct line",
                    editor_state_edit_line() == 1);
    }

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glBegin(GL_POINTS);");
    editor_navigate_to_line(0);
    editor_cursor_pos_set(4);
    editor_handle_key(1, 0, 0);
    ASSERT_TRUE("ctrl-a moves to line start", editor_cursor_pos() == 0);
    editor_handle_key(5, 0, 0);
    ASSERT_TRUE("ctrl-e moves to line end", editor_cursor_pos() == editor_input_len());
    {
        int before = glr_state_presentation().code_panel_layout;
        glr_ctrl_router_handle_cfg_shortcut_key(2);
        ASSERT_TRUE("ctrl-b toggles code panel layout", glr_state_presentation().code_panel_layout != before);
    }

    glr_ctrl_reset_all(); declare_test_vars();
    {
        const char *prefix = "glVer";
        for (int i = 0; prefix[i]; i++)
            editor_handle_key((unsigned char)prefix[i], 0, 0);
    }
    ASSERT_TRUE("autocomplete popup shows signature text",
                strcmp(g_ac_matches[0], "glVertex2f(x, y)") == 0);
    ASSERT_TRUE("autocomplete ghost inserts callable suffix",
                strcmp(g_ac_ghost, "tex2f(") == 0);
    ASSERT_TRUE("autocomplete hint shows parameter names",
                strcmp(g_ac_hint, "x, y)") == 0);
    editor_handle_key('\t', 0, 0);
    ASSERT_TRUE("tab inserts function call prefix only",
                strcmp(editor_state_input().input, "glVertex2f(") == 0);
    ASSERT_TRUE("function call hint starts at first parameter",
                strcmp(g_ac_hint, "x, y)") == 0);
    editor_handle_key('1', 0, 0);
    ASSERT_TRUE("function call hint advances after first arg text",
                strcmp(g_ac_hint, ", y)") == 0);
    editor_handle_key(',', 0, 0);
    editor_handle_key(' ', 0, 0);
    ASSERT_TRUE("function call hint shows second parameter at comma",
                strcmp(g_ac_hint, "y)") == 0);
    editor_handle_key('2', 0, 0);
    ASSERT_TRUE("function call hint ends with closing paren",
                strcmp(g_ac_hint, ")") == 0);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("func0(radius, yoff) {");
    editor_feed_line("}");
    {
        const char *call = "func0(";
        for (int i = 0; call[i]; i++)
            editor_handle_key((unsigned char)call[i], 0, 0);
    }
    ASSERT_TRUE("user function hint uses declared parameter names",
                strcmp(g_ac_hint, "radius, yoff)") == 0);
    ASSERT_TRUE("user function hint suppresses stale no-arg ghost",
                g_ac_ghost[0] == '\0');

    /* Top-level if-blocks are now resolved at flatten time: the
     * IF_BEGIN/IF_END markers are compiled away, and the body is
     * included iff the condition evaluates non-zero. With x == 0
     * (declare_test_vars only declares, doesn't init) the cond is
     * false and the body is skipped entirely. */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("if(x > 0) {");
    editor_feed_line("glColor3f(1, 0, 0);");
    editor_feed_line("}");
    ASSERT_TRUE("if block cmd count", repl_state_document_count() == 3);
    ASSERT_TRUE("if begin", repl_state_document_cmds()[0].type == CMD_IF_BEGIN);
    ASSERT_TRUE("if body", repl_state_document_cmds()[1].type == CMD_COLOR3F);
    ASSERT_TRUE("if end", repl_state_document_cmds()[2].type == CMD_IF_END);
    repl_flatten_commands(editor_state_edit_line());
    ASSERT_TRUE("top-level if (false cond) compiled away",
                repl_state_flat_program_count() == 0);

    /* When the cond is true at flatten time, the body lands in the
     * flat array without IF_BEGIN/IF_END markers. */
    {
        char err[128];
        glr_ctrl_reset_all();
        repl_eval_declare_predef_var("xx", err, sizeof(err));
        int xx_idx = repl_eval_find_predef_var_idx("xx");
        repl_state_variables_mut()->predef_vars[xx_idx].value = 1.0f;
        editor_feed_line("if(xx > 0) {");
        editor_feed_line("glColor3f(1, 0, 0);");
        editor_feed_line("}");
        repl_flatten_commands(editor_state_edit_line());
        ASSERT_TRUE("top-level if (true cond) body in flat",
                    repl_state_flat_program_count() == 1);
        ASSERT_TRUE("top-level if (true cond) body type",
                    repl_state_flat_program_cmds()[0].type == CMD_COLOR3F);
    }

    /* `if(0) { ... }` is the documented way to disable a block, and it is
     * now the ONLY one - `goto`-over-a-region is gone. Pin the literal
     * form (the cases above use a variable condition) both at top level
     * and inside a glBegin/glEnd, where the disabled rows sit between
     * commands that must still flatten normally. */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("if(0) {");
    editor_feed_line("glColor3f(1, 0, 0);");
    editor_feed_line("glVertex3f(1, 2, 3);");
    editor_feed_line("}");
    repl_flatten_commands(editor_state_edit_line());
    ASSERT_TRUE("if(0) at top level emits no flat commands",
                repl_state_flat_program_count() == 0);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glBegin(GL_TRIANGLES);");
    editor_feed_line("glVertex3f(0, 0, 0);");
    editor_feed_line("if(0) {");
    editor_feed_line("glVertex3f(1, 1, 1);");
    editor_feed_line("}");
    editor_feed_line("glVertex3f(2, 2, 2);");
    editor_feed_line("glEnd();");
    repl_flatten_commands(editor_state_edit_line());
    ASSERT_TRUE("if(0) inside glBegin drops only its own body",
                repl_state_flat_program_count() == 4);
    ASSERT_TRUE("if(0) inside glBegin keeps the begin",
                repl_state_flat_program_cmds()[0].type == CMD_BEGIN);
    ASSERT_TRUE("if(0) inside glBegin keeps the vertex above it",
                repl_state_flat_program_cmds()[1].type == CMD_VERTEX3F &&
                fabsf(repl_state_flat_program_cmds()[1].args[0]) < 1e-6f);
    ASSERT_TRUE("if(0) inside glBegin keeps the vertex below it",
                repl_state_flat_program_cmds()[2].type == CMD_VERTEX3F &&
                fabsf(repl_state_flat_program_cmds()[2].args[0] - 2.0f) < 1e-6f);
    ASSERT_TRUE("if(0) inside glBegin keeps the end",
                repl_state_flat_program_cmds()[3].type == CMD_END);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("func0 {");
    editor_feed_line("glVertex3f(1, 2, 3);");
    editor_feed_line("}");
    editor_feed_line("func0()");
    ASSERT_TRUE("func cmd count", repl_state_document_count() == 4);
    ASSERT_TRUE("func def", repl_state_document_cmds()[0].type == CMD_FUNC_DEF);
    ASSERT_TRUE("func body", repl_state_document_cmds()[1].type == CMD_VERTEX3F);
    ASSERT_TRUE("func end", repl_state_document_cmds()[2].type == CMD_FUNC_END);
    ASSERT_TRUE("func call", repl_state_document_cmds()[3].type == CMD_CALL);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("func0(radius, yoff) {");
    editor_feed_line("glVertex3f(radius, yoff, 0);");
    editor_feed_line("}");
    editor_feed_line("func0(1.5, x + 2);");
    ASSERT_TRUE("param func cmd count", repl_state_document_count() == 4);
    ASSERT_TRUE("param func def", repl_state_document_cmds()[0].type == CMD_FUNC_DEF);
    ASSERT_TRUE("param func header keeps names",
                strstr(editor_buffer_line(0) ? editor_buffer_line(0) : "", "radius") != NULL &&
                strstr(editor_buffer_line(0) ? editor_buffer_line(0) : "", "yoff") != NULL);
    ASSERT_TRUE("param func body keeps radius",
                strstr(editor_buffer_line(1) ? editor_buffer_line(1) : "", "radius") != NULL);
    ASSERT_TRUE("param func body keeps yoff",
                strstr(editor_buffer_line(1) ? editor_buffer_line(1) : "", "yoff") != NULL);
    ASSERT_TRUE("param func call type", repl_state_document_cmds()[3].type == CMD_CALL);
    ASSERT_TRUE("param func call keeps expr",
                strstr(editor_buffer_line(3) ? editor_buffer_line(3) : "", "x + 2") != NULL);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glClearColor(0.1, 0.1, 0.1, 1);");
    editor_feed_line("glEnable(GL_DEPTH_TEST);");
    editor_feed_line("func0 {");
    editor_feed_line("glVertex3f(1, 2, 3);");
    editor_feed_line("}");
    editor_feed_line("func0();");
    ASSERT_TRUE("promoted func keeps cmd count", repl_state_document_count() == 6);
    ASSERT_TRUE("promoted func def before commands", repl_state_document_cmds()[0].type == CMD_FUNC_DEF);
    ASSERT_TRUE("promoted func body before commands", repl_state_document_cmds()[1].type == CMD_VERTEX3F);
    ASSERT_TRUE("promoted func end before commands", repl_state_document_cmds()[2].type == CMD_FUNC_END);
    ASSERT_TRUE("promoted prior clear command preserved", repl_state_document_cmds()[3].type == CMD_CLEAR_COLOR);
    ASSERT_TRUE("promoted prior enable command preserved", repl_state_document_cmds()[4].type == CMD_ENABLE);
    ASSERT_TRUE("promoted following call appends after prior commands", repl_state_document_cmds()[5].type == CMD_CALL);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("func1(a, b) {");
    editor_feed_line("glBegin(GL_POINTS);");
    editor_feed_line("glVertex3f(a, b, 0);");
    editor_feed_line("glEnd();");
    editor_feed_line("}");
    editor_feed_line("func0(scale) {");
    editor_feed_line("func1(scale, scale + 1);");
    editor_feed_line("}");
    editor_feed_line("func0(2);");
    editor_feed_line("func0(4);");
    repl_flatten_commands(editor_state_edit_line());
    ASSERT_TRUE("nested func flatten count", repl_state_flat_program_count() == 6);
    ASSERT_TRUE("nested func flatten first begin", repl_state_flat_program_cmds()[0].type == CMD_BEGIN);
    ASSERT_TRUE("nested func flatten first vertex", repl_state_flat_program_cmds()[1].type == CMD_VERTEX3F);
    ASSERT_TRUE("nested func flatten first x", fabsf(repl_state_flat_program_cmds()[1].args[0] - 2.0f) < 1e-6f);
    ASSERT_TRUE("nested func flatten first y", fabsf(repl_state_flat_program_cmds()[1].args[1] - 3.0f) < 1e-6f);
    ASSERT_TRUE("nested func flatten second x", fabsf(repl_state_flat_program_cmds()[4].args[0] - 4.0f) < 1e-6f);
    ASSERT_TRUE("nested func flatten second y", fabsf(repl_state_flat_program_cmds()[4].args[1] - 5.0f) < 1e-6f);
    ASSERT_TRUE("nested func call provenance immediate", repl_state_flat_program_cmds()[1].call_src_cmd_idx == 6);
    ASSERT_TRUE("nested func call provenance root first", repl_state_flat_program_cmds()[1].root_call_src_cmd_idx == 8);
    ASSERT_TRUE("nested func call provenance root second", repl_state_flat_program_cmds()[4].root_call_src_cmd_idx == 9);
    ASSERT_TRUE("nested func scope mask includes both", (repl_state_flat_program_cmds()[1].func_scope_mask & 0x3u) == 0x3u);
    /* func0 body (depth 1) calls func1 (depth 2): the inner vertices are two
     * call frames deep, where func_scope_mask alone could not tell depth from
     * "inside func0 and func1". Both invocations sit at the same depth. */
    ASSERT_TRUE("nested func call_depth first is 2", repl_state_flat_program_cmds()[1].call_depth == 2);
    ASSERT_TRUE("nested func call_depth second is 2", repl_state_flat_program_cmds()[4].call_depth == 2);
    {
        int matched = 0;
        editor_state_edit_line_set(8);
        for (int i = 0; i < repl_state_flat_program_count(); i++)
            matched += repl_flat_cmd_matches_cursor(i, editor_state_edit_line());
        ASSERT_TRUE("nested func call line highlights one invocation", matched == 3);
    }
    {
        int matched = 0;
        editor_state_edit_line_set(6);
        for (int i = 0; i < repl_state_flat_program_count(); i++)
            matched += repl_flat_cmd_matches_cursor(i, editor_state_edit_line());
        ASSERT_TRUE("nested inner call line highlights all invocations", matched == 6);
    }
    {
        int matched = 0;
        editor_state_edit_line_set(2);
        for (int i = 0; i < repl_state_flat_program_count(); i++)
            matched += repl_flat_cmd_matches_cursor(i, editor_state_edit_line());
        ASSERT_TRUE("nested function body highlights all invocations", matched == 6);
    }
    {
        int matched = 0;
        editor_state_edit_line_set(5);
        for (int i = 0; i < repl_state_flat_program_count(); i++)
            matched += repl_flat_cmd_matches_cursor(i, editor_state_edit_line());
        ASSERT_TRUE("outer function header highlights nested invocations", matched == 6);
    }

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("func0(n) {");
    editor_feed_line("for(i, 0, n) {");
    editor_feed_line("glVertex3f(i, 0, 0);");
    editor_feed_line("}");
    editor_feed_line("glColor3f(1, 0, 0);");
    editor_feed_line("}");
    ASSERT_TRUE("nested block trailing cmd count", repl_state_document_count() == 6);
    ASSERT_TRUE("nested block trailing cmd order body", repl_state_document_cmds()[4].type == CMD_COLOR3F);
    ASSERT_TRUE("nested block trailing cmd order end", repl_state_document_cmds()[5].type == CMD_FUNC_END);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("func0(n) {");
    editor_feed_line("for(i, 0, n) glVertex3f(i, n, 0);");
    editor_feed_line("}");
    editor_feed_line("func0(3);");
    ASSERT_TRUE("local for begin type", repl_state_document_cmds()[1].type == CMD_FOR_BEGIN);
    ASSERT_TRUE("local for body type", repl_state_document_cmds()[2].type == CMD_VERTEX3F);
    ASSERT_TRUE("local for end type", repl_state_document_cmds()[3].type == CMD_FOR_END);
    ASSERT_TRUE("local for header keeps n", strstr(editor_buffer_line(1) ? editor_buffer_line(1) : "", "n") != NULL);
    ASSERT_TRUE("local for body keeps n", strstr(editor_buffer_line(2) ? editor_buffer_line(2) : "", "n") != NULL);
    repl_flatten_commands(editor_state_edit_line());
    ASSERT_TRUE("local for flatten count", repl_state_flat_program_count() == 3);
    ASSERT_TRUE("local for first x", fabsf(repl_state_flat_program_cmds()[0].args[0] - 0.0f) < 1e-6f);
    ASSERT_TRUE("local for second x", fabsf(repl_state_flat_program_cmds()[1].args[0] - 1.0f) < 1e-6f);
    ASSERT_TRUE("local for third x", fabsf(repl_state_flat_program_cmds()[2].args[0] - 2.0f) < 1e-6f);
    ASSERT_TRUE("local for body uses param", fabsf(repl_state_flat_program_cmds()[2].args[1] - 3.0f) < 1e-6f);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("// top-level note");
    editor_feed_line("for(i, 0, 3) {");
    editor_feed_line("// loop note");
    editor_feed_line("glVertex3f(i, 0, 0);");
    editor_feed_line("}");
    editor_feed_line("// trailing note");
    ASSERT_TRUE("comments remain source rows",
                repl_state_document_count() == 6 &&
                repl_state_document_cmds()[0].type == CMD_COMMENT &&
                repl_state_document_cmds()[2].type == CMD_COMMENT &&
                repl_state_document_cmds()[5].type == CMD_COMMENT);
    repl_flatten_commands(editor_state_edit_line());
    ASSERT_TRUE("comments omitted from flattened loop count",
                repl_state_flat_program_count() == 3);
    for (int flat_idx = 0; flat_idx < repl_state_flat_program_count(); flat_idx++) {
        ASSERT_TRUE("flattened loop command is executable vertex",
                    repl_state_flat_program_cmds()[flat_idx].type == CMD_VERTEX3F);
        ASSERT_TRUE("flattened loop command maps to source body",
                    repl_state_flat_program_cmds()[flat_idx].src_cmd_idx == 3);
    }

    /* The declaration prologue is comments, blanks and other declarations -
     * no command type is part of it. A scene that opens with an
     * introduction keeps that introduction above the declarations it
     * introduces, and the declarations still precede all executable code. */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("// Orbit controls.");
    editor_feed_line("");
    editor_feed_line("glClearColor(0.1, 0.1, 0.1, 1);");
    editor_feed_line("glClear(GL_COLOR_BUFFER_BIT);");
    editor_feed_line("glVertex3f(0, 0, 0);");
    editor_feed_line("float radius = 1;");
    editor_feed_line("float speed = 2;");
    ASSERT_TRUE("global decl keeps introductory comment/blank prelude",
                repl_state_document_count() == 7 &&
                repl_state_document_cmds()[0].type == CMD_COMMENT &&
                repl_state_document_cmds()[1].type == CMD_EMPTY &&
                repl_state_document_cmds()[2].type == CMD_VAR_DECLARE &&
                repl_state_document_cmds()[3].type == CMD_VAR_DECLARE &&
                repl_state_document_cmds()[4].type == CMD_CLEAR_COLOR &&
                repl_state_document_cmds()[5].type == CMD_CLEAR &&
                repl_state_document_cmds()[6].type == CMD_VERTEX3F);

    /* A declaration typed under executable code hoists above it - the
     * prologue ends at the first command, whichever command that is. */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glClear(GL_COLOR_BUFFER_BIT);");
    editor_feed_line("// Describes the geometry below.");
    editor_feed_line("glVertex3f(0, 0, 0);");
    editor_feed_line("float radius = 1;");
    ASSERT_TRUE("decl hoists above code, leaving comments in place",
                repl_state_document_count() == 4 &&
                repl_state_document_cmds()[0].type == CMD_VAR_DECLARE &&
                repl_state_document_cmds()[1].type == CMD_CLEAR &&
                repl_state_document_cmds()[2].type == CMD_COMMENT &&
                repl_state_document_cmds()[3].type == CMD_VERTEX3F);

    /* A comment run leading into a func def belongs to that def (export
     * emits it above the generated C function), so a declaration goes
     * above the run rather than splitting it. */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("// Describes func0.");
    editor_feed_line("func0() {");
    editor_feed_line("glVertex3f(0, 0, 0);");
    editor_feed_line("}");
    editor_feed_line("float radius = 1;");
    ASSERT_TRUE("decl does not split a func def's leading comment run",
                repl_state_document_count() == 5 &&
                repl_state_document_cmds()[0].type == CMD_VAR_DECLARE &&
                repl_state_document_cmds()[1].type == CMD_COMMENT &&
                repl_state_document_cmds()[2].type == CMD_FUNC_DEF &&
                repl_state_document_cmds()[3].type == CMD_VERTEX3F &&
                repl_state_document_cmds()[4].type == CMD_FUNC_END);

    /* A new function committed in the trailing slot of a functions-only
     * document extends the file-scope prefix. Its header and synthesized
     * closer must be column zero immediately, without a Ctrl+\ reformat. */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("func0() {");
    editor_feed_line("}");
    editor_feed_line("func1() {");
    editor_feed_line("}");
    ASSERT_TRUE("second function commit adds header and closer",
                repl_state_document_count() == 4);
    TEST_ASSERT_STR(&g_harness, "second EOD function header is column zero",
                    editor_buffer_line(2), "func1() {");
    TEST_ASSERT_STR(&g_harness, "second EOD function closer is column zero",
                    editor_buffer_line(3), "}");

    /* The same boundary case with an attached comment run exercises the
     * post-delete insert coordinate: the comment is lifted with the new
     * definition and the untranslated insert_pos still equals the old
     * boundary. */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("func0() {");
    editor_feed_line("}");
    editor_feed_line("// Describes func1.");
    editor_feed_line("func1() {");
    editor_feed_line("}");
    ASSERT_TRUE("commented EOD function adds its three-row block",
                repl_state_document_count() == 5);
    TEST_ASSERT_STR(&g_harness, "EOD function carries its leading comment",
                    editor_buffer_line(2), "// Describes func1.");
    TEST_ASSERT_STR(&g_harness, "commented EOD function header is column zero",
                    editor_buffer_line(3), "func1() {");
    TEST_ASSERT_STR(&g_harness, "commented EOD function closer is column zero",
                    editor_buffer_line(4), "}");

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("func0() {");
    editor_feed_line("// Local orbit scratch.");
    editor_feed_line("");
    editor_feed_line("float local;");
    editor_feed_line("// Local orbit detail.");
    editor_feed_line("float detail;");
    editor_feed_line("glVertex3f(0, 0, 0);");
    editor_feed_line("}");
    ASSERT_TRUE("local decl keeps introductory comment/blank prelude",
                repl_state_document_count() == 8 &&
                repl_state_document_cmds()[0].type == CMD_FUNC_DEF &&
                repl_state_document_cmds()[1].type == CMD_COMMENT &&
                repl_state_document_cmds()[2].type == CMD_EMPTY &&
                repl_state_document_cmds()[3].type == CMD_VAR_DECLARE &&
                repl_state_document_cmds()[4].type == CMD_COMMENT &&
                repl_state_document_cmds()[5].type == CMD_VAR_DECLARE &&
                repl_state_document_cmds()[6].type == CMD_VERTEX3F &&
                repl_state_document_cmds()[7].type == CMD_FUNC_END);

    /* Local declarations use the same one-way placement rule: inserting
     * above an existing local does not move the new row below it. */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("func0() {");
    editor_feed_line("float existing;");
    editor_feed_line("glVertex3f(existing, 0, 0);");
    editor_feed_line("}");
    editor_state_edit_line_set(1);
    editor_insert_mode_set(1);
    editor_feed_line("float first;");
    ASSERT_TRUE("local decl-order keeps new local above existing",
                repl_state_document_count() == 5 &&
                repl_state_document_cmds()[1].type == CMD_VAR_DECLARE &&
                strcmp(repl_state_document_cmds()[1].payload.decl.names[0],
                       "first") == 0 &&
                repl_state_document_cmds()[2].type == CMD_VAR_DECLARE &&
                strcmp(repl_state_document_cmds()[2].payload.decl.names[0],
                       "existing") == 0 &&
                repl_state_document_cmds()[1].var_idx == REPL_VAR_IDX_LOCAL &&
                repl_state_document_cmds()[2].var_idx == REPL_VAR_IDX_LOCAL);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("func0(scale) {");
    editor_feed_line("if(scale > 1) {");
    editor_feed_line("glVertex3f(scale, 0, 0);");
    editor_feed_line("}");
    editor_feed_line("}");
    editor_feed_line("func0(2);");
    editor_feed_line("func0(0.5);");
    ASSERT_TRUE("local if header keeps scale", strstr(editor_buffer_line(1) ? editor_buffer_line(1) : "", "scale > 1") != NULL);
    repl_flatten_commands(editor_state_edit_line());
    ASSERT_TRUE("local if flatten count", repl_state_flat_program_count() == 1);
    ASSERT_TRUE("local if flatten type", repl_state_flat_program_cmds()[0].type == CMD_VERTEX3F);
    ASSERT_TRUE("local if flatten x", fabsf(repl_state_flat_program_cmds()[0].args[0] - 2.0f) < 1e-6f);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("func0(cols) {");
    editor_feed_line("for(j, 0, cols + 1) {");
    editor_feed_line("x = -1.5 + 3.0*j/cols;");
    editor_feed_line("glVertex3f(x, 0, 0);");
    editor_feed_line("}");
    editor_feed_line("}");
    editor_feed_line("func0(4);");
    repl_flatten_commands(editor_state_edit_line());
    ASSERT_TRUE("local assign flatten count", repl_state_flat_program_count() == 10);
    ASSERT_TRUE("local assign first type", repl_state_flat_program_cmds()[0].type == CMD_VAR_ASSIGN);
    ASSERT_TRUE("local assign first value", fabsf(repl_state_flat_program_cmds()[0].args[0] - (-1.5f)) < 1e-6f);
    ASSERT_TRUE("local assign second value", fabsf(repl_state_flat_program_cmds()[2].args[0] - (-0.75f)) < 1e-6f);
    ASSERT_TRUE("local assign third value", fabsf(repl_state_flat_program_cmds()[4].args[0] - 0.0f) < 1e-6f);
    ASSERT_TRUE("local assign last value", fabsf(repl_state_flat_program_cmds()[8].args[0] - 1.5f) < 1e-6f);
    ASSERT_TRUE("local assign vertex last x", fabsf(repl_state_flat_program_cmds()[9].args[0] - 1.5f) < 1e-6f);
    run_flat_control_flow_only();
    {
        int x_idx = predef_idx("x");
        ASSERT_TRUE("x predef exists", x_idx >= 0);
        if (x_idx >= 0)
            ASSERT_TRUE("local assign replay updates x", fabsf(g_predef_vars[x_idx].value - 1.5f) < 1e-6f);
    }

    glr_ctrl_reset_all(); declare_test_vars();
    {
        char display[MAX_INPUT_LEN];

        editor_feed_line("func0(seed) {");
        editor_feed_line("float local;");
        editor_feed_line("local = seed + 1;");
        editor_feed_line("local = local * 2;");
        editor_feed_line("glVertex3f(local, 0, 0);");
        editor_feed_line("}");
        editor_feed_line("func0(3);");
        editor_feed_line("func0(7);");
        replay_start();
        replay_state = REPLAY_PAUSED;

        replay_pc = 2;
        replay_src_line = 2;
        ASSERT_TRUE("local replay first assignment text",
                    replay_code_panel_get_command_display_text(source_document_view(), 2,
                                                               display, sizeof(display)));
        ASSERT_STR("local replay first assignment expansion",
                   display,
                   "  local = seed + 1; // local = 3 + 1 = 4");

        replay_pc = 3;
        replay_src_line = 3;
        ASSERT_TRUE("local replay self assignment text",
                    replay_code_panel_get_command_display_text(source_document_view(), 3,
                                                               display, sizeof(display)));
        ASSERT_STR("local replay self assignment uses pre-write value",
                   display,
                   "  local = local * 2; // local = 4 * 2 = 8");

        /* Once replay advances past both writes, the earlier assignment
         * must remain associated with this invocation. Its local snapshot
         * naturally differs from the current command's post-write state. */
        replay_pc = 3;
        replay_src_line = 4;
        ASSERT_TRUE("local replay earlier assignment remains expanded",
                    replay_code_panel_get_command_display_text(source_document_view(), 2,
                                                               display, sizeof(display)));
        ASSERT_STR("local replay earlier assignment keeps invocation",
                   display,
                   "  local = seed + 1; // local = 3 + 1 = 4");
        ASSERT_TRUE("local replay latest assignment remains expanded",
                    replay_code_panel_get_command_display_text(source_document_view(), 3,
                                                               display, sizeof(display)));
        ASSERT_STR("local replay latest assignment keeps invocation",
                   display,
                   "  local = local * 2; // local = 4 * 2 = 8");

        replay_pc = 6;
        replay_src_line = 4;
        ASSERT_TRUE("local replay later call assignment remains expanded",
                    replay_code_panel_get_command_display_text(source_document_view(), 2,
                                                               display, sizeof(display)));
        ASSERT_STR("local replay later call uses its parameters",
                   display,
                   "  local = seed + 1; // local = 7 + 1 = 8");
        ASSERT_TRUE("local replay later call self assignment remains expanded",
                    replay_code_panel_get_command_display_text(source_document_view(), 3,
                                                               display, sizeof(display)));
        ASSERT_STR("local replay later call uses its pre-write value",
                   display,
                   "  local = local * 2; // local = 8 * 2 = 16");

        replay_active = 0;
        replay_state = REPLAY_OFF;
        replay_src_line = -1;
        replay_pc = 0;
    }

    glr_ctrl_reset_all(); declare_test_vars();
    {
        char display[MAX_INPUT_LEN];
        int i_idx = predef_idx("i");
        int j_idx = predef_idx("j");

        ASSERT_TRUE("replay display i predef exists", i_idx >= 0);
        ASSERT_TRUE("replay display j predef exists", j_idx >= 0);
        if (i_idx >= 0) g_predef_vars_mut[i_idx].value = 3.2f;
        if (j_idx >= 0) g_predef_vars_mut[j_idx].value = 1.2f;

        editor_feed_line("i = i + j + 3;");
        editor_feed_line("glVertex3f(i, j, 0);");
        if (i_idx >= 0) g_predef_vars_mut[i_idx].value = 3.2f;
        if (j_idx >= 0) g_predef_vars_mut[j_idx].value = 1.2f;
        replay_start();
        replay_state = REPLAY_PAUSED;

        replay_pc = 1;
        replay_src_line = 0;
        ASSERT_TRUE("replay display assignment text",
                    replay_code_panel_get_command_display_text(source_document_view(), 0, display, sizeof(display)));
        ASSERT_STR("replay display assignment inline comment",
                   display,
                   "  i = i + j + 3; // i = 3.2 + 1.2 + 3 = 7.4");

        replay_pc = 2;
        replay_src_line = 1;
        ASSERT_TRUE("replay display prior assignment still visible",
                    replay_code_panel_get_command_display_text(source_document_view(), 0, display, sizeof(display)));
        ASSERT_STR("replay display prior assignment inline comment",
                   display,
                   "  i = i + j + 3; // i = 3.2 + 1.2 + 3 = 7.4");
        ASSERT_TRUE("replay display vertex text",
                    replay_code_panel_get_command_display_text(source_document_view(), 1, display, sizeof(display)));
        ASSERT_STR("replay display vertex gets evaluated inline comment",
                   display,
                   "  glVertex3f(i, j, 0); // glVertex3f(7.4, 1.2, 0);");

        replay_active = 0;
        replay_state = REPLAY_OFF;
        replay_src_line = -1;
        replay_pc = 0;
    }

    glr_ctrl_reset_all(); declare_test_vars();
    {
        char display[MAX_INPUT_LEN];
        const UiVirtualLineList *vlines;

        editor_feed_line("A[0] = 1;");
        editor_feed_line("A[0] = A[0] + 3;");
        editor_feed_line("glVertex3f(A[0], 0, 0);");
        replay_start();
        replay_state = REPLAY_PAUSED;
        replay_state_mut()->expand_args = REPLAY_EXPAND_VERBOSE;

        replay_pc = 2;
        replay_src_line = 1;
        ASSERT_TRUE("scratch replay assignment text",
                    replay_code_panel_get_command_display_text(source_document_view(), 1, display, sizeof(display)));
        ASSERT_STR("scratch replay assignment inline comment",
                   display,
                   "  A[0] = A[0] + 3; // A[0] = 1 + 3 = 4");

        replay_pc = 3;
        replay_src_line = 2;
        {
            ReplReplayAnnotationOutput annotations;
            replay_annotations_prepare(source_document_view(),
                                            &annotations);
            glr_publish_replay_annotations(&annotations);
        }
        vlines = editor_state_virtual_lines();
        ASSERT_TRUE("scratch replay vertex annotation rows exist",
                    vlines != NULL && vlines->count >= 1);
        if (vlines && vlines->count >= 1) {
            const UiVirtualLine *eval_line = &vlines->items[vlines->count - 1];
            ASSERT_TRUE("scratch replay eval row style",
                        eval_line->style == VIRTUAL_STYLE_REPLAY_EVAL);
            ASSERT_STR("scratch replay vertex eval text",
                       eval_line->text,
                       "  glVertex3f(4, 0, 0);");
        }

        replay_active = 0;
        replay_state = REPLAY_OFF;
        replay_src_line = -1;
        replay_pc = 0;
    }

    glr_ctrl_reset_all(); declare_test_vars();
    {
        char display[MAX_INPUT_LEN];
        int i_idx = predef_idx("i");
        int k_idx = predef_idx("k");

        ASSERT_TRUE("replay chain i predef exists", i_idx >= 0);
        ASSERT_TRUE("replay chain k predef exists", k_idx >= 0);
        if (i_idx >= 0) g_predef_vars_mut[i_idx].value = 0.23f;
        if (k_idx >= 0) g_predef_vars_mut[k_idx].value = 0.5f;

        editor_feed_line("i = i + k;");
        if (i_idx >= 0) g_predef_vars_mut[i_idx].value = 0.23f;
        if (k_idx >= 0) g_predef_vars_mut[k_idx].value = 0.5f;
        replay_start();
        replay_state = REPLAY_PAUSED;

        replay_pc = 1;
        replay_src_line = 0;
        ASSERT_TRUE("replay chain assignment text",
                    replay_code_panel_get_command_display_text(source_document_view(), 0, display, sizeof(display)));
        ASSERT_STR("replay chain assignment inline comment",
                   display,
                   "  i = i + k; // i = 0.23 + 0.5 = 0.73");

        replay_active = 0;
        replay_state = REPLAY_OFF;
        replay_src_line = -1;
        replay_pc = 0;
    }

    glr_ctrl_reset_all(); declare_test_vars();
    {
        char display[MAX_INPUT_LEN];
        int i_idx = predef_idx("i");
        int j_idx = predef_idx("j");

        ASSERT_TRUE("replay scientific i predef exists", i_idx >= 0);
        ASSERT_TRUE("replay scientific j predef exists", j_idx >= 0);
        if (j_idx >= 0) g_predef_vars_mut[j_idx].value = 1.0f;

        editor_feed_line("for(e, 0, 1) {");
        editor_feed_line("i = j * 1e-06;");
        editor_feed_line("}");
        if (j_idx >= 0) g_predef_vars_mut[j_idx].value = 1.0f;
        replay_start();
        replay_state = REPLAY_PAUSED;

        replay_pc = 1;
        replay_src_line = 1;
        ASSERT_TRUE("replay scientific assignment text",
                    replay_code_panel_get_command_display_text(source_document_view(), 1, display, sizeof(display)));
        ASSERT_TRUE("replay scientific inline comment keeps expanded rhs",
                    strstr(display, "// i = 1 * 1e-06 = 1e-06") != NULL);

        replay_active = 0;
        replay_state = REPLAY_OFF;
        replay_src_line = -1;
        replay_pc = 0;
    }

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glColor3f(1, 0, 0);");
    editor_feed_line("glBegin(GL_TRIANGLES);");
    editor_feed_line("glVertex3f(0, 0, 0);");
    editor_feed_line("glVertex3f(1, 0, 0);");
    editor_feed_line("glEnd();");
    editor_feed_line("glColor3f(0, 1, 0);");
    editor_feed_line("glBegin(GL_TRIANGLES);");
    editor_feed_line("glVertex3f(0, 1, 0);");
    editor_feed_line("glVertex3f(1, 1, 0);");
    editor_feed_line("glEnd();");
    repl_flatten_commands(editor_state_edit_line());
    {
        int matched = 0;
        editor_state_edit_line_set(0);
        for (int i = 0; i < repl_state_flat_program_count(); i++)
            if (repl_state_flat_program_cmds()[i].type == CMD_VERTEX3F)
                matched += repl_flat_cmd_matches_cursor(i, editor_state_edit_line());
        ASSERT_TRUE("top-level color before block matches first vertices", matched == 2);
    }
    {
        int matched = 0;
        editor_state_edit_line_set(5);
        for (int i = 0; i < repl_state_flat_program_count(); i++)
            if (repl_state_flat_program_cmds()[i].type == CMD_VERTEX3F)
                matched += repl_flat_cmd_matches_cursor(i, editor_state_edit_line());
        ASSERT_TRUE("top-level second color before block matches second vertices", matched == 2);
    }
    ASSERT_TRUE("feeding color for first block vertex", repl_find_feeding_color_cmd(2) == 0);
    ASSERT_TRUE("feeding color for second block vertex", repl_find_feeding_color_cmd(7) == 5);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glNormal3f(0, 0, 1);");
    editor_feed_line("glBegin(GL_TRIANGLES);");
    editor_feed_line("glVertex3f(0, 0, 0);");
    editor_feed_line("glVertex3f(1, 0, 0);");
    editor_feed_line("glEnd();");
    editor_feed_line("glNormal3f(0, 1, 0);");
    editor_feed_line("glBegin(GL_TRIANGLES);");
    editor_feed_line("glVertex3f(0, 1, 0);");
    editor_feed_line("glVertex3f(1, 1, 0);");
    editor_feed_line("glEnd();");
    repl_flatten_commands(editor_state_edit_line());
    {
        int matched = 0;
        editor_state_edit_line_set(0);
        for (int i = 0; i < repl_state_flat_program_count(); i++)
            if (repl_state_flat_program_cmds()[i].type == CMD_VERTEX3F)
                matched += repl_flat_cmd_matches_cursor(i, editor_state_edit_line());
        ASSERT_TRUE("top-level normal before block matches first vertices", matched == 2);
    }
    {
        int matched = 0;
        editor_state_edit_line_set(5);
        for (int i = 0; i < repl_state_flat_program_count(); i++)
            if (repl_state_flat_program_cmds()[i].type == CMD_VERTEX3F)
                matched += repl_flat_cmd_matches_cursor(i, editor_state_edit_line());
        ASSERT_TRUE("top-level second normal before block matches second vertices", matched == 2);
    }
    ASSERT_TRUE("feeding normal for first block vertex", repl_find_feeding_normal_cmd(2) == 0);
    ASSERT_TRUE("feeding normal for second block vertex", repl_find_feeding_normal_cmd(7) == 5);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("gluColor(1, 0, 0);");
    editor_feed_line("gluVertex(0, 0, 0);");
    ASSERT_TRUE("tess color feeds tess vertex", repl_find_feeding_color_cmd(1) == 0);
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("gluVertex(0, 0, 0);");
    ASSERT_TRUE("no tess color -> -1", repl_find_feeding_color_cmd(0) == -1);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("gluNormal(0, 0, 1);");
    editor_feed_line("gluVertex(0, 0, 0);");
    ASSERT_TRUE("tess normal feeds tess vertex", repl_find_feeding_normal_cmd(1) == 0);
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("gluVertex(0, 0, 0);");
    ASSERT_TRUE("no tess normal -> -1", repl_find_feeding_normal_cmd(0) == -1);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glColor3f(1, 0, 0);");
    editor_feed_line("glNormal3f(0, 0, 1);");
    ASSERT_TRUE("non-vertex color -> -1", repl_find_feeding_color_cmd(0) == -1);
    ASSERT_TRUE("non-vertex normal -> -1", repl_find_feeding_normal_cmd(1) == -1);
    ASSERT_TRUE("oob color -> -1", repl_find_feeding_color_cmd(-1) == -1);
    ASSERT_TRUE("oob normal -> -1", repl_find_feeding_normal_cmd(99) == -1);

    /* glutSolid* shapes consume the current gl-style color (via
     * glColorMaterial / lighting) and link back to the feeding
     * glColor* line just like immediate-mode vertices. They emit
     * their own normals so the normal walk-back stays -1. */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glColor3f(1, 0, 0);");
    editor_feed_line("glutSolidTorus(0.1, 0.3, 12, 24);");
    editor_feed_line("glColor3f(0, 1, 0);");
    editor_feed_line("glutSolidCube(0.5);");
    editor_feed_line("glutSolidSphere(0.4, 16, 12);");
    editor_feed_line("glColor4f(0, 0, 1, 1);");
    editor_feed_line("glutSolidTeapot(0.3);");
    editor_feed_line("glutSolidCone(0.2, 0.4, 12, 8);");
    ASSERT_TRUE("feeding color for glutSolidTorus",  repl_find_feeding_color_cmd(1) == 0);
    ASSERT_TRUE("feeding color for glutSolidCube",   repl_find_feeding_color_cmd(3) == 2);
    ASSERT_TRUE("feeding color for glutSolidSphere", repl_find_feeding_color_cmd(4) == 2);
    ASSERT_TRUE("feeding color for glutSolidTeapot", repl_find_feeding_color_cmd(6) == 5);
    ASSERT_TRUE("feeding color for glutSolidCone",   repl_find_feeding_color_cmd(7) == 5);
    ASSERT_TRUE("normal walk-back skips glut solid", repl_find_feeding_normal_cmd(1) == -1);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glutSolidCube(0.5);");
    ASSERT_TRUE("no color before glut solid -> -1", repl_find_feeding_color_cmd(0) == -1);

    /* repl_find_matching_push_matrix: cursor-on-Pop pairs with its Push. */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glPushMatrix();");
    editor_feed_line("glTranslatef(1, 0, 0);");
    editor_feed_line("glPushMatrix();");
    editor_feed_line("glRotatef(45, 0, 0, 1);");
    editor_feed_line("glPopMatrix();");
    editor_feed_line("glScalef(2, 2, 2);");
    editor_feed_line("glPopMatrix();");
    ASSERT_TRUE("inner pop matches inner push",  repl_find_matching_push_matrix(4) == 2);
    ASSERT_TRUE("outer pop matches outer push",  repl_find_matching_push_matrix(6) == 0);
    ASSERT_TRUE("non-pop line -> -1",             repl_find_matching_push_matrix(1) == -1);
    ASSERT_TRUE("push line -> -1",                repl_find_matching_push_matrix(0) == -1);
    ASSERT_TRUE("oob matching push -> -1",        repl_find_matching_push_matrix(-1) == -1);

    /* repl_find_matching_pop_matrix: mirror - cursor-on-Push pairs with
     * its Pop (same document as above). */
    ASSERT_TRUE("outer push matches outer pop",  repl_find_matching_pop_matrix(0) == 6);
    ASSERT_TRUE("inner push matches inner pop",  repl_find_matching_pop_matrix(2) == 4);
    ASSERT_TRUE("non-push line -> -1",            repl_find_matching_pop_matrix(1) == -1);
    ASSERT_TRUE("pop line -> -1",                 repl_find_matching_pop_matrix(4) == -1);
    ASSERT_TRUE("oob matching pop -> -1",         repl_find_matching_pop_matrix(99) == -1);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glPopMatrix();");
    ASSERT_TRUE("orphan pop -> -1", repl_find_matching_push_matrix(0) == -1);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glPushMatrix();");
    ASSERT_TRUE("orphan push -> -1", repl_find_matching_pop_matrix(0) == -1);

    /* repl_find_matching_push_attrib / _pop_attrib: the glPushAttrib/
     * glPopAttrib bracket matchers (LIFO mirror of the matrix pair). */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glPushAttrib(GL_CURRENT_BIT);");
    editor_feed_line("glColor3f(1, 0, 0);");
    editor_feed_line("glPushAttrib(GL_LINE_BIT);");
    editor_feed_line("glLineWidth(2);");
    editor_feed_line("glPopAttrib();");
    editor_feed_line("glColor3f(0, 0, 1);");
    editor_feed_line("glPopAttrib();");
    ASSERT_TRUE("inner attrib pop matches inner push", repl_find_matching_push_attrib(4) == 2);
    ASSERT_TRUE("outer attrib pop matches outer push", repl_find_matching_push_attrib(6) == 0);
    ASSERT_TRUE("non-pop attrib line -> -1",            repl_find_matching_push_attrib(1) == -1);
    ASSERT_TRUE("attrib push line -> -1",               repl_find_matching_push_attrib(0) == -1);
    ASSERT_TRUE("oob matching push attrib -> -1",       repl_find_matching_push_attrib(-1) == -1);
    ASSERT_TRUE("outer attrib push matches outer pop", repl_find_matching_pop_attrib(0) == 6);
    ASSERT_TRUE("inner attrib push matches inner pop", repl_find_matching_pop_attrib(2) == 4);
    ASSERT_TRUE("non-push attrib line -> -1",           repl_find_matching_pop_attrib(1) == -1);
    ASSERT_TRUE("attrib pop line -> -1",                repl_find_matching_pop_attrib(4) == -1);
    ASSERT_TRUE("oob matching pop attrib -> -1",        repl_find_matching_pop_attrib(99) == -1);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glPopAttrib();");
    ASSERT_TRUE("orphan attrib pop -> -1", repl_find_matching_push_attrib(0) == -1);
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glPushAttrib(GL_CURRENT_BIT);");
    ASSERT_TRUE("orphan attrib push -> -1", repl_find_matching_pop_attrib(0) == -1);

    /* repl_find_matching_begin / _end: the glBegin/glEnd primitive-block
     * bracket matchers. Two sequential blocks (GL forbids nesting), so each
     * glEnd must pair with its own glBegin rather than the first one seen. */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glBegin(GL_LINES);");
    editor_feed_line("glColor3f(1, 0, 0);");
    editor_feed_line("glEnd();");
    editor_feed_line("glBegin(GL_POINTS);");
    editor_feed_line("glColor3f(0, 0, 1);");
    editor_feed_line("glEnd();");
    ASSERT_TRUE("first end matches first begin",  repl_find_matching_begin(2) == 0);
    ASSERT_TRUE("second end matches second begin", repl_find_matching_begin(5) == 3);
    ASSERT_TRUE("first begin matches first end",  repl_find_matching_end(0) == 2);
    ASSERT_TRUE("second begin matches second end", repl_find_matching_end(3) == 5);
    ASSERT_TRUE("non-end line -> -1",              repl_find_matching_begin(1) == -1);
    ASSERT_TRUE("begin line -> -1",                repl_find_matching_begin(0) == -1);
    ASSERT_TRUE("non-begin line -> -1",            repl_find_matching_end(1) == -1);
    ASSERT_TRUE("end line -> -1",                  repl_find_matching_end(2) == -1);
    ASSERT_TRUE("oob matching begin -> -1",        repl_find_matching_begin(-1) == -1);
    ASSERT_TRUE("oob matching end -> -1",          repl_find_matching_end(99) == -1);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glEnd();");
    ASSERT_TRUE("orphan end -> -1", repl_find_matching_begin(0) == -1);
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glBegin(GL_LINES);");
    ASSERT_TRUE("orphan begin -> -1", repl_find_matching_end(0) == -1);

    /* repl_attrib_bits_for_cmd: context-free coarse GL_*_BIT mask. Multi-bit
     * membership (an enable rides GL_ENABLE_BIT *and* its group) falls out
     * naturally; a non-setter maps to 0. glColor's flow-dependent LIGHTING
     * membership deliberately does NOT show here (that lives in _cmd_writes). */
    {
        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("glColor3f(1, 0, 0);");
        editor_feed_line("glEdgeFlag(GL_TRUE);");
        editor_feed_line("glEnable(GL_BLEND);");
        editor_feed_line("glEnable(GL_DEPTH_TEST);");
        editor_feed_line("glLineWidth(2);");
        editor_feed_line("glDepthFunc(GL_LEQUAL);");
        editor_feed_line("glClearColor(0, 0, 0, 1);");
        editor_feed_line("glClipPlane(GL_CLIP_PLANE0, 1, 0, 0, 0);");
        editor_feed_line("glVertex3f(0, 0, 0);");
        editor_feed_line("glStencilFunc(GL_EQUAL, 1, 0xFF);");
        editor_feed_line("glClearStencil(3);");
        editor_feed_line("glEnable(GL_STENCIL_TEST);");
        editor_feed_line("glEnable(GL_POLYGON_SMOOTH);");
        const GLCmd *cmds = repl_state_document_cmds();
        ASSERT_TRUE("bits_for_cmd glColor3f = CURRENT",
                    repl_attrib_bits_for_cmd(&cmds[0]) == GL_CURRENT_BIT);
        ASSERT_TRUE("bits_for_cmd glEdgeFlag = CURRENT",
                    repl_attrib_bits_for_cmd(&cmds[1]) == GL_CURRENT_BIT);
        ASSERT_TRUE("bits_for_cmd glEnable(GL_BLEND) = ENABLE|COLOR_BUFFER",
                    repl_attrib_bits_for_cmd(&cmds[2]) ==
                        (GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT));
        ASSERT_TRUE("bits_for_cmd glEnable(GL_DEPTH_TEST) = ENABLE|DEPTH_BUFFER",
                    repl_attrib_bits_for_cmd(&cmds[3]) ==
                        (GL_ENABLE_BIT | GL_DEPTH_BUFFER_BIT));
        ASSERT_TRUE("bits_for_cmd glLineWidth = LINE",
                    repl_attrib_bits_for_cmd(&cmds[4]) == GL_LINE_BIT);
        ASSERT_TRUE("bits_for_cmd glDepthFunc = DEPTH_BUFFER",
                    repl_attrib_bits_for_cmd(&cmds[5]) == GL_DEPTH_BUFFER_BIT);
        ASSERT_TRUE("bits_for_cmd glClearColor = COLOR_BUFFER",
                    repl_attrib_bits_for_cmd(&cmds[6]) == GL_COLOR_BUFFER_BIT);
        ASSERT_TRUE("bits_for_cmd glClipPlane = TRANSFORM",
                    repl_attrib_bits_for_cmd(&cmds[7]) == GL_TRANSFORM_BIT);
        ASSERT_TRUE("bits_for_cmd glVertex3f = 0 (not a setter)",
                    repl_attrib_bits_for_cmd(&cmds[8]) == 0);
        ASSERT_TRUE("bits_for_cmd glStencilFunc = STENCIL_BUFFER",
                    repl_attrib_bits_for_cmd(&cmds[9]) == GL_STENCIL_BUFFER_BIT);
        ASSERT_TRUE("bits_for_cmd glClearStencil = STENCIL_BUFFER",
                    repl_attrib_bits_for_cmd(&cmds[10]) == GL_STENCIL_BUFFER_BIT);
        ASSERT_TRUE("bits_for_cmd glEnable(GL_STENCIL_TEST) = ENABLE|STENCIL_BUFFER",
                    repl_attrib_bits_for_cmd(&cmds[11]) ==
                        (GL_ENABLE_BIT | GL_STENCIL_BUFFER_BIT));
        ASSERT_TRUE("bits_for_cmd glEnable(GL_POLYGON_SMOOTH) = ENABLE|POLYGON",
                    repl_attrib_bits_for_cmd(&cmds[12]) ==
                        (GL_ENABLE_BIT | GL_POLYGON_BIT));
        ASSERT_TRUE("bit_index round-trips CURRENT",
                    repl_attrib_bit_index(GL_CURRENT_BIT) == 0);
        ASSERT_TRUE("bit_index rejects a non-bit", repl_attrib_bit_index(0x1234) == -1);
    }

    /* repl_attrib_cmd_writes: atomic state-cell expansion, flow-sensitive.
     * glColor with color material OFF writes one CURRENT cell; enabling color
     * material makes the same line also (re)write the four selected material
     * cells (GL_FRONT_AND_BACK x GL_AMBIENT_AND_DIFFUSE), all under LIGHTING. */
    {
        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("glEnable(GL_COLOR_MATERIAL);");
        editor_feed_line("glColor3f(1, 0, 0);");
        editor_feed_line("glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, 1, 0, 0, 1);");
        editor_feed_line("glColorMaterial(GL_FRONT, GL_DIFFUSE);");
        const GLCmd *cmds = repl_state_document_cmds();
        ReplAttribCellWrite w[REPL_ATTRIB_MAX_ITEMS_PER_CMD];
        ReplAttribFlowState flow;

        /* Color material disabled: glColor writes only its CURRENT cell. */
        repl_attrib_flow_init(&flow);
        int n = repl_attrib_cmd_writes(&cmds[1], &flow, w);
        ASSERT_TRUE("cmd_writes glColor (cm off) = 1 cell", n == 1);
        ASSERT_TRUE("cmd_writes glColor (cm off) is CURRENT",
                    w[0].attrib_bits == GL_CURRENT_BIT);

        /* Walk the document threading flow: the enable flips color material on
         * and (re)writes the four material cells it now drives. */
        repl_attrib_flow_init(&flow);
        n = repl_attrib_cmd_writes(&cmds[0], &flow, w);   /* glEnable(COLOR_MATERIAL) */
        ASSERT_TRUE("cmd_writes enable(COLOR_MATERIAL) = 1 cap + 4 material", n == 5);
        ASSERT_TRUE("cmd_writes enable cap rides ENABLE|LIGHTING",
                    w[0].attrib_bits == (GL_ENABLE_BIT | GL_LIGHTING_BIT));
        ASSERT_TRUE("cmd_writes enable material cells ride LIGHTING",
                    w[1].attrib_bits == GL_LIGHTING_BIT &&
                    w[4].attrib_bits == GL_LIGHTING_BIT);

        /* glColor now also writes the four material cells: 1 CURRENT + 4. */
        n = repl_attrib_cmd_writes(&cmds[1], &flow, w);
        ASSERT_TRUE("cmd_writes glColor (cm on) = 1 CURRENT + 4 material", n == 5);
        ASSERT_TRUE("cmd_writes glColor (cm on) first cell CURRENT",
                    w[0].attrib_bits == GL_CURRENT_BIT);
        {
            int lighting = 0;
            for (int i = 0; i < n; i++)
                if (w[i].attrib_bits == GL_LIGHTING_BIT) lighting++;
            ASSERT_TRUE("cmd_writes glColor (cm on) has 4 LIGHTING cells",
                        lighting == 4);
        }

        /* glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE): two faces x one prop =
         * two distinct material cells, all under LIGHTING. */
        n = repl_attrib_cmd_writes(&cmds[2], &flow, w);
        ASSERT_TRUE("cmd_writes glMaterialfv(F_AND_B, DIFFUSE) = 2 cells", n == 2);
        ASSERT_TRUE("cmd_writes glMaterialfv cells distinct",
                    w[0].item_id != w[1].item_id);
        ASSERT_TRUE("cmd_writes glMaterialfv cells LIGHTING",
                    w[0].attrib_bits == GL_LIGHTING_BIT &&
                    w[1].attrib_bits == GL_LIGHTING_BIT);
    }

    /* Four-cell supersession: GL_FRONT_AND_BACK x GL_AMBIENT_AND_DIFFUSE is
     * four distinct atomic material cells. */
    {
        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE, 1, 0, 0, 1);");
        const GLCmd *cmds = repl_state_document_cmds();
        ReplAttribCellWrite w[REPL_ATTRIB_MAX_ITEMS_PER_CMD];
        int n = repl_attrib_cmd_writes(&cmds[0], NULL, w);
        ASSERT_TRUE("cmd_writes F_AND_B x AMBIENT_AND_DIFFUSE = 4 cells", n == 4);
        int distinct = 1;
        for (int i = 0; i < n; i++)
            for (int j = i + 1; j < n; j++)
                if (w[i].item_id == w[j].item_id) distinct = 0;
        ASSERT_TRUE("cmd_writes 4 material cells all distinct", distinct);
    }

    /* Collectors: repl_attrib_collect_push_saved ("what's saved" - prior
     * setters) and _pop_reverted ("what's reverted" - scoped setters). Fold
     * the source with real nested LIFO semantics. */
    {
        ReplAttribHighlightLine hl[REPL_ATTRIB_HL_MAX];
        int cur_idx = repl_attrib_bit_index(GL_CURRENT_BIT);
        int enable_idx = repl_attrib_bit_index(GL_ENABLE_BIT);
        int color_buf_idx = repl_attrib_bit_index(GL_COLOR_BUFFER_BIT);

        /* Last-setter-wins + mask filtering: only the most-recent CURRENT
         * setter, and the out-of-mask LINE setter is excluded. */
        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("glColor3f(1, 0, 0);");     /* 0: overwritten */
        editor_feed_line("glColor3f(0, 0, 1);");     /* 1: last CURRENT setter */
        editor_feed_line("glLineWidth(2);");          /* 2: LINE, out of mask */
        editor_feed_line("glPushAttrib(GL_CURRENT_BIT);"); /* 3: cursor */
        int n = repl_attrib_collect_push_saved(3, hl, REPL_ATTRIB_HL_MAX);
        ASSERT_TRUE("push_saved last-setter-wins: 1 line", n == 1);
        ASSERT_TRUE("push_saved highlights last color setter", hl[0].line_idx == 1);
        ASSERT_TRUE("push_saved bit mask = CURRENT",
                    hl[0].bit_idx_mask == (1u << cur_idx));

        /* Multi-bit union: one setter under two saved bits gets both colors. */
        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("glEnable(GL_BLEND);");                             /* 0 */
        editor_feed_line("glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT);"); /* 1 */
        n = repl_attrib_collect_push_saved(1, hl, REPL_ATTRIB_HL_MAX);
        ASSERT_TRUE("push_saved multi-bit: 1 line", n == 1);
        ASSERT_TRUE("push_saved multi-bit line", hl[0].line_idx == 0);
        ASSERT_TRUE("push_saved multi-bit unions ENABLE+COLOR_BUFFER indices",
                    hl[0].bit_idx_mask ==
                        ((1u << enable_idx) | (1u << color_buf_idx)));

        /* Completed inner pair does not leak into a later push. */
        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("glPushAttrib(GL_CURRENT_BIT);"); /* 0 */
        editor_feed_line("glColor3f(1, 0, 0);");           /* 1: reverted at 2 */
        editor_feed_line("glPopAttrib();");                /* 2 */
        editor_feed_line("glColor3f(0, 0, 1);");           /* 3: live setter */
        editor_feed_line("glPushAttrib(GL_CURRENT_BIT);"); /* 4: cursor */
        n = repl_attrib_collect_push_saved(4, hl, REPL_ATTRIB_HL_MAX);
        ASSERT_TRUE("push_saved no leak from completed inner pair: 1 line", n == 1);
        ASSERT_TRUE("push_saved sees only the live setter", hl[0].line_idx == 3);

        /* Basic pop_reverted: the body setter whose effect the pop reverts. */
        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("glColor3f(1, 0, 0);");           /* 0: baseline (saved) */
        editor_feed_line("glPushAttrib(GL_CURRENT_BIT);"); /* 1 */
        editor_feed_line("glColor3f(0, 0, 1);");           /* 2: body setter */
        editor_feed_line("glPopAttrib();");                /* 3: cursor */
        n = repl_attrib_collect_pop_reverted(3, hl, REPL_ATTRIB_HL_MAX);
        ASSERT_TRUE("pop_reverted: 1 body line", n == 1);
        ASSERT_TRUE("pop_reverted highlights the body setter", hl[0].line_idx == 2);
        ASSERT_TRUE("pop_reverted bit mask = CURRENT",
                    hl[0].bit_idx_mask == (1u << cur_idx));
        /* ...and its push counterpart highlights the prior (saved) setter. */
        n = repl_attrib_collect_push_saved(1, hl, REPL_ATTRIB_HL_MAX);
        ASSERT_TRUE("push_saved (same doc): 1 prior line", n == 1);
        ASSERT_TRUE("push_saved (same doc) highlights baseline", hl[0].line_idx == 0);

        /* Outer pop does not highlight a setter already reverted by an inner
         * pop: at the outer pop the live CURRENT writer is line 1 (inner pop
         * already rolled line 3 back), so only line 1 is reverted. */
        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("glPushAttrib(GL_CURRENT_BIT);"); /* 0: outer push */
        editor_feed_line("glColor3f(1, 0, 0);");           /* 1: outer-scope setter */
        editor_feed_line("glPushAttrib(GL_CURRENT_BIT);"); /* 2: inner push */
        editor_feed_line("glColor3f(0, 0, 1);");           /* 3: inner-scope setter */
        editor_feed_line("glPopAttrib();");                /* 4: inner pop reverts 3->1 */
        editor_feed_line("glPopAttrib();");                /* 5: cursor (outer pop) */
        n = repl_attrib_collect_pop_reverted(5, hl, REPL_ATTRIB_HL_MAX);
        ASSERT_TRUE("pop_reverted skips inner-pop-reverted setter: 1 line", n == 1);
        ASSERT_TRUE("pop_reverted highlights the outer-scope setter", hl[0].line_idx == 1);

        /* Orphan pop reports nothing. */
        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("glColor3f(1, 0, 0);");
        editor_feed_line("glPopAttrib();");
        n = repl_attrib_collect_pop_reverted(1, hl, REPL_ATTRIB_HL_MAX);
        ASSERT_TRUE("orphan pop_reverted reports nothing", n == 0);
    }

    /* Fog: glFogi/glFogf/glFogfv ride GL_FOG_BIT (each parameter its own cell),
     * and glEnable(GL_FOG) rides GL_ENABLE_BIT|GL_FOG_BIT - matching real GL,
     * where the fog enable flag lives in both bits. */
    {
        ReplAttribHighlightLine hl[REPL_ATTRIB_HL_MAX];
        ReplAttribCellWrite w[REPL_ATTRIB_MAX_ITEMS_PER_CMD];
        int fog_idx = repl_attrib_bit_index(GL_FOG_BIT);
        int n, nw;

        ASSERT_TRUE("bit_index round-trips FOG (>= 0)", fog_idx >= 0);

        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("glFogi(GL_FOG_MODE, GL_EXP2);");                    /* 0 */
        editor_feed_line("glFogf(GL_FOG_DENSITY, 0.5);");                     /* 1 */
        editor_feed_line("glFogfv(GL_FOG_COLOR, (GLfloat[]){0, 0, 0, 1});");  /* 2 */
        editor_feed_line("glEnable(GL_FOG);");                                 /* 3 */
        const GLCmd *cmds = repl_state_document_cmds();
        ASSERT_TRUE("bits_for_cmd glFogi = FOG",
                    repl_attrib_bits_for_cmd(&cmds[0]) == (unsigned)GL_FOG_BIT);
        ASSERT_TRUE("bits_for_cmd glFogf = FOG",
                    repl_attrib_bits_for_cmd(&cmds[1]) == (unsigned)GL_FOG_BIT);
        ASSERT_TRUE("bits_for_cmd glFogfv = FOG",
                    repl_attrib_bits_for_cmd(&cmds[2]) == (unsigned)GL_FOG_BIT);
        ASSERT_TRUE("bits_for_cmd glEnable(GL_FOG) = ENABLE|FOG",
                    repl_attrib_bits_for_cmd(&cmds[3]) ==
                        (unsigned)(GL_ENABLE_BIT | GL_FOG_BIT));

        /* Distinct fog parameters occupy distinct cells (density does not
         * supersede mode), all under GL_FOG_BIT. */
        nw = repl_attrib_cmd_writes(&cmds[0], NULL, w);
        unsigned mode_cell = w[0].item_id;
        ASSERT_TRUE("cmd_writes glFogi = 1 FOG cell",
                    nw == 1 && w[0].attrib_bits == (unsigned)GL_FOG_BIT);
        nw = repl_attrib_cmd_writes(&cmds[1], NULL, w);
        ASSERT_TRUE("cmd_writes glFogf = 1 FOG cell distinct from mode",
                    nw == 1 && w[0].attrib_bits == (unsigned)GL_FOG_BIT &&
                    w[0].item_id != mode_cell);

        /* push_saved(GL_FOG_BIT): three distinct fog-parameter setters plus the
         * enable line, whose cap cell rides GL_FOG_BIT too. */
        editor_feed_line("glPushAttrib(GL_FOG_BIT);");                        /* 4 */
        n = repl_attrib_collect_push_saved(4, hl, REPL_ATTRIB_HL_MAX);
        ASSERT_TRUE("push_saved(FOG): 3 params + enable = 4 lines", n == 4);

        /* pop_reverted(GL_FOG_BIT): only the body setter the pop rolls back. */
        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("glFogf(GL_FOG_DENSITY, 0.2);");   /* 0: baseline (saved) */
        editor_feed_line("glPushAttrib(GL_FOG_BIT);");       /* 1 */
        editor_feed_line("glFogf(GL_FOG_DENSITY, 0.9);");   /* 2: body setter */
        editor_feed_line("glPopAttrib();");                  /* 3: cursor */
        n = repl_attrib_collect_pop_reverted(3, hl, REPL_ATTRIB_HL_MAX);
        ASSERT_TRUE("pop_reverted(FOG): 1 body line", n == 1);
        ASSERT_TRUE("pop_reverted(FOG) highlights the body density setter",
                    hl[0].line_idx == 2);
        ASSERT_TRUE("pop_reverted(FOG) bit mask = FOG",
                    hl[0].bit_idx_mask == (1u << fog_idx));
    }

    /* repl_find_affecting_transforms: linear scope, push/pop scope,
     * load_identity reset, glut-solid cursor, non-consumer cursor. */
    {
        int xs[MAX_AFFECTING_TRANSFORMS];

        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("glTranslatef(1, 0, 0);");
        editor_feed_line("glRotatef(30, 0, 1, 0);");
        editor_feed_line("glScalef(2, 2, 2);");
        editor_feed_line("glVertex3f(0, 0, 0);");
        int n = repl_find_affecting_transforms(3, xs, MAX_AFFECTING_TRANSFORMS);
        ASSERT_TRUE("linear transforms count", n == 3);
        /* Walk is backwards, so order is rotate then translate. */
        ASSERT_TRUE("linear transforms walk-back order [0]=scale",     xs[0] == 2);
        ASSERT_TRUE("linear transforms walk-back order [1]=rotate",    xs[1] == 1);
        ASSERT_TRUE("linear transforms walk-back order [2]=translate", xs[2] == 0);

        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("glTranslatef(1, 0, 0);");
        editor_feed_line("glPushMatrix();");
        editor_feed_line("glRotatef(45, 0, 0, 1);");
        editor_feed_line("glPopMatrix();");
        editor_feed_line("glVertex3f(0, 0, 0);");
        n = repl_find_affecting_transforms(4, xs, MAX_AFFECTING_TRANSFORMS);
        ASSERT_TRUE("popped rotate excluded; translate in scope",
                    n == 1 && xs[0] == 0);

        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("glTranslatef(1, 0, 0);");
        editor_feed_line("glPushMatrix();");
        editor_feed_line("glRotatef(45, 0, 0, 1);");
        editor_feed_line("glVertex3f(0, 0, 0);");
        editor_feed_line("glPopMatrix();");
        n = repl_find_affecting_transforms(3, xs, MAX_AFFECTING_TRANSFORMS);
        ASSERT_TRUE("inside push scope sees parent + own transforms",
                    n == 2 && xs[0] == 2 && xs[1] == 0);

        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("glTranslatef(1, 0, 0);");
        editor_feed_line("glLoadIdentity();");
        editor_feed_line("glRotatef(45, 0, 0, 1);");
        editor_feed_line("glVertex3f(0, 0, 0);");
        n = repl_find_affecting_transforms(3, xs, MAX_AFFECTING_TRANSFORMS);
        ASSERT_TRUE("load_identity resets walk",
                    n == 1 && xs[0] == 2);

        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("glTranslatef(1, 0, 0);");
        editor_feed_line("glutSolidCube(0.5);");
        n = repl_find_affecting_transforms(1, xs, MAX_AFFECTING_TRANSFORMS);
        ASSERT_TRUE("glut solid is a color consumer for transforms",
                    n == 1 && xs[0] == 0);

        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("glTranslatef(1, 0, 0);");
        editor_feed_line("glColor3f(1, 0, 0);");
        n = repl_find_affecting_transforms(1, xs, MAX_AFFECTING_TRANSFORMS);
        ASSERT_TRUE("non-consumer cursor -> 0", n == 0);

        /* Function bodies are opaque from the call site, and the walk
         * stops at the enclosing FUNC_DEF when the cursor is inside. */
        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("func0() {");
        editor_feed_line("  glTranslatef(1, 0, 0);");
        editor_feed_line("  glVertex3f(0, 0, 0);");
        editor_feed_line("}");
        n = repl_find_affecting_transforms(2, xs, MAX_AFFECTING_TRANSFORMS);
        ASSERT_TRUE("inside func body sees own transforms, stops at def",
                    n == 1 && xs[0] == 1);

        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("func0() {");
        editor_feed_line("  glRotatef(45, 0, 0, 1);");
        editor_feed_line("}");
        editor_feed_line("glTranslatef(1, 0, 0);");
        editor_feed_line("glVertex3f(0, 0, 0);");
        n = repl_find_affecting_transforms(4, xs, MAX_AFFECTING_TRANSFORMS);
        ASSERT_TRUE("func body opaque from outside; outer translate only",
                    n == 1 && xs[0] == 3);
    }

    /* repl_find_affecting_transforms_flat / _for_flat_vertex: flat-accurate
     * cross-function resolution (req 4). A vertex inside a funcN body called
     * from two transformed call sites must union both call-site transform
     * source lines - the source walk above can't, because function bodies are
     * opaque from the call site. */
    {
        int xs[MAX_AFFECTING_TRANSFORMS];

        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("func0() {");          /* 0 */
        editor_feed_line("  glVertex3f(0, 0, 0);"); /* 1 */
        editor_feed_line("}");                   /* 2 */
        editor_feed_line("glPushMatrix();");     /* 3 */
        editor_feed_line("glTranslatef(1, 0, 0);"); /* 4 */
        editor_feed_line("func0();");            /* 5 */
        editor_feed_line("glPopMatrix();");      /* 6 */
        editor_feed_line("glPushMatrix();");     /* 7 */
        editor_feed_line("glTranslatef(2, 0, 0);"); /* 8 */
        editor_feed_line("func0();");            /* 9 */
        editor_feed_line("glPopMatrix();");      /* 10 */
        repl_flatten_commands(editor_state_edit_line());

        /* Source walk stops at the enclosing FUNC_DEF -> sees nothing. */
        int n_src = repl_find_affecting_transforms(1, xs, MAX_AFFECTING_TRANSFORMS);
        ASSERT_TRUE("source walk: body vertex sees no call-site transforms",
                    n_src == 0);

        /* Flat walk unions both call-site translate source lines (4 and 8). */
        int n = repl_find_affecting_transforms_flat(1, xs, MAX_AFFECTING_TRANSFORMS);
        ASSERT_TRUE("flat walk: body vertex unions both call-site translates",
                    n == 2);
        int saw4 = 0, saw8 = 0;
        for (int k = 0; k < n; k++) {
            if (xs[k] == 4) saw4 = 1;
            if (xs[k] == 8) saw8 = 1;
        }
        ASSERT_TRUE("flat union includes first call-site translate",  saw4);
        ASSERT_TRUE("flat union includes second call-site translate", saw8);

        /* Exact-flat-index helper: each expansion sees only its own scope. */
        int first_v = -1, second_v = -1;
        for (int i = 0; i < repl_state_flat_program_count(); i++) {
            const GLCmd *fc = &repl_state_flat_program_cmds()[i];
            if (fc->type == CMD_VERTEX3F && fc->src_cmd_idx == 1) {
                if (first_v < 0) first_v = i;
                else if (second_v < 0) second_v = i;
            }
        }
        ASSERT_TRUE("two flat expansions of the body vertex",
                    first_v >= 0 && second_v >= 0);
        n = repl_find_affecting_transforms_for_flat_vertex(
                first_v, xs, MAX_AFFECTING_TRANSFORMS);
        ASSERT_TRUE("first expansion: only first call-site translate",
                    n == 1 && xs[0] == 4);
        n = repl_find_affecting_transforms_for_flat_vertex(
                second_v, xs, MAX_AFFECTING_TRANSFORMS);
        ASSERT_TRUE("second expansion: only second call-site translate",
                    n == 1 && xs[0] == 8);

        /* Guards: non-consumer source line and OOB flat index -> 0. */
        ASSERT_TRUE("flat resolver: non-consumer line -> 0",
                    repl_find_affecting_transforms_flat(
                        4, xs, MAX_AFFECTING_TRANSFORMS) == 0);
        ASSERT_TRUE("flat-vertex resolver: OOB -> 0",
                    repl_find_affecting_transforms_for_flat_vertex(
                        -1, xs, MAX_AFFECTING_TRANSFORMS) == 0);
    }

    /* Top-level (non-function) vertices: the flat resolver matches the source
     * walk exactly - no regression for the common case. */
    {
        int xs[MAX_AFFECTING_TRANSFORMS];
        int fs[MAX_AFFECTING_TRANSFORMS];

        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("glTranslatef(1, 0, 0);"); /* 0 */
        editor_feed_line("glRotatef(30, 0, 1, 0);"); /* 1 */
        editor_feed_line("glVertex3f(0, 0, 0);");    /* 2 */
        repl_flatten_commands(editor_state_edit_line());
        int n_src = repl_find_affecting_transforms(2, xs, MAX_AFFECTING_TRANSFORMS);
        int n_flat = repl_find_affecting_transforms_flat(2, fs, MAX_AFFECTING_TRANSFORMS);
        ASSERT_TRUE("top-level: flat resolver matches source walk count",
                    n_src == 2 && n_flat == 2);
        int saw0 = 0, saw1 = 0;
        for (int k = 0; k < n_flat; k++) {
            if (fs[k] == 0) saw0 = 1;
            if (fs[k] == 1) saw1 = 1;
        }
        ASSERT_TRUE("top-level: flat union has translate + rotate", saw0 && saw1);
    }

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("glBegin(GL_TRIANGLES);");
    editor_feed_line("glVertex3f(0, 0, 0);");
    editor_feed_line("glVertex3f(1, 0, 0);");
    editor_feed_line("glEnd();");
    repl_flatten_commands(editor_state_edit_line());
    editor_navigate_to_line(1);
    {
        int matched = 0;
        for (int i = 0; i < repl_state_flat_program_count(); i++)
            if (repl_state_flat_program_cmds()[i].type == CMD_VERTEX3F)
                matched += repl_flat_cmd_matches_cursor(i, editor_state_edit_line());
        ASSERT_TRUE("navigate refreshes current block highlight", matched == 2);
    }

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("for(i, 0, 2) {");              /* 0 */
    editor_feed_line("glBegin(GL_TRIANGLE_STRIP);"); /* 1 */
    editor_feed_line("glVertex3f(i, 0, 0);");        /* 2 */
    editor_feed_line("glVertex3f(i, 1, 0);");        /* 3 */
    editor_feed_line("glEnd();");                    /* 4 */
    editor_feed_line("}");                           /* 5 */
    editor_feed_line("glBegin(GL_TRIANGLES);");      /* 6 */
    editor_feed_line("glVertex3f(10, 0, 0);");       /* 7 */
    editor_feed_line("glVertex3f(11, 0, 0);");       /* 8 */
    editor_feed_line("glVertex3f(12, 0, 0);");       /* 9 */
    editor_feed_line("glEnd();");                    /* 10 */
    repl_flatten_commands(7);
    {
        int begin = repl_state_flat_program_current_block_begin();
        int end = repl_state_flat_program_current_block_end();
        ASSERT_TRUE("current block after loop maps to later begin",
                    begin >= 0 &&
                    repl_state_flat_program_cmds()[begin].src_cmd_idx == 6);
        ASSERT_TRUE("current block after loop maps to later end",
                    end >= begin &&
                    repl_state_flat_program_cmds()[end].src_cmd_idx == 10);
    }

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("for(i, 0, 2) {");              /* 0 */
    editor_feed_line("glBegin(GL_TRIANGLE_STRIP);"); /* 1 */
    editor_feed_line("glVertex3f(i, 0, 0);");        /* 2 */
    editor_feed_line("glEnd();");                    /* 3 */
    editor_feed_line("}");                           /* 4 */
    editor_feed_line("func0 {");                     /* 5 */
    editor_feed_line("glBegin(GL_LINES);");          /* 6 */
    editor_feed_line("glVertex3f(0, 0, 0);");        /* 7 */
    editor_feed_line("glVertex3f(0, 1, 0);");        /* 8 */
    editor_feed_line("glEnd();");                    /* 9 */
    editor_feed_line("}");                           /* 10 */
    editor_feed_line("func0();");                    /* 11 */
    /* Function definitions are promoted before earlier top-level commands:
     * final source line 2 is the first function-body vertex, while the loop
     * still expands before the top-level call in the flat stream. */
    repl_flatten_commands(2);
    {
        int begin = repl_state_flat_program_current_block_begin();
        int end = repl_state_flat_program_current_block_end();
        ASSERT_TRUE("function block after loop maps to function begin",
                    begin >= 0 &&
                    repl_state_flat_program_cmds()[begin].src_cmd_idx == 1);
        ASSERT_TRUE("function block after loop maps to function end",
                    end >= begin &&
                    repl_state_flat_program_cmds()[end].src_cmd_idx == 4);
    }

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("func0(depth) {");
    editor_feed_line("if(depth <= 0) {");
    editor_feed_line("glVertex3f(0, 0, 0);");
    editor_feed_line("}");
    editor_feed_line("if(depth > 0) {");
    editor_feed_line("glVertex3f(depth, 0, 0);");
    editor_feed_line("func0(depth - 1);");
    editor_feed_line("}");
    editor_feed_line("}");
    editor_feed_line("func0(3);");
    repl_flatten_commands(editor_state_edit_line());
    ASSERT_TRUE("recursive flatten count", repl_state_flat_program_count() == 4);
    ASSERT_TRUE("recursive first x", fabsf(repl_state_flat_program_cmds()[0].args[0] - 3.0f) < 1e-6f);
    ASSERT_TRUE("recursive second x", fabsf(repl_state_flat_program_cmds()[1].args[0] - 2.0f) < 1e-6f);
    ASSERT_TRUE("recursive third x", fabsf(repl_state_flat_program_cmds()[2].args[0] - 1.0f) < 1e-6f);
    ASSERT_TRUE("recursive base x", fabsf(repl_state_flat_program_cmds()[3].args[0] - 0.0f) < 1e-6f);
    /* call_depth climbs with each recursive entry - func_scope_mask cannot
     * express this since every frame reuses func0's single scope bit. */
    ASSERT_TRUE("recursive call_depth ladder 1", repl_state_flat_program_cmds()[0].call_depth == 1);
    ASSERT_TRUE("recursive call_depth ladder 2", repl_state_flat_program_cmds()[1].call_depth == 2);
    ASSERT_TRUE("recursive call_depth ladder 3", repl_state_flat_program_cmds()[2].call_depth == 3);
    ASSERT_TRUE("recursive call_depth base 4", repl_state_flat_program_cmds()[3].call_depth == 4);

    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("func0(n) {");
    editor_feed_line("if(n <= 0) {");
    editor_feed_line("glVertex3f(0, 0, 0);");
    editor_feed_line("}");
    editor_feed_line("if(n > 0) {");
    editor_feed_line("glVertex3f(n, 0, 0);");
    editor_feed_line("func1(n - 1);");
    editor_feed_line("}");
    editor_feed_line("}");
    editor_feed_line("func1(n) {");
    editor_feed_line("if(n <= 0) {");
    editor_feed_line("glVertex3f(-10, 0, 0);");
    editor_feed_line("}");
    editor_feed_line("if(n > 0) {");
    editor_feed_line("glVertex3f(-n, 0, 0);");
    editor_feed_line("func0(n - 1);");
    editor_feed_line("}");
    editor_feed_line("}");
    editor_feed_line("func0(2);");
    repl_flatten_commands(editor_state_edit_line());
    ASSERT_TRUE("mutual recursion flatten count", repl_state_flat_program_count() == 3);
    ASSERT_TRUE("mutual recursion first x", fabsf(repl_state_flat_program_cmds()[0].args[0] - 2.0f) < 1e-6f);
    ASSERT_TRUE("mutual recursion second x", fabsf(repl_state_flat_program_cmds()[1].args[0] - (-1.0f)) < 1e-6f);
    ASSERT_TRUE("mutual recursion base x", fabsf(repl_state_flat_program_cmds()[2].args[0] - 0.0f) < 1e-6f);

    /* Runaway recursion (depth limit guard) */
    glr_ctrl_reset_all(); declare_test_vars();
    g_status[0] = '\0';
    editor_feed_line("func0(n) {");
    editor_feed_line("func0(n + 1);");
    editor_feed_line("}");
    editor_feed_line("func0(0);");
    repl_flatten_commands(editor_state_edit_line());
    ASSERT_TRUE("runaway recursion emits no flat cmds", repl_state_flat_program_count() == 0);
    ASSERT_TRUE("runaway recursion specifically hits depth limit",
                strstr(g_status, "depth limit") != NULL);
    ASSERT_TRUE("runaway recursion does not hit visit budget",
                strstr(g_status, "visit budget") == NULL);

    /* Runaway loops (visit budget limit guard) */
    glr_ctrl_reset_all(); declare_test_vars();
    g_status[0] = '\0';
    editor_feed_line("for(i, 0, 1000) {");
    editor_feed_line("for(j, 0, 1000) {");
    editor_feed_line("// comment");
    editor_feed_line("}");
    editor_feed_line("}");
    repl_flatten_commands(editor_state_edit_line());
    ASSERT_TRUE("runaway loops emit no flat cmds", repl_state_flat_program_count() == 0);
    ASSERT_TRUE("runaway loops specifically hit visit budget",
                strstr(g_status, "visit budget") != NULL);
    ASSERT_TRUE("runaway loops do not hit depth limit",
                strstr(g_status, "depth limit") == NULL);

    /* Regression: a second definition of func<N> is rejected with a
     * status message instead of silently creating a duplicate that the
     * flattener would ignore. */
    glr_ctrl_reset_all(); declare_test_vars();
    g_status[0] = '\0';
    editor_feed_line("func0 {");
    editor_feed_line("glVertex3f(1, 2, 3);");
    editor_feed_line("}");
    int dupe_cmd_count_before = repl_state_document_count();
    editor_feed_line("func0(y) {");
    ASSERT_TRUE("duplicate func def rejected: cmd count unchanged",
                repl_state_document_count() == dupe_cmd_count_before);
    ASSERT_TRUE("duplicate func def rejected: status names func0",
                strstr(g_status, "func0 already defined") != NULL);

    /* Cursor on the existing def: "overwrite" path, still allowed. */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("func0 {");
    editor_feed_line("glVertex3f(1, 2, 3);");
    editor_feed_line("}");
    editor_state_edit_line_set(0);
    editor_insert_mode_set(0);
    g_status[0] = '\0';
    editor_feed_line("func0(z) {");
    ASSERT_TRUE("func def overwrite: still CMD_FUNC_DEF",
                repl_state_document_cmds()[0].type == CMD_FUNC_DEF);
    ASSERT_TRUE("func def overwrite: header keeps new param",
                strstr(editor_buffer_line(0) ? editor_buffer_line(0) : "", "z") != NULL);
    ASSERT_TRUE("func def overwrite: status not a duplicate rejection",
                strstr(g_status, "already defined") == NULL);

    /* Function argument count mismatch on alias name */
    {
        glr_ctrl_reset_all(); declare_test_vars();
        repl_func_alias_clear_all();
        g_status[0] = '\0';
        editor_feed_line("drawCube(x) {");
        editor_feed_line("glVertex3f(x, 0, 0);");
        editor_feed_line("}");
        editor_feed_line("drawCube(1, 2);");
        repl_flatten_commands(editor_state_edit_line());
        ASSERT_TRUE("argument count mismatch status names the alias drawCube",
                    strstr(g_status, "drawCube expects 1 args, got 2") != NULL);
    }

    /* Function argument count mismatch with no alias name */
    {
        glr_ctrl_reset_all(); declare_test_vars();
        repl_func_alias_clear_all();
        g_status[0] = '\0';
        editor_feed_line("func0(x) {");
        editor_feed_line("glVertex3f(x, 0, 0);");
        editor_feed_line("}");
        editor_feed_line("func0(1, 2);");
        repl_flatten_commands(editor_state_edit_line());
        ASSERT_TRUE("argument count mismatch status names func0",
                    strstr(g_status, "func0 expects 1 args, got 2") != NULL);
    }

    /* Regression: calling func<N> with no definition is rejected at
     * commit time, the same way `x = 1;` is rejected before `float x;`
     * is declared.  Call is never added to repl_state_document_cmds() and status names the
     * function. */
    glr_ctrl_reset_all(); declare_test_vars();
    g_status[0] = '\0';
    int pre_call_cmd_count = repl_state_document_count();
    editor_feed_line("func5();");
    ASSERT_TRUE("undefined top-level call: not added to repl_state_document_cmds()",
                repl_state_document_count() == pre_call_cmd_count);
    ASSERT_TRUE("undefined top-level call: status names func5",
                strstr(g_status, "func5") != NULL);
    ASSERT_TRUE("undefined top-level call: status says undefined",
                strstr(g_status, "undefined function") != NULL);

    /* Same call accepted once the definition exists. */
    editor_feed_line("func5 {");
    editor_feed_line("glVertex3f(0, 0, 0);");
    editor_feed_line("}");
    int pre_retry_cmd_count = repl_state_document_count();
    g_status[0] = '\0';
    editor_feed_line("func5();");
    ASSERT_TRUE("defined top-level call: commit adds a CMD_CALL",
                repl_state_document_count() == pre_retry_cmd_count + 1);
    ASSERT_TRUE("defined top-level call: last cmd is CMD_CALL",
                repl_state_document_cmds()[repl_state_document_count() - 1].type == CMD_CALL);
    repl_flatten_commands(editor_state_edit_line());
    ASSERT_TRUE("defined top-level call: flat body expands",
                repl_state_flat_program_count() == 1 && repl_state_flat_program_cmds()[0].type == CMD_VERTEX3F);

    /* Forward references inside a function body are still allowed so
     * mutual recursion keeps working.  func0's body calls func1 before
     * func1 is defined; top-level `func0(2)` only commits after both
     * defs exist. */
    glr_ctrl_reset_all(); declare_test_vars();
    editor_feed_line("func0(n) {");
    editor_feed_line("if(n > 0) {");
    editor_feed_line("glVertex3f(n, 0, 0);");
    editor_feed_line("func1(n - 1);");   /* forward ref inside body */
    editor_feed_line("}");
    editor_feed_line("}");
    editor_feed_line("func1(n) {");
    editor_feed_line("if(n > 0) {");
    editor_feed_line("glVertex3f(-n, 0, 0);");
    editor_feed_line("func0(n - 1);");
    editor_feed_line("}");
    editor_feed_line("}");
    int pre_mutual_call_count = repl_state_document_count();
    g_status[0] = '\0';
    editor_feed_line("func0(2);");
    ASSERT_TRUE("mutual recursion: top-level call accepted",
                repl_state_document_count() == pre_mutual_call_count + 1 &&
                repl_state_document_cmds()[repl_state_document_count() - 1].type == CMD_CALL);
    repl_flatten_commands(editor_state_edit_line());
    ASSERT_TRUE("mutual recursion: flatten reaches base case",
                repl_state_flat_program_count() > 0);

    /* Regression: commands marked CMD_TYPE_SPEC_NOT_IN_BEGIN in
     * src/repl/command_spec.c must be rejected at commit time when
     * source-scope says the cursor sits inside a glBegin/glEnd block.
     * Representative CMD_TYPE_SPEC commands (vertex/normal/color/etc.)
     * must still commit. Before this fix the executor defensively
     * glEnd()ed the begin block for not-in-begin commands and never
     * reopened it, silently dropping every subsequent glVertex inside
     * the same flat-stream iteration of a for-loop. The parser is now
     * the gate. */
    {
        static const struct {
            const char *line;
            const char *name_substr;
        } not_in_begin_cases[] = {
            { "glBegin(GL_LINES);",                                          "glBegin" },
            { "glPointSize(2);",                                             "glPointSize" },
            { "glLineWidth(2);",                                             "glLineWidth" },
            { "glPointParameterfv(GL_POINT_DISTANCE_ATTENUATION, 1, 0, 0);", "glPointParameterfv" },
            { "glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);",          "glBlendFunc" },
            { "glClearColor(0, 0, 0, 1);",                                   "glClearColor" },
            { "glDepthMask(GL_TRUE);",                                       "glDepthMask" },
            { "glutSolidTorus(0.1, 0.5, 8, 8);",                             "glutSolidTorus" },
            { "glutSolidCube(1);",                                           "glutSolidCube" },
            { "glutSolidSphere(1, 8, 8);",                                   "glutSolidSphere" },
            { "glutSolidTeapot(1);",                                         "glutSolidTeapot" },
            { "glutSolidCone(1, 1, 8, 8);",                                  "glutSolidCone" },
            { "glRasterPos3f(0, 0, 0);",                                     "glRasterPos3f" },
            { "label(\"hi\");",                                              "label" },
            { "glClearStencil(3);",                                          "glClearStencil" },
            { "glPushAttrib(GL_CURRENT_BIT);",                               "glPushAttrib" },
            { "glPopAttrib();",                                              "glPopAttrib" },
            { "gluBegin(GLU_POLYGON);",                                      "gluTessBeginPolygon" },
        };
        int case_count = (int)(sizeof(not_in_begin_cases) / sizeof(not_in_begin_cases[0]));
        for (int i = 0; i < case_count; i++) {
            glr_ctrl_reset_all(); declare_test_vars();
            editor_feed_line("glBegin(GL_TRIANGLES);");
            int before = repl_state_document_count();
            g_status[0] = '\0';
            editor_feed_line(not_in_begin_cases[i].line);
            char label[160];

            snprintf(label, sizeof(label),
                     "not-in-begin %s: line rejected, doc count unchanged",
                     not_in_begin_cases[i].name_substr);
            ASSERT_TRUE(label, repl_state_document_count() == before);

            snprintf(label, sizeof(label),
                     "not-in-begin %s: status names the command",
                     not_in_begin_cases[i].name_substr);
            ASSERT_TRUE(label,
                strstr(g_status, not_in_begin_cases[i].name_substr) != NULL);

            snprintf(label, sizeof(label),
                     "not-in-begin %s: status mentions glBegin/glEnd",
                     not_in_begin_cases[i].name_substr);
            ASSERT_TRUE(label, strstr(g_status, "glBegin/glEnd") != NULL);
        }
    }

    /* And the inverse: representative CMD_TYPE_SPEC commands (the
     * standard "real GL would actually accept" set plus a few that the
     * REPL just doesn't bother rejecting) still commit cleanly inside
     * a glBegin block. */
    {
        static const struct {
            const char *line;
            const char *name;
            CmdType     expected_type;
        } in_begin_cases[] = {
            { "glVertex3f(0, 0, 0);",                       "glVertex3f",   CMD_VERTEX3F },
            { "glVertex2f(0, 0);",                          "glVertex2f",   CMD_VERTEX2F },
            { "glNormal3f(0, 0, 1);",                       "glNormal3f",   CMD_NORMAL3F },
            { "glColor3f(1, 0, 0);",                        "glColor3f",    CMD_COLOR3F },
            { "glColor4f(1, 0, 0, 1);",                     "glColor4f",    CMD_COLOR4F },
            { "glMaterialfv(GL_FRONT, GL_SHININESS, 32);",  "glMaterialfv", CMD_MATERIALFV },
        };
        int case_count = (int)(sizeof(in_begin_cases) / sizeof(in_begin_cases[0]));
        for (int i = 0; i < case_count; i++) {
            glr_ctrl_reset_all(); declare_test_vars();
            editor_feed_line("glBegin(GL_TRIANGLES);");
            int before = repl_state_document_count();
            g_status[0] = '\0';
            editor_feed_line(in_begin_cases[i].line);
            char label[160];

            snprintf(label, sizeof(label),
                     "in-begin %s: doc grew by one",
                     in_begin_cases[i].name);
            ASSERT_TRUE(label, repl_state_document_count() == before + 1);

            snprintf(label, sizeof(label),
                     "in-begin %s: committed type matches",
                     in_begin_cases[i].name);
            ASSERT_TRUE(label,
                repl_state_document_cmds()[before].type
                    == in_begin_cases[i].expected_type);

            snprintf(label, sizeof(label),
                     "in-begin %s: no begin-scope rejection in status",
                     in_begin_cases[i].name);
            ASSERT_TRUE(label,
                strstr(g_status, "not valid inside glBegin") == NULL);
        }
    }

    /* Regression: pasting into an Enter-created *virtual* blank line
     * (insert mode, no doc mutation) must not leave the input buffer
     * pre-loaded with the *following* line's text while still in
     * insert mode. That made the code panel render a phantom copy of
     * the following line and materialized a real duplicate on the next
     * commit. (clipboard.c paste tail; saved_insert restore.) */
    {
        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("glEnable(GL_BLEND);");
        editor_feed_line("glutSolidSphere(1, 20, 20);");
        editor_feed_line("glDepthMask(GL_TRUE);");
        ASSERT_TRUE("paste-vblank: initial doc count",
                    repl_state_document_count() == 3);

        /* Copy line 0 (glEnable) onto the line clipboard. */
        editor_navigate_to_line(0);
        editor_clipboard_copy_current();

        /* Navigate onto glutSolidSphere (line 1); Enter opens a
         * virtual blank below it (insert mode, no doc mutation). */
        editor_navigate_to_line(1);
        editor_handle_key('\r', 0, 0);
        ASSERT_TRUE("paste-vblank: Enter sets insert mode",
                    editor_insert_mode());
        ASSERT_TRUE("paste-vblank: Enter did not mutate doc",
                    repl_state_document_count() == 3);

        /* Paste the clipboard line into the virtual blank. */
        editor_clipboard_paste_current();

        ASSERT_TRUE("paste-vblank: exactly one line inserted",
                    repl_state_document_count() == 4);
        ASSERT_TRUE("paste-vblank: glDepthMask not duplicated in doc",
                    repl_state_document_cmds()[3].type == CMD_DEPTH_MASK &&
                    repl_state_document_cmds()[2].type != CMD_DEPTH_MASK);
        /* Core fix: if paste left us in insert mode, the input buffer
         * must be empty - not pre-loaded with glDepthMask's text. */
        if (editor_insert_mode())
            ASSERT_TRUE("paste-vblank: insert-mode input buffer is clean",
                        editor_state_input().input_len == 0);

        /* The user's next keystroke is a commit. Pre-fix this
         * materialized the staged glDepthMask into a real duplicate. */
        editor_handle_key('\r', 0, 0);
        ASSERT_TRUE("paste-vblank: commit after paste adds no duplicate",
                    repl_state_document_count() == 4);
    }

    /* editor_clipboard_copy_current_with_result() /
     * editor_clipboard_cut_current_with_result(): the web build's OS-clipboard
     * bridge (src/app/glr_web_io.c) needs to know whether a fresh payload was
     * actually produced before it exports EditorClipboardState, so a blocked
     * copy/cut doesn't leak a stale clipboard. The void wrappers below must
     * keep behaving identically (checked incidentally by every other
     * clipboard test in this file, which still call them). */
    {
        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("glEnable(GL_BLEND);");
        editor_feed_line("glDisable(GL_BLEND);");

        /* Real current line, no selections: copy succeeds. */
        editor_navigate_to_line(0);
        ASSERT_TRUE("copy-result: current line succeeds",
                    editor_clipboard_copy_current_with_result() == 1);
        ASSERT_TRUE("copy-result: kind is LINES",
                    editor_state_clipboard_kind() == EDITOR_CLIPBOARD_LINES);

        /* Insert mode with no input selection: copy is a documented no-op. */
        editor_handle_key('\r', 0, 0);
        ASSERT_TRUE("copy-result: insert mode set", editor_insert_mode());
        ASSERT_TRUE("copy-result: insert-mode no-op returns 0",
                    editor_clipboard_copy_current_with_result() == 0);

        /* Input-buffer character selection wins over line-range and
         * succeeds even mid-line-edit. */
        editor_handle_key(27 /* Esc */, 0, 0);
        editor_input_set_text("glVertex3f");
        editor_cursor_pos_set(4);
        editor_input_anchor_set(0);
        ASSERT_TRUE("copy-result: input selection active",
                    editor_input_selection_active());
        ASSERT_TRUE("copy-result: input-selection copy succeeds",
                    editor_clipboard_copy_current_with_result() == 1);
        ASSERT_TRUE("copy-result: kind is INPUT_TEXT",
                    editor_state_clipboard_kind() == EDITOR_CLIPBOARD_INPUT_TEXT);
        editor_input_set_text("");

        /* A line-range selection over a float decl is guarded - copy/cut
         * must both report 0, and cut must not touch the document. New
         * this decl is inserted at the top of non-decl code (see
         * CMD_VAR_DECLARE's placement rule), pushing the two lines above
         * to indices 1 and 2. */
        editor_feed_line("float m = 4;");
        int decl_idx = 0;
        int doc_count_before_guard = repl_state_document_count();
        editor_selection_start(decl_idx);
        editor_selection_set_end(decl_idx);
        ASSERT_TRUE("copy-result: var-decl copy is blocked",
                    editor_clipboard_copy_current_with_result() == 0);

        editor_selection_start(decl_idx);
        editor_selection_set_end(decl_idx);
        ASSERT_TRUE("cut-result: var-decl cut is blocked",
                    editor_clipboard_cut_current_with_result() == 0);
        ASSERT_TRUE("cut-result: blocked cut left doc untouched",
                    repl_state_document_count() == doc_count_before_guard);

        /* Real current line (the non-decl glEnable at index 1, not the
         * still-selected decl at 0), no selection: cut succeeds and
         * deletes. Clear the line-range selection left over from the
         * blocked attempts above first - cut prioritizes an active
         * selection over the cursor's current line. */
        editor_selection_clear_line_range();
        int doc_count_before_cut = repl_state_document_count();
        editor_navigate_to_line(1);
        ASSERT_TRUE("cut-result: current line succeeds",
                    editor_clipboard_cut_current_with_result() == 1);
        ASSERT_TRUE("cut-result: doc shrank by one",
                    repl_state_document_count() == doc_count_before_cut - 1);
    }

    /* EditorClipboardHostBridge: the OS-clipboard seam the native builds
     * install (src/app/glr_clipboard.c). Driven here with a fake bridge, so
     * the behavior is pinned without a system clipboard in the loop. */
    {
        glr_ctrl_reset_all(); declare_test_vars();
        editor_feed_line("glEnable(GL_BLEND);");
        editor_feed_line("glDisable(GL_BLEND);");

        clipboard_bridge_reset();
        editor_clipboard_install_host_bridge(&g_test_clipboard_bridge);

        /* Copy mirrors the payload out. */
        editor_navigate_to_line(0);
        editor_clipboard_copy_current();
        ASSERT_TRUE("bridge: copy published once",
                    g_bridge_publish_count == 1);
        ASSERT_TRUE("bridge: published text is the copied line",
                    strstr(g_bridge_published, "glEnable(GL_BLEND);") != NULL);

        /* A blocked copy must leave the OS clipboard alone: whatever the
         * user has out there is not ours to overwrite on a no-op. */
        editor_handle_key('\r', 0, 0);        /* insert mode, no selection */
        editor_clipboard_copy_current();
        ASSERT_TRUE("bridge: blocked copy publishes nothing",
                    g_bridge_publish_count == 1);
        editor_handle_key(27 /* Esc */, 0, 0);

        /* Nothing new outside (poll returns NULL): paste uses the internal
         * payload, which is what preserves its kind and line range. */
        int count_before = repl_state_document_count();
        g_bridge_external = NULL;
        editor_navigate_to_line(repl_state_document_count() - 1);
        editor_clipboard_paste_current();
        ASSERT_TRUE("bridge: paste with no external change inserts the copy",
                    repl_state_document_count() == count_before + 1);

        /* Foreign multi-line text is adopted and pasted as source lines. */
        count_before = repl_state_document_count();
        g_bridge_external = "glShadeModel(GL_FLAT);\nglDepthMask(GL_FALSE);";
        editor_clipboard_paste_current();
        ASSERT_TRUE("bridge: external multi-line paste inserts both lines",
                    repl_state_document_count() == count_before + 2);

        /* A trailing newline must not add an empty command (which would
         * fail the whole paste as an unparseable line). */
        count_before = repl_state_document_count();
        g_bridge_external = "glPointSize(3);\n";
        editor_clipboard_paste_current();
        ASSERT_TRUE("bridge: trailing newline adds exactly one line",
                    repl_state_document_count() == count_before + 1);

        editor_clipboard_install_host_bridge(NULL);
    }

    printf("repl_core_commit: %d/%d passed\n", g_harness.passed, g_harness.run);
    return (g_harness.run == g_harness.passed) ? 0 : 1;
}
