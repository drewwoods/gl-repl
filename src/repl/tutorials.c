#include "repl/tutorials.h"
#include "repl/catalog_tags.h"
#include "repl/eval.h"   /* repl_eval_is_reserved_ident for REQUIRE_VAR validation */
#include "gl_includes.h"
#include "keymap.h"
#include "keys.h"

#include <ctype.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "c_compat.h"   /* STATIC_ASSERT for the tag-label table */

#define STEP_APPEND(step_label, c, e) \
    { .label = (step_label), .comment = (c), .expected = (e), \
      .placement = TUTORIAL_STEP_APPEND, .target_label = NULL, \
      .kind = TUTORIAL_STEP_KIND_COMMAND, .cfg_slug = NULL, \
      .cfg_value = 0, .cfg_value_name = NULL, .var_name = NULL, \
      .var_target = 0.0f }

/* Comment-less append COMMAND step: commits `e` with no locked
 * instruction row above it - the autocomplete ghost and status hint
 * still teach the command. Use for runs of related commands where a
 * narration comment per line would just be noise. */
#define STEP_CMD(step_label, e) \
    { .label = (step_label), .comment = NULL, .expected = (e), \
      .placement = TUTORIAL_STEP_APPEND, .target_label = NULL, \
      .kind = TUTORIAL_STEP_KIND_COMMAND, .cfg_slug = NULL, \
      .cfg_value = 0, .cfg_value_name = NULL, .var_name = NULL, \
      .var_target = 0.0f }

/* Comment-only step: reveal the instruction comment, wait for an ack
 * key (Enter/Tab/Space), advance. SET's showcase flow without the cfg
 * write - narration between commands with no GL call to type. */
#define STEP_NOTE(c) \
    { .label = NULL, .comment = (c), .expected = NULL, \
      .placement = TUTORIAL_STEP_APPEND, .target_label = NULL, \
      .kind = TUTORIAL_STEP_KIND_NOTE, .cfg_slug = NULL, \
      .cfg_value = 0, .cfg_value_name = NULL, .var_name = NULL, \
      .var_target = 0.0f }

/* NOTE whose comment names a key (`%s`), for things the learner should try
 * that no config row can check. */
#define STEP_NOTE_KEY(c, key_code, mods, is_special) \
    { .label = NULL, .comment = (c), .expected = NULL, \
      .placement = TUTORIAL_STEP_APPEND, .target_label = NULL, \
      .kind = TUTORIAL_STEP_KIND_NOTE, .cfg_slug = NULL, \
      .cfg_value = 0, .cfg_value_name = NULL, .var_name = NULL, \
      .var_target = 0.0f, .comment_binding_key = (key_code), \
      .comment_binding_mods = (mods), .comment_binding_is_special = (is_special) }

#define STEP_AT(step_label, c, e, target) \
    { .label = (step_label), .comment = (c), .expected = (e), \
      .placement = TUTORIAL_STEP_LABEL, .target_label = (target), \
      .kind = TUTORIAL_STEP_KIND_COMMAND, .cfg_slug = NULL, \
      .cfg_value = 0, .cfg_value_name = NULL, .var_name = NULL, \
      .var_target = 0.0f }

/* Label-placed NOTE: splice the narration above an EARLIER labeled row
 * and park the cursor IN that row, with nothing to type. This is how a
 * lesson sends the learner back to inspect a line it already wrote -
 * cursor-scoped overlays (normal arrows, edit guides, polygon
 * highlight) follow the cursor, so parking on a row is what makes them
 * describe that row - and the commentary stays inline, in the same
 * voice as every other step's instruction row, rather than in the
 * status bar.
 *
 * Nothing in the runner is kind-specific about placement: the label
 * resolves through the same tutorial_step_instruction_line() walk
 * STEP_AT uses, and the park then focuses the labeled row.
 *
 * Ordering is load-bearing: the park belongs to the step being ENTERED,
 * so an APPEND step after this one moves the cursor back to the document
 * tail. Turn a cursor-scoped overlay on BEFORE the NOTE_AT, never
 * after. */
#define STEP_NOTE_AT(c, target) \
    { .label = NULL, .comment = (c), .expected = NULL, \
      .placement = TUTORIAL_STEP_LABEL, .target_label = (target), \
      .kind = TUTORIAL_STEP_KIND_NOTE, .cfg_slug = NULL, \
      .cfg_value = 0, .cfg_value_name = NULL, .var_name = NULL, \
      .var_target = 0.0f }

/* Edit step: send the learner back INTO the row an earlier labeled step
 * committed and have them rewrite it as `e`. No ghost can be drawn over a row
 * that is already full, so the comment has to say what to change; Tab still
 * fills in the whole line. The target must be a STEP_CMD row (no comment). */
#define STEP_EDIT(c, e, target) \
    { .label = NULL, .comment = (c), .expected = (e), \
      .placement = TUTORIAL_STEP_REPLACE, .target_label = (target), \
      .kind = TUTORIAL_STEP_KIND_COMMAND, .cfg_slug = NULL, \
      .cfg_value = 0, .cfg_value_name = NULL, .var_name = NULL, \
      .var_target = 0.0f }

/* Showcase step: on entry apply cfg_slug=cfg_value so the user sees the
 * effect, show a "press Enter to continue" prompt, advance on ack key.
 * `expected` is NULL - there is no command to type. */
#define STEP_SET(step_label, c, slug, val) \
    { .label = (step_label), .comment = (c), .expected = NULL, \
      .placement = TUTORIAL_STEP_APPEND, .target_label = NULL, \
      .kind = TUTORIAL_STEP_KIND_SET, .cfg_slug = (slug), \
      .cfg_value = (val), .cfg_value_name = NULL, .var_name = NULL, \
      .var_target = 0.0f }

/* Symbolic-value variant of STEP_SET. The runner passes `val_name`
 * (e.g. "GRID_THEME_RADAR") through the controller-installed bridge's
 * resolve_text at apply time so the catalog reads the enum constant
 * rather than encoding a magic number. `cfg_value` stays 0 here as
 * the back-compat fallback if a caller writes the resolved integer back. */
#define STEP_SET_SYM(step_label, c, slug, val_name) \
    { .label = (step_label), .comment = (c), .expected = NULL, \
      .placement = TUTORIAL_STEP_APPEND, .target_label = NULL, \
      .kind = TUTORIAL_STEP_KIND_SET, .cfg_slug = (slug), \
      .cfg_value = 0, .cfg_value_name = (val_name), .var_name = NULL, \
      .var_target = 0.0f }

/* Staging step: apply cfg_slug=val and advance immediately - no
 * instruction row, no ack key, no pause. Comment-less on purpose (the
 * validator rejects a comment here), so a run of them stacks without an
 * Enter apiece:
 *
 *     STEP_SET_QUIET("vertex_points", 0),
 *     STEP_SET_QUIET_SYM("overlay_scope", "OVERLAY_SCOPE_WHOLE_SCENE"),
 *     STEP_NOTE("// Overlays are staged; here is what they show."),
 *
 * `cfg_slug` doubles as the discriminator that keeps these out of the
 * step-array sentinel (repl_tutorial_step_is_sentinel). Reach for
 * TutorialEntry.cfg instead when the settings can be applied at
 * tutorial start - this is for staging that must happen mid-lesson. */
#define STEP_SET_QUIET(slug, val) \
    { .label = NULL, .comment = NULL, .expected = NULL, \
      .placement = TUTORIAL_STEP_APPEND, .target_label = NULL, \
      .kind = TUTORIAL_STEP_KIND_SET_QUIET, .cfg_slug = (slug), \
      .cfg_value = (val), .cfg_value_name = NULL, .var_name = NULL, \
      .var_target = 0.0f }

/* Symbolic-value variant of STEP_SET_QUIET - see STEP_SET_SYM. */
#define STEP_SET_QUIET_SYM(slug, val_name) \
    { .label = NULL, .comment = NULL, .expected = NULL, \
      .placement = TUTORIAL_STEP_APPEND, .target_label = NULL, \
      .kind = TUTORIAL_STEP_KIND_SET_QUIET, .cfg_slug = (slug), \
      .cfg_value = 0, .cfg_value_name = (val_name), .var_name = NULL, \
      .var_target = 0.0f }

/* Check step: advance when the user themselves makes cfg_slug == cfg_value
 * (via F-key/menu/etc.). Auto-advances if already satisfied on entry.
 * `expected` is NULL. */
#define STEP_REQUIRE(step_label, c, slug, val) \
    { .label = (step_label), .comment = (c), .expected = NULL, \
      .placement = TUTORIAL_STEP_APPEND, .target_label = NULL, \
      .kind = TUTORIAL_STEP_KIND_REQUIRE, .cfg_slug = (slug), \
      .cfg_value = (val), .cfg_value_name = NULL, .var_name = NULL, \
      .var_target = 0.0f }

#define STEP_REQUIRE_KEY(step_label, c, slug, val, key_code, mods, is_special) \
    { .label = (step_label), .comment = (c), .expected = NULL, \
      .placement = TUTORIAL_STEP_APPEND, .target_label = NULL, \
      .kind = TUTORIAL_STEP_KIND_REQUIRE, .cfg_slug = (slug), \
      .cfg_value = (val), .cfg_value_name = NULL, .var_name = NULL, \
      .var_target = 0.0f, .comment_binding_key = (key_code), \
      .comment_binding_mods = (mods), .comment_binding_is_special = (is_special) }

/* Symbolic-value variant of STEP_REQUIRE. The runner resolves
 * `val_name` to int via the bridge's resolve_text at compare time. */
#define STEP_REQUIRE_SYM(step_label, c, slug, val_name) \
    { .label = (step_label), .comment = (c), .expected = NULL, \
      .placement = TUTORIAL_STEP_APPEND, .target_label = NULL, \
      .kind = TUTORIAL_STEP_KIND_REQUIRE, .cfg_slug = (slug), \
      .cfg_value = 0, .cfg_value_name = (val_name), .var_name = NULL, \
      .var_target = 0.0f }

/* Predef-var check step: advance when the named predefined variable's
 * live value matches `target` within TUTORIAL_VAR_EPS. Either a typed
 * `name = expr;` commit or a variable-panel slider drag satisfies it.
 * Auto-advances if already satisfied on entry. `expected` is NULL. */
#define STEP_REQUIRE_VAR(step_label, c, var, target) \
    { .label = (step_label), .comment = (c), .expected = NULL, \
      .placement = TUTORIAL_STEP_APPEND, .target_label = NULL, \
      .kind = TUTORIAL_STEP_KIND_REQUIRE_VAR, .cfg_slug = NULL, \
      .cfg_value = 0, .cfg_value_name = NULL, .var_name = (var), \
      .var_target = (target) }

/* How a REQUIRE_KEY instruction names its key. Browsers keep Ctrl+T, Ctrl+N
 * and Ctrl+W for themselves - Chrome never even delivers them to the page, and
 * Ctrl+Shift+W can close the whole window - so on the web build a step bound to
 * one of those names the Config row instead; choosing it satisfies the same
 * REQUIRE check. Keys the browser does hand over (Ctrl+R, Ctrl+L, Ctrl+Shift+O)
 * keep the plain "Press %s". */
#if defined(__EMSCRIPTEN__)
#define PRESS_OR_CHOOSE(menu_path) "Choose " menu_path
#else
#define PRESS_OR_CHOOSE(menu_path) "Press %s"
#endif
#define PRESS_AUTO_TIME PRESS_OR_CHOOSE("Config -> TIME & REPLAY -> Auto time")
#define PRESS_NORMALS   PRESS_OR_CHOOSE("Config -> OVERLAYS -> Normal vectors")
#define PRESS_WINDING   PRESS_OR_CHOOSE("Config -> GEOMETRY -> Winding")
#define PRESS_VIEW_MODE PRESS_OR_CHOOSE("Config -> CAMERA -> View mode")
/* Ctrl+Shift+C opens the element inspector in every major browser. */
#define PRESS_RESET_CAMERA PRESS_OR_CHOOSE("Config -> CAMERA -> Reset camera")

/* Sentinel: comment, expected AND cfg_slug all NULL
 * (repl_tutorial_step_is_sentinel). Every real step carries at least one of
 * the three - SET/REQUIRE/NOTE have NULL `expected` but a comment;
 * comment-less COMMAND steps have NULL `comment` but an expected; SET_QUIET
 * has neither but always a cfg_slug. */
#define STEP_SENTINEL \
    { .label = NULL, .comment = NULL, .expected = NULL, \
      .placement = TUTORIAL_STEP_APPEND, .target_label = NULL, \
      .kind = TUTORIAL_STEP_KIND_COMMAND, .cfg_slug = NULL, \
      .cfg_value = 0, .cfg_value_name = NULL, .var_name = NULL, \
      .var_target = 0.0f }

/* Staging conventions -------------------------------------------------------
 * Every tutorial is framed by the same camera: tutorial_baseline_apply resets
 * the pose and re-aims it at CFG_DEFAULT_TUTORIAL_CAMERA_DIST (8) with the
 * built-in orbit (rx 20, ry 30). At that distance the 45-degree vertical FOV
 * shows roughly +/-3.3 world units of height about the origin, in 2D and 3D
 * view alike, so the catalog stages geometry to one shared scale:
 *
 *   - Flat figures (triangles, quads, line loops) live on the +/-2 motif:
 *     ~4 units tall, about 60% of the frame height.
 *   - A solid presented on its own is ~2 units across, matching
 *     glutSolidSphere(1, ...). The other GLUT solids do NOT agree at their
 *     nominal size-1 arguments - measured extents are cube(1) 1 unit,
 *     torus(1, 2) 6 units, teapot(1) 3.2 units, cone(1, 2) 2 units but
 *     growing along +Z from its base rather than centered. Match them
 *     explicitly: cube(2), torus(0.3, 0.7), teapot(0.7), and stand the cone
 *     up with glRotatef(-90, 1, 0, 0). In a composition (a ring, a plot) the
 *     pitch sets the size instead.
 *   - The shared pose is yawed 30 degrees, which foreshortens anything spread
 *     along X: equal shapes render unequal and equal pitch reads uneven. A
 *     tutorial that asks the learner to COMPARE shapes side by side overrides
 *     the yaw to 0 through `@camera`-tagged rows in its setup scaffold. Only
 *     the tagged rows are consumed: a `// camera` heading above them is an
 *     ordinary comment and would sit in the learner's document as a locked,
 *     pointless row, so leave it out.
 *
 * Deviations are what the reader will read as a bug in the lesson, so keep new
 * entries on the scale above unless the step text explains the difference. */

/* Tutorial chrome turns vertex points AND vertex outlines on
 * (CFG_DEFAULT_TUTORIAL_VERTEX_*), which is the right default while a learner
 * is placing individual vertices: on a triangle or a cube the overlays name
 * exactly what was typed. On a high-tessellation GLUT solid they do the
 * opposite - a 48x32 sphere is ~1600 vertices and a size-1 teapot ~1600, so
 * every surface turns into speckle with its silhouette buried. Any entry whose
 * geometry is a dense solid (sphere/torus/teapot at these resolutions) shares
 * this block; entries that stay on cubes and flat figures keep the overlays. */
static const char *const g_tutorial_dense_solid_cfg[] = {
    "// @cfg vertex_points = 0",
    "// @cfg vertex_outlines = 0",
    NULL,
};

/* Same problem, different answer, for the two REPL-language tutorials that draw
 * solids with no lighting scaffold (Functions, Scratch Arrays). There the
 * shading gradient is not available as a shape cue, so dropping the outlines
 * too leaves a flat white disc that reads as a 2D sprite. Instead those entries
 * drop the vertex points and lower their sphere tessellation to 8x6, where the
 * outline pass reads as a low-poly globe rather than a scribble. */
static const char *const g_tutorial_unlit_solid_cfg[] = {
    "// @cfg vertex_points = 0",
    NULL,
};

static const TutorialStep g_tutorial_first_triangle_steps[] = {
    STEP_APPEND(NULL,
        "// Build the smallest filled shape: open a GL_TRIANGLES batch.",
        "glBegin(GL_TRIANGLES)"),
    STEP_APPEND(NULL,
        "// Place the first vertex near the top; this becomes the triangle tip.",
        "glVertex2f(0, 2)"),
    STEP_APPEND(NULL,
        "// Add the lower-left corner so the triangle has width.",
        "glVertex2f(-2, -2)"),
    STEP_APPEND(NULL,
        "// Add the lower-right corner; three vertices complete one triangle.",
        "glVertex2f(2, -2)"),
    STEP_APPEND(NULL,
        "// Close the batch and the filled triangle appears in the scene.",
        "glEnd()"),
    STEP_NOTE(
        "// A triangle is three corners between glBegin and glEnd. glVertex2f is glVertex3f with z = 0. The app labels each corner with the coordinates you typed."),
    STEP_SENTINEL,
};

/* The square is 2 units, not the flat-figure +/-2 motif: it is the one flat
 * tutorial whose figure gets translated, and at 4 units wide a 2-unit shift
 * barely separated it from the origin - it just read as an oversized quad
 * hanging off to the right. Half the size makes the displacement legible.
 * glScalef lives here because it is the third basic transform and no other
 * lesson types it; the uneven factors turn the square into a bar, which also
 * makes the 30-degree tilt easier to read.
 * Forced 2D so the "rotate around Z, the screen-facing axis" step is true
 * under the shared tutorial pose (yaw 30, pitch 20 would make Z oblique). */
static const char *const g_tutorial_color_transform_cfg[] = {
    "// @cfg view_mode = RENDER3D_VIEW_2D",
    NULL,
};

static const TutorialStep g_tutorial_color_transform_steps[] = {
    STEP_APPEND(NULL,
        "// Save the current matrix so this tutorial can clean up after itself.",
        "glPushMatrix()"),
    STEP_APPEND(NULL,
        "// Set the drawing color; OpenGL keeps using it for later vertices.",
        "glColor3f(0.2, 0.8, 1)"),
    STEP_APPEND(NULL,
        "// Move the local coordinate system to the right before drawing.",
        "glTranslatef(2, 0, 0)"),
    STEP_APPEND(NULL,
        "// Rotate those local axes 30 degrees around Z, the screen-facing axis.",
        "glRotatef(30, 0, 0, 1)"),
    STEP_APPEND(NULL,
        "// Scale those axes: 1.5 times longer along X, half as tall along Y.",
        "glScalef(1.5, 0.5, 1)"),
    STEP_APPEND(NULL,
        "// Open a GL_QUADS batch; the next four corners describe a plain 2 x 2 square.",
        "glBegin(GL_QUADS)"),
    STEP_APPEND(NULL,
        "// Give the square its lower-left corner in the transformed space.",
        "glVertex3f(-1, -1, 0)"),
    STEP_CMD(NULL, "glVertex3f(1, -1, 0)"),
    STEP_CMD(NULL, "glVertex3f(1, 1, 0)"),
    STEP_CMD(NULL, "glVertex3f(-1, 1, 0)"),
    STEP_APPEND(NULL,
        "// Close the quad batch: the square arrives moved, tilted, and stretched into a bar.",
        "glEnd()"),
    STEP_APPEND(NULL,
        "// Restore the saved matrix so future commands are not moved or rotated.",
        "glPopMatrix()"),
    STEP_NOTE(
        "// Order matters. Translate then rotate turns the bar about its own center; rotate first and it would swing around the origin."),
    STEP_SENTINEL,
};

/* A flat triangle in the z=0 plane: present it in true 2D so a
 * first-time user sees the shape head-on without perspective
 * foreshortening or accidental orbit.
 *
 * WHOLE_SCENE scope is what makes the vertex labels visible at all: every
 * other scope labels only the block the cursor is in, and a tutorial's cursor
 * always waits on the empty row AFTER what was typed. */
