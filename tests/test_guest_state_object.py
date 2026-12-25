"""The guest state block is an object of its own (RECOMP_STATE_BLOCK, recomp_types.h).

A first design put the block directly below g_guest_mem, so that one register reached both. Its addresses were then out of
the object they were computed from: the optimiser merged a load of a guest word with a load of a register into one load
through a chosen pointer, and dead store elimination took the store of ECX before it for dead. The differential test found
it in sub_1301A28F of msvcr71 (ToE battle); that case is kept here (fixtures/guest_state_object_case.json: registers, the
guest words read, the answers of the calls). The function runs as ARM64 code under Unicorn, built without and with the
code generation features, and with the block below the window, which must be caught."""
import io
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import build_android as B
import guest_addressing

try:
    import unicorn
    from unicorn import arm64_const as R
    from elftools.elf.elffile import ELFFile
except ImportError:
    unicorn = None

CASE = json.loads((ROOT / "tests/fixtures/guest_state_object_case.json").read_text(encoding="utf-8"))
SOURCE, PROFILE = ROOT / CASE["source"], ROOT / "build/pgo/homm5.profdata"
REGISTERS = ("edi", "esi", "ebp", "ebx", "eax", "ecx", "esp", "edx")        # order of recomp_state_t
BELOW = "#undef g_%s\n#define g_%s (((recomp_state_t *)(void *)(g_guest_mem - sizeof(recomp_state_t)))->r_%s)\n"
WINDOW, CODE, STUB, STACK, DATA = 0x2000000000, 0x10000000, 0x20000000, 0x30000000, 0x40000000
STATE_SIZE = 4416


