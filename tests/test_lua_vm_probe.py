"""Execute the production Lua VM against independently lifted edition bodies.

No game-derived C or runtime FP helpers are fixtures. See the fixture README
for inputs, limitations and the HOMM5_LUA_VM_SOURCE mutation entry point.
"""
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]
FIXTURES = ROOT / "tests/fixtures/lua_vm_probe"
sys.path.insert(0, str(ROOT / "tools"))

EDITIONS = (
    ("toe", "toe", "game-x86/game_0074.c", "sub_004C8CB0", "call-protocol"),
    ("vanilla", "van", "vanilla/game-x86/game_0068.c", "sub_004A8980", "call-protocol-vanilla"),
    ("hof", "hof", "hof/game-x86/game_0394.c", "sub_008CB7A0", "call-protocol-hof"),
)


def function_body(text, symbol):
    """Keep the first canonical body, excluding the following lifted functions."""
    match = re.search(r"^void " + re.escape(symbol) + r"\(void\) \{\r?$", text, re.M)
    if not match:
        raise AssertionError("missing lifted function: " + symbol)
    end = re.search(r"^\}", text[match.end():], re.M)
    if not end:
        raise AssertionError("unterminated lifted function: " + symbol)
    return text[match.start():match.end() + end.end()] + "\n"


def input_root():
    # Worktrees commonly share generated/ through a junction. That explicit
    # project input also identifies its existing call-protocol summaries.
    override = os.environ.get("HOMM5_LUA_PROBE_INPUT_ROOT")
    candidates = [Path(override)] if override else [ROOT, (ROOT / "generated").resolve().parent]
    missing = []
    for candidate in dict.fromkeys(candidates):
        required = [candidate / "generated" / row[2] for row in EDITIONS]
        required += [candidate / "build" / row[4] / name
                     for row in EDITIONS for name in ("summary.json", "x87.json")]
        absent = [str(path) for path in required if not path.is_file()]
        if not absent:
            return candidate
        missing.extend(absent)
    raise unittest.SkipTest("Lua VM behavioral probe needs generated edition bodies and "
                            "call-protocol summary.json/x87.json; missing: " + "; ".join(missing))


