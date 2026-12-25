/* Single-producer driver command ring. The guest owns all renderer/guest state;
 * GL/EGL calls and private DXT conversion execute on the worker. Pointer arguments either live until a
 * synchronous reply or are copied into the command. Persistent mapped geometry
 * is populated before Draw returns and protected by the renderer's existing fences.
 * ToE: eglSwapBuffers does not reply. The worker stores the EGL error, and the
 * next present waits only until the previous swap has finished (one frame in
 * flight). Legacy builds keep the synchronous swap. */
#include <pthread.h>
#include <stdatomic.h>
#include <assert.h>
extern int void_machine_is_owned(void);
#define H5Q_BYTES (8u << 20)
typedef struct h5q_record { uint32_t size, unused; void (*run)(void *); } h5q_record;
static uint8_t *h5q_ring;
static _Atomic uint64_t h5q_head __attribute__((aligned(128)));
static _Atomic uint64_t h5q_tail __attribute__((aligned(128)));
static uint64_t h5q_written __attribute__((aligned(128)));
static unsigned h5q_unpublished;
static unsigned h5q_held;      /* producer only: commands published while the worker slept, without a wake */
static _Atomic int h5q_sleeping __attribute__((aligned(128)));
static _Atomic int h5q_waiting __attribute__((aligned(128)));
static _Atomic int h5q_quit;
static int h5q_active;
static pthread_t h5q_thread;
static cpu_set_t h5q_creator_mask; /* stable until h5q_stop joins the worker */
static pthread_mutex_t h5q_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t h5q_to_worker = PTHREAD_COND_INITIALIZER;
static pthread_cond_t h5q_to_game = PTHREAD_COND_INITIALIZER;
static pthread_once_t h5q_condition_once = PTHREAD_ONCE_INIT;
static clockid_t h5q_idle_clock = CLOCK_REALTIME;
static clockid_t h5q_game_clock = CLOCK_REALTIME;
static int h5q_condition_ok = 1;
static void h5q_init_condition(void)
{
    pthread_condattr_t attr;
    if (pthread_condattr_init(&attr)) return;
    if (!pthread_condattr_setclock(&attr, CLOCK_MONOTONIC)) {
        pthread_cond_destroy(&h5q_to_worker);
        if (!pthread_cond_init(&h5q_to_worker, &attr)) h5q_idle_clock = CLOCK_MONOTONIC;
        else if (pthread_cond_init(&h5q_to_worker, NULL)) h5q_condition_ok = 0;
        pthread_cond_destroy(&h5q_to_game);
        if (!pthread_cond_init(&h5q_to_game, &attr)) h5q_game_clock = CLOCK_MONOTONIC;
        else if (pthread_cond_init(&h5q_to_game, NULL)) h5q_condition_ok = 0;
    }
    pthread_condattr_destroy(&attr);
}

static void h5q_wake(_Atomic int *flag, pthread_cond_t *condition)
{
    if (!atomic_load_explicit(flag, memory_order_acquire)) return;
    pthread_mutex_lock(&h5q_lock);
    pthread_cond_broadcast(condition);
    pthread_mutex_unlock(&h5q_lock);
}
static void h5q_publish(void)
{
    atomic_store_explicit(&h5q_head, h5q_written, memory_order_release);
    h5q_unpublished = h5q_held = 0;
    h5q_wake(&h5q_sleeping, &h5q_to_worker);
}
/* The queue's own publication, every 48 commands. A sleeping worker is woken for a batch of them: in a battle it
 * emptied the queue faster than the game fills it and was woken 40 times a frame, a system call and a thread switch
 * each. Whatever waits for the worker or has to reach the driver at once uses h5q_publish, which always wakes it.
 * The marker submit-wake-original keeps the wake every 48 commands and the short waits for an event. */
enum { H5Q_PUBLISH = 48, H5Q_BATCH = 512, H5Q_BATCH_BYTES = 64u << 10 };
static int h5q_batch = 1;     /* immutable while the worker runs */
static uint64_t h5q_held_from;
static void h5q_publish_commands(void)
{
    atomic_store_explicit(&h5q_head, h5q_written, memory_order_release);
    h5q_unpublished = 0;
    if (h5q_batch && atomic_load_explicit(&h5q_sleeping, memory_order_acquire)) {
        if (!h5q_held) h5q_held_from = h5q_written;
        h5q_held += H5Q_PUBLISH;
        if (h5q_held < H5Q_BATCH && h5q_written - h5q_held_from < H5Q_BATCH_BYTES) return;
    }
    h5q_held = 0;
    h5q_wake(&h5q_sleeping, &h5q_to_worker);
}
static cpu_set_t h5q_worker_cpus; /* requested target, immutable while the worker runs */
static _Atomic int h5q_worker_cpus_ready;
static uint64_t h5q_worker_pin_epoch, h5q_worker_pin_next;
static unsigned h5q_worker_pin_failures;
static uint64_t h5q_yield_cached_at;
static int h5q_yield_cached;
static uint64_t h5q_stat_replies, h5q_stat_reply_ns, h5q_stat_present_ns;
static _Atomic uint64_t h5q_stat_busy_ns;
/* The busy time is a figure of the log alone (h5r_present.c, a sum over many frames). Its clock was read after every
 * GL command, 0.5-1.5 % of the process (2026-12-23); now after 32 commands and when the queue runs dry, which
 * loses nothing: the sum runs on. Marker gles-submit-clock-original: every command. */
static _Atomic int h5q_clock_each;
#ifndef H5Q_BACKEND_ONLY
static uint64_t h5q_swap_ticket;
static int h5q_swap_open;
static _Atomic int h5q_swap_error;
static int h5q_retired_flag;
static EGLint h5q_retired_error;
#endif
static void h5q_affinity_reset(void)
{
    atomic_store_explicit(&h5q_worker_cpus_ready, 0, memory_order_release);
    CPU_ZERO(&h5q_worker_cpus);
    h5q_worker_pin_epoch = UINT64_MAX;
    h5q_worker_pin_next = 0;
    h5q_worker_pin_failures = 0;
    h5q_yield_cached_at = 0;
    h5q_yield_cached = 0;
}
/* Android can widen affinity across Home/resume. Check once per frame or idle
 * wake, renewing on lifecycle changes and once a second, never per GL command. */
static void h5q_reassert_worker(void)
{
    uint64_t epoch = void_audio_pause_state() >> 1;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC_COARSE, &ts);
    uint64_t now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    if (epoch == h5q_worker_pin_epoch && now < h5q_worker_pin_next) return;
    h5q_worker_pin_epoch = epoch;
    h5q_worker_pin_next = now + 1000000000ull;
    atomic_store_explicit(&h5q_worker_cpus_ready, 0, memory_order_release);
    if (!CPU_COUNT(&h5q_worker_cpus)) return;
    int set_error = sched_setaffinity(0, sizeof h5q_worker_cpus, &h5q_worker_cpus) ? errno : 0;
    cpu_set_t actual;
    CPU_ZERO(&actual);
    int get_error = sched_getaffinity(0, sizeof actual, &actual) ? errno : 0;
    int known = !set_error && !get_error && CPU_COUNT(&actual);
    for (int i = 0; known && i < CPU_SETSIZE; ++i)
        if (CPU_ISSET(i, &actual) && !CPU_ISSET(i, &h5q_worker_cpus)) known = 0;
    atomic_store_explicit(&h5q_worker_cpus_ready, known, memory_order_release);
    if (!known && h5q_worker_pin_failures++ < 8)
        LOGGL("h5r-submit affinity renewal not verified (set %d, get %d)", set_error, get_error);
}
static uint64_t h5q_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
/* Guest pin renewal puts the game thread back on every big core. Re-apply the
 * split after a machine reacquire, and occasionally while recording. */
static void h5q_reassert_game(int force)
{
    if (!h5r_split_on) return;
    static uint64_t next;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC_COARSE, &ts);
    uint64_t now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    if (!force && now < next) return;
    next = now + 2000000ull;
    if (!sched_setaffinity(0, sizeof h5r_split_game, &h5r_split_game))
        void_guest_affinity_changed();
}
/* Shared cores: a yield spin delays the worker. Separate cores: a short spin
 * catches a reply that is already running without a futex round trip. */
static int h5q_yield_budget(void)
{
    if (!atomic_load_explicit(&h5q_worker_cpus_ready, memory_order_acquire)) return 0;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC_COARSE, &ts);
    uint64_t now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    if (h5q_yield_cached_at == now) return h5q_yield_cached;
    h5q_yield_cached_at = now;
    h5q_yield_cached = 200;
    cpu_set_t mine;
    if (sched_getaffinity(0, sizeof mine, &mine)) { h5q_yield_cached = 0; return 0; }
    for (int i = 0; i < CPU_SETSIZE; ++i)
        if (CPU_ISSET(i, &mine) && CPU_ISSET(i, &h5q_worker_cpus)) { h5q_yield_cached = 0; break; }
    return h5q_yield_cached;
}
static void h5q_wait_for(uint64_t target, int present)
{
    uint64_t t0 = h5q_now_ns();
    int spins = h5q_yield_budget();
    h5q_publish();
    if (atomic_load_explicit(&h5q_tail, memory_order_acquire) < target) {
        for (int n = 0; n < spins; ++n) {
            if (atomic_load_explicit(&h5q_tail, memory_order_acquire) >= target) break;
#if defined(__aarch64__)
            __asm__ volatile("yield" ::: "memory");
#endif
        }
        if (atomic_load_explicit(&h5q_tail, memory_order_acquire) < target) {
            int release = void_machine_is_owned();
            if (release) void_blocking_begin();
            pthread_mutex_lock(&h5q_lock);
            atomic_store(&h5q_waiting, 1);
            while (atomic_load_explicit(&h5q_tail, memory_order_acquire) < target)
                pthread_cond_wait(&h5q_to_game, &h5q_lock);
            atomic_store(&h5q_waiting, 0);
            pthread_mutex_unlock(&h5q_lock);
            if (release) void_blocking_end();
            h5q_reassert_game(1);
        }
    }
    uint64_t dt = h5q_now_ns() - t0;
    if (present) h5q_stat_present_ns += dt;
    else { h5q_stat_replies += 1; h5q_stat_reply_ns += dt; }
#ifdef H5Q_WAIT_RETURN
    H5Q_WAIT_RETURN();
#endif
}
static void h5q_wait(uint64_t target) { h5q_wait_for(target, 0); }
#ifdef H5Q_BACKEND_ONLY
static int h5q_background_pending(void) { return 0; }
static int h5q_event_idle_worker(uint64_t done) { (void)done; return 0; }
static void h5q_background_poll(void) {}
#else
static int h5q_background_pending(void);
static int h5q_event_idle_worker(uint64_t done);
static void h5q_background_poll(void);
#endif
static void *h5q_worker(void *creator_mask)
{
    if (h5r_split_on) h5q_worker_cpus = h5r_split_worker;
    else {
        gles_pin_submit(creator_mask);
        if (sched_getaffinity(0, sizeof h5q_worker_cpus, &h5q_worker_cpus)) CPU_ZERO(&h5q_worker_cpus);
    }
    h5q_reassert_worker();
    pthread_setname_np(pthread_self(), "h5r-submit");
    uint64_t done = 0;
    uint64_t busy = 0, slice = 0;
    int running = 0;
    unsigned commands = 0;
    for (;;) {
        if (done == atomic_load_explicit(&h5q_head, memory_order_acquire)) {
            h5q_background_poll();
            if (running) {
                busy += h5q_now_ns() - slice;
                atomic_store_explicit(&h5q_stat_busy_ns, busy, memory_order_relaxed);
                running = 0;
            }
            if (h5q_event_idle_worker(done)) { h5q_reassert_worker(); continue; }
            pthread_mutex_lock(&h5q_lock);
            atomic_store(&h5q_sleeping, 1);
            while (done == atomic_load_explicit(&h5q_head, memory_order_acquire) && !atomic_load(&h5q_quit)) {
                if (!h5q_background_pending()) pthread_cond_wait(&h5q_to_worker, &h5q_lock);
                else {
                    struct timespec deadline;
                    clock_gettime(h5q_idle_clock, &deadline);
                    deadline.tv_nsec += 250000; /* Bounded fence observation while otherwise idle. */
                    if (deadline.tv_nsec >= 1000000000) { ++deadline.tv_sec; deadline.tv_nsec -= 1000000000; }
                    int error = pthread_cond_timedwait(&h5q_to_worker, &h5q_lock, &deadline);
                    if (error == ETIMEDOUT) break;
                }
            }
            atomic_store(&h5q_sleeping, 0);
            int quit = atomic_load(&h5q_quit);
            pthread_mutex_unlock(&h5q_lock);
            if (quit) break;
            h5q_reassert_worker();
            continue;
        }
        if (!running) { slice = h5q_now_ns(); running = 1; }
        h5q_record *r = (h5q_record *)(h5q_ring + done % H5Q_BYTES);
#ifdef H5Q_EXECUTE
        if (r->run) H5Q_EXECUTE(r->run, r + 1);
#else
        if (r->run) r->run(r + 1);
#endif
        done += r->size;
#ifdef H5Q_BACKEND_ONLY
        atomic_store_explicit(&h5q_stat_busy_ns, busy + (h5q_now_ns() - slice), memory_order_relaxed);
#endif
        atomic_store_explicit(&h5q_tail, done, memory_order_release);
        h5q_wake(&h5q_waiting, &h5q_to_game);
        int round = ++commands % 32 == 0;
        if (round) h5q_background_poll();
        if (round || atomic_load_explicit(&h5q_clock_each, memory_order_relaxed))
            atomic_store_explicit(&h5q_stat_busy_ns, busy + (h5q_now_ns() - slice), memory_order_relaxed);
    }
    return NULL;
}
static void *h5q_begin(void (*run)(void *), size_t bytes)
{
    h5q_reassert_game(0);
    uint32_t size = (uint32_t)((sizeof(h5q_record) + bytes + 15u) & ~(size_t)15u);
    assert(size <= H5Q_BYTES);
    uint32_t offset = (uint32_t)(h5q_written % H5Q_BYTES);
    uint32_t pad = offset + size > H5Q_BYTES ? H5Q_BYTES - offset : 0;
    uint64_t end = h5q_written + pad + size;
    if (end - atomic_load_explicit(&h5q_tail, memory_order_acquire) > H5Q_BYTES)
        h5q_wait(end - H5Q_BYTES);
    if (pad) {
        h5q_record *wrap = (h5q_record *)(h5q_ring + offset);
        wrap->size = pad; wrap->run = NULL;
        h5q_written += pad; offset = 0;
    }
    h5q_record *r = (h5q_record *)(h5q_ring + offset);
    r->size = size; r->run = run;
    return r + 1;
}
static void h5q_end(void *payload, int reply)
{
    h5q_record *r = (h5q_record *)payload - 1;
    h5q_written += r->size;
    if (reply) h5q_wait(h5q_written);
    else if (++h5q_unpublished >= H5Q_PUBLISH) h5q_publish_commands();
}
static int h5q_start(void)
{
    if (h5q_active) return 1;
    pthread_once(&h5q_condition_once, h5q_init_condition);
    if (!h5q_condition_ok) { LOGGL("submit condition initialization failed"); return 0; }
    h5q_affinity_reset();
    h5q_ring = (uint8_t *)malloc(H5Q_BYTES);
    if (!h5q_ring) return 0;
    h5q_written = 0; h5q_unpublished = h5q_held = 0;
    atomic_store(&h5q_head, 0); atomic_store(&h5q_tail, 0); atomic_store(&h5q_quit, 0);
    if (sched_getaffinity(0, sizeof h5q_creator_mask, &h5q_creator_mask))
        CPU_ZERO(&h5q_creator_mask);
    gles_split_submit(&h5q_creator_mask);
    if (pthread_create(&h5q_thread, NULL, h5q_worker, &h5q_creator_mask)) {
        free(h5q_ring); h5q_ring = NULL;
        if (h5r_split_on) {
            h5r_split_on = 0;
            if (!sched_setaffinity(0, sizeof h5q_creator_mask, &h5q_creator_mask))
                void_guest_affinity_changed();
        }
        return 0;
    }
    h5q_active = 1;
    return 1;
}
#ifndef H5Q_BACKEND_ONLY
/* Block until swap N-1 has run, then apply its result the way a synchronous
 * eglSwapBuffers did: success counts a presented frame, EGL_CONTEXT_LOST ends
 * the start. A swap that is still queued stays the only one in flight. */
