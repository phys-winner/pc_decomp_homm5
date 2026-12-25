"""The life of the atlas of kept interface texels (android/render/h5r_ui_cache.c), without a GPU.

The production source runs with fixtures/ui_filter_cache_life_probe.c, whose backend remembers what every atlas pixel was
filled from: no atlas for an interface at 100 %, none after the filter was switched off or the interface went back to 100 %,
the direct picture when there is no memory or the backend drops a draw, a bounded number of fills when the atlas is full or
quads keep changing. The pictures themselves are compared in test_ui_filter_cache.py (GLES) and test_ui_filter_cache_vulkan.py."""
import json
import os
import shutil
import subprocess
import sys
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from test_static_tls import ROOT
from test_ui_filter_cache import MODE, STUB, windows_paths

sys.path.insert(0, str(ROOT / "tools"))
SOURCE = ROOT / "android/render/h5r_ui_cache.c"
OUT = ROOT / "build/tests/ui_filter_cache_life"
MIB = 1 << 20


def none(alive, start, stop=None):
    return "1" not in alive[start:stop]


# scenario: what has to hold (r: the probe's result, a: per frame whether an atlas exists)
RULES = {
    # an interface texel for pixel, alone or with a filtered icon too small to pay for 16 MiB
    "plain": lambda r, a: r["asked"] == 0 and r["bytes_most"] == 0,
    "small-work": lambda r, a: r["asked"] == 0 and r["bytes_most"] == 0,
    # the option goes to bilinear in frame 50 and back in frame 60
    "option": lambda r, a: a[49] == "1" and none(a, 50, 60) and a[64] == "1",
    # the interface at 100 % from frame 50 to 299
    "hundred": lambda r, a: a[49] == "1" and none(a, 171, 300) and a[306] == "1",
    # no interface from frame 50 to 719
    "idle": lambda r, a: a[600] == "1" and none(a, 655, 720) and a[726] == "1",
    "wider": lambda r, a: r["bytes_most"] == 32 * MIB and a[60] == "1" and r["made"] == 2,
    # one attempt, one more after the Reset in frame 300; every pixel filtered directly
    "no-memory": lambda r, a: r["asked"] == 2 and none(a, 0) and r["direct"] == 72000000,
    "no-image": lambda r, a: r["asked"] == 2 and none(a, 0) and r["direct"] == 72000000,
    "drop-fill": lambda r, a: r["asked"] == 1 and none(a, 4) and r["read"] == 0 and r["direct"] == 72000000,
    "drop-read": lambda r, a: r["dropped"] == 1 and a[19] == "1" and none(a, 20) and r["read"] + r["direct"] == 72000000,
    "reset": lambda r, a: r["made"] == 3 and r["read"] > 30 * r["direct"],
    "texels": lambda r, a: r["fill_frames"] == 2 and r["read"] > 30 * r["direct"],
    "freed-texture": lambda r, a: r["fill_frames"] == 1 and r["read"] > 30 * r["direct"],
    # more stable quads than fit: those that fit are kept, and nobody repacks for the others
    "full": lambda r, a: r["fill_frames"] <= 2 and r["read"] > 2 * r["direct"],
    # twelve screens after each other, five fit
    "screens": lambda r, a: r["fill_frames"] <= 30 and r["read"] > 15 * r["direct"],
    "grows": lambda r, a: r["fill_frames"] <= 8 and r["read"] > 10 * r["direct"],
    # quads that live for five frames: the fills stop
    "animated": lambda r, a: r["fill_frames"] <= 20 and r["late"]["fill_frames"] <= 2,
    # one small icon that changes on a still screen, small quads that come one by one: not a pass over the atlas for each
    "noisy": lambda r, a: r["fill_frames"] <= 15 and r["read"] > 50 * r["direct"],
    "trickle": lambda r, a: r["fill_frames"] <= 20 and r["read"] > 20 * r["direct"],
}

# (name, text of the source, its replacement, scenario that must fail, filter)
MUTANTS = [
    ("an atlas for every interface", "if (enough && !(made = atlas_make(d))) return;", "if (!(made = atlas_make(d))) return;", "plain", 3),
    ("bicubic texel for pixel is kept", "    return plain < 2;\n", "    return 1;\n", "plain", 2),
    ("little work is enough", "int enough = work && work * UC_WORK >= U.target_area;", "int enough = work != 0;", "small-work", 3),
    ("the option is not looked at", "    if (void_port_filter(1) < 2) {\n", "    if (0) {\n", "option", 3),
    ("kept at 100 %", "else if (U.spare_frames > UC_SPARE_FRAMES)", "else if (0)", "hundred", 3),
    ("kept without an interface", "else if (d->frame - U.used_frame > UC_IDLE_FRAMES)", "else if (0)", "idle", 3),
    ("the first width for ever", "else if (atlas_width(U.target_w) > U.w)", "else if (0)", "wider", 3),
    ("asks for memory in every frame", "    if (!U.atlas) { U.failed = 1; H5R_LOG(", "    if (!U.atlas) { H5R_LOG(", "no-memory", 3),
    ("an atlas without an image", "U.atlas->has_gpu ? h5r_texture_surface(U.atlas, 0, 0) : 0", "h5r_texture_surface(U.atlas, 0, 0)", "no-image", 3),
    ("a dropped fill is believed", "        if (d->backend_draws == drawn && !U.failed) {\n", "        if (0) {\n", "drop-fill", 3),
    ("a dropped draw is lost", "        if (kept && !drawn) {\n", "        if (0) {\n", "drop-read", 3),
    ("the Reset keeps the atlas", "void h5r_ui_cache_release(h5r_device *d)\n{\n    atlas_free();\n", "void h5r_ui_cache_release(h5r_device *d)\n{\n", "reset", 3),
    ("new texels are not noticed", "{ t->content = ++content_serial; }", "{ if (!t->content) t->content = ++content_serial; }", "texels", 3),
    ("a freed texture fills", "if (U.fills[i].texture == t) U.fills[i].texture = NULL;", ";", "freed-texture", 3),
    ("a repack forgets no cell", "    for (uint32_t i = 0; i < UC_ENTRIES; ++i) U.entries[i].kept = 0;\n    U.shelf_count = U.shelf_top = 0;\n    U.used_area = 0;\n    U.full",
     "    U.shelf_count = U.shelf_top = 0;\n    U.used_area = 0;\n    U.full", "grows", 3),
    ("repacks without room to win", "if (live * 4u < U.used_area * 3u) repack(d->frame);", "if (1) repack(d->frame);", "full", 3),
    ("fills that do not pay go on", "    payback(d->frame);\n", "", "animated", 3),
    ("a pass costs nothing", "U.open = made || U.owed * UC_PASS_COST >= (uint64_t)U.w * U.h;", "U.open = 1;", "noisy", 3),
]


