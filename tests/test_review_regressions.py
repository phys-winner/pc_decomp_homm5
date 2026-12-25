from pathlib import Path
import sys
sys.path[:0] = ['tests', 'tools']
import unittest
from test_static_tls import compile_probe, ROOT
from test_d3d_lifecycle import function

class ReviewRegression(unittest.TestCase):
    def test_sliding_fight_window(self):
        policy = (ROOT/'android/host/core_fight.c').read_text()
        harness = r'''
#include <assert.h>
#include <stdio.h>
#define PORT_CORES_IMPLEMENTATION
#include "core_fight.h"
#include "policy.c"
int main(void) {
    core_fight w={0};
    /* Thirty sampled corrections in a sliding ten-second window. */
    for (unsigned i=0;i<30;++i) assert(core_fight_note(&w, 1000000000ull+i*100000000ull)==(i==29));
    assert(core_fight_note(&w, 1000000000000ull));
    core_fight boundary={0}, late={0};
    for (unsigned i=0;i<30;++i) {
        uint64_t stamp=i*10000000000ull/29;
        assert(core_fight_note(&boundary,stamp)==(i==29));
        assert(!core_fight_note(&late,stamp+(i ? 1 : 0)));
    }
    core_fight sparse={0};
    for (unsigned i=0;i<100;++i) assert(!core_fight_note(&sparse, i*2000000000ull));
    core_fight isolated={0};
    for (unsigned i=0;i<100;++i) assert(!core_fight_note(&isolated, i*60000000000ull));
    puts("PASS sampled corrections engage within 10s; sparse/isolated corrections do not; sticky fallback");
}
'''
        for edition in ('toe','vanilla','hof'):
            compile_probe('fix3_core_window_'+edition, harness, {'policy.c':policy}, extra_flags=() if edition=='toe' else ('/DHOMM5_LEGACY_UI',))

    def test_egl_scopes_on_executor_inline_and_queued(self):
        source=(ROOT/'android/render/h5r_gles.c').read_text()
        self.assertNotIn('void_native_worker_affinity_', function(source,'static int gl_init('))
        queue=(ROOT/'android/render/h5r_gles_submit.h').read_text()
        selected=''
        for name in ['eglInitialize','eglCreateContext']:
            end=queue.index('} h5q_args_'+name+';')+len('} h5q_args_'+name+';')
            start=queue.rfind('typedef struct',0,end)
            selected+=queue[start:end]+'\n'+function(queue,'static void h5q_run_'+name+'(')+'\n'
            ret='EGLBoolean' if name=='eglInitialize' else 'EGLContext'
            selected+=function(queue,'static '+ret+' h5q_'+name+'(')+'\n'
        harness=r'''
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
typedef int EGLDisplay, EGLBoolean, EGLContext, EGLConfig, EGLint;
static int h5q_active, worker, depth[2], mask[2]={128,64}, saved[2], calls, begins, ends, success;
static void void_native_worker_affinity_begin(void) { assert(!depth[worker]++); saved[worker]=mask[worker];mask[worker]=255;++begins; }
static void void_native_worker_affinity_end(void) { assert(depth[worker]--==1);mask[worker]=saved[worker];++ends; }
static EGLBoolean eglInitialize(EGLDisplay dpy,EGLint *major,EGLint *minor) {
    assert(worker==h5q_active && depth[worker]==1 && mask[worker]==255 && dpy==7);
    ++calls;if(major)*major=3;if(minor)*minor=2;return success;
}
static EGLContext eglCreateContext(EGLDisplay dpy,EGLConfig config,EGLContext share,const EGLint *attrs) {
    assert(worker==h5q_active && depth[worker]==1 && mask[worker]==255 && dpy==7 && config==8 && share==0 && attrs[0]==3);
    ++calls;return success ? 42 : 0;
}
static void (*pending)(void *);
static void *h5q_begin(void (*run)(void *),size_t bytes) {pending=run;return calloc(1,bytes);}
static void h5q_end(void *p,int reply) {assert(reply && !worker);worker=1;pending(p);worker=0; /* result remains readable */}
#include "egl.h"
int main(void) {
    for(success=0;success<2;++success) for(h5q_active=0;h5q_active<2;++h5q_active) {
        EGLint major=0,minor=0,attrs[]={3};
        assert(h5q_eglInitialize(7,&major,&minor)==success);assert(major==3 && minor==2);
        assert(h5q_eglCreateContext(7,8,0,attrs)==(success ? 42 : 0));
        assert(!depth[0] && !depth[1] && mask[0]==128 && mask[1]==64);
    }
    assert(calls==8 && begins==8 && ends==8);
    puts("PASS EGL scopes execute on caller inline and worker queued; failure restores both masks/results");
}
'''
        for edition in ('toe','vanilla','hof'):
            compile_probe('fix3_egl_executor_'+edition,harness,{'egl.h':selected},extra_flags=() if edition=='toe' else ('/DHOMM5_LEGACY_UI',))

    def test_render_target_allocation_failure(self):
        source=(ROOT/'android/render/h5r_gles.c').read_text()
        create=function(source,'static int gl_image_create(')
        # Compile and execute the real creation body with GL allocation/error injection.
        harness=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned GLuint,GLenum;
