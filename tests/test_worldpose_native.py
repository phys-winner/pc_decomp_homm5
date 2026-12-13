"""android/host/worldpose_native.c (Tribes of the East) against the production bodies of granny2.dll 2.5.0.5.

The kernel replaces BuildWorldPose 0x5003ECC0 (and its stdcall export 0x5004B630, the EXE's import): the bone
loop, the timers and the SSE kernels 0x50010CB0, 0x50010B20 and 0x50010900 natively, every other kernel slot as a
guest call. The oracle is the exact production code tools/build_android.py compiles (override_source: packed SSE
with the x86 NaN fix-up, x87 rounding and locals, local XMM, the call protocol, separate guest memory) for the
export, 0x5003ECC0, the SSE set, the x87 set 0x50010690/0x50010710/0x500107E0/0x50010850, the lazy thunks
0x50010890/0x50010E40/50/60 and their callees (0x500108A0, the CPUID test 0x5003F210, 0x50001AC0, 0x50029A30,
0x50029850, 0x50029DE0, the pose getters). Stubs record events: the timer registration 0x50034610 and the error
logger 0x500293E0. The guest arena holds the real image of generated/input/granny2.dll at 0x50000000 (the kernel
table, the 1.0, the identity, the timer globals), synthetic skeletons, local and world poses above it and the guest
stack at the top.

Each case runs the oracle once (0x5003ECC0, or the export in about a third of the cases) and the kernel's entry
(wp_entry / wp_export) in mode 1 (native with the look-ahead) and mode 3 (without it) on the restored input, a
quarter also in mode 2 (the check: native, then the original, compared by the kernel itself; it must report no
mismatch and leave the oracle's state), and compares the eight registers, the lazy flags, the back-edge counter,
g_cur_func, the x87 state (top, window, compare, control word and masks), all eight XMM registers, MXCSR, the rdtsc
reads, an event log (each machine hand-over with the registers and a digest of the live guest state and XMM, each
guest call of a kernel slot with its ESP, registers and arguments, each foreign kernel, registration and log call)
and all guest memory except the stack below the final ESP. The hand-over hook (RECOMP_YIELD_EVERY 5) scribbles below
ESP and changes later bones' flags, positions, orientations, parent indices, InverseWorld4x4, the kernel table, the
offset matrix or the identity and the 1.0 at fixed hand-overs. The kernel is compiled with a NaN taint
(WP_TEST_TAINT: a NaN lane of every output becomes the signalling NaN 0x7FA5A5A5 before the check), so a NaN output
the native path stored instead of falling back differs from the production result although both sides run SSE on
the PC. Eleven mutants of the kernel (MUTANTS) must each fail, and the check mode alone must pass the exact kernel
and report a wrong one; the kernel must also build for the phone (NDK clang, the host flags, -Werror) without a
fused multiply-add.

    probe.exe [cases=N] [only=K] [verbose] [stop] [details=N] [checkall] [modes=123]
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

HERE = ROOT / "build/tests/worldpose-native"
SOURCE = ROOT / "android/host/worldpose_native.c"
IMAGE = ROOT / "generated/input/granny2.dll"


def here(edition="toe"):
    """The work folder of an edition's oracle and probes (granny2.dll is the same code in all three)."""
    return HERE if edition == "toe" else ROOT / f"build/tests/worldpose-native-{edition}"


def image_of(edition="toe"):
    return IMAGE if edition == "toe" else ROOT / f"generated/{edition}/input/granny2.dll"

# 0x50034610 the timer registration, 0x500293E0 the error logger
STUBS = ["50034610", "500293E0"]
SSE_SET = ["50010CB0", "50010B20", "50010900", "50010E00"]
X87_SET = ["50010690", "50010710", "500107E0", "50010850"]
LAZY_SET = ["50010890", "50010E40", "50010E50", "50010E60"]
ROOTS = ["5004B630", "5003ECC0", *SSE_SET, *X87_SET, *LAZY_SET]
# the bodies worldpose_native.c transcribes: a change of their production text needs a fresh look at the kernel
PINNED = ["5004B630", "5003ECC0", "50010CB0", "50010B20", "50010900"]

EXTRACT = r'''
import json, re, sys
from pathlib import Path
sys.path.insert(0, str(Path.cwd() / "tools"))
import build_android as builder
from editions import generated_root
spec = json.load(sys.stdin)
builder.configure_edition(spec.get("edition", "toe"))
builder.PGO_USE = True
builder.OUT = Path(spec["output"])
root = generated_root(spec.get("edition", "toe")) / "granny2-x86"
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
        text = path.read_bytes().replace(b"\r\n", b"\n").decode("utf-8")
        # a native route of 0x5003ECC0 (tools/native_routes.py) would send the oracle's own calls to the kernel
        prepared[name] = text.replace("void_worldpose_dispatch", "sub_5003ECC0")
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
bodies = {a: body(a) for a in spec["pinned"]}
print(json.dumps({"units": units, "closure": sorted(closure), "referenced": referenced, "indirect": indirect,
                  "bodies": bodies}))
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
    spec = {"roots": ROOTS, "stubs": STUBS, "pinned": PINNED, "output": str(here(edition) / "prepared")}
    if edition != "toe":
        spec["edition"] = edition
    key = hashlib.sha256(json.dumps(spec, sort_keys=True).encode()).hexdigest()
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


HOST_SHIM = r'''/* host.h for the PC differential test of worldpose_native.c */
#ifndef VOID_HOST_H
#define VOID_HOST_H
#include "recomp_types.h"
#include <stdarg.h>
const char *void_data_dir(void);
void void_log(const char *format, ...);
uint64_t void_perf_now_ns(void);
typedef void (*void_fn)(void);
void void_dispatch_add(uint32_t va, void_fn fn);
#endif
'''

KERNEL = r'''/* The kernel with its static functions reachable from the probe. */
#include <string.h>
/* NaN lanes of an output become a signalling NaN no computation produces (see the module docstring) */
#define WP_TEST_TAINT(v) __extension__({ wp_v4 _tv = (v); wp_u4 _tu; memcpy(&_tu, &_tv, 16); \
    const wp_u4 _tm = (wp_u4)((_tu & 0x7FFFFFFFu) > 0x7F800000u); \
    _tu = (_tu & ~_tm) | (_tm & (wp_u4){0x7FA5A5A5u, 0x7FA5A5A5u, 0x7FA5A5A5u, 0x7FA5A5A5u}); \
    memcpy(&_tv, &_tu, 16); _tv; })
void harness_between_runs(void);
#define WP_TEST_BETWEEN_RUNS() harness_between_runs()
#include "worldpose_native.c"
void kernel_entry(uint32_t entry, int mode) { wp_entry(entry, mode); }
void kernel_export(int mode) { wp_export(mode); }
unsigned long long kernel_counter(int which)
{
    switch (which) {
    case 0: case 1: case 2: return st.native[which];
    case 3: case 4: case 5: return st.nan[which - 3];
    case 6: case 7: case 8: return st.overlap[which - 6];
    case 9: return st.guest;
    case 10: return st.zone;
    case 11: return st.declined;
    case 12: return st.handovers;
    case 13: return ck.calls;
    case 14: return ck.mismatches;
    default: return 0;
    }
}
'''

PROBE = r'''
#include <stdarg.h>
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

static int verbose;
static unsigned log_lines;
const char *void_data_dir(void) { return "."; }
void void_log(const char *format, ...)
{
    ++log_lines;
    if (verbose) { va_list ap; va_start(ap, format); vfprintf(stdout, format, ap); va_end(ap); fputc('\n', stdout); }
}
uint64_t void_perf_now_ns(void) { return 0; }
void void_dispatch_add(uint32_t va, void (*fn)(void)) { (void)va; (void)fn; }
void void_lift_trap(uint32_t address, const char *instruction) { fprintf(stderr, "LIFT TRAP %08X %s\n", address, instruction); exit(3); }

/* CPUID (0x5003F210): the host's table, with the SSE bit per case */
static int cpuid_sse = 1;
void void_cpuid(uint32_t leaf, uint32_t subleaf)
{
    (void)subleaf;
    if (leaf == 0) { g_eax = 0x10u; g_ebx = 0x68747541u; g_ecx = 0x444D4163u; g_edx = 0x69746E65u; return; }
    if (leaf == 1) { g_eax = 0x00A20F12u; g_ebx = 0x08100800u; g_ecx = 0x7EF8320Bu; g_edx = cpuid_sse ? 0x178BFBFFu : 0x158BFBFFu; return; }
    g_eax = g_ebx = g_ecx = g_edx = 0;
}

/* rdtsc: a counter reset before each run, so both sides read the same values */
static uint64_t tsc_base, tsc_step, tsc_now;
static unsigned tsc_calls;
uint64_t harness_rdtsc(void) { uint64_t v = tsc_now; tsc_now += tsc_step; ++tsc_calls; return v; }
static void tsc_reset(void) { tsc_now = tsc_base; tsc_calls = 0; }

