/* Shared submit helpers. Included before the generated GL macros: callbacks below
 * call the driver directly, and never touch renderer or guest state. */

#include "h5r_geometry.h"
#ifndef H5Q_GEOMETRY_CPU_NS
static uint64_t h5q_geometry_cpu_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}
#else
#define h5q_geometry_cpu_ns H5Q_GEOMETRY_CPU_NS
#endif
/* Generated proxies time CPU work inside the GL call on the context owner.
 * Queue sleeps are not driver allocation work. These costs are only reported: the
 * cadence of completed frames alone decides (h5r_geometry.h). Results are
 * published without replies; no worker reads producer policy or draw packets. */
typedef struct h5q_geometry_slot {
    _Atomic unsigned ready;
    h5r_geometry_frame frame;
    GLsync fence;                 /* context owner only, until ready is published */
    uint64_t serial;
} h5q_geometry_slot;
static h5q_geometry_slot h5q_geometry_slots[8];
static h5r_geometry_frame h5q_geometry_totals; /* context owner only */
static unsigned h5q_geometry_draw_kind, h5q_geometry_draw_span; /* producer only; copied into commands */
static void h5q_geometry_record(unsigned kind, unsigned count, unsigned span, uint64_t ns)
{
    if (kind == 2) {
        h5q_geometry_totals.sparse_ns += ns;
        ++h5q_geometry_totals.sparse_draws;
        h5q_geometry_totals.sparse_indices += count;
        h5q_geometry_totals.sparse_spans += span;
    } else {
        h5q_geometry_totals.dense_ns += ns;
        ++h5q_geometry_totals.dense_draws;
    }
}
typedef struct h5q_geometry_end {
    h5q_geometry_slot *slot;
    h5r_geometry_frame producer;
    uint64_t serial;
    unsigned restart;             /* the frame before this one was not measured */
} h5q_geometry_end;
static unsigned h5q_geometry_pending;
static uint64_t h5q_geometry_last_ns, h5q_geometry_last_serial; /* the newest completed frame; 0: unknown */
static void h5q_geometry_reset_worker(void *unused)
{
    (void)unused;
    memset(&h5q_geometry_totals, 0, sizeof h5q_geometry_totals);
    for (unsigned i = 0; i < 8; ++i) {
        if (h5q_geometry_slots[i].fence) glDeleteSync(h5q_geometry_slots[i].fence);
        h5q_geometry_slots[i].fence = NULL;
        atomic_store_explicit(&h5q_geometry_slots[i].ready, 0, memory_order_release);
    }
    h5q_geometry_pending = 0; h5q_geometry_last_ns = 0;
}
static void h5q_geometry_poll_worker(void)
{
    /* Fences complete in order, even when the eight mailbox slots wrap. Frames found
     * completed by one poll share the time since the previous completion: a late poll
     * then shows neither a free frame nor one that took twice as long. */
    h5q_geometry_slot *done[8];
    unsigned count = 0, failed = 0;
    while (count < 8 && count < h5q_geometry_pending) {
        h5q_geometry_slot *slot = NULL;
        for (unsigned i = 0; i < 8; ++i)
            if (h5q_geometry_slots[i].fence && (!slot || h5q_geometry_slots[i].serial < slot->serial))
                slot = &h5q_geometry_slots[i];
        if (!slot) break;
        GLenum r = glClientWaitSync(slot->fence, 0, 0);
        if (r == GL_TIMEOUT_EXPIRED) break;
        if (r == GL_WAIT_FAILED) { glFinish(); failed = 1; }
        glDeleteSync(slot->fence); slot->fence = NULL;
        done[count++] = slot;
    }
    if (!count) return;
    uint64_t now = h5q_now_ns(), serial = done[count - 1]->serial, each = 0;
    if (!failed && h5q_geometry_last_ns && now > h5q_geometry_last_ns && serial > h5q_geometry_last_serial)
        each = (now - h5q_geometry_last_ns) / (serial - h5q_geometry_last_serial); /* frames without a slot count too */
    h5q_geometry_last_ns = failed ? 0 : now;
    h5q_geometry_last_serial = serial;
    h5q_geometry_pending -= count;
    for (unsigned i = 0; i < count; ++i) {
        done[i]->frame.completed_ns = each;
        if (!each) done[i]->frame.invalid = 1;
        atomic_store_explicit(&done[i]->ready, 1, memory_order_release);
    }
}
static void h5q_geometry_run_end(void *data)
{
    const h5q_geometry_end *p = data;
    if (p->slot) {
        h5r_geometry_frame f = p->producer;
        f.sparse_ns = h5q_geometry_totals.sparse_ns;
        f.dense_ns = h5q_geometry_totals.dense_ns;
        f.sparse_draws = h5q_geometry_totals.sparse_draws;
        f.dense_draws = h5q_geometry_totals.dense_draws;
        f.sparse_indices = h5q_geometry_totals.sparse_indices;
        f.sparse_spans = h5q_geometry_totals.sparse_spans;
        p->slot->frame = f;
        p->slot->serial = p->serial;
        p->slot->fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        if (p->slot->fence) { ++h5q_geometry_pending; glFlush(); }
        else {
            p->slot->frame.invalid = 1;
            atomic_store_explicit(&p->slot->ready, 1, memory_order_release);
        }
    }
    memset(&h5q_geometry_totals, 0, sizeof h5q_geometry_totals);
    if (p->restart) h5q_geometry_last_ns = 0;
    h5q_geometry_poll_worker();
}
enum { H5Q_POOL_TEXTURE, H5Q_POOL_BUFFER, H5Q_POOL_FRAMEBUFFER,
       H5Q_POOL_RENDERBUFFER, H5Q_POOL_SAMPLER, H5Q_POOL_QUERY,
       H5Q_POOL_VAO, H5Q_POOL_COUNT, H5Q_POOL_CAP = 128, H5Q_POOL_BATCH = 64 };