static void h5q_retire_open_swap(void)
{
    if (!h5q_swap_open) { h5q_retired_flag = 0; return; }
    h5q_wait_for(h5q_swap_ticket, 1);
    h5q_swap_open = 0;
    h5q_retired_flag = 1;
    h5q_retired_error = (EGLint)atomic_load_explicit(&h5q_swap_error, memory_order_acquire);
    /* Success was counted when the swap was queued. A lost context is the
     * same failure the synchronous swap reported to the caller. */
    if (h5q_retired_error == EGL_CONTEXT_LOST)
        h5r_renderer_failed(1, "eglSwapBuffers: EGL_CONTEXT_LOST");
}

#endif
static void h5q_stop(void)
{
    if (!h5q_active) return;
#ifndef H5Q_BACKEND_ONLY
    h5q_retire_open_swap();
#endif
    h5q_wait(h5q_written);
    atomic_store(&h5q_quit, 1);
    h5q_wake(&h5q_sleeping, &h5q_to_worker);
    pthread_join(h5q_thread, NULL);
#ifndef H5Q_BACKEND_ONLY
    h5r_dxt_stop();
#endif
    h5q_affinity_reset();
    h5q_active = 0;
    free(h5q_ring); h5q_ring = NULL;
    /* Give the game thread its creator mask back when the worker is gone. */
    if (h5r_split_on) {
        h5r_split_on = 0;
        if (!sched_setaffinity(0, sizeof h5q_creator_mask, &h5q_creator_mask))
            void_guest_affinity_changed();
    }
}


#ifndef H5Q_BACKEND_ONLY
#include "h5r_gles_event_wait.h"
#include "h5r_gles_async.h"

typedef struct { EGLDisplay dpy; const EGLint *attrib_list; EGLConfig *configs; EGLint config_size; EGLint *num_config; EGLBoolean result; } h5q_args_eglChooseConfig;
static void h5q_run_eglChooseConfig(void *data) { h5q_args_eglChooseConfig *p = data; p->result = eglChooseConfig(p->dpy, p->attrib_list, p->configs, p->config_size, p->num_config); }
static EGLBoolean h5q_eglChooseConfig(EGLDisplay dpy, const EGLint *attrib_list, EGLConfig *configs, EGLint config_size, EGLint *num_config)
{
    if (!h5q_active) { return eglChooseConfig(dpy, attrib_list, configs, config_size, num_config);  }
    h5q_args_eglChooseConfig *p = h5q_begin(h5q_run_eglChooseConfig, sizeof *p);
    p->dpy = dpy;
    p->attrib_list = attrib_list;
    p->configs = configs;
    p->config_size = config_size;
    p->num_config = num_config;
    h5q_end(p, 1);
    return p->result;
}

typedef struct { EGLDisplay dpy; EGLConfig config; EGLContext share_context; const EGLint *attrib_list; EGLContext result; } h5q_args_eglCreateContext;
static void h5q_run_eglCreateContext(void *data) { h5q_args_eglCreateContext *p = data; void_native_worker_affinity_begin(); p->result = eglCreateContext(p->dpy, p->config, p->share_context, p->attrib_list); void_native_worker_affinity_end(); }
static EGLContext h5q_eglCreateContext(EGLDisplay dpy, EGLConfig config, EGLContext share_context, const EGLint *attrib_list)
{
    if (!h5q_active) { void_native_worker_affinity_begin(); EGLContext result = eglCreateContext(dpy, config, share_context, attrib_list); void_native_worker_affinity_end(); return result; }
    h5q_args_eglCreateContext *p = h5q_begin(h5q_run_eglCreateContext, sizeof *p);
    p->dpy = dpy;
    p->config = config;
    p->share_context = share_context;
    p->attrib_list = attrib_list;
    h5q_end(p, 1);
    return p->result;
}

typedef struct { EGLDisplay dpy; EGLConfig config; const EGLint *attrib_list; EGLSurface result; } h5q_args_eglCreatePbufferSurface;
static void h5q_run_eglCreatePbufferSurface(void *data) { h5q_args_eglCreatePbufferSurface *p = data; p->result = eglCreatePbufferSurface(p->dpy, p->config, p->attrib_list); }
static EGLSurface h5q_eglCreatePbufferSurface(EGLDisplay dpy, EGLConfig config, const EGLint *attrib_list)
{
    if (!h5q_active) { return eglCreatePbufferSurface(dpy, config, attrib_list);  }
    h5q_args_eglCreatePbufferSurface *p = h5q_begin(h5q_run_eglCreatePbufferSurface, sizeof *p);
    p->dpy = dpy;
    p->config = config;
    p->attrib_list = attrib_list;
    h5q_end(p, 1);
    return p->result;
}

typedef struct { EGLDisplay dpy; EGLConfig config; EGLNativeWindowType win; const EGLint *attrib_list; EGLSurface result; } h5q_args_eglCreateWindowSurface;
static void h5q_run_eglCreateWindowSurface(void *data) { h5q_args_eglCreateWindowSurface *p = data; p->result = eglCreateWindowSurface(p->dpy, p->config, p->win, p->attrib_list); }
static EGLSurface h5q_eglCreateWindowSurface(EGLDisplay dpy, EGLConfig config, EGLNativeWindowType win, const EGLint *attrib_list)
{
    if (!h5q_active) { return eglCreateWindowSurface(dpy, config, win, attrib_list);  }
    h5q_args_eglCreateWindowSurface *p = h5q_begin(h5q_run_eglCreateWindowSurface, sizeof *p);
    p->dpy = dpy;
    p->config = config;
    p->win = win;
    p->attrib_list = attrib_list;
    h5q_end(p, 1);
    return p->result;
}

typedef struct { EGLDisplay dpy; EGLContext ctx; EGLBoolean result; } h5q_args_eglDestroyContext;
static void h5q_run_eglDestroyContext(void *data) { h5q_args_eglDestroyContext *p = data; p->result = eglDestroyContext(p->dpy, p->ctx); }
static EGLBoolean h5q_eglDestroyContext(EGLDisplay dpy, EGLContext ctx)
{
    if (!h5q_active) { return eglDestroyContext(dpy, ctx);  }
    h5q_args_eglDestroyContext *p = h5q_begin(h5q_run_eglDestroyContext, sizeof *p);
    p->dpy = dpy;
    p->ctx = ctx;
    h5q_end(p, 1);
    return p->result;
}

typedef struct { EGLDisplay dpy; EGLSurface surface; EGLBoolean result; } h5q_args_eglDestroySurface;
static void h5q_run_eglDestroySurface(void *data) { h5q_args_eglDestroySurface *p = data; p->result = eglDestroySurface(p->dpy, p->surface); }
static EGLBoolean h5q_eglDestroySurface(EGLDisplay dpy, EGLSurface surface)
{
    if (!h5q_active) { return eglDestroySurface(dpy, surface);  }
    h5q_args_eglDestroySurface *p = h5q_begin(h5q_run_eglDestroySurface, sizeof *p);
    p->dpy = dpy;
    p->surface = surface;
    h5q_end(p, 1);
    return p->result;
}

typedef struct { int unused; EGLContext result; } h5q_args_eglGetCurrentContext;
static void h5q_run_eglGetCurrentContext(void *data) { h5q_args_eglGetCurrentContext *p = data; p->result = eglGetCurrentContext(); }
static EGLContext h5q_eglGetCurrentContext(void)
{
    if (!h5q_active) { return eglGetCurrentContext();  }
    h5q_args_eglGetCurrentContext *p = h5q_begin(h5q_run_eglGetCurrentContext, sizeof *p);
    h5q_end(p, 1);
    return p->result;
}

typedef struct { EGLNativeDisplayType display_id; EGLDisplay result; } h5q_args_eglGetDisplay;
static void h5q_run_eglGetDisplay(void *data) { h5q_args_eglGetDisplay *p = data; p->result = eglGetDisplay(p->display_id); }
static EGLDisplay h5q_eglGetDisplay(EGLNativeDisplayType display_id)
{
    if (!h5q_active) { return eglGetDisplay(display_id);  }
    h5q_args_eglGetDisplay *p = h5q_begin(h5q_run_eglGetDisplay, sizeof *p);
    p->display_id = display_id;
    h5q_end(p, 1);
    return p->result;
}

typedef struct { int unused; EGLint result; } h5q_args_eglGetError;
static void h5q_run_eglGetError(void *data) { h5q_args_eglGetError *p = data; p->result = eglGetError(); }
static EGLint h5q_eglGetError(void)
{
    if (!h5q_active) { return eglGetError();  }
    h5q_args_eglGetError *p = h5q_begin(h5q_run_eglGetError, sizeof *p);
    h5q_end(p, 1);
    return p->result;
}

typedef struct { const char *procname; __eglMustCastToProperFunctionPointerType result; } h5q_args_eglGetProcAddress;
static void h5q_run_eglGetProcAddress(void *data) { h5q_args_eglGetProcAddress *p = data; p->result = eglGetProcAddress(p->procname); }
static __eglMustCastToProperFunctionPointerType h5q_eglGetProcAddress(const char *procname)
{
    if (!h5q_active) { return eglGetProcAddress(procname);  }
    h5q_args_eglGetProcAddress *p = h5q_begin(h5q_run_eglGetProcAddress, sizeof *p);
    p->procname = procname;
    h5q_end(p, 1);
    return p->result;
}

typedef struct { EGLDisplay dpy; EGLint *major; EGLint *minor; EGLBoolean result; } h5q_args_eglInitialize;
static void h5q_run_eglInitialize(void *data) { h5q_args_eglInitialize *p = data; void_native_worker_affinity_begin(); p->result = eglInitialize(p->dpy, p->major, p->minor); void_native_worker_affinity_end(); }
static EGLBoolean h5q_eglInitialize(EGLDisplay dpy, EGLint *major, EGLint *minor)
{
    if (!h5q_active) { void_native_worker_affinity_begin(); EGLBoolean result = eglInitialize(dpy, major, minor); void_native_worker_affinity_end(); return result; }
    h5q_args_eglInitialize *p = h5q_begin(h5q_run_eglInitialize, sizeof *p);
    p->dpy = dpy;
    p->major = major;
    p->minor = minor;
    h5q_end(p, 1);
    return p->result;
}

typedef struct { EGLDisplay dpy; EGLSurface draw; EGLSurface read; EGLContext ctx; EGLBoolean result; } h5q_args_eglMakeCurrent;
static void h5q_run_eglMakeCurrent(void *data) { h5q_args_eglMakeCurrent *p = data; p->result = eglMakeCurrent(p->dpy, p->draw, p->read, p->ctx); }
static EGLBoolean h5q_eglMakeCurrent(EGLDisplay dpy, EGLSurface draw, EGLSurface read, EGLContext ctx)
{
    if (!h5q_active) { return eglMakeCurrent(dpy, draw, read, ctx);  }
    h5q_args_eglMakeCurrent *p = h5q_begin(h5q_run_eglMakeCurrent, sizeof *p);
    p->dpy = dpy;
    p->draw = draw;
    p->read = read;
    p->ctx = ctx;
    h5q_end(p, 1);
    return p->result;
}

typedef struct { EGLDisplay dpy; EGLSurface surface; h5r_frame_slot frame; EGLBoolean result; } h5q_args_eglSwapBuffers;
static void h5q_run_eglSwapBuffers(void *data)
{
    h5q_args_eglSwapBuffers *p = data;
    h5q_reassert_worker();
    gl_slots_before_swap(p->dpy, p->surface, &p->frame);
    p->result = eglSwapBuffers(p->dpy, p->surface);
    /* Sequenced before the worker's release store of the tail, so the retire
     * that observes the tail also observes this error. */
    atomic_store_explicit(&h5q_swap_error, p->result ? EGL_SUCCESS : eglGetError(), memory_order_relaxed);
    if (p->result) gl_slots_after_swap(p->dpy, p->surface, &p->frame);
}
static EGLBoolean h5q_eglSwapBuffers(EGLDisplay dpy, EGLSurface surface)
{
    if (!h5q_active) { return eglSwapBuffers(dpy, surface);  }
    /* At most one swap is queued. Present N waits here only for swap N-1. */
    h5q_retire_open_swap();
    h5q_args_eglSwapBuffers *p = h5q_begin(h5q_run_eglSwapBuffers, sizeof *p);
    p->dpy = dpy;
    p->surface = surface;
    p->frame = h5r_slots_current();
    h5q_end(p, 0);
    h5q_swap_ticket = h5q_written;
    h5q_swap_open = 1;
    h5q_publish();
    /* The queue accepted this swap. Its error is checked at the next present. */
    h5r_renderer_presented();
    return EGL_TRUE;
}

typedef struct { EGLDisplay dpy; EGLint interval; EGLBoolean result; } h5q_args_eglSwapInterval;
static void h5q_run_eglSwapInterval(void *data) { h5q_args_eglSwapInterval *p = data; p->result = eglSwapInterval(p->dpy, p->interval); }
static EGLBoolean h5q_eglSwapInterval(EGLDisplay dpy, EGLint interval)
{
    if (!h5q_active) { return eglSwapInterval(dpy, interval);  }
    h5q_args_eglSwapInterval *p = h5q_begin(h5q_run_eglSwapInterval, sizeof *p);
    p->dpy = dpy;
    p->interval = interval;
    h5q_end(p, 1);
    return p->result;
}

typedef struct { GLenum texture;  } h5q_args_glActiveTexture;
static void h5q_run_glActiveTexture(void *data) { h5q_args_glActiveTexture *p = data; glActiveTexture(p->texture); }
static void h5q_glActiveTexture(GLenum texture)
{
    if (!h5q_active) { glActiveTexture(texture); return; }
    h5q_args_glActiveTexture *p = h5q_begin(h5q_run_glActiveTexture, sizeof *p);
    p->texture = texture;
    h5q_end(p, 0);
}

typedef struct { GLuint program; GLuint shader;  } h5q_args_glAttachShader;
static void h5q_run_glAttachShader(void *data) { h5q_args_glAttachShader *p = data; glAttachShader(p->program, p->shader); }
static void h5q_glAttachShader(GLuint program, GLuint shader)
{
    if (!h5q_active) { glAttachShader(program, shader); return; }
    h5q_args_glAttachShader *p = h5q_begin(h5q_run_glAttachShader, sizeof *p);
    p->program = program;
    p->shader = shader;
    h5q_end(p, 0);
}

