"""The upload of the user-geometry pool: a draw copies the written pages it reads, the others stay pending.

The renderer's own functions (index scan, range, page bits, flush, versioned buffer write) run against a model of
the engine's allocator and of a GPU that executes the draws a few frames late. Every element a queued draw reads
must hold, when it is executed, the bytes the guest had at the draw."""
import re
import unittest

from h5r_dirty_helpers import BUILTINS
from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe

HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#pragma warning(disable:4100 4189 4505 4127 4244 4245 4267)
#define H5R_LOG(...) ((void)0)
#define GPTR(p) (p)
#define D3DUSAGE_DYNAMIC 0x200u
#define AUDIT_GL(...) ((void)0)
#define AUDIT_GL_RESULT(type, ...) ((type)0)
#define h5q_validation_failed(v) 0
typedef unsigned char GLboolean;
#define void_blocking_begin() ((void)0)
#define void_blocking_end() ((void)0)
#define own_thread() ((void)0)
enum { H5R_WRITE_DISCARD, H5R_WRITE_NOOVERWRITE, H5R_WRITE_PLAIN, H5R_STAMP_PAGE = 4096 };
typedef struct h5r_buffer h5r_buffer;
typedef struct h5r_device h5r_device;
typedef struct { void (*buffer_write)(h5r_device *, h5r_buffer *, uint32_t, uint32_t, const void *, int); } h5r_backend;
typedef struct { uint16_t stream, offset; uint8_t type; } element;
typedef struct { int count; element el[4]; } h5r_decl;
struct h5r_device {
    const h5r_backend *be; unsigned frame; uint64_t upload_bytes, upload_pool;
    struct { h5r_decl *decl; h5r_buffer *streams[16], *indices; uint32_t stream_stride[16], stream_offset[16]; } st;
};
struct h5r_buffer {
    h5r_device *dev; uint32_t size, usage, pool, format, dirty_lo, dirty_hi, page_count, dirty_page_count, serial, stamp, *page_stamps;
    int index, span_tracked, discard_pending, overwrite_pending, locks;
    uint8_t *shadow; uint64_t *dirty_pages; void *backend;
};
typedef struct {
    const void *up_vertices, *up_indices; int indexed, range_valid, up_index32;
    uint32_t min_index, num_vertices, start, count, up_index_bytes, up_index_at; int32_t base_vertex; int up_index_placed;
} h5r_draw;
enum { VERSIONS = 8, LATENCY = 2 };
typedef struct { unsigned name; uint8_t *map; uint64_t used; } gl_buf_version;
typedef struct { unsigned name; uint32_t size; int index, dynamic, persistent, count, cur; gl_buf_version v[VERSIONS]; } gl_buf;
static struct { uint64_t frame, completed; } G;
static int h5r_gles_pool_ranges, h5r_gles_index_copy = 1, h5r_gles_geometry_sample;
/* h5r_gles.c: the copy into the stream ring that finds the range too; now and then the ring refuses. */
static uint32_t h5r_gles_place_indices(const void *src, uint32_t isize, uint32_t count, uint32_t *lo, uint32_t *hi);
static uint64_t placed;
static uint64_t whole_copies, writes_hash, write_count;

