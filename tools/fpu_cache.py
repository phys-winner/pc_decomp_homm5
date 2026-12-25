"""Cache sampled call-free x87 blocks without changing their operations.

The exact baseline text is pinned so a changed generator cannot silently apply a
stale region transform. Runtime helpers and other functions remain untouched.
"""
import hashlib
import re
from pathlib import Path

def unwrap_lf_canonical(text):
    """Drop H5_LF_CANONICAL spill/reload wrappers. The inner operation is the pinned op."""
    from lift32_math_cache import RELOAD, SPILL
    pattern = re.compile(r"\{ /\* H5_LF_CANONICAL \*/ " + re.escape(SPILL) + r" (.*?) "
                         + re.escape(RELOAD) + r" \}")
    previous = None
    while previous != text:
        previous = text
        text = pattern.sub(r"\1", text)
    return text


def lean_source(text):
    """Use the pinned private stack when the product has no physical tag model.

    Only recognised canonical wrappers are removed; unknown wrappers fail closed.
    The operation order, double rounding and integer shadows remain unchanged.
    """
    from lift32_math_cache import RELOAD, SPILL, cached
    pattern = re.compile(r"\{ /\* H5_LF_CANONICAL \*/ " + re.escape(SPILL)
                         + r" " + re.escape(_FPU_BARRIER) + r" (.*?) "
                         + re.escape(_FPU_BARRIER) + r" " + re.escape(RELOAD) + r" \}")
    def private(match):
        code = cached(match[1])
        code = re.sub(r"\bfp_occupy\([0-7]\)", "((void)0)", code)
        code = code.replace("lift32_status()", "lift32_status_depth(_h5_fp.top)")
        return code
    text = pattern.sub(private, text)
    if "H5_LF_CANONICAL" in text:
        raise ValueError("unrecognised canonical x87 cache wrapper")
    return text


_FPU_BARRIER = '__asm__ __volatile__("" ::: "memory");'


def recover_fp_ops(region):
    """Canonical spills and cache renames back to the fp_* form the pins hash."""
    region = unwrap_lf_canonical(region)
    region = region.replace(" " + _FPU_BARRIER, "")
    # Depth syncs around fnstsw/fstp-tag are not part of the pinned operation.
    region = region.replace("g_fp_top = _h5_fp.top; ", "")
    region = region.replace(" _h5_fp.top = g_fp_top;", "")
    return (region.replace("_h5_fp.st", "_st").replace("_h5_fp.i64", "g_st_i64")
            .replace("h5_fpu_cache_push(&_h5_fp, ", "fp_push(")
            .replace("h5_fpu_cache_pop(&_h5_fp)", "fp_pop()")
            .replace("h5_fpu_cache_xch(&_h5_fp, ", "fp_xch("))


def _cache_helpers_intact(source):
    """Pinned helpers may be absent (a stripped replay inserts them). A rewrite is rejected."""
    found = source.count(HELPERS)
    if found == 1:
        return True
    return found == 0 and "/* H5_FPU_CACHE_HELPERS:" not in source


def _norm_helper_intact(source):
    found = source.count(NORM_GUARD_HELPER)
    if found == 1:
        return True
    return found == 0 and "h5_bounded_norm_inputs" not in source


def _accept_installed(existing, replacement, message):
    """Keep an encoded block. A canonical-spill copy is rewritten once; any
    other edit of an installed block is rejected."""
    if existing == replacement:
        return replacement
    # A private-stack install (ops renamed onto _h5_fp) is rewritten once.
    # A canonical block is rewritten only when its operations still match.
    # A mutated spill or operation (g_fp_top_BAD, a changed fp_push) raises.
    # Canonical-spill, older private and hybrid installs are rewritten once
    # when their recovered operations equal the pinned ones.
    if recover_fp_ops(existing) == recover_fp_ops(replacement):
        return replacement
    raise ValueError(message)


# Ops that read or write the machine depth/tag view (g_fp_top through
# fp_occupy, fnstsw/FIST status through lift32_top) run on g_st behind a spill.
_DEPTH_VIEW_OP = re.compile(r"\b(?:fp_occupy|g_fp_top|_fp_top|g_st\[|lift32_(?:status|fist_status|tags|top)|fp_(?!push\(|pop\(|xch\(|to_int\()\w+\()")


def _encode_cache_operations(region):
    """Hybrid encoding (2026-12-14). Stack-only ops (fp_push/fp_pop/fp_xch,
    _st/g_st_i64 cells, fp_to_int, shadow sign) run on the private
    _h5_fp copy; the cache helpers keep the same tag/bias/popped-slot effects as
    fp_push_impl/fp_pop_impl. Ops that see the machine depth view are spilled.
    NaN payload choice for two NaN operands is the C compiler's in both the
    lifted original and the cache (commuted fadd/fmul), not an x87 rule, so
    the spill buys no extra exactness there; see research/fpu-cache-nan.md."""
    from lift32_math_cache import RELOAD, SPILL, cached
    out = []
    for line in region.splitlines(keepends=True):
        newline = "\n" if line.endswith("\n") else ""
        body = line[:-1] if newline else line
        opens = body.count("{") - body.count("}")
        if (body.strip() and opens == 0 and "H5_LF_CANONICAL" not in body
                and re.search(r"\b(?:fp_|_st\[|g_st_i64\[|lift32_(?:status|fist_status|shadow_sign|tags)\b)", body)):
            indent = body[:len(body) - len(body.lstrip())]
            if _DEPTH_VIEW_OP.search(body):
                body = (indent + "{ /* H5_LF_CANONICAL */ " + SPILL + " " + _FPU_BARRIER + " "
                        + body.lstrip() + " " + _FPU_BARRIER + " " + RELOAD + " }")
            else:
                body = cached(body)
        out.append(body + newline)
    return "".join(out)

