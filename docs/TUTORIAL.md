# Tutorial

Worked explanations of OpenGL techniques you can build with the commands
gl-repl supports, and of the parts of its expression language that need more
than a reference entry.

This page is for reading. To learn by typing instead, open the
[**Tutorials** menu](USER_GUIDE.md#tutorials) in the app: *Clip Planes*,
*Blending & Transparency*, *Expressions & Motion* and the other built-in
lessons walk through one idea at a time.

The techniques themselves are ordinary fixed-function OpenGL. The user guide's
[Supported GL commands](USER_GUIDE.md#supported-gl-commands) list is the
authority on exact arguments and on the few places gl-repl's spelling differs.

---

## Contents

- [Scoping state with glPushAttrib](#scoping-state-with-glpushattrib)
- [Clip planes](#clip-planes)
- [Clearing mid-scene](#clearing-mid-scene)
- [Stencil masks](#stencil-masks)
- [Wireframe & decals - glPolygonMode, glPolygonOffset](#wireframe--decals---glpolygonmode-glpolygonoffset)
- [Planar shadows](#planar-shadows)
- [Math expressions](#math-expressions)
- [Waves and easing](#waves-and-easing)
- [Where expressions differ from C](#where-expressions-differ-from-c)
- [Working without state](#working-without-state)

---

## Scoping state with glPushAttrib

`glPushAttrib(mask)` saves a group of GL state; the matching `glPopAttrib()`
puts it back. Use them to make a local change without it leaking into the
rest of the scene:

```c
glColor3f(0.2, 0.6, 1);
glPushAttrib(GL_CURRENT_BIT | GL_LINE_BIT);
  glColor3f(1, 0.3, 0.3);   // red, and...
  glLineWidth(4);           // ...thick lines, but only until the pop
  glBegin(GL_LINES);
    glVertex3f(-1, 0, 0);
    glVertex3f(1, 0, 0);
  glEnd();
glPopAttrib();              // color and line width snap back to blue / 1
```

`mask` names which *groups* of state to save, one or more of `GL_CURRENT_BIT`
(color, normal, raster position, edge flag), `GL_POINT_BIT`, `GL_LINE_BIT`,
`GL_POLYGON_BIT` (cull + winding + polygon mode/offset), `GL_LIGHTING_BIT`
(materials, shade model, lights), `GL_FOG_BIT` (fog mode / density / start /
end / color), `GL_DEPTH_BUFFER_BIT`, `GL_STENCIL_BUFFER_BIT` (stencil
func/ref/mask, the three `glStencilOp` slots, the write mask and the clear
value), `GL_TRANSFORM_BIT` (clip planes), `GL_ENABLE_BIT` (every
`glEnable`/`glDisable` toggle), and `GL_COLOR_BUFFER_BIT` (blend, clear color,
color mask). The `GL_FOG` and `GL_STENCIL_TEST` enable flags are saved by both
their group bit and `GL_ENABLE_BIT`, matching real GL. `GL_ALL_ATTRIB_BITS` is
a compact alias for the union of every group the REPL can currently change.

The editor draws the scope for you while the cursor sits on either half of the
pair - see [Attribute scope](USER_GUIDE.md#attribute-scope).

## Clip planes

```c
glClipPlane(GL_CLIP_PLANE0, (GLdouble[]){0.2, 1, 0.3, 0.4});
glEnable(GL_CLIP_PLANE0);
```

`glClipPlane` sets the plane equation `a*x + b*y + c*z + d >= 0` - GL keeps
the half-space the inequality selects and clips everything on the other
side. Six planes are available (`GL_CLIP_PLANE0..5`); each does nothing
until its cap is enabled. The equation is interpreted in the coordinate
frame active at the call, so transforms before the line position the plane
just like they position geometry.

Coefficients are full expressions, so a plane can animate - a `d` driven by
`t` sweeps a live cross-section through the scene:

![An animated clip plane sweeping a torus](images/clip-plane-sweep.png)

A plane equation is hard to picture from four numbers, so the cursor draws
it for you - see [the clip-plane guide](USER_GUIDE.md#the-clip-plane-guide).

The *Clip planes carve solids (glClipPlane)* example walks the three core
moves - one plane (a sphere becomes a dome), two planes meeting at an angle
(a 120° wedge), and an animated `d` (a cutaway sweeping through a torus).

## Clearing mid-scene

```c
glClear(GL_DEPTH_BUFFER_BIT);
glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
glClear(GL_STENCIL_BUFFER_BIT);
```

The REPL does not clear the scene rectangle on your program's behalf. Like the
exported C, a scene's own `glClear` is its frame setup; use another one in the
middle of a scene when a later pass needs a fresh buffer.

The useful one is `GL_DEPTH_BUFFER_BIT`. It throws away the depth of
everything drawn so far, so geometry below the line draws over what came
before it no matter how far away it is - the classic way to sit a HUD, a
gizmo, or an inset object on top of a scene without moving it:

```c
glutSolidTeapot(0.6);
glClear(GL_DEPTH_BUFFER_BIT);   // everything below wins the depth test
glColor3f(0.98, 0.45, 0.4);
glutSolidCube(0.3);             // ...so the cube is never hidden by the teapot
```

`GL_COLOR_BUFFER_BIT` repaints the scene with the current
[`glClearColor`](https://docs.gl/gl2/glClearColor), erasing geometry drawn
above the line. It is confined to the 3D viewport, so it cannot touch the
code panel or the menu bar - the rest of the window keeps the background the
frame started with.

The accumulation bit is not offered, because clearing it would fight the accum
effects under [Rendering quality](USER_GUIDE.md#rendering-quality).

## Stencil masks

Stencil commands let a first pass write a byte-sized mask and later geometry
draw only where that mask passes. Start a frame with
`glClear(GL_STENCIL_BUFFER_BIT)`, which writes 0 unless `glClearStencil(value)`
has set a different value (0..255).

`glStencilFunc(func, ref, mask)` compares the incoming reference with the
stored value while `GL_STENCIL_TEST` is enabled. `glStencilOp` chooses the
actions for stencil failure, depth failure, and a full pass; `glStencilMask`
limits which stencil bits can be written. Use `glStencilMask(0)` to protect a
completed mask while later geometry tests it.

This draws a teapot only where a sphere would have been:

```c
glClear(GL_STENCIL_BUFFER_BIT);
glEnable(GL_STENCIL_TEST);

// Pass 1: write 1 wherever the sphere covers, but draw nothing visible.
glStencilFunc(GL_ALWAYS, 1, 255);
glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
glDepthMask(GL_FALSE);
glutSolidSphere(1, 32, 24);
glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
glDepthMask(GL_TRUE);

// Pass 2: draw where the mask holds 1, and leave the mask alone.
glStencilFunc(GL_EQUAL, 1, 255);
glStencilMask(0);
glutSolidTeapot(1);             // spout and handle are cut off at the circle
glDisable(GL_STENCIL_TEST);
```

All of it - comparison, ops, write mask and clear value - is scoped by
`GL_STENCIL_BUFFER_BIT` on the attribute stack, so a masked pass can be
wrapped in `glPushAttrib(GL_STENCIL_BUFFER_BIT)` / `glPopAttrib()` and leave
nothing behind. The `GL_STENCIL_TEST` enable flag rides that bit *and*
`GL_ENABLE_BIT`, the same dual membership real GL gives it.

The grid, axes, backdrop and light indicators are drawn with the stencil test
suspended, so a mask never clips the host's own chrome. Vertex outlines and
points *do* follow it - they report what your geometry did, and an outline
around masked-away geometry would be a lie - but they never write stencil, so
turning them on cannot disturb a mask a later pass depends on.

A mask is invisible in the rendered frame, so there is a viewer for it:
[Stencil view](USER_GUIDE.md#stencil-view).

## Wireframe & decals - glPolygonMode, glPolygonOffset

`glPolygonMode(face, mode)` picks how polygons rasterize: `GL_FILL` (the
default), `GL_LINE` for edges only, or `GL_POINT` for their corners. It is a
wireframe of the geometry you already submitted - no second set of line
primitives to build, and `face` (`GL_FRONT`, `GL_BACK`, `GL_FRONT_AND_BACK`)
can give the two sides different treatments:

```c
glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
glutSolidSphere(1, 24, 16);       // the same sphere, as wireframe
glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
```

`glPolygonOffset(factor, units)` exists for the pass you draw *on top of*
another. Two coplanar surfaces have mathematically equal depth, so the depth
test can't order them and the result speckles - the artifact known as
z-fighting. The offset shifts polygon depths a hair before the test, and
negative values pull toward the viewer:

```c
glEnable(GL_POLYGON_OFFSET_FILL);
glPolygonOffset(-1, -1);          // pull the decal in front of the wall
glColor3f(1, 0.4, 0.2);
glBegin(GL_QUADS);                // the decal, drawn on the wall's plane
  glVertex3f(-0.5, -0.5, 0);
  glVertex3f(0.5, -0.5, 0);
  glVertex3f(0.5, 0.5, 0);
  glVertex3f(-0.5, 0.5, 0);
glEnd();
glDisable(GL_POLYGON_OFFSET_FILL);
```

`factor` scales with the polygon's depth slope (how steeply it recedes) and
`units` is a fixed multiple of the smallest resolvable depth difference;
`(-1, -1)` is the conventional starting pair for both. **The offset only
applies while the matching capability is enabled** - `GL_POLYGON_OFFSET_FILL`
for filled polygons, `GL_POLYGON_OFFSET_LINE` and `GL_POLYGON_OFFSET_POINT`
for the other two `glPolygonMode` modes. Setting an offset without enabling
one of those does nothing at all, which is the usual reason a decal still
flickers.

The two commands are made for each other: a wireframe drawn over its own solid
is the same z-fight, so `glPolygonMode(GL_FRONT_AND_BACK, GL_LINE)` plus
`glEnable(GL_POLYGON_OFFSET_LINE)` is how an outlined-solid pass stays clean.

## Planar shadows

The classic use of `glMultMatrixf` is the planar shadow projection - the
matrix that squashes geometry onto a plane as seen from a light, so drawing
the shape a second time through it draws its shadow. The *Planar shadows
(glMultMatrixf)* example is this, animated:

```c
float lx, ly, lz;         // light position, over a floor at y = 0
lx = 2*cos(t);
ly = 4;
lz = 2*sin(t);
glPushMatrix();
glMultMatrixf((GLfloat[]){ly, 0, 0, 0, -lx, 0, -lz, -1, 0, 0, ly, 0, 0, 0, 0, ly});
glColor3f(0.1, 0.1, 0.12);   // draw the geometry again, flattened and dark
glutSolidTeapot(1);
glPopMatrix();
```

The shadow lands exactly on the floor, so the two z-fight. The example draws
the floor first, then disables the depth test and masks depth writes for the
shadow pass, and finally draws the lit object over both.

The layout is OpenGL's **column-major** order: the first four values are the
first column, and cells 12, 13, 14 hold the translation. Signatures and the
scratch-array form live under [Arbitrary
matrices](USER_GUIDE.md#arbitrary-matrices).

## Math expressions

Every numeric argument is a full expression, evaluated when the line runs:

- **Operators:** `+ - * / %` and parentheses; comparisons
  `> < >= <= == !=`; logical `&& || !`.
- **Functions:** `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2(y, x)`,
  `sqrt`, `abs`, `pow`, `log` (base 10), `ln` (base e), `min`, `max`,
  `clamp(x, lo, hi)`, `lerp(a, b, s)`, `smoothstep(e0, e1, x)`, `sign`,
  `floor`, `ceil`, `round`, `fmod`, `rem`, `rand(seed[, iter])`,
  `rand2(seed[, iter])`. `fmod` is the C `fmodf` (result takes the sign of the
  dividend); `rem` is the IEEE remainder via `remainderf` (rounds the quotient
  to nearest, so the result can differ in sign).
- **Constants:** `PI`, `TAU`, `e`, and `NAN` / `INFINITY` for the cases under
  [NaN and infinity](#nan-and-infinity).

`rand` returns a deterministic value in `[0, 1]` for a given (seed, iter)
pair; `rand2` is the same hash mapped to `[-1, 1]` - useful for centered
jitter. Determinism means particle systems look the same every frame and
every run - it is the stateless substitute for storing random values, a
pattern covered in [Working without state](#working-without-state).

`atan2(y, x)` is the inverse of the polar pair: it returns the angle in
`[-PI, PI]` from the +X axis to `(x, y)`, using both signs to pick the right
quadrant (unlike a plain `y/x` ratio). It is how a shape turns to face
something - `glRotatef(atan2(-tz, tx) * 180 / PI, 0, 1, 0)` aims the local +X
axis at the target `(tx, tz)`. The minus sign is there because a positive turn
about Y carries +X toward -Z. `atan2` of a vertex's own coordinates recovers
the polar angle a ring was built from. Plain `atan(x)` takes a slope
instead of a pair, so it can only answer within `(-PI/2, PI/2)` - reach for it
when you already have a ratio (a tilt from `rise/run`), and for anything built
from two coordinates prefer `atan2`. `asin` and `acos` invert the other two:
both clamp their argument to `[-1, 1]` first, so a dot product that drifts a
hair past 1 returns `0` rather than a NaN that would erase the geometry
mid-edit.

`clamp`, `lerp`, `smoothstep`, and `sign` are the animation-shaping set - the
things most scenes end up spelling out by hand:

```c
clamp(x, lo, hi)         // x held inside [lo, hi]; replaces min(max(x, lo), hi)
lerp(a, b, s)            // a at s=0, b at s=1, straight line between
smoothstep(e0, e1, x)    // 0 below e0, 1 above e1, eased curve in between
sign(x)                  // -1, 0, or 1
```

`lerp` is the one to reach for whenever something moves *from* one value *to*
another: `lerp(1, 3, s)` grows a radius, and nesting a `sin` in the blend
factor gives an oscillation between two poses. It is deliberately **not**
clamped, so `s` past 1 (or below 0) overshoots the endpoints - that is how
springy easings are written, and `clamp(s, 0, 1)` is the hard stop when you
don't want it.

`smoothstep` is the fade whose start and stop you can't see: it leaves `e0` and
arrives at `e1` with zero slope, where a bare `lerp` visibly kinks at both
ends. Feed it a *distance* for a soft edge (`smoothstep(4, 2, dist)` fades a
glow in as geometry approaches) or a *time* for an entrance
(`smoothstep(0, 1, t)`). Its edges may run either direction: passing `e0 > e1`
ramps from 1 down to 0.

`sign` returns exactly `0` at `0` - it is not a rounding function, it answers
"which side". Multiplying by it mirrors a value about the origin
(`sign(x) * 0.5` snaps to one side or the other), and it turns a comparison
into arithmetic without an `if`.

[Waves and easing](#waves-and-easing) puts `fmod`, `abs`, `cos`, and
`smoothstep` to work on the clock.

The user guide has a concise ["not C"
reference](USER_GUIDE.md#where-expressions-differ-from-c). Worked versions
of the most surprising differences live below.

## Waves and easing

Motion that repeats needs a number that keeps moving between 0 and 1. These
four build on each other:

```c
saw  = fmod(t, 3) / 3;              // 0 -> 1, then snaps back
tri  = 1 - abs(2 * saw - 1);        // 0 -> 1 -> 0 at one speed
wave = 0.5 - 0.5 * cos(TAU * saw);  // 0 -> 1 -> 0, slowing into each turn
ease = smoothstep(0.2, 0.8, tri);   // 0 -> 1 -> 0, resting at both ends
```

![Two periods of each shape: a sawtooth, a triangle, a sine, and a triangle eased by smoothstep into flat tops and bottoms](images/wave-shapes.png)

**Sawtooth.** `fmod(t, 3)` is what is left of `t` after taking out whole
threes, so it climbs for 3 seconds and starts over. Dividing by the period
makes it 0 to 1. Use it for what restarts: a particle's life, or a full turn
(`saw * 360` - the jump from 360 to 0 does not show).

**Triangle.** `2 * saw - 1` runs from -1 to 1, `abs` folds that into a V, and
`1 -` turns the V over. It goes there and back at one speed and turns hard,
like a ball between two walls. In seconds instead of 0 to 1, the same fold is
`H - abs(fmod(t, 2 * H) - H)`: up from 0 to `H`, and back.

**Sine.** One climb of the sawtooth is one full turn, `TAU`. `cos` starts at 1
and swings to -1; half of it, flipped, starts at 0 and swings to 1. It slows
into each turn, like a swing, but never rests.

**Smoothstep** is not a wave: it reshapes a value you give it. Below the first
edge it is 0, above the second it is 1, and between them it follows a soft S.
Given the triangle, it makes a round trip that rests at both ends. Moving the
edges apart shortens the rest; `smoothstep(0, 1, tri)` has none and is nearly
the sine. Given the sawtooth, it softens the climb but keeps the jump.

Easing has a price: the trip takes the same time, so its middle is faster. At
its fastest, the sine above moves 1.6 times as fast as the triangle, and the
eased triangle 2.5 times.

All four run from 0 to 1, so they fit the same places:

```c
x = lerp(-2, 2, ease);                      // between two positions
glColor3f(1, lerp(0.35, 0.85, wave), 0.2);  // between two colors
saw = fmod(t + i * 0.2, 3) / 3;             // object i runs 0.2 s ahead
```

Shift the clock forward (`t + ...`), not back: `fmod` of a negative time is
negative, for the reason given [below](#where-expressions-differ-from-c).

A triangle wave also plays a whole animation backwards. The *Coiling line
graph* example computes one `phase` with it and reads `phase` everywhere
instead of `t`, so the graph unwinds exactly as it wound up.

The *Waves & Easing* lesson in the **Tutorials** menu builds the picture above
one line at a time.

## Where expressions differ from C

`%` is float modulo - `5.5 % 2` is `1.5`, where C's `%` is integer-only
and would not compile that. It is exactly `fmod`, including the truncation
described below, so it is *not* GLSL's floored `mod` either.

`fmod` is C's `fmodf`, and the `f` stands for *floating-point*, not for
*floored*. GLSL's `mod` differs from it in a single operation:

```c
fmod(x, y)  ==  x - y*trunc(x/y)   // here and in C - quotient toward zero
mod(x, y)   ==  x - y*floor(x/y)   // GLSL - quotient toward -infinity
```

`trunc` and `floor` agree whenever `x/y` is positive, so the two are the
same function until an operand goes negative. Then `fmod` takes the sign of
the **dividend** and `mod` the sign of the **divisor**: `fmod(-1, 3)` is
`-1`, where GLSL's `mod(-1, 3)` is `2`. There is no `mod` here (nor a
`trunc` - `fmod` is already the truncating one), so when you want the
floored version - wrapping an index or an angle, where a negative input
should land back inside `[0, y)` - spell out the `floor` form above.

`rem` is the IEEE remainder via `remainderf`, which rounds the quotient to
nearest rather than toward zero and so can differ in sign from both:
`rem(5, 3)` is `-1` where `fmod(5, 3)` is `2`.

### NaN and infinity

The guards listed in the user guide cover the cases that come up while
editing, not every domain error, so both values remain reachable:

- `log` and `ln` of a negative number return NaN, and of `0` return `-inf` -
  the guarded `sqrt` has no equivalent here, because a negative logarithm has
  no sensible substitute the way `sqrt(-4)` has `2`.
- `pow` with a negative base and a fractional exponent returns NaN, matching
  C's `powf`.
- `NAN` and `INFINITY` are constants you can type outright.

A NaN coordinate generally means the geometry using it fails to draw, so a
shape that vanishes right after an edit to a `log`, `ln`, or `pow` argument is
worth suspecting first.

Tracking one down is fiddlier than it looks, because the functions differ on
whether they pass a NaN along:

- Arithmetic propagates it, and so does `clamp` - its comparisons are both
  false against a NaN, so the value falls through untouched.
- `min` and `max` **discard** it. They are C's `fminf`/`fmaxf`, which return
  the other operand when one side is NaN, so `min(x, 1)` quietly yields `1`
  and the NaN disappears somewhere upstream of the symptom.
- `sign` returns `0` for a NaN, the same as it does for exactly zero.

## Working without state

Game-loop code moves things with `pos = pos + vel`. That line runs here too,
and `pos` does keep its value, but it steps each time the scene is
re-evaluated rather than each time a frame of time passes. Pause and edit a
line, and `pos` moves. Step `t` back, and `pos` still goes forward. The
[user guide](USER_GUIDE.md#working-without-state) lists the cases.

Scenes that would normally keep state use one of three patterns instead, which
make a frame depend on `t` alone. They read a little differently from
game-loop code, but they are not harder to write - and they are *easier to
debug*, because any moment can be reproduced exactly by setting `t`, without
replaying history to get there.

**Deterministic randomness instead of stored random state.** Where a
game loop would roll a particle's attributes once and store them, here
each particle recomputes them every frame from `rand(seed, iter)` /
`rand2` - the same (seed, iter) pair always returns the same value, so a
particle's "random" drift, size, or tint is a stable per-particle
constant keyed on its index. The *Snowfall particles* example
derives every flake's drift, fall speed, and depth from `rand(p, slot)`
with the particle index `p` as the seed; *Swaying grass field (rand + t)*
does the same per blade (position, height, sway phase, tint), with a
comment documenting its seed-slot convention so the RNG streams stay
independent.

**Integrate velocity in closed form.** Physics normally accumulates:
`vel += accel*dt; pos += vel*dt`. Statelessly, position must instead be
the *integral* of the velocity function, evaluated at the particle's age.
For constant acceleration that is the familiar projectile polynomial; for
damped (decaying) velocity it is the integral of the decay curve. The
*Whale (particle system + lit model)* example does both, with the math
worked out in its comments: `computeVerticalMotion` integrates gravity
(`launchY + gravityY/2*age^2 + launchVelY*age`), and
`computeDriftX`/`computeDriftZ` integrate an exponentially decaying
horizontal velocity (`velX(s) = launchVelX * dragDecay^(dragRate*s)`) to
get drift-with-drag. Looping lifetimes fall out of `fmod`:
`age = fmod(t - spawnDelay, particleLife)` respawns each particle forever
with no bookkeeping.

**Replay the algorithm from the start.** Some scenes really are
history-dependent - a sort's array order depends on every swap before it.
The stateless version recomputes that history each frame: start from the
initial state and re-run the algorithm's steps up to the count implied by
`t`. The *Bubble sort (scratch arrays)* example re-seeds `A[0..15]` with
a deterministic shuffle and re-runs its compare-and-swap loops every
frame, gating each compare on `p*15 + j < steps` where `steps` derives
from `t` - the bars freeze mid-sort at exactly the right compare, and
dragging the time slider scrubs the sort forwards *and backwards*.

The payoff of all three is the same: reproducibility. A glitch spotted at
`t ≈ 7.3` is inspected by pausing and dragging `t` to 7.3 - no waiting,
no lucky re-run, no divergent state. It is also what makes
[replay](USER_GUIDE.md#replay), timeline scrubbing, and `--time`-anchored
captures possible at all. The cost is recomputation - the replay pattern
in particular redoes work proportional to what `t` implies, every frame -
see [Performance](USER_GUIDE.md#performance) for where that ceiling
sits and how export lifts it.
