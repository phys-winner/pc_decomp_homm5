"""S Pen / stylus handlers: hover, buttons, finger-gesture camera, and the camera-kind mapping.

Compiles StylusInput.java against stub Android classes and drives its real listener methods.
"""
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from android_tools import JAVA_HOME

ROOT = Path(__file__).resolve().parents[1]
JAVA = Path(os.environ.get("JAVA_HOME", str(JAVA_HOME))) / "bin"
EXE = ".exe" if os.name == "nt" else ""

STUBS = {
    "android/os/Looper.java": "package android.os; public class Looper { public static Looper getMainLooper(){return new Looper();} }",
    "android/os/SystemClock.java": "package android.os; public class SystemClock { public static long uptimeMillis(){return Handler.now;} }",
    "android/os/Handler.java": """package android.os;
import java.util.*;
public class Handler {
    public static long now = 1000;
    static final class Job { final Runnable r; final long at, order; Job(Runnable r, long at, long order){this.r=r;this.at=at;this.order=order;} }
    static final List<Job> jobs = new ArrayList<>(); static long serial;
    public Handler(Looper l) {}
    public boolean postDelayed(Runnable r, long delay){ jobs.add(new Job(r, now + Math.max(0, delay), serial++)); return true; }
    public void removeCallbacks(Runnable r){ jobs.removeIf(j -> j.r == r); }
    public static void advance(long ms){
        long end = now + ms;
        while (true) {
            Job next = null;
            for (Job j : jobs) if (j.at <= end && (next == null || j.at < next.at || (j.at == next.at && j.order < next.order))) next = j;
            if (next == null) break;
            jobs.remove(next); now = Math.max(now, next.at); next.r.run();
        }
        now = end;
    }
}""",
    "android/view/View.java": """package android.view;
public class View {
    public interface OnTouchListener { boolean onTouch(View v, MotionEvent e); }
    public interface OnHoverListener { boolean onHover(View v, MotionEvent e); }
    public interface OnGenericMotionListener { boolean onGenericMotion(View v, MotionEvent e); }
    public OnTouchListener touchListener; public OnHoverListener hoverListener;
    public OnGenericMotionListener genericListener;
    public void setOnTouchListener(OnTouchListener l){ touchListener = l; }
    public void setOnHoverListener(OnHoverListener l){ hoverListener = l; }
    public void setOnGenericMotionListener(OnGenericMotionListener l){ genericListener = l; }
}""",
    "android/view/MotionEvent.java": """package android.view;
public class MotionEvent {
    public static final int ACTION_DOWN=0, ACTION_UP=1, ACTION_MOVE=2, ACTION_CANCEL=3,
        ACTION_POINTER_DOWN=5, ACTION_POINTER_UP=6, ACTION_HOVER_MOVE=7, ACTION_SCROLL=8,
        ACTION_HOVER_ENTER=9, ACTION_HOVER_EXIT=10, ACTION_BUTTON_PRESS=11, ACTION_BUTTON_RELEASE=12;
    public static final int TOOL_TYPE_FINGER=1, TOOL_TYPE_STYLUS=2, TOOL_TYPE_MOUSE=3, TOOL_TYPE_ERASER=4;
    public static final int BUTTON_PRIMARY=1, BUTTON_SECONDARY=2, BUTTON_STYLUS_PRIMARY=32;
    final int action, index, buttons; final int[] ids, tools; final float[] xs, ys;
    public MotionEvent(int action, int index, int buttons, int[] ids, int[] tools, float[] xs, float[] ys) {
        this.action=action; this.index=index; this.buttons=buttons; this.ids=ids; this.tools=tools; this.xs=xs; this.ys=ys;
    }
    public int getActionMasked(){ return action; } public int getActionIndex(){ return index; }
    public int getButtonState(){ return buttons; } public int getPointerCount(){ return ids.length; }
    public int getToolType(int i){ return tools[i]; } public int getPointerId(int i){ return ids[i]; }
    public float getX(){ return xs[0]; } public float getY(){ return ys[0]; }
    public float getX(int i){ return xs[i]; } public float getY(int i){ return ys[i]; }
    public int findPointerIndex(int id){ for (int i = 0; i < ids.length; i++) if (ids[i] == id) return i; return -1; }
}""",
}