SYMBOL = "void sub_00BF4E80(void) {"
ENTRY = "L_00BF59AC:\n"
END_ADDRESS = "/* 0x00BF5D24:"
BASELINE_SHA256 = "b852a12dbb9d8589c344ee53213fc783af3e88395224ef26171372f711f2f293"
BEGIN = "    { /* H5_FPU_CACHE_BEGIN 00BF59AC..00BF5D24 */\n"
BODY = "        /* H5_FPU_CACHED_BODY */\n"
COMMIT = "        /* H5_FPU_CACHED_COMMIT */\n"
END = "    } /* H5_FPU_CACHE_END */\n"
GRANNY_SYMBOL = "void sub_50011890(void) {"
GRANNY_ENTRY = "L_50011890:\n"
# 2026-12-14: patch-lfb fdivp st(i) lowering (0x500118C1) changed this pinned block.
GRANNY_BASELINE_SHA256 = "44785f765ff46f4cb1a7753c3dbc42a429c01e87bc028b64cc10352fbaa9f5d1"
GRANNY_BEGIN = "    { /* H5_FPU_CACHE_BEGIN 50011890..500119A0 */\n"
GRANNY_END = "    } /* H5_FPU_CACHE_END 50011890 */\n"
MATRIX_SYMBOL = "void sub_007CC7C0(void) {"
MATRIX_ENTRY = "L_007CC7C0:\n"
MATRIX_BASELINE_SHA256 = "d3182290997e5904af1afb0df7331cb042094a1f976ce32b9accc599f76f5063"
MATRIX_BEGIN = "    { /* H5_FPU_CACHE_BEGIN 007CC7C0..007CC9C8 */\n"
MATRIX_END = "    } /* H5_FPU_CACHE_END 007CC7C0 */\n"
INVERSE_SYMBOL = "void sub_00CF60A0(void) {"
INVERSE_ENTRY = "L_00CF60A0:\n"
INVERSE_BASELINE_SHA256 = "d4b4b7d65a017e7fe16db40ca5b56fb91e7e48d654af36dc5fe28b9adfabc5ae"
INVERSE_BEGIN = "    { /* H5_FPU_CACHE_BEGIN 00CF60A0..00CF642E */\n"
INVERSE_END = "    } /* H5_FPU_CACHE_END 00CF60A0 */\n"
_GRANNY = (GRANNY_SYMBOL, GRANNY_ENTRY, "    RECOMP_FLAGS_OUT();", GRANNY_BASELINE_SHA256, GRANNY_BEGIN, GRANNY_END)
_MATRIX = (MATRIX_SYMBOL, MATRIX_ENTRY, "    RECOMP_FLAGS_OUT();", MATRIX_BASELINE_SHA256, MATRIX_BEGIN, MATRIX_END)
_INVERSE = (INVERSE_SYMBOL, INVERSE_ENTRY, "    RECOMP_FLAGS_OUT();", INVERSE_BASELINE_SHA256, INVERSE_BEGIN, INVERSE_END)
AFFINE_SYMBOL = "void sub_00465940(void) {"
AFFINE_ENTRY = "L_00465940:\n"
AFFINE_BASELINE_SHA256 = "eef738ac9360d51a50a03bae7146eadcc91be134527d5851a8e0f36973f7f6c3"
AFFINE_BEGIN = "    { /* H5_FPU_CACHE_BEGIN 00465940..00465996 */\n"
AFFINE_END = "    } /* H5_FPU_CACHE_END 00465940 */\n"
_AFFINE = (AFFINE_SYMBOL, AFFINE_ENTRY, "    RECOMP_FLAGS_OUT();", AFFINE_BASELINE_SHA256, AFFINE_BEGIN, AFFINE_END)
POSE_SYMBOL = "void sub_50028B90(void) {"
# The previous three scopes are retained only to validate/recover B1 sources
# before applying the larger C1 scope. A fresh lift has none of these markers.
POSE_REGIONS = {
    "load4": {"start": "L_50028CA8:\n", "stop": "    fp_push(_st[2]); /* 0x50028CB4:",
              "sha256": "cc564256d07828726c244c0098e3497250bd9a88ae3f98f76db403570d7260f0",
              "begin": "    { /* H5_FPU_CACHE_BEGIN 50028CA8..50028CB4 */\n",
              "end": "    } /* H5_FPU_CACHE_END 50028CA8 */\n"},
    "approx": {"start": "L_50028CF8:\n", "stop": "L_50028D1A:\n",
               "sha256": "1c55d4e6c77dfac4c1631b950bec249c91b6cda56d34dbdf29d0c612dbc96b7a",
               "begin": "    { /* H5_FPU_CACHE_BEGIN 50028CF8..50028D1A */\n",
               "end": "    } /* H5_FPU_CACHE_END 50028CF8 */\n"},
    "scale4": {"start": "L_50028D1A:\n", "stop": "    goto L_50028D61;",
               "sha256": "51f189d117a54e4ce712134db9eae97579516306e302efe6f784d4b6718ed307",
               "begin": "    { /* H5_FPU_CACHE_BEGIN 50028D1A..50028D38 */\n",
               "end": "    } /* H5_FPU_CACHE_END 50028D1A */\n"},
}
POSE_CFG_ENTRY = "L_50028C34:\n"
POSE_CFG_STOP = "L_50028D3A:\n"
POSE_CFG_BASELINE_SHA256 = "44562aebf1167d5f80b3bb70909955da0230f7d4a2e52dbe64a044f21e526217"
POSE_CFG_BEGIN = "    { /* H5_FPU_CACHE_BEGIN 50028C34..50028D38 */\n"
POSE_CFG_BODY = "        /* H5_POSE_CFG_BODY */\n"
POSE_CFG_END = "    } /* H5_FPU_CACHE_END 50028C34 */\n"
_POSE_INIT = ("        memcpy(_h5_fp.st, g_st, sizeof _h5_fp.st);\n"
              "        memcpy(_h5_fp.i64, g_st_i64, sizeof _h5_fp.i64);\n"
              "        _h5_fp.top = g_fp_top;\n")
_POSE_COMMIT = ("        memcpy(g_st, _h5_fp.st, sizeof _h5_fp.st);\n"
                "        memcpy(g_st_i64, _h5_fp.i64, sizeof _h5_fp.i64);\n"
                "        g_fp_top = _h5_fp.top;\n")