static const char *const g_tutorial_first_triangle_cfg[] = {
    "// @cfg view_mode = RENDER3D_VIEW_2D",
    "// @cfg overlay_scope = OVERLAY_SCOPE_WHOLE_SCENE",
    "// @cfg vertex_labels = OVERLAY_VERTEX_LABEL_INDEX_WORLD_FINE",
    "// @cfg grid_brightness = GRID_BRIGHTNESS_DIM",
    "// @cfg grid = GRID_THEME_PLANES",
    NULL,
};

/* "Scene Chrome & Overlays" - the catalog's orientation lesson for app
 * view settings. Geometry is one locked-in cube so the steps spend themselves
 * on overlays and grid themes, not on re-drawing the triangle the learner
 * just built. Step kinds:
 *   1) A NOTE opens: chrome is an app setting, not program state.
 *   2) One COMMAND places a cube so the overlays have something to trace.
 *   3) One REQUIRE asks the user to enable vertex outlines (using the
 *      GLR_VERTEX_OUTLINES binding).
 *   4) Two SET steps showcase Radar and Aurora grid themes.
 *   5) A closing NOTE states the catalog-wide rule and names glClearColor.
 *
 * The entry-level `@cfg` block guarantees a known baseline (3D view,
 * grid off, vertex outlines off) so the REQUIRE step has the intended
 * teaching effect rather than auto-advancing immediately. The SET
 * steps use symbolic cfg values so enum reordering in src/render3d/themes.h
 * does not silently retarget the showcase. Lives in All only - it teaches
 * no Geometry. */
static const TutorialStep g_tutorial_feature_tour_steps[] = {
    STEP_NOTE(
        "// Grid, overlays, and view mode are app settings - they are not commands in the program."),
    STEP_APPEND(NULL,
        "// Draw a cube so the overlays have an edge to trace.",
        "glutSolidCube(2)"),
    STEP_REQUIRE_KEY(NULL,
        "// Press %s to turn on vertex outlines; they trace each edge.",
        "vertex_outlines", 1,
        KM_KEY(GLR_VERTEX_OUTLINES), KM_MODS(GLR_VERTEX_OUTLINES), 0),
    STEP_SET_SYM(NULL,
        "// This is the Radar grid theme.",
        "grid", "GRID_THEME_RADAR"),
    STEP_SET_SYM(NULL,
        "// And this is the Aurora grid theme.",
        "grid", "GRID_THEME_AURORA"),
    STEP_NOTE(
        "// The background is different: the locked glClearColor and glClear rows are part of the program. Set the color before the clear that uses it."),
    STEP_SENTINEL,
};

static const char *const g_tutorial_feature_tour_cfg[] = {
    "// @cfg view_mode = RENDER3D_VIEW_3D",  /* depth gives the grid themes context */
    "// @cfg vertex_outlines = 0",  /* baseline: REQUIRE will ask the user to turn this on */
    "// @cfg grid = GRID_THEME_OFF", /* baseline: SET steps will showcase Radar then Aurora */
    NULL,
};

/* "Variable Slider" - teaches the REQUIRE_VAR step kind by driving a
 * variable that controls a drawn shape. The user declares `n` (the
 * triangle's size), draws a triangle whose vertices use `n`, then grows
 * `n` to 2.5 with the variable-panel slider and watches the triangle
 * scale. Both a typed commit and a slider drag flow through
 * repl_apply_predef_ops, which the editor commit path notifies after.
 * No `@cfg` block - presentation defaults are fine.
 *
 * Step 0 is a DECLARATION step: `n` does not exist when the tutorial
 * starts, so the runner detects the undeclared var (see
 * tutorial_enter_step) and treats it specially. The satisfying
 * `float n = 1;` is a declaration, which the compiler relocates to the
 * end of the declaration prologue (compile_decl_prologue_end), so a
 * separate locked instruction comment line above it would be stranded
 * (and would desync locked-line tracking). Instead the instruction rides
 * the autocomplete ghost as `float n = 1; <this comment>` (synthesized in
 * tutorial_shadow_suffix): the comment below commits as a TRAILING comment
 * on the decl line and travels with it. So this catalog string is worded
 * to read as a trailing description of `n`, not as a standalone
 * instruction.
 *
 * The middle COMMAND steps draw the triangle (its vertices reference
 * `n`). The final step's `n` already exists, so its slider is live and
 * the instruction is an ordinary locked comment; a slider drag or a
 * typed `n = 2.5;` advances it. */
static const TutorialStep g_tutorial_variable_slider_steps[] = {
    STEP_REQUIRE_VAR(NULL,
        "// @config the triangle's size; that tag keeps the slider highlighted",
        "n", 1.0f),
    STEP_APPEND(NULL,
        "// Open a triangle batch.",
        "glBegin(GL_TRIANGLES)"),
    STEP_APPEND(NULL,
        "// Top vertex.",
        "glVertex3f(0, n, 0)"),
    STEP_APPEND(NULL,
        "// Lower-left vertex.",
        "glVertex3f(-n, -1, 0)"),
    STEP_APPEND(NULL,
        "// Lower-right vertex.",
        "glVertex3f(n, -1, 0)"),
    STEP_APPEND(NULL,
        "// Close the batch - the filled triangle appears.",
        "glEnd()"),
    /* 2.5, not 10: the triangle's apex is at y = n, and the shared tutorial
     * camera only shows about +/-3.3 units of height, so a target of 10 ended
     * the lesson on a white slab filling the whole scene rect. Reachable by
     * drag either way - the slider scrubs a flat 0.1 units per pixel from the
     * declared value, so 2.5 is 15 px of travel. */
    STEP_REQUIRE_VAR(NULL,
        "// Now drag the n slider in the variable panel to bring n to 2.5.",
        "n", 2.5f),
    STEP_SENTINEL,
};

/* "Lighting Basics" - the first lit-surface tutorial. Six COMMAND steps
 * stand up the minimal lighting pipeline (depth test, lighting, one
 * light, color-material) and then draw a GLUT sphere so the shading
 * gradient across a curved surface is obvious. No entry `@cfg` is needed:
 * tutorials reset presentation to defaults on start, and the default
 * view is 3D, so the sphere's falloff reads correctly. Each expected
 * command is a single call with no braces or declarations, satisfying
 * the COMMAND placement rule. */
static const TutorialStep g_tutorial_lighting_basics_steps[] = {
    STEP_APPEND(NULL,
        "// Turn on depth testing so nearer surfaces hide the ones behind them.",
        "glEnable(GL_DEPTH_TEST)"),
    STEP_APPEND(NULL,
        "// Enable lighting; OpenGL now shades surfaces instead of using flat color.",
        "glEnable(GL_LIGHTING)"),
    STEP_APPEND(NULL,
        "// Switch on light 0; it shines from above and in front, slightly to the right.",
        "glEnable(GL_LIGHT0)"),
    STEP_APPEND(NULL,
        "// Let glColor drive the surface material so the next color tints the shape.",
        "glEnable(GL_COLOR_MATERIAL)"),
    STEP_APPEND(NULL,
        "// Choose a warm amber material color for the sphere.",
        "glColor3f(0.9, 0.6, 0.2)"),
    STEP_APPEND(NULL,
        "// Draw a lit sphere; watch the shading fall off from the lit side to the dark side.",
        "glutSolidSphere(1, 32, 24)"),
    STEP_NOTE(
        "// Those four glEnable calls are the minimum lit pipeline; the sphere's normals come from the GLUT solid, not from glNormal3f."),
    STEP_SENTINEL,
};

/* "First Animation" - introduces the built-in `t` clock without asking the
 * learner to declare or edit it. The entry cfg pauses Auto time before the
 * first step, so the cone is visibly frozen until the REQUIRE step asks the
 * learner to press Ctrl+T. The unlit silhouette has to carry the rotation -
 * Lighting Basics has not run yet, so there is no lighting scaffold here -
 * which is why the cone LIES in the plane it turns in and sweeps like a
 * compass needle. Standing it up along Y would put its symmetry axis on the
 * rotation axis, and the outline would not change at all. The tessellation is
 * low so the outline overlay reads as edges rather than as a scribble.
 * The closing NOTE leaves the motion on-screen before teardown. `t` is
 * reserved (rather than a user predef variable), so this deliberately
 * watches the app-level auto_time configuration instead of using
 * REQUIRE_VAR. */
static const TutorialStep g_tutorial_first_animation_steps[] = {
    STEP_NOTE(
        "// The built-in t value is a clock in seconds; use it inside a number to animate that number."),
    STEP_APPEND(NULL,
        "// Rotate later geometry 45 degrees per second around the vertical Y axis.",
        "glRotatef(t * 45, 0, 1, 0)"),
    STEP_APPEND(NULL,
        "// A cone grows along +Z from its base; slide it back so it turns about its middle.",
        "glTranslatef(0, 0, -1)"),
    STEP_APPEND(NULL,
        "// Draw the cone. It stays frozen until you start the t clock.",
        "glutSolidCone(1, 2, 12, 1)"),
    STEP_REQUIRE_KEY(NULL,
        "// " PRESS_AUTO_TIME " to start the clock and watch the cone spin.",
        "auto_time", 1,
        KM_KEY(GLR_AUTO_TIME), KM_MODS(GLR_AUTO_TIME), 0),
    STEP_NOTE(
        "// t now advances every frame. Watch a turn, then press Enter to finish."),
    STEP_SENTINEL,
};

static const char *const g_tutorial_first_animation_cfg[] = {
    "// @cfg auto_time = 0",  /* Ctrl+T has a visible start-the-motion payoff. */
    NULL,
};

/* "Color Interpolation" - the first tutorial that BUILDS ON prior work
 * via a preloaded `setup` scaffold instead of making the user re-type
 * it. The scaffold
 * is the flat triangle from "First Triangle" drawn in one solid color,
 * loaded locked before step 0; its leading `// @cfg` header uses the
 * example metadata vocabulary. The `// @anchor left` / `// @anchor right`
 * rows are the anchors: the two label-targeted steps splice per-vertex
 * glColor3f calls above them, so the user only types what's new and
 * watches the gradient appear. */
static const char *const g_tutorial_color_interp_setup[] = {
    "// @cfg view_mode = RENDER3D_VIEW_2D",
    "display() {",
    "// A triangle drawn in a single warm red.",
    "glBegin(GL_TRIANGLES)",
    "glColor3f(1, 0.3, 0.2)",
    "glVertex3f(0, 2, 0)",
    "// @anchor left",
    "glVertex3f(-2, -2, 0)",
    "// @anchor right",
    "glVertex3f(2, -2, 0)",
    "glEnd()",
    "}",
    NULL,
};

static const TutorialStep g_tutorial_color_interp_steps[] = {
    STEP_NOTE(
        "// Every vertex uses the same color. Give each corner its own."),
    STEP_AT(NULL,
        "// Set green before the lower-left vertex; OpenGL blends between vertex colors.",
        "glColor3f(0.2, 1, 0.3)",
        "left"),
    STEP_AT(NULL,
        "// Set blue before the lower-right vertex to complete the gradient.",
        "glColor3f(0.2, 0.3, 1)",
        "right"),
    STEP_NOTE(
        "// The gradient is GL_SMOOTH interpolating those per-vertex colors across the triangle."),
    STEP_SENTINEL,
};

/* Additional catalog entries -----------------------------------------------
 * These tutorials deliberately mix narrated STEP_APPEND rows with compact
 * STEP_CMD runs. The former explain a new idea; the latter let the ghost text
 * carry repetitive geometry so the resulting source stays readable. */

static const char *const g_tutorial_points_lines_cfg[] = {
    "// @cfg view_mode = RENDER3D_VIEW_2D",
    NULL,
};

static const TutorialStep g_tutorial_points_lines_steps[] = {
    /* 12, not 8: the GL_LINE_STRIP built in the second half of this tutorial
     * runs through the SAME three vertices as the point batch, and a 3-unit
     * line width swallowed 8-pixel points almost entirely - the first half's
     * result vanished as the second half was typed. At 12 the dots still read
     * at each joint of the finished strip. */
    STEP_APPEND(NULL,
        "// Make individual points large enough to read clearly.",
        "glPointSize(12)"),
    STEP_APPEND(NULL,
        "// Open a GL_POINTS batch; every vertex becomes one dot.",
        "glBegin(GL_POINTS)"),
    STEP_APPEND(NULL,
        "// Place the first point on the left.",
        "glVertex3f(-2, -2, 0)"),
    STEP_CMD(NULL, "glVertex3f(0, 2, 0)"),
    STEP_CMD(NULL, "glVertex3f(2, -2, 0)"),
    STEP_APPEND(NULL,
        "// Close the point batch.",
        "glEnd()"),
    STEP_APPEND(NULL,
        "// Give the line that follows a bold, visible stroke.",
        "glLineWidth(3)"),
    STEP_APPEND(NULL,
        "// GL_LINE_STRIP connects each new vertex to the previous one.",
        "glBegin(GL_LINE_STRIP)"),
    STEP_CMD(NULL, "glVertex3f(-2, -2, 0)"),
    STEP_CMD(NULL, "glVertex3f(0, 2, 0)"),
    STEP_CMD(NULL, "glVertex3f(2, -2, 0)"),
    STEP_APPEND(NULL,
        "// Close the strip to reveal the connected path.",
        "glEnd()"),
    STEP_NOTE(
        "// GL_LINES draws separate vertex pairs; GL_LINE_STRIP keeps one connected path."),
    STEP_SENTINEL,
};

/* The lineup is a side-by-side comparison, so the camera drops the shared
 * pose's 30-degree yaw: with any yaw the row recedes from the viewer and the
 * far solids render smaller on an even pitch. Straight-on, a 3-unit pitch is
 * a 3-unit gap for every pair; the 16-degree pitch angle still shows each
 * solid's top face, so the cube reads as a box rather than a square. Distance
 * 11 keeps the +/-7 row inside the frame with room to spare at the default
 * window size. */
static const char *const g_tutorial_glut_solids_setup[] = {
    "display() {",
    "glTranslatef(0.0f, 0.0f, -11.00f); // @camera dist",
    "glRotatef(16.0f, 1.0f, 0.0f, 0.0f); // @camera rx",
    "glRotatef(0.0f, 0.0f, 1.0f, 0.0f); // @camera ry",
    "glTranslatef(0.0f, 0.0f, 0.0f); // @camera pan",
    "// These locked lines enable lighting so the solids read as 3D; Lighting Basics teaches each call.",
    "glEnable(GL_DEPTH_TEST)",
    "glEnable(GL_LIGHTING)",
    "glEnable(GL_LIGHT0)",
    "glEnable(GL_COLOR_MATERIAL)",
    "glColor3f(0.8, 0.7, 0.3)",
    "}",
    NULL,
};

/* Every argument here is chosen so the five solids come out the same 2 units
 * across on a 3-unit pitch - see the measured extents in the staging comment
 * at the top of this file. The nominal "size 1" call for each shape does NOT
 * agree: cube(1) is half the sphere's width and torus(1, 2) is three times it.
 * The cone is the one shape the learner has to reorient, because it grows
 * along +Z from its base instead of about its center; that step earns its
 * place by teaching the asymmetry rather than hiding it. */
static const TutorialStep g_tutorial_glut_solids_steps[] = {
    STEP_APPEND(NULL,
        "// Move to the left end of the row, then place a cube there.",
        "glTranslatef(-6, 0, 0)"),
    STEP_CMD(NULL, "glutSolidCube(2)"),
    STEP_APPEND(NULL,
        "// Step right and compare the cube with a smooth sphere.",
        "glTranslatef(3, 0, 0)"),
    STEP_CMD(NULL, "glutSolidSphere(1, 16, 12)"),
    STEP_NOTE(
        "// A radius-1 sphere is 2 units wide, so the cube needs size 2 to match."),
    STEP_APPEND(NULL,
        "// Move again; a torus uses inner and outer radii plus two resolutions.",
        "glTranslatef(3, 0, 0)"),
    STEP_CMD(NULL, "glutSolidTorus(0.3, 0.7, 16, 24)"),
    STEP_APPEND(NULL,
        "// Add freeglut's classic teapot beside the torus.",
        "glTranslatef(3, 0, 0)"),
    STEP_CMD(NULL, "glutSolidTeapot(0.7)"),
    STEP_APPEND(NULL,
        "// Step right once more, and down, to seat the last solid on the row.",
        "glTranslatef(3, -1, 0)"),
    STEP_APPEND(NULL,
        "// A cone grows along +Z from its base, so stand this one upright.",
        "glRotatef(-90, 1, 0, 0)"),
    STEP_CMD(NULL, "glutSolidCone(1, 2, 24, 8)"),
    STEP_NOTE(
        "// Each GLUT solid has its own size convention; match extents explicitly rather than passing 1 to every constructor."),
    STEP_SENTINEL,
};

static const TutorialStep g_tutorial_first_loop_steps[] = {
    STEP_NOTE(
        "// A for block repeats its body while i walks through a numeric range."),
    STEP_APPEND(NULL,
        "// Repeat the body eight times with i taking values 0 through 7.",
        "for(i, 0, 8) {"),
    STEP_APPEND(NULL,
        "// Save the matrix so every iteration starts from the same origin.",
        "glPushMatrix()"),
    STEP_CMD(NULL, "glRotatef(i * 45, 0, 0, 1)"),
    STEP_CMD(NULL, "glTranslatef(2, 0, 0)"),
    STEP_CMD(NULL, "glutSolidCube(1)"),
    STEP_CMD(NULL, "glPopMatrix()"),
    STEP_APPEND(NULL,
        "// Close the loop; the body now produces a ring of eight cubes.",
        "}"),
    STEP_NOTE(
        "// Loop expressions can also use sin(i), cos(i), and the other math built-ins."),
    STEP_SENTINEL,
};

/* "Waves & Easing" - sawtooth, triangle, sine and smoothstep, each built from
 * the one before and all sharing one 3-second period, so the lanes can be
 * compared. The locked loop is the plot:
 *
 *      x = -4 ............... 2   ball
 *   saw    /|  /|  /             o    the last point of the loop is "now";
 *   tri   /\  /\  /              o    the ball outside the loop reuses the
 *   ...                               value that point left behind
 *
 * so the learner types one formula and one vertex per lane, and a ball that sat
 * still starts to move. time runs ahead of t instead of behind it because fmod
 * of a negative time is negative, and t starts at 0.
 *
 * No opening NOTE: it would land below the scaffold, which is taller than the
 * code panel, so the scaffold's own comment introduces the plot. */
static const char *const g_tutorial_waves_cfg[] = {
    "// @cfg view_mode = RENDER3D_VIEW_2D",
    "// @cfg auto_time = 1",
    "// @cfg grid = GRID_THEME_OFF",
    "// @cfg axes = AXES_THEME_OFF",
    "// @cfg vertex_labels = OVERLAY_VERTEX_LABEL_OFF",
    "// @cfg vertex_points = 0",
    "// @cfg vertex_outlines = 0",
    NULL,
};

static const char *const g_tutorial_waves_setup[] = {
    "static float x, time, saw, tri, wave, ease",
    "display() {",
    "// Four lanes, four balls, each waiting for a number that moves between 0 and 1.",
    "// The loop plots 121 moments, 0.05 seconds apart; the last one is now.",
    "glPointSize(3)",
    "glBegin(GL_POINTS)",
    "for(i, 0, 121) {",
    "x = i * 0.05 - 4",
    "time = t + i * 0.05",
    "glColor3f(1, 0.35, 0.2)",
    "// @anchor sawtooth",
    "glColor3f(1, 0.85, 0.15)",
    "// @anchor triangle",
    "glColor3f(0.1, 0.95, 0.85)",
    "// @anchor sine",
    "glColor3f(0.15, 0.55, 1)",
    "// @anchor smoothstep",
    "}",
    "glEnd()",
    "// One ball per lane, at the value the last point left behind.",
    "glPointSize(14)",
    "glBegin(GL_POINTS)",
    "glColor3f(1, 0.35, 0.2)",
    "glVertex2f(2.2, saw + 1.75)",
    "glColor3f(1, 0.85, 0.15)",
    "glVertex2f(2.2, tri + 0.25)",
    "glColor3f(0.1, 0.95, 0.85)",
    "glVertex2f(2.2, wave - 1.25)",
    "glColor3f(0.15, 0.55, 1)",
    "glVertex2f(2.2, ease - 2.75)",
    "glEnd()",
    "}",
    NULL,
};

