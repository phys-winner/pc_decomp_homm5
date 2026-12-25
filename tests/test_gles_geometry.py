"""Drive the backend-neutral measured geometry policy without a GL driver."""
import unittest
from concurrent.futures import ThreadPoolExecutor
from test_static_tls import ROOT, compile_probe


HARNESS = r'''
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "h5r_geometry.h"
#define MS 1e6
#define CHECK(name, x) do { if (!(x)) { printf("FAIL %s: line %d: %s\n", name, __LINE__, #x); exit(1); } } while (0)
static uint64_t seed;
static double uni(void) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return (double)(seed >> 11) / 9007199254740992.0; }
static double gauss(void) { return sqrt(-2 * log(1 - uni())) * cos(6.283185307179586 * uni()); }

/* A device: frame time of both modes in ms and what disturbs them. */
typedef struct dev {
    const char *name;
    double r, g, noise, spike;      /* spread of one frame, chance of a hitch */
    double scene, factor;           /* seconds between two views, their ratio of work and time */
    double heat, cap; int toggle; /* growth per minute; frame cap; the clock halves for every other n frames */
    int none;                       /* no sparse draws */
    double scan;                    /* ms the diagnostic scan adds to a measured resident frame */
    double half;                    /* > 0: gather frames show this part of the work, in this part of the time */
    double cr, cg;                  /* CPU ms of the whole process in a frame, 0 = not measured */
    int hold;                       /* a loading picture at frame 3 */
    int time_only;                  /* the marker gles-pool-time-only */
    int old;                        /* the marker gles-pool-trial-original */
    double battle;                  /* > 0: until this second a map where both modes take 33 ms, then r and g, with hitches for three seconds */
} dev;
typedef struct outcome { double bad, settled, gather_s, total_s, longest_trial; int switches; unsigned trials, last_reason; h5r_geometry_policy p; } outcome;

static outcome play(const dev *d, double seconds, int start, int phase) {
    outcome o = {0}; o.settled = -1;
    h5r_geometry_policy p; h5r_geometry_init(&p, 0, 0); p.gap = 0; p.selected = start; p.cpu_votes = d->cr > 0 && !d->time_only; p.quick = !d->old;
    h5r_geometry_frame queue[3]; int used[3] = {0};
    uint64_t now = UINT64_C(100000000000), begin = now, trial = 0;
    double next = d->scene * uni(), work = 1;
    int last = start, since = 99, selected = start;
    for (int i = 0; (double)(now - begin) < seconds * 1e9; ++i) {
        if (d->hold) h5r_geometry_hold(&p, now, i >= 3, i == 3, d->none ? 0 : 28);
        int sampled = h5r_geometry_begin(&p, now, (uint32_t)(100000 * work));
        int g = h5r_geometry_gather(&p);
        double t = (double)(now - begin) / 1e9;
        if (g != last) { last = g; since = 0; } else ++since;
        if (d->scene > 0 && t > next) { next = t + d->scene * (.5 + uni()); work = work > 1.01 ? 1 : d->factor; }
        double common = work * (1 + d->heat * t / 60) * (d->toggle && ((i + phase) / d->toggle) % 2 ? 1.9 : 1);
        common *= exp(d->noise * gauss() - d->noise * d->noise / 2);
        double r = d->r, gt = d->g, spike = d->spike;
        if (d->battle > 0) { if (t < d->battle) r = gt = 33; else { work = d->factor; if (t < d->battle + 3) spike = .15; } }
        if (uni() < spike) common *= 5 + 20 * uni();
        double own = g ? gt : r, other = g ? r : gt;
        /* The first frames after a change still carry the work queued in the other mode. */
        if (since < 3) own += (other - own) * (since == 0 ? 1 : since == 1 ? .5 : .2);
        own *= common;
        if (sampled && !g) own += d->scan;
        if (d->half > 0 && g) own *= d->half;
        if (own < d->cap) own = d->cap;
        double cpu = g ? d->cg : d->cr, cpu_other = g ? d->cr : d->cg;
        if (since < 3) cpu += (cpu_other - cpu) * (since == 0 ? 1 : since == 1 ? .5 : .2);
        cpu *= work * exp(.10 * gauss() - .005);
        now += (uint64_t)(own * MS);
        if (d->battle > 0 && t >= d->battle && !p.selected) o.bad += own / 1e3;
        if (g) o.gather_s += own / 1e3;
        o.total_s += own / 1e3;
        if (used[0]) h5r_geometry_observe(&p, &queue[0], now); /* the result is two frames late */
        queue[0] = queue[1]; used[0] = used[1]; queue[1] = queue[2]; used[1] = used[2]; used[2] = sampled;
        if (sampled) {
            h5r_geometry_frame f = {0};
            f.generation = p.generation; f.gather = (unsigned)g; f.workload = (uint32_t)(100000 * work * (d->half > 0 && g ? d->half : 1));
            f.sparse_draws = d->none ? 0 : 28; f.dense_draws = 240; f.sparse_indices = 127215; f.sparse_spans = 4000000;
            f.sparse_ns = 1000000; f.prepare_ns = g ? 3000000 : 0; f.sample_ns = g ? 0 : (uint64_t)(d->scan * MS);
            f.completed_ns = (uint64_t)(own * MS); f.process_ns = (uint64_t)(cpu * MS);
            /* begin() may have ended a phase only for the frame it was called for */
            queue[2] = f;
        }
        if (p.phase && !trial) trial = now;
        if (!p.phase && trial) { double took = (double)(now - trial) / 1e9; if (took > o.longest_trial) o.longest_trial = took; trial = 0; }
        if (p.selected != selected) { selected = p.selected; ++o.switches; if (selected && o.settled < 0) o.settled = (double)(now - begin) / 1e9; }
    }
    o.trials = p.decisions; o.last_reason = p.reason; o.p = p;
    return o;
}
static void reseed(unsigned run) { seed = UINT64_C(88172645463325252) + UINT64_C(7919) * run; for (int i = 0; i < 20; ++i) uni(); }

int main(void) {
    CHECK("sparse", !h5r_geometry_sparse(76, 6) && h5r_geometry_sparse(77, 6));
    /* The weak phone (Mali-T830, 2026-12-22): recorded frame times. Gather is chosen soon and kept. */
    static const dev phone[] = {
        {.name = "phone ToE duel", .r = 162, .g = 75, .noise = .20, .spike = .01},
        {.name = "phone HoF duel", .r = 116, .g = 66, .noise = .25, .spike = .02},
        {.name = "phone ToE map", .r = 145, .g = 85, .noise = .20, .spike = .01},
        {.name = "phone, other views", .r = 116, .g = 66, .noise = .25, .scene = 15, .factor = 2},
        {.name = "phone, heat", .r = 116, .g = 66, .noise = .20, .heat = .08},
        {.name = "phone, cap 20", .r = 116, .g = 66, .noise = .25, .cap = 50},
        {.name = "phone, cap 60", .r = 116, .g = 66, .noise = .25, .cap = 16.7}};
    double slowest = 0, sum = 0, share = 0; unsigned count = 0, most = 0, wrong = 0;
    for (unsigned k = 0; k < sizeof phone / sizeof *phone; ++k) for (unsigned run = 0; run < 60; ++run) {
        reseed(run); outcome o = play(&phone[k], 300, 0, 0);
        CHECK(phone[k].name, o.settled > 0 && o.p.selected && o.switches == 1);
        CHECK(phone[k].name, o.settled < 60);
        sum += o.settled; ++count; if (o.settled > slowest) slowest = o.settled;
    }
    CHECK("phone settles", sum / count < 12);
    /* Equal modes or a gather that loses: resident stays, whatever slows both modes down. */
    static const dev keep[] = {
        {.name = "tablet duel", .r = 13, .g = 14.5, .noise = .10, .spike = .005},
        {.name = "tablet map, hitches", .r = 7, .g = 7.4, .noise = .15, .spike = .02},
        {.name = "tablet, heat", .r = 13, .g = 13, .noise = .10, .heat = .3},
        {.name = "tablet, cap 60", .r = 13, .g = 14.5, .noise = .10, .cap = 16.7},
        {.name = "small gain", .r = 41.5, .g = 39.6, .noise = .20, .spike = .01},
        {.name = "slow tie, other views", .r = 100, .g = 100, .noise = .20, .scene = 15, .factor = 2},
        {.name = "same work only", .r = 100, .g = 100, .noise = .10, .half = .5},
        {.name = "scan cost", .r = 100, .g = 100, .noise = .10, .scan = 40}};
    for (unsigned k = 0; k < sizeof keep / sizeof *keep; ++k) for (unsigned run = 0, switched = 0; run < 100; ++run) {
        reseed(run); outcome o = play(&keep[k], 300, 0, 0);
        switched += o.switches != 0; wrong += o.switches != 0;
        CHECK(keep[k].name, switched <= 2 && o.trials > 2); /* 0-6 of 1000 runs, by chance */
        if (k < 4) { CHECK("trials are rare", o.trials <= 8 && o.gather_s < o.total_s * .03); if (o.trials > most) most = o.trials; if (o.gather_s / o.total_s > share) share = o.gather_s / o.total_s; }
    }
    /* At a frame cap, or equally fast without one: the mode that costs the process less CPU time. */
    static const dev cheap[] = {
        {.name = "cap 30, cheaper", .r = 29, .g = 27.5, .cr = 40, .cg = 36.4, .noise = .10, .cap = 33.4},
        {.name = "cap 30, cheaper, other views", .r = 25, .g = 24, .cr = 40, .cg = 35, .noise = .10, .cap = 33.4, .scene = 15, .factor = 1.3},
        {.name = "GPU limit, cheaper", .r = 50, .g = 49.5, .cr = 40, .cg = 34, .noise = .03}};
    for (unsigned k = 0; k < sizeof cheap / sizeof *cheap; ++k) for (unsigned run = 0, missed = 0; run < 100; ++run) {
        reseed(run); outcome o = play(&cheap[k], 400, 0, 0); missed += !o.p.selected || o.switches != 1;
        CHECK(cheap[k].name, missed <= 6);
        dev old = cheap[k]; old.time_only = 1; reseed(run); o = play(&old, 200, 0, 0); CHECK("time only", !o.p.selected);
    }
    static const dev dear[] = {
        {.name = "cap 30, dearer", .r = 25, .g = 26, .cr = 33, .cg = 36, .noise = .10, .cap = 33.4},
        {.name = "cap 30, the same", .r = 25, .g = 25, .cr = 33, .cg = 33, .noise = .10, .cap = 33.4},
        {.name = "cheaper but slower", .r = 30, .g = 34, .cr = 40, .cg = 34, .noise = .05}};
    for (unsigned k = 0; k < sizeof dear / sizeof *dear; ++k) for (unsigned run = 0, switched = 0; run < 100; ++run) {
        reseed(run); outcome o = play(&dear[k], 300, 0, 0); switched += o.switches != 0;
        CHECK(dear[k].name, switched <= (k == 1 ? 5u : 3u)); /* a wrong choice between equal costs costs nothing */
    }
    for (unsigned run = 0, gone = 0, stuck = 0; run < 60; ++run) {
        /* chosen gathering stays with equal costs and goes when resident is cheaper */
        dev same = dear[1]; reseed(run); gone += !play(&same, 400, 1, 0).p.selected; CHECK("equal cost keeps the choice", gone <= 3);
        dev back = dear[0]; reseed(run); stuck += play(&back, 900, 1, 0).p.selected; CHECK("dearer goes back", stuck <= 6);
    }
    /* A clock that halves and recovers in step with the blocks fakes a win now and then: a known limit, kept small. */
    unsigned fooled = 0, left = 0, cases = 0;
    for (int n = 1; n <= 40; n += 3) for (int phase = 0; phase < 2 * n; phase += 3) {
        dev d = {.name = "clock", .r = 20, .g = 21.4, .toggle = n, .noise = .05}; reseed((unsigned)(n + 100 * phase));
        outcome o = play(&d, 400, 0, phase); fooled += o.switches != 0; ++cases;
    }
    CHECK("clock in step", fooled * 6 < cases && cases > 150);
    /* A wrong choice of gathering, 8 % slower here: back to resident after a minute. */
    left = 0;
    for (unsigned run = 0; run < 60; ++run) {
        dev d = {.name = "wrong", .r = 13, .g = 14, .noise = .10, .spike = .005}; reseed(run); left += play(&d, 200, 1, 0).p.selected;
    }
    CHECK("wrong choice is repaired", left <= 3);
    /* Gathering that wins a little is kept between two battles. */
    left = 0;
    for (unsigned run = 0; run < 60; ++run) {
        dev d = {.name = "small gain", .r = 41.5, .g = 38.5, .noise = .20}; reseed(run); left += play(&d, 200, 1, 0).p.selected;
    }
    CHECK("small gain is kept", left >= 54);
    /* Starting in gather, the slower mode for this device: back to resident; a losing resident is cut short. */
    for (unsigned run = 0; run < 60; ++run) {
        dev d = {.name = "back", .r = 60, .g = 90, .noise = .15}; reseed(run); outcome o = play(&d, 120, 1, 0);
        CHECK("back to resident", !o.p.selected && o.switches == 1);
        dev slow = {.name = "slow", .r = 450, .g = 75, .noise = .10}; reseed(run); o = play(&slow, 200, 1, 0);
        CHECK("losing block is cut short", o.p.selected && !o.switches && o.trials && o.last_reason == 4);
        CHECK("losing block is cut short", o.longest_trial < 4 && o.total_s - o.gather_s < 3 * o.trials);
    }
    /* A loading picture holds the gather mode until eight frames with sparse draws were shown on a map, a town or a battle. */
    for (int start = 0; start < 2; ++start) for (int trial = 0; trial < 2; ++trial) {
        h5r_geometry_policy h; h5r_geometry_init(&h, 0, 0); uint64_t at = UINT64_C(100000000000); h.gap = 0; h.selected = start;
        CHECK("no loading yet", !h5r_geometry_hold(&h, at, 0, 0, 20) && !h.held);
        if (trial) {
            CHECK("trial runs", h5r_geometry_begin(&h, at += 50000000, 90000) && h.phase);
            h5r_geometry_frame f = {0}; f.generation = h.generation; f.gather = (unsigned)h5r_geometry_gather(&h); f.completed_ns = 50000000; f.sparse_draws = 9;
            for (int i = 0; i < 5; ++i) h5r_geometry_observe(&h, &f, at += 50000000);
        }
        unsigned generation = h.generation, decisions = h.decisions;
        CHECK("hold begins", !h5r_geometry_hold(&h, at, 1, 1, 0) && h.held == H5R_GEOMETRY_HOLD && h5r_geometry_gather(&h) == 1);
        CHECK("trial is dropped", !h.phase && h.generation == generation + (unsigned)trial && h.decisions == decisions && h.selected == start);
        h5r_geometry_frame late = {0}; late.generation = generation; late.gather = 1; late.completed_ns = 50000000; late.sparse_draws = 9;
        for (int i = 0; i < 40; ++i) h5r_geometry_observe(&h, &late, at); /* results of the dropped trial that come late */
        CHECK("late results", !h.phase && h.decisions == decisions && h.selected == start);
        for (int i = 0; i < 500; ++i) { /* more pictures, then empty frames, then a cutscene with sparse draws: all before the map */
            int ended = i < 100 ? h5r_geometry_hold(&h, at, 2u + (unsigned)i, 1, i % 3 ? 0 : 5) : i < 300 ? h5r_geometry_hold(&h, at, 101, 0, 0) : h5r_geometry_hold(&h, at, 101, 1, 30);
            CHECK("held", !ended && h.held == H5R_GEOMETRY_HOLD && !h5r_geometry_begin(&h, at += 50000000, i < 300 ? 0 : 90000) && !h.phase && h5r_geometry_gather(&h) == 1);
        }
        for (int i = 0; i < 7; ++i) CHECK("a cutscene that is announced late", !h5r_geometry_hold(&h, at += 16666667, 101, 0, 30) && h.held);
        for (int i = 0; i < 40; ++i) CHECK("eight frames are not enough", !h5r_geometry_hold(&h, at += 16666667, 101, 0, 30) && h.held == 1);
        CHECK("cutscene", !h5r_geometry_hold(&h, at += 16666667, 101, 1, 30) && h.held == H5R_GEOMETRY_HOLD);
        uint64_t map = at + 50000000; int frames = 0;
        do CHECK("map frames", h5r_geometry_gather(&h) == 1 && !h5r_geometry_begin(&h, at, 90000));
        while (++frames < 100 && !h5r_geometry_hold(&h, at += 50000000, 101, 0, frames == 1 ? 900 : 20));
        CHECK("hold ends", frames == 21 && at - map == H5R_GEOMETRY_SECOND && !h.held && !h.phase && h.selected == start && h.backoff == h5r_geometry_floor(&h));
        CHECK("a trial follows", h5r_geometry_begin(&h, at += 50000000, 90000) && h.phase && h5r_geometry_gather(&h) == start);
        CHECK("hold is over", !h5r_geometry_hold(&h, at, 101, 0, 20) && h.phase);
        CHECK("next loading", !h5r_geometry_hold(&h, at, 102, 1, 0) && h.held == H5R_GEOMETRY_HOLD && !h.phase);
    }
    for (int gather = 0; gather < 2; ++gather) { /* a forced mode wins */
        h5r_geometry_policy h; h5r_geometry_init(&h, !gather, gather);
        for (unsigned i = 0; i < 40; ++i) CHECK("forced", !h5r_geometry_hold(&h, i * UINT64_C(1000000), i / 4, i & 1, 9) && !h.held && !h5r_geometry_begin(&h, i * UINT64_C(1000000), 90000) && h5r_geometry_gather(&h) == gather);
    }
    /* After a hold the choice is made as before: the weak phone gathers, the strong one returns to resident. */
    for (unsigned run = 0; run < 60; ++run) {
        dev weak = {.name = "after loading", .r = 145, .g = 85, .noise = .20, .spike = .01, .hold = 1}; reseed(run); outcome o = play(&weak, 300, 0, 0);
        CHECK("after loading, weak", o.p.selected && o.switches == 1 && o.settled < 60);
        dev strong = {.name = "after loading", .r = 60, .g = 90, .noise = .15, .hold = 1}; reseed(run); o = play(&strong, 120, 0, 0);
        CHECK("after loading, strong", !o.p.selected && !o.switches);
        reseed(run); o = play(&strong, 120, 1, 0);
        CHECK("after loading, strong, from gather", !o.p.selected && o.switches == 1);
    }
    /* A menu has nothing to gather: one block, waits 8, 16 ... 256 s. */
    h5r_geometry_policy p; h5r_geometry_init(&p, 0, 0); uint64_t now = 0;
    for (int i = 0; i < 32; ++i) CHECK("startup", !h5r_geometry_begin(&p, now += 16666667, 0));
    static const unsigned waits[] = {8, 16, 32, 64, 128, 256, 256};
    for (unsigned k = 0; k < 7; ++k) {
        if (p.next_ns > now) now = p.next_ns;
        unsigned frames = 0, decisions = p.decisions;
        while (p.decisions == decisions) {
            CHECK("menu", ++frames < 40 && h5r_geometry_begin(&p, now += 16666667, 0) && !h5r_geometry_gather(&p));
            h5r_geometry_frame f = {0}; f.generation = p.generation; f.completed_ns = 16666667; h5r_geometry_observe(&p, &f, now);
        }
        CHECK("menu", p.reason == 0 && !p.selected && p.next_ns - now == waits[k] * H5R_GEOMETRY_SECOND);
        CHECK("menu", !h5r_geometry_begin(&p, now + 1, 0));
    }
    /* A battle at 2 FPS after that long wait: noticed after two seconds and eight frames, measured at once. */
    now += 20 * H5R_GEOMETRY_SECOND; unsigned frames = 0;
    while (!p.phase) { CHECK("battle after a menu", ++frames < 20); now += 500000000; h5r_geometry_begin(&p, now, 30000); }
    CHECK("battle after a menu", frames == 8 || frames == 9);
    /* Frames of an older mode change nothing; unusable frames end the trial after a bounded number. */
    h5r_geometry_policy was = p; h5r_geometry_frame f = {0};
    f.generation = p.generation - 1; f.completed_ns = 1000000; f.workload = 300; f.sparse_draws = 9; h5r_geometry_observe(&p, &f, now);
    CHECK("stale frames", !memcmp(&was, &p, sizeof p));
    f.generation = p.generation; f.gather = 1; h5r_geometry_observe(&p, &f, now); CHECK("stale frames", !memcmp(&was, &p, sizeof p));
    f.gather = 0; f.invalid = 1; frames = 0;
    while (p.phase) { h5r_geometry_observe(&p, &f, now); CHECK("unusable frames", ++frames <= H5R_GEOMETRY_INVALID + 1); }
    CHECK("unusable frames", p.reason == 2 && !p.selected && frames == H5R_GEOMETRY_INVALID + 1);
    char text[320]; h5r_geometry_text(&p, text, sizeof text); CHECK("text", strlen(text) < 300 && strstr(text, "pairs 0"));
    /* Markers: no trial at all, the resident one wins. */
    for (int resident = 0; resident < 2; ++resident) for (int gather = 0; gather < 2; ++gather) {
        h5r_geometry_init(&p, resident, gather);
        if (!resident && !gather) continue;
        for (unsigned i = 0; i < 1000; ++i)
            CHECK("markers", !h5r_geometry_begin(&p, now += H5R_GEOMETRY_SECOND, 300) && h5r_geometry_gather(&p) == (!resident && gather));
        CHECK("markers", !strcmp(h5r_geometry_reason(&p), "marker override; unmeasured"));
    }
    /* A battle opens after two minutes on the map, with long frames of its own: the slow mode is left within seconds.
     * As it was, one hitch in the first pair kept it for another minute (2026-12-24, Mali-G76: 176 against 33 ms a frame). */
    double left_mean[2] = {0}, left_most[2] = {0};
    for (int old = 0; old < 2; ++old) for (unsigned run = 0; run < 200; ++run) {
        dev d = {.name = "battle", .r = 130, .g = 34, .noise = .10, .spike = .005, .battle = 100 + run % 40, .factor = run % 2 ? 1.3 : 1.8, .cr = 40, .cg = 39, .old = old};
        reseed(run); outcome o = play(&d, 300, 0, 0);
        CHECK("battle", o.p.selected);
        left_mean[old] += o.bad / 200; if (o.bad > left_most[old]) left_most[old] = o.bad;
    }
    printf("battle: %.1f s mean, %.1f s at most in the slow mode; before %.1f, %.1f\n", left_mean[0], left_most[0], left_mean[1], left_most[1]);
    CHECK("battle", left_mean[0] < 12 && left_mean[0] < left_mean[1] * .5 && left_most[0] < 30 && left_most[1] > 60);
    printf("PASS geometry: gather chosen in all %u runs of the weak phone, %.1f s mean, %.1f s at most, never left; %u runs of equal or losing modes, %u with a switch, at most %u trials and %.1f%% of the time in 5 minutes\n",
        count, sum / count, slowest, (unsigned)(sizeof keep / sizeof *keep) * 100, wrong, most, 100 * share);
    return 0;
}
'''

