"""Sequence differential test for the FPU-cache private stack (2026-12-14).

The hybrid F1 encoding runs stack-only x87 ops on a private h5_fpu_cache copy
and spills to the globals around ops that see the machine depth view. The
private push/pop/xch must leave g_fpu_tw, g_fpu_top_bias and g_fpu_sw exactly
as fp_push/fp_pop/fp_xch do; a stale tag word made a later global pop skip its
decrement, g_fp_top drifted and msvcr71's fprem trapped (gen82 crash).

The probe runs random op sequences from random machine states (holes in the
tag word, full files, stacks deeper than 8, NaN payloads) once on the globals
and once on the cache with random spill/reload boundaries, then compares every
observable bit. It also checks that every installed copy of the helpers (host
includes, generated sources) is the tag-aware form.
"""
import pathlib
import re
import shutil
import subprocess
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import fpu_cache  # noqa: E402
from lift32_math_cache import NEW_HELPERS  # noqa: E402

OUT = ROOT / "build" / "test-fpu-cache-tags"
DISTRO = "Ubuntu-22.04"

PROBE = r'''#define RECOMP_GENERATED_CODE 1
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "recomp_types.h"
#ifdef RECOMP_X87_WINDOW
double g_st_win[RECOMP_X87_SLOTS]; int64_t g_st_i64_win[RECOMP_X87_SLOTS]; int g_fp_sp=128;
#else
double g_st[8]; int64_t g_st_i64[8];
#endif
int g_fp_top, void_fpu_cmp;
uint16_t g_fpu_cw, g_fpu_sw, g_fpu_tw; unsigned g_fpu_top_bias;
uint64_t g_fp_round_mask, g_fp_store_mask;
int void_lift32_span(uintptr_t memory, unsigned bytes, unsigned write, uint32_t pc) {
    (void)memory;(void)bytes;(void)write;(void)pc; return 1;
}
@HELPERS@
typedef struct { double st[8]; int64_t i64[8]; int top; uint16_t tw, sw; unsigned bias; } snap;
static void take(snap *s) {
    memcpy(s->st, g_st, sizeof s->st); memcpy(s->i64, g_st_i64, sizeof s->i64);
    s->top = g_fp_top; s->tw = g_fpu_tw; s->sw = g_fpu_sw; s->bias = g_fpu_top_bias;
}
static void put(const snap *s) {
#ifdef RECOMP_X87_WINDOW
    g_fp_sp = 128;
    memset(g_st_win, 0, sizeof g_st_win); memset(g_st_i64_win, 0, sizeof g_st_i64_win);
#endif
    memcpy(g_st, s->st, sizeof s->st); memcpy(g_st_i64, s->i64, sizeof s->i64);
    g_fp_top = s->top; g_fpu_tw = s->tw; g_fpu_sw = s->sw; g_fpu_top_bias = s->bias;
}
static void spill(h5_fpu_cache *f) {
    memcpy(g_st, f->st, sizeof f->st); memcpy(g_st_i64, f->i64, sizeof f->i64); g_fp_top = f->top;
}
static void reload(h5_fpu_cache *f) {
    memcpy(f->st, g_st, sizeof f->st); memcpy(f->i64, g_st_i64, sizeof f->i64); f->top = g_fp_top;
}
static uint64_t rs = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static double rval(void) {
    uint64_t k = rnd() % 6, b;
    double d;
    if (k == 0) b = 0x7ff8000000000000ull | (rnd() & 0x0007ffffffffffffull);      /* qNaN payload */
    else if (k == 1) b = 0xfff0000000000001ull | (rnd() & 0x0007fffffffffffeull);  /* sNaN-ish */
    else if (k == 2) b = (rnd() & 1) ? 0x8000000000000000ull : 0;                 /* signed zero */
    else b = rnd();
    memcpy(&d, &b, 8);
    return d;
}
enum { TRIALS = 200000, OPS = 24 };
int main(void) {
    unsigned long checked = 0;
    for (unsigned t = 0; t < TRIALS; t++) {
        snap s0, ref, got;
        for (int i = 0; i < 8; i++) { s0.st[i] = rval(); s0.i64[i] = (rnd() & 3) ? 0 : (int64_t)rnd(); }
        unsigned shape = rnd() % 4;
        s0.top = (int)(rnd() % 15) - 2;                       /* -2 .. 12 */
        s0.bias = (unsigned)(rnd() & 7);
        if (shape == 0) s0.tw = (uint16_t)rnd();               /* arbitrary holes */
        else if (shape == 1) s0.tw = 0;                        /* zeroed image (mach_enter) */
        else {                                                 /* contiguous: depth min(top,8) occupied */
            int d = s0.top < 0 ? 0 : (s0.top > 8 ? 8 : s0.top);
            s0.tw = 0xffff;
            for (int k = 0; k < d; k++) { unsigned p = (s0.bias - (unsigned)s0.top + (unsigned)k) & 7; s0.tw &= (uint16_t)~(3u << (2 * p)); }
            if (shape == 3 && d) { unsigned p = (s0.bias - (unsigned)s0.top + (unsigned)(rnd() % (unsigned)d)) & 7; s0.tw |= (uint16_t)(3u << (2 * p)); }
        }
        s0.sw = (uint16_t)(rnd() & 0x3fff) & (uint16_t)~0x3800u;
        unsigned char op[OPS], arg[OPS], cut[OPS]; double v[OPS];
        for (int k = 0; k < OPS; k++) { op[k] = (unsigned char)(rnd() % 3); arg[k] = (unsigned char)(1 + rnd() % 7); v[k] = rval(); cut[k] = (rnd() % 5) == 0; }
        uint64_t popref[OPS], popgot[OPS];
        memset(popref, 0, sizeof popref); memset(popgot, 0, sizeof popgot);

        put(&s0);
        for (int k = 0; k < OPS; k++) {
            if (op[k] == 0) fp_push(v[k]);
            else if (op[k] == 1) { double x = fp_pop(); memcpy(&popref[k], &x, 8); }
            else fp_xch(arg[k]);
        }
        take(&ref);

        put(&s0);
        h5_fpu_cache f; memset(&f, 0, sizeof f); reload(&f);
        for (int k = 0; k < OPS; k++) {
            if (cut[k]) { spill(&f); reload(&f); }              /* hybrid H5_LF_CANONICAL boundary */
            if (op[k] == 0) h5_fpu_cache_push(&f, v[k]);
            else if (op[k] == 1) { double x = h5_fpu_cache_pop(&f); memcpy(&popgot[k], &x, 8); }
            else h5_fpu_cache_xch(&f, arg[k]);
        }
        spill(&f);
        take(&got);

        if (memcmp(ref.st, got.st, sizeof ref.st) || memcmp(ref.i64, got.i64, sizeof ref.i64)
            || ref.top != got.top || ref.tw != got.tw || ref.sw != got.sw || ref.bias != got.bias
            || memcmp(popref, popgot, sizeof popref)) {
            printf("FAIL trial %u: top %d/%d tw %04x/%04x bias %u/%u sw %04x/%04x (start top %d tw %04x bias %u)\n",
                   t, ref.top, got.top, ref.tw, got.tw, ref.bias, got.bias, ref.sw, got.sw, s0.top, s0.tw, s0.bias);
            return 1;
        }
        checked++;
    }
    printf("PASS %lu sequences\n", checked);
    return 0;
}
'''

