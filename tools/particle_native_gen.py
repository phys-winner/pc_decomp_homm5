"""Generate android/host/particle_leaves.inc: the production bodies that android/host/particle_native.c runs
natively inside its port of 0x00BF4E80, the particle geometry builder of Tribes of the East
(NGScene::CStandardParticleEffect, primary vtable 0x00E7B09C slot 0x1C).

  - the packed key-curve samplers the builder calls per particle: 0x00BF5FC0 (3 floats) with its blend
    0x00BF5DB0, 0x00BF5E30 (the packed colour) with its codec helpers 0x00B67E50 (one key) and 0x00B67DB0
    (two keys), 0x00BF60E0 (a scalar: the rotation), 0x00BF61D0 (2 floats: the size), 0x00BF5F30 (a word:
    the frame index), and the 3x4 transform 0x00465940;
  - the builder's call-free billboard block 0x00BF59AC..0x00BF5D24 (the four corners, the depth and the
    emit arguments; tools/fpu_cache.py's region).

Each function is its production body (tools/build_android.py:override_source: x87 locals or the FPU cache,
the call protocol, separate guest memory) with only its frame changed: the eight registers are locals, the
caller's EAX/ECX/EDX/ESP (pl_regs) or all eight (pl_regs8, the block) come in and go back as the body's exit
publishes them; the others start at 0 (every sampler pushes a callee-saved register before it uses it, and
what it pushes only lands in its own frame). The entry, exit and x87 checks go; a call between converted
bodies is the same push of the return slot and the same register hand-over, without the globals; a backward
branch is pn_edge (the counter and the hand-over at the same points, particle_native.c); an FPU-cache body
starts from an empty cache and commits nothing back (each region pushes everything it reads and is net zero,
and what the original leaves in the inactive slots is never read). Arithmetic, its x87 rounding, every guest
load and store, the stack temporaries, the x87 compare word and the MMX registers are the original's
statements, unchanged. The callers write the arguments where the original's pushes put them.

Every guest address in the converted code is a relocated operand of that machine code and is written as the
name PL_VA_<ToE address>, which particle_native.c defines with the address itself (an in-image literal that is
no relocated operand stops the generator). Heroes V 1.6 and Hammers of Fate 2.1 compile the same text: their
builder (1.6 0x00A917C0, 2.1 0x00B8C8D0, slot 0x1C of their effect vtables 0x00E5F97C / 0x00E165E8) and every
converted function are Tribes of the East's machine code with other addresses (prove(): instruction by
instruction, relocated dwords and outside branch targets paired, all other bytes equal), so the ToE text with
the addresses mapped is the exact translation of theirs; the mapping is the engines' contracts' (the
`addresses` of particle_native.c's `reference_addresses`, applied by tools/port_patches.adapt_host_source like
in every legacy host file), and check_contract() holds each entry to the proof.

    python -X utf8 tools/particle_native_gen.py [--check | --map EDITION]

--check compares the file with a fresh conversion (tests/test_particle_native.py runs it), so that a change of
the generator, of the production transforms or of the builder's production body cannot leave a stale copy
behind: the header pins a digest of every body particle_native.c follows, the hand-ported rest of 0x00BF4E80
included. It also proves the 1.6 and 2.1 maps again and checks particle_native.c's PL_VA_ definitions and the
legacy contracts' entries against them. --map prints an edition's proven map (JSON)."""
import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "android/host/particle_leaves.inc"
KERNEL = ROOT / "android/host/particle_native.c"
KERNEL_RELATIVE = "android/host/particle_native.c"

sys.path.insert(0, str(ROOT / "tools"))
from code_identity import Image, Mismatch, compare_function, image, merge  # noqa: E402,F401

UNITS = {
    "game_0622.c": ("00BF4E80", "00BF5DB0", "00BF5E30", "00BF5F30", "00BF5FC0", "00BF60E0", "00BF61D0"),
    "game_0579.c": ("00B67DB0", "00B67E50"),
    "game_0041.c": ("00465940",),
}
# Converted in this order: a body is defined before the bodies that call it.
LEAVES = (
    ("00B67E50", "the packed colour of one key, scaled (codec)"),
    ("00B67DB0", "two packed colours blended (codec)"),
    ("00BF5DB0", "two 3-float keys blended"),
    ("00BF5FC0", "3-float key curve (the position)"),
    ("00BF5E30", "packed colour key curve, weighted"),
    ("00BF60E0", "scalar key curve (the rotation)"),
    ("00BF61D0", "2-float key curve (the size)"),
    ("00BF5F30", "word key curve (the frame index)"),
    ("00465940", "3x4 matrix times a point"),
)
REGION = ("00BF59AC", "00BF5D24")
BUILDER = "00BF4E80"