# What the policy must not lose: each variant fails in the scenario named here.
BROKEN = {
    'no drain after a mode change': (('H5R_GEOMETRY_DRAIN = 3', 'H5R_GEOMETRY_DRAIN = 0'), 'phone'),
    'one pair decides': (('H5R_GEOMETRY_LEAD = 4', 'H5R_GEOMETRY_LEAD = 1'), None),
    'no margin': (('H5R_GEOMETRY_MARGIN = 20', 'H5R_GEOMETRY_MARGIN = 1'), None),
    'resident must be clearly faster to return': (('p->selected ? 0 : H5R_GEOMETRY_MARGIN', 'H5R_GEOMETRY_MARGIN'), None),
    'any CPU difference decides': (('H5R_GEOMETRY_CPU = 5', 'H5R_GEOMETRY_CPU = 0'), None),
    'less CPU wins over slower frames': (('!h5r_geometry_above(theirs, ours, H5R_GEOMETRY_TIE) && ', ''), 'cheaper but slower'),
    'the marker for time alone is ignored': (('p->cpu_votes && other->process_ns', 'other->process_ns'), 'time only'),
    'work is not compared': (('{ ++p->skipped; return 0; }', '{ ++p->skipped; }'), 'slow tie, other views'),
    'a losing block runs to its end': (('if (p->block == 1) {', 'if (p->block == 99) {'), 'losing block is cut short'),
    'the scan counts as frame time': ((' - (int64_t)f->sample_ns;', ';'), 'scan cost'),
    'no growing waits': (('&& p->backoff < 5) ++p->backoff;', '&& p->backoff < 5) p->backoff += 0;'), 'trials are rare'),
    'a new scene is not noticed': (('p->change_frames >= 8 &&', 'p->change_frames >= 800000 &&'), 'battle after a menu'),
    'frames of the older mode count': (('f->generation != p->generation || ', ''), 'stale frames'),
    'long frames are no new scene': (('int slower = p->base_ns && ', 'int slower = p->base_ns > UINT64_MAX - 1 && '), 'battle'),
    'unusable frames without a bound': (('++p->invalid > H5R_GEOMETRY_INVALID', '++p->invalid > 100000'), 'unusable frames'),
}


