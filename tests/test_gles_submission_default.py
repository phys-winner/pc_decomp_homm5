"""One submit default for every edition, with explicit overrides preserved."""
import json
import unittest
from test_static_tls import ROOT, compile_probe
from test_d3d_lifecycle import function


class SubmissionDefaultTest(unittest.TestCase):
    def test_common_default(self):
        source = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        policy = function(source, 'static int gles_submit_enabled(')
        harness = r'''
#include <assert.h>
#include "policy.h"
int main(void) {
    assert(gles_submit_enabled(1, -1));
    assert(gles_submit_enabled(1, 1));
    assert(!gles_submit_enabled(1, 0));
    return 0;
}
'''
        for legacy in (False, True):
            compile_probe('gles_submission_default' + ('_legacy' if legacy else ''),
                          harness, {'policy.h': policy},
                          extra_flags=('/DHOMM5_LEGACY_UI',) if legacy else ())
        self.assertIn('if (submit_override != 0) h5q_start();', source)
        self.assertNotIn('gles_worker_default', source)
        self.assertNotIn('gles_inline_default', source)
        self.assertNotIn('h5q_stop();', function(source, 'static int gl_init('))

    def test_translations(self):
        config = json.loads((ROOT / 'android/port.json').read_text(encoding='utf8'))
        def find(value):
            if isinstance(value, dict):
                if value.get('key') == 'gles_submit_thread':
                    return value
                for child in value.values():
                    found = find(child)
                    if found: return found
            if isinstance(value, list):
                for child in value:
                    found = find(child)
                    if found: return found
        option = find(config)
        self.assertEqual(len(option['hint']), 8)
        for text in option['hint'].values():
            self.assertNotIn('Adreno', text)
            self.assertNotIn('Mali', text)