typedef struct h5q_name_pool {
    GLuint names[H5Q_POOL_CAP];
    _Atomic uint64_t head, tail;
    _Atomic int pending;
} h5q_name_pool;
static h5q_name_pool h5q_pools[H5Q_POOL_COUNT];
static void h5q_driver_gen(unsigned kind, GLsizei n, GLuint *names)
{
    switch (kind) {
    case H5Q_POOL_TEXTURE: glGenTextures(n, names); break;
    case H5Q_POOL_BUFFER: glGenBuffers(n, names); break;
    case H5Q_POOL_FRAMEBUFFER: glGenFramebuffers(n, names); break;
    case H5Q_POOL_RENDERBUFFER: glGenRenderbuffers(n, names); break;
    case H5Q_POOL_SAMPLER: glGenSamplers(n, names); break;
    case H5Q_POOL_QUERY: glGenQueries(n, names); break;
    case H5Q_POOL_VAO: glGenVertexArrays(n, names); break;
    }
}
static void h5q_driver_delete(unsigned kind, GLsizei n, const GLuint *names)
{
    switch (kind) {
    case H5Q_POOL_TEXTURE: glDeleteTextures(n, names); break;
    case H5Q_POOL_BUFFER: glDeleteBuffers(n, names); break;
    case H5Q_POOL_FRAMEBUFFER: glDeleteFramebuffers(n, names); break;
    case H5Q_POOL_RENDERBUFFER: glDeleteRenderbuffers(n, names); break;
    case H5Q_POOL_SAMPLER: glDeleteSamplers(n, names); break;
    case H5Q_POOL_QUERY: glDeleteQueries(n, names); break;
    case H5Q_POOL_VAO: glDeleteVertexArrays(n, names); break;
    }
}
static void h5q_run_refill(void *data)
{
    unsigned kind = *(unsigned *)data;
    h5q_name_pool *pool = &h5q_pools[kind];
    uint64_t head = atomic_load_explicit(&pool->head, memory_order_relaxed);
    uint64_t tail = atomic_load_explicit(&pool->tail, memory_order_acquire);
    unsigned count = H5Q_POOL_CAP - (unsigned)(head - tail);
    if (count > H5Q_POOL_BATCH) count = H5Q_POOL_BATCH;
    GLuint names[H5Q_POOL_BATCH] = {0};
    h5q_driver_gen(kind, (GLsizei)count, names);
    /* A failed generation must not publish zero names as successful takes. */
    for (unsigned i = 0; i < count; ++i)
        if (names[i]) pool->names[head++ % H5Q_POOL_CAP] = names[i];
    atomic_store_explicit(&pool->head, head, memory_order_release);
    atomic_store_explicit(&pool->pending, 0, memory_order_release);
}
static void h5q_pool_refill(unsigned kind)
{
    if (atomic_exchange_explicit(&h5q_pools[kind].pending, 1, memory_order_acq_rel)) return;
    unsigned *p = h5q_begin(h5q_run_refill, sizeof *p);
    *p = kind;
    h5q_end(p, 0);
    h5q_publish();
}
static int h5q_pool_take(unsigned kind, GLsizei n, GLuint *names)
{
    if (!h5q_active || n <= 0 || n > H5Q_POOL_CAP) return 0;
    h5q_name_pool *pool = &h5q_pools[kind];
    uint64_t tail = atomic_load_explicit(&pool->tail, memory_order_relaxed);
    uint64_t head = atomic_load_explicit(&pool->head, memory_order_acquire);
    if (head - tail < (unsigned)n) { h5q_pool_refill(kind); return 0; }
    for (GLsizei i = 0; i < n; ++i) names[i] = pool->names[(tail + i) % H5Q_POOL_CAP];
    atomic_store_explicit(&pool->tail, tail + n, memory_order_release);
    if (head - tail - n < H5Q_POOL_BATCH / 2) h5q_pool_refill(kind);
    return 1;
}

