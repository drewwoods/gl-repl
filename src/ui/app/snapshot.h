/*
 * ui_snapshot.h - Frame-frozen UI render bundle.
 *
 * The controller builds one `UiRenderSnapshot` per frame and passes it to the
 * `ui_*_render()` / hit-test entry points. UI code reads only from this frozen
 * bundle rather than reaching back into live editor/REPL/app state. That makes
 * the snapshot the 2D counterpart of `Render3dRenderConfig` on the 3D side.
 *
 * Render-discovered values such as cursor pixel position flow back out through
 * `Ui*Output` structs instead of mid-render state mutation. By-value slices are
 * copied into the snapshot; pointer-style views refer to backing storage owned
 * by the source subsystem and remain valid for the duration of the frame.
 */
#ifndef UI_SNAPSHOT_H
#define UI_SNAPSHOT_H

#include "editor/state.h"      /* editor input/search/autocomplete view types */
#include "editor/help_session.h"
#include "app/glr_state.h"     /* app-side render policy snapshot */
#include "app/glr_config.h"    /* GLR_CONFIG_COUNT */
#include "repl/state_views.h"
#include "repl/eval.h"
#include "subsystems/tutorial/tutorial_animation.h"
#include "ui/app/editor.h"
#include "subsystems/color_picker/color_picker_state.h"
#include "subsystems/variable_panel/variable_panel_state.h"
#include "subsystems/replay/replay_state.h"
#include "subsystems/replay/replay_annotations.h"
#include "app/glr_pointer_script.h"          /* GlrTourPlaybackView */
#include "app/glr_perf_hint.h"               /* GlrPerfCulprit */
#include "ui/subsystems/variable_panel.h"   /* UiVariable / UiVariableList */
#include "ui/support/assign_plot.h"        /* AssignPlotView / title cap */
#include "ui/support/console.h"            /* ConsoleView */

#include "ui/app/state_types.h"

/* Forward decl: snapshot only carries a pointer; the full type lives
 * in ui_tabbed_overlay.h and is included by the controller (which
 * builds the value) and the renderer (which reads it). */
struct UiOverlayContent;

/* UiVariable / UiVariableList live in ui/subsystems/variable_panel.h (the
 * variable-panel renderer owns them); included above. */

/* Scene tab strip view. These constants are repeated locally instead of pulling
 * scene-slot policy macros into the snapshot contract. glr_ctrl.c asserts that
 * they stay aligned with the scene source-of-truth. */
enum { UI_SCENE_TAB_NAME_MAX = 64 };   /* == USER_SCENE_NAME_MAX */
enum { UI_SCENE_TAB_CAP = 9 };         /* == MAX_USER_SCENES + 1 */

/* Resolved reshape() projection block, frozen into the snapshot once per
 * frame by the controller so the code panel's row-count and render
 * passes (which run on opposite sides of render3d_draw_scene) always
 * agree. Dimensions hardcoded for UI-layer purity - equivalence with
 * REPL_EXPORT_PROJ_LINES / _LINE_MAX is STATIC_ASSERTed in glr_ctrl.c. */
enum { UI_RESHAPE_PROJ_LINES = 4 };    /* == REPL_EXPORT_PROJ_LINES */
enum { UI_RESHAPE_PROJ_LINE_MAX = 96 };/* == REPL_EXPORT_PROJ_LINE_MAX */

/* How a document row relates to the variable whose usage is being shown. */
typedef enum {
    UI_VARIABLE_USAGE_NONE = 0,
    UI_VARIABLE_USAGE_AFFECTED,   /* changing the variable can change the row */
    UI_VARIABLE_USAGE_NAMED       /* the row names the variable */
} UiVariableUsageKind;

enum { UI_LIGHTS_DISPLAY_MAX = 8 };
enum { UI_INIT_SECTION_MAX = 32 };
/* Worst-case conditional helper stanza, repeated locally for UI purity and
 * checked against REPL_EXPORT_GL_VECTOR_HELPER_MAX_LINES in glr_ctrl.c. */
enum { UI_GL_VECTOR_HELPER_MAX = 49 };

/* Workspace binding the tab strip's leading chip names. `name` is "" when no
 * managed workspace is bound - the chip renders that absence rather than
 * hiding, so "these are loose scenes" is a visible state. Dimension repeated
 * locally for UI-layer purity, like UI_SCENE_TAB_NAME_MAX above; glr_ctrl.c
 * STATIC_ASSERTs the equivalence. */