def policy_header():
    return (ROOT / 'android/render/h5r_geometry.h').read_text(encoding='utf8')


class GeometryPolicyTest(unittest.TestCase):
    def test_the_faster_mode_is_found_and_kept(self):
        compile_probe('gles_geometry_policy', HARNESS, {'h5r_geometry.h': policy_header()}, extra_flags=('/O2',))

    def test_broken_policies_are_rejected(self):
        header = policy_header()

        def run(item):
            n, (name, ((old, new), scenario)) = item
            assert header.count(old) == 1, name
            try: compile_probe(f'gles_geometry_broken_{n}', HARNESS, {'h5r_geometry.h': header.replace(old, new)}, extra_flags=('/O2',))
            except AssertionError as error: return name, scenario, str(error)
            return name, scenario, 'accepted'

        with ThreadPoolExecutor(4) as pool: results = list(pool.map(run, enumerate(BROKEN.items())))
        for name, scenario, error in results:
            with self.subTest(name): self.assertIn('FAIL ' + (scenario or ''), error)

    def test_routine_orphans_do_not_disable_old_driver_measurement(self):
        from test_d3d_lifecycle import function
        source = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        types = source[source.index('typedef struct gl_buf_version'):source.index('typedef struct gl_stage')]
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "h5r_geometry.h"
typedef unsigned GLuint,GLenum;
typedef intptr_t GLintptr,GLsizeiptr;
typedef void h5q_validation;
enum {GL_BUF_VERSIONS=8,GL_COPY_WRITE_BUFFER=1,GL_DYNAMIC_DRAW=2,GL_STATIC_DRAW=3,
      GL_MAP_WRITE_BIT=4,GL_MAP_UNSYNCHRONIZED_BIT=8,H5R_WRITE_PLAIN=0,H5R_WRITE_DISCARD=1,H5R_WRITE_NOOVERWRITE=2};
