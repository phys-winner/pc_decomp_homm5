/* Recording guest. layout.h comes from this edition's effective UI resources. */
#include <assert.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "layout.h"

static unsigned char memory[0x1100000];
#define GPTR(a) (memory + (uint32_t)(a))
#define MEM8(a) (*(uint8_t*)GPTR(a))
#define MEM32(a) (*(uint32_t*)GPTR(a))
#define MEMF(a) (*(float*)GPTR(a))
enum { ROOT_WINDOW=0x1000, BODY=0x2000, NAME=0x3000, PANEL=0x4000, SKIP=0x5000, SUB=0x6000 };
static const uint32_t widgets[] = {BODY, NAME, PANEL, SKIP, SUB};
static int scale_percent, scene_logs, builds, units[7];
static float font[7], recorded_wrap[7], base_width;
static unsigned canvas_epoch;
static struct { uint32_t screen, root, modal; int requested, cinematic_logged; } canvas_seen;
static char last_log[256];
static void void_log(const char *format, ...) {
    va_list args;
    va_start(args, format); vsnprintf(last_log, sizeof last_log, format, args); va_end(args);
    ++scene_logs;
}
#define VLOG(...) ((void)0)
static int void_vm_readable(uint32_t a, uint32_t n) {return a >= 0x100 && (uint64_t)a+n <= sizeof memory;}
static int void_vm_writable(uint32_t a, uint32_t n) {return void_vm_readable(a,n);}
static uint32_t scale_read32(uint32_t a) {return void_vm_readable(a,4) ? MEM32(a) : 0;}
static uint32_t scale_placement(uint32_t w) {return scale_read32(w+0x20);}
static int scale_pending_removal(uint32_t w,uint32_t c) {(void)w; (void)c; return 0;}
static int void_dispatch_find(uint32_t a) {return a==STATIC_REFRESH || a==CML_REFRESH || a==MEASURE || a==WRAP;}
static uint32_t payload(uint32_t w) {return 0x30000 + w;}

static void record_font(uint32_t w) {
    ++builds;
    font[w>>12] = 768 / MEMF(VIRTUAL_Y);
    assert(fabsf(base_width/MEMF(VIRTUAL_X) - font[w>>12]) < .001f);
}
static uint32_t void_call_guest_this(uint32_t method, uint32_t self, int n, const uint32_t *args) {
    if (method==CML_REFRESH) {
        assert((self==BODY || self==NAME) && !n && !args);
        assert(!MEM8(MEM32(self+0x100)+0xF8));
        record_font(self);
        recorded_wrap[self>>12] = roundf(MEMF(scale_placement(self)+0xA4)*MEMF(PHYSICAL_X)/MEMF(VIRTUAL_X));
    } else if (method==STATIC_REFRESH) {
        assert(self==SUB && !n && !args);
        record_font(self);
    } else if (method==WRAP) {
        assert(self==payload(SUB) && n==1);
        recorded_wrap[SUB>>12]=(float)args[0];
    } else {
        assert(method==MEASURE && !n && !args && MEMF(VIRTUAL_Y)==768);
        unsigned id=(self-0x30000)>>12;
        /* Physical metrics returned by the stub CML after line breaking. */
        int advance=(int)fmaxf(1, roundf(11*font[id]*MEMF(PHYSICAL_X)/base_width));
        int line=(int)fmaxf(1, roundf(20*font[id]*MEMF(PHYSICAL_Y)/768));
        int columns=(int)fmaxf(1, floorf(recorded_wrap[id]/advance));
        MEM32(self+0x40)=(uint32_t)((units[id]<columns ? units[id] : columns)*advance);
        MEM32(self+0x44)=(uint32_t)(((units[id]+columns-1)/columns)*line);
        return self+0x40;
    }
    return 0;
}
#include "cinematic_impl.h"

