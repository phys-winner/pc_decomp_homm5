"""Short and expanded touch tooltips share the native source anchor in every edition."""
import sys
import unittest

from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe

sys.path.insert(0, str(ROOT / "tools"))
import port_patches


HARNESS = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static unsigned char memory[0x10000];
#define GPTR(a) (memory + (uint32_t)(a))
#define MEM32(a) (*(uint32_t *)GPTR(a))
#define MEMF(a) (*(float *)GPTR(a))
typedef void (*void_fn)(void);
static uint32_t viewport_scratch, safe_root;
static float safe_active[4];
static int touch=1, sets, gets, stale, allocated=1;
static int32_t popup[4];
static float held[2];
static int void_touch_held_point(uint32_t root,float point[2]) {
    assert(root==0x2000);memcpy(point,held,sizeof held);return held[0]>=0;
}
static int void_touch_active_mode(void) { return touch; }
static int void_vm_readable(uint32_t p,uint32_t n) { return p>=0x100 && (uint64_t)p+n<=sizeof memory; }
static int void_vm_writable(uint32_t p,uint32_t n) { return void_vm_readable(p,n); }
static uint32_t scale_read32(uint32_t p) { return void_vm_readable(p,4)?MEM32(p):0; }
static uint32_t void_galloc(uint32_t n) { assert(n==16);return allocated?0x8000:0; }
static void dummy(void) {}
static void_fn void_dispatch_find(uint32_t p) { return p==0x6000||p==0x6100?dummy:NULL; }
static uint32_t void_call_guest_this(uint32_t va,uint32_t self,int n,const uint32_t *args) {
    assert(self==0x4000);
    if(va==0x6000) {
        assert(n==1);++gets;memcpy(GPTR(args[0]),popup,sizeof popup);
        if(stale)MEM32(0x2008)=0;
        return args[0];
    }
    assert(va==0x6100&&n==2&&args[1]==3);++sets;
    memcpy(popup,GPTR(args[0]),sizeof popup);return 0;
}
/* ACTUAL */
static void setup(int cx,int cy,int hx,int hy,int w,int h) {
    memset(memory,0,sizeof memory);memset(safe_active,0,sizeof safe_active);
    safe_root=viewport_scratch=0;touch=allocated=1;sets=gets=stale=0;
    held[0]=-1;
    MEM32(0x2008)=0x4000;MEM32(0x200C)=0x3000;
    MEM32(0x4000)=0x5000;MEM32(0x504C)=0x6000;MEM32(0x5054)=0x6100;
    int32_t anchor[]={cx,cy,hx,hy};memcpy(GPTR(0x2038),anchor,sizeof anchor);
    popup[0]=10;popup[1]=20;popup[2]=10+w;popup[3]=20+h;
}
static void cached(void) {
    for(unsigned i=0;i<4;++i)assert(MEMF(0x2028+i*4)==(float)popup[i]);
}
int main(void) {
    /* A spell's point anchor is rounded onto the first pixel of the popup. */
    setup(492,114,0,0,220,220);held[0]=492.7f;held[1]=114;
    for(int i=0;i<30;i++)scale_touch_tooltip(0x2000,1228.8f,614.4f);
    assert(sets==1&&popup[0]==501&&popup[1]==4);cached();
    setup(900,114,0,0,220,220);held[0]=899.5f;held[1]=114;
    scale_touch_tooltip(0x2000,1228.8f,614.4f);assert(popup[2]==891);cached();
    /* Wide popup clamped over the finger, only vertical space left. */
    setup(300,300,50,20,500,200);held[0]=300;held[1]=300;
    scale_touch_tooltip(0x2000,640,384);assert(popup[3]==292);cached();
    /* A skill near the left: short used to fit above, expanded to the right.
       Both now share the right edge and vertical centre of the icon. */
    setup(100,300,20,20,160,50);scale_touch_tooltip(0x2000,1024,768);
    assert(popup[0]==120&&popup[1]==275&&sets==1);cached();
    for(unsigned i=0;i<20;++i)scale_touch_tooltip(0x2000,1024,768);
    assert(sets==1); /* No SetRect/child relayout churn once settled. */
    popup[0]=10;popup[1]=20;popup[2]=410;popup[3]=420;
    scale_touch_tooltip(0x2000,1024,768);
    assert(popup[0]==120&&popup[1]==100&&sets==2);cached();
    /* A right-hand skill consistently anchors on its left. */
    setup(900,300,20,20,160,50);scale_touch_tooltip(0x2000,1024,768);
    assert(popup[2]==880&&popup[1]==275);cached();
    popup[0]=10;popup[1]=20;popup[2]=410;popup[3]=420;
    scale_touch_tooltip(0x2000,1024,768);assert(popup[2]==880&&popup[1]==100);
    /* Fitted/scaled canvas and safe insets; every native child follows SetRect. */
    setup(50,5,20,20,160,100);safe_root=0x2000;safe_active[0]=80;safe_active[1]=24;
    scale_touch_tooltip(0x2000,640,384);assert(popup[0]==80&&popup[1]==24);cached();
    setup(980,750,20,20,160,100);scale_touch_tooltip(0x2000,1024,768);
    assert(popup[2]==960&&popup[3]==768);cached();
    /* A source with no native anchor (world/controller cursor placement),
       a vanished popup, and physical pointer input remain untouched. */
    setup(100,300,20,20,160,50);MEM32(0x2038)=0x80000000u;
    scale_touch_tooltip(0x2000,1024,768);assert(!gets&&!sets);
    setup(100,300,20,20,160,50);touch=0;
    scale_touch_tooltip(0x2000,1024,768);assert(!gets&&!sets);
    setup(100,300,20,20,160,50);stale=1;
    scale_touch_tooltip(0x2000,1024,768);assert(gets==1&&!sets);
    setup(100,300,20,20,160,50);allocated=0;
    scale_touch_tooltip(0x2000,1024,768);assert(!gets&&!sets);
    setup(100,300,20,20,160,50);MEM32(0x200C)=0;
    scale_touch_tooltip(0x2000,1024,768);assert(!gets&&!sets);
    setup(100,300,20,20,160,50);MEM32(0x5054)=0xFFFF;
    scale_touch_tooltip(0x2000,1024,768);assert(!gets&&!sets);
    setup(100,300,20,20,1200,50);scale_touch_tooltip(0x2000,1024,768);assert(!sets);
    puts("PASS touch tooltip anchors: short/expanded, both sides, scaled canvas, insets, cache, liveness and pointer");
    return 0;
}
'''


class TooltipPositionTest(unittest.TestCase):
    def test_all_editions(self):
        for edition in ("toe", "vanilla", "hof"):
            with self.subTest(edition=edition):
                path = ROOT / "android/host/touch_scale.c"
                if edition != "toe":
                    path, _ = port_patches.adapt_host_source(path, ROOT / "build/tests" / ("tooltip-" + edition), edition)
                source = path.read_text(encoding="utf-8")
                helper = function(source, "static void scale_touch_tooltip(")
                draw = function(source, "static void scale_draw_in_canvas(")
                # Placement runs after text/layout preparation, on this layer's
                # own canvas, before register restoration and the first draw.
                self.assertLess(draw.index("scale_touch_tooltip(owner->root"), draw.index("void_regs_load(&saved)"))
                self.assertLess(draw.index("scale_touch_tooltip(owner->root"), draw.index("draw();"))
                compile_probe("touch-tooltip-position-" + edition, HARNESS.replace("/* ACTUAL */", helper), {})


if __name__ == "__main__":
    unittest.main()
