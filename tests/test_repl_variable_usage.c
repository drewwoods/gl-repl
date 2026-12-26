/*
 * tests/test_repl_variable_usage.c -- which rows each global reaches.
 *
 * The hand-written cases spell the expected answer as one character per
 * document row, so an overbroad mark fails as loudly as a missing one:
 *
 *   N  the row names the variable
 *   a  the row is affected by it without naming it
 *   .  neither
 *
 * The catalog case is the independent check. It nudges each variable of each
 * shipped scene, flattens again, and requires every row whose flat commands
 * changed to be marked - flatten knows nothing about this analysis, so the
 * two can only agree by both being right.
 */
#include "app/glr_ctrl.h"
#include "editor/commit.h"
#include "editor/input.h"
#include "editor/state.h"
#include "repl/apply.h"
#include "repl/compile.h"
#include "repl/eval.h"
#include "repl/example_loader.h"
#include "repl/examples.h"
#include "repl/pipeline.h"
#include "repl/state.h"
#include "repl/state_owners.h"
#include "repl/variable_usage.h"

#include "support/test_harness.h"
#include <stdio.h>
#include <string.h>

static TestHarness g_harness = TEST_HARNESS_INIT;

#define ASSERT_TRUE(label, cond) do { \
    TEST_ASSERT_TRUE(&g_harness, label, cond); \
} while (0)

#define ASSERT_INT(label, got, exp) do { \
    TEST_ASSERT_INT(&g_harness, label, got, exp); \
} while (0)

#define ASSERT_STR(label, got, exp) do { \
    TEST_ASSERT_STR(&g_harness, label, got, exp); \
} while (0)

#define COUNT_OF(a) ((int)(sizeof(a) / sizeof((a)[0])))

static void load_scene(const char *const *lines, int count) {
    glr_ctrl_reset_all();
    for (int i = 0; i < count; i++)
        editor_feed_line(lines[i]);
}

static const char *marks_for(const char *name) {
    static char marks[MAX_EDITOR_COMMANDS + 1];
    const ReplVariableUsage *usage = repl_variable_usage_live();
    int slot = repl_eval_find_predef_var_idx(name);
    ReplExprDepMask bit;

    if (slot < 0)
        return "(no such variable)";
    bit = (ReplExprDepMask)1u << slot;
    for (int i = 0; i < usage->count; i++)
        marks[i] = (usage->named[i] & bit) ? 'N'
                 : (usage->affected[i] & bit) ? 'a' : '.';
    marks[usage->count] = '\0';
    return marks;
}

static void test_direct_and_derived(void) {
    printf("--- direct and derived ---\n");
    const char *lines[] = {
        "float angle;",
        "angle = t*20;",
        "glRotatef(angle, 0, 1, 0);",
        "glScalef(1, 1, 1);",
        "label(\"t = %f\", angle); // t",
    };
    load_scene(lines, COUNT_OF(lines));
    ASSERT_STR("t reaches the rotation through angle", marks_for("t"), ".Na.a");
    /* The case flatten's root masks cannot answer: `angle` is assigned, so
     * its readers' roots are {t} alone. */
    ASSERT_STR("an assigned variable's readers are its uses",
               marks_for("angle"), "NNN.N");
}

/* Reusing a scratch global must not carry an earlier value past the
 * assignment that replaced it. */
static void test_reassignment_ends_reach(void) {
    printf("--- reassignment ---\n");
    const char *lines[] = {
        "float a, n;",
        "a = t;",
        "glPointSize(a);",
        "a = n;",
        "glLineWidth(a);",
    };
    load_scene(lines, COUNT_OF(lines));
    ASSERT_STR("t stops at the reassignment", marks_for("t"), ".Na..");
    ASSERT_STR("n starts there", marks_for("n"), "N..Na");
}

/* A global keeps its value into the next frame, so a read above the
 * assignment still sees it. */
static void test_value_carries_across_frames(void) {
    printf("--- across frames ---\n");
    const char *lines[] = {
        "float a, n;",
        "glPointSize(a);",
        "a = a + n;",
    };
    load_scene(lines, COUNT_OF(lines));
    ASSERT_STR("n reaches last frame's reader", marks_for("n"), "NaN");
}

