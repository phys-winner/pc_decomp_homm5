"""All-edition defaults and the actual Java Turnip prompt policy, without a device."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

from test_touch_controls import ROOT, JAVA
from test_d3d_lifecycle import function


class TurnipRenderScaleTests(unittest.TestCase):
    def setUp(self):
        self.app = ROOT / "android/app/src/org/homm5/port"
        self.source = (self.app / "GameActivity.java").read_text(encoding="utf8")

    def test_all_edition_defaults_and_preserved_choices(self):
        self.assertIn('nativeRenderScale(savedFloat("render_scale", 1.0f));', self.source)
        host = (ROOT / "android/host/port_settings.c").read_text(encoding="utf8")
        defaults = re.search(r"port_defaults\[PORT_COUNT\] = \{([^}]+)", host)[1]
        self.assertEqual(defaults.split(",")[1].strip(), "1.0f")
        for edition in ("Vanilla", "Hof"):
            subclass = (self.app / (edition + "GameActivity.java")).read_text(encoding="utf8")
            self.assertIn("extends GameActivity", subclass)
            self.assertNotIn("nativeRenderScale", subclass)
        saved = function(self.source, "    private float savedFloat(")
        self.assertIn("preferences.getFloat(key, fallback)", saved)
        hooks = (self.app / "LauncherHooks.java").read_text(encoding="utf8")
        self.assertNotIn('putFloat("render_scale"', hooks)

    def test_effective_profile_value_and_localized_prompt_wiring(self):
        notify = function(self.source, "    private static void onPortSetting(")
        self.assertIn("if (which == 1) activity.renderScaleChanged(value);", notify)
        self.assertIn("effectiveRenderScale = value;", function(self.source, "    private void renderScaleChanged("))
        self.assertIn("nativeMenuReady();\n                        offerRenderScaleRestore();", self.source)
        for key in ("T_RENDER_SCALE", "T_TURNIP_SCALE", "T_RESTORE_SCALE", "T_KEEP_SCALE"):
            self.assertRegex(self.source, r"case " + key + r': return ru \? "[^"\n]+"\s*:\s*"[^"\n]+";')
        jni = (ROOT / "android/host/android_main.c").read_text(encoding="utf8")
        self.assertIn("void_port_request_render_scale_restore();", function(
            jni, "JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeRestoreRenderScale("))

    def test_actual_java_gate_and_dialog_actions(self):
        # The release-facing QA marker is gone; exercise the production gate/dialog.
        from test_launcher_render_scale import LauncherRenderScaleTests
        check = LauncherRenderScaleTests("test_production_gate_lifecycle_acceptance_and_persistence")
        check.test_production_gate_lifecycle_acceptance_and_persistence()


if __name__ == "__main__":
    unittest.main()
