"""Failure/lifecycle and fragmented upload regressions from the second review."""
import unittest
from test_static_tls import ROOT, compile_probe
from test_fmod_stream import COMPILER
from test_d3d_lifecycle import function
from test_gles_gpuwait import fixture
from test_gles_constants import typedef


class Review2Test(unittest.TestCase):
    def test_device_cache_reset_preserves_context_lifetimes(self):
        gl = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef unsigned GLuint;
typedef struct {uint32_t gamma_serial;} h5r_device;
static struct {
    uint64_t uniform_epoch,frame,completed,vsync_window_start;
    void *constant_bound[2];uint32_t last_block_size[4],gamma_serial;
    GLuint cur_program,cur_fbo,cur_ebo,enabled_attribs,active_unit;
    struct {GLuint buf;} attr[16];GLuint tex_unit[32],sampler_unit[32],tex_target[32];
    int raster_valid,occlusion_needs_flush,vsync_unreliable;
    unsigned uniforms,stream,samplers,programs,vao,frame_fence;
} G;
static int h5q_active,resets,geometry;
static void h5q_device_reset_worker(void *p) {(void)p;++resets;}
static void *h5q_begin(void (*fn)(void *),unsigned size) {assert(!size);fn(NULL);return NULL;}
static void h5q_end(void *p,int reply) {(void)p;assert(!reply);}
static void gles_geometry_init(void) {++geometry;}
#include "reset.h"
#include "created.h"
int main(void) {
    h5r_device d={1};G.uniform_epoch=11;G.constant_bound[0]=G.constant_bound[1]=(void *)1;
    G.gamma_serial=1;G.last_block_size[0]=123;G.enabled_attribs=0x5a;G.active_unit=31;
    G.uniforms=G.stream=G.samplers=G.programs=G.vao=G.frame_fence=77;G.frame=50;G.completed=40;
    for(unsigned i=0;i<32;++i)G.tex_target[i]=99;
    for(unsigned threaded=0;threaded<2;++threaded) {
        h5q_active=(int)threaded;h5r_gles_device_created(&d);
        assert(G.uniform_epoch==12+threaded&&!G.constant_bound[0]&&!G.constant_bound[1]&&!G.last_block_size[0]);
        assert(G.gamma_serial!=d.gamma_serial&&G.cur_program==UINT32_MAX&&G.cur_ebo==UINT32_MAX&&G.cur_fbo==UINT32_MAX);
        for(unsigned i=0;i<16;++i)assert(G.attr[i].buf==UINT32_MAX);
        for(unsigned i=0;i<32;++i)assert(G.tex_unit[i]==UINT32_MAX&&G.sampler_unit[i]==UINT32_MAX&&G.tex_target[i]==99);
        assert(G.enabled_attribs==0x5a&&G.active_unit==31&&G.uniforms==77&&G.stream==77&&G.samplers==77&&G.programs==77);
        assert(G.vao==77&&G.frame_fence==77&&G.frame==50&&G.completed==40);
    }
    assert(resets==2&&geometry==2);
    puts("PASS device cache reset: constant epoch/bound early return, gamma, bindings, geometry/watcher; context samplers/programs, actual VAO enables, ring and fence lifetimes retained");
}
'''
        compile_probe('gles_review2_device_reset', harness, {
            'reset.h': function(gl, 'static void gles_constant_cache_reset('),
            'created.h': function(gl, 'void h5r_gles_device_created('),
        })

    def test_fragmented_upload_call_budget(self):
        objects = (ROOT / 'android/render/h5r_objects.c').read_text(encoding='utf8')
        gl = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        from h5r_dirty_helpers import BUILTINS
        helpers = BUILTINS + '#define BUFFER_PAGE_SIZE 4096u\n'
        for signature in ('static uint32_t buffer_page_words(', 'static uint64_t buffer_page_mask(',
                          'static void buffer_dirty_pages(', 'static uint32_t buffer_next_page(',
                          'static uint32_t buffer_consume_run(', 'static void buffer_flush_all(', 'void h5r_buffer_flush(',
                          'static void buffer_pages_start(', 'void h5r_buffer_mark('):
            helpers += function(objects, signature) + '\n'
        base = fixture('test_gles_geometry.py', 'test_dirty_pages_survive_mode_changes')
        base = base[:base.index('int main(void) {')].replace('3*4096+17', '6501*4096')
        base = base.replace('h5r_device *dev; uint32_t size', 'h5r_device *dev; void *backend; uint32_t size')
        driver = r'''