#include "types.h"
typedef struct {void *backend;uint8_t *shadow;} h5r_buffer;
typedef struct {int unused;} h5r_device;
static struct {uint64_t completed;} G;
static uint8_t bytes[32],gpu[32];static unsigned orphans;
static h5r_geometry_frame gles_geometry_producer;
#define GPTR(p) (p)
#define AUDIT_GL(op,name,amount,call) (call)
#define AUDIT_GL_RESULT(type,op,name,amount,call) (call)
static int h5q_validation_failed(h5q_validation *p) {(void)p;return 0;}
static void own_thread(void) {}
static void frames_poll(void) {}
static int buf_free_version(gl_buf *g) {(void)g;return 0;}
static void void_blocking_begin(void) {}
static void void_blocking_end(void) {}
static void glBindBuffer(GLenum target,GLuint name) {assert(target==GL_COPY_WRITE_BUFFER && name==1);}
static void glBufferData(GLenum target,GLsizeiptr size,const void *data,GLenum usage) {
    assert(target==GL_COPY_WRITE_BUFFER && size==32 && !data && usage==GL_DYNAMIC_DRAW);
    memset(gpu,0,sizeof gpu);++orphans;
}
static void glBufferSubData(GLenum target,GLintptr at,GLsizeiptr n,const void *data) {
    assert(target==GL_COPY_WRITE_BUFFER && at>=0 && at+n<=32);memcpy(gpu+at,data,(size_t)n);
}
static void *glMapBufferRange(GLenum t,GLintptr a,GLsizeiptr n,unsigned flags) {
    (void)t;(void)n;(void)flags;return gpu+a;
}
static int glUnmapBuffer(GLenum target) {(void)target;return 1;}
#include "write.h"
int main(void) {
    uint64_t now=0;
    for(int storage=0;storage<2;++storage) {
        h5r_geometry_policy p;h5r_geometry_init(&p,0,0);
        gl_buf g={0};g.name=1;g.size=32;g.dynamic=1;g.persistent=storage;g.v[0].map=gpu;
        h5r_buffer b={&g,bytes};
        for(unsigned i=0;i<800;++i) {
            memset(&gles_geometry_producer,0,sizeof gles_geometry_producer);
            bytes[0]=(uint8_t)i;gl_buffer_write(NULL,&b,0,1,bytes,H5R_WRITE_DISCARD);
            assert(!gles_geometry_producer.invalid && gpu[0]==bytes[0]);
            now+=16666667;
            if (!h5r_geometry_begin(&p,now,300)) continue;
            h5r_geometry_frame f=gles_geometry_producer;
            f.generation=p.generation;f.gather=h5r_geometry_gather(&p);
            f.sparse_draws=50;f.dense_draws=250;f.dense_ns=250000;
            f.sparse_indices=50000;f.sparse_spans=2000000;f.workload=300;
            f.sparse_ns=(f.gather?200000:33400000)+50000;f.prepare_ns=4000000;
            f.completed_ns=f.gather?14200000:43400000;
            h5r_geometry_observe(&p,&f,now);
        }
        assert(p.selected && p.decisions==1);
    }
    assert(orphans==800);
    puts("PASS 33 ms driver selects gather with and without EXT_buffer_storage despite an ordinary DISCARD every frame");
    return 0;
}
'''
        compile_probe('gles_geometry_orphans', harness, {'types.h': types,
            'write.h': function(source, 'static void gl_buffer_write('),
            'h5r_geometry.h': (ROOT / 'android/render/h5r_geometry.h').read_text(encoding='utf8'),
        }, extra_flags=('/wd4100',))
        self.assertIn('gles_geometry_producer.invalid = 1', function(source, 'static void *gl_buffer_create('))

    def test_dirty_pages_survive_mode_changes(self):
        from test_d3d_lifecycle import function
        objects = (ROOT / 'android/render/h5r_objects.c').read_text(encoding='utf8')
        draw = (ROOT / 'android/render/h5r_draw.c').read_text(encoding='utf8')
        from h5r_dirty_helpers import BUILTINS
        helpers = BUILTINS + '#define BUFFER_PAGE_SIZE 4096u\n'
        for signature in ('static uint32_t buffer_page_words(', 'static uint64_t buffer_page_mask(',
                          'static void buffer_dirty_pages(', 'static uint32_t buffer_next_page(',
                          'static uint32_t buffer_consume_run(', 'static void buffer_flush_all(',
                          'void h5r_buffer_flush(', 'static void buffer_pages_start(', 'void h5r_buffer_mark('):
            helpers += function(objects, signature) + '\n'
        helpers += function(draw, 'static int stream_range(') + '\n' + function(draw, 'static void flush_streams(')
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#define H5R_LOG(...) ((void)0)
#define GPTR(p) (p)
enum { H5R_WRITE_DISCARD, H5R_WRITE_NOOVERWRITE, H5R_WRITE_PLAIN, H5R_STAMP_PAGE = 4096 };
typedef struct h5r_buffer h5r_buffer;
typedef struct h5r_device h5r_device;
typedef struct { void (*buffer_write)(h5r_device *,h5r_buffer *,uint32_t,uint32_t,const void *,int); } backend;
typedef struct { int count; struct { uint32_t stream, offset; uint8_t type; } el[2]; } h5r_decl;
struct h5r_device {
    const backend *be; unsigned frame;
    uint64_t upload_bytes,upload_pool;
    struct { h5r_decl *decl; h5r_buffer *streams[16],*indices; uint32_t stream_stride[16],stream_offset[16]; } st;
};
struct h5r_buffer {
    h5r_device *dev; uint32_t size,usage,pool,format,dirty_lo,dirty_hi,page_count,dirty_page_count,serial,stamp,*page_stamps;
    int index,span_tracked,discard_pending,overwrite_pending;
    uint8_t *shadow; uint64_t *dirty_pages;
};
typedef struct {
    const void *up_vertices,*up_indices;
    int indexed,range_valid; uint32_t min_index,num_vertices,start,count; int32_t base_vertex;
} h5r_draw;
static uint8_t gpu[3*4096+17],cpu[sizeof gpu];
static unsigned discards,writes,notifications;
static void write_buffer(h5r_device *d,h5r_buffer *b,uint32_t at,uint32_t size,const void *data,int mode) {
    (void)d;assert(b->span_tracked && at+size<=sizeof gpu);
    if (mode==H5R_WRITE_DISCARD) {++discards;memset(gpu,0,sizeof gpu);}
    if (size) {memcpy(gpu+at,data,size);++writes;}
}
static void h5r_pool_uploaded(h5r_buffer *b,uint32_t at,uint32_t size) {
    assert(!memcmp(gpu+at,b->shadow+at,size));++notifications;
}
static const backend h5r_gles_backend={write_buffer};
static int h5r_gles_pool_ranges;
#include "dirty.h"
int main(void) {
    backend be={write_buffer};h5r_device d={0};d.be=&be;
    h5r_buffer b={0};b.dev=&d;b.size=sizeof cpu;b.shadow=cpu;b.span_tracked=1;b.dirty_lo=UINT32_MAX;
    buffer_pages_start(&b);assert(b.page_count==4);
    h5r_decl decl={0};decl.count=1;d.st.decl=&decl;d.st.streams[0]=&b;d.st.stream_stride[0]=4;
    memset(cpu,7,4096);h5r_buffer_mark(&b,0,4096);b.discard_pending=1;
    h5r_draw draw={0};draw.indexed=1;draw.up_vertices=cpu;draw.up_indices=cpu;draw.num_vertices=4;
    flush_streams(&d,&draw);assert(!writes && !discards && b.dirty_page_count==1);
    memset(cpu+8192,9,4096);h5r_buffer_mark(&b,8192,12288);
    flush_streams(&d,&draw);assert(!writes && b.dirty_page_count==2);
    draw.up_vertices=NULL;flush_streams(&d,&draw);
    assert(discards==1 && writes==2 && notifications==2 && !b.dirty_page_count);
    assert(!memcmp(gpu,cpu,sizeof cpu) && b.dirty_lo==UINT32_MAX && !b.dirty_hi);
    /* Gather again, including a partial final page, then return resident. */
    draw.up_vertices=cpu;memset(cpu+12288,11,17);h5r_buffer_mark(&b,12288,sizeof cpu);
    flush_streams(&d,&draw);assert(writes==2 && b.dirty_page_count==1);
    draw.up_vertices=NULL;flush_streams(&d,&draw);
    assert(writes==3 && notifications==3 && !b.dirty_page_count && !memcmp(gpu,cpu,sizeof cpu));
    assert(d.upload_bytes==8192+17 && d.upload_pool==d.upload_bytes);
    /* A known range copies the pages it names, the others stay pending: through a gather, and until a draw without a range. */
    h5r_gles_pool_ranges=1;d.be=&h5r_gles_backend;draw.range_valid=1;draw.min_index=0;draw.num_vertices=4;
    memset(cpu,21,sizeof cpu);h5r_buffer_mark(&b,0,sizeof cpu);
    flush_streams(&d,&draw);assert(writes==4 && b.dirty_page_count==3 && !memcmp(gpu,cpu,4096) && gpu[4096]!=21);
    draw.up_vertices=cpu;flush_streams(&d,&draw);assert(writes==4 && b.dirty_page_count==3);draw.up_vertices=NULL;
    draw.min_index=1023;draw.num_vertices=2;flush_streams(&d,&draw);assert(writes==5 && b.dirty_page_count==2 && !memcmp(gpu,cpu,8192));
    d.be=&be;flush_streams(&d,&draw);                 /* another renderer: everything written, as before */
    assert(writes==6 && !b.dirty_page_count && !memcmp(gpu,cpu,sizeof cpu) && b.dirty_lo==UINT32_MAX);
    free(b.dirty_pages);
    puts("PASS geometry transitions: pending pages, DISCARD, narrow sampled range, partial last page, gather/resident/gather/resident");
    return 0;
}
'''
        compile_probe('gles_geometry_dirty_pages', harness, {'dirty.h': helpers})

    def test_marker_detection(self):
        from test_d3d_lifecycle import function
        source = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        harness = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "h5r_geometry.h"
static const char *directory="userdata";
static const char *void_data_dir(void) {return directory;}
#define F_OK 0
static int resident,gather;
static int access(const char *p,int mode) {
    assert(mode==F_OK);
    if (!strcmp(p,"userdata/gles-pool-resident")) return resident?0:-1;
    assert(!strcmp(p,"userdata/gles-pool-gather"));return gather?0:-1;
}
#include "marker.h"
int main(void) {
    h5r_geometry_policy p;
    for (resident=0;resident<2;++resident) for (gather=0;gather<2;++gather) {
        h5r_geometry_init(&p,gles_pool_marker("gles-pool-resident"),gles_pool_marker("gles-pool-gather"));
        assert(p.override_mode==(resident?0:gather?1:-1));
    }
    directory=NULL;assert(!gles_pool_marker("gles-pool-resident"));
    return 0;
}
'''
        compile_probe('gles_geometry_markers', harness, {
            'marker.h': function(source, 'static int gles_pool_marker('),
            'h5r_geometry.h': (ROOT / 'android/render/h5r_geometry.h').read_text(encoding='utf8'),
        })