/* A separate reference-counted status survives deletion of the game-side
 * object before its validation executes, including FBO cache eviction. */
typedef struct h5q_validation { _Atomic unsigned refs, failed; } h5q_validation;
static h5q_validation *h5q_validation_new(void)
{
    h5q_validation *s = calloc(1, sizeof *s);
    if (s) { atomic_init(&s->refs, 1); atomic_init(&s->failed, 0); }
    return s;
}
static void h5q_validation_release(h5q_validation *s)
{
    if (s && atomic_fetch_sub_explicit(&s->refs, 1, memory_order_acq_rel) == 1) free(s);
}
static int h5q_validation_failed(h5q_validation *s)
{
    return s && atomic_load_explicit(&s->failed, memory_order_acquire);
}
typedef struct h5q_validate_args { h5q_validation *status; int framebuffer; char label[96]; } h5q_validate_args;
static void h5q_run_validate(void *data)
{
    h5q_validate_args *p = data;
    GLenum error = glGetError();
    GLenum fbo = p->framebuffer ? glCheckFramebufferStatus(GL_FRAMEBUFFER) : GL_FRAMEBUFFER_COMPLETE;
    if (error || fbo != GL_FRAMEBUFFER_COMPLETE) {
        atomic_store_explicit(&p->status->failed, 1, memory_order_release);
        LOGGL("deferred validation failed: %s GL error %04X framebuffer %04X", p->label, error, fbo);
    }
    h5q_validation_release(p->status);
}
static void h5q_validate(h5q_validation *status, int framebuffer, const char *label)
{
    atomic_fetch_add_explicit(&status->refs, 1, memory_order_relaxed);
    h5q_validate_args *p = h5q_begin(h5q_run_validate, sizeof *p);
    p->status = status; p->framebuffer = framebuffer;
    snprintf(p->label, sizeof p->label, "%s", label);
    h5q_end(p, 0);
}

/* D3D event queries are readiness tests, not CPU storage reuse barriers. Keep
 * their GLsync on the worker; a generation watermark prevents an old poll from
 * satisfying a query reissued while that poll was still queued. */