typedef int GLint,GLsizei;
typedef int h5r_device;
typedef struct {int refs;} h5q_validation;
typedef struct {unsigned width,height,levels,depth,samples; int depth_stencil,render_target,kind,gpu; uint64_t bytes; unsigned char swizzle[4];void *backend;} h5r_image;
typedef struct {GLuint name,rb; GLenum target,internal,format,type;int compressed,depth;GLsizei width,height,levels,samples;uint64_t counted;h5q_validation *validation;} gl_tex;
static struct {int fb_tex_ms,rb_ms;} G;
static struct {unsigned images;uint64_t image_bytes;} h5r_mem;
static int h5q_active, error, deleted, deferred;
#define H5R_TEX_CUBE 1
#define H5R_TEX_3D 2
#define GL_TEXTURE_CUBE_MAP 3
#define GL_TEXTURE_3D 4
#define GL_TEXTURE_2D 5
#define GL_RENDERBUFFER 6
#define GL_TEXTURE_SWIZZLE_R 7
#define GL_TEXTURE_SWIZZLE_G 8
#define GL_TEXTURE_SWIZZLE_B 9
#define GL_TEXTURE_SWIZZLE_A 10
#define GL_TEXTURE_MAX_LEVEL 11
#define GL_NO_ERROR 0
#define GL_CONTEXT_LOST 0x507
#define AUDIT_GL(k,l,a,call) (call)
#define LOGGL(...) ((void)0)
static void own_thread(void) {}
static void h5r_renderer_failed(int lost,const char *reason) {(void)lost;(void)reason;assert(!"unexpected renderer failure");abort();}
static h5q_validation *h5q_validation_new(void) {return calloc(1,sizeof(h5q_validation));}
static void h5q_validation_release(h5q_validation *p) {free(p);}
static void h5q_validate(h5q_validation *p,int f,const char *label) {(void)p;(void)f;(void)label;++deferred;}
static void gl_format(int gpu,GLenum *i,GLenum *f,GLenum *t,int *c) {(void)gpu;*i=*f=*t=0;*c=0;}
static const char *h5r_gpu_name(int gpu) {(void)gpu;return "rgba";}
static void glGenRenderbuffers(int n,GLuint *id) {assert(n==1);*id=2;}
static void glGenTextures(int n,GLuint *id) {assert(n==1);*id=1;}
static void glBindRenderbuffer(GLenum t,GLuint id) {(void)t;(void)id;}
static void glRenderbufferStorage(GLenum t,GLenum i,GLsizei w,GLsizei h) {(void)t;(void)i;(void)w;(void)h;}
static void h5q_rb_ms(int fn,GLenum t,GLsizei s,GLenum i,GLsizei w,GLsizei h) {(void)fn;(void)t;(void)s;(void)i;(void)w;(void)h;}
static void gl_check(const char *s) {(void)s;}
static void bind_scratch(const gl_tex *t) {(void)t;}
static void bind_unit_texture(GLuint unit,GLenum target,GLuint name) {assert(unit==31 && !name);(void)target;}
static void glTexStorage2D(GLenum t,GLsizei l,GLenum i,GLsizei w,GLsizei h) {(void)t;(void)l;(void)i;(void)w;(void)h;}
static void glTexStorage3D(GLenum t,GLsizei l,GLenum i,GLsizei w,GLsizei h,GLsizei d) {(void)d;glTexStorage2D(t,l,i,w,h);}
static GLint gl_swizzle(unsigned char s) {return s;}
static void glTexParameteri(GLenum t,GLenum p,GLint v) {(void)t;(void)p;(void)v;}
static GLenum glGetError(void) {int e=error;error=0;return (GLenum)e;}
static void glDeleteTextures(int n,const GLuint *id) {assert(n==1 && *id==1);++deleted;}
static void glDeleteRenderbuffers(int n,const GLuint *id) {assert(n==1 && *id==2);++deleted;}
#include "create.h"
int main(void) {
    for(h5q_active=0;h5q_active<2;++h5q_active) {
        h5r_image img={0};img.width=2400;img.height=1080;img.levels=1;img.bytes=100;img.render_target=1;
        int before=deleted;error=0x505;
        assert(!gl_image_create(NULL,&img));assert(!img.backend && deleted==before+1 && !h5r_mem.images && !h5r_mem.image_bytes && !deferred);
        assert(gl_image_create(NULL,&img));assert(img.backend && h5r_mem.images==1 && h5r_mem.image_bytes==100);
        free(img.backend);h5r_mem.images=0;h5r_mem.image_bytes=0;
        img.backend=NULL;img.depth_stencil=1;error=0x505;before=deleted;
        assert(!gl_image_create(NULL,&img));assert(!img.backend && deleted==before+1 && !h5r_mem.images && !h5r_mem.image_bytes && !deferred);
        assert(gl_image_create(NULL,&img));assert(img.backend && h5r_mem.images==1);
        free(img.backend);h5r_mem.images=0;h5r_mem.image_bytes=0;
    }
    puts("PASS target OOM returns failure without installing/counting backend; retry succeeds inline/queued");
}
'''
        from port_patches import legacy_ui_branch
        for edition in ('toe','vanilla','hof'):
            adapted=legacy_ui_branch(create.encode(),edition!='toe').decode()
            compile_probe('fix3_target_oom_'+edition,harness,{'create.h':adapted},extra_flags=() if edition=='toe' else ('/DHOMM5_LEGACY_UI',))

if __name__=='__main__':unittest.main(verbosity=2)
