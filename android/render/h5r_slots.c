/* The frame limiter's display slots (h5r_slots.h): the game's thread plans each frame here after the
 * present before it; the backend asks the compositor for the slot and reports the panel's grid and what
 * the frames cost. Without a grid (no compositor timing on this device), at the panel's own rate and
 * with the marker <userdata>/pacing-original, and on HyperOS, the limiter stays the timer of h5r_pace_frame. */
#include "h5r_internal.h"
#include "h5r_slots.h"
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#ifdef H5R_SLOTS_TRACE
#define SLOTS_ALWAYS 1                  /* the developer build follows the timer's frames as well */
#else
#define SLOTS_ALWAYS 0
#endif

int void_perf_hyperos_classification(void);     /* perf_diag.c */

static pthread_mutex_t slots_lock = PTHREAD_MUTEX_INITIALIZER;
static h5s_grid grid;                   /* the backend's last report */
typedef struct { int64_t start, slot, ready, shown; } done_frame;
static done_frame fresh[16];            /* frames the backend saw through to the panel */
static unsigned fresh_count, fresh_taken;
static int settle = -1;                 /* 0: the marker pacing-latency-original, a long compositor latency gives the slots up */
static _Atomic int slots_original = -1; /* the marker, or the live script's "pacing 0" / "pacing 1" */
static h5s_schedule row;                /* the game's thread */
static h5r_frame_slot current;
static float logged_fps;
static int queued;                      /* the limit has slots; a frame without one (after a pause) keeps the queue */

/* Queued images behind a slow GPU: the slots stay (h5s_settle). A slot given up costs an image: the one that has its
 * time already is dropped as late by the compositor when the next one carries Android's automatic time. */
static void slots_settle(h5s_grid *g)
{
    if (settle < 0) {
        char path[1024];
        const char *dir = void_data_dir();
        int n = dir ? snprintf(path, sizeof path, "%s/pacing-latency-original", dir) : -1;
        settle = !(n > 0 && (size_t)n < sizeof path && access(path, F_OK) == 0);
        void_log("[pacing] latency original=%d", !settle);
    }
    if (settle) h5s_settle(g);
}

/* The reason why the slots were given up, now and then. */
static void slots_unknown(const h5s_grid *g, int64_t now)
{
    static unsigned count;
    ++count;
    if (count > 8 && (count & (count - 1))) return;
    void_log("[pacing] no slot, %u times so far: refresh %.2f ms, latency %.2f ms, flip %.1f ms from now", count,
             (double)g->interval / 1e6, (double)g->latency / 1e6, (double)(g->anchor - now) / 1e6);
}

static int original(void)
{
    int value = atomic_load_explicit(&slots_original, memory_order_relaxed);
    if (value >= 0) return value;
    char path[1024];
    const char *dir = void_data_dir();
    int n = dir ? snprintf(path, sizeof path, "%s/pacing-original", dir) : -1;
    value = n > 0 && (size_t)n < sizeof path && access(path, F_OK) == 0;
    atomic_store(&slots_original, value);
    void_log("[pacing] original=%d (%s)", value, value ? "the limiter's timer" : "display slots for a limit below the refresh rate");
    return value;
}

#ifdef H5R_SLOTS_TRACE
static _Atomic int slots_full;
#endif
void h5r_slots_live(int on)
{
#ifdef H5R_SLOTS_TRACE
    atomic_store(&slots_full, on == 2);
#endif
    atomic_store(&slots_original, !on);
    void_log("[pacing] original=%d (live)", !on);
}

void h5r_slots_grid(int64_t anchor, int64_t interval, int64_t latency)
{
    pthread_mutex_lock(&slots_lock);
    grid = (h5s_grid){ anchor, interval, latency };
    pthread_mutex_unlock(&slots_lock);
}

void h5r_slots_done(int64_t start, int64_t slot, int64_t ready, int64_t shown)
{
    pthread_mutex_lock(&slots_lock);
    fresh[fresh_count++ % 16u] = (done_frame){ start, slot, ready, shown };
    pthread_mutex_unlock(&slots_lock);
}

void h5r_slots_reset(void)
{
    pthread_mutex_lock(&slots_lock);
    grid = (h5s_grid){ 0, 0, 0 };
    fresh_taken = fresh_count;
    pthread_mutex_unlock(&slots_lock);
    h5s_reset(&row);
    current = (h5r_frame_slot){ 0, 0, 0, 0 };
}

h5r_frame_slot h5r_slots_current(void) { return current; }
int h5r_slots_queue(void) { return queued; }