static const TutorialStep g_tutorial_waves_steps[] = {
    STEP_AT(NULL,
        "// Sawtooth: fmod is the remainder, so this climbs for 3 seconds and snaps back. Dividing by 3 makes it 0 to 1.",
        "saw = fmod(time, 3) / 3",
        "sawtooth"),
    STEP_AT(NULL,
        "// Plot it. The red ball rides the value: a steady climb, then a jump. Good for anything that starts over.",
        "glVertex2f(x, saw + 1.75)",
        "sawtooth"),
    STEP_AT(NULL,
        "// Triangle: fold the sawtooth. abs turns its second half into the way back, so nothing jumps.",
        "tri = 1 - abs(2 * saw - 1)",
        "triangle"),
    STEP_AT(NULL,
        "// Plot it. There and back at one speed, with a hard turn at each end, like a ball between two walls.",
        "glVertex2f(x, tri + 0.25)",
        "triangle"),
    STEP_AT(NULL,
        "// Sine: one climb of the sawtooth is one full turn, TAU. cos runs 1 to -1, so half of it and a flip give 0 to 1.",
        "wave = 0.5 - 0.5 * cos(TAU * saw)",
        "sine"),
    STEP_AT(NULL,
        "// Plot it. The same trip in the same time, but it slows into each turn, like a swing.",
        "glVertex2f(x, wave - 1.25)",
        "sine"),
    STEP_AT("ease", NULL,
        "ease = smoothstep(0.2, 0.8, saw)",
        "smoothstep"),
    STEP_AT(NULL,
        "// Plot it. smoothstep is no wave: it eases the value it is given. The climb is soft now, but the sawtooth still jumps.",
        "glVertex2f(x, ease - 2.75)",
        "smoothstep"),
    STEP_NOTE_AT(
        "// 0.2 and 0.8 are its edges: 0 below the first, 1 above the second, a soft S between. So the ball also rests at each end.",
        "ease"),
    STEP_EDIT(
        "// Give it the triangle instead: change saw to tri. Now it eases both ways, and nothing jumps.",
        "ease = smoothstep(0.2, 0.8, tri)",
        "ease"),
    STEP_NOTE(
        "// Use them as the blend in lerp(from, to, v): sawtooth to restart, triangle for steady, sine to swing, smoothstep to rest."),
    STEP_SENTINEL,
};

static const char *const g_tutorial_line_stipple_cfg[] = {
    "// @cfg view_mode = RENDER3D_VIEW_2D",
    NULL,
};

static const TutorialStep g_tutorial_line_stipple_steps[] = {
    STEP_APPEND(NULL,
        "// Enable patterned line rasterization.",
        "glEnable(GL_LINE_STIPPLE)"),
    STEP_APPEND(NULL,
        "// Thicken the line so the pattern is easy to see.",
        "glLineWidth(2)"),
    STEP_APPEND(NULL,
        "// Each bit of the 16-bit mask covers one pixel: 1 draws, 0 skips.",
        "glLineStipple(1, 0x00FF)"),
    STEP_APPEND(NULL,
        "// Draw a closed outline whose edges all use the stipple mask.",
        "glBegin(GL_LINE_LOOP)"),
    STEP_CMD(NULL, "glVertex3f(-2, -2, 0)"),
    STEP_CMD(NULL, "glVertex3f(2, -2, 0)"),
    STEP_CMD(NULL, "glVertex3f(2, 2, 0)"),
    STEP_CMD(NULL, "glVertex3f(-2, 2, 0)"),
    STEP_APPEND(NULL,
        "// Close the loop and inspect the repeated dash pattern.",
        "glEnd()"),
    STEP_NOTE(
        "// 0x00FF draws dashes (eight on / eight off); 0xAAAA draws dots. A first argument of 2 makes each bit cover two pixels."),
    STEP_SENTINEL,
};

static const char *const g_tutorial_blending_cfg[] = {
    "// @cfg view_mode = RENDER3D_VIEW_2D",
    NULL,
};

static const TutorialStep g_tutorial_blending_steps[] = {
    STEP_APPEND(NULL,
        "// Enable blending so alpha can mix new fragments with the image behind.",
        "glEnable(GL_BLEND)"),
    STEP_APPEND(NULL,
        "// Use the standard source-alpha transparency equation.",
        "glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA)"),
    STEP_APPEND(NULL,
        "// Choose a half-transparent warm red for the first quad.",
        "glColor4f(1, 0.3, 0.2, 0.5)"),
    STEP_APPEND(NULL,
        "// Draw the first translucent square.",
        "glBegin(GL_QUADS)"),
    STEP_CMD(NULL, "glVertex3f(-3, -2, 0)"),
    STEP_CMD(NULL, "glVertex3f(1, -2, 0)"),
    STEP_CMD(NULL, "glVertex3f(1, 2, 0)"),
    STEP_CMD(NULL, "glVertex3f(-3, 2, 0)"),
    STEP_CMD(NULL, "glEnd()"),
    STEP_APPEND(NULL,
        "// Switch to half-transparent blue for an overlapping quad.",
        "glColor4f(0.2, 0.4, 1, 0.5)"),
    STEP_CMD(NULL, "glBegin(GL_QUADS)"),
    STEP_CMD(NULL, "glVertex3f(-1, -1, 0)"),
    STEP_CMD(NULL, "glVertex3f(3, -1, 0)"),
    STEP_CMD(NULL, "glVertex3f(3, 3, 0)"),
    STEP_CMD(NULL, "glVertex3f(-1, 3, 0)"),
    STEP_APPEND(NULL,
        "// Close the second quad and inspect the mixed overlap.",
        "glEnd()"),
    STEP_NOTE(
        "// glBlendFunc chooses how source and destination colors contribute to each pixel."),
    STEP_SENTINEL,
};

static const char *const g_tutorial_depth_mask_setup[] = {
    "display() {",
    "// These locked lines are the minimal lit pipeline from the Lighting Basics tutorial.",
    "glEnable(GL_DEPTH_TEST)",
    "glEnable(GL_LIGHTING)",
    "glEnable(GL_LIGHT0)",
    "glEnable(GL_COLOR_MATERIAL)",
    "glColor3f(0.8, 0.7, 0.3)",
    "}",
    NULL,
};

/* Nested spheres, because the mistake has to be visible for the fix to mean
 * anything. A translucent object drawn AFTER everything it covers looks the
 * same with depth writes on or off; only something drawn later, behind it,
 * shows the difference. The large sphere encloses the small one, so with
 * depth writes on the small one fails the depth test everywhere, from every
 * angle, and splicing glDepthMask(GL_FALSE) in brings the whole thing back. */
static const TutorialStep g_tutorial_depth_mask_steps[] = {
    STEP_APPEND(NULL,
        "// Draw opaque geometry first: a cube, which later blending will tint but not erase.",
        "glutSolidCube(1)"),
    STEP_CMD(NULL, "glEnable(GL_BLEND)"),
    STEP_CMD(NULL, "glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA)"),
    STEP_CMD(NULL, "glColor4f(0.4, 0.8, 1, 0.4)"),
    STEP_APPEND("outer",
        "// Wrap the cube in a large translucent blue sphere.",
        "glutSolidSphere(1.8, 32, 24)"),
    STEP_CMD(NULL, "glColor4f(1, 0.3, 0.2, 0.5)"),
    STEP_APPEND(NULL,
        "// Now draw a smaller red sphere between the two.",
        "glutSolidSphere(1.2, 32, 24)"),
    STEP_NOTE(
        "// No red sphere: the blue one wrote depth in front of it, so every red fragment failed the depth test."),
    STEP_AT(NULL,
        "// Go back above the blue sphere and stop translucent fragments from writing depth.",
        "glDepthMask(GL_FALSE)",
        "outer"),
    STEP_NOTE(
        "// Now both spheres show. They still test against the opaque cube, but no longer hide each other."),
    STEP_APPEND(NULL,
        "// Restore depth writes for whatever is drawn next.",
        "glDepthMask(GL_TRUE)"),
    STEP_NOTE(
        "// Translucent objects usually render last, with depth testing on and depth writes off."),
    STEP_SENTINEL,
};

static const char *const g_tutorial_fog_cfg[] = {
    "// @cfg backdrop = RENDER3D_BACKDROP_STARS",
    /* Eight dense toruses - see g_tutorial_dense_solid_cfg. */
    "// @cfg vertex_points = 0",
    "// @cfg vertex_outlines = 0",
    NULL,
};

/* Fog strength is measured from the EYE, so the camera distance and the fog
 * density are one setting: at the old 16 units with density 0.1, EXP2 left even
 * the NEAREST ring ~8% visible, so the whole tunnel came out uniformly fogged
 * and the closing NOTE described a gradient nobody could see. From 11 units at
 * density 0.05 the near ring stays ~74% visible and the deepest ~9%. The yaw
 * stays oblique on purpose - this is the one tutorial whose geometry recedes
 * along Z, and looking straight down the tunnel stacks the rings concentrically
 * instead of showing them as a receding row. */
static const char *const g_tutorial_fog_setup[] = {
    "display() {",
    "glTranslatef(0.0f, 0.0f, -11.00f); // @camera dist",
    "glRotatef(10.0f, 1.0f, 0.0f, 0.0f); // @camera rx",
    "glRotatef(22.0f, 0.0f, 1.0f, 0.0f); // @camera ry",
    "glTranslatef(0.0f, 0.0f, 0.0f); // @camera pan",
    "// Depth testing so the near rings occlude the ones behind them.",
    "glEnable(GL_DEPTH_TEST)",
    "// A locked row of toruses receding away from the camera.",
    "// @anchor draw",
    "for(i, 0, 8) {",
    "  glPushMatrix()",
    "  glTranslatef(0, 0, -i * 3)",
    "  glutSolidTorus(0.5, 1.5, 16, 24)",
    "  glPopMatrix()",
    "}",
    "}",
    NULL,
};

static const TutorialStep g_tutorial_fog_steps[] = {
    STEP_AT(NULL,
        "// Enable fixed-function fog before the locked torus drawing.",
        "glEnable(GL_FOG)", "draw"),
    STEP_AT(NULL,
        "// EXP2 fog grows smoothly with the square of eye-space distance.",
        "glFogi(GL_FOG_MODE, GL_EXP2)", "draw"),
    STEP_AT(NULL,
        "// Set how quickly distant geometry disappears into the fog.",
        "glFogf(GL_FOG_DENSITY, 0.05)", "draw"),
    STEP_AT(NULL,
        "// Match the fog color to the glClearColor background so distant rings melt into it.",
        "glFogfv(GL_FOG_COLOR, 0.1, 0.1, 0.1, 1)", "draw"),
    STEP_NOTE(
        "// The nearest torus stays clear while each deeper torus fades farther into the scene."),
    STEP_SENTINEL,
};

/* d MUST stay 0 here: the sphere below has radius 1, so the plane y + 1 = 0
 * this tutorial used to define is exactly tangent to its south pole and clips
 * nothing at all - the lesson rendered as an untouched sphere. y = 0 cuts
 * through the center, which is what the step text promises. */
static const TutorialStep g_tutorial_clip_planes_steps[] = {
    STEP_APPEND(NULL,
        "// Define plane 0 as y = 0; the half-space above it is kept.",
        "glClipPlane(GL_CLIP_PLANE0, 0, 1, 0, 0)"),
    STEP_APPEND(NULL,
        "// Enable that plane so it clips every later primitive.",
        "glEnable(GL_CLIP_PLANE0)"),
    STEP_APPEND(NULL,
        "// Draw a sphere and watch the plane slice away its lower half.",
        "glutSolidSphere(1, 48, 32)"),
    STEP_NOTE(
        "// The kept side satisfies ax + by + cz + d >= 0; editing the plane shows its guide disc."),
    STEP_SENTINEL,
};

static const char *const g_tutorial_materials_setup[] = {
    "display() {",
    "// These locked lines are the minimal lit pipeline from the Lighting Basics tutorial.",
    "glEnable(GL_DEPTH_TEST)",
    "glEnable(GL_LIGHTING)",
    "glEnable(GL_LIGHT0)",
    "}",
    NULL,
};

static const TutorialStep g_tutorial_materials_steps[] = {
    STEP_APPEND(NULL,
        "// Set the front face's diffuse response to a warm red. C wants an array here; the app wraps your four numbers in one.",
        "glMaterialfv(GL_FRONT, GL_DIFFUSE, 0.8, 0.2, 0.2, 1)"),
    STEP_APPEND(NULL,
        "// Give highlights a bright white specular color.",
        "glMaterialfv(GL_FRONT, GL_SPECULAR, 1, 1, 1, 1)"),
    STEP_APPEND(NULL,
        "// A higher shininess exponent makes the highlight tighter.",
        "glMaterialf(GL_FRONT, GL_SHININESS, 40)"),
    STEP_APPEND(NULL,
        "// Draw a dense sphere so its specular highlight reads smoothly.",
        "glutSolidSphere(1, 48, 32)"),
    STEP_NOTE(
        "// glColorMaterial is convenient; glMaterial gives diffuse and specular independent control."),
    STEP_SENTINEL,
};

static const char *const g_tutorial_shade_model_setup[] = {
    "display() {",
    "// These locked lines are the minimal lit pipeline from the Lighting Basics tutorial.",
    "glEnable(GL_DEPTH_TEST)",
    "glEnable(GL_LIGHTING)",
    "glEnable(GL_LIGHT0)",
    "glEnable(GL_COLOR_MATERIAL)",
    "glColor3f(0.75, 0.78, 0.85)",
    "}",
    NULL,
};

/* A flat quad cannot show the difference between GL_FLAT and GL_SMOOTH - the
 * two agree exactly on a single-normal polygon, which is why the old combined
 * tutorial demonstrated nothing. The comparison needs curvature the shading
 * can either hide or expose, so this draws a COARSE sphere (16x12: few enough
 * facets that flat shading reads as an obvious faceted hull, dense enough that
 * smooth shading reads as round). The lesson is the before/after on the SAME
 * geometry: the sphere is drawn first under the default GL_SMOOTH, then a
 * label-placement step splices glShadeModel(GL_FLAT) in above it. */
static const TutorialStep g_tutorial_shade_model_steps[] = {
    STEP_APPEND("sphere_draw",
        "// Draw a coarse sphere - few enough facets to count, under the default GL_SMOOTH.",
        "glutSolidSphere(1.4, 16, 12)"),
    STEP_NOTE(
        "// GL_SMOOTH interpolates the per-vertex lighting across each facet, so the seams disappear."),
    STEP_AT(NULL,
        "// Now go back above the sphere and switch the shade model to flat.",
        "glShadeModel(GL_FLAT)", "sphere_draw"),
    STEP_NOTE(
        "// One lighting result per facet: identical geometry, but the hull's facets are now visible."),
    STEP_NOTE(
        "// GL_FLAT takes that result from the polygon's provoking vertex - shading, not tessellation, changed."),
    STEP_SENTINEL,
};

static const char *const g_tutorial_normals_setup[] = {
    "display() {",
    "glTranslatef(0.0f, 0.0f, -9.00f); // @camera dist",
    "glRotatef(25.0f, 1.0f, 0.0f, 0.0f); // @camera rx",
    "glRotatef(0.0f, 0.0f, 1.0f, 0.0f); // @camera ry",
    "glTranslatef(0.0f, 0.0f, 0.0f); // @camera pan",
    "// These locked lines are the minimal lit pipeline from the Lighting Basics tutorial.",
    "glEnable(GL_DEPTH_TEST)",
    "glEnable(GL_LIGHTING)",
    "glEnable(GL_LIGHT0)",
    "glEnable(GL_COLOR_MATERIAL)",
    "glColor3f(0.75, 0.78, 0.85)",
    "}",
    NULL,
};

/* Normals alone, no shade model in sight. The point a single lit quad cannot
 * make is that a normal is SUPPLIED data rather than something derived from
 * the vertices, so the lesson draws two geometrically identical quads side by
 * side and gives them different normals. GL_LIGHT0 in the DEFAULT theme is
 * directional from (2, 4, 5), so the diffuse term is about 0.75 for the +Z
 * quad and 0.21 for the tilted one - visibly dimmer without going black.
 *
 * The overlay scope MUST be widened to WHOLE_SCENE before the normal-vector
 * overlay goes on. edit_overlays' normal-arrow pass honors cursor_overlay_scope
 * like every other overlay, so under the CFG_DEFAULT_OVERLAY_SCOPE
 * (LAST_INSTANCE) it would arrow only the cursor's own block - and the whole
 * lesson is the SIDE-BY-SIDE comparison of two blocks' normals. Turning the
 * overlay on is a REQUIRE_KEY rather than a SET so the learner presses the
 * binding themselves; the comment interpolates it from keymap.h via
 * KM_KEY/KM_MODS instead of spelling out a key that a rebind would falsify.
 *
 * The camera's YAW is 0 so the pair being compared sits symmetric on screen,
 * and its PITCH is 25 because head-on both normals point near the eye and
 * their overlay arrows foreshorten to dots. Neither angle affects the
 * brightness: the light is placed after the camera transform, so it is fixed
 * in world space and only the authored normals decide the diffuse term. */
static const TutorialStep g_tutorial_normals_steps[] = {
    STEP_APPEND(NULL,
        "// Open a quad batch for the first lit surface.",
        "glBegin(GL_QUADS)"),
    STEP_APPEND(NULL,
        "// Point this face's normal along +Z, toward the side the light comes from.",
        "glNormal3f(0, 0, 1)"),
    STEP_CMD(NULL, "glVertex3f(-3.2, -1.5, 0)"),
    STEP_CMD(NULL, "glVertex3f(-0.2, -1.5, 0)"),
    STEP_CMD(NULL, "glVertex3f(-0.2, 1.5, 0)"),
    STEP_CMD(NULL, "glVertex3f(-3.2, 1.5, 0)"),
    STEP_CMD(NULL, "glEnd()"),
    STEP_NOTE(
        "// A normal is per-vertex state: every vertex after it uses it until the next glNormal3f."),
    STEP_APPEND(NULL,
        "// Start a second quad, the same size and in the same plane as the first.",
        "glBegin(GL_QUADS)"),
    STEP_APPEND(NULL,
        "// Tilt only its normal away from the light - the geometry stays flat-on.",
        "glNormal3f(-0.8, 0, 0.6)"),
    STEP_CMD(NULL, "glVertex3f(0.2, -1.5, 0)"),
    STEP_CMD(NULL, "glVertex3f(3.2, -1.5, 0)"),
    STEP_CMD(NULL, "glVertex3f(3.2, 1.5, 0)"),
    STEP_CMD(NULL, "glVertex3f(0.2, 1.5, 0)"),
    STEP_CMD(NULL, "glEnd()"),
    STEP_SET_QUIET_SYM("vertex_labels", "OVERLAY_VERTEX_LABEL_OFF"),
    STEP_SET_QUIET_SYM("overlay_scope", "OVERLAY_SCOPE_WHOLE_SCENE"),
    STEP_REQUIRE_KEY(NULL,
        "// " PRESS_NORMALS " to draw the normal-vector overlay for every face in the scene.",
        "normal_vectors", 1,
        KM_KEY(GLR_NORMAL_VECTORS), KM_MODS(GLR_NORMAL_VECTORS), 0),
    STEP_NOTE(
        "// Same geometry, different normals, different brightness - lighting reads the normal, not the vertices."),
    STEP_NOTE(
        "// Leave glNormal3f out and a face keeps whatever normal came before. Config -> GEOMETRY -> Auto-normals can write the missing ones for you."),
    STEP_SENTINEL,
};

