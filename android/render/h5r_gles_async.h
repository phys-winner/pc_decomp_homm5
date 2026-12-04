/* ToE submit helpers. Included before the generated GL macros: callbacks below
 * call the driver directly, and never touch renderer or guest state. */
#ifndef HOMM5_LEGACY_UI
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
    _Atomic uint64_t completed;
    uint64_t issued;                 /* producer only */
    uint64_t generation;             /* worker only */
    GLsync sync;                     /* worker only */
} h5q_event;
static h5q_event *h5q_event_new(void)
{
    h5q_event *e = calloc(1, sizeof *e);
    if (e) {
        atomic_init(&e->refs, 1); atomic_init(&e->pending, 0);
        atomic_init(&e->completed, 0);
    }
    return e;
}
static void h5q_event_release(h5q_event *e)
{
    if (atomic_fetch_sub_explicit(&e->refs, 1, memory_order_acq_rel) == 1) free(e);
}
typedef struct h5q_event_args { h5q_event *event; uint64_t generation; unsigned operation; } h5q_event_args;
static void h5q_run_event(void *data)
{
    h5q_event_args *p = data;
    h5q_event *e = p->event;
    if (p->operation != 1) {
        if (e->sync) glDeleteSync(e->sync);
        e->sync = NULL;
        e->generation = p->generation;
        if (p->operation == 0) {
            e->sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            glFlush();
        }
    }
    if (p->operation != 2 && e->generation == p->generation) {
        GLenum r = e->sync ? glClientWaitSync(e->sync, 0, 0) : GL_WAIT_FAILED;
        if (r == GL_WAIT_FAILED) {
            LOGGL("event fence failed; finishing queued work");
            glFinish();
        }
        if (r != GL_TIMEOUT_EXPIRED)
            atomic_store_explicit(&e->completed, p->generation, memory_order_release);
    }
    if (p->operation == 1) atomic_store_explicit(&e->pending, 0, memory_order_release);
    h5q_event_release(e);
}
static void h5q_event_enqueue(h5q_event *e, unsigned operation)
{
    atomic_fetch_add_explicit(&e->refs, 1, memory_order_relaxed);
    h5q_event_args *p = h5q_begin(h5q_run_event, sizeof *p);
    *p = (h5q_event_args){e, e->issued, operation};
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
    if (atomic_load_explicit(&e->completed, memory_order_acquire) >= e->issued) return 1;
    if (!atomic_exchange_explicit(&e->pending, 1, memory_order_acq_rel)) h5q_event_enqueue(e, 1);
    return 0;
}
static void h5q_event_destroy(h5q_event *e)
{
    if (!e) return;
    /* A device teardown may already have drained and destroyed the context. */
    if (h5q_active) h5q_event_enqueue(e, 2);
    h5q_event_release(e);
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
static void h5q_run_async_cleanup(void *unused)
{
    (void)unused;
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
    atomic_store(&h5q_completed, 0);
}
static void h5q_async_cleanup(void)
{
    if (!h5q_active) return;
    void *p = h5q_begin(h5q_run_async_cleanup, 0);
    h5q_end(p, 0);
}
#endif
