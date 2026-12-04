"""Exercise menu UI preloading without an adventure screen or local player."""
from pathlib import Path
import unittest
if __package__:
    from .test_town_preload import HARNESS, ROOT, compile_probe
else:
    from test_town_preload import HARNESS, ROOT, compile_probe


class TownMenuPreloadTest(unittest.TestCase):
    def test_menu_queue(self):
        source = (ROOT / "android/host/town_preload.c").read_text()
        harness = HARNESS.replace("int main(void) {", "static int map_probe_main(void) {")
        harness += r"""
int main(void) {
    assert(map_probe_main() == 0);
    original_finished = 1;
    MEM32(0xFE719C) = 0;
    local_player = 0;
    ui_loaded = 0;
    disabled = 1;
    unsigned before = gets;
    void_town_preload_menu_frame();
    assert(gets == before && !menu_work.out);
    disabled = 0; menu_attempted = 0;
    pending_rounds = 5;
    memset(root_calls, 0, sizeof root_calls);
    void_regs saved = machine;
    void_town_preload_menu_frame();
    assert(menu_work.out && menu_work.count == 2 && !ui_loaded);
    assert(gets - before <= 4 && !memcmp(&saved, &machine, sizeof machine));
    for (unsigned i = 0; i < 10 && menu_work.out; ++i) {
        void_town_preload_menu_frame();
        assert(!memcmp(&saved, &machine, sizeof machine));
    }
    assert(ui_loaded == 3 && !menu_work.out && last_ui == 2 && !last_arenas);
    assert(!strcmp(last_trigger, "main-menu") && allocs == frees);
    before = gets;
    void_town_preload_menu_frame();
    assert(gets == before);
    menu_attempted = 0; ui_loaded = 0;
    pending_rounds = 100000;
    void_town_preload_menu_frame();
    assert(menu_work.out);
    before = gets;
    MEM32(0x103FFE4) = 0;
    void_town_preload_menu_frame();
    assert(gets == before && !menu_work.out && allocs == frees);
    puts("PASS menu UI queue: no map/player, cooperative budget, kill switch, DB guard, state and allocations");
    return 0;
}
"""
        compile_probe("town_menu_preload", harness, {
            "preload_under_test.h": source.replace('#include "host.h"', '')})

    def test_all_menu_modes(self):
        source = (ROOT / "android/host/main_menu.c").read_text()
        tick = source[source.index("void void_menu_scene_tick"):]
        self.assertLess(tick.index("void_town_preload_menu_frame();"),
                        tick.index("menu.mode != MENU_LOADING"))
