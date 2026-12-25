/* The gathered draws of the user-geometry pool, kept from frame to frame.
 *
 * A gathered draw (h5r_draw.c stream_dynamic) renumbers its indices by first use and copies only the vertices
 * they name. In a battle the camera stands still for seconds: the engine writes the same index lists every
 * frame, and the same work was done again for each of them (a sixth of the game thread's instructions on a
 * Cortex-A76 phone, 2026-12-23). An entry keeps the source indices, the renumbered ones, the vertex order and
 * the 4 KiB pages the vertices lie on.
 *
 * An entry is used only when every source index is the same (memcmp, not a hash); its vertices are read from the
 * guest at every draw unless the backend holds a copy and no page of them was marked as written since
 * (h5r_buffer.page_stamps, set wherever the buffer's pages become dirty).
 *
 * A list is kept when it is drawn the second time within three frames, so a moving camera pays a look at 32
 * bytes per draw. Entries not drawn for H5R_GATHER_IDLE frames are freed. One thread (the guest's Direct3D
 * thread); no GL, no clocks and no logging here. */
#ifndef H5R_GATHER_H
#define H5R_GATHER_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum {
    H5R_GATHER_SETS = 512, H5R_GATHER_WAYS = 4, H5R_GATHER_IDLE = 180, H5R_GATHER_BYTES = 16 << 20,
    H5R_GATHER_SEEN = 2048, H5R_GATHER_LEAST = 32,   /* source bytes below which a list is not kept */
    H5R_SHAPE_SETS = 128, H5R_SHAPE_LEAST = 64 /* indices */, H5R_SHAPE_BYTES = 8 << 20,
    H5R_STAMP_PAGE = 4096
};

/* The gathered vertices of a list in the backend's stream ring: the next pass of the same frame draws them again.
 * Good while the ring has not come round to their chunk (turn), nobody wrote a page under them (stamp), and the
 * vertices are the same ones. */
typedef struct h5r_ring_copy {
    uint32_t turn, chunk, frame, at, stamp, buffer, stride;    /* turn 0: none */
    uint64_t first;
} h5r_ring_copy;

typedef struct h5r_gather {
    uint32_t key, buffer;                 /* buffer: h5r_buffer.serial, 0 = empty entry */
    uint32_t count, isize, stride, offset;
    int32_t base;
    uint32_t lo, span, unique;
    int index32;
    uint32_t frame, bytes, runs;
    uint32_t stamp, stamp_frame;          /* the newest page stamp at the last draw; the frame it was first seen in */
    uint8_t *block;                       /* everything below: raw, out, order, run */
    const uint8_t *raw, *out;
    const uint32_t *order, *run;          /* run: first and last page of each run */
    /* the backend's copy: valid while copy_serial is the serial of its chunk and copy_stamp == newest stamp */
    uint32_t copy_serial, copy_chunk, copy_stamp, copy_vertex, copy_index;
    h5r_ring_copy ring;
} h5r_gather;

/* The same list at another place: an animated mesh is written to new vertices in every frame and its indices with them,
 * all greater or smaller by one number. Renumbered it is the same list, so only the vertices are copied again. */
typedef struct h5r_shape {
    uint32_t key, count, isize;           /* count 0: an empty entry */
    uint32_t lead, span, unique;          /* lead: the first index less the smallest */
    int index32;
    uint32_t frame, bytes;
    uint8_t *block;                       /* steps, out, order */
    const uint8_t *steps, *out;           /* steps: every index less the first, in the width of the source */
    const uint32_t *order;
    uint32_t copy_serial, copy_chunk, copy_index;       /* the backend's copy of `out`, as in h5r_gather */
    h5r_ring_copy ring;
} h5r_shape;

typedef struct h5r_gather_cache {
    h5r_gather e[H5R_GATHER_SETS][H5R_GATHER_WAYS];
    uint32_t seen_key[H5R_GATHER_SEEN], seen_frame[H5R_GATHER_SEEN];
    uint32_t bytes, entries, sweep, swept_frame;
    uint32_t hits, misses, kept, dropped;                /* since the last report */
    uint32_t anew, refused, shaped;                      /* lists renumbered; without room; found at another place */
    h5r_shape shape[H5R_SHAPE_SETS][H5R_GATHER_WAYS];
    uint32_t shape_key[H5R_GATHER_SEEN], shape_frame[H5R_GATHER_SEEN];
    uint32_t shape_bytes, shapes, shape_sweep;
} h5r_gather_cache;