enum { UI_WORKSPACE_NAME_MAX = 64 };   /* == WORKSPACE_IO_NAME_MAX */

/* Destination name a menu-bar stepper tooltip shows. Wide enough for the
 * longest example / scene / tutorial title; the controller truncates. */
enum { UI_STEP_TARGET_NAME_MAX = 64 };
typedef struct {
    char name[UI_WORKSPACE_NAME_MAX];
} UiWorkspaceBinding;

typedef enum { UI_SCENE_TAB_USER = 0, UI_SCENE_TAB_EXAMPLE } UiSceneTabKind;
typedef struct {
    char           name[UI_SCENE_TAB_NAME_MAX];
    UiSceneTabKind kind;
    int            slot;    /* user-scene slot, or -1 for the example tab */
    int            active;  /* this tab is the active scene */
} UiSceneTab;
typedef struct {
    UiSceneTab tabs[UI_SCENE_TAB_CAP];
    int        count;
    int        active_idx;  /* display idx of the active tab, or -1 */
} UiSceneTabList;

typedef struct UiMenuBarView {
    int scene_editable;
    int tutorial_active;
    int example_tag_count;
    int tutorial_tag_count;
    int user_scene_count;
    UiSceneTab user_scenes[UI_SCENE_TAB_CAP - 1];
    int workspace_managed;
    char workspace_name[UI_WORKSPACE_NAME_MAX];
    int audio_playing;
    int audio_loop_mode;
    int audio_track_index;
    float audio_elapsed;
    float audio_duration;
} UiMenuBarView;

