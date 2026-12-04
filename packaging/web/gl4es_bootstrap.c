#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <GL/gl.h>   /* gl4es's header (its -I precedes); maps gl* -> gl4es_gl* */
#include "app/glr_log_prefix.h"  /* GLR_LOG_TAG - one tag across the console */

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#ifdef __EMSCRIPTEN__
/* gl-repl provides these. Keep weak no-ops so the bootstrap remains
 * reusable for smaller one-file samples that do not link the REPL
 * controller / camera. */
__attribute__((weak)) void glr_ctrl_mousewheel(int wheel, int direction, int x, int y) {
    (void)wheel;
    (void)direction;
    (void)x;
    (void)y;
}
__attribute__((weak)) void glr_camera_set_wheel_zoom_profile(int profile) {
    (void)profile;
}
#endif

/* Emscripten's built-in JS GLUT (library_glut.js) supplies the windowing/
 * event layer (the patched freeglut renames its own windowing to fg_glut*
 * so the JS implementation wins), but it does not implement
 * glutExtensionSupported. Newer samples (gl-repl's runtime GL capability
 * detection) call it, so provide the standard token-scan over the live GL
 * extension string here. glGetString resolves to gl4es via the forced
 * gl4es <GL/gl.h> include every TU is compiled with. */
int glutExtensionSupported(const char *extension) {
    const char *exts, *start;
    size_t len;

    if (!extension || !*extension || strchr(extension, ' ')) return 0;
    exts = (const char *)glGetString(GL_EXTENSIONS);
    if (!exts) return 0;

    len = strlen(extension);
    for (start = exts; (start = strstr(start, extension)) != NULL; start += len) {
        if ((start == exts || start[-1] == ' ') &&
            (start[len] == ' ' || start[len] == '\0')) {
            return 1;
        }
    }
    return 0;
}

// Forward declaration of a initialization function
// This can be optionally defined in the sample code.
__attribute__((weak)) void initialize_gl4es(void) {
    // Default empty implementation
}

