"""Package all three patched ARM64 engines into an APK and optionally install it.

    python tools/build_game_apk.py [--install] [--serial SERIAL]
The libraries come from tools/build_android.py --shared and travel as ARM64-filtered
XZ assets, unpacked once per build. The engines are the ones linked against
libhomm5_common.so (<build>/common/), which travels the same way and is named in their index
rows (tools/common_lib.py); --monolithic packages whole engines (<build>/) instead.
--shader-mods forwards that build_android.py flag (MojoShader, H5R_DEVICE_TRANSLATOR,
OpenGL ES only). It reads and writes build/android-game-shadermods/ and the matching
arm64-*-shadermods trees, including arm64-common-*-shadermods. It never reads the
translator-free engines or build/android-game/heroes-v.apk. Offline shader libraries
stay the ones build_shaderlib.py wrote.
Game data and profiles live under /sdcard/HeroesV.
The home-screen entry is the shared launcher base (../launcher, found through
PORT_LAUNCHER, the android/launcher submodule or a checkout beside this project), built into the
APK from android/port.json: its sources in org.homm5.port.launcher, the manifest's two markers
expanded, assets/launcher (port.json, build.json).
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import zipfile
from android_tools import SDK, TOOLS, JAVA_HOME, ADB, CLANG
from editions import EDITION_IDS, INSTALLED_IMAGES, edition_spec, generated_root, module_manifest, build_root, override_files

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "build/android-game"
# Target SDK 37 (the launcher base): aapt2 links and javac compiles against this platform.
ANDROID_JAR = SDK / "platforms/android-37.2/android.jar"


def launcher_base(root=None):
    """The launcher base: PORT_LAUNCHER, else the android/launcher submodule, else ../launcher."""
    root = Path(root or ROOT)
    candidates = [Path(os.environ["PORT_LAUNCHER"])] if os.environ.get("PORT_LAUNCHER") else []
    candidates += [root / "android/launcher", root.parent / "launcher"]
    return next((path for path in candidates if (path / "tools/launcher.py").is_file()), None)


def launcher_tool(base):
    """The base's tools/launcher.py as a module (prepare, validate, build_probe)."""
    if str(base / "tools") not in sys.path:
        sys.path.insert(0, str(base / "tools"))
    import launcher
    if Path(launcher.__file__).resolve().parent != (base / "tools").resolve():
        raise SystemExit(f"Another launcher module was imported ({launcher.__file__}), not {base / 'tools/launcher.py'}")
    return launcher


def rebase(prepared, old, new):
    """launcher.prepare()'s paths after its folder moved."""
    move = lambda path: str(Path(new) / Path(path).relative_to(old))
    return dict(prepared, sources=[move(p) for p in prepared["sources"]], manifest=move(prepared["manifest"]),
                assets=move(prepared["assets"]))


LICENSE_FILES = {
    "GPL-3.0.txt": "LICENSE",
    "THIRD_PARTY_NOTICES.md": "THIRD_PARTY_NOTICES.md",
    "pcrecomp.txt": "reference/pcrecomp/LICENSE",
    "mojoshader.txt": "reference/mojoshader/LICENSE.txt",
    "astcenc.txt": "reference/astcenc/LICENSE.txt",
    "etcpak.txt": "reference/etcpak/LICENSE.txt",
    "xz-embedded.txt": "reference/xz-embedded/COPYING",
    "sgsr.txt": "reference/sgsr/LICENSE",
    "fidelityfx-fsr.txt": "licenses/fidelityfx-fsr.txt",
    "innoextract.txt": "licenses/innoextract.txt",
    "boost.txt": "licenses/boost.txt",
    "bzip2.txt": "licenses/bzip2.txt",
    "liblzma.txt": "licenses/liblzma.txt",
}

CHUNK = 128 << 20
APK_BUDGET = 190_000_000
# The engines share libhomm5_common.so unless --monolithic (tools/common_lib.py).
COMMON_LIB_DEFAULT = True