typedef struct UiRenderSnapshot {
    /* By-value state slices */
    UiViewportState           viewport;
    UiCodePanelRuntimeState   code_panel;
    UiHelpState               help;
    EditorHelpSession           help_session;
    VariablePanelViewState      variable_panel;
    UiVariableDragView          variable_drag;
    UiProfilePanelState       profile_panel;
    UiMemoryPanelState        memory_panel;
    /* Assignment-value plot. `assign_plot.series[i].cols` points at the
     * capture subsystem's own buffer for the frame; the titles are copied
     * because they are re-derived from the live source rows each frame (so
     * editing a row retitles its series instead of stranding a stale
     * label). One per series, indexed alike. */
    AssignPlotView            assign_plot;
    char                      assign_plot_titles[MAX_ASSIGN_PLOT_SERIES]
                                                [UI_ASSIGN_PLOT_TITLE_MAX];
    ConsoleView               console;
    UiStatusState             status;
    UiStatusHistory           status_history;
    EditorSearchState             search;
    EditorAutocompleteState       autocomplete;
    UiPointerState            pointer;
    GlrRenderState              render;
    ReplayRuntimeState      replay;
    GlrTourPlaybackView         tour;
    ReplSceneRuntimeState       scenes;
    EditorScrollState           scroll;
    EditorCursorBlinkState      cursor_blink;
    ColorPickerView             color_picker;

    /* Inline numeric swatch (stateless - rebuilt every frame) */
    struct {
        int   visible;
        int   arg_start;
        int   arg_end;
        float value;
        float step;
        float anchor_x;
        float anchor_y;
    }                           numeric_swatch;

    /* Pointer-shaped read-only views (storage owned by src/repl/state.c) */
    EditorInputView         editor_input;
    ReplImportExportView        import_export;
    /* Frozen once per frame so conditional <math.h> wrapper rows agree
     * between the code panel's layout and render passes. */
    unsigned                    math_collision_mask;
    char                        gl_vector_helper_lines[UI_GL_VECTOR_HELPER_MAX]
                                                      [MAX_LINE_LEN];
    int                         gl_vector_helper_line_count;

    /* UI-facing variable rows. Names are copied into the snapshot; values
     * point at the live source values for this frame. */
    UiVariable                  variable_panel_var_storage[MAX_PREDEF_VARS];
    UiVariableList              variable_panel_vars;
    /* The animation clock's row in the list above (-1 if unbound) and whether
     * it is running. REPL-owned, not variable-panel-peer state, which is why
     * they sit here beside the rows rather than in VariablePanelViewState:
     * the panel draws a frame stepper on that row, live only while paused. */
    int                         variable_panel_time_row;
    int                         variable_panel_time_playing;
    /* The variable whose rows the code panel marks: the one under the pointer
     * in the variable panel, or under the caret. `variable_usage_rows` holds
     * one UiVariableUsageKind per document row and is NULL when no usage is
     * shown, in which case `variable_usage_var` is meaningless. */
    const unsigned char        *variable_usage_rows;
    int                         variable_usage_var;

    /* Document */
    const GLCmd                *document_cmds;
    int                         document_count;
    int                         edit_line;

    /* Convenience scalars (mirror editor_input/code_panel for terse access) */
    int                         flat_program_count;
    /* Exact required count after flat-buffer overflow; display-only. The
     * executable flat_program_count remains zero in that state. */
    int                         flat_program_overflow_count;
    int                         can_undo;
    int                         can_redo;
    /* Cursor flat-cost readout: how many flat (expanded) commands the
     * cursor's enclosing scope / call site / line contributes this
     * frame (where the MAX_FLAT_COMMANDS budget is being spent). The
     * controller resolves the attribution kind to the short statusbar
     * prefix ("fn" / "scope" / "call" / "line"); an empty label hides
     * the segment. */
    int                         cursor_cost_count;
    char                        cursor_cost_label[8];
    /* Name of the funcN body the cursor sits in - its alias when the slot
     * has one, else "funcN". Empty at top level (the display() body), which
     * is what hides the statusbar segment. Resolved by the controller;
     * enclosing-scope walks are not the UI layer's to make. */
    char                        cursor_func_name[REPL_FUNC_NAME_MAX];
    /* Count of structurally unbalanced bracket commands (unmatched
     * glPushMatrix/glBegin openers + orphan glPopMatrix/glEnd closers).
     * Shown as a warning segment in the editor statusbar; 0 = balanced. */
    int                         unbalanced_count;
    /* Resolved statusbar warning. For exactly one unbalanced command this
     * names the missing counterpart (or the unmatched orphan closer); for
     * multiple commands the controller fills the legacy "%d unbalanced"
     * form. Empty when unbalanced_count is zero. */
    char                        unbalanced_warning[32];
    /* Perf-hint status-strip readout. Flat ints; the UI composes the
     * label from culprit + snap->render so a pass-count change cannot
     * leave a stale "8x" on screen. */
    int                         perf_hint_active;
    int                         perf_hint_fps;
    int                         perf_hint_culprit;        /* GlrPerfCulprit */
    int                         perf_hint_culprit_count;
    float                       anim_time;

    /* User scenes */
    int                         user_scene_active_idx;

    /* Scene tab strip - derived each frame, no persistent model */
    UiSceneTabList              scene_tabs;
    UiWorkspaceBinding          workspace;

    /* Inline scene-rename prompt. Owns its own display state (sourced
     * from editor_inline_rename_buffer) instead of riding the shared
     * transient status line, so other repl_set_status() writers can't
     * overwrite the prompt mid-rename. rename_text reuses the scene-tab
     * name cap (== USER_SCENE_NAME_MAX). */
    int                         rename_active;
    char                        rename_text[UI_SCENE_TAB_NAME_MAX];

    /* Inline file-load prompt. Same display-ownership contract as
     * rename, but sourced from editor_inline_file_prompt_buffer().
     * file_prompt_text holds the typed path; file_prompt_error holds
     * a non-empty string after a failed commit so the renderer can
     * surface the reason without using the regular status bar (which
     * this prompt strip occludes). Larger text cap because file
     * paths can include subdirectories. */
    int                         file_prompt_active;
    char                        file_prompt_text[256];
    char                        file_prompt_error[192];

    /* App-owned workspace/save/delete modal, fully formatted by the
     * controller so this pure UI snapshot has no app-layer enum dependency. */
    int                         app_modal_active;
    char                        app_modal_message[512];

    /* F1 help overlay text content (controller-adapted from REPL help
     * text; the renderer is tabbed-overlay-shaped and feature-agnostic). */
    const struct UiOverlayContent *help_content;

    /* Per-frame editor overlay snapshots (controller-pushed). */
    const UiTransformerList *editor_transformers;
    const UiHighlightList   *editor_highlights;
    const UiVirtualLineList *editor_virtual_lines;
    /* One PATH breadcrumb per frame. PATH virtual rows carry path_idx
     * into this snapshot; the UI formatter reads only this. */
    ReplReplayPathSnapshot   replay_path;

    /* Selection range materialized once so the per-row branch in the
     * code panel does not call back into clipboard helpers. */
    int                         selection_active;
    int                         selection_lo;
    int                         selection_hi;

    /* Indent + statusbar derived state. The controller computes these
     * once per frame from the depth cache so the render path does not
     * re-derive them per row or call into repl_source_scope_*. */
    int                         active_indent_chars;
    int                         trailing_indent_chars;
    /* First document row of the display() body: rows before it are the
     * file-scope prologue (global declarations and function definitions)
     * and render ABOVE `void display(void) {`. Resolved once per frame
     * from the source scope, like the indent fields above, so the panel
     * stays free of repl_source_scope_* calls. Equals document_count for
     * a declarations-and-functions-only document. */
    int                         display_body_start;
    int                         in_begin_block;
    GLenum                      current_begin_mode;
    int                         current_begin_block_valid;
    int                         current_begin_block_start;
    int                         current_begin_block_end;
    /* The cursor's gluBegin(GLU_POLYGON) ... gluEnd() extent, contours
     * included. Separate from the glBegin extent because the two nest (a
     * glBegin strip inside a tess contour) and each gates its own vertex
     * family's gutter numbers. */
    int                         current_tess_block_valid;
    int                         current_tess_block_start;
    int                         current_tess_block_end;
    /* The display number (REPL_VERTEX_ORDINAL_NONE = none) the gutter shows on
     * each vertex row, taken from the flat program's own numbering: the shared
     * glVertex/gluVertex run of the row's last flat instance. Filled only for
     * rows of the two cursor blocks above - the only rows the gutter labels -
     * and NONE elsewhere and for a row the flatten never emitted (a branch
     * not taken, a function nobody calls). */
    int                         vertex_run_by_row[MAX_EDITOR_COMMANDS];

    /* Reshape() projection body, resolved once per frame by the
     * controller from the scene's nearest-steady projection (see
     * render3d_get_active_projection). The code panel expands the
     * REPL_EXPORT_RESHAPE_PROJ_SENTINEL footer slot from this, so its
     * row-count and render passes agree even when a 2D/3D transition
     * changes the line count mid-frame. */
    char                        reshape_proj_lines[UI_RESHAPE_PROJ_LINES]
                                                  [UI_RESHAPE_PROJ_LINE_MAX];
    int                         reshape_proj_count;

    /* One-week pass: snapshot purity boundary extensions */
    EditorBufferView            editor_buffer;
    UiLineOverrideList          line_overrides;

    TutorialFadeView            tutorial_fade;

    char                        lights_pre_camera_lines[UI_LIGHTS_DISPLAY_MAX][MAX_LINE_LEN];
    int                         lights_pre_camera_count;
    char                        lights_display_lines[UI_LIGHTS_DISPLAY_MAX][MAX_LINE_LEN];
    int                         lights_display_count;

    char                        init_section_lines[UI_INIT_SECTION_MAX][MAX_LINE_LEN];
    int                         init_section_count;

    /* Snapshot purity additions for config, tutorials, and examples */
    UiMenuBarView               menu_bar;
    int                         config_values[GLR_CONFIG_COUNT];
    struct {
        int active;
        int tutorial_idx;
    }                           tutorial;

    /* Menu-bar Prev/Next steppers: the hover tooltip names where a step
     * would land. The controller resolves all three strings - the catalogs,
     * the cycle order and the keymap action that matches the destination
     * (F12 family for scenes, F11 for lessons) are app-layer knowledge - so
     * the renderer only composes them. Empty `name` means the step has
     * nowhere to go and the tooltip is suppressed. */
    struct {
        char name[UI_STEP_TARGET_NAME_MAX];
        char noun[16];                        /* "Example" / "Scene" / "Lesson" */
        char shortcut[KEYMAP_SHORTCUT_LABEL_MAX];
    }                           step_target[2];   /* [0] = prev, [1] = next */

    /* View-mode swatch (2D/3D toggle, left of the Replay pin). ortho_mode
     * is the committed target (Render3dViewMode); projection_mix is the live
     * 2D<->3D blend in [0,1] (0 = ortho/2D, 1 = perspective/3D) from
     * glr_ctrl_view_projection_mix(). The swatch derives its steady/
     * cross-fade/cube visual purely from this pair. */
    int                         view_ortho_mode;
    float                       view_projection_mix;

    /* Monotonic stamp assigned by glr_ctrl_build_ui_snapshot(), unique to
     * this build. Snapshots are stack values in several callers, so their
     * addresses are recycled; anything caching work derived from a snapshot
     * must key on this rather than on the pointer. 0 = never built by the
     * controller, which is what makes such a cache miss instead of matching
     * a stale entry. */
    unsigned                    build_serial;
} UiRenderSnapshot;

#endif /* UI_SNAPSHOT_H */
