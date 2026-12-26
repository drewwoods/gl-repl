/*
 * src/repl/variable_usage.c - Source-level reach of each global variable.
 *
 * Two passes over the source rows. The first is linear and lexical: it records
 * which globals each row names and where each block ends. The second is an
 * abstract run of the program in which every storage cell holds, instead of a
 * number, the set of globals its value could depend on. The set only grows at
 * a join, so loops and calls are simply repeated until nothing changes.
 */
#include <ctype.h>
#include <string.h>

#include "repl/state_views.h"
#include "repl/text_helpers.h"
#include "repl/util.h"
#include "repl/variable_usage.h"

/* One dependency set per storage cell the language has: the globals, the
 * scratch-array cells, then the current function frame's bindings. */
enum {
    USAGE_CELLS    = MAX_PREDEF_VARS,
    USAGE_LOCALS   = USAGE_CELLS +
                     REPL_SCRATCH_ARRAY_COUNT * REPL_SCRATCH_ARRAY_LEN,
    USAGE_ENTITIES = USAGE_LOCALS + MAX_EXPR_VARS
};

typedef struct {
    ReplExprDepMask v[USAGE_ENTITIES];
} UsageFlow;

/* Lexical bindings of the frame being walked: parameters, then locals, then
 * one per open loop. Index n is entity USAGE_LOCALS + n. Searched from the
 * top, so the innermost binding wins. */
typedef struct {
    char names[MAX_EXPR_VARS][REPL_PREDEF_NAME_MAX];
    int  count;
} UsageScope;

/* What a jump carries to its target: the state it leaves with, and the
 * conditions that decided it - every later row in the abandoned range runs
 * only because the jump was not taken. */
typedef struct {
    ReplExprDepMask run;
    UsageFlow       flow;
} UsageJump;

/* Call sites are joined: one entry state and one exit state per function,
 * which is what bounds the walk (recursion included). `writes` limits the
 * exit state to globals the function can actually assign, so a value merely
 * passing through one call site does not leak into another. */
typedef struct {
    int             def_row;     /* -1 when the slot has no definition */
    int             param_count;
    int             walked;      /* body already visited this pass */
    ReplExprDepMask entry_run;
    UsageFlow       entry;
    UsageFlow       exit;
    unsigned char   writes[USAGE_LOCALS];
} UsageFunc;

typedef struct {
    ReplVariableUsage *out;
    SourceTextView     text;
    const GLCmd       *cmds;
    int                count;
    ReplPredefView     predef;
    int                changed;  /* a joined function state grew: walk again */
    int                budget;   /* row visits left */
    int                block_end[MAX_EDITOR_COMMANDS];
    UsageFunc          funcs[REPL_FUNC_SLOT_COUNT];
} UsageContext;

/* The walk repeats until nothing changes, so a document built to pass values
 * along one step per iteration could repeat it for a long time. The largest
 * shipped scene takes about 1300 row visits, so this only stops the
 * pathological ones; running out drops the `affected` masks rather than
 * publishing a partial set as if it were the whole answer. */
#define USAGE_VISIT_BUDGET 50000

static const UsageFlow k_empty_flow;

static int usage_join(ReplExprDepMask *dst, const ReplExprDepMask *src,
                      int count) {
    int grew = 0;

    for (int i = 0; i < count; i++) {
        if (src[i] & ~dst[i]) {
            dst[i] |= src[i];
            grew = 1;
        }
    }
    return grew;
}

static const char *usage_row_text(const UsageContext *ctx, int row) {
    const char *text = source_text_line(ctx->text, row);
    return text ? text : "";
}

static int usage_scope_find(const UsageScope *scope, const char *name) {
    for (int i = scope->count - 1; i >= 0; i--)
        if (strcmp(scope->names[i], name) == 0)
            return i;
    return -1;
}

