"""Build the ARM64 Android stage: generated x86 C for all lifted modules plus
the Win32 HLE host, compiled with the NDK clang and linked into either a
command-line executable (adb shell bring-up) or the shared library for the APK.

Objects are reused only when the source, every header the generated code can
see, the compiler and the options are byte-identical (SHA-256 fingerprint).
"""
import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import hashlib
import json
import os
import re
from pathlib import Path
import subprocess
import sys
import time
from index_region import index_region
from protocol_transform import Protocol, apply_protocol
from x87_locals import Plan as X87Plan, apply_x87
from android_tools import NDK, TOOLCHAIN, CLANG
from editions import EDITION_IDS, edition_spec, generated_root, module_manifest, build_root, protocol_root

ROOT = Path(__file__).resolve().parents[1]
EDITION = "toe"
LEGACY_OPTIMIZATIONS = {}
GENERATED = generated_root()
MANIFEST = module_manifest()
MODULES = tuple(row["name"] for row in MANIFEST)
# Match the APK minimum; Android before 29 cannot resolve ELF TLS descriptors.
API = 26
TARGET = f"aarch64-linux-android{API}"
OUT = build_root()
COMMON = ["--target=" + TARGET, "-fno-strict-aliasing", "-fwrapv", "-fvisibility=hidden", "-fPIC",
          "-ffp-contract=off", "-fno-math-errno", "-g0", "-DRECOMP_X87_WINDOW", "-DRECOMP_X87_LEAN",
          "-ffile-prefix-map=" + str(ROOT) + "=."]
GENERATED_FLAGS = COMMON + ["-O2", "-w", "-DRECOMP_GENERATED_CODE", "-Iandroid/runtime",
                            "-DRECOMP_GUEST_STATE_SEPARATE", "-mllvm", "-basic-aa-separate-storage",
                            "-DRECOMP_GUEST_PROVENANCE"]
# Code generation of the lifted code (recomp_types.h, tools/guest_addressing.py), each with its own switch
# (--codegen-off NAME[,NAME] or HOMM5_CODEGEN_OFF): "state": the guest state in one object instead of a
# global per register; "disp": displacements added in the addressing mode; "stack": ESP as a
# 64-bit local (needs disp); "x87": one mask for both x87 roundings, the rare modes in calls that keep registers.
CODEGEN = {"state": "-DRECOMP_STATE_BLOCK", "disp": "-DRECOMP_FLAT_DISP",
           "stack": "-DRECOMP_WIDE_STACK", "x87": "-DRECOMP_X87_ONE_MASK", "mmx": "-DRECOMP_MMX_INLINE"}
CODEGEN_HOST = ("state", "x87")   # the host reads the same state and rounds by the same masks
# True once main() has selected a build: transform_source then writes displacements as macro arguments.
# Tests and generators that take a lifted body as their oracle keep the plain text.
GUEST_ADDRESSING = False
HOST_FLAGS = COMMON + ["-O2", "-std=gnu11", "-Wall", "-Wno-unused-function", "-Wno-unused-variable",
                       "-DRECOMP_TRACE", "-Iandroid/runtime", "-Iandroid/host"]
# MojoShader (zlib), pinned in dependencies.json; only the profiles the host uses.
MOJO_DIR = "reference/mojoshader"
MOJO_SOURCES = ["mojoshader.c", "mojoshader_common.c", "mojoshader_assembler.c", "mojoshader_preprocessor.c",
                "mojoshader_lexer.c", "profiles/mojoshader_profile_common.c", "profiles/mojoshader_profile_glsl.c",
                "profiles/mojoshader_profile_d3d.c", "profiles/mojoshader_profile_bytecode.c"]
MOJO_FLAGS = COMMON + ["-O2", "-w", "-DMOJOSHADER_FLIP_RENDERTARGET", "-DMOJOSHADER_DEPTH_CLIPPING",
                       "-DSUPPORT_PROFILE_HLSL=0", "-DSUPPORT_PROFILE_ARB1=0", "-DSUPPORT_PROFILE_ARB1_NV=0",
                       "-DSUPPORT_PROFILE_METAL=0", "-DSUPPORT_PROFILE_SPIRV=0", "-DSUPPORT_PROFILE_GLSPIRV=0",
                       "-DSUPPORT_PROFILE_GLSL120=0", "-I" + MOJO_DIR, "-Iandroid/runtime"]


# Lifted functions the host implements natively (android/host/*.c). Their
# generated definitions are compiled from a patched copy as <name>_lifted, so
# every call and the dispatch table bind to the native version while the host
# can still run the lifted body for differential checks.
NATIVE_OVERRIDES = ("sub_1102BC0B", "sub_110277DD", "sub_1102B103",
                    "sub_1102B635", "sub_1102B659", "sub_1102B6BB", "sub_1102B6F8",
                    "sub_1102B716", "sub_1102B7CA", "sub_1102B844", "sub_1102B8A8",
                    "sub_1102B9C5", "sub_1102BAB5", "sub_1102BABE",
                    "sub_1102BE47", "sub_1102D53A",
                    # Native Lua interpreter (one edition-specific entry, lua_vm.c).
                    "sub_004C8CB0",
                    # Touch tooltips (android/host/touch_engine.c): the CWindowScreen
                    # tooltip tracker update and the hover-timeout getter.
                    "sub_008863A0", "sub_006B92E0",
                    # UI quads render at display resolution above the scaled scene.
                    "sub_00A46BC0",
                    # The graphics benchmark must wait for the GPU, not a CPU buffer copy.
                    "sub_00C308B0",
                    # Port console variables (android/host/port_settings.c): the
                    # engine's variable registration.
                    "sub_00C11400",
                    # Converted textures (android/host/texture_native.c): the DDS
                    # format code and the software texture loader.
                    "sub_00A9CDC0", "sub_00CC5F50",
                    # The NUbi network log line flush and the LAN game checksum
                    # tables (android/host/nubi_log.c).
                    "sub_008CD870", "sub_0081F500", "sub_0081F670")
# Additional native wrappers. Legacy editions select only the proven subset below;
# text lookup and hero skill scans remain guarded by HOMM5_LEGACY_UI.
TOE_NATIVE_OVERRIDES = ("sub_00BFC2A0", "sub_00BCB7B0", "sub_00B4D0B0", "sub_00CF8C20", "sub_00CF96C0",
                        "sub_008791F0", "sub_00879240")


# Native overrides whose host code honours the lifted body's call summary (see call_protocol()).
SUMMARY_KEEPING_OVERRIDES = ("sub_00A46BC0", "sub_008791F0", "sub_00879240")


def edition_native_overrides(edition):
    if edition == "toe":
        return NATIVE_OVERRIDES + TOE_NATIVE_OVERRIDES
    # Proven legacy wrappers; text and skill scans remain ToE-only.
    return NATIVE_OVERRIDES + ("sub_00CF8C20", "sub_00CF96C0", "sub_008791F0", "sub_00879240",
                               "sub_00BFC2A0")

# --shared links an engine against libhomm5_common.so (tools/common_lib.py) into <build>/common/
# unless --monolithic asks for the whole engine in <build>/; PGO training and coverage builds stay whole.
COMMON_LIB_DEFAULT = True

FPU_MEMORY_NOOP = re.compile(rb"/\* (fnsave|fsave|frstor): FPU state is not a memory image here \*/ /\* 0x([0-9A-F]{8}): [^\r\n]*? \*/")


def guard_fpu_memory(text):
    guard_x87_window_source(text)
    # The inherited emitter silently omitted these instructions; diagnose a real caller.
    return FPU_MEMORY_NOOP.sub(lambda m: b'void_lift_trap(0x' + m[2] + b'u, "unsupported x87 ' + m[1] + b' memory image"); ' + m[0], text)


def guard_x87_window_source(text):
    # A saved window pointer, or an unsequenced pop/index, would follow the old position.
    # lift32_shadow_sign (instruction_math.h) takes the shadow slot address as a direct
    # argument and neither pushes nor pops, so that one call form cannot escape the window.
    direct = re.sub(rb"\blift32_shadow_sign\(\s*&\s*g_st_i64\s*\[\s*\d+\s*\]", b"lift32_shadow_sign(", text)
    if (re.search(rb"&\s*(?:_st|g_st|g_st_i64)\b", direct)
            or re.search(rb"\b(?:double|int64_t)\s*\*\s*\w+\s*=\s*(?:_st|g_st|g_st_i64)\b", text)):
        raise ValueError("Generated x87 window pointer escapes its logical array")
    for statement in text.split(b";"):
        if b"fp_pop()" in statement and (re.search(rb"\b(?:_st|g_st|g_st_i64)\s*\[", statement)
                                           or b"fp_push(" in statement):
            raise ValueError("Generated x87 pop shares an expression with a window operand")


# With RECOMP_LOCAL_REGS a lifted body that uses the SSE file keeps it in a
# local copy as well (recomp_types.h: RECOMP_XMM_OUT/IN ride on the register
# transfers at every call, tail, yield and exit). The generated sources stay
# shared with the Windows build; these definitions go round each such body in
# the Android copy.
FUNCTION_START = re.compile(rb"^void sub_\w+\(void\) \{\r?$", re.M)   # generated files use CRLF
FUNCTION_END = re.compile(rb"\n\}\r?\n")
XMM_LOCAL = (b"#undef _xmm\n#undef RECOMP_XMM_OUT\n#undef RECOMP_XMM_IN\n#define _xmm l_xmm\n"
             b"#define RECOMP_XMM_OUT() memcpy(g_xmm, l_xmm, sizeof l_xmm)\n"
             b"#define RECOMP_XMM_IN() memcpy(l_xmm, g_xmm, sizeof l_xmm)\n")
XMM_GLOBAL = (b"#undef _xmm\n#undef RECOMP_XMM_OUT\n#undef RECOMP_XMM_IN\n#define _xmm g_xmm\n"
              b"#define RECOMP_XMM_OUT() ((void)0)\n#define RECOMP_XMM_IN() ((void)0)\n")


def localize_sse(text):
    parts, pos = [], 0
    for match in FUNCTION_START.finditer(text):
        end = FUNCTION_END.search(text, match.end())
        if not end or match.start() < pos:
            continue
        if b"_xmm" not in text[match.end():end.end()]:
            continue
        parts += [text[pos:match.start()], XMM_LOCAL, match.group(0),
                  b"\n    xmm_t l_xmm[8]; memcpy(l_xmm, g_xmm, sizeof l_xmm);", text[match.end():end.end()], XMM_GLOBAL]
        pos = end.end()
    return b"".join(parts + [text[pos:]]) if parts else text


