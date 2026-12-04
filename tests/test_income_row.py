"""Native income presentation, edition gating and generated resource integration."""
import json
import os
import re
import struct
from pathlib import Path
import sys
import tempfile
import unittest
from datetime import datetime, timedelta
import zipfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tests"))
import port_patches
import port_ui
from test_touch_resbar import function
from test_static_tls import compile_probe


class IncomeRowTest(unittest.TestCase):
    def test_resource_gate_accepts_only_toe_hero_and_existing_screens(self):
        source = (ROOT / "android/host/touch_engine.c").read_text(encoding="utf8").encode()
        for legacy in (False, True):
            adapted = port_patches.legacy_ui_branch(source, legacy).decode("utf8")
            near = function(adapted, "resource_near")
            harness = r"""
#include <assert.h>
#include <stdint.h>
#include <math.h>
#define VLOG(...) ((void)0)
enum { SCREEN_MENU, SCREEN_ADVENTURE, SCREEN_COMBAT, SCREEN_TOWN };
static struct { int kind; uint32_t screen; } gesture;
static int same = 1, idle = 1, picks;
static uint32_t table;
static float logical_y;
#define MEMF(a) logical_y
static uint32_t read32(uint32_t p) { (void)p; return table; }
static int same_screen(void) { return same; }
static int ui_idle(void) { return idle; }
static int void_android_touch_mm(float mm, float *x, float *y) { (void)mm; *x=*y=3; return 1; }
static uint32_t logical_point(float x, float y) { (void)x; (void)y; return 1; }
static uint32_t resource_cell_at(float x, float y) { (void)x; (void)y; ++picks; return 1; }
static uint32_t ui_pick(uint32_t s,float x,float y) { (void)s; (void)x; (void)y; return 0; }
static int resource_background(uint32_t h) { (void)h; return 0; }
""" + near + r"""
int main(void) {
    float x,y;
    gesture.screen=1;
    for (int kind=SCREEN_ADVENTURE;kind<=SCREEN_TOWN;++kind) {
        gesture.kind=kind;
        assert(resource_near(20,20,&x,&y)==(kind!=SCREEN_COMBAT));
    }
    gesture.kind=SCREEN_MENU;table=0x00E3584Cu;
    assert(resource_near(20,20,&x,&y)==HERO_ALLOWED);
    table=0x12345678;assert(!resource_near(20,20,&x,&y));
    table=0x00E3584Cu;gesture.kind=SCREEN_COMBAT;
    assert(!resource_near(20,20,&x,&y));
    gesture.kind=SCREEN_TOWN;same=0;assert(!resource_near(20,20,&x,&y));
    same=1;idle=0;assert(!resource_near(20,20,&x,&y));
    idle=1;logical_y=81;assert(!resource_near(20,20,&x,&y));
    return 0;
}
"""
            compile_probe("income-gate-" + str(legacy),
                          harness.replace("HERO_ALLOWED", "0" if legacy else "1"), {})

    def test_copied_window_timestamp_rolls_over(self):
        self.assertEqual(port_ui.copied_window_date((2007, 8, 3, 12, 4, 14)),
                         (2007, 8, 3, 12, 4, 16))
        self.assertEqual(port_ui.copied_window_date((2007, 12, 31, 23, 59, 58)),
                         (2008, 1, 1, 0, 0, 0))

    def test_packaged_income_window_timestamp_and_port_only_default(self):
        reference = Path(os.environ.get("HOMM5_REFERENCE_ROOT", ROOT))
        settings_path = reference / "port.json"
        if not settings_path.exists():
            self.skipTest("port.json absent; original archives unavailable")
        settings = json.loads(settings_path.read_text(encoding="utf8"))
        game = (reference / settings["game_directory"]).resolve()
        name = "UI/HeroScreen3.(WindowScreenShared).xdb"
        for archive_name in port_ui.resource_archives("toe"):
            path = game / archive_name
            if not path.exists():
                continue
            with zipfile.ZipFile(path) as archive:
                if name in archive.namelist():
                    original_date = archive.getinfo(name).date_time
                    break
        else:
            self.fail("original hero descriptor missing")
        expected = (datetime(*original_date) + timedelta(seconds=2)).timetuple()[:6]
        with tempfile.TemporaryDirectory() as output:
            path, _ = port_ui.build_port_ui_override(Path(output), game, "toe")
            with zipfile.ZipFile(path) as archive:
                self.assertEqual(archive.getinfo(name).date_time, expected)
                self.assertIn(b"PortDailyIncome", archive.read(name))
                self.assertEqual(archive.getinfo("UI/PortDailyIncome.(WindowSimple).xdb").date_time,
                                 port_ui.ZIP_DATE)

    def test_label_width_localized_advances_unknown_and_clamps(self):
        source = (ROOT / "android/host/touch_engine.c").read_text(encoding="utf8")
        java = (ROOT / "android/app/src/org/homm5/port/GameActivity.java").read_text(encoding="utf8")
        labels = java[java.index("public static String resourceIncomeLabel()"):java.index("static boolean russianWords()")]
        start = source.index("static float income_label_width(")
        helper = source[start:source.index("\n}", start) + 2]
        harness = '#include <assert.h>\n#include <stdint.h>\n#include <math.h>\n' + helper
        harness += '\nint main(void) {\n'
        for index, (label, expected) in enumerate((("Доход в день", 114), ("Income per day", 132),
                                                    ("Einkommen pro Tag", 162), ("Dochód dzienny", 135))):
            self.assertIn('"' + label + '"', labels)
            units = ",".join(str(ord(char)) for char in label)
            harness += (f'uint16_t label{index}[] = {{{units}}};\n'
                        f'assert(income_label_width(label{index}, {len(label)}) == {expected});\n')
        harness += r'''
    uint16_t unknown[] = {0x2603, 0x2603, 0x2603, 0x2603};
    assert(income_label_width(unknown, 3) == 44);
    assert(income_label_width(unknown, 4) == 56);
    assert(income_label_width(unknown, 0) == 40);
    assert(income_label_width(unknown, 1) == 40);
    uint16_t long_label[32];
    for (unsigned i = 0; i < 32; ++i) long_label[i] = 0x2603;
    assert(income_label_width(long_label, 32) == 162);
    return 0;
}
'''
        try:
            compile_probe("income-row-label-width", harness, {})
        except (FileNotFoundError, IndexError) as error:
            self.skipTest(f"host compiler or SDK unavailable: {error}")

    def test_top_border_offset_requires_complete_stock_geometry(self):
        source = (ROOT / "android/host/touch_engine.c").read_text(encoding="utf8")
        layout = function(source, "income_layout")
        # Inspect every write to top so an unconditional border offset cannot slip in.
        self.assertEqual(re.findall(r"(?:float )?top\s*(?:\+=|=)[^;]*;", layout),
                         ["float top = bottom + 2;", "top = stock_bottom + 2;", "top += 5;"])
        self.assertIn("if (complete) top = stock_bottom + 2;", layout)
        self.assertIn("if (complete) top += 5;", layout)
        self.assertLess(layout.index("top = stock_bottom + 2;"), layout.index("top += 5;"))
        self.assertIn("else if (edge > stock_bottom) stock_bottom = edge;", layout)
        self.assertIn("if (!stocks[i] || !sizes[i]) { complete = 0; continue; }", layout)
        self.assertIn("if (!isfinite(edge)) complete = 0;", layout)

    def test_label_width_is_cached_while_row_is_visible(self):
        source = (ROOT / "android/host/touch_engine.c").read_text(encoding="utf8")
        layout = function(source, "income_layout")
        hidden = re.search(r"if \(!income_row\.window\) \{([^{}]*)\}", layout)
        self.assertIsNotNone(hidden)
        for call in ("void_android_resource_income_label(", "income_label_width("):
            self.assertEqual(layout.count(call), 1)
            self.assertIn(call, hidden.group(1))
        self.assertIn("static float cached_label_width = 162;", layout)
        self.assertIn("cached_label_width = income_label_width(label, (unsigned)length);", hidden.group(1))
        self.assertIn("if (length <= 0 || length > 128) return 0;", hidden.group(1))
        self.assertIn("LABEL_W = cached_label_width;", layout[hidden.end():])
        self.assertIn("label_left - left, 2, LABEL_W, 20", layout)
        pump = function(source, "income_pump")
        self.assertIn("income_layout(income_row.window, income_row.bar)", pump)
        self.assertNotIn("income_label_width(", pump)
        self.assertNotIn("void_android_resource_income_label(", pump)

    def test_map_row_runtime_creation_is_shared(self):
        source = (ROOT / "android/host/touch_engine.c").read_text(encoding="utf8")
        create = function(source, "income_create_map_row")
        for token in ("0x00BF6B70u", "0x009B0F60u", "0x00B8DBC0u",
                      "object_method(owner, 0x8C)",
                      "/UI/PortDailyIncome.(WindowSimple).xdb#xpointer(/WindowSimple)",
                      "void_vm_readable", "root == attempted_root", "resolved = 1",
                      "read32(bar + 0x28)", "read32(row + 0x28) != parent"):
            self.assertIn(token, create)
        self.assertIn("if (!row && gesture.kind == SCREEN_ADVENTURE)", function(source, "income_present"))
        self.assertLess(create.index("void_call_guest_this(add, owner, 2, args)"),
                        create.index('stage = "attached visibility"'))
        self.assertIn("income_visibility(row, 0)", create[create.index('stage = "attached visibility"'):])
        for edition in ("vanilla", "hof"):
            adapted = port_patches.legacy_ui_branch(source.encode(), True).decode()
            self.assertIn("income_create_map_row", adapted)
            for address in ("0x00BF6B70u", "0x009B0F60u", "0x00B8DBC0u"):
                self.assertIn(address, adapted)

    def test_delivery_is_exclusive_for_all_editions(self):
        source = (ROOT / "android/host/touch_engine.c").read_text(encoding="utf8")
        presenter = function(source, "resource_present")
        self.assertIn("if (income_present(income)) return;", presenter)
        self.assertLess(presenter.index("income_present"), presenter.index("void_android_resource_panel"))
        for name in ("resource_tooltip", "resource_tap"):
            body = function(source, name)
            self.assertIn("resource_present(", body)
            self.assertNotIn("void_android_resource_panel(", body)
        native = function(source, "income_present")
        self.assertIn("void_regs_save(&saved)", native)
        self.assertIn("void_regs_load(&saved)", native)
        self.assertIn("6000000000ull", native)
        self.assertIn("MEM32(buffer + 12) = buffer + 32 + length * 2", native)
        for edition in ("vanilla", "hof"):
            adapted = port_patches.legacy_ui_branch(source.encode(), True).decode()
            self.assertIn("0x00B29560u", adapted)
            self.assertIn("0x00F2DAA0u", adapted)
            self.assertIn("income_event(event)", adapted)
            self.assertIn("income_pump();", adapted)
            self.assertIn("if (income_present(income)) return;", adapted)
            self.assertIn("void_android_resource_panel(stock, income)", adapted)

    def test_legacy_adapted_income_addresses_and_offsets(self):
        source = ROOT / "android/host/touch_engine.c"
        expected = {
            "vanilla": ("00411030", "009A9070", "00A9C810", "008CD330",
                        "009B6020", "00F0EE3C", "00A77300", "00F07D4C", "00F07D50", "0x56C"),
            "hof": ("00B047A0", "004C0D60", "00AB1020", "009B3F00",
                    "00A9E590", "00EDBAD4", "00BE1CE0", "00F24178", "00F2417C", "0x578"),
        }
        for edition, values in expected.items():
            with self.subTest(edition=edition), tempfile.TemporaryDirectory() as output:
                adapted, _ = port_patches.adapt_host_source(source, Path(output), edition)
                text = adapted.read_text(encoding="utf8")
                create = function(text, "income_create_map_row")
                present = function(text, "income_present")
                layout = function(text, "income_layout")
                for address in values[2:5]:
                    self.assertIn("0x" + address + "u", create)
                for address in values[:2] + values[5:6]:
                    self.assertIn("0x" + address + "u", present)
                for address in values[6:9]:
                    self.assertIn("0x" + address + "u", layout)
                for name in ("income_hide", "income_pump", "income_present"):
                    body = function(text, name)
                    self.assertNotIn("screen + 0xA0", body)
                    self.assertIn("screen + 0x98", body)
                pump = function(text, "income_pump")
                self.assertIn("income_row.screen + " + values[9], pump)
                self.assertNotIn("income_row.screen + 0x5F4", pump)
                presenter = function(text, "resource_present")
                self.assertLess(presenter.index("if (income_present(income)) return;"),
                                presenter.index("void_android_resource_panel(stock, income)"))
                for address in ("00B29560", "00A769D0", "00BF6B70", "009B0F60", "00B8DBC0", "00F2DAA0"):
                    self.assertNotIn("0x" + address + "u", create + present + layout)

    def test_live_geometry_and_lifetime_guards(self):
        source = (ROOT / "android/host/touch_engine.c").read_text(encoding="utf8")
        layout = function(source, "income_layout")
        self.assertIn("MEMF(placement + 0xA8)", layout)
        self.assertIn("float top = bottom + 2;", layout)
        self.assertIn("if (complete) top = stock_bottom + 2;", layout)
        self.assertIn("LABEL_W = 162", layout)
        self.assertIn("right - left, 24", layout)
        self.assertIn("label_left - left, 2, LABEL_W, 20", layout)
        self.assertIn("MEMF(stock + 0x64) - left", layout)
        self.assertIn("MEMF(own + 0xA4)", layout)
        self.assertIn("left - MEMF(parent + 0x64)", layout)
        self.assertIn("void_call_guest_this(0x00A50560u, row, 1, &frame)", layout)
        hide = function(source, "income_hide")
        self.assertLess(hide.index("current_screen() == income_row.screen"), hide.index("income_visibility"))
        pump = function(source, "income_pump")
        for guard in ("income_row.until", "!touch_mode", "!income_layout", "!same_screen()"):
            self.assertIn(guard, pump)
        self.assertNotIn("!ui_idle()", pump)
        self.assertLess(source.index("if (income_event(event)) return;"),
                        source.index("if (event->kind == TOUCH_MOUSE_MOVE ||", source.index("void void_touch_engine_event(")))

    def test_dismissal_swallows_complete_gesture_and_pointer_routes_cancel(self):
        source = (ROOT / "android/host/touch_engine.c").read_text(encoding="utf8")
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include "touch.h"
static struct {uint32_t window;} income_row;
static struct {int dragging;} mouse;
static int income_swallow, hides;
static void income_hide(void){++hides;income_row.window=0;}
'''
        harness += function(source, "income_event")
        harness += r'''
