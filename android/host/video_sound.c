/* The OGG video player's sound device on AAudio (all three editions).
 *
 * Each EXE takes FMOD's output handle and plays a movie's Vorbis track through
 * it. The player bodies differ in address and are the same contract: QueryInterface
 * (IDirectSound8) at ToE 0x0049C351, Heroes V 1.6 0x00BDFB91, Hammers of Fate
 * 2.1 0x00A02981; CreateSoundBuffer (slot +0xC) of a DSBUFFERDESC size 0x24,
 * flags 0x180 (CTRLVOLUME | CTRLPOSITIONNOTIFY), 16-bit, about 5 s at the
 * track's rate; two notifications (the middle and the last frame); a looping
 * Play; a feeder thread (stack 0x19000) that refills the half the play cursor
 * left (GetCurrentPosition, Lock, Unlock, GetStatus); Stop and Release at the
 * end. No per-edition guest hook: with fmod_output.c's native driver that
 * handle is this device. Each
 * buffer is one normal-mode AAudio stream at the buffer's own rate (Android
 * resamples it, as BioShock's Bink driver does, wiki note 25), whose data
 * callback reads the ring at the play cursor, moves it and fires the
 * notifications. No mixer thread, no tick, no resampler, no guest machine.
 *
 * Opens and closes run on one service thread, never on the game's threads or
 * in a callback. A playing buffer without a stream (the activity in the
 * background, or no output) keeps its cursor moving in real time, as the
 * DirectSound mixer did, so the movie's audio keeps the movie's clock. */
#define _GNU_SOURCE
#include "com.h"
#include "audio_native.h"
#include "host.h"

#include <dlfcn.h>
#include <errno.h>
#include <math.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <time.h>
#ifdef VOID_ANDROID_APP
#include <aaudio/AAudio.h>
#endif

#define DS_OK 0u
#define DSERR_INVALIDPARAM 0x80070057u
#define DSERR_INVALIDCALL 0x88780032u
#define DSERR_UNSUPPORTED 0x80004001u
#define DSERR_CONTROLUNAVAIL 0x8878001Eu
#define DSERR_OUTOFMEMORY 0x8007000Eu
#define E_NOINTERFACE_ 0x80004002u
#define DSBCAPS_PRIMARYBUFFER 0x1u
#define DSBSTATUS_PLAYING 0x1u
#define DSBSTATUS_LOOPING 0x4u
#define DSBPLAY_LOOPING 0x1u
#define NOTIFY_MAX 16u
#define RETRY_FIRST_NS 20000000LL
#define RETRY_MAX_NS 2000000000LL
#define CALLBACK_GAP_NS 500000000LL

static const uint8_t IID_IUnknown[16] = {0,0,0,0,0,0,0,0,0xC0,0,0,0,0,0,0,0x46};
static const uint8_t IID_IDirectSound8[16] = {0x93,0x7E,0x0A,0xC5,0x95,0xF3,0x34,0x48,0x9E,0xF6,0x7F,0xA9,0x9D,0xE5,0x09,0x66};
static const uint8_t IID_IDirectSound[16] = {0x83,0xFA,0x9A,0x27,0x81,0x49,0xCE,0x11,0xA5,0x21,0x00,0x20,0xAF,0x0B,0xE5,0x60};
static const uint8_t IID_IDirectSoundBuffer[16] = {0x85,0xFA,0x9A,0x27,0x81,0x49,0xCE,0x11,0xA5,0x21,0x00,0x20,0xAF,0x0B,0xE5,0x60};
static const uint8_t IID_IDirectSoundBuffer8[16] = {0x49,0xA4,0x25,0x68,0x24,0x75,0x82,0x4D,0x92,0x0F,0x50,0xE3,0x6A,0xB3,0xAB,0x1E};
static const uint8_t IID_IDirectSoundNotify[16] = {0x83,0x07,0x21,0xB0,0xCD,0x89,0xD0,0x11,0xAF,0x08,0x00,0xA0,0xC9,0x25,0xCD,0x16};