BACKEDGE_LOCAL = (b"#undef RECOMP_BACKEDGE_COUNTER\n#undef RECOMP_BACKEDGE_OUT\n#undef RECOMP_BACKEDGE_IN\n"
                  b"#define RECOMP_BACKEDGE_COUNTER l_backedges\n"
                  b"#define RECOMP_BACKEDGE_OUT() (g_backedges = l_backedges)\n"
                  b"#define RECOMP_BACKEDGE_IN() (l_backedges = g_backedges)\n")
BACKEDGE_GLOBAL = (b"#undef RECOMP_BACKEDGE_COUNTER\n#undef RECOMP_BACKEDGE_OUT\n#undef RECOMP_BACKEDGE_IN\n"
                   b"#define RECOMP_BACKEDGE_COUNTER g_backedges\n"
                   b"#define RECOMP_BACKEDGE_OUT() ((void)0)\n#define RECOMP_BACKEDGE_IN() ((void)0)\n")
# Broad localization added 9 MB of call-boundary transfers without a game FPS gain.
BACKEDGE_HOT_FUNCTIONS = (b"sub_008800B0", b"sub_00C362E0")

# ToE bodies regenerated (lift_homm5.py --function) after build/pgo/homm5.profdata was
# trained, so their profile hash no longer matches and -Werror=profile-instr-out-of-date
# would stop the build. They were cold in training (zero counts). A profile-use build
# compiles them without profile data; a training build instruments them, and a retrained
# profile empties this set. The first two have regenerated full jump tables; the
# last four contain corrected CALL-next sites (all counters verified zero).
PGO_RETRAIN = (b"sub_009F0DF0", b"sub_00D3E3F6", b"sub_006AFFFE", b"sub_006B0000",
               b"sub_00BD55F0", b"sub_00BD56B0")
PGO_USE = False
PGO_GENERATE = False
# Functions dedup_transform rewrote in this process, and the per-edition counters
# behind the [dedup] build line. Profile pruning drops REWRITTEN, which main()
# narrows to the functions this link actually compiles.
REWRITTEN = set()
DEDUP_NAMES = {}
DEDUP_BY_MODULE = {}
DEDUP_FILES = {}
DEDUP_EDITION_STATS = {}
_DEDUP_EXCLUDE = {}


_CONSTANT_INDEX = None


def reset_dedup_state():
    global _CONSTANT_INDEX
    REWRITTEN.clear()
    DEDUP_NAMES.clear()
    DEDUP_BY_MODULE.clear()
    DEDUP_FILES.clear()
    DEDUP_EDITION_STATS.clear()
    _DEDUP_EXCLUDE.clear()
    _CONSTANT_INDEX = None
    from dedup_transform import clear_additions
    clear_additions()


def _constant_index():
    """Edition profile records, loaded on the first hot constant-dedup group."""
    global _CONSTANT_INDEX
    if _CONSTANT_INDEX is None:
        from dedup_transform import ProfileIndex, profile_path
        _CONSTANT_INDEX = ProfileIndex(profile_path(ROOT, EDITION))
    return _CONSTANT_INDEX


def _dedup_exclude():
    """Names whose bodies must stay on the existing hook path: native overrides,
    patched generated seams, and the localized hot functions."""
    key = (EDITION, tuple(ACTIVE_NATIVE_OVERRIDES or ()))
    cached = _DEDUP_EXCLUDE.get(key)
    if cached is not None:
        return cached
    names = set(ACTIVE_NATIVE_OVERRIDES or ())
    names.add("sub_00C362E0")
    names.update(item.decode() for item in BACKEDGE_HOT_FUNCTIONS)
    names.update(item.decode() for item in GUEST_STATE_HOT_FUNCTIONS)
    names.update(item.decode() for item in PGO_RETRAIN)
    for value in (LEGACY_OPTIMIZATIONS or {}).values():
        if isinstance(value, str):
            names.add(value)
        elif isinstance(value, dict) and value.get("function"):
            names.add(value["function"])
        elif isinstance(value, (list, tuple)):
            names.update(item for item in value if isinstance(item, str))
    from port_patches import load_contract
    contract = load_contract(EDITION)
    # The spawn kernel admits these callees by their complete production body,
    # not just their entry ABI. Keep that seam explicit, as for native overrides.
    addresses = contract.get("addresses", {})
    for address in ("00B10030", "00B0FF00", "00B0FEA0", "004B7AA0",
                    "00C7E2F0", "004201A0", "00B10630", "00585490"):
        names.add("sub_" + addresses.get(address, address))
    for patch in contract.get("generated_patches", ()):
        names.add(patch["function"])
    _DEDUP_EXCLUDE[key] = names
    return names


def note_dedup(module, info, filename):
    from common_lib import CANDIDATE_MODULES
    kind = "common" if module in CANDIDATE_MODULES else "engine"
    names = info["rewritten"]
    REWRITTEN.update(names)
    DEDUP_NAMES.setdefault(EDITION, set()).update(names)
    DEDUP_BY_MODULE.setdefault(EDITION, {}).setdefault(module, set()).update(names)
    DEDUP_FILES.setdefault((EDITION, module + "-x86/" + filename), set()).update(names)
    bucket = DEDUP_EDITION_STATS.setdefault(EDITION, {})
    for key, value in info["counts"].items():
        bucket[key] = bucket.get(key, 0) + value
        bucket[kind + "_" + key] = bucket.get(kind + "_" + key, 0) + value


def print_dedup_stats(label):
    printed = False
    for edition, counts in DEDUP_EDITION_STATS.items():
        for kind in ("engine", "common"):
            if (not counts.get(kind + "_groups") and not counts.get(kind + "_candidate_groups")
                    and not counts.get(kind + "_cd_groups") and not counts.get(kind + "_cd_candidates")):
                continue
            before = counts.get(kind + "_bytes_before", 0)
            after = counts.get(kind + "_bytes_after", 0)
            print("[dedup] %s/%s %s: groups=%s functions=%s source %s -> %s (%s bytes); "
                  "candidates=%s skipped hot=%s small=%s eh=%s static=%s grew=%s exclude=%s kept_out=%s"
                  % (label, edition, kind, counts.get(kind + "_groups", 0),
                     counts.get(kind + "_functions", 0), before, after, before - after,
                     counts.get(kind + "_candidate_groups", 0), counts.get(kind + "_skipped_hot", 0),
                     counts.get(kind + "_skipped_small", 0), counts.get(kind + "_skipped_eh", 0),
                     counts.get(kind + "_skipped_static", 0), counts.get(kind + "_skipped_grew", 0),
                     counts.get(kind + "_skipped_exclude", 0), counts.get(kind + "_kept_out", 0)),
                  flush=True)
            if counts.get(kind + "_cd_groups") or counts.get(kind + "_cd_candidates"):
                cd_before = counts.get(kind + "_cd_bytes_before", 0)
                cd_after = counts.get(kind + "_cd_bytes_after", 0)
                print("[dedup] %s/%s %s constants: groups=%s functions=%s hot=%s cold=%s "
                      "source %s -> %s (%s bytes); candidates=%s skipped small=%s grew=%s "
                      "eh=%s static=%s exclude=%s shape=%s const=%s hash=%s record=%s values=%s preserved_hot=%s"
                      % (label, edition, kind, counts.get(kind + "_cd_groups", 0),
                         counts.get(kind + "_cd_functions", 0), counts.get(kind + "_cd_hot_groups", 0),
                         counts.get(kind + "_cd_cold_groups", 0), cd_before, cd_after, cd_before - cd_after,
                         counts.get(kind + "_cd_candidates", 0), counts.get(kind + "_cd_skipped_small", 0),
                         counts.get(kind + "_cd_skipped_grew", 0), counts.get(kind + "_cd_skipped_eh", 0),
                         counts.get(kind + "_cd_skipped_static", 0), counts.get(kind + "_cd_skipped_exclude", 0),
                         counts.get(kind + "_cd_skipped_shape", 0), counts.get(kind + "_cd_skipped_const", 0),
                         counts.get(kind + "_cd_skipped_hash", 0), counts.get(kind + "_cd_skipped_record", 0),
                         counts.get(kind + "_cd_skipped_values", 0), counts.get(kind + "_cd_preserved_profile_hot", 0)),
                      flush=True)
            printed = True
    if not printed:
        print("[dedup] %s: no multi-entry groups" % label, flush=True)


def select_compiled_rewritten(prepared):
    """Keep REWRITTEN to functions whose translation units this link compiles."""
    names = set()
    for original, _source, _extra in prepared:
        names.update(DEDUP_FILES.get((EDITION, original.parent.name + "/" + original.name), ()))
    REWRITTEN.clear()
    REWRITTEN.update(names)


def retarget_pgo_flags():
    """Point -fprofile-instr-use at a copy of the profile without REWRITTEN."""
    global GENERATED_FLAGS
    if not REWRITTEN or not PGO_USE:
        return
    use = next((flag for flag in GENERATED_FLAGS if flag.startswith("-fprofile-instr-use=")), None)
    if use is None or "/pgo-dedup/use-" in use.replace("\\", "/"):
        return
    from dedup_transform import pruned_profile
    destination = pruned_profile(Path(use.split("=", 1)[1]), set(REWRITTEN), ROOT)
    digest = sha_file(destination)[:16]
    updated = []
    for flag in GENERATED_FLAGS:
        if flag.startswith("-fprofile-instr-use="):
            updated.append("-fprofile-instr-use=" + destination.resolve().as_posix())
        elif flag.startswith("-DVOID_PGO_PROFILE_"):
            updated.append("-DVOID_PGO_PROFILE_" + digest)
        else:
            updated.append(flag)
    GENERATED_FLAGS = updated


def skip_stale_profile(text):
    for name in PGO_RETRAIN:
        text = text.replace(b"\nvoid %s(void) {" % name,
                            b"\n__attribute__((no_profile_instrument_function))\nvoid %s(void) {" % name, 1)
    return text


def localize_backedges(text, functions=None):
    # Guest stores alias globals; retain the exact counter in a local between transfers.
    parts, pos = [], 0
    for match in FUNCTION_START.finditer(text):
        if functions is not None and match[0].split(b"(", 1)[0][5:] not in functions:
            continue
        end = FUNCTION_END.search(text, match.end())
        if not end or match.start() < pos:
            continue
        body = text[match.end():end.end()]
        if b"RECOMP_BACKEDGE();" not in body or b"uint32_t l_backedges = g_backedges;" in body:
            continue
        parts += [text[pos:match.start()], BACKEDGE_LOCAL, match.group(0),
                  b"\n    uint32_t l_backedges = g_backedges;", body, BACKEDGE_GLOBAL]
        pos = end.end()
    return b"".join(parts + [text[pos:]]) if parts else text


