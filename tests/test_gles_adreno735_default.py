"""Keep the measured inline default specific to Adreno 735 and overridable."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_d3d_lifecycle import function
from test_static_tls import compile_probe

ROOT = Path(__file__).resolve().parents[1]


class Adreno735DefaultTest(unittest.TestCase):
    def test_gpu_selection_and_explicit_overrides(self):
        source = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        policy = function(source, 'static int gles_inline_default(')
        policy += function(source, 'static int gles_submit_enabled(')
        policy += function(source, 'static int gles_worker_default(')
        harness = r'''
#include <assert.h>
#include <string.h>
#include "policy.h"
static int selected(const char *renderer, int override) {
    return gles_submit_enabled(gles_worker_default(renderer), override);
}
int main(void) {
    assert(!selected("Adreno (TM) 735", -1));
    assert(selected("Adreno (TM) 735", 1));
    assert(!selected("Adreno (TM) 735", 0));
    assert(selected("Adreno (TM) 740", -1));
    assert(selected("Adreno (TM) 650", -1));
    assert(selected("Adreno (TM) 7350", -1));
#ifdef HOMM5_LEGACY_UI
    assert(!selected("Mali-G76", -1));
    assert(!selected("Mali-G51", -1));
    assert(!selected("PowerVR", -1));
    assert(!selected(NULL, -1));
#else
    assert(selected("Mali-G76", -1));
    assert(selected("Mali-G51", -1));
    assert(selected("PowerVR", -1));
    assert(selected(NULL, -1));
#endif
    assert(selected("Mali-G76", 1));
    assert(selected("PowerVR", 1));
    assert(!selected("Mali-G51", 0));
    assert(!selected("PowerVR", 0));
    assert(!selected("Adreno (TM) 740", 0));
    return 0;
}
'''
        for legacy in (False, True):
            compile_probe('gles_adreno735_default' + ('_legacy' if legacy else ''),
                          harness, {'policy.h': policy},
                          extra_flags=('/DHOMM5_LEGACY_UI',) if legacy else ())
        self.assertIn('!gles_submit_enabled(gles_worker_default(renderer), submit_override)', source)


if __name__ == '__main__':
    unittest.main()