static inline uint32_t h5r_gather_mix(uint32_t h, uint32_t v)
{
    h = (h ^ v) * 2654435761u;
    return h ^ (h >> 15);
}

/* Four samples of eight bytes and the draw's own numbers. */
static inline uint32_t h5r_gather_key(const uint8_t *raw, uint32_t bytes, uint32_t isize, int32_t base, uint32_t stride,
                                      uint32_t offset, uint32_t buffer)
{
    uint32_t h = h5r_gather_mix(h5r_gather_mix(h5r_gather_mix(h5r_gather_mix(bytes ^ isize, (uint32_t)base), stride), offset), buffer);
    const uint32_t at[4] = {0, (bytes / 3u) & ~3u, (bytes / 3u * 2u) & ~3u, bytes - 8u};
    for (int i = 0; i < 4; ++i) {
        uint32_t v[2];
        memcpy(v, raw + at[i], 8);
        h = h5r_gather_mix(h5r_gather_mix(h, v[0]), v[1]);
    }
    return h;
}

static inline void h5r_gather_drop(h5r_gather_cache *c, h5r_gather *e)
{
    if (!e->buffer) return;
    free(e->block);
    c->bytes -= e->bytes;
    --c->entries;
    ++c->dropped;
    memset(e, 0, sizeof *e);
}

static inline void h5r_shape_drop(h5r_gather_cache *c, h5r_shape *e)
{
    if (!e->count) return;
    free(e->block);
    c->shape_bytes -= e->bytes;
    --c->shapes;
    memset(e, 0, sizeof *e);
}

static inline void h5r_gather_clear(h5r_gather_cache *c)
{
    for (int s = 0; s < H5R_GATHER_SETS; ++s) for (int w = 0; w < H5R_GATHER_WAYS; ++w) h5r_gather_drop(c, &c->e[s][w]);
    for (int s = 0; s < H5R_SHAPE_SETS; ++s) for (int w = 0; w < H5R_GATHER_WAYS; ++w) h5r_shape_drop(c, &c->shape[s][w]);
}

/* A few sets a frame: entries that nobody drew lately. */
static inline void h5r_gather_sweep(h5r_gather_cache *c, uint32_t frame)
{
    if (c->swept_frame == frame) return;
    c->swept_frame = frame;
    for (int i = 0; i < 8; ++i, c->sweep = (c->sweep + 1u) % H5R_GATHER_SETS)
        for (int w = 0; w < H5R_GATHER_WAYS; ++w) {
            h5r_gather *e = &c->e[c->sweep][w];
            if (e->buffer && frame - e->frame > H5R_GATHER_IDLE) h5r_gather_drop(c, e);
        }
    for (int i = 0; i < 2; ++i, c->shape_sweep = (c->shape_sweep + 1u) % H5R_SHAPE_SETS)
        for (int w = 0; w < H5R_GATHER_WAYS; ++w) {
            h5r_shape *e = &c->shape[c->shape_sweep][w];
            if (e->count && frame - e->frame > H5R_GATHER_IDLE) h5r_shape_drop(c, e);
        }
}

static inline h5r_gather *h5r_gather_find(h5r_gather_cache *c, uint32_t key, const uint8_t *raw, uint32_t count, uint32_t isize,
                                          int32_t base, uint32_t stride, uint32_t offset, uint32_t buffer, uint32_t frame)
{
    h5r_gather *set = c->e[key % H5R_GATHER_SETS];
    h5r_gather_sweep(c, frame);
    for (int w = 0; w < H5R_GATHER_WAYS; ++w) {
        h5r_gather *e = &set[w];
        if (e->key != key || e->buffer != buffer || e->count != count || e->isize != isize || e->base != base ||
            e->stride != stride || e->offset != offset || memcmp(e->raw, raw, (size_t)count * isize)) continue;
        e->frame = frame;
        ++c->hits;
        return e;
    }
    ++c->misses;
    return NULL;
}

/* 1: a list with this key was drawn before within three frames. Also remembers it. keys, frames: seen_ or shape_. */
static inline int h5r_gather_again(uint32_t *keys, uint32_t *frames, uint32_t key, uint32_t frame)
{
    uint32_t at = key % H5R_GATHER_SEEN;
    int again = keys[at] == key && frame - frames[at] <= 3u;
    keys[at] = key;
    frames[at] = frame;
    return again;
}

/* Renumbers a sparse list in the order of its source indices: mark, count, translate. There is no "seen before?" to
 * guess per index, and the vertices are then read in the order they lie in. raw - lo < span; marks: span rounded up
 * to 8 bytes; ranks: span words; order and out: count words. Returns the distinct indices, 0 when they are more than
 * 16 bits can name. */
