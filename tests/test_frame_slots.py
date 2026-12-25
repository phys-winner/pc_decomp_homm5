"""Display slots of the frame limiter (h5r_slots.h) against a simulated panel, next to the plain timer."""
import re
import unittest

from test_static_tls import ROOT, compile_probe

HARNESS = r'''
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "h5r_slots.h"
#define MS 1000000ll
typedef struct { int64_t interval, need, phase, says; } panel;     /* its rate may differ from the nominal, the compositor asks for more time than it needs */
typedef struct { double fps, even, early, late; int64_t longest, delay; } result;
static uint32_t seed;
static int64_t random_to(int64_t n) { seed = seed * 1664525u + 1013904223u; return (int64_t)(seed >> 8) % n; }
typedef struct { int64_t cpu, gpu; } work;
typedef work (*workload)(int frame);
static int hiccup;                     /* the compositor stops for two refreshes every so many frames */
static int64_t flip_after(const panel *p, int64_t t) { int64_t n = (t - p->phase + p->interval - 1) / p->interval; return p->phase + n * p->interval; }

/* The game's thread runs frame after frame; the GPU works on one image at a time; the compositor shows an image
 * at the first refresh that is one latency after it was finished, not before its slot, one image a refresh. */
static result run(const panel *p, float fps, int frames, workload next, int slots, unsigned k_of, h5s_schedule *kept)
{
    h5s_schedule own, *s = kept ? kept : &own;
    if (!kept) memset(s, 0, sizeof *s);
    int64_t now = 5000 * MS, start = now, slot = 0, gpu_free = 0, shown = 0, deadline = 0, first = 0, longest = 0, delays = 0;
    struct { int64_t start, slot, ready, shown; } past[8];
    memset(past, 0, sizeof past);
    unsigned even = 0, early = 0, late = 0, counted = 0;
    const int64_t period = (int64_t)(1e9 / fps);
    for (int i = 0; i < frames; ++i) {
        work w = next(i);
        now += w.cpu;
        int64_t ready = (now > gpu_free ? now : gpu_free) + w.gpu;
        gpu_free = ready;
        int64_t flip = flip_after(p, ready + p->need);
        if (slot && flip < slot) flip = flip_after(p, slot - p->interval / 2);
        if (hiccup && i % hiccup == hiccup / 2) flip += 2 * p->interval;
        if (shown && flip <= shown) flip = shown + p->interval;
        if (i > 200) {
            int64_t steps = (flip - shown + p->interval / 2) / p->interval;
            if (!first) first = shown;
            ++counted; even += steps == (int64_t)k_of; early += steps < (int64_t)k_of; late += steps > (int64_t)k_of;
            if (flip - shown > longest) longest = flip - shown;
            delays += flip - start;
        }
        shown = flip;
        /* the finished image is known four frames later */
        if (i >= 4) h5s_done(s, past[(i - 4) % 8].start, past[(i - 4) % 8].slot, past[(i - 4) % 8].ready, past[(i - 4) % 8].shown, p->interval);
        past[i % 8].start = start; past[i % 8].slot = slot; past[i % 8].ready = ready; past[i % 8].shown = flip;
        if (now < shown - 3 * p->interval * (int64_t)k_of) now = shown - 3 * p->interval * (int64_t)k_of;   /* three buffers */
        if (slots && h5s_ready(s)) {
            h5s_grid g = { flip_after(p, now), p->interval, p->says };
            assert(h5s_valid(&g, now));
            unsigned k = h5s_divisor(fps, g.interval);
            assert(k == k_of);
            h5s_plan plan = h5s_next(s, &g, k, now);
            assert(plan.start >= now && plan.slot > now && plan.start < now + 3 * (int64_t)k * g.interval);
            if (i > 1000) assert(s->lead <= h5s_cost_above(s, 32) + (int64_t)k * g.interval + 2 * g.interval);
            now = plan.start; slot = plan.slot;
        } else {
            if (!deadline || now >= deadline + period) deadline = now;
            if (now < deadline) now = deadline;
            deadline = now >= deadline + period ? now + period : deadline + period;
        }
        start = now;
    }
    result r = { counted * 1e9 / (double)(shown - first), 100.0 * even / counted, 100.0 * early / counted, 100.0 * late / counted, longest, delays / (int64_t)counted };
    return r;
}
static work varied(int i) { work w = { 14 * MS + random_to(18 * MS), 15 * MS + random_to(3 * MS) }; (void)i; return w; }
static work spikes(int i) { work w = varied(i); if (i % 90 == 89) w.cpu += 22 * MS; return w; }
static work heavy(int i) { work w = { 55 * MS + random_to(25 * MS), 20 * MS }; (void)i; return w; }
static work light(int i) { work w = { 3 * MS + random_to(4 * MS), 3 * MS }; (void)i; return w; }
static void say(const char *name, result a, result b)
{
    printf("%s: timer %.2f fps even %.1f%% longest %.0f ms delay %.1f ms; slots %.2f fps even %.1f%% early %.1f late %.1f longest %.0f ms delay %.1f ms\n", name,
           a.fps, a.even, (double)a.longest / 1e6, (double)a.delay / 1e6, b.fps, b.even, b.early, b.late, (double)b.longest / 1e6, (double)b.delay / 1e6);
    fflush(stdout);
}
int main(void)
{
/* CHECKS */
    return 0;
}
'''