def dxvk_runtime():
    """DXVK renderer as tools/build_dxvk.py staged it: the libraries, packed XZ in assets/native
    like the engines (DxvkRuntime.java installs them on the first DXVK start, so a player who
    never chooses DXVK does not carry them installed), and their licenses, both checked against
    the receipt, which must match the current bridge sources."""
    stage = ROOT / "build/dxvk"
    receipt_path = stage / "build-receipt.json"
    if not receipt_path.is_file():
        raise SystemExit("The DXVK renderer is not staged: run tools/build_dxvk.py (or use --no-dxvk)")
    receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
    stale = [relative for relative, digest in receipt["sources"].items()
             if not (ROOT / relative).is_file() or
             hashlib.sha256((ROOT / relative).read_bytes().replace(b"\r\n", b"\n")).hexdigest() != digest]
    if stale:
        raise SystemExit("The staged DXVK bridge is older than its sources (" + ", ".join(stale) + "): run tools/build_dxvk.py")
    files = []
    for folder, rows in (("runtime", receipt["runtime"]), ("licenses", receipt["licenses"])):
        found = []
        for row in rows:
            path = stage / folder / row["name"]
            if not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest() != row["sha256"]:
                raise SystemExit("The staged DXVK renderer changed after tools/build_dxvk.py: " + row["name"])
            found.append(path)
        files.append(found)
    return files[0], files[1]


# The DXVK bridge and DXVK itself (a Direct3D 9 shader bytecode compiler) belong to the shell builds:
# no APK engine has the bridge (android/host/d3d9_dxvk.c), and the normal APK carries no bytecode
# compiler. What the native Vulkan renderer takes from that stage is Mesa Turnip with adrenotools.
DXVK_ONLY = {"libdxvk_d3d9.so", "libh5dxvk.so", "dxvk.txt", "mingw-w64-directx-headers.txt"}


def vulkan_drivers():
    """The Mesa drivers of the native Vulkan renderer's modes "vulkan-turnip" and "vulkan-panvk"
    (android/port.json), packed XZ in assets/native like the engines (VulkanDrivers.java installs a set
    on the first start that chooses it): Turnip, adrenotools and its hooks from the stage of
    tools/build_dxvk.py, PanVK from the stage of tools/build_panvk_runtime.py, each checked against its
    receipt, with their licenses."""
    libraries, licenses = dxvk_runtime()
    libraries = [path for path in libraries if path.name not in DXVK_ONLY]
    licenses = [path for path in licenses if path.name not in DXVK_ONLY]
    stage = ROOT / "build/panvk-runtime"
    receipt_path = stage / "build-receipt.json"
    if not receipt_path.is_file():
        raise SystemExit("The PanVK driver is not staged: run tools/build_panvk_runtime.py (or use --no-vulkan-drivers)")
    receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
    pins = json.loads((ROOT / "dependencies-panvk.json").read_text(encoding="utf-8"))
    if receipt.get("manifest_sha256") != hashlib.sha256((ROOT / "dependencies-panvk.json").read_bytes()).hexdigest():
        raise SystemExit("The staged PanVK driver is older than dependencies-panvk.json: run tools/build_panvk_runtime.py")
    for row in receipt["outputs"]:
        path = ROOT / row["path"]
        if not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest() != row["sha256"] or \
                row["sha256"] not in {spec["sha256"] for spec in pins["files"].values()}:
            raise SystemExit("The staged PanVK driver changed after tools/build_panvk_runtime.py: " + row["path"])
        (libraries if path.suffix == ".so" else licenses).append(path)
    return libraries, licenses


def xz_tool():
    for candidate in (os.environ.get("XZ"), shutil.which("xz"), r"C:\Program Files\Git\mingw64\bin\xz.exe"):
        if candidate and Path(candidate).is_file():
            version = run(candidate, "--robot", "--version").stdout
            if int(next(line.split("=")[1] for line in version.splitlines() if line.startswith("XZ_VERSION="))) >= 50040002:
                return str(candidate)
    raise SystemExit("XZ Utils 5.4+ is required (ARM64 filter); set XZ or install Git for Windows")


def packaged_image(data):
    """Bytes the device writes and maps.

    Non-allocated sections (.symtab, .strtab, .comment) are not part of any
    PT_LOAD. Dropping them keeps every loaded byte and the GNU build-id, so a
    crash offset still symbolizes against the unstripped library the build
    kept. A payload that is not an ELF (tests, already-foreign bytes) is stored
    unchanged."""
    if data[:4] != b"\x7fELF":
        return data
    from build_dxvk import strip_keep_layout
    return strip_keep_layout(data)


