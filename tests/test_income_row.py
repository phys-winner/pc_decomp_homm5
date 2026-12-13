"""Native income presentation, edition gating and generated resource integration."""
import json
import os
import re
import struct
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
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
    def test_vanilla_hero_preview_uses_live_owner_and_fails_closed(self):
        source = ROOT / "android/host/touch_engine.c"
        with tempfile.TemporaryDirectory() as output:
            adapted, _ = port_patches.adapt_host_source(source, Path(output), "vanilla")
            preview = function(adapted.read_text(encoding="utf8"), "income_preview")
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#define VLOG(...) ((void)0)
static unsigned char memory[0x20000], snapshot[0x10000];
#define GPTR(a) (memory+(a))
#define MEM32(a) (*(uint32_t *)GPTR(a))
enum { SCREEN_MENU, SCREEN_ADVENTURE, SCREEN_COMBAT, SCREEN_TOWN };
enum { SCREEN=0x200, CONTROL=0x1000, WORLD=0x2000, PLAYER=0x3000,
       HERO=0x4000, OTHER=0x4100, FLOOR=0x5000, OBJECT=0x6000,
       VECTOR=0x8000, HEROES=0x8100, FLOORS=0x8200, FLAGGED=0x8300,
       OBJECTS=0x8400, BUFFER=0x10000 };
