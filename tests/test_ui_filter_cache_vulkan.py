"""The kept interface texels on Vulkan (android/render/h5r_ui_cache.c over h5r_vulkan.c), offscreen on this PC.

The production cache, draw path, texture objects and Vulkan backend with the shipped shader library play 300 frames of an
interface through a texture update, a freed and remade texture, other filters, a resized window, a Reset and the way to 100 %
and back. fixtures/vk_call_checker.h checks every call (layouts, barriers, lifetimes, pass compatibility); the pictures are
compared with those of the marker ui-filter-original. Failures: without memory, or with a pipeline the driver refuses, the
picture is the direct one. SABOTAGE: errors put into the backend or the cache have to be found.
Drivers: the PC's own and SwiftShader where a browser brought it (HOMM5_VK_DRIVERS="name=path;..." names others)."""
import json
import os
import shutil
import struct
import subprocess
import sys
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import numpy as np

from test_static_tls import ROOT
from test_ui_filter_cache import windows_paths

sys.path.insert(0, str(ROOT / "tools"))
LIBRARY = ROOT / "build/android-game/assets/shaders"
OUT = ROOT / "build/tests/ui_filter_cache_vulkan"
SOURCES = ["android/render/" + n for n in ("h5r_vulkan.c", "h5r_ui_cache.c", "h5r_draw.c", "h5r_objects.c", "h5r_blur.c", "h5r_ff.c",
                                           "h5r_format.c", "h5r_shaderlib.c")]
SOURCES += ["android/host/com.c", "android/host/d3d9_format.c", "android/host/d3d9_texel.c"]
SHIMS = {
    "pthread.h": """#pragma once
#include <time.h>
#include <stdint.h>
typedef struct { void *p; } pthread_mutex_t, pthread_cond_t, pthread_once_t;
typedef uintptr_t pthread_t; typedef unsigned pthread_key_t;
typedef struct { int x; } pthread_attr_t, pthread_condattr_t, pthread_mutexattr_t;
#define PTHREAD_MUTEX_INITIALIZER { 0 }
#define PTHREAD_COND_INITIALIZER { 0 }
#define PTHREAD_ONCE_INIT { 0 }
#define PTHREAD_CREATE_DETACHED 1
int pthread_mutex_lock(pthread_mutex_t *); int pthread_mutex_unlock(pthread_mutex_t *); int pthread_mutex_trylock(pthread_mutex_t *);
int pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *); int pthread_once(pthread_once_t *, void (*)(void));
int pthread_attr_init(pthread_attr_t *); int pthread_attr_destroy(pthread_attr_t *); int pthread_attr_setdetachstate(pthread_attr_t *, int);
int nanosleep(const struct timespec *, struct timespec *);
""",
    "unistd.h": "#pragma once\n#include <stddef.h>\n#include <stdint.h>\ntypedef int pid_t;\nint usleep(unsigned us);\nint unlink(const char *);\n",
    "sys/system_properties.h": "#pragma once\n#define PROP_VALUE_MAX 92\nint __system_property_get(const char *name, char *value);\n",
    "sys/sysinfo.h": "#pragma once\nstruct sysinfo { unsigned long long totalram, freeram; unsigned mem_unit; };\nint sysinfo(struct sysinfo *);\n",
    "sys/stat.h": "#pragma once\nint mkdir(const char *path, int mode);\n",
    "android/native_window.h": "#pragma once\ntypedef struct ANativeWindow ANativeWindow;\nint ANativeWindow_getWidth(ANativeWindow *);\n"
                               "int ANativeWindow_getHeight(ANativeWindow *);\nvoid ANativeWindow_release(ANativeWindow *);\n",
    "dlfcn.h": "#pragma once\n#define RTLD_NOW 2\n#define RTLD_LOCAL 0\n#define RTLD_GLOBAL 0\nvoid *dlopen(const char *, int);\n"
               "void *dlsym(void *, const char *);\nchar *dlerror(void);\nint dlclose(void *);\n",
}
CACHE, VULKAN = "android/render/h5r_ui_cache.c", "android/render/h5r_vulkan.c"
# (name, file, text, replacement, what has to be found: "checker" or "picture")
FEW_SETS = ("vk_persistent_sets ? PERSISTENT_SETS_PER_SLOT - 1u", "vk_persistent_sets ? 0u")     # a full table: no error by itself
SABOTAGE = [
    ("the atlas is destroyed at once", VULKAN, "        if (!all && e->serial > V.completed) { V.deferred[w++] = *e; continue; }\n", "", "checker"),
    ("no barrier after the fill", VULKAN, "    ci.dependencyCount = 2; ci.pDependencies = dep;\n",
     "    ci.dependencyCount = 1; ci.pDependencies = dep;\n", "checker"),
    ("the pass does not wait for reads", VULKAN, "        VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;\n",
     "        VK_PIPELINE_STAGE_TRANSFER_BIT;\n", "checker"),
    ("the pass leaves another layout", VULKAN,
     "        k.cfinal = t->color->is_bb ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;\n",
     "        k.cfinal = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;\n", "checker"),
    ("a set is rewritten in flight", VULKAN, ("        if ((!vk_persistent_sets || entry->serial <= V.completed) &&\n", FEW_SETS[0]),
     ("        if (1 &&\n", FEW_SETS[1]), "checker"),
    ("the fills load nothing", VULKAN, "        k.cload = (clear & 1) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;\n",
     "        k.cload = (clear & 1) || t->w == 2048u ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;\n", "picture"),
    ("new texels are not noticed", CACHE, "void h5r_ui_cache_written(h5r_texture *t) { t->content = ++content_serial; }",
     "void h5r_ui_cache_written(h5r_texture *t) { if (!t->content) t->content = ++content_serial; }", "picture"),
    # only a device whose vertex grid is coarser than 1/256 pixel shows it: SwiftShader, 1/16
    ("every device has the grid 1/256", VULKAN, "    h5r_ui_grid = 1u << (grid_bits < 4 ? 4 : grid_bits > 8 ? 8 : grid_bits);\n", "    (void)grid_bits;\n", "grid"),
]


