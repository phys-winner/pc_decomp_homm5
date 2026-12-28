"""Execute the resource draw-time cache repair for every edition's adapter."""
import re
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_static_tls import ROOT, compile_probe
from test_d3d_lifecycle import function

sys.path.insert(0, str(ROOT / "tools"))
import port_patches


PROBE = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
static unsigned char memory[0x1100000];
#define GPTR(a) (memory+(uint32_t)(a))
#define MEM32(a) (*(uint32_t*)GPTR(a))
#define MEM8(a) (*(uint8_t*)GPTR(a))
#define MEMF(a) (*(float*)GPTR(a))
#define VLOG(...) ((void)0)
typedef void (*void_fn)(void);
typedef struct {unsigned value;} void_regs;
static unsigned registers=123,refreshes,draws,drawing_layer;
static unsigned preparing_layer,canvas_epoch=1,resource_layout_epoch;
static uint32_t g_esp;
static int scale_percent=200;
typedef struct {uint32_t root,type;unsigned prepared_epoch;int ready;struct{uint32_t window,widget;float width,height;}modal;} scale_layer;
static uint32_t scale_hook_interface(uint32_t w){return w;}
static uint32_t scale_modal_widget(uint32_t root){(void)root;return 0;}
static void scale_touch_tooltip(uint32_t root,float w,float h){(void)root;(void)w;(void)h;assert(0);}
static void scale_cinematic_text(uint32_t w,unsigned depth,unsigned *remaining){(void)w;(void)depth;(void)remaining;assert(0);}
static int scale_draw_live(const scale_layer*l,uint32_t w){(void)l;(void)w;return 1;}
static int scale_layer_live(const scale_layer*l){(void)l;return 1;}
static int scale_prepare_layer(const scale_layer*l){(void)l;return 1;}
static const char *bar_name="resource-bar";
static int void_vm_readable(uint32_t a,uint32_t n){return a>=256&&(uint64_t)a+n<=sizeof memory;}
static uint32_t scale_read32(uint32_t a){return void_vm_readable(a,4)?MEM32(a):0;}
static uint32_t scale_placement(uint32_t w){return w==0x10000?0x40000:0;}
static int scale_named(uint32_t p,const char *s){return p==0x40000&&!strcmp(s,bar_name);}
static int scale_pending_removal(uint32_t w,uint32_t c){(void)w;return c==0x13000;}
static void void_regs_save(void_regs *r){r->value=registers;}
static void void_regs_load(const void_regs *r){registers=r->value;}
static void scale_refresh_window(uint32_t w,unsigned depth,unsigned *remaining){
 assert(depth<64&&*remaining);--*remaining;++refreshes;registers=999;
 uint32_t k=w==0x11000?0x30068:w+0x11C;
 MEMF(k)=MEMF(PX)/MEMF(VX);MEMF(k+4)=MEMF(PY)/MEMF(VY);
}
/* ACTUAL */
static void draw(void){
 assert(registers==123&&drawing_layer==1);
 assert(MEMF(0x30068)==MEMF(PX)/MEMF(VX));
 assert(MEMF(0x1211C)==MEMF(PX)/MEMF(VX));++draws;
}
static void frame(float width,float height,unsigned wanted){
 unsigned before=refreshes;MEMF(VX)=1700;MEMF(VY)=768;
 scale_draw_in_canvas(draw,width,height,0x10000,NULL,NULL);
 assert(refreshes==before+wanted&&MEMF(VX)==1700&&MEMF(VY)==768);
 assert(registers==123&&!drawing_layer);
}
int main(void){
 MEMF(PX)=2400;MEMF(PY)=1080;
 MEM32(0x100A4)=0x50000;MEM32(0x100A8)=0x5000C;
 MEM32(0x50000)=0x11000;MEM32(0x50004)=0x12000;MEM32(0x50008)=0x13000;
 MEM32(0x11000)=0x60000;MEM32(0x60004)=STATIC_REFRESH;
 MEM32(0x11070)=0x30000;MEM32(0x30004)=0x70000;MEM32(0x30008)=0x70002;
 MEM32(0x12000)=0x61000;MEM32(0x61004)=DYNAMIC_REFRESH;
 MEM32(0x1210C)=0x70000;MEM32(0x12110)=0x70002;
 /* Map200, stable repeated frames, then text replaced on town100 canvas. */
 frame(850,384,2);frame(850,384,0);
 MEMF(0x30068)=MEMF(0x1211C)=2400.f/1700;
 MEMF(0x3006C)=MEMF(0x12120)=1080.f/768;
 frame(850,384,2);frame(850,384,0);
 /* Another stock refresh on the same map, a replaced CML, independent Y. */
 MEMF(0x30068)=NAN;frame(850,384,1);
 MEMF(0x12120)=1;frame(850,384,1);
 frame(1700,768,2);frame(1700,768,0);
 /* The draw check must leave unrelated labels alone. */
 bar_name="other";MEMF(0x30068)=1;
 unsigned budget=4096,before=refreshes;
 scale_resource_text(0x10000,0,&budget,0);assert(refreshes==before);
 bar_name="PortDailyIncome";frame(850,384,2);frame(850,384,0);
 /* Cycles/malformed child lists remain bounded. */
 MEM32(0x50008)=0x10000;frame(850,384,0);
 MEM32(0x100A8)=0x50001;frame(850,384,0);
 assert(draws==12);puts("PASS stock/income refresh repair, per-layer canvas, stable keys, replacement, independent axes, bounds and guest registers");
}
'''


class ResourceTextScaleTest(unittest.TestCase):
    def test_resource_refresh_before_draw_all_editions(self):
        for edition in ("toe", "vanilla", "hof"):
            with self.subTest(edition=edition):
                path = ROOT / "android/host/touch_scale.c"
                if edition != "toe":
                    path, _ = port_patches.adapt_host_source(path, ROOT / "build/tests" / ("resource-scale-" + edition), edition)
                source = path.read_text()
                mapping = port_patches.load_contract(edition)["addresses"]
                constants = {"PX": "00F74BF0", "PY": "00F74BF4", "VX": "00F74BE0", "VY": "00F74BE4",
                             "STATIC_REFRESH": "00A4E570", "DYNAMIC_REFRESH": "00B95AC0"}
                definitions = "\n".join("#define " + key + " 0x" + mapping.get(value, value) + "u" for key, value in constants.items())
                # Slice past the draw helper's forward declaration.
                resource_source = source[source.index("/* Resource counts are refreshed"):]
                cache = source[source.index("/* Resource-target discovery cache."):source.index("/* Resource counts are refreshed")]
                code = (cache + function(source, "static int scale_has_text(") + "\n" +
                        function(resource_source, "static void scale_resource_text(") + "\n" +
                        function(source, "static void scale_draw_in_canvas("))
                compile_probe("resource-text-" + edition, definitions + "\n" + PROBE.replace("/* ACTUAL */", code), {})


# Keys already equal the physical/virtual ratio. A screen-type change forces one
# static-text refresh; later pumps on that screen do not.
STATIC_PROBE = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
static unsigned char memory[0x1200000];
#define GPTR(a) (memory+(uint32_t)(a))
#define MEM32(a) (*(uint32_t*)GPTR(a))
#define MEM8(a) (*(uint8_t*)GPTR(a))
#define MEMF(a) (*(float*)GPTR(a))
#define VLOG(...) ((void)0)
typedef void (*void_fn)(void);
typedef int pthread_mutex_t;
static int locked;
static void pthread_mutex_lock(pthread_mutex_t *p){(void)p;assert(!locked);locked=1;}
static void pthread_mutex_unlock(pthread_mutex_t *p){(void)p;assert(locked);locked=0;}
static pthread_mutex_t scale_lock;
static int scale_percent=200;
static struct { int width, height, edge[4]; } safe_pending, safe_current;
static float safe_active[4];
static uint32_t safe_root;
static int safe_mode=1, safe_mode_pending=1, safe_applied;
static uint32_t viewport_scratch;
static struct { uint32_t screen, root, type; float width, height, actual_x, actual_y; float rect[4]; } viewport;
static struct { uint32_t screen; int requested, percent; } fit;
static struct { uint32_t screen, root; float width, height; } loading_layout;
typedef struct {
    uint32_t screen, root, window, type, resource;
    float width, height;
    int requested, percent;
    struct { uint32_t widget, window, placement; float width, height, x, y; } modal;
    unsigned prepared_epoch,text_epoch,modal_text_epoch,drawn,draw_order;
    uint32_t fitted_modal;
    int ready,fitted_requested,cap;
} scale_layer;
static scale_layer layers[64];
static unsigned resource_check_pump, drawing_layer;
static unsigned canvas_epoch=1,resource_layout_epoch,layer_frame,layer_draw_order;
static struct{uint32_t type;int requested,percent;float base_w,base_h;}fit_memory[16];
static void fit_memory_io(int save){(void)save;}
static void scale_observe_canvas(uint32_t s,uint32_t r,uint32_t m,int p){(void)s;(void)r;(void)m;(void)p;}
static uint32_t scale_modal_widget(uint32_t r){(void)r;return 0;}
static int scale_layer_fitted(scale_layer*l,int p){(void)l;(void)p;return 1;}
static int scale_layer_live(const scale_layer*l){(void)l;return 0;}
static void void_touch_adventure_frame(uint32_t s,float h,float t,float b){(void)s;(void)h;(void)t;(void)b;}
static int loading_percent(int requested,float w,float h){(void)w;(void)h;return requested;}
static void_fn original_list_layout;
static int (*void_android_display_size)(int *, int *);
static unsigned refreshes;
static int void_vm_readable(uint32_t a,uint32_t n){return a>=256&&(uint64_t)a+n<=sizeof memory;}
static int void_vm_writable(uint32_t a,uint32_t n){return void_vm_readable(a,n);}
static uint32_t void_module_exe_base(void){return 0x400000;}
static void_fn void_dispatch_find(uint32_t a){return a==MAP_8385A0||a==MAP_66A4D0?(void_fn)1:NULL;}
static void void_dispatch_add(uint32_t a,void_fn f){(void)a;(void)f;assert(0);}
static void void_input_screen_size(int *w,int *h){*w=1024;*h=768;}
typedef struct {int kind;float scale;} void_touch_event;
enum {TOUCH_ABORT=10};
static void void_touch_engine_event(const void_touch_event *e){(void)e;assert(0);}
static void void_touch_legacy_relayout(void){}
static uint32_t void_call_guest(uint32_t va,int n,const uint32_t *a,int pops){(void)va;(void)n;(void)a;(void)pops;return 1;}
static int scale_safe_screen(uint32_t s){(void)s;return 0;}
static scale_layer *scale_layer_current(uint32_t screen){(void)screen;return NULL;}
static int scale_relayout_layer(const scale_layer *layer){(void)layer;assert(0);return 0;}
static int scale_fit_modal(scale_layer *layer,int requested,float w,float h){(void)layer;(void)requested;(void)w;(void)h;return 0;}
static void void_touch_combat_frame(uint32_t s,float w,float h,float hud,float t,float b){(void)s;(void)w;(void)h;(void)hud;(void)t;(void)b;}
static int scale_viewport_ready(float w,float h){(void)w;(void)h;return 0;}
static int scale_fits(uint32_t r,int a,float w,float h,float bw,float bh,int requested){(void)r;(void)a;(void)w;(void)h;(void)bw;(void)bh;(void)requested;return 100;}
static uint32_t scale_screen_root(uint32_t s){(void)s;return 0;}
static int scale_is_root(uint32_t r){(void)r;return 1;}
static uint32_t void_galloc(uint32_t n){(void)n;return 0;}
static void layout_anchor(void){}
static void scale_layout_override(void){}
static void scale_list_layout(void){}
static uint32_t scale_read32(uint32_t a){return void_vm_readable(a,4)?MEM32(a):0;}
static uint32_t scale_placement(uint32_t w){return w==0x10000?0x40000:0;}
static int scale_named(uint32_t p,const char *s){return p==0x40000&&!strcmp(s,"resource-bar");}
static int scale_pending_removal(uint32_t w,uint32_t c){(void)w;(void)c;return 0;}
typedef struct {unsigned value;} void_regs;
static void void_regs_save(void_regs *r){(void)r;}
static void void_regs_load(const void_regs *r){(void)r;}
static void scale_refresh_text(void){}
static void scale_refresh_window(uint32_t w,unsigned depth,unsigned *remaining){
 assert(depth<64&&*remaining&&w==0x11000);--*remaining;++refreshes;
}
static uint32_t scale_current_screen(void){return 0x22000;}
/* ACTUAL */
static void pumps(unsigned n){for(unsigned i=0;i<n;++i)void_touch_scale_pump();}
int main(void){
 layout_anchor();scale_layout_override();scale_list_layout();
 MEM32(MAP_FE719C)=0x20000;
 MEMF(MAP_F74BE8)=1024.f;MEMF(MAP_F74BEC)=768.f;
 MEMF(MAP_F74BE0)=1024.f;MEMF(MAP_F74BE4)=768.f;
 MEMF(MAP_F74BF0)=1024.f;MEMF(MAP_F74BF4)=768.f;
 MEM32(0x22000)=0x11111111u;
 MEM32(0x22000+SCREEN_ROOT)=0x100F8;
 MEM32(0x100A4)=0x50000;MEM32(0x100A8)=0x50004;MEM32(0x50000)=0x11000;
 MEM32(0x11000)=0x60000;MEM32(0x60004)=MAP_ABE980;
 MEM32(0x11104)=0x30000;
 MEMF(0x11118)=1.f;MEMF(0x1111C)=1.f;
 /* Retained screen fitted to 100%, with the user's 200% request still active. */
 fit.screen=0x22000;fit.requested=200;fit.percent=100;
 pumps(7);assert(refreshes==0);
 pumps(1);assert(refreshes==1);
 pumps(16);assert(refreshes==1);
 MEM32(0x22000)=0x22222222u;
 pumps(7);assert(refreshes==1);
 pumps(1);assert(refreshes==2);
 pumps(16);assert(refreshes==2);
 puts("PASS static-text refresh once per screen type");
 return 0;
}
'''


