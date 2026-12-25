"""Generate the GLES driver-call proxies from the NDK prototypes; --check verifies drift.

eglSwapBuffers keeps the one-frame async reply. The ring core is the submit thread, affinity and swap retire.
"""
from pathlib import Path
import re, argparse
from android_tools import NDK as ANDROID_NDK
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--check", action="store_true")
cli_args = parser.parse_args()

WT = Path(__file__).resolve().parents[1]
NDK = ANDROID_NDK / 'toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/include'
source = (WT/'android/render/h5r_gles.c').read_text()
source += (WT/'android/render/h5r_gl_program_cache.h').read_text()
source += (WT/'android/render/h5r_gles_async.h').read_text()
names = sorted(set(re.findall(r'\b((?:gl|egl)[A-Z]\w*)\s*\(', source)))
headers = '\n'.join((NDK/p).read_text() for p in ('GLES3/gl32.h','EGL/egl.h'))
protos = {m[1]:(m[0].strip(),m[2].strip()) for m in re.findall(r'(?:GL_APICALL|EGLAPI)\s+(.+?)\s*(?:GL_APIENTRY|EGLAPIENTRY)\s+(\w+)\s*\(([^;]*?)\);',headers)}
core = r'''/* Single-producer driver command ring. The guest owns all renderer/guest state;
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
'''

extensions = {
    'h5q_buffer_storage': ('void','h5r_buffer_storage_fn fn, GLenum target, GLsizeiptr size, const void *data, GLbitfield flags'),
    'h5q_fb_tex_ms': ('void','h5r_fb_tex_ms_fn fn, GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level, GLsizei samples'),
    'h5q_rb_ms': ('void','h5r_rb_ms_fn fn, GLenum target, GLsizei samples, GLenum internalformat, GLsizei width, GLsizei height'),
}
protos.update(extensions)
copy_inputs = {'glInvalidateFramebuffer':('attachments','numAttachments * sizeof(GLenum)'),
               'glDrawBuffers':('bufs','n * sizeof(GLenum)'),
               'glDeleteBuffers':('buffers','n * sizeof(GLuint)'),
               'glDeleteTextures':('textures','n * sizeof(GLuint)'),
               'glDeleteFramebuffers':('framebuffers','n * sizeof(GLuint)'),
               'glDeleteRenderbuffers':('renderbuffers','n * sizeof(GLuint)'),
               'glDeleteQueries':('ids','n * sizeof(GLuint)')}
custom_wrappers = {
    'eglSwapBuffers': r'''typedef struct { EGLDisplay dpy; EGLSurface surface; h5r_frame_slot frame; EGLBoolean result; } h5q_args_eglSwapBuffers;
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
}''',
}
wrappers=[]; defines=[]
name_pools = {'glGenTextures': 'TEXTURE', 'glGenBuffers': 'BUFFER',
              'glGenFramebuffers': 'FRAMEBUFFER', 'glGenRenderbuffers': 'RENDERBUFFER',
              'glGenSamplers': 'SAMPLER', 'glGenQueries': 'QUERY', 'glGenVertexArrays': 'VAO'}
