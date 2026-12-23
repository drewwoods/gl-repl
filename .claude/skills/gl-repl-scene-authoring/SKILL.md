---
name: gl-repl-scene-authoring
description: Write or edit gl-repl scenes and built-in examples - the full REPL command/expression language reference, per-command parser policies, @cfg + camera headers, the presentation-reset rule, size budgets, and the full set of files (catalog, goldens, docs, showcase media) an example must be edited together with. Use when asked to write a scene, add or modify a built-in example, author a .c scene file, or when touching examples.c / example_loader.c.
---

# Scene & example authoring

## The language

```
glBegin(MODE), glEnd()
glVertex3f(x,y,z), glVertex2f(x,y), glNormal3f(x,y,z)
glColor3f(r,g,b), glColor4f(r,g,b,a)
glClearColor(r,g,b,a)          (channels clamped >= 0.15)
glClear(mask)                  (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT)
glClearDepth(depth)            (depth value glClear writes; GL clamps to 0..1)
glTranslatef/glScalef/glRotatef, glPushMatrix/glPopMatrix/glLoadIdentity
glMultMatrixf((GLfloat[]){m0, ..., m15})  (column-major 4x4; cells are
                                ordinary expressions. Flat shorthand
                                glMultMatrixf(m0, ..., m15) accepted)
glMultMatrixf(A)               (same, read from scratch array A/B/C; bare
                                name only - no expression, no subscript)
glPushAttrib(mask), glPopAttrib()  (attribute-stack save/restore; GL_*_BIT tokens)
glEnable(CAP), glDisable(CAP)  (depth/lighting/blend/cull/fog/lights 0-3,
                                GL_CLIP_PLANE0..5, line/point smooth, ...)
glFogi/glFogf/glFogfv          (fog mode/scalar/color)
glClipPlane(plane, (GLdouble[]){a,b,c,d})
glShadeModel(MODE), glPointSize(s), glLineWidth(w)
glLineStipple(factor, pattern) (pattern is plain int - no hex literals)
glPointParameterfv(GL_POINT_DISTANCE_ATTENUATION, c, l, q)
glBlendFunc(sfactor, dfactor)
glColorMaterial(face, mode)
glMaterialfv(face, pname, (GLfloat[]){...})
glLightModeli(pname, param), glFrontFace(mode), glCullFace(mode)
glDepthFunc(func), glDepthMask(GL_TRUE|GL_FALSE), glColorMask(r,g,b,a)
glPolygonMode(face, GL_FILL|GL_LINE|GL_POINT)
glPolygonOffset(factor, units)  (needs glEnable(GL_POLYGON_OFFSET_FILL/LINE/POINT))
glutSolidTorus/Cube/Sphere/Teapot/Cone(...)
glRasterPos3f(x,y,z)
label("fmt", a, b, c, d)       (bitmap text at raster pos; REPL primitive)
console("fmt", a, b, ...)      (debug trace to console panel; REPL primitive, ≤ 8 args)
for(var, start, end[, step]) { body }
func0..func9(params) { body }  (parens required; NAME(params) aliases a slot)
if(expr) { body }              (if(0) { } disables a block - emits nothing)
// comment
float name[, name2, ...];      (declaration; inside a func body this is a
                                function-scoped local - see ## Math)
static float name[, ...];      (always a global, from any cursor position)
var = expr;   A[i] = expr;     (scratch arrays A/B/C, index 0..15)
```

Semantics in depth: `docs/USER_GUIDE.md`.

## Math

Functions: `sin cos tan asin acos atan atan2(y,x) sqrt abs pow log ln min max
clamp(x,lo,hi) lerp(a,b,s) smoothstep(e0,e1,x) sign floor ceil round fmod rem
rand(seed[,iter]) rand2(seed[,iter])` - `log` is base-10, `ln` natural;
`asin`/`acos` clamp to [-1,1] before the call, `atan2` returns [-PI, PI] (the
aim-at / polar-angle primitive); `lerp` is unclamped (s outside [0,1]
extrapolates), `smoothstep` clamps and eases, `sign` gives 0 at exactly 0;
`rand` ∈ [0,1], `rand2` ∈ [-1,1], both deterministic per (seed, iter).
Constants: `PI`, `TAU`, `e`.

**That set is closed - a name outside it fails the commit** (`unknown function
'fabs'`). Don't reach for libm spellings: absolute value is `abs`, not `fabs`,
and no `f`-suffixed form exists (`sinf`, `powf` are as unknown as a typo).
Export maps each name to its C twin, so anything that commits computes the
same numbers in the exported C.

