"""Exercise the production range dispatch, including remapped and unknown ranges."""
import unittest
from test_static_tls import ROOT, compile_probe


class GlesDrawRangeTest(unittest.TestCase):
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
static struct { int stream_fast; } G;
typedef struct { uint32_t min_index, num_vertices; const void *up_vertices; } Draw;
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
 Draw d={100,25,(const void *)1};G.stream_fast=1;dispatch(&d,0);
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
 return 0;
}
'''.replace('/*ACTUAL*/', actual)
        compile_probe('gles_draw_range', harness, {})
