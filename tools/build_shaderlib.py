"""Native shader library of the renderers in android/render, one per engine:

    python -X utf8 tools/build_shaderlib.py [--edition toe|vanilla|hof]
Tribes of the East 3.1: generated/shaders/h5r_shaderlib.bin; Heroes V 1.6 and
Hammers of Fate 2.1 (their H5_Game.exe has other shader bytecode):
generated/<edition>/shaders/h5r_shaderlib-<edition>.bin.

Heroes V compiles no HLSL at run time: its Direct3D 9 shaders are bytecode
blobs inside H5_Game.exe, which the engine hands to CreateVertexShader /
CreatePixelShader. This build step finds every blob of the pinned exe (a
token walk over its data sections, the same walk the renderer uses to size
the bytecode it gets), translates each once on the PC with
tools/shaderlib/h5_shaderc.c (MojoShader plus android/render/h5r_translate.c,
the code the OpenGL ES backend also runs on the device for a variant the
library lacks), compiles the Vulkan form with glslc of the pinned NDK and
writes one file: GLSL ES text for OpenGL ES, SPIR-V words for Vulkan, the
facts the renderer needs per shader (inputs, samplers, constant packing), the
fixed-function shaders (android/render/shaders/ff.*) and the present shaders.
tools/build_game_apk.py packs each into the APK (assets/shaders/h5r_shaderlib.bin,
assets/shaders-<edition>/h5r_shaderlib-<edition>.bin); the engine reads the file
of its own name (android/render/h5r_shaderlib.c LIB_FILE).

ps_1_x shaders declare no sampler types: the bound texture decides. They get
one entry per sampler-type map: all 2D, each used register alone as a cube
map, all of them cube maps, plus the maps config/<edition>.shader-variants.json
lists (the renderer logs the exact map of a draw it could not match).

The library is game-derived build output like the lifted code: generated/ is
private and the exe is the player's input (config/<edition>.modules.json pins it).
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from editions import EDITION_IDS, generated_root, module_manifest  # noqa: E402

from android_tools import SDK, NDK  # noqa: E402

GLSLC = NDK / "shader-tools/windows-x86_64/glslc.exe"
CLANG_CL = NDK / "toolchains/llvm/prebuilt/windows-x86_64/bin/clang-cl.exe"
# The engine whose library is built (configure): Tribes of the East's by default.
EDITION = "toe"
EXE = ROOT / "generated/input/H5_Game.exe"
OUT_DIR = ROOT / "generated/shaders"
WORK = ROOT / "build/shaderlib"
LIBRARY = "h5r_shaderlib.bin"
VARIANTS = ROOT / "config/toe.shader-variants.json"
# The translator (h5_shaderc.exe) serves every engine.
TOOL_DIR = ROOT / "build/shaderlib/host"
RENDER = ROOT / "android/render"
SHADERS = RENDER / "shaders"
SPEC_H = RENDER / "h5r_spec.h"
MOJO = ROOT / "reference/mojoshader"
MOJO_SOURCES = [
    "mojoshader.c", "mojoshader_common.c", "mojoshader_assembler.c", "mojoshader_preprocessor.c",
    "mojoshader_lexer.c", "profiles/mojoshader_profile_common.c", "profiles/mojoshader_profile_glsl.c",
    "profiles/mojoshader_profile_d3d.c", "profiles/mojoshader_profile_bytecode.c",
]
# The same switches as tools/build_android.py MOJO_FLAGS: the device's fallback
# translation and this library must produce the same text.
MOJO_DEFINES = [
    "MOJOSHADER_FLIP_RENDERTARGET", "MOJOSHADER_DEPTH_CLIPPING",
    "SUPPORT_PROFILE_HLSL=0", "SUPPORT_PROFILE_ARB1=0", "SUPPORT_PROFILE_ARB1_NV=0", "SUPPORT_PROFILE_METAL=0",
    "SUPPORT_PROFILE_SPIRV=0", "SUPPORT_PROFILE_GLSPIRV=0", "SUPPORT_PROFILE_GLSL120=0", "_CRT_SECURE_NO_WARNINGS",
]
FORMAT = 4   # bump when the layout of the library file changes (h5r_shaderlib.c checks it)
MAGIC = b"H5SHLIB\0"
# Records of the library file, little-endian and packed; h5r_shaderlib.c reads the same fields.
SHADER_RECORD = "<QIIBBBBBIIIB16s16sHHIBBBHHHHHHHB8s8HI"
BUILTIN_RECORD = "<IIII"
BUILTINS = ("ff_vert", "ff_frag", "present_vert", "present_frag", "route_vert", "route_frag",
            "filter_vert", "filter_cubic", "filter_easu", "filter_rcas", "filter_copy", "depth_copy", "depth_copy_ms")


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def fnv64(data):
    h = 0xCBF29CE484222325
    for b in data:
        h = ((h ^ b) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


# ------------------------------------------------------------------ inputs
def library_name(edition="toe"):
    """The library file of an engine, as its loader names it (android/render/h5r_shaderlib.c LIB_FILE)."""
    return "h5r_shaderlib.bin" if edition == "toe" else f"h5r_shaderlib-{edition}.bin"


def configure(edition):
    """Select one engine's exe, its library and work folder: Tribes of the East's generated/shaders and
    build/shaderlib as before, the other editions' generated/<edition>/shaders and build/shaderlib-<edition>."""
    global EDITION, EXE, OUT_DIR, WORK, LIBRARY, VARIANTS
    if edition not in EDITION_IDS:
        raise SystemExit(f"unknown edition {edition!r}")
    exe = next((row for row in module_manifest(edition, ROOT) if row.get("exe")), None)
    if exe is None:
        raise SystemExit(f"{edition}: its module manifest pins no exe")
    EDITION = edition
    EXE = generated_root(edition, ROOT) / "input" / exe["file"]
    OUT_DIR = generated_root(edition, ROOT) / "shaders"
    WORK = ROOT / "build" / ("shaderlib" if edition == "toe" else "shaderlib-" + edition)
    LIBRARY = library_name(edition)
    VARIANTS = ROOT / "config" / f"{edition}.shader-variants.json"


