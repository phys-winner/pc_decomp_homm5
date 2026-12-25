"""Behavioral probe of the GLES uniform-block cache in android/render/h5r_gles.c.

The production cache has been in upload_block since b7ddab36 (2026-11-24): exact
size plus memcmp, not a hash. BioShock e4840fa (2026-11-25, android/render10/r10_gles.c)
skips glBindBufferRange when the buffer, offset and size match, and rewrites a
constant buffer once per version and ring generation. That version key is not
transferred: Heroes repacks constants in place every draw, and a second offset
shadow would duplicate the byte cache. This probe runs the extracted ring and
upload functions. NEGATIVE strips only the hit return so the old always-upload
path shows its cost while both paths keep the same simulated draws.
"""
import re
import unittest
from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe

GLES = ROOT / "android" / "render" / "h5r_gles.c"

HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
/* h5r_gather.h needs clang; its copy is checked by test_h5r_gather.py. */
static void h5r_gather_copy(uint8_t *dst,const uint8_t *src,const uint32_t *order,uint32_t n,uint32_t stride)
{ for(uint32_t i=0;i<n;++i) memcpy(dst+(size_t)i*stride,src+(size_t)order[i]*stride,stride); }
enum { RING_CHUNKS = /*CHUNKS*/, SLOT_N = /*SLOTS*/, SLOT_BYTES = /*SLOT_BYTES*/ };
typedef unsigned GLenum;
typedef unsigned GLuint;
typedef unsigned GLbitfield;
typedef unsigned char GLboolean;
typedef intptr_t GLintptr;
typedef ptrdiff_t GLsizeiptr;
typedef uint64_t GLuint64;
typedef struct GLSync *GLsync;
enum { GL_UNIFORM_BUFFER = 0x8A11u, GL_COPY_WRITE_BUFFER = 0x8F37u };
enum { GL_MAP_WRITE_BIT = 2u, GL_MAP_UNSYNCHRONIZED_BIT = 0x20u };
enum { GL_SYNC_GPU_COMMANDS_COMPLETE = 0x9117u, GL_SYNC_FLUSH_COMMANDS_BIT = 1u, GL_TIMEOUT_EXPIRED = 0x911Bu };
#define AUDIT_GL(op, name, amount, call) do { (void)(name); (void)(amount); call; } while (0)
#define AUDIT_GL_RESULT(type, op, name, amount, call) (call)
typedef struct gl_ring {
    GLuint name; GLenum target;
    uint32_t size, used, align, chunk_size, chunk, chunks;
    uint8_t *ptr;
    GLsync fence[RING_CHUNKS];
    uint64_t fence_frame[RING_CHUNKS];
    uint32_t turn[RING_CHUNKS];
} gl_ring;
static uint32_t ring_turns;
typedef struct gl_state {
    uint64_t frame;
    gl_ring uniforms, stream, ib;
    uint64_t ib_epoch[RING_CHUNKS];
    uint8_t last_block[SLOT_N][SLOT_BYTES];
    uint32_t last_block_size[SLOT_N];
    uint64_t uniform_epoch; void *constant_bound[2];
} gl_state;
static gl_state G;
static int h5q_active;
#define ring_worker_reuse(r,n) assert(0)
#define ring_left(r,c) assert(0)
static void void_blocking_begin(void) {}
static void void_blocking_end(void) {}
static unsigned n_bind_range, n_fence, n_map, n_map_fail, n_draws, n_skip_calls;
static int map_fail, worker, programs;
static unsigned frame_serial;
enum { STORAGE_BYTES = RING_CHUNKS * 8192 };
static uint8_t storage_a[STORAGE_BYTES], storage_b[STORAGE_BYTES];
static uint8_t *active_storage;
static struct { int live; GLuint name; uint32_t off, size; uint8_t *base; } bound[SLOT_N];
static struct { GLuint index, buffer; uint32_t off, size; uint8_t *base; } queue[512];
static unsigned queue_n;
static void apply_range(GLuint index, GLuint buffer, uint32_t off, uint32_t size, uint8_t *base) {
    assert(index < SLOT_N);
    bound[index].live = 1; bound[index].name = buffer; bound[index].off = off;
    bound[index].size = size; bound[index].base = base;
}
static void flush_queue(void) {
    for (unsigned i = 0; i < queue_n; ++i)
        apply_range(queue[i].index, queue[i].buffer, queue[i].off, queue[i].size, queue[i].base);
    queue_n = 0;
}
static void glBindBuffer(GLenum target, GLuint buffer) { assert(target == GL_COPY_WRITE_BUFFER); assert(buffer == G.uniforms.name || buffer == G.ib.name); }
static void *glMapBufferRange(GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access) {
    (void)length; (void)access;
    assert(target == GL_COPY_WRITE_BUFFER && offset >= 0);
    ++n_map;
    if (map_fail) { ++n_map_fail; return NULL; }
    assert(active_storage && (uint32_t)offset + (uint32_t)length <= STORAGE_BYTES);
    return active_storage + offset;
}
static GLboolean glUnmapBuffer(GLenum target) { assert(target == GL_COPY_WRITE_BUFFER); return 1; }
static void glDeleteSync(GLsync sync) { (void)sync; }
static GLsync glFenceSync(GLenum condition, GLbitfield flags) {
    (void)condition; (void)flags; ++n_fence; return (GLsync)(uintptr_t)(n_fence + 1u);
}
static GLenum glClientWaitSync(GLsync sync, GLbitfield flags, GLuint64 timeout) {
    (void)sync; (void)flags; (void)timeout; return 0;
}
static void glBindBufferRange(GLenum target, GLuint index, GLuint buffer, GLintptr offset, GLsizeiptr size) {
    assert(target == GL_UNIFORM_BUFFER && offset >= 0 && size > 0);
    ++n_bind_range;
    if (worker) {
        assert(queue_n < 512);
        queue[queue_n].index = index; queue[queue_n].buffer = buffer;
        queue[queue_n].off = (uint32_t)offset; queue[queue_n].size = (uint32_t)size;
        queue[queue_n].base = active_storage; ++queue_n; return;
    }
    apply_range(index, buffer, (uint32_t)offset, (uint32_t)size, active_storage);
}
struct held_leave { gl_ring *ring; uint32_t chunk; };
enum { HELD_LEAVES = RING_CHUNKS + 8 };
static int hold_ring_fences;
static struct held_leave held_leave[HELD_LEAVES];
static uint32_t held_leave_n;
#include "ring.h"
static void use_program(unsigned id) { programs = (int)id; }
static void pattern(uint8_t *dst, uint32_t n, uint32_t seed) {
    for (uint32_t i = 0; i < n; ++i) dst[i] = (uint8_t)(seed * 131u + i * 17u + 3u);
}
static void open_ring(int persistent, GLuint name, uint8_t *storage, uint32_t chunk) {
    flush_queue();
    memset(&G, 0, sizeof G);
    memset(bound, 0, sizeof bound);
    memset(storage, 0xA5, STORAGE_BYTES);
    active_storage = storage;
    G.uniforms.name = name;
    G.uniforms.ptr = persistent ? storage : NULL;
    G.uniforms.align = 16;
    G.uniforms.chunk_size = chunk;
    G.uniforms.chunks = RING_CHUNKS;
    G.uniforms.size = RING_CHUNKS * chunk;
    assert(RING_CHUNKS * chunk <= STORAGE_BYTES);
}
static void upload(int slot, const void *data, uint32_t size) {
    unsigned before = n_bind_range;
    upload_block(slot, data, size);
    if (n_bind_range == before) ++n_skip_calls;
}
static void draw(int slot, const void *data, uint32_t size) {
    flush_queue();
    assert(bound[slot].live && bound[slot].size == size && bound[slot].name == G.uniforms.name);
    assert(bound[slot].base && !memcmp(bound[slot].base + bound[slot].off, data, size));
    ++n_draws;
}
int main(void) {
    uint8_t block[SLOT_BYTES + 64], other[SLOT_BYTES + 64], port[128], route[2640];
    unsigned total_binds = 0, total_skips = 0;
    for (int persistent = 1; persistent >= 0; --persistent) {
        /* Port block stays put while the VS and PS blocks change, across program ids. */
        open_ring(persistent, 1, storage_a, 8192);
        n_bind_range = n_skip_calls = n_fence = n_draws = 0;
        pattern(port, 112, 9);
        uint32_t port_off = 0;
        /* 30 draws of 64+48+112 stay inside one 8192-byte chunk, so a hit keeps the port range. */
        for (int i = 0; i < 30; ++i) {
            use_program((unsigned)i);
            pattern(block, 64, (uint32_t)i + 20u);
            upload(0, block, 64); draw(0, block, 64);
            upload(1, block, 48); draw(1, block, 48);
            upload(3, port, 112);
            if (i == 0) { flush_queue(); port_off = bound[3].off; }
#if !NEGATIVE
            else { flush_queue(); assert(bound[3].off == port_off && bound[3].size == 112); }
#endif
            draw(3, port, 112);
        }
        assert(n_fence == 0);
#if NEGATIVE
        assert(n_bind_range == 90);
#else
        assert(n_bind_range == 61); /* 30 VS + 30 PS + one port */
        assert(n_skip_calls == 29);
#endif
        total_binds += n_bind_range; total_skips += n_skip_calls;
        /* Changing VS data fills the ring. A wrap drops every slot, then the same port bytes bind again. */
        open_ring(persistent, 1, storage_a, 8192);
        pattern(port, 112, 9);
        unsigned port_moves = 0;
        port_off = 0xffffffffu;
        for (int i = 0; i < 80; ++i) {
            pattern(block, 3000, (uint32_t)i + 80u);
            upload(0, block, 3000); draw(0, block, 3000);
            upload(3, port, 112);
            flush_queue();
            if (bound[3].off != port_off) { ++port_moves; port_off = bound[3].off; }
            draw(3, port, 112);
        }
        assert(n_fence > 0);
#if NEGATIVE
        assert(port_moves == 80);
#else
        assert(port_moves > 1 && port_moves < 80);
#endif

        /* One-byte and size changes, other slots untouched. */
        open_ring(persistent, 1, storage_a, 8192);
        pattern(block, 64, 4); upload(0, block, 64); draw(0, block, 64);
        uint32_t keep = 0; flush_queue(); keep = bound[0].off;
        pattern(other, 64, 5); upload(1, other, 64); draw(1, other, 64);
        flush_queue(); assert(bound[0].off == keep);
        block[63] ^= 1u; upload(0, block, 64); draw(0, block, 64);
        flush_queue(); assert(bound[0].off != keep);
        pattern(block, 96, 4); upload(0, block, 96); draw(0, block, 96);
        flush_queue(); assert(bound[0].size == 96);

        /* Exact 4096 is cached. 4097 is not (slot capacity). */
        open_ring(persistent, 1, storage_a, 8192);
        n_bind_range = 0;
        pattern(block, SLOT_BYTES, 8);
        upload(1, block, SLOT_BYTES); upload(1, block, SLOT_BYTES); draw(1, block, SLOT_BYTES);
#if NEGATIVE
        assert(n_bind_range == 2);
#else
        assert(n_bind_range == 1);
#endif
        pattern(block, SLOT_BYTES + 1u, 8);
        n_bind_range = 0;
        upload(1, block, SLOT_BYTES + 1u); upload(1, block, SLOT_BYTES + 1u); draw(1, block, SLOT_BYTES + 1u);
        assert(n_bind_range == 2);
        assert(G.last_block_size[1] == 0);

        /* Route-sized overlay on slot 0 must replace the VS binding, then the VS bytes come back. */
        open_ring(persistent, 1, storage_a, 8192);
        pattern(block, 480, 2); upload(0, block, 480); draw(0, block, 480);
        pattern(route, sizeof route, 70); upload(0, route, sizeof route); draw(0, route, sizeof route);
        upload(0, block, 480); draw(0, block, 480);
        upload(0, route, sizeof route); draw(0, route, sizeof route);
#if !NEGATIVE
        n_bind_range = 0; upload(0, route, sizeof route); assert(n_bind_range == 0);
#endif
        draw(0, route, sizeof route);

        /* Program id and the present frame serial are not part of the key. frames_close does not clear it. */
        open_ring(persistent, 1, storage_a, 8192);
        pattern(block, 32, 11); upload(2, block, 32); draw(2, block, 32);
        use_program(5);
        ++frame_serial;
        n_bind_range = 0; upload(2, block, 32);
#if !NEGATIVE
        assert(n_bind_range == 0);
#endif
        draw(2, block, 32);

        /* Failed oversize upload does not clear a live cache or move the binding. */
        open_ring(persistent, 1, storage_a, 256);
        pattern(block, 32, 12); upload(0, block, 32); draw(0, block, 32);
        flush_queue(); uint32_t off = bound[0].off; unsigned sz = G.last_block_size[0];
        n_bind_range = 0;
        pattern(other, 257, 13); upload(0, other, 257); /* aligned size exceeds the 256-byte chunk */
        assert(n_bind_range == 0);
        assert(G.last_block_size[0] == sz);
        draw(0, block, 32);
        flush_queue(); assert(bound[0].off == off);
#if !NEGATIVE
        n_bind_range = 0; upload(0, block, 32); assert(n_bind_range == 0);
#endif
        draw(0, block, 32);

        /* Mapped allocation failure leaves the previous range in place and does not store the new bytes. */
        if (!persistent) {
            open_ring(0, 1, storage_a, 256);
            pattern(block, 32, 14); upload(0, block, 32); draw(0, block, 32);
            map_fail = 1; pattern(other, 32, 15); n_bind_range = 0; upload(0, other, 32); map_fail = 0;
            assert(n_bind_range == 0 && n_map_fail >= 1);
            assert(G.last_block_size[0] == 32);
            draw(0, block, 32);
            upload(0, other, 32); draw(0, other, 32);
            /* Failure after a wrap still clears the byte cache (the chunk advanced) but does not bind. */
            open_ring(0, 1, storage_a, 16);
            pattern(block, 16, 16); upload(1, block, 16); draw(1, block, 16);
            map_fail = 1; pattern(other, 16, 17); upload(0, other, 16); map_fail = 0;
            assert(G.last_block_size[0] == 0 && G.last_block_size[1] == 0);
            draw(1, block, 16);
            upload(0, other, 16); draw(0, other, 16);
        }

        /* Two laps of the same chunk in one frame. Fences are already signaled, so reuse is immediate.
           The byte cache must not serve a slot whose storage was overwritten. */
        open_ring(persistent, 1, storage_a, 32);
        pattern(block, 16, 21); upload(0, block, 16); draw(0, block, 16);
        flush_queue(); uint32_t first = bound[0].off; uint8_t saved[16];
        memcpy(saved, bound[0].base + first, 16);
        unsigned laps = 0;
        for (unsigned n = 0; n < 4000u && laps < 2u; ++n) {
            pattern(other, 16, 1000u + n);
            upload(1, other, 16);
            flush_queue();
            if (memcmp(active_storage + first, saved, 16) != 0) {
                ++laps;
                assert(G.last_block_size[0] == 0);
                memcpy(saved, active_storage + first, 16);
            }
        }
        assert(laps == 2);
        pattern(block, 16, 21); upload(0, block, 16); draw(0, block, 16);
        flush_queue(); assert(memcmp(bound[0].base + bound[0].off, block, 16) == 0);

        /* Device recreate: shutdown/init zero G, then a new buffer name. The same bytes must upload. */
        open_ring(persistent, 1, storage_a, 8192);
        pattern(block, 48, 30); upload(3, block, 48); draw(3, block, 48);
        open_ring(persistent, 2, storage_b, 8192);
        n_bind_range = 0; upload(3, block, 48);
        assert(n_bind_range == 1);
        draw(3, block, 48);
        flush_queue(); assert(bound[3].name == 2 && bound[3].base == storage_b);

        /* Submit worker queues the range. Hits are not queued. Settled draws match the inline path. */
        for (worker = 0; worker < 2; ++worker) {
            open_ring(persistent, 1, storage_a, 8192);
            n_bind_range = n_skip_calls = 0;
            pattern(port, 112, 40);
            for (int i = 0; i < 10; ++i) {
                pattern(block, 64, (uint32_t)i + 50u);
                upload(0, block, 64); draw(0, block, 64);
                upload(3, port, 112); draw(3, port, 112);
            }
#if NEGATIVE
            assert(n_bind_range == 20 && queue_n == 0);
#else
            assert(n_bind_range == 11 && queue_n == 0);
#endif
        }
        worker = 0;
    }
    printf("RESULT negative=%d in_chunk_binds=%u in_chunk_skips=%u draws=%u maps=%u map_fails=%u fences=%u\n",
#if NEGATIVE
        1,
#else
        0,
#endif
        total_binds, total_skips, n_draws, n_map, n_map_fail, n_fence);
    puts("PASS gles uniform cache");
    return 0;
}
'''


def _source():
    return GLES.read_text(encoding="utf-8")


def _body(text, signature):
    return function(text, signature)


class GlesUniformCacheTest(unittest.TestCase):
    def test_source_contract(self):
        text = _source()
        upload = _body(text, "static void upload_block(")
        ring = _body(text, "static int ring_next_chunk(")
        put = _body(text, "static uint32_t ring_take(") + _body(text, "static uint32_t ring_put_ordered(")
        self.assertEqual(text.count("glBindBufferRange("), 2)
        self.assertIn("glBindBufferRange(", upload)
        self.assertIn("memcmp(G.last_block[binding], data, size)", upload)
        self.assertNotIn("hash", upload.lower())
        hit = upload.index("memcmp(")
        put_at = upload.index("ring_put(")
        fail = upload.index("UINT32_MAX")
        store = upload.index("memcpy(G.last_block[binding]")
        self.assertLess(hit, put_at)
        self.assertLess(put_at, fail)
        self.assertLess(fail, store)
        self.assertIn("memset(G.last_block_size, 0, sizeof G.last_block_size)", ring)
        self.assertLess(put.index("ring_next_chunk(r)"), put.index("memcpy"))
        draw = _body(text, "static void gl_draw(")
        gamma = _body(text, "static int gamma_present(")
        blit = _body(text, "static int gl_blit(")
        route = _body(text, "static void route_present(")
        present = _body(text, "static void gl_present(")
        frames = _body(text, "static void frames_close(")
        init = _body(text, "static int gl_init(")
        shutdown = _body(text, "static void gl_shutdown(")
        for body in (gamma, blit, present, frames):
            self.assertNotIn("glBindBufferRange", body)
            self.assertNotIn("last_block", body)
        self.assertNotIn("upload_block", gamma)
        self.assertNotIn("upload_block", blit)
        self.assertIn("upload_block(0, b, sizeof *b)", route)
        for slot in ("upload_shader_block(d, p, draw->vs, 0)", "upload_shader_block(d, p, draw->ps, 1)", "upload_block(2,", "upload_block(3,"):
            self.assertIn(slot, draw)
        self.assertIn("memset(&G, 0, sizeof G)", init)
        self.assertIn("memset(&G, 0, sizeof G)", shutdown)
        self.assertNotIn("getenv", upload)
        self.assertNotIn("last_block", frames)
        # glUseProgram in a draw must not drop the range cache; indexed bindings outlive the program.
        use = draw.index("glUseProgram")
        self.assertLess(use, draw.index("upload_shader_block(d, p, draw->vs, 0)"))
        self.assertNotIn("last_block", draw)

    def test_extracted_cache_and_negative_control(self):
        text = _source()
        chunks = int(re.search(r"RING_CHUNKS = (\d+)", text).group(1))
        slots, slot_bytes = (int(n) for n in re.search(
            r"last_block\[(\d+)\]\[(\d+)\]", text).groups())
        upload = _body(text, "static void upload_block(")
        negative = upload.replace(
            "    if (size <= sizeof G.last_block[0] && size == G.last_block_size[binding] && !memcmp(G.last_block[binding], data, size)) return;\n",
            "",
            1)
        self.assertNotEqual(upload, negative)
        self.assertNotIn("memcmp", negative)
        ring = (_body(text, "static int ring_leave_held(")
                + _body(text, "static int ring_next_chunk(")
                + _body(text, "static uint32_t ring_take(")
                + _body(text, "static uint32_t ring_put_ordered(")
                + _body(text, "static uint32_t ring_put("))
        harness = (HARNESS.replace("/*CHUNKS*/", str(chunks))
                   .replace("/*SLOTS*/", str(slots))
                   .replace("/*SLOT_BYTES*/", str(slot_bytes)))
        scratch = ROOT / "build" / "complaints-20261130" / "uniform-cache"
        scratch.mkdir(parents=True, exist_ok=True)
        reports = []
        for name, body, flags in (
            ("gles_uniform_cache", upload, ()),
            ("gles_uniform_cache_old", negative, ("/DNEGATIVE=1",)),
        ):
            (scratch / (name + ".c")).write_text(harness, encoding="utf-8")
            (scratch / (name + "-ring.h")).write_text(ring + body, encoding="utf-8")
            # Keep the inline fence path here; the worker's frame watermark has a separate probe.
            compile_probe(name, harness, {"ring.h": ring + body}, extra_flags=flags + ("/DHOMM5_LEGACY_UI",))
            result = (ROOT / "build" / "tests" / name / "probe.exe")
            self.assertTrue(result.is_file())
            # compile_probe already executed the probe. Re-run to capture the RESULT line.
            import subprocess
            ran = subprocess.run([str(result)], text=True, capture_output=True, timeout=30)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
            reports.append(ran.stdout.strip())
            (scratch / (name + ".txt")).write_text(ran.stdout, encoding="utf-8")
        cached, old = reports
        self.assertIn("negative=0", cached)
        self.assertIn("negative=1", old)

        def field(line, key):
            return int(re.search(key + r"=(\d+)", line).group(1))

        self.assertLess(field(cached, "in_chunk_binds"), field(old, "in_chunk_binds"))
        self.assertGreater(field(cached, "in_chunk_skips"), 0)
        self.assertEqual(field(old, "in_chunk_skips"), 0)
        self.assertEqual(field(cached, "draws"), field(old, "draws"))
        self.assertLess(field(cached, "maps"), field(old, "maps"))
        (scratch / "result.txt").write_text(cached + "\n" + old + "\n", encoding="utf-8")


if __name__ == "__main__":
    unittest.main()