# ---------------------------------------------------------------- the legacy editions' machine code
LEGACY = ("vanilla", "hof")
# The builder of 1.6 and 2.1: the only relocated reference to it is slot 0x1C of the effect's vtable (1.6
# 0x00E5F97C, 2.1 0x00E165E8; ToE 0x00E7B09C), as research/native-world-combat-2026-11-09-particle-triage.txt
# ranked them. prove() shows that they are ToE's code; every other address follows from the compared bodies.
LEGACY_BUILDERS = {"vanilla": 0x00A917C0, "hof": 0x00B8C8D0}
# The guest calls particle_native.c makes, located by the builder's call sites. Their identity is not what the
# port needs (it calls them as the original does: the same arguments, registers and protocol masks, in the
# same order), but a callee that is not the same code must be listed here with the reason it does not matter.
GUEST_CALLS = ("008791F0", "00879240", "00BF49F0", "00469130", "00464B80", "00D11A46")
DIFFERENT_GUEST_CODE = {
    "00469130": "vector<12 bytes>::_Insert_n (where, count), RET 8: other compiler output in 1.6/2.1 (274 and 401 "
                "bytes against 219); a guest call with the original's pushes, ECX, published EAX/ECX/EDX and the "
                "callee's own ESP after it; the slots it grows hold its own uninitialized local in every edition",
}
# The static vectors' atexit destructors the builder registers (pushed immediates, relocated).
DESTRUCTORS = ("00E03E70", "00E03E90", "00E03EB0", "00E03ED0")
# Initialized data the converted bodies read as constants: the same bytes in every edition (the sine tables and
# the static vectors are filled at run time).
CONSTANT_BYTES = {"00E0A7E4": 4, "00E0AB70": 4, "00E0BE10": 4, "00E7FF48": 4, "00E87914": 4, "00E87918": 4,
                  "00F78BD4": 32}
# 8-digit literals of particle_native.c inside the image's range that are no addresses.
NOT_ADDRESSES = {"007FFFFF": "ck_same_float's float mantissa mask"}


def prove(edition):
    """The ToE -> edition map of everything particle_native.c and particle_leaves.inc rely on, proven by machine
    code identity. Returns {"functions", "values", "targets": {"XXXXXXXX": "XXXXXXXX"}, "guest": {...}, "map"}."""
    toe, other = image("toe"), image(edition)
    functions, values, targets = {int(BUILDER, 16): LEGACY_BUILDERS[edition]}, {}, {}
    pending = [int(address, 16) for address, _ in LEAVES]
    compared = set()
    while True:
        for a in [f for f in functions if f not in compared]:
            v, t = compare_function(toe, a, other, functions[a])
            compared.add(a)
            merge(values, v, "relocated value")
            merge(targets, t, "branch target")
        found = [a for a in pending if a in targets and a not in functions]
        if not found:
            break
        for a in found:
            functions[a] = targets[a]
    missing = [f"{a:08X}" for a in pending if a not in functions]
    if missing:
        raise Mismatch(f"{edition}: converted functions not reached from the builder: {', '.join(missing)}")
    guest = {}
    for name in GUEST_CALLS:
        a = int(name, 16)
        if a not in targets:
            raise Mismatch(f"{edition}: the builder does not call {name}")
        try:
            v, t = compare_function(toe, a, other, targets[a])
            merge(values, v, "relocated value")
            merge(targets, t, "branch target")
            guest[name] = "identical"
        except Mismatch as error:
            if name not in DIFFERENT_GUEST_CODE:
                raise Mismatch(f"{edition}: guest call {name} -> {targets[a]:08X} is other code: {error}")
            guest[name] = "other code: " + DIFFERENT_GUEST_CODE[name]
    for name in DESTRUCTORS:
        a = int(name, 16)
        if a not in values:
            raise Mismatch(f"{edition}: the builder does not register {name}")
        v, t = compare_function(toe, a, other, values[a])
        merge(values, v, "relocated value")
        merge(targets, t, "branch target")
        guest[name] = "identical"
    for name, size in CONSTANT_BYTES.items():
        a = int(name, 16)
        if a not in values:
            raise Mismatch(f"{edition}: no converted body reads {name}")
        if toe.initialized_bytes(a, size) != other.initialized_bytes(values[a], size):
            raise Mismatch(f"{edition}: the constant {name} -> {values[a]:08X} differs")
    pairs = {}
    for table in (functions, values, targets):
        merge(pairs, table, "address")
    text = lambda table: {f"{k:08X}": f"{v:08X}" for k, v in sorted(table.items())}
    return {"functions": text(functions), "values": text(values), "targets": text(targets), "guest": guest,
            "map": text(pairs)}