static struct { uint32_t screen, controller; int kind; } gesture;
static int live=1, allocated, freed, calls, calculations, fail_alloc, missing;
static int change_hero, change_screen, change_world, change_player, start_exchange;
static uint32_t hero_owner=PLAYER, unreadable;
static int void_vm_readable(uint32_t p, uint32_t n) {
    return p && p!=unreadable && (uint64_t)p+n<=sizeof memory;
}
static uint32_t read32(uint32_t p) {return void_vm_readable(p,4)?MEM32(p):0;}
static int same_screen(void) {return live;}
static uint32_t object_method(uint32_t p, unsigned slot) {
    if(missing && p==(uint32_t)missing)return 0;
    if(p==WORLD && slot==0x64)return 1;
    if(p==PLAYER && slot==0xC0)return 2;
    if((p==HERO || p==OTHER) && slot==0)return 3;
    if((p==HERO || p==OTHER) && slot==0x138)return 4;
    if(p==FLOOR && slot==0x28)return 5;
    if(p==OBJECT && slot==0)return 6;
    if(p==OBJECT && slot==0x70)return 7;
    if(p==OBJECT && slot==0x10)return 8;
    return 0;
}
static uint32_t virtual_base(uint32_t p,unsigned slot){assert(p==OBJECT && slot==8);return p;}
static uint32_t void_galloc(unsigned n){assert(n==0x400);if(fail_alloc)return 0;++allocated;return BUFFER;}
static void void_gfree(uint32_t p){assert(p==BUFFER);++freed;}
static uint32_t void_call_guest_this(uint32_t method,uint32_t self,int n,const uint32_t *args) {
    ++calls;
    switch(method) {
    case 1: assert(self==WORLD && n==1 && *args==5);return PLAYER;
    case 2: assert(self==PLAYER && !n);return VECTOR;
    case 3: assert((self==HERO || self==OTHER) && !n);return hero_owner;
    case 4:
        assert((self==HERO || self==OTHER) && n==4 && args[0]==BUFFER && args[1]==1 && args[2]==BUFFER+32);
        assert(args[3]==MEM32(WORLD+0x58));
        ++calculations;MEM32(BUFFER+24)=250;
        if(change_hero)MEM32(SCREEN+0x1A8)=OTHER;
        if(change_screen)live=0;
        if(change_world)MEM32(SCREEN+0x19C)=WORLD+0x100;
        if(change_player)MEM32(SCREEN+0x700)=PLAYER+0x100;
        if(start_exchange)MEM32(SCREEN+0x1AC)=OTHER;
        return BUFFER;
    case 5: assert(self==FLOOR && !n);return FLAGGED;
    case 6: assert(self==OBJECT && !n);return 5;
    case 7: assert(self==OBJECT && !n);return 0;
    case 8:
        assert(self==OBJECT && n==5 && args[0]==BUFFER && args[1]==1 && args[2]==BUFFER+32 && !args[3]);
        assert(args[4]==MEM32(WORLD+0x58));++calculations;MEM32(BUFFER+24)=500;return BUFFER;
    }
    assert(0);return 0;
}
''' + preview + r'''
static int32_t result[7];
static void setup(void) {
    memset(memory,0,sizeof memory);live=1;allocated=freed=calls=calculations=0;
    fail_alloc=missing=change_hero=change_screen=change_world=change_player=start_exchange=0;
    hero_owner=PLAYER;unreadable=0;
    gesture.screen=SCREEN;gesture.controller=CONTROL;gesture.kind=SCREEN_MENU;
    MEM32(SCREEN)=0x00E13F0Cu;
    MEM32(SCREEN+0x19C)=MEM32(CONTROL+0x10)=MEM32(SCREEN+0x214)=WORLD;
    MEM32(SCREEN+0x700)=MEM32(CONTROL+0x34)=MEM32(SCREEN+0x218)=PLAYER;
    MEM32(SCREEN+0x1A8)=HERO;
    MEM32(VECTOR)=HEROES;MEM32(VECTOR+4)=HEROES+4;MEM32(HEROES)=HERO;
    MEM32(WORLD+0x30)=FLOORS;MEM32(WORLD+0x34)=FLOORS+4;MEM32(FLOORS)=FLOOR;
    MEM32(FLAGGED)=OBJECTS;MEM32(FLAGGED+4)=OBJECTS+4;MEM32(OBJECTS)=OBJECT;
    for(unsigned i=0;i<7;++i)result[i]=-123;
}
static void reject(void) {
    assert(!income_preview(result));assert(allocated==freed);
    for(unsigned i=0;i<7;++i)assert(result[i]==-123);
}
int main(void) {
    setup();memcpy(snapshot,memory,sizeof snapshot);
    assert(income_preview(result) && result[6]==750 && calculations==2 && allocated==freed);
    for(unsigned i=0;i<6;++i)assert(!result[i]);
    assert(!memcmp(snapshot,memory,sizeof snapshot)); /* only scratch memory changed */
    setup();MEM32(SCREEN+0x1A8)=MEM32(HEROES)=OTHER;assert(income_preview(result) && result[6]==750);
    setup();gesture.controller=0;assert(income_preview(result) && result[6]==750);
    setup();MEM32(WORLD+0x58)=59;assert(income_preview(result) && result[6]==1250);
    setup();MEM32(SCREEN+0x1AC)=OTHER;reject();assert(!calls);
    setup();hero_owner=PLAYER+0x100;reject();assert(calls==1 && !calculations);
    setup();hero_owner=0;reject();assert(!calculations);
    setup();MEM32(HEROES)=OTHER;reject();assert(!calculations);
    setup();MEM32(SCREEN+0x1A8)=0;reject();assert(!calls);
    setup();MEM32(SCREEN)=0x12345678;reject();assert(!calls);
    setup();gesture.kind=SCREEN_COMBAT;reject();assert(!calls);
    setup();live=0;reject();assert(!calls);
    setup();unreadable=SCREEN;reject();assert(!calls);
    setup();unreadable=HEROES;reject();assert(!calculations);
    setup();MEM32(VECTOR+4)=HEROES+3;reject();assert(!calculations);
    setup();MEM32(VECTOR+4)=HEROES+4097*4;reject();assert(!calculations);
    setup();MEM32(SCREEN+0x19C)=0;reject();assert(!calculations);
    setup();missing=HERO;reject();assert(!calls);
    setup();missing=WORLD;reject();assert(!calculations);
    setup();missing=PLAYER;reject();assert(!calculations);
    setup();fail_alloc=1;reject();assert(!calculations);
    setup();missing=FLOOR;reject();assert(allocated==1 && freed==1);
    setup();change_hero=1;reject();
    setup();change_screen=1;reject();
    setup();change_world=1;reject();
    setup();change_player=1;reject();
    setup();start_exchange=1;reject();
    for(int kind=SCREEN_ADVENTURE;kind<=SCREEN_TOWN;kind+=2) {
        setup();gesture.kind=kind;assert(income_preview(result) && result[6]==750);
    }
    return 0;
}
'''
        compile_probe("income-hero-preview-vanilla", harness, {})

    def test_preview_contract_seam_and_other_editions_keep_native_payload(self):
        source = ROOT / "android/host/touch_engine.c"
        raw = source.read_bytes().replace(b"\r\n", b"\n")
        anchor = "static const unsigned income_preview_offsets[] = {0, 0, 0, 0, 0, 0, 0, 0};"
        self.assertEqual(raw.count(anchor.encode()), 1)
        contract = port_patches.load_contract("vanilla")
        patches = contract["layout_patches"]["android/host/touch_engine.c"]
        seam = [p for p in patches if p["old"] == anchor]
        self.assertEqual(len(seam), 1)
        self.assertEqual(seam[0]["count"], 1)
        self.assertIn("0x19C, 0x700, 0x1A8, 0x1AC", seam[0]["new"])
        active = port_patches.legacy_ui_branch(raw, True)
        for changed in (active.replace(anchor.encode(), b""), active + anchor.encode()):
            with self.assertRaisesRegex(ValueError, "native layout anchor changed"):
                port_patches._layout_blocks(changed, contract, "android/host/touch_engine.c", "vanilla")
        toe = port_patches.legacy_ui_branch(raw, False).decode()
        self.assertNotIn("static int income_preview(", toe)
        self.assertIn("#if defined(HOMM5_EDITION) && defined(HOMM5_LEGACY_UI)",
                      function(toe, "income_present"))
        with tempfile.TemporaryDirectory() as output:
            adapted, _ = port_patches.adapt_host_source(source, Path(output), "hof")
            hof = adapted.read_text(encoding="utf8")
        preview = function(hof, "income_preview")
        self.assertIn(anchor, preview)
        # Execute HoF's real function with all screens. Its zero-offset guard
        # must return before even querying the screen, allocating or calling guest code.
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#define VLOG(...) ((void)0)
#define GPTR(p) ((void *)(uintptr_t)(p))
#define MEM32(p) (*(uint32_t *)GPTR(p))
enum { SCREEN_MENU, SCREEN_ADVENTURE, SCREEN_COMBAT, SCREEN_TOWN };
static struct {uint32_t screen,controller;int kind;} gesture;
static uint32_t read32(uint32_t p){assert(0);return p;}
static int same_screen(void){assert(0);return 0;}
static int void_vm_readable(uint32_t p,unsigned n){(void)p;(void)n;assert(0);return 0;}
static uint32_t object_method(uint32_t p,unsigned n){(void)p;(void)n;assert(0);return 0;}
static uint32_t virtual_base(uint32_t p,unsigned n){(void)p;(void)n;assert(0);return 0;}
static uint32_t void_galloc(unsigned n){(void)n;assert(0);return 0;}
static void void_gfree(uint32_t p){(void)p;assert(0);}
static uint32_t void_call_guest_this(uint32_t a,uint32_t s,int n,const uint32_t *v){
    (void)a;(void)s;(void)n;(void)v;assert(0);return 0;
}
''' + preview + r'''
int main(void){
    int32_t values[7]={1,2,3,4,5,6,7};
    for(int kind=SCREEN_MENU;kind<=SCREEN_TOWN;++kind){
        gesture.kind=kind;assert(!income_preview(values));
        for(unsigned i=0;i<7;++i)assert(values[i]==(int32_t)i+1);
    }
    return 0;
}
'''
        compile_probe("income-hof-native-payload", harness, {})

    def test_resource_gate_accepts_all_hero_and_existing_screens(self):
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
                          harness.replace("HERO_ALLOWED", "1"), {})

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
        with tempfile.TemporaryDirectory() as output:
            # A previous transform must not put a whole hero descriptor back in the ZIP.
            with patch.object(port_ui, "scenario_selection", return_value={name: b"<prior/>"}):
                path, _ = port_ui.build_port_ui_override(Path(output), game, "toe")
            with zipfile.ZipFile(path) as archive:
                self.assertNotIn(name, archive.namelist())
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

    def test_hero_sibling_frame_and_text_geometry_all_editions(self):
        # Execute the real presenter/layout against the original HERO geometry.
        # WindowSimple's render pushes its rectangle around its entire subtree:
        # model that ancestor intersection, including each text's own rectangle.
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#define VLOG(...) ((void)0)
static unsigned char memory[0x1100000];
#define GPTR(a) (memory+(a))
#define MEM32(a) (*(uint32_t *)GPTR(a))
#define MEMF(a) (*(float *)GPTR(a))
enum { SCREEN_MENU, SCREEN_ADVENTURE, SCREEN_COMBAT, SCREEN_TOWN };
enum { SCREEN=0x100, ROOT_WINDOW=0x1000, BAR=0x1800, NESTED=0x2000, ROW=0x2800 };
static struct { uint32_t screen,root,controller; int kind; } gesture;
static struct { uint32_t window,bar,screen,root,controller; uint64_t until; } income_row;
typedef int void_regs;
static int registers=123, attached, creates, fail_create, nested_available, shown, updates;
static float resource_x,resource_y;
static uint32_t allocated=0xC000;
static const char *fixture_names[]={"Label","Wood","Ore","Mercury","Crystal","Sulfur","Gem","Gold"};
static uint32_t read32(uint32_t a){assert(a+4<=sizeof memory);return MEM32(a);}
static int void_vm_readable(uint32_t a,uint32_t size){return a && a+size<=sizeof memory;}
static uint32_t window_placement(uint32_t w){return w?w+0x200:0;}
static void void_regs_save(void_regs *r){*r=registers;}
static void void_regs_load(const void_regs *r){registers=*r;}
static int same_screen(void){registers=99;return 1;}
static int void_dispatch_find(uint32_t a){assert(a==0x00B29560u);return 1;}
static void void_log(const char *format,...){assert(format);registers=99;}
static uint64_t void_perf_now_ns(void){return 100;}
static void income_hide(void){income_row.window=0;shown=0;registers=99;}
static uint32_t resource_cell_at(float x,float y){(void)x;(void)y;return 0x4000;}
static int choice_named(uint32_t w,const char *s){return w==BAR&&!strcmp(s,"resource-bar");}
static uint32_t choice_child(uint32_t w,const char *s){
    if(w==ROOT_WINDOW){assert(!strcmp(s,"PortDailyIncome"));return attached?ROW:0;}
    if(w==BAR){
        for(unsigned i=1;i<8;++i)if(!strcmp(s,fixture_names[i]))return 0x4000+(i-1)*0x400;
        return 0;
    }
    assert(w==ROW||w==NESTED);
    for(unsigned i=0;i<8;++i)if(!strcmp(s,fixture_names[i]))return (w==ROW?0x7000:0x9000)+i*0x400;
    return 0;
}
static uint32_t income_find(uint32_t w){assert(w==ROOT_WINDOW);return nested_available?NESTED:0;}
static void income_diagnose(uint32_t w){assert(w==BAR);}
/* The existing creator's tested attachment ABI is unchanged. This spy models
   its successful hidden sibling and its failure, without reparenting NESTED. */
