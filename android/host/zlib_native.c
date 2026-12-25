/* The resource loader uses raw inflateBack with a caller-owned guest window, and the
 * saves deflate (below). Keep custom allocators and all other zlib entry points in the
 * lifted DLL. A 32-bit z_stream is 56 bytes; native pointers/longs cannot be stored in it. */
#include "host.h"
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>
#include "native_mode.h"
#include "zlib_deflate_native.h"
#include "zlib_adler_native.h"
void void_zlib_writer_init(void);

/* Native deflate calls with at least this much input run with the guest machine released (ToE). */
#define DEFLATE_RELEASE_BYTES 32768u

enum { BACK_INIT = 0x15004540u, BACK_RUN = 0x15004620u, BACK_END = 0x150054D0u,
       GUEST_ZALLOC = 0x150091C0u, GUEST_ZFREE = 0x150091E0u };
typedef struct back_stream {
    struct back_stream *next;
    uint32_t guest, token, window, window_size;
    int busy;
    z_stream native;
} back_stream;
static back_stream *streams;
static void_fn original_init, original_back, original_end;
static void_fn original_adler;

/* All three editions import the same zlib1.dll export. ICALL resolves through
 * the engine dispatch even when the original body lives in libhomm5_common.so.
 * No generated body/call shape changes: strict existing PGO stays valid. */
static void native_adler(void)
{
    uint32_t seed = MEM32(g_esp + 4), buffer = MEM32(g_esp + 8), length = MEM32(g_esp + 12);
    if ((!buffer && length == 1) ||
        (buffer && length && !void_vm_readable(buffer, length))) {
        original_adler(); return;
    }
    /* Keep machine ownership throughout: this is live world/terrain memory. */
    g_eax = h5z_adler32(seed, buffer ? GPTR(buffer) : NULL, length);
    /* Reproduce the DLL's volatile-register outputs as well as its cdecl ABI. */
    g_ecx = buffer ? g_eax & 65535u : seed & 65535u;
    if (buffer) g_edx = length == 1 ? MEM8(buffer) : g_eax >> 16;
    /* Every non-NULL return ends in OR eax,ecx. NULL (except len 1)
     * returns MOV eax,1 with the preceding TEST esi,esi flags still live. */
    g_flag_k = FK_TEST;
    g_flag_a = g_flag_b = buffer ? g_eax : 0;
    g_flag_cf = 0;
    g_esp += 4;
}

static back_stream *back_find(uint32_t guest)
{
    for (back_stream *s = streams; s; s = s->next) if (s->guest == guest) return s;
    return NULL;
}

static void back_return(int result) { g_eax = (uint32_t)result; g_esp += 4; }

/* zlib's messages have process lifetime, including after inflateBackEnd. */
static uint32_t back_message(const char *text)
{
    static struct message { struct message *next; const char *text; uint32_t guest; } *messages;
    if (!text) return 0;
    for (struct message *m = messages; m; m = m->next)
        if (!strcmp(m->text, text)) return m->guest;
    struct message *m = malloc(sizeof *m);
    if (!m) return 0;
    m->guest = void_gstrdup(text);
    if (!m->guest) { free(m); return 0; }
    m->text = text; m->next = messages; messages = m;
    return m->guest;
}

static void native_back_init(void)
{
    uint32_t guest = MEM32(g_esp + 4), bits = MEM32(g_esp + 8), window = MEM32(g_esp + 12);
    uint32_t version = MEM32(g_esp + 16), size = MEM32(g_esp + 20);
    if (back_find(guest)) { back_return(Z_STREAM_ERROR); return; }
    /* Invalid requests and custom allocators keep the original error/callback path. */
    if (!guest || !void_vm_writable(guest, 56) || !version || !void_vm_readable(version, 1) ||
        MEM8(version) != '1' || size != 56 || bits < 8 || bits > 15 ||
        !window || !void_vm_writable(window, 1u << bits) ||
        (MEM32(guest + 32) && MEM32(guest + 32) != GUEST_ZALLOC) ||
        (MEM32(guest + 36) && MEM32(guest + 36) != GUEST_ZFREE)) {
        original_init(); return;
    }
    MEM32(guest + 24) = 0;
    if (!MEM32(guest + 32)) { MEM32(guest + 32) = GUEST_ZALLOC; MEM32(guest + 40) = 0; }
    if (!MEM32(guest + 36)) MEM32(guest + 36) = GUEST_ZFREE;
    back_stream *s = calloc(1, sizeof *s);
    if (!s) { back_return(Z_MEM_ERROR); return; }
    int result = inflateBackInit(&s->native, (int)bits, GPTR(window));
    if (result != Z_OK) { free(s); back_return(result); return; }
    s->token = void_galloc(8); /* opaque guest state and input-callback pointer cell */
    if (!s->token) { inflateBackEnd(&s->native); free(s); back_return(Z_MEM_ERROR); return; }
    s->guest = guest; s->window = window; s->window_size = 1u << bits;
    s->next = streams; streams = s;
    MEM32(guest + 28) = s->token;
    back_return(Z_OK);
}

