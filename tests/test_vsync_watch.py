"""PerfMonitor's watch over the display's real vsync rate, run against a simulated panel: how often the UI thread is woken and how soon a change is seen."""
import subprocess
import unittest

from test_d3d_lifecycle import function
from test_touch_controls import JAVA, ROOT

FIXTURE = r"""
import java.util.Arrays;
import java.util.Locale;
import java.util.TreeMap;
interface FrameCallback { void doFrame(long frameTimeNanos); }
class VsyncWatch implements FrameCallback {
    /* The looper and the panel: time runs from event to event. */
    static long now; static double panel = 60; static int callbacks; static VsyncWatch waiting;
    static final TreeMap<Long, Runnable> queue = new TreeMap<>();
    static class Choreographer {
        static Choreographer getInstance() { return new Choreographer(); }
        void postFrameCallback(VsyncWatch w) { assert waiting == null : "two callbacks for one vsync"; waiting = w; }
        void removeFrameCallback(VsyncWatch w) { waiting = null; }
    }
    static class Handler {
        void at(long t, Runnable r) { while (queue.containsKey(t)) ++t; queue.put(t, r); }
        void post(Runnable r) { at(now, r); }
        void postDelayed(Runnable r, long ms) { at(now + ms * 1000000L, r); }
        void removeCallbacks(Runnable r) { queue.values().removeIf(x -> x == r); }
    }
    static class Display { float hz = 60; float getRefreshRate() { return hz; } }
    static class Displays { Display one = new Display(); Display getDisplay(int id) { return one; } }
    static void run(double seconds) {
        long end = now + (long)(seconds * 1e9);
        while (true) {
            long period = (long)(1e9 / panel), vsync = waiting != null ? (now / period + 1) * period : Long.MAX_VALUE;
            long timer = queue.isEmpty() ? Long.MAX_VALUE : Math.max(now, queue.firstKey());
            if (Math.min(vsync, timer) > end) { now = end; return; }
            if (timer <= vsync) { now = timer; queue.pollFirstEntry().getValue().run(); }
            else { now = vsync; VsyncWatch w = waiting; waiting = null; ++callbacks; w.doFrame(now); }
        }
    }

    static final int STATE_VSYNC50 = 1, STATE_VSYNC95 = 2, STATE_LIFECYCLE = 7, STATE_MISMATCH = 8, STATE_PAUSE = 9;
    final Handler handler = new Handler(); final Displays displays = new Displays(); final int displayId = 0;
    boolean diag = true, watchAlways; float displayHz = 60, sentHz = 60, nativeHz = 60, p50; int shown;
    long lastVsync, statsStart; long[] intervals = new long[1024]; int intervalCount;
    void nativeState(int key, float value) { if (key == STATE_VSYNC50) { p50 = value; ++shown; } }
    void line(String type, String body) {}
    void nativeDisplayRate(float hz) { nativeHz = hz; }
    /* FIELDS */
    /* METHODS */

    static int woken(double seconds) { int before = callbacks; run(seconds); return callbacks - before; }
    static double until(VsyncWatch w, float hz) {
        long start = now;
        while (Math.abs(w.nativeHz - hz) > .5f) { run(.05); assert now - start < 60_000_000_000L : "never saw " + hz + ", has " + w.nativeHz; }
        return (now - start) / 1e9;
    }
    public static void main(String[] args) {
        for (int round = 0; round < 40; ++round) {
            now = round * 1_234_567_891L; panel = 60; callbacks = 0; waiting = null; queue.clear();
            VsyncWatch w = new VsyncWatch();
            w.resume();
            run(4.2 + round * .37);
            int minute = woken(60);
            assert minute <= 60 * 60 / 15 && minute > 60 : "a quiet minute woke the UI thread " + minute + " times";
            assert w.nativeHz == 60 && Math.abs(w.p50 - 16.67f) < .1f;
            panel = 40;                                              /* a firmware's own limit: the Display still says 60 */
            double seen = until(w, 40);
            assert seen < 16 : "the limit was seen after " + seen + " s";
            assert woken(60) <= 60 * 40 / 10;
            panel = 60;
            seen = until(w, 60);
            assert seen < 16 : "the end of the limit was seen after " + seen + " s";
            run(20);
            w.displays.one.hz = 120; panel = 120; w.resetVsync(120);  /* the display changed: at once, and measured again now */
            assert w.nativeHz == 120;
            int shown = w.shown; run(2.2); assert w.shown > shown : "a new rate waits for the next sample";
            run(5 + round * .3);
            w.pause(); assert woken(30) == 0 && queue.isEmpty() && waiting == null;
            panel = 60; w.displays.one.hz = 60; w.resume(); assert w.nativeHz == 60;
            w.pause(); w.resume();
            assert woken(1) >= 59; run(5); assert woken(60) <= 60 * 60 / 15;
            w.watchAlways = true; run(20); assert woken(60) >= 3599;
        }
        System.out.println("PASS 40 rounds");
    }
}
"""


class VsyncWatchTest(unittest.TestCase):
    def run_java(self, change=None):
        source = (ROOT / "android/app/src/org/homm5/port/PerfMonitor.java").read_text(encoding="utf-8")
        if change:
            self.assertEqual(source.count(change[0]), 1, change[0])
            source = source.replace(*change)
        methods = "\n".join(function(source, start) for start in (
            "private void resetVsync(", "private void rest(", "private void watchAgain(", "private void send(", "public void doFrame(",
            "private boolean vsyncStats(", "void resume(", "void pause("))
        start = source.index("    private static final long WINDOW_NS")
        fields = "boolean choreographing, mismatch; int agreements, disagreements;\n" + source[start:source.index("this::watchAgain;", start) + len("this::watchAgain;")]
        out = ROOT / "build/tests/vsync_watch"
        out.mkdir(parents=True, exist_ok=True)
        path = out / "VsyncWatch.java"
        path.write_text(FIXTURE.replace("/* FIELDS */", fields).replace("/* METHODS */", methods), encoding="utf-8")
        flags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
        subprocess.run([str(JAVA / "javac.exe"), "--release", "8", "-Xlint:-options", "-encoding", "UTF-8", "-d", str(out), str(path)], check=True, creationflags=flags)
        return subprocess.run([str(JAVA / "java.exe"), "-ea", "-cp", str(out), "VsyncWatch"], capture_output=True, text=True, creationflags=flags)

    def test_quiet_and_quick_enough(self):
        done = self.run_java()
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertIn("PASS", done.stdout)

    def test_mistakes_are_noticed(self):
        for change in (("&& !watchAlways) { rest(); return; }", "&& !watchAlways) { return; }"),
                       ("if (resting) { handler.removeCallbacks(watch); handler.post(watch); }", ""),
                       ("boolean settled = differs == mismatch &&", "boolean settled =")):
            with self.subTest(change=change[0]):
                self.assertNotEqual(self.run_java(change).returncode, 0)


if __name__ == "__main__":
    unittest.main()
