# Web build (Emscripten)

Files owned by this directory, plus their build-system entry points:

| File | Role |
|------|------|
| [`gl4es_bootstrap.c`](gl4es_bootstrap.c) | Compiled at **link time** (listed in `GL_LDFLAGS`, not `$(SRCS)`), so it never joins the `-std=c99` ratchet. Provides `glutExtensionSupported` (Emscripten's built-in JS GLUT lacks it; gl-repl's runtime GL capability detection calls it) and gl4es init/config. |
| `shell.html` | The themed Emscripten shell (`--shell-file`) - dark + amber, monospace, loading overlay, collapsible console drawer, canvas resize handling, browser scene open/download/fullscreen controls. |
| [`patches/*.patch`](patches/) | Local fixes to gl4es/GLU not yet upstream (or in a public fork). Applied by `scripts/web-deps.sh` after cloning, before building - see each patch's header comment and the running [`patches/README.md`](patches/README.md) investigation log. |

Both [`gl4es_bootstrap.c`](gl4es_bootstrap.c) and `shell.html` carry their full history from the
original `OpenGL-Vibe/emscripten/` prototyping tree (`git log -- packaging/web/*`).

## How the pieces fit together

- **Windowing**: Emscripten's built-in JS GLUT (`library_glut.js`) supplies
  windowing/events. The vendored freeglut's Emscripten backend
  (`third_party/freeglut/src/emscripten/`, built under `make ... WEB=1`)
  renames its own windowing entry points to `fg_glut*` via
  [`include/GL/emscripten_hide_glut.h`](../../third_party/freeglut/include/GL/emscripten_hide_glut.h), so the JS implementation wins and
  freeglut only supplies solids, stroke/bitmap fonts, and the geometry
  primitives gl-repl calls directly.
  That JS implementation answers a **fixed set of `glutGet` types and
  `abort()`s on every other one** - not "returns 0", but kills the page with
  `Aborted(glutGet(N) not implemented yet)` and a bare "Exception thrown"
  dialog. A probe between `glutInit()` and `glutCreateWindow()` therefore takes
  the app down before a window ever opens, in every browser (that is what
  `glutGet(GLUT_DISPLAY_MODE_POSSIBLE)`, a native Mesa accum-visual
  workaround, did). `make check-web-glut-get` guards the enum set; native-only
  queries belong in `#if !defined(__EMSCRIPTEN__)`. Nothing else catches this -
  `make test-web` never calls `main()`.
- **GL**: every TU force-includes gl4es's `<GL/gl.h>` (`-DUSE_MGL_NAMESPACE`),
  which maps `gl*` calls to `gl4es_gl*` over WebGL2. `glGetString` etc. resolve
  through gl4es, so `glutExtensionSupported` above reads the real live
  extension string.
- **Accumulation cost**: gl4es snapshots each `GL_LOAD` / `GL_ACCUM` result
  from the antialiased canvas into its own RGB8 texture with
  `glCopyTexSubImage2D` (an implicit MSAA resolve) and caches the operation's
  weight. `GL_RETURN` reduces those textures in one fullscreen shader instead
  of blending every sample through a shared RGBA16F target. A 10-pass AA frame
  is therefore ten scene renders, ten scene-rectangle resolve/copies, and one
  weighted return draw. There is no per-pass `glFinish` or CPU fence; each
  snapshot still consumes the preceding render before that framebuffer is
  overwritten, but the former serial RGBA16F read/modify/write chain is gone.
  The web build scissors this path to the scene rectangle, so the RGB8 sample
  textures and copy/resolve regions exclude the code-panel area. A changed
  scissor or an unusual operation sequence materializes through the original
  float-FBO path for compatibility. On WebGL, queued cost can
  surface primarily as delayed delivery of the next animation frame; the
  compute profile accounts for that outside-callback gap as `Browser Wait`.