EVEN = r'''
    double timer = 0;
    static const int64_t intervals[] = { 16666667, 16700000, 16611296 };   /* 60.00, 59.88 and 60.20 Hz */
    for (unsigned i = 0; i < 3; ++i) for (unsigned k = 2; k <= 3; ++k) {
        panel p = { intervals[i], 5 * MS, (3 + 7 * i) * MS, 29 * MS };
        float fps = 60.0f / (float)k;
        if (k == 2) { seed = 7; }
        seed = 11 + i; result a = run(&p, fps, 6000, k == 2 ? light : varied, 0, k, NULL);
        seed = 11 + i; result b = run(&p, fps, 6000, k == 2 ? light : varied, 1, k, NULL);
        say(k == 2 ? "30 light" : "20 varied", a, b);
        assert(b.even >= 99.0 && b.longest <= (int64_t)(k + 1) * p.interval + MS);
        assert(b.fps > 0.995e9 / (double)(k * p.interval));
        assert(b.delay < a.delay + p.interval);                             /* less than one refresh of delay */
        if (k == 3) timer += a.even / 3;
    }
    assert(timer < 85.0);                                                    /* what the timer makes of the same frames */
    /* the same costs on a 120 Hz panel at 60: two refreshes */
    panel fast = { 8333333, 4 * MS, 0, 7 * MS };
    seed = 5; result a = run(&fast, 60.0f, 6000, light, 0, 2, NULL); seed = 5; result b = run(&fast, 60.0f, 6000, light, 1, 2, NULL);
    say("60 of 120", a, b); assert(b.even >= 99.0);
    /* a single slow frame in ninety is absorbed by the reserve */
    panel p = { 16666667, 5 * MS, 0, 14 * MS };
    seed = 3; a = run(&p, 20.0f, 6000, spikes, 0, 3, NULL); seed = 3; b = run(&p, 20.0f, 6000, spikes, 1, 3, NULL);
    say("20 spikes", a, b); assert(b.even >= 97.0 && b.even > a.even + 20.0);
    /* a compositor that stops now and then does not make the reserve longer for the frames after it */
    seed = 13; a = run(&p, 20.0f, 6000, varied, 1, 3, NULL); hiccup = 90; seed = 13; b = run(&p, 20.0f, 6000, varied, 1, 3, NULL); hiccup = 0;
    printf("hiccups: delay %.1f -> %.1f ms, even %.1f -> %.1f\n", (double)a.delay / 1e6, (double)b.delay / 1e6, a.even, b.even); fflush(stdout);
    assert(b.delay < a.delay + 3 * MS && b.even > a.even - 4.0);
'''

