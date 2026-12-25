"""Execute attachment decisions and the real clear loop with an exact plane oracle."""
import unittest
import ast
from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe


class MsaaPassTest(unittest.TestCase):
    def test_depth_only_clear_keeps_packed_stencil(self):
        tree = ast.parse((ROOT / 'tests/test_gles_msaa_passes.py').read_text(encoding='utf8'))
        method = next(n for n in ast.walk(tree) if isinstance(n, ast.FunctionDef) and
                      n.name == 'test_real_clear_loop_keeps_every_sample_and_untouched_plane')
        probe = next(n for n in ast.walk(method) if isinstance(n, ast.Call) and
                     isinstance(n.func, ast.Name) and n.func.id == 'compile_probe')
        harness = ast.literal_eval(probe.args[1])
        harness = harness[:harness.index('int main(void) {')] + r'''
int main(void) {
    int32_t rect[4]={0,0,10,8};G.target_w=10;G.target_h=8;
    for(samples=1;samples<=4;samples*=2) {
        init();memcpy(reference,planes,sizeof planes);
        clear_rects(2,rect,1,0,1.0f,0,1,1,7); /* Z only, packed S remains live. */
        assert(!invalidations && !memcmp(planes[2],reference[2],sizeof planes[2]));
        for(unsigned y=0;y<8;++y)for(unsigned x=0;x<10;++x)for(unsigned k=0;k<samples;++k)
            assert(planes[1][y][x][k]==101);
        init();memcpy(reference,planes,sizeof planes);
        clear_rects(3,rect,1,0,1.0f,0,1,1,7); /* Colour is independently discardable. */
        assert(!invalidations && !memcmp(planes[2],reference[2],sizeof planes[2]));
        init();clear_rects(6,rect,1,0,1.0f,0,1,1,7);
        assert(!invalidations);
        for(unsigned y=0;y<8;++y)for(unsigned x=0;x<10;++x)for(unsigned k=0;k<samples;++k)
            assert(planes[1][y][x][k]==101 && planes[2][y][x][k]==102);
    }
    puts("PASS actual clears on packed-plane invalidation model: Z-only keeps S, colour independent, full Z+S clears, 1/2/4 samples");
}
'''
        source = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        compile_probe('gles-msaa-packed-stencil', harness, {
            'policy.h': (ROOT / 'android/render/h5r_gl_pass.h').read_text(encoding='utf8'),
            'clear.h': function(source, 'static void clear_rects(')})

    def test_attachment_decisions(self):
        header = (ROOT / 'android/render/h5r_gl_pass.h').read_text()
        compile_probe('gles-msaa-decisions', r'''
#include <assert.h>
#include <stdio.h>
#include "policy.h"
int main(void) {
    h5r_gl_pass p;
    for (unsigned flags=0;flags<8;++flags) {
        unsigned packed=(flags&6)==6?6:0;
        assert(h5r_gl_full_clear(flags,1,1,0,0,8,6,8,6)==((flags&1)|packed));
        assert(h5r_gl_full_clear(flags,0,1,0,0,8,6,8,6)==packed);
        assert(h5r_gl_full_clear(flags,1,0,0,0,8,6,8,6)==(flags&1));
        assert(!h5r_gl_full_clear(flags,1,1,1,0,8,6,8,6));
        assert(!h5r_gl_full_clear(flags,1,1,0,0,7,6,8,6));
        assert(!h5r_gl_full_clear(flags,1,1,0,1,8,6,8,6));
        assert(!h5r_gl_full_clear(flags,1,1,0,0,8,5,8,6));
    }
    assert(h5r_gl_final_depth(9,9,10,10,11,11,0,0));
    assert(!h5r_gl_final_depth(8,9,10,10,11,11,0,0));
    assert(!h5r_gl_final_depth(9,9,12,10,11,11,0,0));
    assert(!h5r_gl_final_depth(9,9,10,10,12,11,0,0));
    assert(!h5r_gl_final_depth(9,9,10,10,0,0,0,0));
    assert(!h5r_gl_final_depth(9,9,10,10,11,11,1,0));
    assert(!h5r_gl_final_depth(9,9,10,10,11,11,0,1));
    h5r_gl_pass_begin(&p,9,"test");
    assert(h5r_gl_pass_loads(&p,7)==7 && h5r_gl_pass_stores(&p,7)==7);
    h5r_gl_pass_clear(&p,3,3);
    assert(h5r_gl_pass_loads(&p,7)==4 && h5r_gl_pass_stores(&p,7)==7);
    h5r_gl_pass_use(&p,7);
    h5r_gl_pass_invalidate(&p,6);
    assert(h5r_gl_pass_stores(&p,7)==1 && h5r_gl_pass_loads(&p,7)==4);
    h5r_gl_pass_use(&p,6); /* Reusing depth cancels end-discard accounting. */
    assert(h5r_gl_pass_stores(&p,7)==7);
    h5r_gl_pass_begin(&p,9,"partial");
    h5r_gl_pass_clear(&p,7,1); /* Colour full, a larger depth surface preserved. */
    assert(h5r_gl_pass_loads(&p,7)==6);
    h5r_gl_pass_begin(&p,9,"invalidate");
    h5r_gl_pass_invalidate(&p,1);
    h5r_gl_pass_use(&p,1);
    assert(h5r_gl_pass_loads(&p,7)==6 && h5r_gl_pass_stores(&p,7)==7);
    puts("PASS full/partial planes, final depth identity, load/store accounting");
    return 0;
}
''', {'policy.h': header})

    def test_real_clear_loop_keeps_every_sample_and_untouched_plane(self):
        source = (ROOT / 'android/render/h5r_gles.c').read_text()
        body = function(source, 'static void clear_rects(')
        compile_probe('gles-msaa-clear-pixels', r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "policy.h"
typedef unsigned GLbitfield;
typedef int GLint;
#define GL_TRUE 1
#define GL_COLOR_BUFFER_BIT 1
#define GL_DEPTH_BUFFER_BIT 2
#define GL_STENCIL_BUFFER_BIT 4
#define GL_SCISSOR_TEST 9
static struct { int raster_valid; unsigned target_w,target_h;
    struct {int active; h5r_gl_pass current;} pass; } G;
static int void_verbose,scissor_on;
static int sc[4];
static unsigned planes[3][8][10][4], reference[3][8][10][4];
static unsigned samples, invalidations, poison=0xEEEEEEEEu;
static void glColorMask(int a,int b,int c,int d) {assert(a&&b&&c&&d);}
static void glClearColor(float a,float b,float c,float d) {(void)a;(void)b;(void)c;(void)d;}
static void glDepthMask(int a) {assert(a);}
static void glClearDepthf(float a) {(void)a;}
static void glStencilMask(unsigned a) {assert(a==255);}
static void glClearStencil(int a) {(void)a;}
static void glDisable(int a) {assert(a==GL_SCISSOR_TEST);scissor_on=0;}
static void glEnable(int a) {assert(a==GL_SCISSOR_TEST);scissor_on=1;}
static void glScissor(int x,int y,int w,int h) {sc[0]=x;sc[1]=y;sc[2]=w;sc[3]=h;}
static void glClear(unsigned bits) {
    for(unsigned b=0;b<3;++b)for(unsigned y=0;y<G.target_h;++y)
    for(unsigned x=0;x<G.target_w;++x)for(unsigned k=0;k<samples;++k) {
        if (!(bits&(1u<<b)))continue;
        if(scissor_on && ((int)x<sc[0] || (int)x>=sc[0]+sc[2] || (int)y<sc[1] || (int)y>=sc[1]+sc[3]))continue;
        planes[b][y][x][k]=100+b;
    }
}
static void gl_pass_discard(unsigned bits) {
    ++invalidations;
    if(bits&6)bits|=6; /* Model a packed-plane driver invalidating both. */
    /* Whole attachment, including depth pixels outside the colour FBO. */
    for(unsigned b=0;b<3;++b)for(unsigned y=0;y<(b?8:G.target_h);++y)
    for(unsigned x=0;x<(b?10:G.target_w);++x)for(unsigned k=0;k<samples;++k)
        if(bits&(1u<<b))planes[b][y][x][k]=poison;
}
static void gl_check(const char *s) {(void)s;}
#define AUDIT_GL(op,name,amount,call) do {call;}while(0)
#include "clear.h"
static void init(void) {
    for(unsigned b=0;b<3;++b)for(unsigned y=0;y<8;++y)
    for(unsigned x=0;x<10;++x)for(unsigned k=0;k<4;++k)
        planes[b][y][x][k]=1+b*10000+y*1000+x*10+k;
    scissor_on=0;invalidations=0;
}
int main(void) {
    int32_t rects[][4]={{0,0,10,8},{1,0,10,8},{0,1,10,8},{0,0,9,7},
        {-4,-4,40,40},{4,4,2,2},{0,0,0,0}};
    for(samples=1;samples<=4;samples*=2)for(unsigned flags=0;flags<8;++flags)
    for(int color=0;color<=1;++color)for(int depth=0;depth<=1;++depth)
    for(unsigned r=0;r<sizeof rects/sizeof rects[0];++r)
    for(int large=0;large<2;++large) {
        G.target_w=large?8:10;G.target_h=large?6:8;
        /* Colour matches this FBO; the larger depth retains its border. */
        unsigned allowed=large?1:7;
        init();memcpy(reference,planes,sizeof planes);
        /* Independent pixel oracle, including untouched borders and absent planes. */
        for(unsigned b=0;b<3;++b)for(unsigned y=0;y<8;++y)
        for(unsigned x=0;x<10;++x)for(unsigned k=0;k<samples;++k) {
            int attached=b?depth:color;
            if(attached && (flags&(1u<<b)) && x<G.target_w && y<G.target_h &&
               (int)x>=rects[r][0] && (int)x<rects[r][2] &&
               (int)y>=rects[r][1] && (int)y<rects[r][3])reference[b][y][x][k]=100+b;
        }
        clear_rects(flags,rects[r],1,0,1.0f,0,color,depth,allowed);
        assert(!invalidations && !memcmp(reference,planes,sizeof planes));
    }
    puts("PASS real clear loop: 1/2/4 samples, all planes, clipped/empty/partial/full rects and larger attachments");
    return 0;
}
''', {'policy.h': (ROOT / 'android/render/h5r_gl_pass.h').read_text(), 'clear.h': body})

    def test_discard_precedes_any_present_fbo_creation_and_preserves_colour(self):
        source = (ROOT / 'android/render/h5r_gles.c').read_text()
        present = function(source, 'static void gl_present(')
        early = present[present.index('if (G.early_depth_discard'):present.index('GLuint src = fbo_for')]
        self.assertIn('gl_pass_discard(6)', early)
        self.assertNotIn('fbo_for(', early)
        self.assertNotIn('glBindFramebuffer(', early)
        self.assertIn('h5r_gl_final_depth(', early)
        self.assertIn('if (!G.early_depth_discard', present)
        self.assertIn('gles-no-early-depth-discard', source)
        self.assertNotIn('gles-no-clear-discard', source)
        clear = function(source, 'static void gl_clear(')
        self.assertIn('zt.img->width == G.target_w && zt.img->height == G.target_h', clear)

    def test_sample_queries_are_asynchronous_on_the_owner_and_creation_only(self):
        source = (ROOT / 'android/render/h5r_gles.c').read_text()
        callback = function(source, 'static void gl_pass_samples_run(')
        self.assertLess(source.index(callback), source.index('#include "h5r_gles_submit.h"'))
        self.assertIn('glGetRenderbufferParameteriv', callback)
        self.assertIn('glGetFramebufferAttachmentParameteriv', callback)
        fbo = function(source, 'static GLuint fbo_for(')
        self.assertIn('h5q_begin(gl_pass_samples_run', fbo)
        self.assertIn('h5q_end(p, 0)', fbo)
        self.assertNotIn('gl_pass_samples_run', function(source, 'static void gl_present('))
        self.assertIn('if (void_verbose)', fbo)


if __name__ == '__main__':
    unittest.main()