static void test_conditions(void) {
    printf("--- conditions ---\n");
    const char *lines[] = {
        "float x;",
        "x = 1;",
        "if(t > 5) {",
        "glPointSize(2);",
        "x = 2;",
        "} else {",
        "glPointSize(3);",
        "}",
        "glLineWidth(x);",
        "glScalef(1, 1, 1);",
    };
    load_scene(lines, COUNT_OF(lines));
    ASSERT_STR("t decides both arms and what they assigned",
               marks_for("t"), "..Naaaa.a.");
}

static void test_loops(void) {
    printf("--- loops ---\n");
    const char *lines[] = {
        "float n, sum, step;",
        "sum = 0;",
        "for(i, 0, n) {",
        "glVertex3f(i, sum, 0);",
        "sum = sum + step;",
        "}",
        "glPointSize(sum);",
        "glLineWidth(1);",
    };
    load_scene(lines, COUNT_OF(lines));
    ASSERT_STR("a bound reaches the body and what it accumulates",
               marks_for("n"), "N.Naa.a.");
    ASSERT_STR("a value added late in the body reaches the next iteration",
               marks_for("step"), "N..aN.a.");
}

static void test_jumps(void) {
    printf("--- jumps ---\n");
    const char *lines[] = {
        "float limit, x;",
        "for(i, 0, 10) {",
        "glPointSize(i);",
        "if(i > limit) {",
        "break;",
        "}",
        "glLineWidth(1);",
        "}",
        "glScalef(1, 1, 1);",
    };
    load_scene(lines, COUNT_OF(lines));
    ASSERT_STR("a break decides the rest of the loop, not what follows it",
               marks_for("limit"), "N.aNa.a..");

    /* The value `x` holds at the break is one the loop can leave with. */
    const char *carried[] = {
        "float n, x;",
        "for(i, 0, 10) {",
        "x = n;",
        "if(i > 3) {",
        "break;",
        "}",
        "x = 0;",
        "}",
        "glPointSize(x);",
    };
    load_scene(carried, COUNT_OF(carried));
    ASSERT_STR("a break carries its state out of the loop",
               marks_for("n"), "N.N.....a");
}

static void test_functions(void) {
    printf("--- functions ---\n");
    const char *lines[] = {
        "float size, tint, out;",
        "func0(a, b) {",
        "float half;",
        "half = a/2;",
        "glPointSize(half);",
        "glLineWidth(b);",
        "out = b;",
        "}",
        "func1(size) {",
        "glPointSize(size);",
        "}",
        "func0(size, tint);",
        "func1(3);",
        "glTranslatef(out, 0, 0);",
    };
    load_scene(lines, COUNT_OF(lines));
    /* func1's parameter shadows the global of the same name. */
    ASSERT_STR("an argument reaches only its own parameter",
               marks_for("size"), "N..aa......N..");
    ASSERT_STR("a global the callee assigns carries back out",
               marks_for("tint"), "N....aa....N.a");
}

/* A global a function never assigns passes through its call sites
 * untouched, so one caller's value must not turn up after another's call. */
static void test_calls_do_not_mix_callers(void) {
    printf("--- call sites stay apart ---\n");
    const char *lines[] = {
        "float x, n;",
        "func0(a) {",
        "glPointSize(a);",
        "}",
        "x = n;",
        "func0(1);",
        "x = 0;",
        "func0(2);",
        "glLineWidth(x);",
    };
    load_scene(lines, COUNT_OF(lines));
    ASSERT_STR("n does not leak through func0", marks_for("n"), "N...N....");
}

static void test_recursion(void) {
    printf("--- recursion ---\n");
    const char *lines[] = {
        "float depth, spread;",
        "func0(n, w) {",
        "if(n <= 0) {",
        "return;",
        "}",
        "glTranslatef(w, 0, 0);",
        "func0(n - 1, w*spread);",
        "}",
        "func0(depth, 1);",
        "glPointSize(2);",
    };
    load_scene(lines, COUNT_OF(lines));
    ASSERT_STR("an early return decides the rest of the body",
               marks_for("depth"), "N.aa.aa.N.");
    ASSERT_STR("an argument reaches the frames below",
               marks_for("spread"), "N....aN...");
}