THREE_BLOCK_SPECS = {
    "search127c1": {"source":"generated/granny2-x86/granny2_0004.c", "symbol":"void sub_500127B0(void) {",
                    "start":"L_500127C1:\n", "stop":"/* 0x500127D6:",
                    "digest":"1b982786831760a51865a44a1b16ccdefdebe7d24b228b9a0beaf509fd709ffe",
                    "begin":"    { /* H5_FPU_CACHE_BEGIN 500127C1..500127D4 */\n",
                    "end":"    } /* H5_FPU_CACHE_END 500127C1 */\n"},
    "search127ea": {"source":"generated/granny2-x86/granny2_0004.c", "symbol":"void sub_500127B0(void) {",
                    "start":"L_500127EA:\n", "stop":"/* 0x500127F4:",
                    "digest":"3999eb61a432ba83baf3c9c834e2c2ddefa8c87ddfe4dfe310fb7dd1483778b3",
                    "begin":"    { /* H5_FPU_CACHE_BEGIN 500127EA..500127F2 */\n",
                    "end":"    } /* H5_FPU_CACHE_END 500127EA */\n"},
    "projectc866f7": {"source":"generated/game-x86/game_0664.c", "symbol":"void sub_00C86660(void) {",
                      "start":"/* 0x00C866F7:", "stop":"/* 0x00C86775:",
                      "digest":"e958ae32e22bb000f95998d08542de55a4bc6c27c2f6b754f8cc485bf0da1eb9",
                      "begin":"    { /* H5_FPU_CACHE_BEGIN 00C866F7..00C86773 */\n",
                      "end":"    } /* H5_FPU_CACHE_END 00C866F7 */\n"},
    "edgec867e9": {"source":"generated/game-x86/game_0664.c", "symbol":"void sub_00C86660(void) {",
                   "start":"/* 0x00C867E9:", "stop":"/* 0x00C86810:",
                   "digest":"ff302c33c8fc605c59eb17516a3c827d37c7ada574da5b0ca22f7174464d2c5f",
                   "begin":"    { /* H5_FPU_CACHE_BEGIN 00C867E9..00C8680D */\n",
                   "end":"    } /* H5_FPU_CACHE_END 00C867E9 */\n"},
}
POSE_ACCUM_SYMBOL = "void sub_50028950(void) {"
POSE_ACCUM_ENTRY = "L_50028950:\n"
POSE_ACCUM_BASELINE_SHA256 = "4eeec7412fe1177aa0ea64fcfcd8601f320c18b9fbe8750a8d53ae0c464ab9b3"
POSE_ACCUM_BEGIN = "    { /* H5_FPU_CACHE_BEGIN 50028950..50028B86 */\n"
POSE_ACCUM_BODY = "        /* H5_POSE_ACCUM_BODY */\n"
POSE_ACCUM_END = "    } /* H5_FPU_CACHE_END 50028950 */\n"
GUARDED_VECTOR_SYMBOL = "void sub_00BA2270(void) {"
GUARDED_VECTOR_ENTRY = "L_00BA2270:\n"
GUARDED_VECTOR_BASELINE_SHA256 = "e6a2ce5b033ad360f4c092bde0b7ec929bd57ee751da5c689330913e7b5a335d"
GUARDED_VECTOR_BEGIN = "    { /* H5_FPU_CACHE_BEGIN 00BA2270..00BA22E9 guarded */\n"
GUARDED_VECTOR_END = "    } /* H5_FPU_CACHE_END 00BA2270 */\n"
_VECTOR_BASELINE = "        /* H5_VECTOR_BASELINE */\n"
_VECTOR_FAST = "    } else { /* H5_VECTOR_FINITE */\n"
CF_NORM_SYMBOL = "void sub_00CF6E50(void) {"
CF_NORM_ENTRY = "L_00CF6E50:\n"
CF_NORM_BASELINE_SHA256 = "69baf816f683e806da28cb197f6aece50d8811e7a35434a755299c0a97caf59d"
CF_NORM_BEGIN = "    { /* H5_FPU_CACHE_BEGIN 00CF6E50..00CF6F4A guarded */\n"
CF_NORM_END = "    } /* H5_FPU_CACHE_END 00CF6E50 */\n"
_NORM_BASELINE = "        /* H5_NORM_BASELINE */\n"
_NORM_FAST = "    } else { /* H5_NORM_BOUNDED */\n"
NORM_GUARD_HELPER = r'''/* H5_NORM_GUARD: keep the live squared norm finite and its bits exact. */
static int h5_bounded_norm_inputs(uint32_t shape, uint32_t axes, uint32_t stack) {
    /* All twelve operands are unconditionally read by the original. Reject
     * ranges that wrap or can be overwritten by its 28-byte scratch frame. */
    if (stack < 0x1Cu || shape > UINT32_MAX - 0x1Cu || axes > UINT32_MAX - 0x2Cu)
        return 0;
    uint32_t bottom = stack - 0x1Cu;
    if ((shape + 0x10u < stack && shape + 0x1Cu > bottom) ||
        (axes < stack && axes + 0x2Cu > bottom))
        return 0;
    /* |input| <= 2^63: each product <= 2^126, each accumulated
     * component <= 3*2^126 < FLT_MAX, and its norm < 2^257 < DBL_MAX.
     * Larger/nonfinite or aliased inputs retain the literal original path. */
    for (unsigned i = 0; i < 3; ++i)
        if ((MEM32(shape + 0x10u + i * 4u) & 0x7FFFFFFFu) > 0x5F000000u)
            return 0;
    for (unsigned row = 0; row < 3; ++row)
        for (unsigned i = 0; i < 3; ++i)
            if ((MEM32(axes + row * 0x10u + i * 4u) & 0x7FFFFFFFu) > 0x5F000000u)
                return 0;
    return 1;
}

'''
PLANE_SYMBOL = "void sub_00CF7450(void) {"
PLANE_ENTRY = "L_00CF74AA:\n"
PLANE_STOP = "/* 0x00CF74DB:"
PLANE_BASELINE_SHA256 = "5a8877d0041a7c093141aca47c6ef9c03e518e9e059f08356db30b1486ae3015"
PLANE_BEGIN = "    { /* H5_FPU_CACHE_BEGIN 00CF74AA..00CF74D8 */\n"
PLANE_END = "    } /* H5_FPU_CACHE_END 00CF74AA */\n"
_PLANE = (PLANE_SYMBOL, PLANE_ENTRY, PLANE_STOP, PLANE_BASELINE_SHA256, PLANE_BEGIN, PLANE_END)
HELPERS = r'''/* H5_FPU_CACHE_HELPERS: only the sampled call-free particle math block. */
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

'''


