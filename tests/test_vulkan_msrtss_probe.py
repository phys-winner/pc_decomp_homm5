"""Execute the actual startup probe and render-pass builder against a CPU driver."""
from pathlib import Path
import re
import shutil
import sys
import unittest
from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe


class VulkanMsrtssProbeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        sys.path.insert(0, str(ROOT / 'tools'))
        from android_tools import NDK
        headers = ROOT / 'build/tests/msrtss-sdk'
        for name in ('vulkan', 'vk_video'):
            shutil.copytree(NDK / 'toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/include' / name,
                            headers / name, dirs_exist_ok=True)
        cls.flags = ('/I' + str(headers), '/wd4100', '/wd4189', '/wd4505', '/wd4204', '/O2')
        source = (ROOT / 'android/render/h5r_vulkan.c').read_text(encoding='utf8')
        cls.live = '\n'.join(function(source, name) for name in (
            'static int find_type(', 'static int format_has_stencil(', 'static int depth_sampled(',
            'static int msrtss_supported(', 'static VkResult render_pass_msrtss(',
            'static VkResult render_pass_create('))
        cls.headers = {
            'types.h': re.search(r'typedef struct vk_rp_key \{.*?\} vk_rp_key;', source, re.S)[0],
            'live.h': cls.live,
            'h5r_vk_msrtss.h': (ROOT / 'android/render/h5r_vk_msrtss.h').read_text(encoding='utf8'),
            'h5r_vk_msrtss_spv.h': (ROOT / 'android/render/h5r_vk_msrtss_spv.h').read_text(encoding='utf8'),
        }
        policy = source[source.index('    char msrtss_property['):
                        source.index('    if (!disable_msrtss && msrtss_policy(')]
        cls.headers['property.h'] = ('static int property_policy(const char **reason) {\n' + policy +
            '    *reason = msrtss_reason;\n'
            '    return !disable_msrtss && msrtss_policy(h5r_vk_driver_kind(), force_msrtss);\n}\n')
        cls.harness = (ROOT / 'tests/fixtures/vulkan_msrtss_probe.c').read_text(encoding='utf8')

    def test_selftest_with_cpu_driver_and_all_faults(self):
        compile_probe('vulkan_msrtss_probe', self.harness, self.headers, extra_flags=self.flags)

    def test_mutations_are_rejected(self):
        mutations = (
            ('turnip', 'h5r_vk_msrtss.h', 'return kind != H5R_VK_DRIVER_TURNIP || force;', 'return 1;'),
            ('oracle', 'h5r_vk_msrtss.h', 'if (!msrtss_pixels(', 'if (0 && !msrtss_pixels('),
            ('depth', 'h5r_vk_msrtss.h', 'ds.depthTestEnable = ds.depthWriteEnable = VK_TRUE;', 'ds.depthTestEnable = ds.depthWriteEnable = VK_FALSE;'),
            ('timeout', 'h5r_vk_msrtss.h', 'UINT64_C(500000000)', 'UINT64_MAX'),
            ('uncached', 'h5r_vk_msrtss.h', 'host_flags |= VK_MEMORY_PROPERTY_HOST_CACHED_BIT;', ';'),
            ('marker', 'h5r_vk_msrtss.h', 'if (marker[0] && !msrtss_stuck) remove(marker);', 'if (marker[0]) remove(marker);'),
            ('ignored', 'h5r_vk_msrtss.h', 'V.msrtss_samples = passed;', 'V.msrtss_samples = 6;'),
            ('inflight', 'h5r_vk_msrtss.h', 'if (submitted && !complete) msrtss_pending = p;', 'if (0) msrtss_pending = p;'),
            ('load', 'h5r_vk_msrtss.h', 'k.cload = k.dload = VK_ATTACHMENT_LOAD_OP_LOAD;', 'k.cload = k.dload = VK_ATTACHMENT_LOAD_OP_CLEAR;'),
            ('attachment', 'live.h', 'k->msrtss & MSRTSS_COLOR ? VK_SAMPLE_COUNT_1_BIT : samples', 'samples'),
        )
        for name, filename, before, after in mutations:
            with self.subTest(mutation=name):
                headers = dict(self.headers)
                self.assertIn(before, headers[filename])
                headers[filename] = headers[filename].replace(before, after)
                with self.assertRaises(AssertionError) as rejected:
                    compile_probe('vulkan_msrtss_mutant_' + name, self.harness, headers, extra_flags=self.flags)
                self.assertNotRegex(str(rejected.exception), r'(?i)(?:fatal )?error (?:C\d|LNK\d)',
                                    'Mutation must compile and link before being rejected')
                print('PASS compiled mutation rejected:', name)


if __name__ == '__main__':
    unittest.main()