typedef struct {
    back_stream *stream;
    uint32_t input, in_desc, output, out_desc;
#ifndef HOMM5_LEGACY_UI
    uint64_t bytes;
    uint32_t hash;
    int input_called, recording;
    uint8_t *rec;                       /* the output bytes in callback order (recording) */
    uint32_t rec_len, rec_cap;
    uint32_t *chunks;                   /* (window offset, length) per output callback */
    uint32_t chunk_count, chunk_cap;
#endif
} back_callbacks;

#ifndef HOMM5_LEGACY_UI
/* <data>/zlib_trace (read once): one log line per native inflateBack with its wall time, output size and an
 * FNV-1a hash of the output, to tell repeated loads of the same resource from first loads (ToE). */
static int back_trace = -1;

/* Replay cache (ToE). In battle the resource loader (0x00B6AC60 > 0x0047BC70 > 0x008C7CF0) inflates the same
 * zip entries again and again (Pixel 10a spell battles: ~10.6k inflates in 300 s, two thirds of the inflate time
 * spent on content inflated before, up to 37 times). The whole compressed entry is in guest memory when
 * inflateBack starts, so the key is the exact compressed input (length + hash, then a byte compare against
 * the stored copy). An entry is stored the second time its input is seen, when the run took no input
 * callback and ended with Z_STREAM_END; the stored output keeps the callback order and the (window offset,
 * length) of every output call. A hit writes the same bytes into the stream's window and calls the guest's
 * output function with the same arguments in the same order, then publishes next_in/avail_in/msg as the
 * inflate did: the guest observes the same calls, window contents and stream fields.
 * <data>/zlib_cache_off: off; <data>/zlib_cache_check: hits inflate too and compare (log MISMATCH). */
#define BACK_CACHE_BUDGET (64u << 20)
#define BACK_CACHE_MAX_OUT (16u << 20)
#define BACK_CACHE_MAX_IN (16u << 20)
typedef struct back_cached {
    struct back_cached *next;
    uint64_t key;
    uint32_t in_len, consumed, out_len, chunk_count, window_size;
    int result;
    unsigned pins;                    /* borrowed across guest callbacks/check mode */
    uint8_t *in, *out;
    uint32_t *chunks;
} back_cached;
static back_cached *back_cache;          /* most recently used first */
static size_t back_cache_bytes;
static uint64_t back_seen[4096];
static int back_cache_mode = -1;         /* 0 off, 1 on, 2 check */
static struct { uint64_t calls, hits, stores, evictions, mismatches, replay_failures, saved_bytes; } back_cache_stats;
static time_t back_cache_report;

static uint64_t back_key(const uint8_t *p, uint32_t n)
{
    uint64_t h = 0x9E3779B97F4A7C15ull ^ ((uint64_t)n * 0xC2B2AE3D27D4EB4Full), w;
    uint32_t i = 0;
    for (; i + 8u <= n; i += 8u) {
        memcpy(&w, p + i, 8);
        h ^= w * 0x87C37B91114253D5ull;
        h = ((h << 31) | (h >> 33)) * 0x4CF5AD432745937Full;
    }
    for (; i < n; ++i) h = (h ^ p[i]) * 0x100000001B3ull;
    h ^= h >> 33; h *= 0xFF51AFD7ED558CCDull; h ^= h >> 33;
    return h;
}

