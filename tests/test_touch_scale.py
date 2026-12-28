"""Run native UI scaling against the original viewport and relayout ABI."""
from pathlib import Path
import unittest
from test_static_tls import compile_probe as native_compile_probe
from test_d3d_lifecycle import function

def portable_scale(source):
    """Keep the production logic while spelling POSIX I/O and GNU types for MSVC."""
    # Renderer CPU atlas access has its own real-alpha fixtures in test_scale_text_fit.
    source = source.replace('#include "../render/h5r_internal.h"\n', '')
    marker = 'static int scale_font_image('
    if marker in source:
        source = source.replace(function(source, marker),
            'static int scale_font_image(uint32_t texture, scale_alpha_image *image)'
            '{ (void)texture; (void)image; return 0; }')
    source = source.replace("#include <unistd.h>", "#include <io.h>\n#define unlink _unlink\n#define access _access\n#define F_OK 0")
    declaration = "struct { uint32_t type; int requested, percent; float base_w, base_h; }"
    source = source.replace("static " + declaration + " fit_memory[16];", "typedef " + declaration + " fit_memory_entry;\nstatic fit_memory_entry fit_memory[16];")
    return source.replace("__typeof__(fit_memory) data;", "fit_memory_entry data[16];").replace("__typeof__(fit_memory[0])", "fit_memory_entry")

def compile_probe(name, harness, headers):
    native_compile_probe(name, portable_scale(harness), {key: portable_scale(value) for key, value in headers.items()})


ROOT = Path(__file__).resolve().parents[1]

LOADING_PROBE = r'''
    {
    /* The first loading pump fits the 1010 px text width and reserves 313 px of text
       plus 240 px of artwork: floor(min(1366/1010, 768/553) * 100) = 135%. */
    backbuffer_w=1920;backbuffer_h=1080;dimensions(1920,1080,1366,768);
    MEM32(0x22000)=0x00E1DA84u;void_touch_set_scale(2.f);pump();
    near(MEMF(0xF74BE0),683);near(MEMF(0xF74BE4),384);
    assert(scale_percent==200&&fit.requested==200);
    int before=relayouts,abort_count=aborts;
    unsigned battle_frames=native_combat_frames;
    MEM32(0x22000)=0x00E34674u;gesture_active=1;pump();
    near(MEMF(0xF74BE0),1366/1.35f);near(MEMF(0xF74BE4),768/1.35f);
    assert(scale_percent==200&&fit.requested==135&&fit.percent==135);
    /* The loading root is laid out by void_touch_loading_frame, not the global relayout. */
    assert(relayouts==before&&aborts==abort_count+1&&!gesture_active);
    assert(native_combat_frames==battle_frames);
    before=relayouts;abort_count=aborts;
    for(unsigned idle=0;idle<12;++idle)pump();
    assert(relayouts==before&&aborts==abort_count&&scale_percent==200);
    dimensions(1920,1080,777,666);pump();
    near(MEMF(0xF74BE0),1366/1.35f);near(MEMF(0xF74BE4),768/1.35f);
    assert(relayouts==before&&fit.requested==135&&scale_percent==200);
    before=relayouts;backbuffer_w=1280;backbuffer_h=800;pump();
    assert(relayouts==before); /* Wait for the original UI physical resize. */
    dimensions(1280,800,777,666);pump();
    near(MEMF(0xF74BE0),1229/1.21f);near(MEMF(0xF74BE4),768/1.21f);
    assert(relayouts==before&&fit.requested==121&&scale_percent==200);
    /* Reuse the same address for ordinary UI: the saved request returns. */
    MEM32(0x22000)=0x00E1DA84u;pump();
    near(MEMF(0xF74BE0),614.5f);near(MEMF(0xF74BE4),384);
    assert(scale_percent==200&&fit.requested==200&&fit.percent==200);
    assert(native_combat_frames>battle_frames);
    puts("PASS LoadingScreen first pump135/121 from UI200, bounded text/art fit, preserved choice, resize/idempotence and ordinary UI200 restore");
    }
'''

CINEMATIC_PROBE = r'''
    {
    const uint32_t cinematic_types[]={0x00E3261Cu,0x00E3DD4Cu,0x00E3D1ECu,0x00E34674u};
    const float user_scales[]={.5f,1.25f,2.f};
    for(unsigned kind=0;kind<4;++kind)for(unsigned choice=0;choice<3;++choice){
        float scale=user_scales[choice];int requested=(int)lroundf(scale*100);
        /* Independent reference limits: text width at 1920x1080 allows 135%,
           the 1280x800 canvas allows 121%; requests below 100 use native 100. */
        int percent=kind==3?(requested<100?100:requested>135?135:requested):100;
        int resized_percent=kind==3?(requested<100?100:requested>121?121:requested):100;
        backbuffer_w=1920;backbuffer_h=1080;dimensions(1920,1080,1366,768);
        MEM32(0x22000)=0x00E1DA84u;void_touch_set_scale(scale);pump();
        near(MEMF(0xF74BE0),1366.0f/scale);near(MEMF(0xF74BE4),768.0f/scale);
        assert(scale_percent==requested);
        unsigned battle_frames=native_combat_frames;int before=relayouts;
        /* The same screen allocation may be reused for a cinematic. */
        MEM32(0x22000)=cinematic_types[kind];gesture_active=1;pump();
        near(MEMF(0xF74BE0),136600.0f/percent);near(MEMF(0xF74BE4),76800.0f/percent);
        /* Loading skips the global walk; cutscene, dialog and video still relayout once. */
        int relayout=cinematic_types[kind]==0x00E34674u?0:1;
        assert(scale_percent==requested&&relayouts==before+relayout);
        assert(gesture_active==(kind==3&&percent==requested)); /* No abort when the canvas already fits. */
        gesture_active=0;
        assert(native_combat_frames==battle_frames);
        before=relayouts;int abort_count=aborts;
        for(unsigned idle=0;idle<12;++idle)pump();
        assert(relayouts==before&&aborts==abort_count&&scale_percent==requested);
        /* Native relayout can reset the canvas while the cinematic is active. */
        dimensions(1920,1080,777,666);pump();
        near(MEMF(0xF74BE0),136600.0f/percent);near(MEMF(0xF74BE4),76800.0f/percent);
        assert(relayouts==before+relayout&&scale_percent==requested);
        before=relayouts;backbuffer_w=1280;backbuffer_h=800;pump();
        assert(relayouts==before); /* D3D/UI physical-size race: no premature write. */
        dimensions(1280,800,777,666);pump();
        near(MEMF(0xF74BE0),122900.0f/resized_percent);near(MEMF(0xF74BE4),76800.0f/resized_percent);
        assert(relayouts==before+relayout&&scale_percent==requested);
        MEM32(0x22000)=0x00E1DA84u;pump();
        near(MEMF(0xF74BE0),1229.0f/scale);near(MEMF(0xF74BE4),768.0f/scale);
        assert(scale_percent==requested&&native_combat_frames>battle_frames);
    }
    puts("PASS cinematic canvas100 and loading text/art fit at UI50/125/200, stored choice and battle restore, pointer reuse, idempotence, native reset and resize race");
    }
'''
CINEMATIC_PROBE = LOADING_PROBE + CINEMATIC_PROBE

HARNESS = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
/* No persistence across probes and no writes to real user data. */
static const char *void_data_dir(void){return "missing-test-userdata";}
static unsigned char memory[0x1100000];
#define MEM32(a) (*(uint32_t *)(memory+(uint32_t)(a)))
#define MEMF(a) (*(float *)(memory+(uint32_t)(a)))
#define MEM8(a) (*(uint8_t *)(memory+(uint32_t)(a)))
#define GPTR(a) (memory+(uint32_t)(a))
typedef int pthread_mutex_t;
#define PTHREAD_MUTEX_INITIALIZER 0
static int locked;
static void pthread_mutex_lock(pthread_mutex_t *m) {(void)m;assert(!locked);locked=1;}
static void pthread_mutex_unlock(pthread_mutex_t *m) {(void)m;assert(locked);locked=0;}
enum { TOUCH_ABORT=10 };
typedef struct {int kind;float x,y,dx,dy,scale;} void_touch_event;
typedef void (*void_fn)(void);
static float old_w,old_h;
/* A pump can now settle several fits using retained layers without calling native relayout.
   Observe each completed canvas write so the next abort still checks the preceding canvas. */