- **Console output**: `shell.html` overrides **both** `Module.print` (fd 1)
  and `Module.printErr` (fd 2), and feeds both to the in-page console drawer.
  Leaving `printErr` unset does not mean "same as print" - it means
  Emscripten's runtime default `console.error`, so stderr misses the drawer
  and lands red with a synthesized stack trace. That matters here because
  gl-repl's always-on startup trace is a *stderr* trace (on native that keeps
  stdout clean for `--dump-*` piping), so the drawer was missing exactly the
  output you would open it to read.

  Everything gl-repl prints on this page carries a single `GLREPL: ` tag, to
  sit alongside gl4es's own `LIBGL: ` lines instead of adding a third and
  fourth prefix style to one scrolling log. The tag is spelled once, in
  [`src/app/glr_log_prefix.h`](../../src/app/glr_log_prefix.h) (`GLR_LOG_TAG`),
  which is where the native/web difference lives - native keeps the
  historic `[init +N.NNNs]` / `[gl-repl]` stamps, web uses
  `GLREPL: +N.NNNs `. `printErr` routes by that tag: `GLREPL:` lines are the
  informational trace and go to `console.log`, everything else on stderr is
  a real diagnostic and keeps `console.error`. **Keep the shell's
  `glrIsTraceLine()` in step with `GLR_LOG_TAG`.** A new one-shot
  capability report should go through `glr_ctrl_init_log()` so it inherits
  the tag rather than reading as an error on every load.

  Carrying the stamp is not a claim of being informational -
  [`src/app/glr_audio.c`](../../src/app/glr_audio.c) stamps its miniaudio-log
  and worker-hitch lines so they line up against the startup timeline, and
  those are diagnostics. They keep their own `repl_audio: ` sub-tag right
  after the stamp, and `glrIsTraceLine()` reads a lowercase `word: ` there as
  "diagnostic" (trace messages never open that way - `accum buffer: 16 bits`
  has a space before its colon). So a stamped line may open with a
  `module: ` sub-tag only if it really is one.
  `make check-app-log-prefix` keeps the stamp from being
  hand-rolled somewhere that bypasses all of this.
- **Audio**: web builds use the browser media stack instead of miniaudio's
  file-backed decoder. `scripts/web-audio-assets.sh` copies MP3s beside the
  built page and writes `assets/music.json`; [`src/app/glr_audio.c`](../../src/app/glr_audio.c) fetches that
  manifest, registers the tracks through the normal `glr_audio_*` facade, and
  streams the selected URL with `HTMLAudioElement`. The native miniaudio path is
  unchanged, and music is no longer put in an Emscripten `.data` preload
  package. Browser autoplay policy is still honored: startup queues playback,
  and the first keyboard/mouse gesture begins the stream.
- **Browser input shims** (see the replayed commit history in
  `git log -- packaging/web/shell.html` for the specific fixes): mouse wheel
  is neutralized in JS GLUT's own handler so 3D-scene zoom works instead of
  page scroll; backspace is delivered as ASCII 8; Ctrl+letter is delivered as
  control codes so editor shortcuts fire; typed characters come from the event's
  `key`, not its `keyCode` (Firefox numbers `;`, `-` and `=` differently, which
  used to leave it unable to type the first two); Ctrl+= / Ctrl+- (and their
  numpad twins) are delivered as the plain ASCII punctuation with CTRL in the
  modifiers so the accum-passes step works (delivering them also `preventDefault()`s the browser's
  Ctrl+=/- page zoom where that binding exists).
- **OS clipboard**: plain Ctrl/Cmd+C/X/V bypass JS GLUT entirely - gl4es_bootstrap.c's
  `GLUT.getASCIIKey` override returns `null` for them so neither `keyboardFunc`
  (gl-repl's own Ctrl+C/X/V path) nor `preventDefault()` fire, leaving the
  browser free to synthesize its native `copy`/`cut`/`paste` events, which
  shell.html's listeners bridge to [`src/app/glr_web_io.c`](../../src/app/glr_web_io.c)'s clipboard exports
  (reusing the existing editor clipboard copy/cut/paste machinery). Ctrl+Shift+C
  (reset camera) and Ctrl+Shift+V (view mode toggle) are excluded and still
  flow through GLUT unchanged. `text/plain` carries the snippet for
  interop with other apps; a custom `application/x-gl-repl-clipboard-kind`
  MIME type round-trips the exact gl-repl clipboard kind (input-buffer text
  vs. source lines) when the clipboard comes back into gl-repl itself, with a
  plain-text heuristic (multiline → source lines; single-line → replaces an
  active input selection / inserts in insert mode, else becomes one source
  line) when it doesn't survive (external apps, or a browser that drops
  custom clipboard types).