/* The counters, at most every 10 s: after a hit (replayed, or compared in check mode). */
static void back_cache_log(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (now.tv_sec < back_cache_report) return;
    back_cache_report = now.tv_sec + 10;
    if (void_verbose || back_cache_stats.mismatches || back_cache_stats.replay_failures)
    void_log("[zlib-cache] calls %llu hits %llu stores %llu evictions %llu bytes %zu saved %llu MB mismatches %llu replay failures %llu",
             (unsigned long long)back_cache_stats.calls, (unsigned long long)back_cache_stats.hits,
             (unsigned long long)back_cache_stats.stores, (unsigned long long)back_cache_stats.evictions,
             back_cache_bytes, (unsigned long long)(back_cache_stats.saved_bytes >> 20),
             (unsigned long long)back_cache_stats.mismatches,
             (unsigned long long)back_cache_stats.replay_failures);
}

static void back_cached_free(back_cached *e)
{
    back_cache_bytes -= (size_t)e->in_len + e->out_len + (size_t)e->chunk_count * 8u;
    free(e->in); free(e->out); free(e->chunks); free(e);
}

static void back_cache_trim(void)
{
    while (back_cache_bytes > BACK_CACHE_BUDGET) {
        back_cached **tail = NULL;
        for (back_cached **link = &back_cache; *link; link = &(*link)->next)
            if (!(*link)->pins) tail = link;
        if (!tail) break;
        back_cached *old = *tail;
        *tail = old->next;
        back_cached_free(old);
        ++back_cache_stats.evictions;
    }
}

static int back_record_grow(void **p, uint32_t *cap, uint32_t need, uint32_t unit)
{
    if (need <= *cap) return 1;
    uint32_t n = *cap ? *cap : 4096u;
    while (n < need) { if (n > 0x7FFFFFFFu / 2u) return 0; n *= 2u; }
    void *q = realloc(*p, (size_t)n * unit);
    if (!q) return 0;
    *p = q; *cap = n;
    return 1;
}

/* A failure on cached output must publish that callback's input prefix, not
 * the successful recording's final consumed count. Native inflateBack keeps
 * its input cursor private until return, so recover it with a private decoder
 * only on failure. No guest callback is repeated and guest window mutations
 * made by the failed callback remain untouched. Allocate/init before replay:
 * if that fails we can still take ordinary inflate with no prior side effects. */
typedef struct { uint32_t index, fail_at; } back_prefix;
static unsigned back_prefix_input(void *opaque, z_const unsigned char **buffer)
{
    (void)opaque; *buffer = NULL; return 0;
}
static int back_prefix_output(void *opaque, unsigned char *buffer, unsigned count)
{
    back_prefix *prefix = opaque;
    (void)buffer; (void)count;
    return prefix->index++ == prefix->fail_at;
}
#endif

static unsigned back_input(void *opaque, z_const unsigned char **buffer)
{
    back_callbacks *c = opaque;
#ifndef HOMM5_LEGACY_UI
    c->input_called = 1;
#endif
    /* inflateBack runs without the machine. The callback cell, VM tables and
     * void_call_guest all require our thread's registers to be loaded first. */
    void_blocking_end();
    uint32_t cell = c->stream->token + 4;
    MEM32(cell) = 0;
    const uint32_t args[] = {c->in_desc, cell};
    uint32_t count = void_call_guest(c->input, 2, args, 0), pointer = MEM32(cell);
    if (count && (!pointer || !void_vm_readable(pointer, count))) { pointer = 0; count = 0; }
    *buffer = pointer ? GPTR(pointer) : NULL;
    void_blocking_begin();
    return count;
}

static int back_output(void *opaque, unsigned char *buffer, unsigned count)
{
    back_callbacks *c = opaque;
    uintptr_t offset = (uintptr_t)buffer - (uintptr_t)GPTR(c->stream->window);
    if (offset > c->stream->window_size || count > c->stream->window_size - offset) return 1;
#ifndef HOMM5_LEGACY_UI
    if (back_trace > 0) {
        uint32_t h = c->hash;
        for (unsigned i = 0; i < count; ++i) h = (h ^ buffer[i]) * 0x01000193u;
        c->hash = h;
        c->bytes += count;
    }
    if (c->recording) {
        if (c->rec_len + (uint64_t)count > BACK_CACHE_MAX_OUT ||
            !back_record_grow((void **)&c->rec, &c->rec_cap, c->rec_len + count, 1u) ||
            !back_record_grow((void **)&c->chunks, &c->chunk_cap, c->chunk_count * 2u + 2u, 4u)) {
            c->recording = 0;
        } else {
            memcpy(c->rec + c->rec_len, buffer, count);
            c->rec_len += count;
            c->chunks[c->chunk_count * 2u] = (uint32_t)offset;
            c->chunks[c->chunk_count * 2u + 1u] = count;
            ++c->chunk_count;
        }
    }
#endif
    const uint32_t args[] = {c->out_desc, c->stream->window + (uint32_t)offset, count};
    void_blocking_end();
    int result = (int)void_call_guest(c->output, 3, args, 0);
    void_blocking_begin();
    return result;
}