def baseline_region(source):
    """Read the unoptimized operations from either canonical source form."""
    if SYMBOL in source:
        function_start = source.index(SYMBOL)
        function_end = source.find("\nvoid sub_", function_start + 1)
        source = source[function_start:function_end if function_end >= 0 else len(source)]
    start = source.index(ENTRY) + len(ENTRY)
    if source.startswith(BEGIN, start):
        left = source.index(BODY, start) + len(BODY)
        right = source.index(COMMIT, left)
        region = "".join(line[4:] for line in source[left:right].splitlines(keepends=True))
        return recover_fp_ops(region)
    end = source.rfind("\n", start, source.index(END_ADDRESS, start)) + 1
    return recover_fp_ops(source[start:end])


def cached_region(region):
    if hashlib.sha256(region.encode()).hexdigest() != BASELINE_SHA256:
        raise ValueError("Particle x87 cache: original generated region changed; review before reapplying")
    if re.search(r"\b(goto|return|RECOMP_\w+)\b|^L_", region, re.M):
        raise ValueError("Particle x87 cache: region is not call-free single-entry code")
    if not set(re.findall(r"\b(fp_\w+)\(", region)) <= {"fp_push", "fp_pop", "fp_xch", "fp_to_int", "fp_occupy"}:
        raise ValueError("Particle x87 cache: unreviewed FPU helper")
    # fp_occupy and lift32_status read g_fp_top. The encoder publishes the cache
    # depth around those calls; the other ops stay on the private stack.
    operations = _encode_cache_operations(region)
    return (BEGIN +
            "        h5_fpu_cache _h5_fp;\n"
            "        memcpy(_h5_fp.st, g_st, sizeof _h5_fp.st);\n"
            "        memcpy(_h5_fp.i64, g_st_i64, sizeof _h5_fp.i64);\n"
            "        _h5_fp.top = g_fp_top;\n" + BODY +
            "".join("    " + line for line in operations.splitlines(keepends=True)) + COMMIT +
            "        memcpy(g_st, _h5_fp.st, sizeof _h5_fp.st);\n"
            "        memcpy(g_st_i64, _h5_fp.i64, sizeof _h5_fp.i64);\n"
            "        g_fp_top = _h5_fp.top;\n" + END)


def cache_particle_math_source(source):
    # Keep the existing lift_homm5.finalize_sources entry point: it visits every
    # module, so a fresh Granny lift receives the same pinned transform too.
    source = cache_granny_math_source(source)
    source = _cache_leaf_source(source, _MATRIX)
    source = _cache_leaf_source(source, _INVERSE, forward_cfg=True)
    source = _cache_leaf_source(source, _AFFINE)
    for name in THREE_BLOCK_SPECS:
        source = _cache_leaf_source(source, _scoped_spec(name))
    source = cache_pose_accum_source(source)
    source = cache_pose_cfg_source(source)
    source = cache_guarded_vector_source(source)
    source = cache_norm_guard_source(source)
    source = _cache_leaf_source(source, _PLANE)
    if SYMBOL not in source:
        return source
    if source.count(SYMBOL) != 1:
        raise ValueError("Particle x87 cache: source function is not unique")
    function_start = source.index(SYMBOL)
    function_end = source.find("\nvoid sub_", function_start + 1)
    function_end = len(source) if function_end < 0 else function_end
    function = source[function_start:function_end]
    if function.count(ENTRY) != 1:
        raise ValueError("Particle x87 cache: function entry is not unique")
    region = baseline_region(function)
    start = function.index(ENTRY) + len(ENTRY)
    replacement = cached_region(region)
    if function.startswith(BEGIN, start):
        if hashlib.sha256(region.encode()).hexdigest() != BASELINE_SHA256 or not _cache_helpers_intact(source):
            raise ValueError("Particle x87 cache: existing transformed source changed")
        block_end = function.index(END, start) + len(END)
        replacement = _accept_installed(function[start:block_end], replacement,
                                        "Particle x87 cache: existing transformed source changed")
    else:
        block_end = function.rfind("\n", start, function.index(END_ADDRESS, start)) + 1
    function = function[:start] + replacement + function[block_end:]
    if HELPERS not in source:
        return source[:function_start] + HELPERS + function + source[function_end:]
    return source[:function_start] + function + source[function_end:]


def _leaf_baseline_region(source, spec):
    """Recover the pinned call-free operations, excluding unchanged transfers."""
    symbol, entry, stop, _, begin, _ = spec
    if symbol in source:
        start = source.index(symbol)
        end = source.find("\nvoid sub_", start + 1)
        source = source[start:end if end >= 0 else len(source)]
    if begin in source:
        start = source.index(begin)
        left = source.index(BODY, start) + len(BODY)
        right = source.index(COMMIT, left)
        region = "".join(line[4:] for line in source[left:right].splitlines(keepends=True))
        return recover_fp_ops(region)
    start = _region_boundary(source, entry, after=True)
    return recover_fp_ops(source[start:_region_boundary(source, stop, start=start)])


def _region_boundary(source, marker, after=False, start=0):
    position = source.index(marker, start)
    if marker.startswith("/* 0x"):
        return source.rfind("\n", 0, position) + 1
    return position + len(marker) if after else position


def _leaf_cached_region(region, spec, forward_cfg=False):
    symbol, _, _, digest, begin, end = spec
    if hashlib.sha256(region.encode()).hexdigest() != digest:
        raise ValueError(f"{symbol}: original generated x87 block changed; review before reapplying")
    if forward_cfg:
        # Only this pinned whole function has internal branches. They all move
        # forward within the cache scope; no caller can enter its interior, and
        # no transfer exposes a partially computed local FPU stack.
        labels={m[1]:m.start() for m in re.finditer(r"^(L_[0-9A-F]+):",region,re.M)}
        jumps=list(re.finditer(r"\bgoto (L_[0-9A-F]+);",region))
        if (spec != _INVERSE or set(labels) != {"L_00CF63A5","L_00CF63A9","L_00CF63AF"}
                or len(jumps) != 2 or any(labels.get(m[1],-1)<=m.start() for m in jumps)
                or re.search(r"\b(?:goto|return|RECOMP_(?!PF\b)\w+)\b",re.sub(r"\bgoto L_[0-9A-F]+;","",region))):
            raise ValueError(f"{symbol}: unreviewed x87 control-flow graph")
    elif re.search(r"\b(goto|return|RECOMP_\w+)\b|^L_", region, re.M):
        raise ValueError(f"{symbol}: x87 block is not call-free single-entry code")
    if not set(re.findall(r"\b(fp_\w+)\(", region)) <= {"fp_push", "fp_pop", "fp_xch", "fp_occupy"}:
        raise ValueError(f"{symbol}: unreviewed x87 helper")
    operations = _encode_cache_operations(region)
    return (begin +
            "        h5_fpu_cache _h5_fp;\n"
            "        memcpy(_h5_fp.st, g_st, sizeof _h5_fp.st);\n"
            "        memcpy(_h5_fp.i64, g_st_i64, sizeof _h5_fp.i64);\n"
            "        _h5_fp.top = g_fp_top;\n" + BODY +
            "".join("    " + line for line in operations.splitlines(keepends=True)) + COMMIT +
            "        memcpy(g_st, _h5_fp.st, sizeof _h5_fp.st);\n"
            "        memcpy(g_st_i64, _h5_fp.i64, sizeof _h5_fp.i64);\n"
            "        g_fp_top = _h5_fp.top;\n" + end)


