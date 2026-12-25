"""FMOD's Vorbis decoder: the lifted bodies against android/host/vorbis_decode.h on streams of the player's own game, on an ARM64 device.

Rounding to nearest at 24 bits (control word 007F): every call must give the same result, registers, samples and guest memory. With the game's
own word (0C3F, chop) the lifted x87 code cuts every result and the native code rounds it, so a 16-bit sample may differ by one, everything else
must be equal. Damaged packets take the ways through "bad code word" and "end of packet"."""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "tools"), str(ROOT / "tests")]
import android_probe  # noqa: E402

WORK = ROOT / "build/tests/vorbis-decode"
SOURCES = ROOT / "generated/fmod-x86"
IMAGE = ROOT / "generated/input/fmod.dll"
HEADERS = ("android/host/vorbis_native.c", "android/host/vorbis_decode.h", "android/host/host.h", "android/runtime/recomp_types.h", "reference/vorbis/mdct_inverse.h",
           "tools/native_routes.py", "tests/fixtures/vorbis_decode_probe.c")


def run(command):
    result = subprocess.run([str(c) for c in command], capture_output=True, text=True, creationflags=android_probe.NO_WINDOW)
    if result.returncode:
        raise AssertionError(result.stderr[-3000:])


def build():
    """The probe with fmod.dll's code as the build transforms it (without the profile)."""
    import pefile
    import build_android as builder
    from android_tools import CLANG
    folder = WORK / "obj"
    folder.mkdir(parents=True, exist_ok=True)
    pe = pefile.PE(str(IMAGE), fast_load=False)
    base = pe.OPTIONAL_HEADER.ImageBase
    (WORK / "fmod.img").write_bytes(pe.get_memory_mapped_image().ljust(pe.OPTIONAL_HEADER.SizeOfImage, b"\0"))
    names = [(i.address - base + 0x11000000, (i.name or b"%d" % i.ordinal).decode()) for e in pe.DIRECTORY_ENTRY_IMPORT for i in e.imports]
    from native_routes import VORBIS_ROUTES
    import reach_prune
    # Whole bodies: which of them are dead or shared depends on the other modules and the profile.
    builder.PGO_GENERATE, reach_prune.prune_generated = True, lambda text, module: text
    generated = builder.GENERATED_FLAGS + ["-DRECOMP_LOCAL_REGS", "-DRECOMP_PLAIN_MEMORY", "-I" + SOURCES.as_posix(), "-I" + (ROOT / "android/runtime").as_posix()]
    bodies, jobs = set(), []
    for source in sorted(SOURCES.glob("fmod_*.c")):
        text = builder.transform_source(source, True)[1]
        found = re.findall(rb"^void (sub_[0-9A-F]{8})(_lifted)?\(void\) ?\{", text, re.M)
        bodies.update(name for name, _ in found)
        # What the host replaces keeps its lifted body here.
        text += b"".join(b"void %s(void) { %s_lifted(); }\n" % (name, name) for name, moved in found if moved)
        out = folder / source.name
        if not out.is_file() or out.read_bytes() != text or not out.with_suffix(".o").is_file():
            out.write_bytes(text)
            jobs.append([CLANG, *generated, "-c", out, "-o", out.with_suffix(".o")])
    table = "#define VP_FUNCTIONS(X) " + " ".join("X(%s, %s)" % (n[4:].decode(), VORBIS_ROUTES.get(n, n).decode()) for n in sorted(bodies))
    table += "\n#define VP_IMPORTS(X) " + " ".join('X(%08X, "%s")' % n for n in names) + "\n"
    (WORK / "vorbis_probe_table.h").write_text(table)
    host = builder.HOST_FLAGS + ["-I" + WORK.as_posix(), "-I" + SOURCES.as_posix(), "-include", "fmod_entry.h", "-Wextra", "-Wno-unused-parameter", "-Wno-sign-compare"]
    probe, native = ROOT / "tests/fixtures/vorbis_decode_probe.c", ROOT / "android/host/vorbis_native.c"
    jobs += [[CLANG, *host, "-c", probe, "-o", folder / "probe.o"], [CLANG, *host, "-c", native, "-o", folder / "native.o"]]
    with ThreadPoolExecutor(6) as pool:
        list(pool.map(run, jobs))
    executable = WORK / "probe"
    run([CLANG, "--target=" + builder.TARGET, "-static", "-Wl,--defsym=g_guest_mem=0x2000000000", *sorted(folder.glob("fmod_*.o")), folder / "probe.o",
         folder / "native.o", "-lm", "-o", executable])
    return executable


