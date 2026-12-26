/*
 * src/repl/eval.h - Expression evaluator, translators, and for-loop parsers.
 *
 * Recursive-descent expression evaluator for the REPL math layer. Supports
 * binary operators (+, -, *, /, %), unary minus, parentheses, function
 * calls (sin, cos, tan, asin, acos, atan, atan2, sqrt, abs, pow, min, max,
 * clamp, lerp, smoothstep, sign, floor, ceil, round, fmod, rem, rand, rand2),
 * and constants (PI, TAU, e, NAN, INFINITY). All values are floats.
 *
 * Predefined variables (float x, y, z, t, etc.) are declared via
 * repl_eval_declare_predef_var(). The time variable 't' is special: it
 * increments each frame when animation is enabled (Ctrl+T). User variables
 * default to 0.0; expressions can reference them after declaration.
 *
 * Two expression syntaxes:
 *   REPL:  sin(t), x + y, pow(2, 3)
 *   C:     sinf(t), x + y, powf(2.0, 3.0)  [auto-translated to REPL on parse]
 *
 * For-loop syntax:
 *   REPL:  for(i, 0, 10, 0.5)  { ... }    [var, start, end, step]
 *   C:     for (float i = 0; i < 10; i += 0.5) { ... }
 *
 * This header parses expressions and loop headers, and translates REPL <-> C
 * math syntax. Loop expansion and unrolling happen in src/repl/flatten.c.
 *
 * This module is extracted for independent testing. Include this header, then:
 *   - #include "repl/eval.c" for single-TU builds, or
 *   - link with src/repl/eval.c compiled separately
 */
#ifndef REPL_EVAL_H
#define REPL_EVAL_H

#include "config.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 *  MAX_PREDEF_VARS - global user-declared variables
 *  -------------
 *  This sizes the predefined-variable table populated by float t;, float radius;, etc. It's the global identifier table the user sees.
 *
 *  - Storage: g_predef_vars[MAX_PREDEF_VARS] (in src/repl/eval.c).
 *  - One slot is reserved for the built-in t (animation time).
 *  - MAX_PREDEF_VARS - 1 slots remain for user float name; declarations.
 *  - The float-decl compile path rejects new declarations once full with
 *    "variable table full (max <MAX_PREDEF_VARS>)" - the macro value is
 *    formatted into the message.
 *  The REPL UI shows all declared variables in the "Predefined Variables" section of the code panel, and they are available for use in expressions.
 *  Used in:
 *  - src/repl/eval.c - the table itself.
 *  - src/editor/undo.c - undo snapshots capture all MAX_PREDEF_VARS slots' names + values.
 *  - replay and controller baselines - mode transitions copy/restore all MAX_PREDEF_VARS values.
 *  - src/repl/state_views.h - the by-value snapshot the UI reads from.
 *
 *
 *  MAX_EXPR_VARS - local lexical scope at parse time
 *  -------------
 *  This sizes the per-expression visible-variable list built when compiling a
 *  single expression. It's a lexical scope handed to repl_eval so it can
 *  resolve identifiers like i, j, and function parameters at evaluation time
 *  without taking out a global lock. Predefined globals are supplied separately
 *  through ReplPredefView / ExprCtx.predef_vars.
 *
 *  - Storage: per-call stack arrays - ExprVar vis[MAX_EXPR_VARS] in src/repl/compile.c,
 *    ExprVar vars[MAX_EXPR_VARS] in src/repl/flatten.c, and params[MAX_EXPR_VARS]
 *    in autocomplete hint generation.
 *  - Populated by collect_visible_vars() walking the active for-loop / function-def scope.
 *  - Includes function-call parameters and for-loop iterator vars, not predef vars.
 *  - Acts as a name-resolution snapshot during one parse/eval call; not persistent state.
 *
 *  Why two
 *  -------
 *
 *  - MAX_PREDEF_VARS caps how many global identifiers can exist at once.
 *  - MAX_EXPR_VARS caps how many identifiers a single expression's lexical scope can hold while it's being parsed.
 *
 *  They are independent limits and not the same constraint:
 *
 *  - The evaluator receives local vars and predefined globals as separate
 *    lists, so filling MAX_PREDEF_VARS does not crowd out loop/function locals.
 *  - Deeply nested for-loops or function parameters can still exceed
 *    MAX_EXPR_VARS; the visible-local list is capped and editor paths surface
 *    that as a scope-truncation warning.
 *  - MAX_PREDEF_VARS is the user-facing "how many float x; can I have" limit.
 */

