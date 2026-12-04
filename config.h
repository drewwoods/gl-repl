/*
 * config.h - Project-wide compile-time configuration constants.
 *
 * Home for shared, dependency-free limits and the small set of app-wide
 * compile-time defaults that intentionally cross REPL / editor / UI /
 * render3d boundaries without dragging in domain-specific headers.
 *
 * Stays dependency-free on purpose: REPL-pipeline files (parse,
 * compile, apply, flatten, export) include this just for
 * REPL_STATUS_TEXT_MAX and shouldn't transitively pull in render3d or
 * UI types. Defaults that REFERENCE render3d/UI enums live in
 * `src/app/glr_defaults.h`; only callers of those defaults pay the include.
 *
 * NOTE: This file is for *compile-time* configuration. User-toggleable
 * runtime settings (wireframe / grid theme / etc.) live on
 * `src/app/glr_config.h` and the `g_cfg_items[]` descriptor table in
 * `src/app/glr_actions.c` - different concept, do not conflate.
 */
#ifndef CONFIG_H
#define CONFIG_H

/* Keyboard shortcut bindings. Pulled in here so the GLR_*_KEY / _MODS
 * macros reach every TU (config.h is force-included project-wide) without
 * each consumer adding an include. Safe despite this file's
 * dependency-free contract: keymap.h only references GLUT_KEY_* / Ctrl
 * codes inside macro BODIES (same lazy-expansion pattern as the FONT_*
 * macros below), so nothing resolves until a dispatch site that already
 * has the GLUT headers expands it. */
#include "keymap.h"

/* ---- Build configuration ----------------------------------------------- */

/* 1 in the debug / sanitizer / coverage builds (the Makefile defines it on
 * the command line), 0 in release. Gates defence-in-depth checks that are
 * unreachable by contract but sit on a hot path: the test suite runs in a
 * debug build, so the check keeps its coverage where a violation would be
 * caught, and release stops paying for it.
 *
 * Never gate *behavior* on this - only diagnostics. Two builds that compute
 * different results is a bug factory; a release build that skips a check
 * whose outcome is provably "no finding" is not. */
#ifndef GLR_DEBUG_CHECKS
#define GLR_DEBUG_CHECKS 0
#endif

/* ---- Shared UI primitives --------------------------------------------- */

/* Shared GLUT bitmap fonts. The fixed-width fonts have compile-time metrics
 * below for menu/layout code; proportional fonts are render-only. */
#define FONT_TINY       GLUT_BITMAP_HELVETICA_10
#define FONT_MONO       GLUT_BITMAP_9_BY_15
#define FONT_SMALL      GLUT_BITMAP_8_BY_13
#define FONT_W          9
#define FONT_H          15
#define FONT_SMALL_W    8
#define FONT_SMALL_H    13
/* FONT_TINY is proportional (Helvetica 10) - there is no per-glyph width
 * constant to match FONT_SMALL_W; measure with gl2d_text_width(). The
 * height is the cap-to-descender box used for vertical centering. */
#define FONT_TINY_H     10

/* ---- App-wide defaults retained in config.h --------------------------- */

/* Default code-panel fraction (panel width / total viewport width) on
 * startup and scene load. User-toggleable at runtime via the "Panel
 * Layout" config row, which cycles through a few presets that include
 * this default as the "Left" option. */
#define CFG_DEFAULT_PANEL_FRAC 0.45f

/* Code-panel divider drag clamps the panel fraction to this range so
 * neither the panel nor the scene can be collapsed to nothing. */
#define CFG_PANEL_FRAC_MIN 0.1f
#define CFG_PANEL_FRAC_MAX 0.9f

/* Shared adjustment multipliers for fine/coarse numeric controls:
 * in-app numeric swatches, variable-panel drag modifiers, and exported
 * @tune keyboard callbacks. Keep these here so interaction rates do not
 * drift across live and exported control paths. */
#ifndef GLR_ADJUST_COARSE_SCALE
#define GLR_ADJUST_COARSE_SCALE 10.0f
#endif
#ifndef GLR_ADJUST_FINE_SCALE
#define GLR_ADJUST_FINE_SCALE 0.2f
#endif