# APGO far owners >=0.25% sampled periods plus three confirmed inlined MMX callees.
# Whole-corpus assumptions caused excessive compiler cost; keep the measured scope.
GUEST_STATE_HOT_FUNCTIONS = (
    b"sub_004C4EA0", b"sub_004C59A0", b"sub_004C5A00", b"sub_004FA1A0",
    b"sub_0050BEB0", b"sub_00578A90", b"sub_00878FD0", b"sub_008791F0",
    b"sub_00879240", b"sub_0087E480", b"sub_008800B0", b"sub_00880BE0",
    b"sub_00896430", b"sub_00896EB0", b"sub_00899720", b"sub_008F1DA0",
    b"sub_009AE2F0", b"sub_009B8F60", b"sub_009B9050", b"sub_009BA480",
    b"sub_009BA850", b"sub_009DC210", b"sub_00A3B450", b"sub_00A3B5E0",
    b"sub_00A8D200", b"sub_00A8D440", b"sub_00A904D0", b"sub_00B10030",
    b"sub_00B1C300", b"sub_00B79D80", b"sub_00BF4E80", b"sub_00C059B0",
    b"sub_00C311F0", b"sub_00C31400", b"sub_00C341A0", b"sub_00C362E0",
    b"sub_00C48A30", b"sub_00C67B90", b"sub_00C68210", b"sub_00C682D0",
    b"sub_00C683E0", b"sub_00C687C0", b"sub_00C68F50", b"sub_00C6B0B0",
    b"sub_00CAB230", b"sub_00CEA350", b"sub_00CF7370", b"sub_00CF8B40",
    b"sub_00CF92C0", b"sub_00CF9BE0", b"sub_1103A0D5", b"sub_1301A28F",
    b"sub_50010900", b"sub_50011890", b"sub_50016F40", b"sub_50028950",
    b"sub_50028B90", b"sub_5003CE40", b"sub_5003ECC0",
)
GUEST_STATE_SEPARATE = (b"#undef RECOMP_MEM_ADDR\n"
                        b"#define RECOMP_MEM_ADDR(va) RECOMP_SEPARATE_MEM_ADDR(va)\n")
GUEST_STATE_DEFAULT = b"#undef RECOMP_MEM_ADDR\n#define RECOMP_MEM_ADDR(va) RECOMP_GUEST_PTR(va)\n"


def separate_guest_state(text, functions=GUEST_STATE_HOT_FUNCTIONS):
    parts, pos = [], 0
    for match in FUNCTION_START.finditer(text):
        if match[0].split(b"(", 1)[0][5:] not in functions:
            continue
        if text[max(0, match.start() - len(GUEST_STATE_SEPARATE)):match.start()] == GUEST_STATE_SEPARATE:
            continue
        end = FUNCTION_END.search(text, match.end())
        if not end or match.start() < pos:
            raise ValueError("Missing hot function boundary for guest-state separation")
        parts += [text[pos:match.start()], GUEST_STATE_SEPARATE,
                  text[match.start():end.end()], GUEST_STATE_DEFAULT]
        pos = end.end()
    return b"".join(parts + [text[pos:]]) if parts else text


# Four scalar union assignments were still lowered to four scalar instructions
# and spills in the sampled skinning loop; retain the original packed operation.
PACKED_SSE_REGISTER = re.compile(
    rb"^(    \{ [^\r\n]* \}) (/\* 0x[0-9A-F]{8}: (addps|subps|mulps) xmm([0-7]), xmm([0-7]) \*/)(\r?)$", re.M)


# `rep movsd` / `rep movsb` lift to one guest element per loop iteration.
# With DF=0 and no replicating overlap the copy is memmove (recomp_movs_fast);
# the original loop stays as the fallback, so the result is identical.
REP_MOVS = ((b"while (ecx) { MEM32(edi) = MEM32(esi); esi += _df * 4; edi += _df * 4; --ecx; }", 4),
            (b"while (ecx) { MEM8(edi) = MEM8(esi); esi += _df * 1; edi += _df * 1; --ecx; }", 1))


def fast_rep_movs(text):
    for loop, unit in REP_MOVS:
        if loop in text:
            text = text.replace(loop, b"{ if (_df > 0 && recomp_movs_fast(edi, esi, ecx, %du)) "
                                      b"{ esi += ecx * %du; edi += ecx * %du; ecx = 0; } else %s }" % (unit, unit, unit, loop))
    return text


def packed_sse(text):
    def replace(match):
        body, comment, opcode, dst, src, cr = match.groups()
        op = {b"addps": b"+", b"subps": b"-", b"mulps": b"*"}[opcode]
        reads = b" ".join(b"float _s%d = _xmm[%s].f32[%d];" % (i, src, i) for i in range(4))
        lanes = b" ".join(b"_d.f32[%d] = (float)(_d.f32[%d] %s _s%d);" % (i, i, op, i) for i in range(4))
        expected = b"    { " + reads + b" xmm_t _d = _xmm[" + dst + b"]; " + lanes + b" _xmm[" + dst + b"] = _d; }"
        if body != expected:
            return match[0]
        # C may commute operands and change NaN payloads; preserve the original
        # SSE priority, including its negative canonical NaN for invalid inputs.
        return (b"    { typedef float h5_ps4 __attribute__((vector_size(16))); h5_ps4 _s, _d; "
                b"memcpy(&_s, &_xmm[" + src + b"], sizeof _s); memcpy(&_d, &_xmm[" + dst + b"], sizeof _d);\n"
                b"#if defined(__i386__) || defined(__x86_64__)\n"
                b"    __asm__(\"" + opcode + b" %1, %0\" : \"+x\" (_d) : \"x\" (_s));\n"
                b"#else\n"
                b"    typedef uint32_t h5_pu4 __attribute__((vector_size(16))); h5_pu4 _su, _du, _ru; "
                b"memcpy(&_su, &_s, sizeof _su); memcpy(&_du, &_d, sizeof _du); "
                b"_d = _d " + op + b" _s; memcpy(&_ru, &_d, sizeof _ru); "
                b"h5_pu4 _rn = (_ru & 0x7FFFFFFFu) > 0x7F800000u; if (__builtin_reduce_or(_rn)) { "
                b"h5_pu4 _dn = (_du & 0x7FFFFFFFu) > 0x7F800000u, _sn = (_su & 0x7FFFFFFFu) > 0x7F800000u; "
                b"h5_pu4 _nan = (_dn & (_du | 0x00400000u)) | (~_dn & _sn & (_su | 0x00400000u)) | "
                b"(~(_dn | _sn) & 0xFFC00000u); _ru = (_rn & _nan) | (~_rn & _ru); memcpy(&_d, &_ru, sizeof _d); }\n"
                b"#endif\n"
                b"    memcpy(&_xmm[" + dst + b"], &_d, sizeof _d); } " + comment + cr)
    return PACKED_SSE_REGISTER.sub(replace, text)


# `jmp [reg*4 + table]` reaches its target through the body's `_ljump`
# switch over guest addresses; with a few hundred sparse cases clang emits a
# binary search (the script VM's opcode dispatch spent most of its time
# there). Each such jump gets a table of label addresses built from the jump
# table in the image the code was lifted from; an index past it, or an entry
# that is not a label of the body, still goes through the switch.
JUMP_TABLE = re.compile(rb"\{ _itail_tgt = \(uint32_t\)\(MEM32\((e[a-d]x|e[sd]i|ebp|esp) \* 4 \+ 0x([0-9A-F]{8})\)\); "
                        rb"goto _ljump; \}")
LABEL = re.compile(rb"^L_([0-9A-F]{8}):", re.M)
MODULE_IMAGES = {row["name"]: GENERATED / "input" / row["file"] for row in MANIFEST}
ACTIVE_NATIVE_OVERRIDES = None


class Image:
    """A PE image's bytes by virtual address (the lifted, possibly rebased, copy)."""
    def __init__(self, path):
        data = Path(path).read_bytes()
        pe = int.from_bytes(data[0x3C:0x40], "little")
        count = int.from_bytes(data[pe + 6:pe + 8], "little")
        optional = pe + 24
        self.base = int.from_bytes(data[optional + 28:optional + 32], "little")
        table = optional + int.from_bytes(data[pe + 20:pe + 22], "little")
        self.sections = []
        for i in range(count):
            at = table + 40 * i
            vsize, va, raw_size, raw = (int.from_bytes(data[at + o:at + o + 4], "little") for o in (8, 12, 16, 20))
            self.sections.append((self.base + va, max(vsize, raw_size), raw, raw_size))
        self.data = data
        self.sha256 = hashlib.sha256(data).hexdigest()

    def u32(self, va):
        for start, size, raw, raw_size in self.sections:
            if start <= va and va + 4 <= start + size:
                offset = va - start
                return int.from_bytes(self.data[raw + offset:raw + offset + 4], "little") if offset + 4 <= raw_size else 0
        return None


_images = {}


def module_image(module):
    """The image a generated module was lifted from, checked against its report."""
    if module not in _images:
        image = Image(MODULE_IMAGES[module])
        report = json.loads((GENERATED / f"{module}-x86/report.json").read_text())
        expected = report.get("rebased_sha256") or report.get("binary_sha256")
        if expected and expected != image.sha256:
            raise SystemExit(f"{module}: image {MODULE_IMAGES[module]} does not match report.json")
        _images[module] = image
    return _images[module]


def direct_jump_tables(text, image):
    parts, pos = [], 0
    for match in FUNCTION_START.finditer(text):
        end = FUNCTION_END.search(text, match.end())
        if not end or match.start() < pos:
            continue
        body = text[match.end():end.end()]
        if b"  _ljump:" not in body or not JUMP_TABLE.search(body):
            continue
        labels = {int(label, 16) for label in LABEL.findall(body)}
        if len(labels) > 2000:
            # Bodies labelled at nearly every instruction (the CRT's memcpy
            # family: 112 tables, ~5,000 labels) took clang over ten minutes
            # with label tables; they keep the switch.
            continue
        low, high = min(labels), max(labels)

        def table_jump(jump):
            register, table = jump.group(1), int(jump.group(2), 16)
            targets = []
            while len(targets) < 1024:
                target = image.u32(table + 4 * len(targets))
                if target is None or not low <= target <= high:
                    break
                targets.append(target)
            if not targets:
                return jump.group(0)
            entries = b", ".join(b"&&L_%08X" % t if t in labels else b"&&_ljump" for t in targets)
            return (b"{ static void *const _jt[%d] = { %s }; uint32_t _jx = %s; "
                    b"_itail_tgt = (uint32_t)(MEM32(%s * 4 + 0x%08X)); if (_jx < %du) goto *_jt[_jx]; goto _ljump; }"
                    % (len(targets), entries, register, register, table, len(targets)))

        parts += [text[pos:match.end()], JUMP_TABLE.sub(table_jump, body)]
        pos = end.end()
    return b"".join(parts + [text[pos:]]) if parts else text


_protocol = None