def pinned_exe_sha():
    for entry in module_manifest(EDITION, ROOT):
        if entry.get("exe"):
            return entry["sha256"]
    raise SystemExit(f"{EDITION}: its module manifest pins no exe")


def pe_sections(data):
    """(name, virtual address, raw offset, raw size) of the initialised sections."""
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        raise SystemExit("not a PE image")
    count = struct.unpack_from("<H", data, pe + 6)[0]
    optional = struct.unpack_from("<H", data, pe + 20)[0]
    image_base = struct.unpack_from("<I", data, pe + 24 + 28)[0]
    table = pe + 24 + optional
    sections = []
    for i in range(count):
        base = table + 40 * i
        name = data[base:base + 8].rstrip(b"\0").decode("latin-1")
        vsize, va, rsize, raw = struct.unpack_from("<IIII", data, base + 8)
        sections.append((name, image_base + va, raw, min(rsize, max(vsize, 1))))
    return sections


# ------------------------------------------------------- bytecode walker
# Operand counts from MojoShader's instruction table (SM1 has no length field);
# the same walker as h5r_bytecode_size (and d3d9_shader.c), so build and run
# time hash the same bytes.
SM1_OPERANDS = [
    0, 2, 3, 3, 4, 3, 2, 2, 3, 3, 3, 3, 3, 3, 2, 2,
    2, 3, 4, 2, 3, 3, 3, 3, 3, 1, 2, 2, 0, 0, 1, 2,
    3, 3, 4, 2, 2, 4, 1, 0, 1, 2, 0, 0, 0, 2, 2, 2,
    5, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, -1, 3, 2, 2, 2,
    4, 5, 2, 2, 2, 2, 2, 1, 4, 3, 4, 2, 2, 5, 3, 3,
    1,
]