typedef struct { GLenum target; GLuint id;  } h5q_args_glBeginQuery;
static void h5q_run_glBeginQuery(void *data) { h5q_args_glBeginQuery *p = data; glBeginQuery(p->target, p->id); }
static void h5q_glBeginQuery(GLenum target, GLuint id)
{
    if (!h5q_active) { glBeginQuery(target, id); return; }
    h5q_args_glBeginQuery *p = h5q_begin(h5q_run_glBeginQuery, sizeof *p);
    p->target = target;
    p->id = id;
    h5q_end(p, 0);
}

typedef struct { GLenum target; GLuint buffer;  } h5q_args_glBindBuffer;
static void h5q_run_glBindBuffer(void *data) { h5q_args_glBindBuffer *p = data; glBindBuffer(p->target, p->buffer); }
static void h5q_glBindBuffer(GLenum target, GLuint buffer)
{
    if (!h5q_active) { glBindBuffer(target, buffer); return; }
    h5q_args_glBindBuffer *p = h5q_begin(h5q_run_glBindBuffer, sizeof *p);
    p->target = target;
    p->buffer = buffer;
    h5q_end(p, 0);
}

typedef struct { GLenum target; GLuint index; GLuint buffer; GLintptr offset; GLsizeiptr size;  } h5q_args_glBindBufferRange;
static void h5q_run_glBindBufferRange(void *data) { h5q_args_glBindBufferRange *p = data; glBindBufferRange(p->target, p->index, p->buffer, p->offset, p->size); }
static void h5q_glBindBufferRange(GLenum target, GLuint index, GLuint buffer, GLintptr offset, GLsizeiptr size)
{
    if (!h5q_active) { glBindBufferRange(target, index, buffer, offset, size); return; }
    h5q_args_glBindBufferRange *p = h5q_begin(h5q_run_glBindBufferRange, sizeof *p);
    p->target = target;
    p->index = index;
    p->buffer = buffer;
    p->offset = offset;
    p->size = size;
    h5q_end(p, 0);
}

typedef struct { GLenum target; GLuint framebuffer;  } h5q_args_glBindFramebuffer;
static void h5q_run_glBindFramebuffer(void *data) { h5q_args_glBindFramebuffer *p = data; glBindFramebuffer(p->target, p->framebuffer); }
static void h5q_glBindFramebuffer(GLenum target, GLuint framebuffer)
{
    if (!h5q_active) { glBindFramebuffer(target, framebuffer); return; }
    h5q_args_glBindFramebuffer *p = h5q_begin(h5q_run_glBindFramebuffer, sizeof *p);
    p->target = target;
    p->framebuffer = framebuffer;
    h5q_end(p, 0);
}

typedef struct { GLenum target; GLuint renderbuffer;  } h5q_args_glBindRenderbuffer;
static void h5q_run_glBindRenderbuffer(void *data) { h5q_args_glBindRenderbuffer *p = data; glBindRenderbuffer(p->target, p->renderbuffer); }
static void h5q_glBindRenderbuffer(GLenum target, GLuint renderbuffer)
{
    if (!h5q_active) { glBindRenderbuffer(target, renderbuffer); return; }
    h5q_args_glBindRenderbuffer *p = h5q_begin(h5q_run_glBindRenderbuffer, sizeof *p);
    p->target = target;
    p->renderbuffer = renderbuffer;
    h5q_end(p, 0);
}

typedef struct { GLuint unit; GLuint sampler;  } h5q_args_glBindSampler;
static void h5q_run_glBindSampler(void *data) { h5q_args_glBindSampler *p = data; glBindSampler(p->unit, p->sampler); }
static void h5q_glBindSampler(GLuint unit, GLuint sampler)
{
    if (!h5q_active) { glBindSampler(unit, sampler); return; }
    h5q_args_glBindSampler *p = h5q_begin(h5q_run_glBindSampler, sizeof *p);
    p->unit = unit;
    p->sampler = sampler;
    h5q_end(p, 0);
}

typedef struct { GLenum target; GLuint texture;  } h5q_args_glBindTexture;
static void h5q_run_glBindTexture(void *data) { h5q_args_glBindTexture *p = data; glBindTexture(p->target, p->texture); }
static void h5q_glBindTexture(GLenum target, GLuint texture)
{
    if (!h5q_active) { glBindTexture(target, texture); return; }
    h5q_args_glBindTexture *p = h5q_begin(h5q_run_glBindTexture, sizeof *p);
    p->target = target;
    p->texture = texture;
    h5q_end(p, 0);
}

typedef struct { GLuint array;  } h5q_args_glBindVertexArray;
static void h5q_run_glBindVertexArray(void *data) { h5q_args_glBindVertexArray *p = data; glBindVertexArray(p->array); }
static void h5q_glBindVertexArray(GLuint array)
{
    if (!h5q_active) { glBindVertexArray(array); return; }
    h5q_args_glBindVertexArray *p = h5q_begin(h5q_run_glBindVertexArray, sizeof *p);
    p->array = array;
    h5q_end(p, 0);
}

typedef struct { GLfloat red; GLfloat green; GLfloat blue; GLfloat alpha;  } h5q_args_glBlendColor;
static void h5q_run_glBlendColor(void *data) { h5q_args_glBlendColor *p = data; glBlendColor(p->red, p->green, p->blue, p->alpha); }
static void h5q_glBlendColor(GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha)
{
    if (!h5q_active) { glBlendColor(red, green, blue, alpha); return; }
    h5q_args_glBlendColor *p = h5q_begin(h5q_run_glBlendColor, sizeof *p);
    p->red = red;
    p->green = green;
    p->blue = blue;
    p->alpha = alpha;
    h5q_end(p, 0);
}

typedef struct { GLenum modeRGB; GLenum modeAlpha;  } h5q_args_glBlendEquationSeparate;
static void h5q_run_glBlendEquationSeparate(void *data) { h5q_args_glBlendEquationSeparate *p = data; glBlendEquationSeparate(p->modeRGB, p->modeAlpha); }
static void h5q_glBlendEquationSeparate(GLenum modeRGB, GLenum modeAlpha)
{
    if (!h5q_active) { glBlendEquationSeparate(modeRGB, modeAlpha); return; }
    h5q_args_glBlendEquationSeparate *p = h5q_begin(h5q_run_glBlendEquationSeparate, sizeof *p);
    p->modeRGB = modeRGB;
    p->modeAlpha = modeAlpha;
    h5q_end(p, 0);
}

typedef struct { GLenum sfactorRGB; GLenum dfactorRGB; GLenum sfactorAlpha; GLenum dfactorAlpha;  } h5q_args_glBlendFuncSeparate;
static void h5q_run_glBlendFuncSeparate(void *data) { h5q_args_glBlendFuncSeparate *p = data; glBlendFuncSeparate(p->sfactorRGB, p->dfactorRGB, p->sfactorAlpha, p->dfactorAlpha); }
static void h5q_glBlendFuncSeparate(GLenum sfactorRGB, GLenum dfactorRGB, GLenum sfactorAlpha, GLenum dfactorAlpha)
{
    if (!h5q_active) { glBlendFuncSeparate(sfactorRGB, dfactorRGB, sfactorAlpha, dfactorAlpha); return; }
    h5q_args_glBlendFuncSeparate *p = h5q_begin(h5q_run_glBlendFuncSeparate, sizeof *p);
    p->sfactorRGB = sfactorRGB;
    p->dfactorRGB = dfactorRGB;
    p->sfactorAlpha = sfactorAlpha;
    p->dfactorAlpha = dfactorAlpha;
    h5q_end(p, 0);
}

typedef struct { GLint srcX0; GLint srcY0; GLint srcX1; GLint srcY1; GLint dstX0; GLint dstY0; GLint dstX1; GLint dstY1; GLbitfield mask; GLenum filter;  } h5q_args_glBlitFramebuffer;
static void h5q_run_glBlitFramebuffer(void *data) { h5q_args_glBlitFramebuffer *p = data; glBlitFramebuffer(p->srcX0, p->srcY0, p->srcX1, p->srcY1, p->dstX0, p->dstY0, p->dstX1, p->dstY1, p->mask, p->filter); }
static void h5q_glBlitFramebuffer(GLint srcX0, GLint srcY0, GLint srcX1, GLint srcY1, GLint dstX0, GLint dstY0, GLint dstX1, GLint dstY1, GLbitfield mask, GLenum filter)
{
    if (!h5q_active) { glBlitFramebuffer(srcX0, srcY0, srcX1, srcY1, dstX0, dstY0, dstX1, dstY1, mask, filter); return; }
    h5q_args_glBlitFramebuffer *p = h5q_begin(h5q_run_glBlitFramebuffer, sizeof *p);
    p->srcX0 = srcX0;
    p->srcY0 = srcY0;
    p->srcX1 = srcX1;
    p->srcY1 = srcY1;
    p->dstX0 = dstX0;
    p->dstY0 = dstY0;
    p->dstX1 = dstX1;
    p->dstY1 = dstY1;
    p->mask = mask;
    p->filter = filter;
    h5q_end(p, 0);
}

typedef struct { GLenum target; GLsizeiptr size; const void *data; GLenum usage;  } h5q_args_glBufferData;
static void h5q_run_glBufferData(void *data) { h5q_args_glBufferData *p = data; glBufferData(p->target, p->size, p->data, p->usage); }
static void h5q_glBufferData(GLenum target, GLsizeiptr size, const void *data, GLenum usage)
{
    if (!h5q_active) { glBufferData(target, size, data, usage); return; }
    h5q_args_glBufferData *p = h5q_begin(h5q_run_glBufferData, sizeof *p);
    p->target = target;
    p->size = size;
    p->data = data;
    p->usage = usage;
    h5q_end(p, data != NULL);
}

typedef struct { GLenum target; GLintptr offset; GLsizeiptr size; const void *data;  } h5q_args_glBufferSubData;
static void h5q_run_glBufferSubData(void *data) { h5q_args_glBufferSubData *p = data; glBufferSubData(p->target, p->offset, p->size, p->data); }
static void h5q_glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void *data)
{
    if (!h5q_active) { glBufferSubData(target, offset, size, data); return; }
    h5q_args_glBufferSubData *p = h5q_begin(h5q_run_glBufferSubData, sizeof *p);
    p->target = target;
    p->offset = offset;
    p->size = size;
    p->data = data;
    h5q_end(p, 1);
}

typedef struct { GLenum target; GLenum result; } h5q_args_glCheckFramebufferStatus;
static void h5q_run_glCheckFramebufferStatus(void *data) { h5q_args_glCheckFramebufferStatus *p = data; p->result = glCheckFramebufferStatus(p->target); }
static GLenum h5q_glCheckFramebufferStatus(GLenum target)
{
    if (!h5q_active) { return glCheckFramebufferStatus(target);  }
    h5q_args_glCheckFramebufferStatus *p = h5q_begin(h5q_run_glCheckFramebufferStatus, sizeof *p);
    p->target = target;
    h5q_end(p, 1);
    return p->result;
}

typedef struct { GLbitfield mask;  } h5q_args_glClear;
static void h5q_run_glClear(void *data) { h5q_args_glClear *p = data; glClear(p->mask); }
static void h5q_glClear(GLbitfield mask)
{
    if (!h5q_active) { glClear(mask); return; }
    h5q_args_glClear *p = h5q_begin(h5q_run_glClear, sizeof *p);
    p->mask = mask;
    h5q_end(p, 0);
}

typedef struct { GLfloat red; GLfloat green; GLfloat blue; GLfloat alpha;  } h5q_args_glClearColor;
static void h5q_run_glClearColor(void *data) { h5q_args_glClearColor *p = data; glClearColor(p->red, p->green, p->blue, p->alpha); }
static void h5q_glClearColor(GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha)
{
    if (!h5q_active) { glClearColor(red, green, blue, alpha); return; }
    h5q_args_glClearColor *p = h5q_begin(h5q_run_glClearColor, sizeof *p);
    p->red = red;
    p->green = green;
    p->blue = blue;
    p->alpha = alpha;
    h5q_end(p, 0);
}

typedef struct { GLfloat d;  } h5q_args_glClearDepthf;
static void h5q_run_glClearDepthf(void *data) { h5q_args_glClearDepthf *p = data; glClearDepthf(p->d); }
static void h5q_glClearDepthf(GLfloat d)
{
    if (!h5q_active) { glClearDepthf(d); return; }
    h5q_args_glClearDepthf *p = h5q_begin(h5q_run_glClearDepthf, sizeof *p);
    p->d = d;
    h5q_end(p, 0);
}

typedef struct { GLint s;  } h5q_args_glClearStencil;
static void h5q_run_glClearStencil(void *data) { h5q_args_glClearStencil *p = data; glClearStencil(p->s); }
static void h5q_glClearStencil(GLint s)
{
    if (!h5q_active) { glClearStencil(s); return; }
    h5q_args_glClearStencil *p = h5q_begin(h5q_run_glClearStencil, sizeof *p);
    p->s = s;
    h5q_end(p, 0);
}

typedef struct { GLsync sync; GLbitfield flags; GLuint64 timeout; GLenum result; } h5q_args_glClientWaitSync;
static void h5q_run_glClientWaitSync(void *data) { h5q_args_glClientWaitSync *p = data; p->result = glClientWaitSync(p->sync, p->flags, p->timeout); }
static GLenum h5q_glClientWaitSync(GLsync sync, GLbitfield flags, GLuint64 timeout)
{
    if (!h5q_active) { return glClientWaitSync(sync, flags, timeout);  }
    h5q_args_glClientWaitSync *p = h5q_begin(h5q_run_glClientWaitSync, sizeof *p);
    p->sync = sync;
    p->flags = flags;
    p->timeout = timeout;
    h5q_end(p, 1);
    return p->result;
}

typedef struct { GLboolean red; GLboolean green; GLboolean blue; GLboolean alpha;  } h5q_args_glColorMask;
static void h5q_run_glColorMask(void *data) { h5q_args_glColorMask *p = data; glColorMask(p->red, p->green, p->blue, p->alpha); }
static void h5q_glColorMask(GLboolean red, GLboolean green, GLboolean blue, GLboolean alpha)
{
    if (!h5q_active) { glColorMask(red, green, blue, alpha); return; }
    h5q_args_glColorMask *p = h5q_begin(h5q_run_glColorMask, sizeof *p);
    p->red = red;
    p->green = green;
    p->blue = blue;
    p->alpha = alpha;
    h5q_end(p, 0);
}

typedef struct { GLuint shader;  } h5q_args_glCompileShader;
static void h5q_run_glCompileShader(void *data) { h5q_args_glCompileShader *p = data; glCompileShader(p->shader); }
static void h5q_glCompileShader(GLuint shader)
{
    if (!h5q_active) { glCompileShader(shader); return; }
    h5q_args_glCompileShader *p = h5q_begin(h5q_run_glCompileShader, sizeof *p);
    p->shader = shader;
    h5q_end(p, 0);
}

