/* Backend-neutral choice between two ways to feed pooled indexed draws: "resident"
 * (the driver reads the mapped buffer) and "gather" (the CPU copies the used
 * vertices). All times are nanoseconds. The backend measures on its context owner
 * and supplies immutable frame totals. No driver identities, clocks, allocation,
 * logging or threading in this core.
 *
 * One question decides: in which mode does the device complete frames faster? Short
 * blocks of both modes alternate, neighbours form a pair, and every pair is one vote.
 * Whatever slows both modes down (a scene, the clock, heat) reaches both blocks of a
 * pair or spoils one vote, so noise is never estimated and never vetoes a result.
 * The CPU cost of the sparse calls is only reported: on Mali-T830 the driver's work
 * lands in other calls, threads and the GPU (2026-12-22: 0.8 ms and 27 ms measured in
 * the same battle view, 60 ms of frame time lost).
 *
 * At a frame rate limit both modes are equally fast, whatever they cost. Then the CPU
 * time of the whole process, all threads and the driver's included, gives the vote
 * (`cpu_votes`): less of it is a cooler phone and a clock that holds. */
#ifndef H5R_GEOMETRY_H
#define H5R_GEOMETRY_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum {
    H5R_GEOMETRY_DRAIN = 3,   /* frames after a mode change that still carry the other mode's work */
    H5R_GEOMETRY_FRAMES = 4,  /* a block is at least this many frames and H5R_GEOMETRY_BLOCK long */
    H5R_GEOMETRY_MARGIN = 20, /* percent of frame time that counts as a difference in a pair */
    H5R_GEOMETRY_TIE = 6,     /* percent of frame time within which two modes count as equally fast */
    H5R_GEOMETRY_CPU = 5,     /* percent of the process's CPU time that decides between them */
    H5R_GEOMETRY_CHANGE = 50, /* percent of the counted work that makes another scene */
    H5R_GEOMETRY_LONGER = 100, /* percent of frame time, upwards, that does it too */
    H5R_GEOMETRY_LEAD = 4,    /* votes the other mode must be ahead to be chosen */
    H5R_GEOMETRY_PAIRS = 12,  /* a trial ends undecided after this many pairs */
    H5R_GEOMETRY_INVALID = 48, /* ... or after this many unusable frames */
    H5R_GEOMETRY_HOLD = 8     /* frames with sparse draws after a loading picture that are still gathered */
};
#define H5R_GEOMETRY_SECOND UINT64_C(1000000000)
#define H5R_GEOMETRY_BLOCK (3 * H5R_GEOMETRY_SECOND / 10)

typedef struct h5r_geometry_frame {
    uint64_t sparse_ns, dense_ns, prepare_ns, sparse_indices;
    uint64_t completed_ns; /* time between the completion of the previous frame and of this one */
    uint64_t sample_ns; /* diagnostic-only resident scan CPU, excluded from the frame time */
    uint64_t sparse_spans; /* sum of original spans */
    uint64_t process_ns; /* CPU time of all threads from this frame's start to the next one's; 0 unknown */
    uint32_t sparse_draws, dense_draws, workload;
    unsigned generation, gather, invalid;
} h5r_geometry_frame;

typedef struct h5r_geometry_total {
    int64_t time_ns, worst_ns; /* without the diagnostic scans; its longest frame */
    uint64_t cpu_ns, draws, indices, workload, process_ns;
    uint32_t frames;
} h5r_geometry_total;

