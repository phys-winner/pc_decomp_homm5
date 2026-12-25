"""Force loader writes inside production buffer flushes and check pending updates.

The upload sink forces the same borrowed-byte wait/large-copy yield as the GLES
and Vulkan backends. Flush, Lock/Unlock, machine-yield helpers and the Vulkan producer
lease are extracted verbatim. No device or graphics driver is required.
"""
from pathlib import Path
import re
import sys
import subprocess
import unittest

from android_probe import DeviceProbe, compile_host_probe, compile_probe, require_serial, NO_WINDOW
from tsan_probe import TsanProbe, compile_tsan_probe, sysroot

from test_d3d_lifecycle import function
from test_static_tls import ROOT


class BufferRaceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.out = ROOT / 'build/tests/h5r_buffer_race'
        cls.out.mkdir(parents=True, exist_ok=True)
        cls.objects = (ROOT / 'android/render/h5r_objects.c').read_text(encoding='utf-8-sig')
        cls.threads = (ROOT / 'android/host/threads.c').read_text(encoding='utf-8-sig')
        cls.vk = (ROOT / 'android/render/h5r_vulkan.c').read_text(encoding='utf-8-sig')
        gather = (ROOT / 'android/render/h5r_gather.h').read_text(encoding='utf8')
        cls.template = (ROOT / 'tests/fixtures/h5r_buffer_race_probe.c').read_text(encoding='utf8').replace(
            '/* STAMP_PAGE */', re.search(r'H5R_STAMP_PAGE = (\d+)', gather)[1])
        cls.commands = []

    @classmethod
    def source(cls, objects=None, threads=None, vk=None):
        objects, threads, vk = objects or cls.objects, threads or cls.threads, vk or cls.vk
        signatures = ['static uint32_t buffer_page_words(', 'static uint64_t buffer_page_mask(',
                      'static void buffer_dirty_pages(', 'static uint32_t buffer_next_page(',
                      'static uint32_t buffer_consume_run(', 'static void buffer_flush_all(']
        retained = 'void h5r_buffer_flush_retained(' in objects
        if retained:
            signatures += ['static void buffer_flush_range(', 'void h5r_buffer_flush_retained(']
        signatures += ['void h5r_buffer_flush(', 'static void buffer_pages_start(', 'void h5r_buffer_mark(',
                       'COM_METHOD(buf, Lock,', 'COM_METHOD(buf, Unlock,']
        helpers = function(threads, 'int void_machine_is_owned(')
        if 'void void_machine_retain_begin(' in threads:
            helpers += function(threads, 'void void_machine_retain_begin(') + '\n'
            helpers += function(threads, 'void void_machine_retain_end(') + '\n'
        else:
            helpers += 'void void_machine_retain_begin(void) {}\nvoid void_machine_retain_end(void) {}\n'
        helpers += ('static int retained(void) {return t_self ? t_self->machine_retain : 0;}\n' if retained else 'static int retained(void) {return 0;}\n')
        helpers += function(threads, 'void void_blocking_begin(') + '\n'
        helpers += function(threads, 'void void_blocking_end(') + '\n'
        begin = vk.index('static pthread_mutex_t vk_producer_lock')
        end = vk.index('\n', vk.index('#define VKS_PRODUCER_SCOPE', begin))
        lease = vk[begin:end]
        vkflush = function(vk, 'static void vks_buffer_flush(') if retained else (
            'static void vks_buffer_flush(h5r_buffer*b,uint32_t lo,uint32_t hi) '
            '{VKS_PRODUCER_SCOPE;h5r_buffer_flush(b,lo,hi);}')
        return cls.template.replace('/* THREADS */', helpers).replace('/* LEASE */', lease).replace(
            '/* OBJECTS */', '\n'.join(function(objects, sig) for sig in signatures)).replace(
            '/* VK_FLUSH */', vkflush).replace('/* BALANCE */',
                'assert(!retained());' if retained else '')

    @classmethod
    def build(cls, name='fixed', sanitize=None, host=False, **changes):
        work = cls.out / name
        work.mkdir(parents=True, exist_ok=True)
        source = work / 'probe.c'
        source.write_text(cls.source(**changes), encoding='utf8', newline='\n')
        exe = work / 'probe'
        flags = ['-Wno-unused-function', '-Wno-unused-variable']
        if sanitize:
            flags += ['-fsanitize=' + sanitize]
        compiler = compile_host_probe if host else compile_probe
        result = compiler(source, exe, flags, timeout=60)
        assert result.returncode == 0, result.stdout + result.stderr
        return exe

    def test_forced_interleavings(self):
        require_serial()
        exe = self.build()
        with DeviceProbe(exe) as device:
            for scenario in (0, 1, 2, 3, 4, 5, 6, 8, 9):
                for renderer in (0, 1):
                    for worker in (0, 1, 2, 3):
                        with self.subTest(scenario=scenario, renderer=renderer, worker=worker):
                            r = device.run((scenario, renderer, worker), timeout=8)
                            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            r = device.run((7, 1, 0), timeout=8)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    # Scenario 8 deliberately races on upload bytes, outside consume-first's guarantee.
    CLEAN = [(scenario, renderer, 1) for scenario in (0, 1, 3, 4, 6, 7, 9) for renderer in ((1,) if scenario == 7 else (0, 1))]

    @unittest.skipUnless(sys.platform.startswith('linux'), "the device variant runs instead")
    def test_thread_sanitizer(self):
        exe = self.build('tsan', sanitize='thread', host=True)
        for args in self.CLEAN:
            result = subprocess.run([str(exe), *map(str, args)], capture_output=True, text=True, timeout=70,
                                    creationflags=NO_WINDOW)
            if 'FATAL: ThreadSanitizer: unexpected memory mapping' in result.stderr:
                self.skipTest('TSan runtime cannot reserve shadow memory on this host')
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertNotIn('WARNING: ThreadSanitizer', result.stderr)

    @unittest.skipIf(sys.platform.startswith('linux'), "the host variant runs instead")
    def test_thread_sanitizer_on_device(self):
        sysroot()
        work = self.out / 'tsan-device'
        work.mkdir(parents=True, exist_ok=True)
        (work / 'probe.c').write_text(self.source(), encoding='utf8', newline='\n')
        exe = compile_tsan_probe(work / 'probe.c', work / 'probe', ('-Wno-unused-function', '-Wno-unused-variable'))
        with TsanProbe(exe) as device:
            for args in self.CLEAN:
                with self.subTest(scenario=args[0], renderer=args[1]):
                    result = device.run(args)
                    self.assertEqual(result.returncode, 0, result.stdout)
                    self.assertNotIn('WARNING: ThreadSanitizer', result.stdout)
            self.assertIn('WARNING: ThreadSanitizer: data race', device.run((8, 0, 1), timeout=20).stdout)

    def test_mutations_fail(self):
        require_serial()
        # Reintroducing consume-after-upload loses the loader's marks.
        before = "    b->dev->be->buffer_write(b->dev, b, at, size, (const uint8_t *)GPTR(b->shadow) + at, mode);"
        reset = "    b->dirty_lo = 0xFFFFFFFFu;\n    b->dirty_hi = 0;\n    b->discard_pending = 0;\n    b->overwrite_pending = 0;\n"
        assert reset in self.objects and before in self.objects
        changed = self.objects.replace(reset, '', 1).replace(before, before + '\n' + reset, 1)
        exe = self.build('consume-after-upload', objects=changed)
        with DeviceProbe(exe) as device:
            for renderer in (0, 1):
                r = device.run((0, renderer, 1), timeout=8)
                self.assertNotEqual(r.returncode, 0, 'consume-after-upload survived')


if __name__ == '__main__':
    unittest.main()