# The tag-free helpers that caused the gen82 drift: a copy with this pop
# tail clears the slot instead of keeping the popped value and never touches
# g_fpu_tw / g_fpu_top_bias.
STALE_POP = "f->st[7] = 0.0; f->i64[7] = 0; --f->top;"


def helper_block(text):
    start = text.find("typedef struct {\n    double st[8];")
    if start < 0:
        return None
    end = text.find("static inline void h5_fpu_cache_xch", start)
    end = text.find("\n}\n", end) + 3
    return text[start:end]


def _wsl_ok():
    if not shutil.which("wsl"):
        return False
    try:
        return subprocess.run(["wsl", "-d", DISTRO, "--", "clang", "--version"], capture_output=True, timeout=120).returncode == 0
    except (OSError, subprocess.TimeoutExpired):
        return False


def linux(path):
    p = pathlib.Path(path).resolve()
    return "/mnt/" + p.drive[0].lower() + p.as_posix()[2:]


class HelperCopies(unittest.TestCase):
    def test_new_helpers_match_fpu_cache_push_pop(self):
        a, b = helper_block(NEW_HELPERS), helper_block(fpu_cache.HELPERS)
        cut = lambda s: s[: s.index("static inline void h5_fpu_cache_xch")]
        self.assertEqual(cut(a), cut(b))
        self.assertIn("lift32_stack_push_tag(&f->top);", a)
        self.assertIn("lift32_stack_pop_tag(&f->top);", a)

    def test_installed_copies_are_tag_aware(self):
        files = [ROOT / "android/host/granny_samplers.inc", ROOT / "android/host/particle_leaves.inc",
                 ROOT / "android/host/particle_native.c"]
        gen = ROOT / "generated"
        if gen.is_dir():
            files += [p for d in ("game-x86", "granny2-x86") for p in (gen / d).glob("*.c")]
        seen = 0
        for path in files:
            if not path.is_file():
                continue
            text = path.read_text(encoding="utf-8", errors="replace")
            if "static inline void h5_fpu_cache_push" not in text:
                continue
            seen += 1
            block = helper_block(text)
            self.assertIsNotNone(block, path)
            self.assertNotIn(STALE_POP, block, f"{path}: tag-free h5_fpu_cache_pop")
            self.assertIn("lift32_stack_push_tag(&f->top);", block, path)
            self.assertIn("lift32_stack_pop_tag(&f->top);", block, path)
        self.assertGreater(seen, 0)

    def test_host_cache_blocks_write_depth_back(self):
        """Every host FPU-cache block that starts from g_fp_top ends with the depth write-back.

        2026-12-14: tools/granny_native_gen.py dropped the closing `g_fp_top = _h5_fp.top;` of sub_50011890,
        whose H5_LF_CANONICAL spills store an intermediate depth into g_fp_top; each call left the x87
        depth one slot deeper until msvcr71's fprem trapped (all three engines)."""
        blocks = 0
        for path in sorted((ROOT / "android/host").glob("*.inc")) + sorted((ROOT / "android/host").glob("*.c")):
            text = path.read_text(encoding="utf-8", errors="replace").replace("\r\n", "\n")
            for m in re.finditer(r"H5_FPU_CACHE_BEGIN[^\n]*\n(.*?)\n\s*\} /\* H5_FPU_CACHE_END", text, re.S):
                body = m.group(1)
                if "_h5_fp.top = g_fp_top;" not in body.split("\n", 4)[-1] and "_h5_fp.top = g_fp_top;" not in body:
                    continue
                blocks += 1
                tail = [l.strip() for l in body.split("\n") if l.strip()][-4:]
                self.assertIn("g_fp_top = _h5_fp.top;", tail,
                              f"{path.name}: FPU-cache block at offset {m.start()} ends without the depth write-back")
                if "H5_LF_CANONICAL" in body:
                    self.assertIn("memcpy(g_st, _h5_fp.st, sizeof _h5_fp.st);", tail, path.name)
        self.assertGreater(blocks, 0)


