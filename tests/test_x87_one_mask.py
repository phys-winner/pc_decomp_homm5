"""RECOMP_X87_ONE_MASK (recomp_types.h): one mask for both x87 roundings against the two masks it replaces.

The ARM64 code of both headers runs under Unicorn on the same values, for every precision and rounding control; the slow
calls are the functions of android/host/core.c. Results are compared bit for bit, NaNs included."""
import io
from pathlib import Path
import random
import re
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import build_android as B

try:
    import unicorn
    from unicorn import arm64_const as R
    from elftools.elf.elffile import ELFFile
except ImportError:
    unicorn = None

CASES = 60000
SOURCE = """#include "recomp_types.h"
%s
void t_cw(unsigned cw) { fp_set_cw(cw); }
void t_round(const double *in, double *out, long n) { for (long i = 0; i < n; i++) out[i] = fp_pc(in[i]); }
void t_store(const double *in, double *out, long n) { for (long i = 0; i < n; i++) { float f = fp_f32(in[i]); out[i] = 0; *(float *)&out[i] = f; } }
void t_chain(const double *in, double *out, long n)
{
    for (long i = 0; i + 2 < n; i++) {
        double x = fp_pc(in[i] * in[i + 1]);
        x = fp_pc(x + in[i + 2]);
        float f = fp_f32(x);
        out[i] = 0; ((float *)&out[i])[0] = f; ((float *)&out[i])[1] = (float)fp_pc(x - f);
    }
}
"""
OLD_STATE = """uint16_t g_fpu_cw_store; VOID_HIDDEN uint16_t g_fpu_cw = 0x027F;
VOID_HIDDEN uint64_t g_fp_round_mask = ~0ull, g_fp_store_mask = ~0ull;"""


def slow_calls():
    core = (ROOT / "android/host/core.c").read_text(encoding="utf-8").replace("\r\n", "\n")
    return re.search(r"#ifdef RECOMP_X87_ONE_MASK\n(.*?)#endif", core, re.S)[1]