- **Canvas sizing**: the canvas framebuffer is synced 1:1 to element size via
  `Browser.setCanvasSize` plus a `ResizeObserver`, polling until GLUT's
  reshape listener registers (emscripten's `GLUT.onResize` covers window
  resizes but not the initial `glutInitWindowSize` or element-only reflows
  like the console drawer toggling).
- **Color**: the WebGL drawing buffer is tagged Display-P3 so browser color
  management doesn't wash out saturated scene colors.
- **Scene import/export**: the shell's Open/Download/New controls call into
  [`src/app/glr_web_io.c`](../../src/app/glr_web_io.c)'s `EMSCRIPTEN_KEEPALIVE` exports
  (`glr_web_new_scene`, `glr_web_load_scene_text`, `glr_web_export_scene`) -
  see `-sEXPORTED_FUNCTIONS` in the Makefile's `WEB=1` block.
- **Guided tours**: the in-canvas Tours menu uses
  [`tours/catalog-emscripten.ini`](../../tours/catalog-emscripten.ini). Its
  shared Editing Basics script selects a `shell:new` branch; the pointer-script
  bridge resolves that symbolic target against the real DOM New button and
  queues its existing click handler instead of relying on the hidden native
  File menu. The same conditional source remains usable for native tours and
  direct `GLR_POINTER_SCRIPT` recordings.
- **URL sharing**: the *share* button encodes the whole scene into
  `location.hash` so a copy-pasted link reproduces it - no server involved,
  works on static hosting. Payload format is
  `#s1=<base64url(deflate-raw(scene text))>` where the text is exactly what
  the download button saves (so `@cfg` presentation settings, the camera
  block, variables, and code all ride along); shift-click shares a
  settings-only `#c1=<base64url(deflate-raw("// @cfg slug = value" lines))>`
  link that applies to the receiver's current scene instead of replacing it.
  The `s0`/`c0` variants are uncompressed fallbacks for browsers without
  `CompressionStream`. On boot (postRun) the shell decodes the hash and
  routes it through `glr_web_load_scene_text` (scene) or the
  `glr_web_apply_cfg_text` export (settings; its counterpart
  `glr_web_cfg_share_text` generates the payload from the live config).
  Either kind may carry a **view tail** after the payload -
  `&cursor=<row>.<col>&varpanel=collapsed|expanded` - for state the exported
  text has no home for: the edit cursor (0-based row and input column) and
  whether the variable panel is folded to its title bar. The vocabulary is
  owned by the C side (`glr_web_view_share_text` / `glr_web_apply_view_text`
  in `glr_web_io.c`); the shell only splices the tail in and hands it back
  after the payload has landed. A settings-only link omits `cursor` - it
  applies to whatever scene the receiver has open. Unknown keys are skipped,
  a row past the document clamps to the append row.
  Pasting a share hash into an already-open tab applies it via
  `hashchange`; the share button itself uses `history.replaceState`, which
  doesn't fire that event, so it never re-applies its own link. A default
  example encodes to a ~4.8k-char URL (from ~10 KB of scene text).

## Building

See the repo root `CLAUDE.md` "Web build (Emscripten)" section:
`scripts/build-web.sh` (cold start, no emsdk in the shell) or `make build-web` /
`make run-web` (emsdk already activated).

The release web link builds with `-g0` (`DEBUG_INFO_CFLAGS`, see
`docs/ADVANCED_USAGE.md`), unlike every native build. emcc stores DWARF inside
the `.wasm` and falls back to limited binaryen optimizations while it is
there: 5.4 MB vs 1.8 MB of `index.wasm` for no measurable runtime difference,
so it is purely a fetch-and-compile cost. Pass
`make build-web DEBUG_INFO_CFLAGS=-g2` when a browser profile needs named frames.

## freeglut's own demos (`make build-freeglut-demos`)

The same stack builds freeglut's `progs/demos` as standalone wasm pages, which
is the cheapest way to reproduce a gl4es or JS-GLUT behaviour without gl-repl
in the picture. `make build-freeglut-demos` writes one page per demo into
`build/$(BUILD)-web-demos`; `make run-freeglut-demos` serves that
directory (no index - pick a demo from the listing).

Two inputs come from **outside** this tree, because
`scripts/vendor-freeglut.sh` copies a build-essential allowlist that
deliberately omits `progs/`:

