/* Native audio output for FMOD 3.75's software mixer (all editions).
 *
 * Transferred from BioShock (bioshock/android/host/audio_native.c), which took
 * it over from The Sims 2 (the_sims_2/android/host/audio.c, 20 November 2026;
 * wiki note 25). Heroes V's producer is FMOD's own software mixer thread,
 * whose body fmod_output.c replaces: FMOD mixes one block on demand and the
 * producer resamples it into the FIFO.
 *
 * The producer writes interleaved stereo PCM16 into a FIFO in guest memory
 * (void_audio_want/region/commit) and the data callback of an AAudio stream
 * drains it: no DirectSound emulation, no second mixer and no mixer tick.
 *
 * The producer sleeps, with the guest machine released, until the callback
 * leaves the FIFO below its low-water mark, then renders to the high-water
 * mark, one 10 ms tick higher. The low-water mark is one device burst plus a
 * margin for the producer's wake-up, its wait for the machine and the render:
 * a FIFO underrun widens the margin at once by how late the producer was, and
 * every 10 s without one halve its distance to what the producer's answers
 * need. The callback only copies PCM, posts a semaphore and notes the time.
 *
 * Between renders the producer runs the stream's life: (re)open with a 20 ms
 * to 2 s backoff, pause epochs (a fresh stream after the background, with the
 * FIFO kept), route changes reported by the error callback, a watchdog for a
 * callback that stopped coming (a low-latency stream that stalls twice is
 * reopened in the normal performance mode until the route changes), device
 * underruns (one more burst of device buffer). Without a stream a null sink
 * consumes the FIFO at the output rate, so the game's audio clock keeps
 * running; while the activity is paused nothing is consumed or rendered.
 *
 * Heroes V differences: the default is the normal (server-mixed) performance
 * mode (wiki note 13, A2); debug.homm5.audio=lowlatency asks for low latency
 * first. The app's minimum is API 26, so the API 28 builder calls are looked up
 * at run time and the producer waits on sem_timedwait (CLOCK_REALTIME).
 *
 * <userdata>/audio_fault, read at most once a second, injects failures for
 * testing: "disconnect [n]" (the next n streams lose their route),
 * "unavailable [n]" (the next n opens fail) or "stall [n]" (the next n
 * streams stop calling back). The file is removed; where it cannot be, the
 * same text does not apply again. */
#define _GNU_SOURCE
#include "host.h"
#include "audio_native.h"
#include "perf_diag.h"

#include <dlfcn.h>
#include <errno.h>
#include <math.h>
#include <semaphore.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#ifdef VOID_ANDROID_APP
#include <aaudio/AAudio.h>
#endif

/* Keep the normal output's ~40 ms burst plus a 250 ms loading reserve below
 * the half-FIFO watermark cap. The smaller ring capped the low mark at
 * ~160 ms (~120 ms beyond the burst), below a measured 162 ms load stall. */
#define FIFO_FRAMES 32768u                   /* 683 ms capacity; play watermarks are unchanged */
#define FIFO_MASK (FIFO_FRAMES - 1u)
#define BLOCK 16u                            /* producers render whole 16-frame blocks */
#define RETRY_FIRST_NS 20000000LL
#define RETRY_MAX_NS 2000000000LL
#define HEALTHY_NS 1000000000LL              /* a stream that lasts this long resets the backoff */
#define FIRST_CALLBACK_NS 500000000LL        /* a started stream calls back by then, */
#define CALLBACK_GAP_NS 250000000LL          /* and then at least this often */
/* A new stream's first callbacks drain its prefill before the producer's first
 * answer, and the server can run dry before the first callback: their gaps and
 * device underruns are the start's, not lateness to answer for. */
#define START_GRACE_NS 200000000LL
#define LOW_LATENCY_STALLS 2
/* The floor the margin relaxes to. BioShock's 6 ms let a quiet minute forget what a new
 * day's autosave needs on the test tablet (a 48 ms answer: one 6 ms gap in the normal mode). */
#define MARGIN_FIRST_MS 20u
/* Heroes V's producer waits up to ~17 ms for the machine while the menu loads
 * (the test tablet, low latency): start where its steady state settles, not at the floor. */
#define MARGIN_START_MS 24u
#define MARGIN_LOADING_MS 250u
#define LOADING_PRESENTS 4u
#define MARGIN_MAX_MS 250u                   /* a level load can keep the machine 200 ms */
#define LATENCY_POLL_NS 100000000LL
#define SUMMARY_NS 10000000000LL

/* ------------------------------------------------------------- logging */
/* The producer reports; only the log thread touches storage, so a slow write
 * to the profile's storage never delays an answer to the callback. */
#define AUDIO_LOG_LINE_BYTES 640
#define AUDIO_LOG_QUEUE_COUNT 32

static char audio_log_queue[AUDIO_LOG_QUEUE_COUNT][AUDIO_LOG_LINE_BYTES];
static _Atomic unsigned audio_log_head, audio_log_tail;
static sem_t audio_log_ready;
static _Atomic int audio_log_state;          /* 0 none, 1 starting, 2 running, 3 failed */

static void *audio_log_worker(void *unused)
{
    (void)unused;
    for (;;) {
        if (sem_wait(&audio_log_ready)) {
            if (errno == EINTR) continue;
            return NULL;
        }
        unsigned tail = atomic_load_explicit(&audio_log_tail, memory_order_relaxed);
        if (tail == atomic_load_explicit(&audio_log_head, memory_order_acquire)) continue;
        void_log("%s", audio_log_queue[tail % AUDIO_LOG_QUEUE_COUNT]);
        atomic_store_explicit(&audio_log_tail, tail + 1, memory_order_release);
    }
}

static void audio_log_start(void)
{
    int expected = 0;
    if (!atomic_compare_exchange_strong(&audio_log_state, &expected, 1)) return;
    pthread_t worker;
    void_native_worker_affinity_begin();
    int create_failed = sem_init(&audio_log_ready, 0, 0) || pthread_create(&worker, NULL, audio_log_worker, NULL);
    void_native_worker_affinity_end();
    if (create_failed) {
        atomic_store(&audio_log_state, 3);
        void_log("[aaudio] diagnostic worker failed: %d", errno);
        return;
    }
    pthread_setname_np(worker, "audio log");
    pthread_detach(worker);
    atomic_store(&audio_log_state, 2);
}

static void audio_log_enqueue(const char *line)
{
    if (atomic_load(&audio_log_state) != 2) { void_log("%s", line); return; }
    unsigned head = atomic_load_explicit(&audio_log_head, memory_order_relaxed);
    if (head - atomic_load_explicit(&audio_log_tail, memory_order_acquire) >= AUDIO_LOG_QUEUE_COUNT) return;
    snprintf(audio_log_queue[head % AUDIO_LOG_QUEUE_COUNT], AUDIO_LOG_LINE_BYTES, "%s", line);
    atomic_store_explicit(&audio_log_head, head + 1, memory_order_release);
    sem_post(&audio_log_ready);
}