def build(folder, name, features, below=False):
    """The production text and flags of the file (PGO profile when there is one), linked alone."""
    text = B.transform_source(SOURCE, True)[1]
    if "-DRECOMP_FLAT_DISP" in features:
        text = guest_addressing.fold_addresses(text)
    text = text.decode()
    if below:
        at = text.index("\n", text.rindex("#include")) + 1
        text = text[:at] + "".join(BELOW % (r, r, r) for r in REGISTERS) + text[at:]
    source, obj, state, state_obj, so = (folder / (name + s) for s in (".c", ".o", "-state.c", "-state.o", ".so"))
    source.write_text(text, encoding="utf-8", newline="\n")
    core = (ROOT / "android/host/core.c").read_text(encoding="utf-8")
    core = core[core.index("#ifdef RECOMP_STATE_BLOCK\n#include"):core.index("#endif\n", core.index("#define VOID_ENTER_RING")) + 7]
    state.write_text('#include "recomp_types.h"\n' + core, encoding="utf-8", newline="\n")
    off = set(B.CODEGEN.values())
    flags = [f for f in B.GENERATED_FLAGS if f not in off] + list(features) + ["-DRECOMP_LOCAL_REGS", "-DRECOMP_PLAIN_MEMORY"]
    if PROFILE.exists():
        flags += ["-fprofile-instr-use=" + PROFILE.as_posix(), "-Wno-everything"]
    kwargs = dict(cwd=ROOT, capture_output=True, text=True, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    lld = Path(B.CLANG).with_name("ld.lld" + (".exe" if os.name == "nt" else ""))
    for command in ([str(B.CLANG), *flags, *B.module_compile_flags(SOURCE.parent.name), "-I" + SOURCE.parent.relative_to(ROOT).as_posix(),
                     "-c", str(source), "-o", str(obj)],
                    [str(B.CLANG), *(f for f in flags if not f.startswith("-fprofile")), "-Iandroid/host", "-c", str(state), "-o", str(state_obj)],
                    [str(lld), "-shared", "-m", "aarch64linux", "-z", "norelro", "--unresolved-symbols=ignore-all", "-Bsymbolic", str(obj), str(state_obj), "-o", str(so)]):
        result = subprocess.run(command, **kwargs)
        assert result.returncode == 0, result.stderr[-3000:]
    return so


def run(so, below=False):
    """[(callee, registers at the call)...], the registers and the guest words at the end; None where the run left its memory."""
    elf = ELFFile(io.BytesIO(so.read_bytes()))
    symbols = {s.name: CODE + s["st_value"] for s in elf.get_section_by_name(".symtab").iter_symbols() if s.name and s["st_shndx"] != "SHN_UNDEF"}
    uc = unicorn.Uc(unicorn.UC_ARCH_ARM64, unicorn.UC_MODE_ARM)
    uc.reg_write(R.UC_ARM64_REG_CPACR_EL1, 3 << 20)
    size = max(s["p_vaddr"] + s["p_memsz"] for s in elf.iter_segments() if s["p_type"] == "PT_LOAD") + 0xFFFF & ~0xFFFF
    for at, length in ((CODE, size), (STUB, 0x10000), (STACK, 0x20000), (DATA, 0x100000), (WINDOW - 0x10000, 0x10000)):
        uc.mem_map(at, length)
    for segment in elf.iter_segments():
        if segment["p_type"] == "PT_LOAD":
            uc.mem_write(CODE + segment["p_vaddr"], segment.data())
    uc.mem_write(STUB, b"\xc0\x03\x5f\xd6" * 0x4000)
    places, stubs = {"g_guest_mem": WINDOW}, {}         # what the file does not define: a function gets a stub, a global a word
    for symbol in elf.get_section_by_name(".dynsym").iter_symbols():
        if symbol["st_shndx"] == "SHN_UNDEF" and symbol.name and symbol.name != "g_guest_mem":
            if symbol.name.startswith("g_"):
                places[symbol.name] = DATA + 0x100 * len(places)
            else:
                places[symbol.name] = STUB + 0x100 + 16 * len(stubs)
                stubs[places[symbol.name]] = symbol.name
    for section in (".rela.dyn", ".rela.plt"):
        table = elf.get_section_by_name(section)
        for rel in table.iter_relocations() if table else ():
            name = elf.get_section_by_name(".dynsym").get_symbol(rel["r_info_sym"]).name
            value = CODE if not name else places[name] if name in places else symbols[name]
            uc.mem_write(CODE + rel["r_offset"], struct.pack("<Q", value + rel["r_addend"]))
    fields = {"g_flag_k": 32, "g_flag_a": 36, "g_flag_b": 40, "g_flag_cf": 44, "g_fs_base": 88}

    def address(name):
        if name in symbols:
            return symbols[name]
        if name in fields:
            return symbols["recomp_state"] + fields[name]
        return (WINDOW - STATE_SIZE if below else symbols["recomp_state"]) + 4 * REGISTERS.index(name[2:])

    def write(name, value):
        uc.mem_write(address(name), struct.pack("<I", value))

    def registers():
        return tuple(struct.unpack("<I", uc.mem_read(address("g_" + r), 4))[0] for r in REGISTERS)

    for name, value in CASE["registers"].items():
        write(name, value)
    for word in CASE["memory"]:
        page = WINDOW + (int(word, 16) & ~0xFFF)
        try:
            uc.mem_map(page, 0x1000)
        except unicorn.UcError:
            pass                                    # mapped by a word before
    esp = CASE["registers"]["g_esp"]
    for page in range(esp - 0x2000 & ~0xFFF, esp + 0x1000, 0x1000):
        try:
            uc.mem_map(WINDOW + page, 0x1000)
        except unicorn.UcError:
            pass
    for word, value in CASE["memory"].items():
        uc.mem_write(WINDOW + int(word, 16), struct.pack("<I", int(value, 16)))
    calls = []

    def at_stub(uc, at, size, data):
        name = stubs.get(at)
        if name is None:
            return
        calls.append((name, registers()))
        if len(calls) > len(CASE["calls"]) or CASE["calls"][len(calls) - 1][0] != name:
            uc.emu_stop()
            return
        for register, value in zip(("g_eax", "g_ecx", "g_edx", "g_esp"), CASE["calls"][len(calls) - 1][1:]):
            write(register, value)

    uc.hook_add(unicorn.UC_HOOK_CODE, at_stub, begin=STUB, end=STUB + 0xFFFF)
    uc.reg_write(R.UC_ARM64_REG_SP, STACK + 0x1F000)
    uc.reg_write(R.UC_ARM64_REG_LR, STUB)
    try:
        uc.emu_start(symbols[CASE["function"]], STUB, count=100000)
    except unicorn.UcError as error:
        return calls, None, str(error)
    return calls, registers(), {word: bytes(uc.mem_read(WINDOW + int(word, 16), 4)) for word in CASE["memory"]}


class HeaderTest(unittest.TestCase):
    def test_the_state_is_not_addressed_through_the_guest_window(self):
        header = (ROOT / "android/runtime/recomp_types.h").read_text(encoding="utf-8")
        self.assertRegex(header, r'extern __attribute__\(\(visibility\("default"\)\)\) recomp_state_t recomp_state;')
        for line in header.splitlines():
            self.assertNotRegex(line, r"g_guest_mem\s*-", "an address below the window is out of its object")
        for name in ("g_eax", "g_ecx", "g_esp", "g_st_win", "g_fp_sp", "g_flag_k", "g_xmm"):
            self.assertRegex(header, rf"#define {name} \(.*recomp_state\.")


@unittest.skipIf(unicorn is None, "unicorn and pyelftools are needed")
class InitialStateTest(unittest.TestCase):
    """The object starts with the values the separate globals had: both forms of core.c's register file are compiled and
    every byte of every field is compared (a wrong control word or x87 stack position would change the first results)."""

    def section_bytes(self, elf, symbol, offset=0, size=None):
        section = elf.get_section(symbol["st_shndx"])
        at, size = symbol["st_value"] + offset, symbol["st_size"] if size is None else size
        return bytes(size) if section["sh_type"] == "SHT_NOBITS" else section.data()[at:at + size]

    def values(self, folder, block, change=None):
        import common_lib
        names = sorted(common_lib.STATE_BLOCK_NAMES)
        core = (ROOT / "android/host/core.c").read_text(encoding="utf-8")
        core = core[core.index("#ifdef RECOMP_STATE_BLOCK\n#include"):core.index("#endif\n", core.index("#define VOID_ENTER_RING")) + 7]
        state = (ROOT / "android/host/guest_state.inc").read_text(encoding="utf-8")
        if change:
            self.assertEqual(state.count(change[0]), 1, change[0])
            state = state.replace(*change)
        core = core.replace('#include "guest_state.inc"', state)
        source, obj = folder / "initial.c", folder / "initial.o"
        text = '#include "recomp_types.h"\n' + core
        if block:
            text += "const uint64_t places[] = {%s};\n" % ", ".join(f"(uint64_t)((const char *)&({name}) - (const char *)&recomp_state)" for name in names)
        source.write_text(text, encoding="utf-8", newline="\n")
        flags = [f for f in B.GENERATED_FLAGS if f not in set(B.CODEGEN.values()) and not f.startswith("-fprofile")] + (list(B.CODEGEN.values()) if block else [])
        done = subprocess.run([str(B.CLANG), *flags, "-Iandroid/host", "-c", str(source), "-o", str(obj)], cwd=ROOT, capture_output=True, text=True,
                              creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        self.assertEqual(done.returncode, 0, done.stderr[-3000:])
        with obj.open("rb") as file:
            elf = ELFFile(io.BytesIO(file.read()))
        symbols = {s.name: s for s in elf.get_section_by_name(".symtab").iter_symbols() if s.name}
        if not block:
            return {name: self.section_bytes(elf, symbols[name]) for name in names}
        places = struct.unpack("<%dQ" % len(names), self.section_bytes(elf, symbols["places"]))
        return {name: lambda size, at=at: self.section_bytes(elf, symbols["recomp_state"], at, size) for name, at in zip(names, places)}

    def test_initial_values(self):
        with tempfile.TemporaryDirectory() as folder:
            separate = self.values(Path(folder), False)
            for change in (None, (".fpu_cw = 0x027F", ".fpu_cw = 0x037F"), (".fp_sp = RECOMP_X87_SLOTS / 2", ".fp_sp = 0"), (".fpu_cmp = 1", ".fpu_cmp = 0"),
                           (".round_mask = ~0ull", ".round_mask = 0")):
                with self.subTest(change=change):
                    block = self.values(Path(folder), True, change)
                    differs = [name for name, value in separate.items() if block[name](len(value)) != value]
                    self.assertEqual(len(differs), 0 if change is None else 1, differs)
        self.assertEqual(separate["g_fpu_cw"], b"\x7f\x02")
        self.assertTrue(any(separate["g_fp_sp"]))


@unittest.skipIf(unicorn is None, "unicorn and pyelftools are needed")
@unittest.skipUnless(SOURCE.exists(), "the lifted sources are not here")
class RecordedCaseTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.previous = Path.cwd()
        os.chdir(ROOT)
        cls.folder = tempfile.TemporaryDirectory()
        B.configure_edition("toe")
        cls.before = run(build(Path(cls.folder.name), "before", ()))

    @classmethod
    def tearDownClass(cls):
        cls.folder.cleanup()
        os.chdir(cls.previous)

    def test_the_reference_runs_to_its_end(self):
        self.assertEqual([c[0] for c in self.before[0]], [c[0] for c in CASE["calls"]])
        self.assertIsNotNone(self.before[1], self.before[2])

    def test_no_store_is_lost(self):
        for features in ((B.CODEGEN["state"],), tuple(B.CODEGEN.values())):
            with self.subTest(features=features):
                after = run(build(Path(self.folder.name), f"after{len(features)}", features))
                self.assertEqual(after, self.before)

    def test_the_case_catches_the_block_below_the_window(self):
        wrong = run(build(Path(self.folder.name), "below", (B.CODEGEN["state"],), below=True), below=True)
        ecx = REGISTERS.index("ecx")
        self.assertEqual([c[0] for c in wrong[0]], [c[0] for c in self.before[0]])
        self.assertNotEqual([c[1][ecx] for c in wrong[0]], [c[1][ecx] for c in self.before[0]], "the lost store of ECX is not caught")


if __name__ == "__main__":
    unittest.main()
