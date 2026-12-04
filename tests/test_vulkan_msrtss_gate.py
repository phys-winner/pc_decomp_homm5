"""Static checks for MSRTSS eligibility and its explicit-MSAA fallback."""
from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]


class VulkanMsrtssGateTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.vk = (ROOT / "android/render/h5r_vulkan.c").read_text(encoding="utf-8")
        cls.init = cls.vk[cls.vk.index("static int vk_init("):]
        cls.gate = cls.init[cls.init.index("char msrtss_property["):
                             cls.init.index("    r = vkCreateDevice(")]

    def test_turnip_gate_uses_validated_loader_identity(self):
        self.assertIn("int turnip = h5r_vk_driver_kind() == H5R_VK_DRIVER_TURNIP;", self.gate)
        self.assertIn("if (!disable_msrtss && (!turnip || force_msrtss) &&", self.gate)
        # No new driver-properties pNext query requiring Vulkan 1.2 or its extension.
        self.assertNotIn("VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES", self.gate)
        self.assertLess(self.init.index("h5r_vk_driver_active("),
                        self.init.index("int turnip ="))

    def test_property_values_and_capability_checks(self):
        self.assertIn("#include <sys/system_properties.h>", self.vk)
        self.assertIn('char msrtss_property[PROP_VALUE_MAX] = "";', self.gate)
        self.assertIn('__system_property_get("debug.homm5.h5r_msrtss", msrtss_property);', self.gate)
        self.assertIn('int disable_msrtss = !strcmp(msrtss_property, "0");', self.gate)
        self.assertIn('int force_msrtss = !strcmp(msrtss_property, "1");', self.gate)
        # The override bypasses only policy, never hardware/extension support.
        self.assertIn("instance_api >= VK_API_VERSION_1_1 && V.props.apiVersion >= VK_API_VERSION_1_1 && msrtss_extensions(core12)", self.gate)
        self.assertIn("if (get_features2 && get_properties2 && V.get_format_properties2)", self.gate)
        self.assertIn("if (msrtss.multisampledRenderToSingleSampled)", self.gate)
        self.assertIn("di.pNext = &msrtss;", self.gate)

    def test_policy_logs_once_at_initialization(self):
        logs = (
            "MSRTSS disabled by debug.homm5.h5r_msrtss=0; using explicit MSAA",
            "MSRTSS forced on by debug.homm5.h5r_msrtss=1",
            "MSRTSS disabled on Mesa Turnip; using explicit MSAA",
        )
        self.assertIn('#define LOGVK(...) void_log("[h5r-vk] " __VA_ARGS__)', self.vk)
        for log in logs:
            self.assertEqual(self.vk.count(log), 1)
            self.assertIn('LOGVK("' + log + '");', self.gate)
        self.assertRegex(self.gate, r'if \(disable_msrtss\)\s+LOGVK\([^\n]+\);\s+else if \(force_msrtss\)\s+LOGVK\([^\n]+\);\s+else if \(turnip\)')

    def test_explicit_msaa_allocation_logging_is_preserved(self):
        self.assertIn('LOGVK("MSAA %s %ux%u format %d: %ux raster, %s storage",', self.vk)
        self.assertIn('t->msrtss ? "single-sample (MSRTSS)" : "explicit"', self.vk)
        self.assertIn('if (di.pNext) V.create_render_pass2 =', self.init)


if __name__ == "__main__":
    unittest.main()