typedef struct h5q_event {
    _Atomic unsigned refs, pending;
    _Atomic uint64_t completed, failed, watch_generation, watch_refused_generation;
    uint64_t issued, first_get_generation; /* producer only */
    uint64_t generation;                   /* worker only */
    GLsync sync;
    struct h5q_event *watch_next;
    int watched, watch_active;
    uint64_t issue_ns, fence_ns, timeout_ns, signal_ns, publish_ns, get_ns;
    int timing_reported;
} h5q_event;
static int h5q_event_watch_enabled = 1, h5q_event_verbose;
static int h5q_event_block_enabled;
static int h5q_event_watch_legacy; /* immutable while the worker runs */
static h5q_event *h5q_event_watch_head, *h5q_event_watch_tail;
static unsigned h5q_event_watch_count, h5q_event_watch_active;
static struct {
    uint64_t count, issue_low, issue_high, publication_low, publication_high, get_after, get_before, queue_ns;
    unsigned frames, early_get, failures, capacity;
    unsigned issued, poll_commands, probes, timeouts, watches;
} h5q_event_timing; /* worker only; signal time is bounded by the last timeout and first success */
static h5q_event *h5q_event_new(void)
{
    h5q_event *e = calloc(1, sizeof *e);
    if (e) {
        atomic_init(&e->refs, 1); atomic_init(&e->pending, 0);
        atomic_init(&e->completed, 0);
        atomic_init(&e->failed, 0);
        atomic_init(&e->watch_generation, 0);
        atomic_init(&e->watch_refused_generation, 0);
    }
    return e;
}
static void h5q_event_release(h5q_event *e)
{
    if (atomic_fetch_sub_explicit(&e->refs, 1, memory_order_acq_rel) == 1) free(e);
}
static void h5q_event_unwatch(h5q_event *e)
{
    if (!e->watched) return;
    h5q_event **link = &h5q_event_watch_head, *previous = NULL;
    while (*link && *link != e) { previous = *link; link = &(*link)->watch_next; }
    if (*link) *link = e->watch_next;
    if (h5q_event_watch_tail == e) h5q_event_watch_tail = previous;
    e->watch_next = NULL; e->watched = 0;
    if (e->watch_active) { e->watch_active = 0; --h5q_event_watch_active; }
    atomic_store_explicit(&e->watch_generation, 0, memory_order_release);
    --h5q_event_watch_count;
    h5q_event_release(e);
}
static void h5q_event_record_timing(h5q_event *e)
{
    if (!h5q_event_verbose || e->timing_reported || !e->signal_ns || !e->get_ns) return;
    e->timing_reported = 1;
    ++h5q_event_timing.count;
    h5q_event_timing.issue_low += e->timeout_ns - e->issue_ns;
    h5q_event_timing.issue_high += e->signal_ns - e->issue_ns;
    h5q_event_timing.queue_ns += e->fence_ns - e->issue_ns;
    h5q_event_timing.publication_low += e->publish_ns - e->signal_ns;
    h5q_event_timing.publication_high += e->publish_ns - e->timeout_ns;
    if (e->get_ns >= e->publish_ns) h5q_event_timing.get_after += e->get_ns - e->publish_ns;
    else { ++h5q_event_timing.early_get; h5q_event_timing.get_before += e->publish_ns - e->get_ns; }
}
/* A failed wait is recoverable only if the context actually finishes the work.
 * Discard the wait's ordinary error, but never discard evidence of context loss. */
static int h5q_finish_valid(void)
{
    if (eglGetCurrentContext() == EGL_NO_CONTEXT) return 0;
    GLenum error;
    for (unsigned n = 0; (error = glGetError()) != GL_NO_ERROR; ++n)
        if (error == GL_CONTEXT_LOST || n == 15) return 0;
    glFinish();
    return glGetError() == GL_NO_ERROR && eglGetCurrentContext() != EGL_NO_CONTEXT;
}
static int h5q_event_probe_timeout(h5q_event *e, uint64_t timeout)
{
    if (atomic_load_explicit(&e->failed, memory_order_relaxed) >= e->generation) return -1;
    if (h5q_event_verbose) ++h5q_event_timing.probes;
    uint64_t before = h5q_event_verbose ? h5q_now_ns() : 0;
    GLenum r = e->sync ? glClientWaitSync(e->sync, 0, timeout) : GL_WAIT_FAILED;
    if (r == GL_TIMEOUT_EXPIRED) {
        if (h5q_event_verbose) { e->timeout_ns = before; ++h5q_event_timing.timeouts; }
        return 0;
    }
    if (r == GL_WAIT_FAILED) {
        LOGGL("event fence failed; finishing queued work");
        if (h5q_event_verbose) ++h5q_event_timing.failures;
        if (!h5q_finish_valid()) {
            atomic_store_explicit(&e->failed, e->generation, memory_order_release);
            if (h5q_active && h5q_event_block_enabled) h5q_event_signal();
            return -1;
        }
    }
    if (h5q_event_verbose) {
        e->signal_ns = h5q_now_ns();
        e->publish_ns = h5q_now_ns();
    }
    atomic_store_explicit(&e->completed, e->generation, memory_order_release);
    if (h5q_active && h5q_event_block_enabled) h5q_event_signal();
    h5q_event_record_timing(e);
    return 1;
}