class StaticTextScreenChangeTest(unittest.TestCase):
    def test_static_text_once_per_screen_type_all_editions(self):
        from test_touch_scale import NATIVE_COMBAT_STUB
        for edition in ("toe", "vanilla", "hof"):
            with self.subTest(edition=edition):
                path = ROOT / "android/host/touch_scale.c"
                if edition != "toe":
                    path, _ = port_patches.adapt_host_source(path, ROOT / "build/tests" / ("resource-static-" + edition), edition)
                source = path.read_text(encoding="utf-8")
                mapping = port_patches.load_contract(edition)["addresses"]
                constants = {
                    "MAP_FE719C": "00FE719C", "MAP_F74BE0": "00F74BE0", "MAP_F74BE4": "00F74BE4",
                    "MAP_F74BE8": "00F74BE8", "MAP_F74BEC": "00F74BEC", "MAP_F74BF0": "00F74BF0",
                    "MAP_F74BF4": "00F74BF4", "MAP_ABE980": "00ABE980", "MAP_8385A0": "008385A0",
                    "MAP_66A4D0": "0066A4D0",
                }
                definitions = "\n".join("#define " + key + " 0x" + mapping.get(value, value) + "u" for key, value in constants.items())
                cache = source[source.index("/* Resource-target discovery cache."):source.index("/* Resource counts are refreshed")]
                code = (NATIVE_COMBAT_STUB + function(source, "static uint32_t scale_root(") +
                        cache + function(source, "static int scale_has_text(") +
                        function(source, "static void scale_resource_text(uint32_t window, unsigned depth, unsigned *remaining, int inside)\n") +
                        function(source, "static int scale_pump(") +
                        function(source, "void void_touch_scale_pump("))
                code = code.replace("sub_" + mapping.get("00A50560", "00A50560"), "layout_anchor")
                root_off = re.search(r"layer->root : \(screen \? scale_read32\(screen \+ (0x[0-9A-Fa-f]+)\)", code).group(1)
                definitions += "\n#define SCREEN_ROOT " + root_off + "u"
                compile_probe("resource-static-" + edition, definitions + "\n" + STATIC_PROBE.replace("/* ACTUAL */", code), {})


if __name__ == "__main__":
    unittest.main()