static void native_back(void)
{
    uint32_t guest = MEM32(g_esp + 4);
    back_stream *s = back_find(guest);
    if (!s) { original_back(); return; }
    back_callbacks c = {s, MEM32(g_esp + 8), MEM32(g_esp + 12), MEM32(g_esp + 16), MEM32(g_esp + 20)};
#ifndef HOMM5_LEGACY_UI
    c.bytes = 0;
    c.hash = 0x811C9DC5u;
    if (back_trace < 0) {
        char path[512];
        snprintf(path, sizeof path, "%s/zlib_trace", void_data_dir());
        back_trace = access(path, F_OK) == 0;
        if (back_trace) void_log("[zlib-trace] on");
    }
    struct timespec t0, t1;
    if (back_trace > 0) clock_gettime(CLOCK_MONOTONIC, &t0);
#endif
    if (s->busy || !void_vm_writable(guest, 56) || MEM32(guest + 28) != s->token ||
        !void_dispatch_find(c.input) || !void_dispatch_find(c.output) ||
        !void_vm_writable(s->window, s->window_size)) { back_return(Z_STREAM_ERROR); return; }
    uint32_t input = MEM32(guest), count = MEM32(guest + 4);
    if (input && count && !void_vm_readable(input, count)) { back_return(Z_STREAM_ERROR); return; }
#ifndef HOMM5_LEGACY_UI
    if (back_cache_mode < 0) {
        char path[512];
        snprintf(path, sizeof path, "%s/zlib_cache_off", void_data_dir());
        if (!access(path, F_OK)) back_cache_mode = 0;
        else {
            snprintf(path, sizeof path, "%s/zlib_cache_check", void_data_dir());
            back_cache_mode = access(path, F_OK) ? 1 : 2;
        }
        void_log("[zlib-cache] %s", back_cache_mode == 0 ? "off (zlib_cache_off)" : back_cache_mode == 2 ? "on (check mode)" : "on");
    }
    back_cached *hit = NULL;
    uint64_t key = 0;
    if (back_cache_mode > 0 && input && count && count <= BACK_CACHE_MAX_IN) {
        ++back_cache_stats.calls;
        const uint8_t *in = GPTR(input);
        key = back_key(in, count);
        back_cached **link = &back_cache;
        for (back_cached *e = back_cache; e; link = &e->next, e = e->next) {
            if (e->key == key && e->in_len == count && e->window_size == s->window_size && !memcmp(e->in, in, count)) {
                *link = e->next; e->next = back_cache; back_cache = e;   /* most recently used */
                hit = e;
                break;
            }
        }
        if (hit && back_cache_mode == 1) {
            uint8_t *private_window = malloc(s->window_size);
            z_stream repair = {0};
            unsigned bits = 0;
            for (uint32_t w = s->window_size; w > 1; w >>= 1) ++bits;
            int ready = private_window && inflateBackInit(&repair, (int)bits, private_window) == Z_OK;
            if (!ready) {
                free(private_window);
                hit = NULL; /* ordinary inflate below; guest has observed no replay */
                goto back_no_replay;
            }
            ++hit->pins;
            s->busy = 1;
            int result = hit->result;
            uint32_t pos = 0, consumed = hit->consumed;
            for (uint32_t i = 0; i < hit->chunk_count; ++i) {
                const uint32_t off = hit->chunks[2u * i], len = hit->chunks[2u * i + 1u];
                memcpy(GPTR(s->window + off), hit->out + pos, len);
                pos += len;
                const uint32_t args[] = {c.out_desc, s->window + off, len};
                if (void_call_guest(c.output, 3, args, 0)) {   /* the inflate would have stopped here too */
                    back_prefix prefix = {0, i};
                    repair.next_in = hit->in;
                    repair.avail_in = hit->in_len;
                    void_blocking_begin();
                    result = inflateBack(&repair, back_prefix_input, &prefix, back_prefix_output, &prefix);
                    void_blocking_end();
                    consumed = (uint32_t)(repair.next_in - hit->in);
                    ++back_cache_stats.replay_failures;
                    void_log("[zlib-cache] replay: output callback failed at chunk %u/%u", i, hit->chunk_count);
                    break;
                }
            }
            ++back_cache_stats.hits;
            if (result == Z_STREAM_END) back_cache_stats.saved_bytes += pos;
            MEM32(guest) = input + consumed;
            MEM32(guest + 4) = count - consumed;
            MEM32(guest + 24) = 0;   /* inflateBack clears msg; Z_STREAM_END leaves it NULL */
            inflateBackEnd(&repair);
            free(private_window);
            s->busy = 0;
            --hit->pins;
            back_cache_log();
            back_return(result);
            return;
        }
back_no_replay:;
        uint64_t *seen = &back_seen[key & 4095u];
        if (hit || *seen == key) c.recording = 1;
        else *seen = key;
    }
    if (hit) ++hit->pins; /* check mode also keeps a hit across real callbacks */
#endif
    s->native.next_in = input ? GPTR(input) : NULL;
    s->native.avail_in = input ? count : 0;
    s->busy = 1;
    /* As native deflate, only caller-owned buffers and native zlib state are
     * accessed while released. busy pins s (including its window/token) until
     * we reacquire; callbacks temporarily reacquire before any guest work.
     * Input can arrive entirely via callbacks, so its initial size is no
     * useful threshold. Keep the existing native registration/fallback policy. */
    void_loader_unpack();
    void_blocking_begin();
    int result = inflateBack(&s->native, back_input, &c, back_output, &c);
    void_blocking_end();
    s->busy = 0;
    /* Only these fields are part of inflateBack's public output contract. */
    MEM32(guest) = s->native.next_in ? (uint32_t)((uintptr_t)s->native.next_in - (uintptr_t)GPTR(0)) : 0;
    MEM32(guest + 4) = s->native.avail_in;
    MEM32(guest + 24) = back_message(s->native.msg);
#ifndef HOMM5_LEGACY_UI
    if (back_trace > 0) {
        clock_gettime(CLOCK_MONOTONIC, &t1);
        void_log("[zlib-trace] t %lld.%03ld us %lld out %llu hash %08X result %d",
                 (long long)t1.tv_sec, t1.tv_nsec / 1000000L,
                 (long long)((t1.tv_sec - t0.tv_sec) * 1000000LL + (t1.tv_nsec - t0.tv_nsec) / 1000),
                 (unsigned long long)c.bytes, c.hash, result);
    }
    if (c.recording) {
        const uint32_t consumed = s->native.next_in ? (uint32_t)(s->native.next_in - (const Bytef *)GPTR(input)) : 0;
        if (hit) {   /* check mode: the stored replay against this inflate */
            ++back_cache_stats.hits;
            if (result != hit->result || consumed != hit->consumed || c.rec_len != hit->out_len ||
                c.chunk_count != hit->chunk_count || memcmp(c.rec, hit->out, c.rec_len) ||
                memcmp(c.chunks, hit->chunks, (size_t)c.chunk_count * 8u)) {
                if (back_cache_stats.mismatches++ < 32)
                    void_log("[zlib-cache] MISMATCH in %u: result %d/%d consumed %u/%u out %u/%u chunks %u/%u",
                             count, result, hit->result, consumed, hit->consumed, c.rec_len, hit->out_len,
                             c.chunk_count, hit->chunk_count);
            }
            back_cache_log();
        } else if (result == Z_STREAM_END && !c.input_called && consumed <= count) {
            back_cached *e = calloc(1, sizeof *e);
            uint8_t *in = e ? malloc(count) : NULL;
            if (e && in) {
                memcpy(in, GPTR(input), count);
                e->key = key; e->in_len = count; e->consumed = consumed; e->out_len = c.rec_len;
                e->chunk_count = c.chunk_count; e->window_size = s->window_size; e->result = result;
                e->in = in; e->out = c.rec; e->chunks = c.chunks;
                c.rec = NULL; c.chunks = NULL;
                e->next = back_cache; back_cache = e;
                back_cache_bytes += (size_t)count + e->out_len + (size_t)e->chunk_count * 8u;
                ++back_cache_stats.stores;
                back_cache_trim();
            } else { free(e); free(in); }
        }
    }
    free(c.rec);
    free(c.chunks);
    if (hit) --hit->pins;
#endif
    back_return(result);
}

