"""The mesh kernel of the ARM64 engines (skin_vertices) against the lifted guest bodies, as compiled ARM64 code.

The host tests of the skin files run on x86-64, where this kernel does not exist. Here the NDK builds the same probe
for arm64 and Unicorn runs it: whole guest memory, registers, flags, MMX, the dead stack frames and the entry trace
must be those of the lifted body after every mesh and at every callback."""
import random
import re
import struct
import unittest

from unicorn import UC_HOOK_CODE
from skin_mesh_arm import GUEST, Runner, build, difference
from test_static_tls import ROOT

OUT = ROOT / 'build/tests/skin-vertices-arm'
EDGES = (0x8000, 0x7FFF, 0, 0xFFFF, 1)                 # words that wrap and saturate
RECORDS = (0, 1, 2, 65535, 3)                          # the fixture's influence records


class Mesh:
    def __init__(self, edition, name='', change=None):
        out = build(edition, out=OUT / (edition + name), change=change)
        self.run = Runner(out / 'probe.so')
        text = (out / 'probe.c').read_text()
        self.at = {n: int(re.search(r'\b' + n + r'\s*=\s*(0x[0-9A-Fa-f]+)|#define\s+' + n + r'\s+(0x[0-9A-Fa-f]+)', text).group(1) or
                          re.search(r'#define\s+' + n + r'\s+(0x[0-9A-Fa-f]+)', text)[1], 16)
                   for n in ('BONES2', 'VERTICES', 'WEIGHT1', 'WEIGHT_TABLE', 'NORM_TABLE')}
        self.calls = {'skin_vertices': 0}
        begin = self.run.symbols['skin_vertices']
        self.run.uc.hook_add(UC_HOOK_CODE, self.count, begin=begin, end=begin)

    def count(self, *_):
        self.calls['skin_vertices'] += 1

    def write(self, address, data):
        self.run.uc.mem_write(GUEST + address, data)

    def setup(self, seed, count, alias=0, stack=0, bones=0, arities=None, extreme=False, hook=True):
        run = self.run
        run.call('arm_setup', seed, count, alias, stack, bones)
        rnd = random.Random(seed)
        if arities:
            for record, n in zip(RECORDS, arities):
                self.write(self.at['WEIGHT1'] + 24 * record + 16,
                           bytes((rnd.randrange(256), rnd.randrange(1, 256) if n > 1 else 0, rnd.randrange(1, 256) if n > 2 else 0)))
        if extreme:
            words = lambda k: struct.pack('<%dH' % k, *[rnd.choice(EDGES) for _ in range(k)])
            self.write(self.at['BONES2'], words(256 * 12))
            self.write(self.at['WEIGHT_TABLE'], words(1024))
            self.write(self.at['NORM_TABLE'], words(0x4000))
            for i in range(count):
                self.write(self.at['VERTICES'] + 20 * i + 8, bytes(rnd.choice((0, 255, 128, 127)) for _ in range(4)))
        if not hook:
            run.uc.mem_write(run.symbols['recomp_yield_hook'], bytes(8))

    def compare(self, label):
        run = self.run
        first = run.snapshot()
        run.events = []
        run.call('arm_oracle')
        expected, events = run.snapshot(), run.events
        run.restore(first)
        run.events = []
        run.call('arm_new')
        difference(expected, run.snapshot(), label)
        if [e[0] for e in events] != [e[0] for e in run.events]:
            raise AssertionError((label, 'events'))
        for i, (old, new) in enumerate(zip(events, run.events)):
            difference(old[1], new[1], (label, 'event', i))

    def meshes(self, original, scale=1):
        self.run.call('arm_mode', original)
        done = 0
        for seed in range(1, 1 + 42 * scale):          # aliases, callbacks that write, yields inside the mesh
            for count in (0, 1, 2, 3, 7, 17, 31):
                self.setup(seed * 977, count, seed % 4, seed % 3, seed % 4, hook=(seed + count) % 3 != 0)
                self.compare(('mesh', original, seed, count))
                done += 1
        shapes = (1, 2, 3, 4, 5, 63, 64, 65, 66, 67, 127, 128, 130, 257)
        for seed in range(1, 1 + 84 * scale):          # mixed as in a battle, around the block and group sizes
            count, mix = shapes[seed % len(shapes)], random.Random(seed)
            self.setup(seed * 7919, count, arities=[mix.choice((1, 1, 1, 2, 3)) for _ in RECORDS], extreme=seed % 2 == 0, hook=False)
            self.compare(('mixed', original, seed, count))
            done += 1
        return done


class SkinVerticesArmTest(unittest.TestCase):
    def test_all_editions(self):
        for edition in ('toe', 'vanilla', 'hof'):
            with self.subTest(edition=edition):
                mesh = Mesh(edition)
                new = mesh.meshes(0)
                self.assertGreater(mesh.calls['skin_vertices'], 80)
                mesh.calls['skin_vertices'] = 0
                old = mesh.meshes(1)
                self.assertEqual(mesh.calls['skin_vertices'], 0)
                print(edition, 'PASS', new, 'meshes with the kernel,', old, 'with the marker', flush=True)

    def test_one_bone_meshes_keep_the_pair_loop(self):
        mesh = Mesh('toe', '-routes')
        mesh.run.call('arm_mode', 0)
        for bones, expected in ((1, 0), (2, 1), (3, 1)):
            mesh.calls['skin_vertices'] = 0
            mesh.setup(977, 65, bones=bones, hook=False)
            mesh.compare(('route', bones))
            self.assertEqual(mesh.calls['skin_vertices'], expected, bones)

    def rejected(self, name, change):
        with self.assertRaises(AssertionError) as caught:
            Mesh('toe', '-reject-' + name, change).meshes(0)
        self.assertRegex(str(caught.exception), r"^\(\(+'(mesh|mixed)'")

    def test_reject_wrapping_sum(self):
        self.rejected('wrap', ('vqadd_s16(vqadd_s16(skin_high(axis[0]', 'vqadd_s16(vadd_s16(skin_high(axis[0]'))

    def test_reject_wrapping_second_sum(self):
        self.rejected('wrap2', ('return vqadd_s16(vqadd_s16(skin_high', 'return vadd_s16(vqadd_s16(skin_high'))

    def test_reject_wrapping_bone_sum(self):
        self.rejected('wrap3', ('r=vqadd_s16(r,skin_weighted(', 'r=vadd_s16(r,skin_weighted('))

    def test_reject_rounded_product(self):
        self.rejected('round', ('{ return vshrn_n_s32(vmull_s16(a,b),16); }', '{ return vrshrn_n_s32(vmull_s16(a,b),16); }'))

    def test_reject_lost_alpha(self):
        self.rejected('alpha', ('vdupq_n_u32(0xFF000000u)', 'vdupq_n_u32(0x7F000000u)'))

    def test_reject_wrong_last_vertex(self):
        self.rejected('last', ('last2=at+k;', 'last2=at+(k&~1u);'))

    def test_reject_write_past_the_mesh(self):
        self.rejected('tail', ('if(__builtin_expect(count-k>=4u,1))vst1q_u8', 'if(1)vst1q_u8'))

    def test_reject_lost_entry_trace(self):
        self.rejected('trace', ('g_enter_idx=enter;', '(void)enter;'))

    def test_reject_wrong_entry(self):
        self.rejected('entry', ('enter3=entries[2];', 'enter3=entries[1];'))


if __name__ == '__main__':
    unittest.main()
