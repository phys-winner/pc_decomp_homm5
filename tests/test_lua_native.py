"""Production Lua entry selection, call boundary, safety switch and source pins."""
from pathlib import Path
import re
import subprocess
import sys
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import build_android as builder
from port_patches import load_contract, native_overrides, source_digest

ENTRIES = {"toe": "sub_004C8CB0", "vanilla": "sub_004A8980", "hof": "sub_008CB7A0"}
SOURCE = ROOT / "android/host/lua_vm.c"
HEADER = ROOT / "android/host/lua_vm.h"


class LuaNativeTest(unittest.TestCase):
    def test_only_the_editions_own_entry_is_overridden(self):
        self.assertIn(ENTRIES["toe"], builder.NATIVE_OVERRIDES)
        for edition, entry in ENTRIES.items():
            with self.subTest(edition=edition):
                names = set(native_overrides(edition, builder.NATIVE_OVERRIDES))
                self.assertEqual(names & set(ENTRIES.values()), {entry})
                self.assertIn(SOURCE, builder.host_sources())
                self.assertEqual(builder.host_source_flags(SOURCE, edition),
                                 ["-DLUA_VM_EDITION=" + str(list(ENTRIES).index(edition))])
                self.assertEqual(builder.host_source_flags("unrelated.c", edition), [])
        self.assertIn("host_source_flags(original, EDITION)",
                      (ROOT / "tools/build_android.py").read_text())

    @unittest.skipUnless(builder.CLANG.is_file(), "project NDK is unavailable")
    def test_preprocessed_header_selects_matching_entry_and_fallback(self):
        for index, (edition, entry) in enumerate(ENTRIES.items()):
            with self.subTest(edition=edition):
                result = subprocess.run([str(builder.CLANG), "-E", "-P", "-x", "c",
                                         "-DLUA_VM_EDITION=" + str(index), "-include", str(HEADER), "-"],
                                        input="void LUA_VM_LIFTED(void);\n", capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(set(re.findall(r"\bsub_[0-9A-F]{8}(?:_lifted)?\b", result.stdout)),
                                 {entry, entry + "_lifted"})

    def test_override_uses_full_call_protocol(self):
        for edition, entry in ENTRIES.items():
            with self.subTest(edition=edition), patch.object(builder, "EDITION", edition), \
                    patch.object(builder, "_protocol", None), patch.object(builder, "Protocol") as protocol:
                builder.call_protocol()
                self.assertIn(entry, protocol.call_args.kwargs["full"])

    def test_production_uses_runtime_bridge_and_invocation_context(self):
        text = SOURCE.read_text()
        self.assertIn('#include "host.h"', text)
        for forbidden in ("mini_recomp.h", "guest_call_body", "lua_force_fallback", "lua_fallback",
                          "lua_vm_execute_mut", "lua_mutate_nil", "LUA_TEST", "LUA_PROBE"):
            self.assertNotIn(forbidden, text)
        self.assertNotRegex(re.sub(r"/\*.*?\*/", "", text, flags=re.S), r"\bstatic\s+Ctx\b")
        self.assertIn("    Ctx cx;", text)
        self.assertIn("void_resolve(va)();", text)
        self.assertIn("MEM32(g_esp) = RECOMP_RETADDR;", text)
        self.assertIn("RECOMP_BACKEDGE();", text)
        self.assertIn("RECOMP_REGS_LOCALS", text)
        # sub_004C8CB0 has six x87 results. Production inserts fp_pc after each.
        # The native VM rounds once per result inside lua_stack_binop,
        # lua_stack_addi and lua_forloop_fpu, so the source has three sites.
        self.assertEqual(text.count("fp_pc("), 3)
        self.assertIn("#define RECOMP_YIELD_EVERY 0x10000u",
                      (ROOT / "android/runtime/recomp_types.h").read_text())

    def test_flag_is_cached_and_logged_before_entering_vm(self):
        text = SOURCE.read_text()
        mode = text[text.index("static _Atomic(int) lua_mode"):text.index("extern void LUA_VM_LIFTED")]
        self.assertIn("void_data_dir()", mode)
        self.assertIn('"%s/lua-native"', mode)
        self.assertIn('fopen(path, "rb")', mode)
        self.assertIn("if (file) { mode = 0; fclose(file); }", mode)
        self.assertIn("mode = 1;", mode)
        self.assertIn("if (mode >= 0) return mode;", mode)
        self.assertIn("__c11_atomic_compare_exchange_strong", mode)
        self.assertIn("__ATOMIC_ACQUIRE", mode)
        self.assertIn("__ATOMIC_RELEASE", mode)
        self.assertEqual(mode.count("void_log("), 1)
        self.assertIn('mode ? "Lua VM: lifted (default)" : "Lua VM: native (flag lua-native)"', mode)
        entry = text[text.index("void LUA_VM_ENTRY(void)"):]
        self.assertIn("if (lua_use_lifted()) LUA_VM_LIFTED();\n    else lua_vm_execute();", entry)
        self.assertNotIn("wr32", entry)

    def test_sources_are_pinned_in_all_three_contracts(self):
        for edition in ENTRIES:
            contract = load_contract(edition)
            for path in (SOURCE, HEADER):
                relative = path.relative_to(ROOT).as_posix()
                with self.subTest(edition=edition, source=relative):
                    self.assertIn(relative, contract["features"]["native_algorithms"])
                    self.assertEqual(contract["sources"][relative], source_digest(path))


if __name__ == "__main__":
    unittest.main()