static void usage_scope_push(UsageScope *scope, const char *name) {
    if (scope->count >= MAX_EXPR_VARS)
        return;
    repl_copy_string_fits(scope->names[scope->count],
                          sizeof(scope->names[scope->count]), name);
    scope->count++;
}

/* A callee frame: parameters, then every local declared anywhere in the body -
 * the same whole-body binding flatten_bind_func_locals() performs. Returns the
 * parameter count. */
static int usage_scope_enter_function(const UsageContext *ctx, int def_row,
                                      UsageScope *scope) {
    char params[MAX_EXPR_VARS][REPL_PREDEF_NAME_MAX];
    int param_count = 0;
    int fn = -1;

    scope->count = 0;
    if (!parse_repl_func_signature(usage_row_text(ctx, def_row), &fn, params,
                                   MAX_EXPR_VARS, &param_count))
        param_count = 0;
    for (int p = 0; p < param_count; p++)
        usage_scope_push(scope, params[p]);
    for (int i = def_row + 1;
         i < ctx->count && ctx->cmds[i].type != CMD_FUNC_END; i++) {
        const GLCmd *cmd = &ctx->cmds[i];
        if (!cmd->valid || cmd->type != CMD_VAR_DECLARE ||
            cmd->var_idx != REPL_VAR_IDX_LOCAL)
            continue;
        for (int n = 0; n < cmd->payload.decl.count; n++)
            usage_scope_push(scope, cmd->payload.decl.names[n]);
    }
    return param_count;
}

/* The element a subscript names when it is a plain integer literal, else -1.
 * `p` points just past the array name. */
static int usage_literal_index(const char *p) {
    int idx = 0;

    while (isspace((unsigned char)*p)) p++;
    if (*p++ != '[')
        return -1;
    while (isspace((unsigned char)*p)) p++;
    if (!isdigit((unsigned char)*p))
        return -1;
    while (isdigit((unsigned char)*p) && idx < REPL_SCRATCH_ARRAY_LEN)
        idx = idx * 10 + (*p++ - '0');
    while (isspace((unsigned char)*p)) p++;
    return (*p == ']' && idx < REPL_SCRATCH_ARRAY_LEN) ? idx : -1;
}

/* Everything the expression text in [text, end) depends on. Scanning against
 * an empty flow yields just the globals it names. */
static ReplExprDepMask usage_read(const UsageContext *ctx,
                                  const UsageFlow *flow,
                                  const UsageScope *scope,
                                  const char *text, const char *end) {
    ReplExprDepMask deps = 0;
    const char *start;

    while ((text = repl_eval_next_ident(text, end, &start)) != NULL) {
        char name[REPL_PREDEF_NAME_MAX];
        size_t len = (size_t)(text - start);
        int slot;

        if (len >= sizeof(name))
            continue;
        memcpy(name, start, len);
        name[len] = '\0';

        slot = usage_scope_find(scope, name);
        if (slot >= 0) {
            deps |= flow->v[USAGE_LOCALS + slot];
            continue;
        }
        slot = repl_eval_scratch_array_index(name);
        if (slot >= 0) {
            const ReplExprDepMask *cells =
                &flow->v[USAGE_CELLS + slot * REPL_SCRATCH_ARRAY_LEN];
            int idx = usage_literal_index(text);
            for (int c = 0; c < REPL_SCRATCH_ARRAY_LEN; c++)
                if (idx < 0 || idx == c)
                    deps |= cells[c];
            continue;
        }
        slot = repl_eval_find_predef_var_idx_in(ctx->predef.vars,
                                                ctx->predef.count, name);
        if (slot >= 0)
            deps |= flow->v[slot] | ((ReplExprDepMask)1u << slot);
    }
    return deps;
}