def call_protocol():
    """The whole-program call-boundary summary (tools/call_protocol.py)."""
    global _protocol
    if _protocol is None:
        # The UI wrapper changes only host state; its lifted body keeps the exact guest register effects.
        # The allocator fast paths (alloc_native.c) read only eax/ecx/edx and the stack, write only
        # eax/ecx/edx/esp and the flags the original leaves, never read input flags, and fall back
        # to the lifted bodies, so their callers keep the lifted summary (check mode compares all GPRs).
        from port_patches import native_overrides
        full = (tuple(name for name in edition_native_overrides(EDITION) if name not in SUMMARY_KEEPING_OVERRIDES)
                if EDITION == "toe" else native_overrides(EDITION, NATIVE_OVERRIDES))
        _protocol = Protocol(protocol_root(EDITION) / "summary.json", full=full, edition=EDITION)
        # Legacy differential wrappers are readers outside the generated-code summary.
        # Publish their references' exit flags for the host checker. Keep the existing
        # caller register masks and input-flag summaries; no flag comparison is removed.
        # These bodies contain their fast exits locally, including allocator thunk tails.
        if EDITION != "toe":
            _protocol.flags_out.update(native_overrides(EDITION, (
                "sub_00CF8C20", "sub_00CF96C0", "sub_008791F0", "sub_00879240")))
    return _protocol


_x87_plan = None
_x87_crt_plan = None


def x87_plan(lean=False):
    """Static x87 stack depths (tools/x87_locals.py)."""
    global _x87_plan, _x87_crt_plan
    if not lean:
        if _x87_crt_plan is None:
            _x87_crt_plan = X87Plan(protocol_root(EDITION) / "x87.json", edition=EDITION)
        return _x87_crt_plan
    if _x87_plan is None:
        _x87_plan = X87Plan(protocol_root(EDITION) / "x87.json", edition=EDITION, lean=True)
    return _x87_plan


def configure_edition(edition):
    """Select one engine's inputs; no address summaries cross this boundary."""
    global EDITION, GENERATED, MANIFEST, MODULES, MODULE_IMAGES, OUT
    global ACTIVE_NATIVE_OVERRIDES, _protocol, _x87_plan, _x87_crt_plan
    global LEGACY_OPTIMIZATIONS
    EDITION = edition
    GENERATED = generated_root(edition, root=ROOT)
    MANIFEST = module_manifest(edition, root=ROOT)
    MODULES = tuple(row["name"] for row in MANIFEST)
    MODULE_IMAGES = {row["name"]: GENERATED / "input" / row["file"] for row in MANIFEST}
    OUT = build_root(edition, root=ROOT)
    ACTIVE_NATIVE_OVERRIDES = None
    if edition == "toe":
        LEGACY_OPTIMIZATIONS = {}
    else:
        from port_patches import load_contract
        LEGACY_OPTIMIZATIONS = load_contract(edition)["optimizations"]
    _images.clear()
    _protocol = _x87_plan = _x87_crt_plan = None


# Without per-entry g_cur_func stores, the host's frame pump (BeginScene from
# H5's frame function 00A3FB70) is told its caller at this one call site.
FRAME_BEGIN_SCENE = re.compile(rb"^(    )(RECOMP_ICALL(?:_P)?\(MEM32\(edx \+ 0xA4\)[^\r\n]*?;)( /\* 0x00A3FCE3: call dword ptr \[edx \+ 0xa4\] \*/)", re.M)


def mark_frame_begin_scene(text):
    if b"void sub_00A3FB70(void) {" not in text:
        return text
    text, count = FRAME_BEGIN_SCENE.subn(rb"\1g_cur_func = 0x00A3FB70u; \2 g_cur_func = 0;\3", text)
    if count != 1:
        raise ValueError("H5 frame BeginScene call site not found exactly once")
    return text


# x87 arithmetic the precision and rounding fields round (Intel SDM 8.1.5):
# each generated statement assigns its destination slot first; fp_pc
# (recomp_types.h) rounds it after, as the x87 does under single precision.
# A store to a float rounds by the rounding field (fp_f32), and a control word
# load recomputes both roundings (fp_set_cw).
X87_ROUNDED = re.compile(rb"^(?P<code>[^\r\n]*?)(?P<comment>/\* 0x[0-9A-F]{8}: "
                         rb"f(?:i?(?:add|sub|subr|mul|div|divr)p?|sqrt)\b[^\r\n]*?\*/)", re.M)
X87_DESTINATION = re.compile(rb"((?:_h5_fp\.st|_st)\[\d\])\s*[-+*/]?=(?!=)")
X87_FLOAT_STORE = re.compile(rb"^(?P<code>[^\r\n]*?)(?P<comment>/\* 0x[0-9A-F]{8}: fstp? dword ptr [^\r\n]*?\*/)", re.M)
X87_FLOAT_CAST = re.compile(rb"float _v = \(float\)([^;]+);")
X87_CONTROL_LOAD = re.compile(rb"^(?P<code>[^\r\n]*?)(?P<comment>/\* 0x[0-9A-F]{8}: fldcw [^\r\n]*?\*/)", re.M)
X87_CONTROL_SET = re.compile(rb"_fpu_cw = ([^;]+);")


# faddp/fsubp/fsubrp/fmulp/fdivp/fdivrp st(0) store the already-rounded result
# and then pop it. The bytes after the pop are the survivor, not the result.
SELF_POP_ROUNDED = (
    b"_st[0] = _r; (void)fp_pop();",
    b"_h5_fp.st[0] = _r; (void)h5_fpu_cache_pop(&_h5_fp);",
)


def round_x87_precision(text):
    def rounded(match):
        code = match["code"]
        if any(exact in code for exact in SELF_POP_ROUNDED):
            return match[0]
        target = X87_DESTINATION.search(code)
        if not target:
            raise ValueError("x87 arithmetic without a destination slot: " + match[0].decode(errors="replace"))
        slot = target[1]
        return code.rstrip() + b" %s = fp_pc(%s); " % (slot, slot) + match["comment"]

    def stored(match):
        code, count = X87_FLOAT_CAST.subn(rb"float _v = fp_f32(\1);", match["code"])
        if count != 1:
            raise ValueError("x87 float store of an unknown form: " + match[0].decode(errors="replace"))
        return code + match["comment"]

    def controlled(match):
        code, count = X87_CONTROL_SET.subn(rb"fp_set_cw(\1);", match["code"])
        if count != 1:
            raise ValueError("x87 fldcw of an unknown form: " + match[0].decode(errors="replace"))
        return code + match["comment"]
    text = X87_FLOAT_STORE.sub(stored, X87_ROUNDED.sub(rounded, text))
    return X87_CONTROL_LOAD.sub(controlled, text)


def cutscene_projection(text):
    # Only the legacy animated cutscene camera lacks the engine's Hor+ conversion.
    original = b"    edx = MEM32(esi + 0x14); /* 0x007D210A: mov edx, dword ptr [esi + 0x14] */"
    if original not in text:
        return text
    if text.count(original) != 1:
        raise ValueError("Legacy cutscene FOV load is not unique")
    declaration = b"uint32_t void_cutscene_fov(uint32_t camera, uint32_t viewport, uint32_t fov, uint32_t stack);\n"
    replacement = b"    edx = void_cutscene_fov(esi, MEM32(esp + 0x4C), MEM32(esi + 0x14), esp); /* 0x007D210A: legacy cutscene Hor+ */"
    return text.replace(b"void sub_007D20E0(void) {", declaration + b"void sub_007D20E0(void) {", 1).replace(original, replacement)


# MMH5.5's New Creature Framework hex patch for the 3.1 exe (NewCreatureFramework.yml, group Original):
# the creature limit at 0x00ACB381 and 0x00AE2620, and the jump at 0x0040EC76 into a cave that skips the
# copy-assign for a creature's missing map visual. The host values (android/host/ncf.c) keep each body's
# control flow, so the PGO profile still matches; they stay the original ones unless the launcher enables it.
NEW_CREATURE_FRAMEWORK = (
    (b"void sub_0040EC70(void) {", b"    edi = MEM32(esp + 0xC); /* 0x0040EC72: mov edi, dword ptr [esp + 0xc] */",
     b"    edi = void_ncf_source(MEM32(esp + 0xC), ecx); /* 0x0040EC72: mov edi, dword ptr [esp + 0xc]; NCF map visual guard */"),
    (b"void sub_00ACB380(void) {", b"    eax = 0xB4u; /* 0x00ACB380: mov eax, 0xb4 */",
     b"    eax = void_ncf_creatures(); /* 0x00ACB380: mov eax, 0xb4; NCF creature limit */"),
    (b"void sub_00AE25C0(void) {", b"    PUSH32(esp, 0xB4u); /* 0x00AE261F: push 0xb4 */",
     b"    PUSH32(esp, void_ncf_creatures()); /* 0x00AE261F: push 0xb4; NCF creature limit */"),
)


def new_creature_framework(text):
    declaration = b"uint32_t void_ncf_creatures(void);\nuint32_t void_ncf_source(uint32_t source, uint32_t self);\n"
    for function, original, replacement in NEW_CREATURE_FRAMEWORK:
        if function not in text:
            continue
        if text.count(original) != 1:
            raise ValueError("New Creature Framework anchor changed: " + function.decode())
        text = text.replace(function, declaration + function, 1).replace(original, replacement)
    return text


def allocator_check_references(text, edition, *, module):
    """Checker-only ToE roots: leave every trained/release body byte-identical."""
    if edition != "toe" or module != "game":
        return text
    import re
    copies = []
    for address in (b"008791F0", b"00879240"):
        name = b"sub_" + address + b"_lifted"
        marker = b"void " + name + b"(void) {"
        if marker not in text:
            continue
        if text.count(marker) != 1:
            raise ValueError("allocator reference must have exactly one body")
        start = text.index(marker)
        close = re.search(rb"\r?\n\}(?:\r?\n|$)", text[start:])
        if close is None:
            raise ValueError("allocator reference closing brace missing")
        end = start + close.end()
        body = text[start:end]
        if b"RECOMP_TAIL" in body or b"RECOMP_ITAIL" in body:
            raise ValueError("allocator checker requires fused, returning reference")
        if b"RECOMP_EXIT_P(" not in body:
            raise ValueError("allocator checker requires protocol exits")
        # These fused fast paths compute their exit flags locally. The host
        # checker consumes them even though guest whole-program analysis does
        # not. Only the clone publishes them; release masks remain unchanged.
        body = body.replace(marker, b"__attribute__((no_profile_instrument_function,noinline)) void sub_" + address + b"_checkref(void) {", 1)
        body = body.replace(b"RECOMP_EXIT_P(", b"RECOMP_FLAGS_OUT(); RECOMP_EXIT_P(")
        copies.append(body)
    return text + b"\n" + b"\n".join(copies) if copies else text


