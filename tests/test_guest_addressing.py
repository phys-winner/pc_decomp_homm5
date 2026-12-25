"""Displacements as macro arguments and the 64-bit ESP local (tools/guest_addressing.py)."""
from pathlib import Path
import random
import re
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import build_android
import guest_addressing
from guest_addressing import fold_addresses

HEAD, TAIL = "void sub_00401000(void) {\n", "\n}\n"
WINDOW, BASE, TOP = 1 << 32, 0x2000000000, 0xFFFE0000


def body(statements):
    return fold_addresses((HEAD + statements + TAIL).encode("latin1")).decode("latin1")[len(HEAD):-len(TAIL)]


class GuestAddressingTest(unittest.TestCase):
    def test_displacement_becomes_an_argument(self):
        self.assertEqual(body("eax = MEM32(esi + 0x10);"), "eax = MEM32_AT(esi, 0x10);")
        self.assertEqual(body("eax = MEM8(eax + ecx * 4 + 0x8);"), "eax = MEM8_AT(eax + ecx * 4, 0x8);")
        self.assertEqual(body("*(float*)ADDR(esp + 0x14) = f;"), "*(float*)ADDR_SP(esp, 0x14) = f;")
        self.assertEqual(body("eax = MEM32(esp);"), "eax = MEM32_SP(esp, 0x0);")

    def test_a_negative_displacement_needs_a_stack_base(self):
        # [eax - 4] with eax = 0 faults on x86; below the guest window lies the state block.
        for text in ("eax = MEM32(eax + (-0x4));", "eax = MEM32(ebp + (-0x4));", "eax = MEM32(ecx + eax * 4 + (-0x8));",
                     "eax = MEM32(esi + 0xFFFFFFF0u);"):
            self.assertEqual(body(text), text)
        self.assertEqual(body("ebp = esp; eax = MEM32(ebp + (-0x4));"), "ebp = esp; eax = MEM32_AT(ebp, -0x4);")
        self.assertEqual(body("eax = MEM32(esp + (-0x4));"), "eax = MEM32_SP(esp, -0x4);")

    def test_the_frame_of_one_body_does_not_count_for_the_next(self):
        text = (HEAD + "ebp = esp;" + TAIL + HEAD.replace("1000", "2000") + "eax = MEM32(ebp + (-0x4));" + TAIL).encode()
        self.assertEqual(fold_addresses(text), text)

    def test_far_and_plain_forms_stay(self):
        for text in ("eax = MEM32(esi + 0x10001);", "eax = MEM32(esi);", "eax = MEM32(0xD12345u);", "eax = MEM32(FS_BASE + (0));"):
            self.assertEqual(body(text), text)

    def test_esp_keeps_a_zero_extended_value(self):
        self.assertEqual(body("esp = esp - 0x14u;"), "esp = esp - 0x14u;")
        self.assertEqual(body("esp += 4;"), "esp += 4;")
        self.assertEqual(body("esp = esp + 0xFFFFFF9Cu;"), "esp = (uint32_t)(esp + 0xFFFFFF9Cu);")
        self.assertEqual(body("esp = esp - eax;"), "esp = (uint32_t)(esp - eax);")
        self.assertEqual(body("esp += eax;"), "esp = (uint32_t)(esp + (eax));")
        self.assertEqual(body("esp = ebp;"), "esp = ebp;")

    def test_idempotent_and_no_new_condition(self):
        text = (HEAD + "ebp = esp; esp = esp - ecx; if (MEM32(ebp + (-0x4)) == MEM8(esi + 0x4)) goto L; eax = MEM32(esp + 0x8);" + TAIL).encode()
        once = fold_addresses(text)
        self.assertEqual(fold_addresses(once), once)
        for token in (b"?", b"if (", b"goto", b"&&", b"||"):
            self.assertEqual(once.count(token), text.count(token))

    def test_the_two_sums_name_the_same_byte_or_none(self):
        """For every accepted form: where the old address is accessible, the new one is that byte; where the sums differ,
        the old access faults (above the user range or in the first 64 KiB) and the new one leaves the accessible part too."""
        rng = random.Random(5)
        edges = [0, 1, 3, 4, 0xFFFF, 0x10000, TOP - 4, TOP, WINDOW - 0x10000, WINDOW - 4, WINDOW - 1]
        for _ in range(200000):
            base = rng.choice(edges) if rng.random() < .3 else rng.getrandbits(32)
            disp = rng.choice((1, -1)) * rng.choice((0, 1, 4, 8, 0xFFFF, 0x10000, rng.randrange(0x10001)))
            old, new = BASE + (base + disp) % WINDOW, BASE + base + disp
            if old != new:
                self.assertFalse(0x10000 <= old - BASE < TOP, (hex(base), disp))
                self.assertFalse(0 <= new - BASE < WINDOW, (hex(base), disp))
                if disp < 0:      # only a stack base gets here: it is never within 64 KiB of address 0
                    self.assertLess(base, 0x10000)

    def test_limit_matches_the_guards(self):
        header = (ROOT / "android/host/host.h").read_text(encoding="utf-8")
        guard = int(re.search(r"VOID_GUEST_GUARD (0x[0-9A-Fa-f]+)", header)[1], 16)
        self.assertGreaterEqual(guard, guest_addressing.LIMIT + 16)

    def test_tests_and_oracles_keep_the_plain_text(self):
        self.assertFalse(build_android.GUEST_ADDRESSING)


if __name__ == "__main__":
    unittest.main()