def drivers():
    if os.environ.get("HOMM5_VK_DRIVERS"):
        return dict(d.split("=", 1) for d in os.environ["HOMM5_VK_DRIVERS"].split(";"))
    found = {}
    if Path(r"C:\Windows\System32\vulkan-1.dll").is_file():
        found["system"] = "vulkan-1.dll"
    software = sorted(Path(r"C:\Program Files (x86)\Microsoft\EdgeWebView\Application").glob("*/vk_swiftshader.dll"))
    if software:
        found["swiftshader"] = str(software[-1])
    return found


def shims(clang):
    shim, ndk = OUT / "shim", OUT / "ndk"
    if shim.is_dir():
        return shim, ndk
    for file, text in SHIMS.items():
        (shim / file).parent.mkdir(parents=True, exist_ok=True)
        (shim / file).write_text(text, encoding="utf8", newline="\n")
    runtime = (ROOT / "android/runtime/recomp_types.h").read_text(encoding="utf8")
    for a, b in (('#error "This header is the ARM64 runtime model', "//"),
                 ("return freq ? recomp_tsc_scale(ticks,freq) : ticks;", "(void)freq; return ticks;")):
        assert runtime.count(a) == 1, a
        runtime = runtime.replace(a, b)
    (shim / "recomp_types.h").write_text(runtime, encoding="utf8", newline="\n")
    for folder in ("GLES2", "GLES3", "KHR", "vulkan", "vk_video"):
        shutil.copytree(clang.parents[1] / "sysroot/usr/include" / folder, ndk / folder, dirs_exist_ok=True)
    return shim, ndk