def _cache_leaf_source(source, spec, forward_cfg=False):
    symbol, entry, stop, _, begin, end_marker = spec
    if symbol not in source:
        return source
    if source.count(symbol) != 1:
        raise ValueError(f"{symbol}: source function is not unique")
    start = source.index(symbol)
    end = source.find("\nvoid sub_", start + 1)
    end = len(source) if end < 0 else end
    function = source[start:end]
    if function.count(entry) != 1:
        raise ValueError(f"{symbol}: x87 block entry is not unique")
    region = _leaf_baseline_region(function, spec)
    replacement = _leaf_cached_region(region, spec, forward_cfg)
    if begin in function:
        # The entry comment sits inside the cached body. Replacing from it
        # would leave the old prologue and nest a second cache.
        left = function.index(begin)
        digest = spec[3]
        if hashlib.sha256(region.encode()).hexdigest() != digest or not _cache_helpers_intact(source):
            raise ValueError(f"{symbol}: existing transformed x87 block changed")
        block_end = function.index(end_marker, left) + len(end_marker)
        replacement = _accept_installed(function[left:block_end], replacement,
                                        f"{symbol}: existing transformed x87 block changed")
    else:
        left = _region_boundary(function, entry, after=True)
        block_end = _region_boundary(function, stop, start=left)
    function = function[:left] + replacement + function[block_end:]
    return source[:start] + ("" if HELPERS in source else HELPERS) + function + source[end:]


def granny_baseline_region(source):
    return _leaf_baseline_region(source, _GRANNY)


def granny_cached_region(region):
    return _leaf_cached_region(region, _GRANNY)


def cache_granny_math_source(source):
    return _cache_leaf_source(source, _GRANNY)


def matrix_baseline_region(source):
    return _leaf_baseline_region(source, _MATRIX)


def matrix_cached_region(region):
    return _leaf_cached_region(region, _MATRIX)


def inverse_baseline_region(source):
    return _leaf_baseline_region(source, _INVERSE)


def inverse_cached_region(region):
    return _leaf_cached_region(region, _INVERSE, forward_cfg=True)


def affine_baseline_region(source):
    return _leaf_baseline_region(source, _AFFINE)


def affine_cached_region(region):
    return _leaf_cached_region(region, _AFFINE)


def _scoped_spec(name):
    spec = THREE_BLOCK_SPECS[name]
    return spec["symbol"],spec["start"],spec["stop"],spec["digest"],spec["begin"],spec["end"]


def scoped_baseline_region(source, name):
    return _leaf_baseline_region(source, _scoped_spec(name))


def scoped_cached_region(region, name):
    return _leaf_cached_region(region, _scoped_spec(name))


def plane_baseline_region(source):
    return _leaf_baseline_region(source, _PLANE)


def plane_cached_region(region):
    return _leaf_cached_region(region, _PLANE)


def norm_guard_baseline_region(source):
    if CF_NORM_SYMBOL in source:
        left = source.index(CF_NORM_SYMBOL)
        right = source.find("\nvoid sub_", left + 1)
        source = source[left:right if right >= 0 else len(source)]
    start = source.index(CF_NORM_ENTRY) + len(CF_NORM_ENTRY)
    if source.startswith(CF_NORM_BEGIN, start):
        left = source.index(_NORM_BASELINE, start) + len(_NORM_BASELINE)
        original = source[left:source.index(_NORM_FAST, left)]
        return recover_fp_ops(original.replace("L_H5_NORM_BASE_", "L_"))
    return recover_fp_ops(source[start:source.index("    RECOMP_FLAGS_OUT();", start)])


def norm_guard_cached_region(region):
    if hashlib.sha256(region.encode()).hexdigest() != CF_NORM_BASELINE_SHA256:
        raise ValueError("Guarded norm: original generated operations changed")
    labels = {m[1]: m.start() for m in re.finditer(r"^(L_[0-9A-F]+):", region, re.M)}
    jumps = list(re.finditer(r"\bgoto (L_[0-9A-F]+);", region))
    if (set(labels) != {"L_00CF6E97", "L_00CF6E9E", "L_00CF6EFE", "L_00CF6F05"}
            or len(jumps) != 2 or any(labels.get(m[1], -1) <= m.start() for m in jumps)
            or re.search(r"\b(?:goto|return|RECOMP_(?!PF\b)\w+)\b",
                         re.sub(r"\bgoto L_[0-9A-F]+;", "", region))
            or not {"fp_push", "fp_pop", "fp_xch"} <= set(re.findall(r"\b(fp_\w+)\(", region)) <= {"fp_push", "fp_pop", "fp_xch", "fp_occupy"}
            or region.count("fp_push(") != region.count("fp_pop()") + 1):
        raise ValueError("Guarded norm: unreviewed control flow or helper")
    operations = _encode_cache_operations(region)
    # The fallback is the literal original arithmetic/global-stack body. Only
    # its internal labels are renamed: C labels have function-wide scope.
    fallback = re.sub(r"\bL_([0-9A-F]+)\b", r"L_H5_NORM_BASE_\1", region)
    return (CF_NORM_BEGIN + "    if (!h5_bounded_norm_inputs(ecx, edx, esp)) {\n" +
            _NORM_BASELINE + fallback + _NORM_FAST +
            "        h5_fpu_cache _h5_fp;\n" + _POSE_INIT + operations + _POSE_COMMIT +
            "    }\n" + CF_NORM_END)


