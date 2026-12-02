"""GLES 3.1 base vertex: production helpers, draw choice, submit worker, stream fence.

Extracts the real shift/setup/draw/rebase-admission/ring code. A mutated copy of the
entry test or the worker is the negative control. Huge counts must fail before a read.
"""
import unittest
from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe

GLES = ROOT / "android" / "render" / "h5r_gles.c"
HEADER = ROOT / "android" / "render" / "h5r_gles_basevertex.h"
SUBMIT = ROOT / "android" / "render" / "h5r_gles_submit.h"


def _between(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i)]


class GlesBaseVertexTests(unittest.TestCase):
    def test_rebase_bounds_before_read_and_checked_offset(self):
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "h5r_gles_basevertex.h"
int main(void) {
    int out32 = 0;
    uint16_t s[4] = {1, 2, 65535, 0};
    uint8_t dst[32];
    assert(h5r_rebase_indices(s, 0, 2, 3, dst, sizeof dst, &out32) && !out32);
    assert(((uint16_t *)dst)[0] == 4 && ((uint16_t *)dst)[1] == 5);
    assert(h5r_rebase_indices(s, 0, 3, 1, dst, sizeof dst, &out32) && out32);
    assert(((uint32_t *)dst)[0] == 2 && ((uint32_t *)dst)[2] == 65536u);
    uint32_t u[2] = {5, 1};
    assert(h5r_rebase_indices(u, 1, 2, -1, dst, sizeof dst, &out32) && out32);
    assert(((uint32_t *)dst)[0] == 4 && ((uint32_t *)dst)[1] == 0);
    assert(!h5r_rebase_indices(s, 0, 2, -2, dst, sizeof dst, &out32));
    assert(h5r_rebase_indices(NULL, 0, 0, 0, NULL, 0, &out32) && !out32);
    /* Huge count, tiny destination: must return before touching src or dst. */
    assert(!h5r_rebase_indices((void *)1, 0, 0xFFFFFFFFu, 1, (void *)1, 1, &out32));
    assert(!h5r_rebase_indices((void *)1, 0, 0x80000000u, 1, (void *)1, 4, &out32));
    assert(!h5r_rebase_indices((void *)1, 1, 0xFFFFFFFFu, 0, (void *)1, 1, &out32));
    uintptr_t at = 1;
    assert(h5r_base_attrib_offset(200, 32, -2, &at) && at == 136);
    assert(!h5r_base_attrib_offset(32, 16, -3, &at) && at == 136);
    /* uint32 stride times int32 base fits in int64; the add is what overflows. */
    assert(h5r_base_attrib_offset(0, 0xFFFFFFFFu, 2147483647, &at));
    assert(!h5r_base_attrib_offset(INT64_MAX - 10, 100, 1, &at));
    assert(!h5r_base_attrib_offset(INT64_MAX, 1, 1, &at));
    assert(!h5r_base_attrib_offset(INT64_MIN, 1, -1, &at));
    puts("PASS rebase bounds and checked attribute offset");
    return 0;
}
'''
        compile_probe("gles-base-rebase", harness, {"h5r_gles_basevertex.h": HEADER.read_text(encoding="utf-8")})

    def test_real_shift_setup_and_draw_entry(self):
        src = GLES.read_text(encoding="utf-8")
        verts = (
            function(src, "static int gl_vertex_format(")
            + function(src, "static int attr_binding(")
            + function(src, "static int base_shift_ok(")
            + function(src, "static void setup_vertices(")
        )
        choose = _between(src, "    int32_t shift = 0;", "    if (draw->up_indices && !rebase)")
        issue = _between(
            src,
            "            const void *at = (const void *)(offset + (uintptr_t)part * per * isize);",
            "        }\n    } else {",
        )
        self.assertIn("glDrawElementsBaseVertex", issue)
        self.assertIn("h5q_draw_base_fn = G.draw_base", issue)
        self.assertIn("held_fence_flush();", src[src.index("static void gl_draw("):src.index("static int gl_blit(")])
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef unsigned GLenum;
typedef unsigned GLuint;
typedef int GLint;
typedef int GLsizei;
typedef unsigned char GLboolean;
typedef intptr_t GLintptr;
#define GL_FLOAT 0x1406u
#define GL_FALSE 0
#define GL_TRUE 1
#define GL_UNSIGNED_BYTE 0x1401u
#define GL_SHORT 0x1402u
#define GL_UNSIGNED_SHORT 0x1403u
#define GL_UNSIGNED_INT_2_10_10_10_REV 0x8368u
#define GL_INT_2_10_10_10_REV 0x8D9Fu
#define GL_HALF_FLOAT 0x140Bu
#define GL_ARRAY_BUFFER 0x8892u
#define H5R_FF_INPUTS 1u
#define AUDIT_GL(op, name, amount, call) do { (void)(name); (void)(amount); call; } while (0)
typedef struct { uint32_t input_mask; } h5r_lib_shader;
typedef struct { unsigned char stream, type; unsigned short offset; } d3d_vertex_element;
typedef struct { void *backend; } h5r_buffer;
typedef struct { GLuint name; } gl_buf;
typedef struct { void *streams[16]; uint32_t stream_stride[16], stream_offset[16]; } h5r_state;
typedef struct { h5r_state st; } h5r_device;
typedef struct {
    h5r_lib_shader *vs; int indexed; int32_t base_vertex;
    const void *up_vertices; uint32_t up_stride;
} h5r_draw;
typedef void (*h5r_draw_base_fn)(GLenum, GLsizei, GLenum, const void *, GLint);
static struct {
    struct { GLuint name; } stream;
    h5r_draw_base_fn draw_base;
    uint32_t enabled_attribs;
    struct { GLuint buf; GLint size; GLenum type; GLboolean norm; GLsizei stride; uintptr_t offset; } attr[16];
} G;
static h5r_draw_base_fn h5q_draw_base_fn;
static d3d_vertex_element elem0, elem1;
static int use0 = 1, use1;
static unsigned pointer_calls, enable_calls, base_calls, elem_calls;
static GLint seen_base;
static const d3d_vertex_element *h5r_input_element(h5r_device *d, const h5r_lib_shader *vs, uint32_t loc) {
    (void)d; (void)vs;
    if (loc == 0 && use0) return &elem0;
    if (loc == 1 && use1) return &elem1;
    return NULL;
}
static void buf_mark_used(gl_buf *g) { (void)g; }
static void glBindBuffer(GLenum t, GLuint n) { (void)t; (void)n; }
static void glVertexAttribPointer(GLuint loc, GLint size, GLenum type, GLboolean norm, GLsizei stride, const void *off) {
    (void)loc; (void)size; (void)type; (void)norm; (void)stride; ++pointer_calls; G.attr[loc].offset = (uintptr_t)off;
}
static void glEnableVertexAttribArray(GLuint loc) { (void)loc; ++enable_calls; }
static void glDisableVertexAttribArray(GLuint loc) { (void)loc; }
static void glVertexAttrib4f(GLuint loc, float a, float b, float c, float d) { (void)loc; (void)a; (void)b; (void)c; (void)d; }
#include "h5r_gles_basevertex.h"
static void glDrawElements(GLenum m, GLsizei n, GLenum t, const void *p) { (void)m; (void)n; (void)t; (void)p; ++elem_calls; }
static void glDrawElementsBaseVertex(GLenum m, GLsizei n, GLenum t, const void *p, GLint base) {
    (void)m; (void)n; (void)t; (void)p; ++base_calls; seen_base = base;
}
#include "verts.h"
static void choose(h5r_device *d, const h5r_draw *draw, uint32_t up, int32_t *shift_out, int *rebase_out) {
CHOOSE
    *shift_out = shift; *rebase_out = rebase;
}
static void issue_one(GLenum prim, uint32_t per, GLenum type, uintptr_t offset, int part, uint32_t isize, int32_t base, int32_t shift) {
ISSUE
}
int main(void) {
    elem0.stream = 0; elem0.type = 3; elem0.offset = 200;
    h5r_lib_shader vs = {1u};
    h5r_draw draw; memset(&draw, 0, sizeof draw);
    draw.vs = &vs; draw.indexed = 1; draw.base_vertex = -2; draw.up_stride = 32; draw.up_vertices = &draw;
    h5r_device dev; memset(&dev, 0, sizeof dev);
    int32_t shift = 99; int rebase = 99;
    G.draw_base = NULL;
    choose(&dev, &draw, 16, &shift, &rebase);
    assert(shift == -2 && !rebase);
    setup_vertices(&dev, &draw, shift, 16);
    assert(pointer_calls == 1 && G.attr[0].offset == (uintptr_t)(16 + 200 - 64));
    unsigned calls = pointer_calls;
    setup_vertices(&dev, &draw, shift, 16);
    assert(pointer_calls == calls);
    draw.base_vertex = -8;
    choose(&dev, &draw, 16, &shift, &rebase);
    assert(shift == 0 && rebase == 1);
    use1 = 1; elem1.stream = 0; elem1.type = 3; elem1.offset = 0;
    vs.input_mask = 3u; draw.base_vertex = -1;
    choose(&dev, &draw, 0, &shift, &rebase);
    assert(rebase == 1 && shift == 0);
    G.draw_base = (h5r_draw_base_fn)1;
    draw.base_vertex = -8;
    choose(&dev, &draw, 16, &shift, &rebase);
    assert(shift == 0 && rebase == 0);
    issue_one(4, 3, 0x1403, 32, 0, 2, -8, 0);
    assert(base_calls == 1 && seen_base == -8 && h5q_draw_base_fn == G.draw_base && elem_calls == 0);
    issue_one(4, 3, 0x1403, 32, 0, 2, 0, 0);
    assert(elem_calls == 1 && base_calls == 1);
    puts("PASS real shift, setup cache and draw entry");
    return 0;
}
'''.replace("CHOOSE", choose).replace("ISSUE", issue)
        compile_probe("gles-base-draw", harness, {"verts.h": verts, "h5r_gles_basevertex.h": HEADER.read_text(encoding="utf-8")})

    def test_worker_holds_the_call_until_run_and_mutation_names_the_symbol(self):
        header = SUBMIT.read_text(encoding="utf-8")
        start = header.index("/* The worker calls the function pointer")
        wrap = header[start:header.index("\n\ntypedef struct", start)]
        self.assertIn("if (p->fn) p->fn(", wrap)
        self.assertNotIn("glDrawElementsBaseVertex(p->", wrap)
        self.assertNotIn("glDrawElementsBaseVertex(mode", wrap)
        bad = wrap.replace(
            "if (p->fn) p->fn(p->mode, p->count, p->type, p->indices, p->basevertex);",
            "glDrawElementsBaseVertex(p->mode, p->count, p->type, p->indices, p->basevertex);",
        ).replace(
            "fn(mode, count, type, indices, basevertex);",
            "glDrawElementsBaseVertex(mode, count, type, indices, basevertex);",
        )
        self.assertNotEqual(wrap, bad)
        common = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