/* ---- Text and diagnostics --------------------------------------------- */

/* Status / diagnostic text buffer size. Compile entries write into
 * `err[REPL_STATUS_TEXT_MAX]`; ReplCompiledChange.commit_message and
 * EditorCommitResult.diagnostic carry the same width; the visible
 * status bar in `ReplStatusState` mirrors the size end-to-end. */
#define REPL_STATUS_TEXT_MAX 256

/* Intermediate diagnostic text buffer width - used by validation
 * helpers (verr), arg splitters (split_err), and parse/flatten error
 * messages that get forwarded into the final REPL_STATUS_TEXT_MAX
 * buffer with extra context wrapped around them. Half the size of the
 * visible status leaves room for the wrapping prefix at the callsite.
 * Also the on-the-wire width of ReplFlattenResult.status. */
#define REPL_DIAG_TEXT_MAX 128

/* ---- Build-time UI selection ------------------------------------------ */

/* Active UI color scheme, resolved at compile time. A bare integer
 * index into the UiTheme table in src/ui/theme.h (kept type-free here
 * so config.h stays clear of UI types per the dependency note above):
 *   0 green  1 warm  2 cyan  3 amber  4 violet  5 mono  6 neon  7 azure
 * Overridable from the build, e.g.
 * `make gl-repl CPPFLAGS=-DUI_THEME_DEFAULT=1`. theme.h STATIC_ASSERTs
 * the value is in range against the UiTheme enum. */
#ifndef UI_THEME_DEFAULT
#define UI_THEME_DEFAULT 0
#endif

/* ---- Shared storage capacities ---------------------------------------- */

/* Storage capacity of the source command document and the matching
 * editor buffer (formerly MAX_COMMANDS, renamed when the flat cap split
 * off as MAX_FLAT_COMMANDS). This constant fans out into every full
 * document copy - the 32x2 undo/redo rings and 8 user-scene slots - so
 * it is kept deliberately small; loops multiply into the flat program,
 * not into source lines, so hand-typed documents don't need more.
 * Surfaces here (not in src/repl/command.h) so neutral boundary headers
 * - source_document.h in particular - can size their structs without
 * including REPL grammar types. */
#ifndef MAX_EDITOR_COMMANDS
#define MAX_EDITOR_COMMANDS 1024
#endif

/* Storage capacity of the expanded flat program (loop-unrolled, inlined).
 * Split from the source cap: the flat side is the flatten-budget ceiling
 * for hero scenes, while MAX_EDITOR_COMMANDS fans out into undo rings and
 * user-scene slots (32+8 copies of the source arrays), so growing the
 * flat cap must not grow those. Only flat-indexed storage may use this
 * constant: ReplFlatProgramState, the vertex-label sticky table, and
 * displays of the flatten budget. */
#ifndef MAX_FLAT_COMMANDS
#define MAX_FLAT_COMMANDS 8192
#endif

/* Maximum characters in a single canonical source line, including the
 * trailing NUL. Same neutrality argument as MAX_EDITOR_COMMANDS. */
#ifndef MAX_LINE_LEN
#define MAX_LINE_LEN 256
#endif

/* Maximum source-command rows touched by a single compiled change -
 * insert_many block batches, comment toggles, etc. The neutral
 * SourceTextChange in source_document.h sizes its text[] array by this
 * constant so the translator from ReplCompiledChange.text[] copies
 * 1:1 without a bound mismatch. */
#ifndef MAX_COMMIT_CMDS
#define MAX_COMMIT_CMDS 16
#endif

/* Maximum length of a predefined variable name (including NUL).
 * Sizes ExprVar.name, undo snapshot name arrays, scene slot snapshots,
 * compiled-change predef ops, variable-panel drag state, and every
 * local buffer that holds a parsed identifier destined for the predef
 * table. Lives here (not in eval.h) so lightweight subsystem headers
 * can reference it without pulling in REPL eval types. */
#ifndef REPL_PREDEF_NAME_MAX
#define REPL_PREDEF_NAME_MAX 16
#endif