__attribute__((format(printf, 1, 2)))
void void_audio_log(const char *format, ...)
{
    char line[AUDIO_LOG_LINE_BYTES];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof line, format, args);
    va_end(args);
    audio_log_enqueue(line);
}
#define audio_log_message void_audio_log

/* Stream losses and returns, at most 8 lines in 10 s. */
static int64_t log_window;
static unsigned log_count;

static int audio_may_log(int64_t now)
{
    if (!log_window || now - log_window >= 10000000000LL) {
        if (log_count > 8) audio_log_message("[aaudio] %u more loss/return lines suppressed", log_count - 8);
        log_window = now;
        log_count = 0;
    }
    return ++log_count <= 8;
}

/* ------------------------------------------------------------- the FIFO */
static uint32_t fifo_va;                     /* FIFO_FRAMES stereo int16 frames in guest memory */
static uint32_t out_rate;                    /* frames per second of the FIFO and the stream */
static _Atomic uint64_t fifo_in, fifo_out;   /* frames committed / consumed */
static _Atomic uint32_t low_water, high_water;
/* Written by the game thread under the guest machine, read by the producer. */
static _Atomic unsigned loading_presents;
static _Atomic int demand_armed;             /* the producer sleeps and wants a post */
static sem_t demand;
static _Atomic int demand_ready;
static _Atomic int active;                   /* between void_audio_open and void_audio_close */
static _Atomic int primed;                   /* the producer delivered since the stream's start grace */
static _Atomic int64_t grace_until;          /* the current stream's START_GRACE_NS */
static _Atomic uint32_t underruns, underrun_frames;   /* callbacks the FIFO could not fill */
static _Atomic int64_t demand_posted_ns;     /* when the callback last woke the producer */
static _Atomic uint32_t device_queue;        /* frames in the stream, not yet presented */
static int want_low_latency;                 /* debug.homm5.audio=lowlatency */
static _Atomic int urgency = 1;              /* debug.homm5.audio_urgent=0 turns it off */
static _Atomic uint32_t pokes;               /* the urgency thread's pokes in the summary window */
/* The age of the mix when it is heard (the [latency] line). Each FIFO block
 * remembers when FMOD committed it; each callback records which stream frame
 * its first FIFO frame became; the producer turns these into ages with the
 * stream's presentation timestamp. */
#define AGE_RING 256u
#define AGE_MAX_US 2000000
#define AGE_BINS (AGE_MAX_US / 1000u + 1u)   /* every accepted age has a 1 ms upper bound */
static int64_t fifo_made_ns[FIFO_FRAMES / BLOCK];
static struct { int64_t frame, made; } age_ring[AGE_RING];
static _Atomic uint32_t age_head;            /* written by the callback */
static uint32_t age_tail;                    /* read by the producer */
static int64_t stream_frames;                /* the callback's frames since the stream started */
static uint32_t age_hist[AGE_BINS], age_count, age_max_us;
static double age_sum_ms;

static uint32_t fifo_level(void)
{
    uint64_t out = atomic_load_explicit(&fifo_out, memory_order_acquire);
    return (uint32_t)(atomic_load_explicit(&fifo_in, memory_order_acquire) - out);
}

/* The consumer: up to `frames` frames into `out` (NULL: drop them), silence
 * after what the FIFO holds; wakes the producer below the low-water mark. */
static uint32_t fifo_consume(int16_t *out, uint32_t frames, int wake)
{
    uint64_t at = atomic_load_explicit(&fifo_out, memory_order_relaxed);
    uint64_t level = atomic_load_explicit(&fifo_in, memory_order_acquire) - at;
    uint32_t n = level < frames ? (uint32_t)level : frames;
    if (out) {
        const uint32_t *ring = (const uint32_t *)GPTR(fifo_va);
        uint32_t index = (uint32_t)at & FIFO_MASK;
        uint32_t first = FIFO_FRAMES - index < n ? FIFO_FRAMES - index : n;
        memcpy(out, ring + index, (size_t)first * 4u);
        memcpy(out + 2u * first, ring, (size_t)(n - first) * 4u);
        if (n < frames) memset(out + 2u * n, 0, (size_t)(frames - n) * 4u);
        if (n < frames && atomic_load_explicit(&primed, memory_order_relaxed)) {
            atomic_fetch_add_explicit(&underruns, 1, memory_order_relaxed);
            atomic_fetch_add_explicit(&underrun_frames, frames - n, memory_order_relaxed);
        }
    }
    atomic_store_explicit(&fifo_out, at + n, memory_order_release);
    if (wake && level - n < atomic_load_explicit(&low_water, memory_order_relaxed) &&
        atomic_exchange_explicit(&demand_armed, 0, memory_order_acq_rel)) {
        atomic_store_explicit(&demand_posted_ns, (int64_t)void_monotonic_ns(), memory_order_relaxed);
        sem_post(&demand);
    }
    return n;
}

/* --------------------------------------------------- the producer's side */
static uint32_t burst_frames;                /* the stream's burst, a mixer tick without one */
/* The producer's answer time the low-water mark allows beyond a burst: what
 * it learns outlives the game's own close and reopen of its sound system. */
static uint32_t margin_us = MARGIN_START_MS * 1000u;
static int loading_margin;
static uint32_t seen_underruns, seen_underrun_frames;
static uint32_t last_response_us;            /* the latest fill that answered a post */
static int64_t null_anchor, summary_at;
static __thread int64_t priority_at;         /* the game can restart its sound thread */
static uint32_t errors;                      /* failed opens, lost routes and stalls */
/* The summary's window: PCM the game committed and the producer's answers to
 * the callback: its wake-up, its wait for the machine and the render (when the
 * producer woke, took the machine, began the fill). */
static int stat_peak;
static double stat_sum;
static int64_t stat_dc[2];                   /* sums per channel: a constant offset shows as their mean */
static uint64_t stat_frames;
static uint32_t stat_renders, stat_underruns, stat_underrun_frames;
static uint32_t stat_response_us, stat_wake_us, stat_machine_us, stat_lock_us, stat_render_us;
static int32_t stat_xruns;
static int64_t woke_ns, machine_ns, fill_ns;
/* With the perf-diag flag the runtime names the thread whose hold overlapped a wait most. */
static uint64_t stat_holder_wait_ns;
static int stat_holder_tid;

static void stat_max_us(uint32_t *max, int64_t ns)
{
    int64_t us = ns > 0 ? ns / 1000 : 0;
    if (us > (int64_t)*max) *max = us > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)us;
}