def cache_norm_guard_source(source):
    if CF_NORM_SYMBOL not in source:
        return source
    if source.count(CF_NORM_SYMBOL) != 1:
        raise ValueError("Guarded norm: source function is not unique")
    start = source.index(CF_NORM_SYMBOL)
    end = source.find("\nvoid sub_", start + 1)
    end = len(source) if end < 0 else end
    function = source[start:end]
    if function.count(CF_NORM_ENTRY) != 1:
        raise ValueError("Guarded norm: function entry is not unique")
    base = norm_guard_baseline_region(function)
    left = function.index(CF_NORM_ENTRY) + len(CF_NORM_ENTRY)
    replacement = norm_guard_cached_region(base)
    if function.startswith(CF_NORM_BEGIN, left):
        if (hashlib.sha256(base.encode()).hexdigest() != CF_NORM_BASELINE_SHA256
                or not _cache_helpers_intact(source) or not _norm_helper_intact(source)):
            raise ValueError("Guarded norm: changed applied cache body or guard")
        right = function.index(CF_NORM_END, left) + len(CF_NORM_END)
        replacement = _accept_installed(function[left:right], replacement,
                                        "Guarded norm: changed applied cache body or guard")
        function = function[:left] + replacement + function[right:]
        source = source[:start] + function + source[end:]
        if NORM_GUARD_HELPER not in source:
            start = source.index(CF_NORM_SYMBOL)
            source = source[:start] + NORM_GUARD_HELPER + source[start:]
        if HELPERS not in source or source.index(HELPERS) > source.index(CF_NORM_SYMBOL):
            source = source.replace(HELPERS, "", 1)
            start = source.index(CF_NORM_SYMBOL)
            source = source[:start] + HELPERS + source[start:]
        return source
    if function.startswith(CF_NORM_BEGIN, left):
        right = function.index(CF_NORM_END, left) + len(CF_NORM_END)
        if (function[left:right] != replacement or not _cache_helpers_intact(source)
                or not _norm_helper_intact(source)):
            raise ValueError("Guarded norm: changed applied cache body or guard")
    else:
        right = function.index("    RECOMP_FLAGS_OUT();", left)
        if "H5_NORM_GUARD" in source or "h5_bounded_norm_inputs" in source:
            raise ValueError("Guarded norm: unexpected existing guard helper")
    # No original branch may enter the middle of a local-stack scope.
    internal = set(re.findall(r"^(L_[0-9A-F]+):", base, re.M))
    if any(m[1] in internal for m in re.finditer(r"\bgoto (L_[0-9A-F]+);",
                                               function[:left] + function[right:])):
        raise ValueError("Guarded norm: unreviewed external entry")
    function = function[:left] + replacement + function[right:]
    source = source[:start] + function + source[end:]
    if NORM_GUARD_HELPER not in source:
        start = source.index(CF_NORM_SYMBOL)
        source = source[:start] + NORM_GUARD_HELPER + source[start:]
    if HELPERS not in source or source.index(HELPERS) > source.index(CF_NORM_SYMBOL):
        source = source.replace(HELPERS, "", 1)
        start = source.index(CF_NORM_SYMBOL)
        source = source[:start] + HELPERS + source[start:]
    return source


def pose_accum_baseline_region(source):
    if POSE_ACCUM_SYMBOL in source:
        start = source.index(POSE_ACCUM_SYMBOL)
        end = source.find("\nvoid sub_", start + 1)
        source = source[start:end if end >= 0 else len(source)]
    start = source.index(POSE_ACCUM_ENTRY) + len(POSE_ACCUM_ENTRY)
    if source.startswith(POSE_ACCUM_BEGIN, start):
        left = source.index(POSE_ACCUM_BODY, start) + len(POSE_ACCUM_BODY)
        right = source.index(POSE_ACCUM_END, left)
        region = source[left:right].replace(_POSE_COMMIT + "    RECOMP_FLAGS_OUT();", "    RECOMP_FLAGS_OUT();")
        return recover_fp_ops(region)
    return recover_fp_ops(source[start:source.rindex("    RECOMP_REGS_OUT();")])


def pose_accum_cached_region(region):
    if hashlib.sha256(region.encode()).hexdigest() != POSE_ACCUM_BASELINE_SHA256:
        raise ValueError("Granny pose accumulation: original generated operations changed")
    labels = {m[1]:m.start() for m in re.finditer(r"^(L_[0-9A-F]+):",region,re.M)}
    jumps = list(re.finditer(r"\bgoto (L_[0-9A-F]+);",region))
    returns = re.findall(r"^    RECOMP_FLAGS_OUT\(\); esp \+= 4; \{ RECOMP_REGS_OUT\(\); return; \} /\* 0x[0-9A-F]+: ret  \*/$",region,re.M)
    if (len(labels) != 12 or len(jumps) != 8 or len(returns) != 2 or region.count("return;") != 2
            or any(labels.get(m[1],-1)<=m.start() for m in jumps)
            or re.search(r"\bRECOMP_(?!(?:PF|FLAGS_OUT|REGS_OUT)\b)\w+",region)
            or not {"fp_push","fp_pop"} <= set(re.findall(r"\b(fp_\w+)\(",region)) <= {"fp_push","fp_pop","fp_occupy"}):
        raise ValueError("Granny pose accumulation: unreviewed control flow or helper")
    operations = _encode_cache_operations(region)
    operations = operations.replace("    RECOMP_FLAGS_OUT();", _POSE_COMMIT + "    RECOMP_FLAGS_OUT();")
    return POSE_ACCUM_BEGIN + "        h5_fpu_cache _h5_fp;\n" + _POSE_INIT + POSE_ACCUM_BODY + operations + POSE_ACCUM_END