static inline uint32_t h5r_gather_rank(const uint8_t *raw, uint32_t isize, uint32_t count, uint32_t lo, uint32_t span,
                                       uint8_t *restrict marks, uint16_t *restrict ranks, uint32_t *restrict order, uint16_t *restrict out)
{
    const uint16_t *in16 = (const uint16_t *)raw;
    const uint32_t *in32 = (const uint32_t *)raw;
    uint32_t n = 0;
    memset(marks, 0, (span + 7u) & ~7u);
    if (isize == 2) for (uint32_t i = 0; i < count; ++i) marks[(size_t)in16[i] - lo] = 1;
    else for (uint32_t i = 0; i < count; ++i) marks[(size_t)in32[i] - lo] = 1;
    for (uint32_t at = 0; at < span; at += 8u) {
        uint64_t left;
        memcpy(&left, marks + at, 8);
        if (!left) continue;
        if (n > 65528u) return 0;
        if (left == UINT64_C(0x0101010101010101)) {      /* a run: meshes are mostly made of them */
            for (uint32_t k = 0; k < 8u; ++k) order[n + k] = at + k;
            for (uint32_t k = 0; k < 8u; ++k) ranks[at + k] = (uint16_t)(n + k);
            n += 8u;
            continue;
        }
        do {
            uint32_t slot = at + ((uint32_t)__builtin_ctzll(left) >> 3);
            order[n] = slot;
            ranks[slot] = (uint16_t)n++;
        } while (left &= left - 1u);
    }
    if (isize == 2) for (uint32_t i = 0; i < count; ++i) out[i] = ranks[(size_t)in16[i] - lo];
    else for (uint32_t i = 0; i < count; ++i) out[i] = ranks[(size_t)in32[i] - lo];
    return n;
}

/* ---- the same list at another place ---- */
/* Eight differences to the first index. */
static inline uint32_t h5r_shape_key(const uint8_t *raw, uint32_t count, uint32_t isize)
{
    const uint16_t *in16 = (const uint16_t *)raw;
    const uint32_t *in32 = (const uint32_t *)raw;
    uint32_t h = count ^ isize << 28;
    for (uint32_t i = 1; i <= 8u; ++i) {
        uint32_t at = (uint32_t)((uint64_t)count * i / 9u);
        h = h5r_gather_mix(h, isize == 2 ? (uint16_t)(in16[at] - in16[0]) : in32[at] - in32[0]);
    }
    return h;
}

/* Is raw[i] - raw[0] == steps[i] for every index? 64 at a time: the compiler makes vectors of it. */
#define H5R_SHAPE_SAME(name, type) \
static inline int name(const type *restrict raw, const type *restrict steps, uint32_t count) \
{ \
    const type first = raw[0]; \
    uint32_t i = 0; \
    for (; i + 64u <= count; i += 64u) { \
        type off = 0; \
        for (uint32_t k = 0; k < 64u; ++k) off |= (type)((type)(raw[i + k] - first) ^ steps[i + k]); \
        if (off) return 0; \
    } \
    for (; i < count; ++i) if ((type)(raw[i] - first) != steps[i]) return 0; \
    return 1; \
}
H5R_SHAPE_SAME(h5r_shape_same16, uint16_t)
H5R_SHAPE_SAME(h5r_shape_same32, uint32_t)
#undef H5R_SHAPE_SAME

/* The kept list whose indices all differ from these by one number; *lo: the smallest index of this one. The differences
 * are compared in the indices' own width, so the range is checked: first - lead and the span above it must exist. */
static inline h5r_shape *h5r_shape_find(h5r_gather_cache *c, uint32_t key, const uint8_t *raw, uint32_t count, uint32_t isize,
                                        uint32_t frame, uint32_t *lo)
{
    h5r_shape *set = c->shape[key % H5R_SHAPE_SETS];
    const uint32_t first = isize == 2 ? *(const uint16_t *)raw : *(const uint32_t *)raw, most = isize == 2 ? 65535u : UINT32_MAX;
    for (int w = 0; w < H5R_GATHER_WAYS; ++w) {
        h5r_shape *e = &set[w];
        if (e->key != key || e->count != count || e->isize != isize || first < e->lead || e->span - 1u > most - (first - e->lead)) continue;
        if (isize == 2 ? !h5r_shape_same16((const uint16_t *)raw, (const uint16_t *)e->steps, count)
                       : !h5r_shape_same32((const uint32_t *)raw, (const uint32_t *)e->steps, count)) continue;
        e->frame = frame;
        ++c->shaped;
        *lo = first - e->lead;
        return e;
    }
    return NULL;
}