def compiler_environment():
    """Same VS/SDK discovery as test_static_tls.compile_probe; NDK clang for C atomics."""
    from android_tools import CLANG
    if os.name != "nt" or not CLANG.is_file():
        raise unittest.SkipTest("Lua VM probe requires Windows x64, project NDK clang and MSVC/SDK")
    vswhere = Path(r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe")
    if not vswhere.is_file():
        raise unittest.SkipTest("Lua VM probe requires Visual Studio Build Tools (vswhere missing)")
    installation = subprocess.check_output(
        [str(vswhere), "-latest", "-products", "*", "-property", "installationPath"],
        text=True, timeout=10).strip()
    versions = sorted((Path(installation) / "VC/Tools/MSVC").glob("*")) if installation else []
    sdk = Path(r"C:\Program Files (x86)\Windows Kits\10")
    kits = sorted((sdk / "Lib").glob("*"))
    if not versions or not kits:
        raise unittest.SkipTest("Lua VM probe requires MSVC x64 and Windows SDK libraries")
    msvc, version = versions[-1], kits[-1].name
    linker = msvc / "bin/Hostx64/x64/link.exe"
    includes = [msvc / "include", sdk / f"Include/{version}/ucrt"]
    libraries = [msvc / "lib/x64", sdk / f"Lib/{version}/ucrt/x64", sdk / f"Lib/{version}/um/x64"]
    if not all(path.exists() for path in [linker, *includes, *libraries]):
        raise unittest.SkipTest("Lua VM probe requires complete MSVC x64/Windows SDK installation")
    flags = ["--target=x86_64-pc-windows-msvc", "-O2", "-std=gnu11", "-ffp-contract=off",
             "-fno-math-errno", "-fno-strict-aliasing", "-fwrapv", "-Wno-unused-value",
             "-D_CRT_SECURE_NO_WARNINGS"]
    for path in includes:
        flags += ["-isystem", str(path)]
    return CLANG, linker, flags, libraries


def prepare_inputs(out, inputs):
    from build_android import round_x87_precision
    from protocol_transform import Protocol, apply_protocol
    from x87_locals import Plan, apply_x87

    for path in FIXTURES.glob("*.h"):
        shutil.copyfile(path, out / path.name)
    shutil.copyfile(FIXTURES / "probe.c", out / "probe.c")

    runtime = (ROOT / "android/runtime/recomp_types.h").read_text(encoding="utf-8")
    first = runtime.index("static inline double fp_round_cw(")
    last = runtime.index("#define fp_f32(v) fp_f32_round(v)", first)
    fp = runtime[first:last + len("#define fp_f32(v) fp_f32_round(v)")]
    (out / "host_fpu_live.h").write_text(
        '#include <math.h>\n#include <string.h>\nextern uint16_t g_fpu_cw;\n'
        'extern uint64_t g_fp_round_mask, g_fp_store_mask;\n' + fp.replace("VOID_HIDDEN ", "") + "\n",
        encoding="utf-8")

    tables, helpers = ["#include <stdint.h>"], set()
    for edition, short, relative, symbol, protocol_dir in EDITIONS:
        raw = function_body((inputs / "generated" / relative).read_text(encoding="utf-8"), symbol)
        jt = re.search(r"MEM32\(eax \* 4 \+ (0x[0-9A-Fa-f]+)\)", raw)
        counter = re.search(r"MEM32\((0x[0-9A-Fa-f]+)\) = MEM32\(\1\) \+ edi", raw)
        targets = re.findall(r"case (0x[0-9A-Fa-f]+)u: goto", raw)
        assert jt and counter and len(targets) == 49, "unexpected lifted VM layout: " + symbol
        tables += [f"static const uint32_t {edition}_jt = {jt[1]}u;",
                   f"static const uint32_t {edition}_counter = {counter[1]}u;",
                   f"static const uint32_t {edition}_targets[49] = {{" +
                   ",".join(target + "u" for target in targets) + "};"]
        # Use the builder's numerical and ABI passes. No cached private oracle,
        # PE data, copied fp implementation or hardcoded call masks are used.
        protocol_path = inputs / "build" / protocol_dir
        proto = Protocol(protocol_path / "summary.json", full=(symbol,), edition=edition)
        proto.generated = inputs / "generated" / ("" if edition == "toe" else edition)
        body = round_x87_precision(raw.encode())
        body = apply_protocol(body, proto, "game")
        plan = Plan(protocol_path / "x87.json", edition=edition)
        body = apply_x87(body, plan).decode()
        assert body.count("fp_pc(") == 6, "expected six transformed precision sites"
        # sub_004C8CB0 contains lift32_ and fp_occupy, so x87_locals refuses it
        # (SKIP_BODY). The replayed body stays on the global stack.
        assert "double _x87s0" not in body, "VM body was localized despite lift32_/fp_occupy"
        assert "fp_push(" in body and "lift32_status" in body, "VM x87 window form missing"
        body = body.replace(f"void {symbol}(void)", f"void lifted_{short}(void)", 1)
        helpers.update(int(va, 16) for va in re.findall(r"RECOMP_CALL_P\(sub_([0-9A-Fa-f]+),", body))
        body = re.sub(r"RECOMP_CALL_P\(sub_([0-9A-Fa-f]+),\s*", r"host_call_p(0x\1, ", body)
        assert "RECOMP_CALL(" not in body and "RECOMP_CALL_P(" not in body
        (out / f"lifted_{short}.c").write_text('#include "mini_recomp.h"\n' + body, encoding="utf-8")
    (out / "lift_tables.h").write_text("\n".join(tables) + "\n", encoding="utf-8")

    shim = ['#include "production_adapter.h"', '#include <stdarg.h>',
            'int production_logs, production_lifted_calls;',
            'const char *void_data_dir(void) { return "."; }',
            'void void_log(const char *fmt, ...) { va_list ap; va_start(ap,fmt); '
            'vprintf(fmt,ap); puts(""); va_end(ap); ++production_logs; }']
    for _, short, _, _, _ in EDITIONS:
        shim += [f"void native_{short}(void); void lifted_{short}(void);",
                 f"void fallback_{short}(void) {{ ++production_lifted_calls; lifted_{short}(); }}"]
    shim += ['void lua_vm_execute(int ed) { switch(ed) { case 0: native_toe(); break; '
             'case 1: native_van(); break; default: native_hof(); } }']
    for va in sorted(helpers):
        shim += [f"static void helper_{va:08X}(void) {{ guest_call_body(0x{va:08X}u); }}"]
    shim += ['recomp_func_t void_resolve(uint32_t va) { switch(va) {']
    for va in sorted(helpers):
        shim += [f"case 0x{va:08X}u: return helper_{va:08X};"]
    shim += ['default: fprintf(stderr,"unresolved %x\\n",va); abort(); } }']
    (out / "bridge.c").write_text("\n".join(shim), encoding="utf-8")


class LuaVmProbeTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        inputs = input_root()
        clang, linker, flags, libraries = compiler_environment()
        cls.started = time.monotonic()
        cls.temp = tempfile.TemporaryDirectory(prefix="homm5-lua-probe-")
        cls.addClassCleanup(cls.temp.cleanup)
        cls.out = Path(cls.temp.name)
        prepare_inputs(cls.out, inputs)
        source = Path(os.environ.get("HOMM5_LUA_VM_SOURCE", ROOT / "android/host/lua_vm.c")).resolve()
        if not source.is_file():
            raise AssertionError("requested production VM source missing: " + str(source))
        objects = []
        for name in ("probe", "bridge", "lifted_toe", "lifted_van", "lifted_hof"):
            obj = cls.out / (name + ".obj")
            cls.checked([str(clang), *flags, "-I" + str(cls.out), "-c", str(cls.out / (name + ".c")), "-o", str(obj)])
            objects.append(str(obj))
        for index, (_, short, _, symbol, _) in enumerate(EDITIONS):
            obj = cls.out / ("native_" + short + ".obj")
            cls.checked([str(clang), *flags, "-I" + str(cls.out), "-I" + str(ROOT / "android/host"),
                         "-include", str(cls.out / "production_adapter.h"), f"-DLUA_VM_EDITION={index}",
                         f"-D{symbol}=native_{short}", f"-D{symbol}_lifted=fallback_{short}",
                         "-c", str(source), "-o", str(obj)])
            objects.append(str(obj))
        cls.exe = cls.out / "probe.exe"
        cls.checked([str(linker), "/nologo", "/out:" + str(cls.exe), "/defaultlib:libcmt",
                     "/defaultlib:oldnames", *["/libpath:" + str(path) for path in libraries], *objects])

    @classmethod
    def checked(cls, command, cwd=None, timeout=30):
        result = subprocess.run(command, cwd=cwd or cls.out, capture_output=True, text=True, timeout=timeout)
        if result.returncode:
            output = result.stdout + result.stderr
            if len(output) > 24000:
                output = output[:12000] + "\n... diagnostics truncated ...\n" + output[-12000:]
            raise AssertionError("probe command failed: " + str(command) + "\n" +
                                 output)
        return result.stdout

    def test_exact_bits_abi_reentry_and_backedge_handover(self):
        work = self.out / "differential"
        work.mkdir()
        (work / "lua-native").write_bytes(b"")
        output = self.checked([str(self.exe)], work)
        self.assertIn("PASS 1953 FAIL 0", output)
        self.assertIn("opcodes covered 49/49 missing 0", output)
        self.assertNotIn("FAIL ", output.replace("FAIL 0", ""))
        self.assertEqual(output.count("Lua VM: native (flag lua-native)\n"), 3)
        print("Lua VM differential: 1953 checks, 49/49 opcodes, three editions")

    def test_flag_cache_and_single_log_in_fresh_processes(self):
        for mode, expected, message in (("lifted-cache", 6, "Lua VM: lifted (default)"),
                                        ("flag", 0, "Lua VM: native (flag lua-native)")):
            with self.subTest(initial_mode=mode):
                work = self.out / mode
                work.mkdir()
                output = self.checked([str(self.exe), mode], work)
                self.assertEqual(output.splitlines().count(message), 3)
                self.assertEqual(sum(line.startswith("Lua VM:") for line in output.splitlines()), 3)
                self.assertIn(f"PASS cache mode={mode} entries=6 logs=3 lifted={expected} counter=1", output)
        print(f"Lua VM build + differential + fresh-process cache checks: {time.monotonic() - self.started:.2f}s")

    def test_seeded_randomized_operands_and_complete_world(self):
        work = self.out / "randomized"
        work.mkdir()
        (work / "lua-native").write_bytes(b"")
        iterations = int(os.environ.get("HOMM5_LUA_FUZZ_ITERATIONS", "64"))
        count = iterations * 3 * 49
        output = self.checked([str(self.exe), "fuzz"], work, timeout=max(30, iterations * 2))
        self.assertIn(f"PASS {count} FAIL 0", output)
        self.assertIn(f"FUZZ complete cases={count} seed=4C8CB049", output)
        self.assertEqual(len(re.findall(r"^FUZZ ed=\d op=\d+ cases=", output, re.M)), 147)
        print(f"Lua VM seeded differential: {count} checks, seed=4C8CB049, "
              f"total elapsed={time.monotonic() - self.started:.2f}s")


if __name__ == "__main__":
    unittest.main()
