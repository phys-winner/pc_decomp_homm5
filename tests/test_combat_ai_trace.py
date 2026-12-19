"""Source contracts for the observational combat controller dispatch hook."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / 'android/host/combat_ai_trace.c').read_text()


class CombatAITraceTests(unittest.TestCase):
    def test_edition_addresses(self):
        for edition, body, table, offset in (
            ('toe', '00C97930', '00E91D38', '24'),
            ('vanilla', '00A15250', '00E46B54', '24'),
            ('hof', '009DD6B0', '00E18D78', '54'),
        ):
            self.assertIn(f'edition = "{edition}"; body = 0x{body}u; table = 0x{table}u; result_offset = 0x{offset}u;', SOURCE)
        self.assertIn('#ifndef HOMM5_LEGACY_UI', SOURCE)
        self.assertIn("HOMM5_EDITION[0] == 'h'", SOURCE)

    def test_gate_and_signature_before_install(self):
        gate = SOURCE.index('if (!void_verbose && access(path, F_OK)) return;')
        signature = SOURCE.index('!void_vm_readable(table, 4) || MEM32(table) != body')
        find = SOURCE.index('original_combat_ai = void_dispatch_find(body);')
        install = SOURCE.index('void_dispatch_add(body, combat_ai_trace);')
        self.assertLess(gate, signature)
        self.assertLess(signature, find)
        self.assertLess(find, install)
        self.assertIn('%s/combat_ai_trace', SOURCE)
        self.assertIn('if (!original_combat_ai)', SOURCE)

    def test_original_owns_ret_8_and_guest_state(self):
        wrapper = SOURCE.split('static void combat_ai_trace(void)', 1)[1].split('void void_combat_ai_trace_init', 1)[0]
        self.assertEqual(wrapper.count('original_combat_ai();'), 1)
        self.assertNotRegex(wrapper, r'\bg_\w+\s*(?:=(?!=)|\+=|-=|\+\+|--)')
        self.assertNotRegex(wrapper, r'\bMEM\d+\([^\n]*\)\s*=(?!=)')
        self.assertNotIn('void_call_guest', SOURCE)
        self.assertNotRegex(SOURCE, r'\bsub_[0-9A-Fa-f]+')
        self.assertIn('ret 8', SOURCE)
        # All calls in the wrapper are host observations or the saved original.
        code = re.sub(r'"(?:\\.|[^"\\])*"', '""', wrapper)
        self.assertEqual(set(re.findall(r'\b(\w+)\s*\(', code)), {
            'void_monotonic_ns', 'original_combat_ai', 'if', 'while',
            'void_vm_readable', 'MEM32', 'MEM8', 'void_log',
        })
        self.assertLess(wrapper.index('before = void_monotonic_ns()'), wrapper.index('original_combat_ai();'))
        self.assertLess(wrapper.index('original_combat_ai();'), wrapper.index('after = void_monotonic_ns()'))

    def test_guarded_payload_and_cap(self):
        self.assertIn('if (lines >= 4000) return;', SOURCE)
        self.assertIn('void_vm_readable(controller + result_offset, 4)', SOURCE)
        self.assertIn('void_vm_readable(command, 4)', SOURCE)
        self.assertIn('size < 0x40 && void_vm_readable(command + size, 1)', SOURCE)
        self.assertIn('[combat-ai] ed=%s n=%llu us=%llu cmd=%08X b=%s', SOURCE)

    def test_registration_after_modules_start(self):
        main = (ROOT / 'android/host/main.c').read_text()
        self.assertLess(main.index('if (!void_modules_start())'), main.index('void_combat_ai_trace_init();'))
        self.assertIn('void void_combat_ai_trace_init(void);', (ROOT / 'android/host/host.h').read_text())


if __name__ == '__main__':
    unittest.main()