typedef struct { GLenum target; GLint level; GLint xoffset; GLint yoffset; GLsizei width; GLsizei height; GLenum format; GLsizei imageSize; const void *data;  } h5q_args_glCompressedTexSubImage2D;
static void h5q_run_glCompressedTexSubImage2D(void *data) { h5q_args_glCompressedTexSubImage2D *p = data; glCompressedTexSubImage2D(p->target, p->level, p->xoffset, p->yoffset, p->width, p->height, p->format, p->imageSize, p->data); }
static void h5q_glCompressedTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLsizei imageSize, const void *data)
{
    if (!h5q_active) { glCompressedTexSubImage2D(target, level, xoffset, yoffset, width, height, format, imageSize, data); return; }
    h5q_args_glCompressedTexSubImage2D *p = h5q_begin(h5q_run_glCompressedTexSubImage2D, sizeof *p);
    p->target = target;
    p->level = level;
    p->xoffset = xoffset;
    p->yoffset = yoffset;
    p->width = width;
    p->height = height;
    p->format = format;
    p->imageSize = imageSize;
    p->data = data;
    h5q_end(p, 1);
}

typedef struct { int unused; GLuint result; } h5q_args_glCreateProgram;
static void h5q_run_glCreateProgram(void *data) { h5q_args_glCreateProgram *p = data; p->result = glCreateProgram(); }
static GLuint h5q_glCreateProgram(void)
{
    if (!h5q_active) { return glCreateProgram();  }
    h5q_args_glCreateProgram *p = h5q_begin(h5q_run_glCreateProgram, sizeof *p);
    h5q_end(p, 1);
    return p->result;
}

typedef struct { GLenum type; GLuint result; } h5q_args_glCreateShader;
static void h5q_run_glCreateShader(void *data) { h5q_args_glCreateShader *p = data; p->result = glCreateShader(p->type); }
static GLuint h5q_glCreateShader(GLenum type)
{
    if (!h5q_active) { return glCreateShader(type);  }
    h5q_args_glCreateShader *p = h5q_begin(h5q_run_glCreateShader, sizeof *p);
    p->type = type;
    h5q_end(p, 1);
    return p->result;
}

typedef struct { GLenum mode;  } h5q_args_glCullFace;
static void h5q_run_glCullFace(void *data) { h5q_args_glCullFace *p = data; glCullFace(p->mode); }
static void h5q_glCullFace(GLenum mode)
{
    if (!h5q_active) { glCullFace(mode); return; }
    h5q_args_glCullFace *p = h5q_begin(h5q_run_glCullFace, sizeof *p);
    p->mode = mode;
    h5q_end(p, 0);
}

typedef struct { GLsizei n; const GLuint *buffers;  } h5q_args_glDeleteBuffers;
static void h5q_run_glDeleteBuffers(void *data) { h5q_args_glDeleteBuffers *p = data; glDeleteBuffers(p->n, p->buffers); }
static void h5q_glDeleteBuffers(GLsizei n, const GLuint *buffers)
{
    if (!h5q_active) { glDeleteBuffers(n, buffers); return; }
    size_t extra = (size_t)(n * sizeof(GLuint));
    h5q_args_glDeleteBuffers *p = h5q_begin(h5q_run_glDeleteBuffers, sizeof *p + extra);
    p->n = n;
    p->buffers = buffers;
    if (extra) memcpy(p + 1, buffers, extra);
    p->buffers = (const void *)(p + 1);
    h5q_end(p, 0);
}

typedef struct { GLsizei n; const GLuint *framebuffers;  } h5q_args_glDeleteFramebuffers;
static void h5q_run_glDeleteFramebuffers(void *data) { h5q_args_glDeleteFramebuffers *p = data; glDeleteFramebuffers(p->n, p->framebuffers); }
static void h5q_glDeleteFramebuffers(GLsizei n, const GLuint *framebuffers)
{
    if (!h5q_active) { glDeleteFramebuffers(n, framebuffers); return; }
    size_t extra = (size_t)(n * sizeof(GLuint));
    h5q_args_glDeleteFramebuffers *p = h5q_begin(h5q_run_glDeleteFramebuffers, sizeof *p + extra);
    p->n = n;
    p->framebuffers = framebuffers;
    if (extra) memcpy(p + 1, framebuffers, extra);
    p->framebuffers = (const void *)(p + 1);
    h5q_end(p, 0);
}

typedef struct { GLuint program;  } h5q_args_glDeleteProgram;
static void h5q_run_glDeleteProgram(void *data) { h5q_args_glDeleteProgram *p = data; glDeleteProgram(p->program); }
static void h5q_glDeleteProgram(GLuint program)
{
    if (!h5q_active) { glDeleteProgram(program); return; }
    h5q_args_glDeleteProgram *p = h5q_begin(h5q_run_glDeleteProgram, sizeof *p);
    p->program = program;
    h5q_end(p, 0);
}

typedef struct { GLsizei n; const GLuint *ids;  } h5q_args_glDeleteQueries;
static void h5q_run_glDeleteQueries(void *data) { h5q_args_glDeleteQueries *p = data; glDeleteQueries(p->n, p->ids); }
static void h5q_glDeleteQueries(GLsizei n, const GLuint *ids)
{
    if (!h5q_active) { glDeleteQueries(n, ids); return; }
    size_t extra = (size_t)(n * sizeof(GLuint));
    h5q_args_glDeleteQueries *p = h5q_begin(h5q_run_glDeleteQueries, sizeof *p + extra);
    p->n = n;
    p->ids = ids;
    if (extra) memcpy(p + 1, ids, extra);
    p->ids = (const void *)(p + 1);
    h5q_end(p, 0);
}

typedef struct { GLsizei n; const GLuint *renderbuffers;  } h5q_args_glDeleteRenderbuffers;
static void h5q_run_glDeleteRenderbuffers(void *data) { h5q_args_glDeleteRenderbuffers *p = data; glDeleteRenderbuffers(p->n, p->renderbuffers); }
static void h5q_glDeleteRenderbuffers(GLsizei n, const GLuint *renderbuffers)
{
    if (!h5q_active) { glDeleteRenderbuffers(n, renderbuffers); return; }
    size_t extra = (size_t)(n * sizeof(GLuint));
    h5q_args_glDeleteRenderbuffers *p = h5q_begin(h5q_run_glDeleteRenderbuffers, sizeof *p + extra);
    p->n = n;
    p->renderbuffers = renderbuffers;
    if (extra) memcpy(p + 1, renderbuffers, extra);
    p->renderbuffers = (const void *)(p + 1);
    h5q_end(p, 0);
}

typedef struct { GLsizei count; const GLuint *samplers;  } h5q_args_glDeleteSamplers;
static void h5q_run_glDeleteSamplers(void *data) { h5q_args_glDeleteSamplers *p = data; glDeleteSamplers(p->count, p->samplers); }
static void h5q_glDeleteSamplers(GLsizei count, const GLuint *samplers)
{
    if (!h5q_active) { glDeleteSamplers(count, samplers); return; }
    h5q_args_glDeleteSamplers *p = h5q_begin(h5q_run_glDeleteSamplers, sizeof *p);
    p->count = count;
    p->samplers = samplers;
    h5q_end(p, 1);
}

typedef struct { GLuint shader;  } h5q_args_glDeleteShader;
static void h5q_run_glDeleteShader(void *data) { h5q_args_glDeleteShader *p = data; glDeleteShader(p->shader); }
static void h5q_glDeleteShader(GLuint shader)
{
    if (!h5q_active) { glDeleteShader(shader); return; }
    h5q_args_glDeleteShader *p = h5q_begin(h5q_run_glDeleteShader, sizeof *p);
    p->shader = shader;
    h5q_end(p, 0);
}

typedef struct { GLsync sync;  } h5q_args_glDeleteSync;
static void h5q_run_glDeleteSync(void *data) { h5q_args_glDeleteSync *p = data; glDeleteSync(p->sync); }
static void h5q_glDeleteSync(GLsync sync)
{
    if (!h5q_active) { glDeleteSync(sync); return; }
    h5q_args_glDeleteSync *p = h5q_begin(h5q_run_glDeleteSync, sizeof *p);
    p->sync = sync;
    h5q_end(p, 0);
}

typedef struct { GLsizei n; const GLuint *textures;  } h5q_args_glDeleteTextures;
static void h5q_run_glDeleteTextures(void *data) { h5q_args_glDeleteTextures *p = data; glDeleteTextures(p->n, p->textures); }
static void h5q_glDeleteTextures(GLsizei n, const GLuint *textures)
{
    if (!h5q_active) { glDeleteTextures(n, textures); return; }
    size_t extra = (size_t)(n * sizeof(GLuint));
    h5q_args_glDeleteTextures *p = h5q_begin(h5q_run_glDeleteTextures, sizeof *p + extra);
    p->n = n;
    p->textures = textures;
    if (extra) memcpy(p + 1, textures, extra);
    p->textures = (const void *)(p + 1);
    h5q_end(p, 0);
}

typedef struct { GLsizei n; const GLuint *arrays;  } h5q_args_glDeleteVertexArrays;
static void h5q_run_glDeleteVertexArrays(void *data) { h5q_args_glDeleteVertexArrays *p = data; glDeleteVertexArrays(p->n, p->arrays); }
static void h5q_glDeleteVertexArrays(GLsizei n, const GLuint *arrays)
{
    if (!h5q_active) { glDeleteVertexArrays(n, arrays); return; }
    h5q_args_glDeleteVertexArrays *p = h5q_begin(h5q_run_glDeleteVertexArrays, sizeof *p);
    p->n = n;
    p->arrays = arrays;
    h5q_end(p, 1);
}

typedef struct { GLenum func;  } h5q_args_glDepthFunc;
static void h5q_run_glDepthFunc(void *data) { h5q_args_glDepthFunc *p = data; glDepthFunc(p->func); }
static void h5q_glDepthFunc(GLenum func)
{
    if (!h5q_active) { glDepthFunc(func); return; }
    h5q_args_glDepthFunc *p = h5q_begin(h5q_run_glDepthFunc, sizeof *p);
    p->func = func;
    h5q_end(p, 0);
}

typedef struct { GLboolean flag;  } h5q_args_glDepthMask;
static void h5q_run_glDepthMask(void *data) { h5q_args_glDepthMask *p = data; glDepthMask(p->flag); }
static void h5q_glDepthMask(GLboolean flag)
{
    if (!h5q_active) { glDepthMask(flag); return; }
    h5q_args_glDepthMask *p = h5q_begin(h5q_run_glDepthMask, sizeof *p);
    p->flag = flag;
    h5q_end(p, 0);
}

typedef struct { GLfloat n; GLfloat f;  } h5q_args_glDepthRangef;
static void h5q_run_glDepthRangef(void *data) { h5q_args_glDepthRangef *p = data; glDepthRangef(p->n, p->f); }
static void h5q_glDepthRangef(GLfloat n, GLfloat f)
{
    if (!h5q_active) { glDepthRangef(n, f); return; }
    h5q_args_glDepthRangef *p = h5q_begin(h5q_run_glDepthRangef, sizeof *p);
    p->n = n;
    p->f = f;
    h5q_end(p, 0);
}

typedef struct { GLenum cap;  } h5q_args_glDisable;
static void h5q_run_glDisable(void *data) { h5q_args_glDisable *p = data; glDisable(p->cap); }
static void h5q_glDisable(GLenum cap)
{
    if (!h5q_active) { glDisable(cap); return; }
    h5q_args_glDisable *p = h5q_begin(h5q_run_glDisable, sizeof *p);
    p->cap = cap;
    h5q_end(p, 0);
}

typedef struct { GLuint index;  } h5q_args_glDisableVertexAttribArray;
static void h5q_run_glDisableVertexAttribArray(void *data) { h5q_args_glDisableVertexAttribArray *p = data; glDisableVertexAttribArray(p->index); }
static void h5q_glDisableVertexAttribArray(GLuint index)
{
    if (!h5q_active) { glDisableVertexAttribArray(index); return; }
    h5q_args_glDisableVertexAttribArray *p = h5q_begin(h5q_run_glDisableVertexAttribArray, sizeof *p);
    p->index = index;
    h5q_end(p, 0);
}

typedef struct { GLenum mode; GLint first; GLsizei count;  } h5q_args_glDrawArrays;
static void h5q_run_glDrawArrays(void *data) { h5q_args_glDrawArrays *p = data; glDrawArrays(p->mode, p->first, p->count); }
static void h5q_glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
    if (!h5q_active) { glDrawArrays(mode, first, count); return; }
    h5q_args_glDrawArrays *p = h5q_begin(h5q_run_glDrawArrays, sizeof *p);
    p->mode = mode;
    p->first = first;
    p->count = count;
    h5q_end(p, 0);
}

typedef struct { GLsizei n; const GLenum *bufs;  } h5q_args_glDrawBuffers;
static void h5q_run_glDrawBuffers(void *data) { h5q_args_glDrawBuffers *p = data; glDrawBuffers(p->n, p->bufs); }
static void h5q_glDrawBuffers(GLsizei n, const GLenum *bufs)
{
    if (!h5q_active) { glDrawBuffers(n, bufs); return; }
    size_t extra = (size_t)(n * sizeof(GLenum));
    h5q_args_glDrawBuffers *p = h5q_begin(h5q_run_glDrawBuffers, sizeof *p + extra);
    p->n = n;
    p->bufs = bufs;
    if (extra) memcpy(p + 1, bufs, extra);
    p->bufs = (const void *)(p + 1);
    h5q_end(p, 0);
}

typedef struct { GLenum mode; GLsizei count; GLenum type; const void *indices;  unsigned geometry_kind, geometry_span; } h5q_args_glDrawElements;
static void h5q_run_glDrawElements(void *data) { h5q_args_glDrawElements *p = data; uint64_t started = p->geometry_kind ? h5q_geometry_cpu_ns() : 0; glDrawElements(p->mode, p->count, p->type, p->indices); if (p->geometry_kind) h5q_geometry_record(p->geometry_kind, (unsigned)p->count, p->geometry_span, h5q_geometry_cpu_ns() - started); }
static void h5q_glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *indices)
{
    if (!h5q_active) { unsigned kind = h5q_geometry_draw_kind, span = h5q_geometry_draw_span; uint64_t started = kind ? h5q_geometry_cpu_ns() : 0; glDrawElements(mode, count, type, indices); if (kind) h5q_geometry_record(kind, (unsigned)count, span, h5q_geometry_cpu_ns() - started); return; }
    h5q_args_glDrawElements *p = h5q_begin(h5q_run_glDrawElements, sizeof *p);
    p->mode = mode;
    p->count = count;
    p->type = type;
    p->indices = indices;
    p->geometry_kind = h5q_geometry_draw_kind;
    p->geometry_span = h5q_geometry_draw_span;
    h5q_end(p, 0);
}

typedef struct { GLenum mode; GLsizei count; GLenum type; const void *indices; GLint basevertex;  unsigned geometry_kind, geometry_span; } h5q_args_glDrawElementsBaseVertex;
static void h5q_run_glDrawElementsBaseVertex(void *data) { h5q_args_glDrawElementsBaseVertex *p = data; uint64_t started = p->geometry_kind ? h5q_geometry_cpu_ns() : 0; glDrawElementsBaseVertex(p->mode, p->count, p->type, p->indices, p->basevertex); if (p->geometry_kind) h5q_geometry_record(p->geometry_kind, (unsigned)p->count, p->geometry_span, h5q_geometry_cpu_ns() - started); }
static void h5q_glDrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const void *indices, GLint basevertex)
{
    if (!h5q_active) { unsigned kind = h5q_geometry_draw_kind, span = h5q_geometry_draw_span; uint64_t started = kind ? h5q_geometry_cpu_ns() : 0; glDrawElementsBaseVertex(mode, count, type, indices, basevertex); if (kind) h5q_geometry_record(kind, (unsigned)count, span, h5q_geometry_cpu_ns() - started); return; }
    h5q_args_glDrawElementsBaseVertex *p = h5q_begin(h5q_run_glDrawElementsBaseVertex, sizeof *p);
    p->mode = mode;
    p->count = count;
    p->type = type;
    p->indices = indices;
    p->basevertex = basevertex;
    p->geometry_kind = h5q_geometry_draw_kind;
    p->geometry_span = h5q_geometry_draw_span;
    h5q_end(p, 0);
}