void kernel_entry(uint32_t entry, int mode);
void kernel_export(int mode);
unsigned long long kernel_counter(int which);
void sub_5003ECC0(void);
void sub_5004B630(void);
#define KERNELS X(50010CB0) X(50010B20) X(50010900) X(50010E00) X(50010690) X(50010710) X(500107E0) X(50010850) \
                X(50010890) X(50010E40) X(50010E50) X(50010E60)
#define X(a) void sub_##a(void);
KERNELS
#undef X

/* ------------------------------------------------------------ guest arena */
#define ARENA 0x50000000u
#define ARENA_SIZE 0x240000u
#define IMAGE_SIZE 0x86000u
#define DATA 0x50100000u
#define DATA_END 0x501F0000u
#define STACK_LOW 0x50200000u
#define STACK_TOP 0x50240000u
#define TIMER_CURRENT 0x5005A470u
#define TIMER_FLAG 0x50076494u
#define TIMER_BLOCK 0x5007648Cu
#define TABLE 0x50056638u
#define F_ONE 0x50056634u
#define IDENTITY 0x5004C840u
#define CPUID_FIRST 0x5005D698u
#define CPUID_RESULT 0x50076498u
#define FOREIGN_A 0x5001EF00u
#define FOREIGN_OUT 0x501EF000u
#define SOUP_DATA 0x40000u              /* soup where the data and the stack live; zero elsewhere */
#define SOUP_STACK 0x20000u

static uint8_t pristine[IMAGE_SIZE];
static uint8_t input_mem[ARENA_SIZE], oracle_mem[ARENA_SIZE];
static uint8_t *arena_host(void) { return (uint8_t *)GPTR(ARENA); }

/* ------------------------------------------------------------ random */
static uint32_t rs;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static uint32_t below(uint32_t n) { return n ? rnd() % n : 0; }
static int chance(uint32_t percent) { return below(100) < percent; }
static uint32_t fb(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }
static float frand(float lo, float hi) { return lo + (hi - lo) * (float)(rnd() >> 8) * (1.0f / 16777216.0f); }
static const uint32_t SPECIAL[16] = {0x00000000u, 0x80000000u, 0x3F800000u, 0xBF800000u, 0x7F800000u, 0xFF800000u,
    0x7FC00000u, 0xFFC00001u, 0x7F800001u, 0x7FA00000u, 0x00000001u, 0x80400000u, 0x7F7FFFFFu, 0x00800000u,
    0x3A83126Fu, 0xFFC0BEEFu};