static void fixture_log(const char *format,...){
    if(strstr(format,"ui-scale=")||strstr(format,"ui-modal screen=")){
        old_w=MEMF(0xF74BE0);old_h=MEMF(0xF74BE4);
    }
}
#define VLOG(...) fixture_log(__VA_ARGS__)
#define void_log fixture_log
static int mapped=1, writable=1, dispatch=1, has_screen=1;
static unsigned native_combat_frames, native_combat_checks;
static float last_combat_height,last_combat_hud,last_combat_top,last_combat_bottom;
static void void_touch_adventure_frame(uint32_t s,float h,float t,float b) {(void)s;(void)h;(void)t;(void)b;}
static void void_touch_combat_frame(uint32_t s,float w,float h,float hud,float t,float b) {
    if(!s){++native_combat_checks;return;}
    assert(s==0x22000&&w>0&&h>=384&&hud>=0&&hud<=h&&t>=0&&b>=t&&b<=h);
    last_combat_height=h;
    last_combat_hud=hud;last_combat_top=t;last_combat_bottom=b;
    ++native_combat_frames;
}
static int backbuffer_w=1920,backbuffer_h=1080,aborts,relayouts,queries,gesture_active;
static int text_refreshes[3], bad_cast, cycle_screens;
static int alternate_top, viewport_calls, viewport_stage, allocation_fail, flip_on_query, pump_layouts;
/* CWindow elements of the top root: primary vtable 0x71000 (placement getter +8, layout +0x24). */
static const uint32_t elements[]={0x61000,0x61400,0x61800,0x61C00,0x62000};
static float native_axis(uint32_t mode,float origin,float span,float pos,float low,float size) {
    return mode==1?origin+truncf((span-truncf(size))*.5f)+pos:mode==2?origin+span-size+pos:mode==3?origin+low:origin+pos;
}
static void native_layout(uint32_t e,const float *r) {
    uint32_t p=MEM32(e+0x140);
    MEMF(e+0x64)=native_axis(MEM32(p+0x9C),r[0],r[2]-r[0],MEMF(p+0x88),MEMF(p+0xB0),MEMF(p+0xA4));
    MEMF(e+0x68)=native_axis(MEM32(p+0x94),r[1],r[3]-r[1],MEMF(p+0x8C),MEMF(p+0xB4),MEMF(p+0xA8));
}
/* The original CWindow::Layout: thiscall, parent rectangle at [esp+4], RET 4. */
static uint32_t g_ecx, g_esp;
static int g_fp_top;
static uint32_t void_window_main(void){return 1;}
static uint32_t void_window_thread(uint32_t hwnd){(void)hwnd;return 7;}
static uint32_t void_thread_id(void){return 7;}
typedef struct {uint32_t ecx,esp;} void_regs;
static void void_regs_save(void_regs *r){r->ecx=g_ecx;r->esp=g_esp;}
static void void_regs_load(const void_regs *r){g_ecx=r->ecx;g_esp=r->esp;}
static int lifted_layouts;
static void sub_00A50560(void) {
    const float *parent=(const float *)GPTR(MEM32(g_esp+4));
    if (MEM32(g_ecx)==0x00E2FDB0u && !MEM8(MEM32(g_ecx+0x140)+0x70)) {
        memcpy(GPTR(g_ecx+0xDC),parent,16);
        MEM8(g_ecx+0xEC)=1;
    } else {
        native_layout(g_ecx,parent);
        MEM8(g_ecx+0xEC)=0;
    }
    g_esp+=8;++lifted_layouts;
}
/* Its dispatch entry, as virtual calls resolve it. */
static void_fn layout_entry;
static void_fn root_draw_entry;
static float draw_width, draw_height;
static void native_root_draw(void) {
    draw_width=MEMF(0xF74BE0);draw_height=MEMF(0xF74BE4);g_esp+=8;
}
static void void_dispatch_add(uint32_t va,void_fn fn) {
    assert(fn);
    if(va==0x48E850){assert(!root_draw_entry);root_draw_entry=fn;return;}
    assert(va==0xA50560&&!layout_entry);layout_entry=fn;
}
static void layout_through_entry(uint32_t window,uint32_t rect) {
    g_esp=0x7F000;MEM32(g_esp)=0xDEADu;MEM32(g_esp+4)=rect;g_ecx=window;
    (layout_entry?layout_entry:sub_00A50560)();assert(g_esp==0x7F008);
}
static void layout_through_override(uint32_t window,const float *parent) {
    memcpy(GPTR(0x7E000),parent,16);layout_through_entry(window,0x7E000);
}
static void native_children(uint32_t complete) {
    /* A50560 -> A4F710: children against the root's own rectangle, each through slot +0x24. */
    uint32_t p=MEM32(complete+0x140);float r[4]={MEMF(complete+0x64),MEMF(complete+0x68),0,0};
    r[2]=r[0]+MEMF(p+0xA4);r[3]=r[1]+MEMF(p+0xA8);
    for(uint32_t i=MEM32(complete+0xA4);i<MEM32(complete+0xA8);i+=4)layout_through_override(MEM32(i),r);
}
static uint32_t module=0x400000;
static int native_w=2399,native_h=1501;
static int native_size(int*w,int*h){*w=native_w;*h=native_h;return 1;}
static int (*void_android_display_size)(int*,int*);
static uint32_t void_module_exe_base(void) {return module;}
static int void_vm_readable(uint32_t a,uint32_t n) {return mapped&&a>0&&(uint64_t)a+n<=sizeof memory;}
static int void_vm_writable(uint32_t a,uint32_t n) {return writable&&void_vm_readable(a,n);}
static void dummy(void) {}
static uint32_t void_galloc(uint32_t size) {assert(size==16||size==128);return allocation_fail?0:size==16?0x80000:0x80100;}
static void sub_00A50560(void);
static void_fn void_dispatch_find(uint32_t a) {
    if(a==0x8885D0)return NULL; /* Scrollable rows have their own native-layout fixture. */
    if(a==0xA50560)return dispatch?(void_fn)sub_00A50560:NULL;
    if(a==0x48E850)return dispatch?native_root_draw:NULL;
    assert(a==0x66A4D0||a==0x8385A0||a==0x8384D0||a==0xD119FC||
           a==0xA4E570||a==0xB95AC0||a==0xABE980||a==0x487990||a==0xA504B0||a==0x488220||a==0xA50560);return dispatch?dummy:NULL;
}
static void void_input_screen_size(int *w,int *h) {*w=backbuffer_w;*h=backbuffer_h;}
static int void_touch_active_mode(void) { return 0; }
static int void_touch_held_point(uint32_t root,float p[2]){(void)root;(void)p;return 0;}
static void void_touch_engine_event(const void_touch_event *e) {
    assert(!locked&&e->kind==TOUCH_ABORT&&e->scale==1);
    assert(MEMF(0xF74BE0)==old_w&&MEMF(0xF74BE4)==old_h);
    gesture_active=0;++aborts;
}
static uint32_t void_call_guest(uint32_t va,int n,const uint32_t *args,int pops) {
    assert(!locked);
    if(va==0xD119FC) {
        assert(n==5&&args&&!pops&&!args[1]&&!args[4]);
        if(bad_cast)return 0;
        if(args[2]==0xF272C0) {
            assert(args[3]==0xF323A8);
            if(args[0]==0x20024)return 0x22000;
            assert(args[0]==0x21024);return 0x23000;
        }
        assert(args[2]==0xF2DAF4&&args[3]==0xF2DA88);
        if(args[0]==0x24044)return 0x30000;
        assert(args[0]==0x25044);return 0x31000;
    }
    assert(pops==1);
    if(va==0x8385A0) {assert(!n&&!args);++queries;if(queries==flip_on_query)alternate_top=1;return has_screen?(alternate_top?0x21000:0x20000):0;}
    assert(va==0x66A4D0&&n==1&&args&&!args[0]&&!gesture_active);
    assert(MEMF(0xF74BF0)==backbuffer_w&&MEMF(0xF74BF4)==backbuffer_h);
    assert(MEMF(0xF74BE0)>0&&MEMF(0xF74BE4)>0);
    /* Original relayout restores canonical parent rectangles, never resource positions. */
    MEMF(0x24000-0xF8+0x64)=MEMF(0x24000-0xF8+0x68)=0;
    MEMF(0x25000-0xF8+0x64)=MEMF(0x25000-0xF8+0x68)=0;
    MEMF(0x72000+0xA4)=MEMF(0xF74BE0);MEMF(0x72000+0xA8)=MEMF(0xF74BE4);
    native_children(0x24000-0xF8);
    old_w=MEMF(0xF74BE0);old_h=MEMF(0xF74BE4);
    ++relayouts;return 0;
}
static uint32_t void_call_guest_this(uint32_t va,uint32_t self,int n,const uint32_t *args) {
    assert(!locked);
    if(va==0x487990) {
        assert(n==1&&args&&args[0]==0x80000&&!viewport_stage);
        assert(self==(alternate_top?0x25000u:0x24000u));
        assert(MEM32(0xD0FC)==3&&MEM32(0xD100)==3);
        float *rect=(float *)GPTR(args[0]);
        assert(rect[2]-rect[0]>=1024&&rect[3]-rect[1]>=768);
        MEMF(self-0xF8+0x64)=rect[0]+7;
        MEMF(self-0xF8+0x68)=rect[1]+9;
        /* A stretched root takes the rectangle's size; the native setter lays out descendants. */
        uint32_t placement=MEM32(self-0xF8+0x140);
        MEMF(placement+0xA4)=rect[2]-rect[0];MEMF(placement+0xA8)=rect[3]-rect[1];
        native_children(self-0xF8);
        viewport_stage=1;return 0;
    }
    if(va==0xA50560) {
        /* The frame pump moving an element through its layout slot. */
        assert(n==1&&args&&args[0]==0x80000&&!viewport_stage);
        layout_through_entry(self,args[0]);++pump_layouts;return 0;
    }
    assert(!n&&!args);
    if(va==0x488330) {
        uint32_t root=self-0xF8;
        assert((root==0x25000u-0xF8u||root==0x24000u-0xF8u)&&!gesture_active);
        MEMF(root+0x64)=MEMF(root+0x68)=0;
        native_children(root);
        old_w=MEMF(0xF74BE0);old_h=MEMF(0xF74BE4);
        ++relayouts;return 0;
    }
    if(va==0xA504B0) {assert(viewport_stage==1&&self==(alternate_top?0x25014u:0x24014u));viewport_stage=2;return 0;}
    if(va==0x488220) {assert(viewport_stage==2&&self==(alternate_top?0x25000u-0xF8u:0x24000u-0xF8u));viewport_stage=0;++viewport_calls;return 0;}
    if(va==0x8384D0) {
        assert(self==0x20000||self==0x21000);
        return cycle_screens?0x20000:self==0x20000?0x21000:0;
    }
    assert(relayouts&&!gesture_active);
    if(va==0xA4E570) {assert(self==0x32000||self==0x37000);++text_refreshes[0];}
    else if(va==0xB95AC0) {assert(self==0x33000);++text_refreshes[1];}
    else {assert(va==0xABE980&&self==0x34000);++text_refreshes[2];}
    return 0;
}
static void void_audio_loading_frame(void) {}
#include "touch_scale_impl.h"
static void near_at(double a,double b,int line) {
    if(fabs(a-b)>=0.0002)fprintf(stderr,"line %d: %.4f != %.4f\n",line,a,b);
    assert(fabs(a-b)<0.0002);
}
#define near(a,b) near_at((a),(b),__LINE__)
static void dimensions(float pw,float ph,float vw,float vh) {
    MEMF(0xF74BF0)=pw;MEMF(0xF74BF4)=ph;
    MEMF(0xF74BE0)=vw;MEMF(0xF74BE4)=vh;
}
static void pump(void) {old_w=MEMF(0xF74BE0);old_h=MEMF(0xF74BE4);void_touch_scale_pump();}
int main(void) {
    MEM32(0x900)=0xE1DA84;viewport.screen=0x900;
    memcpy(GPTR(0x1000),"WindowFadedText",15);MEM32(0x2058)=0x1000;MEM32(0x205C)=0x100F;
    MEMF(0x208C)=150;MEMF(0x20A4)=512;MEMF(0x20A8)=128;MEM32(0x209C)=1;
    float fr[4]={0,0,1024,768},position[2],size[2],shift[2];
    scale_place(0,0,0x2000,fr,fr,985,439,position,size,shift);near(position[1]+shift[1],44);
    viewport.screen=0;
    near(scale_anchor_shift(2,774,256,0,1024,985),-39);
    near(scale_anchor_shift(2,528,256,0,768,439),-329);
    /* Autosave handover centred on the 100% canvas, seen after the view halves at UI 200%. */
    near(600+scale_anchor_shift(0,600,524,0,862,862),(862-524)*0.5);
    near(221+scale_anchor_shift(0,221,326,0,384,384),(384-326)*0.5);
    /* A window fully past the view still clamps to the near edge. */
    near(500+scale_anchor_shift(0,500,40,0,384,384),384-40);
    /* HoF ChangeProfile: its -220 bottom inset must not push a fitting dialog above the screen. */
    near(768-464-220+scale_anchor_shift(2,768-464-220,464,0,768,76800.0f/165),0);
    near(768-464-220+scale_anchor_shift(2,768-464-220,464,0,768,384),0);
    near((528+scale_anchor_shift(2,528,256,0,768,439))+33,
         561+scale_anchor_shift(2,561,57,0,768,439));
    MEMF(0xF74BE8)=1024;MEMF(0xF74BEC)=768;
    MEMF(0x10268C4)=7.5f;MEMF(0x10268C8)=-3.25f;
    MEM32(0xFE719C)=0x10000;
    /* Two original CBaseScreen roots with borrowed CWindow trees. */
    MEM32(0x20004)=MEM32(0x21004)=0x8000;MEM32(0x8004)=0x20;
    MEM32(0x220A0)=0x24000;MEM32(0x230A0)=0x25000;
    MEM32(0x24004)=MEM32(0x25004)=0x8100;MEM32(0x8108)=0x40;
    MEM32(0x30000)=MEM32(0x31000)=0x9000;MEM32(0x9004)=0xA4E570;
    MEM32(0x300A4)=0xA000;MEM32(0x300A8)=0xA014;
    for(int i=0;i<5;i++)MEM32(0xA000+4*i)=0x32000+0x1000*i;
    MEM32(0x310A4)=0xA100;MEM32(0x310A8)=0xA104;MEM32(0xA100)=0x37000;
    MEM32(0x32000)=MEM32(0x37000)=0x9000;MEM32(0x32070)=0x40000;MEM32(0x37070)=0x43000;
    MEM32(0x40004)=MEM32(0x43004)=0x50000;MEM32(0x40008)=MEM32(0x43008)=0x50002;
    MEM32(0x33000)=0x9200;MEM32(0x9204)=0xB95AC0;MEM32(0x33100)=0x41000;
    MEM32(0x3310C)=0x50010;MEM32(0x33110)=0x50012;
    MEM32(0x34000)=0x9300;MEM32(0x9304)=0xABE980;MEM32(0x34104)=0x42000;MEM32(0x42000)=0x9400;
    MEM32(0x35000)=0x9500;MEM32(0x9504)=0x123456;MEM32(0x35070)=0x40000; /* Nontext VM object is rejected. */
    MEM32(0x36000)=0x9000;MEM32(0x360A4)=0xA200;MEM32(0x360A8)=0xA1FF; /* Invalid child vector. */
    dimensions(1920,1080,1366,768);
    MEM32(0x22000)=0xE1DA84;
    pump();assert(!aborts&&!relayouts&&queries==1&&native_combat_frames==1);
    MEM32(0x22000)=0; /* Native UI stays in place; the battle projection is still registered. */

    void_touch_set_scale(.75f);
    assert(!aborts&&!relayouts); /* UI thread only records the request. */
    module=0;pump();module=0x400000;assert(!aborts);
    mapped=0;pump();mapped=1;assert(!aborts);
    writable=0;pump();writable=1;assert(!aborts);
    dispatch=0;pump();dispatch=1;assert(!aborts);
    backbuffer_w=1600;pump();backbuffer_w=1920;assert(!aborts); /* D3D/UI resize race. */
    MEMF(0xF74BE8)=800;pump();MEMF(0xF74BE8)=1024;assert(!aborts);
    MEM32(0xFE719C)=0;pump();MEM32(0xFE719C)=0x10000;assert(!aborts);
    has_screen=0;pump();has_screen=1;assert(!aborts);
    gesture_active=1;pump();assert(aborts==1&&relayouts==1&&!gesture_active);
    assert(text_refreshes[0]==2&&text_refreshes[1]==1&&text_refreshes[2]==1);
    near(MEMF(0xF74BE0),1366.0/.75);near(MEMF(0xF74BE4),1024);
    assert(MEMF(0xF74BF0)==1920&&MEMF(0xF74BF4)==1080);
    assert(MEMF(0xF74BE8)==1024&&MEMF(0xF74BEC)==768);
    assert(MEMF(0x10268C4)==7.5f&&MEMF(0x10268C8)==-3.25f);
    /* Original conversion/inverse and camera aspect remain coherent. */
    double vx=MEMF(0xF74BE0),vy=MEMF(0xF74BE4);
    double lx=700.0/1920*vx+7.5,ly=500.0/1080*vy-3.25;
    near((lx-7.5)/vx*1920,700);near((ly+3.25)/vy*1080,500);
    near((lx-7.5)/vx,700.0/1920);near((ly+3.25)/vy,500.0/1080);
    near(vy/vx,768.0/1366); /* CF7D90's projection input is height/width. */
    int seen_queries=queries;
    for(int i=0;i<20;i++)pump();
    assert(aborts==1&&relayouts==1&&queries==seen_queries+20);
    assert(text_refreshes[0]==2&&text_refreshes[1]==1&&text_refreshes[2]==1);
    void_touch_set_scale(.75f);pump();assert(relayouts==1);

    dimensions(1920,1080,1366,768);pump(); /* Engine resets virtual UI after resize. */
    assert(aborts==2&&relayouts==2);pump();assert(relayouts==2);
    backbuffer_w=2560;backbuffer_h=1600;dimensions(2560,1600,1229,768);pump();
    near(MEMF(0xF74BE0),1229.0/.75);near(MEMF(0xF74BE4),1024);
    assert(aborts==3&&relayouts==3);pump();assert(relayouts==3);
    backbuffer_w=800;backbuffer_h=1200;dimensions(800,1200,1024,1536);pump();
    near(MEMF(0xF74BE0),1024.0/.75);near(MEMF(0xF74BE4),2048);
    assert(relayouts==4);

    void_touch_set_scale(-10);
    void_touch_set_scale(NAN);void_touch_set_scale(INFINITY);
    pump();near(MEMF(0xF74BE0),2048);near(MEMF(0xF74BE4),3072);assert(relayouts==5);
    void_touch_set_scale(1);pump();
    near(MEMF(0xF74BE0),1024);near(MEMF(0xF74BE4),1536);assert(relayouts==6);
    void_touch_set_scale(.5f);
    dimensions(NAN,1200,1024,1536);pump();assert(relayouts==6);
    dimensions(800,0,1024,1536);pump();assert(relayouts==6);
    dimensions(800,1200,NAN,1536);pump();assert(relayouts==6);
    backbuffer_w=16384;backbuffer_h=1;dimensions(16384,1,1024,768);pump();assert(relayouts==6);
    assert(text_refreshes[0]==12&&text_refreshes[1]==6&&text_refreshes[2]==6);
    /* Repeated screen pointers and self-child links cannot cause an unbounded refresh. */
    backbuffer_w=800;backbuffer_h=1200;dimensions(800,1200,1024,1536);cycle_screens=1;
    MEM32(0xA010)=0x30000;pump();assert(relayouts==7);
    assert(text_refreshes[0]==13&&text_refreshes[1]==7&&text_refreshes[2]==7);
    cycle_screens=0;bad_cast=1;void_touch_set_scale(1);pump();assert(relayouts==8);
    assert(text_refreshes[0]==13&&text_refreshes[1]==7&&text_refreshes[2]==7);
    /* Above 100% the root keeps its 1024x768 frame at the top-left and CWindow::Layout
       places each element at its edge or centre of the smaller screen. */
    bad_cast=0;backbuffer_w=1920;backbuffer_h=1080;
    MEM32(0x24000)=MEM32(0x25000)=0xA800;
    MEM32(0xA848)=0x487990;MEM32(0xA84C)=0x488330;
    MEM32(0x240C8)=MEM32(0x250C8)=0xD000;
    MEM32(0xD0FC)=3;MEM32(0xD100)=3;
    MEM32(0x2214C)=0x52000;MEM32(0x52000)=0x52000;
    MEM32(0x2314C)=0x53000;MEM32(0x53000)=0x53000;
    static const unsigned char getter[]={0x8B,0x81,0x40,0x01,0,0,0xC3}; /* mov eax,[ecx+140h]; ret */
    memcpy(GPTR(0x70000),getter,sizeof getter);
    MEM32(0x71008)=0x70000;MEM32(0x71024)=0xA50560;
    const uint32_t root=0x24000-0xF8;
    MEM32(root)=MEM32(0x25000-0xF8)=0x71000;MEM32(root+0x140)=0x72000;MEM32(0x25000-0xF8+0x140)=0x73000;
    MEM8(0x72000+0x70)=MEM8(0x73000+0x70)=1;
    MEM32(root+0xA4)=0x74000;MEM32(root+0xA8)=0x74000+4*5;
    /* A bottom-right button, a top-left logo, a bottom panel placed by absolute position,
       a window its own code moves and a hidden non-centred panel larger than the scaled screen. */
    static const float spec[5][7]={{100,50,2,2,-10,-20,1},{300,100,0,0,0,0,1},{200,150,0,0,2,600,1},
                                   {80,40,0,0,0,0,1},{900,700,0,0,0,0,0}};
    for(int i=0;i<5;i++){
        uint32_t e=elements[i],q=0x63000+0x200*i;
        MEM32(0x74000+4*i)=e;MEM32(e)=0x71000;MEM32(e+0x140)=q;MEM32(e+0x28)=root;
        MEMF(q+0xA4)=spec[i][0];MEMF(q+0xA8)=spec[i][1];
        MEM32(q+0x9C)=(uint32_t)spec[i][2];MEM32(q+0x94)=(uint32_t)spec[i][3];
        MEMF(q+0x88)=spec[i][4];MEMF(q+0x8C)=spec[i][5];MEM8(q+0x70)=(uint8_t)spec[i][6];
    }
    #define AT(i,x,y) (near(MEMF(elements[i]+0x64),x),near(MEMF(elements[i]+0x68),y))
    dimensions(1920,1080,1366,768);void_touch_set_scale(9);
    int relayouts_before=relayouts;
    gesture_active=1;pump();near(MEMF(0xF74BE0),683);near(MEMF(0xF74BE4),384);
    assert(viewport_calls==1&&!gesture_active&&relayouts==relayouts_before+1);
    near(MEMF(root+0x64),7);near(MEMF(root+0x68),9); /* The root frame stays at the top. */
    AT(0,573,314);AT(1,0,0);AT(2,2,216);AT(3,0,0);
    /* The dispatch entry anchored them while the original layout ran: nothing left for the pump. */
    assert(layout_entry&&!pump_layouts);
    float origin_x=MEMF(0x10268C4),origin_y=MEMF(0x10268C8);
    assert(!void_touch_ui_pan(0x22000,1920,1080)&&viewport_calls==1); /* Nothing is left to pan to. */
    int fonts=text_refreshes[0],laid=lifted_layouts;
    for(int i=0;i<20;i++)pump();
    assert(viewport_calls==1&&lifted_layouts==laid&&relayouts==relayouts_before+1&&text_refreshes[0]==fonts);
    MEMF(elements[3]+0x64)=500;MEMF(elements[3]+0x68)=300;pump(); /* Its own code moved it. */
    AT(3,500,300);assert(lifted_layouts==laid);
    MEMF(elements[3]+0x64)=500;MEMF(elements[3]+0x68)=500;pump(); /* Off the screen: kept on it. */
    AT(3,500,344);assert(pump_layouts==1);pump();AT(3,500,344);assert(pump_layouts==1);
    MEMF(root+0x64)=0;pump();assert(viewport_calls==2); /* A native relayout is anchored again. */
    AT(0,573,314);AT(1,0,0);AT(2,2,216);AT(3,0,0);pump();assert(viewport_calls==2);
    /* A stored or already shifted parent rectangle is laid out as given. */
    const float stored[4]={7-348,9-393,1031-348,777-393};
    layout_through_override(elements[0],stored);AT(0,573,314);
    /* Projected troop counts retain their world position, including offscreen. */
    uint32_t stack=elements[3],sp=MEM32(stack+0x140);
    memcpy(GPTR(0x7D000),"StackInfo",9);MEM32(sp+0x58)=0x7D000;MEM32(sp+0x5C)=0x7D009;
    MEMF(sp+0x88)=600.25f;MEMF(sp+0x8C)=400.5f;
    const float unshifted[4]={0,0,1024,768};
    layout_through_override(stack,unshifted);AT(3,600.25f,400.5f);
    pump();AT(3,600.25f,400.5f);
    MEM32(sp+0x58)=MEM32(sp+0x5C)=0;MEMF(sp+0x88)=MEMF(sp+0x8C)=0;
    memcpy(GPTR(0x7D000),"TownHeroPanel",13);MEM32(sp+0x58)=0x7D000;MEM32(sp+0x5C)=0x7D00D;
    for(int visible=0;visible<2;++visible) {
        MEM8(sp+0x70)=(uint8_t)visible;
        scale_pass measured={.view_w=683,.view_h=384,.remaining=4096,.map_bottom=384};
        scale_anchor(root,0,&measured);assert(measured.map_army==(unsigned)visible);
    }
    MEM32(sp+0x58)=MEM32(sp+0x5C)=0;
    /* A centred dialog reserves 700 + 24 px for its title: floor(76800/724) = 106%. */
    MEM32(0x63800+0x9C)=MEM32(0x63800+0x94)=1;
    MEM8(0x63000+0x200*4+0x70)=1;pump();
    near(MEMF(0xF74BE0),1366/1.06);near(MEMF(0xF74BE4),768/1.06);
    assert(relayouts==relayouts_before+2&&viewport_calls==3);
    AT(4,201,12);AT(0,7+1366/1.06-110,655);AT(2,9,557);
    for(int i=0;i<5;i++)pump();assert(relayouts==relayouts_before+2&&viewport_calls==3);
    MEM32(0x63800+0x9C)=MEM32(0x63800+0x94)=0;
    MEM8(0x63000+0x200*4+0x70)=0;pump(); /* Closed: the requested scale returns. */
    near(MEMF(0xF74BE0),683);near(MEMF(0xF74BE4),384);assert(relayouts==relayouts_before+3);
    AT(0,573,314);AT(2,2,216);
    assert(MEMF(0x10268C4)==origin_x&&MEMF(0x10268C8)==origin_y);
    /* Modal owner changes admit only the current root, not a retained window pointer. */
    alternate_top=1;pump();assert(viewport_calls==5);
    MEM32(0x53000)=0;pump();assert(viewport_calls==5);MEM32(0x53000)=0x53000;
    /* Invalid root ABI/resource modes and failed scratch allocation fail closed. */
    alternate_top=0;MEM32(0xA848)=0;viewport.root=0;pump();assert(viewport_calls==5);
    MEM32(0xA848)=0x487990;MEM32(0xD0FC)=4;pump();assert(viewport_calls==5);MEM32(0xD0FC)=3;
    viewport_scratch=0;allocation_fail=1;pump();assert(viewport_calls==5);
    allocation_fail=0;pump();assert(viewport_calls==6);
    /* Without the original getter shape the original layout is left alone. */
    MEM8(0x70006)=0x90;MEMF(root+0x64)=0;pump();AT(0,921,707);AT(1,7,9);MEM8(0x70006)=0xC3;
    void_touch_set_scale(1);pump();
    near(MEMF(0xF74BE0),1366);near(MEMF(0xF74BE4),768);
    assert(MEMF(0x24000-0xF8+0x64)==0&&MEMF(0x24000-0xF8+0x68)==0);
    AT(0,1366-110,768-70);AT(1,0,0); /* At 100% every element is where the original puts it. */
    assert(MEM32(0xD0FC)==3&&MEM32(0xD100)==3); /* Resource layout was never mutated. */
    /* HoF JoinFleeBox keeps its own position when the larger canvas now fits it.
       Both sides of the fit must choose 157, including the 24 px title margin. */
    MEMF(root+0x64)=MEMF(root+0x68)=0;
    MEMF(0x720A4)=1024;MEMF(0x720A8)=768;
    for(int i=0;i<5;++i)MEM8(0x63000+0x200*i+0x70)=0;
    uint32_t modal_window=elements[4],modal_placement=0x63800;
    MEM8(modal_placement+0x70)=1;MEMF(modal_placement+0xA4)=526;MEMF(modal_placement+0xA8)=465;
    MEM32(modal_placement+0x94)=MEM32(modal_placement+0x9C)=1;
    MEMF(modal_placement+0x88)=MEMF(modal_placement+0x8C)=0;
    MEMF(modal_window+0x64)=168;MEMF(modal_window+0x68)=0;
    fit.screen=0x22000;MEM32(0x52000)=0x52010;
    assert(scale_fits(root,0,862,384,1724,768,200)==157);
    assert(scale_fits(root,0,172400.0f/157,76800.0f/157,1724,768,200)==157);
    MEM32(0x52000)=0x52000; /* Self-positioned non-modal dialogs must fit too. */
    assert(scale_fits(root,0,172400.0f/157,76800.0f/157,1724,768,200)==157);
    MEM8(modal_placement+0x70)=0;
    assert(scale_fits(root,0,172400.0f/157,76800.0f/157,1724,768,200)==165); /* Hidden centred pages reserve their native height. */
    /* The console owns its off-screen ShowConsole animation and must not drive fitting. */
    memcpy(GPTR(0x7E000),"Console",7);MEM32(modal_placement+0x58)=0x7E000;MEM32(modal_placement+0x5C)=0x7E007;
    MEM8(modal_placement+0x70)=1;MEMF(modal_window+0x68)=-400;
    assert(scale_fits(root,1,862,384,1724,768,200)==200);
    near(MEMF(modal_window+0x68),-400);MEM8(modal_placement+0x70)=0;
    /* Rounded render resolution cannot change the logical UI size. */
    void_android_display_size=native_size;
    backbuffer_w=1319;backbuffer_h=826;dimensions(1319,826,1227,768);pump();
    near(MEMF(0xF74BE0),1228);near(MEMF(0xF74BE4),768);
    backbuffer_w=600;backbuffer_h=375;dimensions(600,375,1229,768);pump();
    near(MEMF(0xF74BE0),1228);near(MEMF(0xF74BE4),768);
    /* A different-aspect game mode remains letterboxed and uses its own canvas. */
    backbuffer_w=1280;backbuffer_h=720;dimensions(1280,720,1366,768);
    pump();near(MEMF(0xF74BE0),1366);near(MEMF(0xF74BE4),768);
    /* The initiative strip and right combat dial share one bottom row. Their
       individual widths fit at 200%, but their combined occupied width does not. */
    {
    viewport.screen=0x9000;MEM32(viewport.screen)=0xE1DA84;
    for(int i=0;i<5;i++)MEM8(MEM32(elements[i]+0x140)+0x70)=0;
    MEMF(root+0x64)=MEMF(root+0x68)=0;
    uint32_t root_place=MEM32(root+0x140);
    MEMF(root_place+0xA4)=1024;MEMF(root_place+0xA8)=768;
    const char *names[2]={"ATBBar","Jogdial"};
    for(int i=0;i<2;i++){
        uint32_t p=MEM32(elements[i]+0x140),name=0x7B000+32*i;
        memcpy(GPTR(name),names[i],strlen(names[i]));MEM32(p+0x58)=name;MEM32(p+0x5C)=name+(uint32_t)strlen(names[i]);
        MEM8(p+0x70)=1;MEM32(p+0x94)=2;MEM32(p+0x9C)=i?2:0;
        MEMF(p+0x88)=i?-22.f:21.f;MEMF(p+0x8C)=i?-4.f:-9.f;
        MEMF(p+0xA4)=i?203.f:766.f;MEMF(p+0xA8)=i?215.f:162.f;
        native_layout(elements[i],unshifted);
    }
    int combat_fit=scale_fits(root,0,967.4418f,446.5116f,1664,768,200);
    assert(combat_fit==164);
    float combat_view=1664.0f*100/(float)combat_fit,row_pos[2],row_size[2],row_shift[2];
    scale_place(0,0,MEM32(elements[1]+0x140),unshifted,unshifted,combat_view,768.0f*100/(float)combat_fit,row_pos,row_size,row_shift);
    assert(row_pos[0]+row_shift[0]>=21+766); /* no initiative/dial overlap */
    MEM8(MEM32(elements[1]+0x140)+0x70)=0;
    assert(scale_fits(root,0,832,384,1664,768,200)==200); /* no hidden dial reservation */
    MEM8(MEM32(elements[1]+0x140)+0x70)=1;MEM32(viewport.screen)=0;
    assert(scale_fits(root,0,832,384,1664,768,200)==164); /* Opposite anchored panels now reserve space on every screen. */
    }
    /* Battle projection is armed before any creature label exists, also at enlarged UI. */
    MEM32(0x22000)=0xE1DA84;
    unsigned frames_before=native_combat_frames;
    void_touch_set_scale(1.25f);pump();
    assert(native_combat_frames>frames_before&&last_combat_height<768);
    frames_before=native_combat_frames;
    void_touch_set_scale(2);pump();
    assert(native_combat_frames>frames_before&&last_combat_height<768);
    for(int ui=1;ui<=2;++ui){
        void_touch_set_scale((float)ui);pump();
        unsigned open_checks=native_combat_checks;
        frames_before=native_combat_frames;
        MEM32(root+0x1F4)=elements[4];pump();
        assert(native_combat_checks>open_checks && native_combat_frames==frames_before);
        MEM32(root+0x1F4)=0;pump();
        assert(native_combat_frames>frames_before);
    }
    /* Only visible stack labels may steer the once-per-side deployment correction. */
    uint32_t label=MEM32(elements[0]+0x140);
    memcpy(GPTR(0x79000),"StackInfo",9);MEM32(label+0x58)=0x79000;MEM32(label+0x5C)=0x79009;
    MEM8(label+0x70)=1;MEMF(label+0xA8)=20;
    const float labels[]={-10,30,380,NAN};
    for(unsigned i=0;i<4;++i){
        MEMF(label+0x8C)=labels[i];scale_pass pass={.view_w=832,.view_h=384,.remaining=64};
        scale_anchor(root,0,&pass);
        assert(pass.stacks==(unsigned)(i==1));
        if(i==1)assert(pass.stack_top==30&&pass.stack_bottom==50);
    }
    /* Device replay: UI125 deployment uses PlacementBar600x165, while ATBBar is hidden.
       The bar is below the old .45*1365.6 width cutoff, so no fitting was ever armed. */
    MEM32(viewport.screen)=0xE1DA84;
    MEMF(root+0x64)=MEMF(root+0x68)=0;
    MEMF(0x72000+0xA4)=1365.6f;MEMF(0x72000+0xA8)=768;
    const char *battle_names[5]={"PlacementBar","Jogdial","ATBBar","StackInfo","StackInfo"};
    const float battle_spec[5][7]={{600,165,0,2,18,-12,1},{203,215,2,2,-22,-4,1},
        {766,162,0,2,21,-9,0},{27,24,0,0,361.77716f,450.3046f,1},
        {35,24,0,0,932.9798f,503.2166f,1}};
    const float battle_parent[4]={0,0,1365.6f,768};
    for(int i=0;i<5;++i){
        uint32_t p=MEM32(elements[i]+0x140),name=0x7A000+32*i;
        memcpy(GPTR(name),battle_names[i],strlen(battle_names[i]));
        MEM32(p+0x58)=name;MEM32(p+0x5C)=name+(uint32_t)strlen(battle_names[i]);
        MEMF(p+0xA4)=battle_spec[i][0];MEMF(p+0xA8)=battle_spec[i][1];
        MEM32(p+0x9C)=(uint32_t)battle_spec[i][2];MEM32(p+0x94)=(uint32_t)battle_spec[i][3];
        MEMF(p+0x88)=battle_spec[i][4];MEMF(p+0x8C)=battle_spec[i][5];MEM8(p+0x70)=(uint8_t)battle_spec[i][6];
        native_layout(elements[i],battle_parent);
    }
    assert(scale_fits(root,1,1365.6f,614.4f,1707,768,125)==125);
    near(last_combat_hud,437);near(last_combat_top,450.3046f);near(last_combat_bottom,527.2166f);
    assert(scale_fits(root,0,832,384,1664,768,200)==197); /* Placement bar and dial fit together. */
    uint32_t placement_bar=MEM32(elements[0]+0x140),atb=MEM32(elements[2]+0x140);
    MEM8(placement_bar+0x70)=0;
    assert(scale_fits(root,1,1365.6f,614.4f,1707,768,125)==125);
    near(last_combat_hud,614.4f); /* Hidden deployment HUD must not steer the lens. */
    MEM8(atb+0x70)=1;
    assert(scale_fits(root,1,1365.6f,614.4f,1707,768,125)==125);
    near(last_combat_hud,443); /* Ordinary battle initiative retains its original measurement. */
    /* First battle frames: no stack label is shown yet, the enlarged HUD is compensated already
       (every edition; 1.6/2.1 once waited for a label). */
    MEM8(MEM32(elements[3]+0x140)+0x70)=0;MEM8(MEM32(elements[4]+0x140)+0x70)=0;
    last_combat_hud=-1;
    assert(scale_fits(root,1,1365.6f,614.4f,1707,768,125)==125);
    near(last_combat_hud,443);
    for(unsigned i=0;i<5;++i)MEM8(MEM32(elements[i]+0x140)+0x70)=0;
    void_android_display_size=NULL;alternate_top=bad_cast=cycle_screens=flip_on_query=0;
    /* CINEMATIC_PROBE */
    {
    /* The hidden icon's stale rectangle stole both the split pickup (x451) and
       the neighbouring empty-cell drop (x569). Native DnD checks this cached position. */
    const uint32_t icon=0x69000,placement=0x69400;
    MEM32(icon)=0x00E2FDB0u;MEM32(0x00E2FDB8u)=0x70000;
    MEM32(icon+0x140)=placement;
    memcpy(GPTR(0x7B000),"icon",4);MEM32(placement+0x58)=0x7B000;MEM32(placement+0x5C)=0x7B004;
    MEMF(placement+0x88)=2;MEMF(placement+0xA4)=55;MEMF(placement+0xA8)=55;
    MEM32(0x22000)=0x00E42A1Cu;pump();
    const float upper[4]={541,200,596,300},lower[4]={660,310,715,365};
    MEMF(icon+0x64)=435;MEMF(icon+0x68)=200;
    layout_through_override(icon,upper);
    assert(MEMF(icon+0x64)==543&&MEMF(icon+0x68)==200&&MEM8(icon+0xEC)&&!MEM8(placement+0x70));
    MEMF(icon+0x64)=554;MEMF(icon+0x68)=286;
    layout_through_override(icon,lower);
    assert(MEMF(icon+0x64)==662&&MEMF(icon+0x68)==310&&MEMF(placement+0xA4)==55);
    MEM32(0x22000)=0x00E230E4u;pump();
    layout_through_override(icon,upper);
    assert(MEMF(icon+0x64)==662&&MEMF(icon+0x68)==310&&MEM8(icon+0xEC));
    }
    /* The pause screen fits at 200%, but the covered map needs a larger canvas.
       The map draws with its original canvas and widget positions while the
       pause screen uses the current canvas for rendering and hit-testing. */
    alternate_top=0;
    MEM32(root+0x10)=MEM32(0x25000-0xF8+0x10)=0xA900;
    MEM32(0xA908)=0x200;
    uint32_t map_window=root+0x210,pause_window=0x25000-0xF8+0x210;
    MEM32(map_window)=MEM32(pause_window)=0xAA00;MEM32(0xAA38)=0x48E850;
    for(int i=0;i<5;++i)MEM8(0x63000+0x200*i+0x70)=i==2;
    MEMF(0x63400+0xA8)=600;
    MEM32(0x22000)=0x00E230E4u;MEM32(0x23000)=0xABCDE0;
    void_touch_set_scale(2);pump();
    float map_width=MEMF(0xF74BE0),map_height=MEMF(0xF74BE4);
    assert(root_draw_entry&&map_height>=600&&map_height<768);
    float row_y=MEMF(elements[2]+0x68);
    alternate_top=1;pump();near(MEMF(0xF74BE4),384);
    near(MEMF(elements[2]+0x68),row_y);
    g_ecx=map_window;g_esp=0x7F000;root_draw_entry();
    near(draw_height,map_height);near(draw_width,map_width);near(MEMF(0xF74BE4),384);
    assert(g_esp==0x7F008);
    g_ecx=pause_window;root_draw_entry();near(draw_height,384);near(MEMF(0xF74BE4),384);
    alternate_top=0;pump();near(MEMF(0xF74BE4),map_height);near(MEMF(elements[2]+0x68),row_y);
    /* A modal owned by the map root draws and takes input in its larger canvas. */
    uint32_t modal=elements[4], modal_spec=0x63800, modal_interface=modal+0x210;
    MEM32(modal+0x10)=0xA900;MEM32(modal_interface)=0xAA00;
    MEM32(root+0x1F4)=modal;
    MEM8(modal_spec+0x70)=1;MEMF(modal_spec+0xA4)=900;MEMF(modal_spec+0xA8)=700;
    MEM32(modal_spec+0x94)=MEM32(modal_spec+0x9C)=1;
    MEMF(modal_spec+0x88)=MEMF(modal_spec+0x8C)=0;
    assert(scale_modal_widget(0x24000)==modal&&scale_placement(modal)==modal_spec);
    assert(scale_hook_draw(modal)==modal_interface);
    unsigned checks_before_modal=native_combat_checks;
    pump();float modal_height=MEMF(0xF74BE4);
    assert(native_combat_checks>checks_before_modal); /* Same-root modal must retain/revalidate the background lens. */
    if(modal_height<700||modal_height>=768)fprintf(stderr,"modal canvas %.4f, backdrop %.4f\n",modal_height,map_height);
    assert(modal_height>=700&&modal_height<768);
    near(MEMF(elements[2]+0x68),row_y);
    g_ecx=map_window;g_esp=0x7F000;root_draw_entry();near(draw_height,map_height);
    g_ecx=modal_interface;root_draw_entry();near(draw_height,modal_height);near(MEMF(0xF74BE4),modal_height);
    int modal_layouts=pump_layouts,modal_aborts=aborts;
    pump();assert(pump_layouts==modal_layouts&&aborts==modal_aborts);
    float modal_x=MEMF(modal+0x64),modal_y=MEMF(modal+0x68);
    MEM32(root+0x1F4)=0;MEM8(modal_spec+0x70)=0;
    pump();near(MEMF(0xF74BE4),map_height);near(MEMF(elements[2]+0x68),row_y);
    MEM32(root+0x1F4)=modal;MEM8(modal_spec+0x70)=1;
    MEMF(modal+0x64)=modal_x;MEMF(modal+0x68)=modal_y;
    pump();near(MEMF(0xF74BE4),modal_height);
    /* Reopening the same object must register its draw while the parent canvas is active. */
    MEMF(0xF74BE0)=map_width;MEMF(0xF74BE4)=map_height;
    g_ecx=modal_interface;g_esp=0x7F000;root_draw_entry();
    near(draw_height,modal_height);near(MEMF(0xF74BE4),map_height);
    /* Tooltip drawn from the backdrop and the foreground uses one canvas. */
    MEM32(0x24008)=0x6C000;MEM32(0x6C000)=0xAA00;
    g_ecx=map_window;root_draw_entry();
    g_ecx=0x6C000;root_draw_entry();
    near(draw_height,modal_height);near(MEMF(0xF74BE4),map_height);
    MEM32(0x24008)=0;
    g_ecx=0x6C000;root_draw_entry();near(draw_height,map_height);
    /* MissionObjectives: a full-screen margin container owns a fixed 887x684 page.
       Fitting just the container skips both axes and clips the journal at UI200. */
    const uint32_t page=0x6B000,page_spec=0x6B400;
    MEM32(page)=0x71000;MEM32(page+0x140)=page_spec;MEM32(page+0x28)=modal;
    MEM8(page_spec+0x70)=1;MEMF(page_spec+0xA4)=887;MEMF(page_spec+0xA8)=684;
    MEM32(page_spec+0x94)=MEM32(page_spec+0x9C)=1;
    MEM32(modal+0xA4)=0x6B800;MEM32(modal+0xA8)=0x6B804;MEM32(0x6B800)=page;
    MEM32(modal_spec+0x94)=MEM32(modal_spec+0x9C)=3;
    MEM32(modal_spec+0x58)=MEM32(modal_spec+0x5C)=0;
    MEMF(modal_spec+0xA4)=MEMF(0x72000+0xA4);MEMF(modal_spec+0xA8)=768;
    MEMF(modal+0x64)=MEMF(modal+0x68)=0;
    /* Its own modal loop may keep the screen's normal viewport setter busy. */
    MEM32(0x52000)=0x52100;MEM32(0x52100)=0x52000;
    pump();assert(MEMF(0xF74BE4)>=684&&MEMF(0xF74BE4)<=768);
    assert(MEMF(page+0x68)>=0&&MEMF(page+0x68)+684<=MEMF(0xF74BE4)+1);
    int journal_layouts=pump_layouts,journal_aborts=aborts;
    for(unsigned i=0;i<120;++i)pump();
    assert(pump_layouts==journal_layouts&&aborts==journal_aborts);
    MEM32(root+0x1F4)=0;MEM8(modal_spec+0x70)=0;MEM32(0x52000)=0x52000;
    pump();near(MEMF(0xF74BE4),map_height);
    puts("PASS native UI scale: record-only setter, readiness, coherent inverse/ray, native relayout, abort-before-change, idempotence, resize recovery, top anchoring and fit, battle lens before labels at UI125/200");
    return 0;
}
'''
HARNESS = HARNESS.replace('    /* CINEMATIC_PROBE */', CINEMATIC_PROBE)

LAYER_CALLBACK_STUBS = r'''
static scale_layer *scale_layer_current(uint32_t screen){(void)screen;return NULL;}
static int scale_relayout_layer(const scale_layer *layer){(void)layer;return 0;}
static int scale_fit_modal(scale_layer *layer,int requested,float w,float h){
    (void)layer;(void)requested;(void)w;(void)h;return 0;
}
'''
# These isolated pump fixtures never install a native combat tree. Full HARNESS
# runs the actual measurement and scale_anchor; reject an unexpected tree here.
NATIVE_COMBAT_STUB = r'''
static void scale_measure_native_combat(uint32_t screen,uint32_t root,float width,float height){
    (void)screen;(void)root;(void)width;(void)height;assert(0);
}
'''
LAYER_STUBS = r'''
typedef struct {float width,height;uint32_t root,screen;unsigned drawn,draw_order,prepared_epoch,text_epoch;uint32_t fitted_modal;int ready,cap,requested,percent;struct{uint32_t window;} modal;} scale_layer;
static scale_layer layers[1];
static unsigned drawing_layer;
static unsigned resource_check_pump;
static unsigned layer_frame,layer_draw_order,canvas_epoch=1;
static void scale_observe_canvas(uint32_t s,uint32_t r,uint32_t m,int p){(void)s;(void)r;(void)m;(void)p;}
static uint32_t scale_modal_widget(uint32_t r){(void)r;return 0;}
static int scale_layer_fitted(scale_layer *l,int p){(void)l;(void)p;return 1;}
typedef struct { uint32_t type; int requested, percent; float base_w, base_h; } fit_memory_entry;
static fit_memory_entry fit_memory[16];
static void fit_memory_io(int save){(void)save;}
static int scale_layer_live(const scale_layer *layer){(void)layer;return 0;}
static void void_touch_adventure_frame(uint32_t s,float h,float t,float b){(void)s;(void)h;(void)t;(void)b;}