- the demo sources, from `FREEGLUT_DEMOS_SRC` (default `~/src/freeglut-fork`),
- and `src/emscripten/fg_glut_shim_emscripten.c` from that same checkout,
  compiled into each page.

The shim exists because Emscripten's `library_glut.js` implements 27 GLUT
entry points and `emscripten_hide_glut.h` renames freeglut's own to `fg_glut*`,
so anything outside those 27 is simply undefined at link. It currently supplies
`glutLeaveMainLoop`, written against the JS loop's mechanics rather than
freeglut's: `glutMainLoop()` unwinds the C stack and what keeps running is a
one-shot `requestAnimationFrame` chain that each `glutPostRedisplay()` re-arms,
so leaving the loop means dropping the display and idle callbacks. That one
function is what makes `accum`, `Lorenz` and `Fractals_random` link.

Everything else - solids, teapot, stroke/bitmap fonts - still comes from the
**vendored** `libglut.a`, so keep `FREEGLUT_DEMOS_SRC` roughly in step with
the pin in `third_party/freeglut/VENDORED.txt`.

The roster is seven demos (`3dview Fractals_random Lorenz accum fonts keyboard
shapes`) and the rest of `progs/demos` is absent on purpose, not by oversight:
menus, subwindows, game mode, joystick/spaceball, colour-index mode and
`glutSwapInterval` have no JS implementation to call and freeglut's are hidden
behind the rename over a stubbed-out backend (`src/emscripten/` is windowing
stubs - the JS side owns the window). Growing the list means finishing that
backend, not adding names to `FREEGLUT_WEB_DEMOS`. Note also that linking is
not running: `glutGet` on the JS side `abort()`s the page on any enum outside
its fixed set (see above), which a demo can still hit at runtime.

## Build provenance

The built page names the commit it came from, so a deployed `.wasm` can be
identified. `scripts/web-stamp-build.sh` (run by `make build-web`) fills the
`@GLR_BUILD_*@` placeholders in this shell:

- `<meta name="gl-repl-build">` / `gl-repl-build-date` - readable with `curl`,
  no DOM needed, which is how the Pages workflow asserts it deployed the
  commit it built.
- a header pill linking to that commit on GitHub, tooltipped with the full
  SHA and commit date.

It stamps the *commit* date, not the wall clock, so two builds of one commit
stamp identically. A tree with modified tracked files gets a `-dirty` suffix
and a `+` on the pill; untracked files are ignored, since they never reach the
build. Outside a git checkout everything resolves to `unknown` and CSS hides
the pill - but an unsubstituted `@GLR_BUILD_*@` placeholder is a hard error,
never shipped as literal text.

One trap worth knowing: emcc minifies this shell into `index.html` and strips
quotes from attribute values that do not need them, and a bare placeholder
never needs them. The stamper therefore rewrites whole `name=value` pairs and
re-quotes; a plain textual substitution turns a tooltip sentence into a run of
bogus attributes.

## Hosting (GitHub Pages)

The build is published at <https://drewwoods.github.io/gl-repl/> by
`.github/workflows/deploy-pages.yml`, which runs on every push to `main`.
Pages is configured with `build_type: workflow`, so the Actions artifact *is*
the site - there is no `gh-pages` branch and nothing is uploaded from a
developer machine. `make release-web` dispatches that same workflow by hand and
follows it; `make show-web-deploys` lists recent runs. Both need `gh`.

Deploying only through CI is deliberate: the runner pins Emscripten, builds
gl4es/GLU from their recorded SHAs, and pulls the music pack from the
`assets-v1` release, so what ships never depends on the state of a local
`build/release-web`.

Two things the workflow does that are easy to get wrong by hand:

- **Music comes from `assets/favorite`, not `assets/`.** `assets/` also holds
  the tracked `sample.mp3` test fixture, which would otherwise ship as a 19th
  "track" in the player.
- **`scripts/check-web-manifest.py` gates the upload.** A `music.json` entry
  whose file did not make it into the site 404s only when a listener presses
  play, so the manifest is checked against the assembled directory first.

The page itself loads in ~2.3 MB (`index.html` + `index.js` + `index.wasm` +
the ~1 KB manifest). Tracks are *not* in the Emscripten preload package: they
sit beside the page as loose mp3s and `glr_audio.c` sets `audio.src` only when
one is played, so a track transfers on demand and Pages serves it with range
requests. Release assets cannot host them directly - they send no
`Access-Control-Allow-Origin` header and redirect to a signed URL that expires
in about an hour.