Prefer `clamp`/`lerp`/`smoothstep` over hand-rolled `min(max(...))` chains and
cubic polynomials - shorter lines, and they stay inside the per-example body
budget.

Only `t` is predefined; everything else needs `float name;`. `t` starts at 0 and
advances 1/60 s per simulation tick while playing.

**Storage is keyword-first, cursor-second.** `static float x;` is a global
wherever it is typed. Plain `float x;` is a global at top level and a
**function-scoped local** inside a function body - fresh per call (so recursion
is safe), zero on entry, no initializer allowed (`float x = 1;` in a body is
rejected - assign on the next line), no predef slot, no variable-panel row, and
therefore no `@tune`/`@config`/`@bool`. Declare temporaries this way by default; keep a
global only for a value the *caller* reads back or a knob you want to scrub.
Locals hoist to the top of their function body (from any nesting depth) exactly
as top-level decls hoist to the document top - in both cases *below* any
leading comments and blank lines, so prose introducing a group of declarations
stays above them. Naming follows C: a local may not
collide with a parameter or another local of the same body (redefinition), but
may shadow a global or be shadowed by a loop iterator, innermost-first.

Decl-line tags: `// @tune` (tunable knob badge + exported-C controls),
`// @config` (keeps a source-assigned var bright in the panel), `// @bool`
(two-state toggle: panel checkbox that clicks between 1 and 0, `[x]`/`[ ]` in
an exported knob's HUD whose first-column key toggles rather than steps - the variable
stays a float, "on" is `> 0.5`); all three round-trip via `@declare`, combine
freely, and need a panel row, so all three require `static float`.

Scratch arrays `A`/`B`/`C[16]`: fixed globals, indices truncated with `(int)`,
must stay 0..15. No local arrays.

`MAX_PREDEF_VARS` = 32 (31 user slots); a full table rejects with
"variable table full (max 32)". Locals draw on a separate per-call budget:
`params + locals + deepest loop nesting <= MAX_EXPR_VARS` (32) *per function*,
rejected with "function scope full".

**Reserved names** - `A`, `B`, `C`, `t`, `PI`, `TAU`, `float`, `var` all reject
a `float ...;` declaration. Use `X`/`Y`/`Z` in tests and scratch scenes.

## Per-command policies that bite

- **`glClear` is load-bearing.** Nothing clears the scene rect on the program's
  behalf (identical to the exported C); deleting the line smears the frame. Its
  mask slot is an ENUM_BITFIELD: `|`-joined tokens only, emitted in table order,
  deduped. Replay fade batches skip `CMD_CLEAR`, and replay clamps never cut
  below the leading clear.
- **Flat-shorthand canonicalization.** `glMaterialfv`, `glFogfv`, and
  `glClipPlane` accept flat args (`face, pname, r, g, b, a`) and are rewritten
  to the compound-literal form. `glDepthMask`/`glColorMask` accept 0/1,
  canonicalized to `GL_TRUE`/`GL_FALSE`.