def compress_library(library):
    """Independent XZ streams: ARM64 BCJ and LZMA2 lc=2, lp=2, pb=2.

    Preset 9e and a 128 MiB dictionary already cover every payload. On the
    shipped bytes that pair is smaller than lc=0 (common -7,160, ToE -41,244)
    and smaller than lc=1. The cache name includes the literal parameters so
    an older stream is not reused. The device decoder accepts any legal lc.
    """
    data = packaged_image(library.read_bytes())
    digest = hashlib.sha256(data).hexdigest()
    cache = ROOT / "build/native-xz"
    cache.mkdir(parents=True, exist_ok=True)
    packed = cache / f"{library.name}.{digest}.{CHUNK >> 20}m-lc2lp2pb2.xz"
    table = packed.with_suffix(".sizes")
    if not (packed.is_file() and table.is_file()):
        tool = xz_tool()

        def pack(at):
            return subprocess.run([tool, "--stdout", "--arm64", f"--lzma2=preset=9e,dict={CHUNK},lc=2,lp=2,pb=2",
                                   "--check=crc32", "--threads=1"], input=data[at:at + CHUNK],
                                  capture_output=True, check=True).stdout

        # Each encoder can use ~1.5 GiB; bound workers independently of CPU count.
        with ThreadPoolExecutor(max_workers=2) as pool:
            streams = list(pool.map(pack, range(0, len(data), CHUNK)))
        part = packed.with_suffix(".part")
        part.write_bytes(b"".join(streams))
        part.replace(packed)
        table.write_text(",".join(str(len(s)) for s in streams), encoding="ascii")
    sizes = [int(size) for size in table.read_text(encoding="ascii").split(",")]
    if len(sizes) != (len(data) + CHUNK - 1) // CHUNK or min(sizes) <= 0 or sum(sizes) != packed.stat().st_size:
        raise ValueError("Invalid native XZ cache: " + str(packed))
    return packed, f"{library.name} {len(data)} {digest} {CHUNK} {','.join(map(str, sizes))}\n"


def build_unpacker():
    xz = ROOT / "reference/xz-embedded"
    output = ROOT / "build/native-xz/libhomm5xz.so"
    output.parent.mkdir(parents=True, exist_ok=True)
    run(CLANG, "--target=aarch64-linux-android26", "-O2", "-std=gnu11", "-fPIC", "-shared",
        "-Wall", "-Wextra", "-Werror", "-DXZ_DEC_ARM64", "-DXZ_DEC_SINGLE",
        "-I" + str(xz / "linux/include/linux"), "-I" + str(xz / "userspace"),
        ROOT / "android/unpack/unpack.c",
        *(xz / "linux/lib/xz" / name for name in ("xz_crc32.c", "xz_dec_stream.c", "xz_dec_lzma2.c", "xz_dec_bcj.c")),
        "-Wl,--no-undefined", "-Wl,-z,max-page-size=16384", "-Wl,--build-id=sha1", "-Wl,-s",
        "-pthread", "-landroid", "-o", output)
    return output


def write_index(folder, files):
    """index.txt: "path size sha256" a line; Assets.java copies by it once per APK."""
    lines = []
    for relative in sorted(files):
        data = (folder / relative).read_bytes()
        lines.append(f"{relative} {len(data)} {hashlib.sha256(data).hexdigest()}")
    (folder / "index.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")


def share_identical_assets(assets_root, folder_names):
    """Drop a later edition's file when an earlier edition has the same bytes.

    The kept file stays at its asset path. The later index line gains a fourth
    field, that path. Assets.java writes the same relative path and the same
    bytes on device. index.txt itself is not one of the copied files.
    """
    seen = {}
    shared = 0
    saved = 0
    root = Path(assets_root)
    for folder_name in folder_names:
        folder = root / folder_name
        index_path = folder / "index.txt"
        if not index_path.is_file():
            continue
        lines = []
        for line in index_path.read_text(encoding="utf-8").splitlines():
            parts = line.split(" ")
            if len(parts) < 3 or not parts[0] or ".." in parts[0]:
                lines.append(line)
                continue
            rel, size_s, digest = parts[0], parts[1], parts[2]
            path = folder / rel
            asset = folder_name + "/" + rel.replace("\\", "/")
            if not path.is_file():
                if len(parts) >= 4:
                    lines.append(line)
                    continue
                raise ValueError("indexed asset is missing: " + asset)
            data = path.read_bytes()
            actual = hashlib.sha256(data).hexdigest()
            if actual != digest or str(len(data)) != size_s:
                raise ValueError("index does not match bytes: " + asset)
            previous = seen.get(actual)
            if previous is not None and previous != asset:
                path.unlink()
                lines.append("%s %s %s %s" % (rel, size_s, digest, previous))
                shared += 1
                saved += len(data)
            else:
                seen.setdefault(actual, asset)
                lines.append("%s %s %s" % (rel, size_s, digest))
        index_path.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
    return {"shared": shared, "saved_bytes": saved}