typedef struct vbuf vbuf;
typedef struct { void_com_object com; vbuf *owner; } vfacet;
struct vbuf {
    void_com_object com;
    vfacet notify;
    uint32_t flags, data, size, channels, rate, bits, block;
    _Atomic int32_t volume, pan;
    _Atomic uint32_t play_pos;              /* bytes, a multiple of block */
    _Atomic int playing, looping, released;
    pthread_mutex_t lock;                   /* the notification list */
    uint32_t notify_count, notify_offset[NOTIFY_MAX], notify_event[NOTIFY_MAX];
#ifdef VOID_ANDROID_APP
    AAudioStream *stream;                   /* the service thread's */
#endif
    _Atomic int failed;                     /* the error callback named the stream */
    _Atomic int64_t callback_ns;
    uint64_t epoch;
    int64_t opened_ns, retry_at, retry_delay, paced_ns;
    uint64_t frames_played, frames_paced;
    vbuf *next;
};

/* The list grows at its head under service_lock; only the service thread
 * unlinks, so it walks the list without the lock and never holds it across an
 * AAudio call (a guest thread that takes it holds the machine). */
static pthread_mutex_t service_lock = PTHREAD_MUTEX_INITIALIZER;
static vbuf *buffers;
static int service_running;
static sem_t service_sem;

static void signal_event(uint32_t handle)
{
    void_object *o = void_handle_get(handle, VOID_OBJ_EVENT);
    if (o) void_object_signal(o);
}

static void service_wake(void)
{
    if (__atomic_load_n(&service_running, __ATOMIC_ACQUIRE)) sem_post(&service_sem);
}

/* The cursor moved from `from` by `bytes` (stopping at the end of a one-shot
 * buffer): fire the notifications it passed, the stop ones when it stopped. */
static void cursor_advance(vbuf *b, uint32_t bytes)
{
    uint32_t from = atomic_load(&b->play_pos), to = from + bytes;
    int stopped = 0, wrapped = 0;
    if (to >= b->size) {
        if (atomic_load(&b->looping)) { to %= b->size; wrapped = 1; }
        else { to = b->size; stopped = 1; }
    }
    atomic_store(&b->play_pos, stopped ? 0u : to);
    if (stopped) atomic_store(&b->playing, 0);
    pthread_mutex_lock(&b->lock);
    for (uint32_t i = 0; i < b->notify_count; ++i) {
        uint32_t off = b->notify_offset[i];
        int hit = off == 0xFFFFFFFFu ? stopped : wrapped ? (off >= from || off < to) : (off >= from && off < to);
        if (hit) signal_event(b->notify_event[i]);
    }
    pthread_mutex_unlock(&b->lock);
}

/* --------------------------------------------------------------- AAudio */
#ifdef VOID_ANDROID_APP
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

static int16_t pcm_scale(int v, float gain)
{
    float s = (float)v * gain;
    return (int16_t)(s > 32767.0f ? 32767 : s < -32768.0f ? -32768 : (int)s);
}