/*
 * MAX_PREDEF_VARS - global user-declared REPL variables
 * MAX_EXPR_VARS   - local lexical scope at parse/eval time
 *
 * They are independent limits: MAX_PREDEF_VARS caps persistent `float x;`
 * slots (one is reserved for built-in `t`), while MAX_EXPR_VARS caps a
 * single expression's visible local identifier snapshot (loop iterators and
 * function parameters). Predefined globals are passed separately through
 * ReplPredefView / ExprCtx, so a full global table does not consume local
 * expression slots. The guard below keeps override builds on the conservative
 * side for stack buffer sizing.
 */
#ifndef MAX_EXPR_VARS
#define MAX_EXPR_VARS 32
#endif
#ifndef MAX_PREDEF_VARS
#define MAX_PREDEF_VARS 32
#endif
#if MAX_PREDEF_VARS > MAX_EXPR_VARS
#error "MAX_PREDEF_VARS must be <= MAX_EXPR_VARS."
#endif

/* Capacity (including NUL) of a stack-allocated indent string buffer.
 * Sized to comfortably hold any indent produced by the source-scope and
 * format helpers (2 + 2*tess_depth + 2*begin_depth + per-block-nesting)
 * for the deepest realistic REPL nesting. Lives here (not in
 * src/repl/source_scope.h) so editor / UI code can size indent buffers
 * without taking a REPL include just for the constant. */
#ifndef REPL_INDENT_TEXT_MAX
#define REPL_INDENT_TEXT_MAX 32
#endif

/* ---- App-wide file/render/timing defaults ----------------------------- */

/* Managed-workspace root and the lazily-created default workspace name. */
#ifndef GLR_WORKSPACES_ROOT_DIR
#define GLR_WORKSPACES_ROOT_DIR "./workspaces"
#endif
#ifndef GLR_DEFAULT_WORKSPACE_NAME
#define GLR_DEFAULT_WORKSPACE_NAME "default"
#endif

/* Window title. The base name stands alone at glutCreateWindow() time (no
 * scene is loaded yet); the controller then keeps the live title at
 * "<base> - <workspace> / <scene>" so the OS window, the Dock, the window
 * switcher, and every screenshot name the active workspace binding. See
 * glr_ctrl_refresh_window_title(). */
#ifndef GLR_WINDOW_TITLE_BASE
#define GLR_WINDOW_TITLE_BASE "gl-repl"
#endif
#ifndef GLR_WINDOW_TITLE_MAX
#define GLR_WINDOW_TITLE_MAX 256
#endif

/* Filename holding persisted audio state (track, position, volume).
 * Resolved against the working directory when that is writable, else
 * against the per-user data dir (glr_paths_default_audio_state_file()).
 * On the web backend it is used verbatim as the localStorage key. */
#ifndef GLR_AUDIO_STATE_FILE_NAME
#define GLR_AUDIO_STATE_FILE_NAME "audio_state.ini"
#endif

/* Maximum filesystem path length (including NUL). Used by workspace,
 * scene file, and general path operations. */
#ifndef GLR_PATH_MAX
#define GLR_PATH_MAX 1024
#endif

/* Default filename suggested by the "Load Scene…" file prompt
 * (File menu → Load Scene, src/app/glr_actions.c). Also the seed value
 * the prompt's inline-file-prompt module documents in its header. */
#ifndef DEFAULT_SCENE_FILE
#define DEFAULT_SCENE_FILE "my_scene.c"
#endif

/* Recovery filename. On Ctrl+Q (or SIGINT), and before Load Workspace
 * discards the current in-memory scene, the controller writes a recovery
 * copy of the live scene here so an unintended exit / workspace load never
 * silently clobbers the user's real scene. Reload with
 * `./sample recovery.c`. See src/app/glr_ctrl.c. */
#ifndef QUIT_RECOVERY_FILE
#define QUIT_RECOVERY_FILE "recovery.c"
#endif

