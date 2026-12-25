"""Kept lists of gathered draws (h5r_gather.h) and their copies on the GPU (h5r_gles.c kept_place), run from the production
sources: whatever a draw reads, at once or when the GPU gets to it, equals the vertices the guest's indices name."""
import re
import sys
import unittest
from test_static_tls import ROOT, compile_probe
sys.path.insert(0, str(ROOT / "tools"))
from android_tools import TOOLCHAIN

DRAW = (ROOT / "android/render/h5r_draw.c").read_text(encoding="utf-8")
GLES = (ROOT / "android/render/h5r_gles.c").read_text(encoding="utf-8")
GATHER = (ROOT / "android/render/h5r_gather.h").read_text(encoding="utf-8")


def cut(text, first, last):
    start = text.index(first)
    return text[start:text.index(last, start)]


def parts():
    ring = cut(GLES, "enum { RING_CHUNKS", "typedef struct gl_raster")
    return {
        "h5r_gather.h": GATHER,
        "gather_types.h": ring,
        "gather_limits.h": "\n".join(re.findall(r"^(?:enum \{ STREAM_.*|#define STREAM_.*)$", DRAW, re.M)) + "\n",
        "gather_draw.h": cut(DRAW, "static uint8_t *stream_indices;", "static void stream_reject")
        + cut(DRAW, "/* Renumbers the draw's indices", "\n}\n") + "\n}\n"
        + cut(DRAW, "/* The kept list this one is a shifted copy of", "/* debug.homm5.h5r_pool = 2: the kept list"),
        "gather_kept.h": cut(GLES, "static uint32_t kept_serials;", "/* Every input location of the vertex half"),
    }


HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned int GLuint, GLenum; typedef void *GLsync;
#define GL_ARRAY_BUFFER 1
#define H5R_STREAM_CHUNK (2u << 20)
#define H5R_LOG(...) ((void)0)
#define LOGGL(...) ((void)0)
#include "h5r_gather.h"
#include "gather_types.h"
#include "gather_limits.h"
typedef struct { uint32_t size, serial, stamp, *page_stamps; uint8_t *shadow; int span_tracked; } h5r_buffer;
#define GPTR(p) (p)
typedef struct {
    uint32_t count, start; int32_t base_vertex; uint32_t min_index, num_vertices; int range_valid, geometry_class, up_index32;
    const uint8_t *up_vertices, *up_indices; const uint32_t *up_vertex_order;
    uint32_t up_vertex_bytes, up_stride, up_index_bytes, pool_index_span; h5r_gather *gathered; h5r_shape *shape;
} h5r_draw;
typedef struct {
    struct { void *streams[1]; } st; uint32_t frame, gather_placed_draws, gather_twice_draws; int pool_mismatch;
    uint64_t upload_bytes, upload_stream, upload_sparse_vertices, upload_sparse_indices;
} h5r_device;
static int h5r_pool_mode;
typedef int void_native_mode_cache;
#define VOID_NATIVE_MODE_CACHE_INIT 0
static int first_use;                                 /* the marker gather-order-original */
static int void_native_mode_get(int *c, const char *name, const char *line) { (void)c; (void)line; return !strcmp(name, "gather-order-original") && first_use; }
static struct { gl_ring stream; gl_kept kept; uint64_t frame, completed; int twice, base_vertex; } G;
static uint8_t *arena;
static int ring_create(gl_ring *r, GLenum target, uint32_t chunk_size, uint32_t chunks, uint32_t align)
{
    memset(r, 0, sizeof *r); r->target = target; r->chunk_size = chunk_size; r->chunks = chunks; r->size = chunk_size * chunks;
    r->align = align; r->name = 9; r->ptr = arena = (uint8_t *)calloc(1, r->size); return arena != NULL;
}
#include "gather_draw.h"
static int h5q_active;
/* the stream ring: eight chunks, a new turn at every change; what it holds is overwritten when it comes round */
static uint32_t ring_turns = 1;
static uint32_t ring_put_ordered(gl_ring *r, const void *data, uint32_t size, const uint32_t *order, uint32_t stride, uint32_t unit)
{
    uint32_t at = unit ? (r->used + unit - 1u) / unit * unit : (r->used + 15u) & ~15u;
    if (at + size > (r->chunk + 1u) * r->chunk_size) {
        r->chunk = (r->chunk + 1u) % r->chunks; r->used = r->chunk * r->chunk_size; r->turn[r->chunk] = ++ring_turns;
        memset(r->ptr + r->used, 0xEE, r->chunk_size); at = unit ? (r->used + unit - 1u) / unit * unit : r->used;
    }
    assert(at + size <= (r->chunk + 1u) * r->chunk_size); r->used = at + size;
    h5r_gather_copy(r->ptr + at, (const uint8_t *)data, order, size / stride, stride);
    return at;
}
#include "gather_kept.h"