/* The DEFAULT theme is load-bearing, not decoration. Its GL_LIGHT0 key is
 * directional, from the +Z side of the scene (the theme stores direction
 * (2, 4, 5, 0)), so the authored +Z normal faces the light but is not
 * perfectly aligned with it. The clockwise quad is classified as back-facing;
 * two-sided lighting reverses its normal to -Z, which removes the diffuse
 * term and leaves only ambient light on the visible face. */
static const char *const g_tutorial_two_sided_cfg[] = {
    "// @cfg light_theme = LIGHT_THEME_DEFAULT",
    NULL,
};

static const char *const g_tutorial_two_sided_setup[] = {
    "display() {",
    "glTranslatef(0.0f, 0.0f, -8.00f); // @camera dist",
    "glRotatef(12.0f, 1.0f, 0.0f, 0.0f); // @camera rx",
    "glRotatef(0.0f, 0.0f, 1.0f, 0.0f); // @camera ry",
    "glTranslatef(0.0f, 0.0f, 0.0f); // @camera pan",
    "// These locked lines are the minimal lit pipeline from the Lighting Basics tutorial.",
    "glEnable(GL_DEPTH_TEST)",
    "glEnable(GL_LIGHTING)",
    "glEnable(GL_LIGHT0)",
    "glEnable(GL_COLOR_MATERIAL)",
    "glColor3f(0.75, 0.78, 0.85)",
    "}",
    NULL,
};

/* "Two-Sided Lighting" - the classic winding-vs-normal trap.
 *
 * GL_LIGHT_MODEL_TWO_SIDE tells GL to light back-facing polygons with the
 * back material and a reversed normal. Which side is "back" comes from
 * window-space winding under the active glFrontFace, never from the normal -
 * so this quad, wound clockwise while glFrontFace is still the default
 * GL_CCW, is back-facing. The DEFAULT theme's directional key light comes
 * from the (2, 4, 5) direction; reversing the authored +Z normal to -Z makes
 * its diffuse dot product negative, leaving only ambient light on the visible
 * face.
 *
 * Two-sided lighting is what makes the mistake visible at all - with the
 * default GL_FALSE the back face would be lit through the unflipped normal
 * and look perfectly correct, which is the closing note.
 *
 * The middle of the lesson is a diagnosis in the order a learner would
 * actually try it: a dark lit surface looks like a normal problem, so the
 * normal is checked FIRST and cleared. That check is a STEP_NOTE_AT: it
 * parks the cursor back on the glNormal3f row, so the focused normal guide
 * prints that row's `n=(0.00, 0.00, 1.00)` at the vertex and draws the arrow.
 * The guide step has to come before the light and winding REQUIRE_KEY steps:
 * each of those appends its instruction at the document tail and moves the
 * cursor there. Only once the normal is exonerated does the winding overlay
 * name the real culprit.
 *
 * Both overlays are REQUIRE_KEY rather than SET so the learner presses the
 * binding themselves, and the comments interpolate it from keymap.h instead
 * of spelling out a key a rebind would falsify.
 *
 * The winding overlay is the evidence step, but it replaces the program's own
 * shading with its green/red fill, so it is switched back off before the fix:
 * the payoff of the STEP_AT is the brightness change, and an overlay covering
 * the geometry would hide exactly that. */
static const TutorialStep g_tutorial_two_sided_steps[] = {
    STEP_APPEND(NULL,
        "// Light both sides of every polygon - back faces get the reversed normal.",
        "glLightModeli(GL_LIGHT_MODEL_TWO_SIDE, GL_TRUE)"),
    STEP_APPEND("quad_begin",
        "// Open a quad batch for a square sheet near the center of the view.",
        "glBegin(GL_QUADS)"),
    STEP_NOTE(
        "// Give the sheet a +Z normal, facing the default key light."),
    STEP_CMD("normal_row",
        "glNormal3f(0, 0, 1)"),
    STEP_APPEND(NULL,
        "// Now walk the corners CLOCKWISE on screen: bottom-left, up, right, down.",
        "glVertex3f(-1.8, -1.8, 0)"),
    STEP_CMD(NULL, "glVertex3f(-1.8, 1.8, 0)"),
    STEP_CMD(NULL, "glVertex3f(1.8, 1.8, 0)"),
    STEP_CMD(NULL, "glVertex3f(1.8, -1.8, 0)"),
    STEP_CMD(NULL, "glEnd()"),
    STEP_NOTE(
        "// The +Z normal faces the key light, yet the sheet receives no diffuse light - only ambient reaches it."),
    STEP_NOTE("// The normal is the first suspect - place the cursor on the glNormal3f row to read the focused normal guide."),
    STEP_NOTE_AT(
        "// The guide reads n=(0.00, 0.00, 1.00) - the authored normal faces the key light, so it is not the problem.",
        "normal_row"),
    STEP_REQUIRE_KEY(NULL,
        "// The normal is right; verify the key-light direction. Press %s to show the light indicators.",
        "light_indicators", 1,
        KM_KEY(GLR_LIGHT_INDICATORS), KM_MODS(GLR_LIGHT_INDICATORS), 0),
    STEP_REQUIRE_KEY(NULL,
        "// The key-light direction looks right; inspect GL's front/back classification. " PRESS_WINDING " to show the winding overlay.",
        "winding", 1,
        KM_KEY(GLR_WINDING_VIEW), KM_MODS(GLR_WINDING_VIEW), 0),
    STEP_NOTE(
        "// Red means back-facing. With the default GL_CCW rule, clockwise vertices make this the back face."),
    STEP_NOTE(
        "// Two-sided lighting reverses the back-face normal to -Z, opposite the key-light direction, so the diffuse term is zero."),
    STEP_REQUIRE_KEY(NULL,
        "// " PRESS_WINDING " to hide the winding overlay.",
        "winding", 0,
        KM_KEY(GLR_WINDING_VIEW), KM_MODS(GLR_WINDING_VIEW), 0),
    STEP_NOTE(
        "// From the other side, the same clockwise order appears counter-clockwise, so GL classifies it as front-facing and uses the authored +Z normal."),
    STEP_AT(NULL,
        "// Go back above the quad and tell GL that clockwise winding is front-facing.",
        "glFrontFace(GL_CW)", "quad_begin"),
    STEP_NOTE(
        "// Same vertices, same normal, same key light - the visible face is front-facing now, so it receives the diffuse contribution."),
    STEP_NOTE(
        "// Winding determines front/back classification; the normal supplies the lighting direction."),
    STEP_NOTE(
        "// Without GL_LIGHT_MODEL_TWO_SIDE, GL would use the authored +Z normal even for this back face, so the winding mistake would appear lit."),
    STEP_SENTINEL,
};

/* Camera-only scaffold: the whole lesson is "compare these two triangles", and
 * the shared pose's 30-degree yaw pushed the right-hand one further from the
 * eye, so two identical triangles rendered visibly different sizes. Yaw 0
 * makes the pair symmetric on screen; nothing is preloaded into the document. */
static const char *const g_tutorial_culling_setup[] = {
    "display() {",
    "glTranslatef(0.0f, 0.0f, -9.00f); // @camera dist",
    "glRotatef(20.0f, 1.0f, 0.0f, 0.0f); // @camera rx",
    "glRotatef(0.0f, 0.0f, 1.0f, 0.0f); // @camera ry",
    "glTranslatef(0.0f, 0.0f, 0.0f); // @camera pan",
    "}",
    NULL,
};

static const TutorialStep g_tutorial_culling_steps[] = {
    STEP_APPEND(NULL,
        "// Enable face culling so back-facing polygons are discarded.",
        "glEnable(GL_CULL_FACE)"),
    STEP_CMD(NULL, "glCullFace(GL_BACK)"),
    STEP_APPEND(NULL,
        "// Declare counter-clockwise vertices to be the front-facing order.",
        "glFrontFace(GL_CCW)"),
    STEP_APPEND(NULL,
        "// Draw a counter-clockwise triangle on the left.",
        "glBegin(GL_TRIANGLES)"),
    STEP_CMD(NULL, "glVertex3f(-4, -2, 0)"),
    STEP_CMD(NULL, "glVertex3f(0, -2, 0)"),
    STEP_CMD(NULL, "glVertex3f(-2, 2, 0)"),
    STEP_CMD(NULL, "glEnd()"),
    STEP_APPEND(NULL,
        "// Draw the right triangle clockwise; back-face culling hides it.",
        "glBegin(GL_TRIANGLES)"),
    STEP_CMD(NULL, "glVertex3f(0, -2, 0)"),
    STEP_CMD(NULL, "glVertex3f(2, 2, 0)"),
    STEP_CMD(NULL, "glVertex3f(4, -2, 0)"),
    STEP_CMD(NULL, "glEnd()"),
    STEP_REQUIRE_KEY(NULL,
        "// " PRESS_WINDING " to show the winding-direction overlay.",
        "winding", 1,
        KM_KEY(GLR_WINDING_VIEW), KM_MODS(GLR_WINDING_VIEW), 0),
    STEP_NOTE(
        "// Green is front-facing, red is back-facing. The overlay shows the red one even though culling hides it."),
    STEP_NOTE(
        "// Reverse the vertex order or glFrontFace mode to decide which side survives culling."),
    STEP_SENTINEL,
};

/* "Wireframe & Polygon Offset" - the classic outlined solid. Like Depth Mask,
 * it draws the mistake first: the same sphere filled and then as lines sits at
 * equal depth, so the outline comes out broken, and the two label-targeted
 * steps repair it above the geometry that is already there. The FILL is what
 * gets offset (away from the eye) rather than the lines (toward it), because
 * that leaves the lines at their true depth. Vertex overlays are off: the
 * app's own outlines would hide the very lines the lesson is about. */
static const char *const g_tutorial_wireframe_setup[] = {
    "display() {",
    "// These locked lines are the minimal lit pipeline from the Lighting Basics tutorial.",
    "glEnable(GL_DEPTH_TEST)",
    "glEnable(GL_LIGHTING)",
    "glEnable(GL_LIGHT0)",
    "glEnable(GL_COLOR_MATERIAL)",
    "glColor3f(0.9, 0.6, 0.2)",
    "}",
    NULL,
};

static const TutorialStep g_tutorial_wireframe_steps[] = {
    STEP_APPEND("fill",
        "// Draw a filled sphere first.",
        "glutSolidSphere(1.4, 16, 12)"),
    STEP_APPEND(NULL,
        "// Draw polygons as outlines from here on: GL_LINE traces their edges instead of filling them.",
        "glPolygonMode(GL_FRONT_AND_BACK, GL_LINE)"),
    STEP_APPEND(NULL,
        "// Turn lighting off so the lines keep one flat, dark color.",
        "glDisable(GL_LIGHTING)"),
    STEP_CMD(NULL, "glColor3f(0.1, 0.1, 0.1)"),
    STEP_APPEND(NULL,
        "// Draw the same sphere again, this time as a wireframe.",
        "glutSolidSphere(1.4, 16, 12)"),
    STEP_NOTE(
        "// The outline is patchy: lines and fill share one depth and the depth test picks a winner per pixel (z-fighting)."),
    STEP_AT(NULL,
        "// Go back above the filled sphere and let filled polygons shift their depth.",
        "glEnable(GL_POLYGON_OFFSET_FILL)", "fill"),
    STEP_AT(NULL,
        "// Positive values push the fill slightly away from you; the lines stay where they are.",
        "glPolygonOffset(1, 1)", "fill"),
    STEP_NOTE(
        "// Same geometry, clean outline: only the fill's depth moved, not its position."),
    STEP_APPEND(NULL,
        "// Go back to filled polygons for whatever is drawn next.",
        "glPolygonMode(GL_FRONT_AND_BACK, GL_FILL)"),
    STEP_SENTINEL,
};

/* "Stencil Masks" - two passes: a hidden sphere stamps 1 into the stencil
 * buffer, then a teapot wider than it draws only where the 1s are. The stamp
 * leaves nothing on screen, so the stencil view is switched on for one step to
 * show it. The web build cannot read the stencil buffer back and refuses that
 * setting, so the step is native-only; the commands work in both. */
static const char *const g_tutorial_stencil_setup[] = {
    "display() {",
    "// These locked lines are the minimal lit pipeline from the Lighting Basics tutorial.",
    "glEnable(GL_DEPTH_TEST)",
    "glEnable(GL_LIGHTING)",
    "glEnable(GL_LIGHT0)",
    "glEnable(GL_COLOR_MATERIAL)",
    "glColor3f(0.8, 0.7, 0.3)",
    "}",
    NULL,
};

static const TutorialStep g_tutorial_stencil_steps[] = {
    STEP_NOTE(
        "// The stencil buffer holds one small number per pixel. One pass writes a mask into it; a later pass draws only where it matches."),
    STEP_APPEND(NULL,
        "// Start every frame with an empty mask: 0 at every pixel.",
        "glClear(GL_STENCIL_BUFFER_BIT)"),
    STEP_CMD(NULL, "glEnable(GL_STENCIL_TEST)"),
    STEP_APPEND(NULL,
        "// Pass 1: always pass the test. 1 is the reference value; 0xFF means use all eight bits.",
        "glStencilFunc(GL_ALWAYS, 1, 0xFF)"),
    STEP_APPEND(NULL,
        "// Where a fragment passes, replace the stored number with that reference.",
        "glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE)"),
    STEP_APPEND(NULL,
        "// Hide the mask shape itself: no color writes, no depth writes.",
        "glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE)"),
    STEP_CMD(NULL, "glDepthMask(GL_FALSE)"),
    STEP_APPEND(NULL,
        "// Draw the mask. Nothing appears, but the pixels it covers now hold 1.",
        "glutSolidSphere(1, 32, 24)"),
#if !defined(__EMSCRIPTEN__)
    STEP_SET(NULL,
        "// The stencil view tints the pixels that hold a 1. It is an app setting, not part of the program.",
        "stencil_view", 1),
    STEP_SET_QUIET("stencil_view", 0),
#endif
    STEP_APPEND(NULL,
        "// Turn color and depth writes back on.",
        "glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE)"),
    STEP_CMD(NULL, "glDepthMask(GL_TRUE)"),
    STEP_APPEND(NULL,
        "// Pass 2: draw only where the stored number equals 1.",
        "glStencilFunc(GL_EQUAL, 1, 0xFF)"),
    STEP_APPEND(NULL,
        "// Draw a teapot wider than the mask.",
        "glutSolidTeapot(1)"),
    STEP_NOTE(
        "// The spout and handle are cut off at the circle. The mask is made of screen pixels, so it cuts what you see, not the geometry."),
    STEP_APPEND(NULL,
        "// Turn the test off so whatever comes next draws everywhere.",
        "glDisable(GL_STENCIL_TEST)"),
    STEP_SENTINEL,
};

static const char *const g_tutorial_bitmap_text_cfg[] = {
    "// @cfg auto_time = 1",
    NULL,
};

/* The anchor sits 1.5 units up so the text clears the size-2 cube's top face
 * (y = 1) by half a unit and still lands well inside the frame; at y = 2 the
 * label rendered against the top edge of the scene rect, detached from the
 * cube it annotates. */
static const TutorialStep g_tutorial_bitmap_text_steps[] = {
    STEP_APPEND(NULL,
        "// Draw a cube to give the label a visible scene reference.",
        "glutSolidCube(2)"),
    STEP_APPEND(NULL,
        "// Set the 3D raster anchor just above the cube.",
        "glRasterPos3f(0, 1.5, 0)"),
    STEP_APPEND(NULL,
        "// Format the live t clock into bitmap text at that raster position.",
        "label(\"t %f\", t)"),
    STEP_NOTE(
        "// label formats numbers with %f; its format text cannot contain parentheses, commas, or backslashes."),
    STEP_SENTINEL,
};

/* "Console Output" - sibling of Bitmap Text for the other formatted-text
 * primitive. label() draws in the scene at a raster position; console()
 * writes to the floating Console panel, so the lesson opens that panel
 * with a SET and never needs glRasterPos. A 6-wedge triangle fan is
 * the payload: each rim iteration prints ang/x/y, which also shows
 * that console is legal inside glBegin. Forced 2D so the fan reads
 * face-on under the shared tutorial pose. Call-depth indent is named
 * in the closing NOTE rather than demonstrated: that needs a function,
 * and Functions is still Advanced when this sits in Intermediate. */
static const char *const g_tutorial_console_output_cfg[] = {
    "// @cfg view_mode = RENDER3D_VIEW_2D",
    NULL,
};

static const TutorialStep g_tutorial_console_output_steps[] = {
    STEP_NOTE(
        "// console writes a formatted debug line to the Console panel rather than drawing text in the scene."),
    STEP_SET(NULL,
        "// The Console panel opens empty. Each console() command this frame adds a line.",
        "console_panel", 1),
    STEP_APPEND(NULL,
        "// A triangle fan shares one center. Open the batch.",
        "glBegin(GL_TRIANGLE_FAN)"),
    STEP_APPEND(NULL,
        "// Place the shared center at the origin.",
        "glVertex2f(0, 0)"),
    STEP_APPEND(NULL,
        "// Walk six wedges around the rim; i = 6 repeats the first rim point to close the fan.",
        "for(i, 0, 7) {"),
    STEP_APPEND(NULL,
        "// Place this rim vertex from its angle around the circle.",
        "glVertex2f(cos(i * TAU / 6) * 2, sin(i * TAU / 6) * 2)"),
    STEP_APPEND(NULL,
        "// Print this iteration's angle and position. console is legal inside glBegin.",
        "console(\"ang %f x %f y %f\", i * TAU / 6, cos(i * TAU / 6) * 2, sin(i * TAU / 6) * 2)"),
    STEP_APPEND(NULL,
        "// Close the loop.",
        "}"),
    STEP_APPEND(NULL,
        "// Close the batch to fill the fan.",
        "glEnd()"),
    STEP_NOTE(
        "// Each %f fills 6 characters. A value like -1.7-7 is short for -1.7e-7: round-off left where sin should be 0."),
    STEP_NOTE(
        "// The format text cannot contain parentheses, commas, or backslashes. Lines printed inside a function indent by call depth."),
    STEP_SENTINEL,
};

/* No camera-only scaffold here, unlike the other comparison tutorials: a
 * func-open step and a `setup` array are mutually exclusive (the validator
 * rejects the pair - func relocation would desync locked rows). So the three
 * spokes keep the shared yawed pose and render at slightly unequal sizes; the
 * ring radius stays at 2 so the spread stays small enough for that to read as
 * perspective rather than as three different spheres. */
static const TutorialStep g_tutorial_functions_steps[] = {
    STEP_NOTE(
        "// A named function packages reusable drawing commands and receives numeric arguments."),
    STEP_APPEND(NULL,
        "// Define spoke with one argument named a; function definitions come before scene calls.",
        "spoke(a) {"),
    STEP_APPEND(NULL,
        "// Isolate every spoke's local transforms.",
        "glPushMatrix()"),
    STEP_CMD(NULL, "glRotatef(a, 0, 0, 1)"),
    STEP_CMD(NULL, "glTranslatef(2, 0, 0)"),
    STEP_CMD(NULL, "glutSolidSphere(1, 8, 6)"),
    STEP_CMD(NULL, "glPopMatrix()"),
    STEP_APPEND(NULL,
        "// Close the function body.",
        "}"),
    STEP_APPEND(NULL,
        "// Call spoke at zero degrees.",
        "spoke(0)"),
    STEP_CMD(NULL, "spoke(120)"),
    STEP_CMD(NULL, "spoke(240)"),
    STEP_NOTE(
        "// The same function with different arguments draws the same geometry in more than one place."),
    STEP_SENTINEL,
};

static const char *const g_tutorial_conditionals_cfg[] = {
    "// @cfg auto_time = 1",
    NULL,
};