/* Pass 1: rows' named masks, block extents, and function slots. */
static void usage_scan_names(UsageContext *ctx) {
    static int open_row[MAX_EDITOR_COMMANDS];
    static int open_scope[MAX_EDITOR_COMMANDS];
    UsageScope scope;
    int depth = 0;

    scope.count = 0;
    for (int i = 0; i < ctx->count; i++) {
        const GLCmd *cmd = &ctx->cmds[i];
        const char *text = usage_row_text(ctx, i);
        char iterator[REPL_PREDEF_NAME_MAX];
        char header[MAX_LINE_LEN];

        if (cmd->type == CMD_FOR_BEGIN) {
            /* The bounds are read in the enclosing scope; the iterator is a
             * new binding even when a global shares its name. */
            if (!extract_for_args_text(text, iterator, sizeof(iterator),
                                       header, sizeof(header)))
                iterator[0] = header[0] = '\0';
            text = header;
        }
        if (repl_cmd_is_block_head(cmd->type)) {
            open_row[depth] = i;
            open_scope[depth] = scope.count;
            depth++;
            ctx->block_end[i] = ctx->count;   /* until its end row turns up */
        } else if (repl_cmd_is_block_end(cmd->type) && depth > 0) {
            depth--;
            ctx->block_end[open_row[depth]] = i;
            scope.count = open_scope[depth];
        }
        if (cmd->type == CMD_FUNC_DEF) {
            int fn = (int)cmd->args[0];
            int params = usage_scope_enter_function(ctx, i, &scope);
            /* First definition wins, as in flatten. */
            if (fn >= 0 && fn < REPL_FUNC_SLOT_COUNT &&
                ctx->funcs[fn].def_row < 0) {
                ctx->funcs[fn].def_row = i;
                ctx->funcs[fn].param_count = params;
            }
            continue;
        }
        if (cmd->valid)
            ctx->out->named[i] = usage_read(ctx, &k_empty_flow, &scope, text,
                                            NULL);
        if (cmd->type == CMD_FOR_BEGIN)
            usage_scope_push(&scope, iterator);
    }
}

/* The cells a scratch assignment writes: `*exact` when the subscript pins
 * them, otherwise any cell of the array might be the target. */
static int usage_scratch_target(const UsageContext *ctx, int row,
                                int *first, int *count, int *exact) {
    const GLCmd *cmd = &ctx->cmds[row];
    const char *text = usage_row_text(ctx, row);
    const char *start;
    const char *name_end = repl_eval_next_ident(text, NULL, &start);
    int array = (int)cmd->args[0];
    int base, idx;

    if (!name_end || array < 0 || array >= REPL_SCRATCH_ARRAY_COUNT)
        return 0;
    idx = usage_literal_index(name_end);
    *exact = idx >= 0;
    base = idx >= 0 ? idx : 0;
    *first = USAGE_CELLS + array * REPL_SCRATCH_ARRAY_LEN + base;
    *count = idx < 0 ? REPL_SCRATCH_ARRAY_LEN
           : cmd->type == CMD_SCRATCH_BLOCK_ASSIGN ? (int)cmd->args[2] : 1;
    return *count >= 0 && base + *count <= REPL_SCRATCH_ARRAY_LEN;
}

/* Split a scalar assignment row and find the cell it writes, or -1 for none.
 * The scope decides, as in flatten: the row's var_idx is where it was committed
 * to write, and a local declared over that global since then takes the write
 * without the row being updated. */
static int usage_assign_target(const UsageContext *ctx, int row,
                               const UsageScope *scope, char *rhs,
                               int rhs_sz) {
    char name[REPL_PREDEF_NAME_MAX];
    int var_idx = ctx->cmds[row].var_idx;
    int slot;

    if (!repl_extract_assignment_parts(usage_row_text(ctx, row), name,
                                       sizeof(name), rhs, rhs_sz))
        return -1;
    slot = usage_scope_find(scope, name);
    if (slot >= 0)
        return USAGE_LOCALS + slot;
    return var_idx >= 0 && var_idx < MAX_PREDEF_VARS ? var_idx : -1;
}