#ifndef MAX_NAMES_PER_DECL
#define MAX_NAMES_PER_DECL 8
#endif

#ifndef REPL_SCRATCH_ARRAY_COUNT
#define REPL_SCRATCH_ARRAY_COUNT 3
#endif

#ifndef REPL_SCRATCH_ARRAY_LEN
#define REPL_SCRATCH_ARRAY_LEN 16
#endif

/* Function slots: the REPL has a fixed `funcN` table (0..9). Each slot
 * may carry an optional user-chosen alias name, e.g. so `drawCube` can
 * call into slot 4. The slot is still the load-bearing identity stored
 * in CMD_FUNC_DEF / CMD_CALL via GLCmd.args[0]; the alias is purely a
 * display + parser-recognition layer. */
#ifndef REPL_FUNC_SLOT_COUNT
#define REPL_FUNC_SLOT_COUNT 10
#endif

/* Buffer size for a func-slot alias name: 24 usable chars + NUL. Used as
 * both the storage width (g_active_func_aliases, UserScene snapshots) and
 * the parse cap in repl_parse_func_name_token / parse_func_alias, so all
 * three stay in lock-step off this one macro. */
#ifndef REPL_FUNC_NAME_MAX
#define REPL_FUNC_NAME_MAX 25
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ---- Types ------------------------------------------------------------ */