static const TutorialStep g_tutorial_conditionals_steps[] = {
    STEP_NOTE(
        "// An if block can select drawing state from a live expression such as sin(t)."),
    STEP_APPEND(NULL,
        "// Use green while the sine wave is high.",
        "if(sin(t) > 0.5) {"),
    STEP_CMD(NULL, "glColor3f(0.2, 1, 0.4)"),
    STEP_APPEND(NULL,
        "// else if asks a second question, but only when the first answer was no. Yellow covers the middle.",
        "} else if(sin(t) > -0.5) {"),
    STEP_CMD(NULL, "glColor3f(1, 0.8, 0.2)"),
    STEP_APPEND(NULL,
        "// A plain else catches everything that is left: red while the wave is low.",
        "} else {"),
    STEP_CMD(NULL, "glColor3f(1, 0.3, 0.2)"),
    STEP_APPEND(NULL,
        "// Close the conditional; its selected color remains current.",
        "}"),
    STEP_APPEND(NULL,
        "// Draw one cube whose color follows the wave: green, yellow, red, and back.",
        "glutSolidCube(2)"),
    STEP_NOTE(
        "// Exactly one of the three blocks runs each frame, and the color it sets stays current for later commands."),
    STEP_NOTE(
        "// Conditions combine with && (and), || (or), and ! (not)."),
    STEP_SENTINEL,
};

/* Camera-only scaffold (see g_tutorial_culling_setup): the three spheres are a
 * plot of A[0..2], so their sizes have to read as equal and their 3-unit pitch
 * as even - exactly what the shared pose's yaw destroys. */
static const char *const g_tutorial_scratch_arrays_setup[] = {
    "display() {",
    "glTranslatef(0.0f, 0.0f, -10.00f); // @camera dist",
    "glRotatef(18.0f, 1.0f, 0.0f, 0.0f); // @camera rx",
    "glRotatef(0.0f, 0.0f, 1.0f, 0.0f); // @camera ry",
    "glTranslatef(0.0f, 0.0f, 0.0f); // @camera pan",
    "}",
    NULL,
};

static const TutorialStep g_tutorial_scratch_arrays_steps[] = {
    STEP_NOTE(
        "// Scratch arrays A, B, and C hold 16 numbers each and need no declaration."),
    STEP_APPEND(NULL,
        "// Store three heights in the first slots of A.",
        "A[0] = 0"),
    STEP_CMD(NULL, "A[1] = 2"),
    STEP_CMD(NULL, "A[2] = 1"),
    STEP_APPEND(NULL,
        "// Loop over the three stored heights.",
        "for(i, 0, 3) {"),
    STEP_CMD(NULL, "glPushMatrix()"),
    STEP_CMD(NULL, "glTranslatef((i - 1) * 3, A[i], 0)"),
    STEP_CMD(NULL, "glutSolidSphere(1, 8, 6)"),
    STEP_CMD(NULL, "glPopMatrix()"),
    STEP_APPEND(NULL,
        "// Close the loop to reveal one sphere for each array element.",
        "}"),
    STEP_NOTE(
        "// Arrays pair naturally with loops; rand(i) can generate a repeatable value for each index."),
    STEP_SENTINEL,
};

/* Nested loops on a 5x5 grid, with continue skipping the diagonal and break
 * cutting each column short. The numbers matter: a 4x4 grid stopped at
 * `i + j > 4` drew exactly the same cubes with `continue` in place of `break`,
 * so the lesson could not show what break adds. Testing `==` for one cell per
 * column makes the difference the picture: continue would leave a one-cell hole,
 * break takes everything above it too. 5 is odd, so that cell is never on the
 * i == j diagonal, where continue would skip the test. Yaw 0 so the grid reads
 * square. */
static const char *const g_tutorial_nested_loops_setup[] = {
    "display() {",
    "glTranslatef(0.0f, 0.0f, -10.00f); // @camera dist",
    "glRotatef(18.0f, 1.0f, 0.0f, 0.0f); // @camera rx",
    "glRotatef(0.0f, 0.0f, 1.0f, 0.0f); // @camera ry",
    "glTranslatef(0.0f, 0.0f, 0.0f); // @camera pan",
    "}",
    NULL,
};

static const TutorialStep g_tutorial_nested_loops_steps[] = {
    STEP_NOTE(
        "// Nested loops walk a grid. break leaves the innermost loop; continue skips the rest of this iteration."),
    STEP_APPEND(NULL,
        "// Outer index i walks five columns, 0 through 4.",
        "for(i, 0, 5) {"),
    STEP_APPEND(NULL,
        "// Inner index j climbs 0 through 4 in each column.",
        "for(j, 0, 5) {"),
    STEP_APPEND(NULL,
        "// Skip the diagonal: continue leaves a one-cell hole and the column carries on.",
        "if(i == j) {"),
    STEP_CMD(NULL, "continue"),
    STEP_CMD(NULL, "}"),
    STEP_APPEND(NULL,
        "// Stop the column at the cell where i + j is 5: break drops everything above it too.",
        "if(i + j == 5) {"),
    STEP_CMD(NULL, "break"),
    STEP_CMD(NULL, "}"),
    STEP_CMD(NULL, "glPushMatrix()"),
    STEP_CMD(NULL, "glTranslatef((i - 2) * 1.2, (j - 2) * 1.2, 0)"),
    STEP_CMD(NULL, "glutSolidCube(0.7)"),
    STEP_CMD(NULL, "glPopMatrix()"),
    STEP_APPEND(NULL,
        "// Close the inner loop.",
        "}"),
    STEP_APPEND(NULL,
        "// Close the outer loop: one-cell holes on the diagonal, and a staircase where break cut the columns.",
        "}"),
    STEP_NOTE(
        "// break and continue always name the innermost enclosing loop in the same function body."),
    STEP_SENTINEL,
};

/* "Expressions & Motion" - the catalog's first lesson whose subject is
 * that every numeric argument is an expression. First Animation used t
 * inside one rotation; this shows oscillation, a phase offset, and names
 * the other built-ins If & Conditionals will assume. Unlit: Lighting
 * Basics has not run yet when this sits in the Beginner band. */
static const char *const g_tutorial_expressions_cfg[] = {
    "// @cfg auto_time = 1",
    NULL,
};

static const TutorialStep g_tutorial_expressions_steps[] = {
    STEP_NOTE(
        "// Every numeric argument is an expression. sin and cos oscillate between -1 and 1."),
    STEP_APPEND(NULL,
        "// Isolate the first cube so its translate does not move the second.",
        "glPushMatrix()"),
    STEP_CMD(NULL, "glTranslatef(sin(t) * 2, 0, 0)"),
    STEP_CMD(NULL, "glutSolidCube(1)"),
    STEP_CMD(NULL, "glPopMatrix()"),
    STEP_APPEND(NULL,
        "// Use cos for a second oscillator and offset its phase by +2.",
        "glPushMatrix()"),
    STEP_CMD(NULL, "glTranslatef(cos(t + 2) * 2, 1.6, 0)"),
    STEP_CMD(NULL, "glutSolidCube(1)"),
    STEP_CMD(NULL, "glPopMatrix()"),
    STEP_APPEND(NULL,
        "// Ease a value from -2 to 2 with smoothstep inside lerp.",
        "glPushMatrix()"),
    STEP_CMD(NULL,
        "glTranslatef(lerp(-2, 2, smoothstep(0, 1, (sin(t) + 1) * 0.5)), -1.6, 0)"),
    /* The seed must not be a literal: rand(1) is a constant expression, so the
     * commit folds it and the learner's rand() call vanishes from the row. */
    STEP_APPEND(NULL,
        "// rand(seed) is repeatable, so a seed of floor(t) holds one shade for a second at a time.",
        "glColor3f(0.3 + rand(floor(t)) * 0.7, 0.4, 1)"),
    STEP_CMD(NULL, "glutSolidCube(0.8)"),
    STEP_CMD(NULL, "glPopMatrix()"),
    STEP_NOTE(
        "// lerp(a, b, s) blends two values, smoothstep eases the blend, and rand(seed) returns a repeatable 0..1 value."),
    STEP_SENTINEL,
};

/* Body / arm / hand: each push is one level deeper, so the hand rides the
 * arm and the arm rides the body. Yaw 0 so the X-axis chain reads at even
 * size; auto_time is on so the nested rotations are the evidence. The joints
 * swing with sin(t) rather than spinning: a full turn of the arm carries the
 * hand straight through the body, where it disappears. */
static const char *const g_tutorial_transform_stacks_setup[] = {
    "display() {",
    "glTranslatef(0.0f, 0.0f, -9.00f); // @camera dist",
    "glRotatef(18.0f, 1.0f, 0.0f, 0.0f); // @camera rx",
    "glRotatef(0.0f, 0.0f, 1.0f, 0.0f); // @camera ry",
    "glTranslatef(0.0f, 0.0f, 0.0f); // @camera pan",
    "// These locked lines are the minimal lit pipeline from the Lighting Basics tutorial.",
    "glEnable(GL_DEPTH_TEST)",
    "glEnable(GL_LIGHTING)",
    "glEnable(GL_LIGHT0)",
    "glEnable(GL_COLOR_MATERIAL)",
    "glColor3f(0.8, 0.7, 0.3)",
    "}",
    NULL,
};

static const char *const g_tutorial_transform_stacks_cfg[] = {
    "// @cfg auto_time = 1",
    NULL,
};

static const TutorialStep g_tutorial_transform_stacks_steps[] = {
    STEP_NOTE(
        "// Nested glPushMatrix / glPopMatrix makes each child's transform relative to its parent."),
    STEP_APPEND(NULL,
        "// Open the body frame.",
        "glPushMatrix()"),
    STEP_CMD(NULL, "glutSolidCube(1.4)"),
    STEP_APPEND(NULL,
        "// Open the arm frame: move beside the body, then swing with sin(t).",
        "glPushMatrix()"),
    STEP_CMD(NULL, "glTranslatef(1.3, 0, 0)"),
    STEP_CMD(NULL, "glRotatef(sin(t) * 40, 0, 0, 1)"),
    STEP_CMD(NULL, "glutSolidCube(0.8)"),
    STEP_APPEND(NULL,
        "// Open the hand frame one level deeper, riding the arm.",
        "glPushMatrix()"),
    STEP_CMD(NULL, "glTranslatef(0.8, 0, 0)"),
    STEP_CMD(NULL, "glRotatef(sin(t * 2) * 40, 0, 0, 1)"),
    STEP_CMD(NULL, "glutSolidCube(0.4)"),
    STEP_CMD(NULL, "glPopMatrix()"),
    STEP_CMD(NULL, "glPopMatrix()"),
    STEP_CMD(NULL, "glPopMatrix()"),
    STEP_NOTE(
        "// Each pop restores the parent frame. glPushAttrib / glPopAttrib is the same idea for color and lighting; the next lesson uses it."),
    STEP_SENTINEL,
};

/* A ring of cubes whose angle goes through a scratch cell, so replay has both
 * several draw calls and a value worth annotating (`A[0] = 2 * 45 = 90`; a bare
 * `A[0] = i` read `= 2 = 2`). auto_time is off: the geometry is still while the
 * learner steps the program counter.
 *
 * Starting replay is the LAST step because replay owns the keyboard while it
 * runs - Enter would cancel it instead of acknowledging a NOTE - so the keys
 * the learner needs next are in that step's own instruction, which stays on
 * screen after the lesson completes. */
static const char *const g_tutorial_replay_cfg[] = {
    "// @cfg auto_time = 0",
    NULL,
};

static const TutorialStep g_tutorial_replay_steps[] = {
    STEP_NOTE(
        "// Replay steps through the program one draw at a time so you can see which command produced which geometry."),
    STEP_APPEND(NULL,
        "// Repeat the body eight times with i taking values 0 through 7.",
        "for(i, 0, 8) {"),
    STEP_CMD(NULL, "glPushMatrix()"),
    STEP_APPEND(NULL,
        "// Keep this cube's angle in A[0]; replay prints an assignment's value beside its row.",
        "A[0] = i * 45"),
    STEP_CMD(NULL, "glRotatef(A[0], 0, 0, 1)"),
    STEP_CMD(NULL, "glTranslatef(2, 0, 0)"),
    STEP_CMD(NULL, "glutSolidCube(0.6)"),
    STEP_CMD(NULL, "glPopMatrix()"),
    STEP_APPEND(NULL,
        "// Close the loop to reveal a ring of eight cubes.",
        "}"),
    STEP_NOTE(
        "// Right-click the A[0] row to plot its values: inside a loop, one point per iteration."),
    STEP_REQUIRE_KEY(NULL,
        "// Press %s to start replay. Space pauses it; Left / Right step. The highlighted row is the command that just ran.",
        "replay", 1,
        KM_KEY(GLR_REPLAY), KM_MODS(GLR_REPLAY), 0),
    STEP_SENTINEL,
};

/* The web build has no File menu; its page supplies the save control. */
#if defined(__EMSCRIPTEN__)
#define KEEPING_WORK_SAVE_NOTE \
    "// Use the save button above the scene to download the standalone C program you can compile yourself."
#else
#define KEEPING_WORK_SAVE_NOTE \
    "// Use File -> Save Scene as .c to write the standalone C program you can compile outside the app."
#endif

static const TutorialStep g_tutorial_keeping_work_steps[] = {
    STEP_NOTE(
        "// The session is a C program. Once this tutorial ends, your first edit turns it into a user scene of your own."),
    STEP_APPEND(NULL,
        "// Choose a color so the exported file has something besides the locked clear.",
        "glColor3f(0.2, 0.8, 1)"),
    STEP_CMD(NULL, "glutSolidCube(2)"),
    STEP_NOTE(KEEPING_WORK_SAVE_NOTE),
    STEP_SENTINEL,
};

/* "Editing Your Code" - every other lesson adds rows; this one goes back and
 * changes them, which is what a learner does with a program from then on. Each
 * edit is a single number, so the change is quicker to make by hand than to
 * replace with Tab, and each one shows at once. The rotation is about Z: the
 * shared pose is yawed 30 degrees, and a cube turned another 30 about Y looks
 * the same mirrored. */
static const TutorialStep g_tutorial_editing_steps[] = {
    STEP_NOTE(
        "// Two rows are enough for a small red cube. Type them, then go back and change them."),
    STEP_CMD("color", "glColor3f(1, 0.2, 0.2)"),
    STEP_CMD("cube", "glutSolidCube(1)"),
    STEP_EDIT(
        "// The cursor is back in the color row. Change the first 0.2 to 0.9, then press ; to commit the row.",
        "glColor3f(1, 0.9, 0.2)", "color"),
    STEP_EDIT(
        "// The scene follows each commit. Now make the cube bigger: change its 1 to 2.",
        "glutSolidCube(2)", "cube"),
    STEP_AT(NULL,
        "// Rows can also go in the middle. Tilt the cube by adding a rotation above it.",
        "glRotatef(30, 0, 0, 1)", "cube"),
    STEP_NOTE(
        "// Rows run from top to bottom, so the rotation has to come before the cube it turns."),
    STEP_NOTE(
        "// To do this yourself, click a row or reach it with Up / Down, edit it, and press ;. Enter at the end of a row opens an empty one below."),
    STEP_NOTE_KEY(
        "// Rows are locked during a lesson. Once it ends they are all yours, and %s undoes a change.",
        KM_KEY(GLR_UNDO), KM_MODS(GLR_UNDO), 0),
    STEP_SENTINEL,
};

/* "Moving the Camera" - the camera is an app view, not program state, so
 * there is nothing to type past the one solid. Orbit, zoom, and pan have no
 * config row a REQUIRE could watch, so those steps ask and wait for Enter; the
 * view mode does, so it is checked. The setup authors the pose because that is
 * what Reset camera returns to. */
static const char *const g_tutorial_camera_setup[] = {
    "display() {",
    "glTranslatef(0.0f, 0.0f, -8.00f); // @camera dist",
    "glRotatef(20.0f, 1.0f, 0.0f, 0.0f); // @camera rx",
    "glRotatef(30.0f, 0.0f, 1.0f, 0.0f); // @camera ry",
    "glTranslatef(0.0f, 0.0f, 0.0f); // @camera pan",
    "// These locked lines enable lighting so the teapot reads as 3D; Lighting Basics teaches each call.",
    "glEnable(GL_DEPTH_TEST)",
    "glEnable(GL_LIGHTING)",
    "glEnable(GL_LIGHT0)",
    "glEnable(GL_COLOR_MATERIAL)",
    "glColor3f(0.8, 0.7, 0.3)",
    "}",
    NULL,
};

static const TutorialStep g_tutorial_camera_steps[] = {
    STEP_NOTE(
        "// The camera is not part of the program: moving it never changes a line of your code."),
    STEP_APPEND(NULL,
        "// Draw a teapot, so it is easy to tell the front from the back.",
        "glutSolidTeapot(1)"),
    STEP_NOTE(
        "// Drag in the scene to orbit. Look at the teapot from behind, then press Enter."),
    STEP_NOTE(
        "// Scroll over the scene to zoom in and out."),
    STEP_NOTE(
        "// Drag with the right button to slide the view along the ground. Hold Shift as well to slide it up and down."),
    STEP_NOTE_KEY(
        "// Lost? " PRESS_RESET_CAMERA " to go back to where this lesson started.",
        KM_KEY(GLR_RESET_CAMERA), KM_MODS(GLR_RESET_CAMERA), 0),
    STEP_REQUIRE_KEY(NULL,
        "// " PRESS_VIEW_MODE " for the 2D view: straight on, with no perspective.",
        "view_mode", 1,
        KM_KEY(GLR_VIEW_MODE), KM_MODS(GLR_VIEW_MODE), 0),
    STEP_REQUIRE_KEY(NULL,
        "// " PRESS_VIEW_MODE " again to return to 3D.",
        "view_mode", 0,
        KM_KEY(GLR_VIEW_MODE), KM_MODS(GLR_VIEW_MODE), 0),
    STEP_NOTE(
        "// 2D suits flat drawings and 3D suits solids. Lessons pick one to start in, and you can switch at any time."),
    STEP_SENTINEL,
};

/* "Triangle Strips" - the first geometry built by a loop inside glBegin. Every
 * bound and step is a multiple of 0.5, which a float holds exactly, so the
 * loop runs the 13 passes the closing note counts. The top vertex comes first:
 * that order winds the strip counter-clockwise. The outline overlay (on by
 * default) is what shows the individual triangles. */
static const char *const g_tutorial_strips_cfg[] = {
    "// @cfg view_mode = RENDER3D_VIEW_2D",
    "// @cfg auto_time = 1",
    NULL,
};

static const TutorialStep g_tutorial_strips_steps[] = {
    STEP_NOTE(
        "// In a strip, neighboring triangles share an edge: after the first two vertices, each new one completes another triangle."),
    STEP_APPEND(NULL,
        "// Open a triangle strip.",
        "glBegin(GL_TRIANGLE_STRIP)"),
    STEP_APPEND(NULL,
        "// Walk x across the view. The last argument is the step; the loop stops before 3.5, so x ends at 3.",
        "for(x, -3, 3.5, 0.5) {"),
    STEP_APPEND(NULL,
        "// Color each pass by its position.",
        "glColor3f((x + 3) / 6, 0.5, 1)"),
    STEP_APPEND(NULL,
        "// Add a vertex on the top edge, then one on the bottom edge. sin gives both the same wave.",
        "glVertex2f(x, sin(x + t) + 0.6)"),
    STEP_CMD(NULL, "glVertex2f(x, sin(x + t) - 0.6)"),
    STEP_CMD(NULL, "}"),
    STEP_APPEND(NULL,
        "// Close the batch: one ribbon, built from triangles that zigzag between the two edges.",
        "glEnd()"),
    STEP_NOTE(
        "// 13 passes make 26 vertices and 24 triangles. Drawn one by one, those triangles would need 72 vertices."),
    STEP_NOTE(
        "// GL_QUAD_STRIP reads the same pairs of vertices as four-sided pieces."),
    STEP_SENTINEL,
};

