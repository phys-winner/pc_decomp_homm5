"""Exercise renderer and display transitions on the host without an Android device."""
import subprocess
import unittest

from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe
from test_touch_controls import JAVA


class PlaytestPerfTests(unittest.TestCase):
    def test_audio_age_bins_cover_every_accepted_age(self):
        source = (ROOT / "android/host/audio_native.c").read_text(encoding="utf-8")
        limits = source[source.index("#define AGE_RING "):source.index("static int64_t fifo_made_ns")]
        compile_probe("playtest_age_bins", r'''
#include <assert.h>
#include <stdint.h>
#include "limits_audio.h"
static uint32_t age_hist[AGE_BINS], age_count, age_max_us, age_head, age_tail, out_rate = 48000;
static double age_sum_ms;
static struct { int64_t frame, made; } age_ring[AGE_RING];
#define atomic_load_explicit(p, order) (*(p))
#include "drain.h"
int main(void) {
    const int64_t now = 4000000000LL;
    const int ages[] = {0, 999, 254999, 255000, 501999, 2000000, 2000001};
    for (unsigned i = 0; i < sizeof ages / sizeof ages[0]; ++i)
        age_ring[age_head++].made = now - ages[i] * 1000LL;
    age_drain(0, now);
    assert(age_count == 5 && age_max_us == 2000000);
    assert(age_hist[0] == 1 && age_hist[254] == 1 && age_hist[255] == 1);
    assert(age_hist[501] == 1 && age_hist[2000] == 1);
    return 0;
}
''', {"limits_audio.h": limits, "drain.h": function(source, "static void age_drain(")})

    def test_quiet_unused_deflate_streams_still_release_resources(self):
        source = (ROOT / "android/host/zlib_native.c").read_text(encoding="utf-8")
        state = source[source.index("typedef struct deflate_stream {"):source.index("static uint32_t deflate_serial;")]
        compile_probe("playtest_deflate_log", r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
typedef void h5z_stream;
static int void_verbose, logs, frees;
#define void_log(...) (++logs)
#define void_gfree(token) (++frees)
#include "forget.h"
static void finish(int calls, int rc) {
    deflate_stream *s = calloc(1, sizeof *s);
    assert(s); deflates = s; s->calls = calls; s->token = 1;
    deflate_forget(s, rc);
    assert(!deflates);
}
int main(void) {
    finish(0, 0); assert(!logs);
    finish(0, -2); finish(7, 0); assert(logs == 2);
    void_verbose = 1; finish(0, 0); assert(logs == 3 && frees == 4);
    return 0;
}
''', {"forget.h": state + function(source, "static void deflate_forget(")})

    def test_decode_modes_follow_the_declaration_shader_and_backend(self):
        render = ROOT / "android/render"
        source = (render / "h5r_draw.c").read_text(encoding="utf-8")
        header = (render / "h5r_internal.h").read_text(encoding="utf-8")
        decl = header[header.index("typedef struct h5r_decl {"):header.index("} h5r_decl;") + len("} h5r_decl;")]
        bodies = source[source.index("uint8_t h5r_decode_mode("):source.index("char *h5r_gles_program_text(")]
        spec = (render / "h5r_spec.h").read_text(encoding="utf-8")
        modes_enum = next(line for line in spec.splitlines() if line.startswith("enum { H5R_DECODE_NONE"))
        # Count actual type conversions while leaving the production cache and lookup code intact.
        bodies = bodies.replace("if (type == 4)", "++conversions;\n    if (type == 4)", 1)
        compile_probe("playtest_vertex_decode", r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef int void_com_object;
typedef struct { uint8_t type, usage, usage_index; } d3d_vertex_element;
typedef struct { struct { void *decl; } st; } h5r_device;
typedef struct { uint32_t attr_count; uint8_t attr_usage[16], attr_index[16]; } h5r_lib_shader;
static int h5r_ff_input_location(int usage, int index) { return usage + index; }
static unsigned conversions;
#include "decode.h"
int main(void) {
    h5r_decl a = {0}, b = {0};
    a.count = b.count = 2;
    a.el[0].type = 5; a.el[0].usage = 0;
    a.el[1].type = 4; a.el[1].usage = 1;
    b.el[0].type = 13; b.el[0].usage = 0;
    b.el[1] = a.el[1];
    h5r_lib_shader s = { .attr_count = 2, .attr_usage = {0, 1} };
    h5r_lib_shader reverse = { .attr_count = 2, .attr_usage = {1, 0} };
    h5r_device d = { .st = {&a} };
    uint8_t modes[16];
    uint64_t key = h5r_decode_modes(&d, &s, 1, modes);
    assert(key == H5R_DECODE_UBYTE4 + 8u * H5R_DECODE_BGRA && conversions == 2);
    memset(modes, 255, sizeof modes);
    assert(h5r_decode_modes(&d, &s, 1, modes) == key && conversions == 2);
    assert(modes[0] == H5R_DECODE_UBYTE4 && modes[1] == H5R_DECODE_BGRA);
    for (unsigned i = 2; i < 16; ++i) assert(!modes[i]);
    assert(h5r_decode_modes(&d, &s, 0, modes) == 8u * H5R_DECODE_BGRA);
    assert(h5r_input_element(&d, &reverse, 0) == &a.el[1]);
    assert(h5r_decode_modes(&d, &reverse, 0, modes) == H5R_DECODE_BGRA);
    assert(h5r_decode_modes(&d, NULL, 1, modes) == key);
    d.st.decl = &b;
    assert(h5r_decode_modes(&d, &s, 1, modes) == H5R_DECODE_UDEC3 + 8u * H5R_DECODE_BGRA);
    d.st.decl = NULL;
    assert(!h5r_decode_modes(&d, &s, 1, modes));
    for (unsigned i = 0; i < 16; ++i) assert(!modes[i]);
    return 0;
}
''', {"decode.h": "\n".join((modes_enum, decl, bodies))})

    def test_recreated_device_starts_a_fresh_frame_window_at_the_same_address(self):
        render = ROOT / "android/render"
        header = (render / "h5r_internal.h").read_text(encoding="utf-8")
        counters = header.split("/* frame statistics */", 1)[1].split("};", 1)[0]
        body = function((render / "h5r_present.c").read_text(encoding="utf-8"), "void h5r_frame_presented(")
        compile_probe("playtest_frame_window", r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <stdio.h>
#include <stdarg.h>
typedef struct { unsigned width, height; } h5r_surface;
typedef struct { unsigned frame; h5r_surface *backbuffer;
#include "counters.h"
} h5r_device;
#include "../../../android/host/session_log.h"
static int void_verbose = 1;
void void_session_frame(const void_session_frame_t *in) { (void)in; }
void void_trail_frame(void) {}
static uint64_t fake_now = 1000000000;
static unsigned devices, records;
static char last[2048];
static void void_log(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); vsnprintf(last, sizeof last, fmt, ap); va_end(ap);
    ++records;
}
static void mem_line(h5r_device *d, const char *why) { (void)d; if (!strcmp(why, "device")) ++devices; }
#define clock_gettime(id, out) ((out)->tv_sec = 1, (out)->tv_nsec = 0)
#define void_monotonic_ns() fake_now
#define void_lock_wait_ns() 0
#define h5r_gles_submit_counters(a,b,c,d) 0
#include "frames.h"
int main(void) {
    h5r_device d = { .frame = 1 };
    h5r_frame_presented(&d, "test", 0, 0);
    d.frame = 301; fake_now += 5000000000ull; d.upload_bytes = 9000000;
    d.pool_range_draws = 600; d.pool_compact_draws = 300;
    d.pool_input_vertices = 60000; d.pool_output_vertices = 7500;
    h5r_frame_presented(&d, "test", 0, 0);
    assert(records == 1 && devices == 1);
    assert(strstr(last, "pool 2.0 measured, 1.0 compacted, 100.0 -> 12.5 vertices/measured draw"));
    assert(!d.pool_range_draws && !d.pool_compact_draws && !d.pool_input_vertices && !d.pool_output_vertices);
    memset(&d, 0, sizeof d); d.frame = 1; fake_now += 100000000ull;
    h5r_frame_presented(&d, "test", 0, 0);
    assert(records == 1 && devices == 2);
    d.frame = 101; fake_now += 5000000000ull; d.upload_bytes = 102400;
    h5r_frame_presented(&d, "test", 0, 0);
    assert(records == 2 && strstr(last, "20.0 fps") && strstr(last, "1.0 KiB uploads"));
    assert(strstr(last, "pool 0.0 measured, 0.0 compacted, 0.0 -> 0.0 vertices/measured draw"));
    return 0;
}
''', {"frames.h": body, "counters.h": counters})

    def test_measured_override_expires_on_vote_display_and_resume(self):
        java = (ROOT / "android/app/src/org/homm5/port/PerfMonitor.java").read_text(encoding="utf-8")
        methods = "\n".join(function(java, signature) for signature in (
            "private void resetVsync(", "void requested(", "private void send(", "private boolean vsyncStats(",
            "public void onDisplayChanged(", "void resume("))
        probe = r'''