typedef struct {unsigned value;} void_regs;
static void void_regs_save(void_regs *r){(void)r;}
static void void_regs_load(const void_regs *r){(void)r;}
static void scale_resource_text(uint32_t window,unsigned depth,unsigned *remaining,int inside){
 (void)window;(void)depth;(void)remaining;(void)inside;
}
''' + LAYER_CALLBACK_STUBS + NATIVE_COMBAT_STUB + '\n#define LOADING_TEXT_W 1010.0\n#define LOADING_TEXT_H 313.0\n#define LOADING_ART_MIN 240.0\n' + function((ROOT / 'android/host/touch_scale.c').read_text(encoding='utf-8'), 'static int loading_percent(')

LEGACY_CINEMATIC_HARNESS = r'''
#define HOMM5_LEGACY_UI 1
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stddef.h>
#include <string.h>
static uint8_t memory[0x1200000];
#define MEM32(a) (*(uint32_t *)(memory+(uint32_t)(a)))
#define MEMF(a) (*(float *)(memory+(uint32_t)(a)))
static void fixture_log(const char *format,...){(void)format;}
#define VLOG(...) fixture_log(__VA_ARGS__)
typedef int pthread_mutex_t;
static int locked;
static void pthread_mutex_lock(pthread_mutex_t *p){(void)p;assert(!locked);locked=1;}
static void pthread_mutex_unlock(pthread_mutex_t *p){(void)p;assert(locked);locked=0;}
typedef void (*void_fn)(void);
typedef struct {int kind;float scale;} void_touch_event;
enum {TOUCH_ABORT=10};
static pthread_mutex_t scale_lock;
static int scale_percent=100;
static struct {int width,height,edge[4];} safe_pending,safe_current;
static uint32_t safe_root;
static int safe_applied,safe_mode=1,safe_mode_pending=1;
static float safe_active[4];
static uint32_t viewport_scratch;
static struct {uint32_t root;} viewport;
static struct {uint32_t screen;int requested,percent;} fit;
static struct {uint32_t screen,root;float width,height;} loading_layout;
static void_fn original_list_layout;
static int backbuffer_w=1920,backbuffer_h=1080,relayouts,aborts,gesture_active;
static unsigned native_combat_frames;
static float old_w,old_h;
static int (*void_android_display_size)(int *,int *);
static uint32_t void_module_exe_base(void){return 0x400000;}
static int void_vm_readable(uint32_t a,uint32_t n){return a>0&&(uint64_t)a+n<=sizeof memory;}
static int void_vm_writable(uint32_t a,uint32_t n){return void_vm_readable(a,n);}
static uint32_t scale_read32(uint32_t a){return void_vm_readable(a,4)?MEM32(a):0;}
static int scale_safe_screen(uint32_t s){return scale_read32(s)==0x00E3584Cu;}
static uint32_t scale_current_screen(void){return 0x22000;}
static void dummy(void){}
static void sub_00A50560(void){}
static void scale_layout_override(void){}
static void scale_list_layout(void){}
static void_fn void_dispatch_find(uint32_t a){return a==0x8885D0||a==0xA50560?NULL:dummy;}
static void void_dispatch_add(uint32_t a,void_fn f){(void)a;(void)f;assert(0);}
static void void_input_screen_size(int *w,int *h){*w=backbuffer_w;*h=backbuffer_h;}
static void void_touch_engine_event(const void_touch_event *e){
 assert(!locked&&e->kind==TOUCH_ABORT&&e->scale==1);
 assert(MEMF(0xF74BE0)==old_w&&MEMF(0xF74BE4)==old_h);gesture_active=0;++aborts;
}
static uint32_t void_call_guest(uint32_t va,int n,const uint32_t *a,int pops){
 assert(va==0x8385A0&&!n&&!a&&pops==1);return 0x20000;
}
/* The existing legacy-root probe verifies native relayout geometry separately. */
static void void_touch_legacy_relayout(void){++relayouts;}
static void scale_refresh_text(void){}
static void void_touch_combat_frame(uint32_t s,float w,float h,float hud,float t,float b){
 (void)w;(void)h;(void)hud;(void)t;(void)b;if(s)++native_combat_frames;
}
static uint32_t void_galloc(uint32_t n){assert(n==16);return 0x80000;}
static int scale_viewport_ready(float w,float h){(void)w;(void)h;viewport.root=0x24000;return 1;}
static uint32_t scale_screen_root(uint32_t s){assert(s==0x22000);return 0x24000;}
static int scale_is_root(uint32_t r){(void)r;return 1;}
static int scale_fits(uint32_t r,int a,float w,float h,float bw,float bh,int requested){
 (void)r;(void)a;(void)w;(void)h;(void)bw;(void)bh;return requested;
}
/* ACTUAL_ROOT */
/* ACTUAL */
static void near(float a,float b){if(fabsf(a-b)>=.0002f)fprintf(stderr,"%.4f != %.4f\n",a,b);assert(fabsf(a-b)<.0002f);}
static void dimensions(float pw,float ph,float vw,float vh){MEMF(0xF74BF0)=pw;MEMF(0xF74BF4)=ph;MEMF(0xF74BE0)=vw;MEMF(0xF74BE4)=vh;}
static void pump(void){old_w=MEMF(0xF74BE0);old_h=MEMF(0xF74BE4);void_touch_scale_pump();}
int main(void){
 MEMF(0xF74BE8)=1024;MEMF(0xF74BEC)=768;MEM32(0xFE719C)=0x10000;
 /* CINEMATIC_PROBE */
 return 0;
}
'''.replace('/* ACTUAL_ROOT */', function((ROOT / 'android/host/touch_scale.c').read_text(encoding='utf-8'), 'static uint32_t scale_root(')).replace('/* ACTUAL */', LAYER_STUBS + '/* ACTUAL */').replace(' /* CINEMATIC_PROBE */', CINEMATIC_PROBE)



U4_PROBE = r'''
    {
    /* The retained map and the free-size foreground are also the town/hire
       topology: caps must be directed and survive pumps with no intervening draw. */
    scale_layer *map_layer=scale_layer_current(0x22000);
    scale_layer *top_layer=scale_layer_current(0x23000);
    assert(map_layer&&top_layer);
    alternate_top=1;pump();
    g_ecx=map_window;g_esp=0x7F000;root_draw_entry();
    g_ecx=pause_window;root_draw_entry();
    pump();assert(fit.percent==map_layer->percent&&top_layer->cap==map_layer->percent);
    int capped=fit.percent;
    for(unsigned i=0;i<20;++i){
        g_ecx=map_window;g_esp=0x7F000;root_draw_entry();
        g_ecx=pause_window;root_draw_entry();pump();
        assert(fit.percent==capped&&top_layer->ready&&!void_touch_scale_unfitted());
    }
    top_layer->ready=0;assert(!void_touch_scale_unfitted());pump();
    unsigned settled_epoch=canvas_epoch;int settled_layouts=relayouts;
    for(unsigned i=0;i<20;++i){pump();assert(fit.percent==capped);}
    assert(canvas_epoch==settled_epoch&&relayouts==settled_layouts);
    /* Return to the map: a foreground drawn later cannot cap the map. */
    alternate_top=0;pump();
    assert(map_layer->cap==200&&fit.percent==map_layer->percent);
    g_ecx=map_window;g_esp=0x7F000;root_draw_entry();
    /* Once the old composition is absent the next overlay draw drops its cap. */
    alternate_top=1;pump();
    g_ecx=pause_window;g_esp=0x7F000;root_draw_entry();pump();
    assert(top_layer->cap==200&&fit.percent==200);
    /* An unmeasurable tracked screen must present after exactly three holds,
       with no epoch churn while repeated pumps keep returning not-ready. */
    alternate_top=0;u4_fail_fit=1;pump();
    assert(!map_layer->ready);
    settled_epoch=canvas_epoch;
    for(unsigned i=0;i<40;++i){
        assert(void_touch_scale_unfitted()==(i<3));pump();
        assert(canvas_epoch==settled_epoch&&!map_layer->ready);
    }
    u4_fail_fit=0;pump();assert(map_layer->ready&&!void_touch_scale_unfitted());
    map_layer->ready=0; /* A retry on the same identity cannot rearm a hold. */
    assert(!void_touch_scale_unfitted());pump();
    /* A modal transition on the same screen gets its own bounded budget. */
    MEM32(root+0x1F4)=modal;MEM8(modal_spec+0x70)=1;
    MEM32(modal_spec+0x94)=MEM32(modal_spec+0x9C)=1;
    assert(void_touch_scale_unfitted());fit.screen=0x23000;pump();
    assert(map_layer->ready&&!void_touch_scale_unfitted());
    settled_epoch=canvas_epoch;settled_layouts=relayouts;
    for(unsigned i=0;i<40;++i){pump();assert(!void_touch_scale_unfitted());}
    assert(canvas_epoch==settled_epoch&&relayouts==settled_layouts);
    MEM32(root+0x1F4)=0;MEM8(modal_spec+0x70)=0;pump();
    /* The pump also converges when the current screen loses its root. */
    MEM32(0x220A0)=0;pump();settled_epoch=canvas_epoch;
    for(unsigned i=0;i<20;++i){pump();assert(canvas_epoch==settled_epoch);}
    MEM32(0x220A0)=0x24000;pump();
    /* Missing/untracked layers still commit the observed epoch identity. */
    unsigned seen_epoch=canvas_epoch;
    scale_observe_canvas(0x1234,0,0,200);assert(canvas_epoch==seen_epoch+1);
    for(unsigned i=0;i<40;++i)scale_observe_canvas(0x1234,0,0,200);
    assert(canvas_epoch==seen_epoch+1);
    scale_observe_canvas(0,0,0,200);seen_epoch=canvas_epoch;
    for(unsigned i=0;i<40;++i)scale_observe_canvas(0,0,0,200);
    assert(canvas_epoch==seen_epoch);
    /* A text cache outside resource-bar is repaired by the broad pass only. */
    unsigned budget=4096;int text_before=text_refreshes[0];
    MEMF(0x40068)=MEMF(0x4006C)=0;
    scale_resource_text(0x32000,0,&budget,0);assert(text_refreshes[0]==text_before);
    budget=4096;scale_resource_text(0x32000,0,&budget,6);
    assert(text_refreshes[0]==text_before+1);
    budget=4096;scale_resource_text(0x32000,0,&budget,0);
    assert(text_refreshes[0]==text_before+1);
    /* Broad text checks happen once per layer per epoch; the following draw
       uses the original resource-only path. Guest registers survive preparation. */
    ++canvas_epoch;
    int full_before=u4_full_walks,cheap_before=u4_cheap_walks;
    g_ecx=map_window;g_esp=0x7F000;root_draw_entry();
    assert(g_ecx==map_window&&g_esp==0x7F008);
    assert(u4_full_walks==full_before+1&&u4_cheap_walks==cheap_before);
    g_ecx=map_window;g_esp=0x7F000;root_draw_entry();
    assert(u4_full_walks==full_before+1&&u4_cheap_walks==cheap_before+1);
    /* A guest relayout can remove the root: skip text/draw and honor RET 4. */
    ++canvas_epoch;u4_kill_root=1;
    float foreground_w=MEMF(0xF74BE0),foreground_h=MEMF(0xF74BE4);
    draw_width=-1;g_ecx=map_window;g_esp=0x7F000;root_draw_entry();
    assert(draw_width==-1&&g_ecx==map_window&&g_esp==0x7F008);
    assert(!drawing_layer&&!preparing_layer);
    near(MEMF(0xF74BE0),foreground_w);near(MEMF(0xF74BE4),foreground_h);
    MEM32(0x220A0)=0x24000;u4_kill_root=0;pump();
    /* UI100 checks once per transition, including a cache built at startup's
       old physical/virtual ratio. No preparation/geometry pass is allowed. */
    void_touch_set_scale(1);pump();
    settled_layouts=relayouts;int settled_lifted=lifted_layouts;
    full_before=u4_full_walks;cheap_before=u4_cheap_walks;
    ++canvas_epoch;
    for(unsigned i=0;i<16;++i){
        assert(!void_touch_scale_unfitted());
        g_ecx=map_window;g_esp=0x7F000;root_draw_entry();pump();
    }
    assert(u4_full_walks==full_before+1&&u4_cheap_walks==cheap_before);
    assert(relayouts==settled_layouts&&lifted_layouts==settled_lifted);
    unsigned text_epoch=0;
    float width=MEMF(0xF74BE0),height=MEMF(0xF74BE4);
    MEMF(0x40068)=MEMF(0x4006C)=1; /* Stale startup ratio; render scale is smaller. */
    text_before=text_refreshes[0];full_before=u4_full_walks;
    scale_draw_in_canvas(dummy,width,height,0x32000,NULL,&text_epoch);
    assert(text_refreshes[0]==text_before+1&&text_epoch==canvas_epoch);
    for(unsigned i=0;i<32;++i)scale_draw_in_canvas(dummy,width,height,0x32000,NULL,&text_epoch);
    assert(text_refreshes[0]==text_before+1&&u4_full_walks==full_before+1);
    /* A real backbuffer resize at the same aspect rearms exactly one check,
       even when the virtual UI100 geometry does not change. */
    unsigned old_epoch=canvas_epoch;
    backbuffer_w/=2;backbuffer_h/=2;
    dimensions((float)backbuffer_w,(float)backbuffer_h,width,height);pump();
    assert(canvas_epoch!=old_epoch);
    scale_draw_in_canvas(dummy,width,height,0x32000,NULL,&text_epoch);
    assert(text_refreshes[0]==text_before+2&&u4_full_walks==full_before+2);
    /* A matching cache survives the next transition without a rebuild. */
    MEMF(0x40068)=MEMF(0xF74BF0)/width;MEMF(0x4006C)=MEMF(0xF74BF4)/height;
    ++canvas_epoch;
    scale_draw_in_canvas(dummy,width,height,0x32000,NULL,&text_epoch);
    assert(text_refreshes[0]==text_before+2&&u4_full_walks==full_before+3);
    near(MEMF(0xF74BE0),width);near(MEMF(0xF74BE4),height);
    assert(relayouts==settled_layouts&&lifted_layouts==settled_lifted);
    puts("PASS U4 bounded holds, epoch convergence, directed caps; UI100 repairs stale text once per transition without relayout");
    }
