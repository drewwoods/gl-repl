# Architecture (Draft)

This document explains the application-level architecture of the OpenGL
immediate-mode REPL: ownership, frame coordination, view boundaries, and the
cross-layer designs that depend on them. It is both an orientation for new
contributors and a reference for maintainers changing those boundaries.

Use the companion documents according to the question you are answering:

| Need | Start here |
|---|---|
| Find a module or decide where new code belongs | [`MODULES.md`](MODULES.md) |
| Understand the REPL interpreter itself | [`src/repl/README.md`](../src/repl/README.md), then [`src/repl/ARCHITECTURE.md`](../src/repl/ARCHITECTURE.md) |
| Learn user-visible behavior | [`USER_GUIDE.md`](USER_GUIDE.md) |
| Use advanced builds, capture, export, or diagnostics | [`ADVANCED_USAGE.md`](ADVANCED_USAGE.md) |
| Understand one source subsystem in detail | Its local `README.md` under `src/` |

Read [Direction](#direction), [Ownership Model](#ownership-model),
[Core Tenets](#core-tenets), and [Target Frame Pipeline](#target-frame-pipeline)
for the architectural overview. The layer and boundary sections are the working
contracts. [Core Subsystem Features & Integrations](#core-subsystem-features--integrations)
records load-bearing applications of those contracts, and
[Developer Playbook](#developer-playbook) is the task-oriented reference.

## Direction

The project has one application frontend, built for native GLUT and for the web
through Emscripten's GLUT integration. That frontend hosts a text editor, a REPL
language pipeline, and 2D/3D renderers. Because those build targets share the
same application composition, the useful boundary is not a generic render3d
plugin API. It is an explicit flow of owned state into frame snapshots:

```text
REPL / editor / app state  ──▶  controller-built snapshots  ──▶  render3d / UI renderers
```

The REPL turns editable source into the live, user-programmed geometry. The
render3d module draws the stage around it: camera, projection, lights, grid,
axes, backdrop, accumulation, and guide overlays. The editor owns text-document
behavior; the UI presents that editor and the rest of the screen-space chrome.
The app controller coordinates the frame by reading owned state, building
snapshots, and handing those snapshots to the renderers.

[`src/app/glr_ctrl.c`](../src/app/glr_ctrl.c) is that composition point in code. Focused REPL owners
(`compile`, `load`, `normalize`, `reformat`, `bootstrap`, `program_query`,
`time`, and friends) own the source/program pipeline, while
[`src/render3d/render.c`](../src/render3d/render.c) consumes explicit per-frame config. New work should keep
that shape: add narrowly owned modules and explicit data handoffs instead of
recreating a central REPL core bucket or turning `render3d_*` into a plugin host.

## Ownership Model

Prefixes identify the owning layer:

```text
repl_*        = language, source model, flat program, replay model, input/model controllers
glr_*         = app-shell namespace: app router (glr_ctrl), camera (glr_camera),
                menu/config actions (glr_actions, glr_config), app-frame
                presentation/render-policy state (glr_state), source-document
                adapter (glr_source_document), CLI debug dumps (glr_debug)
editor_*      = text-document model + controller (under src/editor/), incl. the
                document cursor (edit-line) and the editable line buffer
render3d_*    = 3D stage: camera, projection, frame setup, decorators, 3D overlays
ui_*          = 2D editor chrome: code panel, menus, overlays, popups, HUDs
gl_repl.c/h   = GLUT entry point and small shared header
                (a `glr_*`-namespaced shell rename is on the open list)
```

> [!NOTE]
> `render3d_*` is the existing prefix, but the concept is closer to the rendered
> world or stage. It owns the camera-facing environment around the user program,
> not the saved user-scene slots (`repl_scenes`) or the REPL geometry itself.
> `world_*` or `stage_*` would describe that boundary more directly if it were
> named from scratch.

The prefix is an ownership signal, not a generic sample prefix. New `repl_*`
modules should own REPL language, source, workspace, replay, or command-model
behavior; text-document behavior belongs under `editor_*`. App-shell services
belong under `glr_*`, including
[`src/app/glr_audio.c`](../src/app/glr_audio.c) (`glr_audio_*`). Generic infrastructure keeps neutral
names such as `prof`. `gl_repl.c/h` is the one remaining name outside the
scheme; treat it as the GLUT shell entry point, not as a naming precedent.

The ownership contract is:

```text
The REPL owns the user program.
The render3d module owns the 3D stage.
The editor owns text-document behavior; UI renders its 2D view.
The controller translates REPL state into per-frame view inputs.
```

Render3d modules may consume [`FlatProgramView`](../src/repl/flatten.h#L60), [`CmdType`](../src/repl/command.h#L48), and other
command-domain data when that data is already present in the
[`Render3dRenderConfig`](../src/render3d/render_types.h#L139) or a derived frame snapshot. They should not fetch REPL
globals or call `repl_state_*` APIs directly during rendering.

## Core Tenets

The ownership model becomes enforceable through these rules:

1. **The REPL owns the user program.** It parses source, stores source commands,
   flattens loops/functions/conditionals, owns predefined variables, and owns
   replay policy.
2. **The executor is the narrow live-GL gate for user geometry.**
   [`src/repl/executor.c`](../src/repl/executor.c) turns a flat program into OpenGL calls. General `repl_*`
   modules should not casually call OpenGL.
3. **The render3d module owns the stage, not the editor.** It sets viewport,
   projection, baseline clear-color state, accumulation, baseline lighting,
   grid, axes, backdrop, light indicators, orbit target, and 3D overlay passes
   from config. The caller owns the modelview camera transform and color/depth
   buffer clears.
4. **The UI owns screen-space presentation.** UI renderers draw code rows,
   menus, popups, color picker, help, status, and profile views from snapshots
   and route mutations through the owning editor, REPL, or peer-subsystem path.
5. **The controller is the mixed layer.** The frame controller builds render3d and
   UI inputs from REPL state, calls the render3d renderer, then calls UI renderers.
   This role belongs in [`src/app/glr_ctrl.c`](../src/app/glr_ctrl.c).
6. **Replay is REPL policy.** Replay state machine, PC, mode, replay-only overlay
   toggles, baseline values, and fade/highlight decisions belong in
   `src/subsystems/replay/` (primarily
   [`replay_playback.c`](../src/subsystems/replay/replay_playback.c),
   [`replay_fade.c`](../src/subsystems/replay/replay_fade.c), and
   [`replay.c`](../src/subsystems/replay/replay.c)). Any render3d use of replay
   data should be via snapshots or
   documented transitional helpers.

## Target Frame Pipeline

The application owns the frame boundary; top-level orchestration *inside* it
belongs to the controller:

```mermaid
flowchart TD
    cb["gl_repl.c GLUT display callback"] --> fb["glr_frame_begin<br/><i>records prior callback gap,<br/>opens PROF_FRAME_TOTAL + PROF_FRAME_WORK</i>"]
    fb --> si["capture hook + glr_ctrl scripted-input stage<br/><i>PROF_SCRIPTED_INPUT</i>"]
    si --> we["glr_extedit_poll - the --watch gate<br/><i>PROF_EXTERNAL_EDIT</i>"]
    we --> frame["glr_ctrl_display_frame<br/>(called directly; no shim)"]
    frame --> s1["tick profiling"]
    s1 --> s2["rebuild autonormals if dirty"]
    s2 --> s3["rebuild flat program if dirty<br/><i>PROF_FLATTEN</i>"]
    s3 --> s4["push editor snapshots - transformers /<br/>highlights / virtual lines<br/>(replay_annotations_prepare)<br/><i>PROF_SNAPSHOT*</i>"]
    s4 --> s5["save live predefined variable values"]
    s5 --> s6["prepare replay frame if replay is active"]
    s6 --> s7["update export / camera strings"]
    s7 --> s8["build Render3dRenderConfig from REPL state<br/><i>PROF_SNAPSHOT_SCENE_CONFIG</i>"]
    s8 --> s9["build UiRenderSnapshot from REPL state<br/><i>PROF_SNAPSHOT_UI</i>"]
    s9 --> s10["render3d_draw_scene(&render3d_cfg)<br/><i>PROF_RENDER3D</i>"]
    s10 --> s11["ui_panels_render_code_panel(&ui_snap)<br/><i>PROF_UI_2D &gt; PROF_CODE_PANEL</i>"]
    s11 --> s12["ui_*_render(&ui_snap) overlays<br/><i>PROF_UI_2D &gt; PROF_UI_PANELS</i>"]
    s12 --> s13["ui_profile_panel_render(&ui_snap)<br/><i>PROF_UI_2D &gt; PROF_PROFILE_PANEL</i>"]
    s13 --> s14["restore flat count & predefined variable values"]
    s14 --> h1["splash + glr_ctrl scripted-overlay stage<br/><i>PROF_HOST_OVERLAYS</i>"]
    h1 --> fe["glr_frame_work_end<br/><i>closes PROF_FRAME_WORK</i>"]
    fe --> h2["glFinish + glutSwapBuffers<br/><i>unbracketed</i>"]
    h2 --> fx["glr_frame_ended<br/><i>closes PROF_FRAME_TOTAL,<br/>derives PROF_PRESENT</i>"]
```

Profile sections wrap each producer so snapshot construction time is
visible: `PROF_SNAPSHOT` is the aggregate, with sub-sections for
transformers, highlights, virtual lines, scene config, and ui snapshot
(see [`src/support/cpuprof.h`](../src/support/cpuprof.h)).

The 2D overlays are grouped the same way: `PROF_UI_2D` brackets the whole band
drawn over the finished scene - replay/tour HUDs, code panel, popups, profile
and memory panels - so the panel has one row for what the interface costs, and
the draws between those children that carry no section of their own land in the
parent rather than in unattributed Frame Work. It is one direct span
(`prof_begin`/`prof_end`), not an accumulated section: the assignment-plot and
console panels draw inside the stretch, while their scan phases run earlier in
the frame under their own sections. The whole UI band therefore remains the
parent of every panel draw and of the uninstrumented work between them. Nesting
is only ever claimed where it is real - the depth column in
[`src/app/glr_prof.c`](../src/app/glr_prof.c)
is checked every frame by the guard described in
[`src/support/cpuprof.h`](../src/support/cpuprof.h).

**The profiled frame is the display callback, and the application owns it.**
The FPS cadence is wider: it is the interval from one callback start to the
next. The three
[`glr_frame_begin()`](../src/app/glr_ctrl.h#L298) /
[`glr_frame_work_end()`](../src/app/glr_ctrl.h#L299) /
[`glr_frame_ended()`](../src/app/glr_ctrl.h#L300) calls bracket `gl_repl.c`'s
callback and also own the staleness/FPS tick, the GPU query-slot rotation and
the capture-mode simulation tick. They carry the plain `glr_` prefix rather
than `glr_ctrl_` because the controller is one stage inside a frame, not the
frame itself: real per-frame work runs on *both sides* of
`glr_ctrl_display_frame()` - a controller-owned scripted-input stage before
it, then the post-composite splash and controller-owned scripted overlay after
it. A bracket around the main controller render alone
understated the frame by however much those stages cost: a guided tour's
caption overlay measured ~10 ms/frame (plus ~4 ms of `glFinish` draining its
GPU work) while the frame reported a comfortable ~1.5 ms and no row named the
culprit. Any new per-frame host stage needs its own section for the same
reason - a stage inside the bracket with no row of its own is only visible as
unattributed work.

Where that section's bracket goes follows the band split: a stage whose work
sits in one callee is timed *inside* it (the scripted-overlay controller stage),
so the host callback names the stage and nothing more. Only
`PROF_SCRIPTED_INPUT` and `PROF_HOST_OVERLAYS` are bracketed in `gl_repl.c`
itself, because each spans a boot-band call plus a controller-band one and
`gl_repl.c` is the only file allowed to bridge the two (`PROF_HOST_SPLASH`
stays with them so `splash.c` keeps its minimal test link).

`PROF_EXTERNAL_EDIT` - the `--watch` poll - is bracketed there too, for a
different reason: it is a peer host-band stage rather than a child of the
scripted-input one, and its row is the number the external-editor work is
budgeted against. In steady state it is a single `stat()` and reads ~0, which
is itself the useful signal: it says the watcher costs nothing until the file
moves.

**Callback summary plus the cadence gap.** `PROF_FRAME_TOTAL` runs the whole
callback and is the **Frame Time** row; `PROF_FRAME_WORK` is the same span
stopped before the present and is **Frame Work**. An optional **Depth
Snapshot** is timed separately after work. **Present** is neither measured nor
bracketed but *derived*, `TOTAL - WORK - DEPTH_SNAPSHOT`, recorded through
[`prof_section_record_us()`](../src/support/cpuprof.h). Subtracting rather
than bracketing `glFinish` + `glutSwapBuffers` is what makes the callback parts
exhaustive: anything else after `glr_frame_work_end()` lands in Present instead
of nowhere.

The cadence row is recorded at the *next* `glr_frame_begin()`. **Frame Wait** on
native builds, or **Browser Wait** on WebAssembly, is the start-to-start frame
interval minus the completed callback's Frame Time. Therefore the previous
Frame Time plus the following wait is the wall-clock interval whose reciprocal
the FPS plot reports. The row includes refresh/event-loop pacing and, in a
browser, delayed `requestAnimationFrame` delivery and WebGL/GPU back-pressure.
It deliberately does not claim those causes can be separated by a CPU clock.
This is the number that accounts for a real 45 FPS cadence beside a 4 ms WebGL
callback.

Frame Work remains the callback-cost row. Present and Browser/Frame Wait are
informational rather than green/yellow/red work budgets (`is_slack` in
[`ProfSectionInfo`](../src/support/cpuprof.h)): a wait may be healthy refresh
pacing, so its magnitude only becomes meaningful beside Frame Time and FPS.
On a synchronous native path `glFinish` or swap can absorb deferred GPU work in
Present; on WebGL the browser can still apply rAF/compositor pacing before the
next callback, moving the visible gap to Browser Wait. The asynchronous GPU
column is still the better attribution when timer queries are available.
`test_frame_spans_host_stages` and
`test_summary_row_metadata` in
[`tests/test_glr_ctrl.c`](../tests/test_glr_ctrl.c) pin all of it on the
profiler's test clock.

The render3d frame consumes the explicit config:

```mermaid
flowchart TD
    entry["render3d_draw_scene(&render3d_cfg)"] --> vp["set viewport"]
    vp --> clear["establish GL clear color<br/>from render3d_cfg.baseline_clear_color"]
    clear --> p1

    subgraph loop["for each accumulation sample"]
        direction TB
        p1["prepare Render3dFrameRenderContext<br/>(derived camera world pos & basis)"] --> p2["apply projection (render3d-local jitter)"]
        p2 --> p3["set up baseline lighting"]
        p3 --> p4["execute user geometry<br/>(narrow execution boundary)"]
        p4 --> p5["optional post_fill_fn<br/>(controller's replay-fade overlay)"]
        p5 --> p6["buffer_read_fn hook<br/>(depth/stencil inspection)"]
        p6 --> p7["render host chrome<br/>(backdrop, grid, axes, orbit target)"]
        p7 --> p8["buffer_pass_overlay_fn hook<br/>(sparse under-guides overlay)"]
        p8 --> p9["post_overlays_fn hook<br/>(geometry-reporting overlays)"]
        p9 --> p10["accumulate sample if accumulation AA active"]
    end
    p10 -.->|next sample| p1
    p10 --> r1["post_resolve_overlays_fn hook<br/>(bitmap-text labels)"]
    r1 --> r2["buffer_resolve_overlay_fn hook<br/>(full-rect viz overlays)"]
    r2 --> r3["post-process filter pass"]
```

The exact ordering may preserve current visuals. The ownership rule still
holds: the controller prepares the data, the render3d module decides where stage and
overlay passes occur, and the REPL owns the command/replay semantics behind the
data.

The first accumulated sample uses `glAccum(GL_LOAD, 1/N)`, later samples use
`GL_ACCUM`, and the loop resolves once with `GL_RETURN`. `GL_LOAD` replaces the
accumulation target, so there is no separate accumulation-buffer clear. No
per-sample CPU fence is issued; command ordering supplies the GPU data
dependencies. On the gl4es/WebGL path each load/add still performs a full
drawing-buffer snapshot (including an implicit canvas-MSAA resolve) and an FBO
blend, so the GPU and memory-bandwidth cost grows with N even when C-side call
submission is short.

### The frame background is observed, not predicted

Nothing clears the scene rectangle on the program's behalf - the user's own
`glClear` does, exactly as the exported C does. So "what background is this
frame on?" is a question about what execution *did*, and it is answered by the
walk that did it: as `ReplExecCursor` emits `glClearColor`, `glColorMask` and
`glClear`, it records which channels each clear actually wrote and with what,
publishing a [`ReplBackgroundObservation`](../src/repl/executor.h#L64) - RGBA plus one
`known` flag - at the end of the walk. `known` is false when the program
established no background at all: no color clear, or a clear under a mask that
left a channel disabled with nothing behind it. An unknown background is never
turned into an invented RGBA.

The controller **retains** the last fully-known answer in one variable,
`g_presentation_rgba`, written by `scene_execute_adapter()` as each walk ends.
Three passes may speak for a frame (the main fill, the winding view's fill, and
the hidden-line depth fill whose one synthetic full-mask clear is that view's
clear); every other purpose publishes nothing, explicitly, and an unknown
observation is dropped rather than stored. Retention is the whole fallback
policy - a frame that established nothing keeps showing the last honest answer
instead of snapping to the default - and it is also why replay is stable: a
prefix whose PC has not reached the clear simply publishes nothing known.

Under accumulation every sample writes and the last known one wins. That is an
**endpoint approximation, not the resolved background**: the samples are summed
at 1/N and `glAccum(GL_RETURN)` presents their weighted average, so where a
clear color moves *within* a frame the pixels show the mean while the retained
value is the final sample. The two coincide for AA and camera blur (every
sample re-bakes the same clear color) and diverge only for time blur over an
animated `glClearColor` - bounded by the parser's cap on clear-color
components. The endpoint is taken deliberately: it is the sample baked at the
true frame time, and weighted background averaging was scoped out of v1.

Two vintages, and they fall out of **when** each consumer reads that one
variable - there is no second copy and no per-frame fold:

| Consumer | Reads | Vintage |
|---|---|---|
| Chrome strips | after the walk, when clearing the strips | this frame |
| Grid / axes recede fog | `glr_ctrl_build_scene_config()`, before the walk | previous frame |
| Overlay contrast `alpha_scale` | same, derived there | previous frame |
| Cursor edit guides | copy `config->alpha_scale` | previous frame |

That ordering is load-bearing and is pinned by `test_glr_ctrl`. Chrome gets the
accurate value because that is where a mismatch would show: the strips are the
largest flat area and directly adjacent to the scene rect. The lag lands on a
fog color for deliberately faint distant lines, where one frame is not
resolvable. The three previous-frame consumers share one value, so they cannot
disagree with each other. `Render3dRenderConfig` carries the two colors separately -
`baseline_clear_color` (the GL state established before the walk, always the
configured default) and `presentation_rgba` (what helpers fade toward) -
because feeding presentation history into the baseline would let a previous
frame decide the pixels this frame's own clear writes.

## Two-Level Command Model

> [!NOTE]
> This section is the app-level summary. For the full treatment of the
> `src/repl` interpreter - the [`GLCmd`](../src/repl/command.h#L127) record and provenance, the
> compile→apply edit flow, the flatten→execute frame flow, the [`ReplRuntimeState`](../src/repl/state.h#L18)
> ownership slices, and the host-effects bridge - see the module-local deep
> dive [`src/repl/ARCHITECTURE.md`](../src/repl/ARCHITECTURE.md) (with a worked
> `demo-repl --trace` walkthrough), oriented by [`src/repl/README.md`](../src/repl/README.md).

The REPL keeps source commands and flattened commands separate.

```text
source commands
    one visible / editor line per command
    │
    │ flatten
    ▼
flattened commands
    loops expanded · functions inlined ·
    conditionals resolved · provenance retained
```

Source commands are the editing model.

Flattened commands are the execution, replay, export, and 3D annotation model.

Code outside the command pipeline should use [`FlatProgramView`](../src/repl/flatten.h#L60) or a snapshot
derived from it instead of poking raw global arrays.

### Flatten cache and render-pass reuse

[`repl_flatten_commands()`](../src/repl/pipeline.h#L21) is the expensive interpreter boundary. It expands
loops/functions/conditionals, evaluates expressions and variable/scratch
assignments against the current bindings, and stores resolved [`GLCmd`](../src/repl/command.h#L127) records
in the flat program. For example:

```c
x = 2;
y = pow(2, x);
glVertex2f(x, y);
```

is cached as numeric flat commands: assignment records whose `args[]` carry
`2` and `4`, followed by a `CMD_VERTEX2F` whose `args[]` are `{ 2, 4 }`.
The cache is not an OpenGL display list, VBO, or already-submitted driver
command stream; [`src/repl/executor.c`](../src/repl/executor.c) still walks the cached `GLCmd[]` and
emits calls such as `glVertex2f(cmd.args[0], cmd.args[1])`.

[`repl_refresh_flat_program()`](../src/repl/pipeline.h) is the single live
freshness boundary used by the frame, exports, diagnostics, and replay
freshness checks. It chooses no work, an in-place value rebake, or a full
flatten from the dependency/dirty state and owns the matching profiler
section. A failed rebake restores its value-table baseline and full-flattens
before returning. While animation is playing, advancing `t` is routed by its
dependency bit: stable value-only scenes rebake, while `t`-dependent loops or
conditions full-flatten. Ordinary jitter AA, replay overlay passes, and vertex
outlines reuse the same frame-level
[`FlatProgramView`](../src/repl/flatten.h#L60)/snapshot instead of reparsing, reflattening, or re-evaluating
expressions per sample. Those passes may reapply precomputed assignment
commands from `args[]` while walking the flat stream, but the frame/probe
side-effect brackets restore predefined variables and scratch arrays so
self-referential assignments do not compound across AA samples.

**Dependency-aware rebaking is load-bearing for accumulation time blur.** Time
blur is the exception to the frame-level reuse above: each of its 2/4/8/12/16
samples sets a different transient `t` and calls
[`repl_refresh_flat_program_for_deps()`](../src/repl/pipeline.h#L26) before rendering. Phase 3 routes each
sample through the existing flat topology when `t` changes values only; scenes
whose loops, selected branches, or call snapshots depend on `t` still take the
full-flatten fallback. A saving that looks modest in a one-refresh benchmark is
therefore paid back once per sample-up to sixteen times in one displayed
frame. In practice this is what makes **Accum Blur** feasible for most
stable-topology examples, especially in the Emscripten build where repeated
full flattening is substantially more expensive. Evaluate this optimization
with accumulated *frame* cost, not only the steady-state cost of one refresh.

### Editor-Owned Text

[`GLCmd`](../src/repl/command.h#L127) is a pure parse-result struct: `type`, `args[]`, validity / vars
flags, and provenance fields (`src_cmd_idx`, `call_src_cmd_idx`, etc.).
There is no `source[]` member. Per-line canonical text lives in
`EditorBuffer.lines[MAX_EDITOR_COMMANDS][MAX_LINE_LEN]` inside **[`EditorState`](../src/editor/state.h#L207)**
([`src/editor/state.c`](../src/editor/state.c)), the editor's writable document model - *not* in
[`ReplRuntimeState`](../src/repl/state.h#L18). The parser returns both the [`GLCmd`](../src/repl/command.h#L127) and the canonical
text in `ReplParsedLine { GLCmd cmd; char text[MAX_LINE_LEN] }`; commit
code passes both to text-aware command-store APIs
(`repl_command_store_*_with_line[s]`) so the text buffer moves in lockstep
with the command array.

**The neutral source-document port.** The REPL pipeline must not depend on
[`EditorState`](../src/editor/state.h#L207), so it never touches the editor buffer directly. Instead it
reads and mutates source text through the neutral port in
[`source_document.h`](../source_document.h):

* Reads go through [`source_document_view()`](../source_document.h#L69) → [`SourceTextView`](../source_document.h#L27) (a
  `const char (*lines)[MAX_LINE_LEN]` + count), sliced by
  `source_text_line(view, idx)` (out-of-range returns `""`). Consumers:
  [`export.c`](../src/repl/export.c), [`flatten.c`](../src/repl/flatten.c) (reparse),
  [`compile.c`](../src/repl/compile.c), [`src/subsystems/replay/replay_annotations.c`](../src/subsystems/replay/replay_annotations.c).
  Notably **not** [`executor.c`](../src/repl/executor.c): it takes a flat
  program and nothing else, and renders only from baked `args[]`.
* Mutations go through [`source_document_apply_change()`](../source_document.h#L72) /
  [`source_document_insert_line()`](../source_document.h#L73) / `_replace_line()` / `_load_lines()` /
  `_clear()`, driven by a [`SourceTextChange`](../source_document.h#L55) descriptor.

Hosts provide the backing implementation by link-time symbol resolution,
not a runtime callback table:

| Host | Backing implementation |
|---|---|
| Full app | [`src/app/glr_source_document.c`](../src/app/glr_source_document.c) - forwards to [`EditorState`](../src/editor/state.h#L207) |
| Standalone `repl_demo` | [`tools/repl_demo/source_document.c`](../tools/repl_demo/source_document.c) - tiny editor-free line store |
| Tests | whichever adapter the scenario links |

`check-repl-no-direct-editor`, `check-repl-no-direct-buffer-read`,
`check-repl-no-store-text-api`, and `check-repl-document-port-owners` (all in
the `check-ownership` gate) enforce that `src/repl/*` reaches text
only through this port.

Persistence sidecars carry parallel `lines[][]` arrays:

| Persisted form | Module |
|---|---|
| Undo / redo snapshots | `editor_undo` (`EditorUndoSnapshot.editor_lines`) |
| User-scene slots | `repl_scenes` (explicit eight-slot catalog + transactional managed-workspace save/load) |
| Clipboard cmds | `EditorClipboardState.lines` |
| Single-file / workspace export | `repl_export` (no extra sidecar; reads the source-document port) |

### Managed workspace transaction

A workspace is not a directory glob. It is a directory containing a required
`.glr-workspace` manifest whose ordered `scene=` rows are the complete set of
scene files owned by the app. Manifest-less directories are rejected, and
unlisted `.c` files are neither imported nor pruned. Version 1 is deliberately
small and line-oriented:

```text
version=1
name=Demo
scene=lantern.c
scene=torus.c
active=torus.c
```

The optional `active=` row names the scene that was selected when the
workspace was saved; opening the workspace selects it again (Open Workspace and
the `./gl-repl <workspace>` bootstrap both go through
`repl_scenes_activate_loaded_slot()`). The writer only records a listed scene.
The reader treats one that names no listed scene as absent, so the load falls
back to the first scene instead of failing over a selection. A manifest without
the row selects the first scene, as before. Builds that predate the row reject
it as an unknown field.

[`src/repl/workspace_io.c`](../src/repl/workspace_io.c) validates and commits
this filesystem format. [`src/repl/scenes.c`](../src/repl/scenes.c) owns the
catalog transaction: load captures the complete old scene catalog and live
document before parsing every manifest entry, then restores both on any
failure. Save exports sibling temporary scene files, renames those files, and
publishes the manifest last. Only filenames from the previous manifest are
eligible for pruning. Each scene keeps its assigned filename when its display
name changes; a new filename is allocated only for an unpersisted scene or to
avoid colliding with an unrelated file.

The tab catalog has a hard capacity of eight. New, imported, and promoted
scenes fail without mutation at capacity; binding a workspace never enables
implicit eviction.

The app layer owns navigation and locations: `glr_paths` resolves the writable
development paths versus per-user packaged-app paths, `glr_workspaces`
enumerates named managed workspaces, `glr_modal` captures prompt input, and
`glr_actions` performs save-before-switch/recovery/open/delete choreography.
Before any user-facing managed-workspace save, it promotes a visible transient
example or retained tutorial result into a real scene slot; the lower-level
`repl_save_workspace()` remains a literal serializer of the occupied catalog.
Opening the already-bound directory is a no-op, while opening another
workspace changes camera/undo/menu state only after the REPL transaction
succeeds.

Flat commands have no text of their own. A flat command maps to its
source line through `src_cmd_idx`, resolved via
`source_text_line(source_document_view(), src_cmd_idx)`.

### Document Cursor Ownership

The active edit-line cursor is **editor-owned**: it lives in
`EditorState.document.edit_line_idx` ([`EditorDocumentState`](../src/editor/state.h#L203)) and is read
and written through [`editor_state_edit_line()`](../src/editor/state.h#L400) / `_set()` / `_clamp()`.
There is no `repl_state_edit_line()` and no cursor pointer inside
[`ReplCommandStore`](../src/repl/command_store.h#L46). The REPL pipeline never reaches into editor cursor
storage:

* The parse / compile / flatten / load layers take the cursor as an
  **explicit `int` parameter** (and cursor-shifting store/apply ops update
  a caller-owned `int *cursor_inout`).
* Higher-level pipeline entry points that genuinely need to move the
  cursor (e.g. [`scenes.c`](../src/repl/scenes.c)) go through the [`ReplHostEffects`](../src/repl/host_effects.h#L39)
  `edit_line_get` / `edit_line_set` hooks (`repl_dispatch_edit_line_*`),
  which are no-ops when no host bridge is installed.

This keeps invariant β (REPL → editor symbol references forbidden) intact;
`check-repl-no-direct-editor` is the build guard.

## Command Lifecycle

A user line follows this path:

```text
input text
    │
    ▼
commit handler
    │
    ▼
parser
    │
    ▼
source command store
    │
    ▼
flatten
    │
    ▼
render3d config / overlay snapshots
    │
    ▼
executor boundary
```

Owned stages:

| Stage | Owner |
|-------|-------|
| GLUT input dispatch (cross-subsystem routing) | [`src/app/glr_ctrl.c`](../src/app/glr_ctrl.c) |
| Editor text-document input + commit orchestration | [`src/editor/input.c`](../src/editor/input.c) + [`src/editor/commit.c`](../src/editor/commit.c) |
| Parsing | [`src/repl/parser.c`](../src/repl/parser.c) |
| Validation / compilation (pure, returns [`ReplCompiledChange`](../src/repl/compile.h#L121)) | [`src/repl/compile.c`](../src/repl/compile.c) |
| Apply (writes REPL runtime state only) | [`src/repl/apply.c`](../src/repl/apply.c) |
| Source command mutation (low-level shifts) | [`src/repl/command_store.c`](../src/repl/command_store.c) |
| Source scope/depth | [`src/repl/source_scope.c`](../src/repl/source_scope.c) |
| Flattening | [`src/repl/flatten.c`](../src/repl/flatten.c) |
| User geometry execution | [`src/repl/executor.c`](../src/repl/executor.c) |
| Export/import | [`src/repl/export.c`](../src/repl/export.c) |

Note: `repl_editor.{c,h}` and `repl_commit.{c,h}` are not part of the current
design. Their responsibilities belong to the entries above.
`check-editor-no-repl-input-shim` and `check-repl-no-commit-module` hard-guard
against either filename returning.

Outside code that needs to inject commands should use the public command/input
paths instead of directly mutating command arrays.

## Controller-Pushed Editor Snapshots

After the command pipeline has produced the current program, the controller
builds per-frame editor-overlay data once for read-only UI consumption. The
snapshot family lives in [`src/ui/app/editor.h`](../src/ui/app/editor.h):

| List | Push helper | What it carries |
|---|---|---|
| `UiTransformerList editor_transformers` | `glr_ctrl_push_color_transformers()` | One entry per editable color command (line index + RGBA + alpha/clear flags). Drives inline swatches and color-picker hit-testing. |
| `UiHighlightList editor_highlights` | `glr_ctrl_push_highlights()` | Feeding-normal and feeding-color commands, replay PC, search match, and selection. Drives gutter accents and row backgrounds. |
| `UiVirtualLineList editor_virtual_lines` | [`replay_annotations_prepare()`](../src/subsystems/replay/replay_annotations.h#L107), via `_refresh_virtual_lines()` | Replay-time substitution and evaluation rows attached to the current source line. Layout, scrolling, hit-testing, and rendering share this list, so virtual-row counts have one source of truth. |

All three lists are named slices on [`ReplRuntimeState`](../src/repl/state.h#L18). Read-only
accessors live in [`src/repl/state_views.h`](../src/repl/state_views.h); clear and append operations
live in [`src/repl/state_owners.h`](../src/repl/state_owners.h).
`UiRenderSnapshot.editor_transformers`, `editor_highlights`, and
`editor_virtual_lines` point into those slices. Future transformer kinds, such
as a numeric slider, should extend this snapshot path rather than make the UI
query live state.

## Controller Layer

The controller layer is the home for app-frame wiring.

Responsibilities:

* rebuild flat program and autonormals when dirty
* prepare replay frame clamps and restore state after rendering
* build [`Render3dRenderConfig`](../src/render3d/render_types.h#L139) and any guide/focus snapshots from REPL state
* call `render3d_draw_scene(&config)`
* call UI renderers in the correct order
* keep profiling section boundaries around render3d and UI rendering

[`src/app/glr_ctrl.c`](../src/app/glr_ctrl.c) may include both REPL headers and render3d/UI headers. Ordinary REPL
model modules should not.

[`gl_repl.c`](../gl_repl.c) and [`gl_repl.h`](../gl_repl.h) carry the GLUT app entry point and small shared
types/constants. A `glr_*`-namespaced rename of the shell is open work, and
should remain mechanical because [`gl_repl.h`](../gl_repl.h) is included broadly.

## Render3d Render Config

[`Render3dRenderConfig`](../src/render3d/render_types.h#L139) is the render3d module's explicit per-frame input. It may carry
REPL-aware data because this sample has one frontend and no plugin-host
requirement.

The controller builds the config once per frame, and [`render3d_draw_scene()`](../src/render3d/render.h#L139)
consumes it directly without calling back into REPL globals or rebuilding the
frame inputs itself. The config currently carries the execute callback,
viewport, camera pose parameters, animation time, quality flags, lighting,
backdrop mode, grid and axes theme settings, background colors, and pass
hooks (`post_fill_fn`, `post_overlays_fn`, `post_resolve_overlays_fn`, buffer viz hooks).

Render3d-local accumulation jitter does not live in the config. Derived
per-pass data belongs in [`Render3dFrameRenderContext`](../src/render3d/render_types.h#L395), for example camera world position,
camera orientation basis, and other values that helper renderers should share.

## Render3d Layer

Render3d modules own 3D rendering, projection setup, and 3D studio visuals.
(The modelview camera transform and color/depth clearing belong to the caller/program.)

Responsibilities:

* viewport and projection setup
* baseline clear color setup (before user geometry execution)
* accumulation-buffer sampling with render3d-local jitter
* generated 3D light positions and colors
* grid, axes, backdrop, light indicators, orbit target
* dispatching caller-provided pass hooks (post-fill replay fades, edit overlays, buffer viz)
* post-process filters

Neutral render3d modules such as [`src/render3d/grid.c`](../src/render3d/grid.c), [`src/render3d/axes.c`](../src/render3d/axes.c),
[`src/render3d/backdrop.c`](../src/render3d/backdrop.c), and [`src/render3d/lights.c`](../src/render3d/lights.c) should remain free of REPL
state access. REPL-aware overlays live under `src/render3d/guides/` and consume
the explicit [`Render3dGuideSnapshot`](../src/render3d/guides/guides_shared.h#L53) rather than pulling globals directly.

The default color-material enable/mode, two-sided lighting, specular color,
and shininess are ordinary editable scene commands. Fresh scenes, Clear All,
and built-in examples place those commands in the per-frame program so code
focus exposes the state that controls the rendered material. Generated light
colors remain initialization state.

### Render3d feature references

The following case studies record rendering behavior whose implementation
depends on the layer contract above. Each starts from the visual or interaction
goal, identifies the owning data path, and records the invariant or regression
trap that future changes must preserve.

#### Grid Edge-Fade Dissolve (world-radial alpha)

The reference-grid line themes dissolve their **alpha to 0 by world
radial distance from the origin** (`sqrt(x² + z²)`), reaching full
transparency at the grid extent. This is what lets the grid fade into
whatever backdrop is behind it. Do not use GL fog for this effect: fog fades
toward the **clear color**, which is wrong when a backdrop paints a different
sky behind the grid.

Pieces, all in [`src/render3d/grid.c`](../src/render3d/grid.c):

* `render3d_grid_theme_uses_edge_fade(theme)` - the membership predicate
  (declared in [`grid.h`](../src/render3d/grid.h), pure, test-visible). True for the table-driven
  line themes (minus FOG, and including XZ Ruler since it joined the spec
  table) plus the custom-path Star Chart.
* `grid_edge_fade_build()` - once per frame, caches `fade_end` / `band`
  and the offset-0 breakpoint ramp (used by the origin axes, which run
  through the origin so radius == |along|). `fade_end = extent` steady,
  and `extent * opacity` so the front sweeps inward during a hide
  transition (the same machinery is the grid's in/out animation - there
  is no separate transition fog for these themes).
* `draw_grid_line_pair()` / `grid_radial_mul()` - for each grid line at
  perpendicular offset `v`, subdivides at the radii where
  `sqrt(v² + a²)` crosses `fade_start`/`fade_end` and scales per-vertex
  alpha by the radial ramp. `GRID_EDGE_FADE_BAND` is the ramp width.
* `grid_apply_far_fog()` early-returns with `glDisable(GL_FOG)` for any
  edge-fade theme, so they never inherit the clear-color distance fog.

**Two structural traps are easy to repeat:**

1. **Per-vertex alpha needs subdivision, and the fade axis matters.**
   A two-vertex `GL_LINES` segment can carry only endpoint alpha, so an
   opaque middle with faded ends requires subdivision. Fading along each
   line is also insufficient: cross-view lines retain full alpha at their
   centers and still stack into a horizon smudge. World-radial distance
   dims those centers by their perpendicular offset and covers both line
   families.

2. **Disabling fog per-theme silently misses the custom themes.** Any
   switch must use the shared predicate, not convenient spec-table
   membership, because custom-path themes participate too. The regression
   test
   (`test_scene_grid_fog_matches_predicate`) asserts fog emission against
   [`render3d_grid_theme_uses_edge_fade()`](../src/render3d/grid.h#L55) for *every* theme at *every* extent, so
   a theme added to one set but not the other fails CI.

The underlying failure is alpha overdraw. Standard
`GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA` blending of N stacked layers of
color C over background B converges to `C + (B - C)·(1-a)^N → C`. At a
grazing angles, many far-field lines collapse into a few pixels and converge
on the line color instead of the backdrop. Radial alpha bounds that accumulation.
`GL_MIN`/`GL_MAX` would also bound it but would discard soft alpha and
anti-aliasing, so the design retains standard blending.

Before (clear-color fog → dark horizon band) and after (world-radial
alpha dissolve), same theme/camera/backdrop:

![Grid fading to a dark clear-color smudge at the horizon](images/grid-fade-smudge-before.png)

![Grid dissolving cleanly into the backdrop with the radial fade](images/grid-fade-radial-after.png)

**Per-theme fade ownership** (which mechanism each grid theme dissolves
with - keep this current when adding a theme):

| Theme(s) | Dissolve mechanism |
|---|---|
| Classic, Tron, Ember, Faint, Aurora, Synthwave, XZ Ruler | World-radial alpha (spec-table, via `draw_grid_line_pair`) |
| Star Chart | World-radial alpha (custom path, but lines route through `draw_grid_line_pair`; in the edge-fade predicate) |
| Focus | Own alpha fade by distance from the focus point (bounded magnifier) |
| Adaptive Planes | Own alpha fade by camera orientation (vertical planes) |
| Ocean, Frozen Lake | Intentional **environment fog/tint** to their *own* color (underwater teal / glacial), full-frame - not the clear color |
| Fog | Fog by design (EXP2 to clear color) |
| Radar | Opts into NV distance fog for its rings (covered by `test_nv_fog_distance_radial_optin`) |
| Tilled Field | Opaque depth-written terrain - no translucent-line stacking |
| Sketchbook | Own alpha fade (`grid_color` xn_alpha); XY-plane 2D theme, not on the radial path |
| Graph Planes | Own alpha fade (`grid_color` xn_alpha) + per-plane camera-orientation weight; 3D adaptive labelled planes |
| Checkerboard | Own alpha fade (`grid_color_surface` xn_alpha) on the lit cell fill; its per-cell labels additionally ramp alpha to zero by camera distance and are hard-culled at that same radius. No fog of its own - deliberately alpha, so far strokes dissolve into the square under them rather than toward the sky color |

Open follow-up: Radar, Fog, Tilled Field, Focus, and Adaptive Planes are
*not* on the world-radial path. Ocean/Frozen are deliberate (they own
their atmosphere and fade to their own color). The others can still fog
to the clear color when a backdrop is on; converting Radar (fade its
rings by radius - a natural radial fit) and gating the residual
clear-color fog on `backdrop == OFF` would close the gap.

#### 2D grid theme (Sketchbook)

`Sketchbook` is purpose-built for the **2D ortho view**.
Unlike every other theme - which draws its graticule in the XZ ground
plane - this draws in the **XY plane** at `z = GRID_2D_Z` (just behind the
z=0 user geometry), so it reads as a flat, front-facing grid when the
camera looks down -Z. In 3D it renders as a vertical wall spanning
`[-extent, extent]`; filtering theme availability by view mode is a
deliberate later step (the look was the first goal). It uses the shared scene
accent palette, routes line alpha through `grid_color()` (so the show/hide
fade still applies), and carries no [`GridThemeSpec`](../src/render3d/grid.c#L153),
so [`render3d_grid_theme_uses_edge_fade()`](../src/render3d/grid.h#L55) is false
and the radial edge-fade machinery is skipped. It lives as a custom arm in
`grid_dispatch_theme` in [`src/render3d/grid.c`](../src/render3d/grid.c).

- **Sketchbook** is a hand-drawn coordinate graph: each cell line is a
  multi-segment `GL_LINE_STRIP` offset by a frame-stable `grid_sketch_wobble()`
  (tapered to zero at the ends so corners still meet), drawn in two passes
  (bold + faint) for an inked feel. Lines snap to real world coordinates
  at the configurable `major` spacing and are **labelled with their actual
  value** via GLUT stroke glyphs (`grid_stroke_text`), so the labels line
  up with the gridlines. It fits the live view by reading the visible
  world half-extents straight off the ortho `GL_PROJECTION` matrix
  (`half = 1/|proj[diag]|`), centred on the camera pan, clamped so the 3D
  fallback can't explode the loop counts. Subdivides into clean decimal
  sub-units on zoom-in.

A third theme, **Graph Planes**, is the **3D** counterpart - an
adaptive-planes coordinate graph. It draws three bounded grid planes (XY
azure, ZY amber, XZ floor grey) spanning the grid `extent`; each plane's
brightness tracks how head-on the camera is to it (face weights
`xy_w`/`zy_w`/`xz_w` from `cam_rx`/`cam_ry`, which sum to 1), so a plane
edge-on to the camera fades to near nothing and the facing one is the
bright readable graph. Only the plane the camera is **nearly orthogonal
to** (face weight past a threshold) is labelled - so one X/Y, X/Z or Z/Y
plane at a time - with both in-plane axes' real coordinate values, fading
in as the view squares up. Labels are billboarded to the camera
(`grid_stroke_text_billboard`, an explicit screen-right/up world basis)
and anchored at the **visible** view edges so both axes stay on screen:
the visible half-extents come from the perspective projection
(`half = cam_dist / |proj[diag]|`) clamped to the grid extent. It is a
3D theme; in the 2D ortho view it is not meaningful (the view-mode
filtering follow-up covers hiding such mismatches).

The GLUT stroke font (`glutStrokeCharacter` / `glutStrokeWidth` /
`GLUT_STROKE_ROMAN`) is used for the scalable inked labels (and
`glMultMatrixf` for the billboard basis); the no-op stub equivalents
were added to [`tests/gl-stubs/include/GL/freeglut.h`](../tests/gl-stubs/include/GL/freeglut.h) and
[`tests/gl-stubs/include/GL/gl.h`](../tests/gl-stubs/include/GL/gl.h) so `USE_GL_STUBS` builds still compile.

#### Overlay scope contract

Overlay scope selects geometry for **vertex labels**, **normal arrows**, and
the **cursor outline highlight**. Compose the two tables below: select
instances first, then narrow primitives only in Single polygon. This is the
acceptance contract for items 1, 3, 4, and 7 of
[Scope and Overlay Maintainability](plans/done/scope-and-overlay-maintainability.md);
its source and flat queries are shared by the controller, replay, and overlays.

An *instance* is a flat-program copy of a source block or shape from loop
unrolling or function inlining; *last* means last in execution order. Cursor
matching uses source extents (including comment rows) and call-site provenance,
so a function-call row can select its emitted geometry. With no match, cursor
scopes select nothing.

| Overlay scope | Vertex labels | Normal arrows | Cursor outline highlight |
|---|---|---|---|
| Cursor block, last instance | Last matching block's authored vertices | Last matching block's authored vertices | Last matching block or shape in each outline pass |
| Cursor block, all instances | Every matching block's authored vertices | Every matching block's authored vertices | Every matching block or shape |
| Whole scene | Every authored vertex, independent of cursor | Every authored vertex, independent of cursor | Every matching block or shape; still cursor-bound |
| Cursor block, single polygon | Last instance, narrowed by vertex family below | Same instance and narrowing as labels | Last instance, narrowed by primitive kind below |

Authored vertices are `glVertex*` and `gluVertex` commands; generated GLUT or
tessellation vertices have no source row to annotate. Standing **Vertex
outlines** and **Vertex points** remain scene-wide. Each consumer requires its
own toggle. Replay's focused label and normal display are separate; cursor
highlight is disabled during replay.

| Primitive / cursor position | Labels and arrows in Last / All instances | Single polygon: labels and arrows | Single polygon: outline highlight |
|---|---|---|---|
| `glBegin(mode)` block | All authored vertices owned by the selected block copies | `glVertex*` in the cursor's GL primitive, using immediate-only ordinals | That GL primitive |
| GLU polygon, cursor on its own begin/end or between contours | All polygon-owned authored vertices across contours | Whole polygon: no cursor contour resolves | Every contour of the polygon |
| GLU contour, including its begin/end | All polygon-owned authored vertices across contours | `gluVertex` in the cursor's contour, using polygon-local tess-only ordinals | That contour's boundary, including a hole |
| `glBegin` strip nested in a GLU contour, cursor inside the strip | Both vertex families owned by the strip; the containing polygon can also match | `glVertex*` in the cursor's strip primitive **and** `gluVertex` in the cursor's contour | The strip primitive **and** the contour boundary |
| `glutSolid*` command | No labels or arrows: no authored vertices | No labels or arrows | Whole shape; falls back to Last instance |

Whole scene drops the block gate for labels and arrows in every row; its
highlight follows All instances without primitive narrowing. Last and All
instances highlight entire matching `glBegin` blocks, all contours of matching
GLU polygons, and whole matching GLUT shapes. A contour is not an instance:
its polygon owns the instance and the tess-only ordinal run.

Immediate-mode narrowing selects fixed-size point/line/triangle/quad groups.
Strips select the segment, triangle, or quad completed by the cursor vertex
(the earliest containing primitive for initial vertices); a fan includes
vertex 0 and its selected pair. `GL_POLYGON` and `GL_LINE_LOOP` keep the whole
block. Non-vertex rows select the next emitted immediate vertex, or the last
one when past the final vertex. The `glBegin` head itself and unresolved
ranges keep that family's whole block. **Narrowing must retain the cursor's
own vertex**, including a `gluVertex` inside a strip: it belongs to the
contour, not to a GL quad. `single_polygon_keeps_vertex()` in
[`edit_overlays.c`](../src/subsystems/edit_overlays/edit_overlays.c) is the shared
label/normal predicate; the tess highlight uses the same contour range.

Display indices count **both** vertex families in one zero-based run,
restarted by the innermost `glBegin` or `gluBegin(GLU_POLYGON)` head, never a
contour head. A nested strip owns its interleaved `gluVertex` rows too. The
gutter always shows that block index; a loop row may use `vn` when it
represents several vertices. Decluttered labels in All instances and Whole
scene use a global run to disambiguate copies; At vertex placement and
single-copy scopes use the shared block index, and there the gutter and scene
must agree. Immediate-only and tess-only
ordinals are for filtering, never substitute display indices. Tess-only
ordinals continue across contours, including vertices inside nested strips.

All three ordinals are computed **once**, by the flatten that builds the flat
program: `repl_flat_number_vertices()` in
[`vertex_ordinals.c`](../src/repl/vertex_ordinals.c) fills an array parallel to
the flat commands (`FlatProgramView.vertex_ord`, a `ReplVertexOrdinal` of
shared run, immediate and tess ordinal per vertex command). Nothing else
counts vertices: the replay vertex walker hands the three values to its
callbacks, `repl_flatten_cursor_polygon()` and
`repl_flatten_cursor_tess_contour()` read the immediate and tess ordinals, the
outline collector reads the tess ordinal that starts each contour, and the
code-panel gutter takes each source row's shared run from the row's last flat
instance (`repl_flatten_vertex_runs_by_row()`, delivered through the UI
snapshot). A value-only rebake re-bakes arguments and assignments but never
the order or presence of a command, so the array stays valid; every full
flatten rewrites it, and an ordinal depends only on the commands before it, so a
replay clamp reads a numbered prefix.

A valid immediate `glBegin` source extent decides block membership alone;
flat provenance is the fallback when no source extent exists. This prevents
an outdated flat range from selecting an earlier block. A GLU polygon
matches its source head **or** flat provenance, retaining selection on
comment rows between contours. These rules live in `flatten_query.c`; the
outline collector supplies known head/closing records to avoid rescanning.

Source geometry boundaries follow two rules:

- **Closing lines belong to the block they close.** Source extents include
  heads and matching `glEnd()` / `gluEnd()` rows. A contour's close selects
  that contour; the polygon's own close selects the whole polygon. An
  immediate block's close selects its final primitive in Single polygon.
  Unterminated blocks extend through the last committed row.
- **A nested `glEnd()` closes only the immediate block.** It preserves the
  enclosing GLU polygon and contour. Later `gluVertex` rows return to the
  polygon's shared display run, resuming its saved index; the tess-only run
  continues through the strip. Clearing the enclosing tess state is an
  implementation artifact, not a scope rule.

`repl_source_scope_cursor_scope()` returns the immediate block, polygon, and
contour together from the document's prefix cache. The controller and flatten
queries consume these same extents. The numbering saves the polygon's display
run while an immediate strip owns it and resumes that run at the strip's
`glEnd()`; the walker and normal-arrow gate also restore polygon selection,
and the gutter's loop-exactness state restores with them.

Transforms remain legal outside immediate blocks, including inside a contour,
but **a GLU polygon is placed by the state current at its closing
`gluEnd()`**: the tessellator buffers `gluVertex` rows and draws them all
there (or at program end, where the executor finalizes an open polygon). A
transform left applied inside a polygon therefore moves every contour,
including vertices given before it, while a nested `glBegin` strip draws
immediately under the matrix at its own rows. The vertex walker hands each
`gluVertex` to its callbacks under the polygon's close matrix, the outline
collector binds each contour to the close matrix and GL state, and the
scene-bounds walk places the polygon there; the replay tess preview follows
the same rule. A polygon with no transform inside costs nothing extra. One
gap: a polygon that pops a matrix pushed before it keeps the running matrix
in the walker and preview, which cannot reach that matrix without unwinding
their own stack.

Scope membership precedes visibility and layout: in-scope labels can be
off-screen, depth-occluded, or omitted by decluttering. Highlight Off / On /
Clipped & culled changes visibility, not membership. Plain outlines precede
all highlights so shared edges retain the highlight. GLU contour outlines
lift face culling in every mode because hole winding does not determine the
tessellated face's orientation.

Coverage: [`test_edit_overlays.c`](../tests/test_edit_overlays.c) checks scopes,
primitive/contour narrowing, cursor-vertex retention, and outline ordering;
[`test_ui.c`](../tests/test_ui.c) checks gutter/scene numbering parity;
[`test_repl_core_internal.c`](../tests/test_repl_core_internal.c) checks ranges.
The gutter/scene numbering sweep covers all four scopes at both placements
over every cursor row of the three GLU arrow examples, applying the rules
above (the label pass's own numbers against the gutter's), and an unrolled
loop covers the copy rules the single-instance scenes cannot. An outline/label
block-selection sweep covers All instances over the same rows. The
cursor-vertex sweep exercises the shared predicate, not the normal-arrow
pass's own block gate, which a two-contour arrow test covers separately.
Outline-highlight selection is swept in All instances only; the other scope
and consumer pairs rest on example assertions.

#### Edit Overlays: polygon outlines on geometry

[`src/subsystems/edit_overlays/edit_overlays.c`](../src/subsystems/edit_overlays/edit_overlays.c) draws the "Vertex
outlines" (`show_vertex_outlines`) and cursor "highlight current
polygon" (`highlight_current_poly`) overlays. `edit_overlays_render_outlines`
sets the shared overlay GL state once - lighting off, depth test on with
`glDepthMask(GL_FALSE)`, `glPolygonMode(GL_FRONT_AND_BACK, GL_LINE)`, and
`glEnable(GL_POLYGON_OFFSET_LINE)` with the negative
`REPL_OUTLINE_POLYGON_OFFSET_{FACTOR,UNITS}` (pulls the wireframe in
front of the filled surface so edges read cleanly without z-fighting) -
then collects the flat program once in `outline_collect`. The collector
records immediate blocks, GLU contours, and
GLUT shapes, with linked vertex streams so a strip nested in a contour keeps
both families in authored order. Contours draw as `GL_POLYGON` under line
polygon mode, which applies polygon offset to their boundary. Their culling
is lifted because hole winding cannot stand in for the tessellated face's
orientation.

Two loops draw the collected batches: **every plain outline first, then every
highlight**, preserving the immediate/GLU/GLUT order within each phase. Shared
edges therefore retain the highlight. Selection uses collected scope matches
and batch provenance, including empty and unterminated blocks; it performs no
additional flat-program scan. Single polygon selects vertices from a batch's
stream, retaining fan anchors and odd triangle-strip winding.

The collector uses bounded static storage: at most `MAX_FLAT_COMMANDS` batches,
vertices, scopes and matrix pushes, with baseline slots for matrices/state and
inherited planes. It keeps CPU model matrices relative to the entry camera;
`glLoadIdentity` marks a matrix absolute. Draws replay snapshots under a saved
entry matrix, without `glGetFloatv`. The shared `mat4_apply_cmd` helper in
[`transform_utils.h`](../src/repl/transform_utils.h) supplies non-stack transforms.

Clip records retain each equation and its **set-time matrix**, replayed together
when that state changes. This avoids an inverse for singular matrices.
`glPushAttrib` saves CPU state; pops restore only the groups named by the mask,
using `repl_attrib_bits_for_type`. A needed inherited plane baseline is captured
once per collection, never per batch or attribute frame. Geometry snapshots
retain clip enables, cull/front-face modes, stencil tests, and the RGB-write
gate. Drawing changes state only when its snapshot or highlight/culling policy
changes, sets line width once per phase, and keeps stencil writes disabled
throughout. Transforms and state
between immediate blocks inside a GLU contour affect those blocks; the
contour itself retains its opening snapshot.

`OverlayWalkCtx.program` is populated once per frame from
`repl_state_flat_program_view()` by
[`glr_overlay_fill_walk_ctx()`](../src/app/glr_overlay_setup.h), which
`bench_repl` also uses. With accumulation AA, collection and drawing repeat per
jitter sample; the interpreter, evaluator, and flattener are not re-entered.

**GLUT solid shapes emit no REPL-tracked vertices**, so each shape is re-drawn under
the already-active `glPolygonMode(GL_LINE)` + polygon offset, letting the
GL pipeline rasterize the wireframe itself. The actual `glutSolid*` call
goes through [`repl_executor_draw_glut_solid()`](../src/repl/executor.h#L340) (shared with the live
render loop in [`src/repl/executor.c`](../src/repl/executor.c), so the dispatch stays in one place
and the GLUT-symbol call site stays inside the executor TU). The
membership predicate is [`repl_cmd_is_glut_solid()`](../src/repl/command.h#L361) in [`src/repl/command.h`](../src/repl/command.h)
- the single source that also feeds `repl_cmd_starts_geometry_emit` and
`repl_cmd_consumes_current_color` (a new `glutSolid*` [`CmdType`](../src/repl/command.h#L48) joins all
three at once; `test_is_glut_solid_predicate` in [`tests/test_replay_walk.c`](../tests/test_replay_walk.c)
pins the set). Cursor-on-the-line picks `RENDER3D_CLR_OUTLINE_ACTIVE` at a
thicker line; otherwise the standing outline uses `RENDER3D_CLR_OUTLINE_EDGE`.
Coverage: `test_draw_glut_solid_dispatch` (executor helper, stub counts)
and section 14b of [`tests/test_repl_core_internal.c`](../tests/test_repl_core_internal.c) (drives the full pass
and asserts the shape is redrawn + polygon-mode/offset toggled, gated on
`GL_STUBS`).

The "Vertex points" overlay keeps its manual `glVertex*` walk for authored
vertices and replay-only anchors, but has the same generated-geometry escape
hatch for `glutSolid*`: when the user vertex-points toggle is on,
`render_vertex_points_glut_pass` redraws GLUT solids under
`glPolygonMode(GL_FRONT_AND_BACK, GL_POINT)`, then restores `GL_FILL`. This is
intentionally not used for replay-only mode, where the overlay means "the
single current authored anchor" rather than "every generated mesh vertex."

#### Cursor Edit Guides

The vertex/normal guides drawn at the cursor line
([`src/render3d/guides/geometry_guides.c`](../src/render3d/guides/geometry_guides.c)) render from a [`Render3dGuideSnapshot`](../src/render3d/guides/guides_shared.h#L53).
The snapshot initially comes from `glr_overlay_build_guide_snapshot()` in
[`glr_overlay_setup.c`](../src/app/glr_overlay_setup.c), but text
parsing the input line can only evaluate predefined variables. It cannot resolve
funcN-local parameters or loop-assigned values, so the controller must override
cursor arguments from the **flat** command stream before rendering guides inside
functions or loops.

[`edit_overlays_render_cursor_guides()`](../src/subsystems/edit_overlays/edit_overlays.h#L240) walks the current [`FlatProgramView`](../src/repl/flatten.h#L60) via
the replay/user-vertex walkers while tracking the modelview with
`apply_tracked_transform` / `unwind_transform_stack`. At the cursor's chosen
flat command - its first expansion, or its last when the snapshot's
`prefer_last_instance` is set by the last-instance overlay scopes -
[`cursor_guide_snapshot_with_flat_args()`](../src/subsystems/edit_overlays/edit_overlays.h#L250) replaces `vertex_args` or
`normal_args` from the already-substituted flat command. For normal guides it
also walks forward to find the live anchor point, because source-line parsing
alone cannot know the world-space vertex the normal belongs to. Argument-slot
parsing uses [`repl_scan_next_arg_delim()`](../src/repl/eval.h#L451) so nested expressions such as
`cos(i + phase)` do not truncate at an inner comma/paren.

##### Live transform guides (render-while-typing)

Transform guides ([`src/render3d/guides/transform_guides.c`](../src/render3d/guides/transform_guides.c),
`glTranslatef`/`glScalef`/`glRotatef`) render **live as you type**, before the
line is committed - the same render-while-typing affordance the vertex guides
have. The split mirrors the vertex path: the controller pre-evaluates the
partial input into `Render3dGuideSnapshot.xform_args[4]` / `xform_filled[4]`
(`parse_arg_slots()` in [`glr_overlay_setup.c`](../src/app/glr_overlay_setup.c), no eval in the render3d module), and the
render3d module re-derives the transform *kind* from the input prefix
(`transform_input_kind()`, a strncmp like `input_is_vertex_kind`) and fills the
untyped slots with the transform identity - **0 for translate/rotate, 1 for
scale** (`transform_live_cmd()`).

[`render3d_transform_guides_render_if_due()`](../src/render3d/guides/transform_guides.h#L23) uses those live args only when the
input buffer **diverges** from the committed line
(`!transform_input_matches_committed()` and not replaying); when the buffer
matches (the parked / no-edit-yet case), it draws the committed flat args
exactly as before. So one synthetic-cmd path covers both "edit a committed
transform" and "compose a new one".

**Anchoring, and the first-composition gotcha.** A live transform line usually
has no flat expansion yet (it isn't committed), so [`render3d_transform_guides_prepare()`](../src/render3d/guides/transform_guides.h#L17)
anchors at the *insertion point* - the first flat command at/after the cursor's
source line, or the **flat tail** for an appended line. Crucially,
[`render3d_transform_guides_render_if_due()`](../src/render3d/guides/transform_guides.h#L23) is **position-independent**: it
recomputes its own anchor frame (`compute_before_cursor_matrix` /
`compute_after_cursor_origin` walk the flat program themselves and
`glLoadMatrixf` an absolute matrix), so it does *not* depend on where the
vertex walk happens to be.

That independence is what makes [`edit_overlays_render_cursor_guides()`](../src/subsystems/edit_overlays/edit_overlays.h#L240) flush the
transform guide **after** the walk (and even when there is *no* walk):

* The flat-program walk drives the geometry guides (which *do* render in the
  walk's accumulated modelview) and consumes the transform plan for the
  committed / replay / mid-document cases.
* An **empty flat program** (e.g. a transform is the very first thing typed in a
  scene) skips the walk - but the post-walk flush still renders the guide. This
  is why the `cmd_count <= 0` early-out must bypass only the walk, not the
  post-walk flush.
* A **tail-anchored** plan (`cursor_flat_idx == cmd_count`) never matches a
  per-cmd walk index, so it too renders in the post-walk flush.

This is the transform analog of the vertex guide's `on_end` / `in_block`
append-row path (vertices typed inside an unterminated `glBegin` block render at
walk end); transforms have no enclosing block, so the position-independent
post-walk flush plays that role instead.

## UI Layer

The UI layer owns 2D editor rendering.

Responsibilities:

* code panel
* menus and dropdowns
* search slot
* autocomplete popup
* variable panel
* color picker
* help overlay
* profile HUD
* status banners and other screen-space overlays

UI renderers draw from a single per-frame [`UiRenderSnapshot`](../src/ui/app/snapshot.h#L115) (defined in
[`src/ui/app/snapshot.h`](../src/ui/app/snapshot.h)) that the controller builds once via
[`glr_ctrl_build_ui_snapshot()`](../src/app/glr_ctrl.h#L158) and passes to every `ui_*_render*()`
entry point. Render code does not call `repl_state_*()` directly. The
`check-ui-no-repl-state-read` Makefile guard enforces the snapshot-shaped
signature for audited renderers.

[`UiRenderSnapshot`](../src/ui/app/snapshot.h#L115) carries:

* by-value value-type slices (code_panel, replay, search, autocomplete,
  status, …) - small structs cheap to copy. Scene-presentation policy
  and most render config live **app-side**
  on `glr_state` ([`src/app/glr_state.c`](../src/app/glr_state.c)), not on [`ReplRuntimeState`](../src/repl/state.h#L18); the
  controller reads them from there when filling the snapshot. Only the
  REPL-owned render *tail* ([`ReplRenderState`](../src/repl/state_views.h#L139): the light-enable
  bitmask) remains a REPL slice.
* pointer-shaped read-only views ([`ReplVariableView`](../src/repl/state_views.h#L116), [`EditorInputView`](../src/editor/state.h#L74),
  [`ReplImportExportView`](../src/repl/state_views.h#L192), [`FlatProgramView`](../src/repl/flatten.h#L60), [`ReplPredefView`](../src/repl/eval.h#L179))
* document/flat metadata (`document_cmds`, `document_count`, `edit_line`
  - sourced editor-side via [`editor_state_edit_line()`](../src/editor/state.h#L400),
  `flat_program_count`, …)
* user-scene names + slot-used flags
* the controller-pushed editor snapshot pointers
  (`editor_transformers`, `editor_highlights`, `editor_virtual_lines`)
* per-frame derived metadata so the render path never re-derives:
  `selection_active / selection_lo / selection_hi`,
  `active_indent_chars`, `trailing_indent_chars`, `in_begin_block`,
  `current_begin_mode`

Slices that would have been heavy to copy are deliberately excluded:
[`EditorClipboardState`](../src/editor/state.h#L113) (~1.88 MB with the lines sidecar) is not on the
snapshot - the per-row selection band reads `selection_lo/_hi` instead.

**Two selection models, one clipboard.** `selection_lo/_hi` above is
the *line-range* selection used by gutter drag and the multi-line
clipboard (`anchor_idx`/`end_idx` on [`EditorSelectionState`](../src/editor/state.h#L87)). The
*input-buffer* selection is a separate character-range model on
`EditorInputState.anchor_pos`, scoped to the active edit row only
- shift+arrow, double-click word, drag-on-edit-row, and partial-line
copy/cut/paste all drive that anchor. The two share one tagged
clipboard object ([`EditorClipboardState`](../src/editor/state.h#L113) carries an [`EditorClipboardKind`](../src/editor/state.h#L107)
discriminator plus both a line array and an `input_text` slot) so
`Ctrl+V` after a partial copy pastes characters and `Ctrl+V` after a
line copy still pastes whole commands. Input selection wins over
line-range for `Ctrl+C` / `Ctrl+X` priority; the editor input-selection
tests cover the edge cases.

Mutations route through `repl_actions`, `repl_command_store`,
`variable_panel_drag`, or another REPL-owned mutation path. UI input
hit-tests (`*_hit_test`, `*_rect`) compute neutral [`UiHit`](../src/ui/core/hit.h#L60) values and
return - `glr_ctrl_router_handle_code_panel_hit` dispatches by
`UiHit.kind` to the owning subsystem. Several floating surfaces have their
own pass (front overlays, the OpenGL-state inspector, the assignment plot,
the console), and a press must consult them in paint order or it hands a
pixel to a panel another one is drawn over; that order is stated once, in
`ui_panels_hit_test_layered` ([`src/ui/app/panels.h`](../src/ui/app/panels.h)),
beside the paint order it has to match. Routing a press and *predicting* one
(the tour-HUD intercept, the divider hover cursor) both go through it.
Render-side
discoveries (e.g. the editor cursor pixel computed during the generic
text-panel pass) flow back through per-frame `Ui*Output` structs that
the controller actualizes after the render call. [`UiCodePanelOutput`](../src/ui/app/panels.h#L37) is
the code-panel instance of that pattern, and `check-ui-output-actualization`
hard-guards it. `ui_repl_code_panel_build_layout` takes a
`const UiRenderSnapshot *` and is driven by the controller
([`glr_ctrl.c`](../src/app/glr_ctrl.c)), `ui_repl_code_panel_apply_follow_scroll` is gone, and
`replay_code_panel_get_command_display_text` takes an explicit
[`SourceTextView`](../source_document.h#L27) supplied by the controller's annotation-prep pass
rather than reading live state.

### UI feature references

These references describe designs that exercise the snapshot, hit-test, and
mutation boundaries above. They are grouped here so the core UI contract is
complete before the implementation-specific material begins.

#### Code-panel scrollbar drag

The scrollbar is one geometry solve in [`src/ui/core/text_panel.c`](../src/ui/core/text_panel.c)
(`ui_text_panel_scrollbar_geometry`) shared by the draw, the hit-test, and the
drag mapping, so the drawn thumb and the grabbable thumb cannot drift apart.
The strip is inset from the panel's right edge because the resize divider's
grab band is classified *first*: a flush thumb would be unclickable in the LEFT
layout. Ownership splits the usual way - the hit-test returns
`UI_HIT_CODE_SCROLLBAR` carrying the press's grab offset (a press on the empty
track reports half the thumb height, which centers the thumb and continues as a
drag), the router owns the drag flag and feeds motion back through
`ui_repl_code_panel_scrollbar_scroll_at`, and the scroll row itself stays
editor state (`editor_scroll_set`, with cursor-follow cleared so the follow
pass cannot yank the view back mid-drag). `ui_text_panel_scroll_for_thumb_top`
is the exact inverse of the thumb placement, including the minimum-thumb clamp,
so a drag to the track's ends lands on scroll 0 and the last row.

#### Menu Flyouts And Tutorial Catalogs

The menu bar uses one submenu/flyout engine in [`src/ui/app/menu_bar.c`](../src/ui/app/menu_bar.c). The
engine is UI-pure: providers expose row count, row labels, absolute target
indices, row kind, and active state; hit-tests return [`UiHit`](../src/ui/core/hit.h#L60) values, and the
controller routes the hit to the owner.

**Config menu.** `g_cfg_items[]` in [`src/app/glr_actions.c`](../src/app/glr_actions.c) is the
descriptor table for config rows. `### ` rows are section headers, and the
Config dropdown renders one hover-only parent row per section plus a synthetic
`All` parent. The section model lives in [`src/app/glr_config.c`](../src/app/glr_config.c)
(`glr_config_section_count/_label/_range`, `glr_config_row_kind`); the `All`
row is owned by the menu layer so it is not double-counted as real config data.
Flyout item clicks route through `UI_HIT_SUBMENU_ITEM` to
`glr_cfg_cycle_row(idx, +1)` and keep the dropdown open; right-press over a
config flyout item cycles backward. Tall flyouts are clamped to the viewport and
page on mouse wheel through `ui_menu_bar_handle_wheel_scroll`, which is called
before code-panel/camera wheel handlers so scroll does not leak behind menus.

**Tutorial menu.** Tutorials use the same flyout engine, but the catalog owner
is `src/repl/tutorials.{c,h}`. Each tutorial entry declares a null-terminated
`tag_names` string list; the synthetic `ALL` tag (index 0) is returned as a
member of every entry unconditionally, so catalog literals only name real
domain tags. Top-level visible rows are tags ([`repl_tutorial_visible_tag_count()`](../src/repl/tutorials.h#L365)
hides unused tags), followed by `Restart Tutorial` / `Exit Tutorial` rows while
a tutorial is active. Tag rows are inert hover-only parents; selecting a flyout
tutorial routes through the controller to `tutorial_start(index)` and dismisses
the menu.

Catalog subheadings are free-form strings on tutorial/example entries, not a
fixed enum. The tutorial catalog currently uses contiguous Beginner,
Intermediate, and Advanced runs across Geometry, Color & Transforms, Depth &
Lighting, Animation, REPL Language, and Effects tags. The shared catalog flyout
walker emits a `### subheading` chrome row for each contiguous run with the same
subheading, so entries sharing a subheading must be contiguous within each tag
view. The metadata tests
(`test_catalog_tag_metadata`, `test_catalog_subheading_metadata`, and the
example equivalent) enforce a tag list whose names all resolve and no
interleaved subheading runs.

#### Assignment Value Plot (right-click a `var = expr;` row)

A debugging surface: right-click an assignment row and a floating panel graphs
the values that row actually produced, with min / max / mean / stddev under it.

**Why there is no executor hook.** Flatten already materializes every
*execution* of an assignment as its own flat command, with the evaluated RHS
baked into `args[0]` (`args[2]` for a `CMD_SCRATCH_ASSIGN`); the executor only
applies that number and deliberately never re-evaluates, so a self-referential
`x = x + 1` is not double-applied. That makes capture a read-only scan of the
flat program the frame was going to build anyway -
[`assign_plot_capture()`](../src/subsystems/assign_plot/assign_plot.h) in
[`src/subsystems/assign_plot/assign_plot.c`](../src/subsystems/assign_plot/assign_plot.c)
filters on the target row and reads the baked value. Nothing is added to
the hot path, and with no row targeted the function returns on its first line,
so the feature is free when the panel is closed.

The peer does not read the flat program itself. It sees an *execution trace* -
a length and an indexed `(source row, value)` read - through the
`AssignPlotHostBridge` that
[`src/app/glr_assign_plot_bridge.c`](../src/app/glr_assign_plot_bridge.c)
installs at startup; that bridge is where `src_cmd_idx`, `CMD_VAR_ASSIGN` and
the arg slot each value lives in are known. The trace is the flat program
unfiltered rather than a pre-extracted list of assignments, because the replay
marker below is placed by a flat index and both have to be in the same index
space. With no bridge installed the plot is inert, which is what lets
`src/subsystems/assign_plot` link without `src/repl`.

The scan walks the **full** flat count rather than
[`replay_exec_limit()`](../src/subsystems/replay/replay.h#L81): scrubbing a
replay must not truncate the plot, because the question is "what does this row
do over a frame", not "what has run so far".

**Replay markers.** Where the replay PC *is* shows as a vertical rule per
series instead, from
[`assign_plot_exec_progress()`](../src/subsystems/assign_plot/assign_plot.h) -
the same scan counting executions before the clamp. One rule per series, not
one shared: in `X_EXEC` mode each series spans the full width as its own
execution percentage, so a 64-iteration row and a 16-iteration row put one PC
at two different fractions.

Each rule carries a **readout**: a dot on the trace at the value that execution
produced, and the number printed beside it in the series color. The value comes
from the same scan - the trace's own sample at the last execution before the
clamp - and not from the plot columns, because a decimated column is a min/max
band whose midpoint is a number the row never computed. Readouts stack in fixed
rows down the top of the plot well rather than following their dots: two
markers a few executions apart sit within a pixel of each other, and labels
chasing the data would collide exactly when the comparison matters. Positions
and values come out of one call, so a rule and the number under it always
describe the same execution.

The marker is only true of the frame it was computed from, and unless the
simulation clock is paused the program re-flattens under the PC every frame. So
the controller turns on
[`assign_plot_set_live_capture()`](../src/subsystems/assign_plot/assign_plot.h)
for the duration of replay: the rate gate is bypassed and every frame is
captured, so the trace under the marker is the frame the PC is walking. The
panel draws the rate chip in the placeholder color while that override is in
force, the same way the `log` chip reports a request the data cannot honor.

`ASSIGN_PLOT_RATE_ONCE` is exempt from both. A one-shot is a snapshot the user
asked to freeze; overriding it would destroy the thing being looked at, and its
frozen columns are some earlier frame's, so it gets no marker either. The
capture module owns that rule (it knows the rate), which keeps the controller
from having to.

**Two X axes.** A row inside a loop runs many times per frame, so X is the
execution index within the captured frame (`ASSIGN_PLOT_X_EXEC`). A top-level
row runs exactly once, which would plot a single point - there X becomes
successive captures (`ASSIGN_PLOT_X_FRAME`) and the buffer is a scrolling time
series. The mode is re-derived from the execution count on every capture; a
flip clears the buffer *and* the statistics, since the two axes describe
different things and averaging across the change would be a lie. A capture that
finds zero executions (a false `if` dropped the row's whole block) leaves both
the mode and the history alone.

**Decimation vs. statistics.** The plot is impressionistic on purpose: a frame
with more executions than `ASSIGN_PLOT_COLS` folds into per-column min/max
envelopes, so shape and extremes survive but individual samples do not. The
statistics are fed from *every* value, never from the columns, so
min/max/mean/stddev stay exact no matter how hard the plot is decimated. They
come from [`src/support/runstats.c`](../src/support/runstats.c), which is
`histogram.c`'s statistics half extracted: assignment values are signed and
unitless, and no positive log-spaced bin range could hold them.

**Several series.** Up to `MAX_ASSIGN_PLOT_SERIES` (4) rows plot together -
Shift+right-click adds or removes one, plain right-click retargets to a single
row. `series[0]` is the primary and it alone fixes the X axis, so a row whose
execution count disagrees with the mode is **refused when it is added**
(`ASSIGN_PLOT_SERIES_INCOMPATIBLE`), judged against the flat program as it
stands at click time; a row that has never executed cannot be judged and is
admitted. In `X_FRAME` mode the shared axis has to stay meaningful column by
column, so every series appends exactly one column per capture - a series that
did not run contributes `valid = 0` (a drawn gap, uncounted by the statistics)
and one added mid-history is back-filled with gaps rather than starting short
and being stretched across captures it never saw. In `X_EXEC` mode series may
legitimately differ in execution count (two loops of different lengths), so
each is spread across the full width and X reads as normalized progress.
A frozen `once` capture is the exception: adding a row clears and re-arms the
one-shot so every series in that snapshot comes from the same frame. The same
rule bounds when the shot is spent at all - `assign_plot_capture()` only sets
`g_captured` for a frame in which *every* series ran, discarding the partial
attempt otherwise. A one-shot exists to be read across, and a frame that froze
with one row still skipped could not be, with no later frame able to repair it.
The cost is that a plot whose rows never coincide keeps scanning at the FRAME
rate; the panel says `(collecting)` while that is true.

Y is shared and deliberately so - comparison is the point - which does mean
series of very different magnitudes flatten each other; the per-series
statistics are what carry the real numbers there.

**Ownership split.** The peer subsystem owns only the target lines, the rate,
the presentation chips, and per series the buffer and statistics. The panel
*titles* are not stored - the controller re-derives each from its live source
row's left-hand side every frame (`glr_ctrl_assign_plot_title`), so editing a
row retitles its series instead of stranding a stale label, and the subsystem
stays free of any `src/editor` dependency. The drift check is correspondingly
loose: a row must still exist and still be an assignment, not still be the
*same* assignment. A row that fails it drops that series alone; the panel
closes only when the last one goes.

**Controls are mouse-only, by design.** Capture rate (once / 1 Hz / every
frame), the Y scale and the zoom are properties of one plot, not global
settings, so none has a [`keymap.h`](../keymap.h) binding or a `GlrConfigKey` -
and therefore none reaches an exported `@cfg` header. Left-press on the rate
chip cycles forward, right-press backward, mirroring the Config flyout idiom;
the two-state chips do the same thing on either button. Right-clicking the
plotted row again closes the panel, mirroring the GL-state inspector toggle.

Chip geometry is resolved once by `ap_ctrl_layout()` and consumed by both the
renderer and the hit-test - four chips whose widths change with their own state
(`1 Hz` vs `frame`, `1x` vs `2x`) is more mirrored arithmetic
than two code paths keep in step. The legend hit region works the same way, and
is hover-only: it selects whose statistics the stats block reports (resolved
from `pointer_x/_y` exactly as the histogram panel's tooltip is), so the lit
entry and the described one cannot disagree. Clicks there are consumed as inert
chrome. Panel size depends on `expanded` *and* `series_count` - the legend row
exists only past one series - so `ui_assign_plot_panel_size()` takes both and
`UiOverlayLayoutInputs` carries both to the overlay solver, which must reserve
the real footprint or the zoomed panel overlaps its neighbours.

The log-Y chip toggles a *request*; the data decides which log axis it gets.
Strictly-positive values take a plain log10 axis. Anything crossing or touching
zero takes a **symmetric** one (`AP_Y_SYMLOG`): magnitudes at or below a floor
map to the center, and above it the position is `log10(|v| / floor)` carrying
the sign. Assignment values are routinely sinusoidal, and without this the
chip was simply unavailable for the most common shape in the language - while
plotting raw `log10(|v|)` would spend most of the well on the 1e-11 dive a
sampled sine makes through its zero crossings.

The floor is `max_abs * AP_SYMLOG_REL_FLOOR`, capped at `AP_SYMLOG_MAX_FLOOR`.
Deriving it from the peak makes the plot scale-invariant - the same shape comes
out at 1e0 or 1e-6, where a fixed constant would swallow the trace whole. The
absolute term is a *ceiling* on the floor and so only binds above unit scale,
where it keeps hundredths resolvable. `ui_assign_plot_y_log_available()` is
correspondingly weak now: the only refusal left is a trace pinned at exactly
zero, which has no decade in either direction. When it cannot be honored the
axis stays linear, the chip draws in the placeholder color, and the router says
so - a refusal that looked like a dead control would be worse than no control.

Routing enters at `route_right_code_panel_hit()`
([`src/app/glr_ctrl_router.c`](../src/app/glr_ctrl_router.c)) **before** the
command-description lookup: neither assignment type has an authored description
record, so without that branch the row falls into the inert `else` and
right-click does nothing at all.

**Profiling it takes three rows, not one.** Its phases run at three different
points in the frame, and a profile section names a *place* in the frame rather
than a feature - so each phase is a row where it runs, and each nests under
whatever bracket is actually open there:

| phase | section | parent |
|---|---|---|
| flat-program scan, after the flatten refresh | `PROF_ASSIGN_PLOT_CAPTURE` | none - it runs before `PROF_SNAPSHOT` opens |
| replay-PC marker scan | `PROF_ASSIGN_PLOT_MARKERS` | `PROF_SNAPSHOT_PREP` |
| panel draw | `PROF_ASSIGN_PLOT_PANEL` | `PROF_UI_2D` |

The console's two phases (`PROF_CONSOLE_CAPTURE` under the same prep bracket,
`PROF_CONSOLE_PANEL` in the UI band) are split the same way. Reading what the
whole feature costs means adding its rows - the deliberate trade for rows that
never overlap: the single accumulated row each of these used to have spanned
several parents' spans at once, so its time was counted twice, once under itself
and once under whichever bracket it ran inside. All the rows are gated on the
panel being open, so a closed plot leaves every one of them stale (`--`), which
is the honest reading of a feature that is not running.

(This is also why the catalog could not simply grow before: `prof_sections.h`
used to sit at exactly the 64 sections a `uint64_t` section mask allowed. The
multiword [`ProfSectionSet`](../src/support/cpuprof.h) lifted that ceiling.)

#### UI Color Theming

All 2D UI chrome resolves color through [`src/ui/core/theme.h`](../src/ui/core/theme.h) (header-only,
the [`gl_2d.h`](../src/ui/core/gl_2d.h) pattern) instead of scattered `glColor*` literals. It
defines ~20 semantic `UI_TOK_*` tokens and a
`g_ui_theme_table[UiTheme][UI_TOK_COUNT]` with six rows (green default,
plus warm / cyan / amber / violet / mono from the design-rework
bundle). Neutral chrome columns are identical across rows; only the
three accent-derived tokens (`UI_TOK_ACCENT`,
`UI_TOK_DROPDOWN_ITEM_HOVER_BG`, `UI_TOK_ACCENT_GLOW_BG`) vary per
scheme. Inline `ui_clr(tok)` / `ui_clr_a(tok, alpha)` set the GL color;
the token is a compile-time constant so the lookup folds to a fixed
`.rodata` read.

Color falls into three buckets:

1. **Theme token** - accent + shared neutral chrome (surfaces, borders,
   dividers, text tiers, hover/selection): `ui_clr(UI_TOK_*)`.
2. **Named constant** - fixed, non-theme one-offs that must keep their
   hue in every scheme: the ephemeral example-tab amber, the
   variable-row data palette, dim/stale text tiers, the `#000` menubar
   rule. A local `static const` documented at the use site. (The status
   banner, messages bell/list, and inline-rename modal strip moved to
   bucket 1: neutral `RAISED`/`BORDER` surfaces with severity carried by
   the dot/text/edge-stripe via `UI_TOK_ACCENT` /
   `UI_TOK_STATUS_ERR[_TEXT]`, and the modal strip on the
   accent-derived tokens so it re-tints per scheme.)
3. **Left as-is** - computed/domain palettes that must not follow the
   accent: [`src/ui/subsystems/color_picker.c`](../src/ui/subsystems/color_picker.c) HSV math,
   [`src/ui/app/repl_code_panel.c`](../src/ui/app/repl_code_panel.c) syntax-highlight palette, the
   [`src/ui/support/cpuprof.c`](../src/ui/support/cpuprof.c) FPS gauge (red must keep meaning
   "over budget"), [`src/ui/core/text_panel.c`](../src/ui/core/text_panel.c) `k_clr_*` editor
   sub-palette. Each carries a one-line pointer back to [`src/ui/core/theme.h`](../src/ui/core/theme.h).

**Selecting the scheme.** `UI_THEME_DEFAULT` in [`config.h`](../config.h) is the
single compile-time knob: a bare integer (`0` green … `5` mono - kept
type-free so [`config.h`](../config.h) stays clear of UI types per its dependency
note) used to initialize `g_ui_theme`. It is `#ifndef`-guarded and
build-overridable, e.g. `make gl-repl CFLAGS=-DUI_THEME_DEFAULT=1`;
[`theme.h`](../src/ui/core/theme.h) `STATIC_ASSERT`s the value is in range against the [`UiTheme`](../src/ui/core/theme.h#L75)
enum. The [`ui_theme_select()`](../src/ui/core/theme.h#L132) / [`ui_theme_active()`](../src/ui/core/theme.h#L133) seam keeps call
sites stable for a future runtime switcher (e.g. a [`GlrConfigKey`](../src/app/glr_config.h#L47)
cycle) that would relocate the active index into one `.c` TU.
[`tests/test_ui_theme.c`](../tests/test_ui_theme.c) (header-only) guards table integrity: no
zeroed token, neutral tokens stable across rows, green accent ==
`#6fb36f`, and the dropdown hover is green (the Issue-1 regression).

#### Example Color Language (the shared accent palette)

Separate from the UI-chrome theming above: the *scene geometry* of the
built-in examples shares one deliberate palette so the set reads as a
designed family rather than a grab-bag of saturated primaries. The
rollout started with the Scene menu "2D" tag (assignment sketch, function
demos, recursive tree, spirograph, ripple ring, bezier) and
now also covers the line/surface 3D scenes (animated ring, animated wave
surface, GLU tessellator + cutout, transform stress) and the
kitchen-sink showcase, "Dusk lighthouse atoll" (the stress test -
redesigned from a feature hodgepodge into one coherent dusk seascape that
still exercises nested loops, recursion with `if`/`else if`/`else`, GLU
tess + cutout, GLUT solids, a parametric surface, additive points,
translucency, and bitmap text); the intent is the whole catalog over
time. The active palette (currently "Neon" - electric accents around the
brand mark's magenta; the earlier "Dusk" sets remain in
[`accent_palette.h`](../accent_palette.h) for an easy flip back) and its design
guidelines are documented in detail in
[`examples/README.md`](../examples/README.md).

These colors are literal `glColor*`, `gluColor`, and `glClearColor` values in
the affected files under [`examples/scenes/`](../examples/scenes/). `.glr` scenes are raw REPL
source strings; `.c` scenes are exported/importable files. Neither format has a
macro-substitution layer.

Golden tests lock the example colors. [`tests/test_repl_core_examples.c`](../tests/test_repl_core_examples.c)
snapshots each flattened example into
`tests/testdata/repl_examples_ui/NN.golden.txt`; the color literals are part of
the fixture, so off-palette drift fails CI. Regenerate a fixture intentionally
with `build/release/test_repl_core_examples --dump-index N`.

Capture caveat: review these scenes with the **native** backend
(`make gl-repl`, `FREEGLUT_CAPTURE_FRAMES=N ./gl-repl --example N`). The
OSMesa software rasterizer mis-renders the default Adaptive-Planes grid
as an opaque warm quad, which is an swrast artifact - not a scene color -
and would mislead a palette review. See *Headless Rendering &
Screenshots (OSMesa)* above.

## Replay Architecture

Replay is REPL-owned. Render3d may render the current visual effect, but it
should not own replay policy.

Runtime shape:

* the controller builds a [`ReplayFadePlan`](../src/subsystems/replay/replay_state.h#L75) snapshot once per frame (batches,
  alpha, skip limits, baseline predef values)
* render3d iterates the snapshot and owns the GL pass orchestration without
  calling `replay_*` or `repl_state_*`
* accumulation-AA settings are [`Render3dRenderConfig`](../src/render3d/render_types.h#L139) fields set by the controller
* 2D replay HUD lives in [`src/ui/subsystems/replay_hud.c`](../src/ui/subsystems/replay_hud.c), driven by config fields
* `render3d_*.c` files contain no `repl_state_*` or `replay_*` calls; Makefile
  checks keep that true

## Controlled Tours (transport + backstep)

Tours-menu tours are **controlled tours**: an untimed pointer script wrapped in
replay-style transport. The engine lives in
[`src/app/glr_pointer_script.c`](../src/app/glr_pointer_script.c) alongside the
env-capture run kind (`GLR_POINTER_SCRIPT`), distinguished by a [`PsRunKind`](../src/app/glr_pointer_script.c#L182)
enum - only `PS_RUN_CONTROLLED_TOUR` gets a HUD, transport, and a Done linger
that auto-closes after the final caption expires; env capture is never canceled
and never auto-stops.

At the Tours-menu boundary, a successful launch stops any active REPL replay
before the next frame captures the controlled tour's rewind baseline. Tours
therefore never inherit replay's narrowed execution/render state, and Back
cannot restore it.

Tour authors can add `# @checkpoint <id>` comments to name event boundaries.
The marker is ignored during ordinary playback; `--tour-stop <id>` restores
the tour baseline, fast-executes the prefix, and leaves the transport paused at
that boundary. This keeps long tours easy to inspect without adding a second
script or changing their normal presentation.

Runtime shape:

* **Virtual clock vs rendered frames.** The host schedules
  `glr_ctrl_run_scripted_input_frame()` once per rendered frame; that controller
  stage drives [`glr_pointer_script_frame()`](../src/app/glr_pointer_script.h#L261),
  which forks on run kind. A playing tour accumulates
  `frame_credit += speed` and spends whole credits as *virtual tour frames*
  (`0.25×`-`16×` discrete ladder), so speed rescales pointer-script timing
  without touching animation `t`, camera easing, REPL replay, status TTL, or
  audio. Paused / Done / baseline-pending / seeking tours advance no virtual
  frames.
* **Event accounting.** `g_next_event` / `g_current_event` / `g_completed_events`
  are tracked separately. Firing an event does not count it complete; its
  [`PsWait`](../src/app/glr_pointer_script.c#L236) completing does (immediate verbs complete the following virtual
  frame). Done requires `completed == count` with no in-flight event. During
  **normal playback** a `ring` is an authored beat - `PS_WAIT_RING` holds until
  its duration elapses, so a trailing ring delays Done - while `echo` and the
  click `ripple` are non-blocking decoration that never delay it. Only
  **immediate step / seek** bypasses the ring wait (a ring forced by Right or
  fast seek counts complete at once); this does not change normal playback.
* **Baseline + prefix replay.** Backstep does **not** snapshot every event. One
  whole-app baseline (`GlrTourSnapshot`, [`src/app/glr_tour_snapshot.c`](../src/app/glr_tour_snapshot.c))
  is captured on the first frame after `start_tour` (deferred so the Tours-menu
  close path is part of the baseline). Left-Arrow restores that baseline, calls
  [`glr_ctrl_after_tour_restore()`](../src/app/glr_ctrl.h#L120) to re-sync derived chrome + export strings,
  then fast-executes the prefix `[0, target)` via `ps_finish_event_immediate`
  (≤ 32 events per rendered frame; a `shell:` DOM click yields one browser
  turn). The baseline is derived-state-free: the flat program, renderer
  resources, and controller frame caches are rebuilt, not stored. Discrete
  edits/toggles/scene actions reconstruct exactly; a drag's end *position* is
  reproduced (its glide samples dispatch synchronously) but not its dynamics -
  seek suppresses animation-time, REPL-replay, view-transition, and camera ticks,
  so orbit momentum + time-driven settling are not simulated. Camera easing
  requested by the reconstructed prefix (most visibly an example's `@camera`
  block) resolves immediately inside a scoped camera-reconstruction policy. The
  target boundary therefore renders directly, instead of briefly exposing the
  restored baseline camera and replaying the scene-load ease after every Back.
  A target/ease already present in the baseline remains frozen and intact when
  no prefix event replaces it. Decorative overlays are suppressed during the
  sweep (no strobing) and then **reconstructed** at the landing by
  `ps_tour_restore_landing_overlays()`: it re-walks `[0, target)` accumulating
  each event's intrinsic playback cost (`ps_event_playback_cost`) into a virtual
  landing frame, anchors `g_frame` there, and re-creates whatever live playback
  would still be showing - chiefly a caption (`echo`) whose multi-second window
  spans later events, plus a still-live click ripple, and a ring shown fresh
  when the boundary lands directly on it. Single-slot semantics match live
  playback (only the most-recent still-live echo/ripple shows), so rewinding
  into a caption's on-screen window brings the caption back.
* **HUD.** The controller populates `snap->tour` from
  [`glr_pointer_script_tour_view()`](../src/app/glr_pointer_script.h#L182) and renders
  [`src/ui/subsystems/tour_hud.c`](../src/ui/subsystems/tour_hud.c) at the top
  of the scene, before the compositor pass and separate from the bottom replay
  HUD, so a tour demonstrating replay shows both. It defaults to a compact
  `Tour | name | [+]` strip. The same snapshot-pure UI module returns
  `UI_HIT_TOUR_HUD` over its exact compact/expanded bounds; controller routing
  toggles the transport-owned `hud_expanded` bit. That bit is intentionally
  outside `GlrTourSnapshot`, so Back reconstruction cannot rewind presentation
  choice. Every new tour resets it to compact. The compact strip carries
  `Esc exit` as well as the name - the HUD defaults collapsed, so the collapsed
  form is what a tour actually runs under, and it is the only place a keyboard
  way out is stated for most of a tour's life.
* **Ambient presence.** A 26px strip is easy to miss in both directions: at the
  start you can watch a still frame and conclude nothing happened, and mid-tour
  you can forget you are in a mode and quit it by reflex. Three layers answer
  that, split across
  [`src/app/glr_tour_presence.c`](../src/app/glr_tour_presence.c) (phase
  machine) and
  [`src/ui/subsystems/tour_presence.c`](../src/ui/subsystems/tour_presence.c)
  (pure render):
  * an **entry title card** naming the tour plus `Esc exits / Space pauses`,
    eased in and back out inside ~1.4 s so it is gone before the first caption;
  * a **breathing amber border** - four gradient bands inset from the window
    edges over a ~3 s cycle - for as long as the tour runs. It keeps breathing
    while the tour is paused, because a paused tour is still a mode you are
    inside;
  * an **exit collapse**: the band thins to nothing over ~0.4 s once the tour
    stops, so leaving is something you watch happen.

  Two placement rules make it work. It is drawn **last in the host band**,
  after `glr_compositor_postprocess_frame`, so a user's own whole-frame Post FX
  cannot paint over the chrome that says which mode the app is in. And the
  phase state lives in the **app** band, not the UI band, because the outro has
  to outlive the tour: `glr_pointer_script_tour_view()` reports `active == 0`
  and drops its `name`/`file` pointers the instant a tour stops, so
  `glr_tour_presence` latches the name into its own storage and keeps ticking.
  `glr_ctrl_render_tour_presence()` is therefore called **every frame**, tour or
  not, and self-times as `PROF_TOUR_PRESENCE`.

  It deliberately does not reuse the Post FX effect enum, which is the obvious
  wiring: that is a user setting the Config menu owns and that a tour may itself
  be demonstrating, and the two capture-based effects (chromatic aberration,
  scanlines) read the frame back every frame and smear the code panel a tour is
  asking you to read. Nothing here samples the framebuffer.

## Keyboard Shortcut Definition Sites

Keyboard shortcuts are not defined in one place. Four layers contribute
bindings, and the controller resolves them in a fixed priority order. This
section records the current routing contract and the constraints on a future
centralized keymap.

### Dispatch order (who wins a contested key)

The GLUT callbacks in [`gl_repl.c`](../gl_repl.c) only forward physical input
to the controller. The physical `glr_ctrl_*` entry points give a running
controlled tour first refusal: the transport handler
(Space/`+`/`=`/`-`/Esc, Left/Right) runs, then the tour-cancel intercept (any
other real key, a mouse click outside the tour HUD, or a wheel event stops the
tour). A left press canonically classified as `UI_HIT_TOUR_HUD` toggles
compact/expanded instead of canceling. Only input neither consumes reaches the
remaining normal routes. Synthetic input uses the explicit
`glr_ctrl_scripted_*` entry points, which bypass physical-tour arbitration and
join the same controller dispatch beneath it.

`glr_ctrl_keyboard` and `glr_ctrl_special` in
[`src/app/glr_ctrl.c`](../src/app/glr_ctrl.c) route keys. An earlier layer that consumes a key
shadows every later one:

- **ASCII keys:** Cmd→Ctrl normalization → rename modal → file-prompt modal
  → Esc router (color-picker/help close) → config menu (`` ` ``) → config
  ASCII shortcut → replay → save (Ctrl+S) → debug dump (Ctrl+Shift+D) →
  accumulation jitter (Ctrl+= / Ctrl+-) → code focus (Ctrl+Shift+F) →
  tutorial acknowledgment → quit (Ctrl+Q) → editor fallback
  (`editor_handle_key`).
- **Special keys (F-keys/arrows):** replay → config special shortcut
  (F2-F10) → audio (Ctrl+Left/Right) → help tab/scroll → help toggle (F1)
  → scene cycle (F11/F12) → editor fallback (`editor_handle_special`).

Because config routing precedes the editor, the config table wins any
contested Ctrl-letter. The editor receives only keys that no earlier layer
claimed.

### The four definition sites

| Layer | Definition site | Scope |
|---|---|---|
| **Config table** | `g_cfg_items[]` in [`src/app/glr_actions.c`](../src/app/glr_actions.c), dispatched by `glr_cfg_handle_ascii_shortcut`, `cfg_match_row`, and `glr_cfg_handle_special_shortcut` | Config toggles and cycles declared by `(key_code, is_special, modifiers)`. ASCII bindings match the modifier set exactly; Shift+F-key steps cycles backward. |
| **Editor** | `editor_handle_key` / `editor_handle_special` in [`src/editor/input.c`](../src/editor/input.c), search in [`src/editor/search.c`](../src/editor/search.c), and modal capture in [`inline_rename.c`](../src/editor/inline_rename.c) / [`inline_file_prompt.c`](../src/editor/inline_file_prompt.c) | Text, cursor, selection, commit, navigation, clipboard, undo/redo, search, reformat, comments, and printable input. |
| **Controller router** | `glr_ctrl_keyboard`, `glr_ctrl_special`, and `glr_ctrl_router_*` in [`src/app/glr_ctrl_router.c`](../src/app/glr_ctrl_router.c) | Cross-subsystem actions: save, debug dump, quit, replay jump, accumulation samples, code focus, audio track, help, scene cycle, and modal close. |
| **Peer subsystems** | [`src/subsystems/replay/replay_input.c`](../src/subsystems/replay/replay_input.c) and tutorial SET-step acknowledgment in [`src/subsystems/tutorial/tutorial_runner.c`](../src/subsystems/tutorial/tutorial_runner.c) | Active-mode keys that shadow the editor while the subsystem holds focus. |

Key-code constants live in [`include/keys.h`](../include/keys.h) (`KEY_CTRL_*`); F-key
codes come from GLUT (`GLUT_KEY_F<n>`). At the top of
`glr_ctrl_keyboard`, `editor_input_normalize_super_to_ctrl` folds macOS
Cmd+letter into Ctrl+letter, so downstream layers see one representation.

The F1 help **Editor** and **Scene** tabs are the in-app shortcut reference, and
[`USER_GUIDE.md`](USER_GUIDE.md#keyboard--mouse-reference) mirrors it outside
the app. The Scene tab's F-key rows are generated from the config table through
[`ReplHelpFkeyProvider`](../src/repl/help_text.h#L34); `glr_ctrl_help_fkey_label` reads each
row's label by `key_code`.

### Toward a centralized keymap

The config table is already a declarative registry; editor, controller, and
peer bindings remain imperative `if (key == …)` chains. A future descriptor
table could record `(key, modifiers, owning layer, action)` and drive both
priority dispatch and generated help.

That design must encode two GLUT byte-level constraints:

- Ctrl+H, Ctrl+I, Ctrl+J, and Ctrl+M alias Backspace, Tab, LF, and CR.
- Ctrl+Shift+letter is indistinguishable from Ctrl+letter in the input byte;
  Shift-specific bindings must also read `glutGetModifiers()` or
  [`editor_input_active_modifiers()`](../src/editor/input.h#L77), as the config router and
  code-focus router already do.

## Boundary Rules

### Live OpenGL / GLU calls

Allowed:

```text
render3d_*.c
ui_*.c
src/repl/executor.c
gl_repl.c        GLUT/window lifecycle and buffer swap
```

Avoid live GL calls in all other `repl_*` files. Text emission of GL command
names in parser/export/example/spec code is not a live GL call.

### GLUT calls

Allowed:

```text
gl_repl.c        GLUT callback registration, glutInit, buffer swap
                (the app-shell namespace rename is still open)
src/app/glr_ctrl.c      GLUT modifier reads + cross-layer input routing
src/editor/input.c  glutGetModifiers via editor_get_modifiers (gated behind
                editor_input_enable_glut_modifier_reads so tests stay safe)
src/repl/executor.c GLUT solid shapes (glutSolidCube/Sphere/Torus/Teapot/Cone)
                and glutBitmapCharacter for label() text. (Its GLU
                tessellator setup - gluNewTess/gluTessCallback - is GLU,
                not GLUT.) The glutSolid* call site is centralized in
                `repl_executor_draw_glut_solid()`; the edit-overlays
                outline pass re-draws shapes through that helper rather
                than naming GLUT symbols itself.
```

### Controller-only render3d wiring

Ordinary `repl_*` model files should not include `render3d_*.h`.
[`src/app/glr_ctrl.c`](../src/app/glr_ctrl.c) is the render3d/UI frame-rendering exception.
`check-app-controller-boundaries` enforces this; cross-layer constants used by
both layers (e.g. `CFG_DEFAULT_MULTISAMPLE`, `REPL_OUTLINE_POLYGON_OFFSET_*`)
live in neutral headers ([`src/app/glr_defaults.h`](../src/app/glr_defaults.h), [`config.h`](../config.h),
[`src/render3d/render_types.h`](../src/render3d/render_types.h)) that both sides include via existing transitive
paths.

There are no `ui_*` include exceptions among `repl_*` model files.
[`src/repl/export.c`](../src/repl/export.c) is UI-free: it pulls app/render3d-derived values only
through controller-installed bridges, guarded by
`check-repl-export-no-ui-layout` and `check-repl-export-via-bridge`.
[`src/app/glr_actions.c`](../src/app/glr_actions.c) is an app-shell file, so it may legitimately
include `ui_*` headers.

### Render3d state access

Target rule: `render3d_*` files consume [`Render3dRenderConfig`](../src/render3d/render_types.h#L139), [`Render3dFrameRenderContext`](../src/render3d/render_types.h#L395),
or explicit snapshot structs. They should not call `repl_state_*` directly.

`check-state-boundaries` enforces the current audited boundary.

### UI mutation boundary

`ui_*` renderers route REPL mutations through their owning peer or
through the editor commit pipeline (`repl_actions` for menu actions,
`editor_commit_apply_external_change` for picker writebacks,
`variable_panel_drag_*` for slider transactions, `replay_handle_*`
for replay buttons). `repl_state_*_mut()` accessors directly from
`ui_*` files are not permitted. Feature-specific mutable behavior lives
in peer subsystems (`color_picker`, `variable_panel`, `replay`) or in
generic renderers fed by controller-built content (`ui_tabbed_overlay`
consuming [`UiOverlayContent`](../src/ui/core/tabbed_overlay.h#L31) adapted by `glr_ctrl` from
`repl_help_text`).

`ui_*.c` files include [`src/repl/state_views.h`](../src/repl/state_views.h) only, not [`src/repl/state.h`](../src/repl/state.h)
or [`src/repl/state_owners.h`](../src/repl/state_owners.h). `check-state-views-no-owners` enforces this;
`check-ui-returns-hits-only` (baseline 0/0) keeps any new mutator
out of the input + render paths;
`check-ui-color-picker-pure` and `check-ui-replay-pure`
audit the feature-UI prefixes.

### UI / render3d independence

`ui_*` and `render3d_*` are sibling view layers. They should not include each
other's headers. Shared render-neutral helpers belong in local shared headers
or project-wide `include/` only when broadly reusable.

## Decoupling and Link Boundaries

The REPL compiler and pipeline (`src/repl/`) must remain independent of visual
rendering and the host editor environment. The codebase protects that link
boundary and routes host interactions through explicit, neutral seams.

### Standalone REPL Demo Coupling

[`tools/repl_demo/repl_demo.c`](../tools/repl_demo/repl_demo.c) is the negative boundary proof. Its
default samples run parse → command store → flatten → execute without the app
controller, editor, UI renderers, or app-owned visual state. It is headless in
every build - no window, no GL context - which is what keeps `src/ui/` out of
its link set entirely and makes it a strictly tighter proof than
`repl_live_demo` (which links `ui/core/theme.c` + the variable-panel renderer).
Windowed REPL-pipeline demonstration is `repl_live_demo`'s job.

`./demo-repl --trace` loads code through the non-editor
`repl_load_apply_line` transaction, parses and flattens it, and prints evaluated
results. It stops at the REPL boundary; undo/redo, cursor post-effects, and
tutorial presentation remain in their host modules.

### Stub-Free Link Boundary & Guards

The build system enforces a stub-free boundary:

- [`tools/repl_demo/stubs.c`](../tools/repl_demo/stubs.c) remains empty except for documentation. If
  a core REPL translation unit acquires an app, editor, or UI dependency, the
  demo fails to link.
- The Makefile's `check-ownership` gate includes focused guards such as
  `check-demo-repl-no-editor`, `check-demo-repl-stubs`, and
  `check-repl-export-via-bridge`.

### Host Bridges & Boundary Mechanisms

The app controller installs five boundary mechanisms at startup.

#### 1. Source-Document Port ([`source_document.h`](../source_document.h))

All source-text reads and mutations use `source_document_*`. The full app links
[`glr_source_document.c`](../src/app/glr_source_document.c), which forwards to
[`EditorState`](../src/editor/state.h#L207); the standalone demo links a tiny editor-free store
in [`tools/repl_demo/source_document.c`](../tools/repl_demo/source_document.c). This keeps editor state and
logic out of the core link set.

#### 2. Host-Effect Bridges ([`ReplHostEffects`](../src/repl/host_effects.h#L39))

The controller-installed [`ReplHostEffects`](../src/repl/host_effects.h#L39) bridge routes status
updates, example and input resets, scrolling, follow-scroll, and cursor parking
to the UI, editor, and peer subsystems. The demo installs only edit-line hooks;
status, editor, and tutorial hooks remain no-ops.

#### 3. Export Bridges & Layout Inputs

[`src/repl/export.c`](../src/repl/export.c) is GL-free and app-free. It receives app and render3d
values through these seams:

| Seam | Purpose |
|---|---|
| Config bridge | [`glr_actions_install_export_cfg_bridge()`](../src/app/glr_actions.h#L130) exposes `@cfg` reads and writes without coupling export to app config modules. |
| Camera bridge | [`glr_camera_export_install_bridge()`](../src/app/glr_camera_export.h#L14) formats the tagged `@camera` rows and applies a resolved pose; it does not parse - src/repl/camera_header.c is the one reader. |
| Reshape-projection bridge | Supplies the active perspective or orthographic projection to export and code-panel calculations. |
| Camera-distance source | Supplies executor point-size fallback data without linking [`glr_camera.c`](../src/app/glr_camera.c). |
| [`ReplExportLayout`](../src/repl/export.h#L263) | Passes viewport and code-panel geometry explicitly instead of calling `ui_layout_*`. |

#### 4. OS-Clipboard Bridge ([`EditorClipboardHostBridge`](../src/editor/clipboard.h#L88))

[`glr_clipboard_install()`](../src/app/glr_clipboard.h#L26) gives the editor a
way to reach the system clipboard without the editor band making a platform
call: `publish` mirrors a completed copy/cut outward, `poll_external` reports
the system clipboard on paste **only when it differs** from what we last
published or adopted.

That asymmetry is the design. The internal
[`EditorClipboardState`](../src/editor/state.h#L113) stays the thing that is
pasted, so a copy/paste that never left the app keeps its payload kind
(LINES vs. INPUT_TEXT) and its block-aware line range - round-tripping every
paste through plain OS text would flatten both. Foreign text has no kind, so
it is classified on adoption: multi-line becomes source lines, a single line
becomes input text when an input selection or insert mode can receive it.

Backend selection is compile-time, in [`glr_clipboard.c`](../src/app/glr_clipboard.c) alone: freeglut's
`glutSetClipboardString`/`glutGetClipboardString` under `GLUT_HAS_CLIPBOARD`
(implemented on the vendored fork's Cocoa backend; the others return an empty
clipboard until theirs lands), `pbcopy`/`pbpaste` on the `make build-gl-repl-glut`
Apple-framework build, and none on web - where the clipboard arrives as DOM
events through [`glr_web_io.c`](../src/app/glr_web_io.c) and no bridge is installed at all.

#### 5. Global State Reset & Dispatch Separation

- **Dispatch:** Pure structured-block validators remain in
  [`src/repl/compile.c`](../src/repl/compile.c). The non-editor
  [`repl_load_apply_line()`](../src/repl/load.h#L78) transaction handles example, import, and
  tutorial loads.
- **Reset:** [`repl_state_reset_program()`](../src/repl/state_owners.h#L137) resets core REPL
  state. [`glr_ctrl_reset_all()`](../src/app/glr_ctrl.h#L93) resets the editor, UI, and peer
  subsystems when a program is replaced wholesale.
- **App-service bootstrap:** Dump-only CLI paths bypass normal GL
  initialization but run the idempotent `glr_ctrl_install_app_services()`
  installer before loading commands.

### App-Frame State Ownership

Scene-presentation policy and most render config live in the app-side owner
[`src/app/glr_state.c`](../src/app/glr_state.c). REPL-pipeline translation units do not include
[`glr_state.h`](../src/app/glr_state.h); `check-repl-no-glr-state` enforces that boundary.
App, editor, UI, and render3d code may consume it. Only the REPL-owned render
tail-[`ReplRenderState`](../src/repl/state_views.h#L139), containing the light-enable
bitmask-remains a REPL slice.

### Capture/restore boundaries

Every owner exposes its own capture/restore pair, and whole-world snapshots
compose those pairs rather than reaching into one owner for another's bytes -
see [`glr_tour_snapshot.c`](../src/app/glr_tour_snapshot.c), which builds the
tour baseline out of a dozen focused captures. Three of those pairs overlap in
what they *could* plausibly cover, and the lines between them are load-bearing:

| Pair | Owns | Excludes (intentionally) |
|---|---|---|
| [`repl_state_capture`](../src/repl/state.h#L29) / [`_restore`](../src/repl/state.h#L30) | The REPL slices on [`ReplRuntimeState`](../src/repl/state.h#L18): source document, flat program, predef vars + scratch arrays, executor-mutated render tail, scene/workspace identity, import/export buffers. | Editor session state; the user-scene catalog slots, which have their own [`repl_scenes_snapshot_capture`](../src/repl/scenes.h#L303). |
| [`editor_state_capture`](../src/editor/state.h#L234) / [`_restore`](../src/editor/state.h#L235) | The editor session on [`EditorState`](../src/editor/state.h#L207): line buffer, input buffer, edit-line cursor, selection anchor, clipboard, search, autocomplete, scroll, cursor blink, and the per-frame overlay lists. | The REPL document. |
| [`editor_undo_snapshot_save`](../src/editor/undo.h#L112) / [`_restore`](../src/editor/undo.h#L113) | One [`EditorUndoSnapshot`](../src/editor/undo.h#L60) ring entry: source commands, editor-buffer text, edit_line, predef names + values, scratch arrays, funcN aliases. | Input-buffer bytes, selection anchor, clipboard, search, autocomplete, scroll. Restore rebuilds the input row from the restored source via [`editor_load_line_to_input()`](../src/editor/input.h#L203). |

Two rules fall out of that table.

**Undo spans both owners on purpose.** It is the only pair that carries REPL
commands *and* editor text, because a document edit is atomically both; a
snapshot holding one half would restore a document and a buffer that disagree.
It is still not `repl_state_capture` plus `editor_state_capture` - it is
narrower than either, by the rule below.

**The undo subset is a rule, not an omission.**
[`editor_undo_push_snapshot()`](../src/editor/undo.h#L126) is the
auto-promotion hook - it is where
[`repl_promote_transient_if_needed()`](../src/repl/scenes.h#L75) fires - so
anything undo snapshots becomes a thing that promotes a viewed example into a
user scene. Because the snapshot is document-only, input-buffer-only edits
(typed characters, partial-line cut, partial-line paste) have nothing to
snapshot, never push, and so never promote. Restore rebuilds the input row
instead of restoring bytes, which is why undo clears the input anchor and
leaves an input-text clipboard payload untouched. See Phase A item 6 of
[`done/editor-input-selection.md`](plans/done/editor-input-selection.md).

A migration that folded any one of these into another would silently reverse
those decisions - that is why Stage 6 of the retired gold-standard
state-ownership plan (rebuild undo on `repl_state_capture()`) was abandoned
rather than deferred; see
[`done/state-ownership-finalize.md`](plans/done/state-ownership-finalize.md).

The lean REPL variant, [`repl_state_checkpoint_capture`](../src/repl/state.h#L62),
is everything above *except* the derived flat program, which restore leaves
dirty to rebuild next frame. The tour baseline pairs it with
[`editor_state_session_capture`](../src/editor/state.h#L256) - the persistent
editor slices only, since the per-frame overlay lists carry borrowed pointers
that a long-lived baseline must not copy.

Coverage: [`tests/test_repl_state.c`](../tests/test_repl_state.c) round-trips
the REPL and editor captures against each other;
[`tests/test_editor_input_selection.c`](../tests/test_editor_input_selection.c)
pins the undo exclusions (anchor cleared, clipboard preserved, input-only
cut/paste does not promote); [`tests/test_repl_editor.c`](../tests/test_repl_editor.c)
covers the undo ring itself, including the generation counter that refuses a
snapshot from a replaced document.

## Core Subsystem Features & Integrations

The layer contracts above become concrete in features that cross ownership
boundaries. These references are grouped by the kind of integration involved:
rendering/export paths first, then platform and runtime services. Within each
reference, the current design precedes its invariants, failure modes, and
verification notes.

### Cross-layer rendering and export

These designs coordinate live GL state, controller snapshots, the REPL
executor, or GL-free export code.

#### Runtime GL Capability Detection

GL feature availability that varies by *runtime context* (not by build) is
detected once in [`glr_ctrl_init_gl()`](../src/app/glr_ctrl.h#L17) - the first point at which the GL
context is current - and pushed into the GL-free REPL/render3d layers through
setters and [`Render3dRenderConfig`](../src/render3d/render_types.h#L139), never re-queried per frame.

The first case is **`glPointParameterfv`** (distance-attenuated point
size), core GL 1.4 but absent on some legacy contexts. Detection:

```
supported = GL_VERSION >= 1.4
          || glutExtensionSupported("GL_ARB_point_parameters")
          || glutExtensionSupported("GL_EXT_point_parameters")
```

The version check comes first on purpose: an ARB/EXT-only test
false-negatives on a 1.4+ core context that doesn't advertise the extension
string. The result is stored via [`repl_executor_set_point_parameter_supported()`](../src/repl/executor.h#L399)
(the executor no-ops `CMD_POINT_PARAMETER_FV` and falls back to a
camera-distance `glPointSize` approximation when unsupported) and mirrored
into `Render3dRenderConfig.point_parameter_supported` so the star backdrop's
own direct call is gated identically.

**`GLR_NO_POINT_PARAMETER`** (environment variable, any non-empty value)
forces the unsupported path on capable hardware - the only override; there
is no build flag (it replaced the old compile-time `NO_POINT_PARAMETER`
macro). When point attenuation ends up off, [`glr_ctrl_init_gl()`](../src/app/glr_ctrl.h#L17) logs one
line to stderr that distinguishes the two causes:

* env override - `"glPointParameterfv disabled via GLR_NO_POINT_PARAMETER=..."`
  (and notes whether the hardware would otherwise support it);
* genuine lack - `"glPointParameterfv unsupported by this GL context
  (GL_VERSION ...)"` (and points at the env var for forced testing).

> [!WARNING]
> Detection MUST run before [`repl_apply_init_bootstrap()`](../src/repl/pipeline.h#L62) in the same
> function: on unsupported hardware the injected `point_attenuation` bootstrap
> entry has to be skipped entirely rather than invoking the missing entry
> point.

The second case is the **GPU profiler's timer queries** - the profile
panel's GPU column, measured by [`src/support/gpuprof.c`](../src/support/gpuprof.c). Detection:

```
has_timestamp = glutExtensionSupported("GL_ARB_timer_query")
              || GL_VERSION >= 3.3
advertised    = has_timestamp
              || glutExtensionSupported("GL_EXT_timer_query")
```

The entry points are runtime-loaded in [`glr_ctrl_init_gl()`](../src/app/glr_ctrl.h#L17) (same
core-then-ARB/EXT-suffix loader pattern as `glPointParameterfv`) and
injected into gpuprof as a function-pointer table, so the support module
stays GL-header-free. Two measurement modes, picked at init by what
loaded:

* **timestamp mode** (preferred; `glQueryCounter(GL_TIMESTAMP)`, ARB /
  GL 3.3 only - typical on Linux/Mesa contexts): one marker per section
  transition; interval deltas tile the GPU timeline exactly, so
  per-section times are additive and the frame total is a true window.
  `glQueryCounter` is only loaded when `has_timestamp` is advertised -
  GLX's GetProcAddress can return a callable stub for *any* name, so
  load-and-see is not a safe capability test.
* **elapsed mode** (fallback; `GL_TIME_ELAPSED_EXT` brackets - the only
  option on Apple's GL 2.1, which exposes `EXT_timer_query` but not
  `ARB_timer_query`): bracket windows overlap on pipelined and
  tile-deferred GPUs, so per-section sums can exceed the wall-clock
  frame time; read the column as a relative-hotspot signal there (the
  full caveat lives in [`src/support/gpuprof.h`](../src/support/gpuprof.h)).

Either way results are harvested asynchronously - a 4-deep ring of
per-frame query slots polled with `GL_QUERY_RESULT_AVAILABLE`, read 1-3
frames later - never a `glFinish`. How much gets queried per frame
follows the profile panel: hidden → no queries at all, ON → top-level
sections, DETAILS → the full GPU subset (`glr_prof_set_gpu_capture_mode`,
policy table in [`src/app/glr_prof.c`](../src/app/glr_prof.c)).

**`GLR_NO_GPU_PROF`** (environment variable, any non-empty value)
disables GPU timing entirely - the panel's GPU column reads `--`, and
the Max column falls back to plain CPU. When GPU timing ends up off,
[`glr_ctrl_init_gl()`](../src/app/glr_ctrl.h#L17) logs one stderr line distinguishing the env
override, a context that advertises timer queries but yields no loadable
entry points, and a context with no timer-query support at all.

The third case is not a capability at all but a **renderer-family policy**:
two features that every context reports as supported, yet which Mesa
implements in a way that makes them a net loss. No probe or extension bit can
answer that, so `glr_ctrl_init_gl()` matches `GL_RENDERER` / `GL_VENDOR`
case-insensitively against `mesa`, `llvmpipe`, `softpipe`, `swrast`,
`lavapipe` (the bare pipe names are needed because a software rasterizer's
renderer string is just the pipe) and stores one flag, `g_renderer_is_mesa`.
Its two consumers:

* **Accumulation effects.** Mesa's state tracker implements `glAccum` by
  mapping the color buffer and adding host-side - on every driver it ships,
  hardware Intel/AMD/nouveau included - so each pass costs a full-scene
  re-render *plus* a CPU read/add/write. Distinct from `accum_bits == 0` (no
  accumulation buffer at all), which is a real probe and forces the feature
  off even against an explicit `--accum`. The renderer flag only decides
  `glr_ctrl_set_accum`'s AUTO mode, i.e. what happens with neither
  `--accum` nor `--no-accum`.
* **Code-panel syntax highlighting.** Each colored span issues its own
  `glColor` before `glRasterPos`, and Mesa re-validates raster state on a
  dirty color, so highlighting costs ~2 ms of a code panel's ~4 ms
  (`bench/bench_code_panel_text.c`); `On+Shadow`'s offset dark copy also
  composites wrong there. This one moves a **default**, not the setting -
  `glr_state_set_default_syntax_highlight()` installs the verdict as the
  baseline `glr_state_presentation_reset_defaults()` lands on, so it survives
  every later whole-world reset, while the Config row, a scene's `@cfg`, and
  `GLR_SYNTAX_HIGHLIGHT` all still win over it.

Both are exempt in the Emscripten build: gl4es owns both paths (a real
GPU-side FBO for `glAccum`, its own WebGL2 bitmap-text translation), while
the browser's underlying WebGL renderer string often names Mesa and would
misfire the match.

#### Dynamic Reshape Projection (export + code panel)

The exported standalone C file's `reshape()` and the live code panel's
footer chrome must show the projection render3d is *currently* applying
(perspective in 3D, ortho in 2D), not a hardcoded `gluPerspective`. This
is the canonical pattern for a **per-frame, GL-derived value that becomes
emitted source text** consumed by GL-free modules. Two cooperating
mechanisms:

1. **Render3d caches what it applied (Tenet 3).**
   `render3d_apply_projection()` writes a jitter-free [`Render3dProjectionDesc`](../src/render3d/render.h#L62)
   into a file static every frame; [`render3d_get_active_projection()`](../src/render3d/render.h#L145) reads
   it. The continuous perspective↔ortho blend is *snapped to the
   dominant side* (`mix < 0.5` ⇒ ortho) because `reshape()` emits one
   discrete mode, never an interpolated matrix. Render3d exposes data; it
   does not format text or know about export.

2. **Controller-installed projection bridge** (same shape as
   [`ReplExportCameraBridge`](../src/repl/export.h#L93)). [`src/repl/export.c`](../src/repl/export.c) is GL-free, so it owns
   no projection math. `ReplExportProjectionBridge.fill_reshape_block`
   is installed by [`glr_ctrl.c`](../src/app/glr_ctrl.c) next to the camera-distance source; its
   adapter reads [`render3d_get_active_projection()`](../src/render3d/render.h#L145) and formats the C
   lines. No bridge installed (render3d_demo, tests) ⇒
   [`repl_export_reshape_projection_lines()`](../src/repl/export.h#L171) returns the canonical
   perspective default (correct `0.1, 200.0` near/far).

**Rule - where a per-frame dynamic value is resolved.** Apply this test
to *any* value that is (a) recomputed per frame from live REPL/render3d
state and (b) read by more than one consumer in the frame loop:

> [!IMPORTANT]
> **If a per-frame value has more than one consumer, the controller
> resolves it once into the frame snapshot; consumers read the snapshot.
> Never let two consumers re-resolve it independently.**

The reason is structural, not specific to any one value: the code
panel's row-count/follow-scroll pass and its render pass sit on
*opposite sides* of [`render3d_draw_scene()`](../src/render3d/render.h#L139) in
[`glr_ctrl_display_frame()`](../src/app/glr_ctrl.h#L319) (snapshot/follow-scroll → render3d render →
panel render). Anything resolved live in both passes can observe two
different values across that boundary whenever a transition lands on
that frame - here a 2D/3D switch would let row-count see one
`gluPerspective(...)` line while render emits two `glOrtho(...)` lines,
skewing scroll-follow and row hit mapping. "Deterministic within a
frame" is *not* sufficient - the inputs themselves change mid-frame at
the render3d-render boundary. This is just [`UiRenderSnapshot`](../src/ui/app/snapshot.h#L115)'s existing
contract ("UI render code reads only from the snapshot") restated for
the case where the value is computed rather than copied.

> [!CAUTION]
> **Do not generalize the `"static float g_angle = 0.0f;"` precedent.**
> That special-case resolves at the consumer site, which is safe *only*
> because its single consumer is the file writer (one pass, off the frame
> loop). It is the wrong model for any value the code panel reads - copy
> the snapshot shape below, not the `g_angle` shape.

**Dynamic-footer sentinel mechanism.** `g_footer_pre_init[]` is iterated
verbatim by three consumers (the file writer in [`src/repl/export.c`](../src/repl/export.c) and
the code panel's row-count *and* render passes in
[`src/ui/app/repl_code_panel.c`](../src/ui/app/repl_code_panel.c)). A line whose count or text is dynamic is
stored as a unique sentinel constant
(`REPL_EXPORT_RESHAPE_PROJ_SENTINEL`); every consumer special-cases it.
Per the rule above:

* **Code panel (per frame):** the controller resolves the block once in
  [`glr_ctrl_build_ui_snapshot()`](../src/app/glr_ctrl.h#L158) into
  `UiRenderSnapshot.reshape_proj_lines/_count`; both panel passes read
  that frozen copy and never touch the resolver. This is the canonical
  shape - UI reads the snapshot only (the symmetric counterpart of
  [`Render3dRenderConfig`](../src/render3d/render_types.h#L139)). The block is the *previous* frame's render3d
  projection (snapshot is built before render3d render); a one-frame text
  lag during a transition is invisible and, crucially, internally
  consistent. snapshot.h hardcodes `UI_RESHAPE_PROJ_LINES/_LINE_MAX`
  for UI-layer purity, with `STATIC_ASSERT` equivalence to the
  `REPL_EXPORT_PROJ_*` source-of-truth in [`glr_ctrl.c`](../src/app/glr_ctrl.c) (same pattern as
  the scene-tab dims).
* **File save (discrete action):** `repl_export_save_output()` calls
  [`repl_export_reshape_projection_lines()`](../src/repl/export.h#L171) directly - a single pass on
  the Ctrl+S thread, not split across render3d render, so it correctly
  captures the projection in effect at save time. (Routing this through
  a controller-owned [`ReplExportLayout`](../src/repl/export.h#L263)-style export context is the
  documented next step if save is ever folded into the frame path.)

[`render3d_get_active_projection()`](../src/render3d/render.h#L145) is the *nearest-steady* projection: the
continuous blend is snapped to the dominant side (`mix < 0.5` ⇒ ortho).
It is deliberately not the live blended 16-float matrix - `reshape()`
emits one discrete mode, not an interpolation; a faithful mid-transition
matrix export would need a different, explicitly-named contract.

Adding another dynamic footer line follows the same recipe: sentinel
constant in [`export.h`](../src/repl/export.h), one resolver, controller resolves once into the
snapshot for the panel, special-case in the consumers.

**Build-enforced**, not convention-only (both in the
`check-ownership` gate):

* `check-ui-no-export-resolver` - no `src/ui/` file may call
  [`repl_export_reshape_projection_lines()`](../src/repl/export.h#L171); the panel reads the
  snapshot-frozen block. This is the structural backstop for the rule
  above: the mistake fails the build, not just review.
* `check-repl-export-via-bridge` - [`src/repl/export.c`](../src/repl/export.c) may not include
  `render3d/`/`app/` headers or call `render3d_*`/`glr_*`; it pulls
  app/render3d-derived values only through controller-installed bridges
  ([`ReplExportProjectionBridge`](../src/repl/export.h#L133), [`ReplExportCameraBridge`](../src/repl/export.h#L93),
  [`ReplConfigBridge`](../src/repl/cfg_baseline.h#L50)). Complements `check-code-gl-calls` (which already
  bars GL *calls* in the REPL pipeline) and `check-repl-export-no-ui-layout`.

#### 2D Orthographic Scale (GL_FEEDBACK probe + zoom)

An orthographic projection has no inherent scale - unlike perspective,
moving the camera toward the 3D stage changes nothing on screen. So the 2D
view must *pick* an eye distance whose on-screen size it reproduces, and
zoom must rescale that pick rather than dolly a camera the projection
ignores. All of this lives in [`src/render3d/render.c`](../src/render3d/render.c); the controller feeds
only `cam_dist` and `projection_mix` (the 2D↔3D blend) through
[`Render3dRenderConfig`](../src/render3d/render_types.h#L139).

**The probe runs once per *entry* into 2D - never on zoom.**
`render3d_update_ortho_ref()` calls `render3d_probe_eye_dist()` (a
`GL_FEEDBACK` pass that replays the user geometry through a wide ortho
box and returns the *depth-center* - the midpoint of the drawn
geometry's eye-distance span) on exactly one frame: the rising edge
where ortho starts contributing (`ortho_now && !ortho_active`, i.e. the
instant a 3D→2D switch begins, or startup directly in 2D). That single
sample is frozen into `Render3dState.ortho_ref_dist`, together with
the camera distance at that moment (`ortho_ref_cam_dist`). For the entire
2D dwell after that - including every zoom frame - neither branch of the
edge test fires, so there is no feedback pass at all. One feedback pass
per round-trip into 2D, full stop. (This is the default
`RENDER3D_ORTHO_REF_FROZEN` mode; see [`config.h`](../config.h).)

**Zoom rescales the frozen reference by arithmetic, not a re-probe.**
`render3d_effective_ortho_ref()` returns
`ortho_ref_dist + (cam_dist - ortho_ref_cam_dist)` - the frozen
depth-center plus the live camera-distance delta accrued since the
freeze. The mouse wheel already drives `cam_dist`
(`glr_camera_add_zoom_velocity` → `glr_camera_tick`), so this alone makes
the ortho box grow/shrink with the wheel; no other wiring is needed. Both
projection sites - `render3d_compute_active_projection()` (the cached
[`Render3dProjectionDesc`](../src/render3d/render.h#L62)) and `render3d_apply_projection()` (each AA sample) -
read this one helper so they can't diverge, and it clamps to a positive
floor so a deep zoom-in can't collapse or invert the box. Regression:
`test_scene_ortho_zoom_rescales` in [`tests/test_render3d_render.c`](../tests/test_render3d_render.c).

**Why a delta and not a re-probe.** Moving the camera by Δ is a rigid
translation: it shifts *every* vertex's eye-distance by exactly Δ, so
`frozen_ref + Δ` reconstructs precisely what a fresh probe at the new
distance would measure - but without the cost (the ~96K-float feedback
buffer walk happens once at the switch, not on every wheel tick) and,
crucially, without *breathing*. A live re-probe would also track
animation: `t`-driven geometry moving in and out of the depth span would
wobble the ortho scale every frame even when the user isn't touching
anything. Freezing the intrinsic depth-center and adding only the camera
delta gives zoom-tracking without animation-induced wobble. (The
non-default `RENDER3D_ORTHO_REF_PERFRAME` knob re-probes every ortho frame and
accepts the breathing in exchange for tracking live 3D stage motion - even
that is per-frame, not keyed to zoom.)

**Wheel feel.** Two independent [`config.h`](../config.h) knobs, shared by 2D *and* 3D
zoom (the wheel path is mode-agnostic): `GLR_WHEEL_ZOOM_STEP` (per-notch
velocity impulse) sets magnitude, and `CAM_DECAY_ZOOM` sets smoothness.
One notch travels
`GLR_WHEEL_ZOOM_STEP / (1 - CAM_DECAY_ZOOM)` distance units, eased over
~`1 / (1 - CAM_DECAY_ZOOM)` frames, with `(1 - CAM_DECAY_ZOOM)` of the
motion on the first frame - lower decay is snappier but more "stepped",
higher is smoother but coasts longer. Rapid notches stack onto the
velocity, so fast scrolls still travel quickly.

On web one wasm binary serves every host, so the profile is runtime state
(`glr_camera_set_wheel_zoom_profile()`), driven by zoom ticks from the canvas wheel bridge in
[`packaging/web/gl4es_bootstrap.c`](../packaging/web/gl4es_bootstrap.c):
COCOA on Apple hosts; elsewhere DETENT for a real notch and PRECISE for ticks
accumulated from a touchpad's pixel deltas (a tenth of a notch each). The
bridge damps touchpads on every host - without it a Windows Precision
Touchpad's event stream fired one full notch per DOM event.

#### Filtering The REPL Program (rendering a modified view)

Several render passes need to draw the user's geometry but **not exactly as
the program wrote it** - they want to own a slice of GL state (a uniform
line color, a two-sided debug material) that the program's own `glColor` /
`glMaterialfv` / `glEnable` calls would otherwise clobber, or they want to
skip whole primitives. The program is the single source of geometry, so
these passes re-drive the *same* flat command stream with a subset of its
state commands suppressed. There are two complementary mechanisms, chosen by
how much of the walk the pass needs to restructure.

**1. `state_filter` predicate - suppress a slice of state, keep the real
walk.** [`ReplExecutionOptions`](../src/repl/executor.h) carries an optional
`state_filter(CmdType, const GLCmd *, void *ud)` callback. The executor runs
its normal full path - real `gluTess*`, authored normals, animation
re-eval - but at each state/color-emitting command it asks the filter:
return nonzero to emit the GL normally, zero to **suppress the GL emission**.
A suppressed command still runs [`repl_apply_state_bookkeeping()`](../src/repl/executor.h)
so the REPL render bookkeeping a state command carries (the `GL_LIGHTn`
enable mask read by the light-indicator overlay, and the `glClearColor`
attrib-scope mirror) stays coherent. `NULL` emits everything - the default live-frame path. This is the
light-touch option: the pass installs its own GL state once, then lets the
geometry/transforms/normals execute untouched while the filter strips only
the commands that would fight it.

The **winding-visualization view** uses this. `render3d_pass_winding` in
[`src/render3d/render.c`](../src/render3d/render.c) installs a single
two-sided-lighting pass (front material green, back material red, cull off)
so flipped/inside-out polygons read red against green; GL selects front-vs-
back material purely from window-space winding. `winding_state_filter` in
[`src/app/glr_ctrl.c`](../src/app/glr_ctrl.c) is the predicate the controller
hands the executor for the `RENDER3D_EXEC_WINDING` purpose - it suppresses
`glMaterialfv`/`glMaterialf`/`glColorMaterial`/`glLightModeli` and the
`glEnable`/`glDisable` of lighting / cull-face / color-material / `GL_LIGHT0..3`.
Everything else (geometry, transforms, `glNormal3f`) passes through; `glColor`
is left alone because GL ignores it with lighting on and color-material off.

The **call-depth tint** (Config -> GEOMETRY -> "Call depth") is the second
user. `call_depth_tint_state_filter` in
[`src/app/glr_ctrl.c`](../src/app/glr_ctrl.c) suppresses the current-colour
family, `glMaterialfv`/`glMaterialf`/`glColorMaterial` and the
`glEnable`/`glDisable` of `GL_COLOR_MATERIAL`, so the program cannot paint
over the colour the pass owns. Lighting is deliberately *not* suppressed -
the tint replaces the hue and nothing else, so lit geometry stays shaded and
shape still reads. The positive half lives in the executor: with
`ReplExecutionOptions.depth_tint_colors` set, it emits one `glColor4f` from
that table ahead of every command matching
[`repl_cmd_consumes_current_color()`](../src/repl/command.h), on depth change
rather than per command. The colours arrive as a **solved table** rather than
a callback, because they depend only on the frame's observed depth range,
which the controller resolved before the pass - that keeps `src/repl/` free
of any dependency on `subsystems/call_depth_viz/`, which computed them.

The `.ply` exporter's `encode_feedback_normals` flag (see *Mesh Export*
below) is the older, special-cased ancestor of this hook: it hard-codes the
suppression of the program's `glEnable(GL_LIGHTING)` / `glEnable(GL_CULL_FACE)`
inline in the executor so feedback captures raw material color over all
faces. New passes should prefer the general `state_filter`.

**2. Whitelist re-walk - restructure the walk entirely.** When a pass needs
*more* than a state slice - multiple passes, a stripped-down tessellator,
or skipping whole primitives - it drives the **exposed execution cursor**
([`repl_exec_cursor_begin`](../src/repl/executor.h)/`_peek`/`_step`/`_advance`/
`_end`) itself instead of calling `repl_execute_program`. The hidden-line
wireframe renderer ([`src/subsystems/hidden_lines/hidden_lines.c`](../src/subsystems/hidden_lines/hidden_lines.c))
is the example. Its per-command loop:

- runs `repl_exec_cursor_step` (real execution) only for command types in
  the `hidden_lines_cursor_owns_cmd` whitelist - transforms, `glBegin`/`End`,
  vertices, the `glutSolid*` shapes, `if`, and var/scratch assigns;
- for every other command (all the color/material/enable state) calls
  `repl_apply_state_bookkeeping` and `_advance` - i.e. suppresses **all**
  state, since the pass sets up its own uniform-line GL state externally;
- replaces `gluTess*` with its own position-only tessellator (the wireframe
  wants outline edges, not lit/colored fills);
- skips non-fill `glBegin` blocks during the depth-only pass.

The cost is that the pass owns the bookkeeping and tess lifecycle the normal
executor would have handled. Use the whitelist re-walk only when the
`state_filter` predicate can't express the change (the wireframe's three
passes + stripped tess are the load-bearing reason here); reach for
`state_filter` first.

**Side effects across auxiliary passes.** Both mechanisms can run the program
more than once per frame (the wireframe's three passes; a depth probe).
`scene_execute_adapter` in [`src/app/glr_ctrl.c`](../src/app/glr_ctrl.c)
snapshots and restores predef vars / scratch arrays / [`ReplRenderState`](../src/repl/state_views.h#L139)
around any pass whose [`Render3dExecutePurpose`](../src/render3d/render_types.h#L75) is *not* the one
side-effecting fill - so `t = t + 1` style assignment animation advances
exactly once per frame. `RENDER3D_EXEC_MAIN_FILL`, the wireframe's visible-
line pass, and `RENDER3D_EXEC_WINDING` are the side-effecting fills (they
replace the main fill, single pass), so they advance normally; the hidden /
depth-fill wireframe passes and probes are bracketed.

#### Mesh Export (PLY via GL_FEEDBACK)

The `.ply` exporter (F11 / File → Export .ply / `--export-ply <file>`)
captures the **live flat program** once through
`glRenderMode(GL_FEEDBACK)` and writes an ASCII PLY mesh. Everything the
scene draws - user `glVertex` polygons, GLU-tessellated polygons, and the
GLUT solids (teapot/sphere/cube/cone/torus, which emit no REPL-tracked
vertices) - is captured through this **one** path, so the export can't
drift from what renders.

**Two-module split - GL capture vs. pure writer.** The GL-coupled half is
[`src/app/glr_mesh_export.c`](../src/app/glr_mesh_export.c) (`glr_export_mesh_ply`); the parsing/writing
half is [`src/support/mesh_ply.c`](../src/support/mesh_ply.c), which calls **no** GL function and
includes **no** GL header - it only reads a plain float buffer, so it is
fully unit-testable with synthetic buffers and no GL context
([`tests/test_mesh_ply.c`](../tests/test_mesh_ply.c)). The pure writer redefines the OpenGL feedback
token values (`MESH_PLY_TOK_*`) locally; [`glr_mesh_export.c`](../src/app/glr_mesh_export.c)
`STATIC_ASSERT`s them against the real `GL_*_TOKEN` macros so any drift is
a compile error.

**Fixed capture transform → invertible window coords.** The capture pass
installs a known, render3d-independent transform so the pure writer can run
the projection backwards to world space: identity modelview (no camera),
a containing `glOrtho(-R, R, …)` with `R = 1000` (clips nothing a
hand-typed scene reaches at ~1e-4 float precision), a `1024²` viewport,
and `glDepthRange(0, 1)`. The writer inverts exactly this
([`MeshPlyCapture`](../src/support/mesh_ply.h#L62) carries `ortho_r` / viewport / depth-range) - note
`glOrtho` maps world `z → -z/R`, so the depth inversion negates. State is
saved/restored (`glPushAttrib(GL_ALL_ATTRIB_BITS)` + both matrix stacks
pushed explicitly, since `glPushAttrib` doesn't cover them), and feedback
produces no fragments, so the visible frame is undisturbed.

**Raw color, all faces.** Feedback honors lighting / polygon-mode / cull,
so the pass forces `GL_FILL`, disables `GL_CULL_FACE`, and disables
`GL_LIGHTING` - *and* the executor suppresses the program's own
`glEnable(GL_LIGHTING / GL_CULL_FACE)` in export mode
(`ReplExecutionOptions.encode_feedback_normals`). Without that suppression
a scene that re-enables lighting would feed back per-vertex *lit* colors
(not the authored `glColor` material) and cull back faces - the bug that
motivated the encode flag. Vertex color is written linear (pass-through)
by default; `--export-ply-srgb` (`MeshPlyOptions.srgb_decode`) applies the
sRGB→linear EOTF to RGB (alpha untouched) for color-managed viewers.

**Authored normals via the texcoord channel.** Feedback's `GL_3D_COLOR`
mode returns only position + color, so a synthesized geometric normal is
all that's recoverable. To carry the *authored* per-vertex normal, the
export pass uses `GL_3D_COLOR_TEXTURE` (11 floats/vertex) and the executor
mirrors each vertex's world-space normal - inverse-transpose of the
begin-time modelview 3×3 - into the texcoord `(s,t,r)` under an identity
texture matrix (so it round-trips un-projected). Whether a given run of
texcoords *is* a normal is signalled **out of band** by bracketing user
`glBegin`/`glEnd` with `glPassThrough(MESH_PLY_PASS_NORMALS /
_NO_NORMALS)` - a passthrough value can't collide with real vertex data
the way an in-band tag could. Solids / tess (no authored normal) stay in
the default NO_NORMALS mode and the writer synthesizes + smooths a
geometric normal instead. (`glPassThrough` and `glGetFloatv` are illegal
between `glBegin`/`glEnd`, so the modelview is snapshotted once at
`glBegin`; it is constant within a primitive because transforms are
rejected mid-primitive.)

**The pure writer is two-pass.** Pass 1 parses the token stream into
transient `corners[]` (3 per triangle, n-gons fan-triangulated) +
per-triangle face normals, plus separate line-endpoint and point-vertex
lists (see below), which are then appended behind the triangle corners.
Pass 2 builds the output vertex set over that one unified array - welded
by `(quantized pos, 8-bit color)` when `weld && smooth_normals`, else 1:1
flat - resolves per-vertex normals (authored wins, else
face-normal-averaged), then writes `vertex`/`face`(/`edge`) elements.

**Points and line edges.** Point and line geometry export too
([`src/support/mesh_ply.c`](../src/support/mesh_ply.c)): `glBegin(GL_POINTS)` arrives as `GL_POINT`
feedback tokens and becomes **loose vertices** (the PLY point-cloud
convention - vertices referenced by no face);
`glBegin(GL_LINES/LINE_STRIP/LINE_LOOP)` arrives as `GL_LINE` /
`GL_LINE_RESET` tokens, one record per segment, and becomes a PLY
**`edge` element** (`property int vertex1/vertex2` - the
CloudCompare/Blender convention). The edge element is declared only when
the capture contains lines, so triangle-only output is unchanged for
viewers that predate the convention. Point/line vertices ride the same
weld pass as face corners, so a line strip's repeated shared endpoints
merge and its edges chain through common vertices; authored normals from
the texcoord channel apply to them exactly as to polygon corners
(vertices with neither an authored normal nor a face contribution write a
zero normal). [`MeshPlyStats`](../src/support/mesh_ply.h#L104) returns the per-primitive counts so the
status line can report "N triangles, M edges, K points".

PLY viewer support for loose vertices and `edge` elements is uneven: Xcode
and Quick Look only draw faces. App exports therefore set
`MeshPlyOptions.primitive_radius_scale`, adding an octahedron for every point
and a capped six-sided tube for every line segment while retaining the native
point/edge records for consumers that understand them. The tube radius is a
small fraction of the captured geometry's largest world-space span and point
radius is twice that. This is deliberately world-space and view-independent;
feedback does not carry `glPointSize` / `glLineWidth`, whose units are screen
pixels. Pure-writer callers leave the option at zero when they want only the
native PLY representation.

**Coverage gap.** Real feedback needs a live GL context, so the
capture/encode contract can only be exercised end-to-end with a display
(the stub `glRenderMode` returns 0). The pure writer is fully covered with
synthetic buffers; the executor's encode contract is covered in stub mode
via `gl_stub_counts` (`test_export_normal_encoding` in
[`tests/test_repl_executor.c`](../tests/test_repl_executor.c) asserts lighting/cull suppression +
texcoord/passthrough emission). Verifying real feedback *values* needs a
real GL context - Xvfb (Linux) or the **OSMesa backend** below, which renders
this exact path with no display (`--export-ply` headless matches a native
capture to ~1e-4).

### Platform and runtime services

These designs concern build backends, capture, startup visibility, and assets.
Operational commands live in [`ADVANCED_USAGE.md`](ADVANCED_USAGE.md); this
section retains the ownership decisions and implementation constraints.

#### Headless Rendering & Screenshots (OSMesa)

`make ... FREEGLUT_OSMESA=1` builds against a freeglut **OSMesa** backend that
renders into a CPU buffer with no window system at all (no Cocoa/GLX/X11) - a
software (llvmpipe/swrast) **compatibility** context, so fixed-function GL, the
GLUT solids, GLU tessellation, and `glRenderMode(GL_FEEDBACK)` all work. This is
the load-bearing path for headless CI: the real-GL tests (`make test-gl`) and
`--export-ply` run with no display, and pixel readback is byte-identical to a
native render.

**It is a build-mode swap, not a source change.** `gl_includes.h`'s non-Apple
branch already includes the Mesa headers (`<GL/gl.h>`/`<GL/glu.h>`/
`<GL/freeglut.h>` - on macOS the Cocoa build *already* compiles against
Homebrew's `/opt/homebrew/include/GL` headers and only links Apple's GL
framework). So OSMesa mode just (a) builds the vendored freeglut with
`-DFREEGLUT_OSMESA=ON` instead of `-DFREEGLUT_COCOA=ON`, and (b) links Mesa
`libGL`/`libGLU` + `libOSMesa` instead of the Apple frameworks (system GL/GLU +
`libOSMesa` on Linux). Build dir and objects are suffixed (`build-osmesa/`,
`build/<cfg>-osmesa/`) so the OSMesa and native builds never collide. The
`-std=c99` sources and every guard are untouched. Mechanics live in the Makefile
(`FREEGLUT_OSMESA` ⇒ `FREEGLUT_CMAKE_BACKEND`, the per-platform link block, the
vendored-archive prereq gate); the user-facing build and capture commands live
in [`ADVANCED_USAGE.md`](ADVANCED_USAGE.md#headless-rendering-osmesa).

The backend lives in the **vendored** freeglut only - but the in-tree
vendored tree **already carries it**: the `capture-windowed-backends` branch
it is pinned to is stacked on `osmesa-backend`, so one tree holds both the
native (Cocoa/X11) and OSMesa backends. `make … FREEGLUT_OSMESA=1` builds the
OSMesa backend directly with **no re-vendor** - it coexists with the native
build under suffixed dirs. Re-vendoring
(`FREEGLUT_REPO=<path-or-url> scripts/vendor-freeglut.sh <ref>`; the source is
recorded in `third_party/freeglut/VENDORED.txt`) is only for re-pinning a
newer fork commit. Two fixes in that fork make it usable as a library consumer:

- **Teardown.** An app that exits without an explicit `glutDestroyWindow()`
  destroys its window from freeglut's `atexit(fgDeinitialize)` sweep. On
  Gallium/swrast that crashed twice (a redundant `OSMesaMakeCurrent` re-bind
  during destroy faulting in `st_framebuffers_purge`, then `OSMesaDestroyContext`
  called through a driver vtable the runtime had already finalized at
  `__cxa_finalize`). The backend now skips the redundant re-bind and, via a
  LIFO-ordered `atexit` marker, leaks the context at process exit rather than
  destroying it through dead state. Runtime `glutDestroyWindow` is unaffected.

- **`SIGUSR1` frame capture.** The async-signal-safe handler only sets a
  `volatile sig_atomic_t` flag. The main thread services it at the buffer-swap
  path for active rendering or the main-loop tick for an idle app. OSMesa reads
  the completed buffer directly with `OSMesaGetColorBuffer`, converts RGBA to
  top-down RGB, and writes the numbered PPM. Native Cocoa/X11 backends implement
  the same contract in
  [`third_party/freeglut/src/fg_capture.c`](../third_party/freeglut/src/fg_capture.c) by posting a redisplay and
  capturing `GL_BACK` before swap. The native implementation compiles to stubs
  in OSMesa builds. Signal availability and capture commands are documented in
  [`ADVANCED_USAGE.md`](ADVANCED_USAGE.md#headless-rendering-osmesa).

**Animation clock and start offset.** The predefined `t` variable is a
fixed-timestep clock: while animation is playing, each controller tick advances
it by `GLR_FRAME_DT_SECS` (1/60 s). Normally the paced GLUT timer owns that
tick. With `GLR_TICK_PER_FRAME` set, the timer becomes redraw-only and the
completed-frame hook supplies one whole-controller tick after each presentation.
Recorded states are therefore `t0`, `t0 + 1/60`, and so on, regardless of
rendering throughput. `--time` or `GLR_TIME` sets the initial value through
[`repl_set_time()`](../src/repl/time.h#L25) after example loading, so an example reset cannot
discard the requested offset.

**Record mode (`FREEGLUT_CAPTURE_FRAMES`).** The backend captures a fixed number
of rendered frames and exits. Recording scripts enable `GLR_TICK_PER_FRAME`, so
frame `i` always represents `t0 + i/60`. In the single-buffered OSMesa path,
record mode is serviced from `fgPlatformProcessSingleEvent` because
`glutSwapBuffers()` returns before the platform swap; the main-loop tick is the
only reliable per-frame backend hook without changing freeglut core. A buffer
signature skips the unrendered initial buffer. Duration, frame assembly, and
capture commands remain operational concerns of
[`ADVANCED_USAGE.md`](ADVANCED_USAGE.md#recording-gifs--mp4s) and
`scripts/record-gif.sh`.

#### Startup & Audio-Worker Diagnostics

Two always-on stderr diagnostics localise startup stalls and
audio-thread hitches (notably on slow Linux disks). Both follow the
project's one-line-stderr convention (same as the point-parameter log
above); neither is gated off by default - the point is to see them
when a stall happens.

* **Init trace** ([`gl_repl.c`](../gl_repl.c)). `main()` calls `init_trace(<phase>)` at
  each startup phase; it prints `[init +N.NNNs] <phase>` with
  wall-clock seconds (`gettimeofday`, not the per-platform timebase in
  [`src/support/cpuprof.c`](../src/support/cpuprof.c) - ms granularity is enough and this stays portable/C99)
  elapsed since the first call. Two granularity levels share one
  stream:

  *Baseline phases* (always emitted): `start`, `glutInit begin`,
  `window created`, `GL init done`, `REPL bootstrap done`,
  `glr_audio_init begin/done`, `audio playlist started`, `entering
  main loop`. The only synchronous audio work on the `main()` path is
  `ma_engine_init()` (it opens the OS audio device); `--no-audio`
  isolates it.

  *Detailed phases* (gated on the `--detailed-prof` CLI flag or
  `GLR_DETAILED_PROF` env var, any non-empty value; default off):
  `glutInit done` (splits the glutInit runtime), `playlist scan done
  (N tracks)` (opendir/readdir over `assets/`), `playlist start
  requested` (after the synchronous `load_state` INI read and worker
  poke), and the post-`glutMainLoop` `frame N display callback` /
  `frame N render done` / `frame N swap done` triples from
  `display_func` for the first two frames. The frame-1 triple splits
  the otherwise-invisible time between `glutMainLoop()` and the OS
  showing pixels (GLUT solid-shape display-list compilation, macOS
  first-drawable wait, GL stack lazy init); the frame-2 triple is the
  steady-state control that reveals whether spending was first-frame-
  only (the expected case) or a real regression. Gated via
  `init_trace_detail()` plus inline flag checks on the snprintf-using
  sites so the default boot does zero extra work for these phases.

* **Worker hitch detector** ([`src/app/glr_audio.c`](../src/app/glr_audio.c)). The audio worker
  (`audio_worker_main`) is event-driven: it sleeps on
  `pthread_cond_wait`, wakes to run exactly one blocking lifecycle op
  (`worker_load` → `ma_sound_init_from_file`; `worker_uninit_all` →
  `ma_sound_uninit` stream page-flush; `worker_advance`;
  `worker_save_state`), then sleeps again. The dispatch span is timed
  with `clock_gettime(CLOCK_MONOTONIC)` **after the mutex is released**
  so only the blocking work counts, and any op at/over the threshold
  logs `[init +N.NNNs] repl_audio: worker hitch: <op>[+save] took N ms (threshold
  M ms)`. Threshold via `GLR_AUDIO_HITCH_MS` (default 50; `0` disables;
  read once and cached in a static). `AWR_QUIT` is intentionally
  outside the timed span - a slow final save/uninit at shutdown is not
  a runtime hitch. These stalls delay track change / resume only; the
  miniaudio device-callback thread is owned by miniaudio, not the
  REPL, so this detector does not (and cannot) observe playback
  underruns there.

#### Music Asset Resolution

The playlist is `*.mp3` files discovered at startup and played in
filename order. `glr_audio_bootstrap()` ([`src/app/glr_audio.c`](../src/app/glr_audio.c)) concatenates **three
sources**, each scanned by `scan_dir_into()` and sorted independently so
every source keeps its own filename order:

1. **Primary assets dir.** `./assets` relative to the working directory
   by default. Overridden by `--assets <dir>` (highest precedence) or the
   `GLR_ASSETS_DIR` env var - `--assets` beats env beats default,
   resolved in `main()` and passed into `glr_audio_bootstrap()`. This is
   the only source the override touches.
2. **Bundled-beside-the-executable.** `<exe>/../Resources/assets`, with
   the executable path from `executable_dir()` (`_NSGetExecutablePath` on
   macOS, `/proc/self/exe` on Linux). This is the macOS `.app` case:
   `make build-app` copies `assets/sample.mp3` into `Contents/Resources/assets/`,
   so a Finder-launched bundle (cwd `/`, where source 1 finds nothing)
   still has music. The bundle subfolder name is fixed; the
   override does not change it.
3. **Per-user music folder.** `user_music_dir()` -
   `~/Library/Application Support/gl-repl/Music` (macOS) or the XDG data
   home (`$XDG_DATA_HOME/gl-repl/music`, else `~/.local/share/...`)
   elsewhere - created on first run by `ensure_dir()` (a `mkdir -p`) and
   announced once on stderr (`repl_audio: add more music in <dir>`) so
   users have a place to drop their own tracks.

If all three yield zero `.mp3`s, it falls back to the single-file
`AUDIO_DEFAULT_MUSIC` (`assets/song.mp3`); `--no-audio` skips audio
entirely. The whole model lives in [`gl_repl.c`](../gl_repl.c)'s file-private statics -
no module touches it. The platform branches in `executable_dir` /
`user_music_dir` are `#ifdef`-guarded and stay C99/portable. The Windows
branches are still absent; keep any future platform work localized to those
helpers. `--assets` / `GLR_ASSETS_DIR` are pure string + `opendir`, so they
need no per-platform code.

## Developer Playbook

This is the task-oriented reference for common architectural changes. Use it
after the ownership and boundary sections above identify the correct layer.

### Where To Put New Code

* New REPL syntax: [`src/repl/parser.c`](../src/repl/parser.c), [`src/repl/command_spec.c`](../src/repl/command_spec.c), [`src/repl/compile.c`](../src/repl/compile.c),
  [`src/editor/commit.c`](../src/editor/commit.c), [`src/repl/flatten.c`](../src/repl/flatten.c), and [`src/repl/executor.c`](../src/repl/executor.c) as needed.
* New user-geometry execution behavior: [`src/repl/executor.c`](../src/repl/executor.c).
* New 3D world decorator: `render3d_*`.
* New 3D REPL-aware overlay: current home is still `render3d_*`, consuming
  pre-resolved data from [`Render3dGuideSnapshot`](../src/render3d/guides/guides_shared.h#L53)
  or another explicit caller snapshot.
* New 2D UI: a `ui_*` renderer plus an editor, REPL, or peer-subsystem action
  path when mutation is required.
* New per-frame render3d/UI wiring: [`src/app/glr_ctrl.c`](../src/app/glr_ctrl.c).
* New app lifecycle/window wiring: [`gl_repl.c`](../gl_repl.c) (GLUT entry point).
* New command mutation: `repl_command_store_*`.

### Adding An Owner Module

When a module starts owning mutable REPL state, follow this template:

1. Put the live bytes in
   [`ReplRuntimeState`](../src/repl/state.h#L18) only if the state is
   genuinely REPL-language/program state. App-frame presentation and render
   policy belongs on [`glr_state`](../src/app/glr_state.h#L2)
   ([`src/app/glr_state.c`](../src/app/glr_state.c)), editor document/session
   state on [`EditorState`](../src/editor/state.h#L207), and intentional
   sidecars (undo rings, user-scene slots) stay separate - call those out
   explicitly rather than folding them into [`ReplRuntimeState`](../src/repl/state.h#L18). REPL-pipeline
   TUs must not reach `glr_state`
   (`check-repl-no-glr-state`,
   [`scripts/check/check-repl-state-no-glr-state.sh`](../scripts/check/check-repl-state-no-glr-state.sh)).
2. Add a named runtime slice in [`src/repl/state.h`](../src/repl/state.h), wire it into
   `static ReplRuntimeState g_repl_state;`, and say
   whether the read path is currently `facade-backed`, `direct-runtime`, or
   `value-getter`.
3. Keep mutations on the owner side. Render3d/UI renderers read snapshots only;
   render-time discoveries return through output structs that the controller
   actualizes back into state.
4. Extend the ownership tests in the same change: keep
   [`repl_state_capture()`](../src/repl/state.h#L29), [`repl_state_restore()`](../src/repl/state.h#L30), and
   [`repl_state_reset_program()`](../src/repl/state_owners.h#L137) (REPL-only) / [`glr_ctrl_reset_all()`](../src/app/glr_ctrl.h#L93)
   (full-world) current for runtime slices, and add focused behavior
   coverage in the module's own tests.

### Adding A New Command

This is the canonical checklist for adding a new GL/GLU/GLUT command, REPL
primitive (e.g. `label`), or math/expression function (e.g. `rand2`) to the
REPL. **Every numbered step is required** unless the note marks it optional.
Skipping any step leaves a half-wired feature: a command that parses but has no
F1 help, no autocomplete, no replay annotation, or - worst - diverges between
the live REPL and exported `output.c`. The GLUT solid shapes
(`glutSolidCube`, `glutSolidSphere`, `glutSolidTeapot`, `glutSolidCone`) are
the canonical worked example for a GL command; `label` (REPL primitive) and
`rand2` (math function) are the worked examples for the two off-the-main-path
shapes.

> [!TIP]
> **What kind of thing am I adding?** The path branches at step 0.
>
> - **Bound GL/GLU/GLUT command** (most common - `glutSolidCube`,
>   `glRasterPos3f`, `glColor3f`, etc.) → steps 1-8 in order. Step 3c applies
>   only if the command writes attribute-scoped GL state.
> - **REPL primitive** that compiles down to a custom helper at export time
>   (`label` is the only example today) → steps 1-4, 5 (with extra emphasis on
>   semantic parity), 6, 7, 8. Step 7 must include a hand-written export
>   helper because the line is not a real GL symbol.
> - **Math / expression function** (`rand`, `rand2`, `sin`, etc.) - these are
>   evaluated inline by [`src/repl/eval.c`](../src/repl/eval.c), never become a [`CmdType`](../src/repl/command.h#L48), and skip
>   steps 1, 2bc, 3a-3c, 4. They still need step 2a (autocomplete + F1 help) and
>   step 7 (export round-trip helper if non-trivial). See **Step 0b** below.
>
> **The parser and the flattener are table-driven and are not steps here.**
> A row in `k_std_command_specs[]` / `k_enum_command_specs[]` (step 2b) is what
> teaches [`src/repl/parser.c`](../src/repl/parser.c) the spelling, and
> `flatten_range()` special-cases only control flow, assignments, scratch
> writes and source-only markers - everything else falls through to
> `flatten_reparse_line`, which re-reads the same spec tables. Neither
> `a4056e54` (`glVertex4f`) nor `4c693a35` (`glPolygonMode` /
> `glPolygonOffset`) touched either file. Only the fourth shape below - a
> structured or context-sensitive form the generic parser cannot own - needs
> custom parse and lowering work.
> - **Structured / control-flow syntax** (a new block construct, branch
>   separator, or context-sensitive statement the generic parser can't own -
>   `for`, `if`, `} else if(...) {`) → the shared wiring here still applies
>   (steps 1-2, and 8 to verify), but the parse/validate, dispatch-order,
>   source-scope, and flatten-lowering work lives in the compile + flatten path,
>   not in a single `command_spec` row. Read
>   [Adding New REPL Commands](#structured--control-flow-command-pipeline) first - it is the
>   companion that owns that path and the source-vs-flat model.

#### 0a. Update user-facing command references

The in-app F1 Commands tab is the canonical command reference, generated from
`k_func_completions[]` and the hand-written language-level rows in
[`src/repl/help_text.c`](../src/repl/help_text.c). Add the new signature/description there through step 2a
below, then mirror the user-visible syntax in
[`USER_GUIDE.md`](USER_GUIDE.md#supported-gl-commands) when the guide's command
list changes.

#### 0b. Math / expression functions take a different path

Functions evaluated inside expressions (e.g. `rand2(seed, iter)` inside
`glVertex3f(rand2(t, 0), …)`) do **not** become a [`CmdType`](../src/repl/command.h#L48) and do **not**
go through [`src/repl/executor.c`](../src/repl/executor.c). Their single
registration point is `k_expr_builtins[]` in
[`src/repl/eval.c`](../src/repl/eval.c):

1. Implement the `builtin_*` evaluator and add one `k_expr_builtins[]` row:
   REPL name, exported-C name, minimum/maximum arity, evaluator function, and
   any omitted-argument defaults. That row automatically makes the name
   reserved, dispatches both the text evaluator and compiled expression
   program through the same function pointer, and drives REPL→C plus C→REPL
   call-name translation. Do not add an `eval_primary` arm or separate name
   maps.
2. Step 2a still applies - add a `k_func_completions[]` entry with
   `REPL_HELP_GROUP_MATH` so it shows up in F1 help and autocomplete.
3. Step 7's export/import round-trip coverage always applies. If the C name is
   a project helper rather than a libc/libm symbol, also add its `ExportNeeds`
   detection in [`src/repl/export_display.c`](../src/repl/export_display.c),
   emit the standalone helper from
   [`src/repl/export_prologue.c`](../src/repl/export_prologue.c), and wire its
   scaffold section in [`src/repl/export.c`](../src/repl/export.c).

After step 0b, skip to step 2a, then jump to step 7. Steps 1, 2bc, 3a-3c, 4,
5, and 6 do not apply to math functions.

#### 1. [`src/repl/command.h`](../src/repl/command.h) - declare the type

Add a new [`CmdType`](../src/repl/command.h#L48) enum entry in the `CMD_*` block, adjacent to related
commands. The enum drives switch dispatch everywhere. ([`CmdType`](../src/repl/command.h#L48) lives in
[`src/repl/command.h`](../src/repl/command.h); [`gl_repl.h`](../gl_repl.h) only re-exports it transitively via
`#include "repl/command.h"`.)

```c
CMD_GLUT_CUBE, CMD_GLUT_SPHERE, CMD_GLUT_TEAPOT, CMD_GLUT_CONE,
```

#### 2. [`src/repl/command_spec.c`](../src/repl/command_spec.c) - three additions

> [!IMPORTANT]
> **Required, not optional.** All three sub-tables feed different consumers.
> Without 2a the command is invisible in F1 help and Tab-completion; without
> 2b the parser has nothing to match against; without 2c the code-panel
> highlight color and indentation are wrong.

**a. `k_func_completions[]`** - autocomplete prefix/hint entry **and** the
F1 help row. **This is the single source of truth for both surfaces** -
[`src/app/glr_completion.c`](../src/app/glr_completion.c) and [`src/repl/help_text.c`](../src/repl/help_text.c) both read this table. If the
new command isn't here, F1 will silently omit it and Tab won't complete
it, even if everything else works.

The prefix string (including the opening `(`) must match exactly what the
user types. The hint string is displayed inline; param names drive
Tab-cycle hints. The trailing two fields drive the help overlay:
`help_desc` is the right-column description (empty string `""` to render
the signature row alone, `NULL` to skip the entry from help entirely -
used for language-level entries like `func0() {` or `x =`), and
`help_group` (`REPL_HELP_GROUP_TOP` / `LIGHTING` / `GLUT_SHAPES` /
`GLU_TESS` / `MATH` / `NONE`) selects the section header. Multi-line help
descriptions use embedded `\n`; the renderer emits each segment as an
indented continuation row.

```c
{ "glutSolidCube(", "glutSolidCube(size)", 1, { "size" },
    "", REPL_HELP_GROUP_GLUT_SHAPES },
{ "rand2(",          "rand2(seed[, iter])", 2, { "seed", "iter" },
    "Deterministic pseudo-random float in [-1, 1] (signed variant of rand).",
    REPL_HELP_GROUP_MATH },
```

**b. `k_std_command_specs[]`** - parse spec used by [`src/repl/parser.c`](../src/repl/parser.c) and the
autocomplete lookup. `num_args` must match the `%g` count in `fmt`. For
commands with `glEnable`/`glBlendFunc`-style enum arguments, append to
`k_enum_command_specs[]` instead and wire `enums1` / `enums2` to the
appropriate [`ReplEnumEntry`](../src/repl/command_spec.h#L35) tables.

```c
{ "glutSolidCube", CMD_GLUT_CUBE, 1, "glutSolidCube(%g);", "Usage: glutSolidCube(size)", 0 },
```

**c. `g_command_type_specs[]`** - formatting/indentation metadata plus the
syntax category that drives code-panel highlight color. The
`CMD_TYPE_SPEC(type, needs_semicolon, needs_block_indent, category)`
macro is keyed on the enum, so order is validated at compile time. Pick
the matching `CMD_CAT_*` from [`src/repl/command_spec.h`](../src/repl/command_spec.h) (e.g.
`CMD_CAT_GLUT_SHAPE` for solid shapes, `CMD_CAT_VERTEX` for vertices,
`CMD_CAT_STATE` for `glEnable`-shaped state). Nearly all geometry
commands use `(1, 1, ...)` - needs semicolon, needs block indent.

```c
CMD_TYPE_SPEC(CMD_GLUT_CUBE, 1, 1, CMD_CAT_GLUT_SHAPE),
```

#### 3a. [`src/repl/executor.c`](../src/repl/executor.c) - execute the command

Add a `case` block after the nearest related command. Call the GL/GLU/GLUT
function, casting `flat_cmds[pc].args[N]` to the correct C type (`(double)`,
`(int)`, etc.). Always close an open `glBegin` block first for shape commands.
If the command emits geometry that should be skipped during replay's
"already-rendered prefix" pass, also list the new `CMD_*` in the
`REPLAY_MODE_VERTEX` skip switch near the top of `execute_commands`
(alongside `CMD_VERTEX3F` / `CMD_GLUT_CUBE` / etc.).

```c
case CMD_GLUT_CUBE:
    if (in_begin) { glEnd(); in_begin = 0; }
    glutSolidCube((double)flat_cmds[pc].args[0]);
    break;
```

#### 3b. [`src/repl/command_descriptions.txt`](../src/repl/command_descriptions.txt) - the right-click help popup

> [!IMPORTANT]
> **Build-enforced for every bound GL/GLU/GLUT `CmdType`.**
> [`scripts/gen_command_descriptions.py`](../scripts/gen_command_descriptions.py)
> is exhaustive over the enum: a new GL-family type with no `[command …]`
> section fails the generator, and therefore the build. Language/editor types
> (`CMD_FOR_BEGIN`, `CMD_VAR_ASSIGN`, …) are listed in the generator's
> `NON_GL_COMMANDS` set and are exempt; `glEnable`/`glDisable` are exempt too
> because their popup content is selected from the `[capability …]` catalog by
> `args[0]`, so a new *capability* needs a section there instead.

```
[command CMD_GLUT_CUBE]
title = glutSolidCube
Draws a solid cube of the given edge length centred on the origin, with
generated normals so it lights correctly.
```

#### 3c. Classify every `CmdType` in the REPL's state mirrors

Every new `CmdType` must be classified in two default-less switches. Geometry
and language rows still need explicit non-state cases; transforms and other
tracked operations need their fold semantics; and a setter that
`glPushAttrib` scopes (anything in the `glEnable` / `glBlendFunc` /
`glMaterialfv` / `glPolygonMode` family) must also name its attribute group and
atomic state cells. These non-executor folds issue no GL calls:

- [`src/repl/attrib_bits.c`](../src/repl/attrib_bits.c) -
  `repl_attrib_bits_for_cmd` must either map the command to its covering
  `GL_*_BIT` group(s) or list it explicitly as non-attribute-scoped. For a
  scoped setter, `repl_attrib_cmd_writes` also names the atomic state *cells*
  it writes. This drives the editor's per-bit push/pop cursor highlighting.
- [`src/repl/gl_state_inspector.c`](../src/repl/gl_state_inspector.c) -
  `gl_state_apply_cmd` is a **second executor**: a pure source-checkpoint fold
  that re-implements tracked state semantics and explicitly lists commands
  that move no tracked cell. It mirrors every command
  `repl_apply_state_cmd` ([`src/repl/executor.c`](../src/repl/executor.c))
  emits, so the OpenGL-state popup can report values without a `glGet*`
  read-back.

Both switches enumerate through `CMD_TYPE_COUNT` with no `default:`, so
`-Werror=switch` holds the build until each new type has an explicit answer.

Commit `4c693a35` (`glPolygonMode` / `glPolygonOffset`) is the worked example;
its message calls these two edits *"what makes the commands actually usable."*

The coverage sweep in
[`tests/test_repl_state.c`](../tests/test_repl_state.c) (`3. ratchet: every
state-carrying CmdType is in the table`) asserts that anything `attrib_bits`
classifies as attribute-scoped is modeled by the inspector and exercised across
a `glPushAttrib`/`glPopAttrib` pair. The sweep is *gated* on
`repl_attrib_bits_for_type(t, 0) != 0`; the compiler now catches a missing
classification, and the sweep checks the nonzero classification's inspector
coverage. Implement the `attrib_bits` answer before extending the sweep.

#### 4. [`src/subsystems/replay/replay_annotations.c`](../src/subsystems/replay/replay_annotations.c) - replay display format

Add a `case` that sets `*nargs_out` and returns a `printf`-style format string
for the replay annotation overlay.

```c
case CMD_GLUT_CUBE: *nargs_out = 1; return "glutSolidCube(%g);";
```

#### 5. F1 help text - already wired (if step 2a is done)

Help is generated from `k_func_completions[]` (step 2a). The `help_desc`
+ `help_group` fields you set there feed the F1 overlay's Commands tab
automatically - [`src/repl/help_text.c`](../src/repl/help_text.c) walks the spec table, groups by
section, and emits one row per command. **Step 5 is a no-op only if step
2a is filled in correctly.** If F1 doesn't show the new command, you
forgot 2a; if it shows the signature with no description, your
`help_desc` is `NULL` instead of `""`; if it lands in the wrong section
header, your `help_group` is wrong.

A new help group (beyond `TOP` / `LIGHTING` / `GLUT_SHAPES` / `GLU_TESS`
/ `MATH` / `NONE`) requires:
- a new enum value in [`ReplHelpGroup`](../src/repl/command_spec.h#L103) in [`src/repl/command_spec.h`](../src/repl/command_spec.h)
- a `help_group_header` case in [`src/repl/help_text.c`](../src/repl/help_text.c)

The hand-written language-level sections in [`src/repl/help_text.c`](../src/repl/help_text.c)
(`Math Expressions`, `Variables`, `For-Loops`, `Functions`, etc.)
remain manual since they document REPL syntax, not commands.

#### 6. Stubs (only if adding a symbol not yet in the stub headers)

If the GL/GLU/GLUT function is new to the stub build:

**[`tests/gl-stubs/include/GL/gl_stub_counts.h`](../tests/gl-stubs/include/GL/gl_stub_counts.h)** - append to `GL_STUB_COUNTER_LIST`:

```c
X(glutSolidTeapot)  \
X(glutSolidCone)
```

In [`tests/gl-stubs/include/GL/freeglut.h`](../tests/gl-stubs/include/GL/freeglut.h)-or
[`tests/gl-stubs/include/GL/glu.h`](../tests/gl-stubs/include/GL/glu.h)-add a no-op inline stub:

```c
static inline void glutSolidTeapot(double size) {
    gl_stub_tick(GL_STUB_glutSolidTeapot); (void)size;
}
```

Keep stubs minimal: model the signature, call `gl_stub_tick`, suppress
unused-parameter warnings with `(void)`, no real rendering.

#### 7. Save/load round-trip - verify byte-for-byte and behavior parity

Most commands round-trip automatically: [`src/repl/export.c`](../src/repl/export.c) writes the
source-document line text (`source_text_line(view, cmd_idx)` via the
neutral port - flat commands do not own source text, and [`export.c`](../src/repl/export.c) does
not reach into [`EditorState`](../src/editor/state.h#L207) directly)
verbatim into the exported `display()` body, and `repl_export_load_from_file`
feeds those lines back through
[`repl_load_apply_line()`](../src/repl/load.h#L78) - the compile + apply path
shared by file import, catalog load and replace, **not** `editor_feed_line()`
(see [`src/repl/load.h`](../src/repl/load.h), which is explicit that it
replaces `editor_feed_line` for non-editor callers). You only need to
touch [`src/repl/export.c`](../src/repl/export.c) for commands with non-source-text encoding -
declarations (`@declare`), tess blocks, REPL primitives that need a
standalone helper, etc.

**Command flags that are not in the text need their own marker.** A
generated normal carries `GLCmd.is_auto`, which no amount of round-tripping
the line text can reconstruct - so export appends `/* @auto */` to the line
and `import_feed_one_line()` strips it and re-stamps the flag. Unlike
`@declare` the marker rides the command's own line, keeping one exported
line per source row; the tess arm appends it to the lowered `{ _tn[...] }`
form, and the import block-comment normalizer hands both back as `// @auto`
before the tess translator (which rebuilds its output from scratch) can drop
it. Without the marker a reloaded scene's normals read as hand-written, and
the autonormal pass then refuses to update them - a hand-written normal owns
its block - so they silently freeze at their exported values.

**Behavior parity is required, not just syntactic round-trip.** When the
exporter emits a helper function (`write_label_helper`, `write_rand_helper`,
etc.), the helper's behavior **must match the REPL executor case** to the
nearest visible bit. Divergence examples to guard against:

- `label("%f", x)` renders compact `%g` text because bitmap labels should not
  spend screen space on padding and trailing zeroes. `console("%f", x)` uses
  a fixed 6-character field (` 1.250`, `-0.017`) so a live console row does
  not shift. The two exported helpers preserve that distinction.
- A REPL primitive whose live executor relies on the per-frame state
  reset in [`src/render3d/render.c`](../src/render3d/render.c) (e.g. `glDisable(GL_LIGHTING)` baseline,
  default specular `{0.4,0.4,0.4,1}` and shininess `30`) but whose
  exported helper assumes the OpenGL defaults. Either replicate the
  per-frame reset in the exporter's `display()` (see
  `ReplImportExportState.render_state_lines` and `emit_export_geometry_pass`), or make the
  REPL executor stop relying on an implicit baseline.

Add a focused round-trip case to [`tests/test_repl_export_all_commands.c`](../tests/test_repl_export_all_commands.c)
to keep coverage tight. The mega test compiles the exported `output.c`
standalone against vanilla freeglut - if your helper has wrong
assumptions about includes, missing symbols, or printf-format mismatches,
this test catches it. Adding the test is part of the step, not optional.

When emitting a custom helper (`label`, `rand2`, scratch arrays, tess):

1. Add a `needs_<name>` flag to [`ExportNeeds`](../src/repl/export_internal.h#L42) in [`src/repl/export.c`](../src/repl/export.c).
2. Detect usage during the per-line scan with
   `export_text_uses_token("name(", source)`.
3. Emit the helper in the file prologue from a `write_<name>_helper`
   function, gated on the flag. Scope helper-only `#include`s
   (`<stdarg.h>`, `<stdio.h>`, etc.) to that helper section so non-using
   exports stay byte-identical to the pre-helper baseline.
4. Hook the helper section into the `g_export_scaffold_sections[]`
   table with an `enabled` predicate that reads the flag.

#### 8. Verify

```bash
make gl-repl           # must be clean (no new warnings)
make test       # all tests must pass
make gl-repl USE_GL_STUBS=1   # verify stub build still links if step 6 changed

# Spot-check the new command end-to-end:
# - F1 overlay shows it with description in the expected group
# - Type the prefix; Tab fills the rest and the parameter hint shows
# - Right-click the committed row: the help popup shows the step-3b entry
# - Replay (Ctrl+G) shows the command annotated correctly
# - Save (Ctrl+S) → reload (./gl-repl output.c) → command appears identical
# - For commands with a custom export helper: gcc -c output.c against
#   vanilla freeglut succeeds, and on-screen output matches the REPL
```

### Structured & Control-Flow Command Pipeline

The architectural companion to [Adding A New Command](#adding-a-new-command).
That section is the mechanical step-by-step checklist for the three common
command *shapes* - a bound GL/GLU/GLUT statement, a REPL primitive, or a math
function. This section is the pipeline mental model behind it, and the path for
the fourth shape the checklist defers: **structured, control-flow, or
context-sensitive** syntax (`for`, `if`, `} else if(...) {`, `funcN`) whose
parse / validate / lowering work lives in compile + source-scope + flatten
rather than a single `command_spec` row. For the full source-vs-flat data model
and a worked `else if` example, read
[`src/repl/ARCHITECTURE.md`](../src/repl/ARCHITECTURE.md).

> [!IMPORTANT]
> The one rule that prevents most drift: **source-command structure belongs to
> compile / source-scope / flatten; flat-command execution belongs to executor /
> replay.** A command works in one path and silently breaks in the other exactly
> when those two levels get mixed.

Beyond the shared [`CmdType`](../src/repl/command.h#L48) + `command_spec` wiring already covered by the
checklist above (its steps 1-2), a structured command touches:

1. **Predicates vs. categories** (when you do that shared wiring). Update the
   inline predicates in [`command.h`](../src/repl/command.h) only when the command truly belongs to that
   *behavioral* set; the syntax categories in [`command_spec.c`](../src/repl/command_spec.c) are *visual*, so
   never make one imply the other. Set the `valid_in_begin` policy for commands
   illegal between `glBegin` / `glEnd`, and use the enum-arg specs for
   table-driven GL commands.
2. **Decide who owns the syntax.** A plain `name(args);` statement belongs to
   the generic parser + command specs - i.e. the checklist path. Structured or
   context-sensitive forms belong in [`compile.c`](../src/repl/compile.c) as a pure `repl_compile_*`
   validator, usually with a shared `repl_compile_*_kernel` that the loader and
   the editor wrapper both reuse.
3. **Check compile dispatch order.** Any syntax that starts like an existing
   grammar must run before the broader grammar; `} else if(...) {` is the
   canonical example - it must run before the generic `}` close-brace.
4. **Update source-scope** if the command affects structure, visible variables,
   indentation, block extent, copy/cut, or comment-toggle. Not every
   structural-looking line is a block head or end: `CMD_ELSE_IF` / `CMD_ELSE`
   are if-chain separators, so they do not change block depth, but their own
   line renders at the enclosing-`if` indent and whole-block operations expand
   to the full conditional.
5. **Update [`flatten.c`](../src/repl/flatten.c)** when the command changes executable meaning. Flatten
   owns source-to-flat lowering: loops unroll, functions inline, and
   conditionals select arms here. The executor should only learn about a new
   command when it can actually appear in the flat program.
6. **Round-trip: export / import / reformat.** Export can often emit canonical
   source text unchanged, but import must rebuild the same [`GLCmd`](../src/repl/command.h#L127) through
   [`repl_load_apply_line()`](../src/repl/load.h#L78), and reformat must preserve canonical text plus
   indentation. (A GL command that needs a standalone export helper is the
   checklist's step 7 instead.)
7. **Sweep the flat-program walkers** - replay, hidden-line, overlays, UI. Most
   source-only markers should be defensive skip-list entries only, because
   flatten should have stripped them before execution.
8. **Test at the lowest layer that owns the behavior** - parser/spec tests for
   plain syntax, compile/load tests for structured source shapes, flatten tests
   for executable semantics, format/import tests for round-trip, and editor
   tests only when cursor/insert-mode behavior is part of the feature.

---

### Adding A New Tutorial Step Kind

Tutorial step kinds ([`TutorialStepKind`](../src/repl/tutorials.h#L175) in [`src/repl/tutorials.h`](../src/repl/tutorials.h)) name the
contract between a catalog entry and the runtime: what extra fields the
step carries, what UI it shows, what user action advances it, and which
guard rails apply. Current kinds are:

| Kind          | Carrier fields              | Advance signal                            |
|---------------|-----------------------------|-------------------------------------------|
| `COMMAND`     | `expected` (`comment` optional) | User commits a line matching `expected`. A NULL/empty `comment` emits no locked instruction row - the command commits at the insertion row itself, taught by the autocomplete ghost + status hint; after the commit the committed row is recorded as the step's label anchor and locked (`tutorial_note_expected_commit_applied`). |
| `NOTE`        | `comment` only              | Ack key (Enter / Tab / Space) - SET's showcase flow without the cfg write; the document stays frozen while it waits. Under label placement (`STEP_NOTE_AT`) it also becomes "go look at that row": the comment splices in above the labeled row and the cursor parks IN that row - focused, i.e. loaded into the input buffer the way arrowing onto it does, since the code panel draws the input buffer at the cursor and an empty one would hide the row. The target must be a COMMAND step or a setup `@anchor`; the comment-only kinds commit no row to park on. |
| `SET`         | `cfg_slug`, `cfg_value` (`_name`) | Ack key (Enter / Tab / Space) after auto-apply. |
| `REQUIRE`     | `cfg_slug`, `cfg_value` (`_name`) | Live cfg slug matches target (notify from `glr_config_set`). |
| `REQUIRE_VAR` | `var_name`, `var_target`    | Live predef variable matches target (notify at the tail of the predef-writeback commit, after editor post-effects). |

The step-array sentinel is the record with BOTH `comment` and
`expected` NULL (`repl_tutorial_step_is_sentinel` in [`src/repl/tutorials.h`](../src/repl/tutorials.h));
every real step carries at least one of the two - COMMAND requires
`expected`, every other kind requires a non-empty `comment`.

Where a step writes is its placement, separate from its kind. Append is the
default. Label placement (`STEP_AT`) inserts above the row an earlier labeled
step committed. Replace placement (`STEP_EDIT`, COMMAND steps only) rewrites
that row, which must have no comment of its own: the cursor parks in it with
its text loaded, in overwrite mode, and the commit replaces it. `tutorial_step_replaces_line()` is how the editor tells
the two mid-document cases apart - the other one must insert, so returning to
its row turns insert mode on. The row may be one the lesson has locked;
`tutorial_line_is_locked()` lifts the lock while its edit step is active.

A `float` declaration is a legal COMMAND step only at the top of a function
body. Anywhere else the commit would hoist the row away from the cursor and
desync the tracked lines; globals use `REQUIRE_VAR` instead.

Orthogonal to step kinds, a tutorial may declare a `setup` scaffold
(`TutorialEntry.setup`): starting code preloaded locked into the
transient scene before step 0, so a tutorial builds on what an earlier
tutorial taught without the learner re-typing it. Setup honors the
example header vocabulary (leading `// @cfg` run, optional
`@camera`-tagged transform rows), its `@cfg` slugs join the teardown-restore
baseline, and its body may carry `// @anchor <name>` directives that
label-placement steps target to splice commands into the scaffold
(resolved against the live document's comment rows at step entry, by the
one matcher `repl_tutorial_anchor_name()` the catalog validator also
uses). Anchors are tutorial-private: an ordinary comment row, so flatten
drops them and no `CmdType` or parser grammar is involved. See
[`docs/plans/done/tutorial-setup-scaffold.md`](plans/done/tutorial-setup-scaffold.md).

**Start-of-tutorial view reset.** `tutorial_start` opens a fresh
transient scene, so it must not inherit the previous scene's view.
`tutorial_baseline_apply` calls [`repl_dispatch_tutorial_presentation_reset()`](../src/repl/host_effects.h#L128)
(host effect, implemented by `glr_ctrl_reset_tutorial_chrome`), which runs
the example chrome reset with no tag mask and then overrides what an
example load deliberately inherits: the camera eases back to the built-in
default pose (`glr_camera_clear_scene_default` + `glr_camera_ease_to_default`),
the grid extent narrows to `CFG_DEFAULT_TUTORIAL_GRID_EXTENT_IDX` (CLOSE),
and the distance pulls back to `CFG_DEFAULT_TUTORIAL_CAMERA_DIST`.
`CFG_DEFAULT_TUTORIAL_VERTEX_OUTLINES` / `_POINTS` are the matching knobs
for the vertex decorations (currently left at the global default).

The distance exists because tutorial geometry is authored in **whole
units** where it can be (see the staging conventions in
[`src/repl/tutorials.c`](../src/repl/tutorials.c)): flat shapes sit on +/-2, a solid shown on its own
is about 2 units across, and lineups step 3 apart. Decimal coordinates like
`glVertex3f(0.8, -0.6, 0)` made lesson shapes so small that the
cursor-bound overlays - vertex labels especially - were larger than the
primitive being taught. Whole units read better in the code panel *and*
give the overlays something to annotate, but +/-2 does not fit the
built-in dist of 5.0 (which frames only +/-2.07 vertically), hence the
pull-back. Scaffolds that need another pose carry their own `@camera`-tagged
rows: scenes wider or deeper than the frame (`glut_solids`, `fog`), and
side-by-side comparisons that drop the yaw so equal shapes render equal. The
tutorial's own leading
`@cfg` runs after the reset and still wins. Every slug touched here is in
the `fill_scene_subset` baseline, so teardown restores the user's own
values; the camera is not restored (the pre-tutorial scene's own snapshot
carries it back when the user returns to that scene).

**Deferred baseline restore.** Ending a tutorial does *not* write the
baseline back. `tutorial_end_keep_view()` - used by both the completion
path and [`tutorial_stop()`](../src/subsystems/tutorial/tutorial.h#L68) (menu Exit) - clears `active` via
`tutorial_state_reset_except_baseline()` and leaves the bag in place as a
*pending* restore. Snapping the presentation back the instant the last
step lands reads as the tutorial undoing itself, and discards the very
settings a SET/REQUIRE lesson just taught; the learner is still sitting in
the tutorial's transient scene, so its view stays too. The pending
baseline is flushed by the next [`tutorial_teardown()`](../src/subsystems/tutorial/tutorial.h#L75), which now also runs
with no active tutorial (guarded on `baseline_valid`). That is every point
where the document is replaced wholesale - scene / example / workspace
load, `glr_ctrl_reset_all`, and the next `tutorial_start` - so live cfg is
always restored *before* anything stashes it as a pre-workspace or
per-scene snapshot. The internal-failure paths in `tutorial_enter_step`
still call [`tutorial_teardown()`](../src/subsystems/tutorial/tutorial.h#L75) directly: a lesson that broke mid-step
has no view worth keeping.

**Post-tutorial scene promotion.** The retained document has no scene
identity - neither an active user scene nor an active example - so without
help the undo hook's promotion pass would decline it and the next scene
switch would silently discard whatever the learner typed after the lesson.
`tutorial_end_keep_view()` therefore also stamps a **tutorial origin** onto
scene runtime state (`ReplSceneRuntimeState.tutorial_origin_idx`, the twin
of `active_example_idx`), and `repl_promote_transient_if_needed()`
recognises it as a second promotable origin alongside a loaded example.
Both end paths - natural completion and `tutorial_stop()` - produce a
promotable document.

The marker is set at the *end*, never at `tutorial_start`: tutorial step
commits run through `editor_undo_push_snapshot()`, so an origin present
during the lesson would promote - and tear the lesson down - on step 0. An
active tutorial always reads -1. Every wholesale replacement clears it
(`tutorial_teardown` unconditionally, plus each scene-state transition in
[`src/repl/scenes.c`](../src/repl/scenes.c) defensively), so an unedited
post-tutorial document is simply discarded and the pre-tutorial cfg comes
back.

Promotion order is load-bearing when the origin is a tutorial:

1. reserve a free slot - there is no implicit eviction, so a slots-full
   rejection leaves the
   origin *and* the pending baseline intact and the next edit retries,
   capturing everything typed in the meantime;
2. `save_scene_to_slot()` captures the live document **and the
   tutorial-mutated cfg**, because the promoted scene is meant to own the
   lesson's view;
3. *then* `repl_dispatch_tutorial_teardown()` flushes the pending baseline,
   handing global / tutorial-only slugs back to their pre-tutorial values;
4. `apply_scene_cfg_from_slot()` re-asserts only the promoted slot's
   per-scene cfg subset, so the live view keeps matching the new scene.

A full `scene_snapshot_apply_live` is deliberately *not* used in step 4:
promotion runs inside an editor commit transaction, and only cfg needs
replaying. The marker rides `ReplCheckpointState.scene_runtime`, so a tour
baseline captured on a retained post-tutorial document restores the origin
and the pending cfg baseline (carried on `TutorialRuntimeState`) together.

Use this section as a checklist when adding a new kind. The
`REQUIRE_VAR` rollout is the most recent worked example - its commits
land in roughly the order below.

#### 1. Catalog layer (`src/repl/tutorials.{h,c}`)

- Add the new enum value to [`TutorialStepKind`](../src/repl/tutorials.h#L175).
- Add any extra fields to [`TutorialStep`](../src/repl/tutorials.h#L210). **Place new fields AFTER all
  existing ones** so positional initializers in `STEP_APPEND` / `STEP_AT`
  / `STEP_SET` / `STEP_REQUIRE` / `STEP_SENTINEL` keep zero-initializing
  to the new defaults - adding fields mid-struct silently shifts other
  fields' values.
- Add a `STEP_<KIND>(label, comment, ...)` macro for catalog authors.
  Keep the same layout as the sibling macros and zero-init unused
  trailing fields explicitly so a `// CHECK(...)`-style audit confirms
  the row's intent at a glance.
- Extend the per-field accessor shims at the bottom of the header
  (e.g. `repl_tutorial_step_var_name`). Each shim is one walk through
  `repl_tutorial_step_get`; bulk readers (the menu paint path) hold the
  step pointer directly to avoid O(N²) walks.
- Extend `repl_tutorial_validate_entry` (in [`tutorials.c`](../src/repl/tutorials.c)) with a kind
  branch. Enforce the new shape rules: which carrier fields must be
  non-empty, which existing fields must be NULL (e.g. `expected == NULL`
  for non-COMMAND kinds), and reject reserved / structurally-bad
  values up front. The validator runs before any state mutation in
  `tutorial_start`, so a malformed step cannot leave a half-applied
  transient scene.

#### 2. Runner ([`src/subsystems/tutorial/tutorial_runner.c`](../src/subsystems/tutorial/tutorial_runner.c))

- Add a `tutorial_<kind>_matches_target(...)` predicate. For
  cfg-shaped kinds it reads via `repl_cfg_get_int` / `_resolve_text`;
  for variable-shaped kinds it reads via
  [`repl_eval_predef_view()`](../src/repl/eval.h#L193) after a `repl_eval_find_predef_var_idx`
  lookup. Apply any tolerance (e.g. `TUTORIAL_VAR_EPS` from
  [`src/subsystems/tutorial/tutorial.h`](../src/subsystems/tutorial/tutorial.h)) here so the boundary policy
  lives in one place.
- Add `tutorial_set_status_<kind>(...)` mirroring the existing
  `tutorial_set_status_require` / `_ack_set` helpers. Keep the prose
  describing *both* satisfaction paths if the kind has more than one
  (the REQUIRE_VAR message names typing AND the slider).
- Add `tutorial_enter_step_<kind>(idx, step, instruction_line, state)`.
  Mirror the existing helpers: set `expected_commit_line` (use `-1`
  unless the kind pins a typing row), return `TUTORIAL_STEP_AUTOADVANCE`
  if the target is already satisfied on entry, otherwise park the
  cursor past the instruction comment, emit the status hint, refresh
  autocomplete, and return `TUTORIAL_STEP_PAUSED`.
- Add a `case` to the switch in `tutorial_enter_step`. The validator
  is supposed to keep unknown kinds out, but the default branch still
  calls [`tutorial_teardown()`](../src/subsystems/tutorial/tutorial.h#L75) for safety.
- Extend `tutorial_notify_state_changed`. Read the current step's
  kind and dispatch to the matching predicate; advance via
  `tutorial_advance_step(...)` on match. The function takes no args,
  so the call sites that fire it (see below) don't need to know what
  changed - only that *something* did.
- If the new kind allows typed commits to mutate the document (like
  REQUIRE_VAR), update `tutorial_guard_source_change` to whitelist it
  alongside `TUTORIAL_STEP_KIND_COMMAND`; otherwise the
  freeze-during-non-COMMAND rule will reject every keystroke.
- If the kind has no expected-commit-line dance (REQUIRE / REQUIRE_VAR),
  the commit-side advance must stay a no-op for it: the notify hook is
  the authoritative advance. The mechanism is `tutorial_advance_if_commit_ok`
  (in [`src/editor/input.c`](../src/editor/input.c)), which advances ONLY when
  [`tutorial_note_expected_commit_applied()`](../src/subsystems/tutorial/tutorial.h#L170) returns 1 - i.e. a pending
  COMMAND expected-command attempt was in flight. A free-form REQUIRE_VAR
  commit sets no pending record, so it returns 0 and the commit path does
  not advance. This is load-bearing: the REQUIRE_VAR notify fires *inside*
  the commit and may advance onto a COMMAND step; a second commit-side
  advance would then skip that COMMAND step entirely (instruction comment
  shown, command never typed). Checking the current step kind instead of
  the return value is NOT sufficient - by the time the commit returns the
  step is already the next (COMMAND) one. (`tutorial_advance_after_successful_commit`
  also keeps an internal REQUIRE_VAR bypass for direct callers / safety.)
- If the kind needs a *runtime-derived* entry variant, decide it in
  `tutorial_enter_step` before emitting the instruction comment.
  REQUIRE_VAR does this: a step whose `var_name` does not exist yet is
  a DECLARATION step. The satisfying `float name = ...;` is a decl,
  which the compiler relocates to the document top (above any comment -
  see `compile_insert_pos` / `decl_pos`), so a separate locked instruction
  comment line above it would be stranded and desync locked-line tracking.
  The runner therefore skips `tutorial_emit_instruction_comment` for
  declaration steps; the instruction instead rides the autocomplete ghost
  as `float name = target; <catalog comment>` (synthesized in
  `tutorial_shadow_suffix`), so the catalog comment commits as a TRAILING
  comment on the decl line and travels with it to the top - no separate
  comment to track. The cursor parks on the trailing row
  (`instruction_line`, since nothing was inserted) rather than
  `instruction_line + 1`. The tutorial does NOT pre-declare its
  variables - the user declares them, which is the point of the step.

#### 3. Notify call sites

The notify hook is `tutorial_notify_state_changed(void)`. New kinds
share the function - they only add new *call sites* where the watched
state can change. Today's sites:

- **`src/app/glr_config.c::glr_config_set`** - fires after every cfg write;
  REQUIRE consumes it to advance when the watched slug reaches its target.
  SET writes also flow through this setter on entry, but SET advancement is
  ack-key driven rather than notify-driven.
- **`src/editor/commit.c::notify_tutorial_if_predef_changed`** - fires
  once if any predef op is applied by the commit. Covers REQUIRE_VAR for
  typed `name = expr;` assignments, `float n = 5;` declarations-with-
  initializer, and variable-panel slider writebacks (the slider flows
  through `editor_commit_apply_external_change`; typed commits flow
  through `editor_commit_apply_plan`). Both entry points call it at
  their TAIL - after `apply_post_effects` and the status publish - NOT
  from inside `apply_compiled_change_full`. The notify can advance the
  step, which inserts the next instruction comment and re-parks the
  cursor; firing it mid-apply let the in-flight commit's own
  `cursor_target` clobber that re-park afterward, stranding the cursor
  on the freshly-inserted locked comment (read-only + the empty input
  overlay hid the comment).

If a new kind watches state that no existing site touches, add a
single call to [`tutorial_notify_state_changed()`](../src/subsystems/tutorial/tutorial.h#L115) at the writeback
chokepoint for that state, AFTER any cursor/post-effect bookkeeping the
same operation performs, so the advance sees a settled document.

#### 4. Editor-side input precheck & ghost text

- `src/editor/input.c::tutorial_precheck_current_input` is the
  `;`/Enter route's gatekeeper. It assumes COMMAND semantics by
  default (matched commit must land on `tutorial_expected_commit_line`).
  Add a short-circuit `return 1` for the new kind early in the
  function (after the empty-input and noncommand-reject checks) when
  the kind allows free-form commits - without this, typed commits get
  blocked with "Move cursor to the tutorial insertion line".
- `tutorial_reject_noncommand_commit_with_hint` (in
  [`tutorial_runner.c`](../src/subsystems/tutorial/tutorial_runner.c)) decides whether a typed commit attempt is
  hard-rejected with a kind-specific hint. Return 1 for kinds that
  forbid typed commits (NOTE / SET / REQUIRE) and 0 for kinds that allow
  them (COMMAND / REQUIRE_VAR).
- `tutorial_handle_ack_key` consumes Enter / Tab / Space only when
  the current step is SET or NOTE. Extend if a new kind also wants
  ack-key advancement.
- For ghost text: `tutorial_shadow_suffix` returns the untyped
  portion of `expected`. If the new kind has no fixed `expected` but
  still benefits from passive guidance, synthesize an expected string
  at the top of the function and let the existing strict-prefix logic
  produce the suffix. REQUIRE_VAR synthesizes `float name = target;
  <catalog comment>` while the variable is still undeclared - the
  declaration the user must type, carrying the step's catalog comment as
  a trailing comment so it lands as a code comment on the relocated decl
  line - and the bare `name = target` once the variable exists. The same
  declared-ness test gates whether the runner emits a separate
  instruction comment (it does not, for the declaration form).
- `src/app/glr_completion.c::update_autocomplete` only computes the
  shadow when `edit_line == tutorial_expected_commit_line()`. If the
  new kind has no pinned commit line, add a kind-specific branch that
  also enables the shadow path (REQUIRE_VAR sets `show_tutorial_ghost`
  unconditionally while its step is active).

#### 5. Catalog content

Ship at least one tutorial that exercises the new kind so the menu
flyout, instruction-comment fade, and notify wiring are all exercised
in production - purely synthetic test fixtures miss the menu, the
status hint, and the autocomplete provider. Adding a tutorial means:

- Name a tag (`.tag_names`, a label from `g_tutorial_tag_labels[]`) and a
  subheading consistent with the
  per-tag contiguous-runs invariant enforced by
  `test_catalog_subheading_metadata` (see
  [Menu Flyouts And Tutorial Catalogs](#menu-flyouts-and-tutorial-catalogs)).
  The simplest path is to place the new entry between two same-subheading
  entries in catalog order.
- The catalog validator `expected_is_single_command` rejects
  `float ...;` declarations in a COMMAND `expected` (a CMD_VAR_DECLARE typed
  below existing code is relocated to the end of the declaration prologue by
  `editor_try_commit_float_decl`, breaking `pending.commit_line`). To teach
  a declaration like
  `float n = 5;`, use a REQUIRE_VAR step whose variable does not exist
  yet (the "Variable Slider" tutorial's step 0): the runner detects the
  undeclared var and treats it as a declaration step (no separate locked
  comment; the instruction rides the ghost as a trailing comment on the
  decl line - see §2), and the typed decl-with-initializer satisfies the
  target via its DECLARE predef op. Word the step's catalog comment to
  read as a trailing description of the variable (it commits as
  `float n = 5; <that comment>`), not as a standalone "type ..." line.

#### 6. Tests ([`tests/test_tutorial_runner.c`](../tests/test_tutorial_runner.c))

Add at least:

- Validator acceptance + per-rule rejection (missing carrier, wrong
  shape, reserved-name collisions). Use designated-initializer
  `TutorialStep[]` fixtures and call `repl_tutorial_validate_entry`
  directly - no need to enter the runner.
- Auto-advance on already-satisfied entry (or, if the kind cannot
  be pre-satisfied through the test fixture, an indirect proof that
  the runner *pauses* on the next step rather than advancing through
  it - see `test_require_var_pauses_on_next_step_after_match`).
- Each satisfaction path the kind supports (typed commit, slider drag,
  F-key, …). For each, drive the live entry point (`editor_handle_key`,
  `glr_ctrl_router_*`, `glr_config_set`) rather than the runner internals
  so the wiring at the notify chokepoint is exercised end-to-end.
- Negative case: an unrelated change that should NOT advance.
- For floating-point or tolerance-keyed predicates, an explicit
  epsilon-boundary case sized to the production constant so a future
  tune surfaces here rather than silently changing UX.
- If you added ghost text: empty-input full-ghost case + strict-prefix
  suffix case.

#### 7. Catalog docs

Update this architecture section, the tutorial catalog comments, and any
agent-facing file-layout notes that describe the tutorial entries. The validator
drift test already requires a `.tag_names` list whose every entry resolves to
a known label, but any new step-shape invariant
(e.g. "REQUIRE_VAR var_name must be non-reserved") needs a one-line mention so
future catalog authors don't rediscover it from a test failure.

### Header Documentation Standard

Until the REPL public surface is consolidated, each public API header should
document:

1. Module responsibility and ownership boundary.
2. Lifecycle: initialization, per-frame calls, mutation rules.
3. Public types and what layer owns them.
4. Public functions, parameters, return values, and preconditions.
5. Important cross-module invariants, especially GL/state ownership and render
   ordering.

Long-form implementation notes belong in the implementation section or module
docs. The intended end state is one concise public REPL API header; verbose
per-module header prose should not become the permanent public surface.

## Open Refactor Edges

This document describes the intended shape, but a few cleanups remain useful:

- **Public REPL surface.** Consolidate truly public REPL APIs into one concise
  header, grouped by implementation owner; keep internals in owner-local
  headers.
- **App-shell namespace.** Rename [`gl_repl.c`](../gl_repl.c) / [`gl_repl.h`](../gl_repl.h) into the `glr_*`
  shell namespace. The exact target name (`glr.c/h`, `glr_shell.c/h`, etc.) is
  open; this is mechanical and should not alter ownership.
- **Export module size.** [`src/repl/export.c`](../src/repl/export.c) may split if a natural owner
  boundary appears. Do not split only to satisfy file length.
- **Theme extraction.** Color-scheme + syntax-keyword extraction should wait
  for a configurable theme consumer.
- **State view/owner polish.** Possible rename of [`state_views.h`](../src/repl/state_views.h) /
  [`state_owners.h`](../src/repl/state_owners.h), a domain-helper audit, and explicit capture/restore docs
  for the REPL document, editor session, and undo ring remain useful cleanup.
  Undo is intentionally separate from [`repl_state_capture()`](../src/repl/state.h#L29): it does not
  snapshot input selection, clipboard state, or other editor-session
  transients.

## Known REPL Corner Cases & Coverage Gaps

The REPL pipeline has a handful of corner cases that deserve focused
regression tests. Each item below points at the load-bearing code so future
work can either close the gap or document the intentional behaviour.

### Documented but uncovered

- **Func alias slot exhaustion.** `editor_try_commit_func_def` (in
  [`src/editor/commit.c`](../src/editor/commit.c)) calls [`repl_func_alias_first_free_slot()`](../src/repl/eval.h#L220); when all
  10 slots are taken it returns the diagnostic
  `"no free function slots (max %d)"`. No test fires this path - adding the
  10 distinct user-named func defs and asserting the 11th is rejected with
  this status would close the gap.
- **Func alias name collision.** `repl_func_alias_set` rejects assigning the
  same alias to two different slots (`existing >= 0 && existing != slot`).
  The path is exercised indirectly through workspace round-trips, but no
  focused test asserts the `"name '%s' already used"` diagnostic for the
  collision.
- **`label()` format-string boundaries.** `repl_label_split_args`
  ([`src/repl/parser.c`](../src/repl/parser.c)) hard-rejects `(`, `)`, `\`, `,`, and `//` in the format
  string, plus formats longer than `GLUT_BITMAP_FMT_MAX - 1` characters and
  formats whose `%f` count diverges from the supplied substitution-arg count.
  [`tests/test_repl_core_parse.c`](../tests/test_repl_core_parse.c) covers `//`, `,`, `\`, missing close quote,
  arg-count mismatch, `%d` rejection, and >4 sub args; the `(`/`)` rejection
  and the 64-char length boundary are not tested.
- **Visit-budget vs depth-limit guards.** [`src/repl/flatten.c`](../src/repl/flatten.c) enforces
  `MAX_FLATTEN_CALL_DEPTH = 64` and `MAX_FLATTEN_VISIT_BUDGET = 200000`
  independently. The "runaway recursion" assertion in
  [`tests/test_repl_core_commit.c`](../tests/test_repl_core_commit.c) accepts either `"depth limit"` or
  `"visit budget"` in the status string, so a regression that loses one
  guard without the other would still pass. A non-recursive but heavily
  unrolled `for(i, 0, 1000000)` body would specifically hit the visit
  budget; a single deeply nested mutual-recursion would specifically hit the
  depth limit.

### Known TODO with no regression test yet

- **SET_VALUE drop on decl-row overwrite (different name).**
  `repl_compile_var_assign` in [`src/repl/compile.c`](../src/repl/compile.c) documents (line ~889) that
  when an assignment overwrites a `CMD_VAR_DECLARE` whose dropped names
  include a name *other* than the assigned identifier, the salvage block
  reorders the `predef_op` list in a way that turns the SET_VALUE into a
  duplicate UNDECLARE. The behaviour is benign because `repl_apply_predef_ops`
  is idempotent, but the SET_VALUE for the assigned name is silently
  dropped on this path. The TODO calls for a focused test before fixing.

### Covered - keep tests around

- Float-decl overwrite cascade ([`tests/test_repl_editor.c`](../tests/test_repl_editor.c)'s
  `overwrite shared` / `expand decl` cases).
- Predef-table full (`MAX_PREDEF_VARS`) - same file.
- Hard-cap rejection when all eight user-scene slots are occupied, both
  unbound and managed (`tests/test_repl_core_extra.c::test_user_scene_promote_*`).
- Func alias roundtrip and `if`/`for` not hijacked
  ([`tests/test_repl_core_io.c`](../tests/test_repl_core_io.c)).
- Replay state machine + fade batches ([`tests/test_repl_replay.c`](../tests/test_repl_replay.c)).

## Compatibility Build Helper For Older Checkouts

Use this only when you need to build an older commit for bisecting or audit
work. Some older commits expect project-wide `gl_includes.h` and [`miniaudio.h`](../include/miniaudio.h)
headers outside this repo, while the current tree vendors slim copies under
`include/` and builds through `-Iinclude`. A direct
`git checkout <old-sha> && make` can therefore fail because the header layout
does not match the current checkout.

Use the compat shim. Two modes:

```sh
# Worktree mode - recommended. Run from a current checkout (where the
# script and compat/ exist), pass the old SHA via --at, and the
# script handles the checkout for you in a private git worktree under
# .compat-scratch/worktrees/<sha>/. Your main checkout is untouched.
./scripts/build-historical.sh --at <old-sha> sample
./scripts/build-historical.sh --at <old-sha> test USE_GL_STUBS=1
./scripts/build-historical.sh --at <old-sha> --clean sample   # wipe worktree first

# In-place mode - only useful if you have already checked out the old SHA
# yourself, or are streaming the script from main (since the script is
# not tracked at older SHAs):
git checkout <old-sha>
git show main:scripts/build-historical.sh | sh -s -- sample
```

The script reads compat headers internally with
`git show main:compat/legacy-include/...`, so `compat/` doesn't need to
exist on disk in the old checkout - only in `main`'s tree. Run
`./scripts/build-historical.sh --help` for the full inline reference.

How it works:

1. Reads two compat headers from a configurable ref (`COMPAT_REF`,
   default `main`):
   - [`compat/legacy-include/gl_includes.h`](../compat/legacy-include/gl_includes.h) - the **fat** compat header.
     Older export templates relied on `gl_includes.h` transitively
     pulling in `<stdlib.h>`, `<stdio.h>`, `<string.h>`, `<math.h>` via
     OpenGL-Vibe's bundled utilities, so this one re-includes them
     directly.
   - the optional [`miniaudio.h`](../include/miniaudio.h) copy under `compat/legacy-include/` (if present),
     else [`include/miniaudio.h`](../include/miniaudio.h).
2. Materialises both into `./.compat-scratch/include/` (untracked;
   already in HEAD's `.gitignore`).
3. Invokes `make` with `PROJECT_ROOT` and `REPO_INCLUDE` overridden to
   point at the scratch dir. Extra args after the script are forwarded
   verbatim to `make`.

Run `./scripts/build-historical.sh --help` for the full inline reference
including environment variables, examples, and known limitations.

The shim only fixes header layout. Other breakage at specific older SHAs
(renamed symbols, broken examples) is intentionally left alone; older commits
are reference material, not a maintained build target.
