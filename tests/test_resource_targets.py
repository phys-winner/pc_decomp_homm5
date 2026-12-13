"""Run actual resource topology certificates and pruning, including mutation."""
import sys
import unittest
from test_static_tls import ROOT, compile_probe
from test_d3d_lifecycle import function

sys.path.insert(0, str(ROOT / "tools"))
import port_patches

PROBE = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
static unsigned char memory[0x1200000];
#define GPTR(a) (memory+(uint32_t)(a))
#define MEM8(a) (*(uint8_t*)GPTR(a))
#define MEM32(a) (*(uint32_t*)GPTR(a))
#define MEMF(a) (*(float*)GPTR(a))
#define VLOG(...) ((void)0)
static unsigned resource_layout_epoch, canvas_epoch, refreshes, placement_calls, mutate_on_refresh;
static int scale_percent=200;
static int void_vm_readable(uint32_t a,uint32_t n){return a>=256&&(uint64_t)a+n<=sizeof memory;}
static uint32_t scale_read32(uint32_t a){return void_vm_readable(a,4)?MEM32(a):0;}
/* HELPERS */
static uint32_t scale_placement(uint32_t w){++placement_calls;return actual_placement(w);}
static void scale_refresh_window(uint32_t w,unsigned depth,unsigned *remaining){
 assert(depth<64&&*remaining);--*remaining;++refreshes;
 MEMF(w+0x11C)=MEMF(PX)/MEMF(VX);MEMF(w+0x120)=MEMF(PY)/MEMF(VY);
 if(mutate_on_refresh){MEM32(0x5000+4*4999)=mutate_on_refresh;mutate_on_refresh=0;}
}
/* CACHE */
/* WALK */
static void node(uint32_t w,uint32_t p,const char *name,uint32_t name_at){
 MEM32(w)=0x500;MEM32(w+0x90)=p;
 if(p){MEM32(p+0x58)=name_at;MEM32(p+0x5C)=name_at+(uint32_t)strlen(name);memcpy(GPTR(name_at),name,strlen(name));}
}
static unsigned walk(unsigned budget){scale_resource_text(0x10000,0,&budget,0);return budget;}
int main(void){
 MEM32(0x508)=0x600;MEM8(0x600)=0x8B;MEM8(0x601)=0x81;MEM32(0x602)=0x90;MEM8(0x606)=0xC3;
 MEMF(PX)=2400;MEMF(PY)=1080;MEMF(VX)=1200;MEMF(VY)=540;
 node(0x10000,0x1000,"root",0x2000);
 node(0x11000,0x1100,"resource-bar",0x2100);
 node(0x12000,0x1200,"hidden-wheel",0x2200);
 node(0x13000,0,NULL,0);MEM32(0x13000)=0x700;MEM32(0x704)=DYNAMIC_REFRESH;
 MEM32(0x1310C)=0x3000;MEM32(0x13110)=0x3001;
 MEM32(0x100A4)=0x4000;MEM32(0x100A8)=0x4008;MEM32(0x4000)=0x11000;MEM32(0x4004)=0x12000;
 MEM32(0x110A4)=0x4100;MEM32(0x110A8)=0x4104;MEM32(0x4100)=0x13000;
 MEM32(0x120A4)=0x4200;MEM32(0x120A8)=0x4200+4*1000;
 for(unsigned i=0;i<1000;++i){uint32_t w=0x20000+i*0x100;node(w,0,NULL,0);MEM32(0x4200+4*i)=w;}
 unsigned remaining=walk(4096);assert(refreshes==1&&remaining==4096-1005);
 remaining=walk(4096);assert(refreshes==1&&remaining==4096-1004);
 unsigned calls=placement_calls;remaining=walk(4096);
 assert(placement_calls-calls==3&&remaining==4096-1004); /* wheel skipped */
 /* Preserve the original traversal budget when pruning a thousand leaves. */
 assert(walk(100)==0);
 /* Same-size child replacement introduces a resource subtree inside wheel. */
 node(0x70000,0x1300,"PortDailyIncome",0x2300);
 MEM32(0x700A4)=0x4400;MEM32(0x700A8)=0x4404;MEM32(0x4400)=0x13000;
 MEM32(0x4200+4*999)=0x70000;MEMF(0x1311C)=1;
 walk(4096);assert(refreshes==2);
 /* Pending removal, including in-place replacement in its vector. */
 MEM32(0x12078)=0x4500;MEM32(0x1207C)=0x4504;MEM32(0x4500)=0x70000;
 MEM32(0x4000)=0x20000;MEMF(0x1311C)=1;walk(4096);assert(refreshes==2);
 MEM32(0x4500)=0x20000;walk(4096);assert(refreshes==3);
 /* Delete child, then create again in the existing vector allocation. */
 MEM32(0x700A8)=0x4400;MEMF(0x1311C)=1;walk(4096);assert(refreshes==3);
 MEM32(0x700A8)=0x4404;walk(4096);assert(refreshes==4);
 /* Rename in place with unchanged length/pointers; name length 15. */
 memcpy(GPTR(0x2300),"xxxxxxxxxxxxxxx",15);MEMF(0x1311C)=1;walk(4096);assert(refreshes==4);
 memcpy(GPTR(0x2300),"PortDailyIncome",15);walk(4096);assert(refreshes==5);
 /* Reuse a window's address with a new placement, then change layout/scale. */
 MEM32(0x70090)=0;MEMF(0x1311C)=1;walk(4096);assert(refreshes==5);
 MEM32(0x70090)=0x1300;walk(4096);assert(refreshes==6);
 walk(4096);calls=placement_calls;++resource_layout_epoch;walk(4096);assert(placement_calls>calls+1000);
 calls=placement_calls;++canvas_epoch;walk(4096);assert(placement_calls>calls+1000);
 calls=placement_calls;scale_percent=150;walk(4096);assert(placement_calls>calls+1000);
 /* Visibility does not suppress steady hidden resource repairs. */
 MEM8(0x1300+0x70)=0;MEMF(0x1311C)=1;walk(4096);assert(refreshes==7);
 /* More than 4096 nonresource nodes: retain safe prefix certificates. */
 MEM32(0x4000)=0x11000;MEM32(0x120A8)=0x4200+4*5;MEM32(0x12078)=MEM32(0x1207C)=0;
 for(unsigned i=0;i<5000;++i){uint32_t w=0x20000+i*0x100;memset(GPTR(w),0,0x100);node(w,0,NULL,0);MEM32(0x5000+4*i)=w;}
 for(unsigned i=0;i<5;++i){uint32_t w=0x1E0000+i*0x100;node(w,0,NULL,0);MEM32(0x4200+4*i)=w;
  MEM32(w+0xA4)=0x5000+4000*i;MEM32(w+0xA8)=0x5000+4000*(i+1);}
 assert(walk(6000)==991&&resource_active&&resource_active->count==4096);
 calls=placement_calls;assert(walk(6000)==991);assert(placement_calls-calls<1000);
 assert(walk(4096)==0);
 /* A guest refresh creates a target in a later, previously prunable branch. */
 node(0x1F0000,0x1400,"PortDailyIncome",0x2400);node(0x14000,0,NULL,0);
 MEM32(0x14000)=0x700;MEM32(0x1410C)=0x3000;MEM32(0x14110)=0x3001;
 MEM32(0x1F00A4)=0x4600;MEM32(0x1F00A8)=0x4604;MEM32(0x4600)=0x14000;
 mutate_on_refresh=0x1F0000;MEMF(0x1311C)=1;walk(6000);assert(refreshes==9&&!mutate_on_refresh);
 /* Malformed vectors and cycles fall back to the bounded original walk. */
 MEM32(0x120A8)=0x4201;walk(4096);assert(!resource_active);
 MEM32(0x120A8)=0x4204;MEM32(0x4200)=0x10000;walk(4096);
 for(unsigned i=0;i<2;++i)free(resource_caches[i]);
 puts("PASS resource targets: pruning, budget, creations/deletions/reuse, names, deferred removal, layout/canvas/scale, hidden resources, bounds");
 return 0;
}
'''


class ResourceTargetsTest(unittest.TestCase):
    def test_all_editions(self):
        for edition in ("toe", "vanilla", "hof"):
            with self.subTest(edition=edition):
                path = ROOT / "android/host/touch_scale.c"
                if edition != "toe":
                    path, _ = port_patches.adapt_host_source(path, ROOT / "build/tests/resource-targets" / edition, edition)
                source = path.read_text(encoding="utf-8")
                mapping = port_patches.load_contract(edition)["addresses"]
                names = {"PX": "00F74BF0", "PY": "00F74BF4", "VX": "00F74BE0", "VY": "00F74BE4", "DYNAMIC_REFRESH": "00B95AC0"}
                definitions = "\n".join("#define " + key + " 0x" + mapping.get(value, value) + "u" for key, value in names.items())
                helpers = function(source, "static uint32_t scale_placement(").replace("scale_placement(", "actual_placement(", 1)
                helpers += function(source, "static int scale_named(") + function(source, "static int scale_pending_removal(")
                cache = source[source.index("/* Resource-target discovery cache."):source.index("/* Resource counts are refreshed")]
                walk = function(source[source.index("/* Resource counts are refreshed"):], "static void scale_resource_text(")
                walk = function(source, "static int scale_has_text(") + walk
                probe = PROBE.replace("/* HELPERS */", helpers).replace("/* CACHE */", cache).replace("/* WALK */", walk)
                compile_probe("resource-targets-" + edition, definitions + "\n" + probe, {})


if __name__ == "__main__":
    unittest.main()