def bytecode_size(data, start=0, limit=1 << 20):
    if len(data) < start + 8:
        return 0
    (version,) = struct.unpack_from("<I", data, start)
    kind, major, minor = version >> 16, (version >> 8) & 255, version & 255
    if kind not in (0xFFFF, 0xFFFE) or not 1 <= major <= 3 or (major == 1 and minor > 4):
        return 0
    words = min((len(data) - start) // 4, limit // 4)
    offset = 1
    while offset < words:
        (token,) = struct.unpack_from("<I", data, start + 4 * offset)
        if token == 0x0000FFFF:
            return 4 * (offset + 1)
        if token & 0x80000000:
            return 0
        opcode = token & 0xFFFF
        if opcode == 0xFFFE:
            operands = (token >> 16) & 0x7FFF
        elif token == 0x0000FFFD:
            if kind != 0xFFFF or major != 1 or minor != 4:
                return 0
            operands = 0
        else:
            if opcode >= len(SM1_OPERANDS) or SM1_OPERANDS[opcode] < 0:
                return 0
            minimum = SM1_OPERANDS[opcode]
            if major == 1:
                if token & 0x1F000000:
                    return 0
                operands = 2 if (opcode in (64, 66) and kind == 0xFFFF and minor == 4) else minimum
            else:
                if opcode == 64:
                    minimum = 2
                if opcode == 66:
                    minimum = 3
                if opcode == 37 and major >= 3:
                    minimum = 2
                if token & 0x10000000:
                    if major < 3:
                        return 0
                    minimum += 1
                operands = (token >> 24) & 15
                if operands < minimum:
                    return 0
        offset += 1 + operands
    return 0


def scan_blobs(data):
    """Every bytecode blob of the exe's sections that the walker sizes; a
    candidate inside an accepted blob (the CTAB repeats the version token) is
    not one."""
    found = []
    for name, va, raw, size in pe_sections(data):
        end = raw + size
        covered = 0
        for off in range(raw - raw % 4, end - 8, 4):
            if off < covered:
                continue
            word = data[off + 2:off + 4]
            if word not in (b"\xFE\xFF", b"\xFF\xFF"):
                continue
            n = bytecode_size(data[:end], off)
            if n < 12:
                continue
            found.append({"va": va + (off - raw), "section": name, "code": data[off:off + n],
                          "pixel": data[off + 2] == 0xFF})
            covered = off + n
    return found


# ------------------------------------------------------------ host tool
def host_environment():
    vswhere = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Microsoft Visual Studio/Installer/vswhere.exe"
    installation = Path(subprocess.check_output(
        [str(vswhere), "-latest", "-products", "*", "-property", "installationPath"], text=True).strip())
    msvc = sorted((installation / "VC/Tools/MSVC").iterdir())[-1]
    sdk = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Windows Kits/10"
    version = sorted((sdk / "Lib").iterdir())[-1].name
    env = os.environ.copy()
    env["PATH"] = str(msvc / "bin/Hostx64/x64") + os.pathsep + env["PATH"]
    env["INCLUDE"] = ";".join(map(str, [msvc / "include", sdk / f"Include/{version}/ucrt",
                                        sdk / f"Include/{version}/shared", sdk / f"Include/{version}/um"]))
    env["LIB"] = ";".join(map(str, [msvc / "lib/x64", sdk / f"Lib/{version}/ucrt/x64", sdk / f"Lib/{version}/um/x64"]))
    return env, msvc / "bin/Hostx64/x64/link.exe"


# The scene filters of the Direct3D 9 layer (android/host/d3d9_filter.c) for the native renderers'
# interface over a smaller scene: the same GLSL strings, taken from its headers, with a preamble for
# OpenGL ES (uniforms) or Vulkan (a binding and push constants).
FILTER_HEADERS = (ROOT / "android/host/fsr1.h", ROOT / "android/host/d3d9_filter.h")


def c_string(text, name):
    """The value of `static const char name[] = "..." "...";` in C source text: the adjacent literals
    (comments between them skipped) up to the semicolon after the last one."""
    import ast
    at = text.index(f"static const char {name}[] =") + len(f"static const char {name}[] =")
    literal = re.compile(r'(?:\s|/\*.*?\*/|//[^\n]*)*"((?:[^"\\\n]|\\.)*)"', re.S)
    parts = []
    while True:
        m = literal.match(text, at)
        if not m:
            break
        parts.append(ast.literal_eval('"' + m.group(1) + '"'))
        at = m.end()
    if not parts or not text[at:].lstrip().startswith(";"):
        raise SystemExit(f"{name}: no C string literal ending in ';'")
    return "".join(parts)


def filter_sources():
    fsr = FILTER_HEADERS[0].read_text(encoding="utf-8")
    cubic = c_string(FILTER_HEADERS[1].read_text(encoding="utf-8"), "d3d_cubic_glsl")
    vertex = ("precision highp float;\n#ifdef VULKAN\n#define H5R_VERTEX gl_VertexIndex\n#else\n"
              "#define H5R_VERTEX gl_VertexID\n#endif\n"
              "void main(){vec2 p=vec2(float(H5R_VERTEX&1),float(H5R_VERTEX>>1));gl_Position=vec4(p*2.0-1.0,0.0,1.0);}\n")
    common = ("precision highp float;precision highp int;\n"
              "#ifdef VULKAN\nlayout(binding=0) uniform highp sampler2D image;\n"
              "layout(push_constant) uniform H5R_FILTER{vec4 v;}h5r_filter;\n"
              "#define target (h5r_filter.v.xy)\n#define sharp (h5r_filter.v.z)\n"
              "#else\nuniform highp sampler2D image;uniform vec2 target;uniform float sharp;\n#endif\n"
              "layout(location=0) out vec4 color;\n"
              "#define FSR_ALPHA 0\n#define VP_FILTER_OPAQUE 1\n"
              "#define FSR_EASU_BASE(fp) ivec2 vpBase=ivec2(fp);\n"
              "#define T(x,y) texelFetch(image,clamp(vpBase+ivec2(x,y),ivec2(0),textureSize(image,0)-1),0)\n"
              "#define FSR_RCAS_BASE ivec2 vpBase=ivec2(gl_FragCoord.xy);\n"
              "#define L(x,y) texelFetch(image,clamp(vpBase+ivec2(x,y),ivec2(0),textureSize(image,0)-1),0)\n")
    return {
        "filter.vert": ("vert", vertex),
        "filter_cubic.frag": ("frag", common + cubic + "void main(){color=vpCubicSample(image,gl_FragCoord.xy/target);}\n"),
        "filter_easu.frag": ("frag", common + c_string(fsr, "fsr1_easu_glsl") +
                             "void main(){color=FsrEasuH(gl_FragCoord.xy*vec2(textureSize(image,0))/target);color.a=1.0;}\n"),
        "filter_rcas.frag": ("frag", common + c_string(fsr, "fsr1_rcas_glsl") + "void main(){color=FsrRcasH(sharp);}\n"),
        # a multisampled attachment taking back its resolved image (Vulkan MSAA after a StretchRect)
        "filter_copy.frag": ("frag", common + "void main(){color=texelFetch(image,ivec2(gl_FragCoord.xy),0);}\n"),
        # the interface's depth where blits cannot copy the scene's (Vulkan): the nearest depth texel, or
        # sample 0 of a multisampled depth, written as the fragment's depth (scale: source texels a pixel)
        "depth_copy.frag": ("frag", depth_copy("sampler2D", "textureSize(image,0)")),
        "depth_copy_ms.frag": ("frag", depth_copy("sampler2DMS", "textureSize(image)")),
    }


def depth_copy(sampler, size):
    return ("precision highp float;precision highp int;\n"
            f"#ifdef VULKAN\nlayout(binding=0) uniform highp {sampler} image;\n"
            "layout(push_constant) uniform H5R_FILTER{vec4 v;}h5r_filter;\n#define scale (h5r_filter.v.xy)\n"
            f"#else\nuniform highp {sampler} image;uniform vec2 scale;\n#endif\n"
            f"void main(){{ivec2 p=min(ivec2(gl_FragCoord.xy*scale),{size}-1);gl_FragDepth=texelFetch(image,p,0).r;}}\n")


def tool_sources():
    return [ROOT / "tools/shaderlib/h5_shaderc.c", RENDER / "h5r_translate.c"] + [MOJO / name for name in MOJO_SOURCES]


def build_tool():
    sources = tool_sources()
    digest = hashlib.sha256()
    for path in sources + [RENDER / "h5r_translate.h"] + list(FILTER_HEADERS) + sorted(MOJO.glob("*.h")) + \
            sorted((MOJO / "profiles").glob("*.h")) + [ROOT / "android/runtime/mojoshader_version.h"]:
        digest.update(path.name.encode() + b"\0" + path.read_bytes())
    digest.update(json.dumps(MOJO_DEFINES).encode())
    out = TOOL_DIR
    exe = out / "h5_shaderc.exe"
    stamp = out / "h5_shaderc.sha256"
    if exe.is_file() and stamp.is_file() and stamp.read_text() == digest.hexdigest():
        return exe
    out.mkdir(parents=True, exist_ok=True)
    env, linker = host_environment()
    objects = []
    for source in sources:
        obj = out / (source.stem + ".obj")
        cmd = [str(CLANG_CL), "/nologo", "/O2", "/std:c11", "/clang:--target=x86_64-pc-windows-msvc", "/clang:-Wno-int-conversion", "/W0",
               "/I" + str(MOJO), "/I" + str(ROOT / "android/runtime"), "/I" + str(RENDER)] + ["/D" + d for d in MOJO_DEFINES] + \
              ["/c", str(source), "/Fo" + str(obj)]
        result = subprocess.run(cmd, env=env, capture_output=True, text=True)
        if result.returncode:
            raise SystemExit(f"host compile failed: {source.name}\n{result.stdout}{result.stderr}")
        objects.append(str(obj))
    result = subprocess.run([str(linker), "/nologo", *objects, "/OUT:" + str(exe)], env=env, capture_output=True, text=True)
    if result.returncode:
        raise SystemExit(f"host link failed\n{result.stdout}{result.stderr}")
    stamp.write_text(digest.hexdigest())
    return exe


def ui_filter_text(tool):
    """The interface's texture filters (h5r_translate.c h5r_ui_filter_glsl) for "#pragma h5r_ui_filter"."""
    out = WORK / "ui_filter.glsl"
    result = subprocess.run([str(tool), "--ui-filter", str(out)], capture_output=True, text=True)
    if result.returncode:
        raise SystemExit(f"h5_shaderc --ui-filter failed:\n{result.stdout}{result.stderr}")
    return out.read_text(encoding="utf-8")


def translate(tool, jobs, name):
    """jobs: (pixel, types, path); returns the tool's JSON records in order."""
    listing = WORK / f"{name}.txt"
    listing.write_text("".join(f"{'ps' if p else 'vs'} {t:x} {path}\n" for p, t, path in jobs), encoding="utf-8")
    out = WORK / f"{name}.json"
    result = subprocess.run([str(tool), str(listing), str(out)], capture_output=True, text=True)
    if result.returncode:
        raise SystemExit(f"h5_shaderc failed:\n{result.stdout}{result.stderr}")
    records = json.loads(out.read_text(encoding="utf-8"))
    if len(records) != len(jobs):
        raise SystemExit(f"h5_shaderc answered {len(records)} of {len(jobs)} shaders")
    return records


# ------------------------------------------------------------ constants
def spec_lists():
    """X(id, NAME) entries of h5r_spec.h, by list (in, vs, ps, ff_vs, ff_ps)."""
    text = SPEC_H.read_text(encoding="utf-8").replace("\\\n", " ")
    stage = re.search(r"#define H5R_FF_STAGE_SPEC\(X, s, b\)(.*)", text).group(1)
    lists = {}
    for key, macro in (("in", "H5R_SPEC_IN"), ("vs", "H5R_SPEC_VS"), ("ps", "H5R_SPEC_PS"),
                       ("ff_vs", "H5R_SPEC_FF_VS"), ("ff_ps", "H5R_SPEC_FF_PS")):
        body = re.search(rf"#define {macro}\(X\)(.*)", text).group(1)
        entries = [(int(n), name) for n, name in re.findall(r"X\((\d+), (\w+)\)", body)]
        for s, b in re.findall(r"H5R_FF_STAGE_SPEC\(X, (\d+), (\d+)\)", body):
            for k, name in re.findall(r"X\(b \+ (\d+), (\w+)##s\)", stage):
                entries.append((int(b) + int(k), name + s))
        lists[key] = entries
    return lists


def vulkan_source(body, lists):
    def declare(match):
        return "".join(f"layout(constant_id = {n}) const int {name} = 0;\n" for n, name in lists[match.group(1)])
    # glslang defines VULKAN (100) when it targets Vulkan.
    return "#version 450\n" + re.sub(r"#pragma h5r_spec (\w+)\n", declare, body)


def gles_source(body):
    body = re.sub(r"#pragma h5r_spec \w+\n", "", body)
    body = re.sub(r"layout\(std140, binding = (\d+)\)", r"H5R_BLOCK(\1)", body)
    body = re.sub(r"layout\(binding = (\d+)\)", r"H5R_BINDING(\1)", body)
    # Vertex attributes and fragment outputs retain their core-300 locations.
    body = re.sub(r"layout\(location = (\d+)\)(?=[^;\n]* (?:io_\w+|position|uv|segment);)",
                  r"H5R_VARYING(\1)", body)
    return c_string((RENDER / "h5r_translate.c").read_text(encoding="utf-8"), "h5r_profile_glsl") + body


def glslc(stage, source, path):
    path.write_text(source, encoding="utf-8", newline="\n")
    spv = path.with_suffix(path.suffix + ".spv")
    result = subprocess.run([str(GLSLC), f"-fshader-stage={stage}", "--target-env=vulkan1.0", "-O", "-o", str(spv), str(path)],
                            capture_output=True, text=True)
    if result.returncode:
        raise RuntimeError(f"glslc failed for {path.name}:\n{result.stdout}{result.stderr}")
    data = spv.read_bytes()
    return list(struct.unpack(f"<{len(data) // 4}I", data))


def sampler_maps(record, extra):
    """The sampler-type maps a ps_1_x shader gets: all 2D (0), each used
    register alone as a cube map, all used registers as cube maps, and the
    configured extras."""
    regs = sorted({r for r, _ in record["samplers"] if 0 <= r < 8})
    maps = []
    for r in regs:
        maps.append(1 << (2 * r))
    if len(regs) > 1:
        maps.append(sum(1 << (2 * r) for r in regs))
    for m in extra:
        if m and m not in maps:
            maps.append(m)
    return maps


# ---------------------------------------------------------------- build
def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--edition", choices=EDITION_IDS, default="toe",
                        help="the engine whose H5_Game.exe is translated (default toe)")
    parser.add_argument("--exe", type=Path, default=None, help="that edition's H5_Game.exe (pinned; default its generated input)")
    parser.add_argument("--force", action="store_true")
    args = parser.parse_args()
    configure(args.edition)
    exe = args.exe or EXE
    if not exe.is_file():
        raise SystemExit(f"{exe} is missing: lift {EDITION} first (tools/lift_homm5.py --edition {EDITION}) or pass --exe")
    exe_bytes = exe.read_bytes()
    exe_sha = sha256(exe_bytes)
    if exe_sha != pinned_exe_sha():
        raise SystemExit(f"{exe}: SHA-256 {exe_sha} is not the pinned H5_Game.exe of {EDITION}")

    port_sources = sorted(SHADERS.glob("*.vert")) + sorted(SHADERS.glob("*.frag"))
    digest = hashlib.sha256(f"format {FORMAT}\0{exe_sha}\0".encode())
    for path in port_sources + [SPEC_H, Path(__file__)] + tool_sources() + [RENDER / "h5r_translate.h"] + \
            list(FILTER_HEADERS) + ([VARIANTS] if VARIANTS.is_file() else []):
        digest.update(path.name.encode() + b"\0" + path.read_bytes())
    out = OUT_DIR / LIBRARY
    stamp = out.with_suffix(".sha256")
    if not args.force and out.is_file() and stamp.is_file() and stamp.read_text() == digest.hexdigest():
        print("shader library is up to date")
        return
    tool = build_tool()
    lists = spec_lists()
    if WORK.is_dir():
        for sub in ("blobs", "spv"):
            if (WORK / sub).is_dir():
                shutil.rmtree(WORK / sub)
    blobs_dir = WORK / "blobs"
    blobs_dir.mkdir(parents=True, exist_ok=True)

    # ---- every bytecode blob of the exe, deduplicated by stage and hash
    shaders, seen = [], set()
    for blob in scan_blobs(exe_bytes):
        key = (blob["pixel"], fnv64(blob["code"]))
        if key in seen:
            continue
        seen.add(key)
        blob["hash"] = key[1]
        blob["path"] = blobs_dir / f"{blob['va']:08X}.{'pso' if blob['pixel'] else 'vso'}"
        blob["path"].write_bytes(blob["code"])
        shaders.append(blob)
    first = translate(tool, [(s["pixel"], 0, s["path"]) for s in shaders], "pass1")
    entries, rejected, retry = [], [], []
    for s, r in zip(shaders, first, strict=True):
        if "error" in r:
            # A ps_1_x texm3x3 lookup needs a cube (or volume) map: no all-2D entry.
            if s["pixel"] and s["code"][1] == 1 and "sampler" in r["error"]:
                retry.append(s)
            else:
                rejected.append((s, r["error"]))
            continue
        entries.append((s, r))
    # ---- the sampler-type variants of ps_1_x
    extra = {}
    if VARIANTS.is_file():
        for item in json.loads(VARIANTS.read_text(encoding="utf-8")).get("ps_1_x", []):
            extra.setdefault(int(item["hash"], 16), []).append(int(item["types"], 16))
    jobs, owners = [], []
    for s in retry:
        for m in [1 << (2 * reg) for reg in range(6)] + [0x555] + extra.get(s["hash"], []):
            jobs.append((1, m, s["path"]))
            owners.append(s)
    for s, r in entries:
        if r["pixel"] and r["major"] == 1:
            for m in sampler_maps(r, extra.get(s["hash"], [])):
                jobs.append((1, m, s["path"]))
                owners.append(s)
    variants = translate(tool, jobs, "pass2") if jobs else []
    answered = set()
    for (pixel, types, _), s, r in zip(jobs, owners, variants, strict=True):
        if "error" in r:
            if s not in retry:
                rejected.append((s, f"types {types:x}: {r['error']}"))
            continue
        answered.add(s["hash"])
        entries.append((s, r))
    for s in retry:
        if s["hash"] not in answered:
            rejected.append((s, "no sampler-type map translates"))

    # ---- SPIR-V for every game shader, the fixed-function and the builtin shaders
    spv_dir = WORK / "spv"
    spv_dir.mkdir(parents=True)
    work = []
    for i, (s, r) in enumerate(entries):
        work.append(("frag" if r["pixel"] else "vert", vulkan_source(r["glsl"], lists), spv_dir / f"{i:04d}.glsl", r, "spv"))
    builtins = {}
    ui_filter = ui_filter_text(tool)
    for name in ("ff.vert", "ff.frag", "route.vert", "route.frag"):
        body = (SHADERS / name).read_text(encoding="utf-8").replace("#pragma h5r_ui_filter\n", ui_filter)
        entry = {"name": name, "gles": gles_source(body)}
        builtins[name.replace(".", "_")] = entry
        work.append((name.split(".")[1], vulkan_source(body, lists), spv_dir / name, entry, "spv"))
    for name in ("present.vert", "present.frag"):
        entry = {"name": name, "gles": None}
        builtins[name.replace(".", "_")] = entry
        work.append((name.split(".")[1], (SHADERS / name).read_text(encoding="utf-8"), spv_dir / name, entry, "spv"))
    for name, (stage, body) in filter_sources().items():
        # GLES filter_program only selects these four stages. Copy/depth-copy
        # are Vulkan attachment passes; in particular sampler2DMS must never
        # be offered as a GLSL 300 builtin. The existing absent-text sentinel
        # expresses this without changing the library ABI.
        entry = {"name": name, "gles": body if name in (
            "filter.vert", "filter_cubic.frag", "filter_easu.frag", "filter_rcas.frag") else None}
        builtins[name.rsplit(".", 1)[0].replace(".", "_") if stage == "frag" else "filter_vert"] = entry
        work.append((stage, "#version 450\n" + body, spv_dir / name, entry, "spv"))
    with ThreadPoolExecutor(max_workers=int(os.environ.get("HOMM5_JOBS") or max(1, (os.cpu_count() or 8) - 2))) as pool:
        futures = [(job, pool.submit(glslc, job[0], job[1], job[2])) for job in work]
        for job, future in futures:
            job[3][job[4]] = future.result()

    # ---- the library file: sections of packed little-endian records (h5r_shaderlib.c reads them)
    text = bytearray()
    text_at = {}
    words = []

    def add_text(value):
        if value is None:
            return 0xFFFFFFFF
        if value not in text_at:
            text_at[value] = len(text)
            text.extend(value.encode("utf-8") + b"\0")
        return text_at[value]

    def add_words(value):
        at = len(words)
        words.extend(value)
        return at, len(value)

    maps, shader_recs = [], []
    entries.sort(key=lambda e: (e[0]["hash"], e[1]["pixel"], e[1].get("types", 0)))
    for s, r in entries:
        glsl_at = add_text(r["glsl"])
        spv_at, spv_n = add_words(r["spv"])
        map_first = len(maps)
        for key in ("fmap", "imap", "bmap"):
            maps.extend(r[key])
        samplers = types = 0
        for reg, kind in r["samplers"]:
            if 0 <= reg < 16:
                samplers |= 1 << reg
                types |= kind << (2 * reg)
        attrs = r["attributes"][:16]
        texbem = r["texbem"][:8]
        shader_recs.append(struct.pack(
            SHADER_RECORD, s["hash"], len(s["code"]), r.get("types", 0), r["pixel"], r["major"], r["minor"],
            int(r["writes_fog"]), int(r["shadow_pcf"]), glsl_at, spv_at, spv_n, len(attrs),
            bytes(a[0] for a in attrs).ljust(16, b"\0"), bytes(a[1] for a in attrs).ljust(16, b"\0"),
            r["input_mask"], samplers, types, r["ps_colors"], r["ps_tex"], r["ps_fog"], r["f_total"], r["i_total"],
            r["b_total"], map_first, len(r["fmap"]), len(r["imap"]), len(r["bmap"]), len(texbem),
            bytes(t[0] for t in texbem).ljust(8, b"\0"), *([t[1] for t in texbem] + [0] * (8 - len(texbem))),
            add_text(f"exe {s['va']:08X}")))
    builtin_recs = []
    for key in BUILTINS:
        b = builtins[key]
        at, n = add_words(b["spv"])
        builtin_recs.append(struct.pack(BUILTIN_RECORD, add_text(b["name"]), add_text(b["gles"]), at, n))

    sections = [  # (records, record size) in the order of h5r_shaderlib.c
        (shader_recs, struct.calcsize(SHADER_RECORD)),
        ([struct.pack("<HHH", *m) for m in maps], 6),
        ([bytes(text)], 1),
        ([struct.pack(f"<{len(words)}I", *words)], 4),
        (builtin_recs, struct.calcsize(BUILTIN_RECORD)),
    ]
    header_size = 8 + 4 + 4 + 32 + 12 * len(sections)
    body, table = bytearray(), []
    for records, size in sections:
        while (header_size + len(body)) % 8:
            body.append(0)
        blob = b"".join(records)
        table.append((header_size + len(body), len(blob) // size, len(blob)))
        body.extend(blob)
    header = MAGIC + struct.pack("<II", FORMAT, len(sections)) + bytes.fromhex(exe_sha)
    header += b"".join(struct.pack("<III", *entry) for entry in table)
    assert len(header) == header_size
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    tmp = out.with_suffix(".tmp")
    tmp.write_bytes(header + bytes(body))
    tmp.replace(out)
    stamp.write_text(digest.hexdigest())
    shown = out.relative_to(ROOT) if out.resolve().is_relative_to(ROOT.resolve()) else out
    report = {"library": shown.as_posix(), "bytes": out.stat().st_size, "blobs": len(shaders),
              "entries": len(shader_recs), "rejected": len(rejected), "glsl_bytes": len(text), "spirv_bytes": 4 * len(words),
              "shadow_pcf": sum(1 for _, r in entries if r.get("shadow_pcf"))}
    (WORK / "report.json").write_text(json.dumps({**report, "rejected_blobs": [
        {"va": f"{s['va']:08X}", "section": s["section"], "pixel": s["pixel"], "bytes": len(s["code"]), "error": e}
        for s, e in rejected]}, indent=1), encoding="utf-8")
    print(json.dumps(report))


if __name__ == "__main__":
    main()