def resource_poll_seam(text, edition, *, module):
    """Give only the resource busy-loop Sleep its real guest return PC.

    ICALL normally pushes a dummy PC. Keep its protocol masks and trained
    caller; a host bridge exposes/restores the certified PC around dispatch.
    """
    if module != "game":
        return text
    sites = {"toe": (b"00B73E3F", b"00C68FB0"),
             "vanilla": (b"0093553F", b"008C6050"),
             "hof": (b"00480DCF", b"00A46930")}[edition]
    for site, target, bridge in ((sites[0], rb"MEM32\(0x[0-9A-Fa-f]+\)", b"void_resource_poll_sleep"),
                                 (sites[1], rb"ebx", b"void_resource_geometry_poll_sleep")):
        pattern = re.compile(rb"RECOMP_ICALL(_P)?\(" + target + rb"([^;]*); /\* 0x" + site + rb": call[^\n]*")
        def replace(match):
            return b"RECOMP_CALL" + (match[1] or b"") + b"(" + bridge + match[2] + b"; /* 0x" + site + b": resource poll Sleep */"
        text, count = pattern.subn(replace, text)
        if count:
            text = b"extern void " + bridge + b"(void);\n" + text
    return text


def db_path_scan_seam(text, edition, *, module):
    if edition != "toe" or module != "game" or b"void sub_00B9EA00(void) {" not in text:
        return text
    old = b"eax = ecx + eax + (-0x1); /* 0x00B9EA42: lea eax, [ecx + eax - 1] */"
    new = b"eax = void_db_path_last(ecx, ecx + eax - 1u); /* 0x00B9EA42: bounded backwards scan */"
    if text.count(old) != 1:
        raise ValueError("DB path scan seam must occur exactly once")
    return b"#include <stdint.h>\nextern uint32_t void_db_path_last(uint32_t, uint32_t);\n" + text.replace(old, new, 1)


DB_NATIVE_ROUTES = {
    b"sub_00C44020": b"void_db_records_init",
    b"sub_00401B20": b"void_db_string_range",
    b"sub_00401C60": b"void_db_string_copy",
    b"sub_004C77C0": b"void_db_fold_find",
    b"sub_009EABB0": b"void_db_fold_compare",
    b"sub_009EAE90": b"void_db_fold_hash",
    b"sub_00BF67A0": b"void_db_resource_equal",
    b"sub_00CF0E30": b"void_db_resource_find",
}


def db_native_coverage_entries(edition):
    return [dict(module="game", address=name.decode()[4:], symbol=router.decode(),
                 source="db_native.c", manual_algorithmic_port=True, global_route=True)
            for name, router in DB_NATIVE_ROUTES.items()] if edition == "toe" else []


def db_native_routes(text, edition, *, module, dispatch=False):
    """Late ToE call/dispatch routing; keep trained definitions and prototypes.

    These string leaves are PGO-inlined in their original units. Renaming a
    canonical definition into NATIVE_OVERRIDES invalidates those profiles.
    Host calls to the original names remain direct fallbacks, as native_routes.
    Legacy entry/body admission is intentionally separate.
    """
    if edition != "toe" or module == "host":
        return text
    from native_routes import CALL_TARGET, DISPATCH_ENTRY
    used = set()
    if dispatch:
        observed = {name: 0 for name in DB_NATIVE_ROUTES}
        def entry(match):
            name = b"sub_" + match[1].upper()
            if name not in DB_NATIVE_ROUTES:
                return match[0]
            router = DB_NATIVE_ROUTES[name]
            if match[2] not in (name, router):
                raise ValueError("DB dispatch symbol differs from guest VA")
            observed[name] += 1
            used.add(router)
            a, z = match.start(2) - match.start(), match.end(2) - match.start()
            return match[0][:a] + router + match[0][z:]
        text = DISPATCH_ENTRY.sub(entry, text)
        if any(count != 1 for count in observed.values()):
            raise ValueError("DB native routes require one dispatch row per entry")
    else:
        def call(match):
            if match[1] not in DB_NATIVE_ROUTES:
                return match[0]
            router = DB_NATIVE_ROUTES[match[1]]
            used.add(router)
            return match[0][:match.start(1) - match.start()] + router
        text = CALL_TARGET.sub(call, text)
    for router in sorted(used):
        declaration = b"extern void " + router + b"(void);"
        if declaration not in text:
            text = declaration + b"\n" + text
    if not dispatch and b"void sub_00494150(void) {" in text:
        old = b"esi = MEM32(esi); /* 0x004942EF: mov esi, dword ptr [esi] */"
        new = b"esi = void_db_input_next(esi, MEM32(eax + 0x24)); /* 0x004942EF: batched disabled bindings */"
        if text.count(old) != 1:
            raise ValueError("DB input-list seam must occur exactly once")
        text = b"#include <stdint.h>\nextern uint32_t void_db_input_next(uint32_t, uint32_t);\n" + text.replace(old, new, 1)
        old = b"_flag_a = (uint32_t)(MEM8(esi + 0xD)) << 24;"
        new = b"_flag_a = (uint32_t)(void_db_input_disabled(esi, esp, &ecx, &edx, &ebp, &edi)) << 24;"
        start = text.index(b"L_004941C0:")
        end = text.index(b"L_004941C9:", start)
        block = text[start:end]
        if block.count(old) != 1:
            raise ValueError("DB active-input seam must occur exactly once")
        text = (b"#include <stdint.h>\nextern uint32_t void_db_input_disabled(uint32_t, uint32_t, uint32_t *, uint32_t *, uint32_t *, uint32_t *);\n" +
                text[:start] + block.replace(old, new, 1) + text[end:])
    return text


# The options factory builds its widgets before publishing the screen. In battle its
# last instruction sequence explicitly selects page zero. Use the same signed menu
# sentinel as original category navigation, before any UI pump can see the screen.
def battle_options_entry(text, edition):
    init, push, done = {
        "toe": (b"0075DB80", b"0075DC8F", b"0075DC97"),
        "vanilla": (b"0070C7C0", b"0070C8CF", b"0070C8D7"),
        "hof": (b"007084F0", b"007085C2", b"007085CA"),
    }[edition]
    entry = b"void sub_" + init + b"(void) {"
    if entry not in text:
        return text
    start = text.index(entry)
    end = text.index(b"\n}", start)
    body = text[start:end]
    argument = b"PUSH32(esp, ebx); /* 0x" + push + b": push ebx */"
    join = b"\nL_" + done + b":"
    if body.count(argument) != 1 or body.count(join) != 1:
        raise ValueError(edition + ": battle options entry has changed")
    body = body.replace(entry, entry + b"\n    uint32_t opened_frame = void_battle_options_frame();")
    body = body.replace(argument, b"PUSH32(esp, UINT32_MAX); /* initial category menu */")
    body = body.replace(join, b"\n    void_battle_options_converted(opened_frame);" + join)
    declarations = (b"#include <stdint.h>\nextern uint32_t void_battle_options_frame(void);\n"
                    b"extern void void_battle_options_converted(uint32_t);\n")
    return declarations + text[:start] + body + text[end:]


def override_source(source, local_xmm):
    """The file to compile for a generated source and its extra flags: a
    patched copy under build/ when a transform changes it: x87 precision
    rounding, one of NATIVE_OVERRIDES, or (with local_xmm) a body that uses SSE
    or backedges, with packed arithmetic and direct jump tables."""
    original, text = transform_source(source, local_xmm)
    if text == original:
        return source, []
    patched = OUT / "patched" / source.parent.name / source.name
    patched.parent.mkdir(parents=True, exist_ok=True)
    if not patched.is_file() or patched.read_bytes() != text:
        patched.write_bytes(text)
    return patched, ["-I" + source.parent.relative_to(ROOT).as_posix()]


def transform_source(source, local_xmm):
    """A generated source's bytes and the bytes override_source compiles for it (nothing is written)."""
    original = source.read_bytes()
    text = round_x87_precision(guard_fpu_memory(original))
    if b"H5_LF_CANONICAL" in text:
        from fpu_cache import lean_source
        text = lean_source(text.decode("utf-8")).encode("utf-8")
    if EDITION == "toe":
        text = new_creature_framework(cutscene_projection(text))
    if source.name != "recomp_dispatch.c":
        from port_patches import adapt_generated_source
        text = adapt_generated_source(text, source.parent.name[:-len("-x86")], EDITION)
    names = ACTIVE_NATIVE_OVERRIDES
    if names is None:
        from port_patches import native_overrides
        names = native_overrides(EDITION, NATIVE_OVERRIDES)
    for name in names:
        text = text.replace(b"\nvoid %s(void) {" % name.encode(), b"\nvoid %s_lifted(void) {" % name.encode(), 1)
    if source.name != "recomp_dispatch.c":
        module = source.parent.name[:-len("-x86")]
        if b"goto _ljump; }" in text:
            text = direct_jump_tables(text, module_image(module))
        text = packed_sse(text)
        text = fast_rep_movs(text)
        if local_xmm:
            text = index_region(text) if EDITION == "toe" else index_region(text, LEGACY_OPTIMIZATIONS["index_region"])
            text = localize_sse(text)
            if EDITION == "toe":
                text = localize_backedges(text, BACKEDGE_HOT_FUNCTIONS)
                text = separate_guest_state(text)
            else:
                text = localize_backedges(text, tuple(name.encode() for name in LEGACY_OPTIMIZATIONS["backedges"]))
                text = separate_guest_state(text, tuple(name.encode() for name in LEGACY_OPTIMIZATIONS["guest_state"]))
            text = apply_protocol(text, call_protocol(), module)
            text = apply_x87(text, x87_plan(lean=module != "msvcr71"))
            from x87_locals import fold_status_branches
            text = fold_status_branches(text)
        if EDITION == "toe":
            text = mark_frame_begin_scene(text)
            if PGO_USE:
                text = skip_stale_profile(text)
    # Keep canonical trained bodies for original fallback/PGO. Change only late
    # generated call targets and the merged dispatch row; host calls stay direct.
    from native_routes import apply_native_routes, NATIVE_GROUPS
    module = source.parent.name[:-len("-x86")]
    text, _, _ = apply_native_routes(text, EDITION, module=module,
                                     dispatch=source.name == "recomp_dispatch.c", groups=(*NATIVE_GROUPS, "vorbis_mdct"))
    text = db_native_routes(text, EDITION, module=module, dispatch=source.name == "recomp_dispatch.c")
    # Delete common-DLL functions nothing can call, before dedup, so a dead body
    # is removed instead of wrapped. Live bodies stay byte-identical. The dead
    # set does not depend on the edition. Dispatch rows for those guest
    # addresses point at recomp_pruned_dispatch.
    from reach_prune import prune_generated, rewrite_generated_dispatch
    if source.name == "recomp_dispatch.c":
        text = rewrite_generated_dispatch(text)
    else:
        text = prune_generated(text, module)
    # After every other rewrite, so identical labeled bodies are still identical
    # and a per-function protocol or x87 edit has already split the group.
    from dedup_transform import cold_set, dedup_source, dedup_constants
    from common_lib import CANDIDATE_MODULES
    # Train canonical bodies once; optimization can choose dedup after merging.
    if not PGO_GENERATE:
        cold = cold_set(ROOT, EDITION, module)
        text, info = dedup_source(text, cold, _dedup_exclude())
        note_dedup(module, info, source.name)
        # Engine modules only; common modules retain the labeled-body pass.
        # Granny's native seams extract the explicit guest-call closure, including
        # labeled-body helpers. Constant-group helpers add unrelated guest edges
        # and break that closure; retain the established labeled-body pass there.
        if module not in CANDIDATE_MODULES and module != "granny2" and source.name != "recomp_dispatch.c":
            text, info = dedup_constants(text, cold, _constant_index(), _dedup_exclude(), source.name)
            note_dedup(module, info, source.name)
    text = db_path_scan_seam(text, EDITION, module=module)
    text = resource_poll_seam(text, EDITION, module=module)
    text = allocator_check_references(text, EDITION, module=module)
    if module == "game" and source.name != "recomp_dispatch.c":
        text = battle_options_entry(text, EDITION)
    if GUEST_ADDRESSING and source.name != "recomp_dispatch.c":
        # Last: every rewrite above matches the plain form.
        from guest_addressing import fold_addresses
        text = fold_addresses(text)
    return original, text