static void set_watermarks(void)
{
    uint32_t tick = out_rate / 100u / BLOCK * BLOCK;
    if (!tick) tick = BLOCK;
    uint32_t target_us = margin_us;
    if (loading_margin && target_us < MARGIN_LOADING_MS * 1000u)
        target_us = MARGIN_LOADING_MS * 1000u;
    uint32_t margin = (uint32_t)((uint64_t)target_us * out_rate / 1000000u);
    uint32_t low = (burst_frames + margin + BLOCK - 1u) / BLOCK * BLOCK;
    uint32_t cap = FIFO_FRAMES / 2u - tick - BLOCK;   /* the producer overshoots by up to a mixer block */
    if (low > cap) low = cap;
    atomic_store_explicit(&low_water, low, memory_order_relaxed);
    atomic_store_explicit(&high_water, low + tick, memory_order_relaxed);
}

/* A FIFO underrun means the producer answered later than the margin allows:
 * widen it at once to cover that answer (the silence it caused, or the
 * latest measured answer) with a quarter to spare, by half a burst (2 ms) at
 * least, up to MARGIN_MAX_MS. */
static void margin_grow(int64_t now, int during_load)
{
    uint32_t count = atomic_load_explicit(&underruns, memory_order_relaxed);
    if (count == seen_underruns) return;
    uint32_t frames = atomic_load_explicit(&underrun_frames, memory_order_relaxed);
    uint32_t silent_us = out_rate ? (uint32_t)((uint64_t)(frames - seen_underrun_frames) * 1000000u / out_rate) : 0u;
    seen_underruns = count;
    seen_underrun_frames = frames;
    if (during_load) {
        if (audio_may_log(now))
            audio_log_message("[aaudio] FIFO underrun (%.1f ms silent, answer %.1f ms) during map load",
                              silent_us / 1000.0, last_response_us / 1000.0);
        return;
    }
    uint32_t step = out_rate ? (uint32_t)((uint64_t)burst_frames * 500000u / out_rate) : 0u;
    if (step < 2000u) step = 2000u;
    if (step < silent_us / 4u * 5u) step = silent_us / 4u * 5u;
    uint64_t wanted = (uint64_t)margin_us + step, answer = (uint64_t)last_response_us * 5u / 4u + 1000u;
    if (wanted < answer) wanted = answer;
    if (wanted > MARGIN_MAX_MS * 1000u) wanted = MARGIN_MAX_MS * 1000u;
    uint32_t before = margin_us;
    margin_us = (uint32_t)wanted;
    set_watermarks();
    if (margin_us != before && audio_may_log(now))
        audio_log_message("[aaudio] FIFO underrun (%.1f ms silent, answer %.1f ms): margin %.1f -> %.1f ms (low %u, high %u frames)",
                          silent_us / 1000.0, last_response_us / 1000.0, before / 1000.0, margin_us / 1000.0,
                          atomic_load(&low_water), atomic_load(&high_water));
}

/* A summary window without an underrun halves the distance to what the
 * producer needed in it (1.5 times its slowest answer and 1 ms), 1 ms at least,
 * down to MARGIN_FIRST_MS. */
static void margin_relax(uint32_t window_underruns, uint32_t window_response_us)
{
    if (window_underruns) return;
    uint64_t target = (uint64_t)window_response_us * 3u / 2u + 1000u;
    if (target < MARGIN_FIRST_MS * 1000u) target = MARGIN_FIRST_MS * 1000u;
    if (margin_us <= target) return;
    uint32_t step = (uint32_t)((margin_us - target) / 2u);
    if (step < 1000u) step = 1000u;
    margin_us = margin_us - step > target ? margin_us - step : (uint32_t)target;
    set_watermarks();
}

/* With no stream the FIFO drains at the output rate; time with nothing to
 * drain is not owed afterwards. */
static void null_sink(int64_t now)
{
    if (!null_anchor) { null_anchor = now; return; }
    uint64_t frames = (uint64_t)(now - null_anchor) * out_rate / 1000000000u;
    if (!frames) return;
    null_anchor += (int64_t)(frames * 1000000000u / out_rate);
    uint32_t level = fifo_level();
    fifo_consume(NULL, frames < level ? (uint32_t)frames : level, 0);
}

/* The mixer's thread competes with the game's for the biggest cores: ask for
 * the audio priority (-16, granted only to some apps), else the game's own
 * -10; Android can lower it again, so it is re-asserted every second. */
static void producer_priority(int64_t now)
{
    if (priority_at && now - priority_at < 1000000000LL) return;
    priority_at = now;
    int nice = getpriority(PRIO_PROCESS, 0);
    if (nice > -16 && setpriority(PRIO_PROCESS, 0, -16) && nice > -10) setpriority(PRIO_PROCESS, 0, -10);
}

/* ------------------------------------------------------------- AAudio */
#ifdef VOID_ANDROID_APP
static pthread_mutex_t device_lock = PTHREAD_MUTEX_INITIALIZER;
static AAudioStream *stream;                 /* the producer's (and open/close's) under device_lock */
static _Atomic(AAudioStream *) failed_stream;
static _Atomic int failed_code;
static _Atomic int64_t callback_ns;          /* the latest data callback */
static _Atomic int callback_stop;            /* fault injection: stop at the next callback */
static uint64_t stream_epoch;
static int64_t stream_started_ns, retry_at, retry_delay, latency_at;
static int stream_low, prefer_normal, stalls;
static int32_t stream_xruns;
static unsigned fault_disconnects, fault_opens, fault_stalls;
static int64_t fault_polled;
static char fault_last[64];

/* API 28 builder calls; the app runs from API 26. */
typedef void (*builder_int_fn)(AAudioStreamBuilder *, int32_t);
static builder_int_fn builder_set_usage, builder_set_content;
static pthread_once_t builder_once = PTHREAD_ONCE_INIT;

static void builder_lookup(void)
{
    void *lib = dlopen("libaaudio.so", RTLD_NOW | RTLD_NOLOAD);
    if (!lib) lib = dlopen("libaaudio.so", RTLD_NOW);
    if (!lib) return;
    builder_set_usage = (builder_int_fn)dlsym(lib, "AAudioStreamBuilder_setUsage");
    builder_set_content = (builder_int_fn)dlsym(lib, "AAudioStreamBuilder_setContentType");
}

