/*
 * tests/test_glr_camera.c - Unit tests for camera boundaries, easing, and auto-rotation.
 */
#include "app/glr_camera.h"
#include "support/test_harness.h"
#include "gl_includes.h"
#include <stdio.h>
#include <math.h>
#include <string.h>

static TestHarness g_harness = TEST_HARNESS_INIT;

#define ASSERT_TRUE(label, cond) \
    TEST_ASSERT_TRUE(&g_harness, label, cond)

#define ASSERT_INT_EQ(label, got, exp) \
    TEST_ASSERT_INT(&g_harness, label, got, exp)

#define ASSERT_FLOAT_NEAR(label, got, exp, eps) \
    ASSERT_TRUE(label, fabsf((got) - (exp)) < (eps))

static void test_camera_pitch_bounds(void) {
    glr_camera_reset_default();

    /* 1. Verify direct drag pitch clamping (left button drag) */
    glr_camera_mouse_event(GLUT_LEFT_BUTTON, GLUT_DOWN, 0, 0, 0);
    glr_camera_drag_motion(0, 1000); /* Drag down a lot to increase pitch */
    ASSERT_FLOAT_NEAR("L-drag down clamps pitch to CAM_RX_MAX", glr_camera().rx, 89.0f, 0.001f);

    glr_camera_drag_motion(0, -2000); /* Drag up a lot to decrease pitch */
    ASSERT_FLOAT_NEAR("L-drag up clamps pitch to CAM_RX_MIN", glr_camera().rx, -89.0f, 0.001f);
    glr_camera_mouse_event(GLUT_LEFT_BUTTON, GLUT_UP, 0, 0, 0);

    /* 2. Verify tick pitch clamping via carry velocity */
    glr_camera_reset_default();
    glr_camera_mouse_event(GLUT_LEFT_BUTTON, GLUT_DOWN, 0, 0, 0);
    glr_camera_drag_motion(0, 500); /* drag to gain velocity */
    glr_camera_mouse_event(GLUT_LEFT_BUTTON, GLUT_UP, 0, 0, 0); /* release button to let tick apply velocity */

    /* Tick multiple times to let velocity move it beyond the max and verify clamp */
    for (int i = 0; i < 50; i++) {
        glr_camera_tick();
    }
    ASSERT_FLOAT_NEAR("Tick with velocity clamps pitch to CAM_RX_MAX", glr_camera().rx, 89.0f, 0.001f);
}

static void test_camera_distance_bounds(void) {
    glr_camera_reset_default();

    /* 1. Verify drag distance clamping (middle button drag) */
    glr_camera_mouse_event(GLUT_MIDDLE_BUTTON, GLUT_DOWN, 0, 0, 0);
    glr_camera_drag_motion(0, 10000); /* Zoom out a lot */
    ASSERT_FLOAT_NEAR("M-drag clamps distance to CAM_DIST_MAX", glr_camera().dist, 50.0f, 0.001f);

    glr_camera_drag_motion(0, -10000); /* Zoom in a lot */
    ASSERT_FLOAT_NEAR("M-drag clamps distance to CAM_DIST_MIN", glr_camera().dist, 0.5f, 0.001f);
    glr_camera_mouse_event(GLUT_MIDDLE_BUTTON, GLUT_UP, 0, 0, 0);

    /* 2. Verify tick distance clamping via zoom velocity */
    glr_camera_reset_default();
    glr_camera_add_zoom_velocity(100.0f); /* Add huge zoom velocity */
    glr_camera_tick();
    ASSERT_FLOAT_NEAR("Tick with zoom velocity clamps to CAM_DIST_MAX", glr_camera().dist, 50.0f, 0.001f);

    glr_camera_add_zoom_velocity(-100.0f); /* Add huge negative zoom velocity */
    glr_camera_tick();
    ASSERT_FLOAT_NEAR("Tick with negative zoom velocity clamps to CAM_DIST_MIN", glr_camera().dist, 0.5f, 0.001f);
}

#if GLR_WHEEL_ZOOM_LOG_SPACE
/* Wheel zoom velocity is log space on a discrete-detent wheel source
 * (X11, Emscripten) - glr_camera_tick applies dist *= expf(vel) - so one
 * notch covers the same fraction of the distance at any zoom level. The
 * additive form it replaced was 22% of the range at CAM_DIST_MIN and 0.2%
 * at CAM_DIST_MAX, which read as a dead wheel exactly where there was the
 * most room to travel. Native macOS/Cocoa keeps the additive form (see
 * GLR_WHEEL_ZOOM_LOG_SPACE in config.h), tuned for its dense trackpad
 * event stream instead. */