typedef unsigned GLuint,GLenum;
typedef intptr_t GLintptr,GLsizeiptr;
typedef void h5q_validation;
enum {GL_BUF_VERSIONS=8,GL_COPY_WRITE_BUFFER=1,GL_DYNAMIC_DRAW=2,GL_STATIC_DRAW=3,
      GL_MAP_WRITE_BIT=4,GL_MAP_UNSYNCHRONIZED_BIT=8};
#include "types.h"
static unsigned replies;
static struct {uint64_t completed;} G;
#define AUDIT_GL(op,name,amount,call) (call)
#define AUDIT_GL_RESULT(type,op,name,amount,call) (call)
static int h5q_validation_failed(h5q_validation *p) {(void)p;return 0;}
static void own_thread(void) {}
static void frames_poll(void) {}
static int buf_free_version(gl_buf *g) {(void)g;assert(!"unexpected rename");return 0;}
static void void_blocking_begin(void) {}
static void void_blocking_end(void) {}
static void glBindBuffer(GLenum t,GLuint n) {assert(t==1&&n==1);}
static void glBufferData(GLenum t,GLsizeiptr n,const void *p,GLenum usage) {(void)t;(void)usage;assert(!p&&n==sizeof gpu);memset(gpu,0,sizeof gpu);}
static void glBufferSubData(GLenum t,GLintptr at,GLsizeiptr n,const void *p) {(void)t;memcpy(gpu+at,p,(size_t)n);}
/* These calls are synchronous replies in the generated proxy. Count actual
 * invocations of the production upload path rather than deriving from writes. */
static void *glMapBufferRange(GLenum t,GLintptr at,GLsizeiptr n,unsigned flags) {
    (void)t;(void)flags;assert(at>=0&&at+n<=sizeof gpu);++replies;return gpu+at;
}
static int glUnmapBuffer(GLenum t) {(void)t;++replies;return 1;}
#include "write.h"
'''
        base = base.replace('static void write_buffer(', driver + '\nstatic void write_buffer(')
        base = base.replace('memcpy(gpu+at,data,size);++writes;', 'gl_buffer_write(d,b,at,size,data,mode);++writes;')
        main = r'''
int main(void) {
    for(unsigned persistent=0;persistent<2;++persistent) {
        h5r_device d={0};d.be=&h5r_gles_backend;
        h5r_buffer b={0};b.dev=&d;b.size=sizeof cpu;b.shadow=cpu;b.span_tracked=1;b.dirty_lo=UINT32_MAX;
        gl_buf storage={0};storage.name=1;storage.size=b.size;storage.persistent=(int)persistent;storage.v[0].map=gpu;
        b.backend=&storage;replies=0;
        buffer_pages_start(&b);writes=notifications=0;memset(cpu,0,sizeof cpu);memset(gpu,0,sizeof gpu);
        for(unsigned p=0;p<6501;++p) {
            unsigned at=p*4096+12;cpu[at]=17;cpu[at+1]=29;h5r_buffer_mark(&b,at,at+2);
        }
        h5r_buffer_flush(&b,0,b.size);
        assert(writes==1&&notifications==1&&!b.dirty_page_count&&!memcmp(cpu,gpu,sizeof cpu));
        assert(replies==(persistent?0u:2u)); /* Map + unmap replies per nonpersistent range. */
        assert(d.upload_bytes<=sizeof cpu);
        free(b.dirty_pages);
    }
    puts("PASS 6501 page-spaced writes: one whole-page run / 2 map-unmap replies, persistent 0 replies, exact coverage, bytes <= old whole-page path");
}
'''
        compile_probe('gles_review2_upload_budget', base + main, {'dirty.h': helpers,
            'types.h': gl[gl.index('typedef struct gl_buf_version'):gl.index('typedef struct gl_stage')],
            'write.h': function(gl, 'static void gl_buffer_write('),
        })

    def test_failed_waits_do_not_publish_success(self):
        gl = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        base = fixture('test_gles_async_resources.py', 'test_worker_lifetimes_and_fallback')
        base = base[:base.index('int main(void) {')].replace('#include "wrapper.h"', '')
        main = r'''
