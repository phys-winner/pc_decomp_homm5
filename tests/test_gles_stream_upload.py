"""Run production GLES ordered uploads against mapped/fallback ring storage."""
import unittest
from test_static_tls import ROOT, compile_probe

HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned int GLenum;
typedef intptr_t GLintptr;
typedef ptrdiff_t GLsizeiptr;
#define GL_COPY_WRITE_BUFFER 1
#define GL_MAP_WRITE_BIT 2
#define GL_MAP_UNSYNCHRONIZED_BIT 4
#define AUDIT_GL(kind,label,amount,call) (call)
#define AUDIT_GL_RESULT(type,kind,label,amount,call) (call)
typedef struct { unsigned name; uint32_t used,align,chunk_size,chunk; uint8_t *ptr; } gl_ring;
static uint8_t storage[1024];
static unsigned maps,unmaps,wraps;
static int fail_map,fail_next;
static void glBindBuffer(GLenum target,unsigned name) { assert(target==1 && name==7); }
static void *glMapBufferRange(GLenum target,GLintptr at,GLsizeiptr size,unsigned flags) {
 assert(target==1 && flags==6 && at>=0 && at+size<=1024);++maps;
 return fail_map?NULL:storage+at;
}
static int glUnmapBuffer(GLenum target) {assert(target==1);++unmaps;return 1;}
static int ring_next_chunk(gl_ring *r) {if(fail_next) return 0;++wraps;r->chunk=1-r->chunk;r->used=r->chunk*r->chunk_size;return 1;}
static struct { gl_ring stream; } G;
static unsigned owner;
static void own_thread(void) {++owner;}
/* h5r_gather.h needs clang; its copy is checked by test_h5r_gather.py. */
static void h5r_gather_copy(uint8_t *dst,const uint8_t *src,const uint32_t *order,uint32_t n,uint32_t stride)
{ for(uint32_t i=0;i<n;++i) memcpy(dst+(size_t)i*stride,src+(size_t)order[i]*stride,stride); }
#include "actual.h"
static uint32_t state=1;
static uint32_t rnd(void) {state^=state<<13;state^=state>>17;state^=state<<5;return state;}
/* The copy that finds the range: the ring positions of ring_put, the bytes, nothing past them, the range. */
static void indices(void) {
 static uint8_t raw[1200];
 for(unsigned round=0;round<200000;++round) {
  uint32_t isize=rnd()%2?4:2,count=rnd()%(rnd()%4?40u:512u/isize+4u),lo=77,hi=88,low=UINT32_MAX,high=0;
  uint8_t *from=raw+isize*(rnd()%8);unsigned narrow=rnd()%3;
  for(uint32_t i=0;i<count;++i) {
   uint32_t v=narrow?1000+rnd()%50:rnd();if(rnd()%64==0)v=rnd()%2?UINT32_MAX:0;if(isize==2)v&=0xFFFF;
   memcpy(from+i*isize,&v,isize);if(v<low)low=v;if(v>high)high=v;
  }
  gl_ring at={7,rnd()%64*16,16,512,0,storage};at.chunk=at.used/512;
  uint8_t guard[1024];memset(storage,0x5A,sizeof storage);
  gl_ring twin=at;fail_next=rnd()%16==0;
  uint32_t put=ring_put(&twin,from,count*isize);memcpy(guard,storage,1024);memset(storage,0x5A,sizeof storage);
  G.stream=at;uint32_t placed=h5r_gles_place_indices(from,isize,count,&lo,&hi);fail_next=0;
  assert(placed==put && G.stream.used==twin.used && G.stream.chunk==twin.chunk && !memcmp(guard,storage,1024));
  if(placed!=UINT32_MAX)assert(lo==low && hi==high);else assert(lo==77 && hi==88);
 }
 assert(owner==200000);
 G.stream.ptr=NULL;uint32_t lo=1,hi=2;assert(h5r_gles_place_indices(raw,2,4,&lo,&hi)==UINT32_MAX && lo==1 && hi==2 && owner==200000);
}
int main(void) {
 indices();
 uint8_t source[13*64];uint32_t order[64];
 for(unsigned i=0;i<sizeof source;++i) source[i]=(uint8_t)(i*31+i/13);
 for(unsigned i=0;i<64;++i) order[i]=(i*29)%64;
 for(unsigned persistent=0;persistent<2;++persistent) {
  gl_ring r={7,0,16,512,0,persistent?storage:NULL};
  for(unsigned n=1;n<=38;++n) {
   uint32_t size=n*13,at=ring_put_ordered(&r,source,size,order,13,0);
   assert(at!=UINT32_MAX && !(at%16));
   for(unsigned i=0;i<n;++i) assert(!memcmp(storage+at+i*13,source+order[i]*13,13));
   assert(r.used==at+(size+15)/16*16);
  }
  uint32_t at=ring_put(&r,source,17);assert(!memcmp(storage+at,source,17));
  uint32_t used=r.used;assert(ring_put(&r,source,513)==UINT32_MAX && r.used==used);
 }
 assert(maps && maps==unmaps && wraps);
 {gl_ring held={7,500,16,512,0,storage};fail_next=1;
  assert(ring_put_ordered(&held,source,26,order,13,0)==UINT32_MAX && held.used==500 && held.chunk==0);fail_next=0;}
 gl_ring r={7,0,16,512,0,NULL};fail_map=1;
 assert(ring_put_ordered(&r,source,13,order,13,0)==UINT32_MAX && !r.used && maps==unmaps+1);
 puts("PASS ordered uploads: both mapping paths, repeated chunk wrap, byte identity, alignment, oversize, refused chunk advance and map failure");
 return 0;
}
'''

class GlesStreamUploadTest(unittest.TestCase):
    def test_ordered_uploads(self):
        source = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf-8')
        start = source.index('static uint32_t ring_take(')
        end = source.index('static int gles_submit_enabled(', start)
        # MSVC host probe treats ignored glUnmapBuffer's result as a warning.
        actual = source[start:end].replace(' restrict ', ' ').replace('AUDIT_GL_RESULT(GLboolean, unmap, "glUnmapBuffer", 0, glUnmapBuffer(GL_COPY_WRITE_BUFFER))', '(void)glUnmapBuffer(GL_COPY_WRITE_BUFFER)')
        compile_probe('gles_stream_upload', HARNESS, {'actual.h': actual}, extra_flags=('/O2',))
        for name, old, new in (('low', 'low = v < low ? v : low;', 'low = i && v < low ? v : low;'),
                               ('wide', 'hi = v > hi ? v : hi;', 'hi = (int32_t)v > (int32_t)hi ? v : hi;'),
                               ('place', 'ring_take(&G.stream, count * isize)', 'ring_take(&G.stream, count * 4u)'),
                               ('refused', 'if (at != UINT32_MAX) index_copy(', 'index_copy(')):
            with self.subTest(broken=name):
                self.assertEqual(actual.count(old), 1, old)
                with self.assertRaises(AssertionError):
                    compile_probe('gles_stream_upload_' + name, HARNESS, {'actual.h': actual.replace(old, new)}, extra_flags=('/O2',))

    def test_display_queries_once_per_frame(self):
        source = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf-8')
        start = source.index('int h5r_gles_display_size(')
        end = source.index('/* Enable with H5R_GLES_AUDIT', start)
        actual = source[start:end].replace('void_android_display_size && ', '')
        harness = r'''#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static struct { uint64_t frame, display_frame; int display_w,display_h,display_ok; } G;
static int queries, width=1920, height=1080, valid=1;
static int void_android_display_size(int *w,int *h) {++queries;*w=width;*h=height;return valid;}
#include "actual.h"
int main(void) {
 int w,h;
 for(G.frame=1;G.frame<=100;++G.frame) {
  width=(int)G.frame*10;height=(int)G.frame*5;
  for(int i=0;i<1000;++i) {assert(h5r_gles_display_size(&w,&h));assert(w==width && h==height);}
  assert(queries==(int)G.frame);
 }
 valid=0;assert(!h5r_gles_display_size(&w,&h));assert(queries==101);
 valid=1;assert(!h5r_gles_display_size(&w,&h));assert(queries==101);
 ++G.frame;assert(h5r_gles_display_size(&w,&h));assert(queries==102);
 memset(&G,0,sizeof G);G.frame=1;width=640;height=480;
 assert(h5r_gles_display_size(&w,&h) && w==640 && h==480 && queries==103);
 puts("PASS display cache: 100000 UI retries, resize on next frame, failed query, device recreation");
 return 0;
}
'''
        compile_probe('gles_display_cache', harness, {'actual.h': actual})

if __name__ == '__main__':
    unittest.main()