SLOW = r'''
    /* a scene the processor cannot hold: the slots must not cost frames */
    panel p = { 16666667, 5 * MS, 0, 14 * MS };
    seed = 9; result a = run(&p, 20.0f, 6000, heavy, 0, 3, NULL); seed = 9; result b = run(&p, 20.0f, 6000, heavy, 1, 3, NULL);
    say("20 too heavy", a, b); assert(b.fps > a.fps * 0.99 && b.delay < a.delay + 2 * p.interval);
'''

EDGES = r'''
    h5s_grid g = { 1000 * MS, 16666667, 14 * MS };
    assert(h5s_divisor(60.0f, g.interval) == 0 && h5s_divisor(30.0f, g.interval) == 2 && h5s_divisor(20.0f, g.interval) == 3);
    assert(h5s_divisor(60.0f, 8333333) == 2 && h5s_divisor(40.0f, 8333333) == 3 && h5s_divisor(120.0f, 8333333) == 0);
    assert(h5s_divisor(45.0f, g.interval) == 0 && h5s_divisor(0.0f, g.interval) == 0 && h5s_divisor(-5.0f, g.interval) == 0 && h5s_divisor(30.0f, 0) == 0);
    assert(h5s_divisor(0.0f / (float)g.latency * 0.0f, g.interval) == 0);
    for (int64_t t = 900 * MS; t < 1100 * MS; t += 777777) {
        int64_t at = h5s_after(&g, t);
        assert(at >= t && at - g.interval < t && (at - g.anchor) % g.interval == 0);
        int64_t near = h5s_near(&g, t);
        assert(near - t <= g.interval / 2 + 1 && t - near <= g.interval / 2 + 1);
    }
    assert(h5s_valid(&g, 1000 * MS) && !h5s_valid(&g, 4000 * MS));          /* no swap for seconds: the timer */
    h5s_grid none = { 0, 0, 0 }; assert(!h5s_valid(&none, 1000 * MS));
    h5s_grid odd = { 1000 * MS, 16666667, 100 * MS }; assert(!h5s_valid(&odd, 1000 * MS));
    h5s_schedule s; memset(&s, 0, sizeof s);
    h5s_cost(&s, 0); h5s_cost(&s, -5); h5s_cost(&s, 900 * MS); assert(!s.cost_count);  /* loading pauses are no frames */
    int64_t now = 1000 * MS;
    for (int i = 0; i < H5S_KNOWN; ++i) { assert(!h5s_ready(&s)); h5s_done(&s, now, 0, now + 25 * MS, 0, g.interval); }
    assert(h5s_ready(&s) && !s.need_known);                                         /* a panel that does not tell when it showed an image */
    h5s_plan a = h5s_next(&s, &g, 3, now); assert(a.start >= now && a.start < now + g.interval && a.slot > now);
    h5s_plan b = h5s_next(&s, &g, 3, now + 20 * MS); assert(b.slot == a.slot + 3 * g.interval && b.start > now + 20 * MS && s.waits == 2);
    /* another limit starts a new row at once, without waiting for the old one */
    h5s_plan c = h5s_next(&s, &g, 2, now + 25 * MS); assert(c.start < now + 25 * MS + g.interval && c.slot < b.slot);
    /* a long pause (Home, a dialog) ends without a burst: the next slot is ahead, the step is kept */
    g.anchor += 60 * g.interval; now += 1000 * MS;
    h5s_plan d = h5s_next(&s, &g, 2, now); assert(d.slot > now && d.start == now && s.late == 1);
    h5s_plan e = h5s_next(&s, &g, 2, now + 5 * MS); assert(e.slot == d.slot + 2 * g.interval);
    /* the panel changes its rate or its phase: a new row */
    h5s_grid moved = g; moved.anchor += 7 * MS;
    h5s_plan f = h5s_next(&s, &moved, 2, now + 30 * MS); assert(f.start < now + 30 * MS + g.interval && (f.slot - moved.anchor) % moved.interval == 0);
    h5s_grid rate = g; rate.interval = 11111111;
    h5s_plan h = h5s_next(&s, &rate, 3, now + 60 * MS); assert(h.start < now + 60 * MS + rate.interval && (h.slot - rate.anchor) % rate.interval == 0);
'''