def production_sources():
    sys.path.insert(0, str(ROOT / "tools"))
    import build_android as builder
    from editions import generated_root
    builder.configure_edition("toe")
    builder.PGO_USE = True
    builder.OUT = ROOT / "build/particle-native-gen"
    texts = {}
    for unit in UNITS:
        prepared, _ = builder.override_source(generated_root("toe") / "game-x86" / unit, local_xmm=True)
        texts[unit] = prepared.read_bytes().replace(b"\r\n", b"\n").decode("utf-8")
    return texts


def body_of(texts, address):
    for unit, addresses in UNITS.items():
        if address not in addresses:
            continue
        text = texts[unit]
        start = text.find(f"void sub_{address}(void) {{")
        if start < 0:
            raise SystemExit(f"particle_native_gen: sub_{address} not found in {unit}")
        end = text.index("\n}\n", start) + 3
        return unit, text[start:end]
    raise SystemExit(f"particle_native_gen: no unit for sub_{address}")


def digest(text):
    return hashlib.sha256(text.encode("utf-8")).hexdigest()[:16]


CALL_P = re.compile(r"^(\s*)RECOMP_CALL_P\(sub_([0-9A-F]{8}), (0x[0-9A-F]+)u, (0x[0-9A-F]+)u, (\d), 0x[0-9A-F]+u\);(.*)$")
EXIT_RETURN = re.compile(r"\{ RECOMP_EXIT_P\((0x[0-9A-F]+)u\); return; \}")
TRAILING_EXIT = re.compile(r"^\s*RECOMP_EXIT_P\((0x[0-9A-F]+)u\);\s*$")
# fp_push( of a memory or register operand, fp_pop() and lift32_* are the
# replayed window form. They are the production statements and are copied
# through. A call, a control transfer or an x87-local boundary is not.
FORBIDDEN = ("RECOMP_ICALL", "RECOMP_TAIL", "RECOMP_ITAIL", "RECOMP_CALL(", "_ljump", "fp_set_cw",
             "X87_GPUSH", "X87_GPOP", "RECOMP_REGS_OUT", "RECOMP_REGS_IN", "RECOMP_PUBLISH",
             "RECOMP_RELOAD", "RECOMP_FLAGS_OUT", "_xmm", "l_backedges", "RECOMP_EH")


def convert_leaf(address, body, known):
    lines = body.split("\n")
    assert lines[0] == f"void sub_{address}(void) {{", lines[0]
    out = [f"static inline __attribute__((always_inline)) void pl_{address}_k(pl_regs *pl_r, const int gs_chop)", "{"]
    for line in lines[1:]:
        stripped = line.strip()
        if stripped == "RECOMP_REGS_LOCALS":
            out.append("    uint32_t l_eax = pl_r->eax, l_ecx = pl_r->ecx, l_edx = pl_r->edx, l_esp = pl_r->esp;")
            out.append("    uint32_t l_ebx = 0, l_esi = 0, l_edi = 0, l_ebp = 0;")
            out.append("    GS_MASKS();")
            continue
        if re.fullmatch(r"RECOMP_ENTER\(0x[0-9A-F]+u\);", stripped):
            out.append("    RECOMP_FLAGS_IN();")
            continue
        if re.fullmatch(r"X87_CHECK_ENTER\(\);", stripped):
            continue
        call = CALL_P.match(line)
        if call:
            indent, callee, pub, rel, fl, rest = call.groups()
            if callee not in known:
                raise SystemExit(f"particle_native_gen: sub_{address} calls sub_{callee}, which is not converted")
            if fl != "0" or int(pub, 16) != 0x17 or int(rel, 16) != 0x17:
                raise SystemExit(f"particle_native_gen: sub_{address}: unexpected call protocol {line.strip()}")
            out.append(f"{indent}PL_CALL(pl_{callee}_k);{rest}")
            continue
        trailing = TRAILING_EXIT.match(line)
        if trailing:
            out.append(f"    PL_EXIT({trailing.group(1)}u);")
            continue
        line = re.sub(r"X87_CHECK_EXIT\([^;]*\);\s*", "", line)
        line = EXIT_RETURN.sub(lambda m: f"{{ PL_EXIT({m.group(1)}u); return; }}", line)
        line = line.replace("RECOMP_BACKEDGE();", "pn_edge_l(pl_r->be, l_esp);")
        # A canonical spill copies the private cache onto the live window before
        # the op. The cache has to enter as that window, and the commit has to
        # write it back: zeroing the cache makes the first spill empty g_fp_top.
        canonical = "H5_LF_CANONICAL" in body
        if not canonical and "H5_LF_CANONICAL" not in line and stripped == "memcpy(_h5_fp.st, g_st, sizeof _h5_fp.st);":
            line = line.replace("memcpy(_h5_fp.st, g_st, sizeof _h5_fp.st);", "memset(_h5_fp.st, 0, sizeof _h5_fp.st);")
        elif not canonical and "H5_LF_CANONICAL" not in line and stripped == "memcpy(_h5_fp.i64, g_st_i64, sizeof _h5_fp.i64);":
            line = line.replace("memcpy(_h5_fp.i64, g_st_i64, sizeof _h5_fp.i64);", "memset(_h5_fp.i64, 0, sizeof _h5_fp.i64);")
        # 2026-12-14: the private top stays the machine depth. The cache helpers
        # index g_fpu_tw by (g_fpu_top_bias - top); a private top of 0 tags the
        # wrong physical register and the tag word drifts (gen82 fprem trap).
        elif not canonical and stripped in ("memcpy(g_st, _h5_fp.st, sizeof _h5_fp.st);",
                                            "memcpy(g_st_i64, _h5_fp.i64, sizeof _h5_fp.i64);"):
            continue
        for word in FORBIDDEN:
            if word in line:
                raise SystemExit(f"particle_native_gen: sub_{address} has {word}: {line.strip()}")
        out.append(line.rstrip())
    while out and not out[-1].strip():
        out.pop()
    assert out[-1] == "}", out[-1]
    text = "\n".join(out) + "\n"
    if "PL_EXIT(" not in text:
        raise SystemExit(f"particle_native_gen: sub_{address} has no exit")
    return text + LEAF_WRAPPER.format(name=f"pl_{address}")