def cache_pose_accum_source(source):
    if POSE_ACCUM_SYMBOL not in source:
        return source
    if source.count(POSE_ACCUM_SYMBOL) != 1:
        raise ValueError("Granny pose accumulation: source function is not unique")
    start = source.index(POSE_ACCUM_SYMBOL)
    end = source.find("\nvoid sub_",start+1)
    end = len(source) if end<0 else end
    function = source[start:end]
    base = pose_accum_baseline_region(function)
    left = function.index(POSE_ACCUM_ENTRY)+len(POSE_ACCUM_ENTRY)
    replacement = pose_accum_cached_region(base)
    if function.startswith(POSE_ACCUM_BEGIN,left):
        if hashlib.sha256(base.encode()).hexdigest() != POSE_ACCUM_BASELINE_SHA256 or not _cache_helpers_intact(source):
            raise ValueError("Granny pose accumulation: changed applied body")
        right = function.index(POSE_ACCUM_END, left) + len(POSE_ACCUM_END)
        replacement = _accept_installed(function[left:right], replacement,
                                        "Granny pose accumulation: changed applied body")
        function = function[:left] + replacement + function[right:]
        source = source[:start] + function + source[end:]
        if HELPERS not in source or source.index(HELPERS) > source.index(POSE_ACCUM_SYMBOL):
            source = source.replace(HELPERS, "", 1)
            start = source.index(POSE_ACCUM_SYMBOL)
            source = source[:start] + HELPERS + source[start:]
        return source
    right = function.rindex("    RECOMP_REGS_OUT();")
    function = function[:left]+replacement+function[right:]
    source = source[:start]+function+source[end:]
    # This function precedes the pose-normalization function in the same chunk.
    # Move its existing shared helpers upward rather than defining them twice.
    if HELPERS not in source or source.index(HELPERS)>source.index(POSE_ACCUM_SYMBOL):
        source = source.replace(HELPERS,"",1)
        start = source.index(POSE_ACCUM_SYMBOL)
        source = source[:start]+HELPERS+source[start:]
    return source


def guarded_vector_baseline_region(source):
    if GUARDED_VECTOR_SYMBOL in source:
        left = source.index(GUARDED_VECTOR_SYMBOL)
        right = source.find("\nvoid sub_",left+1)
        source = source[left:right if right>=0 else len(source)]
    start = source.index(GUARDED_VECTOR_ENTRY)+len(GUARDED_VECTOR_ENTRY)
    if source.startswith(GUARDED_VECTOR_BEGIN,start):
        left = source.index(_VECTOR_BASELINE,start)+len(_VECTOR_BASELINE)
        return recover_fp_ops(source[left:source.index(_VECTOR_FAST,left)])
    return recover_fp_ops(source[start:source.index("    RECOMP_FLAGS_OUT();",start)])


def guarded_vector_cached_region(region):
    if hashlib.sha256(region.encode()).hexdigest() != GUARDED_VECTOR_BASELINE_SHA256:
        raise ValueError("Guarded vector: original generated operations changed")
    if re.search(r"\b(goto|return|RECOMP_\w+)\b|^L_",region,re.M):
        raise ValueError("Guarded vector: unreviewed control flow")
    operations = _encode_cache_operations(region)
    # These seven operands are unconditionally read before the first guest
    # store. Finite float32 operands yield a finite float64 fourth-component
    # sum (three products plus translation, magnitude <2^260). Its float32
    # checkpoint can overflow to infinity, but cannot become a NaN whose bits
    # are then copied by the original integer/GPR path. All nonfinite cases
    # retain the verbatim original global-stack body, with no NaN tolerance.
    operands = ["ecx + 0x30","ecx + 0x34","ecx + 0x38","ecx + 0x3C",
                "_h5_vector_input","_h5_vector_input + 4","_h5_vector_input + 8"]
    guard = " ||\n        ".join("(MEM32("+operand+") & 0x7F800000u) == 0x7F800000u" for operand in operands)
    return (GUARDED_VECTOR_BEGIN + "    uint32_t _h5_vector_input = MEM32(esp + 8);\n"
            "    if ("+guard+") {\n" + _VECTOR_BASELINE + region + _VECTOR_FAST +
            "        h5_fpu_cache _h5_fp;\n" + _POSE_INIT + operations + _POSE_COMMIT +
            "    }\n" + GUARDED_VECTOR_END)


def cache_guarded_vector_source(source):
    if GUARDED_VECTOR_SYMBOL not in source:
        return source
    if source.count(GUARDED_VECTOR_SYMBOL) != 1:
        raise ValueError("Guarded vector: source function is not unique")
    start = source.index(GUARDED_VECTOR_SYMBOL)
    end = source.find("\nvoid sub_",start+1)
    end = len(source) if end<0 else end
    function = source[start:end]
    base = guarded_vector_baseline_region(function)
    left = function.index(GUARDED_VECTOR_ENTRY)+len(GUARDED_VECTOR_ENTRY)
    replacement = guarded_vector_cached_region(base)
    if function.startswith(GUARDED_VECTOR_BEGIN,left):
        if hashlib.sha256(base.encode()).hexdigest() != GUARDED_VECTOR_BASELINE_SHA256 or not _cache_helpers_intact(source):
            raise ValueError("Guarded vector: changed applied body")
        right = function.index(GUARDED_VECTOR_END, left) + len(GUARDED_VECTOR_END)
        replacement = _accept_installed(function[left:right], replacement,
                                        "Guarded vector: changed applied body")
        function = function[:left] + replacement + function[right:]
        return source[:start] + ("" if HELPERS in source else HELPERS) + function + source[end:]
    right = function.index("    RECOMP_FLAGS_OUT();", left)
    function = function[:left]+replacement+function[right:]
    return source[:start]+("" if HELPERS in source else HELPERS)+function+source[end:]


def _pose_spec(name):
    spec = POSE_REGIONS[name]
    return POSE_SYMBOL, spec["start"], spec["stop"], spec["sha256"], spec["begin"], spec["end"]


def pose_baseline_region(source, name):
    return _leaf_baseline_region(source, _pose_spec(name))


def pose_cached_region(region, name):
    return _leaf_cached_region(region, _pose_spec(name))


def pose_cfg_baseline_region(source):
    if POSE_SYMBOL in source:
        left = source.index(POSE_SYMBOL)
        right = source.find("\nvoid sub_", left + 1)
        source = source[left:right if right >= 0 else len(source)]
    start = source.index(POSE_CFG_ENTRY) + len(POSE_CFG_ENTRY)
    if not source.startswith(POSE_CFG_BEGIN, start):
        return recover_fp_ops(source[start:source.index(POSE_CFG_STOP, start)])
    left = source.index(POSE_CFG_BODY, start) + len(POSE_CFG_BODY)
    right = source.index(POSE_CFG_END, left)
    region = source[left:right]
    region = region.replace("    goto L_H5_POSE_SCALE4;\nL_50028D1A:\n" + _POSE_INIT + "L_H5_POSE_SCALE4:\n", "L_50028D1A:\n")
    region = re.sub(r"(    if \([^\n]+\)) \{\n" + re.escape(_POSE_COMMIT) +
                    r"        goto L_50028D3A;\n    \}", r"\1 goto L_50028D3A;", region)
    region = region.replace(_POSE_COMMIT + "    goto L_50028D61;", "    goto L_50028D61;")
    return recover_fp_ops(region)


