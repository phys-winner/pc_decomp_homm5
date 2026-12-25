#pragma once
/* Display slots: even frames under a limit below the refresh rate (30 or 20 on a 60 Hz panel, 60 on
 * 120 Hz). A timer alone starts the frames evenly, but each one is shown at the first refresh after
 * its own work ended, so frames that take 25 and 40 ms by turns are held for two, four, two refreshes
 * although the average is exact. Here every frame owns a slot, a refresh the limit's step after the
 * slot before. It starts `lead` before that slot, enough for nearly all recent frames, and the
 * compositor keeps the finished image until the slot comes: one frame in reserve at most.
 * A frame that still misses its slot is shown at the next refresh and starts a new row there.
 * Arithmetic only: no clock, no EGL, no guest memory (tests/test_frame_slots.py). */
#include <stdint.h>
#include <string.h>

#define H5S_MS 1000000ll
#define H5S_LONGEST (250 * H5S_MS)      /* a loading pause says nothing about the next frames */
enum { H5S_COSTS = 64, H5S_KNOWN = 12, H5S_SUSPECT = 256 };

/* anchor: a moment at which the panel changes the image; latency: what the compositor says it needs before it */
typedef struct { int64_t anchor, interval, latency; } h5s_grid;

typedef struct {
    int64_t slot, lead, interval;       /* the last frame's slot; frame start to slot; refresh interval */
    unsigned k;                         /* refreshes per frame, 0: no row yet */
    int64_t costs[H5S_COSTS];           /* frame start to the finished image */
    int64_t need, too_short, last_shown; /* finished image to its refresh: what is enough, what was not */
    int64_t suspect, enough[2];         /* a refresh missed once; the shortest that did, in this window and the last */
    unsigned suspect_left, window, cost_count, frames, late, waits;
    int need_known;
} h5s_schedule;

typedef struct { int64_t slot, start; } h5s_plan;

static inline int h5s_valid(const h5s_grid *g, int64_t now)
{
    return g->interval >= 4 * H5S_MS && g->interval <= 60 * H5S_MS && g->latency >= 0 && g->latency <= 4 * g->interval &&
        g->anchor > now - 2000 * H5S_MS && g->anchor < now + 200 * H5S_MS;
}

/* The compositor's latency reaches from its work on an image to the flip, so it grows by whole refreshes while the
 * GPU still draws the images it holds. Those say nothing about the panel: without them the moment of the flip has
 * the same phase and the grid stays usable. Returns the refreshes taken off. */
static inline unsigned h5s_settle(h5s_grid *g)
{
    if (g->interval < 4 * H5S_MS || g->latency <= 4 * g->interval || g->latency > 1000 * H5S_MS) return 0;
    const int64_t n = (g->latency - 4 * g->interval + g->interval - 1) / g->interval;
    g->latency -= n * g->interval;
    g->anchor -= n * g->interval;
    return (unsigned)n;
}

/* Refreshes per frame for a limit; 0 when the limit is the refresh itself or no whole part of it. */
static inline unsigned h5s_divisor(float fps, int64_t interval)
{
    if (!(fps > 0.0f) || interval <= 0) return 0;
    double ratio = 1e9 / ((double)fps * (double)interval);
    unsigned k = ratio < 1000.0 ? (unsigned)(ratio + 0.5) : 0;
    double off = ratio - (double)k;
    return k >= 2 && off <= 0.05 * k && off >= -0.05 * k ? k : 0;
}

/* First refresh at or after t, and the refresh nearest to t. */
static inline int64_t h5s_after(const h5s_grid *g, int64_t t)
{
    int64_t n = (t - g->anchor) / g->interval;
    int64_t at = g->anchor + n * g->interval;
    return at < t ? at + g->interval : at - g->interval >= t ? at - g->interval : at;
}
static inline int64_t h5s_near(const h5s_grid *g, int64_t t) { return h5s_after(g, t - g->interval / 2); }

static inline void h5s_cost(h5s_schedule *s, int64_t ns)
{
    if (ns > 0 && ns <= H5S_LONGEST) s->costs[s->cost_count++ % H5S_COSTS] = ns;
}