typedef struct { GLenum mode; GLuint start; GLuint end; GLsizei count; GLenum type; const void *indices;  unsigned geometry_kind, geometry_span; } h5q_args_glDrawRangeElements;
static void h5q_run_glDrawRangeElements(void *data) { h5q_args_glDrawRangeElements *p = data; uint64_t started = p->geometry_kind ? h5q_geometry_cpu_ns() : 0; glDrawRangeElements(p->mode, p->start, p->end, p->count, p->type, p->indices); if (p->geometry_kind) h5q_geometry_record(p->geometry_kind, (unsigned)p->count, p->geometry_span, h5q_geometry_cpu_ns() - started); }
static void h5q_glDrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const void *indices)
{
    if (!h5q_active) { unsigned kind = h5q_geometry_draw_kind, span = h5q_geometry_draw_span; uint64_t started = kind ? h5q_geometry_cpu_ns() : 0; glDrawRangeElements(mode, start, end, count, type, indices); if (kind) h5q_geometry_record(kind, (unsigned)count, span, h5q_geometry_cpu_ns() - started); return; }
    h5q_args_glDrawRangeElements *p = h5q_begin(h5q_run_glDrawRangeElements, sizeof *p);
    p->mode = mode;
    p->start = start;
    p->end = end;
    p->count = count;
    p->type = type;
    p->indices = indices;
    p->geometry_kind = h5q_geometry_draw_kind;
    p->geometry_span = h5q_geometry_draw_span;
    h5q_end(p, 0);
}

typedef struct { GLenum mode; GLuint start; GLuint end; GLsizei count; GLenum type; const void *indices; GLint basevertex;  unsigned geometry_kind, geometry_span; } h5q_args_glDrawRangeElementsBaseVertex;
static void h5q_run_glDrawRangeElementsBaseVertex(void *data) { h5q_args_glDrawRangeElementsBaseVertex *p = data; uint64_t started = p->geometry_kind ? h5q_geometry_cpu_ns() : 0; glDrawRangeElementsBaseVertex(p->mode, p->start, p->end, p->count, p->type, p->indices, p->basevertex); if (p->geometry_kind) h5q_geometry_record(p->geometry_kind, (unsigned)p->count, p->geometry_span, h5q_geometry_cpu_ns() - started); }
static void h5q_glDrawRangeElementsBaseVertex(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const void *indices, GLint basevertex)
{
    if (!h5q_active) { unsigned kind = h5q_geometry_draw_kind, span = h5q_geometry_draw_span; uint64_t started = kind ? h5q_geometry_cpu_ns() : 0; glDrawRangeElementsBaseVertex(mode, start, end, count, type, indices, basevertex); if (kind) h5q_geometry_record(kind, (unsigned)count, span, h5q_geometry_cpu_ns() - started); return; }
    h5q_args_glDrawRangeElementsBaseVertex *p = h5q_begin(h5q_run_glDrawRangeElementsBaseVertex, sizeof *p);
    p->mode = mode;
    p->start = start;
    p->end = end;
    p->count = count;
    p->type = type;
    p->indices = indices;
    p->basevertex = basevertex;
    p->geometry_kind = h5q_geometry_draw_kind;
    p->geometry_span = h5q_geometry_draw_span;
    h5q_end(p, 0);
}

typedef struct { GLenum cap;  } h5q_args_glEnable;
static void h5q_run_glEnable(void *data) { h5q_args_glEnable *p = data; glEnable(p->cap); }
static void h5q_glEnable(GLenum cap)
{
    if (!h5q_active) { glEnable(cap); return; }
    h5q_args_glEnable *p = h5q_begin(h5q_run_glEnable, sizeof *p);
    p->cap = cap;
    h5q_end(p, 0);
}

typedef struct { GLuint index;  } h5q_args_glEnableVertexAttribArray;
static void h5q_run_glEnableVertexAttribArray(void *data) { h5q_args_glEnableVertexAttribArray *p = data; glEnableVertexAttribArray(p->index); }
static void h5q_glEnableVertexAttribArray(GLuint index)
{
    if (!h5q_active) { glEnableVertexAttribArray(index); return; }
    h5q_args_glEnableVertexAttribArray *p = h5q_begin(h5q_run_glEnableVertexAttribArray, sizeof *p);
    p->index = index;
    h5q_end(p, 0);
}

typedef struct { GLenum target;  } h5q_args_glEndQuery;
static void h5q_run_glEndQuery(void *data) { h5q_args_glEndQuery *p = data; glEndQuery(p->target); }
static void h5q_glEndQuery(GLenum target)
{
    if (!h5q_active) { glEndQuery(target); return; }
    h5q_args_glEndQuery *p = h5q_begin(h5q_run_glEndQuery, sizeof *p);
    p->target = target;
    h5q_end(p, 0);
}

typedef struct { GLenum condition; GLbitfield flags; GLsync result; } h5q_args_glFenceSync;
static void h5q_run_glFenceSync(void *data) { h5q_args_glFenceSync *p = data; p->result = glFenceSync(p->condition, p->flags); }
static GLsync h5q_glFenceSync(GLenum condition, GLbitfield flags)
{
    if (!h5q_active) { return glFenceSync(condition, flags);  }
    h5q_args_glFenceSync *p = h5q_begin(h5q_run_glFenceSync, sizeof *p);
    p->condition = condition;
    p->flags = flags;
    h5q_end(p, 1);
    return p->result;
}

typedef struct { int unused;  } h5q_args_glFinish;
static void h5q_run_glFinish(void *data) { h5q_args_glFinish *p = data; glFinish(); }
static void h5q_glFinish(void)
{
    if (!h5q_active) { glFinish(); return; }
    h5q_args_glFinish *p = h5q_begin(h5q_run_glFinish, sizeof *p);
    h5q_end(p, 1);
}

typedef struct { int unused;  } h5q_args_glFlush;
static void h5q_run_glFlush(void *data) { h5q_args_glFlush *p = data; glFlush(); }
static void h5q_glFlush(void)
{
    if (!h5q_active) { glFlush(); return; }
    h5q_args_glFlush *p = h5q_begin(h5q_run_glFlush, sizeof *p);
    h5q_end(p, 0);
    h5q_publish();
}

typedef struct { GLenum target; GLenum attachment; GLenum renderbuffertarget; GLuint renderbuffer;  } h5q_args_glFramebufferRenderbuffer;
static void h5q_run_glFramebufferRenderbuffer(void *data) { h5q_args_glFramebufferRenderbuffer *p = data; glFramebufferRenderbuffer(p->target, p->attachment, p->renderbuffertarget, p->renderbuffer); }
static void h5q_glFramebufferRenderbuffer(GLenum target, GLenum attachment, GLenum renderbuffertarget, GLuint renderbuffer)
{
    if (!h5q_active) { glFramebufferRenderbuffer(target, attachment, renderbuffertarget, renderbuffer); return; }
    h5q_args_glFramebufferRenderbuffer *p = h5q_begin(h5q_run_glFramebufferRenderbuffer, sizeof *p);
    p->target = target;
    p->attachment = attachment;
    p->renderbuffertarget = renderbuffertarget;
    p->renderbuffer = renderbuffer;
    h5q_end(p, 0);
}

typedef struct { GLenum target; GLenum attachment; GLenum textarget; GLuint texture; GLint level;  } h5q_args_glFramebufferTexture2D;
static void h5q_run_glFramebufferTexture2D(void *data) { h5q_args_glFramebufferTexture2D *p = data; glFramebufferTexture2D(p->target, p->attachment, p->textarget, p->texture, p->level); }
static void h5q_glFramebufferTexture2D(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level)
{
    if (!h5q_active) { glFramebufferTexture2D(target, attachment, textarget, texture, level); return; }
    h5q_args_glFramebufferTexture2D *p = h5q_begin(h5q_run_glFramebufferTexture2D, sizeof *p);
    p->target = target;
    p->attachment = attachment;
    p->textarget = textarget;
    p->texture = texture;
    p->level = level;
    h5q_end(p, 0);
}

typedef struct { GLsizei n; GLuint *buffers;  } h5q_args_glGenBuffers;
static void h5q_run_glGenBuffers(void *data) { h5q_args_glGenBuffers *p = data; glGenBuffers(p->n, p->buffers); }
static void h5q_glGenBuffers(GLsizei n, GLuint *buffers)
{
    if (!h5q_active) { glGenBuffers(n, buffers); return; }
    if (h5q_pool_take(H5Q_POOL_BUFFER, n, buffers)) return;
    h5q_args_glGenBuffers *p = h5q_begin(h5q_run_glGenBuffers, sizeof *p);
    p->n = n;
    p->buffers = buffers;
    h5q_end(p, 1);
}

typedef struct { GLsizei n; GLuint *framebuffers;  } h5q_args_glGenFramebuffers;
static void h5q_run_glGenFramebuffers(void *data) { h5q_args_glGenFramebuffers *p = data; glGenFramebuffers(p->n, p->framebuffers); }
static void h5q_glGenFramebuffers(GLsizei n, GLuint *framebuffers)
{
    if (!h5q_active) { glGenFramebuffers(n, framebuffers); return; }
    if (h5q_pool_take(H5Q_POOL_FRAMEBUFFER, n, framebuffers)) return;
    h5q_args_glGenFramebuffers *p = h5q_begin(h5q_run_glGenFramebuffers, sizeof *p);
    p->n = n;
    p->framebuffers = framebuffers;
    h5q_end(p, 1);
}

typedef struct { GLsizei n; GLuint *ids;  } h5q_args_glGenQueries;
static void h5q_run_glGenQueries(void *data) { h5q_args_glGenQueries *p = data; glGenQueries(p->n, p->ids); }
static void h5q_glGenQueries(GLsizei n, GLuint *ids)
{
    if (!h5q_active) { glGenQueries(n, ids); return; }
    if (h5q_pool_take(H5Q_POOL_QUERY, n, ids)) return;
    h5q_args_glGenQueries *p = h5q_begin(h5q_run_glGenQueries, sizeof *p);
    p->n = n;
    p->ids = ids;
    h5q_end(p, 1);
}

typedef struct { GLsizei n; GLuint *renderbuffers;  } h5q_args_glGenRenderbuffers;
static void h5q_run_glGenRenderbuffers(void *data) { h5q_args_glGenRenderbuffers *p = data; glGenRenderbuffers(p->n, p->renderbuffers); }
static void h5q_glGenRenderbuffers(GLsizei n, GLuint *renderbuffers)
{
    if (!h5q_active) { glGenRenderbuffers(n, renderbuffers); return; }
    if (h5q_pool_take(H5Q_POOL_RENDERBUFFER, n, renderbuffers)) return;
    h5q_args_glGenRenderbuffers *p = h5q_begin(h5q_run_glGenRenderbuffers, sizeof *p);
    p->n = n;
    p->renderbuffers = renderbuffers;
    h5q_end(p, 1);
}

typedef struct { GLsizei count; GLuint *samplers;  } h5q_args_glGenSamplers;
static void h5q_run_glGenSamplers(void *data) { h5q_args_glGenSamplers *p = data; glGenSamplers(p->count, p->samplers); }
static void h5q_glGenSamplers(GLsizei count, GLuint *samplers)
{
    if (!h5q_active) { glGenSamplers(count, samplers); return; }
    if (h5q_pool_take(H5Q_POOL_SAMPLER, count, samplers)) return;
    h5q_args_glGenSamplers *p = h5q_begin(h5q_run_glGenSamplers, sizeof *p);
    p->count = count;
    p->samplers = samplers;
    h5q_end(p, 1);
}

typedef struct { GLsizei n; GLuint *textures;  } h5q_args_glGenTextures;
static void h5q_run_glGenTextures(void *data) { h5q_args_glGenTextures *p = data; glGenTextures(p->n, p->textures); }
static void h5q_glGenTextures(GLsizei n, GLuint *textures)
{
    if (!h5q_active) { glGenTextures(n, textures); return; }
    if (h5q_pool_take(H5Q_POOL_TEXTURE, n, textures)) return;
    h5q_args_glGenTextures *p = h5q_begin(h5q_run_glGenTextures, sizeof *p);
    p->n = n;
    p->textures = textures;
    h5q_end(p, 1);
}

typedef struct { GLsizei n; GLuint *arrays;  } h5q_args_glGenVertexArrays;
static void h5q_run_glGenVertexArrays(void *data) { h5q_args_glGenVertexArrays *p = data; glGenVertexArrays(p->n, p->arrays); }
static void h5q_glGenVertexArrays(GLsizei n, GLuint *arrays)
{
    if (!h5q_active) { glGenVertexArrays(n, arrays); return; }
    if (h5q_pool_take(H5Q_POOL_VAO, n, arrays)) return;
    h5q_args_glGenVertexArrays *p = h5q_begin(h5q_run_glGenVertexArrays, sizeof *p);
    p->n = n;
    p->arrays = arrays;
    h5q_end(p, 1);
}

typedef struct { GLenum target;  } h5q_args_glGenerateMipmap;
static void h5q_run_glGenerateMipmap(void *data) { h5q_args_glGenerateMipmap *p = data; glGenerateMipmap(p->target); }
static void h5q_glGenerateMipmap(GLenum target)
{
    if (!h5q_active) { glGenerateMipmap(target); return; }
    h5q_args_glGenerateMipmap *p = h5q_begin(h5q_run_glGenerateMipmap, sizeof *p);
    p->target = target;
    h5q_end(p, 0);
}

typedef struct { int unused; GLenum result; } h5q_args_glGetError;
static void h5q_run_glGetError(void *data) { h5q_args_glGetError *p = data; p->result = glGetError(); }
static GLenum h5q_glGetError(void)
{
    if (!h5q_active) { return glGetError();  }
    h5q_args_glGetError *p = h5q_begin(h5q_run_glGetError, sizeof *p);
    h5q_end(p, 1);
    return p->result;
}

typedef struct { GLenum pname; GLfloat *data;  } h5q_args_glGetFloatv;
static void h5q_run_glGetFloatv(void *data) { h5q_args_glGetFloatv *p = data; glGetFloatv(p->pname, p->data); }
static void h5q_glGetFloatv(GLenum pname, GLfloat *data)
{
    if (!h5q_active) { glGetFloatv(pname, data); return; }
    h5q_args_glGetFloatv *p = h5q_begin(h5q_run_glGetFloatv, sizeof *p);
    p->pname = pname;
    p->data = data;
    h5q_end(p, 1);
}