typedef struct h5r_geometry_policy {
    int selected, override_mode, phase; /* phase: 0 idle, 1 a resident block, 2 a gather block */
    unsigned generation, gap, backoff, decisions, reason;
    unsigned drain, invalid, block, pairs, won, lost, skipped, cheaper;
    int cpu_votes; /* the backend measures process_ns and wants it to decide between equally fast modes */
    int quick;     /* a hitch does not end a trial, a double difference shortens it, a new scene restarts the waits */
    uint64_t spent_ns, longest_ns; /* since the mode changed, with the drain; its longest frame */
    int lead;
    uint32_t workload, seen, change_frames;
    uint64_t change_ns, next_ns, last_ns, start_ns;
    uint64_t at_ns, base_ns; /* the last frame's start; a frame of the chosen mode in the last trial, 0 = unknown */
    h5r_geometry_total now, before, mode[2]; /* this block, the pair's first block, the trial by mode */
    unsigned loading, held; /* the loading picture seen last; > 0: everything is gathered and no trial runs */
    uint64_t held_ns; /* the first frame that counted towards the end of the hold */
    int verdicts;     /* the backend tells on_map: a menu's verdict does not count for a map */
    int on_map;       /* this frame shows the adventure map */
    int map_trial;    /* every frame of the running trial did */
    int map;          /* the last clear verdict of such a trial: 0 none yet, 1 resident, 2 gather */
} h5r_geometry_policy;

static inline int h5r_geometry_sparse(uint32_t span, uint32_t count)
{
    return span > 2ull * count + 64u;
}

/* a is at least `percent` larger than b */
static inline int h5r_geometry_above(uint64_t a, uint64_t b, unsigned percent)
{
    return a * 100 >= b * (100 + percent) && a > b;
}

/* Resident marker wins if both developer markers are present. */
static inline void h5r_geometry_init(h5r_geometry_policy *p, int resident_marker, int gather_marker)
{
    memset(p, 0, sizeof *p);
    p->override_mode = resident_marker ? 0 : gather_marker ? 1 : -1;
    p->selected = p->override_mode == 1;
    p->gap = 32; /* Let startup resource creation settle before measuring. */
}

static inline uint64_t h5r_geometry_mean(const h5r_geometry_total *t)
{
    int64_t time = t->time_ns - t->worst_ns;
    return t->frames > 1 && time > 0 ? (uint64_t)time / (t->frames - 1) : 0;
}

/* Which mode block n of a trial runs, 1 = the one not selected: the Thue-Morse order
 * A B B A B A A B ... A steady trend cancels out within two pairs, and equal
 * neighbours save a drain. A clock that swings by half in step with the blocks can
 * still fake a win (about one case in eight); the harm is one wrong mode of similar speed. */
static inline int h5r_geometry_order(unsigned n)
{
    n ^= n >> 4; n ^= n >> 2; n ^= n >> 1;
    return (int)(n & 1);
}

static inline void h5r_geometry_block(h5r_geometry_policy *p)
{
    int phase = 1 + (p->selected ^ h5r_geometry_order(p->block));
    memset(&p->now, 0, sizeof p->now);
    if (phase == p->phase) return;
    p->phase = phase;
    ++p->generation;
    p->drain = H5R_GEOMETRY_DRAIN;
    p->spent_ns = p->longest_ns = 0;
}

/* 8, 16 ... 256 s between trials. Gathering starts at 64 s: its trials show the slow
 * mode, and it is chosen only on clear evidence. */
static inline unsigned h5r_geometry_floor(const h5r_geometry_policy *p) { return p->selected ? 3 : 0; }
static inline uint64_t h5r_geometry_wait(unsigned backoff) { return (8 * H5R_GEOMETRY_SECOND) << backoff; }

static inline int h5r_geometry_changed(const h5r_geometry_policy *p, uint32_t workload)
{
    return p->workload ? h5r_geometry_above(workload, p->workload, H5R_GEOMETRY_CHANGE) || h5r_geometry_above(p->workload, workload, H5R_GEOMETRY_CHANGE) : workload >= 64;
}