/* Keeps the renumbered list of `raw`. NULL: no room, as in h5r_gather_keep. */
static inline h5r_shape *h5r_shape_keep(h5r_gather_cache *c, uint32_t key, const uint8_t *raw, uint32_t count, uint32_t isize,
    uint32_t frame, uint32_t lo, uint32_t span, uint32_t unique, int index32, const uint8_t *out, const uint32_t *order)
{
    h5r_shape *set = c->shape[key % H5R_SHAPE_SETS], *e = NULL;
    for (int w = 0; w < H5R_GATHER_WAYS; ++w) {
        if (!set[w].count) { e = &set[w]; break; }
        if (frame - set[w].frame > 1u && (!e || frame - set[w].frame > frame - e->frame)) e = &set[w];
    }
    if (!e) return NULL;
    h5r_shape_drop(c, e);
    uint32_t raw_bytes = (count * isize + 15u) & ~15u, out_bytes = count * (index32 ? 4u : 2u), bytes = raw_bytes + ((out_bytes + 15u) & ~15u) + unique * 4u;
    if (c->shape_bytes + bytes > H5R_SHAPE_BYTES) return NULL;
    uint8_t *block = (uint8_t *)malloc(bytes);
    if (!block) return NULL;
    if (isize == 2) for (uint32_t i = 0; i < count; ++i) ((uint16_t *)block)[i] = (uint16_t)(((const uint16_t *)raw)[i] - ((const uint16_t *)raw)[0]);
    else for (uint32_t i = 0; i < count; ++i) ((uint32_t *)block)[i] = ((const uint32_t *)raw)[i] - ((const uint32_t *)raw)[0];
    e->steps = e->block = block;
    e->out = block + raw_bytes;
    memcpy(block + raw_bytes, out, out_bytes);
    e->order = (const uint32_t *)(block + (bytes - unique * 4u));
    memcpy(block + (bytes - unique * 4u), order, unique * 4u);
    e->key = key; e->count = count; e->isize = isize; e->span = span; e->unique = unique; e->index32 = index32;
    e->lead = (isize == 2 ? *(const uint16_t *)raw : *(const uint32_t *)raw) - lo;
    e->frame = frame; e->bytes = bytes;
    c->shape_bytes += bytes;
    ++c->shapes;
    return e;
}

/* Runs of pages under the vertices `order` names; first is the byte of slot 0. Pages between two uses that
 * nobody names are left out. to: at least 2 * unique words. Returns the runs. */
static inline uint32_t h5r_gather_runs(const uint32_t *order, uint32_t unique, uint64_t first, uint32_t stride, uint32_t pages,
                                       uint64_t *bits, uint32_t *to)
{
    uint32_t low = UINT32_MAX, high = 0, n = 0;
    for (uint32_t i = 0; i < unique; ++i) {
        uint64_t at = first + (uint64_t)order[i] * stride;
        uint32_t a = (uint32_t)(at / H5R_STAMP_PAGE), b = (uint32_t)((at + stride - 1u) / H5R_STAMP_PAGE);
        if (b >= pages) b = pages - 1u;
        if (a > b) a = b;
        bits[a / 64u] |= UINT64_C(1) << (a % 64u);
        bits[b / 64u] |= UINT64_C(1) << (b % 64u);
        if (a < low) low = a;
        if (b > high) high = b;
    }
    for (uint32_t word = low / 64u; unique && word <= high / 64u; ++word) {
        uint64_t left = bits[word];
        bits[word] = 0;
        while (left) {
            uint32_t a = (uint32_t)__builtin_ctzll(left);
            uint64_t clean = ~left & (UINT64_MAX << a);
            uint32_t b = clean ? (uint32_t)__builtin_ctzll(clean) : 64u;
            left = b == 64u ? 0 : left & (UINT64_MAX << b);
            uint32_t from = word * 64u + a, last = word * 64u + b - 1u;
            if (n && to[2u * n - 1u] + 1u == from) to[2u * n - 1u] = last;
            else { to[2u * n] = from; to[2u * n + 1u] = last; ++n; }
        }
    }
    return n;
}

static inline uint32_t h5r_gather_newest(const h5r_gather *e, const uint32_t *stamps)
{
    uint32_t newest = 0;
    for (uint32_t i = 0; i < e->runs; ++i)
        for (uint32_t p = e->run[2u * i]; p <= e->run[2u * i + 1u]; ++p) if (stamps[p] > newest) newest = stamps[p];
    return newest;
}

