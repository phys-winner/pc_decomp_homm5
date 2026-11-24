"""Exercise physical mouse ownership with the production touch and camera adapter."""
import unittest

from test_static_tls import ROOT, compile_probe
from test_touch_engine import HARNESS


CHECKS = r'''
static void mouse_move(float x,float y,int relative) {
    const void_touch_event e={.kind=TOUCH_MOUSE_MOVE,.x=x,.y=y,.dx=(float)relative,.scale=1};
    void_touch_engine_event(&e);
}
static void mouse_button(int button,int down) {
    const void_touch_event e={.kind=TOUCH_MOUSE_BUTTON,.dx=(float)button,.dy=(float)down,.scale=1};
    void_touch_engine_event(&e);
}
static void mouse_wheel(int delta) {
    const void_touch_event e={.kind=TOUCH_MOUSE_WHEEL,.dy=(float)delta,.scale=1};
    void_touch_engine_event(&e);
}
static void check_mouse(void) {
    reset_dnd();physical_buttons=physical_wheel=0;dnd_down_x=91;dnd_down_y=173;
    cursor_offset_x=.1f;cursor_offset_y=-.1f;
    mouse_move(100,200,0);mouse_button(0,1);
    assert(mouse.dragging&&gesture.active&&gesture.dnd_claim&&!physical_buttons);
    assert(gesture.start_x==100&&gesture.start_y==200);
    assert(!void_touch_engine_ready(TOUCH_MOUSE_BUTTON));
    void_touch_frame_presented();assert(void_touch_engine_ready(TOUCH_MOUSE_BUTTON));
    mouse_move(180,200,0);
    assert(gesture.panning&&gesture.dnd_pressed&&dnd_downs==1&&dnd_moves==1);
    assert(dnd_downs==1&&!gesture.held);
    mock_now_ns+=500000000ull;mouse_move(220,210,0);
    assert(gesture.held&&gesture.x==220&&gesture.y==210&&dnd_moves==2);
    mouse_button(0,0);
    assert(!mouse.dragging&&!gesture.active&&!touch_mode&&!physical_buttons&&dnd_ups==1);

    reset_dnd();dnd_down_x=91;dnd_down_y=173;
    mouse_move(100,200,0);mouse_button(0,1);mouse_move(200,200,0);
    event(TOUCH_ABORT,0,0);assert(!mouse.dragging&&dnd_cancels==1);
    mouse_button(0,0);assert(!physical_buttons);
    reset(1);mouse_move(300,300,0);mouse_button(0,1);
    assert(!mouse.dragging&&physical_buttons==1&&pointer_text.pending);
    mouse_move(310,320,0);mouse_button(0,0);assert(!physical_buttons);
    mouse_button(1,1);assert(physical_buttons==2);mouse_button(1,0);

    mouse_move(500,250,0);
    mouse_move(.4f,0,1);mouse_move(.4f,0,1);assert(physical_x==500);
    mouse_move(.4f,0,1);assert(physical_x==501);
    mouse_move(-.6f,0,1);mouse_move(-.6f,0,1);assert(physical_x==500);
    mouse_move(100000,-100000,1);assert(physical_x==1279&&physical_y==0);

    for(int kind=1;kind<=3;kind++) {
        if(kind==3)reset_town();else reset(kind);
        mouse_move(900,400,0);physical_wheel=0;
        mouse_wheel(120);assert(cameras==1&&fabsf(last_camera_scale-1.1f)<.00001f);
        assert(last_camera_kind==(kind==3?2:kind==2?1:0));
        mouse_wheel(-120);assert(cameras==2&&fabsf(last_camera_scale-1/1.1f)<.00001f);
        for(int i=0;i<40;i++)mouse_wheel(i%2?30:-30);
        assert(cameras==42&&!physical_wheel);
        force_ui=1;mouse_wheel(-120);assert(cameras==42&&physical_wheel==-120);
    }
    reset(0);physical_wheel=0;mouse_wheel(120);assert(!cameras&&physical_wheel==120);
    puts("PASS physical mouse: native clicks, exact drag coordinates, held/quick drags, abort/release, fractional motion and ordered wheel zoom on all camera kinds");
}
'''


class MouseGesturesTest(unittest.TestCase):
    def test_mouse_split_zones_use_native_orders(self):
        from test_touch_troop_split import fixture
        checks = r'''
static void check_mouse_zones(void) {
    troop_reset();mouse_move(100,400,0);mouse_button(0,1);
    assert(mouse.dragging&&gesture.dnd_claim);
    void_touch_frame_presented();mouse_move(800,80,0);void_touch_ui_pump();
    assert(split_zone.visible&&split_zone.zone==2);
    mock_now_ns+=1000000000ull;void_touch_ui_pump();
    assert(troop_commits==1&&MEM32(0xA6020)==22);
    mock_now_ns+=500000000ull;void_touch_ui_pump();
    assert(troop_commits==2&&MEM32(0xA6020)==21);
    mouse_button(0,0);assert(!mouse.dragging&&!gesture.active&&!split_zone.visible);
    troop_reset();mouse_move(100,400,0);mouse_button(0,1);
    void_touch_frame_presented();mouse_move(450,80,0);void_touch_ui_pump();
    assert(split_zone.visible&&split_zone.zone==1&&!troop_commits);
    mouse_button(0,0);assert(troop_commits==1&&MEM32(0xA6020)==12&&!gesture.active);
    puts("PASS mouse split zones: native quantity orders, 1s/0.5s timing, half on release and no stuck pickup");
}
'''
        harness = fixture().split("int main(void) {", 1)[0]
        harness += CHECKS.split("static void check_mouse(void)", 1)[0] + checks
        harness += "\nint main(void) { check_mouse_zones(); return 0; }"
        source = (ROOT / "android/host/touch_engine.c").read_text(encoding="utf8")
        for header in ("host.h", "touch.h", "input.h"):
            source = source.replace('#include "' + header + '"', '')
        compile_probe("mouse_split_zones", harness, {
            "touch_engine_actual.h": source,
            "touch.h": (ROOT / "android/host/touch.h").read_text(encoding="utf8"),
        })

    def test_production_mouse_gestures(self):
        harness = HARNESS[:HARNESS.index("int main(void) {")] + CHECKS + "\nint main(void) { check_mouse(); return 0; }"
        source = (ROOT / "android/host/touch_engine.c").read_text(encoding="utf8")
        source = source.replace('#include "host.h"', '').replace('#include "touch.h"', '')
        compile_probe("mouse_gestures", harness, {
            "touch_engine_actual.h": source,
            "input.h": (ROOT / "android/host/input.h").read_text(encoding="utf8"),
            "touch.h": (ROOT / "android/host/touch.h").read_text(encoding="utf8"),
            "touch_combat.h": (ROOT / "android/host/touch_combat.h").read_text(encoding="utf8"),
            "touch_combat_query.inc": (ROOT / "android/host/touch_combat_query.inc").read_text(encoding="utf8"),
        })


if __name__ == "__main__":
    unittest.main()
