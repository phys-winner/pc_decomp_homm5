"""Cutout conversion/hero-only anchoring, plus the production root-layout integration."""
import re
import sys
import unittest

from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe
from test_touch_scale import HARNESS, LEGACY_CINEMATIC_HARNESS, portable_scale

sys.path.insert(0, str(ROOT / "tools"))
import port_patches

PROBE = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static unsigned char memory[0x1100000];
#define GPTR(a) (memory+(uint32_t)(a))
#define MEM32(a) (*(uint32_t *)GPTR(a))
#define MEMF(a) (*(float *)GPTR(a))
#define MEM8(a) (*GPTR(a))
typedef int pthread_mutex_t;
static pthread_mutex_t scale_lock;
static int locked;
static void pthread_mutex_lock(int *p){(void)p;assert(!locked++);}
static void pthread_mutex_unlock(int *p){(void)p;assert(!--locked);}
static struct {int width,height,edge[4];} safe_pending,safe_current;
static float safe_active[4];
static uint32_t safe_root;
static int safe_mode=1;
static struct {uint32_t screen;} viewport;
static int buffer_w=2400,buffer_h=1080;
static void void_input_screen_size(int *w,int *h){*w=buffer_w;*h=buffer_h;}
static int void_vm_readable(uint32_t p,uint32_t n){return p>0&&(uint64_t)p+n<=sizeof memory;}
/* ACTUAL */
static void near(float a,float b){if(fabsf(a-b)>.0002f)fprintf(stderr,"%.4f != %.4f\n",a,b);assert(fabsf(a-b)<.0002f);}
int main(void){
 viewport.screen=0x20000;MEM32(viewport.screen)=HERO;safe_root=0x10000;
 const float views[][2]={{1707,768},{1365.6f,614.4f},{853.5f,384},{3414,1536}};
 void_touch_safe_area(2400,1080,96,16,48,20);
 assert(!safe_current.width&&!safe_active[0]&&!locked);safe_current=safe_pending;
 for(unsigned v=0;v<4;++v){
  float w=views[v][0],h=views[v][1],edge[4];scale_cutout_insets(viewport.screen,w,h,edge);
  near(edge[0],ceilf(w*.04f));near(edge[1],ceilf(h*16/1080));
  near(edge[2],ceilf(w*.02f));near(edge[3],ceilf(h*20/1080));
  memcpy(safe_active,edge,sizeof edge);
  /* Root's actual position need not equal its supplied parent origin (+7,+9). */
  float parent[4]={edge[0]+7,edge[1]+9,fmaxf(w,1024)-edge[2]+7,fmaxf(h,768)-edge[3]+9};
  float position[2],size[2],shift[2];
  MEMF(0x30A4)=80;MEMF(0x30A8)=64;
  for(unsigned mode=0;mode<4;++mode){
   MEM32(0x309C)=mode;MEM32(0x3094)=mode;
   scale_place_safe(0,safe_root,0x3000,parent,parent,w,h,position,size,shift);
   for(int axis=0;axis<2;++axis){
    float lo=position[axis]+shift[axis],view=axis?h:w;
    /* Every edition: on an unreduced axis the inset root's native layout moves
       the whole interface; no single window is clamped out of its group. */
    if(axis?h>=767.5f:w>=1023.5f){near(shift[axis],0);continue;}
    assert(lo>=edge[axis]-.0002f);
    if(size[axis]<=view-edge[axis]-edge[axis+2])assert(lo+size[axis]<=view-edge[axis+2]+.0002f);
   }
  }
  /* The same placement on an unrelated modal root is not translated/inset. */
  float plain[4]={0,0,w,h};MEM32(0x309C)=MEM32(0x3094)=0;
  scale_place_safe(0,safe_root+0x1000,0x3000,plain,plain,w,h,position,size,shift);
  near(position[0]+shift[0],0);near(position[1]+shift[1],0);
 }
 /* Live HoF UI100 regression: HeroPage_Self is a structural 396x768 page
    with resource position (60,125), centered vertically. Its trailing empty
    area intentionally extends below the canvas. A cutout must not turn that
    native Y offset into zero, including on an axis with no cutout at all.
    The +7,+9 origin also exercises the original setter's actual rectangle. */
 const int sides[][4]={{93,0,0,0},{0,0,93,0},{0,16,0,0},{0,0,0,20},{96,16,48,20}};
 MEMF(0x30A4)=396;MEMF(0x30A8)=768;MEMF(0x3088)=60;MEMF(0x308C)=125;
 MEM32(0x309C)=0;MEM32(0x3094)=1;
 for(unsigned side=0;side<5;++side)for(unsigned v=0;v<4;++v){
  void_touch_safe_area(2400,1080,sides[side][0],sides[side][1],sides[side][2],sides[side][3]);
  safe_current=safe_pending;
  float w=views[v][0],h=views[v][1],edge[4];scale_cutout_insets(viewport.screen,w,h,edge);
  memcpy(safe_active,edge,sizeof edge);
  float parent[4]={edge[0]+7,edge[1]+9,fmaxf(w,1024)-edge[2]+7,fmaxf(h,768)-edge[3]+9};
  float position[2],size[2],shift[2];
  scale_place_safe(0,safe_root,0x3000,parent,parent,w,h,position,size,shift);
  float native_y=scale_native_position(1,parent[1],parent[3]-parent[1],125,0,768);
  if(h>=767.5f)near(position[1]+shift[1],native_y);
  else near(position[1]+shift[1],edge[1]); /* Keep genuinely reduced-canvas anchoring. */
  near(size[1],768);near(MEMF(0x308C),125);near(MEMF(0x30A8),768);
 }
 void_touch_safe_area(2400,1080,96,16,48,20);safe_current=safe_pending;
 /* Cutouts in letterbox bars do not remove any of the horizontal UI area. */
 buffer_w=1920;buffer_h=1080;scale_cutout_insets(viewport.screen,1366,768,safe_active);
 near(safe_active[0],0);near(safe_active[2],0);near(safe_active[1],12);near(safe_active[3],15);
 buffer_w=1440;scale_cutout_insets(viewport.screen,1024,768,safe_active);near(safe_active[0],0);near(safe_active[2],0);
 MEM32(viewport.screen)=0;scale_cutout_insets(viewport.screen,1707,768,safe_active);
 for(int i=0;i<4;++i)near(safe_active[i],0);
 assert(!scale_safe_owner(safe_root));
 {
  /* Every edition (1.6/2.1 through their contracts' vtable map): every description page (the
     hero screen's layout: a page at x60, tabs at x2) keeps clear of the cutout; None (0) removes
     the margin, Always (2) gives it to every screen but the self-laid-out loading screen and the
     town build tree. The constants are ToE's; the legacy probes get them mapped. */
  static const uint32_t pages[]={0xE3584C,0xE2BF74,0xE3673C,0xE403BC,0xE2B4F4,0xE2C59C,0xE4094C,0xE2B814,0xE2E24C};
  static const uint32_t others[]={0xE230E4,0xE1DA84,0xE2A64C,0xE31994,0xE3DA1C,0xE3261C,0xE3D5A4,0xE29F04};
  /* Never: the loading screen (its own root layout) and the town build tree (root-owned arrows
     follow its holder only on a zero-origin root). */
  static const uint32_t never[]={0xE34674,0xE2D9D4};
  buffer_w=2400;buffer_h=1080;void_touch_safe_area(2400,1080,96,0,0,0);safe_current=safe_pending;
  const float left=ceilf(1707*.04f);
  assert(pages[0]==HERO);
  for(int mode=0;mode<3;++mode){
   safe_mode=mode;
   for(unsigned i=0;i<sizeof pages/sizeof *pages;++i){
    MEM32(viewport.screen)=pages[i];scale_cutout_insets(viewport.screen,1707,768,safe_active);
    near(safe_active[0],mode?left:0);
    assert(scale_safe_owner(safe_root)==(safe_active[0]>0));
   }
   for(unsigned i=0;i<sizeof others/sizeof *others;++i){
    MEM32(viewport.screen)=others[i];scale_cutout_insets(viewport.screen,1707,768,safe_active);
    near(safe_active[0],mode==2?left:0);
   }
   for(unsigned i=0;i<sizeof never/sizeof *never;++i){
    MEM32(viewport.screen)=never[i];scale_cutout_insets(viewport.screen,1707,768,safe_active);near(safe_active[0],0);
   }
  }
  safe_mode=1;MEM32(viewport.screen)=0;
  void_touch_safe_area(2400,1080,96,16,48,20);safe_current=safe_pending;
  puts("PASS actual edition cutout screens: description pages in modes 1/2, ordinary screens only in mode 2, none in mode 0, loading and town build never");
 }
 /* Invalid JNI bounds leave the last good publication intact. */
 for(unsigned bad=0;bad<7;++bad){
  if(bad==0)void_touch_safe_area(0,1080,0,0,0,0);
  if(bad==1)void_touch_safe_area(2400,20000,0,0,0,0);
  if(bad==2)void_touch_safe_area(2400,1080,-1,0,0,0);
  if(bad==3)void_touch_safe_area(2400,1080,2400,0,0,0);
  if(bad==4)void_touch_safe_area(2400,1080,1200,0,1200,0);
  if(bad==5)void_touch_safe_area(2400,1080,0,540,0,540);
  if(bad==6)void_touch_safe_area(2400,1080,0,0,0,-1);
  assert(safe_pending.width==2400&&safe_pending.edge[0]==96&&safe_pending.edge[3]==20&&!locked);
 }
 puts("PASS actual edition hero cutout: record-only JNI publication, UI50/100/125/200, all anchors, both edges, native origin, unrelated roots/pointer reuse, letterbox bars and invalid bounds");
 return 0;
}
'''

ROOT_PROBE = r'''
    {
    backbuffer_w=2400;backbuffer_h=1080;dimensions(2400,1080,1707,768);
    MEM32(0x22000)=0xE3584C;viewport.root=0;void_touch_set_scale(1);
    uint32_t p0=MEM32(elements[0]+0x140),p1=MEM32(elements[1]+0x140);
    for(unsigned i=0;i<5;++i){
        uint32_t p=MEM32(elements[i]+0x140);MEM8(p+0x70)=(uint8_t)(i<2);
        MEMF(p+0xA4)=80;MEMF(p+0xA8)=64;
        MEMF(p+0x88)=MEMF(p+0x8C)=MEMF(p+0xB0)=MEMF(p+0xB4)=MEMF(p+0xBC)=MEMF(p+0xC0)=0;
    }
    MEM32(p0+0x9C)=MEM32(p0+0x94)=0;MEM32(p1+0x9C)=MEM32(p1+0x94)=2;
    void_touch_safe_area(2400,1080,96,16,48,20);pump();
    near(MEMF(0xF74BE0),1707);near(MEMF(0xF74BE4),768);
    near(viewport.rect[0],69);near(viewport.rect[1],12);near(viewport.rect[2],1707-35);near(viewport.rect[3],768-15);
    assert(safe_root==0x24000-0xF8&&fit.requested==100&&scale_percent==100);
    assert(MEMF(elements[0]+0x64)>=69&&MEMF(elements[0]+0x68)>=12);
    /* The far element follows the inset root's actual edge (the mock adds +7,+9). */
    {float r[4];assert(scale_rect(0x24000-0xF8,r));near(r[2],1707-35+7);near(r[3],768-15+9);
     near(MEMF(elements[1]+0x64)+80,r[2]);near(MEMF(elements[1]+0x68)+64,r[3]);}
    int calls=viewport_calls;
    for(int i=0;i<8;++i)pump();assert(viewport_calls==calls); /* No repeated native relayout. */
    void_touch_safe_area(2400,1080,0,0,96,0);pump();
    assert(viewport_calls==calls+1);near(viewport.rect[0],0);near(viewport.rect[2],1707-69);
    {float r[4];assert(scale_rect(0x24000-0xF8,r));near(r[2],1707-69+7);near(MEMF(elements[1]+0x64)+80,r[2]);}
    void_touch_safe_area(2400,1080,0,0,0,0);pump();assert(!safe_root);
    near(viewport.rect[0],0);near(viewport.rect[2],1707);
    calls=viewport_calls;for(int i=0;i<8;++i)pump();assert(viewport_calls==calls);
    /* A full-height hero page is not a screen-sized modal to be clamped to Y0.
       Exercise the frame pump and dispatch path independently, all four sides,
       native origin offsets, unchanged metadata, idle and complete removal. */
    uint32_t header=elements[2],hp=MEM32(header+0x140);
    MEM8(hp+0x70)=1;MEMF(hp+0xA4)=396;MEMF(hp+0xA8)=768;
    MEM32(hp+0x9C)=0;MEM32(hp+0x94)=1;MEMF(hp+0x88)=60;MEMF(hp+0x8C)=125;
    memcpy(GPTR(0x7C100),"HeroPage_Self",13);MEM32(hp+0x58)=0x7C100;MEM32(hp+0x5C)=0x7C10D;
    const int edges[][4]={{93,0,0,0},{0,0,93,0},{0,16,0,0},{0,0,0,20},{0,0,0,0}};
    for(unsigned edge=0;edge<5;++edge){
        void_touch_safe_area(2400,1080,edges[edge][0],edges[edge][1],edges[edge][2],edges[edge][3]);pump();
        float parent[4];assert(scale_rect(root,parent));
        float expected_y=native_axis(1,parent[1],parent[3]-parent[1],125,0,768);
        near(MEMF(header+0x68),expected_y);
        layout_through_override(header,parent);near(MEMF(header+0x68),expected_y);
        /* Merely having an active safe root must not activate UI100 anchoring
           for a retained window of a different root during native dispatch. */
        uint32_t other=0x65000,op=0x65400;
        MEM32(other)=0x71000;MEM32(other+0x140)=op;MEM32(other+0x28)=0x25000-0xF8;
        MEM8(op+0x70)=1;MEM32(op+0x94)=1;MEMF(op+0xA4)=396;MEMF(op+0xA8)=768;MEMF(op+0x8C)=125;
        MEMF(0x73000+0xA4)=1707;MEMF(0x73000+0xA8)=768;
        const float plain[4]={0,0,1707,768};layout_through_override(other,plain);
        near(MEMF(other+0x68),125);
        int layouts=lifted_layouts;
        for(int idle=0;idle<8;++idle){pump();near(MEMF(header+0x68),expected_y);}
        assert(lifted_layouts==layouts);near(MEMF(hp+0x8C),125);near(MEMF(hp+0xA8),768);
        near(MEMF(0xF74BE0),1707);near(MEMF(0xF74BE4),768);
    }
    /* A larger requested scale falls back to 100% on the hero screen (768-tall page):
       its root takes this canvas's inset too, and every window keeps its native
       offset from it: the interface moves as one, never only the overhanging tabs. */
    void_touch_safe_area(2400,1080,93,0,0,0);void_touch_set_scale(1.5f);
    for(int i=0;i<4;++i)pump();
    near(MEMF(0xF74BE0),1707);near(MEMF(0xF74BE4),768);
    assert(fit.requested==150&&fit.percent==100&&safe_root==0x24000-0xF8);
    near(safe_active[0],67);near(viewport.rect[0],67);
    {float r[4];assert(scale_rect(0x24000-0xF8,r));near(r[0],67+7);
     near(MEMF(header+0x64),r[0]+60);near(MEMF(elements[0]+0x64),r[0]);}
    void_touch_set_scale(1);pump();
    puts("PASS actual hero cutout at requested UI150 shown at 100%: inset root and uniform shift");
    {
    /* ToE: the other description pages take the same inset root at UI100 (the tavern's
       rumours tab sat under the Pixel's hole) and at a requested UI150 shown at 100%;
       None removes every margin through the original relayout, once; Always insets an
       ordinary screen too, and returning to description screens restores its parent. */
    void_touch_safe_area(2400,1080,96,16,48,20);
    const uint32_t pages[]={0xE2BF74,0xE3673C,0xE403BC,0xE2B4F4,0xE2C59C,0xE4094C,0xE2B814,0xE2E24C};
    for(unsigned i=0;i<sizeof pages/sizeof *pages;++i){
        MEM32(0x22000)=pages[i];void_touch_set_scale(i%2?1.5f:1);pump();pump();
        near(MEMF(0xF74BE0),1707);near(viewport.rect[0],69);near(viewport.rect[2],1707-35);
        assert(safe_root==0x24000-0xF8);
        float r[4];assert(scale_rect(0x24000-0xF8,r));near(r[0],69+7);near(MEMF(elements[0]+0x64),r[0]);
    }
    void_touch_set_scale(1);pump();
    int before=relayouts,abort_count=aborts;gesture_active=1;
    void_touch_set_cutout_margin(0);pump();
    assert(relayouts==before+1&&aborts>abort_count&&!gesture_active&&!safe_root);
    near(MEMF(0x24000-0xF8+0x64),0);
    for(int i=0;i<4;++i)pump();
    assert(relayouts==before+1&&!safe_root);
    MEM32(0x22000)=0xE3584C;pump();assert(!safe_root&&relayouts==before+1);near(MEMF(0x24000-0xF8+0x64),0);
    /* Always: the adventure map's root is inset too, without a relayout (nothing held an inset). */
    MEM32(0x22000)=0xE230E4;void_touch_set_cutout_margin(2);pump();
    assert(relayouts==before+1&&safe_root==0x24000-0xF8);near(viewport.rect[0],69);near(viewport.rect[2],1707-35);
    {float r[4];assert(scale_rect(0x24000-0xF8,r));near(r[0],69+7);near(MEMF(elements[1]+0x64)+80,r[2]);}
    /* A root keeping the 1024 frame (resource HorAlign) moves beside the cutout whole:
       centred it already is there, low/far ends shift by the cutout's side only. */
    const float frames[4][2]={{69,1093},{341.5f,1365.5f},{648,1672},{69,1672}};
    for(uint32_t align=0;align<4;++align){
        MEM32(0xD0FC)=align;viewport.root=0;pump();
        near(viewport.rect[0],frames[align][0]);near(viewport.rect[2],frames[align][1]);
        near(viewport.rect[1],12);near(viewport.rect[3],768-15);
    }
    /* The loading screen lays out its own root; the town build tree keeps its native root. */
    MEM32(0x22000)=0xE34674;pump();assert(!safe_root);
    MEM32(0x22000)=0xE2D9D4;pump();assert(!safe_root);
    MEM32(0x22000)=0xE230E4;pump();assert(safe_root==0x24000-0xF8);
    /* Out-of-range values are ignored. */
    void_touch_set_cutout_margin(3);void_touch_set_cutout_margin(-1);pump();assert(safe_root&&relayouts==before+1);
    /* Description screens again: the map returns to its native parent, through one relayout. */
    void_touch_set_cutout_margin(1);pump();
    assert(relayouts==before+2&&!safe_root);near(MEMF(0x24000-0xF8+0x64),0);
    for(int i=0;i<4;++i)pump();
    assert(relayouts==before+2);
    puts("PASS actual ToE description pages, UI100/150, cutout modes none/description/always, one relayout per change, loading excluded");
    }
    puts("PASS actual root cutout integration at UI100: full canvas, native parent/children and full-height hero offset, pump/dispatch paths, four sides, idempotence and removal");
    }