@unittest.skipUnless(_wsl_ok(), "needs WSL Ubuntu-22.04 with clang")
class SequenceDifferential(unittest.TestCase):
    def run_probe(self, name, helpers, window):
        OUT.mkdir(parents=True, exist_ok=True)
        src = OUT / f"{name}.c"
        src.write_text(PROBE.replace("@HELPERS@", helpers), encoding="utf-8", newline="\n")
        binary = OUT / name
        # The runtime header refuses non-ARM64 builds; the stack/tag helpers are
        # portable C, so the probe compiles a copy without that guard on x86-64.
        header = (ROOT / "android/runtime/recomp_types.h").read_text(encoding="utf-8")
        guard = '#if defined(_MSC_VER) || !defined(__aarch64__)\n#error "This header is the ARM64 runtime model; x86 builds use native/recomp_types.h"\n#endif\n'
        self.assertIn(guard, header.replace("\r\n", "\n"))
        (OUT / "recomp_types.h").write_text(header.replace("\r\n", "\n").replace(guard, ""), encoding="utf-8", newline="\n")
        cmd = ["wsl", "-d", DISTRO, "--", "clang", "-O1", "-fno-strict-aliasing", "-fwrapv",
               "-Wno-unused-function", "-I" + linux(OUT), "-I" + linux(ROOT / "android/runtime"), linux(src), "-lm", "-o", linux(binary)]
        if window:
            cmd.insert(cmd.index("-O1"), "-DRECOMP_X87_WINDOW")
        r = subprocess.run(cmd, capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr[-2000:])
        r = subprocess.run(["wsl", "-d", DISTRO, "--", linux(binary)], capture_output=True, text=True)
        return r.returncode, r.stdout.strip()

    def test_fpu_cache_helpers_window(self):
        code, out = self.run_probe("tags_fpu_cache_window", fpu_cache.HELPERS, True)
        self.assertEqual(code, 0, out)

    def test_fpu_cache_helpers_flat(self):
        code, out = self.run_probe("tags_fpu_cache_flat", fpu_cache.HELPERS, False)
        self.assertEqual(code, 0, out)

    def test_installed_granny_helpers_window(self):
        text = (ROOT / "android/host/granny_samplers.inc").read_text(encoding="utf-8")
        code, out = self.run_probe("tags_granny_window", helper_block(text), True)
        self.assertEqual(code, 0, out)

    def test_stale_helpers_are_caught(self):
        stale = fpu_cache.HELPERS.replace("    lift32_stack_push_tag(&f->top);\n", "")
        stale = stale.replace("    unsigned empty=lift32_stack_pop_tag(&f->top);\n", "    unsigned empty=0;\n")
        self.assertNotEqual(stale, fpu_cache.HELPERS)
        code, out = self.run_probe("tags_stale_window", stale, True)
        self.assertNotEqual(code, 0, "the differential probe must reject the tag-free gen82 helpers")
        self.assertIn("FAIL", out)


if __name__ == "__main__":
    unittest.main()
