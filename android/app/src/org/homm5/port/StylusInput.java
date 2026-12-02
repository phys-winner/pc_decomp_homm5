package org.homm5.port;

import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.MotionEvent;
import android.view.View;

/**
 * S Pen or other stylus (tip or eraser) as a mouse beside finger gestures.
 * Hover only moves the cursor. A still contact is a left click at the tip.
 * A primary drag past the finger slop is the same {@code nativeTouch} sequence
 * TouchLayer already sends (BEGIN, PAN, END); the native engine decides camera,
 * combat aim, or interface drag. The side button is a right click, and a right
 * press made while hovering carries into the following contact.
 * A finger stream is left to TouchLayer. A pen that joins one cancels it.
 *
 * <p>Hover and camera drag follow The Sims 2 c38a5fd and 5bf6d1f (jpmorpixels).
 * Pause, focus loss, resize, and a release/layout change follow 4fe7bad (Eugene):
 * the registered cancel drops held buttons and the gesture, and a deferred tip
 * click is dropped if the view or release generation changed. Java has no game-mode
 * or tool state, so a native screen change alone does not cancel a pending click.
 */
final class StylusInput implements View.OnTouchListener, View.OnHoverListener, View.OnGenericMotionListener {
    interface Target {
        int width();
        int height();
        float density();
        boolean acceptsStylus();
        boolean fingerOwnsCursor();
        /** End a finger gesture without releasing a button held from pen hover. */
        void releaseFinger();
        void cursor(float x, float y);
        void button(int button, boolean down);
        void cameraContact(boolean active);
        void cameraPan(float fromX, float fromY, float toX, float toY);
        /** Drop the finger gesture without a click. */
        void cameraAbort();
        /** Incremented when input is released. Not a game mode. */
        int touchContext();
        /** Incremented when the port UI scale changes. */
        long layoutEpoch();
        /** Pause, focus loss, resize, and UI scale run this. */
        void bindCancel(Runnable cancel);
    }

    /**
     * Kind values are the {@code touch.h} enum and TouchLayer's constants:
     * BEGIN 0, PAN 3, END 7, ABORT 10.
     */
    static final class CameraGesture {
        static final int BEGIN = 0, PAN = 3, END = 7, ABORT = 10;
        interface Sink { void touch(int kind, float x, float y, float dx, float dy); }
        private final Sink sink;
        private boolean open;
        private float x, y;

        CameraGesture(Sink sink) { this.sink = sink; }

        void contact(boolean active) {
            if (active || !open) return;
            open = false;
            sink.touch(END, x, y, 0, 0);
        }

        void abort() {
            if (!open) return;
            open = false;
            sink.touch(ABORT, x, y, 0, 0);
        }

        void pan(float fromX, float fromY, float toX, float toY) {
            if (!open) {
                open = true;
                sink.touch(BEGIN, fromX, fromY, 0, 0);
            }
            sink.touch(PAN, toX, toY, toX - fromX, toY - fromY);
            x = toX;
            y = toY;
        }
    }

    private static final int NONE = -1, LEFT = 0, RIGHT = 1;
    /** Some pens report the side button as the secondary mouse button. */
    private static final int SIDE = MotionEvent.BUTTON_STYLUS_PRIMARY | MotionEvent.BUTTON_SECONDARY;
    private static final long SETTLE_MS = 50, MIN_HOLD_MS = 90, EXIT_GRACE_MS = 120;

    private final Target target;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final float slop;
    private boolean owner;
    private int pen = -1;
    private int planned = NONE, held = NONE;
    private boolean hoverRight, side;
    private boolean moved;
    private boolean tapOrPan, panning, lifted, cameraTap;
    private int panContext, panWidth, panHeight;
    private long panEpoch;
    private long pressedAt, anchorAt;
    private float downX, downY, penX, penY, anchorX = -1, anchorY = -1, panX, panY;

    private final Runnable press = new Runnable() { public void run() { pressPlanned(); } };
    private final Runnable release = new Runnable() { public void run() { releaseHeld(); } };
    private final Runnable exitRelease = new Runnable() { public void run() { releaseHover(); } };

    private StylusInput(Target target) {
        this.target = target;
        slop = Math.round(16 * target.density());
    }

    static StylusInput attach(View view, Target target) {
        StylusInput stylus = new StylusInput(target);
        target.bindCancel(stylus::cancel);
        view.setOnTouchListener(stylus);
        view.setOnHoverListener(stylus);
        view.setOnGenericMotionListener(stylus);
        return stylus;
    }