/* "Building a Surface" - Triangle Strips plus Loops Beyond the Ring: one strip
 * per row of a height field y = 0.6 * sin(x + t) * cos(z). It is drawn first
 * with no normals, where every vertex inherits the default +Z and the whole
 * sheet comes out one brightness, and the label-targeted steps add the real
 * ones. Those are (-dy/dx, 1, -dy/dz), so GL_NORMALIZE does the rescaling.
 * Steps are 0.5 for the reason Triangle Strips gives. */
static const char *const g_tutorial_surface_cfg[] = {
    "// @cfg auto_time = 1",
    "// @cfg vertex_labels = OVERLAY_VERTEX_LABEL_OFF",
    "// @cfg vertex_points = 0",
    "// @cfg vertex_outlines = 0",
    NULL,
};

static const char *const g_tutorial_surface_setup[] = {
    "display() {",
    "glTranslatef(0.0f, 0.0f, -9.00f); // @camera dist",
    "glRotatef(35.0f, 1.0f, 0.0f, 0.0f); // @camera rx",
    "glRotatef(20.0f, 0.0f, 1.0f, 0.0f); // @camera ry",
    "glTranslatef(0.0f, 0.0f, 0.0f); // @camera pan",
    "// These locked lines are the minimal lit pipeline from the Lighting Basics tutorial.",
    "glEnable(GL_DEPTH_TEST)",
    "glEnable(GL_LIGHTING)",
    "glEnable(GL_LIGHT0)",
    "glEnable(GL_COLOR_MATERIAL)",
    "// GL_NORMALIZE rescales every normal to length 1.",
    "glEnable(GL_NORMALIZE)",
    "glColor3f(0.2, 0.6, 1)",
    "}",
    NULL,
};

static const TutorialStep g_tutorial_surface_steps[] = {
    STEP_NOTE(
        "// A surface is strips laid side by side: the outer loop picks a row, the inner loop walks along it."),
    STEP_APPEND(NULL,
        "// Lay rows from back to front, each 0.5 deep.",
        "for(z, -2, 2, 0.5) {"),
    STEP_APPEND(NULL,
        "// Every row is a strip of its own, so the batch opens inside the outer loop.",
        "glBegin(GL_TRIANGLE_STRIP)"),
    STEP_CMD(NULL, "for(x, -3, 3.5, 0.5) {"),
    STEP_APPEND("back",
        "// The back edge of the row. Its height comes from a formula: one wave along x times another along z.",
        "glVertex3f(x, sin(x + t) * cos(z) * 0.6, z)"),
    STEP_APPEND("front",
        "// The front edge is the same formula at z + 0.5, which is where the next row begins.",
        "glVertex3f(x, sin(x + t) * cos(z + 0.5) * 0.6, z + 0.5)"),
    STEP_CMD(NULL, "}"),
    STEP_CMD(NULL, "glEnd()"),
    STEP_APPEND(NULL,
        "// Close the outer loop to see all eight rows join up.",
        "}"),
    STEP_NOTE(
        "// The sheet moves, but it is one brightness all over: with no normals, lighting cannot tell a slope from level ground."),
    STEP_AT(NULL,
        "// A normal points straight out of the surface: minus the slope along x, then 1, then minus the slope along z.",
        "glNormal3f(-cos(x + t) * cos(z) * 0.6, 1, sin(x + t) * sin(z) * 0.6)",
        "back"),
    STEP_AT(NULL,
        "// The front edge needs its own, again at z + 0.5.",
        "glNormal3f(-cos(x + t) * cos(z + 0.5) * 0.6, 1, sin(x + t) * sin(z + 0.5) * 0.6)",
        "front"),
    STEP_NOTE(
        "// Now the light follows the waves. Any height formula works here, as long as the normals use its slopes."),
    STEP_SENTINEL,
};

/* "Additive Blending" - Blending & Transparency with one factor changed. It
 * draws twelve overlapping triangles under the ordinary equation first, then
 * edits that row, so the two results share every other line. Under the
 * ordinary equation the overlap can only approach the source color; added
 * together, twelve layers at a quarter strength pass 1 in red and green. The
 * 12 turns of 30 degrees leave the matrix where it started. */
static const char *const g_tutorial_additive_cfg[] = {
    "// @cfg view_mode = RENDER3D_VIEW_2D",
    "// @cfg vertex_points = 0",
    "// @cfg vertex_outlines = 0",
    NULL,
};

static const TutorialStep g_tutorial_additive_steps[] = {
    STEP_APPEND(NULL,
        "// Turn blending on, with the ordinary transparency equation to begin with.",
        "glEnable(GL_BLEND)"),
    STEP_CMD("equation", "glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA)"),
    STEP_APPEND(NULL,
        "// Choose a faint orange: a quarter opaque.",
        "glColor4f(1, 0.5, 0.2, 0.25)"),
    STEP_APPEND(NULL,
        "// Draw twelve triangles, turning 30 degrees further each time, so they all overlap in the middle.",
        "for(i, 0, 12) {"),
    STEP_CMD(NULL, "glRotatef(30, 0, 0, 1)"),
    STEP_CMD(NULL, "glBegin(GL_TRIANGLES)"),
    STEP_CMD(NULL, "glVertex2f(0, 2.8)"),
    STEP_CMD(NULL, "glVertex2f(-0.7, -0.5)"),
    STEP_CMD(NULL, "glVertex2f(0.7, -0.5)"),
    STEP_CMD(NULL, "glEnd()"),
    STEP_CMD(NULL, "}"),
    STEP_NOTE(
        "// The overlap gets more solid, but it never gets brighter than the orange itself."),
    STEP_EDIT(
        "// Change GL_ONE_MINUS_SRC_ALPHA to GL_ONE. Each triangle now adds its color to what is already there.",
        "glBlendFunc(GL_SRC_ALPHA, GL_ONE)", "equation"),
    STEP_NOTE(
        "// The middle climbs past orange to a pale yellow glow. Additive blending suits fire, sparks, and beams of light."),
    STEP_NOTE(
        "// Sums come out the same in any order, so additive shapes do not need sorting the way transparent ones do."),
    STEP_SENTINEL,
};

/* "Saving State" - glPushAttrib as the state twin of Transform Stacks. It
 * draws the leak first: two changes meant for the middle sphere carry on into
 * the right one. GL_LIGHTING_BIT rather than GL_ENABLE_BIT, because the middle
 * glColor3f also rewrites the material while GL_COLOR_MATERIAL is on, and only
 * the lighting group saves that. Yaw 0 so the row reads evenly. */
static const char *const g_tutorial_saving_state_setup[] = {
    "display() {",
    "glTranslatef(0.0f, 0.0f, -10.00f); // @camera dist",
    "glRotatef(16.0f, 1.0f, 0.0f, 0.0f); // @camera rx",
    "glRotatef(0.0f, 0.0f, 1.0f, 0.0f); // @camera ry",
    "glTranslatef(0.0f, 0.0f, 0.0f); // @camera pan",
    "// These locked lines are the minimal lit pipeline from the Lighting Basics tutorial.",
    "glEnable(GL_DEPTH_TEST)",
    "glEnable(GL_LIGHTING)",
    "glEnable(GL_LIGHT0)",
    "glEnable(GL_COLOR_MATERIAL)",
    "glColor3f(0.9, 0.6, 0.2)",
    "}",
    NULL,
};

static const TutorialStep g_tutorial_saving_state_steps[] = {
    STEP_NOTE(
        "// A setting such as the color lasts until something changes it, even when the next object wants the old one."),
    STEP_APPEND(NULL,
        "// Draw an amber sphere on the left.",
        "glTranslatef(-3, 0, 0)"),
    STEP_CMD(NULL, "glutSolidSphere(1, 32, 24)"),
    STEP_APPEND("changes",
        "// Make the middle sphere a flat blue disc: lighting off, new color.",
        "glDisable(GL_LIGHTING)"),
    STEP_CMD(NULL, "glColor3f(0.2, 0.6, 1)"),
    STEP_CMD(NULL, "glTranslatef(3, 0, 0)"),
    STEP_CMD(NULL, "glutSolidSphere(1, 32, 24)"),
    STEP_APPEND("right",
        "// The right sphere is meant to be lit and amber again.",
        "glTranslatef(3, 0, 0)"),
    STEP_CMD(NULL, "glutSolidSphere(1, 32, 24)"),
    STEP_NOTE(
        "// It is flat and blue as well: both changes leaked into it."),
    STEP_AT(NULL,
        "// Go back above the changes and save the settings they touch. GL_CURRENT_BIT is the color; GL_LIGHTING_BIT is everything about lighting.",
        "glPushAttrib(GL_CURRENT_BIT | GL_LIGHTING_BIT)", "changes"),
    STEP_AT(NULL,
        "// Put them back before the right sphere.",
        "glPopAttrib()", "right"),
    STEP_NOTE(
        "// The changes now stay with the middle sphere. The right one did not move: glPushAttrib saves settings, glPushMatrix saves position."),
    STEP_SENTINEL,
};

/* "Function Locals & Return" - the local has to be declared at the top of the
 * body, which is also the only place the validator lets a `float` step go (it
 * cannot be hoisted from there). The zero-height bar is what makes return
 * visible: without it a flat plate would sit in the gap. */
static const char *const g_tutorial_locals_cfg[] = {
    "// @cfg vertex_points = 0",
    NULL,
};

static const TutorialStep g_tutorial_locals_steps[] = {
    STEP_NOTE(
        "// A float declared inside a function is local: each call gets its own, and it is gone when the call ends."),
    STEP_APPEND(NULL,
        "// Define bar with two arguments: where it stands and how tall it is.",
        "bar(x, h) {"),
    STEP_APPEND(NULL,
        "// Declare a local at the top of the body. It starts every call at 0.",
        "float mid"),
    STEP_APPEND(NULL,
        "// With no height there is nothing to draw, so leave: return skips the rest of this call.",
        "if(h <= 0) {"),
    STEP_CMD(NULL, "return"),
    STEP_CMD(NULL, "}"),
    STEP_APPEND(NULL,
        "// A cube grows from its center, so lift the bar by half its height to stand it on the ground.",
        "mid = h * 0.5"),
    STEP_APPEND(NULL,
        "// Use the local again to give taller bars more red.",
        "glColor3f(mid * 0.7, 0.5, 1)"),
    STEP_CMD(NULL, "glPushMatrix()"),
    STEP_CMD(NULL, "glTranslatef(x, mid, 0)"),
    STEP_CMD(NULL, "glScalef(1, h, 1)"),
    STEP_CMD(NULL, "glutSolidCube(1)"),
    STEP_CMD(NULL, "glPopMatrix()"),
    STEP_APPEND(NULL,
        "// Close the function body.",
        "}"),
    STEP_APPEND(NULL,
        "// Draw a small bar chart, one call per bar.",
        "bar(-2.25, 1)"),
    STEP_CMD(NULL, "bar(-0.75, 2.5)"),
    STEP_APPEND(NULL,
        "// A height of 0 takes the early return and leaves a gap.",
        "bar(0.75, 0)"),
    STEP_CMD(NULL, "bar(2.25, 1.5)"),
    STEP_NOTE(
        "// mid means nothing outside bar. A float declared outside every function is global: any line can use it, and it gets a slider."),
    STEP_SENTINEL,
};

/* REPL_TUTORIAL_TAG_ALL is a synthetic tag: every tutorial is a member.
 * It is not listed in any g_tutorials[] `.tag_names` literal; instead
 * tutorial_catalog_entry_has_tag() returns true for index 0
 * unconditionally, so the whole tag query API picks it up with no
 * per-entry bookkeeping. Kept at index 0 so "All" sorts first in the
 * Tutorials menu. Enum lives in tutorials.h. */

static const char *const g_tutorial_tag_labels[] = {
    "All",
    "Geometry",
    "Color & Transforms",
    "Depth & Lighting",
    "Animation",
    "REPL Language",
    "Effects",
};
/* Must stay 1:1 with the REPL_TUTORIAL_TAG_* enum: entries name tags by
 * string, but app-layer code names them by enum value, and the two only
 * agree if this table is in enum order. Drift here silently remaps every
 * symbolic tag reference. */
STATIC_ASSERT((int)(sizeof(g_tutorial_tag_labels) /
                    sizeof(g_tutorial_tag_labels[0])) == REPL_TUTORIAL_TAG_COUNT,
              "g_tutorial_tag_labels[] out of sync with REPL_TUTORIAL_TAG_COUNT");

/* Subheading labels here are catalog-author choices, not a fixed
 * vocabulary - the menu just emits `### subheading` chrome rows when
 * the subheading changes. The current catalog uses Beginner,
 * Intermediate, and Advanced; catalogs can use any labels that
 * group sensibly within each tag flyout.
 *
 * Catalog order matters: entries sharing a subheading should be
 * contiguous within every tag they share, so the per-tag flyout walker
 * emits each header exactly once. test_catalog_subheading_metadata
 * enforces this. Global order is one Beginner run, one Intermediate run,
 * then one Advanced run, which also keeps every filtered tag view free of
 * duplicate section headers. */

static const TutorialEntry g_tutorials[] = {
    {
        .name       = "First Triangle",
        .steps      = g_tutorial_first_triangle_steps,
        .cfg        = g_tutorial_first_triangle_cfg,
        .tag_names  = (const char *const []){ "Geometry", NULL },
        .subheading = "Beginner",
    },
    {
        .name       = "Color & Transform",
        .steps      = g_tutorial_color_transform_steps,
        .cfg        = g_tutorial_color_transform_cfg,
        .tag_names  = (const char *const []){ "Color & Transforms", NULL },
        .subheading = "Beginner",
    },
    {
        .name       = "Editing Your Code",
        .steps      = g_tutorial_editing_steps,
        .tag_names  = (const char *const []){ "REPL Language", NULL },
        .subheading = "Beginner",
    },
    {
        .name       = "Points & Lines",
        .steps      = g_tutorial_points_lines_steps,
        .cfg        = g_tutorial_points_lines_cfg,
        .tag_names  = (const char *const []){ "Geometry", NULL },
        .subheading = "Beginner",
    },
    {
        .name       = "GLUT Solids Tour",
        .steps      = g_tutorial_glut_solids_steps,
        .setup      = g_tutorial_glut_solids_setup,
        .cfg        = g_tutorial_dense_solid_cfg,
        .tag_names  = (const char *const []){ "Geometry", NULL },
        .subheading = "Beginner",
    },
    {
        .name       = "Moving the Camera",
        .steps      = g_tutorial_camera_steps,
        .setup      = g_tutorial_camera_setup,
        .cfg        = g_tutorial_dense_solid_cfg,
        .tag_names  = (const char *const []){ NULL },
        .subheading = "Beginner",
    },
    {
        .name       = "Scene Chrome & Overlays",
        .steps      = g_tutorial_feature_tour_steps,
        .cfg        = g_tutorial_feature_tour_cfg,
        .tag_names  = (const char *const []){ NULL },
        .subheading = "Beginner",
    },
    {
        .name       = "First Animation",
        .steps      = g_tutorial_first_animation_steps,
        .cfg        = g_tutorial_first_animation_cfg,
        .tag_names  = (const char *const []){ "Animation", NULL },
        .subheading = "Beginner",
    },
    {
        .name       = "Expressions & Motion",
        .steps      = g_tutorial_expressions_steps,
        .cfg        = g_tutorial_expressions_cfg,
        .tag_names  = (const char *const []){ "Animation", NULL },
        .subheading = "Beginner",
    },
    {
        .name       = "Variable Slider",
        .steps      = g_tutorial_variable_slider_steps,
        .tag_names  = (const char *const []){ "REPL Language", NULL },
        .subheading = "Beginner",
    },
    {
        .name       = "First Loop",
        .steps      = g_tutorial_first_loop_steps,
        .tag_names  = (const char *const []){ "REPL Language", NULL },
        .subheading = "Beginner",
    },
    {
        .name       = "Waves & Easing",
        .steps      = g_tutorial_waves_steps,
        .setup      = g_tutorial_waves_setup,
        .cfg        = g_tutorial_waves_cfg,
        .tag_names  = (const char *const []){ "Animation", NULL },
        .subheading = "Beginner",
    },
    {
        .name       = "Lighting Basics",
        .steps      = g_tutorial_lighting_basics_steps,
        .cfg        = g_tutorial_dense_solid_cfg,
        .tag_names  = (const char *const []){ "Depth & Lighting", NULL },
        .subheading = "Intermediate",
    },
    {
        .name       = "Normals",
        .steps      = g_tutorial_normals_steps,
        .setup      = g_tutorial_normals_setup,
        .tag_names  = (const char *const []){ "Depth & Lighting", NULL },
        .subheading = "Intermediate",
    },
    {
        .name       = "Flat & Smooth Shading",
        .steps      = g_tutorial_shade_model_steps,
        .setup      = g_tutorial_shade_model_setup,
        .cfg        = g_tutorial_dense_solid_cfg,
        .tag_names  = (const char *const []){ "Depth & Lighting", NULL },
        .subheading = "Intermediate",
    },
    {
        .name       = "Materials & Shininess",
        .steps      = g_tutorial_materials_steps,
        .setup      = g_tutorial_materials_setup,
        .cfg        = g_tutorial_dense_solid_cfg,
        .tag_names  = (const char *const []){ "Depth & Lighting", NULL },
        .subheading = "Intermediate",
    },
    {
        .name       = "Triangle Strips",
        .steps      = g_tutorial_strips_steps,
        .cfg        = g_tutorial_strips_cfg,
        .tag_names  = (const char *const []){ "Geometry", NULL },
        .subheading = "Intermediate",
    },
    {
        .name       = "Culling & Winding",
        .steps      = g_tutorial_culling_steps,
        .setup      = g_tutorial_culling_setup,
        .tag_names  = (const char *const []){ "Geometry", NULL },
        .subheading = "Intermediate",
    },
    {
        .name       = "Wireframe & Polygon Offset",
        .steps      = g_tutorial_wireframe_steps,
        .setup      = g_tutorial_wireframe_setup,
        .cfg        = g_tutorial_dense_solid_cfg,
        .tag_names  = (const char *const []){ "Geometry", NULL },
        .subheading = "Intermediate",
    },
    {
        .name       = "Two-Sided Lighting",
        .steps      = g_tutorial_two_sided_steps,
        .setup      = g_tutorial_two_sided_setup,
        .cfg        = g_tutorial_two_sided_cfg,
        .tag_names  = (const char *const []){ "Depth & Lighting", "Geometry", NULL },
        .subheading = "Intermediate",
    },
    {
        .name       = "Color Interpolation",
        .steps      = g_tutorial_color_interp_steps,
        .setup      = g_tutorial_color_interp_setup,
        .tag_names  = (const char *const []){ "Color & Transforms", NULL },
        .subheading = "Intermediate",
    },
    {
        .name       = "Blending & Transparency",
        .steps      = g_tutorial_blending_steps,
        .cfg        = g_tutorial_blending_cfg,
        .tag_names  = (const char *const []){ "Effects", NULL },
        .subheading = "Intermediate",
    },
    {
        .name       = "Additive Blending",
        .steps      = g_tutorial_additive_steps,
        .cfg        = g_tutorial_additive_cfg,
        .tag_names  = (const char *const []){ "Effects", NULL },
        .subheading = "Intermediate",
    },
    {
        .name       = "Depth Mask & Draw Order",
        .steps      = g_tutorial_depth_mask_steps,
        .setup      = g_tutorial_depth_mask_setup,
        .cfg        = g_tutorial_dense_solid_cfg,
        .tag_names  = (const char *const []){ "Effects", "Depth & Lighting", NULL },
        .subheading = "Intermediate",
    },
    {
        .name       = "Fog",
        .steps      = g_tutorial_fog_steps,
        .cfg        = g_tutorial_fog_cfg,
        .setup      = g_tutorial_fog_setup,
        .tag_names  = (const char *const []){ "Effects", NULL },
        .subheading = "Intermediate",
    },
    {
        .name       = "Clip Planes",
        .steps      = g_tutorial_clip_planes_steps,
        .cfg        = g_tutorial_dense_solid_cfg,
        .tag_names  = (const char *const []){ "Effects", NULL },
        .subheading = "Intermediate",
    },
    {
        .name       = "Stencil Masks",
        .steps      = g_tutorial_stencil_steps,
        .setup      = g_tutorial_stencil_setup,
        .cfg        = g_tutorial_dense_solid_cfg,
        .tag_names  = (const char *const []){ "Effects", NULL },
        .subheading = "Intermediate",
    },
    {
        .name       = "Line Stipple",
        .steps      = g_tutorial_line_stipple_steps,
        .cfg        = g_tutorial_line_stipple_cfg,
        .tag_names  = (const char *const []){ "Effects", NULL },
        .subheading = "Intermediate",
    },
    {
        .name       = "Bitmap Text",
        .steps      = g_tutorial_bitmap_text_steps,
        .cfg        = g_tutorial_bitmap_text_cfg,
        .tag_names  = (const char *const []){ "REPL Language", NULL },
        .subheading = "Intermediate",
    },
    {
        .name       = "Console Output",
        .steps      = g_tutorial_console_output_steps,
        .cfg        = g_tutorial_console_output_cfg,
        .tag_names  = (const char *const []){ "REPL Language", NULL },
        .subheading = "Intermediate",
    },
    {
        .name       = "Transform Stacks & Hierarchy",
        .steps      = g_tutorial_transform_stacks_steps,
        .setup      = g_tutorial_transform_stacks_setup,
        .cfg        = g_tutorial_transform_stacks_cfg,
        .tag_names  = (const char *const []){ "Color & Transforms", NULL },
        .subheading = "Intermediate",
    },
    {
        .name       = "Saving State",
        .steps      = g_tutorial_saving_state_steps,
        .setup      = g_tutorial_saving_state_setup,
        .cfg        = g_tutorial_dense_solid_cfg,
        .tag_names  = (const char *const []){ "Color & Transforms", "Depth & Lighting", NULL },
        .subheading = "Intermediate",
    },
    {
        .name       = "Watching a Program Run",
        .steps      = g_tutorial_replay_steps,
        .cfg        = g_tutorial_replay_cfg,
        .tag_names  = (const char *const []){ "REPL Language", NULL },
        .subheading = "Intermediate",
    },
    {
        .name       = "Keeping Your Work",
        .steps      = g_tutorial_keeping_work_steps,
        .tag_names  = (const char *const []){ "REPL Language", NULL },
        .subheading = "Intermediate",
    },
    {
        .name       = "Functions",
        .steps      = g_tutorial_functions_steps,
        .cfg        = g_tutorial_unlit_solid_cfg,
        .tag_names  = (const char *const []){ "REPL Language", NULL },
        .subheading = "Advanced",
    },
    {
        .name       = "Function Locals & Return",
        .steps      = g_tutorial_locals_steps,
        .cfg        = g_tutorial_locals_cfg,
        .tag_names  = (const char *const []){ "REPL Language", NULL },
        .subheading = "Advanced",
    },
    {
        .name       = "If & Conditionals",
        .steps      = g_tutorial_conditionals_steps,
        .cfg        = g_tutorial_conditionals_cfg,
        .tag_names  = (const char *const []){ "REPL Language", "Animation", NULL },
        .subheading = "Advanced",
    },
    {
        .name       = "Scratch Arrays",
        .steps      = g_tutorial_scratch_arrays_steps,
        .setup      = g_tutorial_scratch_arrays_setup,
        .cfg        = g_tutorial_unlit_solid_cfg,
        .tag_names  = (const char *const []){ "REPL Language", NULL },
        .subheading = "Advanced",
    },
    {
        .name       = "Loops Beyond the Ring",
        .steps      = g_tutorial_nested_loops_steps,
        .setup      = g_tutorial_nested_loops_setup,
        .tag_names  = (const char *const []){ "REPL Language", NULL },
        .subheading = "Advanced",
    },
    {
        .name       = "Building a Surface",
        .steps      = g_tutorial_surface_steps,
        .setup      = g_tutorial_surface_setup,
        .cfg        = g_tutorial_surface_cfg,
        .tag_names  = (const char *const []){ "Geometry", NULL },
        .subheading = "Advanced",
    },
};