#include <setjmp.h>
#include <string.h>
static jmp_buf stopped;static unsigned reported;
static void h5r_renderer_failed(int lost,const char *reason) {assert(lost&&reason);++reported;longjmp(stopped,1);}
#define AUDIT_GL_RESULT(type,op,name,amount,call) (call)
#define AUDIT_GL(op,name,amount,call) (call)
#define GL_QUERY_RESULT_AVAILABLE 1
#define GL_QUERY_RESULT 2
static void glGetQueryObjectuiv(GLuint name,GLenum what,GLuint *value) {(void)name;(void)what;*value=1;}
static void own_thread(void) {}
typedef struct {struct {uint32_t viewport[4];} st;unsigned query_poll_flushes;} h5r_device;
typedef struct {void *backend;} h5r_query;
static struct {int occlusion_needs_flush;} G;
#include "query.h"
#include "result.h"
int main(void) {
    for(unsigned scenario=0;scenario<5;++scenario) {
        no_context=finish_error=error=no_fence=0;wait_failed=1;
        if(scenario==1)no_context=1;
        if(scenario==2)finish_error=GL_CONTEXT_LOST;
        if(scenario==3)error=GL_CONTEXT_LOST;
        if(scenario==4)no_fence=1;
        h5q_event *e=h5q_event_new();h5q_event_issue(e);drain();
        h5r_device d={0};gl_query q={0};q.type=8;q.ended=1;q.event=e;h5r_query h={&q};uint32_t value=0;
        if(scenario==0||scenario==4) {
            assert(h5q_event_ready(e)==1&&atomic_load(&e->completed)==1&&!atomic_load(&e->failed));
            assert(gl_query_result(&d,&h,&value)==1&&value==1);
        } else {
            assert(h5q_event_ready(e)==-1&&!atomic_load(&e->completed)&&atomic_load(&e->failed)==1);
            assert(!e->watched&&!h5q_event_watch_count);
            if(!setjmp(stopped)){gl_query_result(&d,&h,&value);assert(!"failed query returned success");}
        }
        h5q_event_destroy(e);drain();
    }
    assert(reported==3);
    no_fence=no_context=finish_error=error=wait_failed=0;h5q_active=0;
    h5r_device d={0};gl_query q={0};q.type=8;q.ended=1;h5r_query h={&q};uint32_t value=0;
    q.fence=(void *)1;wait_failed=1;
    assert(gl_query_result(&d,&h,&value)==1&&value==1); /* Valid finish fallback. */
    finish_error=GL_CONTEXT_LOST;
    if(!setjmp(stopped)){gl_query_result(&d,&h,&value);assert(!"failed inline finish succeeded");}
    q.fence=NULL;finish_error=0;error=0;
    assert(gl_query_result(&d,&h,&value)==1); /* NULL fence, healthy finish. */
    no_context=1;
    if(!setjmp(stopped)){gl_query_result(&d,&h,&value);assert(!"missing inline context succeeded");}
    assert(reported==5);
    h5q_active=1;no_context=error=wait_failed=0;timeout=1;
    h5q_event *e=h5q_event_new();h5q_event_issue(e);drain();
    assert(!h5q_event_ready(e));drain();assert(e->watched);
    worker=1;h5q_device_reset_worker(NULL);worker=0;
    assert(!h5q_event_watch_count&&atomic_load(&e->failed)==1&&!atomic_load(&e->completed)&&!e->sync);
    h5q_event_destroy(e);drain();
    /* A device policy reset retires outstanding sample fences rather than leaking them. */
    h5q_geometry_end args={&h5q_geometry_slots[0],{0},1,0};worker=1;
    h5q_geometry_run_end(&args);assert(h5q_geometry_pending==1);
    h5q_geometry_reset_worker(NULL);worker=0;
    assert(!h5q_geometry_pending&&!args.slot->fence&&!atomic_load(&args.slot->ready));
    assert(fences==deleted_sync);
    puts("PASS failed/lost waits: separate atomic failure, no false completion, producer fatal, healthy fallback, inline NULL fence, watcher and sample retirement");
}
'''
        compile_probe('gles_review2_wait_failure', base + main, {
            'async.h': (ROOT / 'android/render/h5r_gles_async.h').read_text(encoding='utf8'),
            'h5r_geometry.h': (ROOT / 'android/render/h5r_geometry.h').read_text(encoding='utf8'),
            'query.h': typedef(gl, 'gl_query'),
            'result.h': function(gl, 'static int gl_query_result('),
        }, compiler_override=COMPILER,
           extra_flags=('/clang:-Wno-unused-parameter', '/clang:-Wno-unused-function'))


if __name__ == '__main__':
    unittest.main()