// This attribute tells the linker to execute this function
// before main() is called.
__attribute__((constructor)) void gl4es_bootstrap(void) {
    printf(GLR_LOG_TAG "initializing gl4es configuration...\n");

    // --- GL4ES Configuration ---
    // These behave just like the environment variables you might set in a shell.

    // 1. Enable Non-Power-Of-Two texture support (Crucial for UI/Fonts)
    setenv("LIBGL_NPOT", "1", 1);

    // 2. Force ES 2.0 backend (since we are compiling for WebGL 2)
    setenv("LIBGL_ES", "2", 1);

    // 3. (Optional) Show gl4es debug info in the browser console
    setenv("LIBGL_DEBUG", "1", 1);

#ifdef __EMSCRIPTEN__
    /* Tag the WebGL drawing buffer Display-P3 so the web build's colors are as
     * vibrant as the native build on wide-gamut displays. JS GLUT creates the
     * context lazily inside glutCreateWindow (after this ctor runs), and tagging
     * it mid-creation (wrapping getContext) proved unreliable - GLUT's initial
     * reshape resizes the drawing buffer right after. So defer until the live
     * context is current (Module.ctx, set by GL.makeContextCurrent) and tag it
     * then, matching the timing that worked when called from the app. No-op on
     * sRGB panels / browsers lacking the property. */
    EM_ASM({
        function tagP3() {
            var gl = Module['ctx'];
            if (!gl || !('drawingBufferColorSpace' in gl)) return false;
            try { gl.drawingBufferColorSpace = 'display-p3'; } catch (e) { return false; }
            console.log('GLREPL: drawingBufferColorSpace = display-p3');
            return true;
        }
        if (!tagP3()) {
            var tries = 0;
            var iv = setInterval(function() {
                if (tagP3() || ++tries > 200) clearInterval(iv); /* ~10s cap */
            }, 50);
        }
    });

    /* Browser input defaults are hostile to a GLUT-style canvas: wheel scrolls
     * the page, middle-click can start browser autoscroll, right-click opens a
     * menu, and keys like Space/Backspace/arrows/F-keys/Ctrl+S go to the
     * browser unless the canvas owns focus and cancels the default action.
     * Emscripten's GLUT layer still receives the events because these handlers
     * only call preventDefault(); they do not stop propagation. The explicit
     * wheel bridge covers runtimes that do not implement freeglut's
     * glutMouseWheelFunc extension. */
    EM_ASM({
        var wheelCallback = $0;
        var zoomProfileCallback = $1;

        /* Wheel damping, mirroring the native freeglut Cocoa backend
         * (third_party/freeglut/src/cocoa/fg_window_cocoa.m, scrollWheel:).
         *
         * glr_ctrl_mousewheel is magnitude-blind: route_wheel applies one
         * fixed unit (GLR_WHEEL_ZOOM_STEP, or one code-panel line) per call,
         * so sensitivity is purely the callback rate and all damping must
         * happen here. Cocoa scales precise (trackpad / Magic Mouse) deltas
         * by 0.1, accumulates, and emits one callback per whole threshold
         * unit -- which is why a macOS trackpad gesture, ~60-120 small pixel
         * events plus a momentum tail, does not fly past the scene natively.
         *
         * The DOM has no hasPreciseScrollingDeltas equivalent, and it does
         * NOT preserve Cocoa's units: Blink reports a real wheel notch on
         * macOS as deltaMode 0 / deltaY ~100, the same pixel scale as the
         * trackpad's ~4, where Cocoa would report a non-precise +-1. So the
         * precise/discrete split has to be inferred per event -- gating on
         * navigator.platform alone would scale a genuine notch to 10 ticks.
         *
         * The same holds off Apple: a Windows Precision Touchpad (Chromium's
         * DirectManipulation path) or a libinput touchpad sends the same
         * dense stream of small pixel deltas plus a momentum tail, and one
         * tick per DOM event made a single swipe fly through dozens of lines
         * or zoom notches. So the accumulator runs on every host; what stays
         * Apple-only is the camera's additive COCOA curve (below). */
        var GLR_WHEEL_NOTCH = 1.0;      /* accumulated units per callback */
        var GLR_WHEEL_PRECISE_SCALE = 0.1;  /* == Cocoa's precise-delta scale */
        var GLR_WHEEL_LINES_PER_NOTCH = 3.0;
        var GLR_WHEEL_NOTCH_PAGES = 3.0;    /* deltaMode 2 is unbounded; cap it */
        var GLR_WHEEL_MAX_TICKS = 8;    /* per event; Cocoa's while() is unbounded */
        var glrWheelAccum = 0.0;

        /* Apple hosts keep the camera's additive COCOA zoom curve, matching the
         * native Cocoa backend the bridge was tuned against. iPadOS reports
         * "MacIntel", which is fine (touch scroll wants the same curve).
         * userAgentData.platform is the non-deprecated spelling; navigator
         * .platform still works everywhere. */
        var glrWheelCocoaHost = (function() {
            var p = "";
            try {
                if (navigator.userAgentData && navigator.userAgentData.platform)
                    p = navigator.userAgentData.platform;
            } catch (e) {}
            if (!p) p = navigator.platform || navigator.userAgent || "";
            p = p.toLowerCase();
            return p.indexOf("mac") >= 0 || p.indexOf("iphone") >= 0 ||
                   p.indexOf("ipad") >= 0;
        })();

        /* glr_camera_set_wheel_zoom_profile() values (GLR_WHEEL_ZOOM_PROFILE_*,
         * app/glr_camera.h). Everywhere but Apple the curve follows the
         * event's source: a real notch zooms a DETENT step, a tick
         * accumulated from touchpad pixels a PRECISE one (a tenth of the
         * travel - ~100 px of touchpad is one notch). Both are log-space, so
         * switching mid-glide keeps the momentum meaningful. Set before each
         * callback, and only when it changes. */
        var GLR_ZOOM_PROFILE_DETENT = 0;
        var GLR_ZOOM_PROFILE_COCOA = 1;
        var GLR_ZOOM_PROFILE_PRECISE = 2;
        var glrZoomProfile = -1;

        function glrSelectZoomProfile(precise) {
            var want = glrWheelCocoaHost ? GLR_ZOOM_PROFILE_COCOA :
                       (precise ? GLR_ZOOM_PROFILE_PRECISE : GLR_ZOOM_PROFILE_DETENT);
            if (want === glrZoomProfile || !zoomProfileCallback) return;
            glrZoomProfile = want;
            getWasmTableEntry(zoomProfileCallback)(want);
        }
        glrSelectZoomProfile(false);

        /* Signed tick count for one event, or null if it carries no whole
         * notch and must go through the accumulator. */
        function glrWheelDiscreteTicks(event, mode) {
            var wd;
            /* Line / page mode is only ever produced by a discrete wheel
             * (Firefox reports +-3 lines per notch on a real wheel; its
             * trackpad path uses pixel mode). */
            if (mode === 1)
                return event.deltaY / GLR_WHEEL_LINES_PER_NOTCH;
            if (mode === 2)
                return event.deltaY * GLR_WHEEL_NOTCH_PAGES;
            /* Pixel mode: Blink/WebKit normalize a real wheel notch to a
             * wheelDeltaY that is an exact multiple of 120, while trackpad
             * events land on arbitrary (often fractional) values. A fast
             * trackpad flick can hit deltaY 40 -> wheelDeltaY 120 and be
             * misread as one notch, which under-scrolls that single event
             * rather than over-scrolling -- the safe direction. */
            wd = event.wheelDeltaY;
            if (typeof wd === 'number' && wd !== 0 && wd % 120 === 0)
                return -wd / 120;
            return null;
        }

        /* Plain (no Shift/Alt) Ctrl/Cmd+C/X/V: the browser/OS clipboard owns
         * these on web, not JS GLUT's keyboardFunc route (see below and the
         * getASCIIKey override) -- Ctrl+Shift+C (reset camera) and
         * Ctrl+Shift+V (view mode toggle) are NOT clipboard shortcuts and
         * must keep flowing to GLUT unchanged, hence the shiftKey bail-out. */
        function glrIsPlainClipboardCombo(event) {
            if (event.shiftKey || event.altKey) return false;
            if (!(event.ctrlKey || event.metaKey)) return false;
            var key = (event.key || '').toLowerCase();
            if (key === 'c' || key === 'x' || key === 'v') return true;
            var code = event.code || '';
            if (code === 'KeyC' || code === 'KeyX' || code === 'KeyV') return true;
            var kc = event.keyCode;
            return kc === 67 || kc === 88 || kc === 86;
        }

        /* Emscripten's own library_glut.js registers a handler on window for the
         * legacy 'mousewheel' / 'DOMMouseScroll' events (GLUT.onMouseWheel) that
         * synthesizes a GLUT mouse button 3/4 GLUT_DOWN with no matching UP. That
         * collides with the clean canvas 'wheel' bridge below: the synthetic
         * button press leaves a pointer button "stuck" and resets the camera zoom
         * velocity the bridge just added, so 3D-scene zoom never happens (the
         * code-panel scroll path, which ignores button state, still works - hence
         * wheel appears to work there but not in the scene).
         *
         * Neutralize GLUT's handler at the source by stubbing it out. GLUT reads
         * GLUT.onMouseWheel only when it registers the listener, inside glutInit
         * (called from main, after this ctor), so overwriting it now means the
         * stub is what gets registered. This touches no event propagation, so the
         * bridge's 'wheel' listener is completely unaffected. */
        if (typeof GLUT !== 'undefined') {
            GLUT.onMouseWheel = function() {};

            /* Backspace fix: emscripten's GLUT maps keyCode 8 to a non-standard
             * "special" key (120) routed to glutSpecialFunc, instead of
             * delivering ASCII 8 to glutKeyboardFunc the way real GLUT/freeglut
             * does. gl-repl's editor expects KEY_BACKSPACE (ASCII 8) on the
             * keyboard callback, and nothing handles special-120, so backspace is
             * dead. Re-route at the source: drop backspace from the special-key
             * map so onKeydown falls through to the ASCII path, and emit 8 there
             * (keeping modifiers, unlike stock getASCIIKey which returns null
             * under ctrl/alt/meta - gl-repl reads modifiers separately). Forward
             * delete (keyCode 46 -> 111 GLUT_KEY_DELETE) is left alone; gl-repl
             * already handles it. */
            var glrOrigSpecialKey = GLUT.getSpecialKey;
            GLUT.getSpecialKey = function(keycode) {
                if (keycode === 8) return null;
                return glrOrigSpecialKey(keycode);
            };
            var glrOrigAsciiKey = GLUT.getASCIIKey;
            GLUT.getASCIIKey = function(event) {
                var kc = event['keyCode'];
                var key = event['key'] || "";
                var code = event['code'] || "";
                if (kc === 8) return 8;
                /* Browser/OS clipboard is authoritative for plain Ctrl/Cmd+C/X/V
                 * on web (see packaging/web/shell.html's copy/cut/paste
                 * listeners). Returning null here means onKeydown's
                 * `key !== null && GLUT.keyboardFunc` check is false, so it
                 * calls neither keyboardFunc (gl-repl's own Ctrl+C/X/V path,
                 * which would otherwise also fire) nor preventDefault() --
                 * leaving the key's default action live, which is what makes
                 * the browser synthesize the native copy/cut/paste event. */
                if (glrIsPlainClipboardCombo(event)) return null;
                /* Emscripten's stock punctuation table omits the backquote
                 * key entirely (DOM keyCode 192), so gl-repl never receives
                 * the ASCII '`' bound to the variable-panel toggle. Accept
                 * both the modern code and legacy keyCode forms; preserve
                 * Shift+Backquote as '~' for normal editor input. */
                if (!event['ctrlKey'] && !event['altKey'] && !event['metaKey'] &&
                    (code === "Backquote" || kc === 192 ||
                     key === "`" || key === "~")) {
                    return event['shiftKey'] ? 126 : 96;
                }
                /* Emscripten's stock GLUT returns raw digit keyCodes for
                 * Shift+0..9 (`1` instead of `!`, etc.; its source has a TODO
                 * for this case). Match the US keyboard symbols that native
                 * GLUT receives from the OS for shifted number-row keys. */
                if (event['shiftKey'] && !event['ctrlKey'] &&
                    !event['altKey'] && !event['metaKey'] &&
                    kc >= 48 && kc <= 57) {
                    return ")!@#$%^&*(".charCodeAt(kc - 48);
                }
                /* Ctrl+slash: the editor's comment toggle is native GLUT's
                 * ASCII '/' plus CTRL modifier, not a KEY_CTRL_* control byte.
                 * Stock getASCIIKey drops it for the same "any modifier"
                 * reason as Ctrl+letters. */
                if (event['ctrlKey'] && !event['altKey'] &&
                    !event['metaKey'] &&
                    (key === "/" || (!event['shiftKey'] &&
                                      (code === "Slash" || kc === 191)))) {
                    return 47;
                }
                /* Ctrl+= / Ctrl+- (accum passes step) and their numpad twins:
                 * dropped by the same "any modifier" rule. Native GLUT
                 * delivers the plain ASCII punctuation with CTRL set in
                 * glutGetModifiers, which is what the router's
                 * glr_ctrl_router_handle_accum_samples_key matches. Returning
                 * a key also makes onKeydown call preventDefault(), which
                 * suppresses the browser's default Ctrl+=/- page zoom on
                 * platforms where that binding exists. */
                if (event['ctrlKey'] && !event['altKey'] && !event['metaKey']) {
                    if (code === "Equal" || kc === 187)
                        return event['shiftKey'] ? 43 /* '+' */ : 61 /* '=' */;
                    if (code === "Minus" || kc === 189)
                        return event['shiftKey'] ? 95 /* '_' */ : 45 /* '-' */;
                    if (code === "NumpadAdd" || kc === 107) return 43;
                    if (code === "NumpadSubtract" || kc === 109) return 45;
                }
                /* Ctrl+letter: stock getASCIIKey returns null on ANY modifier,
                 * so every Ctrl shortcut is dropped. freeglut delivers the
                 * control code (Ctrl+A=1 .. Ctrl+Z=26) on the keyboard callback
                 * with CTRL set in glutGetModifiers; gl-repl's keymap is built on
                 * those KEY_CTRL_* bytes. saveModifiers (called by onKeydown)
                 * already records the modifiers, so just emit the control code to
                 * match native. Shift rides along for Ctrl+Shift+<key> bindings.
                 * Alt/Meta combos are left to the stock path (the browser/OS owns
                 * most Cmd shortcuts). */
                if (event['ctrlKey'] && !event['altKey'] && !event['metaKey'] &&
                    kc >= 65 && kc <= 90) {
                    return kc - 64;
                }
                return glrOrigAsciiKey(event);
            };

            /* Multi-touch: see glrHandlePinch above. Declared later in this
             * same scope, which is fine - the whole EM_ASM body runs to
             * completion in this constructor, long before glutInit registers
             * the listener that reads this property. */
            var glrOrigTouchHandler = GLUT.touchHandler;
            GLUT.touchHandler = function(event) {
                if (glrHandlePinch(event)) return;
                glrOrigTouchHandler(event);
            };
        }

        function getCanvas() {
            return Module['canvas'] || document.querySelector('canvas');
        }

        function canvasCoords(canvas, event) {
            var rect = canvas.getBoundingClientRect();
            var sx = rect.width ? canvas.width / rect.width : 1;
            var sy = rect.height ? canvas.height / rect.height : 1;
            var p = new Array(2);
            p[0] = Math.max(0, Math.min(canvas.width - 1,
                Math.floor((event.clientX - rect.left) * sx)));
            p[1] = Math.max(0, Math.min(canvas.height - 1,
                Math.floor((event.clientY - rect.top) * sy)));
            return p;
        }

        function isFunctionKey(key) {
            var n;
            if (key.length < 2 || key.length > 3 || key.charAt(0) !== 'F') return false;
            n = Number(key.substring(1));
            return n >= 1 && n <= 24;
        }

        function callWheel(direction, x, y) {
            if (!wheelCallback) return;
            getWasmTableEntry(wheelCallback)(0, direction, x, y);
        }

        /* --- Pinch-to-zoom -------------------------------------------------
         *
         * Emscripten's GLUT synthesizes mouse events from touches
         * (library_glut.js GLUT.touchHandler), but only ever from
         * changedTouches[0] -- a second finger is invisible to it, and it
         * preventDefault()s every touch event, so the browser's own pinch is
         * gone too. Zoom on a touch device therefore has no route at all.
         *
         * Take over the handler at the source (same technique as the
         * GLUT.onMouseWheel / getSpecialKey overrides above: GLUT reads these
         * properties when it registers its listeners inside glutInit, which
         * runs from main, after this constructor). One finger still delegates
         * to the stock handler, so tap and drag-to-orbit are untouched; two
         * fingers become wheel ticks through the same callback the wheel
         * bridge uses, so the pinch centroid picks the target the way the
         * pointer does for a wheel -- over the scene it zooms the camera, over
         * the code panel it scrolls.
         *
         * Accumulation is on the distance RATIO, not the pixel delta: that is
         * scale-invariant, so the same finger travel zooms the same amount
         * whether the fingers started an inch apart or a hand's width, and the
         * sub-threshold remainder stays in the reference distance exactly the
         * way glrWheelAccum buffers a partial notch. */
        /* Distance ratio per emitted tick. Ticks per unit of finger travel go
         * as 1/ln(step), so sensitivity scales by lowering it: 1.06^(1/1.4)
         * is the 1.06 this started at, 40% livelier. */
        var GLR_PINCH_STEP = 1.0425;
        /* Per event, as with the wheel bridge - and scaled with the step so
         * the cap still lands at the same ~1.59 zoom ratio for one event: a
         * cap left at 8 would quietly undo the sensitivity change for exactly
         * the fast pinches that reach it. */
        var GLR_PINCH_MAX_TICKS = 11;
        var glrPinchActive = false;
        var glrPinchRefDist = 0.0;

        function glrTouchDist(a, b) {
            var dx = a.clientX - b.clientX;
            var dy = a.clientY - b.clientY;
            return Math.sqrt(dx * dx + dy * dy);
        }

        /* The first finger of a pinch has already produced a GLUT mousedown,
         * so a camera orbit (or a code-panel selection drag) is in progress
         * when the second finger lands. Release it, or the pinch drags the
         * scene around while it zooms. */
        function glrEndSyntheticDrag(canvas, touch) {
            var ev;
            try {
                ev = new MouseEvent('mouseup', {
                    bubbles: true, cancelable: true, view: window,
                    clientX: touch.clientX, clientY: touch.clientY, button: 0
                });
            } catch (e) {
                ev = document.createEvent("MouseEvent");
                ev.initMouseEvent('mouseup', true, true, window, 1,
                                  touch.screenX, touch.screenY,
                                  touch.clientX, touch.clientY,
                                  false, false, false, false, 0, null);
            }
            canvas.dispatchEvent(ev);
        }

        function glrPinchReset() {
            glrPinchActive = false;
            glrPinchRefDist = 0.0;
        }

        /* Returns 1 when the event belongs to a pinch and the stock GLUT
         * handler must not see it. Once a pinch starts, every touch event is
         * ours until the last finger lifts: the leftover finger of a finished
         * pinch has no mousedown behind it, so letting its move/end reach GLUT
         * would emit an orphan drag and mouse-up into the app. */
        function glrHandlePinch(event) {
            /* One declarator per var: EM_ASM is a variadic macro, and a
             * top-level comma inside its braces would split the body into
             * extra macro arguments. */
            var canvas = getCanvas();
            var touches = event.touches;
            var cx = 0.0;
            var cy = 0.0;
            var d = 0.0;
            var emitted = 0;
            var p = null;

            if (!canvas || event.target !== canvas) return 0;

            if (event.type === 'touchstart') {
                /* A touchstart that leaves one finger down is the start of a
                 * fresh gesture - every finger of any previous one has lifted.
                 * Clearing here self-heals a pinch left active by a cancel the
                 * guards below never saw. */
                if (touches.length < 2) {
                    glrPinchReset();
                    return 0;
                }
                /* Re-seed on every second-finger arrival, including one that
                 * rejoins a pinch mid-gesture: the old reference distance
                 * describes finger positions that no longer exist and would
                 * fire a jump of ticks on the next move. Only the first entry
                 * has an orbit drag to release. */
                if (!glrPinchActive) {
                    glrPinchActive = true;
                    glrEndSyntheticDrag(canvas, touches[0]);
                }
                glrPinchRefDist = glrTouchDist(touches[0], touches[1]);
                event.preventDefault();
                return 1;
            }

            if (!glrPinchActive) return 0;

            if (event.type === 'touchend') {
                if (touches.length === 0) glrPinchReset();
                event.preventDefault();
                return 1;
            }

            if (event.type !== 'touchmove' || touches.length < 2) {
                event.preventDefault();
                return 1;
            }

            event.preventDefault();
            d = glrTouchDist(touches[0], touches[1]);
            if (d <= 0.0 || glrPinchRefDist <= 0.0) {
                glrPinchRefDist = d;
                return 1;
            }

            cx = (touches[0].clientX + touches[1].clientX) / 2;
            cy = (touches[0].clientY + touches[1].clientY) / 2;
            p = canvasCoords(canvas, { clientX: cx, clientY: cy });

            /* direction 1 = wheel up = zoom in (route_wheel negates it, and
             * glr_camera scales dist by exp(vel), so a negative delta pulls
             * the camera closer). Fingers spreading apart zoom in. */
            /* Pinch was tuned against the per-platform curve (COCOA on
             * Apple, DETENT elsewhere); keep it there even if the last wheel
             * event left PRECISE selected. */
            glrSelectZoomProfile(false);
            emitted = 0;
            while (d / glrPinchRefDist >= GLR_PINCH_STEP &&
                   emitted < GLR_PINCH_MAX_TICKS) {
                glrPinchRefDist *= GLR_PINCH_STEP;
                callWheel(1, p[0], p[1]);
                emitted++;
            }
            while (glrPinchRefDist / d >= GLR_PINCH_STEP &&
                   emitted < GLR_PINCH_MAX_TICKS) {
                glrPinchRefDist /= GLR_PINCH_STEP;
                callWheel(-1, p[0], p[1]);
                emitted++;
            }
            if (emitted >= GLR_PINCH_MAX_TICKS) glrPinchRefDist = d;
            return 1;
        }

        function installInputGuards() {
            var canvas = getCanvas();
            if (!canvas) return false;
            if (canvas.__glrInputGuardsInstalled) return true;
            canvas.__glrInputGuardsInstalled = true;
            canvas.tabIndex = canvas.tabIndex >= 0 ? canvas.tabIndex : 0;
            canvas.style.outline = canvas.style.outline || 'none';

            function focusCanvas() {
                try { canvas.focus({ preventScroll: true }); }
                catch (e) { try { canvas.focus(); } catch (ignore) {} }
            }

            function canvasActive() {
                return document.activeElement === canvas;
            }

            function editableTarget(target) {
                if (!target || target === canvas) return false;
                var tag = target.tagName;
                return target.isContentEditable ||
                    tag === 'INPUT' || tag === 'TEXTAREA' || tag === 'SELECT';
            }

            function shouldCancelKey(event) {
                if (!canvasActive() || editableTarget(event.target)) return false;
                if (glrIsPlainClipboardCombo(event)) return false;
                var key = event.key || "";
                return event.ctrlKey || event.metaKey || event.altKey ||
                    key === ' ' || key === 'Spacebar' || key === 'Tab' ||
                    key === 'Backspace' || key === 'Escape' ||
                    key === 'Home' || key === 'End' ||
                    key === 'PageUp' || key === 'PageDown' ||
                    key === 'Insert' || key === 'Delete' ||
                    key.indexOf('Arrow') === 0 || isFunctionKey(key);
            }

            canvas.addEventListener('mousedown', function(event) {
                focusCanvas();
                if (event.button === 1 || event.button === 2) {
                    event.preventDefault();
                }
            }, true);
            canvas.addEventListener('auxclick', function(event) {
                focusCanvas();
                event.preventDefault();
            }, true);
            canvas.addEventListener('contextmenu', function(event) {
                event.preventDefault();
            }, true);
            /* GLUT registers touchstart/move/end only, so a cancelled
             * gesture (a system edge-swipe, an incoming call) would never
             * reach the override and would strand glrPinchActive. */
            canvas.addEventListener('touchcancel', function() {
                glrPinchReset();
            }, true);
            /* WebKit fires its own gesture events for multi-touch,
             * independently of the touch events, and their default action is
             * a page zoom. No other engine implements them; registering the
             * listeners is harmless where they never fire. */
            (['gesturestart', 'gesturechange', 'gestureend']).forEach(
                function(name) {
                    canvas.addEventListener(name, function(event) {
                        event.preventDefault();
                    }, { capture: true, passive: false });
                });
            /* Browser touch gestures (pan/pinch-zoom/double-tap-zoom) would
             * otherwise scroll or scale the page instead of reaching the
             * canvas; the CSS twin of this lives in packaging/web/shell.html. */
            canvas.style.touchAction = 'none';
            canvas.addEventListener('wheel', function(event) {
                /* deltaMode before deltaY: Firefox reports a mouse notch in
                 * line mode only to a listener that reads deltaMode first,
                 * and converts it to pixels otherwise - which would send a
                 * real notch down the precise path at ~10 ticks. */
                var mode = event.deltaMode;
                var p, ticks, dir, emitted;
                focusCanvas();
                event.preventDefault();
                if (event.deltaY === 0) return;
                p = canvasCoords(canvas, event);

                ticks = glrWheelDiscreteTicks(event, mode);
                if (ticks === null)
                    glrWheelAccum += event.deltaY * GLR_WHEEL_PRECISE_SCALE;
                else
                    glrWheelAccum += ticks * GLR_WHEEL_NOTCH;
                glrSelectZoomProfile(ticks === null);

                /* Sub-threshold remainder stays buffered instead of firing a
                 * full tick -- the whole point of the native accumulator.
                 * direction 1 = scroll up; the router inverts it again in
                 * glr_ctrl_mousewheel (route_wheel(x, y, -direction)). */
                emitted = 0;
                while (Math.abs(glrWheelAccum) >= GLR_WHEEL_NOTCH &&
                       emitted < GLR_WHEEL_MAX_TICKS) {
                    dir = glrWheelAccum < 0 ? 1 : -1;
                    callWheel(dir, p[0], p[1]);
                    glrWheelAccum += dir * GLR_WHEEL_NOTCH;
                    emitted++;
                }
                if (emitted >= GLR_WHEEL_MAX_TICKS) glrWheelAccum = 0.0;
            }, { capture: true, passive: false });

            document.addEventListener('keydown', function(event) {
                if (shouldCancelKey(event)) event.preventDefault();
            }, true);
            document.addEventListener('keyup', function(event) {
                if (shouldCancelKey(event)) event.preventDefault();
            }, true);

            console.log('GLREPL: installed canvas input guards');
            return true;
        }

        if (!installInputGuards()) {
            var guardTries = 0;
            var guardTimer = setInterval(function() {
                if (installInputGuards() || ++guardTries > 200) clearInterval(guardTimer);
            }, 50);
        }
    }, glr_ctrl_mousewheel, glr_camera_set_wheel_zoom_profile);
#endif

    initialize_gl4es();

    printf(GLR_LOG_TAG "gl4es configuration done.\n");
}
