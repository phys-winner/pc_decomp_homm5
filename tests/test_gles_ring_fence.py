"""One frame that needs more than the whole stream ring (android/render/h5r_gles.c, ring_left / ring_worker_reuse).

The live ring code runs against a model of the queue and the GPU: draws are numbered in the order of the queue, the GPU
is done with a prefix of them, a fence holds the number of the last draw before it. When the ring enters a chunk again,
no unfinished draw may still read it, also not one that read the chunk after the ring had left it (the second pass of
a gathered list). Broken variants of each rule must fail.
"""
import re
import unittest
from test_static_tls import ROOT, compile_probe

SOURCE = (ROOT / "android/render/h5r_gles.c").read_text(encoding="utf-8")
RING_TYPE = SOURCE[SOURCE.index("typedef struct gl_ring {"):SOURCE.index("} gl_ring;") + len("} gl_ring;")]
RING = SOURCE[SOURCE.index("static int hold_ring_fences;"):SOURCE.index("/* The next `size` bytes of the ring;")]
LATE = re.search(r"if \(c->chunk != r->chunk\) \{[^}]*\}", SOURCE).group()

HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned GLuint, GLenum;
typedef uintptr_t GLsync;
#define RING_CHUNKS 16
#define GL_SYNC_GPU_COMMANDS_COMPLETE 1
#define GL_SYNC_FLUSH_COMMANDS_BIT 2
#define GL_TIMEOUT_EXPIRED 3
#define memory_order_acquire 0
#define atomic_load_explicit(p,o) (*(p))
#define AUDIT_GL_RESULT(type,kind,label,amount,call) (call)
#define AUDIT_GL(kind,label,amount,call) (call)
#include "ring_type.h"
static uint32_t ring_turns;
static struct { gl_ring stream, uniforms; uint64_t frame, uniform_epoch; void *constant_bound[2]; uint32_t last_block_size[4]; } G;
static int h5q_active = 1;
static uint64_t h5q_completed;
static uint64_t issued, done, clock_ns;                     /* draws in the queue, draws the GPU has finished */
static uint64_t fence_at[2][RING_CHUNKS];
static unsigned finishes, fences, waits, told;
#define LOGGL(...) ((void)++told, (void)snprintf(line, sizeof line, __VA_ARGS__))
static char line[256];
static uint64_t h5q_now_ns(void) { return clock_ns += 1000; }
static void glFinish(void) { ++finishes; done = issued; }
static void h5q_ring_fence(uint32_t ring, uint32_t chunk) { assert(ring < 2 && chunk < RING_CHUNKS); ++fences; fence_at[ring][chunk] = issued + 1; }
static void h5q_ring_wait(uint32_t ring, uint32_t chunk)
{ assert(fence_at[ring][chunk]); ++waits; if (done < fence_at[ring][chunk] - 1) done = fence_at[ring][chunk] - 1; }
static GLsync glFenceSync(GLenum c, unsigned f) { (void)c; (void)f; assert(0); return 0; }
static void glDeleteSync(GLsync s) { (void)s; assert(0); }
static GLenum glClientWaitSync(GLsync s, unsigned f, uint64_t t) { (void)s; (void)f; (void)t; assert(0); return 0; }
static void void_blocking_begin(void) {}
static void void_blocking_end(void) {}
#include "ring.h"
static uint32_t seed = 7;
static uint32_t rnd(uint32_t n) { seed = seed * 1103515245u + 12345u; return (seed >> 12) % n; }
static uint64_t reader[RING_CHUNKS];                        /* the last draw that reads the chunk */
static uint64_t frame_end[4096];
/* bytes for one input of the draw; 0: refused */
static int put(gl_ring *r, uint32_t size)
{
    if (r->used + size > (r->chunk + 1) * r->chunk_size) {
        const uint32_t old = r->chunk;
        if (!ring_next_chunk(r)) return 0;
        assert(r->chunk == (old + 1) % r->chunks);
        assert(reader[r->chunk] <= done);                   /* nothing unfinished reads what is overwritten now */
    }
    r->used += size;
    return 1;
}
static void frame(unsigned draws, unsigned bytes, int second_passes)
{
    struct { uint32_t turn, chunk; } copy[64];
    unsigned copies = 0;
    gl_ring *const s = &G.stream;
    for (unsigned d = 0; d < draws; ++d) {
        uint32_t vertices = UINT32_MAX;
        hold_ring_fences = 1;
        if (second_passes && copies && !rnd(3)) {           /* the second draw reads the first one's copy (ring_vertices) */
            const unsigned k = rnd(copies);
            const struct { uint32_t turn, chunk; } saved = { copy[k].turn, copy[k].chunk }, *c = &saved;
            const gl_ring *r = s;
            if (c->turn == r->turn[c->chunk] && c->chunk != (r->chunk + 1u) % r->chunks) {
                LATE_READ
                vertices = c->chunk;
            }
        }
        if (vertices == UINT32_MAX && put(s, 1 + rnd(bytes))) {
            vertices = s->chunk;
            if (copies < 64) { copy[copies].turn = s->turn[s->chunk]; copy[copies++].chunk = s->chunk; }
        }
        const int indices = put(s, 1 + rnd(bytes / 4 + 1));
        ++issued;                                           /* the draw goes into the queue behind both puts */
        if (vertices != UINT32_MAX) reader[vertices] = issued;
        if (indices) reader[s->chunk] = issued;
        held_fence_flush();
        if (done < issued && !rnd(40)) done += rnd((uint32_t)(issued - done) / 4 + 2);
    }
    frame_end[G.frame % 4096] = issued;
    if (G.frame > 2) {                                      /* the frames' own fences: two frames under way */
        if (done < frame_end[(G.frame - 2) % 4096]) done = frame_end[(G.frame - 2) % 4096];
        h5q_completed = G.frame - 2;
    }
    ++G.frame;
}
int main(void)
{
    G.frame = 1; G.stream.chunks = 8; G.stream.chunk_size = 4096; G.stream.turn[0] = ++ring_turns;
    G.uniforms.chunks = 16; G.uniforms.chunk_size = 1024;
    ring_fences = 1;
    for (int i = 0; i < 300; ++i) frame(60, 150, 1);        /* ordinary: one or two chunks a frame */
    assert(!fences && !waits && !finishes && !told);
    for (int i = 0; i < 400; ++i) frame(rnd(5) ? 40 : 900 + rnd(900), 200 + rnd(1200), 1);
    printf("long frames: %u fences, %u waits, %u glFinish, %u lines\n", fences, waits, finishes, told); fflush(stdout);
    assert(waits > 1000 && fences > waits && finishes * 20 < waits && told && strstr(line, "a frame used it more than once"));
    const unsigned f = fences, w = waits, g = finishes;
    ring_fences = 0;                                        /* the marker: glFinish as before */
    for (int i = 0; i < 100; ++i) frame(900, 600, 1);
    assert(finishes > g + 100 && waits - w < 9 && fences == f);
    puts("PASS ring fences");
    return 0;
}
'''

# rule -> (text in the live source, replacement, where)
BROKEN = {
    "late-read-uncovered": (r"G\.stream\.cover\[c->chunk\] = \(uint8_t\)r->chunk;", ";", "late"),
    "late-read-not-busy": (r"G\.stream\.fence_frame\[c->chunk\] = G\.frame;", ";", "late"),
    "frees-what-is-still-read": (r"if \(\(r->cover\[c\] \+ n - next\) % n <= reach\) ", "", "ring"),
    "old-fence-kept": (r"r->fenced &= ~\(1u << next\);", ";", "ring"),
    "fence-before-the-draw": (r"if \(!hold_ring_fences \|\|", "if (1 ||", "ring"),
}


class GlesRingFenceTest(unittest.TestCase):
    def play(self, name, ring=RING, late=LATE):
        compile_probe("gles_ring_fence" + name, HARNESS.replace("LATE_READ", late), {"ring_type.h": RING_TYPE, "ring.h": ring})

    def test_reuse_waits_for_every_reader(self):
        self.play("")

    def test_broken_variants_fail(self):
        for name, (old, new, where) in BROKEN.items():
            with self.subTest(name):
                text, count = re.subn(old, lambda _: new, LATE if where == "late" else RING)
                self.assertEqual(count, 1)
                with self.assertRaises(AssertionError) as caught:
                    self.play("_" + name, **{where: text})
                # it ran, and failed for the reason: data that a queued draw still reads would be overwritten
                self.assertIn("Assertion failed: reader[r->chunk] <= done", str(caught.exception))

    def test_wiring(self):
        self.assertIn('ring_fences = !gles_pool_marker("gles-ring-finish-original");', SOURCE)
        self.assertEqual(SOURCE.count("ring_left(r, chunk)"), 2)
        worker = (ROOT / "android/render/h5r_gles_async.h").read_text(encoding="utf-8")
        cleanup = worker[worker.index("static void h5q_run_async_cleanup("):worker.index("static void h5q_async_cleanup(")]
        self.assertIn("h5q_ring_sync", cleanup)
        wait = worker[worker.index("static void h5q_run_ring_wait("):worker.index("static void h5q_ring_fence(")]
        self.assertIn("if (r == GL_WAIT_FAILED) glFinish();", wait)


if __name__ == "__main__":
    unittest.main()