typedef unsigned GLenum;
typedef int GLint;
typedef int GLsizei;
#define GL_APIENTRY
#include "h5r_gles_basevertex.h"
static int h5q_active;
static void (*begun_run)(void *);
static unsigned char begun[128];
static void *h5q_begin(void (*run)(void *), size_t bytes) {
    assert(bytes <= sizeof begun); begun_run = run; return begun;
}
static void h5q_end(void *p, int reply) { (void)p; (void)reply; }
static unsigned symbol_calls, fn_calls;
static GLint seen_base;
void glDrawElementsBaseVertex(GLenum m, GLsizei n, GLenum t, const void *p, GLint b) {
    (void)m; (void)n; (void)t; (void)p; ++symbol_calls; seen_base = b;
}
static void fake_fn(GLenum m, GLsizei n, GLenum t, const void *p, GLint b) {
    (void)m; (void)n; (void)t; (void)p; ++fn_calls; seen_base = b;
}
#include "wrap.h"
int main(void) {
    h5q_draw_base_fn = fake_fn;
    h5q_active = 1;
    h5q_glDrawElementsBaseVertex(4, 3, 0x1403, (void *)8, -2);
    assert(fn_calls == 0 && symbol_calls == 0 && begun_run);
    begun_run(begun);
    assert(fn_calls == FN_RUN && symbol_calls == SYMBOL && seen_base == -2);
    h5q_active = 0; fn_calls = 0; symbol_calls = 0;
    h5q_glDrawElementsBaseVertex(4, 1, 0x1405, (void *)8, 7);
    assert(fn_calls == FN_IDLE && symbol_calls == SYM_IDLE && seen_base == 7);
    h5q_draw_base_fn = NULL; fn_calls = symbol_calls = 0;
    h5q_glDrawElementsBaseVertex(4, 1, 0x1405, (void *)8, 1);
    assert(fn_calls == 0 && symbol_calls == 0);
    puts("PASS worker enqueue");
    return 0;
}
'''
        bh = HEADER.read_text(encoding="utf-8")
        compile_probe("gles-base-queue", common.replace("SYMBOL", "0").replace("FN_RUN", "1").replace("FN_IDLE", "1").replace("SYM_IDLE", "0"),
                      {"h5r_gles_basevertex.h": bh, "wrap.h": wrap})
        compile_probe("gles-base-queue-symbol", common.replace("SYMBOL", "1").replace("FN_RUN", "0").replace("FN_IDLE", "0").replace("SYM_IDLE", "1"),
                      {"h5r_gles_basevertex.h": bh, "wrap.h": bad})

    def test_minor_gate_and_mutated_entry(self):
        header = HEADER.read_text(encoding="utf-8")
        pick = function(header, "static h5r_draw_base_fn h5r_pick_draw_base(")
        mut = pick.replace("h5r_pick_draw_base(", "h5r_pick_draw_base_mut(", 1).replace(
            "int gles_minor,",
            "int gles_minor,",
        ).replace(
            "if (gles_minor >= 2 && core_ptr) return core_ptr;",
            "if (core_ptr) return core_ptr;",
        )
        mut = mut.replace("{\n", "{\n    (void)gles_minor;\n", 1)
        self.assertNotEqual(pick, mut)
        harness = r'''