/* Polygon-offset depth-bias constants for the outline pass. Shared by
 * the live app controller (src/app/glr_ctrl.c) and the export path
 * (src/repl/export.c) so both rendering modes use the same depth bias
 * when drawing wire outlines over the filled pass. Dependency-free
 * compile-time constants - folded here from the former
 * outline_offset.h, matching this header's cross-layer-constant
 * contract.
 *
 * The FACTOR term must be O(1), not epsilon: a wide outline
 * (glLineWidth > 1) centered on a polygon edge overhangs the polygon
 * boundary by half its width, and those overhang fragments extrapolate
 * the face's plane - landing *behind* an adjacent face's fill by that
 * face's depth slope per pixel. Only the slope-proportional factor term
 * can beat that; with a near-zero factor the depth test clips half the
 * line wherever the neighboring face is steep, making outline widths
 * vary visibly along a single edge (1-4 px at width 3). -2 is the
 * canonical line-over-fill bias (verified against the lit-cube example;
 * hidden edges stay correctly occluded). */

/* The above works well sparsely, but with dense geometry the factor term can
 * push the outline infront the fill of a neighboring face. The -0.1 factor is a
 * compromise that keeps outlines visible in dense scenes while still avoiding
 * z-fighting on most edges. But instead bump the UNITS to -1000*/
#ifndef REPL_OUTLINE_POLYGON_OFFSET_FACTOR
#define REPL_OUTLINE_POLYGON_OFFSET_FACTOR (0.1f)
//#define REPL_OUTLINE_POLYGON_OFFSET_FACTOR (-2.0f)
#endif
#ifndef REPL_OUTLINE_POLYGON_OFFSET_UNITS
#define REPL_OUTLINE_POLYGON_OFFSET_UNITS  (-1000.0f)
#endif

/* Shared frame clock delta-time (seconds, representing ~60 fps).
 * Shared by the live app controller (src/app/glr_ctrl.c) and the replay peer
 * (src/subsystems/replay/replay.c) for visual animation ticks. */
#ifndef GLR_FRAME_DT_SECS
#define GLR_FRAME_DT_SECS 0.01667f
#endif

/* View-mode 2D/3D transition tuning. Duration of the projection blend
 * (ortho ↔ perspective) when toggling between 2D and 3D views. */
#ifndef GLR_VIEW_PROJECTION_TRANSITION_SECS
#define GLR_VIEW_PROJECTION_TRANSITION_SECS 0.60f
#endif

/* Damping decay for the camera easing during 3D->2D flattening, applied
 * before the projection blend starts. Lower values = faster decay. */
#ifndef GLR_VIEW_CAMERA_TO_2D_DECAY
#define GLR_VIEW_CAMERA_TO_2D_DECAY 0.75f
#endif

/* Code panel cursor follow scroll offset (scrolloff).
 *
 * Minimal number of screen lines kept exposed above and below the cursor
 * when the code panel follows cursor movements (like Vim's 'scrolloff').
 * Defaults to 2; overridable at compile time via -DGLR_CODE_PANEL_SCROLLOFF=<N>. */
#ifndef GLR_CODE_PANEL_SCROLLOFF
#define GLR_CODE_PANEL_SCROLLOFF 2
#endif

/* Camera ease/zoom tuning. Target decay is the per-frame damping applied
 * by glr_camera_ease_to: at 0.93, each 16ms tick applies 7% of the
 * remaining target delta. Wheel zoom step injects this amount per notch;
 * zoom velocity then decays by CAM_DECAY_ZOOM each tick.
 *
 * The zoom curve is picked by event source, not just OS: X11 (Linux) and
 * the Emscripten canvas wheel bridge both deliver exactly one
 * magnitude-blind callback per physical detent (see
 * packaging/web/gl4es_bootstrap.c's route_wheel), so glr_camera_tick
 * applies dist *= expf(vel) there - a notch is a fixed percentage of the
 * current distance at any zoom level, which is what a discrete-detent
 * source needs (the DETENT profile below). Native macOS/Cocoa turns a
 * trackpad flick into tens of precise-delta callbacks plus its own OS
 * momentum tail, so it keeps the older additive dist += vel form tuned
 * for that stream (the COCOA profile).
 *
 * Every profile is named unconditionally because Emscripten builds one
 * wasm binary for every host OS and cannot pick between them at compile
 * time the way native macOS/Linux builds do: glr_camera.c defaults to
 * DETENT there and packaging/web/gl4es_bootstrap.c switches it at runtime
 * via glr_camera_set_wheel_zoom_profile(). Apple hosts get COCOA once, at
 * startup. Everywhere else the bridge picks per wheel event: a real notch
 * stays DETENT, while a touchpad's precise pixel stream (a Windows
 * Precision Touchpad, a libinput touchpad) is accumulated into ticks and
 * zoomed under PRECISE - the same log-space curve at a tenth of the
 * travel per tick. */