static void native_back_end(void)
{
    uint32_t guest = MEM32(g_esp + 4);
    back_stream *s = back_find(guest);
    if (!s) { original_end(); return; }
    if (s->busy || !void_vm_writable(guest, 56) || MEM32(guest + 28) != s->token ||
        !MEM32(guest + 36)) { back_return(Z_STREAM_ERROR); return; }
    int result = inflateBackEnd(&s->native);
    if (result == Z_OK) {
        back_stream **link = &streams;
        while (*link != s) link = &(*link)->next;
        *link = s->next;
        MEM32(guest + 28) = 0;
        void_gfree(s->token); free(s);
    }
    back_return(result);
}

/* ------------------------------------------------------------ deflate */
/* The game's deflate streams (saves: deflateInit_ at the default level in 32 KiB chunks;
 * deflateInit2_ level 9 raw -15 for one-shot buffers) run on zlib 1.3.1's deflate kept to
 * 1.2.3's per-call behaviour (zlib_deflate_native.c): every return code and every z_stream
 * field the guest sees is what zlib1.dll 1.2.3 leaves, call by call, and the bytes are the
 * same (tests/test_deflate_native.py against the DLL itself). Requests outside that tested
 * set (level 0, other window, memory or strategy values, custom allocators, versions or
 * sizes zlib1.dll refuses) keep the lifted DLL, as does <data>/native-deflate-original = 1;
 * <data>/native-deflate-live switches new streams live. The deflate state lives in native
 * memory, so the guest heap no longer holds it (as with inflateBack above) and strm->state is
 * a small guest token; the registers a cdecl callee may clobber are not reproduced. Every
 * stream logs its parameters, sizes and time when it ends, in both modes. zlib1.dll is the
 * same code in all three editions (1.2.3, one export table). */
