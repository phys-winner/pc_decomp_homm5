"""android/host/granny_native.c (Tribes of the East) against the production bodies of granny2.dll 2.5.0.5.

The kernel replaces the controlled-animation callback 0x50016F40 (AccumulateBindingState). The oracle is
the exact production code tools/build_android.py compiles for it (override_source: x87 rounding and
locals, the FPU cache, the call protocol, separate guest memory): 0x50016F40 and the transitive closure
of its direct callees inside granny2 (the control's weight, clock and loop flags, the track and curve
sampling, the knot search, the window builder, the pose accumulation) plus the 26 B-spline samplers of
the tables 0x50056648/0x500566E8, which the oracle reaches through void_resolve like the game. Only
what cannot run here is a stub: the timer registration 0x50034610 and the LOD blend 0x50001690 (both
unreachable while the timer is registered and the allowed error is 0: a call is an event that fails
the case), and the error logger's formatter 0x50037320 and callback 0x500294C0 (events with their
arguments). The guest arena holds the real image of generated/input/granny2.dll at 0x50000000 (the
float constants, the sampler tables, the timer and window globals), synthetic animation data above it
and the guest stack at the top.

Every case runs the oracle once and then gn_accumulate with prefetch 0, 1 and 2 (modes 4, 2 and 5: no,
the default and the farther look-ahead) on the same restored input, with the same __rdtsc values, and
compares the eight registers, the lazy flags, the back-edge counter, void_fpu_cmp, x87 live values/shadows/depth, the
control word and its masks, the event log (each machine hand-over through recomp_yield_hook, each logger
call and foreign sampler, with a digest of the live guest state at that moment) and all guest memory
except the stack below the final ESP. The hand-over hook scribbles below the published ESP and changes
later bones' pose entries, LOD errors and source tracks at fixed hand-overs, so a kernel that keeps live
data below its ESP or caches what the original re-reads per bone fails too. Cases that must decline
(non-zero allowed error, timer not registered) must return 0 and change nothing at all.

Two mismatches outside the kernel's assumptions are kept reproducible as expected failures: with the
look-ahead (prefetch 1 and 2) a knot search done ahead is reused although the curve's knots changed in
between (probe option alias=1), and in every mode the control loaded before 0x50016680 is used after a
hand-over at which another thread switched the binding's control (alias=2). Granny's data never does
either; the default run's hand-overs change only what both sides read again for every bone.

    probe.exe [cases=N] [only=K] [modes=012] [alias=1|alias=2] [verbose] [depths] [details=N] [stop]
"""
import concurrent.futures
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import time
import unittest

import pefile

from test_mmx_packed import CLANG, command, environment, pc_header
from test_static_tls import ROOT

sys.path.insert(0, str(ROOT / "tools"))
from editions import generated_root, protocol_root
from granny_native_gen import SAMPLERS as GENERATED_SAMPLERS

HERE = ROOT / "build/tests/granny-native"


def here(edition="toe"):
    """The work folder of an edition's oracle and probes (granny2.dll is the same code in all three)."""
    return HERE if edition == "toe" else ROOT / f"build/tests/granny-native-{edition}"


def image_of(edition="toe"):
    return IMAGE if edition == "toe" else ROOT / f"generated/{edition}/input/granny2.dll"
SOURCE = ROOT / "android/host/granny_native.c"
SAMPLERS_INC = ROOT / "android/host/granny_samplers.inc"
IMAGE = ROOT / "generated/input/granny2.dll"

# the sampler addresses of the tables 0x50056648/0x500566E8, as the include's generator lists them
SAMPLERS = [address for address, _degree, _dimension, _normalized in GENERATED_SAMPLERS]
assert len(SAMPLERS) == 26 == len(set(SAMPLERS))
# 0x50034610 timer registration, 0x50001690 LOD blend, 0x50037320 the logger's formatter, 0x500294C0 its callbacks
STUBS = ["50034610", "50001690", "50037320", "500294C0"]
ROOTS = ["50016F40", *SAMPLERS]

EXTRACT = r'''
import json, re, sys
from pathlib import Path
sys.path.insert(0, str(Path.cwd() / "tools"))
import build_android as builder
from editions import generated_root
spec = json.load(sys.stdin)
builder.configure_edition(spec["edition"])
builder.PGO_USE = True
builder.OUT = Path(spec["output"])
root = generated_root(spec["edition"]) / "granny2-x86"
start = re.compile(r"^void (sub_[0-9A-F]{8}(?:_lifted)?)\(void\) \{$", re.M)
call = re.compile(r"\bRECOMP_(?:CALL|TAIL)(?:_P)?\(\s*sub_([0-9A-F]{8})\b")
where = {}
for path in sorted(root.glob("granny2_*.c")):
    for m in start.finditer(path.read_text(encoding="utf-8", errors="replace")):
        if not m[1].endswith("_lifted"):
            where.setdefault(m[1][4:], path.name)
prepared = {}
def unit(name):
    if name not in prepared:
        path, _ = builder.override_source(root / name, local_xmm=True)
        prepared[name] = path.read_bytes().replace(b"\r\n", b"\n").decode("utf-8")
    return prepared[name]
def body(address):
    text = unit(where[address])
    i = text.index("\nvoid sub_%s(void) {\n" % address) + 1
    return text[i:text.index("\n}\n", i) + 3]
def calls_of(address):
    # A dedup wrapper's guest calls live in the static helper, which is the body
    # the oracle compiles. Walk that helper or the closure misses its callees.
    own = body(address)
    match = re.search(r"\b(h5_dedup_[0-9A-F]{8})\(", own)
    if not match:
        return call.findall(own)
    text = unit(where[address])
    start_at = text.find("static void %s(" % match.group(1))
    if start_at < 0:
        raise SystemExit("dedup helper %s missing" % match.group(1))
    helper = text[start_at:text.index("\n}\n", start_at) + 3]
    return call.findall(helper)
HELPER = re.compile(r"^__attribute__\(\(noinline, not_tail_called, no_profile_instrument_function\)\)\nstatic void (h5_dedup_[0-9A-F]{8})\(", re.M)
def without_unused_helpers(gap, needed):
    parts, cursor = [], 0
    for found in HELPER.finditer(gap):
        end = gap.index("\n}\n", found.start()) + 3
        if found.group(1) in needed:
            continue
        parts.append(gap[cursor:found.start()])
        cursor = end
    parts.append(gap[cursor:])
    return "".join(parts)
stubs = set(spec["stubs"])
todo, closure = list(spec["roots"]), []
while todo:
    address = todo.pop()
    if address in closure or address in stubs:
        continue
    if address not in where:
        raise SystemExit("granny2 function sub_%s not found" % address)
    closure.append(address)
    todo.extend(calls_of(address))
# Each unit keeps its top-level text (the macro blocks in force for each body, the FPU-cache helpers)
# and the bodies of the closure, in their production order. A shared helper is kept once, with the
# wrapper that calls it, and dropped when this closure never enters it.
units = {}
for name in sorted({where[a] for a in closure}):
    text = unit(name)
    kept = {a for a in closure if where.get(a) == name}
    needed = set()
    for address in kept:
        needed.update(re.findall(r"\b(h5_dedup_[0-9A-F]{8})\(", body(address)))
    out, pos = [], 0
    for m in start.finditer(text):
        end = text.index("\n}\n", m.start()) + 3
        gap = without_unused_helpers(text[pos:m.start()], needed)
        # A dropped dedup wrapper leaves its attribute in the gap. That attribute
        # is not a declaration, so the oracle file would not compile.
        if m[1][4:] not in closure and gap.endswith(
                "__attribute__((noinline, no_profile_instrument_function))\n"):
            gap = gap[:-len("__attribute__((noinline, no_profile_instrument_function))\n")]
        out.append(gap)
        if m[1][4:] in closure:
            out.append(text[m.start():end])
        pos = end
    out.append(without_unused_helpers(text[pos:], needed))
    units[name] = "".join(out)
referenced = sorted({s for t in units.values() for s in re.findall(r"\bsub_([0-9A-F]{8})\b", t)})
indirect = sorted(a for a in closure if re.search(r"RECOMP_I(?:CALL|TAIL)", body(a)))
defines = [flag for flag in builder.COMMON + builder.module_compile_flags("granny2-x86")
           if flag.startswith("-DRECOMP_X87_")]
print(json.dumps({"units": units, "closure": sorted(closure), "referenced": referenced, "indirect": indirect,
                  "defines": defines}))
'''

TRANSFORM_INPUTS = [
    "tools/build_android.py", "tools/protocol_transform.py", "tools/x87_locals.py", "tools/fpu_cache.py",
    "tools/port_patches.py", "tools/native_routes.py", "tools/index_region.py", "tools/editions.py",
    "tools/call_protocol.py", "tools/dedup_transform.py", "android/runtime/recomp_types.h",
    "config/toe.patches.json",
]


def generated_digest(edition="toe"):
    digest = hashlib.sha256()
    for path in sorted((generated_root(edition) / "granny2-x86").glob("granny2_*.c")):
        digest.update(path.name.encode())
        digest.update(path.read_bytes())
    inputs = [ROOT / name for name in TRANSFORM_INPUTS] + [ROOT / f"config/{edition}.patches.json"]
    inputs += [protocol_root(edition) / "summary.json", protocol_root(edition) / "x87.json"]
    for path in inputs:
        digest.update(path.as_posix().encode())
        digest.update(path.read_bytes() if path.is_file() else b"<missing>")
    return digest.hexdigest()


def production_units(edition="toe"):
    """The pruned production units of the oracle (the edition's build), cached by their inputs."""
    cache = here(edition) / "production.json"
    spec = {"roots": ROOTS, "stubs": STUBS, "output": str(here(edition) / "prepared"), "edition": edition}
    key = digest_text(json.dumps(spec, sort_keys=True), EXTRACT)
    generated = generated_digest(edition)
    if cache.is_file():
        stored = json.loads(cache.read_text(encoding="utf-8"))
        if stored.get("key") == key and stored.get("generated") == generated:
            return stored["extracted"]
    here(edition).mkdir(parents=True, exist_ok=True)
    done = subprocess.run([sys.executable, "-X", "utf8", "-B", "-c", EXTRACT], cwd=ROOT, input=json.dumps(spec),
                          capture_output=True, text=True, encoding="utf-8", timeout=1800)
    if done.returncode:
        raise AssertionError(done.stdout + done.stderr)
    extracted = json.loads(done.stdout)
    cache.write_text(json.dumps({"key": key, "generated": generated, "extracted": extracted}), encoding="utf-8")
    return extracted