static void node(uint32_t w, const char *name) {
    uint32_t p=0x10000+w, text=p+0x200;
    MEM32(w+0x20)=p; MEM8(p+0x70)=1;
    strcpy((char*)GPTR(text),name);
    MEM32(p+0x58)=text; MEM32(p+0x5C)=text+(uint32_t)strlen(name);
}
static void layout(void) {
    node(ROOT_WINDOW,"");
    MEM32(ROOT_WINDOW+0xA4)=0x40000;
    for (unsigned i=0;i<5;++i) {
        uint32_t w=widgets[i], p=0x10000+w;
        node(w, labels[i]);
        for (int axis=0;axis<2;++axis) {
            const float *row=rows[i];
            uint32_t mode=(uint32_t)row[axis];
            float span=axis ? 768 : base_width;
            float size=scale_size(mode,span,row[4+axis],row[6+axis],row[8+axis]);
            /* Stock SetText measures a tiny one-line height before the private draw pass. */
            if (axis && auto_height[i]) size=12;
            MEMF(p+0xA4+4*axis)=size;
            MEMF(w+0x64+4*axis)=scale_native_position(mode,0,span,row[2+axis],row[6+axis],size);
        }
        MEM32(0x40000+4*i)=w;
        MEM32(w)=0x20000+w;
        MEM32(0x20004+w)=w==SUB ? STATIC_REFRESH : CML_REFRESH;
        MEM32(w+0x100)=0x50000+w;
        MEM32(w+0x10C)=0x70000; MEM32(w+0x110)=0x70004;
        MEM32(w+(w==SUB ? 0x104 : 0x118))=payload(w);
        MEM32(payload(w))=0x71000; MEM32(0x71034)=MEASURE; MEM32(0x71038)=WRAP;
    }
}
static void draw(void) {
    unsigned remaining=4096;
    scale_cinematic_text(ROOT_WINDOW,0,&remaining);
    assert(MEMF(VIRTUAL_X)==base_width && MEMF(VIRTUAL_Y)==768);
}
static void inside(const float inner[4], const float outer[4]) {
    assert(inner[2]>inner[0] && inner[3]>inner[1]);
    assert(inner[0]>=outer[0] && inner[1]>=outer[1] && inner[2]<=outer[2] && inner[3]<=outer[3]);
}
static void check_text(uint32_t w, const float box[4]) {
    float extent[2], live[4];
    assert(scale_rect(w,live) && !memcmp(box,live,sizeof live));
    assert(scale_text_extent(w,extent));
    assert(extent[0]<=box[2]-box[0] && extent[1]<=box[3]-box[1]);
    float expected=(box[2]-box[0])*MEMF(PHYSICAL_X)/base_width;
    assert(fabsf(recorded_wrap[w>>12]-expected)<1);
}
static void scene(unsigned aspect, int requested) {
    const float widths[]={1536,1229,1024}, px[]={1080,1280,1024}, py[]={540,800,768};
    base_width=MEMF(VIRTUAL_X)=widths[aspect]; MEMF(VIRTUAL_Y)=768;
    MEMF(PHYSICAL_X)=px[aspect]; MEMF(PHYSICAL_Y)=py[aspect]; scale_percent=requested;
    float screen[]={0,0,base_width,768}, body[4], name[4], panel[4], skip[4], sub[4];
    layout(); assert(scale_rect(BODY,body) && scale_rect(NAME,name) && scale_rect(PANEL,panel));
    assert(scale_rect(SKIP,skip) && scale_rect(SUB,sub)); inside(panel,screen); inside(sub,screen);
    float paper_top=ceilf(panel[1]+(panel[3]-panel[1])*OPAQUE_START/TEXTURE_ROWS);
    inside(name,panel); inside(body,panel);
    assert(name[1]>=paper_top && name[3]<=body[1] && body[2]<skip[0]);
    MEM32(ROOT_WINDOW+0xA8)=0x40010;
    scale_observe_canvas(1,ROOT_WINDOW+0xF8,0,100);
    int before=scene_logs;
    units[BODY>>12]=80; units[NAME>>12]=7;
    /* A silent leading shot must still report the scene exactly once. */
    MEM32(BODY+0x110)=MEM32(BODY+0x10C); MEM32(NAME+0x110)=MEM32(NAME+0x10C);
    int empty_builds=builds;
    draw(); assert(scene_logs==before+1 && builds==empty_builds);
    float target=fmaxf(150,(float)requested)/100;
    char expected[256];
    snprintf(expected,sizeof expected,"[cine] text scale=%.2f body=51,626,%.0f,126 name=51,574,%.0f,48 panel=0,416,%.0f,352",
             target,base_width-239,base_width-239,base_width);
    assert(!strcmp(last_log,expected));
    MEM32(BODY+0x110)+=4; MEM32(NAME+0x110)+=4;
    MEM8(MEM32(BODY+0x100)+0xF8)=1;
    draw(); assert(MEM8(MEM32(BODY+0x100)+0xF8)==1);
    assert(fabsf(font[BODY>>12]-target)<.001f && fabsf(font[NAME>>12]-target)<.001f);
    check_text(BODY,body); check_text(NAME,name);
    /* Long replacement in exactly the same buffer, then a short line again. */
    units[BODY>>12]=512; units[NAME>>12]=110; draw();
    check_text(BODY,body); check_text(NAME,name);
    if (aspect==2) assert(font[BODY>>12]<target && font[NAME>>12]<target);
    scale_observe_canvas(1,ROOT_WINDOW+0xF8,0x91000,100);
    units[BODY>>12]=15; units[NAME>>12]=5; draw(); assert(scene_logs==before+1);
    assert(fabsf(font[BODY>>12]-target)<.001f && fabsf(font[NAME>>12]-target)<.001f);
    assert(MEMF(BODY+0x11C)==px[aspect]/base_width && MEMF(BODY+0x120)==py[aspect]/768);
    /* Reuse the root address after an ordinary screen. Static subtitles own a separate band. */
    scale_observe_canvas(2,0,0,100); scale_observe_canvas(3,ROOT_WINDOW+0xF8,0,100);
    MEM32(ROOT_WINDOW+0xA4)=0x40010; MEM32(ROOT_WINDOW+0xA8)=0x40014;
    units[SUB>>12]=60; draw(); assert(scene_logs==before+2 && strstr(last_log," subtitles="));
    assert(fabsf(font[SUB>>12]-target)<.001f); check_text(SUB,sub);
    units[SUB>>12]=512; draw(); check_text(SUB,sub); assert(scene_logs==before+2);
    MEM8(scale_placement(SUB)+0x70)=0;
    int count=builds; draw(); MEM32(0x40010)=ROOT_WINDOW; draw(); assert(builds==count);
    MEM32(0x90000)=VIDEO; MEM32(ROOT_WINDOW+0xA8)=MEM32(ROOT_WINDOW+0xA4);
    scale_observe_canvas(0x90000,ROOT_WINDOW+0xF8,0,100);
    draw(); draw(); assert(scene_logs==before+3 && strstr(last_log,"[cine] video canvas="));
}
int main(void) {
    scene(0,50);
    for (unsigned aspect=0;aspect<3;++aspect)
        for (int percent=100;percent<=200;percent+=50) scene(aspect,percent);
    puts("PASS 3 aspects x UI100/150/200, opaque panel, anchored rows, measured wrap/fit, scene logs and root reuse");
    return 0;
}