static inline int repl_eval_is_ident_start(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static inline int repl_eval_is_ident_continue(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

/* A single variable name/value pair in the expression context. */
typedef struct {
    char  name[REPL_PREDEF_NAME_MAX];
    float value;
} ExprVar;

/* Parser context: tracks current position in input string and available
 * variables. Used internally by repl_eval_expr() during recursive descent. */
typedef struct {
    const char *p;          /* current position in string */
    const ExprVar *vars;
    int         num_vars;
    char       *err;
    int         err_sz;
    /* Optional predef fallback for identifier resolution. When predef_vars is
     * non-NULL, the evaluator resolves predefined-variable names against it
     * instead of the live g_predef_vars table - this is how compile evaluates
     * against its ReplCompileContext predef snapshot rather than live state.
     * NULL (the zero-initialized default used by the runtime evaluator) keeps
     * the live table, so existing { p, vars, num, ... } initializers are
     * unaffected. */
    const ExprVar *predef_vars;
    int         predef_count;
} ExprCtx;

/* ---- Predefined variables (global scope) ------------------------------- */

/* Predefined-variable table access. In the REPL binary these names
 * resolve to ReplRuntimeState.variables; standalone evaluator tests
 * use src/repl/eval.c's fallback storage. Reads go through the const
 * accessors below; the `_mut` siblings stay reserved for the writer
 * helpers in eval.c / state.c / executor.c / apply.c / flatten.c /
 * import.c (the only places that legitimately mutate the table). */
const ExprVar *repl_eval_predef_vars(void);
int            repl_eval_predef_count(void);
ExprVar       *repl_eval_predef_vars_mut(void);
int           *repl_eval_predef_count_mut(void);
void           repl_eval_bind_predef_storage(ExprVar *vars, int *count_ptr);

#define g_predef_vars         (repl_eval_predef_vars())
#define g_num_predef_vars     (repl_eval_predef_count())
#define g_predef_vars_mut     (repl_eval_predef_vars_mut())
#define g_num_predef_vars_mut (*repl_eval_predef_count_mut())

typedef struct {
    const ExprVar *vars;
    int            count;
} ReplPredefView;

typedef struct {
    float vals[MAX_PREDEF_VARS];
    char  names[MAX_PREDEF_VARS][REPL_PREDEF_NAME_MAX];
    int   count;
} ReplPredefSnapshot;

/* Read-only snapshot of the current predefined-variable table. The pointer is
 * stable until the next declare/undeclare/restore call; do not cache it across
 * frames. */
ReplPredefView repl_eval_predef_view(void);

typedef struct {
    const char (*names)[REPL_FUNC_NAME_MAX];
    int count;
} ReplFuncAliasView;

/* Function-alias table. Slot index 0..REPL_FUNC_SLOT_COUNT-1; an empty
 * string at a slot means "no alias, use bare funcN". Lookups never
 * match an empty alias. The table is REPL state and round-trips
 * through capture/restore + workspace import/export. */
void repl_func_alias_bind_storage(
    char arrays[REPL_FUNC_SLOT_COUNT][REPL_FUNC_NAME_MAX]);
void repl_func_alias_clear_all(void);
const char *repl_func_alias_get(int slot);
int  repl_func_alias_lookup_slot(const char *name);
ReplFuncAliasView repl_func_alias_view(void);
/* Register `name` for `slot`. Returns 1 on success, 0 if the name is
 * empty / too long / reserved / already taken by a different slot, or
 * if slot is out of range. Pass NULL or "" to clear the slot. */
int  repl_func_alias_set(int slot, const char *name);
/* Shape: returns 1 if `name` is a syntactically valid alias and is
 * not reserved. Does not check whether it's already registered. */
int  repl_func_alias_name_is_valid(const char *name);
/* Find a free slot (alias[]==""), return its index or -1 if all 10
 * slots are taken. The caller still has to call repl_func_alias_set
 * to actually register a name. */
int  repl_func_alias_first_free_slot(void);

void repl_eval_bind_scratch_storage(
    float arrays[REPL_SCRATCH_ARRAY_COUNT][REPL_SCRATCH_ARRAY_LEN]);
void repl_eval_reset_scratch_arrays(void);
int  repl_eval_scratch_array_index(const char *name);
/* The cell a computed index names, truncated toward zero like C's (int), or
 * -1 when there is none - NaN and values too big for an int included. */
int  repl_eval_scratch_elem_index(float index);
int  repl_eval_scratch_get(int array_idx, int elem_idx, float *out);
int  repl_eval_scratch_set(int array_idx, int elem_idx, float value);
void repl_eval_copy_scratch_arrays(
    float dst[REPL_SCRATCH_ARRAY_COUNT][REPL_SCRATCH_ARRAY_LEN]);
void repl_eval_restore_scratch_arrays(
    const float src[REPL_SCRATCH_ARRAY_COUNT][REPL_SCRATCH_ARRAY_LEN]);

/* Copy / restore the predef-variable table (names + values + live
 * count) into / from caller-owned arrays sized to MAX_PREDEF_VARS.
 * Mirrors the scratch-array helpers above so undo / replay can
 * snapshot the predef storage without naming g_predef_vars /
 * g_num_predef_vars directly. */
void repl_eval_copy_predef_vars(float dst_vals[MAX_PREDEF_VARS],
                                char dst_names[MAX_PREDEF_VARS][REPL_PREDEF_NAME_MAX],
                                int *dst_count);
void repl_eval_restore_predef_vars(const float src_vals[MAX_PREDEF_VARS],
                                   const char src_names[MAX_PREDEF_VARS][REPL_PREDEF_NAME_MAX],
                                   int src_count);
void repl_eval_capture_predef_snapshot(ReplPredefSnapshot *dst);

/* Non-destructive value-only restore that pairs saved values with the
 * live predef slots whose names match the snapshot. The live table's
 * count / names / slot order stay UNCHANGED - only values for names
 * present in both snapshot and live table are updated. Saved names
 * no longer in the live table are silently dropped.
 *
 * The fade-batch render path uses this to revert values to the
 * replay-start baseline before each batch without reshaping the live
 * table mid-frame (which would break the surrounding frame-level
 * values-only save/restore). The full-replacement restore above is
 * for callers that legitimately want to clobber the live table
 * shape (e.g. an undo). */
void repl_eval_restore_predef_values_by_name(
    const float src_vals[MAX_PREDEF_VARS],
    const char src_names[MAX_PREDEF_VARS][REPL_PREDEF_NAME_MAX],
    int src_count);
void repl_eval_restore_predef_values_by_snapshot(const ReplPredefSnapshot *src);

/* Values-only snapshot of the live predef table (no names, no count).
 * Used by the controller per-frame baseline-save and by the replay peer
 * for start/stop bracketing. For the full name+value+count snapshot used
 * by undo/scene-switch, see repl_eval_copy_predef_vars above. */
void repl_copy_predef_values(float *dst, int max_vals);
void repl_restore_predef_values(const float *src, int max_vals);

void repl_eval_init_predef_vars(void);
const char *repl_eval_eat_identifier(const char *p, const char **out_start);
int  repl_eval_is_builtin_function(const char *name);

/* ---- Builtin-function table view --------------------------------------- */

/* Widest builtin argument list in the table (clamp / lerp / smoothstep take
 * three). Both evaluators size their call-argument buffer off this and
 * zero-fill the unused tail, so a call that passes fewer than arity_max args
 * (rand(seed)) sees the same implicit zeros on either path. Raising it is the
 * only edit needed to admit a wider builtin. */
#ifndef REPL_EXPR_BUILTIN_ARGS_MAX
#define REPL_EXPR_BUILTIN_ARGS_MAX 3
#endif

/* Read-only view of one entry in the evaluator's builtin table (sin, cos,
 * rand, ...). `eval` is the same function pointer the text evaluator calls,
 * so a caller that evaluates through it (the compiled-expression path in
 * src/repl/expr_program.c) is bit-identical with text evaluation by
 * construction. args[] carries REPL_EXPR_BUILTIN_ARGS_MAX floats. */
typedef struct {
    const char *name;
    int         arity_min;
    int         arity_max;
    float     (*eval)(const float *args);
} ReplEvalBuiltinView;

int  repl_eval_builtin_count(void);
ReplEvalBuiltinView repl_eval_builtin_at(int idx);
/* Index into the builtin table for `name`, or -1 when it is not a builtin. */
int  repl_eval_builtin_index_of(const char *name);
/* Named expression constants (PI, TAU, e, NAN, INFINITY, ...). Returns 1 and
 * writes *out (out may be NULL for a pure membership test), 0 otherwise. */
int  repl_eval_named_constant(const char *name, float *out);
/* Query: does input contain references to runtime-bound values (predef vars or
 * scratch arrays), not just literals? */
int  repl_eval_input_has_predef_vars(const char *s);
/* Context-driven variant: `predef` instead of the live table. */
int  repl_eval_input_has_predef_vars_in(const char *s, ReplPredefView predef);
/* Look up a variable by name; returns index in g_predef_vars, or -1 if not found. */
int  repl_eval_find_predef_var_idx(const char *name);
/* Context-driven variant: search an explicit predef table (no live read).
 * compile passes its ReplCompileContext predef view; the live wrapper above
 * delegates here with g_predef_vars / g_num_predef_vars. */
int  repl_eval_find_predef_var_idx_in(const ExprVar *vars, int count,
                                      const char *name);
/* Declare a new predefined variable; returns 1 on success, 0 on
 * duplicate/error. Errors are written to the err buffer (errsz bytes).
 * Callers that need the slot index should use the _with_value variant
 * below - this one drops it. */
int  repl_eval_declare_predef_var(const char *name, char *err, int errsz);
/* Declare a new predefined variable with a starting value; returns the
 * new slot index, or -1 on duplicate/error. Errors are written to the
 * err buffer (errsz bytes). */
int  repl_eval_declare_predef_var_with_value(const char *name, float value, char *err, int errsz);
/* Unregister a predefined variable by name (safe no-op if not found). */
void repl_eval_undeclare_predef_var(const char *name);
/* Check whether a name is reserved (e.g. a function name or keyword).
 * True for builtins, the interpreter's own names, and C keywords. */
int  repl_eval_is_reserved_ident(const char *name);
/* True only for the C-keyword subset of the above. Callers use it to say
 * *why* a name was refused - "would not compile when exported" is a very
 * different explanation from "that is a builtin". */
int  repl_eval_is_c_keyword(const char *name);
/* Scan source for references to a specific identifier. */
int  repl_eval_source_uses_ident(const char *src, const char *name);
/* Step through the identifiers of an expression or a whole source row.
 * Returns the end of the next identifier at or after `s` with its first
 * character in *out_start, or NULL when there are no more before `end` (NULL
 * scans to the terminator); a name that runs past `end` is cut there. Numeric literals and quoted strings are skipped,
 * so neither the `e` of `1e5` nor a word inside a label() format reads as a
 * name, and a `//` comment ends the scan. */
const char *repl_eval_next_ident(const char *s, const char *end,
                                 const char **out_start);
typedef struct {
    const char    *src;
    const char    *end;       /* optional exclusive end; NULL validates whole src */
    const ExprVar *vars;
    int            num_vars;
    ReplPredefView predef;
    char          *err;
    int            errsz;
} ReplExprIdentValidationConfig;

/* Validate that all identifiers in source are either known variables or reserved
 * functions. Errors written to err buffer (errsz bytes). Returns 1 on success. */
int  repl_eval_validate_expression_idents(
    const ReplExprIdentValidationConfig *cfg);

/* ---- Expression-span capture (compiled-expression cache feed) ---------- */

/* What position an expression occupies in its source line. Structural roles
 * (loop bounds, conditions, call args) can change flat-stream topology or
 * frozen local snapshots; value roles only change baked args. The compiled
 * program cache (src/repl/expr_program.h) stores (role, ordinal) per
 * program so flatten can look up exactly the expression it is about to
 * evaluate. */
typedef enum {
    REPL_EXPR_ROLE_CMD_ARG = 0,   /* GL command argument (ordinal = args[] slot) */
    /* Whole comma-separated argument-list spans. Fired once per list; the
     * receiver splits with the matching splitter (LIST mirrors
     * parse_expr_list_exact, LIST_LENIENT mirrors repl_eval_parse_exprs)
     * and records each member as CMD_ARG at ordinal (list base) + k. */
    REPL_EXPR_ROLE_CMD_ARG_LIST,
    REPL_EXPR_ROLE_CMD_ARG_LIST_LENIENT,
    REPL_EXPR_ROLE_LOOP_START,
    REPL_EXPR_ROLE_LOOP_END,
    REPL_EXPR_ROLE_LOOP_STEP,
    REPL_EXPR_ROLE_CONDITION,     /* if / else-if condition payload */
    REPL_EXPR_ROLE_CALL_ARG,      /* funcN(...) argument (ordinal = arg index) */
    REPL_EXPR_ROLE_ASSIGN_RHS,    /* scalar `name = expr` RHS */
    REPL_EXPR_ROLE_SCRATCH_INDEX, /* A[index] subscript */
    REPL_EXPR_ROLE_SCRATCH_RHS,   /* A[i] = expr RHS */
    REPL_EXPR_ROLE_COUNT
} ReplExprRole;

/* Neutral expression-span capture contract. The parser and the shared parse
 * helpers call the sink at each point they text-evaluate an expression; the
 * receiver compiles the span during the callback (the pointers never
 * outlive the source/helper buffer). A NULL sink is today's behavior.
 * Return 0 from fn to mark the capture failed (the receiver's line falls
 * back to the text path); nonzero to continue. The span is always the text
 * the expression evaluator actually consumes - for translated inputs
 * (C-to-REPL rewrites) that is the translated buffer, not the source line.
 *
 * Every expression-evaluation boundary in the parser must either fire the
 * sink or leave the whole command family uncaptured; a partially captured
 * command would bake stale args on the compiled path. */
typedef int (*ReplExprCaptureFn)(void *user_data,
                                 ReplExprRole role, int ordinal,
                                 const char *begin, const char *end);

typedef struct {
    ReplExprCaptureFn fn;
    void             *user_data;
} ReplExprCaptureSink;

/* ---- Expression evaluator (recursive descent) -------------------------- */

/* Parse and evaluate a single expression from ctx->p. Advances ctx->p past
 * the expression; returns the computed float value. Unknown identifiers
 * evaluate to 0.0f; diagnostics are written to ctx->err when set, not
 * to stderr. */
float repl_eval_expr(ExprCtx *ctx);

/* Parse a comma-separated list of expressions from string s. Evaluates each
 * using the provided variables. Returns the number of expressions parsed
 * (up to max). */
int   repl_eval_parse_exprs(const char *s, float *out, int max,
                            const ExprVar *vars, int num_vars);

/* Evaluate the parenthesized condition expression on an `if (...)` source
 * line. Extracts the paren payload via repl_extract_paren_payload, runs
 * it through repl_eval_c_expr_to_repl, then through repl_eval_expr with
 * the provided variable scope. Returns `fallback` when the extract step
 * fails (treat as "no eval performed"). Two callers exercise this with
 * different inputs and at different times - compile uses fallback scope
 * to validate and cache the visible value, while flatten_if_block evaluates
 * against the current flat-local variable scope to select the emitted arm.
 * The kernel is identical, so a shared helper keeps the two sides from
 * drifting. */

/* Capture-aware variant: identical evaluation, but when `capture` is
 * non-NULL and the paren payload extracts, fires the sink once with
 * (REPL_EXPR_ROLE_CONDITION, 0) over the translated (C-to-REPL) condition
 * text - the exact string the evaluator consumes. A failed extraction
 * returns `fallback` and fires nothing, so a cache built from the capture
 * reproduces the fallback by having no condition program. */
float repl_eval_if_condition_captured(const char *src_text,
                                      const ExprVar *vars, int num_vars,
                                      float fallback,
                                      const ReplExprCaptureSink *capture);

/* Advance past one comma-separated argument and return the pointer to the
 * next top-level `,`, `)`, or `\0`. Treats nested `(...)` as a unit so
 * args containing function calls or grouped sub-expressions are spanned
 * whole.
 *
 * Use this anywhere you'd reach for strchr(s, ',') to split a function
 * call's args - strchr is paren-naive and finds inner commas inside
 * `max(a, b)` etc. Caller advances past the returned delimiter to start
 * the next slot. */
const char *repl_scan_next_arg_delim(const char *s);

/* Given p pointing INSIDE an open paren (i.e., one past `(`), advance to
 * the matching `)`. Internal commas at the same paren depth are treated
 * as part of the payload (use repl_scan_next_arg_delim for arg-splitting
 * instead). Returns p at the matching `)` on success, or at the
 * end-of-string when the paren was unmatched - callers test `*p == ')'`
 * to distinguish. */
const char *repl_scan_to_matching_paren(const char *p);

/* Return a pointer to the start of `s`'s trailing line comment (the "//"
 * itself), or NULL if there is none. Skips "//" inside a double-quoted
 * string so a label("a // b") format argument is not mistaken for a
 * comment. Used to preserve a command's trailing `// ...` across the
 * canonical-text regeneration paths (commit / reformat / swatch / export
 * to C). */
const char *repl_line_trailing_comment(const char *s);

/* Append `source`'s trailing line comment (if any) to `dst`, separated by
 * a single space, trimming the comment's own trailing whitespace. No-op
 * when `source` has no trailing comment or `dst` is already full. Safe to
 * call when `dst` already ends in the canonical command text. */
void repl_append_trailing_comment(char *dst, size_t dst_sz, const char *source);

/* 1 if `line`'s trailing comment carries a whole-token `@tune` marker (the
 * tag that promotes a float decl to an exported keyboard knob), else 0.
 * Token-bounded: matches `// @tune` but NOT `// @tuned=5`. Pure string
 * predicate - no command/state access (keeps eval a leaf). */
int repl_eval_line_has_tune_tag(const char *line);

/* 1 if `line`'s trailing comment carries a whole-token `@config` marker (the
 * tag that marks an assigned float decl as a config knob so the variable
 * panel doesn't dim it - e.g. a var the program only clamps in bounds), else
 * 0. Token-bounded like `@tune`. Pure string predicate. */
int repl_eval_line_has_config_tag(const char *line);

/* 1 if `line`'s trailing comment carries a whole-token `@bool` marker (the
 * tag that presents a float decl as a two-state toggle: the variable panel
 * draws a checkbox instead of a slider and clicking it writes 1 or 0, and an
 * exported knob renders `[x]`/`[ ]` instead of a number). The variable stays
 * an ordinary float - `@bool` is presentation, not a type. Token-bounded like
 * `@tune`. Pure string predicate. */
int repl_eval_line_has_bool_tag(const char *line);

/* 1 if `line`'s trailing comment carries a whole-token `@plot` marker (the
 * tag that opens the assignment value plot on that row when a document is
 * loaded), else 0. Token-bounded like `@tune`. Pure string predicate - the
 * rows it selects, and the cap on how many, are the host's business (see
 * glr_assign_plot_sync_tags). */
int repl_eval_line_has_plot_tag(const char *line);

/* ---- Inline numeric swatch helpers ------------------------------------- */

typedef struct {
    int   found;       /* 1 if cursor sits in a pure numeric literal arg */
    int   arg_start;   /* offset of first char (incl. leading sign) */
    int   arg_end;     /* offset one past last digit/decimal/exponent */
    float value;       /* parsed via repl_eval_expr */
} ReplNumericArgAtCursor;

ReplNumericArgAtCursor repl_eval_numeric_arg_at_cursor(const char *src,
                                                       int cursor);
float repl_eval_swatch_step(float value);
void  repl_eval_format_swatch_number(float v, char *out, int out_sz);

/* ---- Expression translation: REPL <-> C syntax ----------------------- */

/* Translate REPL expression (sin, cos, etc.) to C (sinf, cosf, etc.).
 * Used internally when parsing C-style expressions.
 *
 * Omitted optional arguments are spelled out: `rand(x)` lowers to
 * `repl_randf(x, 0)`. The C helpers have fixed signatures, while the
 * evaluator reads a missing argument out of a zero-initialized args[], so
 * the default has to become text somewhere - it lives beside the arity in
 * k_expr_builtins. rand/rand2 are the only builtins this can reach; every
 * other one has arity_min == arity_max. */
void repl_eval_expr_to_c(const char *in, char *out, int out_sz);

/* Translate C expression (sinf, cosf, etc.) back to REPL (sin, cos, etc.)
 * for display in the code panel.
 *
 * Not a left inverse of repl_eval_expr_to_c on the text, only on the
 * meaning - it is a token rewrite and does not re-derive what the source
 * spelled. It strips the `f` suffixes lowering added, and it keeps the
 * argument lowering padded in, so `rand(x)` round-trips to `rand(x, 0)`.
 * That is the same call by the evaluator's own rule (a missing iter reads
 * as 0), just not the same characters. Nothing depends on textual
 * identity here; if something ever does, the fix belongs at the round-trip
 * site, not in a rule that lets this function delete a user's explicitly
 * written `, 0`. Tests comparing REPL source text across an export/import
 * boundary collapse the two spellings through
 * tests/support/expr_equivalence.h - add an optional-argument builtin and
 * that is the other end you have to think about. */
void repl_eval_c_expr_to_repl(const char *in, char *out, int out_sz);

/* Drop the `f` suffix from every fractional literal in a source line
 * (`25.0f * t` -> `25.0 * t`), leaving string literals, identifiers,
 * integer literals and hex masks alone.
 *
 * Canonical REPL text carries no suffix; C needs one, because an
 * unsuffixed `1.2` is a double and would promote the whole expression
 * (see repl_eval_expr_to_c). The two loaders both reach this through
 * repl_load_apply_line, which is what keeps a `.glr` written with C
 * spelling reading the same whether it arrives as a file or through the
 * example catalog. */
void repl_eval_strip_c_float_suffixes(const char *in, char *out, int out_sz);

/* ---- For-loop header parsers ------------------------------------------ */

typedef struct {
    const char    *input;
    char          *var_name;
    int            var_sz;
    float         *start;
    float         *end;
    float         *step;
    const char   **body_start;
    const ExprVar *vars;
    int            num_vars;
    /* Optional explicit predef table for bound expressions. NULL keeps the live
     * table, which the runtime (flatten) path wants; compile passes its
     * ReplCompileContext snapshot here. */
    const ExprVar *predef_vars;
    int            predef_count;
    /* Optional expression-span capture: when set, the parser fires the sink
     * for each bound expression it evaluates (REPL_EXPR_ROLE_LOOP_START /
     * _END / _STEP, ordinal 0) with the exact span the evaluator consumed.
     * An omitted step fires nothing (the cache reproduces the 1.0 default
     * by having no step program). NULL is today's behavior. */
    const ReplExprCaptureSink *capture;
} ReplForHeaderParseConfig;

/* Parse REPL for-loop header: for(var, start, end[, step]) body.
 * All expressions are evaluated using available variables. Returns 1 on
 * success; *body_start points past the closing ')'. Step defaults to 1.0 if
 * omitted. */
int repl_eval_parse_for_header(const ReplForHeaderParseConfig *cfg);

/* Parse C for-loop header: for (float var = start; var < end; var += step) {
 * Returns 1 on success. Expressions are constant-folded (vars not supported). */
int repl_eval_parse_c_for_header(const char *input, char *var_name, int var_sz,
                                  float *start, float *end, float *step);

#endif /* REPL_EVAL_H */