# The body's two copies: the chopping control word's (the default, inlined) and any other's (out of line, on
# copies of the caller's registers and counter: a pointer to them passed to a call the compiler cannot see
# into would keep them in memory on the hot path too).
LEAF_WRAPPER = """static __attribute__((noinline, cold)) void {name}_cw(pl_regs *pl_r) {{ {name}_k(pl_r, 0); }}
static inline void {name}(pl_regs *pl_r)
{{
    if (__builtin_expect(pl_r->be->chop, 1)) {{
        {name}_k(pl_r, 1);
        return;
    }}
    struct pn_be be = *pl_r->be;
    pl_regs r = {{pl_r->eax, pl_r->ecx, pl_r->edx, pl_r->esp, &be}};
    {name}_cw(&r);
    pl_r->eax = r.eax; pl_r->ecx = r.ecx; pl_r->edx = r.edx; pl_r->esp = r.esp;
    *pl_r->be = be;
}}
"""
BLOCK_WRAPPER = """static __attribute__((noinline, cold)) void pl_corners_cw(pl_regs8 *pl_r) { pl_corners_k(pl_r, 0); }
static inline void pl_corners(pl_regs8 *pl_r, int chop)
{
    if (__builtin_expect(chop, 1)) {
        pl_corners_k(pl_r, 1);
        return;
    }
    pl_regs8 r = *pl_r;
    pl_corners_cw(&r);
    *pl_r = r;
}
"""


# The block's stack slots (tools/fpu_cache.py keeps the x87 stack in locals, not these): every store of the
# block goes to [esp + c] (a float by fst/fstp, a dword by fistp or mov, a push), so a load of a slot the block
# stored before, with no store to an overlapping slot in between, reads the stored value. The compiler cannot
# see it (each address is the guest base plus a 32-bit sum that may wrap), so the value went through memory:
# a store and a dependent load on the block's arithmetic chain. Forwarded loads read a local instead; every
# store stays. Anything else that writes memory or ESP stops the generator.
SLOT_ADDR = r"esp(?: \+ (0x[0-9A-F]+))?"
FLOAT_STORE = re.compile(r"\{ float _v = (.*); \*\(float\*\)ADDR\(" + SLOT_ADDR + r"\) = _v; \}")
DWORD_STORE = re.compile(r"^(\s*)MEM32\(" + SLOT_ADDR + r"\) = (.*?);(\s*/\*.*\*/)?$")
FLOAT_LOAD = re.compile(r"\*\(float\*\)(?:ADDR|&MEM32)\(" + SLOT_ADDR + r"\)")
DWORD_LOAD = re.compile(r"(?<![&*\w])MEM32\(" + SLOT_ADDR + r"\)")
PUSH = re.compile(r"^\s*PUSH32\(esp, (e[a-ds][xip]|e[sd]i|ebp)\);")
ANY_WRITE = re.compile(r"\b(?:MEM(?:8|16|32|64)|ADDR)\([^;]*\)\s*=[^=]|\besp\s*[-+]?=[^=]|PUSH|POP|\bmem(?:cpy|set|move)\((?!_h5_fp\b)")
COMMENT = re.compile(r"/\*.*?\*/")
# H5_LF_CANONICAL moves the private cache to the window and back. Those copies
# are not guest stores; the helper between them is the replayed statement.
CANON_SPILL = re.compile(
    r"memcpy\(g_st, _h5_fp\.st, sizeof _h5_fp\.st\);\s*"
    r"|memcpy\(g_st_i64, _h5_fp\.i64, sizeof _h5_fp\.i64\);\s*"
    r"|g_fp_top = _h5_fp\.top;\s*"
    r"|memcpy\(_h5_fp\.st, g_st, sizeof _h5_fp\.st\);\s*"
    r"|memcpy\(_h5_fp\.i64, g_st_i64, sizeof _h5_fp\.i64\);\s*"
    r"|_h5_fp\.top = g_fp_top;\s*")