The shipping build uses `examples/catalog-emscripten.ini`. To compile a
different catalog into the web app, pass `EXAMPLES_CATALOG` to `make build-web`; an
explicit override accepts the same flat-file and free-form-tag catalog shape
as `--examples-dir`:

```bash
make build-web EXAMPLES_CATALOG=tests/scenes/general/catalog.ini
```

## Usage telemetry (off by default)

GitHub Pages keeps **no access logs**. There is no request count, no bandwidth
figure and no API: the repo's *Insights → Traffic* graph measures
`github.com/drewwoods/gl-repl` and says nothing at all about the deployed
site. So the only way to know whether the wasm build reaches a running state
for real visitors is for the page to report it.

That reporting exists, and **ships disabled**. The switch is one repo variable:

| State | How | Result |
|-------|-----|--------|
| Off (default) | `GLR_ANALYTICS_ENDPOINT` unset | The `gl-repl-analytics` meta ships empty; the shim makes **zero** network requests |
| On | Set the repo variable (Settings → Secrets and variables → Actions → *Variables*) to a collector URL | The page fires pixel beacons to that URL |

A local `make build-web`, a fork's CI, and any self-hosted copy of the artifact are
all in the "off" column - the endpoint only ever comes from the deploy
environment, and `scripts/web-stamp-build.sh` substitutes an empty value when
it is unset.

It is a *variable*, not a secret: the value ships in the page's HTML, so
nothing about it is confidential, and marking it secret would only mask it in
the CI log while serving it to every visitor.

### What it sends, and what it never sends

The transport is a bare pixel `GET` - GoatCounter's documented
no-JavaScript endpoint, and the same `p`/`t`/`r`/`e` query vocabulary any
collector of your own (a Cloudflare Worker, say) can accept. **No third-party
script is loaded**, which keeps a blocking third-party fetch off the boot path,
adds nothing to the payload budget the release build guards with `-g0`, and
leaves no room for a vendor script to grow behavior on its own.

Sent: a coarse event name, the page path, the page title, and the referrer the
browser would hand that origin anyway.

Never sent: scene text, file names, expressions, variable values, camera poses
- anything the user authored. Event names are slugified in
`src/app/glr_telemetry.c` before they can reach the wire, and
`tests/test_glr_telemetry.c` asserts that rule (including that a name can
neither inject a query parameter nor escape an HTML attribute).

The shim honours `navigator.doNotTrack`, Global Privacy Control, and a
`glr-telemetry-opt-out` key in `localStorage`. An unreadable storage
preference counts as opted **out**.

### The event catalog

| Event | Fired from | Answers |
|-------|-----------|---------|
| *(pageview)* | shell, on load | How many loads, from where |
| `boot` | shell, before the wasm is requested | Load attempts |
| `ready` | shell, `Module.postRun` | Loads that reached a running app |
| `error/exception` | shell, `window.onerror` | Loads that threw |
| `error/webgl-context-lost` | shell, `webglcontextlost` | GPU-side losses |
| `example/<name>` | `glr_ctrl_reset_example_chrome()` | Which scenes get looked at |
| `scene/new`, `scene/open`, `scene/download` | shell, topbar buttons | Whether anyone authors |
| `share/make-scene`, `share/make-cfg` | shell, share button | Whether anyone shares |
| `share/open-scene`, `share/open-cfg` | shell, `#s`/`#c` hash | Whether shared links get followed |

**`boot` minus `ready` is the number worth having.** It counts visitors for
whom this build silently does not work - no WebGL2, a stalled `.wasm`, an OOM
on a phone - and that is exactly the population which can never file a bug,
because they never got an app to file one from. Nothing else in the project
can see them.

The `example/<name>` hook hangs off
`ReplHostEffects.example_presentation_reset`, the callback every example load
already funnels through, so it costs no new call sites and cannot drift out of
step with the loader. `-1` (the documented "no example" sentinel used by
tests, bench and `repl_load_example_lines`) reports nothing.

Two limits bound a runaway page: `eventOnce` names fire at most once per load,
consecutive duplicate events collapse (holding F12 to cycle examples is one
event per *distinct* scene, not per frame), and a hard budget of 100 requests
per page caps the rest.

### Native builds have no telemetry at all

