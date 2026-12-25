"""Execute worker name pools, deferred validation and frame fence ownership."""
import unittest
import re
from test_fmod_stream import COMPILER
from test_static_tls import ROOT, compile_probe
from test_d3d_lifecycle import function


class GlesAsyncResourcesTest(unittest.TestCase):
    def test_worker_ring_completion_and_cpu_reuse(self):
        source = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        ring_type = source[source.index('typedef struct gl_ring {'):source.index('} gl_ring;') + len('} gl_ring;')]
        ring = source[source.index('static int hold_ring_fences;'):source.index('/* `size` bytes into the ring;')]
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef unsigned GLuint, GLenum;
typedef uintptr_t GLsync;
#define RING_CHUNKS 16
#define GL_SYNC_GPU_COMMANDS_COMPLETE 1
#define GL_SYNC_FLUSH_COMMANDS_BIT 2
#define GL_TIMEOUT_EXPIRED 3
#define GL_ALREADY_SIGNALED 4
#define memory_order_acquire 0
#define atomic_load_explicit(p,o) (*(p))
#define AUDIT_GL_RESULT(type,kind,label,amount,call) (call)
#define AUDIT_GL(kind,label,amount,call) (call)
#include "ring_type.h"
static uint32_t ring_turns;
static struct { gl_ring stream, uniforms; uint64_t frame, uniform_epoch; void *constant_bound[2]; uint32_t last_block_size[4]; } G;
static int h5q_active=1, finishes, fences, waits, deletes, pending_gpu_reads, ring_calls;
static uint64_t h5q_completed;
static void glFinish(void) { ++finishes; pending_gpu_reads=0; }
static GLsync glFenceSync(GLenum condition, unsigned flags) { (void)condition;(void)flags; return ++fences; }
static void glDeleteSync(GLsync sync) { assert(sync); ++deletes; }
static GLenum glClientWaitSync(GLsync sync, unsigned flags, uint64_t timeout) {
    (void)flags;(void)timeout;assert(sync);++waits;pending_gpu_reads=0;return GL_ALREADY_SIGNALED;
}
static void void_blocking_begin(void) {}
static void void_blocking_end(void) {}
/* gles-ring-finish-original: the ring as before; the fences have their own model in test_gles_ring_fence.py */
static void h5q_ring_fence(uint32_t ring, uint32_t chunk) { (void)ring;(void)chunk;assert(ring_calls++ < 0); }
static void h5q_ring_wait(uint32_t ring, uint32_t chunk) { (void)ring;(void)chunk;assert(ring_calls++ < 0); }
static uint64_t h5q_now_ns(void) { return 0; }
#define LOGGL(...) ((void)0)
#include "ring.h"
int main(void) {
    G.frame=10; h5q_completed=6;
    gl_ring r={0};r.chunks=3;r.chunk_size=1024;r.fence_frame[1]=7;
    pending_gpu_reads=1; assert(ring_next_chunk(&r));
    assert(finishes==1 && !pending_gpu_reads && r.fence_frame[0]==10 && !r.fence_frame[1]);
    assert(r.chunk==1 && r.used==1024 && G.frame==10 && h5q_completed==6);
    r.fence_frame[2]=6; assert(ring_next_chunk(&r)); assert(finishes==1 && !waits && !fences);
    G.stream.chunks=3;G.stream.chunk_size=1024;hold_ring_fences=1;
    assert(ring_next_chunk(&G.stream) && !G.stream.fence_frame[0]);
    assert(ring_next_chunk(&G.stream) && !G.stream.fence_frame[1]);
    assert(!ring_next_chunk(&G.stream) && G.stream.chunk==2); /* current draw still owns held chunks */
    pending_gpu_reads=1;held_fence_flush();
    assert(G.stream.fence_frame[0]==10 && G.stream.fence_frame[1]==10 && !held_leave_n);
    h5q_completed=9;assert(ring_next_chunk(&G.stream));
    assert(finishes==2 && !pending_gpu_reads && !G.stream.fence_frame[0]);
    assert(G.frame==10 && h5q_completed==9); /* no unsafe global completion advance */
    h5q_completed=10;
    assert(ring_next_chunk(&G.stream)); assert(ring_next_chunk(&G.stream)); assert(finishes==2);
    G.uniforms.chunks=2;G.uniforms.chunk_size=64;G.last_block_size[0]=99;
    assert(ring_next_chunk(&G.uniforms) && !G.last_block_size[0]);
    assert(!fences && !waits && !deletes);
    h5q_active=0;gl_ring old={0};old.chunks=2;old.chunk_size=64;old.fence[1]=99;
    assert(ring_next_chunk(&old)); assert(fences==1 && waits==1 && deletes==1 && finishes==2);
    puts("PASS worker ring: completed frame skips replies, unknown/current frame finishes before CPU reuse, held draw guard, frame watermark unchanged, inline fences retained");
}
'''
        compile_probe('gles_worker_ring', harness, {'ring_type.h': ring_type, 'ring.h': ring})

    def test_worker_lifetimes_and_fallback(self):
        header = (ROOT / 'android/render/h5r_gles_async.h').read_text(encoding='utf8')
        queue = (ROOT / 'android/render/h5r_gles_submit.h').read_text(encoding='utf8')
        wrapper = function(queue, 'static void h5q_glGenTextures(')
        record = re.search(r'typedef struct \{[^\n]*\} h5q_args_glDrawElements;', queue).group()
        wrapper += '\n' + record + '\n' + function(queue, 'static void h5q_run_glDrawElements(')
        wrapper += '\n' + function(queue, 'static void h5q_glDrawElements(')
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define memory_order_relaxed __ATOMIC_RELAXED
#define memory_order_acquire __ATOMIC_ACQUIRE
#define memory_order_release __ATOMIC_RELEASE
#define memory_order_acq_rel __ATOMIC_ACQ_REL
#define atomic_init __c11_atomic_init
#define atomic_load_explicit __c11_atomic_load
#define atomic_store_explicit __c11_atomic_store
#define atomic_exchange_explicit __c11_atomic_exchange
#define atomic_fetch_add_explicit __c11_atomic_fetch_add
#define atomic_fetch_sub_explicit __c11_atomic_fetch_sub
#define atomic_load(p) __c11_atomic_load(p,__ATOMIC_SEQ_CST)
#define atomic_store(p,v) __c11_atomic_store(p,v,__ATOMIC_SEQ_CST)
typedef unsigned GLuint, GLenum;
typedef int GLsizei;
typedef void *GLsync;
#define GL_FRAMEBUFFER 1
#define GL_FRAMEBUFFER_COMPLETE 2
#define GL_ALREADY_SIGNALED 3
#define GL_CONDITION_SATISFIED 4
#define GL_TIMEOUT_EXPIRED 5
#define GL_SYNC_FLUSH_COMMANDS_BIT 6
#define GL_SYNC_GPU_COMMANDS_COMPLETE 7
#define GL_WAIT_FAILED 8
#define GL_NO_ERROR 0
#define GL_CONTEXT_LOST 0x507
#define EGL_NO_CONTEXT NULL
static int no_context, wait_failed, finish_error, no_fence;
static void *eglGetCurrentContext(void) {return no_context ? NULL : (void *)1;}
static int h5q_active = 1, worker, replies, logs, finish, timeout, fail_names, error, incomplete;
static unsigned next_name, generated, deleted, fences, deleted_sync;
static void gen(GLsizei n, GLuint *names) {
    assert(worker || !h5q_active); generated += n;
    for (int i = 0; i < n; ++i) names[i] = fail_names ? 0 : ++next_name;
}
static void del(GLsizei n, const GLuint *names) { assert(worker); for (int i=0;i<n;++i) assert(names[i]); deleted += n; }
#define glGenTextures gen
#define glGenBuffers gen
#define glGenFramebuffers gen
#define glGenRenderbuffers gen
#define glGenSamplers gen
#define glGenQueries gen
#define glGenVertexArrays gen
#define glDeleteTextures del
#define glDeleteBuffers del
#define glDeleteFramebuffers del
#define glDeleteRenderbuffers del
#define glDeleteSamplers del
#define glDeleteQueries del
#define glDeleteVertexArrays del
static GLenum glGetError(void) { assert(worker || !h5q_active); unsigned e=error; error=0; return e; }
static GLenum glCheckFramebufferStatus(GLenum target) { assert(worker && target==GL_FRAMEBUFFER); return incomplete ? 99 : GL_FRAMEBUFFER_COMPLETE; }
static GLenum glClientWaitSync(GLsync sync, unsigned flags, uint64_t ns) { assert((worker || !h5q_active) && sync); if(wait_failed)return GL_WAIT_FAILED; return timeout && !ns ? GL_TIMEOUT_EXPIRED : GL_ALREADY_SIGNALED; }
static GLsync glFenceSync(GLenum cond, unsigned flags) { assert(worker || !h5q_active); if(no_fence)return NULL; return (void *)(uintptr_t)++fences; }
static void glDeleteSync(GLsync sync) { assert((worker || !h5q_active) && sync); ++deleted_sync; }
static void glFinish(void) { assert(worker || !h5q_active); ++finish;error=finish_error; }
static void glFlush(void) { assert(worker || !h5q_active); }
static void test_log(const char *format,...) { (void)format; ++logs; }
#define LOGGL(...) test_log(__VA_ARGS__)
typedef struct { void (*run)(void *); void *data; } record;
static record records[8192];
static unsigned head, tail;
static void step(void) { record r=records[tail++]; worker=1; r.run(r.data); worker=0; free(r.data); }
static void drain(void) { while (tail < head) step(); }
static void *h5q_begin(void (*run)(void *), size_t bytes) {
    assert(head < 8192); void *p=calloc(1,bytes ? bytes : 1); assert(p);
    records[head++]=(record){run,p}; return p;
}
static void h5q_end(void *p,int reply) { if(reply) { ++replies; drain(); } }
static void h5q_publish(void) {}
typedef struct { GLsizei n; GLuint *textures; } h5q_args_glGenTextures;
static void h5q_run_glGenTextures(void *data) { h5q_args_glGenTextures *p=data; gen(p->n,p->textures); }
static uint64_t geometry_clock, geometry_cpu_clock;
static unsigned geometry_clock_reads;
static uint64_t h5q_now_ns(void) {++geometry_clock_reads;return geometry_clock;}
static uint64_t fixture_cpu_ns(void) {++geometry_clock_reads;return geometry_cpu_clock;}
#define H5Q_GEOMETRY_CPU_NS fixture_cpu_ns
static void glDrawElements(GLenum mode,GLsizei count,GLenum type,const void *indices) {
    assert(!h5q_active || worker);assert(mode==4 && count==123 && type==2 && indices==(const void *)64);
    geometry_clock+=200;geometry_cpu_clock+=200;
}
static void h5q_event_signal(void) {}
static uint64_t h5q_event_idle_timeout(unsigned geometry) {(void)geometry;return 500000;}
static _Atomic uint64_t h5q_head;
static _Atomic int h5q_quit;
#include "async.h"
#include "wrapper.h"
int main(void) {
    assert(!h5q_event_idle_worker(0));
    h5q_device_reset_worker(NULL);
    h5q_geometry_reset_worker(NULL);
    h5q_geometry_draw_kind=2;h5q_geometry_draw_span=70000;
    h5q_glDrawElements(4,123,2,(const void *)64);
    h5q_geometry_draw_kind=0;h5q_geometry_draw_span=0;
    geometry_clock+=999999; /* Queue delay is not part of a GL call sample. */
    h5q_geometry_end args = { &h5q_geometry_slots[0], {0}, 1,0 };
    args.producer.generation = 73; args.producer.prepare_ns = 900;
    h5q_geometry_end *end = h5q_begin(h5q_geometry_run_end, sizeof *end);
    *end = args; h5q_end(end, 0);
    assert(!atomic_load(&args.slot->ready));
    drain(); assert(atomic_load(&args.slot->ready));
    assert(args.slot->frame.sparse_ns==200 && args.slot->frame.sparse_draws==1);
    assert(args.slot->frame.sparse_spans==70000 && args.slot->frame.sparse_indices==123 && args.slot->frame.generation==73);
    assert(args.slot->frame.prepare_ns==900 && !replies);
    h5q_active=0;h5q_geometry_draw_kind=1;
    h5q_glDrawElements(4,123,2,(const void *)64);h5q_geometry_draw_kind=0;
    h5q_geometry_run_end(&args);h5q_active=1;
    assert(args.slot->frame.dense_ns==200 && args.slot->frame.dense_draws==1 && !args.slot->frame.sparse_draws);
    unsigned clock_reads=geometry_clock_reads;
    h5q_glDrawElements(4,123,2,(const void *)64);drain();
    assert(geometry_clock_reads==clock_reads); /* Unsampled calls read no clocks. */
    h5q_event_watch_enabled=0;
    assert(!h5q_background_pending());
    GLuint ids[512];
    for (unsigned k=0;k<H5Q_POOL_COUNT;++k) h5q_pool_refill(k);
    assert(!generated && !replies); drain(); assert(generated==7*64);
    unsigned commands=head;
    for(unsigned i=0;i<64;++i) h5q_glGenTextures(1,&ids[i]);
    assert(!replies && head==commands+1); /* only one outstanding refill */
    for(unsigned i=0;i<64;++i) for(unsigned j=0;j<i;++j) assert(ids[i]!=ids[j]);
    h5q_glGenTextures(1,&ids[64]); assert(replies==1); /* exhausted: FIFO sync fallback */
    for(unsigned i=65;i<512;++i) { h5q_glGenTextures(1,&ids[i]); if(i%20==0) drain(); }
    for(unsigned i=0;i<512;++i) for(unsigned j=0;j<i;++j) assert(ids[i]!=ids[j]);
    h5q_validation *s=h5q_validation_new(); assert(s && !h5q_validation_failed(s));
    char label[]="texture alive"; int r=replies;
    h5q_validate(s,0,label); memset(label,'x',sizeof label-1);
    assert(!h5q_validation_failed(s) && replies==r); error=0x505; drain();
    assert(h5q_validation_failed(s) && logs==1 && atomic_load(&s->refs)==1);
    h5q_validation_release(s);
    s=h5q_validation_new(); h5q_validate(s,1,"evicted FBO");
    assert(atomic_load(&s->refs)==2); h5q_validation_release(s);
    incomplete=1; drain(); incomplete=0; assert(logs==2); /* worker holds final ref */
    s=h5q_validation_new(); h5q_validate(s,0,"success"); drain();
    assert(!h5q_validation_failed(s)); h5q_validation_release(s);
    h5q_event *event=h5q_event_new(); assert(event && h5q_event_ready(event));
    timeout=1; h5q_event_issue(event); assert(!h5q_event_ready(event));
    unsigned queued=head; assert(!h5q_event_ready(event) && head==queued);
    drain(); assert(!atomic_load(&event->completed) && atomic_load(&event->refs)==1);
    assert(!h5q_event_ready(event)); /* generation 1 poll still queued */
    h5q_event_issue(event); /* producer has already reissued generation 2 */
    timeout=0; step(); assert(atomic_load(&event->completed)==1);
    assert(!h5q_event_ready(event)); /* an old completion cannot satisfy generation 2 */
    timeout=1; drain(); assert(atomic_load(&event->completed)==1);
    assert(!h5q_event_ready(event)); timeout=0; drain();
    assert(h5q_event_ready(event) && atomic_load(&event->completed)==2 && replies==r);
    h5q_event_issue(event); assert(!h5q_event_ready(event));
    h5q_event_destroy(event); drain(); /* callbacks retain state after game-side destruction */
    assert(deleted_sync==fences);
    unsigned previous_fences=fences;
    timeout=1;
    for(unsigned i=1;i<=16;++i) h5q_frame_close(i,0);
    assert(replies==r && atomic_load(&h5q_completed)==0); drain();
    assert(atomic_load(&h5q_completed)==8 && fences==previous_fences+16); /* slot reuse waits on worker */
    h5q_frame_close(17,1); assert(replies==r+1 && finish==1 && atomic_load(&h5q_completed)==17);
    r=replies; previous_fences=fences; int f=finish;
    h5q_ring_fence(0,3); h5q_ring_fence(1,15); h5q_ring_fence(0,3); assert(replies==r); drain();
    assert(fences==previous_fences+3 && deleted_sync+2>=fences-8);
    h5q_ring_wait(0,3); assert(replies==r+1 && finish==f);     /* waits for its fence only */
    h5q_ring_wait(1,2); assert(replies==r+2 && finish==f+1);   /* a chunk without a fence: glFinish */
    h5q_async_cleanup(); drain(); assert(deleted_sync==fences && atomic_load(&h5q_completed)==0);
    h5q_ring_wait(0,3); assert(finish==f+2);                   /* nothing of the old context is left */
    for(unsigned k=0;k<H5Q_POOL_COUNT;++k) assert(!atomic_load(&h5q_pools[k].head));
    fail_names=1; h5q_pool_refill(H5Q_POOL_TEXTURE); drain();
    assert(!h5q_pool_take(H5Q_POOL_TEXTURE,1,ids)); drain(); fail_names=0;
    h5q_active=0; r=replies; h5q_glGenTextures(1,ids); assert(ids[0] && replies==r);
    puts("PASS pools: prefill/refill/unique/wrap/exhaustion/failure/cleanup/inline; validation: FIFO/failure/early-release; fences: async/reuse/CPU-wait; events: cached poll/reissue/old-generation/destruction");
}
'''
        compile_probe('gles_async_resources', harness, {'async.h': header, 'wrapper.h': wrapper, 'h5r_geometry.h': (ROOT / 'android/render/h5r_geometry.h').read_text(encoding='utf8')},
                      compiler_override=COMPILER, extra_flags=('/clang:-Wno-unused-parameter',))

    def test_production_ordering_and_legacy_parity(self):
        from port_patches import legacy_ui_branch
        source = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        queue = (ROOT / 'android/render/h5r_gles_submit.h').read_text(encoding='utf8')
        for name in ['Textures', 'Buffers', 'Framebuffers', 'Renderbuffers', 'Samplers', 'Queries', 'VertexArrays']:
            body = function(queue, 'static void h5q_glGen' + name + '(')
            self.assertLess(body.index('h5q_pool_take'), body.index('h5q_end(p, 1)'))
            self.assertNotIn('#ifndef HOMM5_LEGACY_UI', body)
        for name in ['h5q_glBufferData', 'h5q_buffer_storage']:
            body = function(queue, 'static void ' + name + '(')
            self.assertIn('h5q_end(p, data != NULL)', body)
            self.assertNotIn('#ifndef HOMM5_LEGACY_UI', body)
        create = function(source, 'static int gl_image_create(')
        self.assertLess(create.index('glTexStorage2D'), create.index('h5q_validate(t->validation, 0, label)'))
        poll = function(source, 'static void frames_poll(')
        self.assertLess(poll.index('atomic_load_explicit'), poll.index('glClientWaitSync'))
        close = function(source, 'static void frames_close(')
        self.assertIn('h5q_frame_close(G.frame++, 0)', close)
        self.assertIn('h5q_end(p, 1)', function(queue, 'static void h5q_glFinish('))
        issue = function(source, 'static void gl_query_issue(')
        self.assertLess(issue.index('h5q_event_issue(q->event)'), issue.index('glFenceSync'))
        result = function(source, 'static int gl_query_result(')
        self.assertLess(result.index('h5q_event_ready(q->event)'), result.index('glClientWaitSync'))
        shutdown = function(source, 'static void gl_shutdown(')
        self.assertLess(shutdown.index('h5q_async_cleanup()'), shutdown.index('eglMakeCurrent'))
        legacy = legacy_ui_branch(source.encode(), True).decode()
        for symbol in ['h5q_validation', 'h5q_event', 'h5q_frame_close', 'h5q_pool_refill', 'h5q_completed', 'ring_worker_reuse', 'fence_frame']:
            self.assertIn(symbol, legacy)


if __name__ == '__main__':
    unittest.main()