static int tutorial_catalog_entry_count(void) {
    return repl_tutorial_count();
}

static int tutorial_catalog_tag_count(void) {
    return REPL_TUTORIAL_TAG_COUNT;
}

static const char *tutorial_catalog_tag_label(int tag_idx) {
    if (tag_idx < 0 || tag_idx >= tutorial_catalog_tag_count())
        return NULL;
    return g_tutorial_tag_labels[tag_idx];
}

static int tutorial_catalog_entry_has_tag(int tutorial_idx, int tag_idx) {
    if (tag_idx == 0) /* "All" */
        return 1;
    const TutorialEntry *entry = repl_tutorial_entry(tutorial_idx);
    if (!entry || !entry->tag_names)
        return 0;
    const char *label = tutorial_catalog_tag_label(tag_idx);
    if (!label)
        return 0;
    for (int i = 0; entry->tag_names[i]; i++) {
        if (strcmp(entry->tag_names[i], label) == 0)
            return 1;
    }
    return 0;
}

static const ReplCatalogTagOps g_tutorial_tag_ops = {
    tutorial_catalog_entry_count,
    tutorial_catalog_tag_count,
    tutorial_catalog_tag_label,
    tutorial_catalog_entry_has_tag,
};

static const TutorialEntry *tutorial_entry_at(int idx) {
    int count = (int)(sizeof(g_tutorials) / sizeof(g_tutorials[0]));
    if (idx < 0 || idx >= count)
        return NULL;
    return &g_tutorials[idx];
}

const TutorialEntry *repl_tutorial_entry(int idx) {
    return tutorial_entry_at(idx);
}

const TutorialStep *repl_tutorial_step_get(int idx, int step_idx) {
    const TutorialEntry *entry = tutorial_entry_at(idx);
    if (!entry || !entry->steps || step_idx < 0)
        return NULL;

    for (int i = 0; i <= step_idx; i++) {
        const TutorialStep *step = &entry->steps[i];
        if (repl_tutorial_step_is_sentinel(step))
            return NULL;
        if (i == step_idx)
            return step;
    }
    return NULL;
}

const char *repl_tutorial_step_comment(int idx, int step_idx) {
    static char comment_buf[256];
    char shortcut[KEYMAP_SHORTCUT_LABEL_MAX];
    const TutorialStep *step = repl_tutorial_step_get(idx, step_idx);
    if (!step)
        return NULL;
    if (!step->comment_binding_key)
        return step->comment;

    keymap_binding_to_string(shortcut, (int)sizeof(shortcut),
                             step->comment_binding_key,
                             step->comment_binding_mods,
                             step->comment_binding_is_special);
    snprintf(comment_buf, sizeof(comment_buf), step->comment, shortcut);
    return comment_buf;
}

int repl_tutorial_count(void) {
    return (int)(sizeof(g_tutorials) / sizeof(g_tutorials[0]));
}

const char *repl_tutorial_name(int idx) {
    const TutorialEntry *entry = tutorial_entry_at(idx);
    return entry ? entry->name : NULL;
}

int repl_tutorial_step_count(int idx) {
    const TutorialEntry *entry = tutorial_entry_at(idx);
    if (!entry || !entry->steps)
        return 0;

    int count = 0;
    while (!repl_tutorial_step_is_sentinel(&entry->steps[count]))
        count++;
    return count;
}

/* The per-field step accessors mostly live as `static inline` helpers in
 * tutorials.h and call repl_tutorial_step_get() once each. Callers
 * that need more than one field per step (e.g. the tutorial-menu
 * row renderer) should call repl_tutorial_step_get directly and
 * walk fields off the returned pointer to avoid O(N) walks per
 * field. */

const char *const *repl_tutorial_cfg_lines(int idx) {
    const TutorialEntry *entry = tutorial_entry_at(idx);
    return entry ? entry->cfg : NULL;
}

const char *const *repl_tutorial_setup_lines(int idx) {
    const TutorialEntry *entry = tutorial_entry_at(idx);
    return entry ? entry->setup : NULL;
}

int repl_tutorial_tag_count(void) {
    return tutorial_catalog_tag_count();
}

REPL_DEFINE_CATALOG_TAG_WRAPPERS(tutorial, &g_tutorial_tag_ops)

const char *repl_tutorial_subheading(int tutorial_idx) {
    const TutorialEntry *entry = tutorial_entry_at(tutorial_idx);
    return entry ? entry->subheading : NULL;
}

static int label_is_empty(const char *s) {
    return !s || s[0] == '\0';
}

static int shape_token_boundary(char ch) {
    return !(isalnum((unsigned char)ch) || ch == '_');
}

/* Syntactic shape classifier for COMMAND-step `expected` text. Mirrors
 * (loosely) what the editor's block commit kernels accept:
 *   CLOSE   trimmed text exactly "}" (repl_compile_close_brace_kernel's
 *           matched-existing branch when the cursor sits on the auto
 *           end row).
 *   BRANCH  "}" then an `else` token (compile_parse_if_branch_header;
 *           the kernel allows the trailing "{" to be omitted, so the
 *           classifier keys on the leading "} else" alone).
 *   OPEN    "ident(...) {": exactly one "{" as the last character, no
 *           "}", the char before the "{" (mod whitespace) is ")", and
 *           the text starts with an identifier followed by "(".
 * Anything else is ORDINARY. The classifier is deliberately permissive
 * about the interior (the runtime kernels do the real parsing); its
 * job is to make the validator's depth walk and the runner's
 * locked-line bookkeeping agree on which commits change block depth. */
TutorialExpectedShape repl_tutorial_expected_shape(const char *expected) {
    const char *p = expected;
    const char *end;

    if (!p)
        return TUTORIAL_EXPECTED_ORDINARY;
    while (*p && isspace((unsigned char)*p))
        p++;
    end = p + strlen(p);
    while (end > p && isspace((unsigned char)end[-1]))
        end--;
    if (end == p)
        return TUTORIAL_EXPECTED_ORDINARY;

    if (*p == '}') {
        const char *q = p + 1;
        if (q == end)
            return TUTORIAL_EXPECTED_BLOCK_CLOSE;
        while (q < end && isspace((unsigned char)*q))
            q++;
        if (end - q >= 4 && strncmp(q, "else", 4) == 0 &&
            (q + 4 == end || shape_token_boundary(q[4])))
            return TUTORIAL_EXPECTED_BLOCK_BRANCH;
        return TUTORIAL_EXPECTED_ORDINARY;
    }

    if (end[-1] == '{') {
        int opens = 0, closes = 0;
        const char *q;
        for (q = p; q < end; q++) {
            if (*q == '{') opens++;
            if (*q == '}') closes++;
        }
        if (opens != 1 || closes != 0)
            return TUTORIAL_EXPECTED_ORDINARY;
        if (!(isalpha((unsigned char)*p) || *p == '_'))
            return TUTORIAL_EXPECTED_ORDINARY;
        /* ")" must immediately precede the "{" (mod whitespace). */
        q = end - 1;
        while (q > p && isspace((unsigned char)q[-1]))
            q--;
        if (q == p || q[-1] != ')')
            return TUTORIAL_EXPECTED_ORDINARY;
        /* Leading identifier followed by "(". */
        q = p;
        while (q < end && !shape_token_boundary(*q))
            q++;
        while (q < end && isspace((unsigned char)*q))
            q++;
        if (q >= end || *q != '(')
            return TUTORIAL_EXPECTED_ORDINARY;
        return TUTORIAL_EXPECTED_BLOCK_OPEN;
    }
    return TUTORIAL_EXPECTED_ORDINARY;
}

/* Does `expected` start with the given keyword token (after leading
 * whitespace)? Token-boundary aware so "form(" doesn't read as "for". */
static int expected_starts_with_keyword(const char *expected,
                                        const char *keyword) {
    const char *p = expected;
    size_t n = strlen(keyword);
    if (!p)
        return 0;
    while (*p && isspace((unsigned char)*p))
        p++;
    return strncmp(p, keyword, n) == 0 && shape_token_boundary(p[n]);
}

int repl_tutorial_expected_is_func_open(const char *expected) {
    if (repl_tutorial_expected_shape(expected) != TUTORIAL_EXPECTED_BLOCK_OPEN)
        return 0;
    return !expected_starts_with_keyword(expected, "for") &&
           !expected_starts_with_keyword(expected, "if");
}

/* `// @anchor <name>` - see the contract in tutorials.h. Deliberately
 * strict: the whole line must be the directive, so an anchor cannot hide
 * in a trailing comment or carry a payload the runner would ignore. */
int repl_tutorial_anchor_name(const char *line, char *name, int name_sz) {
    static const char k_directive[] = "@anchor";
    const char *p = line;
    int n = 0;

    if (!line || !name || name_sz <= 1)
        return 0;
    name[0] = '\0';

    while (*p && isspace((unsigned char)*p))
        p++;
    if (p[0] != '/' || p[1] != '/')
        return 0;
    p += 2;
    while (*p && isspace((unsigned char)*p))
        p++;
    if (strncmp(p, k_directive, sizeof(k_directive) - 1) != 0)
        return 0;
    p += sizeof(k_directive) - 1;
    if (!isspace((unsigned char)*p))
        return 0;
    while (*p && isspace((unsigned char)*p))
        p++;

    while ((isalnum((unsigned char)*p) || *p == '_') && n < name_sz - 1)
        name[n++] = *p++;
    name[n] = '\0';
    if (n == 0)
        return 0;

    while (*p && isspace((unsigned char)*p))
        p++;
    if (*p != '\0') {
        name[0] = '\0';
        return 0;
    }
    return 1;
}

/* Does the entry's setup scaffold define anchor `name`? */
static int setup_defines_anchor(const TutorialEntry *entry,
                                const char *name) {
    char setup_anchor[TUTORIAL_ANCHOR_NAME_MAX];

    if (!entry || !entry->setup || label_is_empty(name))
        return 0;
    for (int i = 0; entry->setup[i]; i++) {
        if (repl_tutorial_anchor_name(entry->setup[i], setup_anchor,
                                      (int)sizeof(setup_anchor)) &&
            strcmp(setup_anchor, name) == 0)
            return 1;
    }
    return 0;
}

/* v1 catalog rule: each `expected` must parse to exactly one
 * source-document change AND land at the runner's chosen
 * expected_commit_line on commit. The validator stays independent of
 * live parser state, so it applies a best-effort syntactic filter focused
 * on the patterns that actively break label-line bookkeeping:
 *
 *   - empty / whitespace-only text;
 *   - embedded newlines (`\n`, `\r`);
 *   - statement separators (`;`) - would commit two source rows;
 *   - block punctuation (`{`/`}`) outside the block shapes the
 *     classifier recognises (see repl_tutorial_expected_shape) -
 *     the runner's bookkeeping only understands the open / branch /
 *     close commit deltas;
 *   - ORDINARY text with a `for(` / `if(` header prefix - the block
 *     kernels claim those regardless of a trailing `{`, so the
 *     commit would still insert header + auto `}` (two rows) while
 *     the runner expected one;
 *   - any `float ` declaration (single- or multi-name) that could move -
 *     the CMD_VAR_DECLARE placement rule hoists a decl typed below the
 *     declaration prologue up to its end, so pending.commit_line would not
 *     match the actual landing row and committed_line_for_step would point
 *     at the wrong source line for any later label-targeted step. The one
 *     place it cannot move is the prologue itself, so a function-body local
 *     is allowed while nothing but comments and other locals precede it
 *     (`in_func_prologue`). Globals use REQUIRE_VAR, whose instruction
 *     travels with the row.
 *
 * Known-shallow gaps (commit-time failures, not catastrophic): an
 * unknown GL call or one with wrong arity validates here but fails
 * at commit time, leaving the tutorial unrunnable at that step.
 * Catalog authors see those failures the first time they step
 * through the tutorial. */
static int expected_is_single_command(const char *expected,
                                      TutorialExpectedShape shape,
                                      int in_func_prologue,
                                      char *err, int err_size) {
    if (!expected) {
        if (err_size > 0)
            snprintf(err, (size_t)err_size, "expected is NULL");
        return 0;
    }

    int saw_non_ws = 0;
    for (const char *p = expected; *p; p++) {
        unsigned char ch = (unsigned char)*p;
        if (ch == '\n' || ch == '\r') {
            if (err_size > 0)
                snprintf(err, (size_t)err_size,
                         "expected has embedded newline: %s", expected);
            return 0;
        }
        if (ch == ';') {
            if (err_size > 0)
                snprintf(err, (size_t)err_size,
                         "expected has statement separator ';': %s",
                         expected);
            return 0;
        }
        if ((ch == '{' || ch == '}') &&
            shape == TUTORIAL_EXPECTED_ORDINARY) {
            if (err_size > 0)
                snprintf(err, (size_t)err_size,
                         "expected has block punctuation: %s", expected);
            return 0;
        }
        if (!isspace(ch))
            saw_non_ws = 1;
    }
    if (!saw_non_ws) {
        if (err_size > 0)
            snprintf(err, (size_t)err_size, "expected is empty");
        return 0;
    }

    /* A `for(...)` / `if(...)` header without the trailing `{` still
     * commits as a two-row block (the kernels key on the prefix, not
     * the brace), so an ORDINARY-shaped header is a bookkeeping trap:
     * the runner would expect a one-row commit and desync. Authors
     * must spell block heads with the `{` so they classify as OPEN. */
    if (shape == TUTORIAL_EXPECTED_ORDINARY &&
        (expected_starts_with_keyword(expected, "for") ||
         expected_starts_with_keyword(expected, "if"))) {
        if (err_size > 0)
            snprintf(err, (size_t)err_size,
                     "expected block header must end in '{': %s", expected);
        return 0;
    }

    /* A `float ` declaration is accepted only where hoisting is an
     * identity: the prologue of a function body (see the contract above).
     * Anywhere else the commit path moves the row to the end of the
     * prologue (CLAUDE.md: declarations typed below it are hoisted up),
     * pending.commit_line drifts away from the actual landing row, and any
     * later label-targeted step would resolve to the wrong source line. A
     * local cannot carry an initializer, so one here could never commit. */
    if (expected_starts_with_keyword(expected, "float")) {
        if (!in_func_prologue) {
            if (err_size > 0)
                snprintf(err, (size_t)err_size,
                         "expected `float` declarations are only allowed at "
                         "the top of a function body (placement rule "
                         "relocates them elsewhere): %s",
                         expected);
            return 0;
        }
        if (strchr(expected, '=')) {
            if (err_size > 0)
                snprintf(err, (size_t)err_size,
                         "expected local declaration cannot have an "
                         "initializer: %s", expected);
            return 0;
        }
    }
    return 1;
}

/* An edit step (TUTORIAL_STEP_REPLACE) overwrites the one row its target
 * committed, so both sides have to be plain one-row commands, and the text
 * has to actually change: a row re-committed as it already reads is not a
 * commit to the editor, and the step would never advance. The comment is
 * required because no ghost text can show the change over a row that is
 * already full, and a label is refused because the step has no row of its
 * own for a later step to anchor on. The target must be comment-less: the
 * instruction splices in above a target's own comment, so the two would read
 * out of order, and the older one would describe a command that is gone.
 * Setup `@anchor`s are not targets either:
 * scaffold rows are locked for the whole lesson. Returns NULL when valid, or
 * the reason. */
