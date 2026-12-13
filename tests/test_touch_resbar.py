"""Town stack inspection and physically sized resource assistance, without changing game rules."""
from pathlib import Path
import re
import sys
import unittest
from test_static_tls import ROOT, compile_probe
from test_touch_troop_split import fixture

sys.path.insert(0, str(ROOT / "tools"))
import port_patches


def function(source, name):
    start = re.search(r"static (?:void|int|uint32_t) " + name + r"\([^\n]*\)\n\{", source)
    if start is None:
        raise AssertionError(name)
    return source[start.start():source.index("\n}", start.end()) + 2]


class ResourceAndGarrisonTest(unittest.TestCase):
    def test_explicit_resource_request_allows_native_reformat_without_a_hold(self):
        source = (ROOT / "android/host/touch_engine.c").read_text(encoding="utf8")
        start = source.index("void sub_008863A0(void)\n{")
        update = source[start:source.index("\n}", start) + 2]
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#define VOID_ANDROID_APP 1
static struct {int card;} atb;
static struct {uint32_t icon;} choice;
static struct {int active,held,cancelled;} gesture;
static struct {int dragging;} mouse;
static int touch_mode,resource_requested,calls;
static uint32_t g_ecx=0,g_esp=100;
static union {uint32_t u[8];float f[8];unsigned char b[32];} memory;
#define MEM32(a) memory.u[(a)/4]
#define MEMF(a) memory.f[(a)/4]
#define MEM8(a) memory.b[(a)]
static int void_vm_writable(uint32_t p,uint32_t n){assert(p==0 && n==32);return 1;}
static uint32_t read32(uint32_t p){return MEM32(p);}
static void sub_008863A0_lifted(void){++calls;g_esp+=16;}
'''
        harness += function(source, "tooltip_held") + '\n' + update
        harness += r'''
int main(void){
    touch_mode=1;resource_requested=1;
    sub_008863A0();assert(calls==1 && MEM32(0x10)==0x3FFFFFFF && g_esp==116);
    /* Released but pending requests must still format: END clears gesture.active. */
    gesture.active=0;sub_008863A0();assert(calls==2 && g_esp==132);
    resource_requested=0;sub_008863A0();assert(calls==2 && g_esp==148 && !MEM32(0x10));
    resource_requested=1;mouse.dragging=1;sub_008863A0();assert(calls==2 && g_esp==164);
    mouse.dragging=0;touch_mode=0;resource_requested=0;
    sub_008863A0();assert(calls==3 && g_esp==180); /* original mouse/stylus path */
    puts("PASS explicit finger resource formatting: stationary/released request, normal tap suppression, original pointer path");
    return 0;
}
'''
        compile_probe("touch-resbar-reformat", harness, {})

    def test_hold_release_uses_native_double_without_a_hero(self):
        source = (ROOT / "android/host/touch_engine.c").read_text(encoding="utf8")
        source = source.replace('#include "host.h"', '').replace('#include "touch.h"', '').replace('#include "input.h"', '')
        harness = fixture().replace('int main(void) {', 'static int unused_main(void) {', 1)
        harness = harness.replace('if(va==0x470200)',
            'if(va==0x8135A0) {assert(self==0x60000 && n==1);MEM8(self+0x22)=(uint8_t)args[0];return 0;}\n    if(va==0x470200)', 1)
        harness = harness.replace('troop_mode=1;', 'MEM32(0xE477CC)=0x8135A0;MEM8(0x60022)=0;troop_mode=1;', 1)
        harness = harness.replace('} else if(va==0x813D00)++dnd_doubles;',
            '} else if(va==0x813D00){assert(MEM8(self+0x22)==1);++dnd_doubles;}', 1)
        harness += r'''
