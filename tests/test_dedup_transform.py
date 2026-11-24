"""Synthetic multi-entry bodies for tools/dedup_transform.py."""
import re
import subprocess
import tempfile
import unittest
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import dedup_transform as dedup


NL = "\r\n"
PROLOGUE = (
    "    uint32_t _cf = 0;\n"
    "    int _df = 1;\n"
    "    uint32_t _flag_k = FK_NONE;\n"
    "    uint32_t _flag_a = 0, _flag_b = 0;\n"
    "    uint32_t _itail_tgt = 0;\n"
    "    RECOMP_REGS_LOCALS\n"
)
PAD = "    eax = eax + 1; /* pad */\n" * 30
SHARED = (
    "L_00000010:\n"
    "    eax = 1; /* marker-shared */\n"
    "L_00000020:\n"
    "    eax = 2;\n"
    "L_00000030:\n"
    "    eax = 3;\n"
    + PAD +
    "    RECOMP_FLAGS_OUT(); { RECOMP_REGS_OUT(); return; }\n"
)


def source(parts, newline="\r\n"):
    return "".join(parts).replace("\n", newline).encode("ascii")


def function(addr, extra, body=SHARED):
    return "void sub_%s(void) {\n%s    RECOMP_ENTER(0x%su);\n%s%s}\n" % (addr, PROLOGUE, addr, extra, body)