int main(void) {
    void_touch_event e={0};
    income_row.window=42;e.kind=TOUCH_BEGIN;assert(income_event(&e) && hides==1);
    e.kind=TOUCH_PAN;assert(income_event(&e));
    e.kind=TOUCH_TAP;assert(income_event(&e));
    e.kind=TOUCH_END;assert(income_event(&e) && !income_swallow);
    e.kind=TOUCH_BEGIN;assert(!income_event(&e));
    income_row.window=42;e.kind=TOUCH_ABORT;assert(!income_event(&e) && !income_row.window);
    income_row.window=42;e.kind=TOUCH_MOUSE_MOVE;assert(!income_event(&e) && !income_row.window);
    income_row.window=42;e.kind=TOUCH_POINTER;assert(!income_event(&e) && !income_row.window);
    return 0;
}
'''
        compile_probe("income-row-dismiss", harness, {})

    def test_pump_keeps_row_during_ui_work_and_checks_lifetime_and_identity(self):
        source = (ROOT / "android/host/touch_engine.c").read_text(encoding="utf8")
        harness = r'''
#include <assert.h>
#include <stdint.h>
typedef int void_regs;
static int registers=123, touch_mode=1, same=1, layout=1, hides, layouts, diagnostics;
enum { SCREEN_ADVENTURE=1 };
static struct {int kind;} gesture={SCREEN_ADVENTURE};
static struct {uint32_t window,bar,screen,root,controller;uint64_t until;} income_row;
static uint32_t live_screen=1, live_root=2, controller=3;
static uint64_t now;
static unsigned char memory[16];
static float geometry[128];
#define MEM8(a) (memory[(a)])
#define MEMF(a) (geometry[(a)/4])
static void void_log(const char *format,...){assert(format);++diagnostics;registers=997;}
static void void_regs_save(void_regs *r){*r=registers;}
static void void_regs_load(const void_regs *r){registers=*r;}
static uint64_t void_perf_now_ns(void){return now;}
static uint32_t current_screen(void){registers=999;return live_screen;}
static uint32_t read32(uint32_t a){return a==live_screen+0xA0?live_root:a==0x5F5?controller:0;}
static int same_screen(void){return same;}
int ui_idle(void){return 0;}
static void income_hide(void){++hides;income_row.window=0;registers=998;}
static int income_layout(uint32_t w,uint32_t b){assert(w==0x40 && b==0x20);++layouts;return layout;}
static uint32_t void_call_guest(uint32_t a,int n,const uint32_t *args,int pops){
    assert(a==0xD119FC && n==5 && !pops && args[0]==live_root);return 0;
}
static uint32_t choice_child(uint32_t w,const char *s){(void)w;(void)s;assert(0);return 0;}
static uint32_t window_placement(uint32_t w){assert(!w || w==0x40);return w?0x100:0;}
static int income_visibility(uint32_t w,uint32_t show){(void)w;(void)show;assert(0);return 0;}
'''
        harness += function(source, "income_pump")
        harness += r'''
