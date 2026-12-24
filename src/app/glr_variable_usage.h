/*
 * glr_variable_usage.h - Which variable's rows should the code panel mark?
 *
 * The analysis (which rows a variable reaches) belongs to
 * repl/variable_usage; the drawing belongs to the code and variable panels.
 * What is left for the app is picking the variable the user is asking about.
 */
#ifndef GLR_VARIABLE_USAGE_H
#define GLR_VARIABLE_USAGE_H

#include "ui/app/snapshot.h"

/* Pick the variable and publish its rows into an otherwise complete snapshot:
 * the pick hit-tests the panels the snapshot describes. In order: the
 * variable being dragged, the variable-panel row under the pointer, the name
 * the caret is on. With none of those the snapshot is left without usage.
 *
 * snap->variable_usage_rows points at storage shared by every snapshot, valid
 * until the next call. */
void glr_variable_usage_fill_snapshot(UiRenderSnapshot *snap);

#endif /* GLR_VARIABLE_USAGE_H */