/* Which globals and cells each function can assign, through its callees too. */
static void usage_collect_writes(UsageContext *ctx) {
    char rhs[MAX_LINE_LEN];
    UsageScope scope;
    int grew;

    do {
        grew = 0;
        for (int f = 0; f < REPL_FUNC_SLOT_COUNT; f++) {
            UsageFunc *func = &ctx->funcs[f];
            if (func->def_row < 0)
                continue;
            usage_scope_enter_function(ctx, func->def_row, &scope);
            for (int i = func->def_row + 1;
                 i < ctx->block_end[func->def_row]; i++) {
                const GLCmd *cmd = &ctx->cmds[i];
                int first = 0, count = 0, exact;

                if (!cmd->valid)
                    continue;
                if (cmd->type == CMD_CALL) {
                    int callee = (int)cmd->args[0];
                    if (callee < 0 || callee >= REPL_FUNC_SLOT_COUNT)
                        continue;
                    for (int e = 0; e < USAGE_LOCALS; e++) {
                        if (ctx->funcs[callee].writes[e] && !func->writes[e])
                            func->writes[e] = grew = 1;
                    }
                    continue;
                }
                if (cmd->type == CMD_VAR_ASSIGN) {
                    first = usage_assign_target(ctx, i, &scope, rhs,
                                                sizeof(rhs));
                    if (first < 0 || first >= USAGE_LOCALS)
                        continue;
                    count = 1;
                } else if (!repl_cmd_is_scratch_assign(cmd->type) ||
                           !usage_scratch_target(ctx, i, &first, &count,
                                                 &exact)) {
                    continue;
                }
                for (int e = first; e < first + count; e++)
                    if (!func->writes[e])
                        func->writes[e] = grew = 1;
            }
        }
    } while (grew);
}

static void usage_walk(UsageContext *ctx, int start, int end, UsageFlow *flow,
                       UsageScope *scope, ReplExprDepMask run,
                       UsageJump *loop, UsageJump *frame);

static void usage_walk_assign(UsageContext *ctx, int row, UsageFlow *flow,
                              const UsageScope *scope, ReplExprDepMask run) {
    char rhs[MAX_LINE_LEN];
    int target = usage_assign_target(ctx, row, scope, rhs, sizeof(rhs));

    if (target < 0)
        return;
    run |= usage_read(ctx, flow, scope, rhs, NULL);
    ctx->out->affected[row] |= run;
    flow->v[target] = run;
}

static void usage_walk_scratch_assign(UsageContext *ctx, int row,
                                      UsageFlow *flow, const UsageScope *scope,
                                      ReplExprDepMask run) {
    char index[MAX_LINE_LEN];
    char rhs[MAX_LINE_LEN];
    ReplScratchBlockCell cells[REPL_SCRATCH_ARRAY_LEN];
    ReplExprDepMask deps;
    int first, count, exact;

    if (!usage_scratch_target(ctx, row, &first, &count, &exact) ||
        !repl_extract_assignment_target_parts(usage_row_text(ctx, row), NULL,
                                              0, index, sizeof(index), rhs,
                                              sizeof(rhs)))
        return;
    run |= usage_read(ctx, flow, scope, index, NULL);
    deps = run | usage_read(ctx, flow, scope, rhs, NULL);
    ctx->out->affected[row] |= deps;

    if (ctx->cmds[row].type == CMD_SCRATCH_BLOCK_ASSIGN &&
        repl_split_scratch_block_rhs(rhs, cells, REPL_SCRATCH_ARRAY_LEN) ==
            count) {
        /* A cell that reads the array being written sees the values from
         * before the row in a full flatten, and the cells already written in
         * a rebake or the exported C. Either may be what is on screen. */
        UsageFlow before = *flow;
        for (int c = 0; c < count; c++) {
            const char *start = cells[c].start;
            const char *end = start + cells[c].len;
            flow->v[first + c] = run |
                usage_read(ctx, &before, scope, start, end) |
                usage_read(ctx, flow, scope, start, end);
        }
        return;
    }
    for (int e = first; e < first + count; e++)
        flow->v[e] = exact ? deps : (flow->v[e] | deps);
}