SETTLE = r'''
    /* the compositor holds images the GPU still draws: its latency grows by whole refreshes, the panel stays the same */
    for (int64_t late = 0; late < 40; ++late) for (int64_t rest = 0; rest < 16; rest += 5) {
        h5s_grid g = { 1000 * MS + (late * 16666667 + rest * MS), 16666667, late * 16666667 + rest * MS }, was = g;
        unsigned off = h5s_settle(&g);
        if (was.latency > 1000 * MS) { assert(!off); continue; }
        assert(g.interval == was.interval && was.anchor - g.anchor == (int64_t)off * g.interval && was.latency - g.latency == was.anchor - g.anchor);
        assert(h5s_valid(&g, 1000 * MS) && g.latency >= 0);
        assert(off ? g.latency > 3 * g.interval && !h5s_valid(&was, 1000 * MS) : !memcmp(&g, &was, sizeof g));   /* a usable grid is left alone */
        assert((h5s_after(&g, 1000 * MS) - h5s_after(&was, 1000 * MS)) % g.interval == 0);
    }
    h5s_grid none = { 0, 0, 0 }; assert(!h5s_settle(&none) && !h5s_valid(&none, 0));
    h5s_grid wild = { 1000 * MS, 16666667, 5000 * MS }; assert(!h5s_settle(&wild) && !h5s_valid(&wild, 1000 * MS));

    /* 13 fps under a limit of 20: 45 ms of the processor, 70 ms of the GPU, frames overlap. The compositor's rule: an image whose
     * time was given and has come is dropped when the next one waits behind it with a time that has come as well. */
    unsigned lost[2], rows[2];
    for (int fixed = 0; fixed < 2; ++fixed) {
        h5s_schedule s; memset(&s, 0, sizeof s);
        const int64_t R = 16666667, need = 5 * MS;
        int64_t now = 5000 * MS, gpu = 0, start = now, slot = 0, latency = 20 * MS, flip = 0;
        struct { int64_t start, slot, ready, shown, queued; } old[8]; memset(old, 0, sizeof old);
        lost[fixed] = rows[fixed] = 0; seed = 21;
        for (int i = 0; i < 4000; ++i) {
            now += 45 * MS + random_to(6 * MS) + (i % 8 == 7 ? 90 * MS : 0);        /* now and then the GPU catches up */
            int64_t queued = now, ready = (now > gpu ? now : gpu) + 52 * MS + random_to(12 * MS);
            gpu = ready;
            const int64_t due = slot ? slot - R / 2 : queued;
            int64_t at = (ready + need + R - 1) / R * R;
            if (slot && at < due) at = (due + R - 1) / R * R;
            if (at <= flip) at = flip + R;
            const unsigned b = (unsigned)(i + 7) % 8;
            if (old[b].slot && old[b].shown && queued < old[b].shown - need && due <= old[b].shown) { ++lost[fixed]; old[b].shown = 0; }
            flip = at; latency = at - queued;
            if (i >= 4) h5s_done(&s, old[(i - 4) % 8].start, old[(i - 4) % 8].slot, old[(i - 4) % 8].ready, old[(i - 4) % 8].shown, R);
            old[i % 8].start = start; old[i % 8].slot = slot; old[i % 8].ready = ready; old[i % 8].shown = at; old[i % 8].queued = queued;
            if (gpu - now > 90 * MS) now = gpu - 90 * MS;           /* the renderer waits: two frames under way */
            h5s_grid g = { (now + R) / R * R + latency / R * R, R, latency };
            if (fixed) h5s_settle(&g);
            if (h5s_ready(&s) && h5s_valid(&g, now)) {
                rows[fixed] += !s.k;
                h5s_plan plan = h5s_next(&s, &g, 3, now);
                slot = plan.slot; now = plan.start;
            } else { h5s_reset(&s); slot = 0; }
            start = now;
        }
    }
    printf("images lost %u -> %u of 4000, rows begun %u -> %u\n", lost[0], lost[1], rows[0], rows[1]); fflush(stdout);
    assert(rows[0] > 100 && rows[1] <= 1 && lost[1] * 10 < lost[0] + 10);
'''