class Image:
    BASE, LR, STACK, DATA, SIZE = 0x10000000, 0x20000000, 0x30000000, 0x40000000, 0x400000

    def __init__(self, folder, name, flags, extra):
        source, obj, so = folder / (name + ".c"), folder / (name + ".o"), folder / (name + ".so")
        source.write_text(SOURCE % extra, encoding="utf-8")
        kwargs = dict(cwd=ROOT, capture_output=True, text=True, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        result = subprocess.run([str(B.CLANG), *B.GENERATED_FLAGS, "-DRECOMP_PLAIN_MEMORY", *flags, "-c", str(source), "-o", str(obj)], **kwargs)
        assert result.returncode == 0, result.stderr[-3000:]
        result = subprocess.run([str(Path(B.CLANG).with_name("ld.lld.exe" if sys.platform == "win32" else "ld.lld")), "-shared",
                                 "-m", "aarch64linux", "-Bsymbolic", "-z", "norelro", str(obj), "-o", str(so)], **kwargs)
        assert result.returncode == 0, result.stderr[-3000:]
        elf = ELFFile(io.BytesIO(so.read_bytes()))
        self.symbols = {s.name: self.BASE + s["st_value"] for s in elf.get_section_by_name(".symtab").iter_symbols() if s.name}
        self.uc = unicorn.Uc(unicorn.UC_ARCH_ARM64, unicorn.UC_MODE_ARM)
        self.uc.reg_write(R.UC_ARM64_REG_CPACR_EL1, 3 << 20)
        for at, size in ((self.BASE, 0x100000), (self.LR, 0x1000), (self.STACK, 0x10000), (self.DATA, 2 * self.SIZE)):
            self.uc.mem_map(at, size)
        for segment in elf.iter_segments():
            if segment["p_type"] == "PT_LOAD":
                self.uc.mem_write(self.BASE + segment["p_vaddr"], segment.data())
        for section in (".rela.dyn", ".rela.plt"):
            table = elf.get_section_by_name(section)
            for rel in table.iter_relocations() if table else ():
                symbol = elf.get_section_by_name(".dynsym").get_symbol(rel["r_info_sym"]) if rel["r_info_sym"] else None
                value = (self.symbols[symbol.name] if symbol else self.BASE) + rel["r_addend"]
                self.uc.mem_write(self.BASE + rel["r_offset"], struct.pack("<Q", value))

    def call(self, name, *args):
        self.uc.reg_write(R.UC_ARM64_REG_SP, self.STACK + 0xF000)
        self.uc.reg_write(R.UC_ARM64_REG_LR, self.LR)
        for i, value in enumerate(args):
            self.uc.reg_write(R.UC_ARM64_REG_X0 + i, value)
        self.uc.emu_start(self.symbols[name], self.LR)

    def run(self, name, data):
        self.uc.mem_write(self.DATA, data)
        self.uc.mem_write(self.DATA + self.SIZE, bytes(len(data)))
        self.call(name, self.DATA, self.DATA + self.SIZE, len(data) // 8)
        return bytes(self.uc.mem_read(self.DATA + self.SIZE, len(data)))


def values(rng, count):
    out = [0.0, -0.0, 1.0, -1.0, float("inf"), float("-inf"), 2.0 ** -126, 2.0 ** -149, 2.0 ** -150, 5e-324, 3.4028235677973366e38, 1.7976931348623157e308]
    raw = [struct.pack("<d", v) for v in out] + [struct.pack("<Q", v) for v in (0x7FF8000000000000, 0xFFF8000012345678, 0x7FF0000000000001)]
    while len(raw) < count:
        kind = rng.randrange(5)
        if kind == 0: raw.append(struct.pack("<Q", rng.getrandbits(64)))
        elif kind == 1: raw.append(struct.pack("<d", rng.uniform(-1000, 1000)))
        elif kind == 2: raw.append(struct.pack("<d", struct.unpack("<f", struct.pack("<f", rng.uniform(-1000, 1000)))[0]))
        elif kind == 3: raw.append(struct.pack("<Q", (rng.getrandbits(35) << 29) & (1 << 64) - 1 | rng.choice((0x10000000, 0xFFFFFFF, 0x10000001, 1, 0x1FFFFFFF))))   # at the ties
        else: raw.append(struct.pack("<d", rng.uniform(-1, 1) * 10.0 ** rng.randrange(-45, 39)))
    return b"".join(raw)


@unittest.skipIf(unicorn is None, "unicorn and pyelftools are needed")
class X87OneMaskTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        folder = Path(cls.temp.name)
        cls.old = Image(folder, "old", [], OLD_STATE)
        cls.new = Image(folder, "new", ["-DRECOMP_X87_ONE_MASK"], OLD_STATE + "\n" + slow_calls())
        cls.block = Image(folder, "block", ["-DRECOMP_X87_ONE_MASK", "-DRECOMP_STATE_BLOCK"], "recomp_state_t recomp_state;\n" + slow_calls())

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def test_every_control_word_bit_for_bit(self):
        rng, compared, slow = random.Random(11), 0, 0
        for control in range(16):
            cw = 0x007F | (control & 3) << 8 | (control >> 2) << 10
            for image in (self.old, self.new, self.block):
                image.call("t_cw", cw)
            data = values(rng, CASES)
            for name in ("t_round", "t_store", "t_chain"):
                want = self.old.run(name, data)
                for image in (self.new, self.block):
                    got = image.run(name, data)
                    if got != want:
                        at = next(i for i in range(0, len(want), 8) if got[i:i + 8] != want[i:i + 8])
                        self.fail(f"{name} cw {cw:04X} value {data[at:at + 24].hex()}: {got[at:at + 8].hex()} is not {want[at:at + 8].hex()}")
                    compared += len(data) // 8
        self.assertEqual(compared, 16 * 3 * 2 * CASES)

    def test_the_games_control_word_differs_from_no_rounding(self):
        """The test can fail: rounding of 0x0C7F is not the identity on these values."""
        data = values(random.Random(3), 2000)
        self.new.call("t_cw", 0x0C7F)
        chopped = self.new.run("t_round", data)
        self.new.call("t_cw", 0x037F)
        self.assertNotEqual(chopped, self.new.run("t_round", data))


if __name__ == "__main__":
    unittest.main()