typedef struct { GLenum target; GLenum attachment; GLenum pname; GLint *params;  } h5q_args_glGetFramebufferAttachmentParameteriv;
static void h5q_run_glGetFramebufferAttachmentParameteriv(void *data) { h5q_args_glGetFramebufferAttachmentParameteriv *p = data; glGetFramebufferAttachmentParameteriv(p->target, p->attachment, p->pname, p->params); }
static void h5q_glGetFramebufferAttachmentParameteriv(GLenum target, GLenum attachment, GLenum pname, GLint *params)
{
    if (!h5q_active) { glGetFramebufferAttachmentParameteriv(target, attachment, pname, params); return; }
    h5q_args_glGetFramebufferAttachmentParameteriv *p = h5q_begin(h5q_run_glGetFramebufferAttachmentParameteriv, sizeof *p);
    p->target = target;
    p->attachment = attachment;
    p->pname = pname;
    p->params = params;
    h5q_end(p, 1);
}

typedef struct { GLenum pname; GLint *data;  } h5q_args_glGetIntegerv;
static void h5q_run_glGetIntegerv(void *data) { h5q_args_glGetIntegerv *p = data; glGetIntegerv(p->pname, p->data); }
static void h5q_glGetIntegerv(GLenum pname, GLint *data)
{
    if (!h5q_active) { glGetIntegerv(pname, data); return; }
    h5q_args_glGetIntegerv *p = h5q_begin(h5q_run_glGetIntegerv, sizeof *p);
    p->pname = pname;
    p->data = data;
    h5q_end(p, 1);
}

typedef struct { GLuint program; GLsizei bufSize; GLsizei *length; GLenum *binaryFormat; void *binary;  } h5q_args_glGetProgramBinary;
static void h5q_run_glGetProgramBinary(void *data) { h5q_args_glGetProgramBinary *p = data; glGetProgramBinary(p->program, p->bufSize, p->length, p->binaryFormat, p->binary); }
static void h5q_glGetProgramBinary(GLuint program, GLsizei bufSize, GLsizei *length, GLenum *binaryFormat, void *binary)
{
    if (!h5q_active) { glGetProgramBinary(program, bufSize, length, binaryFormat, binary); return; }
    h5q_args_glGetProgramBinary *p = h5q_begin(h5q_run_glGetProgramBinary, sizeof *p);
    p->program = program;
    p->bufSize = bufSize;
    p->length = length;
    p->binaryFormat = binaryFormat;
    p->binary = binary;
    h5q_end(p, 1);
}

typedef struct { GLuint program; GLsizei bufSize; GLsizei *length; GLchar *infoLog;  } h5q_args_glGetProgramInfoLog;
static void h5q_run_glGetProgramInfoLog(void *data) { h5q_args_glGetProgramInfoLog *p = data; glGetProgramInfoLog(p->program, p->bufSize, p->length, p->infoLog); }
static void h5q_glGetProgramInfoLog(GLuint program, GLsizei bufSize, GLsizei *length, GLchar *infoLog)
{
    if (!h5q_active) { glGetProgramInfoLog(program, bufSize, length, infoLog); return; }
    h5q_args_glGetProgramInfoLog *p = h5q_begin(h5q_run_glGetProgramInfoLog, sizeof *p);
    p->program = program;
    p->bufSize = bufSize;
    p->length = length;
    p->infoLog = infoLog;
    h5q_end(p, 1);
}

typedef struct { GLuint program; GLenum pname; GLint *params;  } h5q_args_glGetProgramiv;
static void h5q_run_glGetProgramiv(void *data) { h5q_args_glGetProgramiv *p = data; glGetProgramiv(p->program, p->pname, p->params); }
static void h5q_glGetProgramiv(GLuint program, GLenum pname, GLint *params)
{
    if (!h5q_active) { glGetProgramiv(program, pname, params); return; }
    h5q_args_glGetProgramiv *p = h5q_begin(h5q_run_glGetProgramiv, sizeof *p);
    p->program = program;
    p->pname = pname;
    p->params = params;
    h5q_end(p, 1);
}

typedef struct { GLuint id; GLenum pname; GLuint *params;  } h5q_args_glGetQueryObjectuiv;
static void h5q_run_glGetQueryObjectuiv(void *data) { h5q_args_glGetQueryObjectuiv *p = data; glGetQueryObjectuiv(p->id, p->pname, p->params); }
static void h5q_glGetQueryObjectuiv(GLuint id, GLenum pname, GLuint *params)
{
    if (!h5q_active) { glGetQueryObjectuiv(id, pname, params); return; }
    h5q_args_glGetQueryObjectuiv *p = h5q_begin(h5q_run_glGetQueryObjectuiv, sizeof *p);
    p->id = id;
    p->pname = pname;
    p->params = params;
    h5q_end(p, 1);
}

typedef struct { GLenum target; GLenum pname; GLint *params;  } h5q_args_glGetRenderbufferParameteriv;
static void h5q_run_glGetRenderbufferParameteriv(void *data) { h5q_args_glGetRenderbufferParameteriv *p = data; glGetRenderbufferParameteriv(p->target, p->pname, p->params); }
static void h5q_glGetRenderbufferParameteriv(GLenum target, GLenum pname, GLint *params)
{
    if (!h5q_active) { glGetRenderbufferParameteriv(target, pname, params); return; }
    h5q_args_glGetRenderbufferParameteriv *p = h5q_begin(h5q_run_glGetRenderbufferParameteriv, sizeof *p);
    p->target = target;
    p->pname = pname;
    p->params = params;
    h5q_end(p, 1);
}

typedef struct { GLuint shader; GLsizei bufSize; GLsizei *length; GLchar *infoLog;  } h5q_args_glGetShaderInfoLog;
static void h5q_run_glGetShaderInfoLog(void *data) { h5q_args_glGetShaderInfoLog *p = data; glGetShaderInfoLog(p->shader, p->bufSize, p->length, p->infoLog); }
static void h5q_glGetShaderInfoLog(GLuint shader, GLsizei bufSize, GLsizei *length, GLchar *infoLog)
{
    if (!h5q_active) { glGetShaderInfoLog(shader, bufSize, length, infoLog); return; }
    h5q_args_glGetShaderInfoLog *p = h5q_begin(h5q_run_glGetShaderInfoLog, sizeof *p);
    p->shader = shader;
    p->bufSize = bufSize;
    p->length = length;
    p->infoLog = infoLog;
    h5q_end(p, 1);
}

typedef struct { GLuint shader; GLenum pname; GLint *params;  } h5q_args_glGetShaderiv;
static void h5q_run_glGetShaderiv(void *data) { h5q_args_glGetShaderiv *p = data; glGetShaderiv(p->shader, p->pname, p->params); }
static void h5q_glGetShaderiv(GLuint shader, GLenum pname, GLint *params)
{
    if (!h5q_active) { glGetShaderiv(shader, pname, params); return; }
    h5q_args_glGetShaderiv *p = h5q_begin(h5q_run_glGetShaderiv, sizeof *p);
    p->shader = shader;
    p->pname = pname;
    p->params = params;
    h5q_end(p, 1);
}

typedef struct { GLenum name; const GLubyte * result; } h5q_args_glGetString;
static void h5q_run_glGetString(void *data) { h5q_args_glGetString *p = data; p->result = glGetString(p->name); }
static const GLubyte * h5q_glGetString(GLenum name)
{
    if (!h5q_active) { return glGetString(name);  }
    h5q_args_glGetString *p = h5q_begin(h5q_run_glGetString, sizeof *p);
    p->name = name;
    h5q_end(p, 1);
    return p->result;
}

typedef struct { GLenum name; GLuint index; const GLubyte * result; } h5q_args_glGetStringi;
static void h5q_run_glGetStringi(void *data) { h5q_args_glGetStringi *p = data; p->result = glGetStringi(p->name, p->index); }
static const GLubyte * h5q_glGetStringi(GLenum name, GLuint index)
{
    if (!h5q_active) { return glGetStringi(name, index);  }
    h5q_args_glGetStringi *p = h5q_begin(h5q_run_glGetStringi, sizeof *p);
    p->name = name;
    p->index = index;
    h5q_end(p, 1);
    return p->result;
}

typedef struct { GLuint program; const GLchar *name; GLint result; } h5q_args_glGetUniformLocation;
static void h5q_run_glGetUniformLocation(void *data) { h5q_args_glGetUniformLocation *p = data; p->result = glGetUniformLocation(p->program, p->name); }
static GLint h5q_glGetUniformLocation(GLuint program, const GLchar *name)
{
    if (!h5q_active) { return glGetUniformLocation(program, name);  }
    h5q_args_glGetUniformLocation *p = h5q_begin(h5q_run_glGetUniformLocation, sizeof *p);
    p->program = program;
    p->name = name;
    h5q_end(p, 1);
    return p->result;
}

typedef struct { GLenum target; GLsizei numAttachments; const GLenum *attachments;  } h5q_args_glInvalidateFramebuffer;
static void h5q_run_glInvalidateFramebuffer(void *data) { h5q_args_glInvalidateFramebuffer *p = data; glInvalidateFramebuffer(p->target, p->numAttachments, p->attachments); }
static void h5q_glInvalidateFramebuffer(GLenum target, GLsizei numAttachments, const GLenum *attachments)
{
    if (!h5q_active) { glInvalidateFramebuffer(target, numAttachments, attachments); return; }
    size_t extra = (size_t)(numAttachments * sizeof(GLenum));
    h5q_args_glInvalidateFramebuffer *p = h5q_begin(h5q_run_glInvalidateFramebuffer, sizeof *p + extra);
    p->target = target;
    p->numAttachments = numAttachments;
    p->attachments = attachments;
    if (extra) memcpy(p + 1, attachments, extra);
    p->attachments = (const void *)(p + 1);
    h5q_end(p, 0);
}

typedef struct { GLuint program;  } h5q_args_glLinkProgram;
static void h5q_run_glLinkProgram(void *data) { h5q_args_glLinkProgram *p = data; glLinkProgram(p->program); }
static void h5q_glLinkProgram(GLuint program)
{
    if (!h5q_active) { glLinkProgram(program); return; }
    h5q_args_glLinkProgram *p = h5q_begin(h5q_run_glLinkProgram, sizeof *p);
    p->program = program;
    h5q_end(p, 0);
}

typedef struct { GLenum target; GLintptr offset; GLsizeiptr length; GLbitfield access; void * result; } h5q_args_glMapBufferRange;
static void h5q_run_glMapBufferRange(void *data) { h5q_args_glMapBufferRange *p = data; p->result = glMapBufferRange(p->target, p->offset, p->length, p->access); }
static void * h5q_glMapBufferRange(GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access)
{
    if (!h5q_active) { return glMapBufferRange(target, offset, length, access);  }
    h5q_args_glMapBufferRange *p = h5q_begin(h5q_run_glMapBufferRange, sizeof *p);
    p->target = target;
    p->offset = offset;
    p->length = length;
    p->access = access;
    h5q_end(p, 1);
    return p->result;
}

typedef struct { GLenum pname; GLint param;  } h5q_args_glPixelStorei;
static void h5q_run_glPixelStorei(void *data) { h5q_args_glPixelStorei *p = data; glPixelStorei(p->pname, p->param); }
static void h5q_glPixelStorei(GLenum pname, GLint param)
{
    if (!h5q_active) { glPixelStorei(pname, param); return; }
    h5q_args_glPixelStorei *p = h5q_begin(h5q_run_glPixelStorei, sizeof *p);
    p->pname = pname;
    p->param = param;
    h5q_end(p, 0);
}

typedef struct { GLfloat factor; GLfloat units;  } h5q_args_glPolygonOffset;
static void h5q_run_glPolygonOffset(void *data) { h5q_args_glPolygonOffset *p = data; glPolygonOffset(p->factor, p->units); }
static void h5q_glPolygonOffset(GLfloat factor, GLfloat units)
{
    if (!h5q_active) { glPolygonOffset(factor, units); return; }
    h5q_args_glPolygonOffset *p = h5q_begin(h5q_run_glPolygonOffset, sizeof *p);
    p->factor = factor;
    p->units = units;
    h5q_end(p, 0);
}

typedef struct { GLuint program; GLenum binaryFormat; const void *binary; GLsizei length;  } h5q_args_glProgramBinary;
static void h5q_run_glProgramBinary(void *data) { h5q_args_glProgramBinary *p = data; glProgramBinary(p->program, p->binaryFormat, p->binary, p->length); }
static void h5q_glProgramBinary(GLuint program, GLenum binaryFormat, const void *binary, GLsizei length)
{
    if (!h5q_active) { glProgramBinary(program, binaryFormat, binary, length); return; }
    h5q_args_glProgramBinary *p = h5q_begin(h5q_run_glProgramBinary, sizeof *p);
    p->program = program;
    p->binaryFormat = binaryFormat;
    p->binary = binary;
    p->length = length;
    h5q_end(p, 1);
}

typedef struct { GLuint program; GLenum pname; GLint value;  } h5q_args_glProgramParameteri;
static void h5q_run_glProgramParameteri(void *data) { h5q_args_glProgramParameteri *p = data; glProgramParameteri(p->program, p->pname, p->value); }
static void h5q_glProgramParameteri(GLuint program, GLenum pname, GLint value)
{
    if (!h5q_active) { glProgramParameteri(program, pname, value); return; }
    h5q_args_glProgramParameteri *p = h5q_begin(h5q_run_glProgramParameteri, sizeof *p);
    p->program = program;
    p->pname = pname;
    p->value = value;
    h5q_end(p, 0);
}

typedef struct { GLenum src;  } h5q_args_glReadBuffer;
static void h5q_run_glReadBuffer(void *data) { h5q_args_glReadBuffer *p = data; glReadBuffer(p->src); }
static void h5q_glReadBuffer(GLenum src)
{
    if (!h5q_active) { glReadBuffer(src); return; }
    h5q_args_glReadBuffer *p = h5q_begin(h5q_run_glReadBuffer, sizeof *p);
    p->src = src;
    h5q_end(p, 0);
}

typedef struct { GLint x; GLint y; GLsizei width; GLsizei height; GLenum format; GLenum type; void *pixels;  } h5q_args_glReadPixels;
static void h5q_run_glReadPixels(void *data) { h5q_args_glReadPixels *p = data; glReadPixels(p->x, p->y, p->width, p->height, p->format, p->type, p->pixels); }
static void h5q_glReadPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, void *pixels)
{
    if (!h5q_active) { glReadPixels(x, y, width, height, format, type, pixels); return; }
    h5q_args_glReadPixels *p = h5q_begin(h5q_run_glReadPixels, sizeof *p);
    p->x = x;
    p->y = y;
    p->width = width;
    p->height = height;
    p->format = format;
    p->type = type;
    p->pixels = pixels;
    h5q_end(p, 1);
}

typedef struct { GLenum target; GLenum internalformat; GLsizei width; GLsizei height;  } h5q_args_glRenderbufferStorage;
static void h5q_run_glRenderbufferStorage(void *data) { h5q_args_glRenderbufferStorage *p = data; glRenderbufferStorage(p->target, p->internalformat, p->width, p->height); }
static void h5q_glRenderbufferStorage(GLenum target, GLenum internalformat, GLsizei width, GLsizei height)
{
    if (!h5q_active) { glRenderbufferStorage(target, internalformat, width, height); return; }
    h5q_args_glRenderbufferStorage *p = h5q_begin(h5q_run_glRenderbufferStorage, sizeof *p);
    p->target = target;
    p->internalformat = internalformat;
    p->width = width;
    p->height = height;
    h5q_end(p, 0);
}

