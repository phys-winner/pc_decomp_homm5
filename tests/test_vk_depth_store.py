"""The automatic depth at Present on Vulkan (android/render/h5r_vulkan.c, "the automatic depth at Present"), offscreen on this PC.

Production backend, draw path and shipped shaders play 90 frames whose pictures depend on the depth buffer: plain ones, a
shadow map before the scene, a way back to the scene's depth, eleven ways back in one frame, a readback in the middle, a part
of the depth cleared, visible-sample queries (one over two passes), stencil, and a Reset. The pictures and the query answers
must be those of the marker vk-depth-store-original, bit for bit, with 1 and 4 samples; fixtures/vk_call_checker.h checks every
call and that no pass, copy or draw reads a depth that was dropped. A plain frame must neither load nor store its depth.
SABOTAGE: errors put into the backend have to be found. Drivers: see test_ui_filter_cache_vulkan.py."""
import json
import os
import subprocess
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import numpy as np

import test_ui_filter_cache_vulkan as base
from test_static_tls import ROOT

TREE = Path(os.environ.get("HOMM5_SOURCE_ROOT", ROOT))      # sources and fixtures; libraries and shaders come from ROOT
OUT = ROOT / "build/tests/vk_depth_store"
VULKAN = "android/render/h5r_vulkan.c"
RESET = "    reset_bound_state();          /* undefined in the frame's buffer after vkCmdExecuteCommands */\n"
SABOTAGE = [
    ("every pass drops its depth", "    V.late_key.ddrop = V.depth_dead;\n", "    V.late_key.ddrop = 1;\n", "checker"),
    ("the drop is not noted", "{ z->layout = VK_IMAGE_LAYOUT_UNDEFINED; z->stencil_set = 0; }\n", "{ z->stencil_set = 1; }\n", "checker"),
    ("a Discard surface is dropped by a readback", "static void pass_end(void)\n{\n    if (!V.pass_active) return;\n",
     "static void pass_end(void)\n{\n    if (!V.pass_active) return;\n    V.depth_dead |= V.pass.discard;\n", "checker"),
    ("a Discard surface is stored", "    V.depth_dead = V.pass.discard && !depth_original()", "    V.depth_dead = 0 && !depth_original()", "stores"),
    ("the state after the pass is taken as known", RESET, "", "checker"),
    ("the state in the pass is taken as known", "    reset_bound_state();          /* a secondary command buffer inherits no pipeline, set, buffer or dynamic state */\n", "", "checker"),
    ("the buffers are never used again", "    s->late_used = 0;\n", "", "count"),
    ("the pass stores all the same", "storeOp = k->ddrop ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;\n", "storeOp = VK_ATTACHMENT_STORE_OP_STORE;\n", "count"),
    ("a stencil in use is cleared with the depth", "(!t->depth->stencil_set && !depth_original())", "1", "picture"),
    ("the depth is loaded all the same", "(!t->depth->stencil_set && !depth_original())", "0", "loads"),
]


def build(name, edits=()):
    import build_android
    clang = Path(build_android.CLANG)
    out = OUT / name
    out.mkdir(parents=True, exist_ok=True)
    shim, ndk = base.shims(clang)
    linker, env = base.windows_paths()
    include = [shim, TREE / "android/render", TREE / "android/host", TREE / "android/runtime", ROOT / build_android.MOJO_DIR,
               build_android.launcher_native(), ndk, TREE / "tests/fixtures", ROOT / "tests/fixtures"]
    flags = [str(clang), "--target=x86_64-pc-windows-msvc", "-std=gnu11", "-O1", "-Wall", "-Wno-unused-function", "-Wno-microsoft-goto",
             "-Wno-unused-variable", "-Wno-deprecated-declarations", "-D_CRT_SECURE_NO_WARNINGS", "-DVK_USE_PLATFORM_ANDROID_KHR", *("-I" + str(i) for i in include)]
    objects, jobs = [], []
    for source in [*base.SOURCES, "tests/fixtures/vk_depth_store_probe.c"]:
        if edits and source != VULKAN:                          # unchanged: the object of the first build
            objects.append(OUT / "base" / (Path(source).stem + ".obj"))
            continue
        path = TREE / source
        if edits:
            text = path.read_text(encoding="utf8")
            for a, b in edits:
                assert text.count(a) == 1, (text.count(a), a[:80])
                text = text.replace(a, b)
            path = out / path.name
            path.write_text(text.replace('"../host/', '"'), encoding="utf8", newline="\n")
        objects.append(out / (Path(source).stem + ".obj"))
        jobs.append([*flags, "-c", str(path), "-o", str(objects[-1])])
    quiet = dict(capture_output=True, text=True, env=env, creationflags=subprocess.CREATE_NO_WINDOW)
    with ThreadPoolExecutor(3) as pool:
        for job, done in zip(jobs, pool.map(lambda j: subprocess.run(j, **quiet), jobs)):
            assert done.returncode == 0, (job[-3], done.stderr[-4000:])
    exe = out / "probe.exe"
    done = subprocess.run([str(linker), "/nologo", "/OUT:" + str(exe), *map(str, objects), "user32.lib", "libcmt.lib", "oldnames.lib"], **quiet)
    assert done.returncode == 0, (done.stdout + done.stderr)[-4000:]
    return exe


