"""Execute the startup policy and shader injection without an engine/device build."""
import unittest

from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe


class BlackGuardTest(unittest.TestCase):
    def test_guard_persists_edition_local_marker_only_with_vulkan(self):
        source = (ROOT / 'android/render/h5r_gles.c').read_text()
        production = function(source, 'static void black_guard_switch(')
        compile_probe('gl-black-switch', r'''
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "guard.h"
typedef struct {unsigned frame;} h5r_device;
static struct { h5r_gl_black_guard black_guard; } G;
static int available;
static int black_guard_vulkan_available(void) {return available;}
#define LOGGL(...) ((void)0)
static const char *void_data_dir(void) {return "build/tests/gl-black-switch";}
#include "switch.h"
int main(void) {
    const char *path="build/tests/gl-black-switch/gles-black";
    remove(path);
    h5r_device d={123}; G.black_guard.black_samples=8;
    black_guard_switch(&d);
    assert(G.black_guard.done);
    FILE *f=fopen(path,"r"); assert(!f);
    available=1; black_guard_switch(&d);
    f=fopen(path,"r"); assert(f);
    char reason[256]; assert(fgets(reason,sizeof reason,f)); fclose(f);
    assert(strstr(reason,"black-frame guard:") && strstr(reason,"Vulkan available"));
    return 0;
}
''', {'switch.h': production, 'guard.h': (ROOT / 'android/render/h5r_gl_black_guard.h').read_text()},
            extra_flags=('/wd4505',))

    def test_classifier_and_bounded_present_window(self):
        header = (ROOT / 'android/render/h5r_gl_black_guard.h').read_text()
        compile_probe('gl-black-guard', r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "guard.h"
int main(void) {
    uint8_t rgba[16][4]; memset(rgba, 3, sizeof rgba);
    assert(h5r_gl_pixels_black(rgba));
    for (unsigned i = 0; i < 16; ++i) for (unsigned c = 0; c < 3; ++c) {
        rgba[i][c] = 4; assert(!h5r_gl_pixels_black(rgba)); rgba[i][c] = 3;
    }
    rgba[15][3] = 255; assert(h5r_gl_pixels_black(rgba));
    h5r_gl_black_guard g = {0};
    for (unsigned i = 0; i < 1000; ++i) {
        assert(!h5r_gl_black_due(&g, 0));
        assert(!h5r_gl_black_present(&g, 0, 1));
    }
    assert(!g.started && !g.frames);
    for (unsigned i = 0; i <= 105; ++i) {
        assert(h5r_gl_black_due(&g, 1) == (i % 15 == 0));
        assert(h5r_gl_black_present(&g, 1, 1) == (i == 105));
    }
    assert(g.done && g.black_samples == 8);
    for (unsigned i = 0; i < 1000; ++i) {
        assert(!h5r_gl_black_due(&g, 1));
        assert(!h5r_gl_black_present(&g, 1, 1));
    }
    g = (h5r_gl_black_guard){0};
    unsigned samples = 0;
    for (unsigned i = 0; i < 1000; ++i) {
        samples += (unsigned)h5r_gl_black_due(&g, 1);
        /* Periodic visible frames prevent firing, but never extend the window. */
        assert(!h5r_gl_black_present(&g, 1, i % 90 != 0));
    }
    assert(samples == 40 && g.frames == 600 && g.done);
    g = (h5r_gl_black_guard){0};
    for (unsigned i = 0; i < 180; ++i) {
        unsigned draws = i == 90 ? 0u : 1u;
        assert(!h5r_gl_black_present(&g, draws, 1));
        if (i == 90) assert(g.black_samples == 0);
    }
    assert(g.black_samples == 5);
    puts("PASS black threshold, RGB grid coverage, cadence, reset, no draws, expiry");
    return 0;
}
''', {'guard.h': header})

    def test_late_samples_give_the_same_answers(self):
        """The answer comes some frames after its picture: the same firing, that much later, and the same window."""
        header = (ROOT / 'android/render/h5r_gl_black_guard.h').read_text()
        compile_probe('gl-black-late', r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "guard.h"
static uint32_t seed = 5;
static unsigned next(unsigned n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; }
int main(void) {
    unsigned fired_runs = 0;
    for (unsigned run = 0; run < 4000; ++run) {
        h5r_gl_black_guard was = {0}, now = {0};
        unsigned delay = 1 + next(14), from = next(700), until = from + next(500), empty = next(4) ? 9999 : next(600), at = 0;
        int under_way = 0, answer = -1, was_fired = -1, now_fired = -1;
        for (unsigned i = 0; i < 900; ++i) {
            unsigned draws = i == empty || i < run % 7 ? 0 : 9; int black = i >= from && i < until;
            int late = -1;
            if (under_way && i - at >= delay) { late = answer; under_way = 0; }
            int due = h5r_gl_black_due(&now, draws) && draws;
            if (h5r_gl_black_present(&was, draws, black)) was_fired = (int)i;
            if (h5r_gl_black_late(&now, draws, late)) now_fired = (int)i;
            if (due && !under_way) { under_way = 1; at = i; answer = black; }
            if (i >= 20) assert(was.done == now.done || was_fired >= 0 || now_fired >= 0);
        }
        assert(was.done && now.done);
        /* the last sample's answer may come after the window */
        assert(was_fired < 0 ? now_fired < 0 : now_fired == was_fired + (int)delay || (now_fired < 0 && was_fired + (int)delay >= 600));
        fired_runs += now_fired >= 0;
        assert(!h5r_gl_black_late(&now, 9, 1));
    }
    assert(fired_runs > 500);
    puts("PASS late samples");
    return 0;
}
''', {'guard.h': header})

    def test_probe_never_waits(self):
        """The production callback against a GL that finishes a fence after some polls."""
        source = (ROOT / 'android/render/h5r_gles.c').read_text()
        probe = function(source, 'static void gl_black_probe_run(')
        body = source[source.index('static void gl_present('):]
        self.assertIn('black_waits = gles_pool_marker("black-guard-original");', body)
        self.assertLess(body.index('h5q_begin(gl_black_probe_run'), body.index('h5q_begin(gl_black_read_run'))
        self.assertRegex(body, r'h5q_begin\(gl_black_probe_run, sizeof \*p\);\s*\*p = args;\s*h5q_end\(p, 0\);')      # no reply
        compile_probe('gl-black-probe', r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "guard.h"
typedef unsigned GLuint, GLenum; typedef int GLint, GLsizei; typedef unsigned char GLboolean; typedef struct sync *GLsync;
enum { GL_PACK_ALIGNMENT = 1, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS, GL_PACK_SKIP_PIXELS, GL_WAIT_FAILED, GL_TIMEOUT_EXPIRED, GL_ALREADY_SIGNALED, GL_NO_ERROR = 0,
    GL_READ_FRAMEBUFFER_BINDING = 20, GL_DRAW_FRAMEBUFFER_BINDING, GL_PIXEL_PACK_BUFFER_BINDING, GL_RENDERBUFFER_BINDING, GL_READ_BUFFER, GL_READ_FRAMEBUFFER, GL_DRAW_FRAMEBUFFER,
    GL_PIXEL_PACK_BUFFER, GL_RENDERBUFFER, GL_RGBA, GL_RGBA8, GL_UNSIGNED_BYTE, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_COMPLETE, GL_SCISSOR_TEST, GL_BACK, GL_COLOR_BUFFER_BIT,
    GL_NEAREST, GL_SYNC_GPU_COMMANDS_COMPLETE };
static GLint gl_draw = 7, gl_read = 8, gl_rb = 9, gl_pbo = 10, gl_pack[5] = {0, 4, 11, 12, 13}, gl_read_buffer = 99, gl_scissor = 1;
static int polls, reads, blits, live, refuse, error, black_window; static uint8_t small[16];
static void glGetIntegerv(GLenum n, GLint *v) { *v = n == GL_READ_FRAMEBUFFER_BINDING ? gl_read : n == GL_DRAW_FRAMEBUFFER_BINDING ? gl_draw : n == GL_PIXEL_PACK_BUFFER_BINDING ? gl_pbo :
    n == GL_RENDERBUFFER_BINDING ? gl_rb : n == GL_READ_BUFFER ? gl_read_buffer : gl_pack[n]; }
static GLenum glGetError(void) { int e = error; error = 0; return (GLenum)e; }
static GLenum glClientWaitSync(GLsync s, unsigned flags, uint64_t timeout) { assert(s && !flags && !timeout); return polls-- > 0 ? GL_TIMEOUT_EXPIRED : GL_ALREADY_SIGNALED; }
static void glDeleteSync(GLsync s) { assert(s); --live; }
static GLsync glFenceSync(GLenum c, unsigned f) { assert(c == GL_SYNC_GPU_COMMANDS_COMPLETE && !f && blits % 16 == 0); ++live; return (GLsync)&live; }
static void glBindFramebuffer(GLenum t, GLuint n) { *(t == GL_READ_FRAMEBUFFER ? &gl_read : &gl_draw) = (GLint)n; }
static void glBindBuffer(GLenum t, GLuint n) { assert(t == GL_PIXEL_PACK_BUFFER); gl_pbo = (GLint)n; }
static void glPixelStorei(GLenum n, GLint v) { gl_pack[n] = v; }
static void glReadPixels(int x, int y, int w, int h, GLenum f, GLenum t, void *to) {
    assert(!x && !y && w == 4 && h == 4 && f == GL_RGBA && t == GL_UNSIGNED_BYTE && gl_read == 50 && !gl_pbo && gl_pack[1] == 1 && !gl_pack[2] && !gl_pack[3] && !gl_pack[4]); ++reads;
    for (int i = 0; i < 16; ++i) memset((uint8_t *)to + 4 * i, small[i], 4); }
static void glGenFramebuffers(int n, GLuint *v) { assert(n == 1); *v = 50; } static void glGenRenderbuffers(int n, GLuint *v) { assert(n == 1); *v = 51; }
static void glBindRenderbuffer(GLenum t, GLuint n) { (void)t; gl_rb = (GLint)n; }
static void glRenderbufferStorage(GLenum t, GLenum f, int w, int h) { (void)t; assert(f == GL_RGBA8 && w == 4 && h == 4 && gl_rb == 51); }
static void glFramebufferRenderbuffer(GLenum t, GLenum a, GLenum r, GLuint n) { (void)t; (void)a; (void)r; assert(gl_draw == 50 && n == 51); }
static GLenum glCheckFramebufferStatus(GLenum t) { (void)t; return GL_FRAMEBUFFER_COMPLETE; }
static GLboolean glIsEnabled(GLenum c) { (void)c; return (GLboolean)gl_scissor; } static void glEnable(GLenum c) { (void)c; gl_scissor = 1; } static void glDisable(GLenum c) { (void)c; gl_scissor = 0; }
static void glReadBuffer(GLenum b) { gl_read_buffer = (GLint)b; }
static void glBlitFramebuffer(int x0, int y0, int x1, int y1, int a0, int b0, int a1, int b1, unsigned m, GLenum f) { (void)m; (void)f;
    assert(!gl_read && gl_draw == 50 && !gl_scissor && gl_read_buffer == GL_BACK && x0 >= 20 && x1 <= 820 && y0 >= 10 && y1 <= 410 && x1 == x0 + 1 && y1 == y0 + 1 && a1 == a0 + 1 && b1 == b0 + 1);
    assert(x0 == 20 + 799 * (3 + 8 * a0) / 30 && y0 == 10 + 399 * (3 + 8 * b0) / 30); small[b0 * 4 + a0] = (uint8_t)(black_window ? 0 : 200); ++blits; if (refuse) error = 5; }
static void glDeleteFramebuffers(int n, const GLuint *v) { assert(n == 1 && *v == 50); } static void glDeleteRenderbuffers(int n, const GLuint *v) { assert(n == 1 && *v == 51); }
typedef struct gl_black_probe { int x, y, w, h, start, stop; } gl_black_probe;
static int gl_black_late = -1;
#define atomic_store(p, v) (*(p) = (v))
#include "probe.h"
static void untouched(void) { assert(gl_draw == 7 && gl_read == 8 && gl_rb == 9 && gl_pbo == 10 && gl_pack[1] == 4 && gl_pack[2] == 11 && gl_pack[3] == 12 && gl_pack[4] == 13 && gl_read_buffer == 99 && gl_scissor == 1); }
int main(void) {
    gl_black_probe p = {20, 10, 800, 400, 0, 0};
    gl_black_probe_run(&p); assert(!blits && !live && gl_black_late == -1); untouched();
    for (int round = 0; round < 6; ++round) {
        black_window = round & 1; error = round == 2 ? 3 : 0;   /* an old error of another call is not ours */
        p.start = 1; polls = round * 3; gl_black_probe_run(&p); assert(blits == 16 * (round + 1) && live == 1 && reads == round && gl_black_late == -1); untouched();
        p.start = round & 1;                                    /* due again while one is under way: no second one */
        for (int i = 0; i < round * 3; ++i) { gl_black_probe_run(&p); assert(blits == 16 * (round + 1) && reads == round && gl_black_late == -1); untouched(); }
        p.start = 0; gl_black_probe_run(&p); assert(reads == round + 1 && !live && gl_black_late == (round & 1)); untouched(); gl_black_late = -1;
    }
    p.start = 1; polls = 5; gl_black_probe_run(&p); p.start = 0; p.stop = 1; gl_black_probe_run(&p); assert(!live && gl_black_late == -1 && reads == 6); untouched();
    refuse = 1; p.start = 1; p.stop = 0; gl_black_probe_run(&p); assert(gl_black_late == -2 && !live); untouched();
    gl_black_late = -1; refuse = 0; gl_black_probe_run(&p); assert(gl_black_late == -1 && !live); untouched();
    puts("PASS probe");
    return 0;
}
''', {'guard.h': (ROOT / 'android/render/h5r_gl_black_guard.h').read_text(), 'probe.h': probe}, extra_flags=('/wd4505',))

    def test_production_compile_injects_only_310_fragment_text(self):
        source = (ROOT / 'android/render/h5r_gles.c').read_text()
        # The simulate-black substitution lives in program_source() (shared with the program cache).
        production = function(source, 'static const char *program_source(') + '\n' + function(source, 'static GLuint compile(')
        compile_probe('gl-simulate-black', r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef unsigned GLuint;
typedef unsigned GLenum;
typedef int GLint;
#define GL_FRAGMENT_SHADER 1u
#define GL_VERTEX_SHADER 2u
#define GL_COMPILE_STATUS 3u
#define LOGGL(...) ((void)0)
static struct { int gles_minor, simulate_black; } G;
static int void_verbose;
static unsigned compiles, timed_compiles;
static unsigned h5gl_geometry_dirty;
static const char *submitted;
static GLuint glCreateShader(GLenum t) {(void)t; return 7;}
static void glShaderSource(GLuint s, int n, const char **p, const int *len) {
    (void)s; (void)n; (void)len; submitted = *p;
}
static void void_blocking_begin(void) {}
static void void_blocking_end(void) {}
static void glCompileShader(GLuint s) {assert(s==7);++compiles;}
/* Timing dispatch still executes the driver compile; its clocks/queue have separate tests. */
static void h5gl_timing_dispatch(GLuint object, GLenum stage, int link) {
    assert(void_verbose && (stage==GL_FRAGMENT_SHADER || stage==GL_VERTEX_SHADER) && !link);
    ++timed_compiles;glCompileShader(object);
}
static void glGetShaderiv(GLuint s, GLenum k, GLint *ok) {(void)s; (void)k; *ok=1;}
static void glGetShaderInfoLog(GLuint s, int n, int *len, char *log) {
    (void)s; (void)n; (void)len; (void)log;
}
static void glDeleteShader(GLuint s) {(void)s;}
#include "compile.h"
int main(void) {
    const char *p310 = "#version 310 es\noriginal";
    const char *p300 = "#version 300 es\noriginal";
    for (void_verbose=0;void_verbose<=1;++void_verbose) {
    unsigned before=compiles, timed_before=timed_compiles;
    G.gles_minor=2; G.simulate_black=1;
    assert(compile(GL_FRAGMENT_SHADER,p310)==7);
    assert(strstr(submitted,"h5r_black=vec4(0.0,0.0,0.0,1.0)"));
    assert(!strstr(submitted,"uniform"));
    assert(compile(GL_VERTEX_SHADER,p310)==7 && submitted==p310);
    assert(compile(GL_FRAGMENT_SHADER,p300)==7 && submitted==p300);
        G.gles_minor=1; G.simulate_black=0;
    assert(compile(GL_FRAGMENT_SHADER,p310)==7 && submitted==p310);
    assert(!compile(GL_FRAGMENT_SHADER,NULL));
    assert(compiles==before+4 && timed_compiles==timed_before+(void_verbose?4u:0u));
    }
    puts("PASS simulate-black is uniform-free, fragment-only, GLSL310-only");
    return 0;
}
''', {'compile.h': production})


if __name__ == '__main__':
    unittest.main()
