"""Static contract for the launcher's edition-local GLES black-frame recovery."""
import json
from pathlib import Path
import re
import sys
import unittest

# Existing guard tests import their shared probes as top-level modules.
sys.path.insert(0, str(Path(__file__).resolve().parent))

ROOT = Path(__file__).resolve().parents[1]
APP = ROOT / "android/app/src/org/homm5/port"


class GlesBlackConsumerTest(unittest.TestCase):
    def test_native_marker_and_all_edition_userdata(self):
        native = (ROOT / "android/render/h5r_gles.c").read_text(encoding="utf-8")
        hooks = (APP / "LauncherHooks.java").read_text(encoding="utf-8")
        games = (APP / "Games.java").read_text(encoding="utf-8")
        self.assertIn('/gles-black"', native)
        self.assertIn('"gles-black"', hooks)
        self.assertIn('for (String id : Games.IDS)', hooks)
        self.assertIn('new File(new File(base, Games.userdata(id)), "gles-black")', hooks)
        self.assertRegex(games, r'IDS\s*=\s*\{"vanilla", "hof", "toe"\}')
        self.assertIn('return "userdata" + suffix(edition);', games)
        self.assertIn('"toe".equals(edition) ? "" : "-" + edition', games)
        self.assertIn('LauncherActivity && storage(context)', hooks)
        self.assertIn('@Override public String renderer(Context context)', hooks)

    def test_only_gles_to_verified_system_vulkan_and_consume_once(self):
        source = (APP / "launcher/GlesBlackConsumer.java").read_text(encoding="utf-8")
        self.assertIn('if (!marker.isFile()) return;', source)
        self.assertIn('spec.distribution(edition)', source)
        self.assertIn('State.CHOICES, Renderers.key(d), spec.defaultMode', source)
        self.assertIn('if ("gles".equals(chosen)) {', source)
        self.assertIn('Probe.running(context) || Probe.report(context) == null', source)
        self.assertIn('Renderers.evaluate(context, spec, d, Gpu.get(context), false)', source)
        self.assertIn('!"vulkan".equals(status.mode.id) || !status.available || !status.verified', source)
        self.assertEqual(re.findall(r'Renderers\.choose\([^;]+;', source),
                         ['Renderers.choose(context, d, hooks, "vulkan");'])
        self.assertLess(source.index('if ("gles".equals(chosen))'), source.index('Renderers.choose('))
        self.assertLess(source.index('Renderers.choose('), source.index('marker.delete()'))
        self.assertIn('Toast.LENGTH_LONG).show()', source)
        self.assertIn('getLanguage().equals("ru")', source)
        spec = json.loads((ROOT / "android/port.json").read_text(encoding="utf-8"))
        for edition in spec['distributions']:
            with self.subTest(edition=edition['id']):
                self.assertIn('gles', edition['renderers'])
                self.assertIn('vulkan', edition['renderers'])


if __name__ == '__main__':
    unittest.main()
