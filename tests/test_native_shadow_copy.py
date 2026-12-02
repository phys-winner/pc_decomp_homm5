"""Scene-data copies must not use alpha-aware UI/transition texture kernels."""
import re
import unittest

from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe
import test_spatial_filters as spatial


class NativeShadowCopyTest(unittest.TestCase):
    def test_only_display_colour_passes_enable_ui_and_transition_filters(self):
        draw = (ROOT / 'android/render/h5r_draw.c').read_text()
        blur = (ROOT / 'android/render/h5r_blur.c').read_text()
        self.assertIn('d3d_gl_ui_quads_drawing() && h5r_ui_color_pass(d)',
                      function(draw, 'void h5r_draw_primitive('))
        guard = re.search(r'if \(!xt_on\(\).*?\{ h5r_xt_flush\(d\); return; \}',
                          function(blur, 'void h5r_xt_draw(')).group()
        harness = r'''
#include <assert.h>
#include <stddef.h>
typedef struct { int unused; } h5r_surface;
typedef struct { h5r_surface *rt[4], *backbuffer; } h5r_device;
static h5r_surface *adopted;
static int ui = 1, blur_on = 1, flushed, admitted;
static void *h5r_xt_target(h5r_device *d, h5r_surface *s) {
    (void)d; return blur_on && s == adopted ? s : NULL;
}
static int xt_on(void) { return blur_on; }
static int d3d_gl_ui_quads_drawing(void) { return ui; }
static void h5r_xt_flush(h5r_device *d) { (void)d; ++flushed; }
/* CLASSIFY */
static void transition(h5r_device *d) { /* GUARD */ ++admitted; }
int main(void) {
    h5r_surface screen, shadow, reflection, battle;
    h5r_device d = { { &screen }, &screen };
    assert(h5r_ui_color_pass(&d)); transition(&d); assert(admitted == 1);
    d.rt[0] = &shadow;
    assert(!h5r_ui_color_pass(&d)); transition(&d); assert(admitted == 1 && flushed == 1);
    d.rt[0] = &reflection;
    assert(!h5r_ui_color_pass(&d)); transition(&d); assert(admitted == 1 && flushed == 2);
    adopted = &battle; d.rt[0] = &battle;
    assert(h5r_ui_color_pass(&d)); transition(&d); assert(admitted == 2);
    blur_on = 0;
    assert(!h5r_ui_color_pass(&d)); transition(&d); assert(flushed == 3);
    d.rt[0] = &screen; ui = 0; blur_on = 1;
    transition(&d); assert(admitted == 2 && flushed == 4);
    d.rt[0] = NULL; assert(!h5r_ui_color_pass(&d));
    return 0;
}
'''
        compile_probe('native_shadow_copy_pass', harness.replace('/* CLASSIFY */', function(
            draw, 'int h5r_ui_color_pass(')).replace('/* GUARD */', guard), {})

    def test_zero_shadow_height_keeps_white_rgb_with_unfiltered_copy(self):
        # A white shadow texel at height zero is valid data. Premultiplication
        # for UI coverage would destroy its RGB, producing the reported rectangles.
        spatial.SpatialFiltersTest.setUpClass()
        fixture = spatial.SpatialFiltersTest()
        angle = spatial.Angle()
        fragment = (fixture.out / 'native-ui.frag').read_bytes()
        pixels = [255, 255, 255, 0] * 4
        raw = fixture.render(angle, fragment, pixels, 0)
        self.assertTrue(all(p == (255, 255, 255, 0) for p in raw))
        for mode in (2, 3):
            with self.subTest(ui_kernel=mode):
                filtered = fixture.render(angle, fragment, pixels, mode)
                self.assertTrue(all(p == (0, 0, 0, 0) for p in filtered))


if __name__ == '__main__':
    unittest.main()