def run(exe, driver, name, samples, original=False, *more):
    data = OUT / ("original" if original else "new")
    data.mkdir(parents=True, exist_ok=True)
    if original:
        (data / "vk-depth-store-original").write_bytes(b"1")
    pictures = exe.parent / f"{name}.bin"
    done = base.start([str(exe), driver, str(base.LIBRARY), str(data), str(pictures), str(samples), *more], timeout=240)
    if done.returncode == 77:
        raise unittest.SkipTest("no Vulkan driver: " + driver)
    result = [line for line in done.stdout.splitlines() if line.startswith("RESULT ")]
    return (json.loads(result[0][7:]) if result else None), f"exit {done.returncode}\n" + done.stdout + done.stderr, pictures


def wrong(a, b):
    """Channels that differ, and pictures compared."""
    count = pictures = 0
    for (fa, pa), (fb, pb) in zip(base.frames(a), base.frames(b), strict=True):
        assert fa == fb and pa.shape == pb.shape and pa[..., :3].std() > 5, (fa, fb, pa[..., :3].std())
        count, pictures = count + int((pa != pb).sum()), pictures + 1
    return count, pictures


class VkDepthStoreTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.exe, cls.drivers = (OUT / "base/probe.exe" if os.environ.get("HOMM5_KEEP_PROBE") else build("base")), base.drivers()
        if not cls.drivers:
            raise unittest.SkipTest("no Vulkan driver on this PC")

    def pictures(self, driver):
        if driver not in self.drivers:
            self.skipTest("no " + driver)
        for samples in (0, 4):
            with self.subTest(driver=driver, samples=samples):
                (new, text, a), (old, before, b) = (run(self.exe, self.drivers[driver], f"{driver}-{samples}-{o}", samples, o) for o in (False, True))
                self.assertTrue(new and old, (text[-1500:], before[-1500:]))
                self.assertEqual((new["errors"], old["errors"]), (0, 0), text[-2500:] + before[-2500:])
                count, pictures = wrong(a, b)
                self.assertEqual(count, 0)
                self.assertGreaterEqual(pictures, 40)
                self.assertEqual(new["answers"], old["answers"])
                self.assertGreater(min(new["answers"]), 1000)
                self.assertEqual(new["plain_loads"], 0)
                self.assertGreater(new["plain_drops"], new["plain_frames"])        # the scene's in each, the shadow map's in some
                self.assertEqual((old["drops"], old["secondaries"]), (0, 0))
                self.assertLess(new["stores"], old["stores"])
                self.assertIn("[vk-depth-store] original=0", text)
                self.assertIn("dropped at Present", text)
                print(driver, samples, "pictures", pictures, "| new", {k: new[k] for k in ("secondaries", "loads", "stores", "drops", "checks")}, "| old", {k: old[k] for k in ("loads", "stores")})

    def test_system_driver(self):
        self.pictures("system")

    def test_software_driver(self):
        self.pictures("swiftshader")

    def test_a_reused_discard_depth_is_stored_from_then_on(self):
        """The game may go on with a Discard depth without a clear: Direct3D allows any picture, PC drivers keep the old depth.
        One frame may differ; then the backend sees it and stores these surfaces."""
        name = next(iter(self.drivers))
        (new, text, a), (old, before, b) = (run(self.exe, self.drivers[name], f"reuse-{o}", 0, o, "reuse") for o in (False, True))
        self.assertTrue(new and old, (text[-1500:], before[-1500:]))
        self.assertEqual((new["errors"], old["errors"], old["first_errors"]), (0, 0, 0), text[-1500:])
        self.assertGreater(new["first_errors"], 0)
        self.assertEqual(text.count("is used again without a clear"), 1)
        self.assertNotIn("is used again without a clear", before)
        a, b = dict(base.frames(a)), dict(base.frames(b))
        self.assertEqual(sorted(a), sorted(b))
        self.assertTrue({9000, 9001, 9002, 9003} <= set(a))
        self.assertEqual([f for f in a if f != 9000 and (a[f] != b[f]).any()], [])

    def test_errors_are_found(self):
        name = next(iter(self.drivers))
        good, _, reference = run(self.exe, self.drivers[name], "reference", 0)

        def one(item):
            i, (what, a, b, where) = item
            result, text, pictures = run(build(f"sabotage{i}", [(a, b)]), self.drivers[name], "picture", 0)
            if where == "checker":
                return what, result is None or result["errors"] > 0
            if where == "stores":
                return what, result["stores"] > good["stores"]
            if where == "loads":
                return what, result["plain_loads"] > good["plain_loads"]
            if where == "count":
                return what, result["plain_drops"] < good["plain_drops"] or result["drops"] < good["drops"]
            return what, result is None or result["errors"] > 0 or wrong(pictures, reference)[0] > 0
        with ThreadPoolExecutor(2) as pool:
            for what, found in pool.map(one, enumerate(SABOTAGE)):
                with self.subTest(what=what):
                    self.assertTrue(found, what)


def tearDownModule():
    """The compared pictures take gigabytes and nobody reads them after a run; HOMM5_KEEP_PICTURES=1 keeps them."""
    if not os.environ.get("HOMM5_KEEP_PICTURES"):
        for picture in OUT.rglob("*.bin"):
            picture.unlink(missing_ok=True)


if __name__ == "__main__":
    unittest.main()
