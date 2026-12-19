"""Exercise the production range dispatch, including remapped and unknown ranges."""
import sys
import unittest
from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe

sys.path.insert(0, str(ROOT / 'tools'))
from port_patches import adapt_host_source


class GlesDrawRangeTest(unittest.TestCase):
    def test_device_policy(self):
        harness = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
static struct { int stream_fast; } G;
static int fast_marker, resident_marker;
#define void_data_dir() "userdata"
#define F_OK 0
static int access(const char *path, int mode) {
    assert(mode == F_OK);
    if (!strcmp(path, "userdata/gles-pool-resident")) return resident_marker ? 0 : -1;
    assert(!strcmp(path, "userdata/gles-stream-fast"));
    return fast_marker ? 0 : -1;
}
#include "actual.h"
#define policy gles_compact_pool
int main(void) {
    assert(policy("ARM", "Mali-T830", "OpenGL ES 3.2 v1.r28p0"));
    assert(policy("ARM", "Mali-G76 MC4", "v1.r26p0"));
    assert(policy("ARM", "Mali-G615 MC5", NULL));
    assert(policy("ARM", "Immortalis-G715", "v1.r42p0"));
    assert(policy("ARM", "Mali-G510", "v1.r18p0"));
    assert(!policy("Qualcomm", "Adreno (TM) 735", "OpenGL ES 3.2"));
    assert(!policy("Google Inc.", "ANGLE (ARM, Mali-T830)", "OpenGL ES 3.2"));
    assert(!policy("Qualcomm", "Mali-G76", NULL));
    assert(!policy("ARM", NULL, NULL) && !policy(NULL, "Mali-T830", NULL));
    assert(policy("ARM", "Mali-G51 MP4", "v1.r18p0") == LEGACY);
    fast_marker = 1;
    assert(policy("ARM", "Mali-G51", "v1.r18p0"));
    assert(G.stream_fast == !LEGACY);
    assert(policy("ARM", "Mali-G51", "v1.r20p0") && !G.stream_fast);
    resident_marker = 1;
    assert(!policy("ARM", "Mali-T830", "v1.r28p0"));
    assert(!policy("ARM", "Mali-G51 MP4", "v1.r18p0") && !G.stream_fast);
    return 0;
}
'''
        for edition in ('toe', 'vanilla', 'hof'):
            with self.subTest(edition=edition):
                name = 'gles_draw_policy_' + edition
                path, _ = adapt_host_source(ROOT / 'android/render/h5r_gles.c',
                                            ROOT / 'build/tests' / name, edition)
                source = path.read_text(encoding='utf8')
                policy = function(source, 'static int gles_pool_marker(') + function(source, 'static int gles_compact_pool(')
                compile_probe(name, harness, {'actual.h': policy},
                              extra_flags=('/DLEGACY=' + str(int(edition != 'toe')), '/wd4100'))

    def test_range_dispatch(self):
        source = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        begin = source.index('            uint64_t end = (uint64_t)draw->min_index')
        end = source.index('\n        }', begin)
        actual = source[begin:end]
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
typedef unsigned GLuint;
typedef int GLsizei;
#define AUDIT_GL(op,label,amount,call) (call)
static struct { int stream_fast, gles_minor; } G;
typedef struct { uint32_t min_index, num_vertices; const void *up_vertices; uint32_t pool_index_span; } Draw;
static int called, saved_base;
static unsigned saved_lo,saved_hi;
static void check(unsigned prim,int per,unsigned type,const void *at) {
 assert(prim==4 && per==12 && type==2 && at==(const void *)64);
}
static void glDrawRangeElements(unsigned p,unsigned lo,unsigned hi,int n,unsigned t,const void *a) {
 check(p,n,t,a);called=1;saved_lo=lo;saved_hi=hi;
}
static void glDrawRangeElementsBaseVertex(unsigned p,unsigned lo,unsigned hi,int n,unsigned t,const void *a,int b) {
 glDrawRangeElements(p,lo,hi,n,t,a);called=2;saved_base=b;
}
static void glDrawElements(unsigned p,int n,unsigned t,const void *a) {check(p,n,t,a);called=3;}
static void glDrawElementsBaseVertex(unsigned p,int n,unsigned t,const void *a,int b) {
 glDrawElements(p,n,t,a);called=4;saved_base=b;
}
static void dispatch(const Draw *draw,int base) {
 unsigned prim=4,per=12,type=2;const void *at=(const void *)64;
 /*ACTUAL*/
}
int main(void) {
 Draw d={100,25,(const void *)1,0};G.stream_fast=1;G.gles_minor=2;dispatch(&d,0);
 assert(called==1 && saved_lo==100 && saved_hi==124);
 dispatch(&d,-100);assert(called==2 && saved_base==-100 && saved_lo==100 && saved_hi==124);
 d.min_index=0;d.num_vertices=7;dispatch(&d,0);
 assert(called==1 && saved_lo==0 && saved_hi==6);
 d.min_index=UINT32_MAX-3;d.num_vertices=4;dispatch(&d,0);
 assert(called==1 && saved_hi==UINT32_MAX);
 d.num_vertices=5;dispatch(&d,0);assert(called==3);
 d.num_vertices=0;dispatch(&d,4);assert(called==4 && saved_base==4);
 d.min_index=0;d.num_vertices=7;G.stream_fast=0;
 dispatch(&d,0);assert(called==3);
 dispatch(&d,99);assert(called==4 && saved_base==99);
 G.stream_fast=1;d.up_vertices=NULL;dispatch(&d,0);assert(called==3);
 G.stream_fast=0;d.pool_index_span=7;d.min_index=200;dispatch(&d,-100);
 assert(called==2 && saved_lo==200 && saved_hi==206 && saved_base==-100);
 dispatch(&d,0);assert(called==1 && saved_lo==200 && saved_hi==206);
 G.gles_minor=1;dispatch(&d,3);assert(called==4 && saved_base==3);
 d.min_index=0;d.num_vertices=3;d.pool_index_span=391;d.up_vertices=(const void *)1;
 dispatch(&d,0);assert(called==1 && saved_lo==0 && saved_hi==2);
 return 0;
}
'''.replace('/*ACTUAL*/', actual)
        compile_probe('gles_draw_range', harness, {})
