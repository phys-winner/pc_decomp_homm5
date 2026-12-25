"""Execute the real GLES filter check and FBO cache lifecycle with stubbed GL."""
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tests'))


class FilterFboTest(unittest.TestCase):
    def test_cache_lifecycle_and_marker(self):
        from test_d3d_lifecycle import function
        from test_static_tls import compile_probe
        source = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        entry = source[source.index('    struct { GLuint color;'):source.index('    h5r_fb_tex_ms_fn fb_tex_ms;')]
        marker = function(source, 'static int gles_pool_marker(')
        forget = function(source, 'static void forget_texture(')
        create = function(source, 'static GLuint fbo_for(')
        image_destroy = function(source, 'static void gl_image_destroy(')
        self.assertIn('forget_texture(t->name, t->rb)', image_destroy)
        init = function(source, 'static int gl_init(')
        self.assertIn('memset(&G, 0, sizeof G)', init)
        assignment = 'G.filter_fbo_check_every_pass = gles_pool_marker("gles-filter-fbo-check");'
        self.assertEqual(init.count(assignment), 1)
        check = source[source.index('    int i;\n    for (i = 0; i < G.fbo_count', source.index('static int filter_pass(')):source.index('    /* UIFILTER1_DISCARD', source.index('static int filter_pass('))]
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef unsigned GLuint; typedef unsigned GLenum; typedef int GLsizei; typedef int GLint;
typedef int h5q_validation;
typedef void (*h5r_fb_tex_ms_fn)(void);
typedef struct { uint64_t end_ns; } gl_audit_span;
typedef struct { GLuint fbo, color, depth; GLsizei samples; } gl_pass_samples;
#define GL_FRAMEBUFFER 1
#define GL_FRAMEBUFFER_COMPLETE 2
#define GL_COLOR_ATTACHMENT0 3
#define GL_DEPTH_STENCIL_ATTACHMENT 4
#define GL_RENDERBUFFER 5
#define GL_TEXTURE_CUBE_MAP 6
#define GL_TEXTURE_CUBE_MAP_POSITIVE_X 7
#define GL_TEXTURE_2D 8
#define GL_NONE 0
#define F_OK 0
#define AUDIT_GL(op, label, amount, call) (call)
#define LOGGL(...) ((void)0)
static struct { int frames; } gl_audit;
static struct {
/* ENTRY */
    h5r_fb_tex_ms_fn fb_tex_ms;
    int fbo_count, filter_fbo_check_every_pass;
    GLuint cur_fbo, tex_unit[32];
} G;
static int h5q_active = 1, void_verbose, checks, mock_status = GL_FRAMEBUFFER_COMPLETE, marker_on;
static GLuint next_fbo = 100;
static const char *void_data_dir(void) { return "/data"; }
static int access(const char *p, int mode) {
    assert(!strcmp(p, "/data/gles-filter-fbo-check") && mode == F_OK);
    return marker_on ? 0 : -1;
}
static void glBindFramebuffer(GLenum x, GLuint y) { (void)x; (void)y; }
static void glDeleteFramebuffers(int n, const GLuint *p) { (void)n; (void)p; }
static void glGenFramebuffers(int n, GLuint *p) { assert(n == 1); *p = next_fbo++; }
static void glFramebufferTexture2D(GLenum a, GLenum b, GLenum c, GLuint d, GLint e) { (void)a;(void)b;(void)c;(void)d;(void)e; }
static void glFramebufferRenderbuffer(GLenum a, GLenum b, GLenum c, GLuint d) { (void)a;(void)b;(void)c;(void)d; }
static void glDrawBuffers(int n, const GLenum *p) { (void)n;(void)p; }
static GLenum glCheckFramebufferStatus(GLenum a) { assert(a == GL_FRAMEBUFFER); ++checks; return (GLenum)mock_status; }
static h5q_validation validation;
static h5q_validation *h5q_validation_new(void) { return &validation; }
static void h5q_validation_release(h5q_validation *v) { (void)v; }
static void h5q_validate(h5q_validation *v, int a, const char *s) { (void)v;(void)a;(void)s; }
static gl_audit_span *gl_audit_begin(int a, const char *b, int c, GLuint d) { (void)a;(void)b;(void)c;(void)d; return 0; }
#define GL_AUDIT_attachment 0
static void h5q_fb_tex_ms(h5r_fb_tex_ms_fn a, GLenum b, GLenum c, GLenum d, GLuint e, int f, GLsizei g) { (void)a;(void)b;(void)c;(void)d;(void)e;(void)f;(void)g; }
static uint64_t gl_audit_now(void) { return 0; }
static gl_pass_samples pending;
static void gl_pass_samples_run(void *p) { (void)p; }
static void *h5q_begin(void (*fn)(void *), size_t n) { (void)fn;(void)n; return &pending; }
static void h5q_end(void *p, int reply) { (void)p;(void)reply; }
/* MARKER */
/* FORGET */
/* CREATE */
static int check_filter(GLuint fbo) {
/* CHECK */
    return 1;
}
static GLuint make(GLuint color) { return fbo_for(color, GL_TEXTURE_2D, 0, 0, 0, 0); }
static void configure(void) { /* ASSIGN */ }
int main(void) {
    configure(); assert(!G.filter_fbo_check_every_pass);
    GLuint a = make(1); assert(checks == 0);
    assert(check_filter(a) && checks == 1);
    assert(check_filter(a) && checks == 1);
    GLuint b = make(2); mock_status = 99;
    assert(!check_filter(b) && checks == 2);
    assert(!check_filter(b) && checks == 3);
    mock_status = GL_FRAMEBUFFER_COMPLETE;
    assert(check_filter(b) && checks == 4);
    assert(check_filter(b) && checks == 4);
    forget_texture(1, 0); next_fbo = a;
    assert(make(3) == a); assert(check_filter(a) && checks == 5);
    assert(check_filter(b) && checks == 5); /* moved entry retains success */
    memset(&G, 0, sizeof G); next_fbo = 100;
    a = make(1); assert(check_filter(a) && checks == 6);
    for (GLuint c = 2; c <= 64; ++c) make(c);
    next_fbo = a; assert(make(65) == a); /* first entry evicted, name reused */
    assert(check_filter(a) && checks == 7);
    marker_on = 1; configure();
    assert(check_filter(a) && check_filter(a) && checks == 9);
    mock_status = 99; assert(!check_filter(a) && checks == 10);
    marker_on = 0; configure();
    assert(!check_filter(a) && checks == 11); /* failure invalidates prior success */
    mock_status = GL_FRAMEBUFFER_COMPLETE;
    assert(check_filter(a) && check_filter(a) && checks == 12);
    assert(check_filter(9999) && check_filter(9999) && checks == 14); /* unknown never cached */
    memset(&G, 0, sizeof G); next_fbo = a;
    assert(make(90) == a); assert(check_filter(a) && checks == 15); /* new context */
    return 0;
}
'''
        for token, text in [('ENTRY', entry), ('MARKER', marker), ('FORGET', forget),
                            ('CREATE', create), ('CHECK', check), ('ASSIGN', assignment)]:
            harness = harness.replace('/* ' + token + ' */', text)
        compile_probe('gles-filter-fbo', harness, {}, extra_flags=('/wd4100', '/wd4189'))


if __name__ == '__main__':
    unittest.main()