FIST_SLOT = re.compile(r"lift32_write\(ADDR\(" + SLOT_ADDR + r"\)")


def forward_slots(lines):
    known = {}             # slot (offset from the block's entry ESP) -> (kind, local)
    delta = 0              # ESP - entry ESP
    count = {"f": 0, "d": 0, "forwarded": 0}

    def slot(match):
        return delta + int(match.group(1) or "0", 16)

    def forget(at):
        for other in [s for s in known if abs(s - at) < 4]:
            del known[other]

    out = []
    for line in lines:
        # The canonical marker is a comment at the start of the line. Scanning
        # only the prefix before the first comment hid every store and load.
        scan = COMMENT.sub("", line)
        code = scan

        def load_f(m):
            entry = known.get(slot(m))
            if entry and entry[0] == "f":
                count["forwarded"] += 1
                return entry[1]
            return m.group(0)

        def load_d(m):
            entry = known.get(slot(m))
            if entry and entry[0] == "d":
                count["forwarded"] += 1
                return entry[1]
            return m.group(0)

        push = PUSH.match(line)
        if push:
            delta -= 4
            forget(delta)
            out.append(line)
            continue
        store_f = FLOAT_STORE.search(code)
        store_d = DWORD_STORE.match(line)
        if store_f:
            value = DWORD_LOAD.sub(load_d, FLOAT_LOAD.sub(load_f, store_f.group(1)))
            offset = store_f.group(2)
            at = delta + int(offset or "0", 16)
            name = f"pf_{count['f']}"
            count["f"] += 1
            forget(at)
            known[at] = ("f", name)
            where = "esp" + (f" + {offset}" if offset else "")
            # The store may sit inside an H5_LF_CANONICAL brace. A const
            # declared there is invisible to the later fld of the same slot.
            out.append(f"    float {name};")
            replaced = line.replace(store_f.group(0), f"{name} = {value}; *(float*)ADDR({where}) = {name};")
            if replaced == line:
                raise SystemExit("particle_native_gen: float store text not found in the original line")
            out.append(replaced)
            continue
        if store_d:
            indent, offset, value, comment = store_d.groups()
            value = DWORD_LOAD.sub(load_d, FLOAT_LOAD.sub(load_f, value))
            at = delta + int(offset or "0", 16)
            name = f"pd_{count['d']}"
            count["d"] += 1
            forget(at)
            known[at] = ("d", name)
            where = "esp" + (f" + {offset}" if offset else "")
            out.append(f"    uint32_t {name};")
            out.append(f"{indent}{name} = {value}; MEM32({where}) = {name};{comment or ''}")
            continue
        for fist in FIST_SLOT.finditer(scan):
            forget(slot(fist))
        guest = CANON_SPILL.sub("", scan)
        if ANY_WRITE.search(guest):
            raise SystemExit(f"particle_native_gen: the block writes memory or ESP in an unknown way: {line.strip()}")
        rewritten = DWORD_LOAD.sub(load_d, FLOAT_LOAD.sub(load_f, line))
        out.append(rewritten)
    if not count["forwarded"]:
        raise SystemExit("particle_native_gen: no stack slot forwarded in the block")
    return out, count


