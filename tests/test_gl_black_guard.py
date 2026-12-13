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