    static boolean hasStylus(MotionEvent event) {
        if (event == null) return false;
        for (int i = 0; i < event.getPointerCount(); ++i) if (stylus(event, i)) return true;
        return false;
    }

    private static boolean stylus(MotionEvent event, int index) {
        int tool = event.getToolType(index);
        return tool == MotionEvent.TOOL_TYPE_STYLUS || tool == MotionEvent.TOOL_TYPE_ERASER;
    }

    private static boolean sideButton(MotionEvent event) { return (event.getButtonState() & SIDE) != 0; }

    private static float unit(float value) { return Math.max(0, Math.min(1, value)); }

    private boolean pressing() { return planned != NONE || held != NONE; }

    private void cursor(float x, float y) {
        int width = target.width(), height = target.height();
        if (width <= 0 || height <= 0) return;
        long now = SystemClock.uptimeMillis();
        if (anchorX < 0 || Math.hypot(x - anchorX, y - anchorY) > slop) {
            anchorX = x;
            anchorY = y;
            anchorAt = now;
        }
        target.cursor(unit(x / width), unit(y / height));
    }

    @Override public boolean onHover(View view, MotionEvent event) {
        if (!stylus(event, 0)) return false;
        int action = event.getActionMasked();
        if (!target.acceptsStylus()) {
            cancel();
            return true;
        }
        if (action == MotionEvent.ACTION_HOVER_EXIT) {
            if (hoverRight) {
                handler.removeCallbacks(exitRelease);
                handler.postDelayed(exitRelease, EXIT_GRACE_MS);
            }
            return true;
        }
        if (action != MotionEvent.ACTION_HOVER_ENTER && action != MotionEvent.ACTION_HOVER_MOVE) return true;
        return hoverButton(event, action);
    }

    /** Barrel press/release while the pen is still. Hover move is not required. */
    @Override public boolean onGenericMotion(View view, MotionEvent event) {
        if (!stylus(event, 0)) return false;
        int action = event.getActionMasked();
        if (action != MotionEvent.ACTION_BUTTON_PRESS && action != MotionEvent.ACTION_BUTTON_RELEASE)
            return false;
        if (!target.acceptsStylus()) {
            cancel();
            return true;
        }
        return hoverButton(event, action);
    }

    /** Shared side-button edges. Enter adopts a button already held and does not click. */
    private boolean hoverButton(MotionEvent event, int action) {
        boolean now = sideButton(event);
        handler.removeCallbacks(exitRelease);
        if (owner || pressing()) return true;
        if (target.fingerOwnsCursor()) {
            releaseHover();
            side = now;
            anchorX = -1;
            return true;
        }
        cursor(event.getX(), event.getY());
        if (action == MotionEvent.ACTION_HOVER_ENTER && !hoverRight) side = now;
        if (now && !side) {
            hoverRight = true;
            target.button(RIGHT, true);
        } else if (!now && hoverRight) releaseHover();
        side = now;
        return true;
    }

    @Override public boolean onTouch(View view, MotionEvent event) {
        int action = event.getActionMasked(), index = event.getActionIndex();
        if (action == MotionEvent.ACTION_DOWN) {
            owner = false;
            flush();
            if (!stylus(event, index)) {
                releaseHover();
                anchorX = -1;
                return false;
            }
            // A blocked pen must not fall through into TouchLayer's finger gesture.
            if (!target.acceptsStylus()) {
                releaseHover();
                return true;
            }
            owner = true;
            begin(event, index);
            return true;
        }
        if (!owner) {
            if (action != MotionEvent.ACTION_POINTER_DOWN || !stylus(event, index) || !target.acceptsStylus())
                return false;
            owner = true;
            begin(event, index);
            return true;
        }
        if (action == MotionEvent.ACTION_CANCEL) {
            cancel();
            owner = false;
            return true;
        }
        if (!target.acceptsStylus()) cancel();
        if (action == MotionEvent.ACTION_POINTER_DOWN) {
            if (pen < 0 && stylus(event, index) && target.acceptsStylus()) begin(event, index);
            return true;
        }
        int at = pen < 0 ? -1 : event.findPointerIndex(pen);
        if (action == MotionEvent.ACTION_MOVE) {
            if (at >= 0) drag(event.getX(at), event.getY(at));
            return true;
        }
        if ((action == MotionEvent.ACTION_POINTER_UP || action == MotionEvent.ACTION_UP) && index == at)
            finish(event.getX(at), event.getY(at));
        if (action == MotionEvent.ACTION_UP) {
            owner = false;
            pen = -1;
        }
        return true;
    }