static aaudio_data_callback_result_t data_callback(AAudioStream *s, void *user, void *data, int32_t count)
{
    (void)s;
    vbuf *b = (vbuf *)user;
    uint32_t frames = count > 0 ? (uint32_t)count : 0u, channels = b->channels;
    int16_t *out = (int16_t *)data;
    atomic_store_explicit(&b->callback_ns, (int64_t)void_monotonic_ns(), memory_order_relaxed);
    if ((void_audio_pause_state() & 1u) || !atomic_load(&b->playing) || atomic_load(&b->released)) {
        memset(out, 0, (size_t)frames * channels * 2u);
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    int32_t volume = atomic_load(&b->volume), pan = atomic_load(&b->pan);
    float gain = volume <= -10000 ? 0.0f : volume >= 0 ? 1.0f : powf(10.0f, (float)volume / 2000.0f);
    float gl = gain * (pan > 0 ? powf(10.0f, -(float)pan / 2000.0f) : 1.0f);
    float gr = gain * (pan < 0 ? powf(10.0f, (float)pan / 2000.0f) : 1.0f);
    uint32_t done = 0;
    while (done < frames && atomic_load(&b->playing)) {
        uint32_t at = atomic_load(&b->play_pos), left = (b->size - at) / b->block, n = frames - done;
        if (n > left) n = left;
        if (!n) { cursor_advance(b, 0); break; }
        const uint8_t *src = (const uint8_t *)GPTR(b->data + at);
        int16_t *dst = out + (size_t)done * channels;
        if (b->bits == 16 && gl == 1.0f && gr == 1.0f) memcpy(dst, src, (size_t)n * channels * 2u);
        else for (uint32_t i = 0; i < n * channels; ++i) {
            int v = b->bits == 16 ? ((const int16_t *)src)[i] : ((int)src[i] - 128) << 8;
            dst[i] = pcm_scale(v, channels == 2 && (i & 1u) ? gr : channels == 2 ? gl : gain);
        }
        done += n;
        b->frames_played += n;
        cursor_advance(b, n * b->block);
    }
    if (done < frames) memset(out + (size_t)done * channels, 0, (size_t)(frames - done) * channels * 2u);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

static void error_callback(AAudioStream *s, void *user, aaudio_result_t error)
{
    (void)s; (void)error;
    atomic_store(&((vbuf *)user)->failed, 1);
    service_wake();
}

static void stream_close(vbuf *b)
{
    if (!b->stream) return;
    AAudioStream_requestStop(b->stream);
    AAudioStream_close(b->stream);               /* no callback runs after this */
    b->stream = NULL;
    atomic_store(&b->failed, 0);
}

static void stream_open(vbuf *b, int64_t now, uint64_t epoch)
{
    pthread_once(&builder_once, builder_lookup);
    AAudioStreamBuilder *builder = NULL;
    AAudioStream *s = NULL;
    aaudio_result_t result = AAudio_createStreamBuilder(&builder);
    if (result == AAUDIO_OK) {
        AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
        AAudioStreamBuilder_setChannelCount(builder, (int32_t)b->channels);
        AAudioStreamBuilder_setSampleRate(builder, (int32_t)b->rate);
        AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
        AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_NONE);
        if (builder_set_usage) builder_set_usage(builder, 14);       /* AAUDIO_USAGE_GAME */
        if (builder_set_content) builder_set_content(builder, 3);    /* AAUDIO_CONTENT_TYPE_MOVIE */
        AAudioStreamBuilder_setDataCallback(builder, data_callback, b);
        AAudioStreamBuilder_setErrorCallback(builder, error_callback, b);
        void_native_worker_affinity_begin();
        result = AAudioStreamBuilder_openStream(builder, &s);
        void_native_worker_affinity_end();
        AAudioStreamBuilder_delete(builder);
    }
    if (result == AAUDIO_OK && (AAudioStream_getFormat(s) != AAUDIO_FORMAT_PCM_I16 ||
        AAudioStream_getChannelCount(s) != (int32_t)b->channels || AAudioStream_getSampleRate(s) != (int32_t)b->rate)) {
        AAudioStream_close(s);
        s = NULL;
        result = AAUDIO_ERROR_INVALID_FORMAT;
    }
    if (result == AAUDIO_OK) {
        b->stream = s;
        b->epoch = epoch;
        b->opened_ns = now;
        atomic_store(&b->callback_ns, 0);
        void_native_worker_affinity_begin();
        result = AAudioStream_requestStart(s);
        void_native_worker_affinity_end();
        if (result != AAUDIO_OK) stream_close(b);
    }
    if (result != AAUDIO_OK) {
        b->retry_delay = !b->retry_delay ? RETRY_FIRST_NS : b->retry_delay < RETRY_MAX_NS / 2 ? b->retry_delay * 2 : RETRY_MAX_NS;
        b->retry_at = now + b->retry_delay;
        void_audio_log("[video] sound buffer %08X: output unavailable, error %d (%s); next attempt in %lld ms",
                       b->com.guest, (int)result, AAudio_convertResultToText(result), (long long)(b->retry_delay / 1000000));
        return;
    }
    b->retry_delay = 0;
    b->paced_ns = 0;
    void_audio_log("[video] sound buffer %08X: %u Hz %u ch on AAudio %s, burst %d, buffer %d frames", b->com.guest,
                   b->rate, b->channels, AAudioStream_getPerformanceMode(s) == AAUDIO_PERFORMANCE_MODE_LOW_LATENCY ?
                   "low-latency" : "normal", (int)AAudioStream_getFramesPerBurst(s), (int)AAudioStream_getBufferSizeInFrames(s));
}
#endif

/* Without a stream a playing buffer's cursor follows the clock. */
static void pace(vbuf *b, int64_t now)
{
    if (!atomic_load(&b->playing)) { b->paced_ns = 0; return; }
    if (!b->paced_ns) { b->paced_ns = now; return; }
    uint64_t frames = (uint64_t)(now - b->paced_ns) * b->rate / 1000000000u;
    if (!frames) return;
    b->paced_ns += (int64_t)(frames * 1000000000u / b->rate);
    uint64_t bytes = frames * b->block;
    if (bytes > b->size) bytes = b->size;
    b->frames_paced += frames;
    cursor_advance(b, (uint32_t)bytes);
}

static void buffer_free(vbuf *b)
{
    void_audio_log("[video] sound buffer %08X released: %llu frames played, %llu paced", b->com.guest,
                   (unsigned long long)b->frames_played, (unsigned long long)b->frames_paced);
    if (b->notify.com.guest) void_com_release(&b->notify.com);
    if (b->data) void_gfree(b->data);
    pthread_mutex_destroy(&b->lock);
    free(b);
}

static void unlink_buffer(vbuf *b)
{
    pthread_mutex_lock(&service_lock);
    for (vbuf **link = &buffers; *link; link = &(*link)->next)
        if (*link == b) { *link = b->next; break; }
    pthread_mutex_unlock(&service_lock);
}

static void *service_main(void *unused)
{
    (void)unused;
    for (;;) {
        int64_t now = (int64_t)void_monotonic_ns();
        uint64_t pause = void_audio_pause_state();
        int busy = 0;
        pthread_mutex_lock(&service_lock);
        vbuf *b = buffers;
        pthread_mutex_unlock(&service_lock);
        while (b) {
            vbuf *next = b->next;
            int released = atomic_load(&b->released), playing = atomic_load(&b->playing);
#ifdef VOID_ANDROID_APP
            if (b->stream && (released || !playing || pause != b->epoch || atomic_load(&b->failed))) {
                if (atomic_load(&b->failed)) {
                    void_audio_log("[video] sound buffer %08X: the stream lost its route; reopening", b->com.guest);
                    b->retry_at = 0;
                }
                stream_close(b);
            }
            if (b->stream) {
                int64_t last = atomic_load(&b->callback_ns), since = last > b->opened_ns ? last : b->opened_ns;
                if (now - since > CALLBACK_GAP_NS) {
                    void_audio_log("[video] sound buffer %08X: no callback for %lld ms; reopening", b->com.guest,
                                   (long long)((now - since) / 1000000));
                    stream_close(b);
                }
            }
#endif
            if (released) {
                unlink_buffer(b);
                buffer_free(b);
                b = next;
                continue;
            }
#ifdef VOID_ANDROID_APP
            if (!b->stream && playing && !(pause & 1u) && now >= b->retry_at) stream_open(b, now, pause);
            if (!b->stream) pace(b, now);
            else b->paced_ns = 0;
#else
            pace(b, now);
#endif
            busy |= atomic_load(&b->playing);
            b = next;
        }
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_nsec += busy ? 10000000L : 200000000L;
        if (until.tv_nsec >= 1000000000L) { until.tv_nsec -= 1000000000L; ++until.tv_sec; }
        while (sem_timedwait(&service_sem, &until) && errno == EINTR) {}
        while (!sem_trywait(&service_sem)) {}       /* one pass serves every post */
    }
    return NULL;
}

static void service_start(void)
{
    pthread_mutex_lock(&service_lock);
    if (!service_running && !sem_init(&service_sem, 0, 0)) {
        pthread_t thread;
        void_native_worker_affinity_begin();
        int create_result = pthread_create(&thread, NULL, service_main, NULL);
        void_native_worker_affinity_end();
        if (!create_result) {
            pthread_setname_np(thread, "video sound");
            pthread_detach(thread);
            __atomic_store_n(&service_running, 1, __ATOMIC_RELEASE);
        } else sem_destroy(&service_sem);
    }
    pthread_mutex_unlock(&service_lock);
}

/* ------------------------------------------------------------- the buffer */
static void_com_class buffer_class, notify_class;

static void facet_destroy(void_com_object *o) { (void)o; }

/* The guest released the buffer: the service closes its stream, then frees it. */
static void buffer_destroy(void_com_object *o)
{
    vbuf *b = (vbuf *)o;
    atomic_store(&b->playing, 0);
    atomic_store(&b->released, 1);
    service_wake();
}

static vbuf *buffer_of(uint32_t guest)
{
    void_com_object *o = (void_com_object *)void_com_host(guest);
    if (o->cls == &buffer_class) return (vbuf *)o;
    return ((vfacet *)o)->owner;
}
#define VBUF buffer_of(THIS_)

static uint32_t buffer_query(vbuf *b, uint32_t riid, uint32_t out)
{
    if (void_guid_equal(riid, IID_IDirectSoundBuffer) || void_guid_equal(riid, IID_IDirectSoundBuffer8) ||
        void_guid_equal(riid, IID_IUnknown)) {
        void_com_addref(&b->com); MEM32(out) = b->com.guest; return DS_OK;
    }
    if (void_guid_equal(riid, IID_IDirectSoundNotify)) {
        if (!b->notify.com.guest) {
            b->notify.owner = b;
            void_com_wrap(&b->notify.com, &notify_class, 0);
            b->notify.com.destroy = facet_destroy;
        }
        void_com_addref(&b->com); MEM32(out) = b->notify.com.guest; return DS_OK;
    }
    char g[40];
    void_guid_format(riid, g);
    void_log("[video] sound buffer QueryInterface(%s) unsupported", g);
    MEM32(out) = 0;
    return E_NOINTERFACE_;
}

COM_METHOD(vsb, QueryInterface, 3) { return buffer_query(VBUF, ARG(1), ARG(2)); }
COM_METHOD(vsb, AddRef, 1) { return void_com_addref(&VBUF->com); }
COM_METHOD(vsb, Release, 1) { return void_com_release(&VBUF->com); }
COM_METHOD(vsb, GetCaps, 2)
{
    vbuf *b = VBUF;
    uint32_t c = ARG(1);
    MEM32(c + 4) = b->flags | 0x8u;            /* LOCSOFTWARE */
    MEM32(c + 8) = b->size;
    MEM32(c + 12) = 0; MEM32(c + 16) = 0;
    return DS_OK;
}
/* The write cursor leads by 10 ms, the safe distance DirectSound reports. */
COM_METHOD(vsb, GetCurrentPosition, 3)
{
    vbuf *b = VBUF;
    uint32_t play = atomic_load(&b->play_pos), lead = b->rate / 100u * b->block;
    if (ARG(1)) MEM32(ARG(1)) = play;
    if (ARG(2)) MEM32(ARG(2)) = atomic_load(&b->playing) ? (play + lead) % b->size : play;
    return DS_OK;
}
COM_METHOD(vsb, GetFormat, 4)
{
    vbuf *b = VBUF;
    if (ARG(3)) MEM32(ARG(3)) = 18;
    if (!ARG(1)) return DS_OK;
    MEM16(ARG(1)) = 1; MEM16(ARG(1) + 2) = (uint16_t)b->channels; MEM32(ARG(1) + 4) = b->rate;
    MEM32(ARG(1) + 8) = b->rate * b->block; MEM16(ARG(1) + 12) = (uint16_t)b->block; MEM16(ARG(1) + 14) = (uint16_t)b->bits;
    if (ARG(2) >= 18) MEM16(ARG(1) + 16) = 0;
    return DS_OK;
}
COM_METHOD(vsb, GetVolume, 2) { MEM32(ARG(1)) = (uint32_t)atomic_load(&VBUF->volume); return DS_OK; }
COM_METHOD(vsb, GetPan, 2) { MEM32(ARG(1)) = (uint32_t)atomic_load(&VBUF->pan); return DS_OK; }
COM_METHOD(vsb, GetFrequency, 2) { MEM32(ARG(1)) = VBUF->rate; return DS_OK; }
COM_METHOD(vsb, GetStatus, 2)
{
    vbuf *b = VBUF;
    int playing = atomic_load(&b->playing);
    MEM32(ARG(1)) = (playing ? DSBSTATUS_PLAYING : 0u) | (playing && atomic_load(&b->looping) ? DSBSTATUS_LOOPING : 0u);
    return DS_OK;
}
COM_METHOD(vsb, Initialize, 3) { return DS_OK; }
COM_METHOD(vsb, Lock, 8)
{
    vbuf *b = VBUF;
    uint32_t offset = ARG(1), bytes = ARG(2), flags = ARG(7);
    if (flags & 1u) {                                    /* DSBLOCK_FROMWRITECURSOR */
        uint32_t play = atomic_load(&b->play_pos);
        offset = atomic_load(&b->playing) ? (play + b->rate / 100u * b->block) % b->size : play;
    }
    if (flags & 2u) bytes = b->size;                      /* DSBLOCK_ENTIREBUFFER */
    if (offset >= b->size || bytes > b->size) return DSERR_INVALIDPARAM;
    uint32_t first = bytes <= b->size - offset ? bytes : b->size - offset;
    MEM32(ARG(3)) = b->data + offset;
    MEM32(ARG(4)) = first;
    if (ARG(5)) MEM32(ARG(5)) = first < bytes ? b->data : 0;
    if (ARG(6)) MEM32(ARG(6)) = bytes - first;
    return DS_OK;
}
COM_METHOD(vsb, Play, 4)
{
    vbuf *b = VBUF;
    atomic_store(&b->looping, (ARG(3) & DSBPLAY_LOOPING) != 0);
    if (!atomic_exchange(&b->playing, 1))
        void_audio_log("[video] sound buffer %08X plays (%s) at %u of %u", b->com.guest,
                       (ARG(3) & DSBPLAY_LOOPING) ? "looping" : "once", atomic_load(&b->play_pos), b->size);
    service_wake();
    return DS_OK;
}
COM_METHOD(vsb, SetCurrentPosition, 2)
{
    vbuf *b = VBUF;
    atomic_store(&b->play_pos, (ARG(1) % b->size) / b->block * b->block);
    return DS_OK;
}
COM_METHOD(vsb, SetFormat, 2) { return DS_OK; }
COM_METHOD(vsb, SetVolume, 2)
{
    int32_t volume = (int32_t)ARG(1);
    if (volume > 0 || volume < -10000) return DSERR_INVALIDPARAM;
    atomic_store(&VBUF->volume, volume);
    return DS_OK;
}
COM_METHOD(vsb, SetPan, 2)
{
    int32_t pan = (int32_t)ARG(1);
    if (pan > 10000 || pan < -10000) return DSERR_INVALIDPARAM;
    atomic_store(&VBUF->pan, pan);
    return DS_OK;
}
COM_METHOD(vsb, SetFrequency, 2) { return DSERR_CONTROLUNAVAIL; }   /* no CTRLFREQUENCY buffer here */
COM_METHOD(vsb, Stop, 1)
{
    vbuf *b = VBUF;
    if (atomic_exchange(&b->playing, 0)) {
        pthread_mutex_lock(&b->lock);
        for (uint32_t k = 0; k < b->notify_count; ++k) if (b->notify_offset[k] == 0xFFFFFFFFu) signal_event(b->notify_event[k]);
        pthread_mutex_unlock(&b->lock);
        service_wake();
    }
    return DS_OK;
}
COM_METHOD(vsb, Unlock, 5) { return DS_OK; }
COM_METHOD(vsb, Restore, 1) { return DS_OK; }
COM_METHOD(vsb, SetFX, 4) { return DSERR_CONTROLUNAVAIL; }
COM_METHOD(vsb, AcquireResources, 4) { return DS_OK; }
COM_METHOD(vsb, GetObjectInPath, 5) { return DSERR_UNSUPPORTED; }

static const void_fn buffer_methods[] = {
    vsb_QueryInterface, vsb_AddRef, vsb_Release, vsb_GetCaps, vsb_GetCurrentPosition, vsb_GetFormat, vsb_GetVolume,
    vsb_GetPan, vsb_GetFrequency, vsb_GetStatus, vsb_Initialize, vsb_Lock, vsb_Play, vsb_SetCurrentPosition,
    vsb_SetFormat, vsb_SetVolume, vsb_SetPan, vsb_SetFrequency, vsb_Stop, vsb_Unlock, vsb_Restore, vsb_SetFX,
    vsb_AcquireResources, vsb_GetObjectInPath,
};
static void_com_class buffer_class = { "VideoSoundBuffer", 24, buffer_methods, 0 };

#define VOWNER (((vfacet *)void_com_host(THIS_))->owner)
COM_METHOD(vsn, QueryInterface, 3) { return buffer_query(VOWNER, ARG(1), ARG(2)); }
COM_METHOD(vsn, AddRef, 1) { return void_com_addref(&VOWNER->com); }
COM_METHOD(vsn, Release, 1) { return void_com_release(&VOWNER->com); }
COM_METHOD(vsn, SetNotificationPositions, 3)
{
    vbuf *b = VOWNER;
    uint32_t count = ARG(1), list = ARG(2);
    if (count > NOTIFY_MAX) return DSERR_INVALIDPARAM;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t off = MEM32(list + 8 * i);
        if (off != 0xFFFFFFFFu && off >= b->size) return DSERR_INVALIDPARAM;
    }
    pthread_mutex_lock(&b->lock);
    b->notify_count = count;
    for (uint32_t i = 0; i < count; ++i) { b->notify_offset[i] = MEM32(list + 8 * i); b->notify_event[i] = MEM32(list + 8 * i + 4); }
    pthread_mutex_unlock(&b->lock);
    return DS_OK;
}
static const void_fn notify_methods[] = { vsn_QueryInterface, vsn_AddRef, vsn_Release, vsn_SetNotificationPositions };
static void_com_class notify_class = { "VideoSoundNotify", 4, notify_methods, 0 };