import java.util.Arrays;
import java.util.Locale;
interface DisplayListener { void onDisplayChanged(int id); }
class RefreshWindow implements DisplayListener {
    static class Display {
        int id = 1; float hz = 120;
        int getDisplayId() { return id; }
        float getRefreshRate() { return hz; }
        Display getMode() { return this; }
        int getModeId() { return 1; }
    }
    Display display = new Display();
    RefreshWindow displays = this;
    Display getDisplay(int id) { return display; }
    static class Choreographer {
        static Choreographer getInstance() { return new Choreographer(); }
        void postFrameCallback(RefreshWindow m) {}
    }
    boolean diag, displayLineDone, mismatch, choreographing, resting, sampling;
    static class Handler { void post(Runnable r) {} void removeCallbacks(Runnable r) {} }     /* resting: test_vsync_watch.py */
    Handler handler = new Handler();
    Runnable watch;
    int displayId, requestedMode, agreements, disagreements, intervalCount;
    long statsStart, lastVsync;
    float requestedVote, displayHz, sentHz, nativeHz;
    long[] intervals = new long[100];
    static final int STATE_VSYNC50=0, STATE_VSYNC95=1, STATE_MISMATCH=2, STATE_LIFECYCLE=3;
    void nativeState(int key, float value) {}
    void line(String kind, String s) {}
    void displayLine(String s) {}
    void nativeDisplayRate(float hz) { nativeHz = hz; }
    /* METHODS */
    void slowWindow() {
        Arrays.fill(intervals, 33333333L); intervalCount = intervals.length;
        vsyncStats(statsStart + 2000000000L);
    }
    void checkOverride() {
        slowWindow(); assert !mismatch && nativeHz == displayHz;
        slowWindow(); assert mismatch && Math.abs(nativeHz - 30) < .1f;
        intervalCount = 21; lastVsync = 87;
    }
    public static void main(String[] args) {
        RefreshWindow p = new RefreshWindow();
        p.requested(p.display, 1, 60); p.checkOverride();
        p.requested(p.display, 1, 60); assert p.mismatch && p.intervalCount == 21;
        p.requested(p.display, 2, 120); assert p.nativeHz == 120 && p.intervalCount == 0 && p.lastVsync == 0;
        p.checkOverride();
        p.display.hz = 90; p.onDisplayChanged(1); assert p.nativeHz == 90;
        p.checkOverride(); p.resume(); assert p.nativeHz == 90 && p.choreographing;
        p.checkOverride(); p.display.id = 2; p.requested(p.display, 2, 120); assert p.nativeHz == 90;
    }
}
'''.replace("/* METHODS */", methods)
        out = ROOT / "build/tests/playtest_refresh"
        out.mkdir(parents=True, exist_ok=True)
        path = out / "RefreshWindow.java"
        path.write_text(probe, encoding="utf-8")
        subprocess.run([JAVA / "javac.exe", "--release", "8", "-d", out, path], check=True)
        subprocess.run([JAVA / "java.exe", "-ea", "-cp", out, "RefreshWindow"], check=True)