static int h5q_event_probe(h5q_event *e) { return h5q_event_probe_timeout(e, 0); }
static void h5q_event_watch(h5q_event *e, int active)
{
    if (!h5q_event_watch_enabled) return;
    if (!e->watched) {
        if (h5q_event_watch_count == 128) {
            ++h5q_event_timing.capacity;
            atomic_store_explicit(&e->watch_refused_generation, e->generation, memory_order_release);
            if (h5q_event_block_enabled) h5q_event_signal();
            return;
        }
        atomic_fetch_add_explicit(&e->refs, 1, memory_order_relaxed);
        e->watched = 1; e->watch_next = NULL;
        if (h5q_event_watch_tail) h5q_event_watch_tail->watch_next = e;
        else h5q_event_watch_head = e;
        h5q_event_watch_tail = e;
        ++h5q_event_watch_count;
    }
    /* Retain dormant fences for reset/shutdown, without scheduling probes. */
    if (active && !e->watch_active) {
        e->watch_active = 1; ++h5q_event_watch_active;
        atomic_store_explicit(&e->watch_refused_generation, 0, memory_order_release);
        if (!h5q_event_watch_legacy)
            atomic_store_explicit(&e->watch_generation, e->generation, memory_order_release);
        if (h5q_event_verbose) ++h5q_event_timing.watches;
    }
}
static void h5q_event_poll_worker(void)
{
    if (!h5q_event_watch_active) return;
    unsigned count = 8, visits = h5q_event_watch_count;
    while (count && visits--) {
        h5q_event *e = h5q_event_watch_head;
        int ready = 0;
        if (e->watch_active) { --count; ready = h5q_event_probe(e); }
        if (ready) h5q_event_unwatch(e);
        else if (e != h5q_event_watch_tail) {
            h5q_event_watch_head = e->watch_next;
            h5q_event_watch_tail->watch_next = e;
            h5q_event_watch_tail = e; e->watch_next = NULL;
        }
    }
}
/* Published commands win. A command arriving inside the driver wait can
 * incur up to 500 us of requested wait, plus driver/scheduler overhead. While
 * the game itself sleeps for an event it sends no commands: one long wait then
 * (unless geometry frames are being timed, which are looked at in between). */
static int h5q_event_idle_worker(uint64_t done)
{
    if (!h5q_event_block_enabled || !h5q_event_watch_active ||
        done != atomic_load_explicit(&h5q_head, memory_order_acquire) ||
        atomic_load(&h5q_quit)) return 0;
    for (h5q_event *e = h5q_event_watch_head; e; e = e->watch_next) {
        if (!e->watch_active) continue;
        if (h5q_event_probe_timeout(e, h5q_event_idle_timeout(h5q_geometry_pending))) h5q_event_unwatch(e);
        else if (e != h5q_event_watch_tail) {
            h5q_event **link = &h5q_event_watch_head;
            while (*link != e) link = &(*link)->watch_next;
            *link = e->watch_next;
            h5q_event_watch_tail->watch_next = e;
            h5q_event_watch_tail = e; e->watch_next = NULL;
        }
        /* Geometry gets a turn even if this event remains pending. */
        h5q_geometry_poll_worker();
        return 1;
    }
    return 0;
}

