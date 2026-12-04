"""PanVK's default-on linear gralloc switch and the launcher's native hand-over."""
import json
import unittest
from pathlib import Path

from test_launcher_base import LAUNCHER

ROOT = Path(__file__).resolve().parents[1]


class PanvkLinearTest(unittest.TestCase):
    def test_option_is_default_on_for_every_edition(self):
        spec = json.loads((ROOT / "android/port.json").read_text(encoding="utf-8"))
        options = [o for o in spec["options"] if o["key"] == "mesa_gralloc_linear"]
        self.assertEqual(len(options), 1)
        option = options[0]
        self.assertEqual(option["type"], "bool")
        self.assertEqual(option["default"], "1")
        self.assertTrue(option["rendererSetting"])
        self.assertFalse(option.get("only"))  # No distribution restriction.
        for language in ("en", "ru"):
            self.assertIn("PanVK", option["title"][language])
            self.assertIn("PanVK", option["hint"][language])
        self.assertEqual({d["id"] for d in spec["distributions"]}, {"toe", "hof", "vanilla"})
        for distribution in spec["distributions"]:
            self.assertIn("vulkan-panvk", distribution["renderers"])

    @unittest.skipUnless(LAUNCHER is not None, "the shared launcher base is required")
    def test_launcher_exports_declared_options_before_native_start(self):
        launch = (LAUNCHER / "android/src/port/launcher/Launch.java").read_text(encoding="utf-8")
        loop = launch[launch.index("for (Spec.Option o : spec.options(distribution.id)) {"):]
        loop = loop[:loop.index("\n        }\n")]
        self.assertIn('String key = o.key.toUpperCase(Locale.ROOT);', loop)
        self.assertIn('set("PORT_OPTION_" + key, option(o.key));', loop)
        attach = launch[launch.index("public static Launch attach("):]
        self.assertLess(attach.index("launch.environment();"), attach.index("return launch;"))
        activity = (ROOT / "android/app/src/org/homm5/port/GameActivity.java").read_text(encoding="utf-8")
        create = activity[activity.index("@Override protected void onCreate("):]
        self.assertLess(create.index("launch = attachLauncher();"), create.index("startLibrary(false);"))

    def test_native_panvk_sets_and_logs_the_choice_before_opening_driver(self):
        loader = (ROOT / "android/render/h5r_vk_loader.c").read_text(encoding="utf-8")
        branch = loader[loader.index("    if (panvk) {"):loader.index("    } else {", loader.index("    if (panvk) {"))]
        self.assertIn('const char *option = getenv("PORT_OPTION_MESA_GRALLOC_LINEAR");', branch)
        # Missing, empty and any nonzero value enable the fix; only exactly "0" disables it.
        self.assertIn('int wanted = !option || strcmp(option, "0");', branch)
        setting = 'setenv("MESA_GRALLOC_LINEAR", wanted ? "1" : "0", 1);'
        self.assertIn(setting, branch)
        self.assertIn('LOGVKL("PanVK linear window buffers: %s", wanted ? "on" : "off");', branch)
        self.assertLess(loader.index(setting), loader.index("return port_open_vulkan_driver("))
        self.assertEqual(loader.count('setenv("MESA_GRALLOC_LINEAR"'), 1)
        # The PanVK choice never depends on device properties. The only property the loader reads is
        # the Turnip branch's own debug override (debug.homm5.vk_sysmem), not a device name.
        self.assertNotIn("__system_property_get", branch)
        for obsolete in ("begonia", "ro.product.device", "HOMM5_LEGACY_UI"):
            self.assertNotIn(obsolete, loader)
        import re
        reads = re.findall(r'__system_property_get\("([^"]*)"', loader)
        self.assertEqual(loader.count("__system_property_get"), len(reads))
        self.assertTrue(all(name.startswith("debug.homm5.") for name in reads), reads)


if __name__ == "__main__":
    unittest.main()
