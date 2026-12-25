"""The main loop that polls for a resource sleeps outside the machine until the loader is done (threads.c: loader_turn).

The machine lock, the wait and Sleep code is taken from the source and runs with real threads on the ARM64 test device."""
import subprocess
import unittest

from android_probe import DeviceProbe, compile_probe, require_serial
from test_d3d_lifecycle import function
from test_static_tls import ROOT
from tsan_probe import TsanProbe, compile_tsan_probe, sysroot

SOURCE = (ROOT / 'android/host/threads.c').read_text(encoding='utf8')
UNPACK = (ROOT / 'android/host/zlib_native.c').read_text(encoding='utf8')
OUT = ROOT / 'build/tests/loader_turn'


def production(source=SOURCE):
    loader = source[source.index('enum { LOADER_NONE, LOADER_IDLE, LOADER_BUSY };'):source.index('void_object *void_object_new(')]
    parts = ['static void machine_acquire(void)', 'static void machine_release(void)', 'static int machine_contended(void)',
             'void void_blocking_begin(void)', 'void void_blocking_end(void)', 'static void yield_hook(void)', None,
             'static int object_ready(', 'static void object_consume(', 'void void_object_signal(', 'static uint32_t wait_core(',
             'static void cs_enter(', 'static void cs_leave(', 'static uint32_t event_op(', 'static void sleep_ms(']
    text = '\n'.join(loader if name is None else function(source, name) for name in parts)
    return text


def build(name, source=SOURCE):
    OUT.mkdir(parents=True, exist_ok=True)
    folder = OUT / name
    folder.mkdir(exist_ok=True)
    (folder / 'loader_turn_production.h').write_text(production(source), encoding='utf8')
    result = compile_probe(ROOT / 'tests/fixtures/loader_turn_probe.c', folder / 'probe', ('-I' + str(folder), '-Wno-unused-function'))
    assert result.returncode == 0, result.stdout + result.stderr
    return folder / 'probe'


class LoaderTurnTests(unittest.TestCase):
    def run_probe(self, name, source=SOURCE, marker=None, mode='new'):
        with DeviceProbe(build(name, source)) as probe:
            if marker is not None:
                subprocess.run([probe.adb, '-s', __import__('android_probe').SERIAL, 'shell',
                                f"echo '{marker}' > {probe.remote_dir}/loader-lock-original"], check=True, timeout=10,
                               creationflags=0x08000000, capture_output=True)
            return probe.run((mode, probe.remote_dir), timeout=40)

    def test_the_loader_gets_its_time(self):
        require_serial()
        new, old = self.run_probe('new'), self.run_probe('new', marker='', mode='old')
        print(new.stdout, old.stdout)
        self.assertEqual(new.returncode, 0, new.stdout + new.stderr)
        self.assertEqual(old.returncode, 0, old.stdout + old.stderr)
        turns = [int(r.stdout.split(' turns')[0].split()[-1]) for r in (new, old)]
        ms = [float(r.stdout.split(' turns, ')[1].split()[0]) for r in (new, old)]
        self.assertLess(turns[0] * 4, turns[1])
        self.assertLess(ms[0] * 3, ms[1])

    def test_thread_sanitizer(self):
        sysroot()
        # machine_contended reads the ticket counters without the lock on purpose (a missed waiter is picked up at the next edge)
        source = SOURCE.replace(function(SOURCE, 'static int machine_contended(void)'), """static int machine_contended(void)
{ pthread_mutex_lock(&mlock); int c = ticket_next - ticket_serving > 1; pthread_mutex_unlock(&mlock); return c; }""")
        folder = OUT / 'tsan'
        folder.mkdir(parents=True, exist_ok=True)
        (folder / 'loader_turn_production.h').write_text(production(source), encoding='utf8')
        probe = compile_tsan_probe(ROOT / 'tests/fixtures/loader_turn_probe.c', folder / 'probe_race', ('-I' + str(folder),))
        with TsanProbe(probe) as device:
            result = device.run(('race', '.'), timeout=100)
        self.assertEqual(result.returncode, 0, result.stdout[-4000:])
        self.assertIn('PASS new', result.stdout)
        self.assertNotIn('WARNING: ThreadSanitizer', result.stdout)

    def test_broken_variants_fail(self):
        require_serial()
        for name, old, new in (
                ('a sleeping loader stays busy', '        loader_state(self, LOADER_IDLE);\n        if (!released) {\n', '        if (!released) {\n'),
                ('a loader blocked on a section stays busy',
                 '        loader_state(self, LOADER_IDLE);       /* the owner may be the thread that waits for the loader */\n', ''),
                ('waits beside frames', '    if (t_frame_new) { t_frame_new = 0; t_frameless_turns = 0; return 0; }\n', ''),
                ('no limit', '&& pthread_cond_timedwait(&loader_cond, &loader_lock, &until) != ETIMEDOUT',
                 '&& ((void)until, pthread_cond_wait(&loader_cond, &loader_lock), 1)'),
                ('the leaving loader stays in the list', '    loader_state(t, LOADER_IDLE);\n    for (int i = 0;', '    for (int i = 0;')):
            with self.subTest(name):
                self.assertEqual(SOURCE.count(old), 1)
                result = self.run_probe('broken', SOURCE.replace(old, new))
                self.assertNotEqual(result.returncode, 0, result.stdout)

    def test_the_unpacker_names_the_loader_before_it_leaves_the_machine(self):
        body = function(UNPACK, 'static void native_back(')
        self.assertIn('    void_loader_unpack();\n    void_blocking_begin();\n    int result = inflateBack(&s->native, ', body)


if __name__ == '__main__':
    unittest.main()