`glr_telemetry_event()` is an empty function off `__EMSCRIPTEN__` - not
disabled at runtime, not off by default. A desktop `gl-repl` contains no
beacon code and no flag that could enable one.

### Repo traffic, which is a different thing

`.github/workflows/traffic-archive.yml` snapshots the *repository* traffic API
daily onto an orphan `traffic-data` branch, merged by
`scripts/traffic-archive.py`. That exists because **GitHub discards traffic
data after 14 days** with no export - miss two weeks and it is gone. It
archives views, clones, referrers, popular paths, and release asset download
counts.

It measures github.com, not the Pages site; the two are complementary. Note
that GitHub's "uniques" de-duplicates roughly per-IP per-day, so it is a trend
line, not a headcount. Release download counts are cumulative and never
expire; they are archived anyway because a daily series of a cumulative
counter is the only way to recover the per-day rate.

**The traffic tables need a `TRAFFIC_TOKEN` secret.** GitHub refuses the
`traffic/*` endpoints to the Actions `GITHUB_TOKEN` outright - HTTP 403,
*"Resource not accessible by integration"* - regardless of the `permissions:`
block, because those endpoints accept only a user token. Add a classic PAT
with `repo` scope (or a fine-grained one with *Administration: read*)
belonging to an account with push access, as the repository secret
`TRAFFIC_TOKEN`.

Without it the workflow still runs and still archives release download
counts, but views, clones, referrers and paths are skipped - and their
14-day window keeps expiring. The job writes that state into its own run
summary rather than leaving a half-empty archive to be discovered later.

## Benchmarking the web build

`make bench-web` compiles `bench/bench_repl.c` to wasm and runs it headless
under node. It exists because wasm cost is not a fixed multiple of native
cost - measured per-op ratios ran from ~1.2x to ~2.2x across sub-benchmarks,
which is enough to reorder what looks expensive - so `make bench` alone can
point at the wrong hot spot for this target.

It measures the C pipeline only. node has no GPU and no WebGL context, so
the GL rows (`fade_batches`, `overlay_outlines`) skip themselves and nothing
here observes the gl4es -> WebGL2 -> browser-GL cost of real draw calls. A regression in the
draw path needs an in-browser harness instead; note that `scripts/web-serve.py`
sends no COOP/COEP headers, so a page it serves has `performance.now()`
clamped to 100 µs and cannot resolve sub-100 µs work. Read the header comment
in `bench/bench_repl.c` before comparing web numbers against native ones.

## Testing the web build (`make test-web`)

`make test-web` builds the ordinary test binaries with `WEB=1 USE_GL_STUBS=1`
and runs them as wasm under node, through the same `scripts/run-tests.sh`
runner and the same per-test arguments as `make test`.

The `WEB=1 USE_GL_STUBS=1` combination is the whole trick. `make test` is
already a stubs build, so the wasm twin needs no GL stack at all: no gl4es, no
`scripts/web-deps.sh`, no `third_party/web/` checkout, no browser, and none of
`packaging/web/gl4es_bootstrap.c` - whose constructor calls
`document.querySelector` and throws before `main()` outside a browser. Only
`emcc` and `node` are required. From clean it takes about 35 s.

Link differences from `BENCH_WEB_LDFLAGS` live in `WEB_TEST_LDFLAGS`:

- `-sNODERAWFS=1`. Tests `fopen()` real paths - `build/*_trace.txt` stub
  traces, `tests/testdata/` fixtures, `/tmp` workspaces - and MEMFS has none
  of them. Without it, `fopen()` fails silently and roughly 150 assertions
  fail as "expected 6, got 0" rather than as an error. It also makes the
  `system()` calls in `test_export_trace_parity` work.
- `-sEXIT_RUNTIME=1` on **every** binary. Without it `main()`'s non-zero
  return never reaches node and a failing test exits 0.

### What it does and does not cover

It covers what the native suite structurally cannot reach: the
`__EMSCRIPTEN__` branch of every `#ifdef` in the tree (`menu_bar.c`,
`edit_overlays.c`, `geometry_guides.c`, `glr_audio.c`, `glr_clipboard.c`,
`glr_web_io.c`, `memprof.c`, `help_text.c`, …), plus wasm's 32-bit pointers
and stricter alignment.