    private void begin(MotionEvent event, int index) {
        handler.removeCallbacks(exitRelease);
        flush();
        target.releaseFinger();
        pen = event.getPointerId(index);
        moved = false;
        cameraTap = tapOrPan = false;
        float x = event.getX(index), y = event.getY(index);
        downX = penX = x;
        downY = penY = y;
        boolean right = sideButton(event);
        side = right;
        cursor(x, y);
        if (right && hoverRight) {
            hoverRight = false;
            held = RIGHT;
            pressedAt = SystemClock.uptimeMillis();
            return;
        }
        releaseHover();
        planned = right ? RIGHT : LEFT;
        // Every primary contact can become the finger gesture. A right press stays a mouse drag.
        cameraTap = tapOrPan = !right;
        if (tapOrPan) {
            panContext = target.touchContext();
            panWidth = target.width();
            panHeight = target.height();
            panEpoch = target.layoutEpoch();
            return;
        }
        long wait = SETTLE_MS - (SystemClock.uptimeMillis() - anchorAt);
        if (wait > 0) handler.postDelayed(press, wait);
        else pressPlanned();
    }

    private void pressPlanned() {
        handler.removeCallbacks(press);
        boolean tap = lifted;
        lifted = false;
        if (planned == NONE) return;
        if (!target.acceptsStylus() || (cameraTap && !stablePanOrigin())) {
            cancel();
            return;
        }
        held = planned;
        planned = NONE;
        pressedAt = SystemClock.uptimeMillis();
        target.button(held, true);
        if (penX != downX || penY != downY) cursor(penX, penY);
        if (tap) handler.postDelayed(release, MIN_HOLD_MS);
    }

    private void flush() {
        if (lifted) pressPlanned();
        if (held != NONE) releaseHeld();
    }

    private void drag(float x, float y) {
        penX = x;
        penY = y;
        if (!moved && Math.hypot(x - downX, y - downY) > slop) {
            moved = true;
            if (tapOrPan) startPan();
        }
        if (panning) panTo(x, y);
        else if (held != NONE) cursor(x, y);
    }

    private void startPan() {
        tapOrPan = false;
        planned = NONE;
        panning = true;
        panX = downX;
        panY = downY;
        target.cameraContact(true);
    }

    /** Viewport, release generation, and UI-scale epoch captured at contact. */
    private boolean stablePanOrigin() {
        return target.acceptsStylus() && panWidth > 0 && panHeight > 0
                && target.width() == panWidth && target.height() == panHeight
                && target.touchContext() == panContext && target.layoutEpoch() == panEpoch;
    }

    private void panTo(float x, float y) {
        int width = target.width(), height = target.height();
        if (!stablePanOrigin()) {
            cancel();
            return;
        }
        float fromX = unit(panX / width), fromY = unit(panY / height);
        float toX = unit(x / width), toY = unit(y / height);
        if (x != panX || y != panY) target.cameraPan(fromX, fromY, toX, toY);
        panX = x;
        panY = y;
    }

    private void endPan() {
        if (!panning) return;
        panning = false;
        target.cameraContact(false);
    }

    private void finish(float x, float y) {
        if ((cameraTap || panning) && !stablePanOrigin()) {
            cancel();
            return;
        }
        drag(x, y);
        pen = -1;
        if (panning) {
            endPan();
            return;
        }
        if (tapOrPan) {
            tapOrPan = false;
            penX = downX;
            penY = downY;
            long wait = SETTLE_MS - (SystemClock.uptimeMillis() - anchorAt);
            if (wait > 0) {
                lifted = true;
                handler.postDelayed(press, wait);
                return;
            }
        }
        if (planned != NONE) pressPlanned();
        if (held == NONE) return;
        long remaining = MIN_HOLD_MS - (SystemClock.uptimeMillis() - pressedAt);
        if (remaining > 0) handler.postDelayed(release, remaining);
        else releaseHeld();
    }

    private void releaseHeld() {
        handler.removeCallbacks(release);
        if (held == NONE) return;
        int button = held;
        held = NONE;
        target.button(button, false);
    }

    private void releaseHover() {
        handler.removeCallbacks(exitRelease);
        if (hoverRight) {
            hoverRight = false;
            target.button(RIGHT, false);
        }
    }

    void cancel() {
        handler.removeCallbacks(press);
        planned = NONE;
        pen = -1;
        cameraTap = tapOrPan = lifted = false;
        if (panning) {
            panning = false;
            target.cameraAbort();
        }
        releaseHeld();
        releaseHover();
        side = false;
        anchorX = -1;
    }
}