static void usage_walk_loop(UsageContext *ctx, int row, UsageFlow *flow,
                            UsageScope *scope, ReplExprDepMask run,
                            UsageJump *frame) {
    char iterator[REPL_PREDEF_NAME_MAX];
    char header[MAX_LINE_LEN];
    int saved = scope->count;
    UsageJump jump = { 0 };
    int grew;

    if (extract_for_args_text(usage_row_text(ctx, row), iterator,
                              sizeof(iterator), header, sizeof(header))) {
        run |= usage_read(ctx, flow, scope, header, NULL);
        usage_scope_push(scope, iterator);
        if (scope->count > saved)
            flow->v[USAGE_LOCALS + saved] = run;
    }
    ctx->out->affected[row] |= run;

    /* `flow` doubles as the loop head: entry, every pass's end, and every
     * jump out all meet there, which is also the state after the loop. */
    do {
        UsageFlow pass = *flow;
        ReplExprDepMask jump_run = jump.run;
        ReplExprDepMask frame_run = frame->run;

        usage_walk(ctx, row + 1, ctx->block_end[row], &pass, scope, run, &jump,
                   frame);
        grew = usage_join(flow->v, pass.v, USAGE_ENTITIES);
        grew |= usage_join(flow->v, jump.flow.v, USAGE_ENTITIES);
        /* A condition that can leave the loop, by break or by return, decides
         * whether the rows above it get another iteration. */
        grew |= jump.run != jump_run || frame->run != frame_run;
    } while (grew && ctx->budget > 0);
    scope->count = saved;
}

static void usage_walk_if(UsageContext *ctx, int row, UsageFlow *flow,
                          UsageScope *scope, ReplExprDepMask run,
                          UsageJump *loop, UsageJump *frame) {
    int if_end = ctx->block_end[row];
    int has_else = 0;
    UsageFlow merged = { { 0 } };
    /* One arm runs, so an arm's jump conditions are held back from its
     * siblings and released to the rows after the chain. */
    ReplExprDepMask loop_before = loop ? loop->run : 0, loop_after = loop_before;
    ReplExprDepMask frame_before = frame->run, frame_after = frame_before;

    for (int arm = row; arm < if_end; ) {
        UsageFlow taken = *flow;
        int next = arm + 1;

        while (next < if_end &&
               !repl_cmd_is_if_branch_separator(ctx->cmds[next].type))
            next = repl_cmd_is_block_head(ctx->cmds[next].type)
                 ? ctx->block_end[next] + 1 : next + 1;
        if (next > if_end)
            next = if_end;

        /* A later arm runs only when the earlier conditions failed, so the
         * conditions accumulate down the chain. */
        if (ctx->cmds[arm].type == CMD_ELSE)
            has_else = 1;
        else
            run |= usage_read(ctx, flow, scope, usage_row_text(ctx, arm), NULL);
        ctx->out->affected[arm] |= run;
        usage_walk(ctx, arm + 1, next, &taken, scope, run, loop, frame);
        usage_join(merged.v, taken.v, USAGE_ENTITIES);
        frame_after |= frame->run;
        frame->run = frame_before;
        if (loop) {
            loop_after |= loop->run;
            loop->run = loop_before;
        }
        arm = next;
    }
    frame->run = frame_after;
    if (loop)
        loop->run = loop_after;
    if (!has_else)
        usage_join(merged.v, flow->v, USAGE_ENTITIES);
    *flow = merged;
}

