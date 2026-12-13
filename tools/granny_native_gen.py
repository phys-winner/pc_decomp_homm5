"""Generate android/host/granny_samplers.inc: granny2.dll 2.5.0.5's B-spline samplers (Tribes of the East) as
static C functions for android/host/granny_native.c.

Each function is the production body of the sampler (tools/build_android.py:override_source: x87 locals or
the FPU cache, separate guest memory) with only its frame changed: the eight registers are locals (esp the
argument, the rest start at 0), the entry, exit and x87 checks go, and an FPU-cache body starts from an empty
cache and commits only the x87 depth back, a canonical-spill body its full cache (a cdecl sampler starts and ends with an empty x87 stack; what the original
leaves in the inactive slots is never read). The arithmetic, its x87 rounding, every guest load and store
and the stack temporaries are the original's statements, unchanged. The callers write the four cdecl
arguments (ti, pi, t, result) at esp+4..esp+16 as the original's call does.

    python -X utf8 tools/granny_native_gen.py [--check]

--check compares the file with a fresh conversion (tests/test_granny_native.py runs it) so that a change of
the generator or of the production transforms cannot leave a stale copy behind."""
import argparse
import hashlib
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "android/host/granny_samplers.inc"

# (address, degree, dimension, normalized) of the tables 0x50056648 (plain) and 0x500566E8 (normalized):
# entry [dimension + 10 * degree]; degree 0 shares the plain functions.
SAMPLERS = [
    ("50011120", 0, 1, False), ("50011130", 0, 2, False), ("50011150", 0, 3, False), ("50011170", 0, 4, False),
    ("50011190", 0, 9, False), ("500111D0", 1, 1, False), ("50011210", 1, 2, False), ("50011250", 1, 3, False),
    ("50011330", 1, 4, False), ("50011440", 1, 9, False), ("500114F0", 2, 1, False), ("50011580", 2, 2, False),
    ("50011620", 2, 3, False), ("500117C0", 2, 4, False), ("500119B0", 2, 9, False), ("50011AF0", 3, 1, False),
    ("50011C10", 3, 2, False), ("50011D70", 3, 3, False), ("500120B0", 3, 4, False), ("50012440", 3, 9, False),
    ("500112A0", 1, 3, True), ("50011390", 1, 4, True), ("500116D0", 2, 3, True), ("50011890", 2, 4, True),
    ("50011EF0", 3, 3, True), ("50012250", 3, 4, True),
]


def production_sources():
    sys.path.insert(0, str(ROOT / "tools"))
    import build_android as builder
    from editions import generated_root
    builder.configure_edition("toe")
    builder.PGO_USE = True
    builder.OUT = ROOT / "build/granny-native-gen"
    texts = {}
    for path in sorted((generated_root("toe") / "granny2-x86").glob("granny2_*.c")):
        raw = path.read_text(encoding="utf-8", errors="replace")
        if not any(f"void sub_{a}(void) {{" in raw for a, *_ in SAMPLERS):
            continue
        prepared, _ = builder.override_source(path, local_xmm=True)
        texts[path.name] = prepared.read_bytes().replace(b"\r\n", b"\n").decode("utf-8")
    return texts


def body_of(texts, address):
    for name, text in texts.items():
        start = text.find(f"void sub_{address}(void) {{")
        if start < 0:
            continue
        end = text.index("\n}\n", start) + 3
        # the memory macro in force for this body (separate guest memory) and the FPU cache helpers
        head = text[:start]
        mem = head.rfind("#define RECOMP_MEM_ADDR(va)")
        mem_line = head[mem:head.index("\n", mem)] if mem >= 0 else ""
        return name, text[start:end], mem_line
    raise SystemExit(f"granny_native_gen: sub_{address} not found in the production sources")


DROP = (
    re.compile(r"^\s*RECOMP_ENTER\(0x[0-9A-F]+u\);\s*$"),
    re.compile(r"^\s*X87_CHECK_ENTER\(\);\s*$"),
    re.compile(r"^\s*RECOMP_EXIT_P\(0x[0-9A-F]+u\);\s*$"),
    re.compile(r"^\s*/\* H5_FPU_CACHED_COMMIT \*/\s*$"),
    re.compile(r"^L_[0-9A-F]+:\s*$"),
)
# The cache's closing commit. A body without canonical spills drops the st/i64 copies (it starts from an
# empty cache and is net zero), but the depth write-back always stays: an H5_LF_CANONICAL spill stores an
# intermediate _h5_fp.top into g_fp_top, and without the final write-back every call left g_fp_top one
# slot too deep (2026-12-14: depth drifted into the millions, msvcr71 fprem trapped in all 3 engines).
COMMIT_COPIES = (
    re.compile(r"^\s*memcpy\(g_st, _h5_fp\.st, sizeof _h5_fp\.st\);\s*$"),
    re.compile(r"^\s*memcpy\(g_st_i64, _h5_fp\.i64, sizeof _h5_fp\.i64\);\s*$"),
)