static void test_scratch_arrays(void) {
    printf("--- scratch arrays ---\n");
    const char *lines[] = {
        "float n;",
        "A[0] = t;",
        "A[1] = n;",
        "glPointSize(A[0]);",
        "glLineWidth(A[1]);",
        "B[0] = {1, t, 3};",
        "glPointSize(B[1]);",
        "glLineWidth(B[2]);",
        "for(i, 0, 2) {",
        "glPointSize(A[i]);",
        "}",
        "A[0] = 1;",
        "A[1] = 1;",
    };
    load_scene(lines, COUNT_OF(lines));
    ASSERT_STR("literal subscripts keep cells apart, others read them all",
               marks_for("t"), ".N.a.Na..a...");
    ASSERT_STR("n's cell", marks_for("n"), "N.N.a....a...");
}

static void test_iterator_shadows_global(void) {
    printf("--- shadowing iterator ---\n");
    const char *lines[] = {
        "float i;",
        "for(i, 0, 3) {",
        "glPointSize(i);",
        "}",
        "glLineWidth(i);",
    };
    load_scene(lines, COUNT_OF(lines));
    ASSERT_STR("only the read outside the loop is the global",
               marks_for("i"), "N...N");
}

/* Declaring a local over an existing global retargets the function's older
 * assignments without rewriting the slot they were committed with. */
static void test_local_declared_over_assigned_global(void) {
    printf("--- retargeting local ---\n");
    const char *lines[] = {
        "static float x;",
        "func0() {",
        "x = t;",
        "glPointSize(x);",
        "}",
        "x = 1;",
        "func0();",
        "glLineWidth(x);",
    };
    ReplCompileContext ctx;
    ReplCompiledChange change;
    char err[REPL_STATUS_TEXT_MAX];

    load_scene(lines, COUNT_OF(lines));
    ASSERT_STR("the function assigns the global", marks_for("t"), "..Na...a");

    editor_state_edit_line_set(2);
    editor_insert_mode_set(0);
    editor_input_set_text("float x;");
    ctx = repl_compile_context_from_live(2);
    ASSERT_INT("the local compiles",
               repl_compile_float_decl("float x;", &ctx, &change, err,
                                       sizeof(err)), REPL_COMPILE_OK);
    ASSERT_INT("and commits",
               editor_commit_apply_external_change(&change, 0, 0), 1);
    ASSERT_STR("then the local, which stays inside", marks_for("t"),
               "...Na....");
    ASSERT_STR("the global keeps its own reader", marks_for("x"),
               "N.....N.N");
}

/* Conditions on a jump count for the rows above it too: a loop's next
 * iteration runs only because the jump was not taken. */
static void test_return_inside_loops(void) {
    printf("--- return inside loops ---\n");
    const char *lines[] = {
        "float limit;",
        "for(i, 0, 10) {",
        "glPointSize(i);",
        "if(i > limit) {",
        "return;",
        "}",
        "}",
        "glLineWidth(1);",
    };
    load_scene(lines, COUNT_OF(lines));
    ASSERT_STR("the body and everything after", marks_for("limit"),
               "N.aNa..a");

    const char *nested[] = {
        "float limit;",
        "for(i, 0, 10) {",
        "glPointSize(i);",
        "for(j, 0, 10) {",
        "glLineWidth(j);",
        "if(j > limit) {",
        "return;",
        "}",
        "}",
        "}",
    };
    load_scene(nested, COUNT_OF(nested));
    ASSERT_STR("the enclosing loop's body as well", marks_for("limit"),
               "N.aaaNa...");
}

/* Only one arm runs, so what one of them jumps on is nothing to the others -
 * until a loop comes round again. */
static void test_jump_in_a_sibling_arm(void) {
    printf("--- sibling arms ---\n");
    const char *lines[] = {
        "float a, b;",
        "if(a > 0) {",
        "if(b > 0) {",
        "return;",
        "}",
        "glScalef(1, 1, 1);",
        "} else {",
        "glPointSize(1);",
        "}",
        "glLineWidth(1);",
    };
    load_scene(lines, COUNT_OF(lines));
    ASSERT_STR("the else arm does not depend on b", marks_for("b"),
               "N.Na.a...a");
    ASSERT_STR("but it does on a", marks_for("a"), "NNaa.aaa.a");

    const char *looped[] = {
        "float a, b;",
        "for(i, 0, 9) {",
        "if(i > a) {",
        "if(b > 0) {",
        "break;",
        "}",
        "} else {",
        "glPointSize(1);",
        "}",
        "}",
    };
    load_scene(looped, COUNT_OF(looped));
    ASSERT_STR("a break in the last iteration reaches it", marks_for("b"),
               "N.aNa.aa..");
}