static void usage_walk_function(UsageContext *ctx, UsageFunc *func) {
    UsageFlow flow = func->entry;
    UsageJump frame = { 0 };
    UsageScope scope;

    func->walked = 1;
    usage_scope_enter_function(ctx, func->def_row, &scope);
    usage_walk(ctx, func->def_row + 1, ctx->block_end[func->def_row], &flow,
               &scope, func->entry_run, NULL, &frame);
    ctx->changed |= usage_join(func->exit.v, flow.v, USAGE_LOCALS);
    ctx->changed |= usage_join(func->exit.v, frame.flow.v, USAGE_LOCALS);
}

static void usage_walk_call(UsageContext *ctx, int row, UsageFlow *flow,
                            const UsageScope *scope, ReplExprDepMask run) {
    int fn = (int)ctx->cmds[row].args[0];
    char args[MAX_LINE_LEN];
    UsageFlow entry = *flow;
    UsageFunc *func;
    const char *arg = args;
    int arg_count = 0;
    int grew;

    ctx->out->affected[row] |= run;
    if (!extract_func_call_args_text(usage_row_text(ctx, row), NULL, args,
                                     sizeof(args)))
        return;
    memset(&entry.v[USAGE_LOCALS], 0, sizeof(ReplExprDepMask) * MAX_EXPR_VARS);
    while (*arg && arg_count < MAX_EXPR_VARS) {
        const char *end = repl_scan_next_arg_delim(arg);
        ReplExprDepMask deps = usage_read(ctx, flow, scope, arg, end);

        ctx->out->affected[row] |= deps;
        entry.v[USAGE_LOCALS + arg_count++] = deps;
        if (*end != ',')
            break;
        arg = end + 1;
    }

    /* An undefined callee or a wrong argument count expands to nothing. */
    if (fn < 0 || fn >= REPL_FUNC_SLOT_COUNT)
        return;
    func = &ctx->funcs[fn];
    if (func->def_row < 0 || func->param_count != arg_count)
        return;

    grew = usage_join(func->entry.v, entry.v, USAGE_ENTITIES);
    grew |= (run & ~func->entry_run) != 0;
    func->entry_run |= run;
    if (!func->walked)
        usage_walk_function(ctx, func);
    else
        ctx->changed |= grew;
    for (int e = 0; e < USAGE_LOCALS; e++)
        if (func->writes[e])
            flow->v[e] = func->exit.v[e];
}

/* `run` is what decides whether these rows execute at all. `loop` is the
 * innermost enclosing loop of this function body, or NULL. */
static void usage_walk(UsageContext *ctx, int start, int end, UsageFlow *flow,
                       UsageScope *scope, ReplExprDepMask run,
                       UsageJump *loop, UsageJump *frame) {
    for (int i = start; i < end && i < ctx->count; i++) {
        const GLCmd *cmd = &ctx->cmds[i];

        if (ctx->budget <= 0)
            return;
        ctx->budget--;
        run |= frame->run | (loop ? loop->run : 0);
        if (!cmd->valid)
            continue;

        if (repl_cmd_is_jump(cmd->type)) {
            UsageJump *jump = cmd->type == CMD_RETURN ? frame : loop;
            ctx->out->affected[i] |= run;
            if (jump) {
                jump->run |= run;
                usage_join(jump->flow.v, flow->v, USAGE_ENTITIES);
            }
            /* The rest of this range is unreachable. */
            *flow = k_empty_flow;
            return;
        }

        switch (cmd->type) {
        case CMD_FOR_BEGIN:
            usage_walk_loop(ctx, i, flow, scope, run, frame);
            i = ctx->block_end[i];
            break;
        case CMD_IF_BEGIN:
            usage_walk_if(ctx, i, flow, scope, run, loop, frame);
            i = ctx->block_end[i];
            break;
        case CMD_FUNC_DEF:
            i = ctx->block_end[i];
            break;
        case CMD_CALL:
            usage_walk_call(ctx, i, flow, scope, run);
            break;
        case CMD_VAR_ASSIGN:
            usage_walk_assign(ctx, i, flow, scope, run);
            break;
        case CMD_SCRATCH_ASSIGN:
        case CMD_SCRATCH_BLOCK_ASSIGN:
            usage_walk_scratch_assign(ctx, i, flow, scope, run);
            break;
        case CMD_VAR_DECLARE:
        case CMD_COMMENT:
        case CMD_EMPTY:
            break;               /* nothing happens on these rows */
        default:
            ctx->out->affected[i] |= run |
                usage_read(ctx, flow, scope, usage_row_text(ctx, i), NULL);
            break;
        }
    }
}