/* A frame of a while ago: when its image was finished and when the panel showed it (0: unknown). The compositor's
 * own figure can be a whole refresh too long, and every such millisecond would be delay of the touch. So the
 * need is measured: any frame shows that its time was enough, a frame shown at its first chance shows that one
 * refresh less was too short. A busy system also misses refreshes by itself, so this counts only the second time in a
 * few hundred frames, and never against a recent frame that was in time with less. Between the two the need goes down a little every frame; a step too far costs a miss or two. */
static inline void h5s_done(h5s_schedule *s, int64_t start, int64_t slot, int64_t ready, int64_t shown, int64_t interval)
{
    if (start) h5s_cost(s, ready - start);
    if (shown <= ready) return;
    const int64_t took = shown - ready, before = s->last_shown;
    s->last_shown = shown;
    s->need -= s->need > s->too_short + H5S_MS ? (s->need - s->too_short - H5S_MS) / 128 : 0;
    s->too_short -= 2000 + (s->too_short > 0 ? s->too_short / 2048 : 0);
    if (s->suspect_left) --s->suspect_left;
    if (!s->need_known || took < s->need) { s->need = took; s->need_known = 1; }
    if (s->window++ % (H5S_SUSPECT / 2) == 0) { s->enough[1] = s->enough[0]; s->enough[0] = took; }
    if (took < s->enough[0]) s->enough[0] = took;
    /* the refresh before was free of our own images, and nothing told the compositor to wait */
    if ((!slot || shown > slot + interval / 2) && shown - before > interval + interval / 2 && took - interval > s->too_short) {
        const int64_t missed = took - interval;
        if (missed >= s->enough[0] || (s->enough[1] && missed >= s->enough[1])) return;
        if (s->suspect_left) {
            s->too_short = missed < s->suspect ? missed : s->suspect;
            if (s->need < s->too_short + H5S_MS) s->need = s->too_short + H5S_MS;
        }
        s->suspect = missed;
        s->suspect_left = H5S_SUSPECT;
    }
}

/* The cost that `above` of 64 recent frames exceed. */
static inline int64_t h5s_cost_above(const h5s_schedule *s, unsigned above)
{
    int64_t sorted[H5S_COSTS];
    unsigned n = s->cost_count < H5S_COSTS ? s->cost_count : H5S_COSTS;
    for (unsigned i = 0; i < n; ++i) {
        unsigned at = i;
        for (; at && sorted[at - 1] < s->costs[i]; --at) sorted[at] = sorted[at - 1];
        sorted[at] = s->costs[i];
    }
    return sorted[above * n / H5S_COSTS];
}

static inline void h5s_reset(h5s_schedule *s) { s->k = 0; }

/* A row needs to know what frames cost; until then, and where no frame can be followed, the timer paces. */
static inline int h5s_ready(const h5s_schedule *s) { return s->cost_count >= H5S_KNOWN; }

static inline h5s_plan h5s_next(h5s_schedule *s, const h5s_grid *g, unsigned k, int64_t now)
{
    const int64_t step = (int64_t)k * g->interval;
    const int64_t usual = h5s_cost_above(s, 32);
    int64_t most = h5s_cost_above(s, 1) + 2 * H5S_MS;
    if (most > usual + step) most = usual + step;       /* no more than one frame in reserve */
    const int64_t need = s->need_known ? s->need : g->latency, want = most + need;
    int64_t last = s->k ? h5s_near(g, s->slot) : 0, moved = last - s->slot, change = g->interval - s->interval;
    int late = 0;
    ++s->frames;
    if (s->k != k || moved > g->interval / 4 || moved < -g->interval / 4 || change > g->interval / 64 || change < -g->interval / 64) {
        /* The first frame, a new limit, another refresh rate or a re-phased panel. */
        s->lead = want;
        s->slot = h5s_after(g, now + want);
    } else {
        /* A longer lead must come soon, a shorter one may take seconds: both without a visible jump. */
        int64_t most_up = step / 64, by = want - s->lead;
        s->lead += by > most_up ? most_up : by > 0 ? by : by / 64;
        s->slot = last + step;
        if (s->slot < now + usual + need) { s->slot = h5s_after(g, now + usual + need); ++s->late; late = 1; }
    }
    s->k = k;
    s->interval = g->interval;
    h5s_plan p = { s->slot, late ? now : s->slot - s->lead };     /* a late frame has no time to wait */
    if (p.start > now) ++s->waits; else p.start = now;
    return p;
}
