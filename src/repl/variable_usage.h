/*
 * src/repl/variable_usage.h - Which source rows does a global variable reach?
 *
 * Answers "where is `t` used?" for every predefined-variable slot at once, as
 * two masks per source row:
 *
 *   named     - the row spells the variable: reads it, assigns it, or
 *               declares it.
 *   affected  - changing the variable could change what the row does: the
 *               values it is given (through assignments, function arguments,
 *               loop iterators and A/B/C cells), whether it runs (an enclosing
 *               condition, or an earlier break/continue/return), or how many
 *               times it runs (an enclosing loop's bounds).
 *
 * Names resolve lexically, so a parameter, local or loop iterator that shadows
 * a global is not a use of that global.
 *
 * This is deliberately not flatten's dependency mask (expr_program.h), which
 * answers a different question - which *roots* force a rebake. After
 * `x = t * 2` a row reading `x` depends on the root `t` and no longer on `x`,
 * so that mask cannot say where `x` is used. It also only covers rows the
 * current frame reached, which would make an `if (t > 5)` body blink in and
 * out. This pass reads the source instead: both arms of every branch, each
 * loop body to a fixed point, each function with its call sites joined. The
 * answer moves only when the source does.
 *
 * Two limits, both on the side of showing less than a reader might expect:
 * the effect of GL state is not followed (a rotation by `t` is affected, the
 * vertices it goes on to move are not), and a function no reachable row calls
 * has named rows only.
 */
#ifndef REPL_VARIABLE_USAGE_H
#define REPL_VARIABLE_USAGE_H

#include "repl/command.h"
#include "repl/expr_program.h"   /* ReplExprDepMask: one bit per predef slot */
#include "source_document.h"

typedef struct {
    int             count;       /* rows covered, one entry per command */
    ReplExprDepMask named[MAX_EDITOR_COMMANDS];
    ReplExprDepMask affected[MAX_EDITOR_COMMANDS];
} ReplVariableUsage;

/* Analyze an explicit document against an explicit variable table. */
void repl_variable_usage_analyze(ReplVariableUsage *out, SourceTextView text,
                                 const GLCmd *cmds, int count,
                                 ReplPredefView predef);

/* The live document's analysis, rebuilt on the first call after a source
 * change. The pointer stays valid; the contents move with the document. */
const ReplVariableUsage *repl_variable_usage_live(void);
void repl_variable_usage_invalidate(void);

/* The variable slot the caret is on: the identifier touching `cursor` in
 * `text`, provided source row `row` names that variable. `text` may be the
 * uncommitted input buffer. Returns -1 when there is none. */
int repl_variable_usage_slot_at_cursor(const ReplVariableUsage *usage,
                                       ReplPredefView predef, int row,
                                       const char *text, int cursor);

#endif /* REPL_VARIABLE_USAGE_H */