static inline void h5r_geometry_finish(h5r_geometry_policy *p, uint64_t now, unsigned reason)
{
    uint64_t base = h5r_geometry_mean(&p->mode[p->selected]);
    if (reason == 1) { p->selected ^= 1; p->backoff = h5r_geometry_floor(p); base = h5r_geometry_mean(&p->mode[p->selected]); }
    else if (p->quick && p->backoff > h5r_geometry_floor(p) && /* the first trial of a new scene */
             (h5r_geometry_changed(p, p->seen) || (p->base_ns && h5r_geometry_above(base, p->base_ns, H5R_GEOMETRY_LONGER)))) p->backoff = h5r_geometry_floor(p);
    if (p->map_trial && p->on_map && (reason == 1 || reason == 4)) p->map = 1 + p->selected;
    p->map_trial = 0;
    p->base_ns = p->quick ? base : 0;
    p->reason = reason;
    p->phase = 0;
    ++p->generation;
    ++p->decisions;
    p->workload = p->seen;
    p->change_frames = 0;
    p->last_ns = now;
    p->next_ns = now + h5r_geometry_wait(p->backoff);
    if ((reason == 0 || reason == 4) && p->backoff < 5) ++p->backoff;
}

/* Called once per frame. A changed scene (its counted work, or frames much longer than in
 * the last trial, for eight frames and two seconds) restarts the waiting times, counted
 * from the last trial. */
static inline int h5r_geometry_begin(h5r_geometry_policy *p, uint64_t now, uint32_t workload)
{
    if (p->override_mode >= 0 || p->held) return 0;
    if (!p->on_map) p->map_trial = 0;
    p->seen = workload;
    uint64_t took = p->at_ns && now > p->at_ns ? now - p->at_ns : 0;
    p->at_ns = now;
    if (p->phase) return 1;
    int slower = p->base_ns && h5r_geometry_above(took, p->base_ns, H5R_GEOMETRY_LONGER);
    if (slower || h5r_geometry_changed(p, workload)) {
        if (!p->change_frames++) p->change_ns = now;
    } else p->change_frames = 0;
    if (p->change_frames >= 8 && now - p->change_ns >= 2 * H5R_GEOMETRY_SECOND) {
        p->workload = workload;
        p->change_frames = 0;
        p->base_ns = 0; /* until the next trial */
        p->backoff = h5r_geometry_floor(p);
        uint64_t next = p->last_ns + h5r_geometry_wait(p->backoff);
        if (next < p->next_ns) p->next_ns = next;
    }
    if (p->gap) { --p->gap; return 0; }
    if (now < p->next_ns) return 0;
    p->invalid = p->block = p->pairs = p->won = p->lost = p->skipped = p->cheaper = 0;
    p->lead = 0;
    p->start_ns = now;
    p->map_trial = p->verdicts && p->on_map;
    memset(p->mode, 0, sizeof p->mode);
    h5r_geometry_block(p);
    return 1;
}

static inline int h5r_geometry_gather(const h5r_geometry_policy *p)
{
    return p->override_mode >= 0 ? p->override_mode : p->held ? 1 : p->phase ? p->phase == 2 : p->selected;
}

/* The first frame of a map has far more sparse draws than the later ones, with spans over the whole pool. On
 * Mali-T830 the driver took and freed memory for it for 47-77 s in resident, 7-8 s gathered (2026-12-24).
 * So a new loading picture (`loading`, a count) holds the gather mode and drops a running trial. Only frames that
 * had sparse draws use the hold up, eight of them and a second: a page that waits for a key after the loading has
 * none, however long it stays. A loading picture or a cutscene (`between`) before the map starts the count again;
 * it is announced up to half a second late, hence the second. Then a new scene begins.
 * What a menu's trial said does not hold for the map that follows: on Mali-T830 the menu found resident as good, 215 to
 * 259 ms, and the map needed 150 to 70 ms a frame. With `verdicts` a map goes on in the gather mode if the last trial on a
 * map found it, and the next trial comes after the usual wait. Nothing changes without such a verdict, in a battle, and after
 * the verdict resident: it was found behind a load that drew every view, and behind the short warm-up of the next one the
 * same map needed 128 to 45 ms a frame, so the trial has to come at once.
 * Called once per presented frame, before h5r_geometry_begin. Returns 1 when the hold ends. */