def convert_region(body):
    begin = f"{{ /* H5_FPU_CACHE_BEGIN {REGION[0]}..{REGION[1]} */"
    start = body.index(begin)
    end = body.index("} /* H5_FPU_CACHE_END */", start)
    region = body[start:end].split("\n")
    assert region[0].strip() == begin, region[0]
    label = body.rfind("\n", 0, start)
    assert body[body.rfind("\n", 0, label) + 1:label].strip() == f"L_{REGION[0]}:", "the block is not a label's body"
    out = [f"/* 0x{REGION[0]}..0x{REGION[1]}: the builder's billboard block (all eight registers in and out) */",
           "static inline __attribute__((always_inline)) void pl_corners_k(pl_regs8 *pl_r, const int gs_chop)", "{",
           "    uint32_t _cf = 0;", "    uint32_t _flag_k = FK_NONE;", "    uint32_t _flag_a = 0, _flag_b = 0;",
           "    uint32_t l_eax = pl_r->eax, l_ecx = pl_r->ecx, l_edx = pl_r->edx, l_ebx = pl_r->ebx, l_esp = pl_r->esp, "
           "l_ebp = pl_r->ebp, l_esi = pl_r->esi, l_edi = pl_r->edi;",
           "    GS_MASKS();"]
    seen_commit = 0
    for line in region[1:]:
        stripped = line.strip()
        if stripped in ("/* H5_FPU_CACHED_BODY */", "/* H5_FPU_CACHED_COMMIT */"):
            continue
        # The billboard block is wrapped per helper. The cache is a mirror of
        # the live window, so the entry copy stays and each spill/reload is
        # copied through. Zeroing it would make the first spill empty the stack.
        if "H5_LF_CANONICAL" not in body and stripped == "memcpy(_h5_fp.st, g_st, sizeof _h5_fp.st);":
            line = line.replace("memcpy(_h5_fp.st, g_st, sizeof _h5_fp.st);", "memset(_h5_fp.st, 0, sizeof _h5_fp.st);")
        elif "H5_LF_CANONICAL" not in body and stripped == "memcpy(_h5_fp.i64, g_st_i64, sizeof _h5_fp.i64);":
            line = line.replace("memcpy(_h5_fp.i64, g_st_i64, sizeof _h5_fp.i64);", "memset(_h5_fp.i64, 0, sizeof _h5_fp.i64);")
        elif stripped in ("memcpy(g_st, _h5_fp.st, sizeof _h5_fp.st);", "memcpy(g_st_i64, _h5_fp.i64, sizeof _h5_fp.i64);",
                          "g_fp_top = _h5_fp.top;"):
            seen_commit += 1
            if stripped == "g_fp_top = _h5_fp.top;":
                # The private top is the machine depth (tags index by it); commit it.
                out.append(line.rstrip())
            continue
        for word in FORBIDDEN + ("goto ", "RECOMP_BACKEDGE", "RECOMP_CALL_P", "RECOMP_EXIT"):
            if word in line:
                raise SystemExit(f"particle_native_gen: the block is not call-free straight-line code: {line.strip()}")
        if line.startswith("        "):
            line = line[4:]
        out.append(line.rstrip())
    if seen_commit != 3:
        raise SystemExit("particle_native_gen: the block's commit is not the expected three lines")
    head = out.index("    GS_MASKS();") + 1
    body_lines, counts = forward_slots(out[head:])
    out = out[:head] + body_lines
    out[0] += (f"\n/* {counts['forwarded']} loads of the block's own stack slots read the stored value"
               f" ({counts['f']} float and {counts['d']} dword stores kept; forward_slots) */")
    out += ["    pl_r->eax = l_eax; pl_r->ecx = l_ecx; pl_r->edx = l_edx; pl_r->ebx = l_ebx;",
            "    pl_r->esp = l_esp; pl_r->ebp = l_ebp; pl_r->esi = l_esi; pl_r->edi = l_edi;",
            "    (void)_cf; (void)_flag_k; (void)_flag_a; (void)_flag_b;", "}"]
    return "\n".join(out) + "\n" + BLOCK_WRAPPER


# The guest addresses of the converted code: every literal of the code (not of a comment, which keeps the
# original's disassembly) inside the image is one of the relocated operands of the machine code it comes from,
# written as PL_VA_<address>; anything else in the image's range stops the generator, and so does a relocated
# operand that no literal shows.
HEX_LITERAL = re.compile(r"\b0x([0-9A-Fa-f]+)([uU]?[lL]{0,2})\b")
COMMENT = re.compile(r"/\*.*?\*/")


def name_addresses(text, relocated, toe, where):
    used = set()

    def literal(match):
        value = int(match[1], 16)
        if not toe.in_image(value):
            return match[0]
        if value not in relocated:
            raise SystemExit(f"particle_native_gen: {where}: {match[0]} lies in the image but is no relocated operand")
        if match[2]:
            raise SystemExit(f"particle_native_gen: {where}: an address literal with a suffix: {match[0]}")
        used.add(value)
        return f"PL_VA_{value:08X}"

    out = []
    for line in text.split("\n"):
        pieces, at = [], 0
        for comment in COMMENT.finditer(line):
            pieces += [HEX_LITERAL.sub(literal, line[at:comment.start()]), comment[0]]
            at = comment.end()
        rest = line[at:]
        if "/*" in rest or "*/" in rest:
            raise SystemExit(f"particle_native_gen: {where}: a comment across lines: {line.strip()}")
        out.append("".join(pieces) + HEX_LITERAL.sub(literal, rest))
    if relocated - used:
        raise SystemExit(f"particle_native_gen: {where}: relocated operands without a literal: "
                         + ", ".join(f"{v:08X}" for v in sorted(relocated - used)))
    return "\n".join(out), used