def sha_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def available_modules():
    """Generated stages present on disk (PhysX joins once tools/lift_physx.py has run)."""
    return [m for m in MODULES if (GENERATED / f"{m}-x86/report.json").exists()
            and json.loads((GENERATED / f"{m}-x86/report.json").read_text()).get("status") == "GENERATED"]


def generated_sources():
    sources = []
    modules = available_modules()
    for name in modules:
        report = json.loads((GENERATED / f"{name}-x86/report.json").read_text())
        files = report.get("sources")
        if not isinstance(files, list) or not files:
            raise SystemExit(f"{name}: report.json has no source list")
        sources += [GENERATED / f"{name}-x86" / f for f in files]
    if not modules:
        raise ValueError(EDITION + ": no generated modules")
    sources.append(GENERATED / f"{modules[-1]}-x86/recomp_dispatch.c")
    return sources


def module_yield_every(module, edition=None):
    # FMOD's x87 decode batches have no native calls between loop edges. A
    # smaller-than-default handoff interval keeps render progress while giving
    # the decoder enough work per FIFO round to refill before playback catches it.
    # HoF's loading transition needs more decode work per contended round.
    # Other modules keep the runtime default (None). libhomm5_common.so compiles
    # FMOD once and reads this value from the engine (tools/common_lib.py).
    if module != "fmod-x86":
        return None
    return 32768 if (edition or EDITION) == "hof" else 16384


def module_compile_flags(module):
    # Flags join each object's digest.
    edges = module_yield_every(module)
    flags = [f"-DRECOMP_YIELD_EVERY={edges}u"] if edges else []
    if module in ("msvcr71", "msvcr71-x86"):
        flags.append("-DRECOMP_X87_OBSERVED_STATUS")
    return flags


# The Direct3D 9 layer on OpenGL ES, the DXVK bridge and the D3DX built on that layer. The APK engines
# have only the native renderers (android/render; h5r_host.c gives the rest of the host what it took from
# these files): they are not compiled into them (Tribes of the East since 2026-11-21, Heroes V 1.6 and
# Hammers of Fate 2.1 since 2026-11-22). The command-line builds keep them.
OLD_RENDERER = ("d3d9_device.c", "d3d9_gl.c", "d3d9_resource.c", "d3d9_shader.c", "d3d9_ff.c", "d3d9_thread.c",
                "d3d9_filter.c", "d3d9_dxvk.c", "d3dx9.c")


def host_sources(shared=False):
    sources = sorted((ROOT / "android/host").glob("*.c"))
    if render_sources(shared):
        sources = [source for source in sources if source.name not in OLD_RENDERER]
    return sources


def host_source_flags(source, edition):
    """Keep each integer edition selector local to its host translation unit."""
    if Path(source).name == "vertex_stream_native.c":
        return ["-DH5_STREAM_EDITION=" + str(EDITION_IDS.index(edition))]
    if Path(source).name == "lua_vm.c":
        return ["-DLUA_VM_EDITION=" + str(EDITION_IDS.index(edition))]
    if Path(source).name in ("zlib_terrain_native.c", "zlib_terrain_bulk_native.c"):
        return ["-DTERRAIN_CRC_EDITION=" + str(EDITION_IDS.index(edition))]
    if Path(source).name == "index_native.c":
        return ["-DH5_INDEX_EDITION=" + str(EDITION_IDS.index(edition))]
    if Path(source).name == "zlib_resource_native.c":
        return ["-DRESOURCE_EDITION=" + str(EDITION_IDS.index(edition))]
    return []


def launcher_native():
    """The shared launcher base's native headers (replacements/vulkan_driver.h, panvk_identity.h): the
    Vulkan renderer opens its driver with the function the launcher's probe uses. PORT_LAUNCHER, else
    the android/launcher submodule, else ../launcher (tools/build_game_apk.py launcher_base)."""
    candidates = [Path(os.environ["PORT_LAUNCHER"])] if os.environ.get("PORT_LAUNCHER") else []
    candidates += [ROOT / "android/launcher", ROOT.parent / "launcher"]
    base = next((path for path in candidates if (path / "native/replacements/vulkan_driver.h").is_file()), None)
    if base is None:
        raise SystemExit("the launcher base is missing (native/replacements/vulkan_driver.h): set PORT_LAUNCHER, "
                         "add it as android/launcher or check it out beside the project")
    return base / "native"


# The Direct3D 9 bytecode translator of the renderer (h5r_translate.c on MojoShader) belongs to the PC
# side (tools/build_shaderlib.py). An APK engine has it only with --shader-mods (H5R_DEVICE_TRANSLATOR).
DEVICE_TRANSLATOR = ("h5r_translate.c",)
SHADER_MODS = False


def render_sources(shared):
    """The native renderers (android/render: Direct3D 9 on OpenGL ES or Vulkan, chosen in the
    launcher): every APK engine, and its only renderers; a legacy engine compiles the copies
    tools/port_patches.adapt_host_source makes with its addresses (the contract's reference_addresses).
    The shell build keeps the Direct3D 9 layer and the weak stubs of d3d9_device.c and d3dx9.c."""
    if not shared:
        return []
    return [source for source in sorted((ROOT / "android/render").glob("*.c"))
            if SHADER_MODS or source.name not in DEVICE_TRANSLATOR]


def included_digest(source):
    paths, pending = set(), [source]
    while pending:
        path = pending.pop()
        for name in re.findall(r'#include "([A-Za-z0-9_]+\.inc)"', path.read_text(encoding="utf-8")):
            included = path.parent / name
            if included.is_file() and included not in paths:
                paths.add(included)
                pending.append(included)
    return header_digest(sorted(paths))


def header_digest(paths):
    digest = hashlib.sha256()
    for path in sorted(paths):
        digest.update(path.relative_to(ROOT).as_posix().encode())
        digest.update(sha_file(path).encode())
    return digest.hexdigest()


def edition_descriptor(out, edition):
    """Keep module selection private even when engines build concurrently."""
    spec = edition_spec(edition, root=ROOT)
    out.mkdir(parents=True, exist_ok=True)
    include = out / "modules.inc"
    declarations = ["/* Generated from " + spec["modules"] + "; do not edit. */"]
    for row in module_manifest(edition, root=ROOT):
        declarations.append('{%s, %s, %su, %d, %d},' %
            (json.dumps(row["file"]), json.dumps(row["file"]), row["base"],
             row.get("exe", False), row.get("optional", False)))
    header = out / "edition.h"
    definitions = {"HOMM5_EDITION": edition, "HOMM5_BIN": spec["bin"],
                   "HOMM5_PROFILE_SUFFIX": spec["profile_suffix"],
                   "HOMM5_MODULES_INCLUDE": include.resolve().as_posix()}
    if edition != "toe":
        definitions["HOMM5_LEGACY_UI"] = 1
    for path, text in ((include, "\n".join(declarations) + "\n"),
                       (header, "\n".join("#define " + key + " " + json.dumps(value)
                                          for key, value in definitions.items()) + "\n")):
        if not path.exists() or path.read_text() != text:
            path.write_text(text, encoding="utf-8")
    return header, include


def compile_one(source, obj, flags, fingerprint, cache):
    rel = source.relative_to(ROOT).as_posix()
    entry = cache.get(rel)
    if entry and entry.get("fingerprint") == fingerprint and obj.is_file() and sha_file(obj) == entry.get("object_sha256"):
        return rel, "reused", 0.0, entry
    obj.parent.mkdir(parents=True, exist_ok=True)
    start = time.time()
    command = [str(CLANG)] + flags + ["-c", str(source), "-o", str(obj)]
    result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True)
    elapsed = time.time() - start
    if result.returncode:
        raise RuntimeError(f"{rel}: clang failed ({result.returncode})\n{result.stderr[-4000:]}")
    if result.stderr.strip():
        print(f"[warn] {rel}:\n{result.stderr.strip()[-3000:]}", flush=True)
    return rel, "compiled", elapsed, {"fingerprint": fingerprint, "object_sha256": sha_file(obj)}