static inline int h5r_geometry_hold(h5r_geometry_policy *p, uint64_t now, unsigned loading, int between, uint32_t sparse)
{
    if (p->override_mode >= 0) return 0;
    if (loading != p->loading) {
        p->loading = loading;
        p->held = H5R_GEOMETRY_HOLD;
        if (p->phase) { p->phase = 0; ++p->generation; }
        return 0;
    }
    if (!p->held) return 0;
    if (between) { p->held = H5R_GEOMETRY_HOLD; return 0; }
    if (!sparse) return 0;
    if (p->held == H5R_GEOMETRY_HOLD) p->held_ns = now;
    if (p->held > 1) { --p->held; return 0; }
    if (now - p->held_ns < H5R_GEOMETRY_SECOND) return 0;
    p->held = 0;
    p->workload = p->change_frames = 0;
    p->at_ns = p->base_ns = 0;
    p->backoff = h5r_geometry_floor(p);
    if (p->verdicts && p->on_map && p->map == 2) {
        p->selected = 1;
        p->backoff = h5r_geometry_floor(p);
        p->last_ns = now;
        p->next_ns = now + h5r_geometry_wait(p->backoff);
        return 1;
    }
    uint64_t next = p->last_ns + h5r_geometry_wait(p->backoff);
    if (next < p->next_ns) p->next_ns = next;
    return 1;
}

/* One vote. Returns 1 when the trial is over. */
static inline int h5r_geometry_vote(h5r_geometry_policy *p, int vote, uint64_t now)
{
    ++p->pairs;
    p->lead += vote;
    if (p->lead >= H5R_GEOMETRY_LEAD) h5r_geometry_finish(p, now, 1);
    else if (p->lead <= -2) h5r_geometry_finish(p, now, 4);
    else if (p->pairs >= H5R_GEOMETRY_PAIRS) h5r_geometry_finish(p, now, 3);
    else return 0;
    return 1;
}

/* A mode that needs less than half the other's time wins two votes: two pairs decide. */
static inline int h5r_geometry_win(h5r_geometry_policy *p, uint64_t slow, uint64_t fast)
{
    ++p->won;
    return p->quick && h5r_geometry_above(slow, fast, 100) ? 2 : 1;
}

static inline int h5r_geometry_compare(h5r_geometry_policy *p)
{
    int second = h5r_geometry_order(p->block);
    const h5r_geometry_total *other = second ? &p->now : &p->before, *mine = second ? &p->before : &p->now;
    uint64_t theirs = h5r_geometry_mean(other), ours = h5r_geometry_mean(mine);
    uint64_t a = other->workload / other->frames, b = mine->workload / mine->frames;
    if (h5r_geometry_above(a, b, 25) || h5r_geometry_above(b, a, 25)) { ++p->skipped; return 0; } /* another scene */
    if (p->cpu_votes && other->process_ns && mine->process_ns) {
        uint64_t theirs_cpu = other->process_ns / other->frames, ours_cpu = mine->process_ns / mine->frames;
        if (h5r_geometry_above(ours, theirs, p->selected ? H5R_GEOMETRY_TIE : H5R_GEOMETRY_MARGIN)) return h5r_geometry_win(p, ours, theirs);
        if (h5r_geometry_above(theirs, ours, H5R_GEOMETRY_MARGIN)) { ++p->lost; return -2; }
        if (!h5r_geometry_above(theirs, ours, H5R_GEOMETRY_TIE) && h5r_geometry_above(ours_cpu, theirs_cpu, H5R_GEOMETRY_CPU)) { ++p->cheaper; return 1; }
        return -1;
    }
    /* Gathering must be clearly faster to be chosen; resident only has to be as fast to return. */
    if (h5r_geometry_above(ours, theirs, p->selected ? 0 : H5R_GEOMETRY_MARGIN)) return h5r_geometry_win(p, ours, theirs);
    if (h5r_geometry_above(theirs, ours, H5R_GEOMETRY_MARGIN)) { ++p->lost; return -2; }
    return -1;
}

/* Frames of an older mode, of the drain after a change, with shader compilation,
 * storage recreation or a failed fence do not count. */
