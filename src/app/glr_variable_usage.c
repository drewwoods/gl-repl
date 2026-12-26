/*
 * glr_variable_usage.c - Pick the variable whose usage is on show.
 */
#include "app/glr_variable_usage.h"

#include "editor/state.h"
#include "repl/variable_usage.h"
#include "ui/app/panels.h"
#include "ui/app/variable_panel_view.h"

/* The variable-panel row under the pointer. The bare row test comes first
 * because it is cheap and usually fails; the layered test then rules out a row
 * covered by a menu or another panel. That test leaves modal help to its
 * caller, so help is ruled out here. */
static int usage_hovered_var(const UiRenderSnapshot *snap) {
    UiVariablePanelView view;
    UiHit hit;
    int row;

    if (!snap->variable_panel.visible || snap->help.visible)
        return -1;
    view = ui_app_variable_panel_view(snap);
    if (!ui_variable_panel_hit_row(&view, snap->pointer.mouse_x,
                                   snap->pointer.mouse_y, &row))
        return -1;
    hit = ui_panels_hit_test_above_gl_state(snap, snap->pointer.mouse_x,
                                            snap->pointer.mouse_y,
                                            snap->variable_panel_vars.count);
    /* The clock row's stepper is still the clock row. */
    return hit.kind == UI_HIT_VARIABLE_SLIDER ||
           hit.kind == UI_HIT_VARIABLE_TIME_STEP ? row : -1;
}

/* The variable the caret touches on a committed row. Not while a new row is
 * being typed, and not during replay, where the parked caret is not what the
 * user is looking at - the same terms as the other caret-driven markers. */
static int usage_caret_var(const UiRenderSnapshot *snap) {
    if (editor_insert_mode() || snap->replay.active)
        return -1;
    return repl_variable_usage_slot_at_cursor(
        repl_variable_usage_live(), repl_eval_predef_view(), snap->edit_line,
        snap->editor_input.input, snap->editor_input.cursor_pos);
}

void glr_variable_usage_fill_snapshot(UiRenderSnapshot *snap) {
    static unsigned char rows[MAX_EDITOR_COMMANDS];
    const ReplVariableUsage *usage;
    ReplExprDepMask bit;
    int var = snap->variable_drag.active_var;

    if (var < 0)
        var = usage_hovered_var(snap);
    if (var < 0)
        var = usage_caret_var(snap);
    if (var < 0 || var >= snap->variable_panel_vars.count)
        return;

    usage = repl_variable_usage_live();
    bit = (ReplExprDepMask)1u << var;
    for (int i = 0; i < snap->document_count && i < MAX_EDITOR_COMMANDS; i++)
        rows[i] = (unsigned char)(
            (usage->named[i] & bit)    ? UI_VARIABLE_USAGE_NAMED
          : (usage->affected[i] & bit) ? UI_VARIABLE_USAGE_AFFECTED
                                       : UI_VARIABLE_USAGE_NONE);
    snap->variable_usage_rows = rows;
    snap->variable_usage_var = var;
    snap->variable_panel_var_storage[var].usage_shown = 1;
}