int main(void) {
    troop_reset(); MEM32(0x4294)=0; /* town scene/camera mode is not a hero requirement */
    event(TOUCH_BEGIN,100,400); event(TOUCH_HOLD_BEGIN,100,400);
    event(TOUCH_END,100,400);
    assert(dnd_doubles==1 && dnd_downs==1 && dnd_ups==2 && dnd_pickups==1 && !troop_commits && !MEM8(0x60022));
    assert(gesture.retiring && MEM32(0xA6020)==23); /* native selection, no army order or immediate hover exit */
    troop_reset(); MEM8(0x60022)=1;
    event(TOUCH_BEGIN,100,400); event(TOUCH_HOLD_BEGIN,100,400); event(TOUCH_END,100,400);
    assert(dnd_doubles==1 && MEM8(0x60022)==1); /* preserve an already-enabled native helper */
    troop_reset(); event(TOUCH_BEGIN,100,400); event(TOUCH_HOLD_BEGIN,100,400);
    gesture.panning=1; event(TOUCH_END,100,400); assert(!dnd_doubles);
    troop_reset(); event(TOUCH_BEGIN,100,400); event(TOUCH_HOLD_BEGIN,100,400);
    gesture.second_troop=1; event(TOUCH_END,100,400); assert(!dnd_doubles);
    troop_reset(); MEM32(0x91000)=0;
    event(TOUCH_BEGIN,100,400); event(TOUCH_HOLD_BEGIN,100,400); event(TOUCH_END,100,400);
    assert(!dnd_doubles && !troop_commits);
    puts("PASS hero-less town hold-release: native double/release, no orders, drag/second finger/empty guards");
    return 0;
}
'''
        compile_probe("touch-resbar-garrison", harness, {
            "touch_engine_actual.h": source,
            "touch.h": (ROOT / "android/host/touch.h").read_text(),
        })

    def test_resource_snapshot_uses_engine_tooltip_totals(self):
        source = (ROOT / "android/host/touch_engine.c").read_text(encoding="utf8")
        capture = function(source, "resource_tooltip")
        snapshot = function(source, "resource_snapshot")
        self.assertIn("(resource_requested || cacheable) && same_screen()", capture)
        self.assertIn("read32(self) == 0x00E2F7D8u", snapshot)
        self.assertIn("self + 0x3E4", snapshot)
        self.assertIn("{output, self + 0x198}", snapshot)
        self.assertIn("{output + 28, self + 0x98}", snapshot)
        self.assertIn("void_call_guest_this(0x009D0A60u, self + 0xC, 2, first)", snapshot)
        self.assertIn("void_call_guest_this(0x009D0A60u, output, 2, second)", snapshot)
        self.assertLess(capture.index("void_regs_load(&entry)"), capture.index("original_resource_tooltip()"))
        self.assertIn("void_regs_load(&result)", capture)
        # Cross-check the lifted original's total_income expression, including instruction addresses.
        original = (ROOT / "generated/game-x86/game_0200.c").read_text()
        for address, instruction in (
                ("00672646", "lea ecx, [esi + 0x98]"),
                ("00672656", "lea eax, [esi + 0x198]"),
                ("00672662", "lea ecx, [esi + 0xc]"),
                ("00672665", "call 0x9d0a60"),
                ("0067266C", "call 0x9d0a60")):
            self.assertIn("0x" + address + ": " + instruction, original)
        requested = function(source, "resource_tap")
        self.assertIn("resource_requested = 0", requested)
        self.assertIn("resource_until = void_perf_now_ns() + 2000000000ull", requested)
        self.assertIn("resource_x = rx; resource_y = ry", requested)
        self.assertIn("publish_point(resource_x, resource_y)", source)
        self.assertIn("ui_hover(resource_x, resource_y)", source)
        self.assertNotIn("callback is synchronous", requested)
        self.assertIn("gesture.retiring && !resource_pending()", source)
        self.assertIn("object_method(gesture.root, 0x70)", requested)

    def test_deferred_resource_callback_preserves_guest_state_even_with_verbose_checks(self):
        source = (ROOT / "android/host/touch_engine.c").read_text(encoding="utf8")
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static unsigned char memory[0x10000];
#define GPTR(a) (memory+(a))
static uint32_t g_ecx, g_eax;
typedef struct {uint32_t ecx,eax;} void_regs;
typedef void (*void_fn)(void);
static void void_regs_save(void_regs *r){r->ecx=g_ecx;r->eax=g_eax;}
static void void_regs_load(const void_regs *r){g_ecx=r->ecx;g_eax=r->eax;}
static void vlog(const char *format, ...){(void)format;}
#define VLOG(...) vlog(__VA_ARGS__)
static int resource_requested, valid_screen=1, delivered, original_calls, value_delta;
static int touch_mode;
static struct {int dragging;} mouse;
static struct {int active,held,panning,committed;uint32_t screen,root;} gesture;
static struct {uint32_t cell,screen;uint64_t until;int valid;int32_t stock[7],income[7];} resource_cache;
static float resource_x,resource_y;
static uint64_t resource_until, now;
static uint64_t void_perf_now_ns(void){return now;}
/* Model the real screen query's caller-saved register clobber, including verbose-only checks. */
static int same_screen(void){g_ecx=0xDEAD0400;g_eax=0xBAD;return valid_screen;}
static uint32_t read32(uint32_t a){uint32_t v;memcpy(&v,GPTR(a),4);return v;}
static int void_vm_readable(uint32_t a,uint32_t n){return a<sizeof memory && n<=sizeof memory-a;}
static uint32_t void_galloc(uint32_t n){assert(n==56);return 0x8000;}
static void void_gfree(uint32_t a){assert(a==0x8000);}
static void original(void){assert(g_ecx==0x1000 && g_eax==123);++original_calls;g_ecx=456;g_eax=789;}
static void_fn original_resource_tooltip=original;
static void_fn void_dispatch_find(uint32_t a){assert(a==0x009D0A60);return original;}
static void void_call_guest_this(uint32_t a,uint32_t self,int n,const uint32_t *args){
    if(a==0x70){assert(self==0x2000 && n==2);return;}
    assert(a==0x009D0A60 && n==2);
    for(unsigned i=0;i<7;++i){uint32_t v=read32(self+4*i)+read32(args[1]+4*i);memcpy(GPTR(args[0]+4*i),&v,4);}
    g_ecx=0xBAD;g_eax=0xBAD;
}
static void void_android_resource_panel(const int32_t stock[7],const int32_t income[7]){
    for(unsigned i=0;i<7;++i){assert(stock[i]==100+(int)i+value_delta);assert(income[i]==6+3*(int)i);}
    ++delivered;g_ecx=g_eax=0xBAD;
}
static uint32_t picked_cell=0x3000;
static int resource_near(float x,float y,float *rx,float *ry){*rx=x;*ry=y;return 1;}
static uint32_t resource_cell_at(float x,float y){(void)x;(void)y;return picked_cell;}
static uint32_t object_method(uint32_t root,unsigned slot){assert(root==0x2000 && slot==0x70);return slot;}
static uint32_t logical_point(float x,float y){(void)x;(void)y;return 0x7000;}
static void publish_point(float x,float y){(void)x;(void)y;}
static void ui_hover(float x,float y){(void)x;(void)y;}
'''
        harness += "\n#define HOMM5_LEGACY_UI 1\n"
        harness += '\n'.join(function(source, name) for name in
                             ("resource_present", "resource_pending", "resource_snapshot", "resource_tooltip", "resource_begin", "resource_tap"))
        harness += r'''
static void callback(void){g_ecx=0x1000;g_eax=123;resource_tooltip();assert(g_ecx==456 && g_eax==789);}
int main(void){
    uint32_t table=0x00E2F7D8;memcpy(GPTR(0x1000),&table,4);
    for(unsigned i=0;i<7;++i){
        uint32_t stock=100+i;memcpy(GPTR(0x13E4+4*i),&stock,4);
        const uint32_t offsets[]={0xC,0x198,0x98};
        for(unsigned j=0;j<3;++j){uint32_t value=1+j+i;memcpy(GPTR(0x1000+offsets[j]+4*i),&value,4);}
    }
    resource_requested=1;resource_until=1000;now=100;
    assert(resource_pending()); /* native formatting runs after the initiating tap */
    callback();assert(delivered==1 && !resource_requested);
    callback();assert(delivered==1); /* an unrequested mouse/native callback still preserves ABI */
    resource_requested=1;now=1001;callback();assert(delivered==1 && !resource_requested);
    resource_requested=1;now=100;valid_screen=0;callback();assert(delivered==1 && !resource_requested);
    assert(original_calls==4);
    valid_screen=1;resource_requested=0;now=100;touch_mode=1;
    gesture.active=1;gesture.screen=0x200;gesture.root=0x2000;
    resource_begin(100,20);callback();
    assert(resource_cache.valid && delivered==1); /* BEGIN caches, never displays. */
    assert(resource_tap(100,20) && delivered==2 && !resource_requested && !resource_cache.valid);
    resource_begin(100,20);callback();picked_cell=0x4000;
    assert(resource_tap(200,20) && resource_requested && delivered==2); /* different cell requests fresh totals */
    resource_requested=0;picked_cell=0x3000;resource_begin(100,20);callback();
    now=resource_cache.until+1;
    assert(resource_tap(100,20) && resource_requested && delivered==2); /* expired cache cannot deliver */
    resource_requested=0;now=100;memset(&resource_cache,0,sizeof resource_cache);
    mouse.dragging=1;resource_begin(100,20);callback();
    assert(!resource_cache.valid && !resource_tap(100,20) && delivered==2);
    mouse.dragging=0;touch_mode=0;resource_begin(100,20);callback();
    assert(!resource_cache.valid && !resource_tap(100,20) && delivered==2); /* pointer/stylus mode */
    touch_mode=1;
    gesture.held=1;callback();assert(!resource_cache.valid && delivered==2);
    gesture.held=0;gesture.panning=1;callback();assert(!resource_cache.valid && delivered==2);
    gesture.panning=0;gesture.committed=1;callback();assert(!resource_cache.valid && delivered==2);
    gesture.committed=0;gesture.active=0;callback();assert(!resource_cache.valid && delivered==2);
    /* Delayed revisit with NO callback reads the current cell-owned native payload. */
    gesture.active=1;resource_requested=0;memset(&resource_cache,0,sizeof resource_cache);
    uint32_t wrapper=0x5000,payload=0x1000;
    memcpy(GPTR(0x3024),&wrapper,4);memcpy(GPTR(wrapper+0xC),&payload,4);
    g_ecx=42;g_eax=43;
    int32_t stocks[7],incomes[7];
    assert(resource_snapshot(payload,stocks,incomes) && g_ecx==42 && g_eax==43);
    int prior=delivered;assert(resource_tap(100,20) && delivered==prior+1 && !resource_requested);
    /* Native stock/income update replaces the payload. Keep old bytes intact to expose stale reads. */
    uint32_t replacement=0x6000;memcpy(GPTR(replacement),GPTR(payload),0x404);
    memcpy(GPTR(wrapper+0xC),&replacement,4);value_delta=1000;
    for(unsigned i=0;i<7;++i){uint32_t v=1100+i;memcpy(GPTR(replacement+0x3E4+4*i),&v,4);}
    now+=10000000000ull;
    assert(resource_tap(100,20) && delivered==prior+2 && !resource_requested);
    /* Absent/wrong-class/unreadable payload falls back to the bounded native request. */
    memset(GPTR(replacement),0,4);
    assert(resource_tap(100,20) && delivered==prior+2 && resource_requested);
    assert(!resource_snapshot(0xFFF0,stocks,incomes));
    resource_requested=0;touch_mode=0;
    assert(!resource_tap(100,20) && delivered==prior+2);
    puts("PASS deferred resource callback: native vector totals, one-shot delivery, timeout/screen cancellation, verbose entry/result ABI");
    return 0;
}
'''
        compile_probe("touch-resbar-deferred", harness, {})

    def test_band_respects_occlusion_in_all_editions(self):
        source = (ROOT / "android/host/touch_engine.c").read_text(encoding="utf8")
        near = function(source, "resource_near")
        self.assertIn("void_android_touch_mm(3, &reach_x, &reach_y)", near)
        self.assertIn("!ui_idle()", near)
        self.assertIn("picked && !resource_background(picked)", near)
        for name in ("Woodpic", "Orepic", "Mercurypic", "Crystalpic", "Sulfurpic", "Gempic", "Goldpic"):
            self.assertIn('"' + name + '"', function(source, "resource_cell_at"))
        self.assertLess(near.index("ui_pick(gesture.screen, x, y)"), near.index("for (unsigned ring"))
        begin = source[source.index("if (event->kind == TOUCH_BEGIN) {", source.index("void void_touch_engine_event")):]
        self.assertLess(begin.index("resource_near(event->x"), begin.index("gesture.aiming ="))
        editions = {
            "toe": ("00671FA0", "00E2F7D8", "009D0A60", "0x3E4", "0x404", "0x70",
                    "00D119FC", "00F2DAF4", "00F2DA88"),
            "vanilla": ("00635400", "00E0D950", "0091B780", "0x3AC", "0x3CC", "0x6C",
                        "00C0D69E", "00F07D34", "00F07F10"),
            "hof": ("0063A800", "00DE3C40", "00A85780", "0x3E4", "0x404", "0x6C",
                    "00C09BCE", "00EDB690", "00ED709C"),
        }
        for edition, (callback, vtable, operator, stock, size, slot, cast, iwindow, cwindow) in editions.items():
            with self.subTest(edition=edition):
                path, _ = port_patches.adapt_host_source(ROOT / "android/host/touch_engine.c",
                                                       ROOT / "build/tests" / ("resbar-" + edition), edition)
                adapted = path.read_text(encoding="utf8")
                capture = function(adapted, "resource_snapshot")
                self.assertIn("read32(self) == 0x" + vtable + "u", capture)
                self.assertIn("void_vm_readable(self, " + size + ")", capture)
                self.assertIn("memcpy(stock, GPTR(self + " + stock + "), sizeof(int32_t) * 7)", capture)
                self.assertIn("{output, self + 0x198}", capture)
                self.assertIn("{output + 28, self + 0x98}", capture)
                self.assertIn("void_call_guest_this(0x" + operator + "u, self + 0xC, 2, first)", capture)
                self.assertIn("void_call_guest_this(0x" + operator + "u, output, 2, second)", capture)
                self.assertIn("object_method(gesture.root, " + slot + ")", function(adapted, "resource_tap"))
                cell = function(adapted, "resource_cell_at")
                for address in (cast, iwindow, cwindow):
                    self.assertIn("0x" + address + "u", cell)
                expected_near = near if edition == "toe" else function(
                    port_patches.legacy_ui_branch(source.encode(), True).decode(), "resource_near")
                if edition != "toe":
                    hero = "00E13F0C" if edition == "vanilla" else "00DE93D4"
                    expected_near = expected_near.replace("0x00E3584Cu", "0x" + hero + "u")
                self.assertEqual(function(adapted, "resource_near"), expected_near)
                init = adapted[adapted.index("void void_touch_engine_init(void)"):]
                self.assertIn("original_resource_tooltip = void_dispatch_find(0x" + callback + "u)", init)
                self.assertIn("void_dispatch_add(0x" + callback + "u, resource_tooltip)", init)
                if edition != "toe":
                    for address in ("00671FA0", "00E2F7D8", "009D0A60"):
                        self.assertNotIn("0x" + address + "u", adapted)
                    details = function(adapted, "town_stack_details")
                    self.assertIn("dnd_point(0x30, x, y)", details)
                    self.assertNotIn("town_ready()", details)

    def test_panel_is_physical_read_only_and_finger_dismissal_consumes_release(self):
        panel = (ROOT / "android/app/src/org/homm5/port/ResourcePanel.java").read_text(encoding="utf8")
        for required in ("/ 25.4f", "COMPLEX_UNIT_PX", "6000", '"%.1fk"', '"/day"',
                         "TOOL_TYPE_FINGER", "ACTION_UP", "swallowing = finger", "popup.setTouchable(false)"):
            self.assertIn(required, panel)
        self.assertNotIn("nativeTouch(", panel)
        self.assertNotIn("nativeUiScale", panel)
        activity = (ROOT / "android/app/src/org/homm5/port/GameActivity.java").read_text(encoding="utf8")
        callback = activity[activity.index("private static void onResourcePanel(int[] values)"):]
        callback = callback[:callback.index("\n    }")]
        self.assertNotIn("gameEdition()", callback)
        self.assertIn("!activity.hasWindowFocus()", callback)
        self.assertIn("activity.resourcePanel.show(values,", callback)


if __name__ == "__main__":
    unittest.main()