typedef struct h5q_event_args {
    h5q_event *event; uint64_t generation; unsigned operation; uint64_t stamp;
} h5q_event_args;
static void h5q_run_event(void *data)
{
    h5q_event_args *p = data;
    h5q_event *e = p->event;
    if (h5q_event_verbose) {
        if (p->operation == 0) ++h5q_event_timing.issued;
        if (p->operation == 1) ++h5q_event_timing.poll_commands;
    }
    if (p->operation == 0 || p->operation == 2) {
        int was_active = e->watch_active;
        h5q_event_unwatch(e);
        /* Reissue/destruction cancels a generation captured by a sleeping guest. */
        if (was_active && h5q_event_block_enabled) h5q_event_signal();
        if (e->sync) glDeleteSync(e->sync);
        e->sync = NULL;
        e->generation = p->generation;
        if (p->operation == 0) {
            e->issue_ns = p->stamp;
            e->timeout_ns = p->stamp; e->signal_ns = e->publish_ns = e->get_ns = 0;
            e->timing_reported = 0;
            e->fence_ns = h5q_event_verbose ? h5q_now_ns() : 0;
            e->sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            glFlush();
        }
    }
    if (e->generation == p->generation) {
        if (p->operation == 3) { e->get_ns = p->stamp; h5q_event_record_timing(e); }
        else if (p->operation != 2 &&
                 atomic_load_explicit(&e->completed, memory_order_relaxed) < e->generation) {
            if (h5q_event_probe(e)) h5q_event_unwatch(e);
            /* An Issue timeout alone does not mean the game needs this fence.
             * Keep autonomous publication for actual GetData misses, without
             * polling every 32 commands or waking at 250 us before demand. */
            else h5q_event_watch(e, h5q_event_watch_legacy || p->operation == 1);
        }
    }
    if (p->operation == 1) atomic_store_explicit(&e->pending, 0, memory_order_release);
    h5q_event_release(e);
}
static void h5q_event_enqueue(h5q_event *e, unsigned operation)
{
    atomic_fetch_add_explicit(&e->refs, 1, memory_order_relaxed);
    h5q_event_args *p = h5q_begin(h5q_run_event, sizeof *p);
    *p = (h5q_event_args){e, e->issued, operation, h5q_event_verbose ? h5q_now_ns() : 0};
    h5q_end(p, 0);
    h5q_publish();
}
static void h5q_event_issue(h5q_event *e)
{
    ++e->issued;
    h5q_event_enqueue(e, 0);
}
static int h5q_event_ready(h5q_event *e)
{
    if (e->issued && atomic_load_explicit(&e->failed, memory_order_acquire) >= e->issued) return -1;
    if (h5q_event_verbose && e->first_get_generation != e->issued) {
        e->first_get_generation = e->issued;
        h5q_event_enqueue(e, 3);
    }
    if (atomic_load_explicit(&e->completed, memory_order_acquire) >= e->issued) return 1;
    /* The worker owns observation until completion, reissue or destruction.
     * Repeated GetData needs only loads, no RMW/command/publication/wake.
     * Compare generations: an older watch cannot suppress a reissued poll. */
    if (!h5q_event_watch_legacy &&
        atomic_load_explicit(&e->watch_generation, memory_order_acquire) == e->issued) return 0;
    if (!atomic_exchange_explicit(&e->pending, 1, memory_order_acq_rel)) h5q_event_enqueue(e, 1);
    return 0;
}
static void h5q_event_destroy(h5q_event *e)
{
    if (!e) return;
    if (h5q_active) h5q_event_enqueue(e, 2);
    h5q_event_release(e);
}
static void h5q_device_reset_worker(void *unused)
{
    (void)unused;
    while (h5q_event_watch_head) {
        h5q_event *e = h5q_event_watch_head;
        atomic_store_explicit(&e->failed, e->generation, memory_order_release);
        if (e->sync) glDeleteSync(e->sync);
        e->sync = NULL;
        h5q_event_unwatch(e);
    }
    if (h5q_event_block_enabled) h5q_event_signal();
    memset(&h5q_event_timing, 0, sizeof h5q_event_timing);
}
static int h5q_background_pending(void)
{
    return h5q_event_watch_active != 0 || h5q_geometry_pending != 0;
}
static void h5q_background_poll(void)
{
    h5q_event_poll_worker();
    h5q_geometry_poll_worker();
}
static void h5q_event_frame_report(void)
{
    if (!h5q_event_verbose || ++h5q_event_timing.frames % 300) return;
    double n = h5q_event_timing.count ? (double)h5q_event_timing.count * 1e6 : 1;
    double before = h5q_event_timing.early_get ? (double)h5q_event_timing.early_get * 1e6 : 1;
    uint64_t late = h5q_event_timing.count - h5q_event_timing.early_get;
    double after = late ? (double)late * 1e6 : 1;
    LOGGL("event latency frames=%u n=%llu issue->signal=[%.3f,%.3f]ms signal->publication=[%.3f,%.3f]ms publication->firstGetData after-mean=%.3fms before-mean=%.3fms queued=%.3fms early=%u failed=%u watch-full=%u issues=%u poll-commands=%u probes=%u timeouts=%u watches=%u (signal observation bounds)",
        h5q_event_timing.frames, (unsigned long long)h5q_event_timing.count,
        h5q_event_timing.issue_low / n, h5q_event_timing.issue_high / n,
        h5q_event_timing.publication_low / n, h5q_event_timing.publication_high / n,
        h5q_event_timing.get_after / after, h5q_event_timing.get_before / before,
        h5q_event_timing.queue_ns / n,
        h5q_event_timing.early_get, h5q_event_timing.failures, h5q_event_timing.capacity,
        h5q_event_timing.issued, h5q_event_timing.poll_commands, h5q_event_timing.probes,
        h5q_event_timing.timeouts, h5q_event_timing.watches);
    unsigned frames = h5q_event_timing.frames;
    memset(&h5q_event_timing, 0, sizeof h5q_event_timing);
    h5q_event_timing.frames = frames;
}