typedef struct { GLuint sampler; GLenum pname; GLfloat param;  } h5q_args_glSamplerParameterf;
static void h5q_run_glSamplerParameterf(void *data) { h5q_args_glSamplerParameterf *p = data; glSamplerParameterf(p->sampler, p->pname, p->param); }
static void h5q_glSamplerParameterf(GLuint sampler, GLenum pname, GLfloat param)
{
    if (!h5q_active) { glSamplerParameterf(sampler, pname, param); return; }
    h5q_args_glSamplerParameterf *p = h5q_begin(h5q_run_glSamplerParameterf, sizeof *p);
    p->sampler = sampler;
    p->pname = pname;
    p->param = param;
    h5q_end(p, 0);
}

typedef struct { GLuint sampler; GLenum pname; GLint param;  } h5q_args_glSamplerParameteri;
static void h5q_run_glSamplerParameteri(void *data) { h5q_args_glSamplerParameteri *p = data; glSamplerParameteri(p->sampler, p->pname, p->param); }
static void h5q_glSamplerParameteri(GLuint sampler, GLenum pname, GLint param)
{
    if (!h5q_active) { glSamplerParameteri(sampler, pname, param); return; }
    h5q_args_glSamplerParameteri *p = h5q_begin(h5q_run_glSamplerParameteri, sizeof *p);
    p->sampler = sampler;
    p->pname = pname;
    p->param = param;
    h5q_end(p, 0);
}

typedef struct { GLint x; GLint y; GLsizei width; GLsizei height;  } h5q_args_glScissor;
static void h5q_run_glScissor(void *data) { h5q_args_glScissor *p = data; glScissor(p->x, p->y, p->width, p->height); }
static void h5q_glScissor(GLint x, GLint y, GLsizei width, GLsizei height)
{
    if (!h5q_active) { glScissor(x, y, width, height); return; }
    h5q_args_glScissor *p = h5q_begin(h5q_run_glScissor, sizeof *p);
    p->x = x;
    p->y = y;
    p->width = width;
    p->height = height;
    h5q_end(p, 0);
}

typedef struct { GLuint shader; GLsizei count; const GLchar *const*string; const GLint *length;  } h5q_args_glShaderSource;
static void h5q_run_glShaderSource(void *data) { h5q_args_glShaderSource *p = data; glShaderSource(p->shader, p->count, p->string, p->length); }
static void h5q_glShaderSource(GLuint shader, GLsizei count, const GLchar *const*string, const GLint *length)
{
    if (!h5q_active) { glShaderSource(shader, count, string, length); return; }
    h5q_args_glShaderSource *p = h5q_begin(h5q_run_glShaderSource, sizeof *p);
    p->shader = shader;
    p->count = count;
    p->string = string;
    p->length = length;
    h5q_end(p, 1);
}

typedef struct { GLenum face; GLenum func; GLint ref; GLuint mask;  } h5q_args_glStencilFuncSeparate;
static void h5q_run_glStencilFuncSeparate(void *data) { h5q_args_glStencilFuncSeparate *p = data; glStencilFuncSeparate(p->face, p->func, p->ref, p->mask); }
static void h5q_glStencilFuncSeparate(GLenum face, GLenum func, GLint ref, GLuint mask)
{
    if (!h5q_active) { glStencilFuncSeparate(face, func, ref, mask); return; }
    h5q_args_glStencilFuncSeparate *p = h5q_begin(h5q_run_glStencilFuncSeparate, sizeof *p);
    p->face = face;
    p->func = func;
    p->ref = ref;
    p->mask = mask;
    h5q_end(p, 0);
}

typedef struct { GLuint mask;  } h5q_args_glStencilMask;
static void h5q_run_glStencilMask(void *data) { h5q_args_glStencilMask *p = data; glStencilMask(p->mask); }
static void h5q_glStencilMask(GLuint mask)
{
    if (!h5q_active) { glStencilMask(mask); return; }
    h5q_args_glStencilMask *p = h5q_begin(h5q_run_glStencilMask, sizeof *p);
    p->mask = mask;
    h5q_end(p, 0);
}

typedef struct { GLenum face; GLenum sfail; GLenum dpfail; GLenum dppass;  } h5q_args_glStencilOpSeparate;
static void h5q_run_glStencilOpSeparate(void *data) { h5q_args_glStencilOpSeparate *p = data; glStencilOpSeparate(p->face, p->sfail, p->dpfail, p->dppass); }
static void h5q_glStencilOpSeparate(GLenum face, GLenum sfail, GLenum dpfail, GLenum dppass)
{
    if (!h5q_active) { glStencilOpSeparate(face, sfail, dpfail, dppass); return; }
    h5q_args_glStencilOpSeparate *p = h5q_begin(h5q_run_glStencilOpSeparate, sizeof *p);
    p->face = face;
    p->sfail = sfail;
    p->dpfail = dpfail;
    p->dppass = dppass;
    h5q_end(p, 0);
}

typedef struct { GLenum target; GLenum pname; GLint param;  } h5q_args_glTexParameteri;
static void h5q_run_glTexParameteri(void *data) { h5q_args_glTexParameteri *p = data; glTexParameteri(p->target, p->pname, p->param); }
static void h5q_glTexParameteri(GLenum target, GLenum pname, GLint param)
{
    if (!h5q_active) { glTexParameteri(target, pname, param); return; }
    h5q_args_glTexParameteri *p = h5q_begin(h5q_run_glTexParameteri, sizeof *p);
    p->target = target;
    p->pname = pname;
    p->param = param;
    h5q_end(p, 0);
}

typedef struct { GLenum target; GLsizei levels; GLenum internalformat; GLsizei width; GLsizei height;  } h5q_args_glTexStorage2D;
static void h5q_run_glTexStorage2D(void *data) { h5q_args_glTexStorage2D *p = data; glTexStorage2D(p->target, p->levels, p->internalformat, p->width, p->height); }
static void h5q_glTexStorage2D(GLenum target, GLsizei levels, GLenum internalformat, GLsizei width, GLsizei height)
{
    if (!h5q_active) { glTexStorage2D(target, levels, internalformat, width, height); return; }
    h5q_args_glTexStorage2D *p = h5q_begin(h5q_run_glTexStorage2D, sizeof *p);
    p->target = target;
    p->levels = levels;
    p->internalformat = internalformat;
    p->width = width;
    p->height = height;
    h5q_end(p, 0);
}

typedef struct { GLenum target; GLsizei levels; GLenum internalformat; GLsizei width; GLsizei height; GLsizei depth;  } h5q_args_glTexStorage3D;
static void h5q_run_glTexStorage3D(void *data) { h5q_args_glTexStorage3D *p = data; glTexStorage3D(p->target, p->levels, p->internalformat, p->width, p->height, p->depth); }
static void h5q_glTexStorage3D(GLenum target, GLsizei levels, GLenum internalformat, GLsizei width, GLsizei height, GLsizei depth)
{
    if (!h5q_active) { glTexStorage3D(target, levels, internalformat, width, height, depth); return; }
    h5q_args_glTexStorage3D *p = h5q_begin(h5q_run_glTexStorage3D, sizeof *p);
    p->target = target;
    p->levels = levels;
    p->internalformat = internalformat;
    p->width = width;
    p->height = height;
    p->depth = depth;
    h5q_end(p, 0);
}

typedef struct { GLenum target; GLint level; GLint xoffset; GLint yoffset; GLsizei width; GLsizei height; GLenum format; GLenum type; const void *pixels;  } h5q_args_glTexSubImage2D;
static void h5q_run_glTexSubImage2D(void *data) { h5q_args_glTexSubImage2D *p = data; glTexSubImage2D(p->target, p->level, p->xoffset, p->yoffset, p->width, p->height, p->format, p->type, p->pixels); }
static void h5q_glTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLenum type, const void *pixels)
{
    if (!h5q_active) { glTexSubImage2D(target, level, xoffset, yoffset, width, height, format, type, pixels); return; }
    h5q_args_glTexSubImage2D *p = h5q_begin(h5q_run_glTexSubImage2D, sizeof *p);
    p->target = target;
    p->level = level;
    p->xoffset = xoffset;
    p->yoffset = yoffset;
    p->width = width;
    p->height = height;
    p->format = format;
    p->type = type;
    p->pixels = pixels;
    h5q_end(p, 1);
}

typedef struct { GLenum target; GLint level; GLint xoffset; GLint yoffset; GLint zoffset; GLsizei width; GLsizei height; GLsizei depth; GLenum format; GLenum type; const void *pixels;  } h5q_args_glTexSubImage3D;
static void h5q_run_glTexSubImage3D(void *data) { h5q_args_glTexSubImage3D *p = data; glTexSubImage3D(p->target, p->level, p->xoffset, p->yoffset, p->zoffset, p->width, p->height, p->depth, p->format, p->type, p->pixels); }
static void h5q_glTexSubImage3D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type, const void *pixels)
{
    if (!h5q_active) { glTexSubImage3D(target, level, xoffset, yoffset, zoffset, width, height, depth, format, type, pixels); return; }
    h5q_args_glTexSubImage3D *p = h5q_begin(h5q_run_glTexSubImage3D, sizeof *p);
    p->target = target;
    p->level = level;
    p->xoffset = xoffset;
    p->yoffset = yoffset;
    p->zoffset = zoffset;
    p->width = width;
    p->height = height;
    p->depth = depth;
    p->format = format;
    p->type = type;
    p->pixels = pixels;
    h5q_end(p, 1);
}

typedef struct { GLint location; GLfloat v0;  } h5q_args_glUniform1f;
static void h5q_run_glUniform1f(void *data) { h5q_args_glUniform1f *p = data; glUniform1f(p->location, p->v0); }
static void h5q_glUniform1f(GLint location, GLfloat v0)
{
    if (!h5q_active) { glUniform1f(location, v0); return; }
    h5q_args_glUniform1f *p = h5q_begin(h5q_run_glUniform1f, sizeof *p);
    p->location = location;
    p->v0 = v0;
    h5q_end(p, 0);
}

typedef struct { GLint location; GLint v0;  } h5q_args_glUniform1i;
static void h5q_run_glUniform1i(void *data) { h5q_args_glUniform1i *p = data; glUniform1i(p->location, p->v0); }
static void h5q_glUniform1i(GLint location, GLint v0)
{
    if (!h5q_active) { glUniform1i(location, v0); return; }
    h5q_args_glUniform1i *p = h5q_begin(h5q_run_glUniform1i, sizeof *p);
    p->location = location;
    p->v0 = v0;
    h5q_end(p, 0);
}

typedef struct { GLint location; GLfloat v0; GLfloat v1;  } h5q_args_glUniform2f;
static void h5q_run_glUniform2f(void *data) { h5q_args_glUniform2f *p = data; glUniform2f(p->location, p->v0, p->v1); }
static void h5q_glUniform2f(GLint location, GLfloat v0, GLfloat v1)
{
    if (!h5q_active) { glUniform2f(location, v0, v1); return; }
    h5q_args_glUniform2f *p = h5q_begin(h5q_run_glUniform2f, sizeof *p);
    p->location = location;
    p->v0 = v0;
    p->v1 = v1;
    h5q_end(p, 0);
}

typedef struct { GLenum target; GLboolean result; } h5q_args_glUnmapBuffer;
static void h5q_run_glUnmapBuffer(void *data) { h5q_args_glUnmapBuffer *p = data; p->result = glUnmapBuffer(p->target); }
static GLboolean h5q_glUnmapBuffer(GLenum target)
{
    if (!h5q_active) { return glUnmapBuffer(target);  }
    h5q_args_glUnmapBuffer *p = h5q_begin(h5q_run_glUnmapBuffer, sizeof *p);
    p->target = target;
    h5q_end(p, 1);
    return p->result;
}

typedef struct { GLuint program;  } h5q_args_glUseProgram;
static void h5q_run_glUseProgram(void *data) { h5q_args_glUseProgram *p = data; glUseProgram(p->program); }
static void h5q_glUseProgram(GLuint program)
{
    if (!h5q_active) { glUseProgram(program); return; }
    h5q_args_glUseProgram *p = h5q_begin(h5q_run_glUseProgram, sizeof *p);
    p->program = program;
    h5q_end(p, 0);
}

typedef struct { GLuint index; GLfloat x; GLfloat y; GLfloat z; GLfloat w;  } h5q_args_glVertexAttrib4f;
static void h5q_run_glVertexAttrib4f(void *data) { h5q_args_glVertexAttrib4f *p = data; glVertexAttrib4f(p->index, p->x, p->y, p->z, p->w); }
static void h5q_glVertexAttrib4f(GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    if (!h5q_active) { glVertexAttrib4f(index, x, y, z, w); return; }
    h5q_args_glVertexAttrib4f *p = h5q_begin(h5q_run_glVertexAttrib4f, sizeof *p);
    p->index = index;
    p->x = x;
    p->y = y;
    p->z = z;
    p->w = w;
    h5q_end(p, 0);
}

typedef struct { GLuint index; GLint size; GLenum type; GLboolean normalized; GLsizei stride; const void *pointer;  } h5q_args_glVertexAttribPointer;
static void h5q_run_glVertexAttribPointer(void *data) { h5q_args_glVertexAttribPointer *p = data; glVertexAttribPointer(p->index, p->size, p->type, p->normalized, p->stride, p->pointer); }
static void h5q_glVertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void *pointer)
{
    if (!h5q_active) { glVertexAttribPointer(index, size, type, normalized, stride, pointer); return; }
    h5q_args_glVertexAttribPointer *p = h5q_begin(h5q_run_glVertexAttribPointer, sizeof *p);
    p->index = index;
    p->size = size;
    p->type = type;
    p->normalized = normalized;
    p->stride = stride;
    p->pointer = pointer;
    h5q_end(p, 0);
}

typedef struct { GLint x; GLint y; GLsizei width; GLsizei height;  } h5q_args_glViewport;
static void h5q_run_glViewport(void *data) { h5q_args_glViewport *p = data; glViewport(p->x, p->y, p->width, p->height); }
static void h5q_glViewport(GLint x, GLint y, GLsizei width, GLsizei height)
{
    if (!h5q_active) { glViewport(x, y, width, height); return; }
    h5q_args_glViewport *p = h5q_begin(h5q_run_glViewport, sizeof *p);
    p->x = x;
    p->y = y;
    p->width = width;
    p->height = height;
    h5q_end(p, 0);
}

typedef struct { h5r_buffer_storage_fn fn; GLenum target; GLsizeiptr size; const void *data; GLbitfield flags;  } h5q_args_h5q_buffer_storage;
static void h5q_run_h5q_buffer_storage(void *data) { h5q_args_h5q_buffer_storage *p = data; p->fn(p->target, p->size, p->data, p->flags); }
static void h5q_buffer_storage(h5r_buffer_storage_fn fn, GLenum target, GLsizeiptr size, const void *data, GLbitfield flags)
{
    if (!h5q_active) { fn(target, size, data, flags); return; }
    h5q_args_h5q_buffer_storage *p = h5q_begin(h5q_run_h5q_buffer_storage, sizeof *p);
    p->fn = fn;
    p->target = target;
    p->size = size;
    p->data = data;
    p->flags = flags;
    h5q_end(p, data != NULL);
}