It does **not** cover gl4es -> WebGL2. This lane links the GL stubs, so no GL
call goes anywhere - the same blind spot as `bench-web`, and the reason the
recent gl4es polygon-line and vertex-label regressions would not have been
caught here. That still needs a browser lane.

For the gl4es draw path, `make run-bench-gl4es` builds browser-side coverage
oracles under `build/release-web/`, including
`gl4es-line-width-cases.html`. The cases page exercises state transitions and
compiled-list lifetimes that the ordinary wasm test lane cannot observe.

The same target also builds `gl4es-render.html` from the shared
[`bench/bench_render.c`](../../bench/bench_render.c) harness. It runs the
native-compatible fixed-function workload through gl4es and covers batched
triangles, point-size capture, wide and polygon-mode lines, attrib-stack
restoration, accumulation, perspective bitmap raster positions, and
front-face isolation after a GL_BACK color-material selection. Each case reports
draw time plus coverage and
probe metrics; the browser page publishes `window.gl4esRenderBench` and sets
`document.title` to `PASS gl4es render bench` or `FAIL gl4es render bench`.
This deliberately uses feature invariants instead of an exact screenshot, so
the result remains meaningful across WebGL drivers and antialiasing modes.

For a native baseline, run `make bench-render` (or
`make bench-render FREEGLUT_OSMESA=1` on a headless machine). The native run
prints the same metrics and timing rows. Native oracle failures are warnings
unless `--strict` is passed through `ARGS`; strict mode makes a
failed coverage/color invariant return non-zero. The browser build enables
strict mode automatically, and does not compare exact framebuffer hashes.

For in-app WebGL measurements, compare the FPS interval with the compute
profile's callback summary: the previous `Frame Time` plus the following
`Browser Wait` is one callback-start interval. The wait row includes browser
animation-frame scheduling and queued GPU back-pressure that cannot be charged
to a C section; it is especially important when the WebGL driver exposes no
timer-query extension and the GPU column reads `--`.

On fanless Apple Silicon, log the GPU operating point with the run so thermal
drift does not masquerade as a code change:

```bash
sudo powermetrics --samplers gpu_power,thermal \
  --sample-rate 1000 --sample-count 30 --show-plimits
```

Keep the reported GPU active-frequency/power samples and thermal-pressure
state beside the benchmark, and interleave before/after runs after the same
cool-down. The available fields vary by macOS and SoC; actual die temperature
is not guaranteed. `pmset -g therm` can confirm recorded pressure warnings
without a sampling trace, but neither it nor the AGX `ioreg` utilization
counter substitutes for average GPU frequency. `powermetrics` requires root.

### Real-GL oracles against gl4es (`make test-web-gl`)

`make test-gl` holds the tests that need a real GL context: an oracle that
checks `attrib_bits.c` against what `glPushAttrib` actually saves, a
differential check of the state inspector against `glGet*`, and three more.
Natively they ask the desktop driver. `make test-web-gl` links the same test
objects (their link inputs are the shared `GL_TEST_DEPS_*` in the Makefile)
against gl4es as wasm pages under `build/release-web/gl-tests/`, and
[`scripts/run-web-tests.mjs`](../../scripts/run-web-tests.mjs) runs them in
headless Chrome on SwiftShader, so the answer is gl4es's on every machine.
Needs emcc, node >= 22 and Chrome (`$CHROME` overrides the lookup).

Those oracles were written against desktop drivers, and gl4es does not
implement everything they check. [`gl4es-known-gaps.txt`](gl4es-known-gaps.txt)
lists what is missing, grouped by feature with a note on the fix, and is the
runner's allow list: a listed failure reports as KNOWN and passes, an unlisted
one fails the target, and an entry that stops failing is reported for
deletion - so the file stays the current to-do list for gl4es work rather than
a pile of suppressions.

`GL4ES_DIR=<tree>` links another gl4es build and `GL_TESTS_WEB_BINDIR=<dir>`
keeps its pages apart; `GL_TESTS_WEB_JSON=<file>` writes per-page results.
That is the A/B: the same oracles against two gl4es revisions, compared
failure by failure. It relies on both trees having identical `include/`,
because the app objects are compiled once.

### A/B of two gl4es builds (`make test-web-gl4es-ab`)

