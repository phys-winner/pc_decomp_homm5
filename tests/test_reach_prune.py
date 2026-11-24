"""Reachability prune and shared APK asset copies."""
import hashlib
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import build_game_apk
import reach_prune as reach


def _spans():
    entries = [0x15000000, 0x15000010, 0x15000040]
    ends = [0x15000020, 0x15000040, 0x15000080]
    return entries, ends, set(entries)


class ReachPruneTest(unittest.TestCase):
    def test_data_reloc_is_a_root_and_jump_slot_is_not(self):
        entries, ends, entry_set = _spans()
        base = 0x15000000
        kind, target, owners = reach.classify_reloc(0x1000, 0x15000040, base, set(), entry_set, entries, ends)
        self.assertEqual((kind, target, owners), ("root", 0x15000040, ()))
        kind, target, owners = reach.classify_reloc(0x1000, 0x15000040, base, {0x1000}, entry_set, entries, ends)
        self.assertEqual(kind, "ignore")
        self.assertIsNone(target)

    def test_call_edge_keeps_callee_and_open_indirect_keeps_address_taken(self):
        live = reach.close_live({0x10}, {0x10: [0x20]}, set(), {0x30})
        self.assertEqual(live, {0x10, 0x20})
        live = reach.close_live({0x10}, {0x10: [0x20]}, {0x20}, {0x30})
        self.assertEqual(live, {0x10, 0x20, 0x30})
        kept, vetoed = reach.apply_profile_veto([0x40, 0x50], {"sub_00000040"})
        self.assertEqual(kept, [0x40])
        self.assertEqual(vetoed, [0x50])

    def test_intra_function_reloc_is_not_an_edge(self):
        entries, ends, entry_set = _spans()
        # Site VA 0x15000008 is inside the first body. Target 0x15000018 is too.
        kind, _target, _owners = reach.classify_reloc(
            0x8, 0x15000018, 0x15000000, set(), entry_set, entries, ends)
        self.assertEqual(kind, "ignore")
        # A pointer from that site to a different entry is an edge.
        kind, target, owners = reach.classify_reloc(
            0x8, 0x15000040, 0x15000000, set(), entry_set, entries, ends)
        self.assertEqual(kind, "edge")
        self.assertEqual(target, 0x15000040)
        self.assertIn(0x15000000, owners)

    def test_prune_removes_only_the_dead_body(self):
        text = (
            b"int keep;\n"
            b"void sub_00000001(void) {\n"
            b"    eax = 1;\n"
            b"}\n"
            b"void sub_00000002(void) {\n"
            b"    eax = 2;\n"
            b"}\n"
        )
        live = text[text.index(b"void sub_00000002"):]
        out = reach.prune_functions(text, {"sub_00000001"})
        self.assertEqual(out, b"int keep;\n" + live)
        self.assertNotIn(b"sub_00000001", out)
        self.assertEqual(reach.prune_functions(text, set()), text)

    def test_dispatch_rows_for_dead_addresses_point_at_the_guard(self):
        text = (
            b'#include "recomp.h"\n'
            b"static const recomp_dispatch_entry_t recomp_dispatch_table[] = {\n"
            b"{0x00000001u, sub_00000001},\n"
            b"{0x00000002u, sub_00000002},\n"
            b"};\n"
        )
        out = reach.rewrite_dispatch(text, {1})
        self.assertIn(b"extern void recomp_pruned_dispatch(void);\n", out)
        self.assertIn(b"{0x00000001u, recomp_pruned_dispatch}", out)
        self.assertIn(b"{0x00000002u, sub_00000002}", out)
        self.assertNotIn(b"sub_00000001", out)
        again = reach.rewrite_dispatch(out, {1})
        self.assertEqual(again, out)

    def test_declared_msvcr71_jump_slots_are_relocs(self):
        proof = reach.prove_declared_jump_slots("msvcr71")
        self.assertGreater(proof["slots"], 0)
        self.assertGreater(proof["exports"], 0)

    def test_zlib1_exports_are_roots(self):
        filename, _base = reach._module_filename("zlib1")
        catalog = reach._load_catalog(reach._catalog("toe", "zlib1"))
        ordered = sorted(catalog)
        ends = [catalog[item]["end"] for item in ordered]
        roots, _edges, _taken, names, _imports, _image_base, _rvas, export_vas = reach._pe_facts(
            reach._image("toe", filename), set(ordered), ends, ordered, set())
        self.assertTrue(export_vas)
        self.assertTrue(export_vas <= roots)
        self.assertTrue(names)


class AssetDedupTest(unittest.TestCase):
    def test_identical_edition_files_share_one_apk_entry(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            blob = b"same-dll-bytes"
            unique = b"only-hof"
            for name, files in (
                ("lifted-vanilla", {"fmod.dll": blob, "msvcr71.dll": b"vanilla-crt"}),
                ("lifted-hof", {"fmod.dll": blob, "msvcr71.dll": unique}),
            ):
                folder = root / name
                folder.mkdir()
                for filename, data in files.items():
                    (folder / filename).write_bytes(data)
                build_game_apk.write_index(folder, list(files))
            first = build_game_apk.share_identical_assets(root, ["lifted-vanilla", "lifted-hof"])
            self.assertEqual(first, {"shared": 1, "saved_bytes": len(blob)})
            self.assertTrue((root / "lifted-vanilla/fmod.dll").is_file())
            self.assertFalse((root / "lifted-hof/fmod.dll").exists())
            self.assertEqual((root / "lifted-hof/msvcr71.dll").read_bytes(), unique)
            hof = (root / "lifted-hof/index.txt").read_text(encoding="utf-8").splitlines()
            digest = hashlib.sha256(blob).hexdigest()
            self.assertIn("fmod.dll %d %s lifted-vanilla/fmod.dll" % (len(blob), digest), hof)
            self.assertTrue(any(line.startswith("msvcr71.dll ") and line.count(" ") == 2 for line in hof))
            second = build_game_apk.share_identical_assets(root, ["lifted-vanilla", "lifted-hof"])
            self.assertEqual(second["shared"], 0)
            self.assertEqual((root / "lifted-hof/index.txt").read_text(encoding="utf-8").splitlines(), hof)


if __name__ == "__main__":
    unittest.main()