/* The newest stamp of the pages under bytes first .. last. */
static inline uint32_t h5r_gather_newest_of(const uint32_t *stamps, uint32_t size, uint64_t first, uint64_t last)
{
    uint32_t newest = 0, end = (uint32_t)((last < size ? last : size - 1u) / H5R_STAMP_PAGE);
    for (uint32_t p = (uint32_t)(first / H5R_STAMP_PAGE); p <= end; ++p) newest = stamps[p] > newest ? stamps[p] : newest;
    return newest;
}

/* Keeps one gathered list. NULL: no room (four lists of this set were drawn in this frame or the last one, the
 * memory limit, or no memory). scratch: two words per vertex, for the page runs; bits: a clear bit per page. */
static inline h5r_gather *h5r_gather_keep(h5r_gather_cache *c, uint32_t key, const uint8_t *raw, uint32_t count, uint32_t isize,
    int32_t base, uint32_t stride, uint32_t offset, uint32_t buffer, uint32_t frame, uint32_t lo, uint32_t span,
    uint32_t unique, int index32, const uint8_t *out, const uint32_t *order, const uint32_t *run, uint32_t runs)
{
    h5r_gather *set = c->e[key % H5R_GATHER_SETS], *e = NULL;
    for (int w = 0; w < H5R_GATHER_WAYS; ++w) {
        if (!set[w].buffer) { e = &set[w]; break; }
        if (frame - set[w].frame > 1u && (!e || frame - set[w].frame > frame - e->frame)) e = &set[w];
    }
    if (!e) return NULL;
    h5r_gather_drop(c, e);
    uint32_t raw_bytes = count * isize, out_bytes = count * (index32 ? 4u : 2u);
    uint32_t bytes = ((raw_bytes + 15u) & ~15u) + ((out_bytes + 15u) & ~15u) + unique * 4u + runs * 8u;
    if (c->bytes + bytes > H5R_GATHER_BYTES) return NULL;
    uint8_t *block = (uint8_t *)malloc(bytes);
    if (!block) return NULL;
    uint8_t *at = block;
    memcpy(at, raw, raw_bytes); e->raw = at; at += (raw_bytes + 15u) & ~15u;
    memcpy(at, out, out_bytes); e->out = at; at += (out_bytes + 15u) & ~15u;
    memcpy(at, order, unique * 4u); e->order = (const uint32_t *)at; at += unique * 4u;
    memcpy(at, run, runs * 8u); e->run = (const uint32_t *)at;
    e->block = block; e->bytes = bytes; e->runs = runs;
    e->key = key; e->buffer = buffer; e->count = count; e->isize = isize; e->base = base; e->stride = stride; e->offset = offset;
    e->lo = lo; e->span = span; e->unique = unique; e->index32 = index32; e->frame = frame;
    c->bytes += bytes;
    ++c->entries;
    ++c->kept;
    return e;
}

/* `n` records of `stride` bytes in the order given: one inlined copy per record for the usual strides. */
static inline __attribute__((always_inline)) void h5r_gather_copy_of(uint8_t *restrict dst, const uint8_t *restrict src,
                                                                     const uint32_t *restrict order, uint32_t n, const uint32_t stride)
{
    for (uint32_t i = 0; i < n; ++i, dst += stride) __builtin_memcpy(dst, src + (size_t)order[i] * stride, stride);
}
static inline void h5r_gather_copy(uint8_t *restrict dst, const uint8_t *restrict src, const uint32_t *restrict order,
                                   uint32_t n, uint32_t stride)
{
    switch (stride) {
#define H5R_GATHER_STRIDE(s) case s: h5r_gather_copy_of(dst, src, order, n, s); return;
    H5R_GATHER_STRIDE(12) H5R_GATHER_STRIDE(16) H5R_GATHER_STRIDE(20) H5R_GATHER_STRIDE(24) H5R_GATHER_STRIDE(28)
    H5R_GATHER_STRIDE(32) H5R_GATHER_STRIDE(36) H5R_GATHER_STRIDE(40) H5R_GATHER_STRIDE(44) H5R_GATHER_STRIDE(48)
    H5R_GATHER_STRIDE(52) H5R_GATHER_STRIDE(56) H5R_GATHER_STRIDE(60) H5R_GATHER_STRIDE(64)
#undef H5R_GATHER_STRIDE
    default:
        for (uint32_t i = 0; i < n; ++i) memcpy(dst + (size_t)i * stride, src + (size_t)order[i] * stride, stride);
    }
}
#endif