def shader_library_name(edition="toe"):
    """An engine's shader library, as its loader names it (android/render/h5r_shaderlib.c LIB_FILE,
    tools/build_shaderlib.py library_name): each exe has its own shader bytecode."""
    return "h5r_shaderlib.bin" if edition == "toe" else "h5r_shaderlib-" + edition + ".bin"


SHADER_LIBRARY_NAME = shader_library_name()


def shader_library(edition="toe"):
    """generated[/<edition>]/shaders/<its name> of this tree (ROOT at call time)."""
    return generated_root(edition, ROOT) / "shaders" / shader_library_name(edition)


def needs_shaders(library, edition="toe"):
    """Whether an engine carries the native renderers (android/render): their shader-library loader
    names its edition's file, so only such an engine asks for its assets/shaders folder."""
    return shader_library_name(edition).encode() in Path(library).read_bytes()


def stage_shaders(folder, editions=("toe",)):
    """assets/shaders<suffix> of each edition: the shader library of its native renderers, which
    tools/build_shaderlib.py --edition translated from its pinned H5_Game.exe; Assets.shaders copies
    the engine's own folder by its index once per APK."""
    for edition in editions:
        library = shader_library(edition)
        if not library.is_file():
            raise SystemExit(f"{library} is missing: run tools/build_shaderlib.py --edition {edition}")
        shaders = folder / ("shaders" + edition_spec(edition, ROOT)["assets_suffix"])
        shaders.mkdir()
        shutil.copy2(library, shaders / library.name)
        write_index(shaders, [library.name])


def stage_assets(folder):
    """assets/lifted: prepared DLLs and hashes of images read from the installation;
    assets/overlay: the port's files shadowing the installation for reading;
    assets/overlay-intro: the empty intro playlist, used when the intro is skipped."""
    sys.path.insert(0, str(ROOT / "tools"))
    from port_ui import build_port_ui_override
    from port_patches import validate_overlay
    from profile_defaults import bootstrap_profiles
    licenses = folder / "licenses"
    licenses.mkdir(parents=True)
    for name, relative in LICENSE_FILES.items():
        shutil.copy2(ROOT / relative, licenses / name)
    receipts = {}
    for edition in EDITION_IDS:
        spec = edition_spec(edition, ROOT)
        suffix = spec["assets_suffix"]
        lifted = folder / ("lifted" + suffix)
        lifted.mkdir(parents=True)
        modules = module_manifest(edition, ROOT)
        originals = []
        for row in modules:
            image = generated_root(edition, ROOT) / "input" / row["file"]
            if row["file"] in INSTALLED_IMAGES:
                data = image.read_bytes()
                if hashlib.sha256(data).hexdigest() != row["sha256"]:
                    raise ValueError(edition + ": installed image differs from lifted input: " + row["file"])
                originals.append(f'{row["source"]} {len(data)} {row["sha256"]}')
            else:
                shutil.copy2(image, lifted / row["file"])
        if len(originals) != len(INSTALLED_IMAGES):
            raise ValueError(edition + ": original-image manifest is incomplete")
        (lifted / "originals.txt").write_text("\n".join(originals) + "\n", encoding="utf-8", newline="\n")
        write_index(lifted, [row["file"] for row in modules if row["file"] not in INSTALLED_IMAGES] + ["originals.txt"])
        overlay = folder / ("overlay" + suffix)
        profile_suffix = spec["profile_suffix"]
        profiles = bootstrap_profiles(ROOT, edition)
        for relative, contents in profiles.items():
            target = overlay / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(contents)
        ui, _ = build_port_ui_override(ROOT, edition=edition)
        copies = override_files(edition, ui)
        for relative, contents in copies.items():
            (overlay / relative).parent.mkdir(parents=True, exist_ok=True)
            (overlay / relative).write_bytes(contents)
        write_index(overlay, [*profiles, *copies])
        receipts[edition] = validate_overlay(edition, overlay, root=ROOT)
        intro = folder / ("overlay-intro" + suffix)
        intro.mkdir()
        shutil.copy2(ROOT / "config/video/intro_a1.xml", intro / ("intro.xml" if edition == "vanilla" else "intro_a1.xml"))
    lifted_dirs = ["lifted" + edition_spec(edition, ROOT)["assets_suffix"] for edition in EDITION_IDS]
    overlay_dirs = ["overlay" + edition_spec(edition, ROOT)["assets_suffix"] for edition in EDITION_IDS]
    print("shared edition assets", share_identical_assets(folder, lifted_dirs),
          share_identical_assets(folder, overlay_dirs))
    return receipts