enum { DEFLATE_INIT = 0x15001660u, DEFLATE_INIT2 = 0x15001690u, DEFLATE_RUN = 0x15001C70u,
       DEFLATE_END = 0x150024B0u, GUEST_ERRMSG = 0x1500EDD8u };
typedef struct deflate_stream {
    struct deflate_stream *next;
    uint32_t guest, token, serial;
    h5z_stream *native;                 /* NULL: the lifted zlib1.dll runs it (timed only) */
    int is_native, level, bits, calls;
    uint64_t in, out, ns;
} deflate_stream;
static deflate_stream *deflates;
static uint32_t deflate_serial;
static void_fn original_deflate_init, original_deflate_init2, original_deflate_run, original_deflate_end;

static int deflate_live_read(char *first)
{
    char path[1024];
    const char *directory = void_data_dir();
    int length = directory ? snprintf(path, sizeof path, "%s/native-deflate-live", directory) : -1;
    if (length < 0 || (size_t)length >= sizeof path) return 0;
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
    int c = fgetc(file);
    fclose(file);
    *first = c == EOF ? 0 : (char)c;
    return 1;
}

/* As vertex_native.c: a live file present at the first stream is read again at most once a
 * second ('1' the lifted DLL, anything else native); it decides for streams started later. */
static int deflate_original_choice(int cached)
{
    static int live = -2;               /* -2 not looked at, -1 no live file, 0/1 the live choice */
    static uint64_t next_read;
    char first = 0;
    if (live == -1) return cached;
    if (live == -2) {
        if (!deflate_live_read(&first)) { live = -1; return cached; }
    } else {
        const uint64_t now = void_perf_now_ns();
        if (now < next_read) return live;
        if (!deflate_live_read(&first)) first = live ? '1' : '0';
    }
    const int next = first == '1';
    next_read = void_perf_now_ns() + 1000000000ull;
    if (next != live) void_log("[deflate-native] live original=%d", next);
    live = next;
    return next;
}

static int deflate_native_enabled(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    const int cached = void_native_mode_get(&cache, "native-deflate-original", "[deflate-native] original=%d (cached for this process)");
    return !deflate_original_choice(cached);
}

static deflate_stream *deflate_find(uint32_t guest)
{
    for (deflate_stream *s = deflates; s; s = s->next) if (s->guest == guest) return s;
    return NULL;
}

static void deflate_forget(deflate_stream *s, int result)
{
    if (s->calls || result || void_verbose)
        void_log("[deflate-native] stream %u %s: level %d bits %d, %llu -> %llu bytes in %d calls, %.2f ms, end %d",
                 s->serial, s->is_native ? "native" : "original", s->level, s->bits, (unsigned long long)s->in,
                 (unsigned long long)s->out, s->calls, (double)s->ns / 1e6, result);
    deflate_stream **link = &deflates;
    while (*link != s) link = &(*link)->next;
    *link = s->next;
    if (s->token) void_gfree(s->token);
    free(s);
}

