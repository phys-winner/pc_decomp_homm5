"""Packager --shader-mods selects isolated translator engines and refuses the ordinary ELFs."""
import argparse
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import build_game_apk as apk
import common_lib


def args(**kwargs):
    parser = argparse.ArgumentParser()
    defaults = dict(global_regs=False, volatile_memory=False, pgo_generate=False, thinlto=False,
                    protocol_check=False, shader_mods=False)
    defaults.update(kwargs)
    return argparse.Namespace(**defaults)


class ShaderModsPackageTest(unittest.TestCase):
    def test_profile_modes_match_build_android_order(self):
        self.assertEqual(apk.profile_modes(args()), [])
        self.assertEqual(apk.profile_modes(args(thinlto=True, shader_mods=True)),
                         [("--thinlto", "thinlto"), ("--shader-mods", "shadermods")])
        self.assertEqual(apk.profile_modes(args(shader_mods=True, global_regs=True, protocol_check=True)),
                         [("--global-regs", "globalregs"), ("--protocol-check", "check"), ("--shader-mods", "shadermods")])

    def test_variant_output_leaves_the_ordinary_apk_tree(self):
        ordinary = ROOT / "build/android-game"
        self.assertEqual(apk.variant_output(ordinary, False), ordinary)
        self.assertEqual(apk.variant_output(ordinary, True), ROOT / "build/android-game-shadermods")

    def test_all_three_engines_and_common_come_from_the_mod_trees(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "config").mkdir()
            (root / "config/editions.json").write_text(
                '{"toe":{"library":"homm5"},"vanilla":{"library":"homm5_vanilla"},"hof":{"library":"homm5_hof"}}',
                encoding="utf-8")
            names = ["thinlto", "shadermods"]
            payloads = {}
            for edition, library in (("toe", "libhomm5.so"), ("vanilla", "libhomm5_vanilla.so"), ("hof", "libhomm5_hof.so")):
                plain = apk.engine_library_path(edition, ["thinlto"], True, root)
                mods = apk.engine_library_path(edition, names, True, root)
                plain.parent.mkdir(parents=True)
                mods.parent.mkdir(parents=True)
                plain.write_bytes(b"plain-" + edition.encode())
                mods.write_bytes(b"mods-" + edition.encode())
                payloads[edition] = mods
            chosen = apk.require_engine_libraries(names, True, root)
            self.assertEqual(chosen, [payloads["toe"], payloads["vanilla"], payloads["hof"]])
            self.assertEqual([path.read_bytes() for path in chosen],
                             [b"mods-toe", b"mods-vanilla", b"mods-hof"])
            self.assertEqual(common_lib.common_root(names, root), root / "build/arm64-common-thinlto-shadermods")
            self.assertEqual(common_lib.common_root(["thinlto"], root), root / "build/arm64-common-thinlto")
            self.assertEqual(common_lib.mode_flags(names), ["thinlto", "shader-mods"])

    def test_skip_native_does_not_reuse_the_translator_free_elf(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "config").mkdir()
            (root / "config/editions.json").write_text(
                '{"toe":{"library":"homm5"},"vanilla":{"library":"homm5_vanilla"},"hof":{"library":"homm5_hof"}}',
                encoding="utf-8")
            plain = apk.engine_library_path("toe", ["thinlto"], True, root)
            plain.parent.mkdir(parents=True)
            plain.write_bytes(b"ordinary-must-stay")
            with self.assertRaises(SystemExit) as error:
                apk.require_engine_libraries(["thinlto", "shadermods"], True, root)
            text = str(error.exception)
            self.assertIn("arm64-thinlto-shadermods", text)
            self.assertIn("will not use the translator-free library", text)
            self.assertIn(str(plain), text)
            self.assertEqual(plain.read_bytes(), b"ordinary-must-stay")

    def test_ordinary_render_sources_omit_the_translator(self):
        import build_android
        saved = build_android.SHADER_MODS
        try:
            build_android.SHADER_MODS = False
            ordinary = [path.name for path in build_android.render_sources(True)]
            build_android.SHADER_MODS = True
            mods = [path.name for path in build_android.render_sources(True)]
        finally:
            build_android.SHADER_MODS = saved
        self.assertNotIn("h5r_translate.c", ordinary)
        self.assertIn("h5r_translate.c", mods)
        self.assertIn('render_flags.append("-DH5R_DEVICE_TRANSLATOR")',
                      (ROOT / "tools/build_android.py").read_text(encoding="utf-8"))
        define = (ROOT / "tools/build_android.py").read_text(encoding="utf-8")
        self.assertLess(define.index("if SHADER_MODS:"), define.index('render_flags.append("-DH5R_DEVICE_TRANSLATOR")'))


if __name__ == "__main__":
    unittest.main()