static void slots_report(float fps, const h5s_grid *g, unsigned k)
{
    static uint64_t since;
    uint64_t now = void_perf_now_ns();
    if (fps != logged_fps) {
        logged_fps = fps; since = now; row.frames = row.late = row.waits = 0;
        if (k) void_log("[pacing] %.1f fps on a %.2f Hz panel: a slot every %u refreshes",
                        (double)fps, 1e9 / (double)g->interval, k);
    } else if (k && now - since >= 30000000000ull) {
        void_log("[pacing] %.1f s: %u frames, %u waited, %u missed the row; lead %.1f ms, usual cost %.1f ms, %.1f ms to the panel", (double)(now - since) / 1e9,
                 row.frames, row.waits, row.late, (double)row.lead / 1e6, (double)h5s_cost_above(&row, 32) / 1e6,
                 (double)row.need / 1e6);
        since = now; row.frames = row.late = row.waits = 0;
    }
}

/* After a present: 1 when the next frame owns a slot (and its start was waited for), 0: use the timer. */
int h5r_slots_frame(void)
{
    int64_t now = (int64_t)void_perf_now_ns();
    current = (h5r_frame_slot){ 0, 0, 0, SLOTS_ALWAYS };
    /* HyperOS keeps the pacing it was tuned with (-1: the system is not known yet), and so does the flag file
     * that asks for the timer. */
    if (original() || void_perf_hyperos_classification() != 0 || (void_perf_options() & PERF_OPT_PACE_TIMER)) {
        h5s_reset(&row);
        queued = 0;
        return 0;
    }
    float fps = void_port_effective_fps(), panel = void_port_display_rate();
    current.wanted = SLOTS_ALWAYS || (fps > 0.0f && (panel <= 0.0f || fps < panel * 0.75f));
    pthread_mutex_lock(&slots_lock);
    h5s_grid g = grid;
    if (fresh_count - fresh_taken > 16u) fresh_taken = fresh_count - 16u;
    for (; fresh_taken != fresh_count; ++fresh_taken) {
        const done_frame *f = &fresh[fresh_taken % 16u];
        if (g.interval > 0) h5s_done(&row, f->start, f->slot, f->ready, f->shown, g.interval);
    }
    pthread_mutex_unlock(&slots_lock);
    slots_settle(&g);
    const int known = h5s_valid(&g, now);
    if (!known && current.wanted && row.k && g.interval) slots_unknown(&g, now);
    unsigned k = known ? h5s_divisor(fps, g.interval) : 0;
#ifdef H5R_SLOTS_TRACE
    if (!k && known && atomic_load(&slots_full)) k = 1;   /* experiment: "pacing 2", slots at the panel's own rate too */
#endif
    if (known || !current.wanted) queued = k != 0;
    slots_report(k ? fps : 0.0f, &g, k);
    if (!k || !h5s_ready(&row)) { h5s_reset(&row); return 0; }
    h5s_plan plan = h5s_next(&row, &g, k, now);
    if (plan.start > now) {
        int64_t start = plan.start < now + 2 * (int64_t)k * g.interval ? plan.start : now + 2 * (int64_t)k * g.interval;
        struct timespec until = { (time_t)(start / 1000000000), (long)(start % 1000000000) };
        int error;
        void_blocking_begin();
        do { error = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, NULL); } while (error == EINTR);
        void_blocking_end();
        if (error) { h5s_reset(&row); return 0; }
    }
    current = (h5r_frame_slot){ plan.slot, plan.start, g.interval, 1 };
    return 1;
}

/* The timer's frame starts now: its cost is known when a slot row begins later. */
void h5r_slots_timer_started(void) { current.start = (int64_t)void_perf_now_ns(); }

#ifdef H5R_SLOTS_TRACE
/* Developer build: every frame's start, queue, finished image and flip, "pacetrace" writes them out. */
static h5r_slot_trace trace[8192];
static unsigned trace_count;
void h5r_slots_trace(const h5r_slot_trace *t)
{
    pthread_mutex_lock(&slots_lock);
    trace[trace_count++ % 8192u] = *t;
    pthread_mutex_unlock(&slots_lock);
}
void h5r_slots_trace_write(void)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/pacing.csv", void_data_dir());
    FILE *f = fopen(path, "w");
    if (!f) return;
    pthread_mutex_lock(&slots_lock);
    unsigned n = trace_count < 8192u ? trace_count : 8192u;
    for (unsigned i = trace_count - n; i != trace_count; ++i) {
        const h5r_slot_trace *t = &trace[i % 8192u];
        fprintf(f, "%lld %lld %lld %lld %lld %lld\n", (long long)t->start, (long long)t->slot, (long long)t->queued, (long long)t->ready,
                (long long)t->shown, (long long)t->grid);
    }
    trace_count = 0;
    pthread_mutex_unlock(&slots_lock);
    fclose(f);
    void_log("[pacing] trace %u frames", n);
}
#endif