class DedupTransformTest(unittest.TestCase):
    def test_three_entries_keep_symbols_and_merge_once(self):
        text = source([
            function("00000010", "\n"),
            function("00000020", "\n    goto L_00000020;\n"),
            function("00000030", "    X87_CHECK_ENTER(); X87_GPOP(_x87s0, _x87i0); \n\n    goto L_00000030;\n"),
        ])
        cold = {"sub_00000010", "sub_00000020", "sub_00000030"}
        out, info = dedup.dedup_source(text, cold, min_body=16)
        self.assertEqual(info["counts"]["groups"], 1)
        self.assertEqual(info["rewritten"], ["sub_00000010", "sub_00000020", "sub_00000030"])
        self.assertLess(len(out), len(text))
        decoded = out.decode("ascii")
        self.assertEqual(decoded.count("marker-shared"), 1)
        self.assertEqual(decoded.count("X87_CHECK_ENTER();"), 1)
        self.assertLess(decoded.index("X87_CHECK_ENTER();"), decoded.index("switch (h5_dedup_entry)"))
        self.assertIn("X87_GPOP(_x87s0, _x87i0);", decoded)
        self.assertLess(decoded.index("case 2u:"), decoded.index("X87_GPOP(_x87s0, _x87i0);"))
        self.assertNotIn("noclone", decoded)
        self.assertIn("not_tail_called", decoded)
        self.assertEqual(decoded.count('__asm__ volatile("" : "+r"(h5_dedup_entry));'), 3)
        self.assertEqual(decoded.count('__asm__ volatile("");'), 3)
        for addr in ("00000010", "00000020", "00000030"):
            self.assertEqual(decoded.count("void sub_%s(void)" % addr), 1)
            self.assertEqual(decoded.count("RECOMP_ENTER(0x%su);" % addr), 1)
        self.assertIn("        break;", decoded)
        self.assertIn("        goto L_00000020;", decoded)
        self.assertIn("        goto L_00000030;", decoded)
        again, second = dedup.dedup_source(out, cold, min_body=16)
        self.assertEqual(again, out)
        self.assertEqual(second["counts"].get("groups", 0), 0)
        self.assertEqual(out.count(b"\n"), out.count(b"\r\n"))

    def test_lf_sources_stay_lf(self):
        text = source([function("00000010", "\n"), function("00000020", "\n    goto L_00000020;\n")], "\n")
        out, _ = dedup.dedup_source(text, {"sub_00000010", "sub_00000020"}, min_body=16)
        self.assertNotIn(b"\r\n", out)
        self.assertIn(b"static void h5_dedup_00000010", out)

    def test_hot_member_stays_byte_identical(self):
        body = "L_00000041:\n    eax = 4; /* marker-hot */\nL_00000042:\n    eax = 5;\n" + PAD
        text = source([
            function("00000040", "\n    goto L_00000040;\n", "L_00000040:\n    eax = 9; /* marker-solo */\n"),
            function("00000041", "\n", body),
            function("00000042", "\n    goto L_00000042;\n", body),
        ])
        raw_hot = source([function("00000040", "\n    goto L_00000040;\n",
                                   "L_00000040:\n    eax = 9; /* marker-solo */\n")])
        out, info = dedup.dedup_source(text, {"sub_00000041", "sub_00000042"}, min_body=16)
        self.assertEqual(info["rewritten"], ["sub_00000041", "sub_00000042"])
        self.assertIn(raw_hot.strip(), out)
        self.assertEqual(out.decode("ascii").count("marker-hot"), 1)
        self.assertIn(b"marker-solo", out)

    def test_exclude_and_static_and_eh_and_missing_label(self):
        body = SHARED
        text = source([
            function("00000010", "\n"),
            function("00000020", "\n    goto L_00000020;\n"),
            function("00000030", "\n    goto L_00000030;\n"),
            function("00000060", "\n", "L_00000060:\n    static int once = 1; /* marker-static */\n"),
            function("00000061", "\n    goto L_00000061;\n",
                     "L_00000060:\n    static int once = 1; /* marker-static */\nL_00000061:\n    eax = 1;\n"),
            function("00000070", "    RECOMP_EH_ENTER();\n\n",
                     "L_00000070:\n    eax = 7; /* marker-eh */\n"),
            function("00000071", "    RECOMP_EH_ENTER();\n\n    goto L_00000071;\n",
                     "L_00000070:\n    eax = 7; /* marker-eh */\nL_00000071:\n    eax = 8;\n"),
            function("00000090", "\n    goto L_DEADBEEF;\n", "L_00000090:\n    eax = 9; /* marker-miss */\n"),
        ])
        # The static pair does not share one body (the second has an extra label), so give them one body.
        static_body = "L_00000060:\n    static int once = 1; /* marker-static */\nL_00000061:\n    eax = 1;\n" + PAD
        eh_body = "L_00000070:\n    RECOMP_EH_LEAVE(); /* marker-eh */\nL_00000071:\n    eax = 8;\n" + PAD
        text = source([
            function("00000010", "\n"),
            function("00000020", "\n    goto L_00000020;\n"),
            function("00000030", "\n    goto L_00000030;\n"),
            function("00000060", "\n", static_body),
            function("00000061", "\n    goto L_00000061;\n", static_body),
            function("00000070", "\n", eh_body),
            function("00000071", "\n    goto L_00000071;\n", eh_body),
            function("00000090", "\n    goto L_DEADBEEF;\n", "L_00000090:\n    eax = 9; /* marker-miss */\n"),
        ])
        cold = {"sub_%s" % addr for addr in ("00000010", "00000020", "00000030", "00000060", "00000061",
                                             "00000070", "00000071", "00000090")}
        out, info = dedup.dedup_source(text, cold, exclude={"sub_00000030"}, min_body=16)
        decoded = out.decode("ascii")
        self.assertEqual(info["rewritten"], ["sub_00000010", "sub_00000020"])
        self.assertIn("void sub_00000030(void)", decoded)
        self.assertEqual(decoded.count("marker-shared"), 2)
        self.assertEqual(decoded.count("marker-static"), 2)
        self.assertEqual(decoded.count("marker-eh"), 2)
        self.assertEqual(decoded.count("marker-miss"), 1)
        self.assertGreaterEqual(info["counts"]["skipped_static"], 1)
        self.assertGreaterEqual(info["counts"]["skipped_eh"], 1)
        self.assertEqual(info["counts"].get("skipped_exclude", 0), 0)

    def test_small_body_is_left_alone(self):
        text = source([function("00000010", "\n"), function("00000020", "\n    goto L_00000020;\n")])
        out, info = dedup.dedup_source(text, {"sub_00000010", "sub_00000020"}, min_body=10 ** 6)
        self.assertEqual(out, text)
        self.assertEqual(info["counts"]["skipped_small"], 1)
        self.assertEqual(info["rewritten"], [])

    def test_zero_list_and_profile_text_filter(self):
        listing = "The list of functions with the maximum counter less than 1:\n  sub_00000010: (Max = 0 Sum = 0)\n  sub_00000020: (Max = 0 Sum = 4)\n  game_0074.c:vreinterpret_f64_u64: (Max = 0 Sum = 0)\n"
        self.assertEqual(dedup.parse_zero_names(listing), {"sub_00000010", "game_0074.c:vreinterpret_f64_u64"})
        profile = (
            b"# saved\n"
            b"sub_00000010\n# Func Hash:\n11\n# Num Counters:\n2\n# Counter Values:\n0\n0\n"
            b"sub_00000020\n# Func Hash:\n22\n# Num Counters:\n1\n# Counter Values:\n7\n"
        )
        kept = dedup.filter_profile_text(profile, {"sub_00000010"})
        self.assertNotIn(b"sub_00000010", kept)
        self.assertIn(b"sub_00000020", kept)
        self.assertIn(b"# saved\n", kept)
        self.assertEqual(kept.count(b"# Func Hash:"), 1)
        tool = dedup._profdata()
        with tempfile.TemporaryDirectory() as directory:
            text = Path(directory) / "in.txt"
            destination = Path(directory) / "out.profdata"
            text.write_bytes(kept)
            result = subprocess.run([str(tool), "merge", "-o", str(destination), str(text)],
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            shown = subprocess.run([str(tool), "show", "--counts", "--all-functions", str(destination)],
                                   capture_output=True, text=True)
            self.assertEqual(shown.returncode, 0, shown.stderr)
            self.assertIn("sub_00000020", shown.stdout)
            self.assertNotIn("sub_00000010", shown.stdout)


CONST_BODY = (
    "    int x = 0;\n"
    "    if (x == 0x10) goto L_00000010;\n"
    "    x = 0x1111;\n"
    "L_00000010:\n"
    "    x = 0x2222;\n"
    "    x = x + 1;\n" * 40
)


def const_function(addr, first, second, third, call=""):
    body = (
        "    int x = 0;\n"
        "    if (x == 0x%s) goto L_%s;\n"
        "    %sx = 0x%s;\n"
        "L_%s:\n"
        "    x = 0x%s;\n"
        + ("    x = x + 1;\n" * 40)
    ) % (first, addr, call, second, addr, third)
    return "void sub_%s(void) {\n%s}\n" % (addr, body)


class ConstantDedupTest(unittest.TestCase):
    def setUp(self):
        dedup.clear_additions()

    def test_immediates_merge_and_keep_symbols(self):
        text = source([
            const_function("00000010", "10", "1111", "2222"),
            const_function("00000020", "20", "3333", "4444"),
        ])
        out, info = dedup.dedup_constants(text, {"sub_00000010", "sub_00000020"}, {},
                                          filename="game_0001.c", min_body=16, economy=False)
        self.assertEqual(info["counts"]["cd_groups"], 1)
        self.assertEqual(info["counts"]["cd_cold_groups"], 1)
        self.assertEqual(info["rewritten"], ["sub_00000010", "sub_00000020"])
        decoded = out.decode("ascii")
        self.assertEqual(decoded.count("x = x + 1;"), 40)
        self.assertIn("static void h5_cdedup_00000010", decoded)
        self.assertIn("no_profile_instrument_function", decoded)
        self.assertIn("h5k_00000010[h5_dedup_entry][0]", decoded)
        self.assertIn("0x10u", decoded)
        self.assertIn("0x3333u", decoded)
        self.assertIn("goto L_00000010;", decoded)
        self.assertNotIn("goto L_00000020;", decoded)
        self.assertEqual(decoded.count("void sub_00000010(void)"), 1)
        self.assertEqual(decoded.count("void sub_00000020(void)"), 1)
        self.assertEqual(dedup.PROFILE_ADDITIONS, [])
        again, second = dedup.dedup_constants(out, {"sub_00000010", "sub_00000020"}, {},
                                              filename="game_0001.c", min_body=16, economy=False)
        self.assertEqual(again, out)
        self.assertEqual(second["counts"].get("cd_groups", 0), 0)

    def test_different_calls_stay_separate(self):
        text = source([
            const_function("00000010", "10", "1111", "2222", "sub_00000011(); "),
            const_function("00000020", "20", "3333", "4444", "sub_00000021(); "),
        ])
        out, info = dedup.dedup_constants(text, set(), {}, filename="game_0001.c", min_body=16, economy=False)
        self.assertEqual(info["rewritten"], [])
        self.assertEqual(out, text)

    def test_hot_group_sums_counters_and_skips_a_hash_mismatch(self):
        text = source([
            const_function("00000010", "10", "1111", "2222"),
            const_function("00000020", "20", "3333", "4444"),
        ])
        records = {
            "sub_00000010": (99, 2, (4, 1), ""),
            "sub_00000020": (99, 2, (6, 3), ""),
        }
        out, info = dedup.dedup_constants(text, set(), records, filename="game_0001.c",
                                          min_body=16, economy=False)
        self.assertEqual(info["counts"]["cd_hot_groups"], 1)
        decoded = out.decode("ascii")
        helper = decoded.split("static void h5_cdedup_00000010", 1)[0]
        self.assertNotIn("no_profile_instrument_function))\nstatic void h5_cdedup_00000010", decoded)
        self.assertIn("no_profile_instrument_function", decoded)
        self.assertEqual(len(dedup.PROFILE_ADDITIONS), 1)
        addition = dedup.PROFILE_ADDITIONS[0]
        self.assertEqual(addition["name"], "game_0001.c:h5_cdedup_00000010")
        self.assertEqual(addition["hash"], 99)
        self.assertEqual(addition["counters"], [10, 4])
        rendered = dedup.render_addition(addition)
        self.assertIn(b"game_0001.c:h5_cdedup_00000010\n# Func Hash:\n99\n", rendered)
        mismatch = {
            "sub_00000010": (1, 2, (1, 1), ""),
            "sub_00000020": (2, 2, (1, 1), ""),
        }
        dedup.clear_additions()
        raw, skipped = dedup.dedup_constants(text, set(), mismatch, filename="game_0001.c",
                                            min_body=16, economy=False)
        self.assertEqual(raw, text)
        self.assertEqual(skipped["counts"]["cd_skipped_hash"], 1)
        self.assertEqual(dedup.PROFILE_ADDITIONS, [])

    def test_case_label_is_not_parameterized(self):
        body = "    switch (x) {\n    case 0x10: break;\n    }\n    x = x + 1;\n" * 5
        text = source([
            "void sub_00000010(void) {\n%s}\n" % body,
            "void sub_00000020(void) {\n%s}\n" % body.replace("0x10", "0x20"),
        ])
        out, info = dedup.dedup_constants(text, {"sub_00000010", "sub_00000020"}, {},
                                          filename="game_0001.c", min_body=16, economy=False)
        self.assertEqual(out, text)
        self.assertEqual(info["counts"]["cd_skipped_const"], 1)

    def test_profile_record_round_trip(self):
        raw = b"sub_00000010\n# Func Hash:\n99\n# Num Counters:\n2\n# Counter Values:\n0\n0\n"
        self.assertEqual(dedup.parse_prof_record(raw), (99, 2, None, ""))
        valued = (
            b"sub_00000020\n# Func Hash:\n7\n# Num Counters:\n1\n# Counter Values:\n4\n"
            b"# Num Value Kinds:\n1\n# ValueKind = IPVK_IndirectCallTarget:\n0\n"
            b"# NumValueSites:\n1\n1\n4660:9\n"
        )
        parsed = dedup.parse_prof_record(valued)
        self.assertEqual(parsed[0], 7)
        self.assertEqual(parsed[2], (4,))
        self.assertIn("Num Value Kinds", parsed[3])
        dedup.PROFILE_ADDITIONS.append({
            "name": "game_0001.c:h5_cdedup_00000010",
            "hash": 99,
            "counters": [10, 4],
            "tail": "",
            "members": ["sub_00000010"],
        })
        merged = dedup.filter_profile_text(raw + valued, {"sub_00000010"}) + dedup.additions_text({"sub_00000010"})
        self.assertNotIn(b"sub_00000010\n", merged)
        self.assertIn(b"game_0001.c:h5_cdedup_00000010\n", merged)
        tool = dedup._profdata()
        with tempfile.TemporaryDirectory() as directory:
            text = Path(directory) / "in.txt"
            destination = Path(directory) / "out.profdata"
            text.write_bytes(merged)
            result = subprocess.run([str(tool), "merge", "-o", str(destination), str(text)],
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            shown = subprocess.run([str(tool), "show", "--text", "--function=game_0001.c:h5_cdedup_00000010",
                                    str(destination)], capture_output=True, text=True)
            self.assertEqual(shown.returncode, 0, shown.stderr)
            self.assertIn("# Func Hash:\n99\n", shown.stdout)
            self.assertIn("\n10\n4\n", shown.stdout)

    def test_helper_keeps_the_member_hash_under_strict_pgo(self):
        text = source([
            const_function("00000010", "10", "1111", "2222"),
            const_function("00000020", "20", "3333", "4444"),
        ])
        merged, info = dedup.dedup_constants(text, set(), {
            "sub_00000010": (1, 1, (1,), ""),
            "sub_00000020": (1, 1, (1,), ""),
        }, filename="cdedup_probe.c", min_body=16, economy=False)
        self.assertEqual(info["counts"]["cd_hot_groups"], 1)
        clang = dedup._profdata().with_name("clang.exe")
        if not clang.is_file():
            clang = dedup._profdata().with_name("clang")
        flags = ["--target=aarch64-linux-android26", "-S", "-emit-llvm", "-O0",
                 "-fprofile-instr-generate", "-ffreestanding", "-w"]
        with tempfile.TemporaryDirectory() as directory:
            directory = Path(directory)
            # The static helper's profile name is "<basename>:<func>". Compile it
            # under the name the synthesized record uses.
            original = directory / "cdedup_original.c"
            original.write_bytes(b"typedef unsigned uint32_t;\n" + text)
            produced = directory / "cdedup_probe.c"
            produced.write_bytes(b"typedef unsigned uint32_t;\n" + merged)
            original_ir = directory / "original.ll"
            merged_ir = directory / "merged.ll"
            first = subprocess.run([str(clang), *flags, "-o", str(original_ir), str(original)],
                                   capture_output=True, text=True)
            second = subprocess.run([str(clang), *flags, "-o", str(merged_ir), str(produced)],
                                    capture_output=True, text=True)
            self.assertEqual(first.returncode, 0, first.stderr)
            self.assertEqual(second.returncode, 0, second.stderr)
            hashes = {}
            for path in (original_ir, merged_ir):
                for match in re.finditer(r"@__profd_([^\s=]+) = [^;]*i64 -?\d+, i64 (-?\d+),",
                                         path.read_text(encoding="utf-8")):
                    hashes.setdefault(path.name, []).append(int(match.group(2)) & ((1 << 64) - 1))
            self.assertTrue(hashes["original.ll"])
            self.assertEqual(len(set(hashes["original.ll"])), 1)
            self.assertIn(hashes["original.ll"][0], hashes["merged.ll"])
            func_hash = hashes["original.ll"][0]
            number = merged_ir.read_text(encoding="utf-8").count("llvm.instrprof.increment")
            # The helper is the profiled function. Wrappers are no_profile.
            addition = dedup.PROFILE_ADDITIONS[0]
            addition["hash"] = func_hash
            addition["counters"] = [3, 1, 1][:max(number, 1)]
            # Rebuild counters to the helper's real counter count.
            merged_text = merged_ir.read_text(encoding="utf-8")
            original_text = original_ir.read_text(encoding="utf-8")
            helper_counters = None
            for match in re.finditer(r"@__profd_cdedup_probe\.c_h5_cdedup_00000010 = [^;]*i32 (\d+),",
                                     merged_text):
                helper_counters = int(match.group(1))
            member_counters = None
            for match in re.finditer(r"@__profd_sub_00000010 = [^;]*i32 (\d+),", original_text):
                member_counters = int(match.group(1))
            self.assertIsNotNone(helper_counters)
            self.assertEqual(helper_counters, member_counters)
            addition["counters"] = [1] * helper_counters
            proftext = directory / "use.proftext"
            proftext.write_bytes(dedup.render_addition(addition))
            profdata = directory / "use.profdata"
            merge = subprocess.run([str(dedup._profdata()), "merge", "-o", str(profdata), str(proftext)],
                                   capture_output=True, text=True)
            self.assertEqual(merge.returncode, 0, merge.stderr)
            used = directory / "used.o"
            compile_used = subprocess.run(
                [str(clang), "--target=aarch64-linux-android26", "-c", "-O2", "-ffreestanding", "-w",
                 "-fprofile-instr-use=" + str(profdata), "-Werror=profile-instr-out-of-date",
                 "-Werror=profile-instr-unprofiled", "-o", str(used), str(produced)],
                capture_output=True, text=True)
            self.assertEqual(compile_used.returncode, 0, compile_used.stderr)
            self.assertTrue(used.is_file())


if __name__ == "__main__":
    unittest.main()