- **`glPushAttrib`/`glPopAttrib`.** Mask is `|`-joined `GL_*_BIT` tokens (same
  bitfield policy as glClear); 10 supported bits - GL_CURRENT / POINT / LINE /
  POLYGON / LIGHTING / FOG / DEPTH_BUFFER / TRANSFORM / ENABLE /
  COLOR_BUFFER_BIT. GL_FOG_BIT scopes the glFog* parameters; the GL_FOG enable
  flag rides both GL_FOG_BIT and GL_ENABLE_BIT, matching real GL.
  `GL_ALL_ATTRIB_BITS` aliases the union of those 10 modeled groups (rather than
  the platform's broader GL value); canonical text retains the alias, and its
  REPL meaning grows when another supported group is added. The alias token
  itself has no per-bit colour; its covered setter lines still receive per-bit
  markers. The executor keeps a real GL stack only `REPL_ATTRIB_STACK_CAP` (8)
  deep - virtual push depth is unbounded, an orphan `glPopAttrib` is a silent
  no-op, and unmatched pushes unwind at frame end, so only balanced pairs reach
  GL. Unbalanced pairs get the red gutter warning. Opens no indentation scope
  (unlike `glPushMatrix`).
- **`glPointParameterfv`** is runtime-gated (`GLR_NO_POINT_PARAMETER`, or a
  context without the entry point → silent no-op with a `glPointSize`
  fallback); user-typed lines are still exported verbatim.
- **`label()`** format string: `%f` and `%%` only, ≤ 4 args, ≤ 64 chars; no
  `//`, parens, commas, or backslashes inside the string. The exporter emits a
  self-contained `label()` helper.
- **`console()`** format string: `%f` and `%%` only, ≤ 8 args, ≤ 64 chars.
  Emits formatted debug trace into the floating Console panel, auto-indented by
  call depth. The exporter emits a self-contained `console()` helper printing to `stdout`.

## Example headers: `@cfg` and camera

Examples may lead with `// @cfg <slug> = <value>` lines plus an optional 5-line
`// camera` block. Both are consumed before commit and hidden from the panel.
Slug list: `docs/ADVANCED_USAGE.md` (scene-presentation only; `projection` =
ortho projection at the free camera, `view_mode` = locked 2D/3D toggle).

**Every example load resets the scene-local settings (including `view_mode`)
to `CFG_DEFAULT_*` before applying the example's `@cfg`.** The roster is
`k_cfg_scene_defaults[]` in `src/app/glr_actions.c` - exactly the slugs an
example may set. Session-inspection settings (profilers, depth/stencil viz,
post FX) and interface settings (code panel, syntax highlight) are not
scene-local, are not reset, and survive an example switch.
`CFG_DEFAULT_*` lives in `src/app/glr_defaults.h` and is the single source of
truth - reuse the macros, never duplicate literals.

Camera is deliberately excluded from that reset: it is inherited unless a
`// camera` header is present. `restore_user_scene()` restores commands and
predef vars only.

What gets inherited is the outgoing scene's **intended** pose, not wherever
its ease had reached: every scene load runs `glr_ctrl_reset_transients()`,
which settles any in-flight camera ease (`glr_camera_settle_target()`) before
clearing drag/momentum. Without that, switching scenes faster than an ease
completes leaves the camera at an arbitrary interpolation frame - which a
camera-less scene then keeps verbatim, a partial header merges against, and a
user-scene save persists into the outgoing slot (the save reads
`glr_camera_destination()`).

## Files that move together

Built-in examples are file-backed: a scene under `examples/scenes/` plus a
catalog row. `build/generated/repl_examples_data.inc` is generated from them -
never edit it. Adding or renaming one means touching all of:

- `examples/scenes/<slug>.glr` (or `.c`) - the scene itself
- `examples/catalog.ini` - section id, `file`, `name`, `tags`, `group`
- `examples/catalog-emscripten.ini` - the **separate, trimmed** web catalog
  (`WEB=1` swaps `EXAMPLES_CATALOG` to it in the Makefile). Nothing
  cross-checks the two, so a scene added only to `catalog.ini` silently never
  ships in `make build-web`. Omit a scene here on purpose only if it is too heavy or
  unsupported in the browser - and say so.
- `tests/testdata/repl_examples_ui/NN.golden.txt` - the 0-based index golden
- `docs/USER_GUIDE.md` - the numbered example list *and* the count claim
- `README.md` - two count claims
- `docs/SHOWCASE.md` - a gallery tile: link to the scene file **plus** a local
  PNG/GIF that exists. `make check-docs-guide-examples` fails without both.
- `scripts/docs-assets.sh` - the recipe that *produces* that media: an
  `sc-<slug>` entry in `GIF_ASSETS` (or `PNG_ASSETS`) and the matching
  `if want sc-<slug>; then ...` block, keyed by `--example "<name>"`, never by
  index. Then run `scripts/docs-assets.sh sc-<slug>` to write the file. This
  drives the **native** build (`make gl-repl`) and briefly opens a real
  window - that is the intended path; OSMesa is not needed and renders the
  grid/themes worse.

Details in `examples/README.md`. Checks and regeneration:

```bash
make check-scenes-examples         # catalog/scene structure
make check-docs-guide-examples     # count + name drift across docs + showcase
make gen-golden                    # regen ALL goldens (correct, ordinary path)
make test-repl-core-examples       # focused suite (load, export, reimport)
```

**Use `make gen-golden`** - it enters the stubbed build before resolving
`BINDIR`, so the binary that regenerates is the binary that validates. Hand-
rolling `<bindir>/test_repl_core_examples --dump-index N > ...NN.golden.txt`
regenerates one fixture but silently picks the wrong build config (a stale or
release binary regenerating fixtures a debug binary then checks) - the classic
"test passes, `git diff` shows nothing" trap.

Live iteration without regenerating: `./gl-repl --examples-dir examples
--example <name-or-idx>`.

**Authoring in the app**: pose/tune a scene interactively, then
**File → Save Scene as .glr** writes `<workspace>/<scene-slug>.glr` in exactly
this format - only the `@cfg` rows that differ from `CFG_DEFAULT_*`, the
`// camera` block, and the document. Copy it into `examples/scenes/`, add the
catalog row, done. (Writer: `src/repl/export_glr.c`, symmetric with
`example_loader.c`.) It does *not* carry `@cfg` slugs outside the per-scene
presentation subset - those never applied on load anyway.

**Same writer from the command line**: `./gl-repl <scene-or---example>
--export-glr out.glr` (and `--export-c out.c` for the C form). GL-free - no
window - so it scripts, and it is the way to re-canonicalize a hand-edited
`.glr` or convert a saved `.c` session into one.

**Index-keyed goldens shift when you insert mid-catalog.** Appending is cheap;
inserting is not.

## Budgets

| Cap | Value | Meaning |
|---|---|---|
| `MAX_FLAT_COMMANDS` | 8192 | after loop unrolling / func inlining |
| `MAX_EDITOR_COMMANDS` | 1024 | source lines |
| `MAX_FLATTEN_VISIT_BUDGET` | 200000 | flatten visit budget |
| `MAX_FLATTEN_CALL_DEPTH` | 64 | func recursion depth |
| `MAX_PREDEF_VARS` | 32 | global decls, 1 reserved for `t` |
| `MAX_EXPR_VARS` | 32 | per-function `params + locals + deepest loop nesting` |

Hoist loop-invariant assignments out of `for` bodies - they multiply against the
flat cap, not the source cap.

**Measure the flat cap before naming anything inside a loop.** Introducing a
named local costs one flat command per *executed* iteration, so a 135-blade
loop pays 135 per new assignment:

```bash
make gl-repl USE_GL_STUBS=1     # no GL libs needed for a flat dump
./gl-repl --examples-dir examples --example <n> --dump-flat | sed -n 2p
./gl-repl --examples-dir examples --example <n> --flat-histogram  # per-func costs
```

Headroom is wildly uneven: *Swaying grass field* sits at **8113 of 8192** and
cannot absorb a single new per-blade assignment, while most scenes are under
half. Check first; the failure mode is a scene that silently stops loading.

The two variable caps are independent, which is the lever when a scene runs out
of declarations: move a function's temporaries to plain `float` locals and they
stop costing predef slots entirely (the *Orrery* scene went 29 globals → 16 this
way). A function with many parameters is where the *other* cap bites first -
`planetKepler()` there sat at 16 params + 15 locals = 31 of 32 until the sphere
draw moved to its own `drawBody()` func; splitting a func's *positioning* args
from its *appearance* args is the usual way to buy that scope back.

**Max 8 names per `float` declaration** ("too many names per declaration
(max 8); split across lines") - split a wide local list over several lines.

## Authoring gotchas

- **Comment run before a `func()` header: 16 lines max.** Import buffers a
  function's preceding comments in a fixed `IMPORT_MAX_PENDING_COMMENTS` (16)
  slot array and **silently drops the overflow** - the export/import roundtrip
  test then fails with a one-line diff. Count the run *after* export moves
  `static float` decls to file scope, so paragraphs those decls used to
  separate become one contiguous run. Break a long run up by moving prose
  inside the function body (which is not buffered) instead.
- **Hoisting a subexpression into a local can move the last ULP.** Caching a
  call (`cx = cos(...)`) is exact, but reassociating is not: `0.30*i/rings`
  parses as `(0.30*i)/rings` and does not always equal `0.30*u` for
  `u = i/rings`. Expect ~1e-7 relative drift on affected colors/positions -
  below 8-bit framebuffer resolution, but it means the flat dumps are not
  byte-identical. Diff `--dump-flat` at several `--time` values to see the
  real blast radius rather than assuming either way.
- **Const-fold vs flatten differential** - an expression that constant-folds at
  parse time and one that flattens per-frame can disagree; verify the animated
  path, not just the `t = 0` frame.
- **Palette**: use accent anchors or expressions, not raw literals invented per
  scene (`accent_palette.h`, `make check-scenes-palette`). Only *pure-literal* color
  triples are checked, and `scripts/baselines/palette-coverage.txt` is
  remove-only - a **new** scene must be authored on-palette, so budget for
  retinting a scene drafted off-palette. The house idiom for off-anchor tints
  is an anchor scaled by a factor (`0.92*ink`) or a lerp between two anchors,
  not a fresh literal.
- **Formatting**: `make check-scenes-formatted` (via `scripts/format_scenes.py
  --write`) owns scene indentation - run it before wiring a scene into the
  catalog.
- **Eased example cameras** need ~240-frame captures to settle.

## Visual check

Headless, no window required:

```bash
make gl-repl FREEGLUT_OSMESA=1
```

Then use the capture hooks - see the `gl-repl-capture` skill. Vertex outlines
default ON and pollute reference shots; theme fades need ~12 s to settle.
