# `glprobe` — GL_FEEDBACK geometry probe for standalone samples

Debugging for *"I drew something and it isn't there."*

`glprobe` runs a draw callback through `glRenderMode(GL_FEEDBACK)`, which
returns the post-transform vertex stream **without rasterizing anything**, and
reports what the pipeline actually received. No pixels, no screenshot squinting,
no bisecting the source by commenting things out.

It is not part of `gl-repl` — it is a two-file drop-in
(`glprobe.c` + the project's pure PLY writer `src/support/mesh_ply.c`) for the
loose fixed-function samples in this tree.

## The one idea

Every "why can't I see it?" is really two questions, and the tool answers them
separately:

| Capture | Transform / state | Answers |
|---|---|---|
| `glprobe_geometry()` | identity modelview + containing ortho, lighting **off** | Does the mesh exist? Where is it? Is it degenerate? |
| `glprobe_shading()` | the caller's **live** matrices, lights and materials | Is it lit? Is it on screen? Is it inside the depth range? |

Feedback colors are *post-lighting*, which is the whole trick: a mesh that
comes back with 888 healthy triangles in geometry mode and luminance `0.02` in
shading mode is a **lighting** bug, and the tool says so rather than leaving you
to infer it from a dark screenshot.

`glprobe_diagnose()` runs both over the same callback and prints a verdict.

There are two front-ends. The **in-process API** below needs three lines added
to the sample and gives the full picture; the [**preload
library**](#without-touching-the-source-the-preload-library) needs no source
change at all and gives most of it.

## Using it (in-process)

```c
#include "glprobe_glut.h"   /* GL + GLU + GLUT, headless-capable (see below) */
#include "glprobe.h"

/* glprobe passes a void* through; scene draw functions usually take none. */
static void probe_torch(void *u) { (void)u; drawTorch(); }

/* Call from inside display(), AFTER the camera and lights are loaded, so the
 * shading capture describes the frame on screen. */
GlProbeOptions o;
memset(&o, 0, sizeof o);
o.dump_primitives = 8;          /* optional: print the first 8 primitives */
glprobe_diagnose(probe_torch, NULL, "drawTorch", &o, "torch.ply", stderr);
```

Build it:

```bash
make build-glprobe SAMPLE=flame-torch.c                     # native window
make build-glprobe SAMPLE=flame-torch.c FREEGLUT_OSMESA=1   # headless
```

The binary lands at `build/glprobe/<basename>` (`build/glprobe-osmesa/` for the headless build — the two must not share a path, since a native sample with an OSMesa preload library injected into it simply hangs). The headless form needs no
window at all, so it composes with the freeglut capture hooks:

```bash
cd /tmp && GLPROBE=1 FREEGLUT_CAPTURE_FRAMES=1 \
    ~/…/build/glprobe/flame-torch          # report on stderr + a PPM frame
```

### `glprobe_glut.h` and the headless include shim

A sample written with the usual `#ifdef __APPLE__ / <GLUT/glut.h>` block cannot
build against the vendored OSMesa freeglut on its own — on macOS that block
always picks the Apple framework, which has no headless backend.

New samples can just `#include "glprobe_glut.h"` and get the right GL/GLU/GLUT
for every build. It is deliberately *not* `include/gl_includes.h`: that one is
the app's shim (forces freeglut on macOS, pulls in glext for the GPU profiler,
defines `M_PI`), and samples here should need nothing but a C compiler and a GL.

Existing samples need no edit. The headless target puts
[`compat/`](compat/GLUT/glut.h) ahead of the macOS SDK on the include path, so
the sample's own `<GLUT/glut.h>` resolves to a one-line header that pulls in
`glprobe_glut.h` instead. That is what lets the preload library — whose whole
premise is not touching the file — work headlessly. A native build never sets
it, because on a machine with a window server the real framework is the right
GLUT.

## Without touching the source: the preload library

Everything above needs three lines added to the sample. The same probe also
ships as an injectable library that needs **none**:

```bash
make build-glprobe-preload                    # native
make build-glprobe-preload FREEGLUT_OSMESA=1  # headless

# macOS
DYLD_INSERT_LIBRARIES=build/glprobe/libglprobe_preload.dylib GLPROBE=1 ./sample
# Linux
LD_PRELOAD=build/glprobe/libglprobe_preload.so GLPROBE=1 ./sample

# The sample and the library must be built for the SAME backend.
```

It gets its frame hook by interposing `glutDisplayFunc()`: it keeps the app's
callback and installs its own, which on the armed frame runs the app's display
function two extra times inside `glRenderMode(GL_FEEDBACK)` before running it
for real. `glutSwapBuffers()` is interposed too and swallowed during those
passes, so the extra runs never reach the screen.

| Env var | Meaning |
|---|---|
| `GLPROBE=1` | arm the probe (otherwise the library is inert) |
| `GLPROBE_FRAME=n` | probe frame *n* instead of the first |
| `GLPROBE_EXTRACT=path` | write the geometry out — see [Extraction](#extraction-getting-the-geometry-out) |

### The two passes

Same idea as the in-process lenses, but chosen for what an outsider can
actually change about a frame it does not understand:

- **as-drawn** — nothing touched. Exactly the frame on screen.
- **neutral** — culling, clip planes, scissor, polygon mode and lighting forced
  off for the whole pass, with the app's own `glEnable` calls for those
  swallowed while it runs.

More primitives in *neutral* than in *as-drawn* means state is eating geometry
(winding, `GL_CULL_FACE`, a clip plane). The same primitives but black in
*as-drawn* means lighting is.

### Batches, without knowing the source

There are no function boundaries out here, so the library injects a
`glPassThrough` marker whenever the app changes **material diffuse**, **bound
texture**, or `GL_LIGHTING`/`GL_BLEND`, and the analyzer splits the stream
there. That segments a whole frame into per-object batches with zero knowledge
of the program:

```
   after diffuse (0.10, 0.10, 0.12)          52 tris  lum max 0.0427  !! all dark
   after diffuse (0.40, 0.22, 0.08)         312 tris  lum max 0.0228  !! all dark
   after diffuse (0.12, 0.06, 0.02)         576 tris  lum max 0.0059  !! all dark
   after glBindTexture(1)                  1000 tris  lum max 0.9803
   after glBindTexture(2)                   240 tris  lum max 0.8622
```

`glColor` is deliberately *not* a boundary: it changes per particle in any
particle system, which would shred the report into hundreds of one-quad rows.

Marker capacity is 4096, sized for the pathological case rather than the
typical one. A checkerboard ground that changes material **per tile** burns a
hundred markers before reaching the scene's actual objects — `tourist.c` does
exactly that, and at the original 48 the entire figure inherited the last
ground tile's colour, losing every material on it silently. Running out is now
reported rather than ignored. The diagnostic report prints the first 32 batches
and summarizes the rest; extraction keeps them all.

The lighting verdict is then decided **per batch**, not per frame — one bright
additive particle system drags a frame's dark-vertex count below 100% and would
otherwise hide a completely black object sitting next to it.

Both passes must emit the *identical* marker sequence or the comparison gives
up, which is why the marking in `glEnable`/`glDisable` happens before the
neutral pass's suppression check rather than after it.

### Limitations

- **Interposition needs a dynamic GLUT.** A sample statically linked against
  the vendored freeglut archive has no `glutDisplayFunc` symbol left to
  interpose. The default macOS link (Apple GLUT framework) and Linux `-lglut`
  are both fine; `FREEGLUT_OSMESA=1` builds and links a *shared* freeglut
  (`third_party/freeglut/build-osmesa-shared/`, gitignored) precisely so the
  headless combination works.
- **No geometry lens.** Camera-independent model-space coordinates would
  require overriding the modelview, and the app's display callback calls
  `glLoadIdentity()` and installs its own camera — the very thing that would
  have to be suppressed. Diagnostic coordinates are unprojected through the
  live matrices instead. (Extraction recovers world space a different way, by
  inverting the captured view matrix — but it gives up the *as-drawn*
  comparison to do so.)
- **No PLY from the diagnostic passes.** They run under the app's own
  perspective, whose inverse the writer cannot apply. `GLPROBE_EXTRACT` installs
  the ortho the writer needs; use that.
- **No per-function attribution.** State changes are the only boundaries
  available; batches approximate objects, they do not name them — and where an
  app changes material per *tile* rather than per object (a checkerboard
  ground), the segmentation degrades into dozens of tiny batches.

## Extraction: getting the geometry out

The probe modes above answer questions about a frame. Extraction takes the mesh
instead — from an arbitrary binary, with no source access. One command:

```bash
make run-extract SAMPLE=tourist.c     # → ./tourist.ply and ./tourist.glr
```

That builds the sample and the probe library headless, runs a single frame with
no window, and writes both files from **one** capture — so they describe the
same frame, which running the app twice would not for anything animated.
Optional `BATCH=n`, `MAX_TRIS=n`, `FRAME=n`.

By hand, against your own binary:

```bash
GLPROBE_EXTRACT=scene.ply  DYLD_INSERT_LIBRARIES=… ./sample   # mesh
GLPROBE_EXTRACT=scene.glr  DYLD_INSERT_LIBRARIES=… ./sample   # gl-repl snippet
GLPROBE_EXTRACT=scene      DYLD_INSERT_LIBRARIES=… ./sample   # both
```

| Env var | Meaning |
|---|---|
| `GLPROBE_EXTRACT=path` | `.ply` → mesh, `.glr` → snippet, **no extension → both** |
| `GLPROBE_BATCH=n` | only the Nth batch (see [batches](#batches-without-knowing-the-source)) |
| `GLPROBE_MAX_TRIS=n` | stop after n triangles (loose geometry only) |
| `GLPROBE_SHAPES=0` | tessellate GLUT solids instead of emitting the calls |

Extraction does not reuse the diagnostic passes, because what is right for a
report is wrong for an extractor. **The projection is replaced with a
containing ortho**: feedback clips to the view volume, so a capture under the
app's own perspective silently drops everything off-screen or past the far
plane. Overriding works because apps set their projection in `reshape()`, not
per frame.

The cube is then refitted and captured a second time — window coordinates are
floats, so a 3-unit scene inside the 1000-unit first-pass cube throws away most
of the mantissa. The refit is measured in **eye** space, because that is the
space the capture happens in; sizing the cube to the world extent drops a scene
the camera has pushed out to z = −14.

### Eye space → world space

The modelview is deliberately left alone, so the app applies its own camera
however it likes. What comes back is therefore eye space, and the buffer is
multiplied through by the inverse of the view matrix before anything reads it.

That inverse is what makes extraction general. Neutralizing `gluLookAt` — the
obvious approach — only ever covered one camera style: a program that builds
its view from raw `glTranslatef`/`glRotatef` sails straight past it, and its
geometry comes out in eye space *and* gets the camera applied a second time
from the emitted `// camera` block. Reading the matrix covers both.

The rewrite is applied to the **feedback buffer**, not to the emitted vertices,
so `mesh_ply.c` (which has no idea a camera exists) works unchanged and the two
output formats cannot disagree about where the geometry is.

### Materials and colour

Feedback carries a colour per vertex, but for **lit** geometry that colour is
meaningless: the extract pass turns lighting off so positions are not
distorted, and a lit object never calls `glColor`, so the stream comes back
holding whatever `glColor` happened to be current. Left alone, an entire
extraction is one flat `glColor3f(1, 1, 1)`.

So the extractor shadows the app's lighting and material state
(`glMaterialfv`/`glMaterialf`, `GL_LIGHTING`, `GL_COLOR_MATERIAL`), snapshots
it at every batch boundary, and re-emits it per batch:

```
glEnable(GL_LIGHTING);
glEnable(GL_COLOR_MATERIAL);
glColorMaterial(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE);
glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, (GLfloat[]){0.15, 0.15, 0.15, 1.0});
glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, 20.0);
glColor3f(0.3200, 0.5500, 0.2500);
glBegin(GL_TRIANGLES);
```

Diffuse goes out as `glColor3f` under `GL_COLOR_MATERIAL` rather than as
`glMaterialfv(GL_DIFFUSE)`. Both parse, but colour-material is the idiom
gl-repl's own scenes use and the one its default light rig is tuned against —
and it is one command instead of two.

Unlit batches keep their per-vertex colours instead, which is what makes a
blended particle system come across intact. Only what *changed* between batches
is written, so a checkerboard alternating two materials across dozens of
batches costs a handful of commands.

`glMaterialfv` cannot appear between `glBegin` and `glEnd`, so a material switch
closes the primitive block and opens a new one.

### GLUT solids come out as GLUT solids

`glutSolidCube` and friends are intercepted directly and written as the call
the app made, wrapped in their own transform, instead of the triangles they
tessellate into:

```
glPushMatrix();
glMultMatrixf((GLfloat[]){0.7600, 0, 0, 0, 0, 0.1000, 0, 0, 0, 0, 0.7600, 0, -4.8000, -0.4500, -4.8000, 1});
glutSolidCube(1.0000);
glPopMatrix();
```

gl-repl has all five solids as first-class commands, so this is both far more
compact and far more *useful* — the shape stays a shape in the editor instead
of arriving as triangle soup. `tourist.c`, which builds its entire character
out of scaled cubes, goes from **9631 source commands to 1241**: 248 solids
standing in for all 2976 triangles. It also stops auto-normals expanding the
document, since the solids bring their own.

The transform is the solid's world matrix — the modelview at the call is
`V · M`, and the same inverse view that straightens the vertex stream turns it
back into `M`.

Each solid is bracketed by markers so its tessellation occupies exactly one
batch, which is what lets the snippet emitter drop those triangles. **PLY is
unaffected** and still gets the full tessellation — there is no
`glutSolidCube` in a mesh file.

`GLPROBE_SHAPES=0` turns this off and tessellates everything, which is what you
want if the goal is a mesh rather than an editable scene. Note that
`GLPROBE_MAX_TRIS` does not bound solids, only loose geometry.

### The camera comes too

An extracted scene that opens at gl-repl's default pose looks like the import
failed. So the extractor snapshots the app's **view matrix** — at the first
`glBegin` or `glPushMatrix` of a probe pass, whichever comes first — and
decomposes it into gl-repl's `// camera` block:

```
// camera
glTranslatef(0.0f, 0.0f, -8.0000f);
glRotatef(15.0000f, 1.0f, 0.0f, 0.0f);
glRotatef(-30.0000f, 0.0f, 1.0f, 0.0f);
glTranslatef(0.1941f, -1.4489f, 0.3362f);
```

Deliberately *not* snooped from `gluLookAt`: plenty of programs build the view
from raw `glTranslatef`/`glRotatef` and never call it — `tourist.c` does
exactly that. Reading the resulting matrix covers both, and the same matrix is
what converts the capture back to world space above. The translation split is underdetermined (three equations,
a distance plus a three-vector target), and is fixed by taking the distance
from the view-z offset and letting the target absorb the rest — which preserves
an app's off-center framing instead of silently recentering the scene.

`glClearColor` is snooped too, so the extracted scene keeps its background.

### Budget

gl-repl's editor buffer is a fixed `MAX_EDITOR_COMMANDS` (1024) array, so the
emitted command count is a hard ceiling, not a soft one. The extractor prints
it and warns when it is exceeded. Two levers bring it down: `GLPROBE_BATCH`
(one object) and `GLPROBE_MAX_TRIS`.

What keeps the count low is what is *not* emitted. No `glNormal3f` — feedback
carries no normals, and a `@cfg auto_normals = 1` header has gl-repl derive
them per facet. `glColor3f` only when the color actually changes.

Roughly, commands ≈ 3 × triangles. But **auto-normals are not free**: gl-repl
materializes the derived normals as real document rows once the scene runs, so
the live count lands above what was written. Measured on a 312-triangle
extraction: 941 commands in the file, 1022 in the editor. Budget for about 10%
more than the extractor reports, which puts the practical ceiling near 300
triangles per import.

## Reading the report

```
== glprobe: drawTorch ==
   mode: geometry (known ortho, lighting off)
   prims: 888 polygons (888 tris), 0 lines, 0 points; 2664 verts
   bbox:  x [-0.1600,  0.1600]  y [ 0.0000,  1.4250]  z [-0.1600,  0.1600]
   size:   0.3200 x  1.4250 x  0.3200
   color: luminance min 1.0000  mean 1.0000  max 1.0000; alpha [1.000, 1.000]
!! 24 of 888 polygons are degenerate (zero area) -- duplicated corners or a collapsed ring.
   wrote: torch.ply
```

Every line that indicates a problem is prefixed `!!`, so a long log greps
cleanly. What each signal usually means:

| Signal | Usual cause |
|---|---|
| `NOTHING CAPTURED` | early return, zero loop bound, `glBegin/glEnd` never reached, or geometry outside the capture cube |
| bbox is wrong / tiny / huge | the geometry function itself, not the camera — geometry mode has no camera |
| `degenerate` polygons | duplicated corners, or a ring that collapses to a point (a sphere's polar stack does this legitimately) |
| `NaN/Inf` vertices | divide-by-zero or an uninitialized value reaching `glVertex`/`glColor` |
| `OUTSIDE the viewport` (shading) | camera problem, not a mesh problem |
| `outside the depth range` (shading) | near/far planes are eating the geometry |
| `EVERY vertex is darker than 0.05` (shading) | lighting: check the `N·L` sign, `GL_LIGHTING`/`GL_LIGHTn`, a non-zero material diffuse, and that the light position is set *after* the camera matrix |
| alpha 0 everywhere | fully transparent under a blended draw |

Geometry-mode coordinates are in the callback's **own emitted space** (model
space plus whatever transforms it applies itself). Shading-mode coordinates are
unprojected back through the live matrices, so they read in whatever space was
current at probe entry — world space when probed after the camera is loaded.

## PLY dumps

Passing a path to `glprobe_geometry()` / `glprobe_diagnose()` also writes the
capture as an ASCII PLY (welded, smooth-normalled, with triangle proxies for
points and lines so mesh-only viewers show them). Open it in Blender, Quick Look
or MeshLab to inspect a mesh interactively.

PLY output is **geometry-mode only** — it depends on the known ortho inverse
that shading mode deliberately does not install.

## Implementation notes

- Both captures bracket the callback in `glPushAttrib(GL_ALL_ATTRIB_BITS)` plus
  a projection/modelview push/pop, and feedback generates no fragments, so
  probing from inside `display()` leaves the visible frame untouched.
- Geometry mode captures **twice**: once inside a 1000-unit cube to find the
  extent, then again inside a cube sized to the mesh. Window coordinates are
  floats, so capturing a 0.16-unit torch inside a 1000-unit cube quantizes away
  most of the precision a report printed to four decimals implies.
- The feedback buffer starts at 1M floats and doubles on overflow up to 64M. A
  capture that still overflows is reported with `overflow = 1` and truncated
  counts rather than failing outright — a lower bound still answers "did
  anything come out?".
- `GL_3D_COLOR` (7 floats/vertex) is used, not the app's
  `GL_3D_COLOR_TEXTURE`: `glr_mesh_export.c` encodes authored normals into the
  texcoord channel because the REPL knows them, whereas an arbitrary sample does
  not cooperate, so `mesh_ply.c` synthesizes face normals instead.

## Related

- `src/app/glr_mesh_export.c` — the app's own feedback→PLY path (REPL-coupled).
- `src/support/mesh_ply.h` — the pure writer both share.
