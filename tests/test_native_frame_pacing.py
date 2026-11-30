"""Execute the native GLES single-pacer decision and the shared deadline timer."""
import unittest

from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe


HARNESS = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#define CLOCK_MONOTONIC 1
#define TIMER_ABSTIME 1
#define EGL_NO_SURFACE 0
typedef struct { int id; } h5r_backend;
static const h5r_backend h5r_gles_backend = {1}, h5r_vulkan_backend = {2};
typedef struct { const h5r_backend *be; uint32_t pp[14]; } h5r_device;
static h5r_device device, *h5r_dev;
static struct {
    void *window;
    int surface, swap_applied;
    uint32_t window_serial;
    uint64_t vsync_window_start;
    uint32_t vsync_window_frames, vsync_window_serial;
    float vsync_fps;
    int vsync_unreliable;
} G;
static int h5q_active, vsync, owned, logs;
static float limit;
static uint64_t fake_now, frame_deadline_ns, frame_period_ns;
static unsigned waits, releases, acquires;
#define LOGGL(...) (++logs)
static int void_port_vsync_paced(void) { return vsync; }
static float void_port_effective_fps(void) { return limit; }
static uint64_t void_perf_now_ns(void) { assert(owned); return fake_now; }
static void void_blocking_begin(void) { assert(owned); owned = 0; ++releases; }
static void void_blocking_end(void) { assert(!owned); owned = 1; ++acquires; }
static int clock_nanosleep(int clock, int flags, const struct timespec *deadline, void *remaining) {
    assert(clock == CLOCK_MONOTONIC && flags == TIMER_ABSTIME && !remaining && !owned);
    uint64_t until = (uint64_t)deadline->tv_sec * 1000000000ull + (uint64_t)deadline->tv_nsec;
    assert(until > fake_now);
    fake_now = until;
    ++waits;
    return 0;
}
#include "pacing.h"
static void reset(void) {
    memset(&G, 0, sizeof G);
    memset(&device, 0, sizeof device);
    device.be = &h5r_gles_backend;
    h5r_dev = &device;
    G.window = (void *)1;
    G.surface = G.swap_applied = 1;
    G.window_serial = 1;
    h5q_active = vsync = owned = 1;
    logs = 0;
    waits = releases = acquires = 0;
    fake_now = 1000000000ull;
    limit = 60.0f;
    frame_deadline_ns = frame_period_ns = 0;
}
static void timer_pair(void) {
    uint64_t started = fake_now;
    h5r_pace_frame();
    assert(!waits && frame_deadline_ns > started);
    fake_now += 1000000ull;
    h5r_pace_frame();
    assert(waits == 1 && releases == 1 && acquires == 1 && owned);
    assert(fake_now == started + (uint64_t)(1000000000.0 / (double)limit));
}
/* CHECKS */
'''


class NativeFramePacingTest(unittest.TestCase):
    def probe(self, name, checks):
        device = (ROOT / "android/render/h5r_device.c").read_text(encoding="utf-8")
        gles = (ROOT / "android/render/h5r_gles.c").read_text(encoding="utf-8")
        bodies = "\n".join((function(gles, "int h5r_gles_vsync_paced("),
                             function(device, "void h5r_pace_reset("),
                             function(device, "void h5r_pace_frame(")))
        compile_probe("native_frame_pacing_" + name, HARNESS.replace("/* CHECKS */", checks),
                      {"pacing.h": bodies})

    def test_only_live_threaded_refresh_matched_gles_uses_vsync(self):
        self.probe("selection", r'''
int main(void) {
    reset();
    frame_deadline_ns = fake_now + 1000000000ull;
    h5r_pace_frame();
    assert(!waits && !frame_deadline_ns);
    for (unsigned i = 0; i < 240; ++i) {
        fake_now += 16666667ull;
        h5r_pace_frame();
    }
    assert(!waits && !G.vsync_unreliable && !frame_deadline_ns);
    reset(); h5q_active = 0; timer_pair();
    reset(); G.surface = EGL_NO_SURFACE; timer_pair();
    reset(); G.window = NULL; timer_pair();
    reset(); G.swap_applied = 0; timer_pair();
    reset(); G.swap_applied = -1; timer_pair(); /* interval 1 was not accepted */
    reset(); device.pp[13] = 0x80000000u; timer_pair();
    reset(); vsync = 0; limit = 30.0f; timer_pair();
    reset(); device.be = &h5r_vulkan_backend; timer_pair();
    assert(!G.vsync_window_start); /* Vulkan's pacing policy did not change. */
    reset(); h5r_dev = NULL; timer_pair();
    return 0;
}
''')

    def test_ignored_swap_interval_falls_back_to_the_cap(self):
        self.probe("fallback", r'''
int main(void) {
    reset();
    h5r_pace_frame();
    for (unsigned i = 0; i < 120; ++i) {
        fake_now += 10000000ull; /* Driver returns 100 frames/s despite interval 1. */
        h5r_pace_frame();
    }
    assert(G.vsync_unreliable && logs == 1 && !waits);
    uint64_t started = fake_now;
    fake_now += 1000000ull;
    h5r_pace_frame();
    assert(waits == 1 && fake_now == started + frame_period_ns);
    G.window_serial++; /* A new surface does not trust this driver again. */
    assert(!h5r_gles_vsync_paced(&device, limit, fake_now));
    assert(logs == 1);
    return 0;
}
''')

    def test_cap_surface_and_long_frame_transitions_drop_old_deadlines(self):
        self.probe("transitions", r'''
int main(void) {
    reset();
    h5r_pace_frame();
    assert(!frame_deadline_ns);
    vsync = 0; limit = 30.0f;
    timer_pair(); /* No old vsync deadline delays the lower cap. */
    unsigned before = waits;
    fake_now += 1000000ull;
    limit = 20.0f;
    h5r_pace_frame();
    assert(waits == before && frame_period_ns == 50000000ull);
    assert(frame_deadline_ns == fake_now + frame_period_ns);
    fake_now += 4000000000ull; /* A long AI step never causes a catch-up burst. */
    h5r_pace_frame();
    assert(waits == before && frame_deadline_ns == fake_now + frame_period_ns);
    h5r_pace_reset(); /* make_surface's transition hook */
    assert(!frame_deadline_ns);
    fake_now += 1000000ull;
    h5r_pace_frame();
    assert(waits == before && frame_deadline_ns == fake_now + frame_period_ns);
    vsync = 1; limit = 60.0f;
    h5r_pace_frame();
    assert(waits == before && !frame_deadline_ns);
    fake_now += 4000000000ull;
    h5r_pace_frame();
    assert(!G.vsync_unreliable && !G.vsync_window_frames && !frame_deadline_ns);
    G.window_serial++;
    fake_now += 16666667ull;
    h5r_pace_frame();
    assert(!G.vsync_window_frames && G.vsync_window_start == fake_now);
    return 0;
}
''')
        gles = (ROOT / "android/render/h5r_gles.c").read_text(encoding="utf-8")
        self.assertIn("h5r_pace_reset();", function(gles, "static int make_surface("))
        present = function(gles, "static void gl_present(")
        self.assertIn("d->pp[13] != 0x80000000u", present)
        self.assertIn("eglSwapInterval(G.display, swap)) G.swap_applied = swap", present)


if __name__ == "__main__":
    unittest.main()