#define GLR_WHEEL_ZOOM_STEP_COCOA 0.02f
#define CAM_DECAY_ZOOM_COCOA 0.82f

/* step / (1 - decay) = travel per notch, in e-folds
 * 1 / (1 - decay)     = glide length, in 16ms ticks
 * At 0.022 / 0.90 that is 0.22 e-folds (~25% of the distance) over ~10
 * ticks (~170ms) - sized for a detent wheel, where a gesture is a handful
 * of events rather than a stream, so each one needs a visible glide of
 * its own. */
#define GLR_WHEEL_ZOOM_STEP_DETENT 0.022f
#define CAM_DECAY_ZOOM_DETENT 0.90f

/* Log-space like DETENT, for ticks the web bridge accumulates from a
 * touchpad's precise deltas (GLR_WHEEL_PRECISE_SCALE: ~10 px per tick).
 * 0.004 / (1 - 0.82) = 0.022 e-folds per tick - a tenth of a DETENT notch,
 * so ~100 px of touchpad travel (one Chromium wheel notch's worth of
 * pixels) zooms as far as one notch. At the default distance of 5 that is
 * also what the additive COCOA profile travels per tick (0.11 units), so a
 * Windows touchpad matches a Mac one. The lower decay matches COCOA's:
 * the event stream, plus the OS's own momentum tail, already supplies the
 * glide that a lone detent has to synthesize. */
#define GLR_WHEEL_ZOOM_STEP_PRECISE 0.004f
#define CAM_DECAY_ZOOM_PRECISE 0.82f

#if defined(__APPLE__) && !defined(__EMSCRIPTEN__)
#define GLR_WHEEL_ZOOM_LOG_SPACE 0
#else
#define GLR_WHEEL_ZOOM_LOG_SPACE 1
#endif

#ifndef GLR_CAMERA_TARGET_DECAY
#define GLR_CAMERA_TARGET_DECAY 0.93f
#endif
#ifndef GLR_WHEEL_ZOOM_STEP
#if GLR_WHEEL_ZOOM_LOG_SPACE
#define GLR_WHEEL_ZOOM_STEP GLR_WHEEL_ZOOM_STEP_DETENT
#else
#define GLR_WHEEL_ZOOM_STEP GLR_WHEEL_ZOOM_STEP_COCOA
#endif
#endif
#ifndef CAM_DECAY_ZOOM
#if GLR_WHEEL_ZOOM_LOG_SPACE
#define CAM_DECAY_ZOOM CAM_DECAY_ZOOM_DETENT
#else
#define CAM_DECAY_ZOOM CAM_DECAY_ZOOM_COCOA
#endif
#endif

/* Standard status message buffer size for the replay visualizer. */
#ifndef REPLAY_STATUS_MSG_LEN
#define REPLAY_STATUS_MSG_LEN 64
#endif

/* ---- REPL parser limits ------------------------------------------------ */

/* Maximum nesting depth of begin/end blocks. */
#ifndef REPL_MAX_BLOCK_NEST_DEPTH
#define REPL_MAX_BLOCK_NEST_DEPTH 64
#endif

/* Maximum characters in one parsed enum argument, including the trailing
 * NUL. Bitfield slots may contain many `GL_* | GL_*` terms, so they need the
 * same capacity as a canonical source line rather than a single-token cap. */
#ifndef REPL_ENUM_ARG_MAX
#define REPL_ENUM_ARG_MAX MAX_LINE_LEN
#endif

#endif /* CONFIG_H */