class _ThisModule:
    """This file's globals as attributes for tools/common_lib.py, however the file was loaded."""
    def __getattr__(self, name):
        try:
            return globals()[name]
        except KeyError:
            raise AttributeError(name) from None

    def __setattr__(self, name, value):
        globals()[name] = value


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--edition", choices=EDITION_IDS, default="toe")
    parser.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 4) - 4))
    parser.add_argument("--host-only", action="store_true", help="Recompile host sources and relink only")
    parser.add_argument("--function-coverage", action="store_true",
                        help="Separate diagnostic body-entry census; explicit fcstart/fcstop, no PGO")
    parser.add_argument("--rt-check", action="store_true", help="Check GLES calls execute on the render thread")
    parser.add_argument("--shared", action="store_true", help="Link libhomm5.so for the APK instead of the executable")
    parser.add_argument("--global-regs", action="store_true",
                        help="Keep the integer registers in globals (upstream model) instead of RECOMP_LOCAL_REGS")
    parser.add_argument("--volatile-memory", action="store_true",
                        help="Volatile guest memory accesses (upstream) instead of RECOMP_PLAIN_MEMORY")
    parser.add_argument("--pgo-generate", action="store_true",
                        help="Instrument the generated code for a profile (build/arm64-pgogen; LLVM_PROFILE_FILE "
                             "names the output, the script command 'profile' writes it)")
    parser.add_argument("--pgo-use", metavar="PROFDATA", default=None,
                        help="Optimise the generated code with a merged profile (llvm-profdata merge); "
                             "default build/pgo/homm5.profdata when it exists")
    parser.add_argument("--pgo-allow-mismatch", action="store_true",
                        help="Keep outdated profile warnings nonfatal (explicit opt-in)")
    parser.add_argument("--no-pgo", action="store_true", help="Build without the profile")
    parser.add_argument("--thinlto", action="store_true",
                        help="Compile all sources as ThinLTO bitcode in a separate output directory")
    parser.add_argument("--thinlto-jobs", type=int, default=None, metavar="N",
                        help="ThinLTO backend workers (default 4; requires --thinlto)")
    parser.add_argument("--protocol-check", action="store_true",
                        help="Validation build (build/arm64-check): full state at every transfer, callee-saved "
                             "and x87 window checks logged as [protocol] / [x87]")
    parser.add_argument("--codegen-off", metavar="NAMES", default=os.environ.get("HOMM5_CODEGEN_OFF", ""),
                        help="Comma-separated code generation features to build without, for A/B: " + ", ".join(CODEGEN) +
                             "; 'all' is the generation before 2026-12-23")
    parser.add_argument("--shader-mods", action="store_true",
                        help="Separate profile for shader mods: link MojoShader and translate Direct3D shader "
                             "bytecode the library lacks on the device (OpenGL ES). The normal APK engine has "
                             "no bytecode translator")
    parser.add_argument("--common", action="store_true",
                        help="Build libhomm5_common.so (build/arm64-common*, tools/common_lib.py): the lifted DLL "
                             "code identical in all three engines, with the engines' profiles merged; needs --shared")
    parser.add_argument("--common-lib", dest="common_lib", action="store_true", default=None,
                        help="Link the engine against libhomm5_common.so into <build>/common/, building the "
                             "library first when it is missing or stale (the default with --shared)")
    parser.add_argument("--monolithic", dest="common_lib", action="store_false",
                        help="Link the whole engine, with its own copy of that code, into <build>/")
    args = parser.parse_args()
    if args.function_coverage:
        if args.pgo_generate or args.pgo_use:
            parser.error("Function coverage uses a separate no-PGO diagnostic build")
        args.no_pgo = True
    if args.common_lib is None:
        args.common_lib = COMMON_LIB_DEFAULT and args.shared and not (args.common or args.pgo_generate or
                                                                      args.function_coverage)
    if (args.common or args.common_lib) and not args.shared:
        parser.error("--common and --common-lib build shared libraries; add --shared")
    if args.common and args.common_lib:
        parser.error("--common builds only libhomm5_common.so")
    if (args.common or args.common_lib) and (args.pgo_generate or args.function_coverage):
        parser.error("Instrumented and coverage builds keep each engine whole (--monolithic)")
    if args.common and args.pgo_use:
        parser.error("--common merges the engines' default profiles; --pgo-use names one engine's")
    configure_edition(args.edition)
    reset_dedup_state()
    if args.global_regs:
        parser.error("Hand-written native kernels require the tested local-register ABI")
    if args.thinlto_jobs is not None and (not args.thinlto or args.thinlto_jobs < 1):
        parser.error("--thinlto-jobs must be positive and requires --thinlto")
    if not CLANG.is_file():
        parser.error("NDK clang is missing; install NDK 30.0.16248370 or set ANDROID_NDK")
    missing = sorted(set(MODULES) - set(available_modules()))
    if missing:
        parser.error("Static generation is incomplete: " + ", ".join(missing))
    # The first location gains ~12% (42-51 fps against 38-45) from the
    # profile, the map's settled phase more; a build without it is an explicit
    # choice, since it recompiles every generated object.
    profile_dir = "pgo" if EDITION == "toe" else "pgo-" + EDITION
    default_profile = ROOT / "build" / profile_dir / "homm5.profdata"
    if args.common:
        import common_lib
        merged = None if args.no_pgo else common_lib.merged_profile(_ThisModule(), ROOT)
        args.pgo_use = str(merged) if merged else None
    elif args.pgo_use is None and not args.no_pgo and not args.pgo_generate and default_profile.is_file():
        args.pgo_use = str(default_profile)
    if args.no_pgo:
        args.pgo_use = None
    if (EDITION != "toe" and args.pgo_use and
            Path(args.pgo_use).resolve() == (ROOT / "build/pgo/homm5.profdata").resolve()):
        parser.error("The ToE PGO profile cannot be used with another engine")
    # The default generated code keeps registers in locals and accesses guest
    # memory plainly (first location on the Redmi Note 8 Pro: 37-43 fps against
    # 33-39 with both off). The upstream modes build in their own directories
    # (build/arm64-globalregs, build/arm64-volatilemem, ...) for A/B runs.
    global OUT, GENERATED_FLAGS, ACTIVE_NATIVE_OVERRIDES, PGO_USE, PGO_GENERATE, SHADER_MODS
    global GUEST_ADDRESSING, HOST_FLAGS
    off = {name.strip() for name in args.codegen_off.split(",") if name.strip()}
    off = set(CODEGEN) if "all" in off else off
    if off - set(CODEGEN):
        parser.error("--codegen-off: unknown feature " + ", ".join(sorted(off - set(CODEGEN))))
    if "disp" in off:
        off.add("stack")
    GUEST_ADDRESSING = "disp" not in off
    GENERATED_FLAGS = GENERATED_FLAGS + [flag for name, flag in CODEGEN.items() if name not in off]
    HOST_FLAGS = HOST_FLAGS + [CODEGEN[name] for name in CODEGEN_HOST if name not in off]
    PGO_USE = bool(args.pgo_use)
    PGO_GENERATE = bool(args.pgo_generate)
    SHADER_MODS = bool(args.shader_mods)
    GENERATED_FLAGS = (GENERATED_FLAGS + ([] if args.global_regs else ["-DRECOMP_LOCAL_REGS"]) +
                       ([] if args.volatile_memory else ["-DRECOMP_PLAIN_MEMORY"]))
    upstream = [name for name, on in (("globalregs", args.global_regs), ("volatilemem", args.volatile_memory),
                                      ("pgogen", args.pgo_generate), ("thinlto", args.thinlto),
                                      ("check", args.protocol_check), ("function-coverage", args.function_coverage),
                                      ("shadermods", args.shader_mods)) if on]
    if args.protocol_check:
        GENERATED_FLAGS = GENERATED_FLAGS + ["-DRECOMP_PROTOCOL_CHECK"]
    OUT = build_root(EDITION, upstream, root=ROOT)
    if args.pgo_generate:
        GENERATED_FLAGS = GENERATED_FLAGS + ["-fprofile-instr-generate"]
    if args.pgo_use:
        profile = Path(args.pgo_use).resolve()
        # The profile's digest joins the flags, so objects follow a new profile.
        # -w suppresses even fatal frontend profile diagnostics.
        GENERATED_FLAGS = [flag for flag in GENERATED_FLAGS if flag != "-w"] + [
            ("-Wno-error=profile-instr-out-of-date" if args.pgo_allow_mismatch else
             "-Werror=profile-instr-out-of-date"), "-Werror=profile-instr-unprofiled",
            "-fprofile-instr-use=" + profile.as_posix(), "-DVOID_PGO_PROFILE_" + sha_file(profile)[:16]]
    lto_compile_flags = ["-flto=thin"] if args.thinlto else []
    GENERATED_FLAGS = GENERATED_FLAGS + lto_compile_flags
    mojo_flags = MOJO_FLAGS + lto_compile_flags
    if args.common:
        import common_lib
        return common_lib.build_common(_ThisModule(), args, upstream)
    # Missing or stale native seams must stop before any compiler job starts.
    from port_patches import (validate_native_inputs, native_overrides,
                              adapt_host_source, finalize_native_receipt)
    validate_native_inputs(EDITION)
    ACTIVE_NATIVE_OVERRIDES = native_overrides(EDITION, edition_native_overrides(EDITION))
    descriptor, include = edition_descriptor(OUT, EDITION)
    os.chdir(ROOT)
    OUT.mkdir(parents=True, exist_ok=True)
    cache_path = OUT / "objects.json"
    cache = json.loads(cache_path.read_text()) if cache_path.exists() else {}
    compiler_sha = sha_file(CLANG)
    runtime_headers = sorted((ROOT / "android/runtime").glob("*.h"))
    # A module's sources see the runtime and their own headers; the merged
    # dispatch table (last module) sees every module's headers.
    module_digest = {name: header_digest(runtime_headers + sorted((GENERATED / f"{name}-x86").glob("*.h")))
                     for name in available_modules()}
    gen_digest = header_digest(runtime_headers + sorted(p for name in available_modules()
                                                        for p in (GENERATED / f"{name}-x86").glob("*.h")))
    # Host sources include the vendored dlmalloc and zlib 1.3.1 deflate (zlib_deflate_native.c).
    host_digest = header_digest(runtime_headers + sorted((ROOT / "android/host").glob("*.h")) +
                                [descriptor, include] +
                                [ROOT / "reference/dlmalloc/malloc.c"] +
                                sorted((ROOT / "reference/zlib").glob("*.[ch]")))
    # Inventory the exact post-adaptation sources, then instrument only diagnostic
    # build copies. Normal source/object locations and receipts are untouched.
    prepared_generated = [(source, *override_source(source, local_xmm=not args.global_regs))
                          for source in generated_sources()]
    prepared_host = [(source, *adapt_host_source(source, OUT, EDITION)) for source in host_sources(args.shared)]
    common = None
    if args.common_lib:
        # The DLL code this engine transforms exactly as libhomm5_common.so holds it.
        import common_lib
        common = common_lib.engine_plan(_ThisModule(), args, upstream, prepared_generated)
        prepared_generated = [row for row in prepared_generated if row[0] not in common.shared]
    coverage = None
    coverage_flags = []
    if args.function_coverage:
        from function_coverage import CoveragePlan
        from native_routes import algorithm_entries
        coverage = CoveragePlan.create(GENERATED, [p for _, p, _ in prepared_generated],
            [p for _, p, _ in prepared_host], ACTIVE_NATIVE_OVERRIDES, OUT / "function_coverage",
            specs=MANIFEST, edition=EDITION,
            manual_entries=algorithm_entries(EDITION) + db_native_coverage_entries(EDITION), build_identity={"compiler_sha256":compiler_sha,
                "generated_flags":GENERATED_FLAGS, "host_flags":HOST_FLAGS,
                "shared":args.shared, "rt_check":args.rt_check, "pgo":False,
                "edition_descriptor_sha256":sha_file(descriptor), "builder_sha256":sha_file(Path(__file__))})
        coverage_flags = ["-DVOID_FUNCTION_COVERAGE", "-I" + str(coverage.output), "-I" + str(ROOT / "tools")]
        coverage_digest = header_digest([coverage.header, ROOT / "tools/function_coverage_runtime.h"])
        host_digest = hashlib.sha256((host_digest + coverage_digest).encode()).hexdigest()
        gen_digest = hashlib.sha256((gen_digest + coverage_digest).encode()).hexdigest()
        module_digest = {name:hashlib.sha256((value + coverage_digest).encode()).hexdigest()
                         for name,value in module_digest.items()}
    select_compiled_rewritten(prepared_generated)
    print_dedup_stats(EDITION)
    retarget_pgo_flags()
    jobs, generated_objects = [], []
    for original, source, extra in prepared_generated:
        module = original.parent.name
        obj = OUT / "obj" / module / (original.stem + ".o")
        digest = gen_digest if original.name == "recomp_dispatch.c" else module_digest[module[:-len("-x86")]]
        if coverage:
            text, count = coverage.instrument_generated(source.read_text(encoding="utf8"), module)
            if count:
                source = coverage.write_copy(text, "generated", module, original.name)
                extra = extra + ["-I" + str(original.parent)]
        flags = GENERATED_FLAGS + module_compile_flags(module) + extra + coverage_flags
        fp = hashlib.sha256(json.dumps([sha_file(source), digest, compiler_sha, flags]).encode()).hexdigest()
        if args.host_only:
            entry = cache.get(source.relative_to(ROOT).as_posix())
            if (not entry or entry.get("fingerprint") != fp or not obj.is_file() or
                    entry.get("object_sha256") != sha_file(obj)):
                raise SystemExit("--host-only: generated object is missing or stale: " + str(obj) +
                                 "; run a full build without --host-only")
            generated_objects.append(obj)
        else:
            jobs.append((source, obj, flags, fp))
    # MojoShader: the shell build's Direct3D 9 layer, or an APK engine with the device-side translator.
    for name in (MOJO_SOURCES if SHADER_MODS or not args.shared else []):
        source = ROOT / MOJO_DIR / name
        obj = OUT / "obj/mojoshader" / (source.stem + ".o")
        fp = hashlib.sha256(json.dumps([sha_file(source), header_digest(sorted((ROOT / MOJO_DIR).glob("*.h"))),
                                        compiler_sha, mojo_flags]).encode()).hexdigest()
        jobs.append((source, obj, mojo_flags, fp))
    host_flags = HOST_FLAGS + ["-include", str(descriptor)] + lto_compile_flags + (["-DVOID_ANDROID_APP"] if args.shared else [])
    host_dir = "obj/host-app" if args.shared else "obj/host"
    for original, source, extra in prepared_host:
        obj = OUT / host_dir / (original.stem + ".o")
        include_digest = included_digest(original)
        if coverage:
            text = source.read_text(encoding="utf8")
            rewritten, count = coverage.instrument_host(text, original.name)
            if rewritten != text:
                source = coverage.write_copy(rewritten, "host", "host", original.name)
                extra = extra + ["-I" + str(original.parent)]
        flags = host_flags + host_source_flags(original, EDITION) + extra + coverage_flags
        from native_routes import NATIVE_SOURCES, native_diagnostic_flags
        if original.name in NATIVE_SOURCES or original.name in ("db_native.c", "vorbis_native.c"):
            flags = native_diagnostic_flags(flags, GENERATED_FLAGS)
        if original.name == "vorbis_native.c":
            include_digest += sha_file(ROOT / "reference/vorbis/mdct_inverse.h")
        if args.rt_check and source.name.startswith("d3d9_"):
            flags += ["-DVOID_RT_CHECK"]
        fp = hashlib.sha256(json.dumps([sha_file(source), host_digest, include_digest, compiler_sha, flags]).encode()).hexdigest()
        jobs.append((source, obj, flags, fp))
    # A legacy engine's renderer names its own guest addresses, as its host files do (ToE: the sources).
    render = [(source, *adapt_host_source(source, OUT, EDITION)) for source in render_sources(args.shared)]
    if render:
        # The renderer sees the host's headers, the launcher base's Vulkan driver loader and, with
        # --shader-mods, MojoShader (the device-side shader translator).
        shared_native = launcher_native()
        render_digest = hashlib.sha256((host_digest + header_digest(
            sorted((ROOT / "android/render").glob("*.h")) + sorted((ROOT / MOJO_DIR).glob("*.h"))) +
            "".join(sha_file(shared_native / name) for name in ("replacements/vulkan_driver.h", "panvk_identity.h",
                                                                "replacements/crash_marker.h",
                                                                "replacements/renderer_failure.h"))).encode()).hexdigest()
        render_flags = host_flags + ["-Iandroid/render", "-I" + MOJO_DIR, "-I" + shared_native.as_posix()]
        if SHADER_MODS:
            render_flags.append("-DH5R_DEVICE_TRANSLATOR")
        for original, source, extra in render:
            obj = OUT / "obj/render" / (original.stem + ".o")
            flags = render_flags + extra
            fp = hashlib.sha256(json.dumps([sha_file(source), render_digest, compiler_sha, flags]).encode()).hexdigest()
            jobs.append((source, obj, flags, fp))
        # DXT without BC1-3 is stored as ETC2 (h5r_etc.cpp + etcpak). C++ units stay out of
        # adapt_host_source. -std=c++17 is after HOST_FLAGS so -std=gnu11 does not win.
        etc_flags = render_flags + ["-std=c++17", "-fno-exceptions", "-fno-rtti", "-w",
                                    "-DBCDEC_STATIC", "-DBCDEC_IMPLEMENTATION", "-Ireference/etcpak"]
        for name in ("android/render/h5r_etc.cpp", "reference/etcpak/ProcessRGB.cpp",
                     "reference/etcpak/Tables.cpp", "reference/etcpak/Dither.cpp"):
            source = ROOT / name
            obj = OUT / "obj/render" / (source.stem + ".o")
            fp = hashlib.sha256(json.dumps([sha_file(source), render_digest, compiler_sha, etc_flags]).encode()).hexdigest()
            jobs.append((source, obj, etc_flags, fp))
    if coverage:
        source = ROOT / "tools/function_coverage_runtime.c"
        obj = OUT / host_dir / "function_coverage_runtime.o"
        flags = host_flags + coverage_flags
        fp = hashlib.sha256(json.dumps([sha_file(source), host_digest, compiler_sha, flags]).encode()).hexdigest()
        jobs.append((source, obj, flags, fp))
    # Largest first keeps the pool busy at the end.
    jobs.sort(key=lambda j: -j[0].stat().st_size)
    start = time.time()
    compiled = reused = 0
    failures = []
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        futures = [pool.submit(compile_one, s, o, f, fp, cache) for s, o, f, fp in jobs]
        for future in as_completed(futures):
            try:
                rel, status, elapsed, entry = future.result()
            except RuntimeError as error:
                failures.append(str(error))
                print(str(error), flush=True)
                continue
            cache[rel] = entry
            if status == "compiled":
                compiled += 1
                if elapsed > 20:
                    print(f"[slow] {rel}: {elapsed:.1f}s", flush=True)
            else:
                reused += 1
            if (compiled + reused) % 50 == 0:
                print(f"[progress] {compiled + reused}/{len(jobs)} ({time.time() - start:.0f}s)", flush=True)
                cache_path.write_text(json.dumps(cache, indent=1))
    cache_path.write_text(json.dumps(cache, indent=1))
    print(f"compiled {compiled}, reused {reused}, failed {len(failures)} in {time.time() - start:.0f}s", flush=True)
    if failures:
        sys.exit(1)
    objects = [str(o) for o in generated_objects] + [str(o) for _, o, _, _ in jobs]
    library = edition_spec(EDITION, root=ROOT)["library"]
    output = OUT / ("lib" + library + ".so" if args.shared else library.replace("_", "-") + "-arm64")
    common_inputs = []
    if common:
        output, common_inputs = common_lib.engine_link(_ThisModule(), common, output)
    response = output.parent / "link.rsp"
    response.write_text("\n".join(o.replace("\\", "/") for o in objects))
    import common_lib
    link = [str(CLANG), "--target=" + TARGET, "-fuse-ld=lld", "-Wl,--no-undefined", "-Wl,--gc-sections",
            *common_lib.SIZE_LINK_FLAGS, "-Wl,-z,nostart-stop-gc", "-Wl,-z,max-page-size=16384",
            "-Wl,--build-id=sha1", "@" + str(response), *common_inputs, "-o", str(output), "-lm", "-llog", "-ldl", "-lEGL", "-lGLESv3", "-lz"]
    link += ["-shared", "-landroid", "-lOpenSLES", "-laaudio"] if args.shared else ["-pie"]
    # No -lvulkan: the Vulkan renderer resolves every function from the driver it opens (h5r_vk_loader.c).
    if args.pgo_generate:
        link.append("-fprofile-instr-generate")
    if args.thinlto:
        link += ["-flto=thin", "-Wl,--lto-O2", "-Wl,-mllvm,-basic-aa-separate-storage",
                 "-Wl,--thinlto-jobs=" + str(args.thinlto_jobs or 4),
                 "-Wl,--thinlto-cache-dir=" + (OUT / "thin-cache").as_posix(),
                 "-Wl,--thinlto-cache-policy=cache_size=0%:cache_size_bytes=4g:prune_interval=0s"]
    start = time.time()
    result = subprocess.run(link, cwd=ROOT, capture_output=True, text=True)
    if result.returncode:
        print(result.stderr[-6000:])
        sys.exit(1)
    common_lib.assert_android_packed_relocs(output)
    finalize_native_receipt(EDITION, output)
    if common:
        common_lib.engine_record(_ThisModule(), common, output)
    if coverage:
        output.with_suffix(".coverage.json").write_text(json.dumps({
            "diagnostic_only": True, "edition": EDITION, "library_sha256": sha_file(output),
            "manifest": str(coverage.manifest_path), "identity_sha256": coverage.manifest["identity_sha256"],
            "entries": len(coverage.manifest["entries"]), "compiler_sha256": compiler_sha,
            "tool_sha256": sha_file(ROOT / "tools/function_coverage.py"),
            "runtime_sha256": sha_file(ROOT / "tools/function_coverage_runtime.c"),
            "header_sha256": sha_file(ROOT / "tools/function_coverage_runtime.h"),
            "builder_sha256": sha_file(Path(__file__)), "pgo": False,
            "commands": ["fcstart", "fcstop"], "output": "<edition userdata>/function-coverage.bin"
        }, indent=2) + "\n", encoding="utf8")
    print(f"linked {output} ({output.stat().st_size / 1e6:.1f} MB) in {time.time() - start:.0f}s")


if __name__ == "__main__":
    main()
