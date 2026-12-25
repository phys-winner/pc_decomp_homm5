"""Drive the production Vulkan entry points from several guest threads.

The producer lease, follow_window and the vks_* entry points are extracted verbatim;
the operations behind them are mocks that wait with the guest machine released.
"""
from pathlib import Path
import re
import subprocess
import sys
import unittest

from android_probe import DeviceProbe, compile_host_probe, compile_probe, require_serial, NO_WINDOW
from tsan_probe import TsanProbe, compile_tsan_probe, sysroot

from test_d3d_lifecycle import function
from test_static_tls import ROOT


class VulkanProducerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.out = ROOT / 'build/tests/vulkan_producer'
        cls.out.mkdir(parents=True, exist_ok=True)
        cls.vk = (ROOT / 'android/render/h5r_vulkan.c').read_text(encoding='utf-8-sig')
        cls.template = (ROOT / 'tests/fixtures/vulkan_producer_probe.c').read_text(encoding='utf8')

    @staticmethod
    def entries(vk):
        return vk[vk.index('/* ========================================================== entry points'):
                  vk.index('const h5r_backend h5r_vulkan_backend')]

    @classmethod
    def build(cls, name, vk=None, sanitize=None, host=False):
        vk = vk or cls.vk
        support = vk[vk.index('/* Guest-machine blocking'):vk.index('/* ---------------------------------------------------------------- memory */')]
        support = support.replace('extern int void_machine_is_owned(void);\n', '')
        source = cls.template.replace('/* SUPPORT */', support).replace('/* ENTRIES */', cls.entries(vk)).replace(
            '/* FOLLOW_WINDOW */', function(vk, 'static void follow_window('))
        work = cls.out / name
        work.mkdir(parents=True, exist_ok=True)
        cfile, executable = work / 'probe.c', work / 'probe'
        cfile.write_text(source, encoding='utf8', newline='\n')
        flags = ['-Wno-missing-field-initializers', '-Wno-unused-variable']
        if sanitize:
            flags.append('-fsanitize=' + sanitize)
        compiler = compile_host_probe if host else compile_probe
        result = compiler(cfile, executable, flags, timeout=60)
        assert result.returncode == 0, result.stdout + result.stderr
        return executable

    def test_entry_points_serialize_guest_threads(self):
        require_serial()
        executable = self.build('normal')
        with DeviceProbe(executable) as device:
            result = device.run(timeout=40)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn('PASS one producer at a time', result.stdout)
            result = device.run(('fatal',), timeout=40)
            self.assertEqual(result.returncode, 77, result.stdout + result.stderr)
            self.assertIn('PASS device loss reported by the calling thread', result.stdout)

    def test_every_registered_operation_takes_the_lease(self):
        table = self.vk[self.vk.index('const h5r_backend h5r_vulkan_backend'):]
        names = re.findall(r'\b(vks?_\w+)', table)
        self.assertEqual(len(names), 24)
        entries = self.entries(self.vk)
        for name in names:
            with self.subTest(entry=name):
                self.assertTrue(name.startswith('vks_'))
                self.assertRegex(entries, rf'\b{name}\([^{{;]*\)\s*\{{\s*VKS_PRODUCER_SCOPE;\s+(?:return )?vk_{name[4:]}(?:_measured)?\(')

    @unittest.skipUnless(sys.platform.startswith('linux'), "the device variant runs instead")
    def test_thread_sanitizer(self):
        executable = self.build('tsan', sanitize='thread', host=True)
        result = subprocess.run([str(executable)], capture_output=True, text=True, timeout=90,
                                creationflags=NO_WINDOW)
        if 'FATAL: ThreadSanitizer: unexpected memory mapping' in result.stderr:
            self.skipTest('TSan runtime cannot reserve shadow memory on this host')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn('WARNING: ThreadSanitizer', result.stderr)

    @unittest.skipIf(sys.platform.startswith('linux'), "the host variant runs instead")
    def test_thread_sanitizer_on_device(self):
        sysroot()
        source = self.build('normal').with_name('probe.c')
        work = self.out / 'tsan-device'
        work.mkdir(parents=True, exist_ok=True)
        flags = ('-Wno-missing-field-initializers', '-Wno-unused-variable')
        with TsanProbe(compile_tsan_probe(source, work / 'probe', flags)) as device:
            result = device.run(timeout=90)
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertNotIn('WARNING: ThreadSanitizer', result.stdout)

    def test_mutations_fail(self):
        require_serial()
        early = '    vkDeviceWaitIdle(V.dev);'
        follow = function(self.vk, 'static void follow_window(')
        self.assertEqual(follow.count(early), 1)
        mutations = {
            'present-without-lease': ('{ VKS_PRODUCER_SCOPE; vk_present_measured(d); }', '{ vk_present_measured(d); }'),
            'wait-keeps-machine': ('    int release = void_machine_is_owned();\n', '    int release = 0;\n'),
            'early-surface-ack': (follow, follow.replace(early, '    void_android_window_ack(serial);\n' + early)),
        }
        for name, (old, new) in mutations.items():
            with self.subTest(mutation=name):
                self.assertEqual(self.vk.count(old), 1)
                executable = self.build(name, self.vk.replace(old, new))
                with DeviceProbe(executable) as device:
                    result = device.run(timeout=12)
                self.assertNotEqual(result.returncode, 0, name + ' survived')


if __name__ == '__main__':
    unittest.main()