def convert(address, body):
    lines = body.split("\n")
    assert lines[0] == f"void sub_{address}(void) {{", lines[0]
    # A canonical wrapper spills the private cache onto the live window, runs
    # the helper, then reloads. Zeroing that cache (or its reload) would
    # replace the stack the helper reads. An old cache that never touches the
    # window still starts empty: it pushes everything it reads and is net zero.
    canonical = any("H5_LF_CANONICAL" in line for line in lines)
    out = [f"static void gs_{address}(uint32_t entry_esp)", "{"]
    for line in lines[1:]:
        if any(p.match(line) for p in DROP):
            continue
        if not canonical and any(p.match(line) for p in COMMIT_COPIES):
            continue
        if "RECOMP_CALL" in line or "RECOMP_ICALL" in line or "RECOMP_TAIL" in line or "goto " in line \
                or "RECOMP_BACKEDGE" in line or "X87_GPUSH" in line:
            raise SystemExit(f"granny_native_gen: sub_{address} is not a straight-line leaf: {line.strip()}")
        stripped = line.strip()
        if stripped == "RECOMP_REGS_LOCALS":
            line = ("    uint32_t l_eax = 0, l_ecx = 0, l_edx = 0, l_ebx = 0, l_esp = entry_esp, l_esi = 0, l_edi = 0, "
                    "l_ebp = 0;\n    GS_MASKS();")
        elif not canonical and stripped == "memcpy(_h5_fp.st, g_st, sizeof _h5_fp.st);":
            line = line.replace("memcpy(_h5_fp.st, g_st, sizeof _h5_fp.st);", "memset(_h5_fp.st, 0, sizeof _h5_fp.st);")
        elif not canonical and stripped == "memcpy(_h5_fp.i64, g_st_i64, sizeof _h5_fp.i64);":
            line = line.replace("memcpy(_h5_fp.i64, g_st_i64, sizeof _h5_fp.i64);",
                                "memset(_h5_fp.i64, 0, sizeof _h5_fp.i64);")
        line = re.sub(r"X87_CHECK_EXIT\([^;]*\);\s*", "", line)
        line = re.sub(r"\{ RECOMP_EXIT_P\(0x[0-9A-F]+u\); return; \}", "{ GS_UNUSED_LOCALS(); return; }", line)
        line = re.sub(r"\s*/\* 0x[0-9A-F]+: ", " /* ", line)
        # Replayed bodies keep fp_push of a memory operand, fld st(i), fp_pop,
        # fp_occupy and lift32_* exactly, including an H5_LF_CANONICAL spill.
        out.append(line.rstrip())
    while out and not out[-1].strip():
        out.pop()
    assert out[-1] == "}", out[-1]
    return "\n".join(out) + "\n"