def runtime_header():
    """recomp_types.h for the PC: pc_header, then a deterministic __rdtsc both sides read."""
    text = pc_header((ROOT / "android/runtime/recomp_types.h").read_text())
    marker = "/* Unused ARM-only RDTSC implementation omitted. */"
    assert text.count(marker) == 1
    return text.replace(marker, "/* PC differential test: the same counter values for the oracle and the kernel. */\n"
                                "uint64_t harness_rdtsc(void);\n#define __rdtsc() harness_rdtsc()", 1)


HOST_SHIM = r'''/* host.h for the PC differential test of granny_native.c */
#ifndef VOID_HOST_H
#define VOID_HOST_H
#include "recomp_types.h"
#include <stdarg.h>
const char *void_data_dir(void);
void void_log(const char *format, ...);
uint64_t void_perf_now_ns(void);
_Noreturn void void_fatal(const char *format, ...);
typedef void (*void_fn)(void);
void void_dispatch_add(uint32_t va, void_fn fn);
#endif
'''

KERNEL = r'''/* The kernel with its static functions reachable from the probe. */
#include "granny_native.c"
int kernel_accumulate(uint32_t entry, int prefetch) { return gn_accumulate(entry, prefetch); }
unsigned long long kernel_counter(int which) { return which == 0 ? st.wraps : which == 1 ? st.foreign : 0; }
'''

PROBE = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "recomp_types.h"

__declspec(dllimport) void *__stdcall VirtualAlloc(void *address, size_t size, unsigned long type, unsigned long protect);

/* ------------------------------------------------------------ the machine */
uint32_t g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi;
uint32_t g_flag_k, g_flag_a, g_flag_b, g_flag_cf, g_backedges, g_cur_func;
uint32_t g_enter_trace[1024], g_enter_idx;
uint64_t g_mm[8];
xmm_t g_xmm[8];
uint32_t g_mxcsr;
double g_st_win[RECOMP_X87_SLOTS];
int64_t g_st_i64_win[RECOMP_X87_SLOTS];
int g_fp_sp, g_fp_top, void_fpu_cmp;
uint16_t g_fpu_cw;
uint16_t g_fpu_sw, g_fpu_tw = 0xffff; unsigned g_fpu_top_bias;
int void_lift32_span(uintptr_t memory, unsigned bytes, unsigned write, uint32_t pc) { (void)memory; (void)bytes; (void)write; (void)pc; return 1; }
uint64_t g_fp_round_mask, g_fp_store_mask;
void (*recomp_yield_hook)(void);

static unsigned log_lines;
const char *void_data_dir(void) { return "."; }
void void_log(const char *format, ...) { (void)format; ++log_lines; }
uint64_t void_perf_now_ns(void) { return 0; }
void void_dispatch_add(uint32_t va, void (*fn)(void)) { (void)va; (void)fn; }
void void_fatal(const char *format, ...) { fprintf(stderr, "FATAL %s\n", format); exit(3); }
void void_lift_trap(uint32_t address, const char *instruction) { fprintf(stderr, "LIFT TRAP %08X %s\n", address, instruction); exit(3); }

/* rdtsc: a counter reset before each run, so both sides read the same values */
static uint64_t tsc_base, tsc_step, tsc_now;
static unsigned tsc_calls;
uint64_t harness_rdtsc(void) { uint64_t v = tsc_now; tsc_now += tsc_step; ++tsc_calls; return v; }
static void tsc_reset(void) { tsc_now = tsc_base; tsc_calls = 0; }

int kernel_accumulate(uint32_t entry, int prefetch);
unsigned long long kernel_counter(int which);
void sub_50016F40(void);
#define SAMPLER_LIST @SAMPLERS@
#define X(a) void sub_##a(void);
SAMPLER_LIST
#undef X
static const uint32_t sampler_address[] = {
#define X(a) 0x##a##u,
SAMPLER_LIST
#undef X
};
#define SAMPLER_COUNT (sizeof sampler_address / sizeof sampler_address[0])
static recomp_func_t sampler_body[] = {
#define X(a) sub_##a,
SAMPLER_LIST
#undef X
};

/* ------------------------------------------------------------ guest arena */
#define ARENA 0x50000000u
#define ARENA_SIZE 0x240000u
#define IMAGE_SIZE 0x86000u
#define DATA 0x50100000u
#define DATA_END 0x501F0000u
#define STACK_LOW 0x50200000u
#define STACK_TOP 0x50240000u
#define TIMER_CURRENT 0x5005A470u
#define TIMER_FLAG 0x5005DE24u
#define TIMER_BLOCK 0x5005DE34u
#define TABLE_PLAIN 0x50056648u
#define TABLE_NORMAL 0x500566E8u
#define WINDOW_LOW 0x50076380u
#define WINDOW_HIGH 0x50076560u
#define FOREIGN_A 0x5001EF00u
#define FOREIGN_B 0x5001F000u
#define FRAME_ESP 0xD8u                 /* E - ESP after the prologue (sub esp, 0xCC; push esi; push edi) */

static uint8_t pristine[IMAGE_SIZE];
static uint8_t input_mem[ARENA_SIZE], oracle_mem[ARENA_SIZE];
static uint8_t *arena_host(void) { return (uint8_t *)GPTR(ARENA); }