static void show(void){
    live_screen=1;live_root=2;controller=3;now=100;touch_mode=same=layout=1;
    income_row.window=0x40;income_row.bar=0x20;income_row.screen=1;
    income_row.root=2;income_row.controller=3;income_row.until=6000000100ULL;
}
int main(void){
    show();income_pump();assert(income_row.window && !hides && layouts==1 && registers==123);
    now=6000000099ULL;income_pump();assert(income_row.window && !hides && registers==123);
    assert(diagnostics==1);
    now=6000000100ULL;income_pump();assert(!income_row.window && hides==1 && registers==123);
    for(int reason=0;reason<6;++reason){
        show();
        switch(reason){case 0:live_screen=4;break;case 1:live_root=4;break;case 2:controller=4;break;
            case 3:touch_mode=0;break;case 4:same=0;break;case 5:layout=0;break;}
        income_pump();assert(!income_row.window && hides==reason+2 && registers==123);
    }
    return 0;
}
'''
        compile_probe("income-row-pump", harness, {})

    def test_label_uses_launcher_language_and_native_utf16_copy(self):
        java = (ROOT / "android/app/src/org/homm5/port/GameActivity.java").read_text(encoding="utf8")
        label = java[java.index("public static String resourceIncomeLabel()"):java.index("static boolean russianWords()")]
        for words in ("Income per day", "Доход в день", "Einkommen pro Tag", "Dochód dzienny", "russianWords()"):
            self.assertIn(words, label)
        native = (ROOT / "android/host/android_main.c").read_text(encoding="utf8")
        self.assertIn('"resourceIncomeLabel", "()Ljava/lang/String;"', native)
        self.assertIn("GetStringRegion(env, label", native)

    def test_presenter_copies_signed_text_and_falls_back_without_register_damage(self):
        source = (ROOT / "android/host/touch_engine.c").read_text(encoding="utf8")
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
static unsigned char memory[2048];
#define GPTR(a) (memory+(a))
#define MEM32(a) (*(uint32_t *)GPTR(a))
typedef int void_regs;
static int registers=123, mapping=1, missing, wrong_slot, updates, shown, freed, fallback, rejected;
enum { SCREEN_ADVENTURE=1 };
static struct {uint32_t screen,root,controller;int kind;} gesture={1,2,3,0};
static uint32_t income_create_map_row(uint32_t root,uint32_t bar){(void)root;(void)bar;assert(0);return 0;}
static struct {uint32_t window,bar,screen,root,controller;uint64_t until;} income_row;
static float resource_x,resource_y;
static void void_regs_save(void_regs *r){*r=registers;}
static void void_regs_load(const void_regs *r){registers=*r;}
static void void_log(const char *format,const char *stage,uint32_t row){
    assert(!strcmp(format,"[touch] income-row rejected at %s (row=%08X); Android panel fallback"));
    assert(stage && (row==0 || row==0x40));++rejected;registers=994;
}
static uint32_t read32(uint32_t a){return a==0x38?0x20:a==0x48?0x30:0;}
static int void_dispatch_find(uint32_t a){assert(a==0xB29560);return mapping;}
static int same_screen(void){registers=999;return 1;}
static void income_hide(void){income_row.window=0;shown=0;registers=998;}
static uint32_t resource_cell_at(float x,float y){(void)x;(void)y;return 0x10;}
static void income_diagnose(uint32_t b){(void)b;}
static uint32_t income_find(uint32_t w){(void)w;return 0;}
static int choice_named(uint32_t w,const char *s){assert(!strcmp(s,"resource-bar"));return w==0x20;}
static uint32_t choice_child(uint32_t w,const char *s){
    static const char *names[]={"Label","Wood","Ore","Mercury","Crystal","Sulfur","Gem","Gold"};
    if(w==0x30){assert(!strcmp(s,"PortDailyIncome"));return missing?0:0x40;}
    assert(w==0x40);
    for(unsigned i=0;i<8;++i)if(!strcmp(s,names[i]))return 0x80+i;
    assert(0);return 0;
}
static int income_layout(uint32_t w,uint32_t b){assert(w==0x40 && b==0x20);return 1;}
static uint32_t void_galloc(unsigned n){assert(n==512);return 0x100;}
static void void_gfree(uint32_t p){assert(p==0x100);++freed;}
static uint32_t void_call_guest(uint32_t a,int n,const uint32_t *args,int pops){
    assert(a==0xD119FC && n==5 && !pops && args[2]==0xF2DA88 && args[3]==0xF2DAA0);
    assert(args[0]>=0x80 && args[0]<0x88);
    uint32_t view=0x400+(args[0]-0x80)*0x20;
    MEM32(view+4)=0x700;MEM32(0x700+8)=0x38;
    registers=997;return view;
}
static uint32_t virtual_base(uint32_t view,unsigned slot){
    assert(view>=0x400 && view<=0x4E0 && !((view-0x400)%0x20) && slot==8);
    uint32_t table=MEM32(view+4);
    assert(table==0x700);
    uint32_t adjusted=view+4+MEM32(table+slot);
    assert(adjusted!=view);return adjusted;
}
static uint32_t object_method(uint32_t w,unsigned slot){
    assert(w>=0x43C && w<=0x51C && !((w-0x43C)%0x20) && (slot==0 || slot==4));
    return slot==4?(wrong_slot?0x00ABF930u:0x00A769D0u):1;
}
static int void_android_resource_income_label(uint16_t *text,unsigned n){
    assert(n==128);text[0]='E';text[1]='N';return 2;
}
static void void_call_guest_this(uint32_t a,uint32_t self,int n,const uint32_t *args){
    static const char *expected[]={"EN","+0","-1","+20","-2147483648","+100000","+3","+1.5m"};
    assert(a==0xB29560 && n==2 && args[0]==0x114 && args[1]==0x108);
    uint32_t key=MEM32(args[0]),key_end=MEM32(args[0]+4),key_cap=MEM32(args[0]+8);
    assert(key==0x100 && key_end-key==5 && key_cap==key_end+1);
    assert(!memcmp(GPTR(key),"count",5) && !memory[key_end]);
    assert(self>=0x43C && !((self-0x43C)%0x20));
    unsigned index=(self-0x43C)/0x20;
    assert(index<8);
    uint32_t begin=MEM32(args[1]),end=MEM32(args[1]+4);
    assert(MEM32(args[1]+8)==end && begin==0x120);
    assert(end-begin==strlen(expected[index])*2);
    for(unsigned i=0;i<(end-begin)/2;++i)assert(((uint16_t *)GPTR(begin))[i]==(unsigned char)expected[index][i]);
    ++updates;registers=996;
}
static int income_visibility(uint32_t w,uint32_t show){assert(w==0x40);shown=(int)show;registers=995;return 1;}
static uint64_t void_perf_now_ns(void){return 100;}
static void void_android_resource_panel(const int32_t stock[7],const int32_t income[7]){(void)stock;(void)income;++fallback;}
'''
        harness += "\n#define VOID_ANDROID_APP 1\n"
        harness += function(source, "income_present") + "\n" + function(source, "resource_present")
        harness += r'''
int main(void){
    int32_t income[7]={0,-1,20,INT32_MIN,100000,3,1500000},stock[7]={0};
    resource_present(stock,income);
    assert(updates==8 && shown==1 && !fallback && registers==123 && freed==1);
    assert(income_row.until==6000000100ULL && income_row.root==2);
    mapping=0;resource_present(stock,income);
    assert(fallback==1 && !shown && registers==123);
    mapping=1;missing=1;resource_present(stock,income);
    assert(fallback==2 && !shown && registers==123 && updates==8);
    missing=0;wrong_slot=1;
    assert(!income_present(income));
    assert(!shown && registers==123 && updates==8 && freed==2 && rejected==3);
    resource_present(stock,income);
    assert(fallback==3 && !shown && registers==123 && updates==8 && freed==3 && rejected==4);
    return 0;
}
'''
        compile_probe("income-row-present", harness, {})

    def test_generated_xdb_all_editions(self):
        # Optional read-only original inputs: no build or archive output is needed.
        reference = Path(os.environ.get("HOMM5_REFERENCE_ROOT", ROOT))
        settings_path = reference / "port.json"
        if not settings_path.exists():
            self.skipTest("port.json absent; set HOMM5_REFERENCE_ROOT to read original archives")
        settings = json.loads(settings_path.read_text(encoding="utf8"))
        for edition in ("toe", "vanilla", "hof"):
            with self.subTest(edition=edition):
                game = reference / (settings["game_directory"] if edition == "toe" else
                                    settings["editions"][edition]["game_directory"])
                entry_dates = {}
                members = port_ui.daily_income(game, edition, entry_dates=entry_dates)
                originals = {}
                for archive_name in port_ui.resource_archives(edition):
                    path = game / archive_name
                    if path.exists():
                        with zipfile.ZipFile(path) as archive:
                            for info in archive.infolist():
                                originals.setdefault(info.filename, info.date_time)
                self.assertTrue(entry_dates)
                for name, date in entry_dates.items():
                    expected = (datetime(*originals[name]) + timedelta(seconds=2)).timetuple()[:6]
                    self.assertEqual(date, expected, (edition, name))
                self.assertNotIn("UI/PortDailyIncome.(WindowSimple).xdb", entry_dates)
                if edition == "toe":
                    self.assertIn("UI/HeroScreen3.(WindowScreenShared).xdb", entry_dates)
                row = ET.fromstring(members["UI/PortDailyIncome.(WindowSimple).xdb"])
                self.assertEqual(row.findtext("Visible"), "false")
                self.assertEqual(row.findtext("Placement/Position/First/y"), "36")
                shared = ET.fromstring(members["UI/PortDailyIncome.(WindowSimpleShared).xdb"])
                self.assertEqual(len(shared.findall("Children/Item")), 8)
                self.assertIn("PortIncomeFrame", shared.find("Background").get("href"))
                style = ET.fromstring(members["UI/PortDailyIncomeText.(WindowStaticTextShared).xdb"])
                self.assertFalse(style.find("Background").attrib)
                self.assertEqual(members["UI/PortResourceIncomeFormat.txt"].decode("utf16"), "<resource_bar><left>")
                self.assertEqual(members["UI/PortResourceIncomeLabelFormat.txt"].decode("utf16"), "<resource_bar><right>")
                dds = members["UI/PortIncomeFrame.(Texture).dds"]
                self.assertEqual(len(dds), 128 + 32 * 32 * 4)
                self.assertEqual(dds[:4], b"DDS ")
                self.assertEqual(struct.unpack_from("<II", dds, 12), (32, 32))
                frame = ET.fromstring(members["UI/PortIncomeFrame.(BackgroundTiledTexture).xdb"])
                for name in ("rLT", "rRT", "rLB", "rRB", "rT", "rL", "rR", "rB", "rF"):
                    tile = frame.find(name)
                    x1, y1, x2, y2 = (int(tile.findtext("Maps/" + key)) for key in ("x1", "y1", "x2", "y2"))
                    self.assertTrue(0 <= x1 < x2 <= 32 and 0 <= y1 < y2 <= 32)
                    self.assertEqual(int(tile.findtext("Size/x")), x2 - x1)
                    self.assertEqual(int(tile.findtext("Size/y")), y2 - y1)
                self.assertEqual(frame.findtext("rLT/Size/x"), "10")
                self.assertTrue(any(0 < a < 242 for a in dds[131::4]))
                self.assertEqual(dds[131], 0)
                self.assertEqual(dds[128 + (16 * 32 + 16) * 4:][:4], bytes((0x15, 0x1C, 0x22, 0xF2)))
                self.assertEqual(dds[128 + 16 * 4:][:4], bytes((0x71, 0xB7, 0xD8, 0xFF)))
                for name, x in zip(("Label", "Wood", "Ore", "Mercury", "Crystal", "Sulfur", "Gem", "Gold"),
                                   (0, 82, 164, 246, 328, 410, 492, 574)):
                    node = ET.fromstring(members[f"UI/PortDailyIncome/{name}.(WindowStaticText).xdb"])
                    self.assertEqual(node.findtext("Name"), name)
                    self.assertEqual(node.findtext("Placement/Position/First/x"), str(x))
                for name in ("UI/AdventureScreen-Heavy.(WindowScreenShared).xdb", "UI/TownScreen.(WindowScreenShared).xdb"):
                    node = ET.fromstring(members[name])
                    self.assertEqual(sum("PortDailyIncome." in c.get("href", "") for c in node.findall("Children/Item")), 1)
                self.assertEqual(members["UI/PortResourceIncomePerDay.txt"].decode("utf16"), "<value=count>")
                self.assertIn("<resource_bar>", members["UI/PortResourceIncomeFormat.txt"].decode("utf16"))
                # Composing with an earlier root override preserves its children.
                name = "UI/TownScreen.(WindowScreenShared).xdb"
                prior = ET.fromstring(port_ui.source_resource(game, name, edition)[0])
                ET.SubElement(prior.find("Children"), "Item", href="/UI/PreviousOverride.xdb")
                composed = port_ui.daily_income(game, edition, {name: ET.tostring(prior)})
                self.assertIn(b"PreviousOverride.xdb", composed[name])


if __name__ == "__main__":
    unittest.main()