def pose_cfg_cached_region(region):
    if hashlib.sha256(region.encode()).hexdigest() != POSE_CFG_BASELINE_SHA256:
        raise ValueError("Granny pose CFG: original generated operations changed; review before reapplying")
    labels = re.findall(r"^(L_[0-9A-F]+):", region, re.M)
    jumps = re.findall(r"\bgoto (L_[0-9A-F]+);", region)
    if (labels != ["L_50028C3A","L_50028C43","L_50028CA8","L_50028CE7","L_50028CF8","L_50028D1A"]
            or jumps != ["L_50028C43","L_50028CA8","L_50028D3A","L_50028D3A","L_50028D61"]
            or re.search(r"\b(?:return|RECOMP_(?!PF\b)\w+)\b", region)
            or not {"fp_push","fp_pop"} <= set(re.findall(r"\b(fp_\w+)\(",region)) <= {"fp_push","fp_pop","fp_occupy"}):
        raise ValueError("Granny pose CFG: unreviewed control flow or FPU helper")
    operations = _encode_cache_operations(region)
    operations, count = re.subn(r"(    if \([^\n]+\)) goto L_50028D3A;",
                               r"\1 {\n" + _POSE_COMMIT + "        goto L_50028D3A;\n    }", operations)
    if count != 2 or operations.count("L_50028D1A:\n") != 1 or operations.count("    goto L_50028D61;") != 1:
        raise ValueError("Granny pose CFG: changed entry/exit boundaries")
    # The approximation already owns the cache. The original D42 backedge
    # enters at D1A and must reload changes made while the machine yielded.
    operations = operations.replace("L_50028D1A:\n", "    goto L_H5_POSE_SCALE4;\nL_50028D1A:\n" + _POSE_INIT + "L_H5_POSE_SCALE4:\n")
    operations = operations.replace("    goto L_50028D61;", _POSE_COMMIT + "    goto L_50028D61;")
    return POSE_CFG_BEGIN + "        h5_fpu_cache _h5_fp;\n" + _POSE_INIT + POSE_CFG_BODY + operations + POSE_CFG_END


def cache_pose_cfg_source(source):
    if POSE_SYMBOL not in source:
        return source
    if source.count(POSE_SYMBOL) != 1:
        raise ValueError("Granny pose CFG: source function is not unique")
    # Validate the exact B1 bodies before replacing them. Do not carry two
    # independent cache scopes across the same guest instructions.
    if POSE_CFG_BEGIN in source:
        pinned = pose_cfg_baseline_region(source)
        if hashlib.sha256(pinned.encode()).hexdigest() != POSE_CFG_BASELINE_SHA256 or not _cache_helpers_intact(source):
            raise ValueError("Granny pose CFG: changed applied cache body")
        for name, spec in POSE_REGIONS.items():
            if spec["begin"] in source:
                block = pose_baseline_region(source, name)
                if hashlib.sha256(block.encode()).hexdigest() != spec["sha256"]:
                    raise ValueError("Granny pose CFG: changed B1 cache body")
        replacement = pose_cfg_cached_region(pinned)
        start = source.index(POSE_SYMBOL)
        end = source.find("\nvoid sub_", start + 1)
        end = len(source) if end < 0 else end
        function = source[start:end]
        left = function.index(POSE_CFG_ENTRY) + len(POSE_CFG_ENTRY)
        right = function.index(POSE_CFG_END, left) + len(POSE_CFG_END)
        replacement = _accept_installed(function[left:right], replacement,
                                        "Granny pose CFG: changed applied cache body")
        function = function[:left] + replacement + function[right:]
        return source[:start] + ("" if HELPERS in source else HELPERS) + function + source[end:]
    for name, spec in POSE_REGIONS.items():
        if spec["begin"] in source:
            base = pose_baseline_region(source, name)
            old = pose_cached_region(base, name)
            if source.count(old) != 1:
                raise ValueError("Granny pose CFG: changed B1 cache body")
            source = source.replace(old, base, 1)
    start = source.index(POSE_SYMBOL)
    end = source.find("\nvoid sub_", start + 1)
    end = len(source) if end < 0 else end
    function = source[start:end]
    if function.count(POSE_CFG_ENTRY) != 1 or function.count(POSE_CFG_STOP) != 1:
        raise ValueError("Granny pose CFG: changed region boundaries")
    base = pose_cfg_baseline_region(function)
    replacement = pose_cfg_cached_region(base)
    left = function.index(POSE_CFG_ENTRY) + len(POSE_CFG_ENTRY)
    if function.startswith(POSE_CFG_BEGIN, left):
        right = function.index(POSE_CFG_END, left) + len(POSE_CFG_END)
        if function[left:right] != replacement or not _cache_helpers_intact(source):
            raise ValueError("Granny pose CFG: changed applied cache body")
    else:
        right = function.index(POSE_CFG_STOP, left)
    raw_function = function[:left] + base + function[right:]
    if "L_H5_POSE_SCALE4" in raw_function:
        raise ValueError("Granny pose CFG: unreviewed internal cache-label reference")
    inside = set(re.findall(r"^(L_[0-9A-F]+):", base, re.M))
    external_entries = []
    for jump in re.finditer(r"\bgoto (L_[0-9A-F]+);[^\n]*", raw_function):
        if jump[1] in inside and not left <= jump.start() < left + len(base):
            external_entries.append(jump[0])
    if external_entries != ["goto L_50028D1A; /* 0x50028D42: jmp 0x50028d1a */"]:
        raise ValueError("Granny pose CFG: unreviewed external entry")
    function = function[:left] + replacement + function[right:]
    return source[:start] + ("" if HELPERS in source else HELPERS) + function + source[end:]


if __name__ == "__main__":
    import argparse
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    args = parser.parse_args()
    original = args.source.read_text(encoding="utf-8")
    transformed = cache_particle_math_source(original)
    if transformed != original:
        temporary = args.source.with_suffix(".c.tmp")
        temporary.write_text(transformed, encoding="utf-8")
        temporary.replace(args.source)
    print("Cached sampled x87 block:" if transformed != original else "Sampled x87 block already cached:", args.source)
