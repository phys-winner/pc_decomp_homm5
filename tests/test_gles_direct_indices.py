"""Exercise production direct-index ring version lifetimes and partial writes."""
import unittest
from test_static_tls import ROOT, compile_probe

class DirectIndicesTest(unittest.TestCase):
    def test_versions(self):
        source = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        actual = source[source.index('static uint32_t ib_reserve('):source.index('static void *gl_buffer_create(')]
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define GL_ELEMENT_ARRAY_BUFFER 1
#define H5R_WRITE_PLAIN 0
#define H5R_WRITE_DISCARD 1
#define H5R_WRITE_NOOVERWRITE 2
static int h5r_gles_direct_ib=1;
typedef struct { unsigned name; uint32_t used,align,chunk_size,chunk; uint8_t *ptr; } gl_ring;
typedef struct { int index,dynamic,ib_live; uint32_t size,ib_at,ib_lo,ib_hi; uint64_t ib_epoch; } gl_buf;
static struct { gl_ring ib; uint64_t ib_epoch[2]; } G;
static uint8_t storage[128];
static int map_fail;
static int ring_create(gl_ring *r,unsigned target,uint32_t size,uint32_t chunks,uint32_t align) {
 (void)size;assert(target==1 && chunks==16);r->name=1;r->chunk_size=64;r->align=align;r->ptr=map_fail?NULL:storage;return 1;
}
static int ring_next_chunk(gl_ring *r) {r->chunk=1-r->chunk;r->used=r->chunk*64;++G.ib_epoch[r->chunk];return 1;}
static void void_blocking_begin(void) {}
static void void_blocking_end(void) {}
#include "actual.h"
int main(void) {
 uint8_t a[32],b[32];memset(a,17,32);memset(b,29,32);
 gl_buf g={.index=1,.dynamic=1,.size=32};
 assert(ib_ring_write(&g,0,8,a,H5R_WRITE_DISCARD));
 uint32_t first=g.ib_at;assert(ib_ring_live(&g));assert(g.ib_lo==0 && g.ib_hi==8);
 assert(ib_ring_write(&g,8,8,b,H5R_WRITE_NOOVERWRITE));assert(g.ib_hi==16);
 assert(!memcmp(storage+first,a,8) && !memcmp(storage+first+8,b,8));
 assert(ib_ring_write(&g,24,8,b,H5R_WRITE_NOOVERWRITE));assert(g.ib_lo==24 && g.ib_hi==32);
 assert(ib_ring_write(&g,0,32,b,H5R_WRITE_DISCARD));assert(g.ib_at!=first);
 assert(!memcmp(storage+first,a,8));
 gl_buf old=g;
 assert(ib_ring_write(&g,0,32,a,H5R_WRITE_DISCARD));
 assert(ib_ring_write(&g,0,32,a,H5R_WRITE_DISCARD));
 /* Epoch still matches, but the mirror is not the chunk being written. */
 int epoch_only = old.ib_live && G.ib.chunk_size && old.ib_epoch == G.ib_epoch[old.ib_at / G.ib.chunk_size];
 assert(epoch_only && !ib_ring_live(&old));
 assert(ib_ring_write(&g,0,32,a,H5R_WRITE_DISCARD));assert(!ib_ring_live(&old));
 assert(ib_ring_write(&old,4,4,b,H5R_WRITE_NOOVERWRITE));assert(ib_ring_live(&old));
 assert(old.ib_lo==4 && old.ib_hi==8);
 assert(!ib_ring_write(&old,0,4,a,H5R_WRITE_PLAIN) && !old.ib_live);
 g.size=65;assert(!ib_ring_write(&g,0,1,a,H5R_WRITE_DISCARD) && !g.ib_live);
 g.size=32;g.dynamic=0;assert(!ib_ring_write(&g,0,1,a,H5R_WRITE_DISCARD));
 g.dynamic=1;h5r_gles_direct_ib=0;assert(!ib_ring_write(&g,0,1,a,H5R_WRITE_DISCARD));
 h5r_gles_direct_ib=1;memset(&G,0,sizeof G);map_fail=1;
 assert(!ib_ring_write(&g,0,1,a,H5R_WRITE_DISCARD));
 puts("PASS direct indices: DISCARD versions, NOOVERWRITE coverage, wrap epochs, plain invalidation, fallback");
 return 0;
}
'''
        compile_probe('gles_direct_indices', harness, {'actual.h': actual})

if __name__ == '__main__':
    unittest.main()