for name in names + list(extensions):
    if name in custom_wrappers:
        wrappers.append(custom_wrappers[name])
        if name not in extensions: defines.append(f'#define {name} h5q_{name}')
        continue
    ret,args = protos[name]
    declarations=[]; fields=[]
    if args != 'void':
        for arg in args.split(','):
            arg=arg.strip(); m=re.search(r'(\w+)$',arg); assert m,(name,arg)
            declarations.append(arg);fields.append(m[1])
    call_args=', '.join('p->'+f for f in fields)
    real_name='p->fn' if name in extensions else name
    actual_args=', '.join('p->'+f for f in fields if not (name in extensions and f=='fn'))
    inline_args=', '.join(f for f in fields if not (name in extensions and f=='fn'))
    inline_name='fn' if name in extensions else name
    callback = f'{real_name}({actual_args})'
    reply=name == 'glFinish' or ret != 'void' or (any('*' in arg for arg in declarations) and name not in copy_inputs and name not in ('glDrawElements','glDrawElementsBaseVertex','glDrawRangeElements','glDrawRangeElementsBaseVertex','glVertexAttribPointer'))
    wrapper_name=name if name in extensions else 'h5q_'+name
    scoped = name in ('eglInitialize', 'eglCreateContext')
    if scoped:
        callback = ('void_native_worker_affinity_begin(); p->result = ' + callback +
                    '; void_native_worker_affinity_end()')
        inline_call = (f'void_native_worker_affinity_begin(); {ret} result = {inline_name}({inline_args}); '
                       'void_native_worker_affinity_end(); return result;')
    else:
        inline_call = f'{"return " if ret != "void" else ""}{inline_name}({inline_args}); {"return;" if ret == "void" else ""}'
    timed = name in ('glDrawElements', 'glDrawElementsBaseVertex', 'glDrawRangeElements', 'glDrawRangeElementsBaseVertex')
    timing_fields = ' unsigned geometry_kind, geometry_span;' if timed else ''
    run_body = f'{"p->result = " if ret != "void" and not scoped else ""}{callback};'
    if timed:
        # A separate begin/end command can include queue starvation. Put both
        # clocks in the driver callback and snapshot classification by value.
        run_body = (f'uint64_t started = p->geometry_kind ? h5q_geometry_cpu_ns() : 0; {callback}; '
                    'if (p->geometry_kind) h5q_geometry_record(p->geometry_kind, (unsigned)p->count, '
                    'p->geometry_span, h5q_geometry_cpu_ns() - started);')
        inline_call = (f'unsigned kind = h5q_geometry_draw_kind, span = h5q_geometry_draw_span; '
                       f'uint64_t started = kind ? h5q_geometry_cpu_ns() : 0; {inline_name}({inline_args}); '
                       'if (kind) h5q_geometry_record(kind, (unsigned)count, span, h5q_geometry_cpu_ns() - started); return;')
    body=[f'typedef struct {{ {"; ".join(declarations) + ";" if declarations else "int unused;"} {ret+" result;" if ret != "void" else ""}{timing_fields} }} h5q_args_{name};',
          f'static void h5q_run_{name}(void *data) {{ h5q_args_{name} *p = data; {run_body} }}',
          f'static {ret} {wrapper_name}({args})', '{',
          f'    if (!h5q_active) {{ {inline_call} }}']
    if name in name_pools:
        body += [f'    if (h5q_pool_take(H5Q_POOL_{name_pools[name]}, {fields[0]}, {fields[1]})) return;']
    extra = copy_inputs.get(name)
    if extra: body += [f'    size_t extra = (size_t)({extra[1]});']
    body += [f'    h5q_args_{name} *p = h5q_begin(h5q_run_{name}, sizeof *p'+(' + extra' if extra else '')+');']
    body += [f'    p->{f} = {f};' for f in fields]
    if timed:
        body += ['    p->geometry_kind = h5q_geometry_draw_kind;', '    p->geometry_span = h5q_geometry_draw_span;']
    if extra: body += [f'    if (extra) memcpy(p + 1, {extra[0]}, extra);', f'    p->{extra[0]} = (const void *)(p + 1);']
    if name in ('glBufferData', 'h5q_buffer_storage'):
        # Null storage allocation owns no caller memory. Non-null uploads keep
        # the borrowed-pointer reply; persistent mapping still replies itself.
        body += ['    h5q_end(p, data != NULL);']
    else:
        body += [f'    h5q_end(p, {int(reply)});']
    if name == 'glFlush': body += ['    h5q_publish();']
    if ret != 'void': body += ['    return p->result;']
    body += ['}']
    wrappers.append('\n'.join(body))
    if name not in extensions: defines.append(f'#define {name} {wrapper_name}')
extra_functions = r'''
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
'''
out=WT/'android/render/h5r_gles_submit.h'
text=core+'\n\n#ifndef H5Q_BACKEND_ONLY\n#include "h5r_gles_event_wait.h"\n#include "h5r_gles_async.h"\n\n'+'\n\n'.join(wrappers)+'\n\n'+extra_functions+'\n\n'+'\n'.join(defines)+'\n\n#endif /* !H5Q_BACKEND_ONLY */\n'
if cli_args.check:
    if out.read_text(encoding='utf8')!=text:raise SystemExit('GLES submit proxies are stale')
    print('GLES submit proxies match',len(names),'GL/EGL calls')
else:
    out.write_text(text,encoding='utf8',newline='\n')
    print(out,len(names),'GL/EGL wrappers')