static uint32_t state = 88172645u;
static uint32_t rnd(void) { state ^= state << 13; state ^= state >> 17; state ^= state << 5; return state; }

/* What the GPU reads LAG frames later: the draw's own bytes must still be there. */
enum { LAG = 3, LISTS = 260, FRAMES = 300, WAIT = 4096, CHUNK = 512 << 10 /* a frame can go round the ring */ };
typedef struct { uint64_t frame; uint32_t vertex, bytes, index, index_bytes; uint8_t *want, *want_index; } later;
static later pending[WAIT]; static unsigned pend_n;
static void gpu(uint64_t done)
{
    unsigned left = 0;
    for (unsigned i = 0; i < pend_n; ++i) {
        later *p = &pending[i];
        if (p->frame > done) { pending[left++] = *p; continue; }
        if (memcmp(arena + p->vertex, p->want, p->bytes) || memcmp(arena + p->index, p->want_index, p->index_bytes)) { puts("LATE"); exit(3); }
        free(p->want); free(p->want_index);
    }
    pend_n = left; G.completed = done;
}

typedef struct { uint32_t count, isize, stride, offset, at, shift; int32_t base; } list;
static void move(uint8_t *to, list *l, uint32_t shift)  /* the same mesh at other vertices */
{
    for (uint32_t i = 0; i < l->count; ++i)
        if (l->isize == 2) ((uint16_t *)to)[i] = (uint16_t)(((uint16_t *)to)[i] + shift - l->shift); else ((uint32_t *)to)[i] += shift - l->shift;
    l->shift = shift;
}
static void fill(uint8_t *to, list *l, uint32_t vertices)
{
    l->shift = 0;
    /* clusters far apart, as the pool's draws are */
    uint32_t span = vertices - 64u > 60000u ? 60000u : vertices - 64u;
    uint32_t tight = l->count * (1u + l->count % 7u);
    if (l->count % 3u == 0 && tight < span) span = tight; /* a mesh of its own rather than parts of a large buffer */
    for (uint32_t i = 0; i < l->count; ++i) {
        uint32_t v = (l->count < 40u ? rnd() : i / 24u * 7919u + rnd() % 24u) % span;
        if (l->isize == 2) ((uint16_t *)to)[i] = (uint16_t)v; else ((uint32_t *)to)[i] = v;
    }
}