static const char *replace_step_problem(const TutorialEntry *entry, int idx) {
    const TutorialStep *step = &entry->steps[idx];
    const char *current = NULL;

    if (step->kind != TUTORIAL_STEP_KIND_COMMAND)
        return "must be a COMMAND step";
    if (label_is_empty(step->comment))
        return "needs a non-empty comment";
    if (!label_is_empty(step->label))
        return "cannot carry a label";
    if (label_is_empty(step->target_label))
        return "needs a non-empty target_label";
    if (repl_tutorial_expected_shape(step->expected) !=
            TUTORIAL_EXPECTED_ORDINARY ||
        expected_starts_with_keyword(step->expected, "float"))
        return "must rewrite the row as a plain command";

    for (int j = 0; j < idx; j++) {
        const TutorialStep *prev = &entry->steps[j];

        if (!label_is_empty(prev->label) &&
            strcmp(prev->label, step->target_label) == 0) {
            if (prev->kind != TUTORIAL_STEP_KIND_COMMAND ||
                repl_tutorial_expected_shape(prev->expected) !=
                    TUTORIAL_EXPECTED_ORDINARY ||
                expected_starts_with_keyword(prev->expected, "float"))
                return "target is not a plain command row";
            if (!label_is_empty(prev->comment))
                return "target must not have a comment of its own";
            current = prev->expected;
        } else if (prev->placement == TUTORIAL_STEP_REPLACE &&
                   !label_is_empty(prev->target_label) &&
                   strcmp(prev->target_label, step->target_label) == 0) {
            current = prev->expected;   /* edited once already */
        }
    }
    if (!current)
        return "target_label is missing or forward-referenced";
    if (strcmp(current, step->expected) == 0)
        return "leaves the row unchanged";
    return NULL;
}

int repl_tutorial_validate(int idx, char *err, int err_size) {
    if (err && err_size > 0) err[0] = '\0';
    const TutorialEntry *entry = tutorial_entry_at(idx);
    if (!entry) {
        if (err_size > 0)
            snprintf(err, (size_t)err_size, "tutorial idx %d out of range", idx);
        return 0;
    }
    return repl_tutorial_validate_entry(entry, err, err_size);
}

int repl_tutorial_validate_entry(const TutorialEntry *entry,
                                 char *err, int err_size) {
    if (err && err_size > 0) err[0] = '\0';
    if (!entry) {
        if (err_size > 0)
            snprintf(err, (size_t)err_size, "tutorial entry is NULL");
        return 0;
    }
    if (!entry->steps) {
        if (err_size > 0)
            snprintf(err, (size_t)err_size, "tutorial '%s' has no steps",
                     entry->name ? entry->name : "?");
        return 0;
    }

    /* Walk steps, validating each as we go. Forward references are
     * rejected naturally because target_label can only match a label
     * we have already seen. Sentinel is comment AND expected both NULL
     * - SET/REQUIRE/NOTE steps legitimately leave `expected` NULL, and
     * comment-less COMMAND steps legitimately leave `comment` NULL.
     *
     * Block-shape COMMAND steps are tracked with a depth counter (and
     * a per-level is-it-an-if flag so BRANCH steps can be pinned to an
     * enclosing if-open). The walk mirrors what the editor's block
     * commits do to the live document, so the runner's block_depth /
     * locked-line bookkeeping is guaranteed to see only sequences it
     * understands. */
    int step_count = 0;
    int depth = 0;
    int open_count = 0;
    int branch_count = 0;
    /* Set once any non-func content exists at the top level (an
     * ORDINARY command, or a for/if block). Func defs relocate to the
     * top of non-decl code on commit; while only comments / decls /
     * completed funcs precede, that relocation is an identity and the
     * runner's pending.commit_line stays truthful - afterwards it is
     * not, so later func-opens are rejected. */
    int saw_topline_nonfunc = 0;
    /* Set by a func-open and cleared by the first thing in its body that is
     * not a declaration: while it holds, a local commits exactly where the
     * cursor is. Funcs cannot nest, so one flag covers the walk. */
    int in_func_prologue = 0;
    unsigned char open_is_if[TUTORIAL_MAX_STEPS];
    for (int i = 0;; i++) {
        const TutorialStep *step = &entry->steps[i];
        if (repl_tutorial_step_is_sentinel(step)) {
            break;
        }
        if (step_count >= TUTORIAL_MAX_STEPS) {
            if (err_size > 0)
                snprintf(err, (size_t)err_size,
                         "tutorial '%s' has more than %d steps",
                         entry->name ? entry->name : "?",
                         TUTORIAL_MAX_STEPS);
            return 0;
        }
        /* Inside an open block, the cursor lives on the auto-inserted
         * `}` row: label placement (which splices elsewhere) and
         * REQUIRE_VAR steps (whose satisfying decl/assign commits at a
         * free line of the user's choosing) would both fight the
         * in-block insertion point, so they are rejected until the
         * block closes. */
        if (depth > 0) {
            if (step->placement != TUTORIAL_STEP_APPEND) {
                if (err_size > 0)
                    snprintf(err, (size_t)err_size,
                             "tutorial '%s' step %d label placement not "
                             "allowed inside an open block",
                             entry->name ? entry->name : "?", i);
                return 0;
            }
            if (step->kind == TUTORIAL_STEP_KIND_REQUIRE_VAR) {
                if (err_size > 0)
                    snprintf(err, (size_t)err_size,
                             "tutorial '%s' step %d REQUIRE_VAR not "
                             "allowed inside an open block",
                             entry->name ? entry->name : "?", i);
                return 0;
            }
        }
        /* Kind-aware shape check. Slug *validity* (is the bridge aware
         * of this slug?) is a runtime check at tutorial_start because
         * it depends on the controller-installed config bridge. */
        if (step->kind == TUTORIAL_STEP_KIND_COMMAND) {
            /* `comment` is optional for COMMAND - NULL/empty commits the
             * expected command with no locked instruction row. */
            if (!step->expected) {
                if (err_size > 0)
                    snprintf(err, (size_t)err_size,
                             "tutorial '%s' step %d COMMAND missing expected",
                             entry->name ? entry->name : "?", i);
                return 0;
            }
            TutorialExpectedShape shape =
                repl_tutorial_expected_shape(step->expected);
            if (!expected_is_single_command(step->expected, shape,
                                            in_func_prologue,
                                            err, err_size))
                return 0;
            in_func_prologue =
                repl_tutorial_expected_is_func_open(step->expected) ||
                (in_func_prologue &&
                 expected_starts_with_keyword(step->expected, "float"));
            if (shape == TUTORIAL_EXPECTED_BLOCK_OPEN) {
                if (step->placement != TUTORIAL_STEP_APPEND) {
                    if (err_size > 0)
                        snprintf(err, (size_t)err_size,
                                 "tutorial '%s' step %d block-open step "
                                 "must use append placement",
                                 entry->name ? entry->name : "?", i);
                    return 0;
                }
                if (repl_tutorial_expected_is_func_open(step->expected)) {
                    if (depth > 0) {
                        if (err_size > 0)
                            snprintf(err, (size_t)err_size,
                                     "tutorial '%s' step %d func def cannot "
                                     "nest inside a block",
                                     entry->name ? entry->name : "?", i);
                        return 0;
                    }
                    if (entry->setup) {
                        if (err_size > 0)
                            snprintf(err, (size_t)err_size,
                                     "tutorial '%s' step %d func-open steps "
                                     "cannot combine with a setup scaffold "
                                     "(func relocation would desync rows)",
                                     entry->name ? entry->name : "?", i);
                        return 0;
                    }
                    if (saw_topline_nonfunc) {
                        if (err_size > 0)
                            snprintf(err, (size_t)err_size,
                                     "tutorial '%s' step %d func def must "
                                     "precede other top-level commands "
                                     "(relocation would desync rows)",
                                     entry->name ? entry->name : "?", i);
                        return 0;
                    }
                } else if (depth == 0) {
                    saw_topline_nonfunc = 1;
                }
                open_is_if[depth] = (unsigned char)
                    expected_starts_with_keyword(step->expected, "if");
                depth++;
                open_count++;
            } else if (shape == TUTORIAL_EXPECTED_BLOCK_BRANCH) {
                if (step->placement != TUTORIAL_STEP_APPEND) {
                    if (err_size > 0)
                        snprintf(err, (size_t)err_size,
                                 "tutorial '%s' step %d block-branch step "
                                 "must use append placement",
                                 entry->name ? entry->name : "?", i);
                    return 0;
                }
                if (depth < 1 || !open_is_if[depth - 1]) {
                    if (err_size > 0)
                        snprintf(err, (size_t)err_size,
                                 "tutorial '%s' step %d else branch outside "
                                 "an open if block",
                                 entry->name ? entry->name : "?", i);
                    return 0;
                }
                branch_count++;
            } else if (shape == TUTORIAL_EXPECTED_BLOCK_CLOSE) {
                if (step->placement != TUTORIAL_STEP_APPEND) {
                    if (err_size > 0)
                        snprintf(err, (size_t)err_size,
                                 "tutorial '%s' step %d close-brace step "
                                 "must use append placement",
                                 entry->name ? entry->name : "?", i);
                    return 0;
                }
                if (depth < 1) {
                    if (err_size > 0)
                        snprintf(err, (size_t)err_size,
                                 "tutorial '%s' step %d unmatched close "
                                 "brace",
                                 entry->name ? entry->name : "?", i);
                    return 0;
                }
                depth--;
            } else if (depth == 0) {
                saw_topline_nonfunc = 1;
            }
        } else if (step->kind == TUTORIAL_STEP_KIND_NOTE) {
            if (step->expected) {
                if (err_size > 0)
                    snprintf(err, (size_t)err_size,
                             "tutorial '%s' step %d NOTE must leave "
                             "expected NULL",
                             entry->name ? entry->name : "?", i);
                return 0;
            }
            if (label_is_empty(step->comment)) {
                if (err_size > 0)
                    snprintf(err, (size_t)err_size,
                             "tutorial '%s' step %d NOTE needs non-empty "
                             "comment",
                             entry->name ? entry->name : "?", i);
                return 0;
            }
            /* A label-placed NOTE parks on the target's committed COMMAND
             * row. A comment-only kind (NOTE / SET / REQUIRE /
             * REQUIRE_VAR) contributes no such row, so targeting one would
             * park on whatever happens to sit next to its comment. Setup
             * `@anchor` targets are fine - the anchor marks a row of
             * preloaded code - and are resolved further down.
             *
             * The rule is NOTE-only: a label-placed COMMAND step (STEP_AT)
             * parks on the row it is about to commit, not on the target's,
             * so splicing above a SET's comment is a coherent position for
             * it. */
            if (step->placement == TUTORIAL_STEP_LABEL &&
                !label_is_empty(step->target_label)) {
                for (int j = 0; j < i; j++) {
                    if (label_is_empty(entry->steps[j].label) ||
                        strcmp(entry->steps[j].label, step->target_label) != 0)
                        continue;
                    if (entry->steps[j].kind != TUTORIAL_STEP_KIND_COMMAND) {
                        if (err_size > 0)
                            snprintf(err, (size_t)err_size,
                                     "tutorial '%s' step %d NOTE targets step "
                                     "%d, which commits no command row",
                                     entry->name ? entry->name : "?", i, j);
                        return 0;
                    }
                    break;
                }
            }
        } else if (step->kind == TUTORIAL_STEP_KIND_SET ||
                   step->kind == TUTORIAL_STEP_KIND_REQUIRE) {
            if (step->expected) {
                if (err_size > 0)
                    snprintf(err, (size_t)err_size,
                             "tutorial '%s' step %d %s must leave "
                             "expected NULL",
                             entry->name ? entry->name : "?", i,
                             step->kind == TUTORIAL_STEP_KIND_SET
                                 ? "SET" : "REQUIRE");
                return 0;
            }
            if (label_is_empty(step->cfg_slug)) {
                if (err_size > 0)
                    snprintf(err, (size_t)err_size,
                             "tutorial '%s' step %d %s needs non-empty "
                             "cfg_slug",
                             entry->name ? entry->name : "?", i,
                             step->kind == TUTORIAL_STEP_KIND_SET
                                 ? "SET" : "REQUIRE");
                return 0;
            }
            if (label_is_empty(step->comment)) {
                if (err_size > 0)
                    snprintf(err, (size_t)err_size,
                             "tutorial '%s' step %d %s needs non-empty "
                             "comment",
                             entry->name ? entry->name : "?", i,
                             step->kind == TUTORIAL_STEP_KIND_SET
                                 ? "SET" : "REQUIRE");
                return 0;
            }
        } else if (step->kind == TUTORIAL_STEP_KIND_SET_QUIET) {
            if (step->expected) {
                if (err_size > 0)
                    snprintf(err, (size_t)err_size,
                             "tutorial '%s' step %d SET_QUIET must leave "
                             "expected NULL",
                             entry->name ? entry->name : "?", i);
                return 0;
            }
            if (label_is_empty(step->cfg_slug)) {
                if (err_size > 0)
                    snprintf(err, (size_t)err_size,
                             "tutorial '%s' step %d SET_QUIET needs non-empty "
                             "cfg_slug",
                             entry->name ? entry->name : "?", i);
                return 0;
            }
            /* A SET_QUIET never renders an instruction row, so a comment
             * on one is dead text the author expected to see. Reject it
             * rather than swallow it - the fix is a SET step. */
            if (step->comment) {
                if (err_size > 0)
                    snprintf(err, (size_t)err_size,
                             "tutorial '%s' step %d SET_QUIET must leave "
                             "comment NULL (use SET to show one)",
                             entry->name ? entry->name : "?", i);
                return 0;
            }
        } else if (step->kind == TUTORIAL_STEP_KIND_REQUIRE_VAR) {
            if (step->expected) {
                if (err_size > 0)
                    snprintf(err, (size_t)err_size,
                             "tutorial '%s' step %d REQUIRE_VAR must leave "
                             "expected NULL",
                             entry->name ? entry->name : "?", i);
                return 0;
            }
            if (label_is_empty(step->var_name)) {
                if (err_size > 0)
                    snprintf(err, (size_t)err_size,
                             "tutorial '%s' step %d REQUIRE_VAR needs "
                             "non-empty var_name",
                             entry->name ? entry->name : "?", i);
                return 0;
            }
            if (repl_eval_is_reserved_ident(step->var_name)) {
                if (err_size > 0)
                    snprintf(err, (size_t)err_size,
                             "tutorial '%s' step %d REQUIRE_VAR var_name "
                             "'%s' is reserved",
                             entry->name ? entry->name : "?", i,
                             step->var_name);
                return 0;
            }
            if (label_is_empty(step->comment)) {
                if (err_size > 0)
                    snprintf(err, (size_t)err_size,
                             "tutorial '%s' step %d REQUIRE_VAR needs "
                             "non-empty comment",
                             entry->name ? entry->name : "?", i);
                return 0;
            }
        } else {
            if (err_size > 0)
                snprintf(err, (size_t)err_size,
                         "tutorial '%s' step %d unknown kind",
                         entry->name ? entry->name : "?", i);
            return 0;
        }

        /* Unique non-empty labels - and no shadowing of a `// @anchor`
         * the setup scaffold defines, so a target_label always
         * resolves unambiguously to one anchor. */
        if (!label_is_empty(step->label)) {
            for (int j = 0; j < i; j++) {
                if (!label_is_empty(entry->steps[j].label) &&
                    strcmp(entry->steps[j].label, step->label) == 0) {
                    if (err_size > 0)
                        snprintf(err, (size_t)err_size,
                                 "tutorial '%s' step %d duplicate label '%s'",
                                 entry->name ? entry->name : "?", i,
                                 step->label);
                    return 0;
                }
            }
            if (setup_defines_anchor(entry, step->label)) {
                if (err_size > 0)
                    snprintf(err, (size_t)err_size,
                             "tutorial '%s' step %d label '%s' collides "
                             "with a setup anchor",
                             entry->name ? entry->name : "?", i,
                             step->label);
                return 0;
            }
        }

        if (step->placement == TUTORIAL_STEP_APPEND) {
            if (!label_is_empty(step->target_label)) {
                if (err_size > 0)
                    snprintf(err, (size_t)err_size,
                             "tutorial '%s' step %d append placement must not "
                             "set target_label",
                             entry->name ? entry->name : "?", i);
                return 0;
            }
        } else if (step->placement == TUTORIAL_STEP_LABEL) {
            if (label_is_empty(step->target_label)) {
                if (err_size > 0)
                    snprintf(err, (size_t)err_size,
                             "tutorial '%s' step %d label placement needs "
                             "non-empty target_label",
                             entry->name ? entry->name : "?", i);
                return 0;
            }
            int found = 0;
            for (int j = 0; j < i; j++) {
                if (!label_is_empty(entry->steps[j].label) &&
                    strcmp(entry->steps[j].label, step->target_label) == 0) {
                    found = 1;
                    break;
                }
            }
            /* A target can also name a `// @anchor` the setup scaffold
             * defines - that's how steps splice new commands INTO
             * preloaded code (resolved at step entry by walking the live
             * document's comment rows). */
            if (!found && setup_defines_anchor(entry, step->target_label))
                found = 1;
            if (!found) {
                if (err_size > 0)
                    snprintf(err, (size_t)err_size,
                             "tutorial '%s' step %d target_label '%s' is "
                             "missing or forward-referenced",
                             entry->name ? entry->name : "?", i,
                             step->target_label);
                return 0;
            }
        } else if (step->placement == TUTORIAL_STEP_REPLACE) {
            const char *problem = replace_step_problem(entry, i);
            if (problem) {
                if (err_size > 0)
                    snprintf(err, (size_t)err_size,
                             "tutorial '%s' step %d edit step %s",
                             entry->name ? entry->name : "?", i, problem);
                return 0;
            }
        } else {
            if (err_size > 0)
                snprintf(err, (size_t)err_size,
                         "tutorial '%s' step %d unknown placement",
                         entry->name ? entry->name : "?", i);
            return 0;
        }
        step_count++;
    }

    /* Every block that opens must close before the tutorial ends -
     * otherwise teardown leaves the learner inside a half-typed block
     * and the trailing auto-`}` never gets its matching step. */
    if (depth != 0) {
        if (err_size > 0)
            snprintf(err, (size_t)err_size,
                     "tutorial '%s' ends inside an open block "
                     "(missing '}' step)",
                     entry->name ? entry->name : "?");
        return 0;
    }

    /* Every preloaded prelude row is locked: the injected scene-clear
     * rows (TUTORIAL_SCENE_PRELUDE_ROWS - the clear-color pair plus the
     * comment + glClear the runner loads ahead of every tutorial) plus every
     * setup line, plus up to one
     * baseline lock per step. A commented block-open needs TWO additional
     * locks for its committed header + auto-`}` (the baseline step lock is
     * its instruction comment); a comment-less open needs only one extra,
     * but budgeting two for every open is a safe upper bound. A branch
     * similarly needs one extra lock for its committed separator row.
     * Counting every setup line (metadata headers included) also
     * overcounts - safely. Check even without setup so the relationship
     * remains sound if either capacity constant changes. */
    {
        int setup_count = 0;
        if (entry->setup) {
            while (entry->setup[setup_count])
                setup_count++;
        }
        if (TUTORIAL_SCENE_PRELUDE_ROWS + setup_count + step_count +
            2 * open_count + branch_count > TUTORIAL_LOCKED_LINE_MAX) {
            if (err_size > 0)
                snprintf(err, (size_t)err_size,
                         "tutorial '%s' prelude + setup lines (%d) + steps (%d) "
                         "+ block-shape extra locks (%d) exceed the locked-line "
                         "capacity (%d)",
                         entry->name ? entry->name : "?",
                         setup_count, step_count,
                         2 * open_count + branch_count,
                         TUTORIAL_LOCKED_LINE_MAX);
            return 0;
        }
    }
    return 1;
}
