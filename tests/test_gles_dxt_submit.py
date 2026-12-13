"""DXT queue ownership, real block decoding and FIFO wrap/oversize behavior."""
import re
import unittest

from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe


class DxtSubmitTests(unittest.TestCase):
    def test_structure_and_backend_fallback(self):
        objects = (ROOT / 'android/render/h5r_objects.c').read_text(encoding='utf8')
        gl = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        vk = (ROOT / 'android/render/h5r_vulkan.c').read_text(encoding='utf8')
        queue = (ROOT / 'android/render/h5r_gles_submit.h').read_text(encoding='utf8')
        upload = function(objects, 'static void texture_upload_rect_now(')
        deferred = function(objects, 'static void texture_upload_rect(')
        self.assertLess(deferred.index('texture_defer_upload'), deferred.index('texture_upload_rect_now'))
        self.assertLess(upload.index('try_image_upload_guest'), upload.index('gpu_rows('))
        self.assertLess(upload.index('if (t->img.native)'), upload.index('try_image_upload_guest'))
        self.assertIn('if (!queued)', upload)
        self.assertIn('t->mips_dirty = 1', upload)
        hook = function(gl, 'static int gl_try_image_upload_guest(')
        self.assertIn('!h5q_active', hook)
        self.assertIn('img->native', hook)
        self.assertIn('H5R_TEX_3D', hook)
        self.assertIn('img->gpu != H5R_GPU_RGBA8 && img->gpu != H5R_GPU_ETC2_RGBA', hook)
        self.assertLess(hook.index('bind_scratch(t)'), hook.index('h5q_upload_dxt('))
        self.assertIn('GL_UNPACK_ROW_LENGTH, 0', hook)
        self.assertIn('vk_finish,\n    NULL,', vk)
        producer = function(queue, 'static int h5q_upload_dxt(')
        worker = function(queue, 'static void h5q_run_dxt(')
        self.assertNotIn('d3d_format_convert', producer)
        self.assertIn('d3d_format_convert', worker)
        self.assertIn('h5r_store_etc2_rgba', worker)
        record = queue[queue.index('typedef struct h5q_dxt'):queue.index('} h5q_dxt;')]
        self.assertNotRegex(record, r'h5r_image|gl_tex|d3d_format\s*\*')
        self.assertIn('h5q_wait(h5q_written)', function(queue, 'static void h5q_stop('))

    def test_decode_ownership_wrap_oversize_and_oom(self):
        queue = (ROOT / 'android/render/h5r_gles_submit.h').read_text(encoding='utf8')
        fmt = (ROOT / 'android/host/d3d9_format.c').read_text(encoding='utf8')
        internal = (ROOT / 'android/host/d3d9_internal.h').read_text(encoding='utf8')
        declarations = re.search(r'enum \{\n    CONV_NONE.*?} d3d_format;', internal, re.S)[0]
        decoder = fmt[fmt.index('uint32_t d3d_format_pitch('):]
        core = function(queue, 'static void *h5q_begin(') + function(queue, 'static void h5q_end(')
        dxt = queue[queue.index('typedef struct h5q_dxt'):queue.index('\n#define ', queue.index('typedef struct h5q_dxt'))]
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned GLenum;
typedef int GLint, GLsizei;
#define GL_RGBA 0x1908
#define GL_UNSIGNED_BYTE 0x1401
#include "formats.h"
static int fail_alloc, worker_running, logs, uploads, replies, wraps,void_verbose;
typedef struct h5r_dxt_job {void *rgba;} h5r_dxt_job;
static int h5q_creator_mask;
static h5r_dxt_job *h5r_dxt_submit(int conv,const uint8_t *src,uint32_t w,uint32_t h,uint32_t pitch,const void *mask);
static const void *h5r_dxt_wait(h5r_dxt_job *j){return j->rgba;}
static void h5r_dxt_release(h5r_dxt_job *j){free(j->rgba);free(j);}
static void *checked_malloc(size_t size) {
    if (fail_alloc) return NULL;
    return malloc(size);
}
#define malloc checked_malloc
#include "decoder.h"
static h5r_dxt_job *h5r_dxt_submit(int conv,const uint8_t *src,uint32_t w,uint32_t h,uint32_t pitch,const void *mask){
    (void)mask;if(w<256 || fail_alloc)return NULL;
    h5r_dxt_job *j=malloc(sizeof *j);if(!j)return NULL;
    d3d_format f={0};f.conv=conv;f.gl_bits=32;size_t n;
    if(!d3d_format_convert(&f,src,w,h,pitch,&j->rgba,&n,0)){free(j);return NULL;}return j;
}
#define H5Q_BYTES 4096u
typedef struct h5q_record { uint32_t size, unused; void (*run)(void *); } h5q_record;
static uint8_t *h5q_ring;
static uint64_t h5q_written, h5q_tail;
static unsigned h5q_unpublished;
static int h5q_active = 1;
#define memory_order_acquire 0
#define atomic_load_explicit(p, order) (*(p))
static void h5q_reassert_game(int force) { (void)force; }
static void h5q_publish(void) {}
static void h5q_wait(uint64_t target) {
    ++replies;
    while (h5q_tail < target) {
        h5q_record *r = (h5q_record *)(h5q_ring + h5q_tail % H5Q_BYTES);
        if (r->run) { worker_running = 1; r->run(r + 1); worker_running = 0; }
        else ++wraps;
        h5q_tail += r->size;
    }
}
#include "core.h"
typedef struct { uint8_t *rgba; uint32_t w, h; GLenum target; GLint level, x, y; int etc2; } expected;
static expected expectations[256];
static unsigned next_expected, expected_count;
static int encoding;
static int h5r_store_etc2_rgba(const uint8_t *pixels, uint32_t w, uint32_t h, uint32_t pitch, uint8_t *dst) {
    expected *e = &expectations[next_expected];
    assert(worker_running && e->etc2 && w == e->w && h == e->h && pitch == w * 4);
    assert(!memcmp(pixels, e->rgba, (size_t)w * h * 4));
    memset(dst, 0xa5, ((size_t)w + 3) / 4 * (((size_t)h + 3) / 4) * 16);
    ++encoding;
    return 1;
}
static void glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h,
    GLenum format, GLenum type, const void *pixels) {
    expected *e = &expectations[next_expected++];
    assert(worker_running && !e->etc2 && target == e->target && level == e->level && x == e->x && y == e->y);
    assert((uint32_t)w == e->w && (uint32_t)h == e->h && format == GL_RGBA && type == GL_UNSIGNED_BYTE);
    assert(!memcmp(pixels, e->rgba, (size_t)w * h * 4));
    free(e->rgba); ++uploads;
}
static void glCompressedTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h,
    GLenum format, GLsizei size, const void *pixels) {
    expected *e = &expectations[next_expected++];
    assert(worker_running && e->etc2 && target == e->target && level == e->level && x == e->x && y == e->y);
    assert((uint32_t)w == e->w && (uint32_t)h == e->h && format == 0x9278);
    assert(size == ((w + 3) / 4) * ((h + 3) / 4) * 16 && ((const uint8_t *)pixels)[size - 1] == 0xa5);
    free(e->rgba); ++uploads;
}
static GLenum glGetError(void) { return 0; }
#define void_log(...) (++logs)
#include "dxt.h"
static void enqueue(int conv, uint32_t w, uint32_t h, uint32_t padding, int etc2, unsigned face) {
    uint32_t row = ((w + 3) / 4) * (conv == CONV_DXT1 ? 8u : 16u), pitch = row + padding;
    size_t bytes = (size_t)pitch * ((h + 3) / 4);
    uint8_t *src = malloc(bytes); assert(src);
    for (size_t i = 0; i < bytes; ++i) src[i] = (uint8_t)(i * 43u + face * 17u);
    d3d_format f = {0}; f.conv = conv; f.gl_bits = 32;
    void *rgba = NULL; size_t decoded_size = 0;
    assert(d3d_format_convert(&f, src, w, h, pitch, &rgba, &decoded_size, 0) == rgba);
    assert(decoded_size == (size_t)w * h * 4);
    GLenum target = 0x8515 + face;
    expectations[expected_count++] = (expected){rgba,w,h,target,2,4,8,etc2};
    assert(h5q_upload_dxt(target,2,4,8,w,h,conv,etc2,0x9278,src,pitch));
    /* No command may retain this storage once an asynchronous Unlock returns. */
    memset(src, 0xff, bytes); free(src);
}
static int marker;
static void mark(void *p) { assert(worker_running); marker = *(int *)p; }
int main(void) {
    h5q_ring = malloc(H5Q_BYTES); assert(h5q_ring);
    for (unsigned i = 0; i < 72; ++i) {
        int conv = (int)(i % 3) + CONV_DXT1;
        enqueue(conv, 1 + i % 13, 1 + i % 11, 24, 0, i % 6);
    }
    h5q_wait(h5q_written);
    assert(wraps && uploads == 72 && next_expected == expected_count);
    enqueue(CONV_DXT5, 7, 5, 32, 1, 5);
    h5q_wait(h5q_written); assert(encoding == 1 && uploads == 73);
    int *p = h5q_begin(mark, sizeof *p); *p = 1; h5q_end(p, 0);
    int old_replies = replies;
    enqueue(CONV_DXT5, 64, 64, 16, 0, 3);
    assert(replies > old_replies && marker == 1 && uploads == 74);
    p = h5q_begin(mark, sizeof *p); *p = 2; h5q_end(p, 0);
    h5q_wait(h5q_written); assert(marker == 2);
    uint8_t block[16] = {0};
    assert(h5q_upload_dxt(0x8515,0,0,0,4,4,CONV_DXT5,0,0,block,16));
    fail_alloc = 1; h5q_wait(h5q_written); fail_alloc = 0;
    assert(logs == 1 && uploads == 74);
    int before=uploads;int old_waits=replies;
    enqueue(CONV_DXT5,256,259,32,0,2); /* job metadata only, source freed before GL */
    assert(replies==old_waits && uploads==before);
    h5q_wait(h5q_written);assert(uploads==before+1);
    enqueue(CONV_DXT3,257,259,16,1,1); /* pooled pixels feed the unchanged ETC2 stage */
    h5q_wait(h5q_written);assert(uploads==before+2 && encoding==2);
    h5q_active = 0;
    assert(!h5q_upload_dxt(0x8515,0,0,0,4,4,CONV_DXT5,0,0,block,16));
    free(h5q_ring);
    puts("PASS DXT1/3/5: odd/tiny/padded rects, cube metadata, source lifetime, FIFO wrap, ETC2, oversize, OOM, inline");
    return 0;
}
'''
        compile_probe('gles_dxt_submit', harness, {'formats.h': declarations, 'decoder.h': decoder,
                                                  'core.h': core, 'dxt.h': dxt})


if __name__ == '__main__':
    unittest.main()