def streams(limit):
    """The first Vorbis streams of the sound packages, of different rates and channels, none longer than a minute or so."""
    names = os.environ.get("HOMM5_VORBIS")
    if names:
        return [Path(n) for n in names.split(os.pathsep)]
    settings = ROOT / "port.json"
    if not settings.is_file():
        raise unittest.SkipTest("no game folder (port.json)")
    game, found = Path(json.loads(settings.read_text(encoding="utf-8"))["game_directory"]), {}
    for package in ("soundsfx.pak", "sound.pak"):
        if not (game / "data" / package).is_file():
            continue
        with zipfile.ZipFile(game / "data" / package) as archive:
            for item in archive.infolist():
                if not 20_000 < item.file_size < 400_000:
                    continue
                with archive.open(item) as file:
                    head = file.read(64)
                if head[:4] != b"OggS" or head[28:35] != b"\x01vorbis":
                    continue
                kind = (head[39], int.from_bytes(head[40:44], "little"))
                if len(found.setdefault(kind, [])) < 2:
                    data = archive.read(item)
                    path = WORK / ("stream-%dch-%d-%s.ogg" % (*kind, hashlib.sha256(data).hexdigest()[:8]))
                    path.write_bytes(data)
                    found[kind].append(path)
    result = [p for group in found.values() for p in group][:limit]
    if not result:
        raise unittest.SkipTest("no Vorbis stream in the game's packages")
    return result


class VorbisDecode(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        android_probe.require_serial()
        if not SOURCES.is_dir() or not IMAGE.is_file():
            raise unittest.SkipTest("no lifted fmod.dll")
        WORK.mkdir(parents=True, exist_ok=True)
        cls.streams = streams(8)
        cls.device = android_probe.DeviceProbe(build())
        for path in (WORK / "fmod.img", *cls.streams):
            pushed = subprocess.run([cls.device.adb, "-s", android_probe.SERIAL, "push", str(path), cls.device.remote_dir + "/" + path.name], capture_output=True,
                                    text=True, creationflags=android_probe.NO_WINDOW)
            if pushed.returncode:
                raise AssertionError(pushed.stderr)

    @classmethod
    def tearDownClass(cls):
        cls.device.close()

    def play(self, path, word, seed, loops=0):
        folder = self.device.remote_dir
        result = self.device.run([folder + "/fmod.img", folder + "/" + path.name, word, seed, loops], timeout=300)
        self.last = result.stdout
        print(result.stdout.strip().splitlines()[-1] if result.stdout.strip() else result.stderr)
        self.assertEqual(result.returncode, 0, result.stdout[-3000:] + result.stderr)
        self.assertIn("[vorbis] decoder native", result.stdout)
        self.assertIn("[vorbis] decoder lifted", result.stdout)

    def test_equal_bit_for_bit_when_both_round(self):
        for path in self.streams:
            for seed in (0, 1, 2):
                with self.subTest(stream=path.name, seed=seed):
                    self.play(path, "007F", seed)

    def test_the_comparison_sees_one_bit(self):
        """With 53-bit intermediates the lifted overlap-add is not the native one: the memory must show it."""
        folder, path = self.device.remote_dir, self.streams[0]
        result = self.device.run([folder + "/fmod.img", folder + "/" + path.name, "027F", 0, 0], timeout=300)
        self.assertEqual(result.returncode, 1, result.stdout[-2000:])
        self.assertIn("memory 0", result.stdout)

    def test_game_control_word(self):
        for path in self.streams:
            for seed in (0, 3):
                with self.subTest(stream=path.name, seed=seed):
                    self.play(path, "0C3F", seed)
                    # chop against round shows in the floats, almost never in a sample
                    self.assertNotIn("floats in 0 calls", self.last)

    def test_cost(self):
        for path in self.streams[:3]:
            self.play(path, "0C3F", 0, 2)


if __name__ == "__main__":
    unittest.main()