static inline void h5r_geometry_observe(h5r_geometry_policy *p, const h5r_geometry_frame *f, uint64_t now)
{
    if (!p->phase || f->generation != p->generation || f->gather != (unsigned)(p->phase == 2)) return;
    if (f->invalid && ++p->invalid > H5R_GEOMETRY_INVALID) { h5r_geometry_finish(p, now, 2); return; }
    p->spent_ns += f->completed_ns;
    if (f->completed_ns > p->longest_ns) p->longest_ns = f->completed_ns;
    if (p->block == 1) {
        /* The first block of the other mode ends as soon as it cannot win any more:
         * at 2 FPS a full one would stop the game for seconds. */
        uint64_t mean = h5r_geometry_mean(&p->before), full = mean * H5R_GEOMETRY_FRAMES;
        if (full < H5R_GEOMETRY_BLOCK) full = H5R_GEOMETRY_BLOCK;
        /* A single long frame (a battle that opens, a file) says nothing about the mode. */
        uint64_t spent = p->spent_ns - (p->quick ? p->longest_ns : 0);
        if (h5r_geometry_above(spent, mean * H5R_GEOMETRY_DRAIN + full, H5R_GEOMETRY_MARGIN)) {
            ++p->lost;
            h5r_geometry_vote(p, -2, now);
            return;
        }
    }
    if (p->drain) { --p->drain; return; }
    if (f->invalid) return;
    h5r_geometry_total *to[] = {&p->now, &p->mode[f->gather]};
    int64_t time = (int64_t)f->completed_ns - (int64_t)f->sample_ns;
    for (int i = 0; i < 2; ++i) {
        to[i]->time_ns += time;
        if (time > to[i]->worst_ns) to[i]->worst_ns = time;
        to[i]->cpu_ns += f->sparse_ns + (f->gather ? f->prepare_ns : 0);
        to[i]->draws += f->sparse_draws;
        to[i]->indices += f->sparse_indices;
        to[i]->workload += f->workload;
        to[i]->process_ns += f->process_ns;
        ++to[i]->frames;
    }
    if (p->now.frames < H5R_GEOMETRY_FRAMES || p->now.time_ns < (int64_t)H5R_GEOMETRY_BLOCK) return;
    if (!p->block && !p->now.draws) { h5r_geometry_finish(p, now, 0); return; } /* nothing to gather */
    if (p->block & 1) { if (h5r_geometry_vote(p, h5r_geometry_compare(p), now)) return; }
    else p->before = p->now;
    ++p->block;
    h5r_geometry_block(p);
}

static inline const char *h5r_geometry_reason(const h5r_geometry_policy *p)
{
    static const char *const reasons[] = {"nothing to gather", "faster or cheaper in the trial", "too many unusable frames",
        "undecided", "the other mode is not faster"};
    return p->override_mode >= 0 ? "marker override; unmeasured" : reasons[p->reason];
}

/* The numbers of the last trial, for one log line; R/G = resident/gather, means of its frames. */
static inline void h5r_geometry_text(const h5r_geometry_policy *p, char *to, size_t size)
{
    const h5r_geometry_total *r = &p->mode[0], *g = &p->mode[1];
    double rn = r->frames ? r->frames * 1e6 : 1, gn = g->frames ? g->frames * 1e6 : 1;
    snprintf(to, size, ", frame R/G %.2f/%.2f ms, process CPU %.2f/%.2f ms, sparse CPU %.3f/%.3f ms, %.0f draws, %u/%u frames, pairs %u: won %u cheaper %u lost %u other scene %u, %.1f s, next in %.0f s",
        r->time_ns / rn, g->time_ns / gn, r->process_ns / rn, g->process_ns / gn, r->cpu_ns / rn, g->cpu_ns / gn, r->frames ? (double)r->draws / r->frames : 0.,
        r->frames, g->frames, p->pairs, p->won, p->cheaper, p->lost, p->skipped, (p->last_ns - p->start_ns) / 1e9, (p->next_ns - p->last_ns) / 1e9);
}
#endif