/* deflateInit_ and deflateInit2_ (cdecl). */
static void deflate_start(void_fn original, uint32_t guest, int level, int method, int bits, int memory,
                          int strategy, uint32_t version, uint32_t size)
{
    deflate_stream *old = deflate_find(guest);
    if (old) {                          /* a re-init: zlib1.dll would drop the old state */
        if (old->native) h5z_deflate_end(old->native);
        old->native = NULL;
        deflate_forget(old, 1);   /* (logged as ended by a re-init) */
    }
    const int proven = method == 8 && memory == 8 && strategy == 0 && (bits == 15 || bits == -15) &&
                       (level == -1 || (level >= 1 && level <= 9)) && size == 56 && guest &&
                       void_vm_writable(guest, 56) && version && void_vm_readable(version, 1) && MEM8(version) == '1' &&
                       (!MEM32(guest + 32) || MEM32(guest + 32) == GUEST_ZALLOC) &&
                       (!MEM32(guest + 36) || MEM32(guest + 36) == GUEST_ZFREE);
    h5z_stream *native = NULL;
    uint32_t token = 0;
    if (!proven || !deflate_native_enabled() || h5z_deflate_init(&native, level, 8, bits, 8, 0) != 0 ||
        !(token = void_galloc(8))) {
        if (native) h5z_deflate_end(native);
        original();
        if (g_eax == 0 && guest) {      /* Z_OK: time the lifted stream too */
            deflate_stream *s = calloc(1, sizeof *s);
            if (s) {
                s->guest = guest; s->serial = ++deflate_serial; s->level = level; s->bits = bits;
                s->next = deflates; deflates = s;
            }
        }
        return;
    }
    deflate_stream *s = calloc(1, sizeof *s);
    if (!s) { h5z_deflate_end(native); void_gfree(token); original(); return; }
    s->guest = guest; s->token = token; s->serial = ++deflate_serial; s->native = native; s->is_native = 1;
    s->level = level; s->bits = bits;
    s->next = deflates; deflates = s;
    /* zlib 1.2.3 deflateInit2_ and deflateReset: msg, allocators, state, totals, type, adler. */
    MEM32(guest + 24) = 0;
    if (!MEM32(guest + 32)) { MEM32(guest + 32) = GUEST_ZALLOC; MEM32(guest + 40) = 0; }
    if (!MEM32(guest + 36)) MEM32(guest + 36) = GUEST_ZFREE;
    MEM32(guest + 28) = token;
    MEM32(guest + 8) = 0; MEM32(guest + 20) = 0;
    MEM32(guest + 44) = 2;              /* Z_UNKNOWN */
    MEM32(guest + 48) = 1;              /* adler32 of nothing */
    g_eax = 0; g_esp += 4;
}

static void native_deflate_init(void)
{
    const uint32_t e = g_esp;
    deflate_start(original_deflate_init, MEM32(e + 4), (int32_t)MEM32(e + 8), 8, 15, 8, 0, MEM32(e + 12), MEM32(e + 16));
}

static void native_deflate_init2(void)
{
    const uint32_t e = g_esp;
    deflate_start(original_deflate_init2, MEM32(e + 4), (int32_t)MEM32(e + 8), (int32_t)MEM32(e + 12),
                  (int32_t)MEM32(e + 16), (int32_t)MEM32(e + 20), (int32_t)MEM32(e + 24), MEM32(e + 28), MEM32(e + 32));
}

