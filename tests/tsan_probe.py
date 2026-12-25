"""ThreadSanitizer for C probes on the ARM64 test device, for computers without a Linux compiler.

The ThreadSanitizer runtime of the NDK stops in the first thread (CHECK failed in tsan_rtl.cpp), so a probe is linked against
glibc and libtsan of Debian 12 (arm64) and brings its own loader and libraries. HOMM5_ARM64_SYSROOT names the folder with the
unpacked packages libc6, libc6-dev, linux-libc-dev, libgcc-s1, libgcc-12-dev, libstdc++6 and libtsan2:
    python tests/tsan_probe.py FOLDER_WITH_DEB_FILES SYSROOT
"""
import io
import lzma
import os
import subprocess
import sys
import tarfile
import unittest
from pathlib import Path

from android_probe import CLANG, NO_WINDOW, SERIAL, ADB, parse_program_result, require_serial

FOLDER = '/data/local/tmp/homm5-tests/glibc'
LIBRARIES = ('lib/aarch64-linux-gnu/ld-linux-aarch64.so.1', 'lib/aarch64-linux-gnu/libc.so.6', 'lib/aarch64-linux-gnu/libm.so.6',
             'lib/aarch64-linux-gnu/libgcc_s.so.1', 'usr/lib/aarch64-linux-gnu/libtsan.so.2', 'usr/lib/aarch64-linux-gnu/libstdc++.so.6')
# clang calls these names, the runtime of GCC 12 intercepts the plain ones
SHIM = '''#include <string.h>
void *__tsan_memset(void *d, int c, size_t n) { return memset(d, c, n); }
void *__tsan_memcpy(void *d, const void *s, size_t n) { return memcpy(d, s, n); }
void *__tsan_memmove(void *d, const void *s, size_t n) { return memmove(d, s, n); }
'''


def sysroot():
    require_serial()
    root = Path(os.environ.get('HOMM5_ARM64_SYSROOT') or 'missing')
    if not all((root / name).is_file() for name in LIBRARIES):
        raise unittest.SkipTest('set HOMM5_ARM64_SYSROOT to the unpacked arm64 packages (see tests/tsan_probe.py)')
    return root.resolve()


def _adb(*args, timeout=60):
    return subprocess.run([str(ADB) if ADB.is_file() else 'adb', '-s', SERIAL, *map(str, args)], capture_output=True, text=True,
                          timeout=timeout, creationflags=NO_WINDOW)


def compile_tsan_probe(source, executable, flags=()):
    root = sysroot()
    base = [str(CLANG), '--target=aarch64-linux-gnu', f'--sysroot={root}', f'--gcc-toolchain={root / "usr"}', '-O1', '-pthread']
    shim, obj = executable.with_suffix('.shim.c'), executable.with_suffix('.o')
    shim.write_text(SHIM, encoding='utf8')
    for command in ([*base, '-std=gnu11', '-g', '-fsanitize=thread', '-fPIE', *flags, '-c', str(source), '-o', str(obj)],
                    [*base, '-pie', '-fuse-ld=lld', '--rtlib=libgcc', '--unwindlib=libgcc', '-fno-builtin', str(shim), str(obj),
                     f'-L{root}/usr/lib/gcc/aarch64-linux-gnu/12', '-Wl,--no-as-needed', '-ltsan', '-lm', '-Wl,--allow-shlib-undefined',
                     f'-Wl,--dynamic-linker={FOLDER}/ld-linux-aarch64.so.1', '-Wl,--disable-new-dtags', f'-Wl,-rpath,{FOLDER}',
                     '-o', str(executable)]):
        built = subprocess.run(command, capture_output=True, text=True, timeout=90, creationflags=NO_WINDOW)
        assert built.returncode == 0, built.stdout + built.stderr
    return executable


class TsanProbe:
    """with TsanProbe(executable) as probe: probe.run(args) -> CompletedProcess of the remote program"""
    def __init__(self, executable):
        root = sysroot()
        assert _adb('shell', f'rm -rf {FOLDER}; mkdir -p {FOLDER}').returncode == 0
        for item in (*(root / name for name in LIBRARIES), executable):
            pushed = _adb('push', item, f'{FOLDER}/{Path(item).name}')
            assert pushed.returncode == 0, pushed.stdout + pushed.stderr
        _adb('shell', f'chmod 755 {FOLDER}/*')
        self.name = Path(executable).name

    def run(self, args=(), timeout=60):
        line = f'cd {FOLDER}; timeout {timeout} ./{self.name} {" ".join(map(str, args))} 2>&1; r=$?; echo; echo HOMM5_EXIT=$r'
        done = _adb('shell', line, timeout=timeout + 20)
        output, code = parse_program_result(done.stdout, done.stderr)
        return subprocess.CompletedProcess(done.args, code, output, output)

    def __enter__(self):
        return self

    def __exit__(self, *_):
        _adb('shell', f'rm -rf {FOLDER}')


def unpack(debs, root):
    root, links = Path(root).resolve(), []
    for deb in sorted(Path(debs).glob('*.deb')):
        data, at = deb.read_bytes(), 8
        assert data[:8] == b'!<arch>\n', deb.name
        while at < len(data):
            name, size = data[at:at + 16].decode().strip().rstrip('/'), int(data[at + 48:at + 58])
            body, at = data[at + 60:at + 60 + size], at + 60 + size + (size & 1)
            if name != 'data.tar.xz':
                continue
            archive = tarfile.open(fileobj=io.BytesIO(lzma.decompress(body)))
            for member in archive:
                out = (root / member.name).resolve()
                assert out.is_relative_to(root), member.name
                if member.isfile():
                    out.parent.mkdir(parents=True, exist_ok=True)
                    out.write_bytes(archive.extractfile(member).read())
                elif member.issym() or member.islnk():
                    links.append((member, out))
    for _ in range(3):      # links to links; copies, because Windows makes no links without rights
        for member, out in links:
            absolute = member.islnk() or member.linkname.startswith('/')
            source = (root / member.linkname.lstrip('/') if absolute else out.parent / member.linkname).resolve()
            if source.is_relative_to(root) and source.is_file() and not out.exists():
                out.parent.mkdir(parents=True, exist_ok=True)
                out.write_bytes(source.read_bytes())


if __name__ == '__main__':
    unpack(sys.argv[1], sys.argv[2])