def build(name, edits=()):
    """probe.exe of the production sources, with `edits` = (file, text, replacement) put into them."""
    import build_android
    clang = Path(build_android.CLANG)
    out = OUT / name
    out.mkdir(parents=True, exist_ok=True)
    shim, ndk = shims(clang)
    linker, env = windows_paths()
    include = [shim, ROOT / "android/render", ROOT / "android/host", ROOT / "android/runtime", ROOT / build_android.MOJO_DIR,
               build_android.launcher_native(), ndk, ROOT / "tests/fixtures"]
    flags = [str(clang), "--target=x86_64-pc-windows-msvc", "-std=gnu11", "-O1", "-Wall", "-Wno-unused-function", "-Wno-microsoft-goto",
             "-Wno-deprecated-declarations", "-D_CRT_SECURE_NO_WARNINGS", "-DVK_USE_PLATFORM_ANDROID_KHR", *("-I" + str(i) for i in include)]
    objects = []
    for source in [*SOURCES, "tests/fixtures/ui_filter_cache_vulkan_probe.c"]:
        mine = [e for e in edits if e[0] == source]
        if edits and not mine:                                  # unchanged: the object of the first build
            objects.append(OUT / "base" / (Path(source).stem + ".obj"))
            continue
        path = ROOT / source
        if mine:
            text = path.read_text(encoding="utf8")
            for _, a, b in mine:
                assert text.count(a) == 1, (source, text.count(a), a[:80])
                text = text.replace(a, b)
            path = out / path.name
            path.write_text(text.replace('"../host/', '"'), encoding="utf8", newline="\n")
        objects.append(out / (Path(source).stem + ".obj"))
        done = subprocess.run([*flags, "-c", str(path), "-o", str(objects[-1])], capture_output=True, text=True, env=env,
                              creationflags=subprocess.CREATE_NO_WINDOW)
        assert done.returncode == 0, (source, done.stderr[-4000:])
    exe = out / "probe.exe"
    done = subprocess.run([str(linker), "/nologo", "/OUT:" + str(exe), *map(str, objects), "user32.lib", "libcmt.lib", "oldnames.lib"],
                          capture_output=True, text=True, env=env, creationflags=subprocess.CREATE_NO_WINDOW)
    assert done.returncode == 0, (done.stdout + done.stderr)[-4000:]
    return exe


def start(command, **options):
    """Run a probe. Windows now and then puts a heap or a DLL into the 4 GB window at the fixed address the probe reserves
    (21 of 6000 starts): the probe then ends with 75 before it did anything, and only that is started again."""
    for _ in range(8):
        done = subprocess.run(command, capture_output=True, text=True, creationflags=subprocess.CREATE_NO_WINDOW, **options)
        if done.returncode != 75:
            break
    return done


def run(exe, driver, name, game_filter=3, original=False, options=()):
    data = OUT / ("original" if original else "kept")
    data.mkdir(parents=True, exist_ok=True)
    if original:
        (data / "ui-filter-original").write_bytes(b"1")
    pictures = exe.parent / f"{name}.bin"
    done = start([str(exe), driver, str(LIBRARY), str(data), str(pictures), str(game_filter), *options], timeout=240)
    if done.returncode == 77:
        raise unittest.SkipTest("no Vulkan driver: " + driver)
    result = [line for line in done.stdout.splitlines() if line.startswith("RESULT ")]
    assert result, (done.returncode, done.stdout[-3000:], done.stderr[-3000:])
    return json.loads(result[0][7:]), done.stdout, pictures


def frames(path):
    data, at = path.read_bytes(), 0
    while at < len(data):
        frame, w, h = struct.unpack_from("<3I", data, at)
        yield frame, np.frombuffer(data, np.uint8, w * h * 4, at + 12).reshape(h, w, 4)
        at += 12 + w * h * 4


def compare(a, b):
    """The largest difference of a channel, how many are over 1 and how many channels were compared."""
    worst = over = channels = 0
    for (fa, pa), (fb, pb) in zip(frames(a), frames(b), strict=True):
        assert fa == fb and pa.shape == pb.shape, (fa, fb, pa.shape, pb.shape)
        assert pa[..., :3].std() > 20, "an empty picture"
        delta = np.abs(pa.astype(np.int16) - pb)[..., :3]
        worst, over, channels = max(worst, int(delta.max())), over + int((delta > 1).sum()), channels + delta.size
    return worst, over, channels


