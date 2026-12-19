# Third-party notices

Project-authored port code and documentation are GPL-3.0-or-later. The following
components and upstream-derived portions retain their original terms. This file
does not grant rights to original game code or data.

## Source dependencies

| Component | Version or revision | License | Source and license file |
| --- | --- | --- | --- |
| pcrecomp | `904ac3129d0c9d05efbeec19a1dce6abbe7f5d26` | MIT | [Upstream](https://github.com/sp00nznet/pcrecomp), [LICENSE](reference/pcrecomp/LICENSE) |
| Snapdragon Game Super Resolution 1 | `d926f074bcb9d714e179f1ce0fcb9ee2eeb5074e`, adapted mobile RGBA shader, copyright (c) 2025, Qualcomm Innovation Center, Inc. All rights reserved. | BSD-3-Clause | [Upstream](https://github.com/SnapdragonGameStudios/snapdragon-gsr), [LICENSE](reference/sgsr/LICENSE) |
| MojoShader | `cf2661bcb55d9a8732e86f79922592d7efdf5383` with marked local extensions | Zlib | [Upstream](https://github.com/icculus/mojoshader), [LICENSE.txt](reference/mojoshader/LICENSE.txt) |
| dlmalloc | 2.8.6, relicensed 2023 | MIT-0 | [Upstream](https://gee.cs.oswego.edu/pub/misc/malloc.c), notice in [malloc.c](reference/dlmalloc/malloc.c) |
| astcenc | 5.7.0 library subset | Apache-2.0 | [Upstream](https://github.com/ARM-software/astc-encoder), [LICENSE.txt](reference/astcenc/LICENSE.txt) |
| etcpak | `3d716e1550023dc5ff8b602636af8b76584e0b66` subset | BSD-3-Clause | [Upstream](https://github.com/wolfpld/etcpak), [LICENSE.txt](reference/etcpak/LICENSE.txt) |
| bcdec | 0.96, bundled with etcpak | MIT OR Unlicense; MIT used here | [Upstream](https://github.com/iOrange/bcdec), both licenses in [bcdec.h](reference/etcpak/bcdec.h) |
| zlib | 1.3.1 deflate/trees/adler32/crc32/zutil compiled into the Android engines (save compression); inflate/CRC subset for desktop tests | Zlib | [Upstream](https://github.com/madler/zlib), [LICENSE](reference/zlib/LICENSE) |
| libvorbis | 1.0.1 inverse MDCT subset | BSD-3-Clause | [Upstream](https://github.com/xiph/vorbis/tree/v1.0.1), [COPYING](reference/vorbis/COPYING) |
| XZ Embedded | `ae63ae3a36ed01724674e8f3d750dc47bf125410` decoder subset | 0BSD | [Upstream](https://github.com/tukaani-project/xz-embedded), [COPYING](reference/xz-embedded/COPYING) |

## Binary runtime of the DXVK renderer

The DXVK renderer (all three editions) is an optional launcher choice, and the
APK carries these binaries whenever `android/port.json` offers a Vulkan mode
(`tools/build_game_apk.py --no-dxvk` leaves them out): `tools/build_dxvk.py`
stages them for `lib/arm64-v8a`, checked against their hashes in
[`dependencies.json`](dependencies.json), with the symbol tables and debug
sections of `libdxvk_d3d9.so` and `libhook_impl.so` stripped (the code is
unchanged; the Turnip driver is packaged as pinned), and their license texts are
then copied into the APK's `assets/licenses`.

| Component | Version or revision | License | Source |
| --- | --- | --- | --- |
| DXVK Native, D3D9 only (`libdxvk_d3d9.so`) | 2.4.1, `0cf05780abd7250c2cd713b7749cf32180157cf5`, Android WSI and fixes of the sibling ut3 port | Zlib | [Upstream](https://github.com/doitsujin/dxvk) |
| MinGW-w64 DirectX headers, compiled into `libh5dxvk.so` | as bundled with that DXVK revision | LGPL-2.1-or-later, data structure definitions only | [DXVK `include/native/directx`](https://github.com/doitsujin/dxvk/tree/v2.4.1/include/native/directx) |
| adrenotools and hooks | `8fae8ce254dfc1344527e05301e43f37dea2df80` | BSD-2-Clause | [Upstream](https://github.com/bylaws/libadrenotools) |
| linkernsbypass, inside adrenotools | `aa3975893d83ef1bc84c321ec60c65fbf1287887` | BSD-2-Clause | [Upstream](https://github.com/bylaws/liblinkernsbypass) |
| Mesa Turnip (`libh5turnip.so`) | community build 26.0.0 R8 | MIT for Mesa's core; some components differ | [Release](https://github.com/K11MCH1/AdrenoToolsDrivers/releases/tag/v26.0.0-rc08), [Mesa licenses](https://docs.mesa3d.org/license.html) |
| LLVM libc++ (`libc++_shared.so`) | Android NDK 27.2.12479018 | Apache-2.0 WITH LLVM-exception | [LLVM](https://github.com/llvm/llvm-project/blob/main/libcxx/LICENSE.TXT) |

The Turnip binary is a community build without a complete license manifest.
Review its provenance and licensing before any public release.

The pcrecomp MIT notice also applies to portions of the project's lifter,
register model and runtime derived from it. Project adaptations are in `tools/`
and `android/runtime/`. The Win32 compatibility host was adapted from the
project's existing The Void port; no checkout of that project is required.

The vendored MojoShader files include port extensions for legacy PS1.1/1.4
instructions, implicit PS1.4 samplers, vertex fog, legacy input semantics and
the Direct3D 9 semantics of the SM1 texture-matrix (TEXM3X*) instructions.
These altered sources must not be represented as an unmodified upstream release.

Copyright notices include: pcrecomp, copyright 2026 sp00nz; MojoShader, copyright
2008-2024 Ryan C. Gordon; astcenc, copyright Arm Limited, with the years retained
in each source; etcpak, copyright 2013-2026 Bartosz Taudul; zlib, copyright
1995-2024 Jean-loup Gailly and Mark Adler. Full source notices are retained.

## Adapted x87 sliding window

The algorithm in `android/runtime/recomp_types.h` adapts the MIT-licensed
[NFSU2 recompilation patch](https://github.com/codepdbh/nfsu2-recompiled/blob/62a1d3a17fc7619b9d32df182b4b47d1a4f2e959/patches/pcrecomp/0014-recomp_types-RECOMP_X87_WINDOW-sliding-window-FPU-st.patch),
by sistemas3cecasem. The unmodified patch, author attribution and adaptation notes
are retained in [`patches/pcrecomp/`](patches/pcrecomp/README.md).

## dlmalloc — MIT-0

```text
Copyright 2023 Doug Lea

Permission is hereby granted, free of charge, to any person obtaining
a copy of this software and associated documentation files (the
"Software"), to deal in the Software without restriction, including
without limitation the rights to use, copy, modify, merge, publish,
distribute, sublicense, and/or sell copies of the Software, and to
permit persons to whom the Software is furnished to do so.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE
LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION
OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
```

## bcdec — MIT

```text
Copyright (c) 2022 Sergii Kudlai

Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in
the Software without restriction, including without limitation the rights to
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
of the Software, and to permit persons to whom the Software is furnished to
do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## AMD FidelityFX Super Resolution

`android/host/fsr1.h` adapts FidelityFX FSR 1.0 EASU and RCAS for GLSL ES,
reusing the adaptation from the sibling Stronghold Crusader port.
Upstream: https://github.com/GPUOpen-Effects/FidelityFX-FSR, version 1.20210629.
The complete AMD MIT notice is in `licenses/fidelityfx-fsr.txt` and is packaged
with the APK. The spatial RCAS kernel is also used by the FSR 3 SDK; this port
does not include its temporal reconstruction or frame generation.

## GOG offline installer reader

The APK includes a standalone ARM64 build of innoextract 1.9 by Daniel Scharrer,
revision `81fd9b95b76ee5115ce116bfdbc3bc6b887b809d`, to read offline setup
EXE/BIN files as data. The Windows installer is never executed. The original
innoextract sources are unmodified; `android/gog` provides the Android build
and bounded metadata adapter, adapted from the Stronghold Crusader port.
The reader statically links Boost 1.84.0, bzip2 1.0.8 and liblzma 5.4.7.
Their exact upstream inputs are recorded in `dependencies.json`; complete
license notices are packaged as `licenses/innoextract.txt`, `licenses/boost.txt`,
`licenses/bzip2.txt` and `licenses/liblzma.txt`.

## Separately installed development tools

Python packages are installed from `requirements.txt`, rather than vendored:

| Package | Version | Upstream license |
| --- | --- | --- |
| capstone | 5.0.7 | BSD-3-Clause |
| pefile | 2024.8.26 | MIT |
| unicorn | 2.1.4 | GPL-2.0-only core; BSD Python bindings; upstream component notices apply |
| pycryptodome | 3.23.0 | BSD-2-Clause and public-domain portions; upstream notices apply |

Unicorn is used for original-code regression checks on the build computer and
is not linked into the Android application. The SDK, NDK, JDK and UPX are
separately installed tools with their own licenses. The optional Windows PGO
runtime is LLVM 18.1.8, Apache-2.0 WITH LLVM-exception; its origin and hashes are
recorded in `dependencies.json`. It is not needed for an Android APK build.

## Original game and middleware

Heroes of Might and Magic V, Tribes of the East, their PC binaries, Granny,
FMOD, other bundled middleware and original game resources remain under their
respective rights holders' terms. They are not licensed by this project's GPL
grant. Original binaries, resource archives, extracted town music XML files,
generated disassembly catalogs, translated C and compiled game libraries are
excluded from the source repository.