/* Frame fences belong entirely to the worker. Polling reads only an atomic
 * completion watermark; explicit CPU reuse waits still enqueue a FIFO reply. */
static struct { GLsync sync; uint64_t serial; } h5q_frames[8];
static _Atomic uint64_t h5q_completed;
static void h5q_frames_poll_worker(void)
{
    for (unsigned i = 0; i < 8; ++i) {
        if (!h5q_frames[i].sync) continue;
        GLenum r = glClientWaitSync(h5q_frames[i].sync, 0, 0);
        if (r == GL_ALREADY_SIGNALED || r == GL_CONDITION_SATISFIED) {
            uint64_t serial = h5q_frames[i].serial;
            if (serial > atomic_load_explicit(&h5q_completed, memory_order_relaxed))
                atomic_store_explicit(&h5q_completed, serial, memory_order_release);
            glDeleteSync(h5q_frames[i].sync); h5q_frames[i].sync = NULL;
        }
    }
}
typedef struct h5q_frame_args { uint64_t serial; int wait; } h5q_frame_args;
static void h5q_run_frame(void *data)
{
    h5q_frame_args *p = data;
    if (!p->wait) h5q_event_frame_report();
    h5q_background_poll();
    h5q_frames_poll_worker();
    unsigned slot = (unsigned)(p->serial % 8);
    if (h5q_frames[slot].sync) {
        GLenum r;
        do r = glClientWaitSync(h5q_frames[slot].sync, GL_SYNC_FLUSH_COMMANDS_BIT, 100000000ull);
        while (r == GL_TIMEOUT_EXPIRED);
        if (r == GL_WAIT_FAILED) { LOGGL("frame fence wait failed"); glFinish(); }
        uint64_t old = h5q_frames[slot].serial;
        if (old > atomic_load_explicit(&h5q_completed, memory_order_relaxed))
            atomic_store_explicit(&h5q_completed, old, memory_order_release);
        glDeleteSync(h5q_frames[slot].sync);
    }
    h5q_frames[slot].sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    h5q_frames[slot].serial = p->serial;
    if (p->wait || !h5q_frames[slot].sync) {
        /* This conservative wait also covers a not-yet-closed current frame. */
        glFinish();
        atomic_store_explicit(&h5q_completed, p->serial, memory_order_release);
    }
}
static void h5q_frame_close(uint64_t serial, int wait)
{
    h5q_frame_args *p = h5q_begin(h5q_run_frame, sizeof *p);
    *p = (h5q_frame_args){serial, wait};
    h5q_end(p, wait);
}
/* Fences of the chunks of a stream ring that a frame has left and may need again before it ends (h5r_gles.c,
 * ring_left). The worker owns them. */