#include <assert.h>
#include <stdio.h>
#define GL_APIENTRY
static void core_fn(unsigned m, int n, unsigned t, const void *p, int b) { (void)m;(void)n;(void)t;(void)p;(void)b; }
static void ext_fn(unsigned m, int n, unsigned t, const void *p, int b) { (void)m;(void)n;(void)t;(void)p;(void)b; }
#include "h5r_gles_basevertex.h"
#include "mut.h"
int main(void) {
    assert(h5r_pick_draw_base(1, 0, 0, core_fn, ext_fn, ext_fn, 0) == 0);
    assert(h5r_pick_draw_base_mut(1, 0, 0, core_fn, ext_fn, ext_fn, 0) == core_fn);
    assert(h5r_pick_draw_base(2, 0, 0, core_fn, NULL, NULL, 0) == core_fn);
    assert(h5r_pick_draw_base(1, 1, 0, core_fn, ext_fn, NULL, 0) == ext_fn);
    assert(h5r_pick_draw_base(1, 0, 1, NULL, NULL, ext_fn, 0) == ext_fn);
    assert(h5r_pick_draw_base(2, 1, 1, core_fn, ext_fn, ext_fn, 1) == 0);
    assert(h5r_pick_draw_base(2, 0, 0, NULL, NULL, NULL, 0) == 0);
    puts("PASS minor gate");
    return 0;
}
'''
        compile_probe("gles-base-pick", harness, {"h5r_gles_basevertex.h": header, "mut.h": mut})

    def test_part_scratch_rejects_before_a_read(self):
        src = GLES.read_text(encoding="utf-8")
        body = _between(src, "                int range_ok = isize", "                int out32 = 0;")
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
static unsigned scratch_asks;
static void *base_scratch_get(unsigned bytes) { (void)bytes; ++scratch_asks; return (void *)16; }
static int admit(unsigned per, unsigned isize, int part, const unsigned char *cpu, unsigned long long cpu_bytes) {
BODY
    return scratch != 0;
}
int main(void) {
    assert(!admit(0x40000000u, 2, 0, (const unsigned char *)1, 1) && scratch_asks == 0);
    assert(!admit(4, 2, 1, (const unsigned char *)1, 8) && scratch_asks == 0);
    assert(admit(4, 2, 0, (const unsigned char *)1, 8) && scratch_asks == 1);
    puts("PASS part scratch bound");
    return 0;
}
'''.replace("BODY", body)
        compile_probe("gles-base-scratch", harness, {})

    def _ring(self, mutated):
        src = GLES.read_text(encoding="utf-8")
        live = _between(src, "static int hold_ring_fences;", "static uint8_t *base_scratch;")
        live = live.replace("static int hold_ring_fences;", "int hold_ring_fences;", 1)
        if mutated:
            live = live.replace("int deferred = ring_leave_held(r, chunk, next);", "int deferred = 0;", 1)
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef unsigned GLenum;
typedef unsigned GLuint;
typedef unsigned GLbitfield;
typedef intptr_t GLintptr;
typedef ptrdiff_t GLsizeiptr;
typedef uint64_t GLuint64;
typedef struct GLSync *GLsync;
enum { RING_CHUNKS = 16 };
enum { GL_COPY_WRITE_BUFFER = 1, GL_MAP_WRITE_BIT = 2, GL_MAP_UNSYNCHRONIZED_BIT = 16 };
enum { GL_SYNC_GPU_COMMANDS_COMPLETE = 1, GL_SYNC_FLUSH_COMMANDS_BIT = 2, GL_TIMEOUT_EXPIRED = 3 };
#define AUDIT_GL(op, name, amount, call) do { (void)(name); (void)(amount); call; } while (0)
#define AUDIT_GL_RESULT(type, op, name, amount, call) (call)
typedef struct gl_ring {
    GLuint name; GLenum target;
    uint32_t size, used, align, chunk_size, chunk, chunks;
    uint8_t *ptr;
    GLsync fence[RING_CHUNKS];
} gl_ring;
static struct {
    gl_ring stream, ib, uniforms;
    uint64_t ib_epoch[RING_CHUNKS];
    uint32_t last_block_size[4];
} G;
static void void_blocking_begin(void) {}
static void void_blocking_end(void) {}
static const char *ev[8];
static int nev;
static void glDeleteSync(GLsync s) { (void)s; }
static GLsync glFenceSync(GLenum c, GLbitfield f) { (void)c; (void)f; ev[nev++] = "fence"; return (GLsync)(uintptr_t)nev; }
static GLenum glClientWaitSync(GLsync s, GLbitfield f, GLuint64 t) { (void)s;(void)f;(void)t; return 0; }
static void glBindBuffer(GLenum t, GLuint n) { (void)t;(void)n; }
static void *glMapBufferRange(GLenum t, GLintptr o, GLsizeiptr n, GLbitfield a) { (void)t;(void)o;(void)n;(void)a; return NULL; }
static int glUnmapBuffer(GLenum t) { (void)t; return 1; }
#include "live.h"
int main(void) {
    static uint8_t mem[512];
    G.stream.ptr = mem; G.stream.align = 4; G.stream.chunk_size = 64; G.stream.chunks = 8;
    G.stream.used = 48; G.stream.chunk = 0;
    hold_ring_fences = 1;
    uint8_t bytes[32];
    memset(bytes, 1, sizeof bytes);
    assert(ring_put(&G.stream, bytes, 8) != 0xFFFFFFFFu);
    assert(ring_put(&G.stream, bytes, 32) != 0xFFFFFFFFu);
    assert(nev == EARLY);
    ev[nev++] = "draw";
    held_fence_flush();
    assert(nev == 2);
    assert(ev[0][0] == FIRST && ev[1][0] == SECOND);
    assert(G.stream.fence[0] != 0);
    assert(!hold_ring_fences);
    nev = 0; hold_ring_fences = 1; G.stream.chunk = 0; G.stream.used = 0;
    memset(G.stream.fence, 0, sizeof G.stream.fence);
    assert(ring_put(&G.stream, bytes, 8) != 0xFFFFFFFFu);
    ev[nev++] = "draw";
    held_fence_flush();
    assert(nev == 1 && ev[0][0] == 'd');
    assert(G.stream.fence[0] == 0);
    EXTRA
    puts("PASS stream fence order");
    return 0;
}
'''
        extra = ""
        if not mutated:
            extra = r'''
    static uint8_t umem[256];
    nev = 0;
    memset(&G.uniforms, 0, sizeof G.uniforms);
    G.uniforms.ptr = umem; G.uniforms.align = 4; G.uniforms.chunk_size = 64; G.uniforms.chunks = 4;
    G.uniforms.used = 40; G.uniforms.chunk = 0;
    hold_ring_fences = 1;
    assert(ring_put(&G.uniforms, bytes, 8) != 0xFFFFFFFFu);
    assert(ring_put(&G.uniforms, bytes, 32) != 0xFFFFFFFFu);
    assert(nev == 0 && G.stream.fence[0] == 0);
    ev[nev++] = "draw";
    ev[nev++] = "part";
    assert(ring_put(&G.uniforms, bytes, 8) != 0xFFFFFFFFu);
    held_fence_flush();
    assert(nev == 3 && ev[0][0] == 'd' && ev[1][0] == 'p' && ev[2][0] == 'f');
    assert(G.uniforms.fence[0] != 0 && G.stream.fence[0] == 0 && !hold_ring_fences);
    /* Wrapping onto a chunk this draw still holds fails instead of fencing early. */
    nev = 0; hold_ring_fences = 1;
    memset(&G.uniforms, 0, sizeof G.uniforms);
    G.uniforms.ptr = umem; G.uniforms.align = 4; G.uniforms.chunk_size = 32; G.uniforms.chunks = 2;
    assert(ring_put(&G.uniforms, bytes, 32) != 0xFFFFFFFFu);
    assert(ring_put(&G.uniforms, bytes, 32) != 0xFFFFFFFFu);
    uint32_t stuck = G.uniforms.chunk;
    assert(ring_put(&G.uniforms, bytes, 32) == 0xFFFFFFFFu);
    assert(G.uniforms.chunk == stuck && stuck == 1 && nev == 0);
    held_fence_flush();
    assert(G.uniforms.fence[0] != 0 && G.uniforms.fence[1] == 0 && !hold_ring_fences);
'''
        if mutated:
            harness = harness.replace("EARLY", "1").replace("FIRST", "'f'").replace("SECOND", "'d'").replace("EXTRA", "")
        else:
            harness = harness.replace("EARLY", "0").replace("FIRST", "'d'").replace("SECOND", "'f'").replace("EXTRA", extra)
        compile_probe("gles-base-fence" + ("-early" if mutated else ""), harness, {"live.h": live})

    def test_stream_fence_covers_the_draw_that_still_reads_the_chunk(self):
        self._ring(False)

    def test_removed_hold_fences_the_vertex_chunk_before_the_draw(self):
        self._ring(True)


if __name__ == "__main__":
    unittest.main()