'''


class TouchScaleTest(unittest.TestCase):
    def test_u4_layer_transitions(self):
        source = (ROOT / "android/host/touch_scale.c").read_text(encoding="utf-8")
        for name in ("host.h", "audio_native.h", "input.h", "touch.h"):
            source = source.replace(f'#include "{name}"\n', '')
        source = '\n'.join(line for line in source.splitlines()
                           if not line.startswith("extern int void_android_"))
        # Count broad vs steady text walks and inject failure at the measurement seam.
        original = function(source, 'static int scale_fits(')
        source = source.replace(original, original.replace('{', '{\n    if (u4_fail_fit) return 0;', 1))
        walk = function(source, 'static void scale_resource_text(uint32_t window, unsigned depth, unsigned *remaining, int inside)\n{')
        source = source.replace(walk, walk.replace('{',
            '{\n    if (!depth) { if (inside & 4) ++u4_full_walks; else ++u4_cheap_walks; }', 1))
        harness = 'static int u4_fail_fit,u4_full_walks,u4_cheap_walks,u4_kill_root;\n' + HARNESS
        harness = harness.replace('        uint32_t root=self-0xF8;',
            '        if(u4_kill_root){MEM32(0x220A0)=0;return 0;}\n        uint32_t root=self-0xF8;')
        harness = harness.replace('    puts("PASS native UI scale:', U4_PROBE + '    puts("PASS native UI scale:')
        compile_probe("touch_scale_u4", harness, {"touch_scale_impl.h": source})

    def test_legacy_stack_bounds(self):
        import re
        import sys
        sys.path.insert(0, str(ROOT / "tools"))
        import port_patches
        from test_d3d_lifecycle import function
        source = (ROOT / "android/host/touch_scale.c").read_text(encoding="utf-8")
        for edition in ("vanilla", "hof"):
            path, _ = port_patches.adapt_host_source(ROOT / "android/host/touch_scale.c",
                ROOT / "build/tests" / ("stack-bounds-" + edition), edition)
            # Other fixture screens use ToE VAs; exercise the legacy traversal and battle-lens
            # measurement with the same geometry.
            inverse = {value: key for key, value in port_patches.load_contract(edition)["addresses"].items()}
            fixture = source
            for name in ("static void scale_anchor(", "static int scale_fits(", "static int scale_fit_modal("):
                actual = function(path.read_text(), name)
                actual = re.sub(r'(0x|sub_)([0-9A-Fa-f]{8})', lambda m: m[1] + inverse.get(m[2].upper(), m[2]), actual)
                fixture = fixture.replace(function(source, name), actual)
            for name in ("host.h", "audio_native.h", "input.h", "touch.h"):
                fixture = fixture.replace(f'#include "{name}"\n', '')
            fixture = '\n'.join(line for line in fixture.splitlines() if not line.startswith("extern int void_android_"))
            compile_probe("stack-bounds-" + edition, HARNESS, {"touch_scale_impl.h": fixture})

    def test_original_ui_scale_contract(self):
        source = (ROOT / "android/host/touch_scale.c").read_text(encoding="utf-8")
        for name in ("host.h", "audio_native.h", "input.h", "touch.h"):
            source = source.replace(f'#include "{name}"\n', '')
        source = '\n'.join(line for line in source.splitlines()
                           if not line.startswith("extern int void_android_"))
        compile_probe("touch_scale", HARNESS, {"touch_scale_impl.h": source})

    def test_cinematic_scale_rejects_disabled_screen_policy(self):
        source = (ROOT / "android/host/touch_scale.c").read_text(encoding="utf-8")
        for vtable in ('0x00E3261Cu', '0x00E3DD4Cu', '0x00E3D1ECu'):
            policy = 'scale_read32(screen) == ' + vtable
            self.assertEqual(source.count(policy), 1)
            source = source.replace(policy, 'scale_read32(screen) == 0x00E00001u', 1)
        for name in ("host.h", "audio_native.h", "input.h", "touch.h"):
            source = source.replace(f'#include "{name}"\n', '')
        source = '\n'.join(line for line in source.splitlines()
                           if not line.startswith("extern int void_android_"))
        with self.assertRaisesRegex(AssertionError, r'2732\.0000 != 1366\.0000'):
            compile_probe("touch_scale_cinematic_negative", HARNESS, {"touch_scale_impl.h": source})

    def test_loading_first_pump_rejects_missing_policy(self):
        source = (ROOT / "android/host/touch_scale.c").read_text(encoding="utf-8")
        policy = 'scale_read32(screen) == 0x00E34674u) requested = loading_percent(requested, base_w, base_h);'
        self.assertEqual(source.count(policy), 1)
        source = source.replace(policy, policy.replace('0x00E34674u', '0x00E00001u'), 1)
        for name in ("host.h", "audio_native.h", "input.h", "touch.h"):
            source = source.replace(f'#include "{name}"\n', '')
        source = '\n'.join(line for line in source.splitlines()
                           if not line.startswith("extern int void_android_"))
        with self.assertRaisesRegex(AssertionError, r'683\.0000 != 1011\.8518'):
            compile_probe("touch_scale_loading_negative", HARNESS, {"touch_scale_impl.h": source})

    def test_legacy_cinematic_scale_uses_original_screen_types(self):
        import re
        import sys
        sys.path.insert(0, str(ROOT / "tools"))
        import port_patches
        from test_d3d_lifecycle import function
        # Primary constructor writes and original RTTI, independent of the port's maps.
        expected_types = {
            "vanilla": ("00E1031C", "00E1C644", "00E1BA8C", "00E12E5C"),
            "hof": ("00DE618C", "00DF14B0", "00DF0ADC", "00DE831C"),
        }
        for edition, (cutscene, dialog, video, loading) in expected_types.items():
            with self.subTest(edition=edition):
                contract = port_patches.load_contract(edition)
                self.assertEqual(contract["addresses"]["00E3261C"], cutscene)
                self.assertEqual(contract["addresses"]["00E3DD4C"], dialog)
                self.assertEqual(contract["addresses"]["00E3D1EC"], video)
                self.assertEqual(contract["addresses"]["00E34674"], loading)
                path, _ = port_patches.adapt_host_source(ROOT / "android/host/touch_scale.c",
                    ROOT / "build/tests" / ("cinematic-scale-" + edition), edition)
                adapted = path.read_text(encoding="utf-8")
                actual = (function(adapted, "void void_touch_set_scale(") +
                          function(adapted, "static int scale_pump(") +
                          function(adapted, "void void_touch_scale_pump("))
                addresses = dict(contract["addresses"])
                addresses.update({"00E3261C": cutscene, "00E3DD4C": dialog,
                                  "00E3D1EC": video, "00E34674": loading})

                def mapped(match):
                    value = match[2].upper().zfill(8)
                    return match[1] + addresses.get(value, match[2])

                harness = re.sub(r'(0x|sub_)([0-9A-Fa-f]{6,8})(?![0-9A-Fa-f])',
                                 mapped, LEGACY_CINEMATIC_HARNESS)
                compile_probe("cinematic-scale-" + edition,
                              harness.replace('/* ACTUAL */', actual), {})

    def test_deployment_rejects_old_hud_width_cutoff(self):
        source = (ROOT / "android/host/touch_scale.c").read_text(encoding="utf-8")
        current = '(size[0] > pass->view_w * .45f || scale_named(placement, "PlacementBar"))'
        self.assertIn(current, source)
        source = source.replace(current, 'size[0] > pass->view_w * .45f', 1)
        for name in ("host.h", "audio_native.h", "input.h", "touch.h"):
            source = source.replace(f'#include "{name}"\n', '')
        source = '\n'.join(line for line in source.splitlines()
                           if not line.startswith("extern int void_android_"))
        with self.assertRaisesRegex(AssertionError, "614.4000 != 437.0000"):
            compile_probe("touch_scale_deployment_negative", HARNESS, {"touch_scale_impl.h": source})


if __name__ == "__main__":
    unittest.main()