/* A block that reads its own array: a full flatten evaluates every cell
 * before writing any, while the rebake and the exported C write as they go
 * (scratch_block_self_ref in test_export_trace_parity). Either can be what is
 * on screen, so a row either one reaches is marked. */
static void test_block_reading_its_own_array(void) {
    printf("--- self-referential block ---\n");
    const char *before[] = {
        "A[0] = t;",
        "A[0] = {0, A[0]};",
        "glPointSize(A[1]);",
        "glLineWidth(A[0]);",
        "A[1] = 0;",
    };
    load_scene(before, COUNT_OF(before));
    ASSERT_STR("the value from before the row", marks_for("t"), "Naa..");

    const char *during[] = {
        "A[0] = 1;",
        "A[0] = {t, A[0]};",
        "glPointSize(A[1]);",
        "glLineWidth(1);",
    };
    load_scene(during, COUNT_OF(during));
    ASSERT_STR("the value the row just wrote", marks_for("t"), ".Na.");
}

/* The count comes from the command, so a bad one must not reach the next
 * array's cells. */
static void test_block_count_stays_in_its_array(void) {
    static ReplVariableUsage usage;
    static GLCmd cmds[2];
    printf("--- block count ---\n");
    const char *lines[] = {
        "A[0] = {t, 1};",
        "glPointSize(B[0]);",
    };
    load_scene(lines, COUNT_OF(lines));
    memcpy(cmds, repl_state_document_cmds(), sizeof(cmds));
    cmds[0].args[2] = REPL_SCRATCH_ARRAY_LEN + 4;
    repl_variable_usage_analyze(&usage, source_document_view(), cmds,
                                COUNT_OF(cmds), repl_eval_predef_view());
    ASSERT_INT("B is untouched", (int)usage.affected[1], 0);
    cmds[0].args[2] = -3;
    repl_variable_usage_analyze(&usage, source_document_view(), cmds,
                                COUNT_OF(cmds), repl_eval_predef_view());
    ASSERT_INT("nor by a negative count", (int)usage.affected[1], 0);
}

/* Undeclaring shifts the later slots down, which is what the masks are
 * indexed by. */
static void test_follows_undeclare(void) {
    static ReplCompiledChange change;
    printf("--- undeclare ---\n");
    const char *lines[] = {
        "float a;",
        "float b;",
        "glPointSize(b);",
    };
    load_scene(lines, COUNT_OF(lines));
    ASSERT_STR("b before", marks_for("b"), ".NN");
    memset(&change, 0, sizeof(change));
    change.predef_op_count = 1;
    change.predef_ops[0].kind = REPL_PREDEF_OP_UNDECLARE;
    snprintf(change.predef_ops[0].name, sizeof(change.predef_ops[0].name),
             "a");
    repl_apply_predef_ops(&change);
    ASSERT_STR("b in its new slot", marks_for("b"), ".NN");
}

/* A span may stop anywhere, including inside a token. */
static void test_next_ident_stops_at_end(void) {
    static const char text[] = "ab/\"x\" /cd";
    const char *start = NULL;
    const char *end;
    printf("--- identifier spans ---\n");

    end = repl_eval_next_ident(text, text + 1, &start);
    ASSERT_INT("a name is cut at the end", (int)(end - text), 1);
    ASSERT_TRUE("an unclosed string ends the scan",
                repl_eval_next_ident(text + 3, text + 5, &start) == NULL);
    ASSERT_TRUE("whitespace before a name past the end",
                repl_eval_next_ident("  ab", NULL, &start) != NULL);
    {
        static const char spaced[] = "1  ab";
        ASSERT_TRUE("no name starts inside the span",
                    repl_eval_next_ident(spaced, spaced + 2, &start) == NULL);
    }
    {
        static const char slash[] = "/";
        static const char cut[] = "a//b";
        ASSERT_TRUE("a lone slash", repl_eval_next_ident(slash, NULL, &start)
                                        == NULL);
        end = repl_eval_next_ident(cut, cut + 2, &start);
        ASSERT_INT("the name before a cut comment", (int)(end - cut), 1);
    }
}

