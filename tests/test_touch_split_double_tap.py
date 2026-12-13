"""Keep ToE stack double taps out of split-button selection; share legacy dispatch."""
import sys
import unittest

from test_static_tls import ROOT, compile_probe
from test_touch_army import army_fixture

sys.path.insert(0, str(ROOT / "tools"))
import port_patches


class TouchSplitDoubleTapTest(unittest.TestCase):
    def test_hero_panel_double_tap_replays_native_selection(self):
        source = (ROOT / "android/host/touch_engine.c").read_text(encoding="utf8")
        for header in ("host.h", "touch.h", "input.h"):
            source = source.replace('#include "' + header + '"', '')
        harness = army_fixture().replace('int main(void){army_tests();return 0;}', '')
        harness += r'''
int main(void) {
    for (unsigned count=1;count<=23;count+=22) {
        army_reset(1);army_set(0,0,5,count);army_actions_enabled=1;
        /* Valid CWindow placement for the Android action bar, as in army_tests. */
        MEM32(0xAD608)=0xD8000;MEM8(0xD8000)=0x8B;MEM8(0xD8001)=0x81;
        MEM32(0xD8002)=0xF0;MEM8(0xD8006)=0xC3;
        for(unsigned r=0;r<2;++r)for(unsigned i=0;i<7;++i) {
            uint32_t w=0x80000+r*0x1000+i*0x100-0xF8,p=0xD0000+r*0x1000+i*0x100;
            MEM32(w)=0xAD600;MEM32(w+0xF0)=p;MEM8(p+0x70)=1;MEMF(p+0xA4)=MEMF(p+0xA8)=64;
            MEMF(w+0x64)=70.0f+64*i;MEMF(w+0x68)=320.0f+64*r;
        }
        /* Count-one stacks do not offer the split bar; count-many selection swallowed tap one. */
        if (count>1) { event(TOUCH_TAP,100,400);event(TOUCH_END,100,400); }
        assert(gesture.kind==SCREEN_MENU && !dnd_doubles && !dnd_downs && !dnd_ups);
        assert((army_selection.cell.window!=0)==(count>1));
        event(TOUCH_BEGIN,100,400);event(TOUCH_DOUBLE_TAP,100,400);event(TOUCH_END,100,400);
        assert(doubles==1 && dnd_doubles==1 && dnd_downs==1 && dnd_ups==2 && dnd_pickups==1);
        assert(!army_selection.cell.window && !army_sent && !army_pending && !army_batch.mode);
        assert(army_count(0,0)==count);
    }
    army_reset(1);army_actions_enabled=1;army_set(0,0,5,0);
    assert(!town_stack_details(100,400,1) && !dnd_doubles && !dnd_downs);
    army_reset(1);gesture.held=1;
    assert(!town_stack_details(100,400,0) && !dnd_doubles && !dnd_downs);
    army_reset(1);gesture.panning=1;
    assert(!town_stack_details(100,400,1) && !dnd_doubles && !dnd_downs);
    army_reset(1);gesture.second_troop=1;
    assert(!town_stack_details(100,400,1) && !dnd_doubles && !dnd_downs);
    army_reset(1);troop_overlay=1;
    assert(!town_stack_details(100,400,1) && !dnd_doubles && !dnd_downs);
    army_reset(1);MEM32(0x4000)=0xE35800;
    assert(!town_stack_details(100,400,1) && !dnd_doubles && !dnd_downs);
    puts("PASS hero army details: native UI/DnD double, count one/many, no army order, hold/drag/modal/type guards");
    return 0;
}
'''
        compile_probe("split-double-tap-hero", harness, {
            "touch_engine_actual.h": source,
            "touch.h": (ROOT / "android/host/touch.h").read_text(),
        })

    def test_toe_double_tap_precedes_single_tap_selection(self):
        source = (ROOT / "android/host/touch_engine.c").read_bytes()
        source = port_patches.legacy_ui_branch(source, False).decode("utf8")
        route = "if (event->kind == TOUCH_DOUBLE_TAP && town_stack_details(event->x, event->y, 1)) break;"
        selection = "if (void_port_army_actions() && event->kind == TOUCH_TAP) {"
        self.assertIn(route, source)
        self.assertIn(selection, source)
        self.assertLess(source.index(route), source.index(selection))
        self.assertIn("static int town_stack_details(float x, float y, int explicit_double)", source)
        self.assertIn("(!gesture.held && !explicit_double)", source)
        self.assertIn("town_stack_details(event->x, event->y, 0)", source)
        self.assertIn("ui_point_call(gesture.screen, 0x20, point, 1)", source)
        self.assertIn("dnd_point(0x30, x, y)", source)
        self.assertNotIn("event->kind==TOUCH_TAP || gesture.kind==SCREEN_TOWN", source)

    def test_legacy_adapters_use_explicit_double_tap(self):
        original = ROOT / "android/host/touch_engine.c"
        for edition in ("vanilla", "hof"):
            with self.subTest(edition=edition):
                path, _ = port_patches.adapt_host_source(original,
                    ROOT / "build/tests" / ("split-double-tap-" + edition), edition)
                source = path.read_text(encoding="utf8")
                self.assertIn("if (void_port_army_actions() && event->kind == TOUCH_TAP) {", source)
                self.assertIn("static int town_stack_details(float x, float y, int explicit_double)", source)
                self.assertIn("(!gesture.held && !explicit_double)", source)
                self.assertIn("town_stack_details(event->x, event->y, 0)", source)
                self.assertIn("town_stack_details(event->x, event->y, 1)", source)
                hero = "00E13F0C" if edition == "vanilla" else "00DE93D4"
                self.assertIn("read32(gesture.screen) == 0x" + hero + "u", source)


if __name__ == "__main__":
    unittest.main()