def profile_modes(args):
    """Mode suffixes in the same order as tools/build_android.py's upstream list.
    shadermods is last, as it is there, so arm64-thinlto-shadermods matches both tools."""
    return [(flag, name) for flag, name, on in (
        ("--global-regs", "globalregs", args.global_regs),
        ("--volatile-memory", "volatilemem", args.volatile_memory),
        ("--pgo-generate", "pgogen", args.pgo_generate),
        ("--thinlto", "thinlto", args.thinlto),
        ("--protocol-check", "check", args.protocol_check),
        ("--shader-mods", "shadermods", args.shader_mods)) if on]


def variant_output(base, shader_mods):
    """Ordinary APKs stay in build/android-game. The translator engines get their own tree."""
    base = Path(base)
    return base.parent / (base.name + "-shadermods") if shader_mods else base


def engine_library_path(edition, mode_names, common, root):
    """The ELF this mode list names. A shadermods list never points at the translator-free tree."""
    import common_lib
    spec = edition_spec(edition, root)
    out = build_root(edition, mode_names, root)
    directory = common_lib.engine_root(out) if common else out
    return directory / ("lib" + spec["library"] + ".so")


def require_engine_libraries(mode_names, common, root):
    """All three engines of this mode, or an error that names the missing path.
    The translator-free ELF is not a substitute for a shadermods build."""
    chosen = []
    for edition in EDITION_IDS:
        library = engine_library_path(edition, mode_names, common, root)
        if library.is_file():
            chosen.append(library)
            continue
        message = f"Native library does not exist: {library}; all three patched engines are required"
        if common:
            message += " (linked with build_android.py --common-lib)"
        if "shadermods" in mode_names:
            plain = [name for name in mode_names if name != "shadermods"]
            other = engine_library_path(edition, plain, common, root)
            message += (f"; --shader-mods will not use the translator-free library {other}")
        raise SystemExit(message)
    return chosen