void repl_variable_usage_analyze(ReplVariableUsage *out, SourceTextView text,
                                 const GLCmd *cmds, int count,
                                 ReplPredefView predef) {
    static UsageContext ctx;
    UsageFlow frame_start = { { 0 } };

    memset(out, 0, sizeof(*out));
    memset(&ctx, 0, sizeof(ctx));
    if (!cmds || count <= 0)
        return;
    if (count > MAX_EDITOR_COMMANDS)
        count = MAX_EDITOR_COMMANDS;
    out->count = count;
    ctx.out = out;
    ctx.text = text;
    ctx.cmds = cmds;
    ctx.count = count;
    ctx.predef = predef;
    ctx.budget = USAGE_VISIT_BUDGET;
    for (int f = 0; f < REPL_FUNC_SLOT_COUNT; f++)
        ctx.funcs[f].def_row = -1;

    usage_scan_names(&ctx);
    usage_collect_writes(&ctx);

    /* One pass is one frame. Globals and cells keep their values into the
     * next one, so the end of a frame feeds the start until that settles. */
    do {
        UsageFlow flow = frame_start;
        UsageJump frame = { 0 };
        UsageScope scope;

        scope.count = 0;
        ctx.changed = 0;
        for (int f = 0; f < REPL_FUNC_SLOT_COUNT; f++)
            ctx.funcs[f].walked = 0;
        usage_walk(&ctx, 0, count, &flow, &scope, 0, NULL, &frame);
        ctx.changed |= usage_join(frame_start.v, flow.v, USAGE_LOCALS);
        ctx.changed |= usage_join(frame_start.v, frame.flow.v, USAGE_LOCALS);
    } while (ctx.changed && ctx.budget > 0);

    if (ctx.budget <= 0)
        memset(out->affected, 0, sizeof(out->affected));
}

static ReplVariableUsage g_live_usage;
static int g_live_usage_stale = 1;

void repl_variable_usage_invalidate(void) {
    g_live_usage_stale = 1;
}

const ReplVariableUsage *repl_variable_usage_live(void) {
    if (g_live_usage_stale) {
        repl_variable_usage_analyze(&g_live_usage, source_document_view(),
                                    repl_state_document_cmds(),
                                    repl_state_document_count(),
                                    repl_eval_predef_view());
        g_live_usage_stale = 0;
    }
    return &g_live_usage;
}

int repl_variable_usage_slot_at_cursor(const ReplVariableUsage *usage,
                                       ReplPredefView predef, int row,
                                       const char *text, int cursor) {
    const char *start;
    const char *end = text;

    if (!usage || !text || row < 0 || row >= usage->count || cursor < 0)
        return -1;
    while ((end = repl_eval_next_ident(end, NULL, &start)) != NULL) {
        char name[REPL_PREDEF_NAME_MAX];
        size_t len = (size_t)(end - start);
        int slot;

        if (cursor > end - text)
            continue;
        if (cursor < start - text || len >= sizeof(name))
            return -1;
        memcpy(name, start, len);
        name[len] = '\0';
        slot = repl_eval_find_predef_var_idx_in(predef.vars, predef.count,
                                                name);
        /* The row's own mask settles shadowing: a parameter or iterator of
         * the same name is not this variable. */
        if (slot < 0 ||
            !(usage->named[row] & ((ReplExprDepMask)1u << slot)))
            return -1;
        return slot;
    }
    return -1;
}