enum { H5Q_RINGS = 2, H5Q_RING_CHUNKS = 16 };
static GLsync h5q_ring_sync[H5Q_RINGS][H5Q_RING_CHUNKS];
typedef struct h5q_ring_args { uint32_t ring, chunk; } h5q_ring_args;
static void h5q_run_ring_fence(void *data)
{
    const h5q_ring_args *p = data;
    GLsync *sync = &h5q_ring_sync[p->ring][p->chunk];
    if (*sync) glDeleteSync(*sync);
    *sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    glFlush();                              /* the GPU starts now: a frame this long has no swap in sight */
}
static void h5q_run_ring_wait(void *data)
{
    const h5q_ring_args *p = data;
    GLsync sync = h5q_ring_sync[p->ring][p->chunk];
    GLenum r = GL_WAIT_FAILED;
    if (sync) do r = glClientWaitSync(sync, GL_SYNC_FLUSH_COMMANDS_BIT, 100000000ull); while (r == GL_TIMEOUT_EXPIRED);
    if (r == GL_WAIT_FAILED) glFinish();
}
static void h5q_ring_fence(uint32_t ring, uint32_t chunk)
{
    h5q_ring_args *p = h5q_begin(h5q_run_ring_fence, sizeof *p);
    *p = (h5q_ring_args){ring, chunk};
    h5q_end(p, 0);
    h5q_publish();
}
static void h5q_ring_wait(uint32_t ring, uint32_t chunk)
{
    h5q_ring_args *p = h5q_begin(h5q_run_ring_wait, sizeof *p);
    *p = (h5q_ring_args){ring, chunk};
    h5q_end(p, 1);
}
static void h5q_run_async_cleanup(void *unused)
{
    (void)unused;
    while (h5q_event_watch_head) {
        h5q_event *e = h5q_event_watch_head;
        atomic_store_explicit(&e->failed, e->generation, memory_order_release);
        if (e->sync) glDeleteSync(e->sync);
        e->sync = NULL;
        h5q_event_unwatch(e);
    }
    if (h5q_event_block_enabled) h5q_event_signal();
    for (unsigned i = 0; i < 8; ++i) {
        h5q_geometry_slot *slot = &h5q_geometry_slots[i];
        if (slot->fence) glDeleteSync(slot->fence);
        slot->fence = NULL;
    }
    h5q_geometry_pending = 0; h5q_geometry_last_ns = 0;
    for (unsigned k = 0; k < H5Q_POOL_COUNT; ++k) {
        h5q_name_pool *pool = &h5q_pools[k];
        uint64_t tail = atomic_load(&pool->tail), head = atomic_load(&pool->head);
        while (tail < head) h5q_driver_delete(k, 1, &pool->names[tail++ % H5Q_POOL_CAP]);
        atomic_store(&pool->head, 0); atomic_store(&pool->tail, 0); atomic_store(&pool->pending, 0);
    }
    for (unsigned i = 0; i < 8; ++i) {
        if (h5q_frames[i].sync) glDeleteSync(h5q_frames[i].sync);
        h5q_frames[i].sync = NULL;
    }
    for (unsigned i = 0; i < H5Q_RINGS * H5Q_RING_CHUNKS; ++i) {
        GLsync *sync = &h5q_ring_sync[i / H5Q_RING_CHUNKS][i % H5Q_RING_CHUNKS];
        if (*sync) glDeleteSync(*sync);
        *sync = NULL;
    }
    atomic_store(&h5q_completed, 0);
}
static void h5q_async_cleanup(void)
{
    if (!h5q_active) return;
    void *p = h5q_begin(h5q_run_async_cleanup, 0);
    h5q_end(p, 0);
}