/* ---- the GPU: draws wait in a queue and read their buffer version when their frame completes */
typedef struct { uint64_t frame; const uint8_t *at; uint32_t bytes; uint8_t expect[16]; } fetch;
static fetch *queue; static size_t queued, executed, queue_cap; static uint64_t wrong, fetches;
static void gpu_run(uint64_t frame)
{
    for (; executed < queued && queue[executed].frame <= frame; ++executed) {
        const fetch *f = &queue[executed];
        ++fetches;
        if (memcmp(f->at, f->expect, f->bytes)) ++wrong;
    }
    if (frame > G.completed) G.completed = frame;
    if (frame >= G.frame) G.frame = frame + 1;     /* a frame that was waited for is over */
    if (executed == queued) executed = queued = 0;
}
static void frames_poll(void) { if (G.frame > LATENCY) gpu_run(G.frame - LATENCY); }
static void frames_wait(uint64_t frame) { gpu_run(frame); }
static int buf_version_new(gl_buf *g)
{
    if (g->count == VERSIONS) return -1;
    gl_buf_version *v = &g->v[g->count];
    v->map = (uint8_t *)malloc(g->size); assert(v->map);
    memset(v->map, 0xEE, g->size);                 /* a new version holds nothing of the old one */
    v->name = 1u + (unsigned)g->count; v->used = 0;
    return g->count++;
}
static void h5r_pool_uploaded(h5r_buffer *b, uint32_t at, uint32_t size) { (void)b; (void)at; (void)size; }
static int stream_fits(uint64_t vertices, uint64_t indices) { return vertices + indices <= (2u << 20); }
static void gl_buffer_write(h5r_device *d, h5r_buffer *b, uint32_t offset, uint32_t size, const void *data, int mode);
static void traced_write(h5r_device *d, h5r_buffer *b, uint32_t offset, uint32_t size, const void *data, int mode)
{
    gl_buf *g = (gl_buf *)b->backend; int before = g->cur;
    gl_buffer_write(d, b, offset, size, data, mode);
    if (mode == H5R_WRITE_PLAIN && g->cur != before) ++whole_copies;
    writes_hash = (writes_hash ^ offset ^ ((uint64_t)size << 24) ^ ((uint64_t)mode << 56)) * 0x100000001B3ull; ++write_count;
}
static const h5r_backend h5r_gles_backend = {traced_write}, h5r_vulkan_backend = {traced_write};
#include "tree.h"

/* ---- the game */
static uint64_t state;
static uint32_t rnd(uint32_t n) { state ^= state << 13; state ^= state >> 7; state ^= state << 17; return (uint32_t)((state >> 11) % n); }
enum { SIZE = (1u << 20) + 20, LIVE = 48, INDICES = 6144 };
static const uint8_t WIDTH[17] = {4, 8, 12, 16, 4, 4, 4, 8, 4, 4, 8, 4, 8, 4, 4, 4, 8};
typedef struct { uint32_t at, cap, used, stride; uint64_t last; } allocation;
typedef struct { h5r_buffer b; gl_buf g; allocation live[LIVE]; uint32_t next; } pool;
static pool pools[2];
static uint16_t index16[INDICES]; static uint32_t index32[INDICES];
static uint64_t draws, ranged, plain_locks, discards, frames;