CHECK = r"""
package org.homm5.port;
import android.os.Handler;
import android.view.MotionEvent;
import android.view.View;
import java.util.*;

public class StylusCheck implements StylusInput.Target {
    final List<String> events = new ArrayList<>();
    boolean accepts = true, finger;
    int width = 2000, height = 1000, context, releases;
    long epoch = 1;
    float density = 2;
    public int width(){ return width; } public int height(){ return height; } public float density(){ return density; }
    public boolean acceptsStylus(){ return accepts; } public boolean fingerOwnsCursor(){ return finger; }
    public void releaseFinger(){ releases++; }
    public void cursor(float x, float y){ events.add(String.format(Locale.ROOT, "move %.3f %.3f", x, y)); }
    public void button(int button, boolean down){ events.add((button == 0 ? "left " : button == 1 ? "right " : "button" + button + " ") + (down ? "down" : "up")); }
    public void cameraContact(boolean active){ events.add(active ? "camera on" : "camera off"); }
    public void cameraAbort(){ events.add("camera abort"); }
    public void cameraPan(float x0, float y0, float x1, float y1){ events.add(String.format(Locale.ROOT, "pan %.3f %.3f %.3f %.3f", x0, y0, x1, y1)); }
    public int touchContext(){ return context; }
    public long layoutEpoch(){ return epoch; }
    Runnable cancelHook;
    public void bindCancel(Runnable cancel){ cancelHook = cancel; }

    static final int PEN = MotionEvent.TOOL_TYPE_STYLUS, FINGER = MotionEvent.TOOL_TYPE_FINGER, ERASER = MotionEvent.TOOL_TYPE_ERASER;
    static final int SIDE = MotionEvent.BUTTON_STYLUS_PRIMARY;
    View view;
    StylusInput stylus;
    static MotionEvent one(int action, int tool, int buttons, float x, float y){
        return new MotionEvent(action, 0, buttons, new int[]{0}, new int[]{tool}, new float[]{x}, new float[]{y});
    }
    boolean touch(MotionEvent e){ return view.touchListener.onTouch(view, e); }
    boolean hover(int action, int tool, int buttons, float x, float y){
        return view.hoverListener.onHover(view, one(action, tool, buttons, x, y));
    }
    boolean generic(int action, int tool, int buttons, float x, float y){
        if (view.genericListener == null) throw new AssertionError("generic listener");
        return view.genericListener.onGenericMotion(view, one(action, tool, buttons, x, y));
    }
    List<String> buttons(){ List<String> r = new ArrayList<>(); for (String s : events) if (!s.startsWith("move")) r.add(s); return r; }
    void expect(List<String> actual, String... wanted){
        if (!actual.equals(Arrays.asList(wanted))) throw new AssertionError("expected " + Arrays.asList(wanted) + " got " + actual);
    }
    void fresh(){
        Handler.advance(10000);
        view = new View();
        stylus = StylusInput.attach(view, this);
        if (view.touchListener != stylus || view.hoverListener != stylus || view.genericListener != stylus)
            throw new AssertionError("listeners");
        events.clear(); accepts = true; finger = false; context = 0;
        width = 2000; height = 1000; releases = 0; epoch = 1;
    }
    void hoverOnlyMoves(){
        fresh();
        assert hover(MotionEvent.ACTION_HOVER_ENTER, PEN, 0, 500, 250);
        assert hover(MotionEvent.ACTION_HOVER_MOVE, PEN, 0, 1000, 500);
        assert hover(MotionEvent.ACTION_HOVER_MOVE, ERASER, 0, 1500, 750);
        assert hover(MotionEvent.ACTION_HOVER_EXIT, ERASER, 0, 1500, 750);
        Handler.advance(500);
        expect(events, "move 0.250 0.250", "move 0.500 0.500", "move 0.750 0.750");
        assert !hover(MotionEvent.ACTION_HOVER_MOVE, MotionEvent.TOOL_TYPE_MOUSE, 0, 10, 10);
        assert StylusInput.hasStylus(one(MotionEvent.ACTION_DOWN, ERASER, 0, 1, 1));
        assert !StylusInput.hasStylus(one(MotionEvent.ACTION_DOWN, FINGER, 0, 1, 1));
    }
    void steadyHoverTap(){
        fresh();
        hover(MotionEvent.ACTION_HOVER_ENTER, PEN, 0, 800, 400); Handler.advance(200);
        hover(MotionEvent.ACTION_HOVER_EXIT, PEN, 0, 800, 400);
        events.clear();
        assert touch(one(MotionEvent.ACTION_DOWN, PEN, 0, 802, 401));
        expect(buttons());
        assert releases == 1;
        assert touch(one(MotionEvent.ACTION_UP, PEN, 0, 802, 401));
        expect(buttons(), "left down");
        Handler.advance(89); expect(buttons(), "left down");
        Handler.advance(1); expect(buttons(), "left down", "left up");
    }
    void tapWithoutHoverSettles(){
        fresh();
        assert touch(one(MotionEvent.ACTION_DOWN, PEN, 0, 1000, 500));
        expect(events, "move 0.500 0.500");
        expect(buttons());
        touch(one(MotionEvent.ACTION_UP, PEN, 0, 1000, 500));
        expect(buttons());
        Handler.advance(49); expect(buttons());
        Handler.advance(1); expect(buttons(), "left down");
        Handler.advance(89); expect(buttons(), "left down");
        Handler.advance(1); expect(buttons(), "left down", "left up");
    }
    void fingersStayFingers(){
        fresh();
        assert !touch(one(MotionEvent.ACTION_DOWN, FINGER, 0, 100, 100));
        assert !touch(one(MotionEvent.ACTION_MOVE, FINGER, 0, 300, 100));
        assert !touch(one(MotionEvent.ACTION_UP, FINGER, 0, 300, 100));
        Handler.advance(500); expect(events); assert releases == 0;
        finger = true; hover(MotionEvent.ACTION_HOVER_MOVE, PEN, 0, 10, 10); expect(events); finger = false;
    }
    void sideButton(){
        fresh();
        hover(MotionEvent.ACTION_HOVER_ENTER, PEN, 0, 600, 300); Handler.advance(100); events.clear();
        touch(one(MotionEvent.ACTION_DOWN, PEN, SIDE, 600, 300)); Handler.advance(150);
        touch(one(MotionEvent.ACTION_UP, PEN, SIDE, 600, 300));
        expect(buttons(), "right down", "right up");
        events.clear();
        touch(one(MotionEvent.ACTION_DOWN, ERASER, MotionEvent.BUTTON_SECONDARY, 600, 300));
        Handler.advance(150); touch(one(MotionEvent.ACTION_UP, ERASER, MotionEvent.BUTTON_SECONDARY, 600, 300));
        expect(buttons(), "right down", "right up");
    }
    void hoverSideCarries(){
        fresh();
        hover(MotionEvent.ACTION_HOVER_ENTER, PEN, 0, 600, 300);
        hover(MotionEvent.ACTION_HOVER_MOVE, PEN, SIDE, 600, 300);
        expect(events, "move 0.300 0.300", "move 0.300 0.300", "right down");
        hover(MotionEvent.ACTION_HOVER_MOVE, PEN, 0, 610, 300);
        expect(buttons(), "right down", "right up");
        events.clear();
        hover(MotionEvent.ACTION_HOVER_MOVE, PEN, SIDE, 610, 300);
        hover(MotionEvent.ACTION_HOVER_EXIT, PEN, SIDE, 610, 300); Handler.advance(5);
        touch(one(MotionEvent.ACTION_DOWN, PEN, SIDE, 610, 300));
        touch(one(MotionEvent.ACTION_MOVE, PEN, SIDE, 700, 300));
        Handler.advance(200); touch(one(MotionEvent.ACTION_UP, PEN, SIDE, 700, 300)); Handler.advance(500);
        expect(buttons(), "right down", "right up");
        events.clear();
        hover(MotionEvent.ACTION_HOVER_ENTER, PEN, 0, 610, 300);
        hover(MotionEvent.ACTION_HOVER_MOVE, PEN, SIDE, 610, 300);
        hover(MotionEvent.ACTION_HOVER_EXIT, PEN, SIDE, 610, 300);
        Handler.advance(119); expect(buttons(), "right down");
        Handler.advance(1); expect(buttons(), "right down", "right up");
    }
    void blockedAndCancel(){
        fresh(); accepts = false;
        assert hover(MotionEvent.ACTION_HOVER_MOVE, PEN, 0, 500, 500);
        assert touch(one(MotionEvent.ACTION_DOWN, PEN, 0, 500, 500));
        assert !touch(one(MotionEvent.ACTION_UP, PEN, 0, 500, 500));
        Handler.advance(500); expect(events);
        fresh();
        hover(MotionEvent.ACTION_HOVER_MOVE, PEN, 0, 500, 500); Handler.advance(100); events.clear();
        touch(one(MotionEvent.ACTION_DOWN, PEN, SIDE, 500, 500)); accepts = false;
        touch(one(MotionEvent.ACTION_MOVE, PEN, SIDE, 700, 500));
        touch(one(MotionEvent.ACTION_UP, PEN, SIDE, 700, 500)); Handler.advance(500);
        expect(events, "move 0.250 0.500", "right down", "right up");
        fresh();
        touch(one(MotionEvent.ACTION_DOWN, PEN, 0, 500, 500)); accepts = false; Handler.advance(100);
        expect(buttons());
        fresh();
        hover(MotionEvent.ACTION_HOVER_MOVE, PEN, 0, 500, 500); Handler.advance(100); events.clear();
        touch(one(MotionEvent.ACTION_DOWN, PEN, SIDE, 500, 500));
        touch(one(MotionEvent.ACTION_CANCEL, PEN, 0, 500, 500));
        expect(buttons(), "right down", "right up");
        fresh();
        hover(MotionEvent.ACTION_HOVER_MOVE, PEN, 0, 500, 500); Handler.advance(100); events.clear();
        touch(one(MotionEvent.ACTION_DOWN, PEN, MotionEvent.BUTTON_SECONDARY, 500, 500));
        touch(one(MotionEvent.ACTION_CANCEL, PEN, 0, 500, 500));
        expect(buttons(), "right down", "right up");
    }
    void penJoinsFinger(){
        fresh();
        assert !touch(one(MotionEvent.ACTION_DOWN, FINGER, 0, 100, 900));
        MotionEvent join = new MotionEvent(MotionEvent.ACTION_POINTER_DOWN, 1, 0, new int[]{0, 1}, new int[]{FINGER, PEN}, new float[]{100, 1000}, new float[]{900, 500});
        assert touch(join) && releases == 1;
        Handler.advance(50);
        assert touch(new MotionEvent(MotionEvent.ACTION_MOVE, 0, 0, new int[]{0, 1}, new int[]{FINGER, PEN}, new float[]{300, 1100}, new float[]{900, 500}));
        assert touch(new MotionEvent(MotionEvent.ACTION_POINTER_UP, 1, 0, new int[]{0, 1}, new int[]{FINGER, PEN}, new float[]{300, 1100}, new float[]{900, 500}));
        Handler.advance(100);
        assert touch(one(MotionEvent.ACTION_UP, FINGER, 0, 300, 900));
        expect(events, "move 0.500 0.500", "camera on", "pan 0.500 0.500 0.550 0.500", "camera off");
    }
    void cameraDrag(){
        fresh();
        hover(MotionEvent.ACTION_HOVER_MOVE, PEN, 0, 400, 400); Handler.advance(100); events.clear();
        touch(one(MotionEvent.ACTION_DOWN, PEN, 0, 400, 400));
        Handler.advance(200); expect(events, "move 0.200 0.400");
        touch(one(MotionEvent.ACTION_MOVE, PEN, 0, 410, 400));
        touch(one(MotionEvent.ACTION_MOVE, PEN, 0, 500, 400));
        touch(one(MotionEvent.ACTION_MOVE, PEN, 0, 600, 500));
        touch(one(MotionEvent.ACTION_UP, PEN, 0, 600, 500)); Handler.advance(500);
        expect(events, "move 0.200 0.400", "camera on", "pan 0.200 0.400 0.250 0.400", "pan 0.250 0.400 0.300 0.500", "camera off");
    }
    void cameraTapClicks(){
        fresh();
        hover(MotionEvent.ACTION_HOVER_MOVE, PEN, 0, 400, 400); Handler.advance(100); events.clear();
        touch(one(MotionEvent.ACTION_DOWN, PEN, 0, 400, 400));
        touch(one(MotionEvent.ACTION_MOVE, PEN, 0, 406, 403));
        Handler.advance(120); touch(one(MotionEvent.ACTION_UP, PEN, 0, 406, 403));
        expect(events, "move 0.200 0.400", "left down");
        Handler.advance(89); expect(buttons(), "left down");
        Handler.advance(1); expect(buttons(), "left down", "left up");
    }
    void cameraStopsOnContext(){
        fresh();
        touch(one(MotionEvent.ACTION_DOWN, PEN, 0, 400, 400));
        touch(one(MotionEvent.ACTION_MOVE, PEN, 0, 500, 400));
        context = 2;
        touch(one(MotionEvent.ACTION_MOVE, PEN, 0, 600, 400));
        touch(one(MotionEvent.ACTION_UP, PEN, 0, 600, 400)); Handler.advance(500);
        expect(events, "move 0.200 0.400", "camera on", "pan 0.200 0.400 0.250 0.400", "camera abort");
        fresh();
        touch(one(MotionEvent.ACTION_DOWN, PEN, 0, 400, 400));
        touch(one(MotionEvent.ACTION_MOVE, PEN, 0, 500, 400));
        touch(one(MotionEvent.ACTION_CANCEL, PEN, 0, 500, 400)); Handler.advance(500);
        expect(events, "move 0.200 0.400", "camera on", "pan 0.200 0.400 0.250 0.400", "camera abort");
        fresh();
        hover(MotionEvent.ACTION_HOVER_MOVE, PEN, 0, 400, 400); Handler.advance(100); events.clear();
        touch(one(MotionEvent.ACTION_DOWN, PEN, SIDE, 400, 400));
        touch(one(MotionEvent.ACTION_MOVE, PEN, SIDE, 500, 400));
        Handler.advance(100); touch(one(MotionEvent.ACTION_UP, PEN, SIDE, 500, 400)); Handler.advance(500);
        expect(events, "move 0.200 0.400", "right down", "move 0.250 0.400", "move 0.250 0.400", "right up");
    }
    void fingerTakesHoverPress(){
        fresh();
        hover(MotionEvent.ACTION_HOVER_ENTER, PEN, 0, 400, 400);
        hover(MotionEvent.ACTION_HOVER_MOVE, PEN, SIDE, 400, 400);
        hover(MotionEvent.ACTION_HOVER_EXIT, PEN, SIDE, 400, 400);
        assert !touch(one(MotionEvent.ACTION_DOWN, FINGER, 0, 800, 600));
        expect(buttons(), "right down", "right up");
        assert releases == 0;
        Handler.advance(120); expect(buttons(), "right down", "right up");
    }
    void lifecycleCancellation(){
        fresh();
        hover(MotionEvent.ACTION_HOVER_MOVE, PEN, 0, 400, 400); Handler.advance(100); events.clear();
        touch(one(MotionEvent.ACTION_DOWN, PEN, SIDE, 400, 400));
        accepts = false; cancelHook.run(); Handler.advance(1000);
        expect(buttons(), "right down", "right up");
        fresh();
        touch(one(MotionEvent.ACTION_DOWN, PEN, 0, 400, 400));
        touch(one(MotionEvent.ACTION_MOVE, PEN, 0, 500, 400));
        accepts = false; cancelHook.run(); Handler.advance(1000);
        expect(buttons(), "camera on", "pan 0.200 0.400 0.250 0.400", "camera abort");
        fresh();
        touch(one(MotionEvent.ACTION_DOWN, PEN, 0, 400, 400));
        accepts = false; cancelHook.run(); accepts = true; Handler.advance(1000); expect(buttons());
        fresh();
        touch(one(MotionEvent.ACTION_DOWN, PEN, 0, 400, 400));
        touch(one(MotionEvent.ACTION_UP, PEN, 0, 400, 400));
        cancelHook.run(); Handler.advance(1000); expect(buttons());
        fresh();
        hover(MotionEvent.ACTION_HOVER_ENTER, PEN, 0, 400, 400);
        hover(MotionEvent.ACTION_HOVER_MOVE, PEN, SIDE, 400, 400);
        accepts = false; hover(MotionEvent.ACTION_HOVER_EXIT, PEN, SIDE, 400, 400);
        expect(buttons(), "right down", "right up");
        Handler.advance(1000); expect(buttons(), "right down", "right up");
        fresh();
        hover(MotionEvent.ACTION_HOVER_MOVE, PEN, 0, 400, 400); Handler.advance(100); events.clear();
        touch(one(MotionEvent.ACTION_DOWN, PEN, SIDE, 400, 400));
        accepts = false; hover(MotionEvent.ACTION_HOVER_MOVE, PEN, SIDE, 400, 400); Handler.advance(1000);
        expect(buttons(), "right down", "right up");
    }
    void cameraTapInvalidation(){
        for (int afterLift = 0; afterLift < 2; afterLift++) for (int change = 0; change < 4; change++) {
            fresh();
            touch(one(MotionEvent.ACTION_DOWN, PEN, 0, 400, 400));
            if (afterLift == 0) Handler.advance(100);
            else { Handler.advance(10); touch(one(MotionEvent.ACTION_UP, PEN, 0, 400, 400)); }
            if (change == 0) context = 3;
            if (change == 1) epoch++;
            if (change == 2) width++;
            if (change == 3) height++;
            if (afterLift == 0) touch(one(MotionEvent.ACTION_UP, PEN, 0, 400, 400));
            Handler.advance(1000); expect(buttons());
        }
    }
    void stationaryGenericBarrel(){
        fresh();
        hover(MotionEvent.ACTION_HOVER_ENTER, PEN, 0, 400, 200);
        events.clear();
        assert generic(MotionEvent.ACTION_BUTTON_PRESS, PEN, SIDE, 400, 200);
        assert generic(MotionEvent.ACTION_BUTTON_RELEASE, PEN, 0, 400, 200);
        hover(MotionEvent.ACTION_HOVER_MOVE, PEN, 0, 400, 200);
        expect(buttons(), "right down", "right up");
        events.clear();
        assert generic(MotionEvent.ACTION_BUTTON_PRESS, PEN, SIDE, 400, 200);
        assert hover(MotionEvent.ACTION_HOVER_MOVE, PEN, SIDE, 420, 200);
        assert generic(MotionEvent.ACTION_BUTTON_RELEASE, PEN, 0, 420, 200);
        assert hover(MotionEvent.ACTION_HOVER_MOVE, PEN, 0, 420, 200);
        expect(buttons(), "right down", "right up");
        events.clear();
        assert hover(MotionEvent.ACTION_HOVER_MOVE, PEN, MotionEvent.BUTTON_SECONDARY, 420, 220);
        assert generic(MotionEvent.ACTION_BUTTON_PRESS, PEN, MotionEvent.BUTTON_SECONDARY, 420, 220);
        assert hover(MotionEvent.ACTION_HOVER_MOVE, PEN, 0, 420, 220);
        assert generic(MotionEvent.ACTION_BUTTON_RELEASE, PEN, 0, 420, 220);
        expect(buttons(), "right down", "right up");
        events.clear();
        assert generic(MotionEvent.ACTION_BUTTON_PRESS, ERASER, SIDE, 400, 200);
        assert generic(MotionEvent.ACTION_BUTTON_RELEASE, ERASER, 0, 400, 200);
        expect(buttons(), "right down", "right up");
        events.clear();
        finger = true;
        assert generic(MotionEvent.ACTION_BUTTON_PRESS, PEN, SIDE, 400, 200);
        assert generic(MotionEvent.ACTION_BUTTON_RELEASE, PEN, 0, 400, 200);
        expect(buttons());
        events.clear();
        finger = false;
        assert generic(MotionEvent.ACTION_BUTTON_PRESS, PEN, SIDE, 400, 200);
        finger = true;
        assert generic(MotionEvent.ACTION_BUTTON_PRESS, PEN, SIDE, 400, 200);
        assert generic(MotionEvent.ACTION_BUTTON_RELEASE, PEN, 0, 400, 200);
        expect(buttons(), "right down", "right up");
        finger = false;
        events.clear();
        assert generic(MotionEvent.ACTION_BUTTON_PRESS, PEN, SIDE, 400, 200);
        accepts = false;
        assert generic(MotionEvent.ACTION_BUTTON_RELEASE, PEN, 0, 400, 200);
        expect(buttons(), "right down", "right up");
        events.clear();
        assert !generic(MotionEvent.ACTION_BUTTON_PRESS, MotionEvent.TOOL_TYPE_MOUSE, MotionEvent.BUTTON_PRIMARY, 10, 10);
        assert !generic(MotionEvent.ACTION_SCROLL, 0, 0, 10, 10);
        assert !generic(MotionEvent.ACTION_SCROLL, PEN, 0, 10, 10);
        expect(buttons());
    }
    void cameraKinds(){
        List<String> got = new ArrayList<>();
        StylusInput.CameraGesture camera = new StylusInput.CameraGesture((kind, x, y, dx, dy) ->
            got.add(kind + " " + String.format(Locale.ROOT, "%.3f %.3f %.3f %.3f", x, y, dx, dy)));
        camera.contact(true);
        camera.pan(0.200f, 0.200f, 0.250f, 0.200f);
        camera.pan(0.250f, 0.200f, 0.300f, 0.250f);
        camera.contact(false);
        camera.pan(0.1f, 0.1f, 0.2f, 0.1f);
        camera.abort();
        expect(got,
            "0 0.200 0.200 0.000 0.000",
            "3 0.250 0.200 0.050 0.000",
            "3 0.300 0.250 0.050 0.050",
            "7 0.300 0.250 0.000 0.000",
            "0 0.100 0.100 0.000 0.000",
            "3 0.200 0.100 0.100 0.000",
            "10 0.200 0.100 0.000 0.000");
    }
    public static void main(String[] args){
        StylusCheck c = new StylusCheck();
        c.hoverOnlyMoves(); c.steadyHoverTap(); c.tapWithoutHoverSettles();
        c.fingersStayFingers(); c.sideButton(); c.hoverSideCarries(); c.blockedAndCancel();
        c.penJoinsFinger(); c.cameraDrag(); c.cameraTapClicks();
        c.cameraStopsOnContext(); c.fingerTakesHoverPress(); c.lifecycleCancellation();
        c.cameraTapInvalidation(); c.stationaryGenericBarrel(); c.cameraKinds();
        System.out.println("Stylus PASS");
    }
}
"""