static void test_uncalled_function(void) {
    printf("--- uncalled function ---\n");
    const char *lines[] = {
        "func0(a) {",
        "glPointSize(t);",
        "glLineWidth(a);",
        "}",
        "glScalef(1, 1, 1);",
    };
    load_scene(lines, COUNT_OF(lines));
    ASSERT_STR("named rows still show", marks_for("t"), ".N...");
}

static void test_follows_edits(void) {
    printf("--- invalidation ---\n");
    const char *lines[] = { "glPointSize(1);" };
    load_scene(lines, COUNT_OF(lines));
    ASSERT_STR("no use yet", marks_for("t"), ".");
    editor_feed_line("glLineWidth(t);");
    ASSERT_STR("a new row is picked up", marks_for("t"), ".N");
}

static int slot_at(int row, const char *text, int cursor) {
    return repl_variable_usage_slot_at_cursor(
        repl_variable_usage_live(), repl_eval_predef_view(), row, text, cursor);
}

static void test_slot_at_cursor(void) {
    printf("--- caret lookup ---\n");
    const char *lines[] = {
        "float size;",
        "func0(size) {",
        "glPointSize(size);",
        "}",
        "glRotatef(size*t, 0, 1e5, 0); // size",
        "label(\"t %f\", size);",
    };
    const char *rotate = "glRotatef(size*t, 0, 1e5, 0) // size";
    const char *text = "label(\"t %f\", size)";
    int size, t;

    load_scene(lines, COUNT_OF(lines));
    size = repl_eval_find_predef_var_idx("size");
    t = repl_eval_find_predef_var_idx("t");
    ASSERT_INT("before the name", slot_at(4, rotate, 9), -1);
    ASSERT_INT("at its start", slot_at(4, rotate, 10), size);
    ASSERT_INT("at its end", slot_at(4, rotate, 14), size);
    ASSERT_INT("the next name", slot_at(4, rotate, 15), t);
    ASSERT_INT("a function name", slot_at(4, rotate, 3), -1);
    ASSERT_INT("an exponent", slot_at(4, rotate, 22), -1);
    ASSERT_INT("a comment", slot_at(4, rotate, 33), -1);
    ASSERT_INT("inside a string", slot_at(5, text, 7), -1);
    ASSERT_INT("after a string", slot_at(5, text, 15), size);
    ASSERT_INT("a parameter of the same name",
               slot_at(2, "glPointSize(size)", 13), -1);
    ASSERT_INT("a row past the end", slot_at(99, rotate, 10), -1);
}

/* t enters at the last scratch cell and moves one cell per iteration, so the
 * analysis has to walk the loop once per cell. Returns how many rows are
 * marked as affected; `*named` as naming t. */
static int cell_chain_affected(int padding, int *named) {
    int affected = 0;
    char line[48];

    glr_ctrl_reset_all();
    for (int a = 0; a < REPL_SCRATCH_ARRAY_COUNT; a++)
        for (int i = 0; i < REPL_SCRATCH_ARRAY_LEN; i++) {
            snprintf(line, sizeof(line), "%c[%d] = 0;", 'A' + a, i);
            editor_feed_line(line);
        }
    editor_feed_line("for(i, 0, 100) {");
    for (int a = 0; a < REPL_SCRATCH_ARRAY_COUNT; a++)
        for (int i = 0; i < REPL_SCRATCH_ARRAY_LEN; i++) {
            int last = i == REPL_SCRATCH_ARRAY_LEN - 1;
            if (last && a == REPL_SCRATCH_ARRAY_COUNT - 1)
                snprintf(line, sizeof(line), "%c[%d] = t;", 'A' + a, i);
            else
                snprintf(line, sizeof(line), "%c[%d] = %c[%d];", 'A' + a, i,
                         'A' + a + last, last ? 0 : i + 1);
            editor_feed_line(line);
        }
    for (int i = 0; i < padding; i++)
        editor_feed_line("glPointSize(1);");
    editor_feed_line("}");
    editor_feed_line("glLineWidth(A[0]);");

    *named = 0;
    for (const char *m = marks_for("t"); *m; m++) {
        *named += *m == 'N';
        affected += *m == 'a';
    }
    return affected;
}

/* The walk must stay bounded, and giving up must not publish half an answer. */
static void test_visit_budget(void) {
    int cells = REPL_SCRATCH_ARRAY_COUNT * REPL_SCRATCH_ARRAY_LEN;
    int named;

    printf("--- visit budget ---\n");
    ASSERT_INT("t reaches the far end of the chain",
               cell_chain_affected(0, &named), cells - 1 + 1);
    ASSERT_INT("from the one row that names it", named, 1);
    ASSERT_INT("out of budget, nothing is claimed as affected",
               cell_chain_affected(800, &named), 0);
    ASSERT_INT("the row naming t still shows", named, 1);
}

