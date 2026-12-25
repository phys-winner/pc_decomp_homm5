"""Frequently executed bodies stay canonical; training sees all originals."""
from pathlib import Path
import sys
import unittest
import io
import tempfile
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import build_android as builder
import dedup_transform as dedup
from test_dedup_transform import const_function, source

class ConstantHotPolicyTest(unittest.TestCase):
    def test_all_cfg_variants_protect_hot_name_in_either_order(self):
        text = source([const_function('00000010','10','1111','2222'),
                       const_function('00000020','20','3333','4444')])
        def raw(name, func_hash, count):
            return (f'{name}\n# Func Hash:\n{func_hash}\n# Num Counters:\n1\n'
                    f'# Counter Values:\n{count}\n\n').encode()
        variants = [raw('sub_00000010',11,200000), raw('sub_00000010',22,1)]
        outputs = []
        for order in (variants, variants[::-1]):
            process = unittest.mock.Mock(stdout=io.BytesIO(b''.join(order)), wait=lambda: 0)
            with tempfile.NamedTemporaryFile() as profile, patch.object(dedup.subprocess, 'Popen', return_value=process):
                records = dedup.load_profile_records(profile.name)
            self.assertTrue(records.is_hot('sub_00000010'))
            self.assertIsNone(records.get('sub_00000010'))
            records.add('sub_00000020', (22,1,(1,),''))
            outputs.append(dedup.dedup_constants(text, set(), records, min_body=16, economy=False))
        self.assertEqual(outputs[0], outputs[1])
        self.assertEqual(outputs[0][1]['counts']['cd_preserved_profile_hot'], 1)
        # A stale zero-name set cannot hide a retained nonzero variant either.
        records.add('sub_00000010', (33,1,None,''))
        _, info = dedup.dedup_constants(text, {'sub_00000010'}, records, min_body=16, economy=False)
        self.assertEqual(info['counts']['cd_preserved_profile_hot'], 1)

    def test_threshold_uses_maximum_block_and_exact_boundary(self):
        self.assertFalse(dedup.constant_profile_hot(None))
        self.assertFalse(dedup.constant_profile_hot((7, 2, None, '')))
        self.assertFalse(dedup.constant_profile_hot((7, 2, (1, 99999), '')))
        self.assertTrue(dedup.constant_profile_hot((7, 2, (1, 100000), '')))

    def test_hot_member_is_unchanged_while_cold_members_merge(self):
        text = source([const_function('00000010','10','1111','2222'),
                       const_function('00000020','20','3333','4444'),
                       const_function('00000030','30','5555','6666')])
        records = {'sub_00000010': (99, 2, (1,100000), '')}
        hot_body = source([const_function('00000010','10','1111','2222')])
        out, info = dedup.dedup_constants(text, {'sub_00000020','sub_00000030'}, records,
                                          min_body=16, economy=False)
        self.assertIn(hot_body, out)
        self.assertEqual(info['counts']['cd_preserved_profile_hot'], 1)
        self.assertEqual(set(info['rewritten']), {'sub_00000020','sub_00000030'})

    def test_instrumentation_skips_dedup_even_with_profiles_present(self):
        builder.configure_edition('toe')
        with patch.object(builder, 'PGO_GENERATE', True), patch.object(builder, 'PGO_USE', False), \
             patch.object(dedup, 'cold_set', side_effect=AssertionError('training consulted cold profile')):
            _, transformed = builder.transform_source(ROOT / 'generated/game-x86/game_0041.c', True)
        self.assertNotIn(b'h5_cdedup_', transformed)
        self.assertIn(b'void sub_00465610(void)', transformed)
        self.assertIn(b'void sub_00465640(void)', transformed)

if __name__ == '__main__':
    unittest.main()