[`scripts/gl4es-ab.sh`](../../scripts/gl4es-ab.sh) runs gl-repl's web build
against two gl4es trees and compares them. **A** is the gl4es a gl-repl
revision ships: its `GL4ES_SHA` plus its patches, built into
`build/gl4es-ab/gl4es-A` (default `HEAD`). **B** is any built gl4es tree:
by default the managed `third_party/web/gl4es`, or a PR branch checkout in a
gl4es fork - which is how an upstream PR gets exercised in gl-repl before it
is opened (`make test-web-gl4es-ab ARGS='--b <tree>'`). Three lanes:

| Lane | What runs | What counts |
|---|---|---|
| `oracles` | `make test-web-gl` against each tree | A failure only B has is a regression (non-zero exit). One only A has is a gap B closed: delete it from `gl4es-known-gaps.txt`. |
| `render` | [`bench/bench_render.c`](../../bench/bench_render.c)'s fixed workloads, 7 alternating runs, a fresh Chrome each | Per-case median ms/frame; a delta counts past twice the run-to-run noise (median absolute deviation) and 3%. Pixel oracles per case. |
| `catalog` | every web example at frame 300: `GLR_TIME=2.5`, `GLR_CFG=auto_time=0`, `GLR_TICK_PER_FRAME=1`, `GLR_FREEZE_AFTER_FRAMES=300` | Exact pixel diff (ImageMagick). A build diffed against itself is 0 px, so any diff is the gl4es change - which a fix *should* produce; the report shows A, B and the diff to judge. |

Everything lands in `build/gl4es-ab/` with `index.html` linking the lane
reports; `--lanes`, `--examples 1,5,9` and `--runs` narrow a run.

Three measurement traps it is built around. The catalog captures at a frame
count, not "once the picture stops changing": a paused `t` is not a still
frame, because many scenes carry state from frame to frame and eased cameras
take a few hundred frames to land, so 12 of 43 examples never settled - frame
300 under `GLR_TICK_PER_FRAME` is identical run to run. The catalog does no
timing: a paused scene is where gl-repl's frame pacer idles, so a frame rate
there measures the pacer. And the render lane runs each case in a new browser,
because successive tabs in one Chrome got steadily slower (the fifth run was
up to 10x the first). Some cases also run at one of two speeds per browser
process (attrib-stack, about 0.1 or 0.6 ms); a side whose runs spread past 3x
is reported unstable rather than judged. All times are SwiftShader's:
comparable between A and B, not a prediction for any GPU.

### Web-aware tests, and the exclusion list

74 of the 76 binaries run under node. Where a test asserted behavior the web
build deliberately does not have, the fix is a `__EMSCRIPTEN__` arm around the
affected assertions rather than dropping the binary - `test_ui`,
`test_ui_scene_tabs`, `test_glr_ctrl` (the File menu `menu_visible()` hides)
and `test_repl_core_extra` (a `dup2`'d stdin pipe, which does not reach wasm's
stdio) each carry one. Better still, assert the web form where one exists;
reach for a skip only when the web build genuinely does nothing.

Two binaries remain in `WEB_TEST_EXCLUDE`; see the Makefile for the
per-binary reason. Neither is a wasm defect:

- `test_audio` - the whole binary is the native miniaudio device backend, down
  to the hitch-threshold accessor that returns `0.0` on web. Guarding it out
  assertion-by-assertion leaves an empty binary.
- `test_ui_menu_bar` - 25 assertions across ~8 sites drive the hidden File
  menu; guarding each would gut the binary's File-menu coverage for no web
  gain. A browser lane should cover the shell's replacement chrome instead.

`test_edit_overlays` and `test_render3d_guides` used to carry marker-form
forks (an Emscripten octahedron and a `glutSolidSphere` pair standing in for
GL_POINTS). Both markers are plain attenuated `GL_POINTS` on every target now
that `gl4es-point-smooth.patch` makes gl4es honour `GL_POINT_SMOOTH`, so the
world-coordinate trace assertions hold under wasm and the exclusion is gone.

Re-check the list whenever an `__EMSCRIPTEN__` branch is added or removed.

## Headless verification

The 40MB+ `.wasm`/`.data` payload makes `--screenshot`-style headless capture
unreliable (it stalls waiting for the full download). Drive the page instead
with a small Chrome DevTools Protocol script over a native WebSocket that
waits for `#overlay.hidden` before capturing - see the `shot.js` pattern from
the 2026-07-07 session (not checked in; a throwaway script, not a build
artifact).