static void pool_start(pool *p, h5r_device *d)
{
    memset(p, 0, sizeof *p);
    p->b.dev = d; p->b.size = SIZE; p->b.usage = D3DUSAGE_DYNAMIC; p->b.span_tracked = 1; p->b.dirty_lo = UINT32_MAX;
    p->b.shadow = (uint8_t *)calloc(1, SIZE); p->b.backend = &p->g; p->g.size = SIZE; p->g.persistent = 1;
    assert(!buf_version_new(&p->g)); p->g.name = p->g.v[0].name;
    buffer_pages_start(&p->b); assert(p->b.dirty_pages);
}
static void pool_free(pool *p)
{
    for (int i = 0; i < p->g.count; ++i) free(p->g.v[i].map);
    free(p->b.shadow); free(p->b.dirty_pages);
}
static void scribble(pool *p, uint32_t at, uint32_t bytes) { for (uint32_t i = 0; i + 4 <= bytes; i += 4) *(uint32_t *)(p->b.shadow + at + i) = rnd(UINT32_MAX); }
static void allocate(pool *p)
{
    static const uint32_t classes[] = {8, 13, 21, 34, 55, 89, 144, 233, 377, 610, 987, 1597}, strides[] = {12, 20, 24, 28, 32, 36, 44, 48};
    allocation a; a.stride = strides[rnd(8)]; a.cap = classes[rnd(12)]; a.used = 1 + rnd(a.cap); a.last = 0;
    p->next = (p->next + a.stride - 1) / a.stride * a.stride;
    if ((uint64_t)p->next + (uint64_t)a.cap * a.stride > SIZE) {
        p->next = 0;
        if (!rnd(3)) {                             /* the allocator restarts: DISCARD, nothing is waited for */
            p->b.discard_pending = 1; h5r_buffer_mark(&p->b, 0, SIZE); ++discards;
            for (int i = 0; i < LIVE; ++i) p->live[i].last = 0;
        }
    }
    a.at = p->next; p->next += a.cap * a.stride;
    for (int i = 0; i < LIVE; ++i) {
        allocation *o = &p->live[i];
        if (!o->cap || o->at >= p->next || a.at >= o->at + o->cap * o->stride) continue;
        if (o->last > G.completed) frames_wait(o->last);           /* the engine's event query before it reuses memory */
        o->cap = 0;
    }
    h5r_buffer_mark(&p->b, a.at, p->next);                         /* Lock */
    scribble(p, a.at, a.used * a.stride);
    h5r_buffer_mark(&p->b, a.at, p->next);                         /* Unlock */
    allocation *slot = &p->live[rnd(LIVE)];
    if (slot->last > G.completed) frames_wait(slot->last);         /* the model forgets it: finish its draws */
    *slot = a;
}
static void expect(pool *p, uint32_t at, uint32_t bytes)
{
    if (queued == queue_cap) { queue_cap = queue_cap ? 2 * queue_cap : 65536; queue = (fetch *)realloc(queue, queue_cap * sizeof *queue); assert(queue); }
    fetch *f = &queue[queued++];
    f->frame = G.frame; f->at = p->g.v[p->g.cur].map + at; f->bytes = bytes; memcpy(f->expect, p->b.shadow + at, bytes);
}
static void draw_one(h5r_device *d, h5r_decl *decl, int gathering)
{
    int source[2] = {(int)rnd(2), (int)rnd(2)}, streams = 1 + !rnd(6);
    allocation *a[2] = {0};
    for (int s = 0; s < streams; ++s) { a[s] = &pools[source[s]].live[rnd(LIVE)]; if (!a[s]->cap) return; }
    uint32_t used = a[0]->used; if (streams == 2 && a[1]->used < used) used = a[1]->used;
    h5r_draw draw; memset(&draw, 0, sizeof draw);
    decl->count = 0;
    for (int s = 0; s < streams; ++s) for (int i = 1 + (int)rnd(2); i; --i) {
        element *e = &decl->el[decl->count++]; uint32_t t = rnd(17), room = a[s]->stride > WIDTH[t] ? a[s]->stride - WIDTH[t] : 0;
        e->stream = (uint16_t)s; e->type = (uint8_t)t;
        e->offset = (uint16_t)(rnd(12) ? rnd(room / 4 + 1) * 4 : rnd(a[s]->stride / 4) * 4);     /* some cross their record */
    }
    uint32_t first = rnd(used), n = 1 + rnd(used - first), wide = !rnd(3);
    /* One vertex numbering for all streams: through the stream offsets, or through the base vertex alone. */
    int by_offset = streams == 2 || rnd(2);
    int64_t vertex = by_offset ? first : (int64_t)a[0]->at / a[0]->stride + first;
    for (int s = 0; s < streams; ++s) {
        d->st.streams[s] = &pools[source[s]].b; d->st.stream_stride[s] = a[s]->stride;
        d->st.stream_offset[s] = by_offset ? a[s]->at : 0;
    }
    h5r_buffer ib; memset(&ib, 0, sizeof ib); ib.index = 1; ib.dirty_lo = UINT32_MAX; ib.format = wide ? 102u : 101u;
    ib.size = wide ? sizeof index32 : sizeof index16; ib.shadow = wide ? (uint8_t *)index32 : (uint8_t *)index16; ib.usage = D3DUSAGE_DYNAMIC;
    d->st.indices = &ib;
    draw.indexed = rnd(12) != 0;
    if (draw.indexed) {
        uint32_t shift = rnd(3) ? 0 : rnd(wide ? 1000000 : 60000);                   /* a negative base vertex too */
        if (!shift && !by_offset) shift = (uint32_t)(vertex - first) & 0x7FFFu;
        draw.base_vertex = (int32_t)(vertex - shift - (wide ? 0 : 0)); draw.count = 3 * (1 + rnd(40)); draw.start = rnd(INDICES - draw.count + 1);
        if (!wide && (uint64_t)shift + n > 65535) n = 65535 - shift;
        for (uint32_t i = 0; i < draw.count; ++i) {
            uint32_t v = shift + rnd(n);
            if (wide) index32[draw.start + i] = v; else index16[draw.start + i] = (uint16_t)v;
        }
        draw.min_index = shift + rnd(n); draw.num_vertices = 1;                       /* the game's own words: not to be trusted */
        if (!rnd(10)) ib.usage = 0;                                                    /* no index scan: nothing is known */
    } else { draw.start = (uint32_t)vertex; draw.count = n; }
    uint32_t start = draw.start, count = draw.count; int32_t base = draw.base_vertex;
    if (gathering && !rnd(3)) draw.up_vertices = pools[source[0]].b.shadow;           /* gathered: reads the guest copy */
    else (void)stream_pool_indices(d, &draw);
    if (draw.up_vertices) { flush_streams(d, &draw); return; }
    flush_streams(d, &draw);
    ++draws; ranged += draw.range_valid || !draw.indexed;
    for (int s = 0; s < streams; ++s) {
        pool *p = &pools[source[s]]; p->g.v[p->g.cur].used = G.frame; a[s]->last = G.frame;
        for (uint32_t i = 0; i < count; ++i) {
            int64_t v = draw.indexed ? (int64_t)base + (wide ? index32[start + i] : index16[start + i]) : (int64_t)start + i;
            for (int e = 0; e < decl->count; ++e) {
                if (decl->el[e].stream != s) continue;
                int64_t at = (int64_t)d->st.stream_offset[s] + v * a[s]->stride + decl->el[e].offset;
                uint32_t width = WIDTH[decl->el[e].type];
                /* past the allocation lies another one, which may be rewritten while this draw waits */
                if (at + width > (int64_t)a[s]->at + (int64_t)a[s]->cap * a[s]->stride) continue;
                assert(at >= a[s]->at && at + width <= SIZE);
                expect(p, (uint32_t)at, width);
            }
        }
    }
}
typedef struct { uint64_t bytes, hash, writes, whole, plain, wrong, fetches, draws, ranged; } result;
static result play(const h5r_backend *be, int ranges, uint64_t seed, uint32_t steps, int with_plain)
{
    h5r_device d; h5r_decl decl; memset(&d, 0, sizeof d); memset(&decl, 0, sizeof decl);
    state = seed; memset(&G, 0, sizeof G); G.frame = 1; h5r_gles_pool_ranges = ranges; d.be = be; d.st.decl = &decl;
    queued = executed = 0; wrong = fetches = whole_copies = write_count = draws = ranged = plain_locks = 0; writes_hash = 0xCBF29CE484222325ull;
    pool_start(&pools[0], &d); pool_start(&pools[1], &d);
    int gathering = 0;
    for (uint32_t step = 0; step < steps; ++step) {
        uint32_t r = rnd(1000);
        if (r < 330) allocate(&pools[rnd(2)]);
        else if (r < 332 && with_plain) {          /* a lock without a promise: any live allocation is rewritten in place */
            pool *p = &pools[rnd(2)]; allocation *a = &p->live[rnd(LIVE)];
            p->b.overwrite_pending = 1; h5r_buffer_mark(&p->b, 0, SIZE); ++plain_locks;
            if (a->cap) scribble(p, a->at, a->used * a->stride);
        } else if (r < 336) gathering = !gathering;
        else if (r < 350) { ++G.frame; ++frames; ++d.frame; frames_poll(); }
        else draw_one(&d, &decl, gathering);
    }
    gpu_run(G.frame);
    result out = {d.upload_pool, writes_hash, write_count, whole_copies, plain_locks, wrong, fetches, draws, ranged};
    pool_free(&pools[0]); pool_free(&pools[1]);
    return out;
}
/* The edges one by one: which pages a draw copies, and which stay pending. */
static const char *edges(void)
{
    h5r_device d; h5r_decl decl; h5r_draw draw; memset(&d, 0, sizeof d); memset(&decl, 0, sizeof decl);
    memset(&G, 0, sizeof G); G.frame = 1; h5r_gles_pool_ranges = 1; d.be = &h5r_gles_backend; d.st.decl = &decl; state = 7;
    pool_start(&pools[0], &d); h5r_buffer *b = &pools[0].b; const uint8_t *gpu = pools[0].g.v[0].map;
    enum { PAGE = BUFFER_PAGE_SIZE, IN_PAGE = PAGE / 32, LAST = (SIZE / 32 - 1) * 32 };
    const uint32_t pages = b->page_count; assert(pages == SIZE / PAGE + (SIZE % PAGE != 0));
    d.st.streams[0] = d.st.streams[1] = b; d.st.stream_stride[0] = d.st.stream_stride[1] = 32;
#define FRESH() (h5r_buffer_flush(b, 0, SIZE), scribble(&pools[0], 0, SIZE), h5r_buffer_mark(b, 0, SIZE), \
    memset(&draw, 0, sizeof draw), draw.indexed = draw.range_valid = 1, decl.count = 1, decl.el[0].stream = 0, decl.el[0].offset = 0, \
    decl.el[0].type = 2, d.st.stream_offset[0] = d.st.stream_offset[1] = 0)