def kernel_names():
    """particle_native.c's definitions of the PL_VA_ names: {address: value}."""
    text = KERNEL.read_text(encoding="utf-8")
    return {name: value.upper() for name, value in
            re.findall(r"^#define PL_VA_([0-9A-F]{8}) 0x([0-9A-Fa-f]{8})\b", text, re.M)}


def check_kernel_names(names):
    defined = kernel_names()
    wanted = {f"{value:08X}" for value in names}
    problems = [f"PL_VA_{name} is not defined" for name in sorted(wanted - set(defined))]
    problems += [f"PL_VA_{name} is defined but unused" for name in sorted(set(defined) - wanted)]
    problems += [f"PL_VA_{name} is defined as 0x{value}" for name, value in sorted(defined.items()) if value != name]
    if problems:
        raise SystemExit("particle_native_gen: particle_native.c: " + "; ".join(problems))


def kernel_addresses():
    """The 8-digit addresses particle_native.c's code uses in a legacy build."""
    from code_identity import host_addresses
    return host_addresses(KERNEL)


def check_contract(edition, proof):
    """config/<edition>.patches.json maps exactly the addresses particle_native.c relies on, each to its proven
    counterpart; an in-image literal of the kernel outside the proof must be a known non-address."""
    from code_identity import check_contract as check
    return check(edition, KERNEL_RELATIVE, kernel_addresses(), proof["map"], NOT_ADDRESSES, "particle_native_gen")


HEADER = """/* Generated by tools/particle_native_gen.py from the production bodies of Tribes of the East's particle
 * key-curve samplers and of the billboard block of the particle geometry builder 0x00BF4E80; do not edit.
 * Included by particle_native.c only.
 * Production bodies (SHA-256/64 of override_source's text): %s
 * pl_XXXXXXXX(regs) is the body of sub_XXXXXXXX with local registers; the arguments are on the guest stack at
 * regs->esp + 4.., as the original's pushes leave them. The caller defines struct pn_be (the local back-edge
 * counter of its loop) and pn_edge_l(be, esp).
 * Guest addresses are the names PL_VA_<ToE address>, defined by particle_native.c, where Heroes V 1.6 and
 * Hammers of Fate 2.1 have their own addresses (the same machine code: the generator's prove()); names, labels
 * and comments stay Tribes of the East's. Named:
 * %s */

/* The caller's registers as the original's call publishes them (EAX ECX EDX ESP) and as the body's exit
 * publishes them back, and the caller's back-edge counter. The callee-saved four start at 0: every body
 * pushes one before it uses it. */
typedef struct { uint32_t eax, ecx, edx, esp; struct pn_be *be; } pl_regs;
typedef struct { uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi; } pl_regs8;

/* RECOMP_EXIT_P(m): the registers of the mask go back to the caller. */
#define PL_EXIT(m) do { if ((m) & 0x01u) pl_r->eax = l_eax; if ((m) & 0x02u) pl_r->ecx = l_ecx; \\
    if ((m) & 0x04u) pl_r->edx = l_edx; if ((m) & 0x10u) pl_r->esp = l_esp; \\
    (void)l_ebx; (void)l_esi; (void)l_edi; (void)l_ebp; (void)_cf; (void)_df; (void)_flag_k; (void)_flag_a; \\
    (void)_flag_b; (void)_itail_tgt; } while (0)
/* RECOMP_CALL_P(f, 0x17, 0x17, 0, ..) between converted bodies: the return slot, EAX ECX EDX ESP across, the
 * callee's copy for the same control word (gs_chop). */
#define PL_CALL(f) do { PUSH32(l_esp, RECOMP_RETADDR); pl_regs _pl_c = {l_eax, l_ecx, l_edx, l_esp, pl_r->be}; f(&_pl_c, gs_chop); \\
    l_eax = _pl_c.eax; l_ecx = _pl_c.ecx; l_edx = _pl_c.edx; l_esp = _pl_c.esp; } while (0)

/* The x87 model's rounding masks, read once per function: only fldcw changes them and none of this code has
 * one. gs_pc/gs_f32 are recomp_types.h's fp_pc_round/fp_f32_round with the globals replaced by these copies.
 * Every body comes in two copies (pl_X_k with gs_chop 1 or 0): the caller's pn_be (the block: its argument)
 * says whether the control word chops to 24 bits (H5's 0x0C7F: both masks ~0x1FFFFFFF and the rounding field
 * 3, pn_chops in particle_native.c). That copy has the masks as constants, no test for a zero mask and no
 * dispatch on the rounding field in fp_to_int; the other copy is the general model. */
#define GS_CHOP_MASK (~0x1FFFFFFFull)
#define GS_MASKS() const uint64_t gs_round_mask = gs_chop ? GS_CHOP_MASK : g_fp_round_mask, \\
    gs_store_mask = gs_chop ? GS_CHOP_MASK : g_fp_store_mask
static inline double gs_pc(double v, uint64_t mask, int chop)
{
    if (!chop && __builtin_expect(!mask, 0)) return fp_round24(v, (unsigned)g_fpu_cw >> 10);
    return fp_bits_and(v, mask);
}
static inline float gs_f32(double v, uint64_t mask, int chop)
{
    if (!chop && __builtin_expect(!mask, 0)) return (float)fp_round24(v, (unsigned)g_fpu_cw >> 10);
    return (float)fp_bits_and(v, mask);
}
#undef fp_pc
#undef fp_f32
#undef fp_to_int
#define fp_pc(v) gs_pc((v), gs_round_mask, gs_chop)
#define fp_f32(v) gs_f32((v), gs_store_mask, gs_chop)
#define fp_to_int(v) fp_round_i32((v), gs_chop ? (uint16_t)0x0C00u : _fpu_cw)

/* tools/lift32_math_cache.py NEW_HELPERS, the production tag-aware cache. */
%s
"""