typedef struct { h5r_fb_tex_ms_fn fn; GLenum target; GLenum attachment; GLenum textarget; GLuint texture; GLint level; GLsizei samples;  } h5q_args_h5q_fb_tex_ms;
static void h5q_run_h5q_fb_tex_ms(void *data) { h5q_args_h5q_fb_tex_ms *p = data; p->fn(p->target, p->attachment, p->textarget, p->texture, p->level, p->samples); }
static void h5q_fb_tex_ms(h5r_fb_tex_ms_fn fn, GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level, GLsizei samples)
{
    if (!h5q_active) { fn(target, attachment, textarget, texture, level, samples); return; }
    h5q_args_h5q_fb_tex_ms *p = h5q_begin(h5q_run_h5q_fb_tex_ms, sizeof *p);
    p->fn = fn;
    p->target = target;
    p->attachment = attachment;
    p->textarget = textarget;
    p->texture = texture;
    p->level = level;
    p->samples = samples;
    h5q_end(p, 0);
}

typedef struct { h5r_rb_ms_fn fn; GLenum target; GLsizei samples; GLenum internalformat; GLsizei width; GLsizei height;  } h5q_args_h5q_rb_ms;
static void h5q_run_h5q_rb_ms(void *data) { h5q_args_h5q_rb_ms *p = data; p->fn(p->target, p->samples, p->internalformat, p->width, p->height); }
static void h5q_rb_ms(h5r_rb_ms_fn fn, GLenum target, GLsizei samples, GLenum internalformat, GLsizei width, GLsizei height)
{
    if (!h5q_active) { fn(target, samples, internalformat, width, height); return; }
    h5q_args_h5q_rb_ms *p = h5q_begin(h5q_run_h5q_rb_ms, sizeof *p);
    p->fn = fn;
    p->target = target;
    p->samples = samples;
    p->internalformat = internalformat;
    p->width = width;
    p->height = height;
    h5q_end(p, 0);
}


/* Diagnostic reads have no caller-visible result. Check them in command order
 * without making each render pass wait for another CPU thread's reply. */
static void h5q_run_error(void *data)
{
    GLenum e = glGetError();
    static unsigned logged;
    if (e && logged++ < 40) void_log("[h5r-gl] GL error %04X at %s", e, (const char *)data);
}
static void h5q_check_error(const char *where)
{
    size_t bytes = strlen(where) + 1;
    void *p = h5q_begin(h5q_run_error, bytes);
    memcpy(p, where, bytes);
    h5q_end(p, 0);
}
/* Texture rows are owned by the caller only through Unlock. Copy before returning,
 * then let the worker upload beside the guest. Oversize uploads keep the sync path. */
typedef struct h5q_texture {
    GLenum target, format, type;
    GLint level, x, y;
    GLsizei w, h, depth;
    uint32_t compressed, bytes;
} h5q_texture;
static void h5q_run_texture(void *data)
{
    h5q_texture *p = data;
    if (p->compressed)
        glCompressedTexSubImage2D(p->target,p->level,p->x,p->y,p->w,p->h,p->format,(GLsizei)p->bytes,p+1);
    else if (p->target == GL_TEXTURE_3D)
        glTexSubImage3D(p->target,p->level,p->x,p->y,0,p->w,p->h,p->depth,p->format,p->type,p+1);
    else glTexSubImage2D(p->target,p->level,p->x,p->y,p->w,p->h,p->format,p->type,p+1);
    GLenum e = glGetError();
    static unsigned logged;
    if (e && logged++ < 24)
        void_log("[h5r-gl] GL error %04X uploading target %04X level %d at %d,%d %dx%dx%d, format %04X type %04X, %u bytes",
            e,p->target,p->level,p->x,p->y,p->w,p->h,p->depth,p->format,p->type,p->bytes);
}
static int h5q_upload(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLsizei depth,
    GLenum format, GLenum type, int compressed, uint64_t bytes, const void *data)
{
    if (!h5q_active || !data || bytes > H5Q_BYTES - 1024u) return 0;
    h5q_texture *p = h5q_begin(h5q_run_texture, sizeof *p + (size_t)bytes);
    *p = (h5q_texture){target,format,type,level,x,y,w,h,depth,(uint32_t)compressed,(uint32_t)bytes};
    memcpy(p+1,data,(size_t)bytes);
    h5q_end(p,0);
    return 1;
}
/* No image/backend/guest objects cross the queue: only immutable upload facts and
 * tight DXT block rows. The worker's expanded pixels never return to the producer. */
typedef struct h5q_dxt {
    GLenum target, internal;
    GLint level, x, y;
    uint32_t w, h, row;
    int conv, etc2;
    h5r_dxt_job *decode;
    const uint8_t *borrowed;       /* oversize only: synchronous reply protects lifetime */
} h5q_dxt;
static void h5q_run_dxt(void *data)
{
    h5q_dxt *p = data;
    const uint8_t *blocks = p->borrowed ? p->borrowed : (const uint8_t *)(p + 1);
    d3d_format f = {0};
    f.conv = p->conv; f.gl_bits = 32;
    void *rgba = NULL;
    size_t bytes = 0;
    const void *pixels = p->decode ? h5r_dxt_wait(p->decode) :
        d3d_format_convert(&f, blocks, p->w, p->h, p->row, &rgba, &bytes, 0);
    uint8_t *encoded = NULL;
    if (!pixels) goto failed;
    if (p->etc2) {
        size_t size = ((size_t)p->w + 3u) / 4u * (((size_t)p->h + 3u) / 4u) * 16u;
        encoded = (uint8_t *)malloc(size);
        if (!encoded || !h5r_store_etc2_rgba(pixels, p->w, p->h, p->w * 4u, encoded)) goto failed;
        glCompressedTexSubImage2D(p->target,p->level,p->x,p->y,p->w,p->h,p->internal,(GLsizei)size,encoded);
    } else {
        glTexSubImage2D(p->target,p->level,p->x,p->y,p->w,p->h,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
    }
    free(encoded);
    free(rgba);
    if (p->decode) h5r_dxt_release(p->decode);
    GLenum e = glGetError();
    static unsigned logged;
    if (e && logged++ < 24) void_log("[h5r-gl] GL error %04X uploading queued DXT level %d", e, p->level);
    return;
failed:
    free(encoded);
    free(rgba);
    if (p->decode) h5r_dxt_release(p->decode);
    void_log("[h5r-gl] queued DXT conversion failed (%ux%u level %d)", p->w, p->h, p->level);
}
static int h5q_upload_dxt(GLenum target, GLint level, GLint x, GLint y, uint32_t w, uint32_t h,
    int conv, int etc2, GLenum internal, const uint8_t *data, uint32_t pitch)
{
    if (!h5q_active) return 0;
    uint32_t row = (uint32_t)(((uint64_t)w + 3u) / 4u * (conv == CONV_DXT1 ? 8u : 16u));
    uint32_t rows = (uint32_t)(((uint64_t)h + 3u) / 4u);
    uint64_t bytes = (uint64_t)row * rows;
    /* A record larger than the ring borrows the caller's blocks until its reply.
     * Decode still runs on the worker. Include source padding in its pitch then. */
    h5r_dxt_job *decode = h5r_dxt_submit(conv,data,w,h,pitch,&h5q_creator_mask);
    int reply = !decode && bytes > H5Q_BYTES - 1024u;
    h5q_dxt *p = h5q_begin(h5q_run_dxt, sizeof *p + (reply || decode ? 0 : (size_t)bytes));
    *p = (h5q_dxt){target,internal,level,x,y,w,h,reply ? pitch : row,conv,etc2,decode,reply ? data : NULL};
    for (uint32_t r = 0; !reply && !decode && r < rows; ++r)
        memcpy((uint8_t *)(p + 1) + (size_t)r * row, data + (size_t)r * pitch, row);
    h5q_end(p, reply);
    static uint64_t dxt_uploads,dxt_async,dxt_borrowed;
    ++dxt_uploads;dxt_async+=decode!=NULL;dxt_borrowed+=reply!=0;
    if(void_verbose && (dxt_uploads<=4 || !(dxt_uploads&(dxt_uploads-1))))
        void_log("[dxt-queue] dxt_uploads %llu dxt_async %llu dxt_borrowed replies %llu ring bytes %llu size %ux%u",
            (unsigned long long)dxt_uploads,(unsigned long long)dxt_async,
            (unsigned long long)dxt_borrowed,(unsigned long long)(h5q_written-atomic_load_explicit(&h5q_tail,memory_order_acquire)),w,h);
    if (decode) h5q_publish(); /* start GL consumption while later textures decode */
    return 1;
}


#define eglChooseConfig h5q_eglChooseConfig
#define eglCreateContext h5q_eglCreateContext
#define eglCreatePbufferSurface h5q_eglCreatePbufferSurface
#define eglCreateWindowSurface h5q_eglCreateWindowSurface
#define eglDestroyContext h5q_eglDestroyContext
#define eglDestroySurface h5q_eglDestroySurface
#define eglGetCurrentContext h5q_eglGetCurrentContext
#define eglGetDisplay h5q_eglGetDisplay
#define eglGetError h5q_eglGetError
#define eglGetProcAddress h5q_eglGetProcAddress
#define eglInitialize h5q_eglInitialize
#define eglMakeCurrent h5q_eglMakeCurrent
#define eglSwapBuffers h5q_eglSwapBuffers
#define eglSwapInterval h5q_eglSwapInterval
#define glActiveTexture h5q_glActiveTexture
#define glAttachShader h5q_glAttachShader
#define glBeginQuery h5q_glBeginQuery
#define glBindBuffer h5q_glBindBuffer
#define glBindBufferRange h5q_glBindBufferRange
#define glBindFramebuffer h5q_glBindFramebuffer
#define glBindRenderbuffer h5q_glBindRenderbuffer
#define glBindSampler h5q_glBindSampler
#define glBindTexture h5q_glBindTexture
#define glBindVertexArray h5q_glBindVertexArray
#define glBlendColor h5q_glBlendColor
#define glBlendEquationSeparate h5q_glBlendEquationSeparate
#define glBlendFuncSeparate h5q_glBlendFuncSeparate
#define glBlitFramebuffer h5q_glBlitFramebuffer
#define glBufferData h5q_glBufferData
#define glBufferSubData h5q_glBufferSubData
#define glCheckFramebufferStatus h5q_glCheckFramebufferStatus
#define glClear h5q_glClear
#define glClearColor h5q_glClearColor
#define glClearDepthf h5q_glClearDepthf
#define glClearStencil h5q_glClearStencil
#define glClientWaitSync h5q_glClientWaitSync
#define glColorMask h5q_glColorMask
#define glCompileShader h5q_glCompileShader
#define glCompressedTexSubImage2D h5q_glCompressedTexSubImage2D
#define glCreateProgram h5q_glCreateProgram
#define glCreateShader h5q_glCreateShader
#define glCullFace h5q_glCullFace
#define glDeleteBuffers h5q_glDeleteBuffers
#define glDeleteFramebuffers h5q_glDeleteFramebuffers
#define glDeleteProgram h5q_glDeleteProgram
#define glDeleteQueries h5q_glDeleteQueries
#define glDeleteRenderbuffers h5q_glDeleteRenderbuffers
#define glDeleteSamplers h5q_glDeleteSamplers
#define glDeleteShader h5q_glDeleteShader
#define glDeleteSync h5q_glDeleteSync
#define glDeleteTextures h5q_glDeleteTextures
#define glDeleteVertexArrays h5q_glDeleteVertexArrays
#define glDepthFunc h5q_glDepthFunc
#define glDepthMask h5q_glDepthMask
#define glDepthRangef h5q_glDepthRangef
#define glDisable h5q_glDisable
#define glDisableVertexAttribArray h5q_glDisableVertexAttribArray
#define glDrawArrays h5q_glDrawArrays
#define glDrawBuffers h5q_glDrawBuffers
#define glDrawElements h5q_glDrawElements
#define glDrawElementsBaseVertex h5q_glDrawElementsBaseVertex
#define glDrawRangeElements h5q_glDrawRangeElements
#define glDrawRangeElementsBaseVertex h5q_glDrawRangeElementsBaseVertex
#define glEnable h5q_glEnable
#define glEnableVertexAttribArray h5q_glEnableVertexAttribArray
#define glEndQuery h5q_glEndQuery
#define glFenceSync h5q_glFenceSync
#define glFinish h5q_glFinish
#define glFlush h5q_glFlush
#define glFramebufferRenderbuffer h5q_glFramebufferRenderbuffer
#define glFramebufferTexture2D h5q_glFramebufferTexture2D
#define glGenBuffers h5q_glGenBuffers
#define glGenFramebuffers h5q_glGenFramebuffers
#define glGenQueries h5q_glGenQueries
#define glGenRenderbuffers h5q_glGenRenderbuffers
#define glGenSamplers h5q_glGenSamplers
#define glGenTextures h5q_glGenTextures
#define glGenVertexArrays h5q_glGenVertexArrays
#define glGenerateMipmap h5q_glGenerateMipmap
#define glGetError h5q_glGetError
#define glGetFloatv h5q_glGetFloatv
#define glGetFramebufferAttachmentParameteriv h5q_glGetFramebufferAttachmentParameteriv
#define glGetIntegerv h5q_glGetIntegerv
#define glGetProgramBinary h5q_glGetProgramBinary
#define glGetProgramInfoLog h5q_glGetProgramInfoLog
#define glGetProgramiv h5q_glGetProgramiv
#define glGetQueryObjectuiv h5q_glGetQueryObjectuiv
#define glGetRenderbufferParameteriv h5q_glGetRenderbufferParameteriv
#define glGetShaderInfoLog h5q_glGetShaderInfoLog
#define glGetShaderiv h5q_glGetShaderiv
#define glGetString h5q_glGetString
#define glGetStringi h5q_glGetStringi
#define glGetUniformLocation h5q_glGetUniformLocation
#define glInvalidateFramebuffer h5q_glInvalidateFramebuffer
#define glLinkProgram h5q_glLinkProgram
#define glMapBufferRange h5q_glMapBufferRange
#define glPixelStorei h5q_glPixelStorei
#define glPolygonOffset h5q_glPolygonOffset
#define glProgramBinary h5q_glProgramBinary
#define glProgramParameteri h5q_glProgramParameteri
#define glReadBuffer h5q_glReadBuffer
#define glReadPixels h5q_glReadPixels
#define glRenderbufferStorage h5q_glRenderbufferStorage
#define glSamplerParameterf h5q_glSamplerParameterf
#define glSamplerParameteri h5q_glSamplerParameteri
#define glScissor h5q_glScissor
#define glShaderSource h5q_glShaderSource
#define glStencilFuncSeparate h5q_glStencilFuncSeparate
#define glStencilMask h5q_glStencilMask
#define glStencilOpSeparate h5q_glStencilOpSeparate
#define glTexParameteri h5q_glTexParameteri
#define glTexStorage2D h5q_glTexStorage2D
#define glTexStorage3D h5q_glTexStorage3D
#define glTexSubImage2D h5q_glTexSubImage2D
#define glTexSubImage3D h5q_glTexSubImage3D
#define glUniform1f h5q_glUniform1f
#define glUniform1i h5q_glUniform1i
#define glUniform2f h5q_glUniform2f
#define glUnmapBuffer h5q_glUnmapBuffer
#define glUseProgram h5q_glUseProgram
#define glVertexAttrib4f h5q_glVertexAttrib4f
#define glVertexAttribPointer h5q_glVertexAttribPointer
#define glViewport h5q_glViewport

#endif /* !H5Q_BACKEND_ONLY */