int main(void)
{
    static h5r_gather_cache cache; h5r_gather_cache *c = &cache;
    static h5r_device dev; h5r_device *d = &dev;
    h5r_buffer vb[2]; memset(vb, 0, sizeof vb);
    uint32_t serial = 0;
    for (int b = 0; b < 2; ++b) {
        vb[b].size = 3u << 20; vb[b].serial = ++serial; vb[b].span_tracked = 1;
        vb[b].shadow = (uint8_t *)malloc(vb[b].size); vb[b].page_stamps = (uint32_t *)calloc(vb[b].size / H5R_STAMP_PAGE, 4);
        for (uint32_t i = 0; i < vb[b].size; ++i) vb[b].shadow[i] = (uint8_t)rnd();
    }
    static list l[LISTS]; uint8_t *raw = (uint8_t *)malloc(4u << 20); uint32_t used = 0;
    static const uint32_t strides[] = {12, 16, 20, 24, 28, 32, 36, 40, 44, 48, 52, 56, 60, 64, 72};
    for (int i = 0; i < LISTS; ++i) {
        l[i].count = i % 4 ? 24u + rnd() % 1500u : 24u; l[i].isize = rnd() % 4u ? 2u : 4u; l[i].stride = strides[rnd() % 15u];
        l[i].offset = rnd() % 5u * 16u; l[i].base = (int32_t)(rnd() % 50u); l[i].at = used; used += 1524u * 4u;
        assert(used < 4u << 20);
        fill(raw + l[i].at, &l[i], (vb[0].size - l[i].offset) / l[i].stride - 90u);
    }
    G.kept.enabled = 1; G.kept.evict = -1; G.frame = 1; h5r_pool_mode = MODE;
    G.twice = 1; G.stream.turn[0] = 1; G.stream.chunk_size = CHUNK; G.stream.chunks = 8; G.stream.ptr = (uint8_t *)malloc(8u * G.stream.chunk_size);
    unsigned long long draws = 0, from_lists = 0, placed = 0, ranked = 0, anew = 0, shaped = 0, shaped_gpu = 0, twice = 0;
    for (d->frame = 1; d->frame <= FRAMES; ++d->frame, ++G.frame) {
        gpu(G.frame > LAG ? G.frame - LAG : 0);
        int moving = d->frame / 40u % 3u == 2u;       /* the camera moves: new lists every frame */
        if (moving) for (int i = 0; i < LISTS; i += 2) fill(raw + l[i].at, &l[i], (vb[0].size - l[i].offset) / l[i].stride - 90u);
        else if (rnd() % 8u == 0) {                   /* one index of one list changes, outside the samples of the key */
            list *x = &l[rnd() % LISTS]; uint32_t at = 5u + rnd() % (x->count - 12u);
            if (x->isize == 2) ((uint16_t *)(raw + x->at))[at] ^= 1u; else ((uint32_t *)(raw + x->at))[at] ^= 1u;
        }
        for (int i = 2; i < LISTS; i += 5) {          /* animated meshes, the second half as further copies of the first */
            if (i >= LISTS / 2 && rnd() % 4u) {
                const list *from = &l[i - LISTS / 2]; uint32_t at = l[i].at;
                l[i] = *from; l[i].at = at; memcpy(raw + at, raw + from->at, from->count * from->isize);
            }
            if (rnd() % 8u) move(raw + l[i].at, &l[i], rnd() % 40u);
            if (rnd() % 8u == 0) {                    /* one of the last indices changes, again outside the samples */
                list *x = &l[i]; uint32_t at = x->count - 6u - rnd() % 12u;
                if (x->isize == 2) ((uint16_t *)(raw + x->at))[at] ^= 1u; else ((uint32_t *)(raw + x->at))[at] ^= 1u;
            }
        }
        if (d->frame == 150u) {                       /* the context is lost with its buffer; the lists stay */
            gpu(G.frame); free(arena); memset(&G.kept, 0, sizeof G.kept); G.kept.enabled = 1; G.kept.evict = -1;
        }
        if (d->frame == 170u) {                       /* a buffer is made again: new content, new serial, old numbers */
            for (uint32_t i = 0; i < vb[1].size; ++i) vb[1].shadow[i] = (uint8_t)rnd();
            memset(vb[1].page_stamps, 0, vb[1].size / H5R_STAMP_PAGE * 4u); vb[1].stamp = 0; vb[1].serial = ++serial;
        }
        G.base_vertex = d->frame & 1; h5q_active = d->frame % 5u != 0;
        for (int pass = 0, i = 0; pass < 2; i = i + 1 < LISTS ? i + 1 : (++pass, 0)) {   /* the shadow's pass, then the picture's */
            if (pass && i % 3) continue;
            h5r_buffer *b = &vb[i % 2]; const list *x = &l[i];
            int large = rnd() % 60u == 0;             /* the game writes some vertices between two draws ... */
            for (int w = large ? 1 : d->frame > 200u && rnd() % 20u == 0 ? 3 : 0; w > 0; --w) { /* ... or a few bytes where a page begins */
                uint32_t at = large ? rnd() % (b->size - 9000u) : rnd() % (b->size / H5R_STAMP_PAGE) * H5R_STAMP_PAGE;
                uint32_t n = 1u + rnd() % (large ? 9000u : 8u), stamp = ++b->stamp;
                for (uint32_t k = 0; k < n; ++k) b->shadow[at + k] = (uint8_t)rnd();
                for (uint32_t p = at / H5R_STAMP_PAGE; p <= (at + n - 1u) / H5R_STAMP_PAGE; ++p) b->page_stamps[p] = stamp;
            }
            if (rnd() % 16u == 0) continue;           /* not drawn this time */
            const uint8_t *src = raw + x->at; h5r_draw draw; memset(&draw, 0, sizeof draw);
            draw.count = x->count; draw.base_vertex = x->base; d->st.streams[0] = b;
            uint32_t key = h5r_gather_key(src, x->count * x->isize, x->isize, x->base, x->stride, x->offset, b->serial);
            h5r_gather *e = h5r_gather_find(c, key, src, x->count, x->isize, x->base, x->stride, x->offset, b->serial, d->frame);
            if (e) { gather_apply(&draw, b, e, 1); ++from_lists; }
            else {
                uint32_t lo = UINT32_MAX, hi = 0, unique, shape_key, low = 0; int index32; const uint8_t *out; const uint32_t *order;
                h5r_shape *shape = gather_shape(d, c, src, x->count, x->isize, &shape_key, &low);
                for (uint32_t k = 0; k < x->count; ++k) { uint32_t v = x->isize == 2 ? ((const uint16_t *)src)[k] : ((const uint32_t *)src)[k];
                    if (v < lo) lo = v;
                    if (v > hi) hi = v; }
                if (shape) {
                    if (low != lo || hi - lo + 1u != shape->span) { puts("WRONG range"); return 2; }
                    unique = shape->unique; index32 = shape->index32; out = shape->out; order = shape->order; draw.shape = shape; ++shaped;
                } else {
                    stream_indices = (uint8_t *)grow(stream_indices, &stream_index_cap, x->count * 4u);
                    int made = stream_sparse(src, x->isize, x->count, lo, hi - lo + 1u, &unique, &index32); assert(made);
                    int rising = 1;
                    for (uint32_t k = 1; k < unique; ++k) rising &= stream_order[k] > stream_order[k - 1u];
                    assert(first_use || x->count < 128u || hi - lo >= 8u * x->count || rising);
                    ranked += rising && unique > 24u; ++anew; out = stream_indices; order = stream_order;
                    gather_shape_keep(d, c, shape_key, src, x->count, x->isize, lo, hi - lo + 1u, unique, index32);
                }
                gather_keep(d, c, key, b, src, &draw, x->isize, x->base, x->stride, x->offset, lo, hi - lo + 1u, unique, index32, out, order);
                draw.up_vertices = b->shadow + x->offset + (size_t)(x->base + (int32_t)lo) * x->stride; draw.up_vertex_order = order;
                draw.up_vertex_bytes = unique * x->stride; draw.up_stride = x->stride; draw.up_indices = out;
                draw.up_index32 = index32; draw.up_index_bytes = x->count * (index32 ? 4u : 2u);
            }
            /* what the ring would get, or what lies on the GPU */
            uint8_t *vertices = (uint8_t *)malloc(draw.up_vertex_bytes + 1u), *indices; uint32_t vertex = 0, index = 0;
            vertices[draw.up_vertex_bytes] = 0xA5;
            uint32_t before = d->gather_twice_draws, up = ring_vertices(d, &draw);
            twice += d->gather_twice_draws != before;
            if (G.base_vertex) assert(up % x->stride == 0);
            if (up / G.stream.chunk_size != (up + draw.up_vertex_bytes - 1u) / G.stream.chunk_size || (!h5q_active && up / G.stream.chunk_size != G.stream.chunk) ||
                up / G.stream.chunk_size == (G.stream.chunk + 1u) % 8u) { puts("WRONG chunk"); return 2; }
            memcpy(vertices, G.stream.ptr + up, draw.up_vertex_bytes);
            assert(vertices[draw.up_vertex_bytes] == 0xA5);
            int on_gpu = draw.gathered && kept_place(d, &draw, &vertex, &index);
            if (on_gpu) {
                ++placed; assert(vertex % x->stride == 0 && index % 4u == 0 && vertex / KEPT_CHUNK == (index + draw.up_index_bytes - 1u) / KEPT_CHUNK);
                memcpy(vertices, arena + vertex, draw.up_vertex_bytes);
                assert(pend_n < WAIT); later *p = &pending[pend_n++];
                p->frame = G.frame; p->vertex = vertex; p->bytes = draw.up_vertex_bytes; p->index = index; p->index_bytes = draw.up_index_bytes;
                p->want = (uint8_t *)malloc(p->bytes); memcpy(p->want, vertices, p->bytes);
                p->want_index = (uint8_t *)malloc(p->index_bytes); memcpy(p->want_index, arena + index, p->index_bytes);
            }
            int list_on_gpu = !on_gpu && draw.shape && shape_place(d, &draw, &index);
            if (list_on_gpu) {
                ++shaped_gpu; assert(index % 4u == 0 && index / KEPT_CHUNK == (index + draw.up_index_bytes - 1u) / KEPT_CHUNK);
                assert(pend_n < WAIT); later *p = &pending[pend_n++]; memset(p, 0, sizeof *p);
                p->frame = G.frame; p->index = index; p->index_bytes = draw.up_index_bytes; p->want = (uint8_t *)malloc(1);
                p->want_index = (uint8_t *)malloc(p->index_bytes); memcpy(p->want_index, arena + index, p->index_bytes);
            }
            indices = on_gpu || list_on_gpu ? arena + index : (uint8_t *)(uintptr_t)draw.up_indices;
            for (uint32_t k = 0; k < x->count; ++k) {
                uint32_t v = x->isize == 2 ? ((const uint16_t *)src)[k] : ((const uint32_t *)src)[k];
                uint32_t n = draw.up_index32 ? ((uint32_t *)indices)[k] : ((uint16_t *)indices)[k];
                if ((n + 1u) * x->stride > draw.up_vertex_bytes || memcmp(vertices + (size_t)n * x->stride,
                    b->shadow + x->offset + (size_t)((int64_t)x->base + v) * x->stride, x->stride)) {
                    printf("WRONG frame %u list %d index %u kept %d gpu %d\n", d->frame, i, k, e != NULL, on_gpu); return 2;
                }
            }
            free(vertices); ++draws;
        }
        if (d->frame == 200u) h5r_gather_clear(c);
        first_use = d->frame > 230u && d->frame < 260u;
        assert(c->bytes <= H5R_GATHER_BYTES && c->shape_bytes <= H5R_SHAPE_BYTES);
    }
    gpu(G.frame);
    if (d->pool_mismatch) { puts("MISMATCH"); return 4; }
    for (uint32_t f = 0; f < H5R_GATHER_IDLE + 80u; ++f) h5r_gather_sweep(c, d->frame + f);
    assert(!c->entries && !c->bytes && !c->shapes && !c->shape_bytes);
    printf("%llu draws, %llu from kept lists, %llu read on the GPU, %llu shifted lists, %llu of them on the GPU, %llu renumbered, %llu in the order of the buffer, %llu with the vertices of an earlier pass\n",
        draws, from_lists, placed, shaped, shaped_gpu, anew, ranked, twice);
    return from_lists * 3u > draws && placed * 5u > draws && ranked * 10u > anew && shaped * 20u > draws && shaped_gpu * 2u > shaped && twice * 25u > draws ? 0 : 5;
}
'''


class GatherCacheTest(unittest.TestCase):
    def probe(self, name, change=None, mode=0):
        headers = parts()
        if change:
            file, old, new = change
            self.assertEqual(headers[file].count(old), 1, old)
            headers[file] = headers[file].replace(old, new)
        compile_probe("h5r_gather_" + name, HARNESS.replace("MODE;", f"{mode};"), headers, compiler_override=TOOLCHAIN / "bin/clang-cl.exe",
                      extra_flags=("/O2", "/clang:-Wno-unused-function", "/clang:-Wno-unused-parameter", "/clang:-Wno-sign-compare",
                                   "/clang:-Wno-unused-variable", "/clang:-Wno-unused-but-set-variable", "/clang:-Wno-missing-field-initializers"))

    def rejected(self, name, change):
        with self.assertRaises(AssertionError) as caught:
            self.probe(name, change)
        self.assertRegex(str(caught.exception), "WRONG|LATE")

    def test_draws_read_the_guests_vertices(self):
        self.probe("actual")

    def test_check_mode_agrees(self):
        self.probe("check", mode=2)

    def test_reject_written_vertices_ignored(self):
        self.rejected("no_stamps", ("gather_kept.h", "e->copy_stamp == stamp", "1"))

    def test_reject_indices_not_compared(self):
        self.rejected("no_compare", ("h5r_gather.h", " || memcmp(e->raw, raw, (size_t)count * isize)", ""))

    def test_reject_chunk_emptied_under_the_gpu(self):
        self.rejected("no_wait", ("gather_kept.h", "if (k->serial[next] && k->used[next] > G.completed) return UINT32_MAX;", ""))

    def test_reject_copy_of_an_emptied_chunk(self):
        self.rejected("no_serial", ("gather_kept.h", "e->copy_serial == k->serial[e->copy_chunk] && e->copy_stamp", "e->copy_stamp"))

    def test_reject_last_page_of_a_vertex_forgotten(self):
        self.rejected("one_page", ("h5r_gather.h", "bits[b / 64u] |= UINT64_C(1) << (b % 64u);", ""))

    def test_reject_renumbering_that_forgets_the_last_vertices(self):
        self.rejected("rank_tail", ("h5r_gather.h", "for (uint32_t at = 0; at < span; at += 8u) {", "for (uint32_t at = 0; at + 8u < span; at += 8u) {"))

    def test_reject_wrong_rank_in_a_run(self):
        self.rejected("rank_run", ("h5r_gather.h", "ranks[at + k] = (uint16_t)(n + k);", "ranks[at + k] = (uint16_t)n;"))

    def test_reject_shifted_list_not_compared(self):
        self.rejected("shape_compare", ("h5r_gather.h", "if (off) return 0;", ""))

    def test_reject_end_of_a_shifted_list_not_compared(self):
        self.rejected("shape_tail", ("h5r_gather.h", "for (; i < count; ++i) if ((type)(raw[i] - first) != steps[i]) return 0;", ""))

    def test_reject_wrong_place_of_a_shifted_list(self):
        self.rejected("shape_lead", ("h5r_gather.h", "*lo = first - e->lead;", "*lo = first;"))

    def test_reject_list_of_an_emptied_chunk(self):
        self.rejected("shape_serial", ("gather_kept.h", "if (!(e->copy_serial && e->copy_serial == k->serial[e->copy_chunk] && (int)e->copy_chunk != k->evict)) {",
                                       "if (!e->copy_serial) {"))

    def test_reject_earlier_pass_with_written_vertices(self):
        self.rejected("twice_stamp", ("gather_kept.h", "c->stamp == stamp && c->first", "c->first"))

    def test_reject_earlier_pass_in_a_chunk_left(self):
        self.rejected("twice_turn", ("gather_kept.h", "c->turn && c->turn == r->turn[c->chunk] && ", "c->turn && "))

    def test_reject_earlier_pass_in_the_next_chunk(self):
        self.rejected("twice_next", ("gather_kept.h", "c->chunk != (r->chunk + 1u) % r->chunks", "1"))

    def test_reject_earlier_pass_behind_a_fence(self):
        self.rejected("twice_fence", ("gather_kept.h", "(h5q_active ? c->chunk != (r->chunk + 1u) % r->chunks : c->chunk == r->chunk)", "(c->chunk != (r->chunk + 1u) % r->chunks)"))

    def test_reject_earlier_pass_of_another_place(self):
        self.rejected("twice_first", ("gather_kept.h", "c->first == first", "1"))

    def test_markers(self):
        self.assertIn('gles_pool_marker("gather-twice-original")', GLES)
        self.assertIn('"gather-shape-original"', DRAW)
        self.assertIn('"gather-order-original"', DRAW)
        self.assertIn('"gather-cache-original"', DRAW)
        self.assertIn('gles_pool_marker("gather-place-original")', GLES)
        self.assertIn('gles_pool_marker("gles-base-vertex-original")', GLES)


if __name__ == "__main__":
    unittest.main()
