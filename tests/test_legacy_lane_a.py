"""Legacy hero resource identity, mod exclusion and native double-tap dispatch."""
from pathlib import Path
import sys
import tempfile
import unittest

from test_static_tls import ROOT, compile_probe
from test_touch_resbar import function

sys.path.insert(0, str(ROOT / "tools"))
import port_patches
import port_ui


class LegacyLaneATests(unittest.TestCase):
    def test_income_excludes_normalized_hero_descriptor(self):
        for name in ("UI/HeroScreen3.(WindowScreenShared).xdb",
                     "/ui/HEROSCREEN3.(WINDOWSCREENSHARED).XDB",
                     r"UI\HeroScreen3.(WindowScreenShared).xdb"):
            self.assertTrue(port_ui.income_mod_owned_window(name))
        self.assertFalse(port_ui.income_mod_owned_window("UI/TownScreen.(WindowScreenShared).xdb"))

    def test_legacy_mapped_hero_and_double_tap_sequence(self):
        for edition, table in (("vanilla", "00E13F0C"), ("hof", "00DE93D4")):
            with self.subTest(edition=edition), tempfile.TemporaryDirectory() as output:
                path, _ = port_patches.adapt_host_source(
                    ROOT / "android/host/touch_engine.c", Path(output), edition)
                source = path.read_text(encoding="utf8")
                self.assertIn("0x" + table + "u", function(source, "resource_near"))
                route = "if (event->kind == TOUCH_DOUBLE_TAP && town_stack_details(event->x, event->y, 1)) break;"
                select = "if (void_port_army_actions() && event->kind == TOUCH_TAP) {"
                self.assertLess(source.index(route), source.index(select))
                self.assertIn("town_stack_details(event->x, event->y, 0)", source)
                details = function(source, "town_stack_details")
                harness = r'''
#include <assert.h>
#include <stdint.h>
#define VLOG(...) ((void)0)
enum { SCREEN_MENU, SCREEN_TOWN, SCREEN_ADVENTURE };
typedef struct { uint32_t window; } troop_cell;
static struct { int kind,held,panning,committed,second_troop,dnd_pressed,pressed;
                uint32_t screen,dnd; } gesture;
static uint32_t table, stack_count, active_before=7;
static int idle=1,same=1,town=1,cell_valid=1,steps[16],n;
#define MEM8(a) active_before
static uint32_t read32(uint32_t p) { (void)p;return table; }
static int same_screen(void) { return same; }
static int ui_idle(void) { return idle; }
static int town_army_ready(void) { return town; }
static int troop_cell_at(float x,float y,troop_cell *c) {
    (void)x;(void)y;c->window=123;return cell_valid;
}
static int troop_count(troop_cell *c,uint32_t *nstack,uint32_t *type) {
    (void)c;*nstack=stack_count;*type=5;return 1;
}
static uint32_t logical_point(float x,float y) { (void)x;(void)y;return 1; }
static uint32_t object_method(uint32_t self,uint32_t slot) { (void)self;return slot; }
static void void_call_guest_this(uint32_t method,uint32_t self,int nargs,const uint32_t *args) {
    assert(method==0x38 && self==gesture.dnd && nargs==1);
    assert(*args==(n?active_before:1));steps[n++]=0x38;
}
static int dnd_identity(uint32_t helper) { return same && helper==gesture.dnd; }
static void dnd_point(uint32_t slot,float x,float y) { (void)x;(void)y;steps[n++]=(int)slot; }
static void ui_point_call(uint32_t s,uint32_t slot,uint32_t point,int nargs) {
    assert(s==gesture.screen && point==1 && nargs==1);steps[n++]=(int)slot;
}
static int dnd_claim_at(uint32_t h,float x,float y) { (void)h;(void)x;(void)y;return 1; }
static int dnd_held(uint32_t h) { (void)h;return 0; }
''' + details + r'''
static void reset(void) {
    gesture.kind=SCREEN_MENU;gesture.screen=1;gesture.dnd=2;
    gesture.held=gesture.panning=gesture.committed=gesture.second_troop=0;
    gesture.dnd_pressed=gesture.pressed=0;n=0;idle=same=town=cell_valid=1;
    table=HERO_TABLE;stack_count=1;
}
int main(void) {
    int expected[]={0x38,0x28,0x2C,0x20,0x1C,0x30,0x2C,0x38};
    for (unsigned c=1;c<=23;c+=22) {
        reset();stack_count=c;assert(town_stack_details(10,20,1));
        assert(n==8 && gesture.committed && !gesture.held);
        for(int i=0;i<n;++i)assert(steps[i]==expected[i]);
    }
    reset();stack_count=0;assert(!town_stack_details(10,20,1) && !n);
    reset();gesture.held=1;assert(!town_stack_details(10,20,0) && !n);
    reset();gesture.panning=1;assert(!town_stack_details(10,20,1) && !n);
    reset();gesture.second_troop=1;assert(!town_stack_details(10,20,1) && !n);
    reset();gesture.dnd_pressed=1;assert(!town_stack_details(10,20,1) && !n);
    reset();idle=0;assert(!town_stack_details(10,20,1) && !n);
    reset();same=0;assert(!town_stack_details(10,20,1) && !n);
    reset();table=0x1234;assert(!town_stack_details(10,20,1) && !n);
    reset();gesture.kind=SCREEN_TOWN;assert(town_stack_details(10,20,1));
    reset();gesture.kind=SCREEN_TOWN;gesture.held=1;assert(town_stack_details(10,20,0));
    reset();gesture.kind=SCREEN_TOWN;town=0;assert(!town_stack_details(10,20,1) && !n);
    return 0;
}
'''
                compile_probe("lane-a-double-" + edition,
                              harness.replace("HERO_TABLE", "0x" + table + "u"), {})


if __name__ == "__main__":
    unittest.main()