static uint32_t income_create_map_row(uint32_t root,uint32_t bar){
    assert(root==ROOT_WINDOW&&bar==BAR);++creates;registers=99;
    if(fail_create)return 0;
    attached=1;MEM32(ROW+0x28)=read32(BAR+0x28);return ROW;
}
static int income_visibility(uint32_t w,uint32_t show){assert(w==ROW);shown=(int)show;return 1;}
static int void_android_resource_income_label(uint16_t *text,unsigned n){
    const char *caption="Income per day";unsigned length=(unsigned)strlen(caption);assert(n>length);
    for(unsigned i=0;i<length;++i)text[i]=(uint16_t)caption[i];return (int)length;
}
static uint32_t void_galloc(unsigned size){uint32_t p=allocated;allocated+=(size+15)&~15u;return p;}
static void void_gfree(uint32_t p){assert(p>=0xC000);}
static uint32_t virtual_base(uint32_t w,unsigned slot){assert(slot==8);return w;}
static uint32_t object_method(uint32_t w,unsigned slot){
    assert(w>=0x7000&&w<=0x8C00&&(slot==0||slot==4));return slot?0x00A769D0u:1;
}
static uint32_t void_call_guest(uint32_t a,int count,const uint32_t *args,int pops){
    assert(a==0x00D119FCu&&count==5&&!pops);return args[0];
}
static void native_layout(uint32_t w,const float frame[4]){
    uint32_t p=window_placement(w);assert(frame[2]>frame[0]&&frame[3]>frame[1]);
    MEMF(w+0x64)=frame[0]+MEMF(p+0x88);MEMF(w+0x68)=frame[1]+MEMF(p+0x8C);
    float own[4]={MEMF(w+0x64),MEMF(w+0x68),MEMF(w+0x64)+MEMF(p+0xA4),MEMF(w+0x68)+MEMF(p+0xA8)};
    if(w==ROW||w==NESTED)for(unsigned i=0;i<8;++i)native_layout(choice_child(w,fixture_names[i]),own);
}
static void void_call_guest_this(uint32_t a,uint32_t w,int count,const uint32_t *args){
    registers=99;
    if(a==0x00A50560u){assert(count==1);native_layout(w,(const float *)GPTR(args[0]));return;}
    assert(a==0x00B29560u&&count==2&&w>=0x7000&&w<=0x8C00);++updates;
}
static int income_place(uint32_t w,float x,float y,float width,float height){
    assert(w==ROW||w==NESTED||(w>=0x7000&&w<=0xAC00));assert(width>0&&height>0);
    uint32_t p=window_placement(w);MEMF(p+0x88)=x;MEMF(p+0x8C)=y;
    MEMF(p+0xA4)=width;MEMF(p+0xA8)=height;return 1;
}
/* ACTUAL */
static void rectangle(uint32_t w,float r[4]){
    uint32_t p=window_placement(w);r[0]=MEMF(w+0x64);r[1]=MEMF(w+0x68);
    r[2]=r[0]+MEMF(p+0xA4);r[3]=r[1]+MEMF(p+0xA8);
}
static void clipped(uint32_t w,float r[4]){
    rectangle(w,r);
    for(uint32_t parent=read32(w+0x28);parent;parent=read32(parent+0x28)){
        float p[4];rectangle(parent,p);
        r[0]=fmaxf(r[0],p[0]);r[1]=fmaxf(r[1],p[1]);
        r[2]=fminf(r[2],p[2]);r[3]=fminf(r[3],p[3]);
    }
}
static void full(uint32_t w,float pixel_scale){
    float own[4],clip[4];rectangle(w,own);clipped(w,clip);
    for(unsigned i=0;i<4;++i)assert(fabsf(pixel_scale*(own[i]-clip[i]))<0.01f);
}
static void setup(float root_x,float root_y,float bar_height){
    memset(memory,0,sizeof memory);memset(&income_row,0,sizeof income_row);
    gesture.screen=SCREEN;gesture.root=ROOT_WINDOW;gesture.kind=SCREEN_MENU;
    MEM32(SCREEN)=0x00E3584Cu;MEM32(SCREEN+0xA0)=MEM32(SCREEN+0x98)=ROOT_WINDOW;
    MEMF(ROOT_WINDOW+0x64)=root_x;MEMF(ROOT_WINDOW+0x68)=root_y;
    MEMF(window_placement(ROOT_WINDOW)+0xA4)=1024;MEMF(window_placement(ROOT_WINDOW)+0xA8)=768;
    MEM32(BAR+0x28)=ROOT_WINDOW;MEMF(BAR+0x64)=root_x+202.5f;MEMF(BAR+0x68)=root_y+4;
    MEMF(window_placement(BAR)+0xA4)=697;MEMF(window_placement(BAR)+0xA8)=bar_height;
    MEM32(NESTED+0x28)=BAR;MEM32(ROW+0x28)=ROOT_WINDOW;
    for(unsigned i=0;i<7;++i){
        uint32_t w=0x4000+i*0x400,p=window_placement(w);MEM32(w+0x28)=BAR;
        MEMF(w+0x64)=MEMF(BAR+0x64)+82.0f*(float)(i+1);MEMF(w+0x68)=root_y+16;
        MEMF(p+0xA4)=i==6?84.0f:57.0f;MEMF(p+0xA8)=22;
    }
    for(unsigned i=0;i<8;++i){MEM32(0x7000+i*0x400+0x28)=ROW;MEM32(0x9000+i*0x400+0x28)=NESTED;}
    attached=creates=fail_create=shown=updates=0;nested_available=1;registers=123;
}
int main(void){
    const int32_t values[7]={0,1,-1,20,3,7,500};
    for(int requested=100;requested<=200;requested+=100){
        /* The 768-high HERO page fits at native logical scale for both requests.
           Also vary the inset origin; income_layout must follow the live cells. */
        setup(requested==100?341.5f:376.5f,requested==100?0.0f:12.0f,BAR_HEIGHT);
        unsigned char bar_before[0x400],stocks_before[0x1C00],root_before[0x400];
        memcpy(bar_before,GPTR(BAR),sizeof bar_before);memcpy(stocks_before,GPTR(0x4000),sizeof stocks_before);
        memcpy(root_before,GPTR(ROOT_WINDOW),sizeof root_before);
        assert(income_layout(NESTED,BAR));
        float clip[4];clipped(NESTED,clip);assert(clip[3]-clip[1]==BAR_HEIGHT-41.0f);
        assert(clip[3]-clip[1]<24); /* The old parent reproduces clipping. */
        registers=123; /* The direct negative layout ran outside the presenter scope. */
        assert(income_present(values)&&shown&&creates==1&&attached&&registers==123&&updates==8);
        assert(income_row.window==ROW&&read32(NESTED+0x28)==BAR);
        assert(MEMF(ROW+0x68)==MEMF(ROOT_WINDOW+0x68)+45);
        assert(MEMF(window_placement(ROW)+0xA8)==24);
        for(int scale=1;scale<=2;++scale){
            full(ROW,(float)scale);
            for(unsigned i=0;i<8;++i){
                uint32_t w=choice_child(ROW,fixture_names[i]);full(w,(float)scale);
                assert(MEMF(w+0x68)==MEMF(ROW+0x68)+2&&MEMF(window_placement(w)+0xA8)==20);
                if(i)assert(MEMF(w+0x64)==MEMF(0x4000+(i-1)*0x400+0x64));
            }
        }
        assert(income_present(values)&&shown&&creates==1&&registers==123); /* Reuse. */
        assert(income_layout(ROW,BAR)&&creates==1); /* Visible-row relayout. */
        assert(!memcmp(bar_before,GPTR(BAR),sizeof bar_before));
        assert(!memcmp(stocks_before,GPTR(0x4000),sizeof stocks_before));
        assert(!memcmp(root_before,GPTR(ROOT_WINDOW),sizeof root_before));
        /* A HERO mod without the nested XML row still gets a sibling. */
        attached=0;nested_available=0;assert(income_present(values)&&shown&&creates==2);
        /* Failure must not reveal the clipped XML row. */
        attached=0;nested_available=1;fail_create=1;
        assert(!income_present(values)&&!shown&&creates==3&&registers==123);
    }
    for(int kind=SCREEN_ADVENTURE;kind<=SCREEN_TOWN;kind+=2){
        setup(0,0,BAR_HEIGHT);gesture.kind=kind;MEM32(SCREEN)=0;attached=1;
        assert(income_present(values)&&shown&&!creates&&registers==123);full(ROW,1);
    }
    puts("PASS HERO frame/text, UI100/200, inset origins, reuse/failure, map/town unchanged");return 0;
}
'''
        path = ROOT / "android/host/touch_engine.c"
        for edition, bar_height in (("toe", 52), ("vanilla", 52), ("hof", 44)):
            with self.subTest(edition=edition), tempfile.TemporaryDirectory() as output:
                adapted, _ = port_patches.adapt_host_source(path, Path(output), edition)
                source = adapted.read_text(encoding="utf8")
                start = source.index("static float income_label_width(")
                width = source[start:source.index("\n}", start) + 2]
                actual = width + "\n" + "\n".join(function(source, name) for name in
                                                     ("income_layout", "income_present"))
                addresses = port_patches.load_contract(edition).get("addresses", {})
                probe = re.sub(r"0x([0-9A-Fa-f]{6,8})(?![0-9A-Fa-f])",
                               lambda m: "0x" + addresses.get(m[1].upper().zfill(8), m[1]), harness)
                probe = probe.replace("BAR_HEIGHT", str(bar_height))
                compile_probe("income-hero-geometry-" + edition, probe.replace("/* ACTUAL */", actual), {})
                if edition == "toe":
                    # Prove this fixture detects the old nested-row selection.
                    branch = ("    if (read32(gesture.screen) == 0x00E3584Cu &&\n"
                              "        (!row || read32(row + 0x28) == bar))\n"
                              "        row = income_create_map_row(gesture.root, bar);\n")
                    self.assertEqual(actual.count(branch), 1)
                    with self.assertRaisesRegex(AssertionError, "Assertion failed"):
                        compile_probe("income-hero-geometry-old-parent",
                                      probe.replace("/* ACTUAL */", actual.replace(branch, "")), {})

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
                self.assertNotIn("UI/HeroScreen3.(WindowScreenShared).xdb", entry_dates)
                self.assertNotIn("UI/HeroScreen3.(WindowScreenShared).xdb", members)
                row = ET.fromstring(members["UI/PortDailyIncome.(WindowSimple).xdb"])
                self.assertEqual(row.findtext("Visible"), "false")
                self.assertEqual(row.findtext("Placement/Position/First/y"), "36")
                shared = ET.fromstring(members["UI/PortDailyIncome.(WindowSimpleShared).xdb"])
                self.assertEqual(len(shared.findall("Children/Item")), 8)
                # Bind the executed HERO fixture to the original archive geometry.
                hero = ET.fromstring(port_ui.source_resource(
                    game, "UI/HeroScreen3.(WindowScreenShared).xdb", edition)[0])
                self.assertTrue(any("ResourceBar/resource-bar.(WindowSimple).xdb" in item.get("href", "")
                                    for item in hero.findall("Children/Item")))
                self.assertEqual(hero.findtext("Placement/Size/First/y"), "768")
                bar = ET.fromstring(port_ui.source_resource(
                    game, "UI/ResourceBar/resource-bar.(WindowSimple).xdb", edition)[0])
                self.assertIn("resource-bar-heavy", bar.find("Shared").get("href"))
                self.assertEqual(bar.findtext("Placement/Position/First/y"), "4")
                heavy = ET.fromstring(members["UI/ResourceBar/resource-bar-heavy.(WindowSimpleShared).xdb"])
                self.assertEqual(heavy.findtext("Placement/Size/First/y"), "44" if edition == "hof" else "52")
                self.assertEqual(sum("PortDailyIncome." in item.get("href", "")
                                     for item in heavy.findall("Children/Item")), 1)
                stock = ET.fromstring(port_ui.source_resource(
                    game, "UI/ResourceBar/resource-bar_(2)/wood-text.(WindowStaticText).xdb", edition)[0])
                stock_style = ET.fromstring(port_ui.source_resource(
                    game, "UI/ResourceBar/res-other.(WindowStaticTextShared).xdb", edition)[0])
                self.assertEqual(stock.findtext("Placement/Position/First/y"), "12")
                self.assertEqual(stock_style.findtext("Placement/Size/First/y"), "22")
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