@unittest.skipUnless((LIBRARY / "h5r_shaderlib.bin").is_file() and drivers(), "the shader library or a Vulkan driver is missing")
class UiFilterCacheVulkanTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        shutil.rmtree(OUT, ignore_errors=True)
        cls.exe = build("base")

    def test_a_taken_window_is_tried_again(self):
        """The guest window is taken before the probe asks for it in the first starts, as Windows does by chance."""
        code = "import pathlib,sys; p=pathlib.Path(sys.argv[1]); n=int(p.read_text())+1; p.write_text(str(n)); sys.exit(75 if n<int(sys.argv[2]) else 5)"
        count = OUT / "starts.txt"
        for needed, starts, result in ((1, 1, 5), (4, 4, 5), (99, 8, 75)):
            count.write_text("0")
            self.assertEqual(start([sys.executable, "-c", code, str(count), str(needed)]).returncode, result)
            self.assertEqual(int(count.read_text()), starts)

    def test_pictures_and_calls(self):
        self.pictures({n: d for n, d in drivers().items() if n != "swiftshader"})

    def test_pictures_and_calls_software(self):
        self.pictures({n: d for n, d in drivers().items() if n == "swiftshader"})

    def pictures(self, found):
        if not found:
            self.skipTest("no such driver here")
        jobs = [(n, d, f) for n, d in found.items() for f in (3, 4, 2)]

        def one(job):
            name, driver, f = job
            direct = run(self.exe, driver, f"{name}-{f}-direct", f, original=True)
            kept = run(self.exe, driver, f"{name}-{f}-kept", f, options=("slow",) if f == 4 else ())
            return job, direct, kept, compare(direct[2], kept[2])
        with ThreadPoolExecutor(3) as pool:
            for (name, _, f), direct, kept, (worst, over, channels) in pool.map(one, jobs):
                with self.subTest(driver=name, filter=f):
                    print(name, f, "worst", worst, "over 1:", over, "of", channels, kept[0])
                    self.assertEqual((direct[0]["errors"], direct[0]["atlases"]), (0, 0), direct[1][-3000:])
                    self.assertEqual((kept[0]["errors"], kept[0]["left"]), (0, 0), kept[1][-3000:])
                    self.assertGreaterEqual(kept[0]["atlases"], 4)
                    self.assertGreater(kept[0]["atlas_reads"], 300)
                    self.assertEqual((kept[0]["held_after_off"], kept[0]["held_after_100"]), (0, 0))
                    self.assertLessEqual(worst, 3)
                    self.assertLess(over / channels, 2e-5)

    def test_failures_give_the_direct_picture(self):
        driver = next(iter(drivers().values()))
        direct = run(self.exe, driver, "failure-direct", original=True)

        def one(what):
            return what, run(self.exe, driver, f"failure-{what}", options=(f"fail={what}",))
        with ThreadPoolExecutor(3) as pool:
            for what, failed in pool.map(one, ("image", "memory", "fill", "read")):
                with self.subTest(failure=what):
                    worst, over, _ = compare(direct[2], failed[2])
                    print(what, "worst", worst, failed[0])
                    self.assertGreater(failed[0]["failed"], 0)
                    self.assertEqual((failed[0]["errors"], failed[0]["left"]), (0, 0), failed[1][-3000:])
                    self.assertEqual((worst, over), (0, 0))

    def test_errors_are_found(self):
        found, sabotage = drivers(), [s for s in SABOTAGE if s[4] != "grid" or "swiftshader" in drivers()]
        driver = {"checker": next(iter(found)), "picture": next(iter(found)), "grid": "swiftshader"}
        direct = {name: run(self.exe, found[name], "sabotage-direct-" + name, original=True)[2]
                  for name in {driver[s[4]] for s in sabotage}}

        def one(item):
            i, (title, file, a, b, found_by) = item
            exe = build(f"sabotage{i}", [(file, a, b)] if isinstance(a, str) else [(file, *pair) for pair in zip(a, b)])
            result, _, pictures = run(exe, found[driver[found_by]], "kept", options=("slow",))
            return title, found_by, result["errors"], compare(direct[driver[found_by]], pictures)
        few = run(build("few_sets", [(VULKAN, *FEW_SETS)]), found[driver["checker"]], "kept", options=("slow",))
        self.assertEqual(few[0]["errors"], 0, few[1][-3000:])
        with ThreadPoolExecutor(3) as pool:
            for title, found_by, errors, (worst, over, _) in pool.map(one, enumerate(sabotage)):
                with self.subTest(sabotage=title):
                    print(title, "->", errors, "errors, worst", worst, "over 1:", over)
                    self.assertTrue(errors if found_by == "checker" else worst > 3, (errors, worst))


def tearDownModule():
    """The compared pictures take gigabytes and nobody reads them after a run; HOMM5_KEEP_PICTURES=1 keeps them."""
    if not os.environ.get("HOMM5_KEEP_PICTURES"):
        for picture in OUT.rglob("*.bin"):
            picture.unlink(missing_ok=True)


if __name__ == "__main__":
    unittest.main()