def _enum_names(text):
    body = re.search(r"enum\s*\{([^}]+)\}", text).group(1)
    names = []
    for part in body.split(","):
        name = part.strip().split()[0] if part.strip() else ""
        if name:
            names.append(name)
    return names


class StylusInputTest(unittest.TestCase):
    def test_touch_kind_constants(self):
        names = _enum_names((ROOT / "android/host/touch.h").read_text(encoding="utf-8"))
        self.assertEqual(
            [names.index(n) for n in ("TOUCH_BEGIN", "TOUCH_PAN", "TOUCH_END", "TOUCH_ABORT")],
            [0, 3, 7, 10],
        )
        layer = (ROOT / "android/app/src/org/homm5/port/GameActivity.java").read_text(encoding="utf-8")
        self.assertIn("BEGIN = 0, TAP = 1, DOUBLE_TAP = 2, PAN = 3", layer)
        self.assertIn("TWO_FINGER_CANCEL = 9, ABORT = 10", layer)
        stylus = (ROOT / "android/app/src/org/homm5/port/StylusInput.java").read_text(encoding="utf-8")
        self.assertIn("static final int BEGIN = 0, PAN = 3, END = 7, ABORT = 10;", stylus)
        queue = (ROOT / "android/host/touch_queue.c").read_text(encoding="utf-8")
        self.assertIn('#include "touch.h"', queue)
        self.assertNotIn("#define TOUCH_BEGIN", queue)
        self.assertNotIn("TOUCH_BEGIN =", queue)

    def test_handlers(self):
        with tempfile.TemporaryDirectory(prefix="homm5-stylus-") as folder:
            base = Path(folder)
            paths = []
            for name, source in {**STUBS, "org/homm5/port/StylusCheck.java": CHECK}.items():
                path = base / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(source, encoding="utf-8")
                paths.append(str(path))
            paths.append(str(ROOT / "android/app/src/org/homm5/port/StylusInput.java"))
            subprocess.run([str(JAVA / ("javac" + EXE)), "--release", "8", "-encoding", "UTF-8", "-d", str(base), *paths], check=True)
            subprocess.run([str(JAVA / ("java" + EXE)), "-ea", "-cp", str(base), "org.homm5.port.StylusCheck"], check=True)


if __name__ == "__main__":
    unittest.main()