def run(*args, **kwargs):
    result = subprocess.run([str(a) for a in args], capture_output=True, text=True, encoding="utf-8", errors="replace", **kwargs)
    if result.returncode:
        print(result.stdout[-3000:], result.stderr[-3000:])
        raise SystemExit(f"{Path(str(args[0])).name} failed ({result.returncode})")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--install", action="store_true")
    parser.add_argument("--serial", default=os.environ.get("HOMM5_SERIAL") or os.environ.get("ANDROID_SERIAL"))
    parser.add_argument("--skip-native", action="store_true")
    parser.add_argument("--global-regs", action="store_true", help="build_android.py upstream mode (see there)")
    parser.add_argument("--volatile-memory", action="store_true", help="build_android.py upstream mode (see there)")
    parser.add_argument("--pgo-allow-mismatch", action="store_true",
                        help="Allow outdated profile warnings in native builds")
    pgo = parser.add_mutually_exclusive_group()
    pgo.add_argument("--pgo-generate", action="store_true", help="package the instrumented arm64-pgogen library")
    pgo.add_argument("--pgo-use", metavar="PROFDATA", help="use this ToE profile; other engines use their own default profiles")
    pgo.add_argument("--no-pgo", action="store_true", help="build without an existing default profile")
    parser.add_argument("--thinlto", action="store_true", help="package the separate ThinLTO library")
    parser.add_argument("--thinlto-jobs", type=int, default=None, metavar="N",
                        help="pass the ThinLTO backend worker limit to build_android.py")
    parser.add_argument("--rt-check", action="store_true", help="Validate GLES render-thread ownership")
    parser.add_argument("--protocol-check", action="store_true", help="build_android.py validation build (see there)")
    parser.add_argument("--shader-mods", action="store_true",
                        help="package the OpenGL ES shader-mod engines (build_android.py --shader-mods) into "
                             "build/android-game-shadermods/; does not replace build/android-game/heroes-v.apk")
    parser.add_argument("--dxvk", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--no-dxvk", "--no-vulkan-drivers", dest="no_dxvk", action="store_true",
                        help="omit the Mesa Turnip and PanVK drivers of the Vulkan (Turnip) and Vulkan (PanVK) modes")
    parser.add_argument("--common-lib", dest="common_lib", action="store_true", default=None,
                        help="package the engines linked against libhomm5_common.so (build_android.py --common-lib)")
    parser.add_argument("--monolithic", dest="common_lib", action="store_false",
                        help="package whole engines (build_android.py --monolithic)")
    args = parser.parse_args()
    if args.thinlto_jobs is not None and (not args.thinlto or args.thinlto_jobs < 1):
        parser.error("--thinlto-jobs must be positive and requires --thinlto")
    if args.common_lib is None:
        args.common_lib = COMMON_LIB_DEFAULT and not args.pgo_generate
    if args.common_lib and args.pgo_generate:
        parser.error("the instrumented engines keep their own code (--monolithic)")
    if not os.environ.get("JAVA_HOME"):
        parser.error("set JAVA_HOME to a JDK installation")
    for tool in (TOOLS / "aapt2.exe", TOOLS / "d8.bat", TOOLS / "zipalign.exe",
                 TOOLS / "apksigner.bat", ANDROID_JAR, JAVA_HOME / "bin/javac.exe"):
        if not tool.is_file():
            parser.error(f"missing build tool: {tool}; check ANDROID_HOME and JAVA_HOME (the platform android-37.2 is needed)")
    # Players update over this key's signature: it is never generated anew.
    keystore = ROOT / "build/android/debug.keystore"
    if not keystore.is_file():
        parser.error(f"missing signing key: {keystore}; restore it (a new key would not install over players' APKs)")
    base = launcher_base()
    if base is None:
        parser.error("the launcher base is missing: set PORT_LAUNCHER, add it as android/launcher or check it out beside the project")
    port_launcher = launcher_tool(base)
    gog_enabled = bool(json.loads((ROOT / "android/port.json").read_text(encoding="utf-8")).get("app", {}).get("gogInstaller"))
    installer = None
    if gog_enabled:
        subprocess.run([sys.executable, str(ROOT / "tools/build_innoextract.py"), "--jobs", "2"], check=True)
        installer = ROOT / "build/gog-android/libinnoextract.so"
    try:
        port_launcher.validate(json.loads((ROOT / "android/port.json").read_text(encoding="utf-8")))
    except (OSError, ValueError) as failure:
        parser.error(f"android/port.json: {failure}")
    from port_patches import validate_packaged_native
    for edition in EDITION_IDS:
        for row in module_manifest(edition, ROOT):
            report = generated_root(edition, ROOT) / f"{row['name']}-x86/report.json"
            if not report.exists() or json.loads(report.read_text()).get("status") != "GENERATED":
                raise SystemExit(f"Static generation is incomplete: {edition}/{row['name']}")
    global OUT
    OUT = variant_output(OUT, args.shader_mods)
    modes = profile_modes(args)
    pgo_flags = ["--pgo-use", args.pgo_use] if args.pgo_use is not None else ["--no-pgo"] if args.no_pgo else []
    mismatch_flags = ["--pgo-allow-mismatch"] if args.pgo_allow_mismatch else []
    lto_flags = ["--thinlto-jobs", str(args.thinlto_jobs)] if args.thinlto_jobs is not None else []
    link_flags = ["--common-lib"] if args.common_lib else ["--monolithic"] if COMMON_LIB_DEFAULT else []
    if not args.skip_native:
        if args.common_lib:
            subprocess.run([sys.executable, str(ROOT / "tools/build_android.py"), "--common", "--shared", "--jobs", "12",
                            *(flag for flag, _ in modes), *(["--no-pgo"] if args.no_pgo else []), *lto_flags, *mismatch_flags], check=True)
        for edition in EDITION_IDS:
            edition_pgo_flags = pgo_flags if edition == "toe" or args.pgo_use is None else []
            subprocess.run([sys.executable, str(ROOT / "tools/build_android.py"), "--shared", "--jobs", "12", "--edition", edition,
                            *(flag for flag, _ in modes), *(["--rt-check"] if args.rt_check else []),
                            *edition_pgo_flags, *lto_flags, *link_flags, *mismatch_flags], check=True)
    libraries, receipts = [], {}
    import common_lib
    mode_names = [name for _, name in modes]
    libraries = require_engine_libraries(mode_names, args.common_lib, ROOT)
    for edition, library in zip(EDITION_IDS, libraries):
        try:
            receipts[edition] = {"native": validate_packaged_native(edition, library, root=ROOT)}
        except (ValueError, RuntimeError, OSError) as failure:
            raise SystemExit(f"{edition}: mandatory native patches are incomplete: {failure}") from failure
    common = None
    if args.common_lib:
        try:
            common = common_lib.validate_package(dict(zip(EDITION_IDS, libraries)), [name for _, name in modes], CLANG, ROOT)
        except (ValueError, RuntimeError, OSError) as failure:
            raise SystemExit(f"{common_lib.LIBRARY}: {failure}") from failure
        for edition in EDITION_IDS:
            receipts[edition]["common"] = {key: common[1][key] for key in ("library_sha256", "modules", "sources_sha256", "config_sha256")}
    # Mesa Turnip and PanVK travel whenever android/port.json offers their modes; --no-vulkan-drivers
    # leaves them out (the launcher then names the missing libraries of those modes). DXVK is in no APK.
    vulkan_modes = any(mode.get("kind") in ("turnip", "panvk") for mode in
                       (json.loads((ROOT / "android/port.json").read_text(encoding="utf-8")).get("renderers") or {}).get("modes", []))
    dxvk_libraries, dxvk_licenses = vulkan_drivers() if (args.dxvk or vulkan_modes) and not args.no_dxvk else ([], [])
    # The launcher's texture converter (android/texconv) is its own small library.
    subprocess.run([sys.executable, str(ROOT / "tools/build_texconv.py")], check=True)
    # The native renderers' shaders of each engine with android/render (all three since 2026-11-22), from its
    # own exe, translated again only when their inputs changed.
    shaders = [edition for edition, library in zip(EDITION_IDS, libraries) if needs_shaders(library, edition)]
    for edition in shaders:
        subprocess.run([sys.executable, "-X", "utf8", str(ROOT / "tools/build_shaderlib.py"), "--edition", edition],
                       check=True)
    texconv = ROOT / "build/arm64-texconv/libtexconv.so"
    unpacker = build_unpacker()
    payloads = [compress_library(library) for library in libraries]
    if common:
        # An engine row's sixth field: the libraries NativeLibrary.java installs beside it.
        payloads = [(packed, row.rstrip("\n") + " " + common_lib.LIBRARY + "\n") for packed, row in payloads]
        payloads.append(compress_library(common[0]))
    # The Mesa drivers: rows without dependencies, installed as a set by VulkanDrivers.java
    # (files/vulkan-drivers) and, for the launcher's driver check, into the cache (LauncherHooks.checkLibraries).
    payloads += [compress_library(library) for library in dxvk_libraries]
    OUT.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="apk-assets-", dir=OUT.parent) as temporary:
        staged = Path(temporary) / "assets"
        try:
            overlays = stage_assets(staged)
        except (ValueError, RuntimeError, OSError) as failure:
            raise SystemExit(f"Mandatory resource patches are incomplete: {failure}") from failure
        for edition, overlay in overlays.items():
            receipts[edition]["overlay"] = overlay
        if shaders:
            stage_shaders(staged, shaders)
        for license_file in dxvk_licenses:
            shutil.copy2(license_file, staged / "licenses" / license_file.name)
        (staged / "edition-patches.json").write_text(json.dumps(receipts, indent=2) + "\n", encoding="utf-8")
        # The launcher base: its sources in this game's package, the manifest with its markers
        # expanded, assets/launcher (port.json, build.json with versionName/versionCode/commit/time).
        prepared_at = Path(temporary) / "launcher"
        try:
            prepared = port_launcher.prepare(ROOT / "android/port.json", ROOT / "android/app/AndroidManifest.xml", prepared_at)
        except (OSError, ValueError) as failure:
            raise SystemExit(f"The launcher base could not be prepared: {failure}") from failure
        shutil.copytree(Path(prepared["assets"]) / "launcher", staged / "launcher")
        if OUT.exists():
            OUT.resolve().relative_to(ROOT.resolve())
            shutil.rmtree(OUT)
        (OUT / "classes").mkdir(parents=True)
        (OUT / "dex").mkdir()
        shutil.move(staged, OUT / "assets")
        shutil.move(prepared_at, OUT / "launcher")
        prepared = rebase(prepared, prepared_at, OUT / "launcher")
    assets = OUT / "assets"
    resources = ROOT / "android/app/res"
    compiled_resources = []
    if resources.is_dir():
        archive = OUT / "resources.zip"
        run(TOOLS / "aapt2.exe", "compile", "--dir", resources, "-o", archive)
        compiled_resources = [archive]
    run(TOOLS / "aapt2.exe", "link", "-I", ANDROID_JAR, "--manifest", prepared["manifest"],
        "-A", assets, *compiled_resources, "-o", OUT / "base.apk")
    # Probe Vulkan support in the launcher's separate process before loading the game; with the
    # project's NDK (CLANG's), not whatever ANDROID_NDK_HOME names.
    probe = port_launcher.build_probe(OUT / "probe", prepared["package"], ndk=CLANG.parents[5], api=26) if prepared["probe"] else None
    sources = sorted((ROOT / "android/app/src").rglob("*.java")) + [Path(p) for p in prepared["sources"]]
    run(JAVA_HOME / "bin/javac.exe", "--release", "8", "-encoding", "UTF-8", "-cp", ANDROID_JAR, "-d", OUT / "classes", *sources)
    classes = sorted((OUT / "classes").rglob("*.class"))
    # d8.bat runs through cmd.exe, whose command line ends at 8191 characters: with the launcher's
    # classes the list no longer fits, so it goes in an argument file (one input a line).
    inputs = OUT / "d8-inputs.txt"
    inputs.write_text("".join(f"{path}\n" for path in classes), encoding="utf-8")
    run(TOOLS / "d8.bat", "--lib", ANDROID_JAR, "--min-api", "26", "--output", OUT / "dex", "@" + str(inputs), shell=False)
    unsigned = OUT / "unsigned.apk"
    shutil.copy(OUT / "base.apk", unsigned)
    with zipfile.ZipFile(unsigned, "a", zipfile.ZIP_DEFLATED) as apk:
        apk.write(OUT / "dex/classes.dex", "classes.dex")
        for edition, library in zip(EDITION_IDS, libraries):
            try:
                if validate_packaged_native(edition, library, root=ROOT) != receipts[edition]["native"]:
                    raise ValueError("Native patch receipt changed during packaging")
            except (ValueError, RuntimeError, OSError) as failure:
                raise SystemExit(f"{edition}: native patches changed during packaging: {failure}") from failure
        if common:
            try:
                if common_lib.validate_package(dict(zip(EDITION_IDS, libraries)), [name for _, name in modes],
                                               CLANG, ROOT)[1] != common[1]:
                    raise ValueError("its receipt changed during packaging")
            except (ValueError, RuntimeError, OSError) as failure:
                raise SystemExit(f"{common_lib.LIBRARY} changed during packaging: {failure}") from failure
        for packed, row in payloads:
            apk.write(packed, "assets/native/" + row.split()[0] + ".xz", compress_type=zipfile.ZIP_STORED)
        apk.writestr("assets/native/index.txt", "".join(row for _, row in payloads))
        apk.write(unpacker, "lib/arm64-v8a/libhomm5xz.so")
        apk.write(texconv, "lib/arm64-v8a/libtexconv.so")
        if installer is not None:
            apk.write(installer, "lib/arm64-v8a/libinnoextract.so")
        if probe is not None:
            apk.write(probe, "lib/arm64-v8a/" + probe.name)
    aligned = OUT / "aligned.apk"
    # -P 16: uncompressed native code on 16 KiB boundaries (Android 15+ 16 KiB page devices).
    run(TOOLS / "zipalign.exe", "-f", "-P", "16", "4", unsigned, aligned)
    if not keystore.is_file():
        raise SystemExit(f"The signing key disappeared during packaging: {keystore}")
    apk = OUT / "heroes-v.apk"
    run(TOOLS / "apksigner.bat", "sign", "--ks", keystore, "--ks-pass", "pass:android", "--key-pass", "pass:android",
        "--out", apk, aligned)
    print(f"APK: {apk} ({apk.stat().st_size / 1e6:.1f} MB)")
    if apk.stat().st_size > APK_BUDGET:
        print(f"warning: the APK exceeds its {APK_BUDGET / 1e6:.0f} MB budget")
    if args.install:
        run(ADB, *(["-s", args.serial] if args.serial else []), "install", "-r", "-g", apk)
        print("installed")


if __name__ == "__main__":
    main()