#define COPIED(n) (flush_streams(&d, &draw), b->dirty_page_count == pages - (n))
#define SAME(at, n) (!memcmp(gpu + (at), b->shadow + (at), n))
    FRESH(); draw.min_index = IN_PAGE - 8; draw.num_vertices = 8;                  /* ends with its page */
    if (!COPIED(1) || !SAME(0, PAGE)) return "a range that ends with its page";
    FRESH(); draw.min_index = IN_PAGE - 8; draw.num_vertices = 8; decl.el[0].offset = 28; decl.el[0].type = 3;
    if (!COPIED(2) || !SAME(0, 2 * PAGE)) return "an element past the last record";
    FRESH(); draw.min_index = IN_PAGE - 1; draw.num_vertices = 2;
    if (!COPIED(2) || !SAME(0, 2 * PAGE)) return "a range over a page boundary";
    FRESH(); draw.min_index = 60000; draw.base_vertex = -60000 + 2 * IN_PAGE; draw.num_vertices = 1;
    if (!COPIED(1) || !SAME(2 * PAGE, PAGE)) return "a negative base vertex";
    FRESH(); draw.min_index = 3; draw.base_vertex = -5; draw.num_vertices = 4; d.st.stream_offset[0] = PAGE + 64;
    if (!COPIED(1) || !SAME(PAGE, PAGE)) return "a negative first vertex behind a stream offset";
    FRESH(); draw.min_index = 3; draw.base_vertex = -5; draw.num_vertices = 4;
    if (!COPIED(pages) || !SAME(0, SIZE)) return "a first vertex before the buffer";
    FRESH(); draw.min_index = SIZE / 32 + 1; draw.num_vertices = 4;
    if (!COPIED(pages) || !SAME(0, SIZE)) return "a first vertex behind the buffer";
    FRESH(); draw.min_index = SIZE / 32 - 1; draw.num_vertices = 4;
    if (!COPIED((SIZE - 1) / PAGE - LAST / PAGE + 1) || !SAME(LAST, SIZE - LAST)) return "a range over the buffer's end";
    FRESH(); decl.count = 2; decl.el[1].stream = 1; decl.el[1].type = 2; d.st.stream_offset[1] = 10 * PAGE; draw.num_vertices = 1;
    if (!COPIED(2) || !SAME(0, PAGE) || !SAME(10 * PAGE, PAGE)) return "one buffer on two streams";
    FRESH(); draw.num_vertices = 0; if (!COPIED(pages)) return "no vertices";
    FRESH(); d.st.stream_stride[0] = 0; draw.num_vertices = 1; if (!COPIED(pages)) return "no stride";
    d.st.stream_stride[0] = 32;
    FRESH(); decl.el[0].type = 17; draw.num_vertices = 1; if (!COPIED(pages)) return "an unknown element type";
    FRESH(); draw.indexed = draw.range_valid = 0; draw.start = 4 * IN_PAGE; draw.count = 3;
    if (!COPIED(1) || !SAME(4 * PAGE, PAGE)) return "a draw without indices";
    FRESH(); b->discard_pending = 1; draw.num_vertices = 1;
    if (!COPIED(1) || b->discard_pending || !SAME(0, PAGE)) return "DISCARD";
    draw.min_index = 2 * IN_PAGE; if (!COPIED(2) || !SAME(2 * PAGE, PAGE)) return "the next draw after a DISCARD";
    pool_free(&pools[0]);
    return NULL;
}
/* A battle's interface: batches of 512 vertices rounded to 610, a few quads each. */
static uint64_t interface_bytes(int ranges)
{
    h5r_device d; h5r_decl decl = {1, {{0, 0, 2}}}; memset(&d, 0, sizeof d);
    state = 99; memset(&G, 0, sizeof G); G.frame = 1; h5r_gles_pool_ranges = ranges; d.be = &h5r_gles_backend; d.st.decl = &decl;
    pool_start(&pools[0], &d);
    h5r_draw draw; h5r_buffer ib; memset(&ib, 0, sizeof ib); ib.usage = D3DUSAGE_DYNAMIC; ib.format = 101; ib.size = sizeof index16; ib.shadow = (uint8_t *)index16;
    d.st.streams[0] = &pools[0].b; d.st.stream_stride[0] = 32; d.st.indices = &ib;
    for (uint32_t i = 0; i < 48; ++i) {
        uint32_t quads = 1 + rnd(19);
        memset(&draw, 0, sizeof draw); draw.indexed = 1; draw.count = 6 * quads; draw.base_vertex = (int32_t)(i * 610);
        for (uint32_t k = 0; k < draw.count; ++k) index16[k] = (uint16_t)(k / 6 * 4 + k % 6 % 4);
        h5r_buffer_mark(&pools[0].b, i * 610 * 32, (i + 1) * 610 * 32);
        assert(stream_pool_indices(&d, &draw)); flush_streams(&d, &draw);
    }
    pool_free(&pools[0]);
    return d.upload_pool;
}
static uint32_t h5r_gles_place_indices(const void *src, uint32_t isize, uint32_t count, uint32_t *lo, uint32_t *hi)
{
    static uint8_t ring[1u << 20];
    if (++placed % 5 == 0) return UINT32_MAX;
    assert(count * isize + 8u <= sizeof ring);
    memset(ring + count * isize, 0xA5, 8);
    index_copy(ring, (const uint8_t *)src, isize, count, lo, hi);
    assert(!memcmp(ring, src, count * isize) && ring[count * isize] == 0xA5);
    return 0;
}
int main(void)
{
    uint64_t total[4] = {0}, checked = 0, drawn = 0, known = 0;
    for (uint64_t seed = 1; seed <= 6; ++seed) for (int with_plain = 0; with_plain < 2; ++with_plain) {
        uint64_t s = seed * 0x9E3779B97F4A7C15ull;
        result old = play(&h5r_gles_backend, 0, s, 9000, with_plain), now = play(&h5r_gles_backend, 1, s, 9000, with_plain),
               other = play(&h5r_vulkan_backend, 1, s, 9000, with_plain);
        if (old.wrong || now.wrong || other.wrong) { printf("FAIL wrong fetches: whole %llu, ranges %llu, other renderer %llu of %llu\n", old.wrong, now.wrong, other.wrong, now.fetches); return 1; }
        if (now.bytes > old.bytes) { printf("FAIL ranges copy more\n"); return 1; }
        if (now.whole > now.plain) { printf("FAIL %llu whole-buffer copies for %llu plain locks\n", now.whole, now.plain); return 1; }
        if (old.fetches != now.fetches || old.draws != now.draws) { printf("FAIL the runs differ\n"); return 1; }
        /* the other renderer's draws keep copying everything written */
        if (now.hash == old.hash || other.writes <= 0) { printf("FAIL ranges not used\n"); return 1; }
        total[with_plain ? 2 : 0] += old.bytes; total[with_plain ? 3 : 1] += now.bytes; checked += now.fetches; drawn += now.draws; known += now.ranged;
        if (other.hash != old.hash) { printf("FAIL the other renderer's uploads changed\n"); return 1; }
    }
    assert(placed > 10000);
    const char *edge = edges();
    if (edge) { printf("FAIL edge: %s\n", edge); return 1; }
    uint64_t a = interface_bytes(0), b = interface_bytes(1);
    if (b * 3 > a) { printf("FAIL interface %llu -> %llu bytes\n", a, b); return 1; }
    printf("PASS pool upload: %llu draws (%llu with a known range), %llu late fetches right; MiB %llu -> %llu, with plain locks %llu -> %llu; "
           "48 interface batches %llu -> %llu KiB; %llu DISCARDs, %llu frames\n", drawn, known, checked, total[0] >> 20, total[1] >> 20,
           total[2] >> 20, total[3] >> 20, a >> 10, b >> 10, discards, frames);
    return 0;
}
'''

OBJECTS = ('static uint32_t buffer_page_words(', 'static uint64_t buffer_page_mask(', 'static void buffer_dirty_pages(',
           'static uint32_t buffer_next_page(', 'static uint32_t buffer_consume_run(', 'static void buffer_flush_all(',
           'void h5r_buffer_flush(', 'static void buffer_pages_start(', 'void h5r_buffer_mark(')
DRAW = ('static void index_bounds(', 'static int stream_pool_indices(', 'static int stream_range(', 'static void flush_streams(')


def tree(change=None, page=4096):
    objects = (ROOT / 'android/render/h5r_objects.c').read_text(encoding='utf8')
    draw = (ROOT / 'android/render/h5r_draw.c').read_text(encoding='utf8')
    gles = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
    text = BUILTINS + '#define BUFFER_PAGE_SIZE %du\n' % page
    text += '\n'.join(function(objects, s) for s in OBJECTS)
    text += '\n'.join(function(gles, s) for s in ('static int buf_free_version(', 'static void gl_buffer_write('))
    text += '\n'.join(function(draw, s) for s in DRAW)
    text += '\n' + function(gles, 'static void index_copy(').replace(' restrict ', ' ')
    if change:
        assert text.count(change[0]) == 1, change
        text = text.replace(*change)
    return text


class PoolUploadTest(unittest.TestCase):
    def play(self, name, change=None):
        for page in (4096, 256):                      # H5R_PAGE_COARSE, H5R_PAGE_FINE
            with self.subTest(page=page):
                compile_probe('gles_pool_upload%s%s' % (name, '' if page == 4096 else '_fine'), HARNESS, {'tree.h': tree(change, page)},
                              extra_flags=('/O2',))

    def rejected(self, name, change, message):
        for page in (4096, 256):
            with self.subTest(page=page):
                with self.assertRaises(AssertionError) as caught:
                    compile_probe('gles_pool_upload_%s_%d' % (name, page), HARNESS, {'tree.h': tree(change, page)}, extra_flags=('/O2',))
                # finer pages hide less: the random draws may find first what only the edge cases show otherwise
                self.assertRegex(str(caught.exception), message if page == 4096 else message + '|FAIL wrong fetches')

    def test_late_gpu_reads_every_vertex(self):
        self.play('')

    def test_reject_element_past_the_stride(self):
        self.rejected('reach', ('if (end > reach) reach = end;', '(void)end;'), 'FAIL edge: an element past the last record')

    def test_reject_last_vertex_missed(self):
        self.rejected('last', ('(count - 1u) * stride + reach', '(count - 1u) * stride'), 'FAIL wrong fetches')

    def test_reject_base_vertex_ignored(self):
        self.rejected('base', ('(int64_t)draw->min_index + draw->base_vertex : (int64_t)draw->start;',
                               '(int64_t)draw->min_index : (int64_t)draw->start;'), 'FAIL wrong fetches')

    def test_reject_stream_offset_ignored(self):
        self.rejected('offset', ('(int64_t)d->st.stream_offset[stream] + first * stride;', 'first * (int64_t)stride;'),
                      'FAIL wrong fetches')

    def test_reject_copy_less_when_outside(self):
        self.rejected('outside', ('if (lo < 0 || lo >= (int64_t)size) return 0;', 'if (lo < 0) lo = 0;'),
                      'FAIL edge: a first vertex before the buffer')

    def test_reject_game_range_trusted(self):
        self.rejected('trust', ('(draw->indexed && !draw->range_valid) || ', ''), 'FAIL wrong fetches')

    def test_reject_unread_pages_forgotten(self):
        self.rejected('forget', ('h5r_buffer_flush(b, from, to);',
                                 '{ h5r_buffer_flush(b, from, to); b->dirty_lo = 0xFFFFFFFFu; b->dirty_hi = 0; }'), 'FAIL wrong fetches')

    def test_reject_plain_lock_left_pending(self):
        self.rejected('plain', (' && !b->overwrite_pending &&', ' &&'), 'whole-buffer copies')

    def test_reject_ranges_on_the_other_renderer(self):
        self.rejected('other', ('d->be == &h5r_gles_backend && !b->overwrite_pending', '!b->overwrite_pending'),
                      "the other renderer's uploads changed")

    def test_marker_and_log_line(self):
        gles = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        init = function(gles, 'static int gl_init(')
        set_at = init.index('h5r_gles_pool_ranges = G.buffer_storage && !pool_upload_original;')
        self.assertIn('int pool_upload_original = gles_pool_marker("gles-pool-upload-original");', init[:set_at])
        self.assertLess(init.index('G.buffer_storage = has_ext('), set_at)
        self.assertIn('LOGGL("pool upload original=%d: %s"', init[set_at:])
        self.assertEqual(len(re.findall(r'\bh5r_gles_pool_ranges\s*=[^=]', gles)), 1)
        page_at = init.index('h5r_buffer_page = h5r_gles_pool_ranges && page_fine ? H5R_PAGE_FINE : H5R_PAGE_COARSE;')
        self.assertLess(set_at, page_at)
        # fine pages by a marker until debug.homm5.h5r_pool=2 has seen no mismatch with them on a device; then by default
        self.assertRegex(init[:page_at], r'int page_fine = (gles_pool_marker\("gles-pool-page-fine"\)|!gles_pool_marker\("gles-pool-page-original"\));')
        self.assertIn('LOGGL("pool page fine=%d: %u bytes"', init[page_at:])
        self.assertIn('h5r_buffer_page = H5R_PAGE_COARSE;', function(gles, 'static void gl_shutdown('))
        self.assertIn('LOGGL("index copy original=%d: %s"', init)
        self.assertIn('LOGGL("submit clock original=%d: read after %s"', init)

    def test_the_page_size_stays_with_its_buffer(self):
        objects = (ROOT / 'android/render/h5r_objects.c').read_text(encoding='utf8')
        self.assertIn('#define BUFFER_PAGE_SIZE (b->page_size)', objects)
        self.assertEqual(re.findall(r'page_size\s*=[^=]', objects), ['page_size = '])
        self.assertIn('b->page_size = h5r_buffer_page;', function(objects, 'uint32_t h5r_buffer_create('))


if __name__ == '__main__':
    unittest.main()