static const uint32_t NANS[6] = {0x7FC00000u, 0xFFC00000u, 0x7FC12345u, 0xFFE00001u, 0x7F800001u, 0x7FBFFFFFu};
static int nan_family;
static uint32_t value_bits(void)
{
    const uint32_t r = below(100);
    if (nan_family) {
        if (r < 8) return NANS[below(6)];
        if (r < 22) return SPECIAL[below(16)];
        if (r < 26) return 0x00000001u + below(0x7FFFFF);          /* a denormal */
    } else {
        if (r < 2) return SPECIAL[below(16)];
        if (r < 3) return rnd();
    }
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
enum { F_RANDOM = 0, F_CHAIN = 4, F_SIMPLE, F_X87, F_LAZY, F_NAN, F_ALIAS, F_FRAME, F_ERRORS, F_TIMER, F_REGISTER,
       F_FOREIGN, F_HANDOVER };
static const char *family_name(unsigned f)
{
    static const char *names[16] = {"random", "random", "random", "random", "rotation-chain", "identity-position",
        "x87-scale-shear", "lazy-table", "nan-inf-denormal", "aliasing", "frame-zone", "error-paths", "timer-aliasing",
        "registration", "foreign-kernels", "hand-overs"};
    return names[f & 15u];
}
static int check_all;                   /* every case a check case (its hand-overs change no input) */
typedef struct {
    unsigned index, family, thunk, check, variant;
    uint32_t seed, E, T, S, final_esp;
    int32_t first, count, lo, hi;
    uint32_t a1, a4, a5, a6, W, C, bones, entries, block, parent, block_new, count_l, count_w;
} case_t;
static case_t C;

/* ------------------------------------------------------------ events */
enum { EV_YIELD = 1, EV_GUEST, EV_FOREIGN, EV_REGISTER, EV_LOG };
typedef struct { uint32_t kind, v[12]; uint64_t digest, xmm; } event_t;
#define MAX_EVENTS 4096
static event_t events[2][MAX_EVENTS];
static unsigned nevents[2], overflow[2];
static int side;                        /* 0 the oracle, 1 the kernel */
static uint32_t watch_lo[24], watch_hi[24];
static unsigned nwatch;
static void watch(uint32_t lo, uint32_t hi)
{
    lo &= ~3u; hi = (hi + 3u) & ~3u;
    if (lo < ARENA) lo = ARENA;
    if (hi > ARENA + ARENA_SIZE) hi = ARENA + ARENA_SIZE;
    if (lo < hi && nwatch < 24) { watch_lo[nwatch] = lo; watch_hi[nwatch++] = hi; }
}
static uint64_t digest(void)
{
    uint64_t h = 0x9E3779B97F4A7C15ull;
    for (unsigned w = 0; w < nwatch; ++w)
        for (uint32_t a = watch_lo[w]; a < watch_hi[w]; a += 4u) { h ^= MEM32(a); h *= 0x100000001B3ull; h ^= h >> 29; }
    return h;
}
static uint64_t xmm_digest(void)
{
    uint64_t h = 0x243F6A8885A308D3ull;
    for (int r = 0; r < 8; ++r)
        for (int k = 0; k < 4; ++k) { h ^= g_xmm[r].u32[k]; h *= 0x100000001B3ull; h ^= h >> 31; }
    return h;
}
static event_t *record(uint32_t kind)
{
    if (nevents[side] >= MAX_EVENTS) { overflow[side] = 1; return NULL; }
    event_t *x = &events[side][nevents[side]++];
    memset(x, 0, sizeof *x);
    x->kind = kind;
    x->digest = digest();
    x->xmm = xmm_digest();
    return x;
}
/* the arguments a call passes: the kernels by their slot (0x5003EE6E..0x5003EEB0), the stubs by their pushes */
static unsigned arity(uint32_t va)
{
    switch (va) {
    case 0x50010CB0u: case 0x50010690u: case 0x50010890u: case FOREIGN_A: return 4;
    case 0x50010900u: case 0x500107E0u: case 0x50010E50u: return 6;
    case 0x50034610u: return 1;
    case 0x500293E0u: return 8;
    default: return 5;
    }
}
/* a call into a kernel slot (or a stub): the target, ESP, the registers and the arguments */
static void record_call(uint32_t kind, uint32_t va)
{
    event_t *x = record(kind);
    if (!x) return;
    const uint32_t s = g_esp, n = arity(va);
    x->v[0] = va; x->v[1] = s - C.E; x->v[2] = g_eax; x->v[3] = g_ecx; x->v[4] = g_edx; x->v[5] = g_ebx;
    x->v[6] = g_esi; x->v[7] = g_edi; x->v[8] = g_ebp;
    for (uint32_t k = 0; k < n; ++k) {
        if (k < 3) x->v[9 + k] = MEM32(s + 4u + 4u * k);
        else x->digest = (x->digest ^ MEM32(s + 4u + 4u * k)) * 0x100000001B3ull;
    }
}

/* ------------------------------------------------------------ hand-over */
static unsigned yields, yield_policy, total_yields;
static void test_yield(void)
{
    ++yields;
    event_t *x = record(EV_YIELD);
    if (x) {
        x->v[0] = yields; x->v[1] = g_backedges; x->v[2] = g_eax; x->v[3] = g_ecx; x->v[4] = g_edx; x->v[5] = g_ebx;
        x->v[6] = g_esp - C.E; x->v[7] = g_ebp; x->v[8] = g_esi; x->v[9] = g_edi;
    }
    if (verbose) printf("    %s hand-over %u at E-0x%X\n", side ? "native" : "original", yields, C.E - g_esp);
    /* the machine changes hands: the stack below ESP is free, later bones' inputs may change */
    if (yield_policy & 1u)
        for (uint32_t i = 1; i <= 96; ++i) MEM32(g_esp - 4u * i) = 0x5CA1AB1Eu ^ (yields * 131u + i);
    if (C.count <= 0 || C.first < 0) return;
    const uint32_t last = (uint32_t)(C.first + C.count - 1);
    const uint32_t bone = C.bones + 0x9Cu * last, entry = C.entries + 0x50u * last;
    const uint32_t salt = C.seed ^ (yields * 0x2545F491u);
    if ((yield_policy & 2u) && yields == 1) { static const uint32_t next[5] = {1, 2, 0, 3, 5}; MEM32(entry + 8u) = next[salt % 5u]; }
    if ((yield_policy & 4u) && yields == 2) { MEM32(entry + 0x18u) ^= 0x00800000u; MEM32(entry + 0x10u) = fb(0.25f * (float)(salt & 7u)); }
    if ((yield_policy & 8u) && yields == 1) MEM32(bone + 4u) = (salt & 1u) ? 0xFFFFFFFFu : (uint32_t)C.first;
    if ((yield_policy & 16u) && yields == 2) MEM32(TABLE + 8u) = MEM32(TABLE + 8u) == 0x50010900u ? 0x500107E0u : 0x50010900u;
    if ((yield_policy & 32u) && yields == 1) {
        const uint32_t m = C.a5 && !(C.a5 & 15u) ? C.a5 : C.a5 ? 0 : IDENTITY;
        if (m) { MEM32(m + 4u * (salt & 15u)) ^= 0x00400000u; MEM32(m + 0x30u) = fb(0.5f); }
    }
    if ((yield_policy & 64u) && yields == 1) MEM32(F_ONE) = (salt & 2u) ? 0x3F800001u : fb(0.75f);
    if ((yield_policy & 128u) && yields == 3) MEM32(bone + 0x4Cu + 4u * (salt % 15u)) = fb(-1.5f);
}

/* ------------------------------------------------------------ stubs and kernels */
/* 0x50034610: the timer registration (name): the new block */
void sub_50034610(void) { record_call(EV_REGISTER, 0x50034610u); g_eax = C.block_new; g_esp += 4u; }
/* 0x500293E0: the error logger (8 arguments) */
void sub_500293E0(void) { record_call(EV_LOG, 0x500293E0u); g_eax = 0x77u; g_ecx = 0x31415926u; g_edx = 0x27182818u; g_esp += 4u; }
/* a kernel outside the known sets: its arguments into a scratch block, registers and two XMM lanes changed */
static void foreign_kernel(void)
{
    record_call(EV_FOREIGN, FOREIGN_A);
    const uint32_t s = g_esp, a = MEM32(s + 4u), b = MEM32(s + 8u);
    MEM32(FOREIGN_OUT + 4u * (a & 15u)) ^= a ^ (b << 3);
    g_xmm[1].u32[(a >> 4) & 3u] ^= b;
    g_xmm[6].u32[2] = a;
    g_eax = 0xF0F0F0F0u ^ a; g_ecx = b; g_edx = 0x0BADF00Du ^ s; g_esp += 4u;
}
static unsigned long long guest_calls[2];
#define X(a) static void wrap_##a(void) { record_call(EV_GUEST, 0x##a##u); ++guest_calls[side]; sub_##a(); }
KERNELS
#undef X
recomp_func_t void_resolve(uint32_t va)
{
    switch (va) {
    case 0x50010CB0u: return sub_50010CB0;    /* the native set: the oracle calls it directly, no event */
    case 0x50010B20u: return sub_50010B20;
    case 0x50010900u: return sub_50010900;
    case 0x50010E00u: return wrap_50010E00;
    case 0x50010690u: return wrap_50010690;
    case 0x50010710u: return wrap_50010710;
    case 0x500107E0u: return wrap_500107E0;
    case 0x50010850u: return wrap_50010850;
    case 0x50010890u: return wrap_50010890;
    case 0x50010E40u: return wrap_50010E40;
    case 0x50010E50u: return wrap_50010E50;
    case 0x50010E60u: return wrap_50010E60;
    case FOREIGN_A: return foreign_kernel;
    }
    fprintf(stderr, "UNRESOLVED guest target %08X (case %u)\n", va, C.index);
    exit(5);
}

/* the check mode's second run: the original from the entry state, as the oracle ran */
void harness_between_runs(void)
{
    tsc_reset();
    nevents[1] = 0;
    overflow[1] = 0;
    yields = 0;
}

/* ------------------------------------------------------------ state */
typedef struct {
    uint32_t r[8], f[4], edges, cur, mxcsr;
    int top, sp, cmp;
    uint32_t cw;
    uint64_t round_mask, store_mask;
    xmm_t xmm[8];
} cpu_t;
static const char *REG[8] = {"EAX", "ECX", "EDX", "EBX", "ESP", "EBP", "ESI", "EDI"};
static void take(cpu_t *c)
{
    memset(c, 0, sizeof *c);
    c->r[0] = g_eax; c->r[1] = g_ecx; c->r[2] = g_edx; c->r[3] = g_ebx; c->r[4] = g_esp; c->r[5] = g_ebp; c->r[6] = g_esi;
    c->r[7] = g_edi; c->f[0] = g_flag_k; c->f[1] = g_flag_a; c->f[2] = g_flag_b; c->f[3] = g_flag_cf;
    c->edges = g_backedges; c->cur = g_cur_func; c->mxcsr = g_mxcsr; c->top = g_fp_top; c->sp = g_fp_sp; c->cmp = void_fpu_cmp;
    c->cw = g_fpu_cw; c->round_mask = g_fp_round_mask; c->store_mask = g_fp_store_mask;
    memcpy(c->xmm, g_xmm, sizeof c->xmm);
}
static void put(const cpu_t *c)
{
    g_eax = c->r[0]; g_ecx = c->r[1]; g_edx = c->r[2]; g_ebx = c->r[3]; g_esp = c->r[4]; g_ebp = c->r[5]; g_esi = c->r[6];
    g_edi = c->r[7]; g_flag_k = c->f[0]; g_flag_a = c->f[1]; g_flag_b = c->f[2]; g_flag_cf = c->f[3];
    g_backedges = c->edges; g_cur_func = c->cur; g_mxcsr = c->mxcsr; g_fp_top = c->top; g_fp_sp = c->sp; void_fpu_cmp = c->cmp;
    g_fpu_cw = (uint16_t)c->cw; g_fp_round_mask = c->round_mask; g_fp_store_mask = c->store_mask;
    memcpy(g_xmm, c->xmm, sizeof c->xmm);
}
static cpu_t cpu_in;
static double win_in[RECOMP_X87_SLOTS], win_oracle[RECOMP_X87_SLOTS];
static int64_t win_i64_in[RECOMP_X87_SLOTS], win_i64_oracle[RECOMP_X87_SLOTS];
static void (*hook_in)(void);
static int sse_in;
static void restore_input(void)
{
    memcpy(arena_host(), input_mem, ARENA_SIZE);
    put(&cpu_in);
    memcpy(g_st_win, win_in, sizeof win_in);
    memcpy(g_st_i64_win, win_i64_in, sizeof win_i64_in);
    recomp_yield_hook = hook_in;
    cpuid_sse = sse_in;
    tsc_reset();
    yields = 0;
}

/* ------------------------------------------------------------ data */
static uint32_t heap;
/* `bytes` at an address with the given residue modulo 64, after a margin of soup */
static uint32_t alloc_at(uint32_t bytes, uint32_t residue)
{
    heap += 0x40u + 4u * below(0x40);
    heap = ((heap + 63u) & ~63u) + (residue & 63u);
    const uint32_t p = heap;
    heap += (bytes + 3u) & ~3u;
    if (heap + 0x400u > DATA_END) { fprintf(stderr, "probe heap overflow (case %u)\n", C.index); exit(7); }
    return p;
}
static uint32_t alloc(uint32_t bytes) { return alloc_at(bytes, chance(70) ? 0u : 16u * below(4)); }
static void fill(uint32_t va, uint32_t count) { for (uint32_t i = 0; i < count; ++i) MEM32(va + 4u * i) = value_bits(); }

static uint32_t pick_flags(unsigned f)
{
    const uint32_t r = below(100);
    if (f == F_CHAIN) return r < 50 ? 2u : r < 96 ? 3u : 1u;
    if (f == F_SIMPLE) return r < 45 ? 0u : r < 90 ? 1u : r < 95 ? 3u : 2u;
    if (f == F_X87) return r < 30 ? 3u : r < 55 ? 4u + below(4) : r < 75 ? 1u : 0u;
    return r < 40 ? 3u : r < 52 ? 2u : r < 64 ? 1u : r < 76 ? 0u : r < 86 ? 4u + below(4) : r < 93 ? 8u << below(4) : rnd();
}
static void quaternion(uint32_t at)
{
    float q[4], n = 0.0f;
    for (int k = 0; k < 4; ++k) { q[k] = frand(-1.0f, 1.0f); n += q[k] * q[k]; }
    const float s = n > 1e-6f && chance(80) ? 1.0f / sqrtf(n) : 1.0f;
    for (int k = 0; k < 4; ++k) MEM32(at + 4u * k) = fb(q[k] * s);
}

static const uint16_t CONTROL_WORDS[8] = {0x0C7F, 0x027F, 0x007F, 0x0E7F, 0x047F, 0x037F, 0x087F, 0x0F7F};
static const uint32_t SSE[4] = {0x50010CB0u, 0x50010B20u, 0x50010900u, 0x50010E00u};
static const uint32_t X87[4] = {0x50010690u, 0x50010710u, 0x500107E0u, 0x50010850u};
static const uint32_t LAZY[4] = {0x50010890u, 0x50010E40u, 0x50010E50u, 0x50010E60u};

static void setup(unsigned index)
{
    memset(&C, 0, sizeof C);
    C.index = index;
    C.family = index % 16u;
    C.seed = index * 0x9E3779B9u + 0x7F4A7C15u;
    rs = C.seed | 1u;
    for (int i = 0; i < 8; ++i) rnd();
    const unsigned f = C.family < 4u ? F_RANDOM : C.family;
    nan_family = f == F_NAN;
    C.thunk = chance(30);
    C.check = check_all || (index % 4u) == 1u;

    memcpy(arena_host(), pristine, IMAGE_SIZE);
    memset(arena_host() + IMAGE_SIZE, 0, ARENA_SIZE - IMAGE_SIZE);
    for (uint32_t a = DATA; a < DATA + SOUP_DATA; a += 4u) MEM32(a) = soup_at(a, C.seed);
    for (uint32_t a = STACK_TOP - SOUP_STACK; a < STACK_TOP; a += 4u) MEM32(a) = soup_at(a, C.seed);
    heap = DATA;

    /* the stack: the export's or 0x5003ECC0's return slot */
    const uint32_t top = 0x50230000u - 4u * below(512);
    if (C.thunk) { C.T = top; C.E = top - 0x1Cu; C.final_esp = top + 0x1Cu; }
    else { C.E = top; C.final_esp = top + 4u; }
    C.S = ((C.E - 4u) & ~0xFu) - 0x80u;

    /* the kernel table and the lazy init's CPUID bytes */
    const uint32_t *set = SSE;
    if (f == F_LAZY) set = LAZY;
    else if (f == F_X87) set = chance(70) ? X87 : SSE;
    else if (chance(4)) set = X87;
    else if (chance(4)) set = LAZY;
    for (uint32_t k = 0; k < 4; ++k) MEM32(TABLE + 4u * k) = set[k];
    if (f == F_FOREIGN) {
        /* any kernel of the slot's arity: the other sets, a foreign one, 0x50010B20 and 0x50010E00 swapped */
        for (uint32_t k = 0; k < 4; ++k) {
            const uint32_t r = below(100);
            if (r < 30) MEM32(TABLE + 4u * k) = FOREIGN_A;
            else if (r < 45) MEM32(TABLE + 4u * k) = X87[k];
            else if (r < 55) MEM32(TABLE + 4u * k) = LAZY[k];
            else if (r < 70 && (k == 1 || k == 3)) MEM32(TABLE + 4u * k) = chance(50) ? SSE[4 - k] : X87[4 - k];
        }
    }
    sse_in = cpuid_sse = f == F_LAZY ? chance(65) : 1;
    MEM8(CPUID_FIRST) = (uint8_t)(f == F_LAZY ? chance(80) : 0);
    MEM8(CPUID_RESULT) = (uint8_t)(f == F_LAZY ? chance(50) : 1);
    if (f == F_NAN && chance(15)) MEM32(F_ONE) = value_bits();

    /* the timers: the call's block and the current (parent) block */
    uint32_t parent = chance(50) ? MEM32(TIMER_CURRENT) : alloc(0x40);
    uint32_t block = alloc(0x40);
    C.block_new = alloc(0x40);
    for (uint32_t i = 0; i < 0x40; i += 4u) {
        MEM32(block + i) = rnd(); MEM32(C.block_new + i) = rnd();
        if (parent >= DATA) MEM32(parent + i) = rnd();
    }
    if (f == F_TIMER) {
        switch (below(5)) {
        case 0: block = parent + 8u; break;                    /* the blocks overlap */
        case 1: block = parent; break;
        case 2: block = TIMER_CURRENT - 4u; break;             /* the call count is the current pointer */
        case 3: parent = TIMER_CURRENT - 16u; break;           /* the parent's sum is the current pointer */
        default: break;
        }
        if (parent >= DATA) { MEM32(parent + 16u) = 0xFFFFFFFFu - below(64); MEM32(parent + 20u) = 0xFFFFFFFFu - below(2); }
        if (block >= DATA) MEM32(block + 8u) = 0xFFFFFFFFu - below(64);
    }
    MEM32(TIMER_CURRENT) = parent;
    MEM32(TIMER_BLOCK) = block;
    MEM8(TIMER_FLAG) = (uint8_t)((rnd() & 0xFEu) | (f == F_REGISTER ? 0u : 1u));
    C.block = block; C.parent = parent;
    tsc_base = ((uint64_t)rnd() << 32) | rnd();
    if (chance(25)) tsc_base |= 0xFFFFFF00u;
    switch (below(4)) {
    case 0: tsc_step = below(5000); break;
    case 1: tsc_step = 0x100000000ull - below(100); break;
    case 2: tsc_step = ((uint64_t)rnd() << 32) | rnd(); break;
    default: tsc_step = rnd(); break;
    }

    /* the bone range */
    int32_t first, count;
    unsigned v = below(8);
    if (f == F_CHAIN) { first = (int32_t)below(3); count = 8 + (int32_t)below(120); }
    else if (f == F_ALIAS) { first = (int32_t)below(4); count = v == 4 || v == 5 ? 1 : 1 + (int32_t)below(24); }
    else if (f == F_ERRORS) {
        v = below(6);
        if (v == 0) { first = 0x7FFFFFF0 + (int32_t)below(8); count = 0x10 + (int32_t)below(0x20); }
        else if (v == 3) { first = -1 - (int32_t)below(3); count = 1 + (int32_t)below(8); }
        else if (v == 4) { first = (int32_t)below(6); count = 0; }
        else { first = (int32_t)below(6); count = 1 + (int32_t)below(24); }
    } else { first = chance(50) ? 0 : (int32_t)below(8); count = chance(4) ? 0 : 1 + (int32_t)below(48); }
    C.variant = v;
    C.first = first; C.count = count;
    const int overflowing = f == F_ERRORS && v == 0;
    C.lo = overflowing ? 0 : first < 0 ? first : 0;
    C.hi = overflowing ? 4 : (count > 0 ? first + count : first) + 4;
    const uint32_t rows = (uint32_t)(C.hi - C.lo);

    /* skeleton bones (0x9C: parent at +4, InverseWorld4x4 at +0x4C), local pose entries (0x50), W and C rows */
    uint32_t residue = 16u * below(4);
    if (f == F_FRAME) residue = (C.S + 0x10u * below(4)) & 63u;     /* a parent row can land in the frame */
    const uint32_t bones = alloc(0x9Cu * rows) - 0x9Cu * (uint32_t)C.lo;
    const uint32_t entries = alloc(0x50u * rows) - 0x50u * (uint32_t)C.lo;
    uint32_t W = alloc_at(64u * rows, residue) - 64u * (uint32_t)C.lo;
    uint32_t Cc = alloc(64u * rows) - 64u * (uint32_t)C.lo;
    for (int32_t b = C.lo; b < C.hi; ++b) {
        const uint32_t bone = bones + 0x9Cu * (uint32_t)b, entry = entries + 0x50u * (uint32_t)b;
        fill(bone, 0x9Cu / 4u);
        const uint32_t r = below(100);
        int32_t p;
        if (f == F_CHAIN) p = b == C.lo || chance(10) ? -1 : chance(70) ? b - 1 : C.lo + (int32_t)below((uint32_t)(b - C.lo));
        else if (r < 22) p = -1;
        else if (r < 86) p = b > C.lo ? C.lo + (int32_t)below((uint32_t)(b - C.lo)) : -1;
        else if (r < 93) p = b + 1 + (int32_t)below(3) < C.hi ? b + 1 + (int32_t)below(3) : -1;   /* forward: stale */
        else if (r < 96) p = b;                                                                  /* itself */
        else p = C.lo + (int32_t)below(rows);
        if (f == F_ALIAS && v == 0 && chance(30)) p = b;
        MEM32(bone + 4u) = (uint32_t)p;
        fill(entry, 20);
        MEM32(entry + 8u) = pick_flags(f);
        if (!nan_family || chance(50)) quaternion(entry + 0x18u);
        if (chance(85)) {                                       /* a sane scale-shear for 0x50010E00 */
            for (uint32_t k = 0; k < 9; ++k) MEM32(entry + 0x28u + 4u * k) = fb((k % 4u == 0 ? 1.0f : 0.0f) + frand(-0.1f, 0.1f));
        }
        fill(W + 64u * (uint32_t)b, 16);
        fill(Cc + 64u * (uint32_t)b, 16);
    }
    C.bones = bones; C.entries = entries; C.W = W; C.C = Cc;

    /* the offset: NULL (the identity), aligned or not */
    uint32_t a5 = 0;
    {
        const uint32_t r = below(100);
        if (r >= 30) {
            a5 = alloc_at(0x48u, 0) + (r < 65 ? 0u : 4u * (1u + below(3)));
            fill(a5, 16);
            if (chance(30)) for (uint32_t k = 0; k < 16; ++k) MEM32(a5 + 4u * k) = k % 5u == 0 ? 0x3F800000u : 0u;
        }
    }

    /* the pose headers */
    const int32_t end = first + count;
    C.count_l = (uint32_t)(overflowing ? 8 : end + (int32_t)below(3));
    C.count_w = (uint32_t)(overflowing ? 8 : end + (int32_t)below(3));
    if (f == F_ERRORS && v == 1) C.count_l = (uint32_t)(end - 1 - (int32_t)below(2));
    if (f == F_ERRORS && v == 2) C.count_w = (uint32_t)(end - 1 - (int32_t)below(2));
    if (f == F_ERRORS && v == 5) { C.count_l = (uint32_t)end; C.count_w = (uint32_t)end; }
    uint32_t a1 = alloc(16), a4 = alloc(8), a6 = alloc(12);

    /* aliasing: outputs over inputs */
    if (f == F_ALIAS && count > 0) {
        const uint32_t i = (uint32_t)first + below((uint32_t)count);
        switch (v) {
        case 1: a5 = W + 64u * i + (chance(70) ? 16u * below(4) : 4u + 4u * below(3)); break;   /* the offset in W */
        case 2: Cc = chance(50) ? W : W + 16u * (1u + below(3)); break;                       /* C over W */
        case 3: {                                                                               /* W over entries */
            const uint32_t e = alloc(0x50u * rows + 0x100u);
            for (uint32_t k = 0; k < 0x50u * rows / 4u; ++k) MEM32(e + 4u * k) = MEM32(entries + 0x50u * (uint32_t)C.lo + 4u * k);
            W = e + 4u * below(16) - 64u * (uint32_t)C.lo;
            break; }
        case 4: {                                                                               /* IW over W (one bone) */
            const uint32_t w = W + 64u * i;
            const uint32_t nb = w - 0x4Cu - 0x9Cu * i + 4u * below(8);
            for (uint32_t k = 0; k < 0x9Cu / 4u; ++k) MEM32(nb + 0x9Cu * i + 4u * k) = MEM32(bones + 0x9Cu * i + 4u * k);
            MEM32(nb + 0x9Cu * i + 4u) = 0xFFFFFFFFu;
            C.bones = nb;
            break; }
        case 5: {                                                                               /* the position in W */
            const uint32_t w = W + 64u * i;
            const uint32_t ne = w - 0xCu - 0x50u * i + 4u * below(14);
            for (uint32_t k = 0; k < 20u; ++k) MEM32(ne + 0x50u * i + 4u * k) = MEM32(entries + 0x50u * i + 4u * k);
            MEM32(ne + 0x50u * i + 8u) = chance(50) ? 1u : 2u;
            C.entries = ne;
            break; }
        case 6:                                                                                 /* C over the 1.0 */
            if (count >= 2) Cc = 0x500565F8u - 64u * (uint32_t)(end - 2);
            break;
        default: break;
        }
        C.W = W; C.C = Cc;
    }

    /* the frame zone: headers or the offset there (the whole original), a parent row there (the frame written) */
    if (f == F_FRAME) {
        const uint32_t r = below(4);
        if (r == 0) { a4 = C.S + 0x34u; MEM32(a4) = C.count_l; MEM32(a4 + 4u) = C.entries; }
        else if (r == 1) a5 = C.S + 0x34u + 4u * below(3);
        else if (count > 0) {
            static const uint32_t targets[6] = {0x00u, 0x10u, 0x20u, 0x30u, 0x40u, 0x50u};
            const uint32_t target = C.S + targets[below(6)];
            if (((target - W) & 63u) == 0) {
                const uint32_t b = (uint32_t)first + below((uint32_t)count);
                MEM32(C.bones + 0x9Cu * b + 4u) = (target - W) >> 6;
            }
        }
    }

    MEM32(a1 + 8u) = C.bones;
    if (a4 != C.S + 0x34u) { MEM32(a4) = C.count_l; MEM32(a4 + 4u) = C.entries; }
    MEM32(a6) = C.count_w; MEM32(a6 + 4u) = C.W; MEM32(a6 + 8u) = C.C;
    C.a1 = a1; C.a4 = a4; C.a5 = a5; C.a6 = a6;

    /* the arguments */
    const uint32_t at = C.thunk ? C.T : C.E;
    MEM32(at) = RECOMP_RETADDR;
    MEM32(at + 4u) = a1; MEM32(at + 8u) = (uint32_t)first; MEM32(at + 12u) = (uint32_t)count;
    MEM32(at + 16u) = a4; MEM32(at + 20u) = a5; MEM32(at + 24u) = a6;

    /* the machine */
    g_eax = rnd(); g_ecx = rnd(); g_edx = rnd(); g_ebx = rnd(); g_esp = at; g_ebp = rnd(); g_esi = rnd(); g_edi = rnd();
    g_flag_k = FK_ADD; g_flag_a = rnd(); g_flag_b = rnd(); g_flag_cf = rnd() & 1u; g_cur_func = rnd(); g_mxcsr = 0x1F80u;
    g_fp_sp = 100 + (int)below(40);
    for (unsigned i = 0; i < RECOMP_X87_SLOTS; ++i) { g_st_win[i] = (double)i * 0.375 - 7.0; g_st_i64_win[i] = (int64_t)rnd(); }
    g_fp_top = chance(80) ? 0 : (int)below(4) - 1;
    static const int cmps[5] = {-1, 0, 1, 2, 0x41};
    void_fpu_cmp = cmps[below(5)];
    const uint16_t cw = chance(50) ? 0x0C7F : CONTROL_WORDS[below(8)];
    g_fpu_cw = cw;
    fp_cw_masks(cw);
    for (int r = 0; r < 8; ++r) for (int k = 0; k < 4; ++k) g_xmm[r].u32[k] = value_bits();
    const uint32_t Y = RECOMP_YIELD_EVERY;
    const uint32_t r = below(100);
    g_backedges = f == F_HANDOVER ? Y - 1u - below(2) : r < 50 ? below(Y) : r < 70 ? Y - 1u : r < 80 ? Y + below(3) : 0u;
    recomp_yield_hook = f == F_HANDOVER || chance(80) ? test_yield : NULL;
    yield_policy = C.check ? below(2) : f == F_HANDOVER ? 0xFFu & rnd() : below(256);

    /* what the events digest: every live guest state outside the stack below the final ESP */
    nwatch = 0;
    watch(TIMER_CURRENT - 16u, TIMER_CURRENT + 16u);
    watch(TIMER_BLOCK - 4u, TIMER_FLAG + 8u);
    watch(CPUID_FIRST, CPUID_FIRST + 4u);
    watch(F_ONE - 4u, TABLE + 16u);
    watch(IDENTITY, IDENTITY + 64u);
    if (block >= DATA) watch(block, block + 0x20u);
    if (parent >= DATA) watch(parent, parent + 0x20u);
    if (!overflowing) {
        watch(C.W + 64u * (uint32_t)C.lo, C.W + 64u * (uint32_t)C.hi);
        watch(C.C + 64u * (uint32_t)C.lo, C.C + 64u * (uint32_t)C.hi);
        watch(C.entries + 0x50u * (uint32_t)C.lo, C.entries + 0x50u * (uint32_t)C.hi);
        watch(C.bones + 0x9Cu * (uint32_t)C.lo, C.bones + 0x9Cu * (uint32_t)C.hi);
    }
    if (a5 >= DATA && a5 < DATA_END) watch(a5, a5 + 64u);
    watch(FOREIGN_OUT, FOREIGN_OUT + 64u);
    watch(C.final_esp, C.final_esp + 0x20u);
}

/* ------------------------------------------------------------ comparison */
static const char *where(uint32_t a, char *buffer)
{
    if (C.count >= 0 && a >= C.W + 64u * (uint32_t)C.lo && a < C.W + 64u * (uint32_t)C.hi)
        sprintf(buffer, "world bone %d +0x%02X", (int)((int32_t)(a - C.W) >> 6), (a - C.W) & 63u);
    else if (C.count >= 0 && a >= C.C + 64u * (uint32_t)C.lo && a < C.C + 64u * (uint32_t)C.hi)
        sprintf(buffer, "composite bone %d +0x%02X", (int)((int32_t)(a - C.C) >> 6), (a - C.C) & 63u);
    else if (a >= TABLE && a < TABLE + 16u) sprintf(buffer, "kernel table");
    else if (a >= TIMER_CURRENT - 16u && a < TIMER_CURRENT + 16u) sprintf(buffer, "timer current %+d", (int)(a - TIMER_CURRENT));
    else if ((a >= C.block && a < C.block + 0x20u) || (a >= C.parent && a < C.parent + 0x20u)) sprintf(buffer, "timer block");
    else if (a >= STACK_LOW && a < STACK_TOP) sprintf(buffer, "stack E%+d", (int)(a - C.E));
    else sprintf(buffer, "guest");
    return buffer;
}
static void print_case(FILE *out)
{
    fprintf(out, "  case %u family %s variant %u seed %08X: %s first %d count %d E %08X S %08X W %08X C %08X bones %08X "
            "entries %08X offset %08X counts %u/%u cw %04X backedges %u hook %s policy %u table %08X %08X %08X %08X\n",
            C.index, family_name(C.family), C.variant, C.seed, C.thunk ? "export" : "entry", C.first, C.count, C.E, C.S,
            C.W, C.C, C.bones, C.entries, C.a5, C.count_l, C.count_w, cpu_in.cw, cpu_in.edges, hook_in ? "yes" : "no",
            yield_policy, *(uint32_t *)(input_mem + (TABLE - ARENA)), *(uint32_t *)(input_mem + (TABLE + 4u - ARENA)),
            *(uint32_t *)(input_mem + (TABLE + 8u - ARENA)), *(uint32_t *)(input_mem + (TABLE + 12u - ARENA)));
}
static void print_events(FILE *out, int which, unsigned from, unsigned to)
{
    for (unsigned i = from; i < to && i < nevents[which]; ++i) {
        const event_t *e = &events[which][i];
        fprintf(out, "    %s event %u: kind %u", which ? "native" : "original", i, e->kind);
        for (int k = 0; k < 12; ++k) fprintf(out, " %08X", e->v[k]);
        fprintf(out, " digest %016llX xmm %016llX\n", (unsigned long long)e->digest, (unsigned long long)e->xmm);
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
static const char *MODE_NAME[4] = {"original", "native", "check", "native without look-ahead"};
static int compare(int mode, const cpu_t *a, const cpu_t *o, unsigned tsc_native, unsigned tsc_original)
{
    char line[512], place[96];
    int bad = 0, event_at = -1;
    message_length = 0;
    messages[0] = 0;
    for (int i = 0; i < 8; ++i)
        if (a->r[i] != o->r[i]) { sprintf(line, "register %s: native %08X original %08X", REG[i], a->r[i], o->r[i]); bad |= report(line); }
    for (int i = 0; i < 4; ++i)
        if (a->f[i] != o->f[i]) { sprintf(line, "lazy flag %d: native %08X original %08X", i, a->f[i], o->f[i]); bad |= report(line); }
    if (a->edges != o->edges) { sprintf(line, "back edges: native %u original %u", a->edges, o->edges); bad |= report(line); }
    if (a->cmp != o->cmp) { sprintf(line, "void_fpu_cmp: native %d original %d", a->cmp, o->cmp); bad |= report(line); }
    if (a->top != o->top || a->sp != o->sp) { sprintf(line, "x87 top/sp: native %d/%d original %d/%d", a->top, a->sp, o->top, o->sp); bad |= report(line); }
    if (a->cw != o->cw || a->round_mask != o->round_mask || a->store_mask != o->store_mask) { sprintf(line, "control word or masks"); bad |= report(line); }
    if (memcmp(g_st_win, win_oracle, sizeof win_oracle) || memcmp(g_st_i64_win, win_i64_oracle, sizeof win_i64_oracle)) { sprintf(line, "x87 window"); bad |= report(line); }
    if (a->cur != o->cur) { sprintf(line, "g_cur_func: native %08X original %08X", a->cur, o->cur); bad |= report(line); }
    if (a->mxcsr != o->mxcsr) { sprintf(line, "MXCSR: native %08X original %08X", a->mxcsr, o->mxcsr); bad |= report(line); }
    for (int r = 0; r < 8; ++r)
        for (int k = 0; k < 4; ++k)
            if (a->xmm[r].u32[k] != o->xmm[r].u32[k]) {
                sprintf(line, "xmm%d[%d]: native %08X original %08X", r, k, a->xmm[r].u32[k], o->xmm[r].u32[k]);
                bad |= report(line);
            }
    if (tsc_native != tsc_original) { sprintf(line, "rdtsc reads: native %u original %u", tsc_native, tsc_original); bad |= report(line); }
    if (overflow[0] || overflow[1]) { sprintf(line, "event log overflow"); bad |= report(line); }
    if (nevents[0] != nevents[1] || memcmp(events[0], events[1], nevents[0] * sizeof(event_t))) {
        unsigned i = 0;
        while (i < nevents[0] && i < nevents[1] && !memcmp(&events[0][i], &events[1][i], sizeof(event_t))) ++i;
        sprintf(line, "events: native %u original %u, first difference at event %u", nevents[1], nevents[0], i);
        bad |= report(line);
        event_at = (int)i;
    }
    const uint8_t *now = arena_host();
    unsigned shown = 0, differing = 0;
    const uint32_t below_esp = STACK_LOW - ARENA, above_esp = C.final_esp - ARENA;
    const int same = !memcmp(now, oracle_mem, below_esp) && !memcmp(now + above_esp, oracle_mem + above_esp, ARENA_SIZE - above_esp);
    for (uint32_t o4 = 0; !same && o4 < ARENA_SIZE; o4 += 4u) {
        const uint32_t va = ARENA + o4;
        if (va >= STACK_LOW && va < C.final_esp) continue;
        uint32_t x, y;
        memcpy(&x, now + o4, 4);
        memcpy(&y, oracle_mem + o4, 4);
        if (x == y) continue;
        ++differing;
        if (shown < 8) { ++shown; sprintf(line, "memory %08X (%s): native %08X original %08X", va, where(va, place), x, y); bad |= report(line); }
    }
    if (differing) { sprintf(line, "%u differing guest dwords", differing); bad |= report(line); }
    if (bad) {
        if (failure_details < detail_limit) {
            fprintf(stderr, "DIFFERENTIAL FAIL case %u mode %s\n", C.index, MODE_NAME[mode]);
            print_case(stderr);
            fputs(messages, stderr);
            if (event_at >= 0) { print_events(stderr, 0, (unsigned)event_at, (unsigned)event_at + 2); print_events(stderr, 1, (unsigned)event_at, (unsigned)event_at + 2); }
        }
        ++failure_details;
    }
    return bad;
}

int main(int argc, char **argv)
{
    unsigned cases = 4000, only = ~0u, stop = 0, modes_run = 0xEu;     /* modes 1, 2 (check cases) and 3 */
    for (int i = 1; i < argc; ++i) {
        if (!strncmp(argv[i], "cases=", 6)) cases = (unsigned)strtoul(argv[i] + 6, NULL, 10);
        else if (!strncmp(argv[i], "only=", 5)) only = (unsigned)strtoul(argv[i] + 5, NULL, 10);
        else if (!strcmp(argv[i], "verbose")) verbose = 1;
        else if (!strcmp(argv[i], "stop")) stop = 1;
        else if (!strcmp(argv[i], "checkall")) check_all = 1;
        else if (!strncmp(argv[i], "details=", 8)) detail_limit = (unsigned)strtoul(argv[i] + 8, NULL, 10);
        else if (!strncmp(argv[i], "modes=", 6)) {              /* the kernel modes to run, e.g. modes=2 */
            modes_run = 0;
            for (const char *m = argv[i] + 6; *m; ++m) if (*m >= '1' && *m <= '3') modes_run |= 1u << (*m - '0');
        }
    }
    if (verbose) setvbuf(stdout, NULL, _IONBF, 0);
    uint8_t *want = (uint8_t *)GPTR(ARENA);
    if (VirtualAlloc(want, ARENA_SIZE, 0x3000u, 0x04u) != want) { fprintf(stderr, "cannot map the guest arena\n"); return 2; }
    FILE *image = fopen("image.bin", "rb");
    if (!image || fread(pristine, 1, IMAGE_SIZE, image) != IMAGE_SIZE) { fprintf(stderr, "cannot read image.bin\n"); return 2; }
    fclose(image);
    unsigned ran = 0, thunks = 0, checks = 0, runs = 0;
    unsigned long long bones = 0, events_total = 0;
    for (unsigned index = 0; index < cases; ++index) {
        if (only != ~0u && index != only) continue;
        setup(index);
        memcpy(input_mem, arena_host(), ARENA_SIZE);
        take(&cpu_in);
        memcpy(win_in, g_st_win, sizeof win_in);
        memcpy(win_i64_in, g_st_i64_win, sizeof win_i64_in);
        hook_in = recomp_yield_hook;
        if (verbose) print_case(stdout);
        ++ran;
        thunks += C.thunk;
        /* the oracle */
        restore_input();
        side = 0; nevents[0] = 0; overflow[0] = 0;
        if (C.thunk) sub_5004B630(); else sub_5003ECC0();
        cpu_t original;
        take(&original);
        const unsigned tsc_original = tsc_calls;
        memcpy(oracle_mem, arena_host(), ARENA_SIZE);
        memcpy(win_oracle, g_st_win, sizeof win_oracle);
        memcpy(win_i64_oracle, g_st_i64_win, sizeof win_i64_oracle);
        if (original.r[4] != C.final_esp) { fprintf(stderr, "oracle returned with ESP %08X (case %u)\n", original.r[4], index); return 4; }
        total_yields += yields;
        events_total += nevents[0];
        if (C.count > 0) bones += (unsigned long long)C.count;
        if (verbose) print_events(stdout, 0, 0, nevents[0]);
        int bad = 0;
        static const int modes[3] = {1, 3, 2};
        for (int m = 0; m < 3; ++m) {
            const int mode = modes[m];
            if (!(modes_run & (1u << mode)) || (mode == 2 && !C.check)) continue;
            restore_input();
            side = 1; nevents[1] = 0; overflow[1] = 0;
            const unsigned long long mismatches = kernel_counter(14);
            if (C.thunk) kernel_export(mode); else kernel_entry(C.E, mode);
            cpu_t native;
            take(&native);
            if (verbose) { printf("  mode %s:\n", MODE_NAME[mode]); print_events(stdout, 1, 0, nevents[1]); }
            ++runs;
            checks += mode == 2;
            bad |= compare(mode, &native, &original, tsc_calls, tsc_original);
            if (mode == 2 && kernel_counter(14) != mismatches) {
                if (failure_details++ < detail_limit) {
                    fprintf(stderr, "DIFFERENTIAL FAIL case %u: the check mode reported %llu mismatches\n", index, kernel_counter(14) - mismatches);
                    print_case(stderr);
                }
                bad = 1;
            }
        }
        if (bad) { ++failures; if (stop) break; }
    }
    unsigned long long guest = guest_calls[1];
    printf("%s %u cases (%u through the export, %u check runs, %u kernel runs): %u failing; %llu bones; %u hand-overs; "
           "native identity/position/orientation %llu/%llu/%llu; NaN fallbacks %llu/%llu/%llu; overlap fallbacks %llu/%llu/%llu; "
           "guest kernel calls %llu (wrapped %llu); parent in the frame %llu; declined %llu; native hand-overs %llu; "
           "check calls %llu with %llu mismatches; %llu oracle events\n",
           failures ? "FAIL" : "PASS", ran, thunks, checks, runs, failures, bones, total_yields,
           kernel_counter(0), kernel_counter(1), kernel_counter(2), kernel_counter(3), kernel_counter(4), kernel_counter(5),
           kernel_counter(6), kernel_counter(7), kernel_counter(8), kernel_counter(9), guest, kernel_counter(10),
           kernel_counter(11), kernel_counter(12), kernel_counter(13), kernel_counter(14), events_total);
    return failures ? 1 : 0;
}
'''

CLANG_FLAGS = ["/nologo", "/W0", "/O2", "/std:c11", "/D_CRT_SECURE_NO_WARNINGS", "/clang:--target=x86_64-pc-windows-msvc",
               "/clang:-fno-strict-aliasing", "/clang:-fwrapv", "/clang:-ffp-contract=off", "/DRECOMP_X87_WINDOW",
               "/DVOID_GUEST_BASE=0x200000000ull"]
YIELD_EVERY = 5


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


def common_objects(extracted, env, edition="toe"):
    """The oracle units and the harness, shared by every kernel variant."""
    common = here(edition) / "common"
    common.mkdir(parents=True, exist_ok=True)
    closure = set(extracted["closure"])
    referenced = set(extracted["referenced"])
    assert referenced <= closure | set(STUBS), sorted(referenced - closure - set(STUBS))
    assert set(ROOTS) <= closure
    funcs = "#pragma once\n#include \"recomp_types.h\"\nvoid void_lift_trap(uint32_t address, const char *instruction);\n"
    funcs += "".join("void sub_%s(void);\n" % a for a in sorted(referenced | closure))
    headers = {"recomp_types.h": runtime_header(), "granny2_funcs.h": funcs, "host.h": HOST_SHIM,
               "native_mode.h": (ROOT / "android/host/native_mode.h").read_text(encoding="utf-8")}
    for name, text in headers.items():
        write_if_changed(common / name, text)
    image = pefile.PE(str(image_of(edition)), fast_load=True)
    assert image.OPTIONAL_HEADER.ImageBase == 0x50000000, hex(image.OPTIONAL_HEADER.ImageBase)
    assert image.OPTIONAL_HEADER.SizeOfImage <= 0x86000, hex(image.OPTIONAL_HEADER.SizeOfImage)
    mapped = image.get_memory_mapped_image()[:0x86000]
    write_if_changed(common / "image.bin", mapped + bytes(0x86000 - len(mapped)))
    header_digest = digest_text(*headers.values())
    flags = CLANG_FLAGS + ["/DRECOMP_YIELD_EVERY=%du" % YIELD_EVERY, "/I" + str(common)]
    jobs, objects = [], []
    for unit, text in sorted(extracted["units"].items()):
        source = common / ("oracle_" + unit)
        write_if_changed(source, text)
        unit_flags = flags + ["/DRECOMP_LOCAL_REGS", "/DRECOMP_PLAIN_MEMORY"]
        obj = common / ("oracle_" + unit.replace(".c", ".obj"))
        jobs.append((source, obj, unit_flags, common, digest_text(text, header_digest, *unit_flags)))
        objects.append(obj)
    write_if_changed(common / "probe.c", PROBE)
    jobs.append((common / "probe.c", common / "probe.obj", flags, common, digest_text(PROBE, header_digest, *flags)))
    objects.append(common / "probe.obj")
    return common, flags, jobs, objects


def build_probe(label, kernel_source=None, extra_flags=(), edition="toe"):
    """Build build/tests/worldpose-native[-edition]/<label>/probe.exe: the oracle, the harness and a kernel."""
    env, linker = environment("x64")
    extracted = production_units(edition)
    common, flags, jobs, objects = common_objects(extracted, env, edition)
    out = here(edition) / label
    if edition != "toe":
        extra_flags = tuple(extra_flags) + ("/DHOMM5_LEGACY_UI",)
    out.mkdir(parents=True, exist_ok=True)
    text = kernel_source if kernel_source is not None else SOURCE.read_text(encoding="utf-8")
    write_if_changed(out / "worldpose_native.c", text)
    write_if_changed(out / "kernel.c", KERNEL)
    kernel_flags = flags + list(extra_flags) + ["/I" + str(out)]
    kernel_obj = out / "kernel.obj"
    jobs.append((out / "kernel.c", kernel_obj, kernel_flags, out,
                 digest_text(text, KERNEL, *((common / name).read_text() for name in ("recomp_types.h", "host.h", "native_mode.h")),
                             *kernel_flags)))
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


SUMMARY = re.compile(
    r"(PASS|FAIL) (\d+) cases \((\d+) through the export, (\d+) check runs, (\d+) kernel runs\): (\d+) failing; (\d+) bones; "
    r"(\d+) hand-overs; native identity/position/orientation (\d+)/(\d+)/(\d+); NaN fallbacks (\d+)/(\d+)/(\d+); "
    r"overlap fallbacks (\d+)/(\d+)/(\d+); guest kernel calls (\d+) \(wrapped (\d+)\); parent in the frame (\d+); "
    r"declined (\d+); native hand-overs (\d+); check calls (\d+) with (\d+) mismatches; (\d+) oracle events")
SUMMARY_KEYS = ("verdict", "cases", "exports", "checks", "runs", "failing", "bones", "yields", "native_identity",
                "native_position", "native_rotation", "nan_identity", "nan_position", "nan_rotation", "overlap_identity",
                "overlap_position", "overlap_rotation", "guest", "wrapped", "zone", "declined", "native_yields",
                "check_calls", "check_mismatches", "events")


def summary_counts(stdout):
    m = SUMMARY.search(stdout)
    assert m, stdout
    return {k: (v if k == "verdict" else int(v)) for k, v in zip(SUMMARY_KEYS, m.groups())}


def kernel_mutant(*edits):
    text = SOURCE.read_text(encoding="utf-8")
    for old, new in edits:
        assert text.count(old) == 1, old
        text = text.replace(old, new, 1)
    return text


# Plausible slips, one or a few textual edits each; every one must fail the differential run.
MUTANTS = {
    # a subtraction's operands swapped (the diagonal 1 - (2zz + 2yy))
    "subtraction": [("const float r00 = one - (a4[2] + a4[1]);", "const float r00 = (a4[2] + a4[1]) - one;")],
    # a multiply-add fused (one rounding instead of two)
    "fma": [("    w0 = w0 + WP_LANE(a0, 2) * p1;", "    w0 = __builtin_elementwise_fma(WP_LANE(a0, 2), p1, w0);")],
    # the NaN check gone: tainted NaN outputs are stored
    "nan-check": [("    if (wp_nan(&o)) {", "    if (0 && wp_nan(&o)) {")],
    # the overlap check gone: W[i] over its parent, position or InverseWorld4x4
    "overlap-check": [("    if (wp_overlap(w, 64u, parent, 64u) ||\n", "    if (0 && wp_overlap(w, 64u, parent, 64u) ||\n")],
    # the per-call shortcut wrong: W's rows taken as apart from the entries and bones when they are not
    "apart": [("        wp_loop(&call, lead, 0, &x);", "        wp_loop(&call, lead, 1, &x);")],
    # the hand-over one back edge late
    "late-handover": [("if (++g_backedges >= RECOMP_YIELD_EVERY && recomp_yield_hook) {",
                       "if (++g_backedges > RECOMP_YIELD_EVERY && recomp_yield_hook) {")],
    # xmm0/xmm1 of 0x50010900 not left in the XMM file
    "xmm-left": [("    if (all) { x->r[0] = o->w2; x->r[1] = o->x1; }\n", "")],
    # the carry into the call's cycle sum dropped
    "timer-carry": [("st32(block + 12u, ld32(block + 12u) + hi + (sum < lo));", "st32(block + 12u, ld32(block + 12u) + hi);")],
    # the frame not written for a parent matrix inside it
    "frame": [("                wp_frame(call, j, e8, w, flags);\n", "")],
    # the kernel table read once per call instead of once per bone (the lazy thunks, a hand-over's switch)
    "cached-table": [("        const uint32_t fn = ld32(WP_TABLE + 4u * kind);", "        const uint32_t fn = table[kind];"),
                     ("    uint32_t kernel_edx = 0;\n",
                      "    uint32_t kernel_edx = 0;\n    uint32_t table[4];\n"
                      "    for (uint32_t k = 0; k < 4u; ++k) table[k] = ld32(WP_TABLE + 4u * k);\n")],
    # the 1.0 at 0x50056634 read once per call (a hand-over or a composite row over it changes it)
    "cached-one": [("    const float one = ldf(WP_F_ONE);\n", "    const float one = wp_one;\n"),
                   ("static inline __attribute__((always_inline)) void wp_rotation(",
                    "static float wp_one;\nstatic inline __attribute__((always_inline)) void wp_rotation("),
                   ("    call.t0 = __rdtsc();\n", "    call.t0 = __rdtsc();\n    wp_one = ldf(WP_F_ONE);\n")],
}


class WorldPoseNativeTest(unittest.TestCase):
    def test_pinned_production_bodies(self):
        # worldpose_native.c transcribes these bodies (operation order, call sites, registers, frame): a regenerated
        # or differently transformed body fails here first; re-pin after the kernel was checked against it.
        extracted = production_units()
        found = {a: hashlib.sha256(extracted["bodies"][a].encode("utf-8")).hexdigest()[:16] for a in PINNED}
        self.assertEqual(found, PINNED_DIGESTS, "production bodies changed: %s" % json.dumps(found))
        # the indirect calls of the closure: 0x5003ECC0's kernel slots and the lazy thunks' jumps through the table
        self.assertEqual(extracted["indirect"], ["50010890", "50010E40", "50010E50", "50010E60", "5003ECC0"])

    def test_production_oracle(self):
        out = build_probe("exact")
        started = time.time()
        result = run_probe(out, "cases=6400")
        elapsed = time.time() - started
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr[-6000:])
        counts = summary_counts(result.stdout)
        self.assertEqual(counts["verdict"], "PASS")
        self.assertEqual(counts["failing"], 0)
        self.assertEqual(counts["check_mismatches"], 0)
        self.assertGreater(counts["exports"], 1500)
        self.assertGreater(counts["check_calls"], 800)
        self.assertGreater(counts["native_rotation"], 50000)
        self.assertGreater(counts["native_position"], 8000)
        self.assertGreater(counts["native_identity"], 8000)
        for kernel in ("identity", "position", "rotation"):
            self.assertGreater(counts["nan_" + kernel], 200, kernel)
            self.assertGreater(counts["overlap_" + kernel], 20, kernel)
        self.assertGreater(counts["guest"], 20000)
        self.assertGreater(counts["zone"], 20)
        self.assertGreater(counts["declined"], 500)
        self.assertGreater(counts["native_yields"], 20000)
        print(result.stdout.strip() + " [%.1f s]" % elapsed)
        (out / "receipt.json").write_text(json.dumps({
            "source_sha256": hashlib.sha256(SOURCE.read_bytes()).hexdigest(),
            "oracle_units": sorted(production_units()["units"]), "result": result.stdout.strip(),
            "seconds": round(elapsed, 1)}, indent=2) + "\n", encoding="utf-8")

    def test_mutants_rejected(self):
        labels = sorted(MUTANTS)
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
            outs = dict(zip(labels, pool.map(lambda label: build_probe("mutant-" + label, kernel_mutant(*MUTANTS[label])),
                                             labels)))
            results = dict(zip(labels, pool.map(lambda label: run_probe(outs[label], "cases=3200", "stop", "details=1"),
                                                labels)))
        for label in labels:
            with self.subTest(mutant=label):
                self.assertNotEqual(results[label].returncode, 0, results[label].stdout)
                self.assertIn("DIFFERENTIAL FAIL", results[label].stderr)

    def test_check_mode_reports_a_wrong_kernel(self):
        # Mode 2 alone on every case (hand-overs that change no input): the kernel's own check passes the exact
        # kernel and reports the swapped-subtraction mutant (whose final state is the original's either way).
        exact = run_probe(build_probe("exact"), "cases=1600", "checkall", "modes=2")
        self.assertEqual(exact.returncode, 0, exact.stdout + exact.stderr[-3000:])
        counts = summary_counts(exact.stdout)
        self.assertGreater(counts["check_calls"], 900)
        self.assertEqual(counts["check_mismatches"], 0)
        wrong = run_probe(build_probe("mutant-subtraction", kernel_mutant(*MUTANTS["subtraction"])),
                          "cases=1600", "checkall", "modes=2", "stop", "details=1")
        self.assertNotEqual(wrong.returncode, 0, wrong.stdout)
        self.assertIn("the check mode reported", wrong.stderr)
        self.assertNotIn("memory ", wrong.stderr)

    def test_builds_for_arm64(self):
        # The phone's compiler and host flags (tools/build_android.py HOST_FLAGS: -O2 -ffp-contract=off -Wall), with
        # -Werror, for Tribes of the East and the legacy branch; the ToE object has no fused multiply-add.
        import build_android
        from android_tools import CLANG as NDK_CLANG, TOOLCHAIN
        out = HERE / "arm64"
        out.mkdir(parents=True, exist_ok=True)
        for label, extra in (("toe", ["-DVOID_ANDROID_APP"]), ("legacy", ["-DHOMM5_LEGACY_UI"])):
            obj = out / ("worldpose_native-%s.o" % label)
            done = subprocess.run([str(NDK_CLANG), *build_android.HOST_FLAGS, *extra, "-Werror", "-c", str(SOURCE),
                                   "-o", str(obj)], cwd=ROOT, capture_output=True, text=True, timeout=300)
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
            self.assertEqual(done.stderr.strip(), "", done.stderr)
        listing = subprocess.run([str(TOOLCHAIN / "bin/llvm-objdump.exe"), "-d", "--no-show-raw-insn",
                                  str(out / "worldpose_native-toe.o")], capture_output=True, text=True, timeout=300)
        self.assertEqual(listing.returncode, 0, listing.stderr)
        self.assertIn("<wp_run>:", listing.stdout)
        self.assertIsNone(re.search(r"\bf(?:n)?m(?:la|ls|add|sub)\b", listing.stdout))


PINNED_DIGESTS = {"5004B630": "6097fac7df0c21be", "5003ECC0": "9c425fc5566592c0", "50010CB0": "0d7fb99070eceda3",
                  "50010B20": "4c1ee7ec42bb0319", "50010900": "796e23e6c8b98643"}

class WorldPoseNativeLegacyTest(unittest.TestCase):
    """The kernel in Heroes V 1.6 and Hammers of Fate 2.1: granny2.dll is the same code in all three editions (its
    sections are byte-identical, only the file's overlay differs) and loads at 0x50000000 in each; the oracle here
    is the production code of the legacy builds, the kernel is compiled with HOMM5_LEGACY_UI as their engines do."""

    def legacy(self, edition):
        out = build_probe("exact", edition=edition)
        started = time.time()
        result = run_probe(out, "cases=6400")
        elapsed = time.time() - started
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr[-6000:])
        counts = summary_counts(result.stdout)
        self.assertEqual(counts["verdict"], "PASS")
        self.assertEqual(counts["failing"], 0)
        self.assertEqual(counts["check_mismatches"], 0)
        self.assertGreater(counts["native_rotation"], 50000)
        self.assertGreater(counts["native_yields"], 20000)
        print(edition + ": " + result.stdout.strip() + " [%.1f s]" % elapsed)

    def test_production_oracle_vanilla(self):
        self.legacy("vanilla")

    def test_production_oracle_hof(self):
        self.legacy("hof")


if __name__ == "__main__":
    unittest.main()