def build(out, source):
    import build_android
    clang = Path(build_android.CLANG)
    out.mkdir(parents=True, exist_ok=True)
    (out / "h5r_internal.h").write_text(STUB, encoding="utf8")
    (out / "native_mode.h").write_text(MODE, encoding="utf8")
    shutil.copyfile(ROOT / "android/render/h5r_spec.h", out / "h5r_spec.h")
    (out / "h5r_ui_cache.c").write_text(source.replace('"../host/native_mode.h"', '"native_mode.h"'), encoding="utf8")
    shutil.copyfile(ROOT / "tests/fixtures/ui_filter_cache_life_probe.c", out / "life.c")
    linker, env = windows_paths()
    objects = [out / "life.obj", out / "h5r_ui_cache.obj"]
    commands = [[str(clang), "--target=x86_64-pc-windows-msvc", "-std=gnu11", "-O2", "-Wall", "-Werror", "-Wno-unused-function", "-Wno-unused-variable",
                 "-Wno-unused-but-set-variable", "-Wno-deprecated-declarations", "-D_CRT_SECURE_NO_WARNINGS", "-I" + str(out), "-c",
                 str(o.with_suffix(".c")), "-o", str(o)] for o in objects]
    commands.append([str(linker), "/nologo", "/OUT:" + str(out / "life.exe"), *map(str, objects), "libcmt.lib", "oldnames.lib"])
    for command in commands:
        done = subprocess.run(command, capture_output=True, text=True, env=env, creationflags=subprocess.CREATE_NO_WINDOW)
        assert done.returncode == 0, (done.stdout + done.stderr)[-4000:]
    return out / "life.exe"


def run(exe, scenario, game_filter):
    done = subprocess.run([str(exe), scenario, str(game_filter)], capture_output=True, text=True, timeout=120, creationflags=subprocess.CREATE_NO_WINDOW)
    if done.returncode:
        return {"failed": done.returncode}
    return json.loads(done.stdout)


def good(scenario, r):
    """No freed texture used, no foreign texel read, no quad lost or drawn twice, nothing left, and the scenario's own rule."""
    return "failed" not in r and (r["dead"], r["wrong"], r["lost"], r["left"]) == (0, 0, 0, 0) and bool(RULES[scenario](r, r["alive"]))


@unittest.skipUnless(os.name == "nt", "the probe is built with this PC's Visual Studio libraries")
class UiFilterCacheLifeTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.source = SOURCE.read_text(encoding="utf8").replace("\r\n", "\n")
        cls.exe = build(OUT / "production", cls.source)

    def test_scenarios(self):
        jobs = [(s, f) for s in RULES for f in (3, 4, 2)]
        with ThreadPoolExecutor(3) as pool:
            for (scenario, f), r in zip(jobs, pool.map(lambda job: run(self.exe, *job), jobs)):
                with self.subTest(scenario=scenario, filter=f):
                    r_short = {k: v for k, v in r.items() if k != "alive"}
                    self.assertTrue(good(scenario, r), r_short)

    def test_marker_makes_nothing(self):
        r = run(self.exe, "original", 3)
        self.assertEqual((r["asked"], r["read"], r["direct"], r["lost"]), (0, 0, 72000000, 0))

    def test_mutants(self):
        def one(item):
            number, (name, old, new, scenario, f) = item
            self.assertEqual(self.source.count(old), 1, name)
            r = run(build(OUT / f"mutant-{number}", self.source.replace(old, new)), scenario, f)
            return name, scenario, good(scenario, r), {k: v for k, v in r.items() if k not in ("alive", "log", "late")}
        survivors = []
        with ThreadPoolExecutor(3) as pool:
            for name, scenario, survived, r in pool.map(one, enumerate(MUTANTS)):
                print("mutant", name, "SURVIVED" if survived else "killed", "in", scenario, r)
                if survived:
                    survivors.append(name)
        self.assertEqual(survivors, [])


if __name__ == "__main__":
    unittest.main()