BROKEN = {
    # the reserve is gone: a frame starts only its usual cost before the slot
    "no-reserve": (r"most = h5s_cost_above\(s, 1\) \+ 2 \* H5S_MS;", "most = usual;", EVEN),
    # the slot takes no part in the plan of the next one (the timer again)
    # one late refresh of the compositor counts as a need of the frames
    "believes-hiccups": (r"if \(missed >= s->enough\[0\][^\n]*", "", EVEN),
    "no-row": (r"s->slot = last \+ step;", "s->slot = h5s_after(g, now + usual + need);", EVEN),
    # a missed slot is not given up: the row runs away behind the frames
    # the refreshes are taken off the latency only: the flip moves off the panel's grid
    "settle-anchor": (r"g->anchor -= n \* g->interval;", "g->anchor -= n * g->interval / 2;", SETTLE),
    "no-give-up": (r"if \(s->slot < now \+ usual \+ need\) \{[^}]*\}", "", EDGES),
}


class FrameSlots(unittest.TestCase):
    def probe(self, name, checks, header=None):
        header = header or (ROOT / "android/render/h5r_slots.h").read_text(encoding="utf-8")
        compile_probe("frame_slots_" + name, HARNESS.replace("/* CHECKS */", checks), {"h5r_slots.h": header})

    def test_even_frames(self):
        self.probe("even", EVEN)

    def test_no_loss_when_too_slow(self):
        self.probe("slow", SLOW)

    def test_edges(self):
        self.probe("edges", EDGES)

    def test_long_latency_keeps_the_slots(self):
        self.probe("settle", SETTLE)
        source = (ROOT / "android/render/h5r_slots.c").read_text(encoding="utf-8")
        frame = source.split("int h5r_slots_frame(void)")[1]
        self.assertLess(frame.index("slots_settle(&g);"), frame.index("h5s_valid(&g, now)"))
        self.assertIn('"%s/pacing-latency-original"', source)
        self.assertIn("if (settle) h5s_settle(g);", source)

    def test_broken_variants_fail(self):
        header = (ROOT / "android/render/h5r_slots.h").read_text(encoding="utf-8")
        for name, (old, new, checks) in BROKEN.items():
            with self.subTest(name):
                text, count = re.subn(old, lambda _: new, header)
                self.assertEqual(count, 1)
                with self.assertRaises(AssertionError) as caught:
                    self.probe("broken_" + name, checks, text)
                self.assertIn("Assertion failed", str(caught.exception))        # it ran; not a compiler error

    def test_wiring(self):
        device = (ROOT / "android/render/h5r_device.c").read_text(encoding="utf-8")
        gles = (ROOT / "android/render/h5r_gles.c").read_text(encoding="utf-8")
        queue = (ROOT / "android/render/h5r_gles_submit.h").read_text(encoding="utf-8")
        self.assertIn("if (h5r_slots_frame()) h5r_pace_reset();", device)
        self.assertLess(gles.index("h5r_slots_reset();"), gles.index("static void follow_window("))       # make_surface
        self.assertIn("int swap = h5r_slots_queue() ||", gles)     # interval 0 drops waiting images
        self.assertIn("p->frame = h5r_slots_current();", queue)           # the frame's own slot, not the next one's
        frame = (ROOT / "android/render/h5r_slots.c").read_text(encoding="utf-8").split("int h5r_slots_frame(void)")[1]
        gate = frame[:frame.index("return 0;")]                          # HyperOS keeps its own pacing, before any other step
        self.assertIn("void_perf_hyperos_classification() != 0", gate)
        self.assertIn("PERF_OPT_PACE_TIMER", gate)
        self.assertIn("queued = 0;", gate)
        self.assertLess(queue.index("gl_slots_before_swap(p->dpy"), queue.index("p->result = eglSwapBuffers("))


if __name__ == "__main__":
    unittest.main()