/* ------------------------------------------------------------- the device */
typedef struct { void_com_object com; } vdevice;
#define VDEV ((vdevice *)void_com_host(THIS_))

COM_METHOD(vsd, QueryInterface, 3)
{
    if (void_guid_equal(ARG(1), IID_IDirectSound8) || void_guid_equal(ARG(1), IID_IDirectSound) ||
        void_guid_equal(ARG(1), IID_IUnknown)) {
        void_com_addref(&VDEV->com); MEM32(ARG(2)) = THIS_; return DS_OK;
    }
    MEM32(ARG(2)) = 0;
    return E_NOINTERFACE_;
}
COM_METHOD(vsd, AddRef, 1) { return void_com_addref(&VDEV->com); }
COM_METHOD(vsd, Release, 1)
{
    vdevice *d = VDEV;
    return d->com.refs > 1 ? void_com_release(&d->com) : 1u;    /* the driver keeps its own reference */
}
COM_METHOD(vsd, CreateSoundBuffer, 4)
{
    uint32_t desc = ARG(1), out = ARG(2);
    uint32_t flags = MEM32(desc + 4), bytes = MEM32(desc + 8), wfx = MEM32(desc + 16);
    MEM32(out) = 0;
    if ((flags & DSBCAPS_PRIMARYBUFFER) || !wfx || MEM16(wfx) != 1 || (MEM16(wfx + 2) != 1 && MEM16(wfx + 2) != 2) ||
        (MEM16(wfx + 14) != 8 && MEM16(wfx + 14) != 16) || MEM16(wfx + 12) != MEM16(wfx + 2) * (MEM16(wfx + 14) / 8) ||
        MEM32(wfx + 4) < 4000 || MEM32(wfx + 4) > 192000 || !bytes || bytes > 0x01000000u) return DSERR_INVALIDPARAM;
    vbuf *b = (vbuf *)calloc(1, sizeof *b);
    if (!b) return DSERR_OUTOFMEMORY;
    b->flags = flags;
    b->channels = MEM16(wfx + 2); b->rate = MEM32(wfx + 4); b->block = MEM16(wfx + 12); b->bits = MEM16(wfx + 14);
    b->size = bytes - bytes % b->block;
    b->data = b->size ? void_galloc(b->size) : 0u;
    if (!b->data) { free(b); return b->size ? DSERR_OUTOFMEMORY : DSERR_INVALIDPARAM; }
    memset(GPTR(b->data), b->bits == 8 ? 128 : 0, b->size);
    pthread_mutex_init(&b->lock, NULL);
    MEM32(out) = void_com_wrap(&b->com, &buffer_class, 0);
    b->com.destroy = buffer_destroy;
    service_start();
    pthread_mutex_lock(&service_lock);
    b->next = buffers;
    buffers = b;
    pthread_mutex_unlock(&service_lock);
    void_audio_log("[video] sound buffer %08X: %u bytes, %u Hz, %u ch, %u bit, flags %08X", MEM32(out), b->size, b->rate,
                   b->channels, b->bits, flags);
    return DS_OK;
}
COM_METHOD(vsd, GetCaps, 2)
{
    uint32_t c = ARG(1), size = MEM32(c);
    memset(GPTR(c + 4), 0, size > 4 ? size - 4 : 0);
    MEM32(c + 4) = 0x0F5Fu;
    MEM32(c + 8) = 4000; MEM32(c + 12) = 192000;
    return DS_OK;
}
COM_METHOD(vsd, DuplicateSoundBuffer, 3) { MEM32(ARG(2)) = 0; return DSERR_UNSUPPORTED; }
COM_METHOD(vsd, SetCooperativeLevel, 3) { return DS_OK; }
COM_METHOD(vsd, Compact, 1) { return DS_OK; }
COM_METHOD(vsd, GetSpeakerConfig, 2) { MEM32(ARG(1)) = 4; return DS_OK; }   /* DSSPEAKER_STEREO */
COM_METHOD(vsd, SetSpeakerConfig, 2) { return DS_OK; }
COM_METHOD(vsd, Initialize, 2) { return DS_OK; }
COM_METHOD(vsd, VerifyCertification, 2) { MEM32(ARG(1)) = 0; return DS_OK; }

static const void_fn device_methods[] = {
    vsd_QueryInterface, vsd_AddRef, vsd_Release, vsd_CreateSoundBuffer, vsd_GetCaps, vsd_DuplicateSoundBuffer,
    vsd_SetCooperativeLevel, vsd_Compact, vsd_GetSpeakerConfig, vsd_SetSpeakerConfig, vsd_Initialize, vsd_VerifyCertification,
};
static void_com_class device_class = { "VideoSoundDevice", 12, device_methods, 0 };
static vdevice *device;
static pthread_mutex_t device_lock = PTHREAD_MUTEX_INITIALIZER;

uint32_t void_video_sound_device(void)
{
    pthread_mutex_lock(&device_lock);
    if (!device) {
        device = (vdevice *)calloc(1, sizeof *device);
        if (device) {
            void_com_wrap(&device->com, &device_class, 0);
            void_audio_log("[video] native sound device %08X for the OGG video player", device->com.guest);
        }
    }
    uint32_t guest = device ? device->com.guest : 0u;
    pthread_mutex_unlock(&device_lock);
    return guest;
}