/* A row's flat commands, reduced to something two flattens can compare. */
static void hash_rows(unsigned *hash, int rows) {
    FlatProgramView flat = repl_state_flat_program_view();

    memset(hash, 0, sizeof(*hash) * (size_t)rows);
    for (int i = 0; i < flat.cmd_count; i++) {
        const GLCmd *cmd = &flat.cmds[i];
        unsigned h;
        if (cmd->src_cmd_idx < 0 || cmd->src_cmd_idx >= rows)
            continue;
        h = hash[cmd->src_cmd_idx] * 16777619u + 1u;
        for (int a = 0; a < 8; a++) {
            unsigned bits;
            memcpy(&bits, &cmd->args[a], sizeof(bits));
            h = (h ^ bits) * 16777619u;
        }
        if (cmd->type == CMD_MULT_MATRIXF)
            for (int m = 0; m < REPL_MATRIX_CELL_COUNT; m++) {
                unsigned bits;
                memcpy(&bits, &cmd->payload.matrix.m[m], sizeof(bits));
                h = (h ^ bits) * 16777619u;
            }
        hash[cmd->src_cmd_idx] = h;
    }
}

static void test_catalog_against_flatten(void) {
    static unsigned before[MAX_EDITOR_COMMANDS];
    static unsigned after[MAX_EDITOR_COMMANDS];
    static const float nudges[] = { 0.37f, 6.0f, -2.5f };
    int changed_rows = 0;

    printf("--- catalog against flatten ---\n");
    for (int e = 0; e < repl_example_count(); e++) {
        const ReplVariableUsage *usage;
        int rows, slots;

        glr_ctrl_reset_all();
        repl_load_example(e);
        usage = repl_variable_usage_live();
        rows = repl_state_document_count();
        slots = repl_eval_predef_count();
        ASSERT_INT(repl_example_name(e), usage->count, rows);

        repl_state_mark_flat_dirty();
        repl_ensure_flat_program_with_live_vars(-1);
        hash_rows(before, rows);
        for (int slot = 0; slot < slots; slot++) {
            float saved = repl_eval_predef_vars()[slot].value;
            ReplExprDepMask bit = (ReplExprDepMask)1u << slot;

            for (int n = 0; n < COUNT_OF(nudges); n++) {
                repl_eval_predef_vars_mut()[slot].value = saved + nudges[n];
                repl_state_mark_flat_dirty();
                repl_ensure_flat_program_with_live_vars(-1);
                /* An out-of-budget expansion is empty, not a comparison. */
                if (repl_state_flat_program_view().cmd_count == 0)
                    continue;
                hash_rows(after, rows);
                for (int i = 0; i < rows; i++) {
                    char label[160];
                    if (before[i] == after[i])
                        continue;
                    changed_rows++;
                    if ((usage->named[i] | usage->affected[i]) & bit)
                        continue;
                    snprintf(label, sizeof(label), "%s row %d moves with %s",
                             repl_example_name(e), i,
                             repl_eval_predef_vars()[slot].name);
                    ASSERT_TRUE(label, 0);
                }
            }
            repl_eval_predef_vars_mut()[slot].value = saved;
        }
    }
    ASSERT_TRUE("the nudges moved something", changed_rows > 1000);
}

int main(void) {
    test_direct_and_derived();
    test_reassignment_ends_reach();
    test_value_carries_across_frames();
    test_conditions();
    test_loops();
    test_jumps();
    test_functions();
    test_calls_do_not_mix_callers();
    test_recursion();
    test_scratch_arrays();
    test_iterator_shadows_global();
    test_local_declared_over_assigned_global();
    test_return_inside_loops();
    test_jump_in_a_sibling_arm();
    test_block_reading_its_own_array();
    test_block_count_stays_in_its_array();
    test_follows_undeclare();
    test_next_ident_stops_at_end();
    test_uncalled_function();
    test_follows_edits();
    test_slot_at_cursor();
    test_visit_budget();
    test_catalog_against_flatten();
    return test_harness_report(&g_harness, "test_repl_variable_usage");
}