/* ------------------------------------------------------------ random */
static uint32_t rs;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static uint32_t below(uint32_t n) { return n ? rnd() % n : 0; }
static int chance(uint32_t percent) { return below(100) < percent; }
static uint32_t fb(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }
static float bf(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
static float frand(float lo, float hi) { return lo + (hi - lo) * (float)(rnd() >> 8) * (1.0f / 16777216.0f); }
static const uint32_t SPECIAL[16] = {0x00000000u, 0x80000000u, 0x3F800000u, 0xBF800000u, 0x7F800000u, 0xFF800000u,
    0x7FC00000u, 0xFFC00001u, 0x7F800001u, 0x7FA00000u, 0x00000001u, 0x80400000u, 0x7F7FFFFFu, 0x3F7FFFFFu,
    0x3A83126Fu, 0xFFC0BEEFu};
static const uint32_t NANS[6] = {0x7FC00000u, 0xFFC00000u, 0x7FC12345u, 0xFFE00001u, 0x7F800001u, 0x7FBFFFFFu};
static uint32_t value_bits(void)
{
    uint32_t r = below(100);
    if (r < 4) return SPECIAL[below(16)];
    if (r < 6) return rnd();
    return fb(frand(-2.0f, 2.0f));
}
static uint32_t soup_at(uint32_t a, uint32_t seed)
{
    uint32_t h = (a ^ seed) * 0x9E3779B1u;
    h ^= h >> 15; h *= 0x85EBCA77u; h ^= h >> 13;
    if ((h & 7u) == 0) return SPECIAL[(h >> 3) & 15u];
    if ((h & 7u) == 1) return h;
    return fb((float)(int32_t)((h >> 9) & 0xFFFFu) * (1.0f / 8192.0f) - 4.0f);
}

/* ------------------------------------------------------------ the case */
enum { F_RANDOM = 0, F_EARLY = 6, F_NOBONES, F_MODE2, F_DEEP, F_WRAP, F_ERRORS, F_TIMER, F_NAN, F_ALLOWED, F_NOTIMER };
static const char *family_name(unsigned f)
{
    static const char *names[16] = {"random", "random", "random", "random", "random", "random", "early-exit",
        "no-bones", "accumulation-mode-2", "deep-knots", "wrapping-windows", "error-paths", "timer-aliasing",
        "nan", "allowed-error", "timer-unregistered"};
    return names[f & 15u];
}
typedef struct {
    unsigned index, family, valid;
    uint32_t seed, E, binding, control, pose, entries, bt0, skeleton, allowed, cb, parent;
    int32_t first, count, lo, hi;
    uint32_t last_entry, last_track, tracks[8], control2;
    unsigned ntracks;
    float clock, step;
    int32_t frame_estimate;
} case_t;
static case_t C;
static int verbose;

/* ------------------------------------------------------------ events */
enum { EV_YIELD = 1, EV_FORMAT, EV_LOG, EV_FOREIGN, EV_TIMER_REGISTRATION, EV_LOD_BLEND };
typedef struct { uint32_t kind, v[7]; uint64_t digest; } event_t;
#define MAX_EVENTS 16384
static event_t events[2][MAX_EVENTS];
static unsigned nevents[2], overflow[2];
static int side;                        /* 0 the oracle, 1 the kernel */
static uint32_t watch_lo[24], watch_hi[24];
static unsigned nwatch;
static uint32_t comparable_pose_float(uint32_t address, uint32_t bits)
{
#ifdef RECOMP_X87_LEAN
    /* Only the sixteen float TRS fields have LLVM's free NaN payload choice.
     * Pose flags, counts, IDs, pointers and every other guest byte stay exact. */
    if (address >= C.entries + 80u * (uint32_t)C.lo && address < C.entries + 80u * (uint32_t)C.hi) {
        uint32_t field = (address - C.entries) % 80u;
        if (field >= 0x0Cu && field < 0x4Cu &&
            (bits & 0x7F800000u) == 0x7F800000u && (bits & 0x007FFFFFu)) return 0x7FC00000u;
    }
#endif
    return bits;
}
static void watch(uint32_t lo, uint32_t hi)
{
    lo &= ~3u; hi = (hi + 3u) & ~3u;
    if (lo < ARENA) lo = ARENA;
    if (hi > ARENA + ARENA_SIZE) hi = ARENA + ARENA_SIZE;
    if (lo < hi && nwatch < 24) { watch_lo[nwatch] = lo; watch_hi[nwatch++] = hi; }
}
/* the live guest state an event must see the same on both sides (never the stack below E + 4) */
static uint64_t digest(void)
{
    uint64_t h = 0x9E3779B97F4A7C15ull;
    for (unsigned w = 0; w < nwatch; ++w)
        for (uint32_t a = watch_lo[w]; a < watch_hi[w]; a += 4u) {
            h ^= comparable_pose_float(a, MEM32(a));
            h *= 0x100000001B3ull;
            h ^= h >> 29;
        }
    return h;
}
static void record(uint32_t kind, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e, uint32_t f, uint32_t g)
{
    if (nevents[side] >= MAX_EVENTS) { overflow[side] = 1; return; }
    event_t *x = &events[side][nevents[side]++];
    memset(x, 0, sizeof *x);
    x->kind = kind; x->v[0] = a; x->v[1] = b; x->v[2] = c; x->v[3] = d; x->v[4] = e; x->v[5] = f; x->v[6] = g;
    x->digest = digest();
}

/* ------------------------------------------------------------ hand-over */
static unsigned yields, yield_policy, yields_loop, yields_inner;
static unsigned depth_histogram[2][0x400];      /* E - ESP at each hand-over, per side */
static void test_yield(void)
{
    ++yields;
    const uint32_t esp_ok = g_esp >= STACK_LOW + 0x1000u && g_esp <= C.E - FRAME_ESP;
    record(EV_YIELD, yields, esp_ok, g_backedges, 0, 0, 0, 0);
    if (side == 0) { if (g_esp == C.E - FRAME_ESP) ++yields_loop; else ++yields_inner; }
    const uint32_t depth = C.E - g_esp;
    if (depth < 0x400u) ++depth_histogram[side][depth];
    if (verbose) printf("    %s hand-over %u at E-0x%X\n", side ? "native" : "original", yields, depth);
    /* the machine changes hands: the stack below ESP is free, later bones' inputs may change */
    if (yield_policy & 1u)
        for (uint32_t i = 1; i <= 96; ++i) MEM32(g_esp - 4u * i) = 0x5CA1AB1Eu ^ (yields * 131u + i);
    if ((yield_policy & 2u) && yields == 2 && C.last_entry) MEM32(C.last_entry + 0x4Cu) ^= 1u;
    if ((yield_policy & 4u) && yields == 1 && C.last_track) MEM32(C.last_track + 0x10u) ^= 0x80000000u;
    if ((yield_policy & 8u) && yields == 3 && C.last_track && C.ntracks)
        MEM32(C.last_track + 4u) = C.tracks[(yields + 1u) % C.ntracks];
    /* experiment alias=2 only: another thread switches the binding's control at the first hand-over */
    if ((yield_policy & 16u) && yields == 1 && C.control2) MEM32(C.binding) = C.control2;
}

/* ------------------------------------------------------------ stubs */
/* 0x50034610: the timer registration, never reached while the block is registered */
void sub_50034610(void) { record(EV_TIMER_REGISTRATION, MEM32(g_esp + 4u), 0, 0, 0, 0, 0, 0); g_eax = C.cb; g_esp += 4u; }
/* 0x50001690: the LOD blend, never reached with no allowed error */
void sub_50001690(void) { record(EV_LOD_BLEND, 0, 0, 0, 0, 0, 0, 0); g_esp += 4u; }
/* 0x50037320: the logger's formatter (size, buffer, format, &va_list) */
void sub_50037320(void)
{
    const uint32_t s = g_esp, list = MEM32(MEM32(s + 16u));
    record(EV_FORMAT, MEM32(s + 4u), MEM32(s + 8u), MEM32(s + 12u), MEM32(list), MEM32(list + 4u), MEM32(list + 8u),
           MEM32(list + 12u));
    g_eax = 0x40u; g_ecx = 0x13579BDFu; g_edx = 0x2468ACE0u; g_esp += 4u;
}
/* 0x500294C0: the logger's callback dispatch (level, category, text, buffer) */
void sub_500294C0(void)
{
    const uint32_t s = g_esp;
    record(EV_LOG, MEM32(s + 4u), MEM32(s + 8u), MEM32(s + 12u), MEM32(s + 16u), 0, 0, 0);
    g_eax = 0x77u; g_ecx = 0x31415926u; g_edx = 0x27182818u; g_esp += 4u;
}
/* a sampler outside the known entries: cdecl (ti, pi, t, result) */
static void foreign_sampler(void)
{
    const uint32_t s = g_esp, ti = MEM32(s + 4u), pi = MEM32(s + 8u), clock = MEM32(s + 12u), out = MEM32(s + 16u);
    record(EV_FOREIGN, ti, pi, clock, out, MEM32(ti), MEM32(pi), MEM32(pi + 4u));
    MEM32(out) = MEM32(pi) ^ clock;
    MEM32(out + 4u) = MEM32(ti) + 0x01000000u;
    MEM32(out + 8u) = MEM32(pi + 4u) ^ 0x80000000u;
    g_eax = 0xF0F0F0F0u; g_ecx = clock; g_edx = out; g_esp += 4u;
}

static unsigned resolved[64];
static recomp_func_t production_sampler(uint32_t va)
{
    for (unsigned i = 0; i < SAMPLER_COUNT; ++i)
        if (sampler_address[i] == va) { if (side == 0) ++resolved[i]; return sampler_body[i]; }
    return 0;
}
recomp_func_t void_resolve(uint32_t va)
{
    recomp_func_t fn = production_sampler(va);
    if (fn) return fn;
    if (va == FOREIGN_A) return foreign_sampler;
    if (va >= FOREIGN_B && va < FOREIGN_B + 80u * 16u && !(va & 15u)) {
        /* an unknown address standing for a slot's own production sampler */
        const uint32_t slot = (va - FOREIGN_B) / 16u, table = slot < 40u ? TABLE_PLAIN : TABLE_NORMAL;
        uint32_t real;
        memcpy(&real, pristine + (table - ARENA) + 4u * (slot % 40u), 4);
        fn = production_sampler(real);
        if (fn) return fn;
    }
    fprintf(stderr, "UNRESOLVED guest target %08X (case %u)\n", va, C.index);
    exit(5);
}

/* ------------------------------------------------------------ state */
typedef struct {
    uint32_t r[8], f[4], edges, cur;
    int top, sp, cmp;
    uint16_t status, tags;
    unsigned bias;
    uint32_t cw;
    uint64_t round_mask, store_mask;
    double live[8];
    int64_t integer[8];
} cpu_t;
static const char *REG[8] = {"EAX", "ECX", "EDX", "EBX", "ESP", "EBP", "ESI", "EDI"};
static void take(cpu_t *c)
{
    memset(c, 0, sizeof *c);
    c->r[0] = g_eax; c->r[1] = g_ecx; c->r[2] = g_edx; c->r[3] = g_ebx; c->r[4] = g_esp; c->r[5] = g_ebp; c->r[6] = g_esi;
    c->r[7] = g_edi; c->f[0] = g_flag_k; c->f[1] = g_flag_a; c->f[2] = g_flag_b; c->f[3] = g_flag_cf;
    c->edges = g_backedges; c->cur = g_cur_func; c->top = g_fp_top; c->sp = g_fp_sp; c->cmp = void_fpu_cmp;
    c->cw = g_fpu_cw; c->round_mask = g_fp_round_mask; c->store_mask = g_fp_store_mask;
    c->status = g_fpu_sw; c->tags = g_fpu_tw; c->bias = g_fpu_top_bias;
    for (int i = 0; i < g_fp_top && i < 8; ++i) { c->live[i] = g_st[i]; c->integer[i] = g_st_i64[i]; }
}
static void put(const cpu_t *c)
{
    g_eax = c->r[0]; g_ecx = c->r[1]; g_edx = c->r[2]; g_ebx = c->r[3]; g_esp = c->r[4]; g_ebp = c->r[5]; g_esi = c->r[6];
    g_edi = c->r[7]; g_flag_k = c->f[0]; g_flag_a = c->f[1]; g_flag_b = c->f[2]; g_flag_cf = c->f[3];
    g_backedges = c->edges; g_cur_func = c->cur; g_fp_top = c->top; g_fp_sp = c->sp; void_fpu_cmp = c->cmp;
    g_fpu_cw = (uint16_t)c->cw; g_fp_round_mask = c->round_mask; g_fp_store_mask = c->store_mask;
    g_fpu_sw = c->status; g_fpu_tw = c->tags; g_fpu_top_bias = c->bias;
}
static cpu_t cpu_in;
static double win_in[RECOMP_X87_SLOTS];
static int64_t win_i64_in[RECOMP_X87_SLOTS];
static void (*hook_in)(void);
static void restore_input(void)
{
    memcpy(arena_host(), input_mem, ARENA_SIZE);
    put(&cpu_in);
    memcpy(g_st_win, win_in, sizeof win_in);
    memcpy(g_st_i64_win, win_i64_in, sizeof win_i64_in);
    recomp_yield_hook = hook_in;
    tsc_reset();
    yields = 0;
}

/* ------------------------------------------------------------ data */
static uint32_t heap;
static uint32_t alloc(uint32_t bytes)
{
    heap += 0x100u + 4u * below(0x80);          /* a margin of soup before every block */
    const uint32_t p = heap;
    heap += (bytes + 3u) & ~3u;
    if (heap + 0x400u > DATA_END) { fprintf(stderr, "probe heap overflow (case %u)\n", C.index); exit(7); }
    return p;
}
static void fill_values(uint32_t va, uint32_t count) { for (uint32_t i = 0; i < count; ++i) MEM32(va + 4u * i) = value_bits(); }
static void sort_floats(float *v, int32_t n)
{
    for (int32_t i = 1; i < n; ++i) {
        float x = v[i];
        int32_t j = i - 1;
        while (j >= 0 && v[j] > x) { v[j + 1] = v[j]; --j; }
        v[j + 1] = x;
    }
}

static const uint32_t DIMS[3] = {3, 4, 9};
static void make_curve(uint32_t curve, uint32_t dim)
{
    const unsigned f = C.family;
    int32_t degree;
    uint32_t r = below(100);
    if ((f == F_ERRORS && r < 35) || r < 2) { static const int32_t bad[5] = {-2, -1, 4, 5, 6}; degree = bad[below(5)]; }
    else if (f == F_WRAP) degree = 2 + (int32_t)below(2);
    else degree = (int32_t)below(4);
    int kind;                       /* 0 none, 1 per frame, 2 constant, 3 negative count, 4 spline, 5 deep spline */
    r = below(100);
    if (f == F_DEEP) kind = r < 75 ? 5 : 4;
    else if (f == F_WRAP) kind = r < 85 ? 4 : 2;
    else kind = r < 10 ? 0 : r < 24 ? 1 : r < 33 ? 2 : r < 36 ? 3 : 4;
    int32_t knots = 0, controls = 0;
    uint32_t kp = 0, cp = 0;
    if (kind == 0) {
        if (chance(50)) { kp = alloc(64); cp = alloc(64); fill_values(cp, 16); }
    } else if (kind == 1) {
        int32_t frames = C.frame_estimate >= 0 && C.frame_estimate < 4096 ? C.frame_estimate : 4;
        uint32_t nframes = 1u + below((uint32_t)frames + 4u);
        controls = (int32_t)(dim * nframes);
        r = below(100);
        if (r < 10) controls = 1 + (int32_t)below(dim);
        else if (r < 13) controls = -1 - (int32_t)below(4);
        const uint32_t n = (uint32_t)(controls > (int32_t)dim ? controls : (int32_t)dim) + 16u;
        cp = alloc(4u * n);
        fill_values(cp, n);
        if (chance(50)) { kp = alloc(16); fill_values(kp, 4); }
    } else if (kind == 2 || kind == 3) {
        knots = kind == 2 ? 1 : -1 - (int32_t)below(4);
        controls = chance(70) ? (int32_t)dim : (int32_t)below(3u * dim) - 1;
        cp = alloc(4u * (dim + 16u));
        fill_values(cp, dim + 16u);
        if (chance(50)) { kp = alloc(16); fill_values(kp, 4); }
    } else {
        knots = kind == 5 ? 100 + (int32_t)below(501) : f == F_WRAP ? 2 + (int32_t)below(5) : 2 + (int32_t)below(39);
        static float v[700];
        const float t = C.clock;
        float lo, hi;
        if (!isfinite(t)) { lo = frand(-1.0f, 1.0f); hi = lo + frand(0.0f, 3.0f); }
        else switch (below(4)) {
            case 0: lo = t + frand(0.01f, 1.0f); hi = lo + frand(0.0f, 2.0f); break;   /* the clock before the knots */
            case 1: hi = t - frand(0.01f, 1.0f); lo = hi - frand(0.0f, 2.0f); break;   /* after them */
            default: lo = t - frand(0.0f, 2.0f); hi = t + frand(0.0f, 2.0f); break;    /* inside */
        }
        for (int32_t i = 0; i < knots; ++i) v[i] = i && chance(15) ? v[i - 1] : frand(lo, hi);
        sort_floats(v, knots);
        if (chance(10)) for (int32_t i = 1; i < knots; ++i) v[i] = v[0];             /* all equal */
        if (isfinite(t) && t >= lo && t <= hi && chance(30)) { v[below((uint32_t)knots)] = t; sort_floats(v, knots); }
        if (chance(3) || (f == F_NAN && chance(15))) v[below((uint32_t)knots)] = bf(NANS[below(6)]);
        if (chance(3)) for (int32_t i = 0; i < knots; ++i) v[i] = frand(lo, hi);    /* unsorted */
        v[knots] = hi + frand(0.0f, 1.0f);           /* the search may read one past the end */
        v[knots + 1] = v[knots] + 1.0f;
        kp = alloc(4u * (uint32_t)(knots + 2));
        for (int32_t i = 0; i < knots + 2; ++i) MEM32(kp + 4u * (uint32_t)i) = fb(v[i]);
        controls = knots * (int32_t)dim;
        const uint32_t n = (uint32_t)(knots + 2) * dim;
        cp = alloc(4u * n);
        fill_values(cp, n);
        if (f == F_NAN) for (uint32_t i = 0; i < n; ++i) if (chance(10)) MEM32(cp + 4u * i) = NANS[below(6)];
    }
    MEM32(curve) = (uint32_t)degree;
    MEM32(curve + 4u) = (uint32_t)knots;
    MEM32(curve + 8u) = kp;
    MEM32(curve + 12u) = (uint32_t)controls;
    MEM32(curve + 16u) = cp;
}
static uint32_t make_track(void)
{
    const uint32_t t = alloc(64);
    MEM32(t) = rnd();
    for (uint32_t c = 0; c < 3; ++c) make_curve(t + 4u + 20u * c, DIMS[c]);
    return t;
}
static float weight_value(void)
{
    uint32_t r = below(100);
    if (r < 40) return 1.0f;
    if (r < 50) return 0.5f;
    if (r < 55) return 0.0f;
    if (r < 58) return bf(NANS[below(6)]);
    if (r < 61) return -frand(0.0f, 1.0f);
    if (r < 63) return bf(0x3A83126Fu);               /* 0.001: at the threshold */
    if (r < 65) return bf(0x3A831270u);               /* just above it */
    return frand(0.0f, 1.5f);
}
static uint32_t make_mask(int32_t range)
{
    const uint32_t m = alloc(12);
    MEM32(m) = fb(chance(60) ? 1.0f : weight_value());
    const int32_t n = chance(10) ? -1 - (int32_t)below(3) : (int32_t)below((uint32_t)(range > 0 ? range : 0) + 4u);
    MEM32(m + 4u) = (uint32_t)n;
    const uint32_t count = (uint32_t)(n > 0 ? n : 0) + 4u, w = alloc(4u * count);
    for (uint32_t i = 0; i < count; ++i) MEM32(w + 4u * i) = fb(weight_value());
    MEM32(m + 8u) = w;
    return m;
}

static const uint16_t CONTROL_WORDS[8] = {0x0C7F, 0x027F, 0x007F, 0x0E7F, 0x047F, 0x037F, 0x087F, 0x0F7F};
static void setup(unsigned index)
{
    memset(&C, 0, sizeof C);
    C.index = index;
    C.family = index % 16u;
    C.seed = index * 0x9E3779B9u + 0x2545F491u;
    rs = C.seed | 1u;
    for (int i = 0; i < 8; ++i) rnd();
    const unsigned f = C.family;
    C.valid = f != F_ALLOWED && f != F_NOTIMER;

    /* the image, an empty gap, soup for the data and the stack */
    memcpy(arena_host(), pristine, IMAGE_SIZE);
    memset(arena_host() + IMAGE_SIZE, 0, DATA - ARENA - IMAGE_SIZE);
    for (uint32_t a = DATA; a < STACK_TOP; a += 4u) MEM32(a) = soup_at(a, C.seed);
    heap = DATA;

    /* granny's error logger state */
    MEM32(0x5006E934u) = below(6);
    MEM8(0x5006E938u) = (uint8_t)(chance(15) ? 1 : 0);
    MEM32(0x50066838u) = chance(15) ? 0x50123450u : 0u;
    MEM8(0x5006E840u + 0x15u) = (uint8_t)(chance(30) ? 1 : 0);

    /* the sampler tables: same-degree swaps reach all 26 samplers; missing and foreign entries */
    static const uint32_t used_table[3] = {TABLE_PLAIN, TABLE_NORMAL, TABLE_PLAIN};
    if (f == F_ERRORS || chance(30)) {
        for (uint32_t d = 0; d < 4; ++d) {
            uint32_t p[10], n[10];
            memcpy(p, pristine + (TABLE_PLAIN - ARENA) + 40u * d, 40);
            memcpy(n, pristine + (TABLE_NORMAL - ARENA) + 40u * d, 40);
            const uint32_t pos[4] = {p[1], p[2], p[3], d ? n[3] : p[3]};
            const uint32_t ori[2] = {n[4], p[4]};
            const uint32_t ss[4] = {p[9], p[1], p[2], p[3]};
            MEM32(TABLE_PLAIN + 4u * (3u + 10u * d)) = pos[below(4)];
            MEM32(TABLE_NORMAL + 4u * (4u + 10u * d)) = ori[below(2)];
            MEM32(TABLE_PLAIN + 4u * (9u + 10u * d)) = ss[below(4)];
        }
    }
    for (int k = 0; k < 3; ++k) {
        if (!(f == F_ERRORS ? chance(60) : chance(5))) continue;
        const uint32_t c = below(3), d = below(4), table = used_table[c], index10 = DIMS[c] + 10u * d;
        const uint32_t slot = (table == TABLE_PLAIN ? 0u : 40u) + index10;
        MEM32(table + 4u * index10) = k == 0 ? 0u : k == 1 ? FOREIGN_A : FOREIGN_B + 16u * slot;
    }

    /* the timers: this callback's block and the current (parent) block */
    uint32_t parent = chance(50) ? MEM32(TIMER_CURRENT) : alloc(0x40);
    uint32_t cb = alloc(0x40);
    for (uint32_t i = 0; i < 0x40; i += 4u) { MEM32(cb + i) = rnd(); if (parent >= DATA) MEM32(parent + i) = rnd(); }
    if (f == F_TIMER) {
        switch (below(5)) {
        case 0: cb = parent + 8u; break;                       /* the blocks overlap */
        case 1: cb = parent; break;
        case 2: cb = TIMER_CURRENT - 4u; break;                /* the callback's count is the current pointer */
        case 3: parent = TIMER_CURRENT - 16u; break;           /* the parent's sum is the current pointer */
        default: break;
        }
        if (parent >= DATA) { MEM32(parent + 16u) = 0xFFFFFFFFu - below(64); MEM32(parent + 20u) = 0xFFFFFFFFu - below(2); }
        MEM32(cb + 8u) = 0xFFFFFFFFu - below(64);
    }
    MEM32(TIMER_CURRENT) = parent;
    MEM32(TIMER_BLOCK) = cb;
    MEM8(TIMER_FLAG) = (uint8_t)((rnd() & 0xFEu) | (f == F_NOTIMER ? 0u : 1u));
    C.cb = cb; C.parent = parent;
    tsc_base = ((uint64_t)rnd() << 32) | rnd();
    if (chance(25)) tsc_base |= 0xFFFFFF00u;
    switch (below(4)) {
    case 0: tsc_step = below(5000); break;
    case 1: tsc_step = 0x100000000ull - below(100); break;
    case 2: tsc_step = ((uint64_t)rnd() << 32) | rnd(); break;
    default: tsc_step = rnd(); break;
    }

    /* the control: clock, loop, weight */
    const uint32_t control = alloc(0x80);
    float duration = frand(0.25f, 4.0f), clock;
    uint32_t r = below(100);
    if ((f == F_NAN && r < 70) || r < 3) clock = bf(NANS[below(4)]);
    else if (r < 10) clock = 0.0f;
    else if (r < 15) clock = duration;
    else clock = frand(0.0f, duration);
    C.clock = clock;
    MEM32(control + 0x2Cu) = (chance(93) ? 1u : 0u) | (chance(30) ? 0x20u : 0u) | (chance(15) ? (rnd() & 0x1Eu) : 0u);
    MEM32(control + 0x34u) = fb(chance(80) ? 0.0f : frand(-0.3f, 0.3f));
    MEM32(control + 0x38u) = fb(clock);
    MEM32(control + 0x3Cu) = fb(chance(70) ? 1.0f : frand(-2.0f, 2.0f));
    MEM32(control + 0x40u) = fb(chance(95) ? duration : bf(SPECIAL[below(16)]));
    MEM32(control + 0x44u) = (uint32_t)((int32_t)below(6) - 1);
    MEM32(control + 0x48u) = chance(30) ? 0u : below(5);
    MEM32(control + 0x50u) = fb(weight_value());
    if (chance(75)) for (uint32_t i = 0x54; i < 0x70; i += 4u) MEM32(control + i) = 0;
    if (f == F_EARLY) {
        switch (below(4)) {
        case 0: MEM32(control + 0x2Cu) &= ~1u; break;                        /* inactive: weight 0 */
        case 1: MEM32(control + 0x50u) = 0x3A83126Fu; break;                  /* exactly 0.001 */
        case 2: MEM32(control + 0x50u) = NANS[below(6)]; break;
        default: MEM32(control + 0x50u) = fb(-frand(0.0f, 2.0f)); break;
        }
    }
    C.control = control;

    /* the time step and the frame the per-frame curves index */
    static const float steps[6] = {1.0f / 30.0f, 1.0f / 15.0f, 0.1f, 0.25f, 0.5f, 1.0f};
    r = below(100);
    float step = r < 2 ? 0.0f : r < 4 ? -1.0f - (float)below(2) : r < 5 ? bf(0x7FC00000u) : steps[below(6)];
    C.step = step;
    const float position = clock / step;
    C.frame_estimate = isfinite(position) && fabsf(position) < 4096.0f ? (int32_t)position : -1;
    const uint32_t info = alloc(16);
    MEM32(info + 8u) = fb(step);

    /* bones */
    int32_t first, count;
    if (f == F_NOBONES) { static const int32_t none[4] = {0, -1, -5, (int32_t)0x80000000}; first = (int32_t)below(12); count = none[below(4)]; }
    else if (f == F_MODE2) { first = chance(85) ? 0 : -1; count = 1 + (int32_t)below(64); }
    else { first = chance(3) ? -1 : chance(50) ? 0 : (int32_t)below(40); count = chance(4) ? 0 : 1 + (int32_t)below(64); }
    C.first = first; C.count = count;
    C.lo = first < 0 ? first : 0;
    C.hi = (count > 0 ? first + count : first) + 2;
    const uint32_t n_entries = (uint32_t)(C.hi - C.lo);

    /* source tracks, bound tracks */
    C.ntracks = 1u + below(6);
    for (unsigned i = 0; i < C.ntracks; ++i) C.tracks[i] = make_track();
    const uint32_t bt_base = alloc(20u * n_entries), bt0 = bt_base - 20u * (uint32_t)C.lo;
    for (int32_t b = C.lo; b < C.hi; ++b) {
        const uint32_t bt = bt0 + 20u * (uint32_t)b;
        MEM32(bt) = chance(5) ? (uint32_t)(-1 - (int32_t)below(3)) : below(C.ntracks + 3u);
        MEM32(bt + 4u) = chance(90) ? C.tracks[below(C.ntracks)] : 0u;
        MEM32(bt + 8u) = rnd();
        MEM32(bt + 0xCu) = chance(90) ? below(3) : rnd();
        r = below(100);
        MEM32(bt + 0x10u) = r < 40 ? 0u : r < 65 ? fb(frand(0.0f, 1.0f)) : r < 85 ? fb(-frand(1e-6f, 1.0f)) :
                            r < 88 ? 0x80000000u : r < 91 ? NANS[below(6)] : r < 94 ? 0x7F800000u : r < 97 ? 0xFF800000u : 0x80000001u;
    }
    C.bt0 = bt0;

    /* the reference skeleton (orientation at +0x18), the pose */
    const uint32_t bones_base = alloc(0x9Cu * n_entries), bones = bones_base - 0x9Cu * (uint32_t)C.lo;
    for (uint32_t i = 0; i < 0x9Cu * n_entries; i += 4u) MEM32(bones_base + i) = fb(frand(-1.0f, 1.0f));
    for (int32_t b = C.lo; b < C.hi; ++b)
        if (chance(5)) MEM32(bones + 0x9Cu * (uint32_t)b + 0x18u + 4u * below(4)) = chance(50) ? 0u : NANS[below(6)];
    const uint32_t skeleton = alloc(16), q = alloc(8), p = alloc(4);
    MEM32(skeleton + 8u) = bones;
    MEM32(q + 4u) = skeleton;
    MEM32(p) = q;
    const uint32_t pose = alloc(16), entries_base = alloc(80u * n_entries), entries = entries_base - 80u * (uint32_t)C.lo;
    const uint32_t id = rnd();
    MEM32(pose + 4u) = entries;
    MEM32(pose + 0xCu) = id;
    for (int32_t b = C.lo; b < C.hi; ++b) {
        const uint32_t e = entries + 80u * (uint32_t)b;
        fill_values(e, 20);
        if (f == F_NAN) for (uint32_t i = 0; i < 20; ++i) if (chance(30)) MEM32(e + 4u * i) = NANS[below(6)];
        MEM32(e + 4u) = below(5);
        MEM32(e + 8u) = rnd() & 7u;
        MEM32(e + 0x4Cu) = chance(50) ? id : id ^ (1u + below(7));
    }
    C.pose = pose; C.entries = entries; C.skeleton = skeleton;
    if (count > 0) {
        C.last_entry = entries + 80u * (uint32_t)(first + count - 1);
        C.last_track = bt0 + 20u * (uint32_t)(first + count - 1);
    }

    /* the binding */
    const uint32_t p1 = alloc(0x30), binding = alloc(0x30);
    MEM32(p1) = info;
    MEM32(p1 + 0x24u) = bt0;
    MEM32(binding) = control;
    MEM32(binding + 0x0Cu) = p;
    MEM32(binding + 0x1Cu) = p1;
    MEM32(binding + 0x20u) = f == F_MODE2 || chance(15) ? 2u : chance(60) ? 0u : rnd();
    MEM32(binding + 0x24u) = chance(50) ? make_mask((int32_t)C.ntracks) : 0u;
    MEM32(binding + 0x28u) = chance(50) ? make_mask(C.hi) : 0u;
    C.binding = binding;

    /* the stack: return slot and the five cdecl arguments */
    const uint32_t E = 0x50230000u - 4u * below(512);
    C.E = E;
    C.allowed = 0;
    if (f == F_ALLOWED) { static const uint32_t a[6] = {0x80000000u, 0x3F800000u, 0x7FC00000u, 0x00000001u, 0xBF800000u, 0x3A83126Fu}; C.allowed = a[below(6)]; }
    MEM32(E) = RECOMP_RETADDR;
    MEM32(E + 4u) = binding;
    MEM32(E + 8u) = (uint32_t)first;
    MEM32(E + 12u) = (uint32_t)count;
    MEM32(E + 16u) = pose;
    MEM32(E + 20u) = C.allowed;

    /* the machine */
    g_eax = rnd(); g_ecx = rnd(); g_edx = rnd(); g_ebx = rnd(); g_esp = E; g_ebp = rnd(); g_esi = rnd(); g_edi = rnd();
    g_flag_k = FK_ADD; g_flag_a = rnd(); g_flag_b = rnd(); g_flag_cf = rnd() & 1u; g_cur_func = rnd();
    g_fp_sp = 100 + (int)below(40);
    for (unsigned i = 0; i < RECOMP_X87_SLOTS; ++i) { g_st_win[i] = (double)i * 0.375 - 7.0; g_st_i64_win[i] = (int64_t)rnd(); }
    g_fp_top = chance(80) ? 0 : (int)below(4) - 1;
    static const int cmps[5] = {-1, 0, 1, 2, 0x41};
    void_fpu_cmp = cmps[below(5)];
    const uint16_t cw = chance(60) ? 0x0C7F : CONTROL_WORDS[below(8)];
    g_fpu_cw = cw;
    fp_cw_masks(cw);
    const uint32_t Y = RECOMP_YIELD_EVERY;
    r = below(100);
    g_backedges = r < 50 ? below(Y) : r < 70 ? Y - 1u - below(Y < 4u ? Y : 4u) : r < 80 ? Y + below(3) : 0u;
    recomp_yield_hook = chance(80) ? test_yield : NULL;
    yield_policy = below(16);

    /* what the events digest: every live guest state outside the stack below E + 4 */
    nwatch = 0;
    watch(TIMER_CURRENT - 16u, TIMER_CURRENT + 16u);
    watch(TIMER_FLAG - 4u, TIMER_BLOCK + 8u);
    watch(cb - 8u, cb + 0x28u);
    watch(parent - 8u, parent + 0x28u);
    watch(0x5006E840u, 0x5006E940u);
    watch(0x50066830u, 0x50066840u);
    watch(WINDOW_LOW, WINDOW_HIGH);
    watch(entries + 80u * (uint32_t)C.lo - 0x40u, entries + 80u * (uint32_t)C.hi + 0x40u);
    watch(bt0 + 20u * (uint32_t)C.lo, bt0 + 20u * (uint32_t)C.hi);
    watch(control, control + 0x80u);
    watch(E + 4u, E + 0x40u);
}

/* Outside the kernel's assumptions (not part of the default run): the knots of one source track are the
 * position and orientation floats of the first bone's pose entry, which the accumulation of that bone
 * rewrites while later bones still have to search them. */
static void alias_knots_with_pose(void)
{
    if (!C.valid || C.count < 4 || C.first < 0) return;
    const uint32_t t = C.tracks[0], curve = t + 4u, controls = alloc(4u * 48u);
    fill_values(controls, 48);
    MEM32(curve) = 1;
    MEM32(curve + 4u) = 6;
    MEM32(curve + 8u) = C.entries + 80u * (uint32_t)C.first + 0x0Cu;
    MEM32(curve + 12u) = 18;
    MEM32(curve + 16u) = controls;
    const uint32_t id = MEM32(C.pose + 0xCu);
    for (int32_t b = C.first; b < C.first + C.count; ++b) {
        MEM32(C.bt0 + 20u * (uint32_t)b + 4u) = t;
        MEM32(C.bt0 + 20u * (uint32_t)b + 0x10u) = 0;
        MEM32(C.entries + 80u * (uint32_t)b + 0x4Cu) = id;
    }
    for (uint32_t i = 0; i < 7; ++i) MEM32(C.entries + 80u * (uint32_t)C.first + 0x0Cu + 4u * i) = fb(0.25f * (float)i);
}
/* Outside the kernel's assumptions too: a second control (another clock and loop state) that the hand-over
 * hook puts into the binding at the first hand-over; the original reloads [binding] before each control call. */
static void second_control(void)
{
    if (!C.valid || !recomp_yield_hook) return;
    /* ease-in (flag 0x10) over an empty interval: 0x500165E0 takes its back edges, and with every ease
       byte 0xFF the ease weight is 1, so the call goes on to read [binding] again after the hand-over */
    MEM32(C.control + 0x2Cu) = (MEM32(C.control + 0x2Cu) | 0x11u) & ~0x08u;
    MEM32(C.control + 0x30u) = fb(1.0f);
    MEM32(C.control + 0x54u) = fb(2.0f);
    MEM32(C.control + 0x60u) = 0;
    MEM32(C.control + 0x64u) = 0;
    MEM32(C.control + 0x5Cu) = 0xFFFFFFFFu;
    MEM32(C.control + 0x50u) = fb(1.0f);
    C.control2 = alloc(0x80);
    for (uint32_t i = 0; i < 0x80u; i += 4u) MEM32(C.control2 + i) = MEM32(C.control + i);
    MEM32(C.control2 + 0x38u) = fb(C.clock * 0.5f + 0.125f);
    MEM32(C.control2 + 0x48u) = 0;
    MEM32(C.control2 + 0x2Cu) |= 1u;
    yield_policy |= 16u;
    g_backedges = RECOMP_YIELD_EVERY - 1u;          /* the first back edge hands the machine over */
}

/* ------------------------------------------------------------ comparison */
static const char *where(uint32_t a, char *buffer)
{
    if (a >= C.entries + 80u * (uint32_t)C.lo && a < C.entries + 80u * (uint32_t)C.hi) {
        const uint32_t o = a - C.entries;
        sprintf(buffer, "pose entry bone %d +0x%02X", (int)((int32_t)o / 80), o % 80u);
    } else if (a >= 0x50076388u && a < 0x50076478u) sprintf(buffer, "window buffer +0x%X", a - 0x50076388u);
    else if (a >= C.E + 4u && a < C.E + 0x18u) sprintf(buffer, "argument slot E+0x%X", a - C.E);
    else if (a >= C.control && a < C.control + 0x80u) sprintf(buffer, "control +0x%X", a - C.control);
    else if (a >= TIMER_CURRENT - 16u && a < TIMER_CURRENT + 16u) sprintf(buffer, "timer current +%d", (int)(a - TIMER_CURRENT));
    else if ((a >= C.cb && a < C.cb + 0x20u) || (a >= C.parent && a < C.parent + 0x20u)) sprintf(buffer, "timer block");
    else if (a >= 0x5006E840u && a < 0x5006E940u) sprintf(buffer, "granny error state");
    else if (a >= STACK_LOW && a < STACK_TOP) sprintf(buffer, "stack E%+d", (int)(a - C.E));
    else sprintf(buffer, "guest");
    return buffer;
}
static void print_case(FILE *out)
{
    fprintf(out, "  case %u family %s seed %08X: first %d count %d clock %08X step %08X E %08X binding %08X pose %08X "
            "control %08X allowed %08X cw %04X backedges %u hook %s policy %u tracks %u\n", C.index, family_name(C.family),
            C.seed, C.first, C.count, fb(C.clock), fb(C.step), C.E, C.binding, C.pose, C.control, C.allowed, cpu_in.cw,
            cpu_in.edges, hook_in ? "yes" : "no", yield_policy, C.ntracks);
}
static void print_events(FILE *out, int which, unsigned from, unsigned to)
{
    for (unsigned i = from; i < to && i < nevents[which]; ++i) {
        const event_t *e = &events[which][i];
        fprintf(out, "    %s event %u: kind %u %08X %08X %08X %08X %08X %08X %08X digest %016llX\n",
                which ? "native" : "original", i, e->kind, e->v[0], e->v[1], e->v[2], e->v[3], e->v[4], e->v[5], e->v[6],
                (unsigned long long)e->digest);
    }
}
static unsigned failures, failure_details, detail_limit = 6;
static char messages[8192];
static size_t message_length;
static int report(const char *what)
{
    const size_t n = strlen(what);
    if (message_length + n + 6 < sizeof messages) {
        memcpy(messages + message_length, "    ", 4);
        memcpy(messages + message_length + 4, what, n);
        messages[message_length + 4 + n] = '\n';
        message_length += n + 5;
        messages[message_length] = 0;
    }
    return 1;
}
static int compare_valid(int prefetch, int ret, const cpu_t *a, const cpu_t *o, unsigned tsc_native, unsigned tsc_original)
{
    char line[512], place[96];
    int bad = 0, event_at = -1;
    message_length = 0;
    messages[0] = 0;
    if (ret != 1) { sprintf(line, "gn_accumulate returned %d for a valid call", ret); bad |= report(line); }
    for (int i = 0; i < 8; ++i)
        if (a->r[i] != o->r[i]) { sprintf(line, "register %s: native %08X original %08X", REG[i], a->r[i], o->r[i]); bad |= report(line); }
    for (int i = 0; i < 4; ++i)
        if (a->f[i] != o->f[i]) { sprintf(line, "lazy flag %d: native %08X original %08X", i, a->f[i], o->f[i]); bad |= report(line); }
    if (a->edges != o->edges) { sprintf(line, "back edges: native %u original %u", a->edges, o->edges); bad |= report(line); }
    if (a->cmp != o->cmp) { sprintf(line, "void_fpu_cmp: native %d original %d", a->cmp, o->cmp); bad |= report(line); }
    /* Compare logical live cells, not their backing-window position or inactive
     * tail. Tags, C1 and sticky exception bookkeeping were dropped in product. */
    if (a->top != o->top) { sprintf(line, "x87 depth: native %d original %d", a->top, o->top); bad |= report(line); }
    for (int i = 0; i < 8; ++i) {
        if (memcmp(&a->live[i], &o->live[i], sizeof(double)) || a->integer[i] != o->integer[i]) {
            sprintf(line, "x87 ST%d: native %a/%016llX original %a/%016llX", i, a->live[i],
                    (unsigned long long)a->integer[i], o->live[i], (unsigned long long)o->integer[i]);
            bad |= report(line);
        }
    }
    if (((a->status ^ o->status) & (uint16_t)~0x82FFu) || a->bias != o->bias) {
        sprintf(line, "x87 retained status/bias: native %04X/%u original %04X/%u", a->status, a->bias, o->status, o->bias);
        bad |= report(line);
    }
    if (a->cw != o->cw || a->round_mask != o->round_mask || a->store_mask != o->store_mask) {
        sprintf(line, "control word/masks: native %04X %016llX %016llX original %04X %016llX %016llX", a->cw,
                (unsigned long long)a->round_mask, (unsigned long long)a->store_mask, o->cw,
                (unsigned long long)o->round_mask, (unsigned long long)o->store_mask);
        bad |= report(line);
    }
    if (a->cur != o->cur) { sprintf(line, "g_cur_func: native %08X original %08X", a->cur, o->cur); bad |= report(line); }
    if (tsc_native != tsc_original) { sprintf(line, "rdtsc reads: native %u original %u", tsc_native, tsc_original); bad |= report(line); }
    if (overflow[0] || overflow[1]) { sprintf(line, "event log overflow"); bad |= report(line); }
    if (nevents[0] != nevents[1] || memcmp(events[0], events[1], nevents[0] * sizeof(event_t))) {
        unsigned i = 0;
        while (i < nevents[0] && i < nevents[1] && !memcmp(&events[0][i], &events[1][i], sizeof(event_t))) ++i;
        sprintf(line, "events: native %u original %u, first difference at event %u", nevents[1], nevents[0], i);
        bad |= report(line);
        event_at = (int)i;
    }
    /* guest memory: everything but the stack below the final ESP (E + 4) */
    const uint8_t *now = arena_host();
    unsigned shown = 0, differing = 0;
    for (uint32_t o4 = 0; o4 < ARENA_SIZE; o4 += 4u) {
        const uint32_t va = ARENA + o4;
        if (va >= STACK_LOW && va < C.E + 4u) continue;
        uint32_t x, y;
        memcpy(&x, now + o4, 4);
        memcpy(&y, oracle_mem + o4, 4);
        if (x == y) continue;
        if (comparable_pose_float(va, x) == comparable_pose_float(va, y)) continue;
        ++differing;
        if (shown < 8) {
            ++shown;
            sprintf(line, "memory %08X (%s): native %08X original %08X", va, where(va, place), x, y);
            bad |= report(line);
        }
    }
    if (differing) { sprintf(line, "%u differing guest dwords", differing); bad |= report(line); }
    if (bad) {
        if (failure_details < detail_limit) {
            fprintf(stderr, "DIFFERENTIAL FAIL case %u prefetch %d\n", C.index, prefetch);
            print_case(stderr);
            fputs(messages, stderr);
            if (event_at >= 0) { print_events(stderr, 0, (unsigned)event_at, (unsigned)event_at + 2); print_events(stderr, 1, (unsigned)event_at, (unsigned)event_at + 2); }
        }
        ++failure_details;
    }
    return bad;
}
static int compare_declined(int prefetch, int ret)
{
    cpu_t now;
    take(&now);
    int bad = ret != 0 || memcmp(&now, &cpu_in, sizeof now) || memcmp(arena_host(), input_mem, ARENA_SIZE) ||
              memcmp(g_st_win, win_in, sizeof win_in) || memcmp(g_st_i64_win, win_i64_in, sizeof win_i64_in) ||
              nevents[1] || tsc_calls || recomp_yield_hook != hook_in;
    if (bad && failure_details++ < detail_limit) {
        fprintf(stderr, "DIFFERENTIAL FAIL case %u prefetch %d: a declined call returned %d or changed the state\n", C.index, prefetch, ret);
        print_case(stderr);
    }
    return bad;
}

static void snapshot_contract(void)
{
    const uint16_t status = g_fpu_sw, tags = g_fpu_tw;
    const unsigned bias = g_fpu_top_bias;
    cpu_t saved;
    g_fpu_sw = 0x1234; g_fpu_tw = 0xA55A; g_fpu_top_bias = 7;
    take(&saved);
    g_fpu_sw = g_fpu_tw = 0; g_fpu_top_bias = 0;
    put(&saved);
    if (g_fpu_sw != 0x1234 || g_fpu_tw != 0xA55A || g_fpu_top_bias != 7) {
        fprintf(stderr, "snapshot did not restore x87 status/tags/bias\n");
        exit(6);
    }
    g_fpu_sw = status; g_fpu_tw = tags; g_fpu_top_bias = bias;
}
int main(int argc, char **argv)
{
    snapshot_contract();
    unsigned cases = 4000, only = ~0u, stop = 0, depths = 0, alias = 0, modes = 7;  /* modes: prefetch 0, 1, 2 */
    for (int i = 1; i < argc; ++i) {
        if (!strncmp(argv[i], "cases=", 6)) cases = (unsigned)strtoul(argv[i] + 6, NULL, 10);
        else if (!strncmp(argv[i], "only=", 5)) only = (unsigned)strtoul(argv[i] + 5, NULL, 10);
        else if (!strcmp(argv[i], "verbose")) verbose = 1;
        else if (!strcmp(argv[i], "stop")) stop = 1;
        else if (!strcmp(argv[i], "depths")) depths = 1;
        else if (!strcmp(argv[i], "alias") || !strcmp(argv[i], "alias=1")) alias = 1;
        else if (!strcmp(argv[i], "alias=2")) alias = 2;
        else if (!strncmp(argv[i], "details=", 8)) detail_limit = (unsigned)strtoul(argv[i] + 8, NULL, 10);
        else if (!strncmp(argv[i], "modes=", 6)) {          /* the prefetch values to run, e.g. modes=12 */
            modes = 0;
            for (const char *m = argv[i] + 6; *m; ++m) if (*m >= '0' && *m <= '2') modes |= 1u << (*m - '0');
        }
    }
    char mode_list[32] = "";
    for (unsigned p = 0, n = 0, total = (modes & 1u) + (modes >> 1 & 1u) + (modes >> 2 & 1u); p < 3; ++p) {
        if (!(modes & (1u << p))) continue;
        ++n;
        sprintf(mode_list + strlen(mode_list), "%s%u", n == 1 ? "" : n == total ? " and " : ", ", p);
    }
    uint8_t *want = (uint8_t *)GPTR(ARENA);
    if (VirtualAlloc(want, ARENA_SIZE, 0x3000u, 0x04u) != want) { fprintf(stderr, "cannot map the guest arena\n"); return 2; }
    FILE *image = fopen("image.bin", "rb");
    if (!image || fread(pristine, 1, IMAGE_SIZE, image) != IMAGE_SIZE) { fprintf(stderr, "cannot read image.bin\n"); return 2; }
    fclose(image);
    unsigned valid = 0, declined = 0, loops = 0, formats = 0, foreign = 0, total_yields = 0;
    unsigned long long bones = 0;
    for (unsigned index = 0; index < cases; ++index) {
        if (only != ~0u && index != only) continue;
        setup(index);
        if (alias == 1) alias_knots_with_pose();
        if (alias == 2) second_control();
        memcpy(input_mem, arena_host(), ARENA_SIZE);
        take(&cpu_in);
        memcpy(win_in, g_st_win, sizeof win_in);
        memcpy(win_i64_in, g_st_i64_win, sizeof win_i64_in);
        hook_in = recomp_yield_hook;
        if (verbose) print_case(stdout);
        int bad = 0;
        if (C.valid) {
            ++valid;
            restore_input();
            side = 0; nevents[0] = 0; overflow[0] = 0;
            sub_50016F40();
            cpu_t original;
            take(&original);
            const unsigned tsc_original = tsc_calls;
            memcpy(oracle_mem, arena_host(), ARENA_SIZE);
            if (original.r[4] != C.E + 4u) { fprintf(stderr, "oracle returned with ESP %08X (case %u)\n", original.r[4], index); return 4; }
            total_yields += yields;
            uint32_t bone_slot;
            memcpy(&bone_slot, oracle_mem + (C.E + 4u - ARENA), 4);
            if (C.count > 0 && bone_slot == (uint32_t)(C.first + C.count)) { ++loops; bones += (unsigned long long)C.count; }
            for (unsigned i = 0; i < nevents[0]; ++i) {
                formats += events[0][i].kind == EV_FORMAT;
                foreign += events[0][i].kind == EV_FOREIGN;
                if (events[0][i].kind == EV_TIMER_REGISTRATION || events[0][i].kind == EV_LOD_BLEND) {
                    fprintf(stderr, "the oracle reached an unexpected stub (event %u, case %u)\n", events[0][i].kind, index);
                    return 4;
                }
            }
            if (verbose) print_events(stdout, 0, 0, nevents[0]);
            for (int prefetch = 0; prefetch < 3; ++prefetch) {
                if (!(modes & (1u << prefetch))) continue;
                restore_input();
                side = 1; nevents[1] = 0; overflow[1] = 0;
                const int ret = kernel_accumulate(C.E, prefetch);
                cpu_t native;
                take(&native);
                if (verbose) { printf("  prefetch %d:\n", prefetch); print_events(stdout, 1, 0, nevents[1]); }
                bad |= compare_valid(prefetch, ret, &native, &original, tsc_calls, tsc_original);
            }
        } else {
            ++declined;
            for (int prefetch = 0; prefetch < 3; ++prefetch) {
                if (!(modes & (1u << prefetch))) continue;
                restore_input();
                side = 1; nevents[1] = 0; overflow[1] = 0;
                const int ret = kernel_accumulate(C.E, prefetch);
                bad |= compare_declined(prefetch, ret);
            }
        }
        if (bad) { ++failures; if (stop) break; }
    }
    unsigned covered = 0;
    unsigned long long sampled = 0;
    for (unsigned i = 0; i < SAMPLER_COUNT; ++i) { covered += resolved[i] != 0; sampled += resolved[i]; }
    if (depths) {
        printf("production sampler calls (oracle): %llu\n", sampled);
        for (int s = 0; s < 2; ++s)
            for (unsigned d = 0; d < 0x400u; ++d)
                if (depth_histogram[s][d]) printf("hand-over depth %s E-0x%03X: %u\n", s ? "native" : "original", d, depth_histogram[s][d]);
    }
    const char *verdict = failures ? "FAIL" : "PASS";
    printf("%s %u cases (%u valid, each against prefetch %s; %u declined): %u failing; %u bone loops, %llu bones; "
           "%u hand-overs (%u in the bone loop, %u inside callees); %llu wrapped windows; %u error-path samples; "
           "%u foreign samplers; %u/%u production samplers; registers, lazy flags, back edges, x87 compare/top/control word, "
           "rdtsc reads, events with state digests and all guest memory above the final ESP\n",
           verdict, valid + declined, valid, mode_list, declined, failures, loops, bones, total_yields, yields_loop,
           yields_inner, kernel_counter(0), formats, foreign, covered, (unsigned)SAMPLER_COUNT);
    return failures ? 1 : 0;
}
'''

CLANG_FLAGS = ["/nologo", "/W0", "/O2", "/std:c11", "/D_CRT_SECURE_NO_WARNINGS", "/clang:--target=x86_64-pc-windows-msvc",
               "/clang:-fno-strict-aliasing", "/clang:-fwrapv", "/clang:-ffp-contract=off", "/DRECOMP_X87_WINDOW",
               "/DVOID_GUEST_BASE=0x200000000ull"]


def digest_text(*parts):
    h = hashlib.sha256()
    for part in parts:
        h.update(part.encode("utf-8") if isinstance(part, str) else part)
        h.update(b"\0")
    return h.hexdigest()


def write_if_changed(path, text):
    data = text.encode("utf-8") if isinstance(text, str) else text
    if not path.is_file() or path.read_bytes() != data:
        path.write_bytes(data)


def compile_all(jobs, env):
    """(source, object, flags, cwd, stamp) jobs, compiled in parallel when the stamp changed."""
    todo = [job for job in jobs if not job[1].is_file() or not job[1].with_suffix(".stamp").is_file()
            or job[1].with_suffix(".stamp").read_text() != job[4]]

    def run(job):
        source, obj, flags, cwd, stamp = job
        command([CLANG, *flags, "/c", str(source), "/Fo" + str(obj)], cwd, env)
        obj.with_suffix(".stamp").write_text(stamp)

    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, min(8, os.cpu_count() or 1))) as pool:
        for future in [pool.submit(run, job) for job in todo]:
            future.result()


def common_objects(extracted, yield_every, env, edition="toe"):
    """The oracle units and the harness, shared by every kernel variant with the same hand-over interval."""
    common = here(edition) / f"common-y{yield_every}"
    common.mkdir(parents=True, exist_ok=True)
    closure = set(extracted["closure"])
    referenced = set(extracted["referenced"])
    assert referenced <= closure | set(STUBS), sorted(referenced - closure - set(STUBS))
    assert extracted["indirect"] == ["50012680"], extracted["indirect"]
    assert set(SAMPLERS) <= closure
    funcs = "#pragma once\n#include \"recomp_types.h\"\nvoid void_lift_trap(uint32_t address, const char *instruction);\n"
    funcs += "".join("void sub_%s(void);\n" % a for a in sorted(referenced | closure))
    headers = {
        "recomp_types.h": runtime_header(),
        # Stage the current sibling explicitly; the shared helper preserves old copies.
        "instruction_math.h": (ROOT / "android/runtime/instruction_math.h").read_text(encoding="utf-8"),
        "granny2_funcs.h": funcs,
        "host.h": HOST_SHIM,
        "native_mode.h": (ROOT / "android/host/native_mode.h").read_text(encoding="utf-8"),
        "granny_samplers.inc": SAMPLERS_INC.read_text(encoding="utf-8"),
    }
    for name, text in headers.items():
        write_if_changed(common / name, text)
    image = pefile.PE(str(image_of(edition)), fast_load=True)
    assert image.OPTIONAL_HEADER.ImageBase == 0x50000000, hex(image.OPTIONAL_HEADER.ImageBase)
    mapped = image.get_memory_mapped_image()[:0x86000]
    write_if_changed(common / "image.bin", mapped + bytes(0x86000 - len(mapped)))
    header_digest = digest_text(*headers.values())
    flags = CLANG_FLAGS + [flag.replace("-D", "/D", 1) for flag in extracted["defines"]]
    flags += ["/DRECOMP_YIELD_EVERY=%du" % yield_every, "/I" + str(common)]
    jobs, objects = [], []
    for unit, text in sorted(extracted["units"].items()):
        source = common / ("oracle_" + unit)
        write_if_changed(source, text)
        unit_flags = flags + ["/DRECOMP_LOCAL_REGS", "/DRECOMP_PLAIN_MEMORY"]
        obj = common / ("oracle_" + unit.replace(".c", ".obj"))
        jobs.append((source, obj, unit_flags, common, digest_text(text, header_digest, *unit_flags)))
        objects.append(obj)
    probe = PROBE.replace("@SAMPLERS@", " ".join("X(%s)" % a for a in SAMPLERS))
    write_if_changed(common / "probe.c", probe)
    jobs.append((common / "probe.c", common / "probe.obj", flags, common, digest_text(probe, header_digest, *flags)))
    objects.append(common / "probe.obj")
    return common, flags, jobs, objects


def build_probe(label, kernel_source=None, yield_every=64, edition="toe"):
    """Build build/tests/granny-native[-edition]/<label>/probe.exe: the oracle, the harness and a kernel source."""
    env, linker = environment("x64")
    extracted = production_units(edition)
    common, flags, jobs, objects = common_objects(extracted, yield_every, env, edition)
    out = here(edition) / label
    out.mkdir(parents=True, exist_ok=True)
    text = kernel_source if kernel_source is not None else SOURCE.read_text(encoding="utf-8")
    write_if_changed(out / "granny_native.c", text)
    write_if_changed(out / "kernel.c", KERNEL)
    kernel_flags = flags + ["/DRECOMP_TRACE", "/I" + str(out)] + ([] if edition == "toe" else ["/DHOMM5_LEGACY_UI"])
    kernel_obj = out / "kernel.obj"
    jobs.append((out / "kernel.c", kernel_obj, kernel_flags, out,
                 digest_text(text, KERNEL, (common / "recomp_types.h").read_text(), (common / "granny_samplers.inc").read_text(),
                             (common / "instruction_math.h").read_text(),
                             (common / "host.h").read_text(), (common / "native_mode.h").read_text(), *kernel_flags)))
    compile_all(jobs, env)
    exe = out / "probe.exe"
    link_stamp = digest_text(*(p.read_bytes() for p in [*objects, kernel_obj]))
    if not exe.is_file() or not (out / "probe.link").is_file() or (out / "probe.link").read_text() != link_stamp:
        command([linker, "/nologo", *map(str, objects), str(kernel_obj), "/OUT:" + str(exe), "/STACK:8388608",
                 "/DYNAMICBASE:NO"], out, env)
        (out / "probe.link").write_text(link_stamp)
    write_if_changed(out / "image.bin", (common / "image.bin").read_bytes())
    return out


def run_probe(out, *args, timeout=900):
    env, _ = environment("x64")
    return subprocess.run([str(out / "probe.exe"), *args], cwd=out, env=env, text=True, capture_output=True,
                          timeout=timeout, creationflags=subprocess.CREATE_NO_WINDOW)


def summary_counts(stdout):
    m = re.search(r"(PASS|FAIL) (\d+) cases \((\d+) valid, each against prefetch ([^;]+); (\d+) declined\): (\d+) failing; "
                  r"(\d+) bone loops, (\d+) bones; (\d+) hand-overs \((\d+) in the bone loop, (\d+) inside callees\); "
                  r"(\d+) wrapped windows; (\d+) error-path samples; (\d+) foreign samplers; (\d+)/(\d+) production samplers",
                  stdout)
    assert m, stdout
    keys = ("verdict", "cases", "valid", "prefetch", "declined", "failing", "loops", "bones", "yields", "yields_loop",
            "yields_inner", "wraps", "errors", "foreign", "samplers", "sampler_total")
    return {k: (v if k in ("verdict", "prefetch") else int(v)) for k, v in zip(keys, m.groups())}


def kernel_mutant(old, new):
    text = SOURCE.read_text(encoding="utf-8")
    assert text.count(old) == 1, old
    return text.replace(old, new, 1)


class GrannyNativeTest(unittest.TestCase):
    def test_snapshot_restores_fpu_status_tags_bias(self):
        result = run_probe(build_probe("exact"), "cases=0")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_samplers_include_is_current(self):
        done = subprocess.run([sys.executable, "-X", "utf8", "-B", "tools/granny_native_gen.py", "--check"], cwd=ROOT,
                              capture_output=True, text=True, timeout=900)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertIn("up to date", done.stdout)

    def test_production_oracle(self):
        out = build_probe("exact")
        started = time.time()
        result = run_probe(out, "cases=4800")
        elapsed = time.time() - started
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr[-6000:])
        counts = summary_counts(result.stdout)
        self.assertEqual(counts["verdict"], "PASS")
        self.assertEqual(counts["failing"], 0)
        self.assertEqual(counts["prefetch"], "0, 1 and 2")      # modes 4, 2 (the default) and 5
        self.assertGreater(counts["valid"], 3000)
        self.assertGreater(counts["declined"], 400)
        self.assertGreater(counts["loops"], 1500)
        self.assertGreater(counts["yields_loop"], 500)
        self.assertGreater(counts["yields_inner"], 2000)
        self.assertGreater(counts["wraps"], 1000)
        self.assertGreater(counts["errors"], 100)
        self.assertGreater(counts["foreign"], 50)
        self.assertEqual(counts["samplers"], counts["sampler_total"])
        print(result.stdout.strip() + " [%.1f s]" % elapsed)
        (out / "receipt.json").write_text(json.dumps({
            "source_sha256": hashlib.sha256(SOURCE.read_bytes()).hexdigest(),
            "samplers_sha256": hashlib.sha256(SAMPLERS_INC.read_bytes()).hexdigest(),
            "oracle_units": sorted(production_units()["units"]), "result": result.stdout.strip(),
            "seconds": round(elapsed, 1)}, indent=2) + "\n", encoding="utf-8")

    def test_dense_handovers(self):
        # A hand-over every third back edge: inside nearly every knot search, copy and window loop.
        out = build_probe("exact-y3", yield_every=3)
        result = run_probe(out, "cases=1600")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr[-6000:])
        counts = summary_counts(result.stdout)
        self.assertEqual(counts["verdict"], "PASS")
        self.assertEqual(counts["prefetch"], "0, 1 and 2")
        self.assertGreater(counts["yields_inner"], 20000)
        print(result.stdout.strip())

    # Inputs outside the kernel's assumptions (data the call reads changes while it runs; granny's data never
    # does): the probe options alias=1 and alias=2 build them, the default run never does.
    def test_aliased_knots_without_lookahead(self):
        # Mode 4 (prefetch 0, no look-ahead) follows the original even when a source track's knots are the
        # floats of a pose entry the call itself rewrites (alias=1).
        out = build_probe("exact")
        result = run_probe(out, "cases=1600", "alias=1", "modes=0")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr[-6000:])
        self.assertEqual(summary_counts(result.stdout)["verdict"], "PASS")

    def aliased_knots_with_lookahead(self, prefetch):
        out = build_probe("exact")
        result = run_probe(out, "cases=1600", "alias=1", "modes=%d" % prefetch, "stop")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr[-3000:])

    def test_aliased_knots_with_lookahead(self):
        # Mode 2 (the default, prefetch 1): gn_stage_search runs bone b + ahead_search's knot searches while
        # bone b is sampled. Knots the loop can write (alias=1: the first bone's pose entry, rewritten by its
        # accumulation) are searched in place instead (gn_pipe_knots_apart), as are all after a hand-over or
        # foreign code. Found by this test as a mismatch (probe.exe only=289 alias=1 modes=1), fixed 2026-11-22.
        self.aliased_knots_with_lookahead(1)

    def test_aliased_knots_with_far_lookahead(self):
        # The same for mode 5 (prefetch 2, the farther look-ahead): probe.exe only=289 alias=1 modes=2.
        self.aliased_knots_with_lookahead(2)

    def test_control_switched_at_weight_handover(self):
        # Every native mode: the original reloads [binding] before each of 0x50016680, 0x500169A0 and
        # 0x50016760, and so does the kernel; a hand-over inside 0x50016680 at which the binding's control
        # changes (alias=2) must not leave the old control. Found by this test as a mismatch when the kernel
        # loaded the control once (probe.exe only=17 alias=2), fixed 2026-11-22.
        out = build_probe("exact")
        result = run_probe(out, "cases=1600", "alias=2", "stop")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr[-3000:])

    def mutant(self, label, old, new, cases=1600):
        out = build_probe("mutant-" + label, kernel_mutant(old, new))
        result = run_probe(out, "cases=%d" % cases, "stop")
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn("DIFFERENTIAL FAIL", result.stderr)

    def test_reject_unrounded_product(self):
        # One fp_pc fewer: the position product of the accumulation keeps more than 24 bits.
        self.mutant("rounding",
                    "    double t = gs_pc(s, rm);\n    t += (double)add;",
                    "    double t = s;\n    t += (double)add;")

    def test_reject_swapped_reference_compare(self):
        # The operands of mode 2's orientation test swapped: the sign flips and void_fpu_cmp differs.
        self.mutant("compare", "if (x87_ah(x87_compare(dot, (double)ldf(GN_F_ZERO))) & 0x01u) v6 = -w;",
                    "if (x87_ah(x87_compare((double)ldf(GN_F_ZERO), dot)) & 0x01u) v6 = -w;")

    def test_reject_knot_search_parity(self):
        self.mutant("parity", "if (!parity_even(x87_ah(cmp) & 0x41u)) {      /* jnp */",
                    "if (parity_even(x87_ah(cmp) & 0x41u)) {      /* jnp */")

    def test_reject_late_handover(self):
        self.mutant("handover", "if (++g_backedges >= RECOMP_YIELD_EVERY && recomp_yield_hook) {",
                    "if (++g_backedges > RECOMP_YIELD_EVERY && recomp_yield_hook) {")

    def test_reject_unsigned_frame_clamp(self):
        # The per-frame position index clamped unsigned: a negative frame (a NaN clock) reads the last frame.
        self.mutant("frame", "if (!((int32_t)i < n)) i = (uint32_t)n - 3u;", "if (!(i < (uint32_t)n)) i = (uint32_t)n - 3u;")

class GrannyNativeLegacyTest(unittest.TestCase):
    """The kernel in Heroes V 1.6 and Hammers of Fate 2.1. granny2.dll is the same code in all three editions (its
    sections are byte-identical, only the file's overlay differs) and loads at 0x50000000 in each; the oracle here
    is the production code of the legacy builds (their override_source: no call-protocol plan, no x87 locals,
    their own optimization lists), the kernel is compiled with HOMM5_LEGACY_UI as their engines compile it."""

    def legacy(self, edition):
        out = build_probe("exact", edition=edition)
        started = time.time()
        result = run_probe(out, "cases=4800")
        elapsed = time.time() - started
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr[-6000:])
        counts = summary_counts(result.stdout)
        self.assertEqual(counts["verdict"], "PASS")
        self.assertEqual(counts["failing"], 0)
        self.assertGreater(counts["valid"], 3000)
        self.assertGreater(counts["yields_inner"], 2000)
        self.assertEqual(counts["samplers"], counts["sampler_total"])
        print(edition + ": " + result.stdout.strip() + " [%.1f s]" % elapsed)

    def test_production_oracle_vanilla(self):
        self.legacy("vanilla")

    def test_production_oracle_hof(self):
        self.legacy("hof")


if __name__ == "__main__":
    unittest.main()