'''


class HeroSafeAreaTest(unittest.TestCase):
    def test_cutout_and_anchors_all_edition_schemas(self):
        signatures = ("static uint32_t scale_read32(", "static float scale_native_position(",
                      "static float scale_clamp(", "static int scale_centred_on_full(", "static float scale_anchor_shift(", "static int scale_named(",
                      "static float scale_size(", "static int scale_safe_screen(", "static void scale_cutout_insets(",
                      "static int scale_safe_owner(", "void void_touch_safe_area(", "static uint32_t scale_placement(", "static int scale_centred_rect(", "static int scale_holds(",
                      "static int scale_sheet_rows(", "static void scale_sheet_shift(", "static void scale_place(",
                      "static void scale_place_safe(")
        for edition, hero in {"toe": "00E3584C", "vanilla": "00E13F0C", "hof": "00DE93D4"}.items():
            with self.subTest(edition=edition):
                path = ROOT / "android/host/touch_scale.c"
                if edition != "toe":
                    self.assertEqual(port_patches.load_contract(edition)["addresses"]["00E3584C"], hero)
                    path, _ = port_patches.adapt_host_source(path, ROOT / "build/tests" / ("hero-safe-" + edition), edition)
                source = path.read_text(encoding="utf8")
                no_modal = "static uint32_t scale_modal_widget(uint32_t stack) { (void)stack; return 0; }\n"
                rows = re.search(r"static struct \{ uint32_t owner, begin, end, modal;.*?\} sheet_rows;", source, re.S)[0] + "\n"
                actual = no_modal + rows + "\n".join(function(source, name) for name in signatures)
                probe = PROBE
                if edition != "toe":
                    # The probe's screen types are ToE's: this edition's contract maps each to its own class.
                    addresses = port_patches.load_contract(edition)["addresses"]
                    probe = re.sub(r"0x([0-9A-Fa-f]{6,8})(?![0-9A-Fa-f])",
                                   lambda m: "0x" + addresses.get(m[1].upper().zfill(8), m[1]), probe)
                compile_probe("hero-safe-" + edition, probe.replace("/* ACTUAL */", actual), {}, ["/DHERO=0x" + hero])

    def root_fixture(self):
        source = (ROOT / "android/host/touch_scale.c").read_text(encoding="utf8")
        for name in ("host.h", "audio_native.h", "input.h", "touch.h"):
            source = source.replace('#include "' + name + '"\n', "")
        source = "\n".join(line for line in source.splitlines() if not line.startswith("extern int void_android_"))
        # This derived fixture admits the deliberately inset parent; the original
        # no-cutout suite still enforces its old >=1024x768 parent invariant.
        harness = HARNESS.replace('assert(rect[2]-rect[0]>=1024&&rect[3]-rect[1]>=768);',
                                  'assert(rect[2]-rect[0]>=400&&rect[3]-rect[1]>=300);')
        # ... and every resource alignment of the root (Always also reaches 1024-frame roots).
        mock = 'assert(MEM32(0xD0FC)==3&&MEM32(0xD100)==3);\n        float *rect'
        self.assertEqual(harness.count(mock), 1)
        harness = harness.replace(mock, mock.replace('MEM32(0xD0FC)==3', 'MEM32(0xD0FC)<=3'))
        marker = '    puts("PASS native UI scale:'
        self.assertEqual(harness.count(marker), 1)
        harness = harness.replace(marker, ROOT_PROBE + marker)
        return harness, portable_scale(source)

    def test_native_root_and_children_keep_full_width_canvas(self):
        harness, source = self.root_fixture()
        compile_probe("hero-safe-root", harness, {"touch_scale_impl.h": source})

    def test_native_root_regressions_fail_at_runtime(self):
        harness, source = self.root_fixture()
        mutants = {
            "unreduced_axis_fit": (
                "if (axis ? view_h >= 767.5f : view_w >= 1023.5f) shift[axis] = 0;\n        else",
                "/* Reintroduce ordinary fitting on a native-sized axis. */"),
            "clamp_unreduced_axis": (
                "else if ((safe_active[axis] || safe_active[axis + 2]) && size[axis] <= inner_view[axis])",
                "if ((safe_active[axis] || safe_active[axis + 2]) && size[axis] <= inner_view[axis])"),
            "fallback_keeps_stale_inset": (
                "safe && scale_viewport_ready(wanted_w, wanted_h) ? viewport.root :",
                "0 ? viewport.root :"),
            "unrelated_owner_fit": (
                " ||\n        (!reduced && !scale_safe_owner(owner))", ""),
            "fit_after_inset_removal": (
                "if (root && safe_root) (void)scale_fits(root - 0xF8, 1, wanted_w, wanted_h, base_w, base_h, requested);",
                "if (root) (void)scale_fits(root - 0xF8, 1, wanted_w, wanted_h, base_w, base_h, requested);"),
            "hero_only": ("        0x00E2BF74u, /* CTavernScreen", "        0x00E0BAD0u, /* CTavernScreen"),
            "shrink_low_end_frame": ("        if (hi - lo <= inner[axis + 2] - inner[axis]) {", "        if (lo > hi) {"),
            "stale_inset_after_mode": ("            const uint32_t unused = 0;\n"
                                       "            void_call_guest(0x0066A4D0u, 1, &unused, 1);\n#endif\n"
                                       "            safe_applied = 0;\n",
                                       "#endif\n            safe_applied = 0;\n"),
            "always_ignored": ("    if (safe_mode >= 2) return type != 0x00E34674u && type != 0x00E2D9D4u;", "    (void)0;"),
            "town_build_inset": ("type != 0x00E34674u && type != 0x00E2D9D4u;", "type != 0x00E34674u;"),
        }
        for label, (old, new) in mutants.items():
            with self.subTest(mutation=label):
                self.assertEqual(source.count(old), 1)
                # Compile errors must not satisfy the negative control.
                with self.assertRaisesRegex(AssertionError, "Assertion failed"):
                    compile_probe("hero-safe-root-" + label, harness,
                                  {"touch_scale_impl.h": source.replace(old, new)})

    def legacy_mode_fixture(self, edition, mutate=None):
        """The edition-adapted scale_pump with its legacy relayout, against the legacy pump stubs."""
        path, _ = port_patches.adapt_host_source(ROOT / "android/host/touch_scale.c",
                                                 ROOT / "build/tests" / ("cutout-modes-" + edition), edition)
        adapted = path.read_text(encoding="utf-8")
        if mutate:
            self.assertEqual(adapted.count(mutate[0]), 1)
            adapted = adapted.replace(*mutate)
        actual = "".join(function(adapted, name) for name in (
            "static int scale_safe_screen(", "void void_touch_set_scale(", "void void_touch_set_cutout_margin(",
            "void void_touch_safe_area(", "static int scale_pump(", "void void_touch_scale_pump("))
        harness = LEGACY_CINEMATIC_HARNESS[:LEGACY_CINEMATIC_HARNESS.index("int main(void){")]
        for stub, replacement in (
                ("static int scale_safe_screen(uint32_t s){return scale_read32(s)==0x00E3584Cu;}\n",
                 "static int scale_safe_screen(uint32_t screen);\n"),
                ("static int scale_viewport_ready(float w,float h){(void)w;(void)h;viewport.root=0x24000;return 1;}\n",
                 "static int ready_calls;\n"
                 "static int scale_viewport_ready(float w,float h){(void)w;(void)h;viewport.root=0x24000;++ready_calls;\n"
                 " int edges=safe_current.edge[0]||safe_current.edge[1]||safe_current.edge[2]||safe_current.edge[3];\n"
                 " safe_root=scale_safe_screen(0x22000)&&edges?0x24000-0xF8:0;if(safe_root)safe_applied=1;return 1;}\n")):
            self.assertEqual(harness.count(stub), 1)
            harness = harness.replace(stub, replacement)
        harness += LEGACY_MODES
        harness = harness.replace("/* ACTUAL */", actual)
        addresses = port_patches.load_contract(edition)["addresses"]
        return re.sub(r"(0x|sub_)([0-9A-Fa-f]{6,8})(?![0-9A-Fa-f])",
                      lambda m: m[1] + addresses.get(m[2].upper().zfill(8), m[2]), harness)

    def test_legacy_cutout_modes_use_the_legacy_relayout(self):
        for edition in ("vanilla", "hof"):
            with self.subTest(edition=edition):
                compile_probe("cutout-modes-" + edition, self.legacy_mode_fixture(edition), {})

    def test_legacy_cutout_mode_regressions_fail_at_runtime(self):
        mutants = {
            "no_relayout": ("            void_touch_legacy_relayout();\n            safe_applied = 0;\n        }",
                            "            safe_applied = 0;\n        }"),
            "hero_only": ("        0x00E0A09Cu, /* CTavernScreen", "        0x00E0BAD0u, /* CTavernScreen"),
        }
        for label, mutate in mutants.items():
            with self.subTest(mutation=label):
                with self.assertRaisesRegex(AssertionError, "Assertion failed"):
                    compile_probe("cutout-modes-vanilla-" + label, self.legacy_mode_fixture("vanilla", mutate), {})


# The pump with each margin mode in 1.6/2.1 (screen types are ToE's, mapped per edition).
LEGACY_MODES = r'''
int main(void){
 MEMF(0xF74BE8)=1024;MEMF(0xF74BEC)=768;MEM32(0xFE719C)=0x10000;
 backbuffer_w=2400;backbuffer_h=1080;dimensions(2400,1080,1707,768);
 /* The tavern: a description page, inset in the default mode. */
 MEM32(0x22000)=0xE2BF74;void_touch_safe_area(2400,1080,96,0,0,0);pump();
 assert(safe_root==0x24000-0xF8&&safe_applied&&ready_calls>0);
 /* None: the gesture is aborted and the legacy relayout restores every root, once. */
 int before=relayouts,abort_count=aborts;gesture_active=1;
 void_touch_set_cutout_margin(0);pump();
 assert(relayouts==before+1&&aborts==abort_count+1&&!gesture_active&&!safe_root&&!safe_applied);
 for(int i=0;i<4;++i)pump();
 assert(relayouts==before+1&&!safe_root);
 MEM32(0x22000)=0xE3584C;pump();assert(!safe_root);
 /* Always: the adventure map too (nothing held an inset: no relayout); never the loading screen
    or the town build tree. */
 MEM32(0x22000)=0xE230E4;void_touch_set_cutout_margin(2);pump();
 assert(relayouts==before+1&&safe_root==0x24000-0xF8);
 MEM32(0x22000)=0xE34674;pump();assert(!safe_root);
 MEM32(0x22000)=0xE2D9D4;pump();assert(!safe_root);
 MEM32(0x22000)=0xE230E4;pump();assert(safe_root);
 /* Description screens again: one relayout, the map native; out-of-range values are ignored. */
 void_touch_set_cutout_margin(1);pump();
 assert(relayouts==before+2&&!safe_root&&!safe_applied);
 void_touch_set_cutout_margin(3);void_touch_set_cutout_margin(-1);pump();assert(relayouts==before+2);
 MEM32(0x22000)=0xE403BC;pump();assert(safe_root==0x24000-0xF8);
 puts("PASS actual legacy cutout modes: description pages inset, None/Always switches through one legacy relayout, loading and town build never");
 return 0;
}
'''


if __name__ == "__main__":
    unittest.main()
