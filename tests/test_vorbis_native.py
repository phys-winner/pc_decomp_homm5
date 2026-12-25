import ctypes
import hashlib
import json
import math
import os
from pathlib import Path
import random
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import native_routes


class VorbisNative(unittest.TestCase):
    def test_routes(self):
        for edition, folder in (("toe", "generated"), ("vanilla", "generated/vanilla"), ("hof", "generated/hof")):
            sources = ROOT / folder / "fmod-x86"
            if not sources.exists():
                self.skipTest("local FMOD lifts unavailable")
            calls = entries = 0
            seen = set()
            for source in sources.glob("*.c"):
                original = source.read_bytes()
                if not any(name in original for name in native_routes.VORBIS_ROUTES):
                    continue
                transformed, c, e = native_routes.apply_native_routes(
                    original, edition, module="fmod", dispatch=source.name == "recomp_dispatch.c",
                    groups=("vorbis_mdct",))
                for name, route in native_routes.VORBIS_ROUTES.items():
                    self.assertNotIn(b"RECOMP_CALL(" + name + b")", transformed)
                    self.assertNotIn(b", " + name + b"},", transformed)
                    if route + b"}" in transformed or b"RECOMP_CALL(" + route + b")" in transformed:
                        seen.add(route)
                calls += c
                entries += e
            # one row each; direct calls: ov_read 3, the overlap-add 6 + 3 (labelled bodies of its two callers), the transform 1
            self.assertEqual(entries, len(native_routes.VORBIS_ROUTES))
            self.assertEqual(seen, set(native_routes.VORBIS_ROUTES.values()))
            self.assertEqual(calls, 13)
        build = (ROOT / "tools/build_android.py").read_text()
        self.assertNotIn("sub_1103A40A", build)
        self.assertIn('"-ffp-contract=off"', build)

    def test_contract(self):
        source = "android/host/vorbis_native.c"
        code = (ROOT / source).read_text()
        for token in ("vorbis_native_off", "vorbis_native_check", "g_esp = sp + 4", "sub_1103A40A();"):
            self.assertIn(token, code)
        for edition in ("toe", "vanilla", "hof"):
            pins = json.loads((ROOT / f"config/{edition}.patches.json").read_text())["sources"]
            for name in (source, "reference/vorbis/mdct_inverse.h", "tools/native_routes.py", "tools/build_android.py"):
                digest = hashlib.sha256((ROOT / name).read_bytes().replace(b"\r\n", b"\n")).hexdigest()
                self.assertEqual(pins[name], digest)

    def test_numerics(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            src = directory / "transform.c"
            src.write_text('#include "mdct_inverse.h"\nint _fltused;\n'
                           'void run(int n, int l, float *t, int *b, float *in, float *out) {\n'
                           '    mdct_lookup table = {n,l,t,b}; mdct_backward(&table,in,out);\n}\n')
            flags = ["-O2", "-ffp-contract=off", "-I", str(ROOT / "reference/vorbis")]
            if os.name == "nt":
                # No host CRT or SDK needed: the inverse kernel has no external calls.
                ndk = Path(os.environ.get("ANDROID_NDK_HOME", "")) / "toolchains/llvm/prebuilt/windows-x86_64/bin"
                clang = shutil.which("clang") or ndk / "clang.exe"
                linker = shutil.which("ld.lld") or ndk / "ld.lld.exe"
                if not Path(clang).is_file() or not Path(linker).is_file():
                    self.skipTest("no Windows-target clang and LLVM linker")
                dll = directory / "transform.dll"
                obj = directory / "transform.obj"
                subprocess.run([clang, "--target=x86_64-pc-windows-msvc", *flags, "-c", src, "-o", obj], check=True)
                subprocess.run([linker, "-flavor", "link", "/dll", "/noentry", "/nodefaultlib",
                                "/export:run", f"/out:{dll}", obj], check=True)
            else:
                cc = shutil.which("clang") or shutil.which("gcc")
                if not cc:
                    self.skipTest("no host C compiler")
                dll = directory / "transform.so"
                subprocess.run([cc, *flags, "-shared", "-fPIC", src, "-o", dll], check=True)
            lib = ctypes.CDLL(str(dll))
            try:
                lib.run.argtypes = [ctypes.c_int, ctypes.c_int] + [ctypes.c_void_p] * 4
                lib.run.restype = None
                for n in (256, 2048):
                    self.compare_transform(lib.run, n)
            finally:
                if os.name == "nt":
                    import _ctypes
                    _ctypes.FreeLibrary(lib._handle)

    def compare_transform(self, run, n):
        l = n.bit_length() - 1
        trig = (ctypes.c_float * (n + n//4))()
        bits = (ctypes.c_int * (n//4))()
        for i in range(n//4):
            a = math.pi * 4*i/n
            b = math.pi*(2*i+1)/(2*n)
            trig[2*i:2*i+2] = math.cos(a), -math.sin(a)
            trig[n//2+2*i:n//2+2*i+2] = math.cos(b), math.sin(b)
        for i in range(n//8):
            a = math.pi*(4*i+2)/n
            trig[n+2*i:n+2*i+2] = math.cos(a)/2, -math.sin(a)/2
            acc = int(f"{i:0{l-1}b}"[::-1], 2)
            bits[2*i:2*i+2] = ((~acc) & (n//2-1))-1, acc
        rng = random.Random(n)
        data = (ctypes.c_float * (n//2))(*(rng.uniform(-1, 1)/math.sqrt(n) for _ in range(n//2)))
        ref = [sum(x*math.cos(2*math.pi/n*(j+.5+n/4)*(k+.5))
                   for k, x in enumerate(data)) for j in range(n)]
        for inplace in (True, False):
            with self.subTest(n=n, inplace=inplace):
                raw = ctypes.create_string_buffer(4*n+2)
                out = (ctypes.c_float*n).from_buffer(raw, 1)
                out[:n//2] = data
                run(n, l, trig, bits, out if inplace else data, out)
                self.assertTrue(all(abs(x-y) <= 2e-6+2e-5*abs(y) for x,y in zip(out,ref)))
                self.assertEqual(raw.raw[::4*n+1], b"\0\0")