HEADER = """/* Generated by tools/granny_native_gen.py from the production bodies of granny2.dll 2.5.0.5's B-spline
 * samplers (Tribes of the East); do not edit. Included by granny_native.c only.
 * Production inputs: %s
 * Each gs_XXXXXXXX(esp) is the body of sub_XXXXXXXX with local registers; arguments at esp+4..esp+16. */
#define GS_UNUSED_LOCALS() ((void)l_eax, (void)l_ecx, (void)l_edx, (void)l_ebx, (void)l_esp, (void)l_esi, \\
    (void)l_edi, (void)l_ebp, (void)_cf, (void)_df, (void)_flag_k, (void)_flag_a, (void)_flag_b, (void)_itail_tgt)

/* The x87 model's rounding masks, read once per function: only fldcw changes them and none of this code has
 * one. gs_pc/gs_f32 are recomp_types.h's fp_pc_round/fp_f32_round with the globals replaced by these copies. */
#define GS_MASKS() const uint64_t gs_round_mask = g_fp_round_mask, gs_store_mask = g_fp_store_mask
static inline double gs_pc(double v, uint64_t mask)
{
    if (__builtin_expect(!mask, 0)) return fp_round24(v, (unsigned)g_fpu_cw >> 10);
    return fp_bits_and(v, mask);
}
static inline float gs_f32(double v, uint64_t mask)
{
    if (__builtin_expect(!mask, 0)) return (float)fp_round24(v, (unsigned)g_fpu_cw >> 10);
    return (float)fp_bits_and(v, mask);
}
#undef fp_pc
#undef fp_f32
#define fp_pc(v) gs_pc((v), gs_round_mask)
#define fp_f32(v) gs_f32((v), gs_store_mask)

/* tools/fpu_cache.py's helpers, as the production sources define them (tags/bias as fp_push/fp_pop, 2026-12-14) */
typedef struct {
    double st[8];
    int64_t i64[8];
    int top;
} h5_fpu_cache;
static inline void h5_fpu_cache_push(h5_fpu_cache *f, double value) {
    f->st[7] = f->st[6]; f->i64[7] = f->i64[6];
    f->st[6] = f->st[5]; f->i64[6] = f->i64[5];
    f->st[5] = f->st[4]; f->i64[5] = f->i64[4];
    f->st[4] = f->st[3]; f->i64[4] = f->i64[3];
    f->st[3] = f->st[2]; f->i64[3] = f->i64[2];
    f->st[2] = f->st[1]; f->i64[2] = f->i64[1];
    f->st[1] = f->st[0]; f->i64[1] = f->i64[0];
    f->st[0] = value; f->i64[0] = 0; ++f->top;
    lift32_stack_push_tag(&f->top);
}
static inline double h5_fpu_cache_pop(h5_fpu_cache *f) {
    double value = f->st[0];
    int64_t shadow=f->i64[0];
    unsigned empty=lift32_stack_pop_tag(&f->top);
    f->st[0] = f->st[1]; f->i64[0] = f->i64[1];
    f->st[1] = f->st[2]; f->i64[1] = f->i64[2];
    f->st[2] = f->st[3]; f->i64[2] = f->i64[3];
    f->st[3] = f->st[4]; f->i64[3] = f->i64[4];
    f->st[4] = f->st[5]; f->i64[4] = f->i64[5];
    f->st[5] = f->st[6]; f->i64[5] = f->i64[6];
    f->st[6] = f->st[7]; f->i64[6] = f->i64[7];
    f->st[7] = value; f->i64[7] = shadow; --f->top;
    if(empty) ++f->top;
    return value;
}
static inline void h5_fpu_cache_xch(h5_fpu_cache *f, int i) {
    double value = f->st[0]; f->st[0] = f->st[i]; f->st[i] = value;
    int64_t shadow = f->i64[0]; f->i64[0] = f->i64[i]; f->i64[i] = shadow;
    /* Match fp_xch: logical slots swap, physical tags stay put, C1 clears. */
    lift32_clear_c1();
}

"""


def generate():
    texts = production_sources()
    parts, inputs = [], {}
    mem_lines = set()
    for address, degree, dimension, normalized in SAMPLERS:
        name, body, mem_line = body_of(texts, address)
        inputs[name] = hashlib.sha256(texts[name].encode()).hexdigest()[:16]
        mem_lines.add(mem_line)
        kind = "normalized" if normalized else "plain"
        parts.append(f"/* sub_{address}: degree {degree}, dimension {dimension}, {kind} */\n" + convert(address, body))
    # The bodies differ only in the aliasing hint of their memory macro (separate guest memory or the plain
    # guest pointer): the same addresses either way. The include uses the host's RECOMP_GUEST_PTR for all.
    table = ["/* The converted samplers by address (the tables hold addresses; 0 when the address is unknown). */",
             "typedef void (*gs_sampler_fn)(uint32_t);",
             "static gs_sampler_fn gs_sampler(uint32_t address)", "{", "    switch (address) {"]
    for address, *_ in SAMPLERS:
        table.append(f"    case 0x{address}u: return gs_{address};")
    table += ["    default: return 0;", "    }", "}", "",
              "/* recomp_types.h's rounding again for the includer (which can switch to the copies the same way) */",
              "#undef fp_pc", "#undef fp_f32", "#define fp_pc(v) fp_pc_round(v)", "#define fp_f32(v) fp_f32_round(v)", ""]
    inputs_text = ", ".join(f"{k} {v}" for k, v in sorted(inputs.items()))
    return (HEADER % inputs_text) + "\n".join(parts) + "\n" + "\n".join(table)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    text = generate()
    if args.check:
        current = OUT.read_text(encoding="utf-8") if OUT.exists() else ""
        if current.replace("\r\n", "\n") != text:
            print("granny_native_gen: android/host/granny_samplers.inc is stale; run tools/granny_native_gen.py")
            return 1
        print("granny_samplers.inc up to date")
        return 0
    OUT.write_text(text, encoding="utf-8", newline="\n")
    print(f"wrote {OUT} ({len(text.splitlines())} lines, {len(SAMPLERS)} samplers)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