static void test_camera_zoom_is_proportional(void) {
    float near_ratio, far_ratio;

    glr_camera_reset_default();
    glr_camera_set(0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    glr_camera_add_zoom_velocity(0.1f);
    glr_camera_tick();
    near_ratio = glr_camera().dist / 2.0f;

    glr_camera_reset_default();
    glr_camera_set(0.0f, 0.0f, 20.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    glr_camera_add_zoom_velocity(0.1f);
    glr_camera_tick();
    far_ratio = glr_camera().dist / 20.0f;

    ASSERT_FLOAT_NEAR("Zoom velocity is an e-fold of distance",
                      near_ratio, expf(0.1f), 0.0001f);
    ASSERT_FLOAT_NEAR("Same velocity is the same ratio 10x further out",
                      far_ratio, near_ratio, 0.0001f);
}
#else
/* Native macOS/Cocoa keeps additive zoom velocity: dist += vel, a fixed
 * number of units per notch regardless of current distance. */
static void test_camera_zoom_is_additive(void) {
    float near_delta, far_delta;
    float near_dist, far_dist;

    glr_camera_reset_default();
    glr_camera_set(0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    glr_camera_add_zoom_velocity(0.1f);
    glr_camera_tick();
    near_dist = glr_camera().dist;
    near_delta = near_dist - 2.0f;

    glr_camera_reset_default();
    glr_camera_set(0.0f, 0.0f, 20.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    glr_camera_add_zoom_velocity(0.1f);
    glr_camera_tick();
    far_dist = glr_camera().dist;
    far_delta = far_dist - 20.0f;

    ASSERT_FLOAT_NEAR("Zoom velocity is a constant unit delta",
                      near_delta, 0.1f, 0.0001f);
    ASSERT_FLOAT_NEAR("Same velocity is the same delta 10x further out",
                      far_delta, near_delta, 0.0001f);
}
#endif

#ifdef __EMSCRIPTEN__
/* The web bridge (packaging/web/gl4es_bootstrap.c) switches profiles at
 * runtime: COCOA once on Apple hosts, else DETENT per mouse notch and
 * PRECISE per accumulated touchpad tick. PRECISE must stay log-space (the
 * bridge flips between it and DETENT mid-glide) and travel a tenth of a
 * DETENT notch per tick, so ~100 px of touchpad zooms as far as a notch. */
static void test_camera_web_wheel_zoom_profiles(void) {
    float detent_travel, precise_travel;

    glr_camera_set_wheel_zoom_profile(GLR_WHEEL_ZOOM_PROFILE_PRECISE);
    ASSERT_FLOAT_NEAR("PRECISE selects its own step",
                      glr_camera_wheel_zoom_step(),
                      GLR_WHEEL_ZOOM_STEP_PRECISE, 1e-7f);
    glr_camera_reset_default();
    glr_camera_set(0.0f, 0.0f, 20.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    glr_camera_add_zoom_velocity(0.1f);
    glr_camera_tick();
    ASSERT_FLOAT_NEAR("PRECISE zoom is log-space",
                      glr_camera().dist / 20.0f, expf(0.1f), 0.0001f);

    detent_travel = GLR_WHEEL_ZOOM_STEP_DETENT / (1.0f - CAM_DECAY_ZOOM_DETENT);
    precise_travel = GLR_WHEEL_ZOOM_STEP_PRECISE / (1.0f - CAM_DECAY_ZOOM_PRECISE);
    ASSERT_TRUE("A PRECISE tick travels ~a tenth of a DETENT notch",
                fabsf(precise_travel / detent_travel - 0.1f) < 0.01f);

    glr_camera_set_wheel_zoom_profile(GLR_WHEEL_ZOOM_PROFILE_COCOA);
    glr_camera_reset_default();
    glr_camera_set(0.0f, 0.0f, 20.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    glr_camera_add_zoom_velocity(0.1f);
    glr_camera_tick();
    ASSERT_FLOAT_NEAR("COCOA zoom is additive",
                      glr_camera().dist, 20.1f, 0.0001f);

    glr_camera_set_wheel_zoom_profile(-1);
    ASSERT_FLOAT_NEAR("An unknown profile falls back to DETENT",
                      glr_camera_wheel_zoom_step(),
                      GLR_WHEEL_ZOOM_STEP_DETENT, 1e-7f);

    glr_camera_set_wheel_zoom_profile(GLR_WHEEL_ZOOM_PROFILE_DETENT);
    glr_camera_reset_default();
}
#endif

static void test_camera_easing_and_decay(void) {
    glr_camera_reset_default();

    /* 1. Test basic target easing active state */
    glr_camera_ease_to(45.0f, 45.0f, 10.0f, 1.0f, 2.0f, 3.0f);
    ASSERT_TRUE("Target ease is active", glr_camera_target_active());

    /* 2. Custom target decay override and boundary clamping */
    glr_camera_set_target_decay(-1.0f); /* Underflow: clamped to 0.0f (instant snap) */
    glr_camera_tick();
    ASSERT_TRUE("Decay underflow snaps target instantly on tick", !glr_camera_target_active());
    ASSERT_FLOAT_NEAR("Snapped to target pitch", glr_camera().rx, 45.0f, 0.001f);
    ASSERT_FLOAT_NEAR("Snapped to target yaw", glr_camera().ry, 45.0f, 0.001f);
    ASSERT_FLOAT_NEAR("Snapped to target distance", glr_camera().dist, 10.0f, 0.001f);

    /* 3. Decay overflow clamping */
    glr_camera_ease_to(0.0f, 0.0f, 5.0f, 0.0f, 0.0f, 0.0f);
    glr_camera_set_target_decay(2.0f); /* Overflow: clamped to 0.999f (extremely slow ease) */
    glr_camera_tick();
    ASSERT_TRUE("Decay overflow remains active (does not snap)", glr_camera_target_active());
    /* Verify it moved only slightly */
    ASSERT_TRUE("Moved slightly towards 0 pitch", glr_camera().rx < 45.0f);
}

static void test_camera_reconstruction_scope(void) {
    GlrCameraState before;
    GlrCameraState after;

    glr_camera_reset_default();
    glr_camera_set(12.0f, 24.0f, 8.0f, 1.0f, 2.0f, 3.0f, 0.0f);

    /* A target that existed before reconstruction is preserved and frozen. */
    glr_camera_ease_to(20.0f, 40.0f, 9.0f, 4.0f, 5.0f, 6.0f);
    before = glr_camera();
    glr_camera_reconstruction_begin();
    glr_camera_tick();
    after = glr_camera();
    ASSERT_TRUE("pre-existing ease remains active while reconstructing",
                glr_camera_target_active());
    ASSERT_FLOAT_NEAR("reconstruction freezes existing camera rx",
                      after.rx, before.rx, 0.001f);
    ASSERT_FLOAT_NEAR("reconstruction freezes existing camera tx",
                      after.tx, before.tx, 0.001f);

    /* An ease authored by the reconstructed prefix resolves immediately. */
    glr_camera_ease_to(-15.0f, 75.0f, 6.5f, -1.0f, -2.0f, -3.0f);
    after = glr_camera();
    ASSERT_TRUE("reconstructed ease completes immediately",
                !glr_camera_target_active());
    ASSERT_FLOAT_NEAR("reconstructed ease snaps rx", after.rx, -15.0f, 0.001f);
    ASSERT_FLOAT_NEAR("reconstructed ease snaps ry", after.ry, 75.0f, 0.001f);
    ASSERT_FLOAT_NEAR("reconstructed ease snaps distance",
                      after.dist, 6.5f, 0.001f);
    ASSERT_FLOAT_NEAR("reconstructed ease snaps tx", after.tx, -1.0f, 0.001f);

    glr_camera_reconstruction_end();
    glr_camera_ease_to(5.0f, 10.0f, 5.0f, 0.0f, 0.0f, 0.0f);
    ASSERT_TRUE("normal ease restored after reconstruction",
                glr_camera_target_active());
    before = glr_camera();
    glr_camera_tick();
    ASSERT_TRUE("normal ease advances after reconstruction",
                glr_camera().rx > before.rx);
}

static void test_camera_auto_rotation_and_focus(void) {
    glr_camera_reset_default();

    /* 1. Focus Origin */
    glr_camera_set(10.0f, 20.0f, 5.0f, 5.0f, 5.0f, 5.0f, 0.0f);
    glr_camera_focus_origin();
    ASSERT_TRUE("Focus origin activates target ease", glr_camera_target_active());
    glr_camera_set_target_decay(0.0f); /* Snap */
    glr_camera_tick();
    ASSERT_FLOAT_NEAR("Focused tx = 0", glr_camera().tx, 0.0f, 0.001f);
    ASSERT_FLOAT_NEAR("Focused ty = 0", glr_camera().ty, 0.0f, 0.001f);
    ASSERT_FLOAT_NEAR("Focused tz = 0", glr_camera().tz, 0.0f, 0.001f);

    /* 2. Auto-Rotation */
    glr_camera_reset_default();
    glr_camera_mut()->auto_rotate = 1;
    glr_camera_set_control_mode(GLR_CAMERA_CONTROL_3D);

    float start_ry = glr_camera().ry;
    glr_camera_tick();
    float new_ry = glr_camera().ry;
    ASSERT_TRUE("Yaw changed due to auto-rotate", new_ry != start_ry);
    ASSERT_FLOAT_NEAR("Yaw auto-rotated by 0.3 degrees", new_ry - start_ry, 0.3f, 0.001f);

    /* Auto-rotation should NOT happen when target ease is active */
    glr_camera_ease_to(0.0f, 0.0f, 5.0f, 0.0f, 0.0f, 0.0f);
    start_ry = glr_camera().ry;
    glr_camera_tick();
    /* Auto-rotate is skipped during ease target ticks */
    ASSERT_TRUE("No auto-rotate when easing is active", glr_camera_target_active() || glr_camera().ry == start_ry);
}

/* Pose interpolation + change detection used by accum motion blur. */
static void test_camera_pose_lerp_and_changed(void) {
    printf("--- camera pose lerp + change detection ---\n");

    GlrCameraPose a = { .rx = 10.0f, .ry =  20.0f, .dist = 4.0f,
                        .tx = 0.0f,  .ty =  0.0f,  .tz = 0.0f };
    GlrCameraPose b = { .rx = 30.0f, .ry =  60.0f, .dist = 8.0f,
                        .tx = 2.0f,  .ty = -4.0f,  .tz = 1.0f };

    /* Endpoints. */
    GlrCameraPose p0 = glr_camera_pose_lerp(&a, &b, 0.0f);
    ASSERT_FLOAT_NEAR("lerp f=0 rx -> a",   p0.rx,   a.rx,   1e-4f);
    ASSERT_FLOAT_NEAR("lerp f=0 dist -> a", p0.dist, a.dist, 1e-4f);
    GlrCameraPose p1 = glr_camera_pose_lerp(&a, &b, 1.0f);
    ASSERT_FLOAT_NEAR("lerp f=1 ry -> b",   p1.ry,   b.ry,   1e-4f);
    ASSERT_FLOAT_NEAR("lerp f=1 ty -> b",   p1.ty,   b.ty,   1e-4f);

    /* Midpoint is the linear average for non-wrapping axes. */
    GlrCameraPose pm = glr_camera_pose_lerp(&a, &b, 0.5f);
    ASSERT_FLOAT_NEAR("lerp mid dist", pm.dist, 6.0f,  1e-4f);
    ASSERT_FLOAT_NEAR("lerp mid ry",   pm.ry,   40.0f, 1e-4f);
    ASSERT_FLOAT_NEAR("lerp mid tz",   pm.tz,   0.5f,  1e-4f);

    /* Angle wrap: 350 -> 10 should cross 0/360 the short way (~0), not 180. */
    GlrCameraPose w0 = { .ry = 350.0f };
    GlrCameraPose w1 = { .ry =  10.0f };
    GlrCameraPose wm = glr_camera_pose_lerp(&w0, &w1, 0.5f);
    float wm_ry = fmodf(wm.ry + 360.0f, 360.0f);
    ASSERT_TRUE("lerp wraps short way (near 0/360, not 180)",
                wm_ry < 1.0f || wm_ry > 359.0f);

    /* Change detection. */
    ASSERT_TRUE("identical poses -> unchanged",
                glr_camera_pose_changed(&a, &a) == 0);
    GlrCameraPose tiny = a;
    tiny.ry += 0.001f;   /* below CAM_TARGET_ANGLE_EPS (0.01) */
    tiny.tx += 0.0001f;  /* below CAM_TARGET_POS_EPS (0.001) */
    ASSERT_TRUE("sub-epsilon nudge -> unchanged",
                glr_camera_pose_changed(&a, &tiny) == 0);
    GlrCameraPose big = a;
    big.ry += 1.0f;
    ASSERT_TRUE("supra-epsilon angle -> changed",
                glr_camera_pose_changed(&a, &big) == 1);
    GlrCameraPose moved = a;
    moved.tx += 0.1f;
    ASSERT_TRUE("supra-epsilon translate -> changed",
                glr_camera_pose_changed(&a, &moved) == 1);
}

int main(void) {
    printf("--- glr_camera tests ---\n");

    test_camera_pitch_bounds();
    test_camera_distance_bounds();
#if GLR_WHEEL_ZOOM_LOG_SPACE
    test_camera_zoom_is_proportional();
#else
    test_camera_zoom_is_additive();
#endif
#ifdef __EMSCRIPTEN__
    test_camera_web_wheel_zoom_profiles();
#endif
    test_camera_easing_and_decay();
    test_camera_reconstruction_scope();
    test_camera_auto_rotation_and_focus();
    test_camera_pose_lerp_and_changed();

    printf("\n");
    return test_harness_report(&g_harness, "test_glr_camera");
}