static aaudio_data_callback_result_t data_callback(AAudioStream *s, void *user, void *data, int32_t count)
{
    (void)s; (void)user;
    uint32_t frames = count > 0 ? (uint32_t)count : 0u;
    int16_t *out = (int16_t *)data;
    atomic_store_explicit(&callback_ns, (int64_t)void_monotonic_ns(), memory_order_relaxed);
    int64_t first = stream_frames;
    stream_frames += frames;
    if (atomic_exchange_explicit(&callback_stop, 0, memory_order_relaxed)) {
        memset(out, 0, (size_t)frames * 4u);
        return AAUDIO_CALLBACK_RESULT_STOP;
    }
    /* In the background the FIFO waits for the next stream. */
    if (void_audio_pause_state() & 1u) {
        memset(out, 0, (size_t)frames * 4u);
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    uint64_t at = atomic_load_explicit(&fifo_out, memory_order_relaxed);
    if (fifo_consume(out, frames, 1)) {
        uint32_t head = atomic_load_explicit(&age_head, memory_order_relaxed);
        age_ring[head % AGE_RING].frame = first;
        age_ring[head % AGE_RING].made = fifo_made_ns[(uint32_t)(at / BLOCK) & (FIFO_FRAMES / BLOCK - 1u)];
        atomic_store_explicit(&age_head, head + 1u, memory_order_release);
    }
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

/* A lost route or a dead audio server: the producer reopens. */
static void error_callback(AAudioStream *s, void *user, aaudio_result_t error)
{
    (void)user;
    atomic_store(&failed_code, (int)error);
    atomic_store(&failed_stream, s);
    if (atomic_load(&demand_ready)) sem_post(&demand);
}

static const char *mode_name(int mode)
{
    return mode == AAUDIO_PERFORMANCE_MODE_LOW_LATENCY ? "low-latency" :
           mode == AAUDIO_PERFORMANCE_MODE_POWER_SAVING ? "power-saving" : "normal";
}

static void fault_poll(int64_t now)
{
    if (fault_polled && now - fault_polled < 1000000000LL) return;
    fault_polled = now;
    const char *dir = void_data_dir();
    if (!dir || !*dir) return;
    char path[1200], line[64] = "", kind[16] = "";
    snprintf(path, sizeof path, "%s/audio_fault", dir);
    FILE *file = fopen(path, "r");
    if (!file) return;
    if (!fgets(line, sizeof line, file)) line[0] = 0;
    fclose(file);
    if (unlink(path)) {
        if (!strcmp(line, fault_last)) return;
        snprintf(fault_last, sizeof fault_last, "%s", line);
    }
    unsigned count = 1;
    if (sscanf(line, "%15s %u", kind, &count) < 1) return;
    if (count > 1000) count = 1000;
    if (!strcmp(kind, "disconnect")) fault_disconnects = count;
    else if (!strcmp(kind, "unavailable")) fault_opens = count;
    else if (!strcmp(kind, "stall")) fault_stalls = count;
    else { audio_log_message("[aaudio] fault injection: unknown request '%s'", kind); return; }
    audio_log_message("[aaudio] fault injection: %s x%u", kind, count);
}

/* Event lines, each kind at most every 5 s. */
enum { EV_STARTED, EV_OPEN, EV_START, EV_ROUTE, EV_STALL, EV_XRUN, EV_EVENTS };

static void audio_report(unsigned event, int code, int64_t now)
{
    static const char *const names[EV_EVENTS] = { "started", "open", "start", "route", "stall", "underrun" };
    static struct { int64_t last; unsigned seen, suppressed; } reports[EV_EVENTS];
    if (reports[event].seen && now - reports[event].last < 5000000000LL) {
        ++reports[event].suppressed;
        return;
    }
    audio_log_message(
        "[aaudio] event=%s code=%d suppressed=%u epoch=%llu requested=%s "
        "device=%d state=%d sharing=%d mode=%d rate=%d channels=%d burst=%d buffer=%d capacity=%d "
        "frames_written=%lld frames_read=%lld xruns=%d fifo=%u low=%u high=%u underruns=%u errors=%u",
        names[event], code, reports[event].suppressed,
        (unsigned long long)void_audio_pause_state(), stream_low ? "low-latency" : "normal",
        stream ? (int)AAudioStream_getDeviceId(stream) : -1, stream ? (int)AAudioStream_getState(stream) : -1,
        stream ? (int)AAudioStream_getSharingMode(stream) : -1, stream ? (int)AAudioStream_getPerformanceMode(stream) : -1,
        stream ? (int)AAudioStream_getSampleRate(stream) : -1, stream ? (int)AAudioStream_getChannelCount(stream) : -1,
        stream ? (int)AAudioStream_getFramesPerBurst(stream) : -1, stream ? (int)AAudioStream_getBufferSizeInFrames(stream) : -1,
        stream ? (int)AAudioStream_getBufferCapacityInFrames(stream) : -1,
        stream ? (long long)AAudioStream_getFramesWritten(stream) : -1, stream ? (long long)AAudioStream_getFramesRead(stream) : -1,
        stream ? (int)AAudioStream_getXRunCount(stream) : -1, fifo_level(), atomic_load(&low_water),
        atomic_load(&high_water), atomic_load(&underruns), errors);
    reports[event].seen = 1;
    reports[event].last = now;
    reports[event].suppressed = 0;
}

static aaudio_result_t device_create(AAudioStream **out, int32_t rate, int low)
{
    AAudioStreamBuilder *builder = NULL;
    *out = NULL;
    pthread_once(&builder_once, builder_lookup);
    aaudio_result_t result = AAudio_createStreamBuilder(&builder);
    if (result != AAUDIO_OK) return result;
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setChannelCount(builder, 2);
    if (rate > 0) AAudioStreamBuilder_setSampleRate(builder, rate);
    AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setPerformanceMode(builder, low ? AAUDIO_PERFORMANCE_MODE_LOW_LATENCY : AAUDIO_PERFORMANCE_MODE_NONE);
    if (builder_set_usage) builder_set_usage(builder, 14);        /* AAUDIO_USAGE_GAME */
    if (builder_set_content) builder_set_content(builder, 2);     /* AAUDIO_CONTENT_TYPE_MUSIC */
    AAudioStreamBuilder_setDataCallback(builder, data_callback, NULL);
    AAudioStreamBuilder_setErrorCallback(builder, error_callback, NULL);
    void_native_worker_affinity_begin();
    result = AAudioStreamBuilder_openStream(builder, out);
    void_native_worker_affinity_end();
    AAudioStreamBuilder_delete(builder);
    if (result != AAUDIO_OK) { *out = NULL; return result; }
    if (AAudioStream_getFormat(*out) != AAUDIO_FORMAT_PCM_I16 || AAudioStream_getChannelCount(*out) != 2 ||
        (rate > 0 && AAudioStream_getSampleRate(*out) != rate)) {
        AAudioStream_close(*out);
        *out = NULL;
        return AAUDIO_ERROR_INVALID_FORMAT;
    }
    return AAUDIO_OK;
}

static void stream_close(void)
{
    if (!stream) return;
    AAudioStream_requestStop(stream);
    AAudioStream_close(stream);                  /* no callback runs after this */
    stream = NULL;
    age_tail = atomic_load(&age_head);
    atomic_store(&failed_stream, NULL);
    atomic_store(&device_queue, 0);
}

/* An open or a start failed, or a stream failed within a second: retry
 * 20 ms, 40 ms, ... up to 2 s later, the null sink keeping the game's clock. */
static void open_failed(int64_t now, aaudio_result_t error)
{
    ++errors;
    stream_close();
    retry_delay = !retry_delay ? RETRY_FIRST_NS : retry_delay < RETRY_MAX_NS / 2 ? retry_delay * 2 : RETRY_MAX_NS;
    retry_at = now + retry_delay;
    audio_report(EV_OPEN, (int)error, now);
    if (audio_may_log(now))
        audio_log_message("[aaudio] output unavailable: error %d (%s); next attempt in %lld ms", (int)error,
                          AAudio_convertResultToText(error), (long long)(retry_delay / 1000000));
}

/* Open (or take `opened`), size the device buffer, start. */
static void stream_open(int64_t now, uint64_t pause, AAudioStream *opened, int opened_low)
{
    int low = opened ? opened_low : want_low_latency && !prefer_normal;
    aaudio_result_t result = AAUDIO_OK;
    AAudioStream *s = opened;
    if (!s) {
        if (fault_opens) { --fault_opens; result = AAUDIO_ERROR_UNAVAILABLE; }
        else result = device_create(&s, (int32_t)out_rate, low);
    }
    if (result != AAUDIO_OK) { open_failed(now, result); return; }
    stream = s;
    stream_low = low;
    stream_xruns = 0;
    /* Two bursts in the low-latency mode. The normal mode keeps at least 20 ms
     * rounded to bursts; its bursts can be long (a deep-buffer output: 2048
     * frames on the MT6897 tablet, where the blocking writer of the DirectSound
     * path also kept one burst), and device underruns add one more later. */
    int32_t burst = AAudioStream_getFramesPerBurst(s), capacity = AAudioStream_getBufferCapacityInFrames(s);
    int32_t before = AAudioStream_getBufferSizeInFrames(s);
    if (burst > 0) {
        int64_t target = low ? 2LL * burst : burst;
        if (!low && target < (int64_t)out_rate / 50) target = ((int64_t)out_rate / 50 + burst - 1) / burst * burst;
        if (capacity > 0 && target > capacity) target = capacity;
        AAudioStream_setBufferSizeInFrames(s, (int32_t)target);
    }
    /* The callback takes a whole burst at once: the FIFO's mark starts above it. */
    burst_frames = burst > 0 && (uint32_t)burst < FIFO_FRAMES / 4u ? (uint32_t)burst : out_rate / 100u;
    set_watermarks();
    atomic_store(&callback_ns, 0);
    atomic_store(&primed, 0);
    atomic_store(&grace_until, now + START_GRACE_NS);
    stream_frames = 0;                           /* no callback runs before the start */
    age_tail = atomic_load(&age_head);
    if (fault_stalls) { --fault_stalls; atomic_store(&callback_stop, 1); }
    void_native_worker_affinity_begin();
    result = AAudioStream_requestStart(s);
    void_native_worker_affinity_end();
    if (result != AAUDIO_OK) { open_failed(now, result); return; }
    stream_epoch = pause;
    stream_started_ns = now;
    null_anchor = 0;
    audio_report(EV_STARTED, 0, now);
    if (audio_may_log(now))
        audio_log_message("[aaudio] output: %s (asked %s), %d Hz, burst %d, buffer %d -> %d of %d frames, device %d, "
                          "FIFO low %u high %u", mode_name(AAudioStream_getPerformanceMode(s)), low ? "low-latency" : "normal",
                          (int)AAudioStream_getSampleRate(s), (int)burst, (int)before,
                          (int)AAudioStream_getBufferSizeInFrames(s), (int)capacity, (int)AAudioStream_getDeviceId(s),
                          atomic_load(&low_water), atomic_load(&high_water));
}

/* The error callback named this stream: a changed route (headset, Bluetooth,
 * the system capturing the output) or a restarted audio server. */
static void stream_failed(int64_t now, int code)
{
    int young = now - stream_started_ns < HEALTHY_NS;
    audio_report(EV_ROUTE, code, now);
    if (code == AAUDIO_ERROR_DISCONNECTED) { prefer_normal = 0; stalls = 0; }
    if (young) { open_failed(now, code); return; }
    ++errors;
    stream_close();
    retry_at = 0;
    retry_delay = 0;
    if (audio_may_log(now))
        audio_log_message("[aaudio] stream error %d (%s); reopening", code, AAudio_convertResultToText(code));
}

static int stream_stalled(int64_t now)
{
    int64_t last = atomic_load_explicit(&callback_ns, memory_order_relaxed);
    if (last < stream_started_ns) return now - stream_started_ns > FIRST_CALLBACK_NS;
    return now - last > CALLBACK_GAP_NS;
}

static void stream_restart_stalled(int64_t now)
{
    int64_t last = atomic_load_explicit(&callback_ns, memory_order_relaxed);
    ++errors;
    ++stalls;
    audio_report(EV_STALL, stalls, now);
    if (stream_low && stalls >= LOW_LATENCY_STALLS) prefer_normal = 1;
    if (audio_may_log(now))
        audio_log_message("[aaudio] %s stream stopped calling back (%lld ms); reopening%s", stream_low ? "low-latency" : "normal",
                          (long long)((now - (last >= stream_started_ns ? last : stream_started_ns)) / 1000000),
                          prefer_normal && stream_low ? " in the normal mode until the route changes" : "");
    stream_close();
    retry_at = 0;
}

/* The ages of the callbacks recorded since the last timestamp: when their first
 * frame is heard (position `position` was heard at `at`) minus when FMOD
 * committed it. */
static void age_drain(int64_t position, int64_t at)
{
    uint32_t head = atomic_load_explicit(&age_head, memory_order_acquire);
    if (head - age_tail > AGE_RING) age_tail = head - AGE_RING;
    for (; age_tail != head; ++age_tail) {
        int64_t frame = age_ring[age_tail % AGE_RING].frame, made = age_ring[age_tail % AGE_RING].made;
        if (!made || !out_rate) continue;
        int64_t heard = at + (frame - position) * 1000000000LL / (int64_t)out_rate;
        int64_t us = (heard - made) / 1000;
        if (us <= 0 || us > AGE_MAX_US) continue;
        age_sum_ms += (double)us / 1000.0;
        ++age_count;
        if ((uint32_t)us > age_max_us) age_max_us = (uint32_t)us;
        uint32_t bin = (uint32_t)(us / 1000);
        ++age_hist[bin];
    }
}

/* Device underruns: the callback came late; one burst more of device queue. */
static void stream_tune(int64_t now)
{
    int32_t xruns = AAudioStream_getXRunCount(stream);
    if (xruns > stream_xruns) {
        int32_t size = AAudioStream_getBufferSizeInFrames(stream), capacity = AAudioStream_getBufferCapacityInFrames(stream);
        int32_t burst = AAudioStream_getFramesPerBurst(stream), grown = size;
        if (now - stream_started_ns >= START_GRACE_NS && size > 0 && burst > 0 && capacity > size)
            grown = AAudioStream_setBufferSizeInFrames(stream, size + burst < capacity ? size + burst : capacity);
        stat_xruns += xruns - stream_xruns;
        stream_xruns = xruns;
        audio_report(EV_XRUN, (int)grown, now);
        if (grown > size && audio_may_log(now))
            audio_log_message("[aaudio] device underruns %d: buffer %d -> %d frames", (int)xruns, (int)size, (int)grown);
    }
    if (retry_delay && now - stream_started_ns >= HEALTHY_NS) retry_delay = 0;
    if (now - latency_at < LATENCY_POLL_NS) return;
    latency_at = now;
    int64_t written = AAudioStream_getFramesWritten(stream), position = 0, at = 0, queued;
    aaudio_result_t stamped = AAudioStream_getTimestamp(stream, CLOCK_MONOTONIC, &position, &at);
    int64_t stamp_now = (int64_t)void_monotonic_ns();
    if (stamped == AAUDIO_OK && at > 0 && at <= stamp_now) age_drain(position, at);
    if (stamped == AAUDIO_OK && at > 0 && at <= stamp_now)
        queued = written - (position + (stamp_now - at) * (int64_t)out_rate / 1000000000LL);
    else
        queued = written - AAudioStream_getFramesRead(stream);
    if (queued < 0) queued = 0;
    if (queued > (int64_t)out_rate) queued = out_rate;
    atomic_store(&device_queue, (uint32_t)queued);
}
#endif

/* The stream's life, run by the producer with the machine released. Returns
 * whether a stream consumes the FIFO. */
static int audio_service(int64_t now)
{
#ifdef VOID_ANDROID_APP
    fault_poll(now);
    uint64_t pause = void_audio_pause_state();
    pthread_mutex_lock(&device_lock);
    /* L2: the background ends the stream; a new foreground epoch opens a new one. */
    if (stream && pause != stream_epoch) stream_close();
    if (stream) {
        AAudioStream *failed = atomic_load(&failed_stream);
        int code = atomic_load(&failed_code);
        if (fault_disconnects && failed != stream) { --fault_disconnects; failed = stream; code = AAUDIO_ERROR_DISCONNECTED; }
        if (failed == stream) stream_failed(now, code);
        else if (stream_stalled(now)) stream_restart_stalled(now);
        else stream_tune(now);
    }
    if (!stream && atomic_load(&active) && !(pause & 1u) && now >= retry_at) stream_open(now, pause, NULL, 0);
    int running = stream != NULL;
    pthread_mutex_unlock(&device_lock);
    return running;
#else
    (void)now;
    return 0;
#endif
}

static void summary(int64_t now)
{
    if (!summary_at) { summary_at = now; return; }
    if (now - summary_at < SUMMARY_NS) return;
    summary_at = now;
    uint32_t count = atomic_load(&underruns), frames = atomic_load(&underrun_frames);
    const char *mode = "none";
    int burst = -1, buffer = -1;
#ifdef VOID_ANDROID_APP
    pthread_mutex_lock(&device_lock);
    if (stream) {
        mode = mode_name(AAudioStream_getPerformanceMode(stream));
        burst = (int)AAudioStream_getFramesPerBurst(stream);
        buffer = (int)AAudioStream_getBufferSizeInFrames(stream);
    }
    pthread_mutex_unlock(&device_lock);
#endif
    if (void_verbose || count != stat_underruns || stat_xruns || errors)    /* a quiet log while the sound is well */
    audio_log_message("[aaudio] last 10 s: peak %d, rms %.0f, dc %.0f %.0f, underruns %u (%u frames), device xruns %d, errors %u, "
                      "%s %u Hz, burst %d, buffer %d, FIFO low %u high %u, latency %u ms, margin %.1f ms, renders %u, "
                      "max response %.1f ms (wake %.1f, machine %.1f, start %.1f, render %.1f), urgency %s %u pokes",
                      stat_peak, stat_frames ? sqrt(stat_sum / (2.0 * (double)stat_frames)) : 0.0,
                      stat_frames ? (double)stat_dc[0] / (double)stat_frames : 0.0,
                      stat_frames ? (double)stat_dc[1] / (double)stat_frames : 0.0,
                      count - stat_underruns, frames - stat_underrun_frames, (int)stat_xruns, errors, mode, out_rate,
                      burst, buffer, atomic_load(&low_water), atomic_load(&high_water), void_audio_pending_ms(),
                      margin_us / 1000.0, stat_renders, stat_response_us / 1000.0, stat_wake_us / 1000.0,
                      stat_machine_us / 1000.0, stat_lock_us / 1000.0, stat_render_us / 1000.0,
                      atomic_load(&urgency) ? "on" : "off", atomic_exchange(&pokes, 0));
    if (stat_holder_wait_ns >= (void_verbose ? 10000000u : 50000000u)) {
        char path[64], name[32] = "?";
        snprintf(path, sizeof path, "/proc/self/task/%d/comm", stat_holder_tid);
        FILE *comm = stat_holder_tid > 0 ? fopen(path, "r") : NULL;
        if (comm) {
            if (fgets(name, sizeof name, comm)) name[strcspn(name, "\r\n")] = 0;
            fclose(comm);
        }
        audio_log_message("[aaudio] longest machine wait %.1f ms, held by thread %d (%s)",
                          stat_holder_wait_ns / 1e6, stat_holder_tid, name);
    }
    stat_holder_wait_ns = 0;
    stat_holder_tid = 0;
    if (age_count) {
        uint32_t p50 = 0, p95 = 0, seen = 0;
        for (uint32_t b = 0; b < AGE_BINS; ++b) {
            seen += age_hist[b];
            if (!p50 && seen * 2u >= age_count) p50 = b + 1u;
            if (!p95 && seen * 20u >= age_count * 19u) { p95 = b + 1u; break; }
        }
        if (void_verbose) audio_log_message("[latency] last 10 s: presented age mean %.1f p50 <%u p95 <%u max %.1f ms over %u callbacks",
                          age_sum_ms / age_count, p50, p95, age_max_us / 1000.0, age_count);
    }
    memset(age_hist, 0, sizeof age_hist);
    age_count = age_max_us = 0;
    age_sum_ms = 0;
    margin_relax(count - stat_underruns, stat_response_us);
    stat_peak = 0;
    stat_sum = 0;
    stat_dc[0] = stat_dc[1] = 0;
    stat_frames = 0;
    stat_renders = 0;
    stat_response_us = stat_wake_us = stat_machine_us = stat_lock_us = stat_render_us = 0;
    stat_xruns = 0;
    stat_underruns = count;
    stat_underrun_frames = frames;
}

/* Urgency (BioShock's and The Sims 2's, wiki note 25): while the producer waits for the
 * machine, a host thread sets the back-edge counter to the hand-over threshold every
 * 250 us, so the holder's lifted code hands over at its next back-edge instead of after
 * up to 65536 of them (10-13 ms of the game thread on the test tablet's map). A holder inside a
 * host call is not reached. debug.homm5.audio_urgent=0 turns it off. */
static sem_t poke_sem;
static _Atomic int poke_on, poke_ready;

static void *poker_main(void *unused)
{
    (void)unused;
    for (;;) {
        while (sem_wait(&poke_sem) && errno == EINTR) {}
        while (atomic_load_explicit(&poke_on, memory_order_acquire)) {
            g_backedges = 0xFFFFu;           /* the next ++ reaches every module's threshold */
            atomic_fetch_add_explicit(&pokes, 1, memory_order_relaxed);
            usleep(250);
        }
    }
    return NULL;
}

static void poker_start(void)
{
    int expected = 0;
    if (!atomic_compare_exchange_strong(&poke_ready, &expected, 1)) return;
    pthread_t thread;
    void_native_worker_affinity_begin();
    int create_failed = sem_init(&poke_sem, 0, 0) || pthread_create(&thread, NULL, poker_main, NULL);
    void_native_worker_affinity_end();
    if (create_failed) {
        atomic_store(&urgency, 0);
        return;
    }
    pthread_setname_np(thread, "audio urgency");
    pthread_detach(thread);
}

/* The producer waits for the machine in the middle of a block (fmod_output.c: its kept slice ran
 * out): the holder is poked as while it waits before a block, so the machine comes back at the
 * holder's next back-edge. A new day's autosave held it 40-45 ms there (the test tablet, 2026-11-21). */
void void_audio_urgent_begin(void)
{
    if (!atomic_load(&urgency)) return;
    poker_start();
    atomic_store_explicit(&poke_on, 1, memory_order_release);
    sem_post(&poke_sem);
}

void void_audio_urgent_end(void)
{
    atomic_store_explicit(&poke_on, 0, memory_order_release);
}

/* sem_timedwait counts CLOCK_REALTIME (sem_timedwait_monotonic_np is API 28). */
static void demand_wait_ns(int64_t ns)
{
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += (time_t)(ns / 1000000000LL);
    deadline.tv_nsec += (long)(ns % 1000000000LL);
    if (deadline.tv_nsec >= 1000000000L) { deadline.tv_nsec -= 1000000000L; ++deadline.tv_sec; }
    while (sem_timedwait(&demand, &deadline) && errno == EINTR) {}
}

/* ------------------------------------------------------------- the API */
void void_audio_configure(int low_latency, int urgent)
{
    want_low_latency = low_latency != 0;
    atomic_store(&urgency, urgent != 0);
}

void void_audio_loading_frame(void)
{
    if (!atomic_exchange_explicit(&loading_presents, LOADING_PRESENTS, memory_order_relaxed))
        void_audio_wake();
}

void void_audio_frame_presented(void)
{
    unsigned remaining = atomic_load_explicit(&loading_presents, memory_order_relaxed);
    if (remaining) atomic_store_explicit(&loading_presents, remaining - 1u, memory_order_relaxed);
}

uint32_t void_audio_open(uint32_t min_rate, uint32_t max_rate)
{
    audio_log_start();
    if (!fifo_va) fifo_va = void_galloc(FIFO_FRAMES * 4u);   /* lives as long as the process */
    if (!fifo_va) void_fatal("audio FIFO allocation failed");
    if (!atomic_load(&demand_ready)) {
        if (sem_init(&demand, 0, 0)) void_fatal("audio semaphore: %d", errno);
        atomic_store(&demand_ready, 1);
    }
    void_blocking_begin();
    int64_t now = (int64_t)void_monotonic_ns();
    uint32_t rate = 48000u;
    if (rate > max_rate) rate = max_rate;
    if (rate < min_rate) rate = min_rate;
    atomic_store(&fifo_in, 0);
    atomic_store(&fifo_out, 0);
    atomic_store(&primed, 0);
    seen_underruns = atomic_load(&underruns);
    seen_underrun_frames = atomic_load(&underrun_frames);
    loading_margin = atomic_load_explicit(&loading_presents, memory_order_relaxed) != 0;
#ifdef VOID_ANDROID_APP
    pthread_mutex_lock(&device_lock);
    stream_close();
    retry_at = retry_delay = 0;
    prefer_normal = stalls = 0;
    uint64_t pause = void_audio_pause_state();
    AAudioStream *probe = NULL;
    int probe_low = want_low_latency;
    /* The device's own rate (the producer resamples the game's 44.1 kHz to it). */
    if (!(pause & 1u) && device_create(&probe, 0, probe_low) == AAUDIO_OK) {
        uint32_t native = (uint32_t)AAudioStream_getSampleRate(probe);
        if (native >= min_rate && native <= max_rate) rate = native;
        else { AAudioStream_close(probe); probe = NULL; }
        audio_log_message("[aaudio] device rate %u Hz; the FIFO runs at %u Hz (supported %u..%u), %s first, margin %.1f ms",
                          native, rate, min_rate, max_rate, want_low_latency ? "low latency" : "normal output",
                          margin_us / 1000.0);
    }
    out_rate = rate;
    burst_frames = rate / 100u;
    set_watermarks();
    atomic_store(&active, 1);
    if (!(pause & 1u)) stream_open(now, pause, probe, probe_low);
    pthread_mutex_unlock(&device_lock);
#else
    (void)now;
    out_rate = rate;
    burst_frames = rate / 100u;
    set_watermarks();
    atomic_store(&active, 1);
    audio_log_message("[aaudio] no audio device in this build: a null sink paces the game's mixer at %u Hz", rate);
#endif
    void_blocking_end();
    return rate;
}

void void_audio_close(void)
{
    if (!atomic_load(&active)) return;
    void_blocking_begin();
    atomic_store(&active, 0);            /* first: the producer reopens nothing after this */
#ifdef VOID_ANDROID_APP
    pthread_mutex_lock(&device_lock);
    stream_close();
    pthread_mutex_unlock(&device_lock);
#endif
    atomic_store(&fifo_in, 0);
    atomic_store(&fifo_out, 0);
    audio_log_message("[aaudio] output closed by the game");
    void_blocking_end();
}

int void_audio_wait(uint32_t timeout_ms)
{
    if (!atomic_load(&active)) {         /* nothing to feed: no busy loop either */
        void_blocking_begin();
        usleep(10000);
        void_blocking_end();
        return 0;
    }
    void_blocking_begin();
    int64_t now = (int64_t)void_monotonic_ns(), end = now + (int64_t)timeout_ms * 1000000LL;
    int want = 0;
    producer_priority(now);            /* the thread keeps its h5-fmod-<id> name (perf_diag, HyperOS) */
    for (;;) {
        int running = audio_service(now);
        uint64_t pause = void_audio_pause_state();
        if (!(pause & 1u)) {
            if (running) null_anchor = 0;
            else null_sink(now);
            int loading = atomic_load_explicit(&loading_presents, memory_order_relaxed) != 0;
            /* Account for pending gaps before switching back to the play margin. */
            margin_grow(now, loading || loading_margin);
            if (loading != loading_margin) {
                loading_margin = loading;
                set_watermarks();
                audio_log_message("[aaudio] map load margin %s (FIFO low %u high %u frames)",
                                  loading ? "on" : "off", atomic_load(&low_water), atomic_load(&high_water));
            }
            summary(now);
            if (fifo_level() < atomic_load(&low_water)) { want = 1; break; }
        } else {
            null_anchor = 0;
        }
        if (now >= end) break;
        atomic_store_explicit(&demand_armed, 1, memory_order_release);
        if (!(pause & 1u) && fifo_level() < atomic_load(&low_water)) { want = 1; break; }
        int64_t step = (pause & 1u) ? 50000000LL : running ? 20000000LL : 5000000LL;
        if (now + step > end) step = end - now;
        demand_wait_ns(step);
        now = (int64_t)void_monotonic_ns();
    }
    woke_ns = now;
    if (atomic_load(&urgency)) {
        poker_start();
        atomic_store_explicit(&poke_on, 1, memory_order_release);
        sem_post(&poke_sem);
    }
    void_blocking_end();
    atomic_store_explicit(&poke_on, 0, memory_order_release);
    machine_ns = (int64_t)void_monotonic_ns();
    if (void_diag_on) {
        uint64_t waited = 0;
        int holder = 0;
        void_lock_take_frame(&waited, &holder);
        if (waited > stat_holder_wait_ns) { stat_holder_wait_ns = waited; stat_holder_tid = holder; }
    }
    return want ? 1 + (machine_ns - woke_ns >= 50000000LL) : 0;
}

uint32_t void_audio_want(void)
{
    fill_ns = (int64_t)void_monotonic_ns();
    if (!atomic_load(&active) || (void_audio_pause_state() & 1u)) return 0;
    uint32_t level = fifo_level(), high = atomic_load(&high_water);
    if (machine_ns - woke_ns >= 50000000LL) {
        uint32_t cap = out_rate * MARGIN_MAX_MS / 1000u / BLOCK * BLOCK;
        if (cap > FIFO_FRAMES) cap = FIFO_FRAMES;
        if (high < cap) high = cap;
    }
    if (level >= high) return 0;
    uint32_t want = (high - level + BLOCK - 1u) / BLOCK * BLOCK, room = (FIFO_FRAMES - level) / BLOCK * BLOCK;
    return want < room ? want : room;
}

uint32_t void_audio_room(void)
{
    return (FIFO_FRAMES - fifo_level()) / BLOCK * BLOCK;
}

uint32_t void_audio_region(uint32_t *guest, uint32_t frames)
{
    uint64_t at = atomic_load_explicit(&fifo_in, memory_order_relaxed);
    uint32_t level = (uint32_t)(at - atomic_load_explicit(&fifo_out, memory_order_acquire));
    uint32_t index = (uint32_t)at & FIFO_MASK, n = FIFO_FRAMES - level;
    if (n > FIFO_FRAMES - index) n = FIFO_FRAMES - index;
    if (n > frames) n = frames;
    n -= n % BLOCK;
    *guest = fifo_va + index * 4u;
    return n;
}

void void_audio_commit(uint32_t frames)
{
    if (!frames) return;
    uint64_t at = atomic_load_explicit(&fifo_in, memory_order_relaxed);
    const int16_t *pcm = (const int16_t *)GPTR(fifo_va) + 2u * ((uint32_t)at & FIFO_MASK);
    for (uint32_t i = 0; i < 2u * frames; ++i) {
        int v = pcm[i] < 0 ? -pcm[i] : pcm[i];
        if (v > stat_peak) stat_peak = v;
        stat_sum += (double)pcm[i] * pcm[i];
        stat_dc[i & 1u] += pcm[i];
    }
    stat_frames += frames;
    int64_t made = (int64_t)void_monotonic_ns();
    for (uint32_t b = 0; b < frames / BLOCK; ++b)
        fifo_made_ns[(uint32_t)(at / BLOCK + b) & (FIFO_FRAMES / BLOCK - 1u)] = made;
    atomic_store_explicit(&fifo_in, at + frames, memory_order_release);
    int64_t now = (int64_t)void_monotonic_ns();
    if (!atomic_load_explicit(&primed, memory_order_relaxed) && now >= atomic_load_explicit(&grace_until, memory_order_relaxed))
        atomic_store(&primed, 1);
    int64_t posted = atomic_exchange_explicit(&demand_posted_ns, 0, memory_order_relaxed);
    /* A fill that answers the callback's post: where the time went. */
    if (posted && posted <= woke_ns && woke_ns <= machine_ns && machine_ns <= fill_ns) {
        last_response_us = 0;
        stat_max_us(&last_response_us, now - posted);
        stat_max_us(&stat_response_us, now - posted);
        stat_max_us(&stat_wake_us, woke_ns - posted);
        stat_max_us(&stat_machine_us, machine_ns - woke_ns);
        stat_max_us(&stat_lock_us, fill_ns - machine_ns);
    }
    stat_max_us(&stat_render_us, now - fill_ns);
    ++stat_renders;
}

uint32_t void_audio_pending_ms(void)
{
    uint32_t rate = out_rate;
    if (!rate || !atomic_load(&active)) return 0;
    return (uint32_t)(((uint64_t)fifo_level() + atomic_load(&device_queue)) * 1000u / rate);
}

void void_audio_wake(void)
{
    if (atomic_load(&demand_ready)) sem_post(&demand);
}

/* The game stops its mixer (to close the output, or for good): the silence
 * that follows is not the producer's lateness. */
void void_audio_producer_stopped(void)
{
    atomic_store(&primed, 0);
}

uint32_t void_audio_rate(void)
{
    return out_rate;
}