FOOTER = """
/* recomp_types.h's rounding again for the includer */
#undef fp_pc
#undef fp_f32
#undef fp_to_int
#define fp_pc(v) fp_pc_round(v)
#define fp_f32(v) fp_f32_round(v)
#define fp_to_int(v) fp_round_i32((v), _fpu_cw)
#undef PL_EXIT
#undef PL_CALL
"""


def generate():
    """(the include's text, the guest addresses it names)"""
    sys.path.insert(0, str(ROOT / "tools"))
    texts = production_sources()
    toe = image("toe")
    pins = {}
    parts = []
    known = set()
    names = set()
    for address, role in LEAVES:
        unit, body = body_of(texts, address)
        pins[address] = digest(body)
        start = int(address, 16)
        text, used = name_addresses(convert_leaf(address, body, known),
                                    toe.relocated_values(start, start + toe.sizes[start]), toe, "sub_" + address)
        parts.append(f"/* sub_{address} ({unit}): {role} */\n" + text)
        names |= used
        known.add(address)
    unit, builder_body = body_of(texts, BUILDER)
    pins[BUILDER] = digest(builder_body)
    text, used = name_addresses(convert_region(builder_body),
                                toe.relocated_values(int(REGION[0], 16), int(REGION[1], 16)), toe, "the block")
    parts.append(text)
    names |= used
    pinned = ", ".join(f"sub_{a} {d}" for a, d in pins.items())
    listed = " ".join(f"{value:08X}" for value in sorted(names))
    from lift32_math_cache import NEW_HELPERS
    return HEADER % (pinned, listed, NEW_HELPERS) + "\n".join(parts) + FOOTER, names


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--map", choices=LEGACY, help="print the edition's proven address map (JSON)")
    args = parser.parse_args()
    sys.path.insert(0, str(ROOT / "tools"))
    if args.map:
        proof = prove(args.map)
        proof["kernel"] = {a: proof["map"][a] for a in sorted(kernel_addresses()) if a in proof["map"]}
        print(json.dumps(proof, indent=2))
        return 0
    text, names = generate()
    if args.check:
        current = OUT.read_text(encoding="utf-8") if OUT.exists() else ""
        if current.replace("\r\n", "\n") != text:
            print("particle_native_gen: android/host/particle_leaves.inc is stale; run tools/particle_native_gen.py")
            return 1
        check_kernel_names(names)
        print(f"particle_leaves.inc up to date; particle_native.c defines its {len(names)} PL_VA_ names")
        for edition in LEGACY:
            try:
                proof = prove(edition)
            except Mismatch as error:
                print(f"particle_native_gen: {edition}: not ToE's machine code: {error}")
                return 1
            relied = check_contract(edition, proof)
            other = sum(1 for verdict in proof["guest"].values() if verdict != "identical")
            print(f"{edition}: builder and {len(LEAVES)} converted functions identical to ToE's, {len(proof['map'])} "
                  f"addresses proven ({other} guest callee of other code, by design); config/{edition}.patches.json "
                  f"maps particle_native.c's {len(relied)} addresses as proven")
        return 0
    check_kernel_names(names)
    OUT.write_text(text, encoding="utf-8", newline="\n")
    print(f"wrote {OUT} ({len(text.splitlines())} lines, {len(LEAVES)} bodies and the billboard block, "
          f"{len(names)} guest addresses named)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
