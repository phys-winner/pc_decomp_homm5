"""Live GLES ring: stream is 8 x 4 MiB, uniforms stay 16 segments.

Fence and wait counts are compared on the same bytes. A next-chunk that wraps
with modulo 16 while only 8 chunks exist must leave the allocation.
"""
import unittest
from test_static_tls import ROOT, compile_probe

GLES = ROOT / "android" / "render" / "h5r_gles.c"


class GlesRingChunkTests(unittest.TestCase):
    def test_stream_halves_fences_at_the_same_32mib(self):
        text = GLES.read_text(encoding="utf-8")
        self.assertIn("ring_create(&G.stream, GL_ARRAY_BUFFER, 2u * H5R_STREAM_CHUNK, 8u, 16);", text)
        self.assertIn("ring_create(&G.uniforms, GL_UNIFORM_BUFFER, RING_CHUNK, RING_CHUNKS,", text)
        self.assertIn("enum { H5R_STREAM_CHUNK = 2u << 20", (ROOT / "android/render/h5r_internal.h").read_text(encoding="utf-8"))
        live = text[text.index("static int ring_create("):text.index("static int gles_submit_enabled(")]
        bad = live.replace("next = (chunk + 1) % r->chunks", "next = (chunk + 1) % 16u", 1)
        for old, new in (
            ("ring_create", "ring_create_bad"),
            ("ring_next_chunk", "ring_next_chunk_bad"),
            ("ring_worker_reuse", "ring_worker_reuse_bad"),
            ("ring_put_ordered", "ring_put_ordered_bad"),
            ("ring_take", "ring_take_bad"),
            ("index_copy", "index_copy_bad"),
            ("h5r_gles_place_indices", "h5r_gles_place_indices_bad"),
            ("ring_put(", "ring_put_bad("),
            ("held_leave_n", "held_leave_n_bad"),
            ("held_leave", "held_leave_bad"),
            ("hold_ring_fences", "hold_ring_fences_bad"),
            ("ring_leave_held", "ring_leave_held_bad"),
            ("held_fence_flush", "held_fence_flush_bad"),
            ("HELD_LEAVES", "HELD_LEAVES_BAD"),
            ("ring_left", "ring_left_bad"),
            ("ring_number", "ring_number_bad"),
            ("ring_waited", "ring_waited_bad"),
            ("ring_waits", "ring_waits_bad"),
            ("ring_fences", "ring_fences_bad"),
            ("RING_FENCE_FROM", "RING_FENCE_FROM_BAD"),
            ("base_scratch", "base_scratch_bad"),
        ):
            bad = bad.replace(old, new)
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned GLenum;
#define own_thread() ((void)0)
/* h5r_gather.h needs clang; its copy is checked by test_h5r_gather.py. */
static void h5r_gather_copy(uint8_t *dst,const uint8_t *src,const uint32_t *order,uint32_t n,uint32_t stride)
{ for(uint32_t i=0;i<n;++i) memcpy(dst+(size_t)i*stride,src+(size_t)order[i]*stride,stride); }
typedef unsigned GLuint;
typedef unsigned GLbitfield;
typedef unsigned char GLboolean;
typedef intptr_t GLintptr;
typedef ptrdiff_t GLsizeiptr;
typedef uint64_t GLuint64;
typedef struct GLSync *GLsync;
typedef void (*h5r_buffer_storage_fn)(GLenum, GLsizeiptr, const void *, GLbitfield);
enum { RING_CHUNKS = 16 };
enum { GL_COPY_WRITE_BUFFER = 1, GL_UNIFORM_BUFFER = 2, GL_ARRAY_BUFFER = 3, GL_ELEMENT_ARRAY_BUFFER = 4 };
enum { GL_MAP_WRITE_BIT = 2, GL_MAP_PERSISTENT_BIT_EXT = 4, GL_MAP_COHERENT_BIT_EXT = 8, GL_MAP_UNSYNCHRONIZED_BIT = 16 };
enum { GL_TIMEOUT_EXPIRED = 1, GL_DYNAMIC_DRAW = 2, GL_SYNC_GPU_COMMANDS_COMPLETE = 3, GL_SYNC_FLUSH_COMMANDS_BIT = 4 };
#define AUDIT_GL(op, name, amount, call) do { (void)(name); (void)(amount); call; } while (0)
#define AUDIT_GL_RESULT(type, op, name, amount, call) (call)
typedef struct gl_ring {
    GLuint name; GLenum target;
    uint32_t size, used, align, chunk_size, chunk, chunks;
    uint8_t *ptr;
    GLsync fence[RING_CHUNKS];
    uint64_t fence_frame[RING_CHUNKS];
    uint32_t turn[RING_CHUNKS];
    uint64_t leave_frame; uint32_t leaves, fenced; uint8_t cover[RING_CHUNKS];
} gl_ring;
static uint32_t ring_turns;
static struct {
    uint64_t frame;
    h5r_buffer_storage_fn buffer_storage;
    gl_ring uniforms, stream;
    uint32_t last_block_size[4];
    uint64_t uniform_epoch; void *constant_bound[2];
} G;
static int h5q_active;
static uint64_t h5q_completed;
#define atomic_load_explicit(p, order) (*(p))
#define glFinish() assert(0)
/* the worker's side of the ring: this probe runs without a worker (test_gles_ring_fence.py has it) */
#define h5q_ring_fence(ring, chunk) assert(0)
#define h5q_ring_wait(ring, chunk) assert(0)
#define h5q_now_ns() 0u
#define LOGGL(...) ((void)0)
static gl_ring *spy_ring;
static unsigned n_fence, n_wait, n_delete, storage_calls;
static unsigned long long storage_bytes;
static int map_fail, held[RING_CHUNKS], overwrite, oob;
static uint8_t snap[RING_CHUNKS][16];
static void void_blocking_begin(void) {}
static void void_blocking_end(void) {}
static void glGenBuffers(int n, GLuint *name) { assert(n == 1); *name = 9; }
static void glDeleteBuffers(int n, const GLuint *name) { (void)n; (void)name; }
static void glBindBuffer(GLenum target, GLuint name) { (void)target; (void)name; }
static void spy_storage(GLenum target, GLsizeiptr size, const void *data, GLbitfield flags) {
    (void)target; (void)data; (void)flags; ++storage_calls; storage_bytes = (unsigned long long)size;
}
static void h5q_buffer_storage(h5r_buffer_storage_fn fn, GLenum target, GLsizeiptr size, const void *data, GLbitfield flags) {
    fn(target, size, data, flags);
}
static void *glMapBufferRange(GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access) {
    (void)target; (void)offset; (void)length; (void)access;
    return map_fail ? NULL : (spy_ring && spy_ring->ptr ? spy_ring->ptr + offset : NULL);
}
static GLboolean glUnmapBuffer(GLenum target) { (void)target; return 1; }
static void glBufferData(GLenum target, GLsizeiptr size, const void *data, GLenum usage) {
    (void)target; (void)data; (void)usage; ++storage_calls; storage_bytes = (unsigned long long)size;
}
static void glDeleteSync(GLsync sync) { (void)sync; ++n_delete; }
static GLsync glFenceSync(GLenum cond, GLbitfield flags) {
    (void)cond; (void)flags; ++n_fence;
    if (spy_ring->chunk < RING_CHUNKS && spy_ring->ptr) {
        held[spy_ring->chunk] = 1;
        memcpy(snap[spy_ring->chunk], spy_ring->ptr + (size_t)spy_ring->chunk * spy_ring->chunk_size, 16);
    }
    return (GLsync)(uintptr_t)(n_fence + 1u);
}
static GLenum glClientWaitSync(GLsync sync, GLbitfield flags, GLuint64 timeout) {
    (void)sync; (void)flags; (void)timeout; ++n_wait;
    uint32_t next = (spy_ring->chunk + 1u) % spy_ring->chunks;
    held[next] = 0;
    return 0;
}
#include "live.h"
#include "bad.h"
static uint32_t draw_bytes(int draw) {
    uint32_t total = 3892u * 1024u, base = total / 755u, rem = total % 755u;
    return base + ((uint32_t)draw < rem ? 1u : 0u);
}
static void play(gl_ring *r, int frames, uint32_t (*put)(gl_ring *, const void *, uint32_t)) {
    uint8_t payload[8192];
    spy_ring = r;
    for (int frame = 0; frame < frames; ++frame) {
        uint32_t sum = 0;
        for (int draw = 0; draw < 755; ++draw) {
            uint32_t n = draw_bytes(draw);
            sum += n;
            for (uint32_t i = 0; i < 16 && i < n; ++i) payload[i] = (uint8_t)(frame * 3 + draw + i);
            uint32_t at = put(r, payload, n);
            assert(at != UINT32_MAX && (at % r->align) == 0);
            if (at >= r->size || at / r->chunk_size >= r->chunks) { oob = 1; return; }
            assert(!memcmp(r->ptr + at, payload, 16));
            if (held[at / r->chunk_size]) overwrite = 1;
            if (held[at / r->chunk_size])
                assert(memcmp(snap[at / r->chunk_size], r->ptr + (at / r->chunk_size) * r->chunk_size, 16) == 0 || overwrite);
        }
        assert(sum == 3892u * 1024u);
    }
}
static void count_warm(gl_ring *r, uint32_t (*put)(gl_ring *, const void *, uint32_t), unsigned *fences, unsigned *waits) {
    oob = overwrite = 0;
    play(r, 10, put);
    n_fence = n_wait = 0;
    play(r, 10, put);
    *fences = n_fence; *waits = n_wait;
    assert(!oob && !overwrite);
}
int main(void) {
    enum { STREAM = 32u << 20, UNIFORM = 16u << 20 };
    uint8_t *mem = (uint8_t *)malloc((size_t)STREAM + (4u << 20));
    uint8_t *oldmem = (uint8_t *)malloc(STREAM);
    uint8_t *guard = mem + STREAM;
    assert(mem && oldmem);
    memset(guard, 0xA5, 4u << 20);
    G.buffer_storage = spy_storage;
    map_fail = 1;
    assert(ring_create(&G.stream, GL_ARRAY_BUFFER, 4u << 20, 8u, 16));
    assert(!G.stream.ptr && storage_bytes == STREAM && G.stream.chunks == 8 && G.stream.chunk_size == (4u << 20));
    map_fail = 0; storage_bytes = 0;
    assert(ring_create(&G.stream, GL_ARRAY_BUFFER, 4u << 20, 8u, 16));
    assert(storage_bytes == STREAM && G.stream.chunks == 8);
    G.stream.ptr = mem;
    assert(ring_create(&G.uniforms, GL_UNIFORM_BUFFER, 1u << 20, 16u, 256));
    assert(G.uniforms.size == UNIFORM && G.uniforms.chunks == 16);
    gl_ring rejected = {0};
    assert(!ring_create(&rejected, GL_ARRAY_BUFFER, 4u << 20, 0, 16));
    assert(!ring_create(&rejected, GL_ARRAY_BUFFER, 4u << 20, 17u, 16));
    G.last_block_size[0] = 7; G.last_block_size[1] = 9;
    spy_ring = &G.uniforms; G.uniforms.chunk = 0; G.uniforms.ptr = oldmem;
    ring_next_chunk(&G.uniforms);
    assert(G.last_block_size[0] == 0 && G.last_block_size[1] == 0 && G.uniforms.chunk == 1);
    G.last_block_size[0] = 4;
    spy_ring = &G.stream; G.stream.chunk = 0;
    ring_next_chunk(&G.stream);
    assert(G.last_block_size[0] == 4 && G.stream.chunk == 1);
    /* Recreate clean rings for the byte run. */
    memset(&G.stream, 0, sizeof G.stream);
    assert(ring_create(&G.stream, GL_ARRAY_BUFFER, 4u << 20, 8u, 16));
    G.stream.ptr = mem; memset(held, 0, sizeof held);
    gl_ring old = {0};
    assert(ring_create(&old, GL_ARRAY_BUFFER, 2u << 20, 16u, 16));
    assert(old.size == STREAM && old.chunks == 16 && old.chunk_size == (2u << 20));
    old.ptr = oldmem; memset(held, 0, sizeof held);
    unsigned new_f = 0, new_w = 0, old_f = 0, old_w = 0;
    count_warm(&G.stream, ring_put, &new_f, &new_w);
    memset(held, 0, sizeof held);
    count_warm(&old, ring_put, &old_f, &old_w);
    assert(new_f > 0 && old_f > new_f && new_f * 2u + 2u >= old_f && new_w * 2u + 2u >= old_w && old_w > new_w);
    assert(memcmp(guard, "\xA5\xA5\xA5\xA5", 4) == 0);
    gl_ring bad = {0};
    uint8_t *badmem = (uint8_t *)malloc((size_t)STREAM + (4u << 20));
    assert(badmem);
    assert(ring_create_bad(&bad, GL_ARRAY_BUFFER, 4u << 20, 8u, 16));
    bad.ptr = badmem; memset(held, 0, sizeof held); oob = 0;
    play(&bad, 12, ring_put_bad);
    assert(oob);
    free(mem); free(oldmem); free(badmem);
    printf("PASS stream fences %u waits %u versus 16x2 fences %u waits %u, same 32 MiB\n", new_f, new_w, old_f, old_w);
    return 0;
}
'''
        # ring_put returns uint32_t; the function-pointer cast in the harness is intentional.
        # Per-chunk fences cover inline/legacy; worker retirement has its own production probe.
        compile_probe("gles_ring_chunks", harness, {"live.h": live, "bad.h": bad},
                      extra_flags=("/wd4100", "/wd4189", "/DHOMM5_LEGACY_UI"))


if __name__ == "__main__":
    unittest.main()