static void native_deflate_run(void)
{
    const uint32_t guest = MEM32(g_esp + 4);
    const int flush = (int32_t)MEM32(g_esp + 8);
    deflate_stream *s = deflate_find(guest);
    if (!s) { original_deflate_run(); return; }
    const uint64_t start = void_perf_now_ns();
    const uint32_t in0 = MEM32(guest + 8), out0 = MEM32(guest + 20);
    if (!s->native) {
        original_deflate_run();
    } else {
        int result = Z_STREAM_ERROR;    /* zlib1.dll: flush outside Z_NO_FLUSH..Z_FINISH */
        const uint32_t next_in = MEM32(guest), avail_in = MEM32(guest + 4);
        const uint32_t next_out = MEM32(guest + 12), avail_out = MEM32(guest + 16);
        if (MEM32(guest + 28) == s->token && flush >= 0 && flush <= 4 &&
            (!next_in || !avail_in || void_vm_readable(next_in, avail_in)) &&
            (!next_out || !avail_out || void_vm_writable(next_out, avail_out))) {
            h5z_io io = {next_in ? (const uint8_t *)GPTR(next_in) : NULL, avail_in, in0,
                         next_out ? (uint8_t *)GPTR(next_out) : NULL, avail_out, out0,
                         MEM32(guest + 48), (int32_t)MEM32(guest + 44), -1};
            /* A save's big chunks (1.5 MB in 14 calls, 56 ms, at a new day's autosave on the test tablet)
             * held the machine and kept FMOD's producer out for 75 ms. The engine touches only
             * this stream's state and the guest buffers checked above, so a big call runs with
             * the machine released, as the lifted deflate offered it at its loops; the many tiny
             * calls (about 180 bytes each) keep it, a hand-over would cost more than they do. */
            const int release = avail_in >= DEFLATE_RELEASE_BYTES;
            if (release) void_blocking_begin();
            result = h5z_deflate(s->native, &io, flush);
            if (release) void_blocking_end();
            MEM32(guest) = io.next_in ? GVA(io.next_in) : 0;
            MEM32(guest + 4) = io.avail_in;
            MEM32(guest + 8) = io.total_in;
            MEM32(guest + 12) = io.next_out ? GVA(io.next_out) : 0;
            MEM32(guest + 16) = io.avail_out;
            MEM32(guest + 20) = io.total_out;
            MEM32(guest + 44) = (uint32_t)io.data_type;
            MEM32(guest + 48) = io.adler;
            if (io.message >= 0) MEM32(guest + 24) = MEM32(GUEST_ERRMSG + 4u * (uint32_t)io.message);
        }
        g_eax = (uint32_t)result; g_esp += 4;
    }
    s->calls++;
    s->in += (uint32_t)(MEM32(guest + 8) - in0);
    s->out += (uint32_t)(MEM32(guest + 20) - out0);
    s->ns += void_perf_now_ns() - start;
}

static void native_deflate_end(void)
{
    const uint32_t guest = MEM32(g_esp + 4);
    deflate_stream *s = deflate_find(guest);
    if (!s) { original_deflate_end(); return; }
    if (!s->native) {
        original_deflate_end();
        deflate_forget(s, (int32_t)g_eax);
        return;
    }
    if (MEM32(guest + 28) != s->token) { g_eax = (uint32_t)Z_STREAM_ERROR; g_esp += 4; return; }
    const int result = h5z_deflate_end(s->native);
    s->native = NULL;
    MEM32(guest + 28) = 0;              /* strm->state = Z_NULL */
    deflate_forget(s, result);
    g_eax = (uint32_t)result; g_esp += 4;
}

void void_zlib_init(void)
{
    if (original_adler || original_init || original_deflate_run) return;
    original_adler = void_dispatch_find(0x15001000u);
    if (original_adler) void_dispatch_add(0x15001000u, native_adler);
    void_zlib_writer_init();
    void_fn init = void_dispatch_find(BACK_INIT), run = void_dispatch_find(BACK_RUN), end = void_dispatch_find(BACK_END);
    if (init && run && end) {
        original_init = init; original_back = run; original_end = end;
        void_dispatch_add(BACK_INIT, native_back_init);
        void_dispatch_add(BACK_RUN, native_back);
        void_dispatch_add(BACK_END, native_back_end);
        void_log("[zlib] native inflateBack for default allocators; lifted fallback retained");
    }
    void_fn dinit = void_dispatch_find(DEFLATE_INIT), dinit2 = void_dispatch_find(DEFLATE_INIT2);
    void_fn drun = void_dispatch_find(DEFLATE_RUN), dend = void_dispatch_find(DEFLATE_END);
    if (dinit && dinit2 && drun && dend) {
        original_deflate_init = dinit; original_deflate_init2 = dinit2;
        original_deflate_run = drun; original_deflate_end = dend;
        void_dispatch_add(DEFLATE_INIT, native_deflate_init);
        void_dispatch_add(DEFLATE_INIT2, native_deflate_init2);
        void_dispatch_add(DEFLATE_RUN, native_deflate_run);
        void_dispatch_add(DEFLATE_END, native_deflate_end);
        void_log("[zlib] native deflate (zlib 1.3.1 kept to 1.2.3 call by call); lifted fallback retained");
    }
}
