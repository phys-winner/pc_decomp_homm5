"""android/host/particle_native.c (Tribes of the East) against the production body of the particle geometry
builder 0x00BF4E80.

The oracle is the exact code tools/build_android.py compiles (override_source: the call protocol, x87 locals and
the FPU cache, separate guest memory, the native routes with the curve group off): the builder and the production
bodies of its samplers 0x00BF5FC0, 0x00BF5DB0, 0x00BF5E30, 0x00B67E50, 0x00B67DB0, 0x00BF60E0, 0x00BF61D0,
0x00BF5F30 and the transform 0x00465940. The kernel is particle_native.c with particle_leaves.inc
(tools/particle_native_gen.py, checked to be current). Every other call target of either side is a deterministic
stub that implements its job (allocator and free, the frame rectangles 0x00BF49F0, the vector helpers 0x00469130
and 0x00464B80, atexit, the emitter's, renderer's and sorter's slots) and records an event: its target, the
registers the original publishes (EAX ECX EDX ESP, EDI for 0x00BF49F0), its arguments, the data its pointers
show (the 12 corner floats and the frame rectangle of an emit, the vectors a depth or sort call gets), the lazy
flags, MMX, the x87 top and compare word, the back-edge counter and a digest of the non-stack memory. The
hand-over hook (RECOMP_YIELD_EVERY 37) records ESP and perturbs data both sides read (a key, an instance flag,
the sine table) so that each side must re-read where the original does.

Both sides run on the same restored state; the final GPRs, lazy flags, counter, x87 top/compare/control word and
masks, MMX, SSE, every guest byte except the stack below the final ESP, and the event sequences must be equal.
Live x87 values and integer shadows are compared bit for bit at final and event boundaries, along with logical
depth. Only physical window position, inactive cells, tags, C1 and sticky exceptions are excluded. Scenarios:
0..3 instances, 0..64 particles, curves with 0/1/2/many keys (unaligned, duplicate times), times before, inside
and after the keys, NaN/infinite/negative/huge times and values (one NaN pattern per case, so that two computed
NaNs never meet: their payload choice is the compiler's), all four rounding modes and the precision control,
particles filtered by each condition, all/none visible, the wrap cell on/off with and without the camera's
adjustment, the sorter present/absent dropping and permuting records, this+0x35 set/unset, frame indices in and
out of range, empty depth vectors, the static vectors constructed or not (first call), vectors that grow, an
allocator that returns null, the emitter's update paths and the early returns, and the fallbacks (no emitter,
a flagged emitter, this+0x34 set: the original must run). Mutants of particle_native.c must fail.

The device check mode (native-particle-live '2') runs here too: per seed the native builder alone, then the
check on the same input; the emits that reach the renderer must be the same calls with the same data (the
check's original run must not draw), the renderer's slot must be put back, and the check must report no
difference for the exact kernel and some for a mutant. `probe.exe bench=SEED [ROUNDS]` times one call of each
side (indicative only: x64, the stubs' work included, libm rounding calls that the device inlines).

The short loops (ShortLoops*Test, `probe.exe short [cases=N] [from=SEED]`): the same oracle and comparison under
control word 0x0C7F with scenarios for them: up to 239 records with long dead runs, curves of up to 32767 keys,
times exactly on a birth or a death, the hidden flags and positions on the keys, the effect, the instances, each
other or the records, image constants with other values, emits and hand-overs that change the camera, the effect,
the instances, the sine table, the flags and the back-edge counter. Three hand-over quanta: 211 (hand-overs inside
the loops), the game's 65536, and 37. A digest of the memory is taken at every event but the emits (there every
16th). Excluded and counted: overlapping vectors with a NaN or an infinity among the positions, where a NaN's
payload would be read back as a flag. `short0` runs the same scenarios with particle-build-original set.

Heroes V 1.6 and Hammers of Fate 2.1 (ParticleNativeVanillaTest, ParticleNativeHofTest): their builders
(0x00A917C0, 0x00B8C8D0) and leaves are ToE's machine code with other addresses (tools/particle_native_gen.py
proves it; its --check also holds the contracts to that proof). The oracle is their own production code
(override_source after configure_edition: their call protocol and x87 plans, which put the whole builder and
0x00465940 in x87 locals where ToE has the global window and the FPU cache), the kernel is particle_native.c
as their engines compile it (adapt_host_source: the contract's addresses, HOMM5_LEGACY_UI) with the same
particle_leaves.inc, and the probe is this one with every address mapped by the proof and the guest regions
on the edition's pages. Same contract, fewer cases, three mutants each; the legacy kernel also compiles for
aarch64 with the NDK and the engines' host flags without a warning.
"""
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

from test_mmx_packed import CLANG, command, environment, pc_header
from test_static_tls import ROOT

sys.path.insert(0, str(ROOT / "tools"))
import particle_native_gen as gen  # noqa: E402
from editions import generated_root, protocol_root  # noqa: E402
from port_patches import _layout_blocks, adapt_host_source, legacy_ui_branch, load_contract  # noqa: E402

HERE = ROOT / "build/tests/particle-native"
SOURCE = ROOT / "android/host/particle_native.c"
LEAVES = ROOT / "android/host/particle_leaves.inc"
UNITS = {
    "game_0622.c": ["00BF4E80", "00BF5DB0", "00BF5E30", "00BF5F30", "00BF5FC0", "00BF60E0", "00BF61D0"],
    "game_0579.c": ["00B67DB0", "00B67E50"],
    "game_0041.c": ["00465940"],
}
# The same functions in the legacy engines (their addresses: the generator's proof, checked in setUpClass).
LEGACY_UNITS = {
    "vanilla": {"game_0527.c": ["00A917C0", "00A926F0", "00A92770", "00A92870", "00A92900", "00A92A20", "00A92B10"],
                "game_0382.c": ["0089CC50", "0089CCF0"], "game_0069.c": ["004ACAD0"]},
    "hof": {"game_0614.c": ["00B8C8D0"], "game_0055.c": ["004A5290"],
            "game_0615.c": ["00B8D800", "00B8D900", "00B8D990", "00B8DAB0", "00B8DBA0"],
            "game_0488.c": ["009F0670", "009F0710"], "game_0041.c": ["004767B0"]},
}


def here(edition="toe"):
    return HERE if edition == "toe" else ROOT / f"build/tests/particle-native-{edition}"


def units_of(edition="toe"):
    return UNITS if edition == "toe" else LEGACY_UNITS[edition]


_proofs = {}


def address_map(edition):
    """ToE -> edition, tools/particle_native_gen.py's machine-code proof ({} for ToE)."""
    if edition == "toe":
        return {}
    if edition not in _proofs:
        _proofs[edition] = gen.prove(edition)["map"]
    return _proofs[edition]


EXTRACT = r'''
import json, sys
from pathlib import Path
sys.path.insert(0, str(Path.cwd() / "tools"))
import build_android as builder
from editions import generated_root
spec = json.load(sys.stdin)
builder.configure_edition(spec["edition"])
builder.PGO_USE = True
builder.OUT = Path(spec["output"])
defines = [flag for flag in builder.COMMON + builder.module_compile_flags("game-x86")
           if flag.startswith("-DRECOMP_X87_")]
bodies, helpers = {}, None
for unit, addresses in spec["units"].items():
    prepared, _ = builder.override_source(generated_root(spec["edition"]) / "game-x86" / unit, local_xmm=True)
    text = prepared.read_bytes().replace(b"\r\n", b"\n").decode("utf-8")
    for address in addresses:
        start = text.index("void sub_" + address + "(void) {")
        end = text.index("\n}\n", start) + 3
        bodies[address] = text[start:end]
    if helpers is None and "/* H5_FPU_CACHE_HELPERS" in text:
        at = text.index("/* H5_FPU_CACHE_HELPERS")
        last = text.index("static inline void h5_fpu_cache_xch(h5_fpu_cache *f, int i) {", at)
        helpers = text[at:text.index("\n}\n", last) + 3]
print(json.dumps({"bodies": bodies, "helpers": helpers, "defines": defines}))
'''


def generated_digest(edition="toe"):
    digest = hashlib.sha256()
    for unit in units_of(edition):
        digest.update((generated_root(edition) / "game-x86" / unit).read_bytes())
    for path in ("tools/build_android.py", "tools/protocol_transform.py", "tools/x87_locals.py", "tools/native_routes.py",
                 "tools/port_patches.py", "tools/fpu_cache.py", "tools/index_region.py", "android/runtime/recomp_types.h"):
        if (ROOT / path).is_file():
            digest.update((ROOT / path).read_bytes())
    for path in (protocol_root(edition) / "summary.json", protocol_root(edition) / "x87.json"):
        if path.is_file():
            digest.update(path.read_bytes())
    # what override_source takes from the edition's contract
    contract = load_contract(edition)
    digest.update(json.dumps([contract["generated_patches"], contract.get("optimizations"), contract["addresses"]],
                             sort_keys=True).encode())
    return digest.hexdigest()


def production(edition="toe"):
    folder = here(edition)
    cache = folder / "production.json"
    key = hashlib.sha256((json.dumps([edition, units_of(edition)], sort_keys=True) + EXTRACT).encode()).hexdigest()
    current = generated_digest(edition)
    if cache.is_file():
        stored = json.loads(cache.read_text(encoding="utf-8"))
        if stored.get("key") == key and stored.get("generated") == current:
            return stored["production"]
    folder.mkdir(parents=True, exist_ok=True)
    spec = {"units": units_of(edition), "output": str(folder / "prepared"), "edition": edition}
    done = subprocess.run([sys.executable, "-X", "utf8", "-B", "-c", EXTRACT], cwd=ROOT, input=json.dumps(spec),
                          capture_output=True, text=True, encoding="utf-8", timeout=1800)
    if done.returncode:
        raise AssertionError(done.stdout + done.stderr)
    result = json.loads(done.stdout)
    cache.write_text(json.dumps({"key": key, "generated": current, "production": result}), encoding="utf-8")
    return result


ADDRESS = re.compile(r"(0x|sub_)([0-9A-Fa-f]{8})(?![0-9A-Fa-f])")
# 8-digit literals of the probe inside ToE's image range that are no addresses the code reads: a float's quiet
# bit, ck_same_float's mantissa mask, the effect's vtable (only stored), the test's own arena.
PROBE_NOT_MAPPED = {"00400000", "007FFFFF", "00E7B09C", "01100000"}
# The guest data both sides touch (ToE address, bytes): the probe's image regions are their 4 KiB pages.
PROBE_DATA = (("00E03E70", 0x90), ("00E0A7E4", 4), ("00E0AB70", 4), ("00E0BE10", 4), ("00E7FF48", 4),
              ("00E87914", 8), ("00F482AC", 4), ("00F78BD4", 32), ("010C3A58", 0xA04), ("010C4C5C", 0x44))
TOE_REGIONS = ("{0x00E03000u, 0x00E04000u}, {0x00E0A000u, 0x00E0C000u}, {0x00E7F000u, 0x00E80000u}, "
               "{0x00E87000u, 0x00E88000u}, {0x00F48000u, 0x00F49000u}, {0x00F78000u, 0x00F79000u}, "
               "{0x010C3000u, 0x010C5000u},")


def image_regions(edition):
    mapping = address_map(edition)
    pages = set()
    for address, size in PROBE_DATA:
        start = int(mapping.get(address, address), 16)
        pages.update(range(start >> 12, ((start + size - 1) >> 12) + 1))
    runs = []
    for page in sorted(pages):
        if runs and runs[-1][1] == page:
            runs[-1][1] = page + 1
        else:
            runs.append([page, page + 1])
    return ", ".join("{0x%08Xu, 0x%08Xu}" % (a << 12, b << 12) for a, b in runs) + ","


def probe_text(edition, cases):
    """The probe for an edition: every address the proof maps, then the edition's image regions."""
    mapping = address_map(edition)
    text = PROBE.replace('#include "names.h"', "#define CASES %du" % cases)
    if mapping:
        text = ADDRESS.sub(lambda m: m[1] + mapping.get(m[2].upper(), m[2]), text)
        left = {m[2].upper() for m in ADDRESS.finditer(text) if 0x00400000 <= int(m[2], 16) < 0x01200000} - set(mapping.values())
        assert left <= PROBE_NOT_MAPPED, sorted(left - PROBE_NOT_MAPPED)
    return text.replace("/*IMAGE_REGIONS*/", image_regions(edition), 1)


def kernel_text(edition, source=None):
    """particle_native.c (or a mutant of it) as the edition's engine compiles it: tools/port_patches.py's
    adapt_host_source on text (test_kernel_is_the_engines_adaptation checks it is the same)."""
    text = (source if source is not None else SOURCE.read_text(encoding="utf-8")).replace("\r\n", "\n")
    if edition == "toe":
        return text
    data = load_contract(edition)
    required = set(data["reference_addresses"].get(gen.KERNEL_RELATIVE, ()))
    raw, replacements = _layout_blocks(legacy_ui_branch(text.encode("utf-8"), True), data, gen.KERNEL_RELATIVE, edition)

    def mapped(match):
        address = match[2].decode().upper()
        return match[1] + data["addresses"][address].encode() if address in required and address in data["addresses"] else match[0]

    raw = re.sub(rb"(0x|sub_)([0-9A-Fa-f]{8})(?![0-9A-Fa-f])", mapped, raw)
    for marker, after in replacements:
        raw = raw.replace(marker, after)
    return raw.decode("utf-8")


HARNESS_H = r'''#ifndef PARTICLE_HARNESS_H
#define PARTICLE_HARNESS_H
#include <stdint.h>
extern uint8_t memory[];
#define VOID_GUEST_BASE ((uintptr_t)memory)
#ifndef RECOMP_YIELD_EVERY
#define RECOMP_YIELD_EVERY 37u
#endif
#include "recomp_types.h"
#endif
'''

HOST_H = r'''#include "harness.h"
typedef void (*void_fn)(void);
typedef struct void_thread void_thread;
void void_dispatch_add(uint32_t va, void_fn fn);
void_fn void_dispatch_find(uint32_t va);
void_thread *void_thread_self(void);
const char *void_data_dir(void);
void void_log(const char *format, ...);
uint64_t void_perf_now_ns(void);
'''

ORACLE_PREFIX = r'''#define RECOMP_GENERATED_CODE
#define RECOMP_LOCAL_REGS
#define RECOMP_PLAIN_MEMORY
#include "harness.h"
void void_curve_native_word_dispatch(void);
void void_curve_native_scalar_dispatch(void);
'''

PROBE = r'''
#include <assert.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "harness.h"

enum { MEMORY_BYTES = 0x1200000, MAX_EVENTS = 6000 };
_Alignas(64) uint8_t memory[MEMORY_BYTES];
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
void void_lift_trap(uint32_t address, const char *instruction) { fprintf(stderr, "LIFT TRAP %08X %s\n", address, instruction ? instruction : ""); exit(3); }
int void_lift32_span(uintptr_t memory, unsigned bytes, unsigned write, uint32_t pc) { (void)memory; (void)bytes; (void)write; (void)pc; return 1; }
uint64_t g_fp_round_mask, g_fp_store_mask;
void (*recomp_yield_hook)(void);

/* ------------------------------------------------------------ the layout */
enum {
    LOW = 0x0, LOW_END = 0x10000,                 /* the reorganizing original's sink (its vectors are empty) */
    THIS = 0x1100000, EMITTER = 0x1100200, BUFFER = 0x1100300, CAMERA = 0x1100400, RENDERER = 0x1100500,
    SORTER = 0x1100600, VT_EMITTER = 0x1100F00, VT_RENDERER = 0x1100F40, VT_SORTER = 0x1100F80,
    INSTANCES = 0x1101000, FRAME_SOURCES = 0x1101800, RECORDS = 0x1102000, KEYS = 0x1104000, KEYS_END = 0x1118000,
    LONG_KEYS = 0x200000, LONG_KEYS_END = 0x290000,    /* constant: what a header claiming 32767 keys reads */
    ARENA = 0x1120000, ARENA_END = 0x1180000, STACK_LOW = 0x1180000, ENTRY = 0x11F0000, STACK_TOP = 0x1200000,
    VA_NEEDS = 0x7FF00010, VA_UPDATE = 0x7FF00020, VA_CAMERA = 0x7FF00030, VA_EMIT = 0x7FF00040,
    VA_DEPTH = 0x7FF00050, VA_SORT = 0x7FF00060,
};
#define P_INIT_BITS 0x010C4C98u
#define P_REORG     0x010C4C8Cu
#define P_HIDDEN    0x010C4C80u
#define P_DEPTHS    0x010C4C74u
#define P_POSITIONS 0x010C4C68u
#define P_KEEP      0x010C4C5Cu
#define P_STAMP     0x00F482ACu

static const struct { uint32_t start, end; } regions[] = {   /* the edition's image pages: image_regions() */
    {LOW, LOW_END}, /*IMAGE_REGIONS*/ {0x01100000u, STACK_TOP},
};
enum { REGIONS = sizeof regions / sizeof regions[0] };
static size_t region_bytes(void) { size_t n = 0; for (unsigned r = 0; r < REGIONS; r++) n += regions[r].end - regions[r].start; return n; }
static void save_regions(uint8_t *to) { for (unsigned r = 0; r < REGIONS; r++) { memcpy(to, memory + regions[r].start, regions[r].end - regions[r].start); to += regions[r].end - regions[r].start; } }
static void load_regions(const uint8_t *from) { for (unsigned r = 0; r < REGIONS; r++) { memcpy(memory + regions[r].start, from, regions[r].end - regions[r].start); from += regions[r].end - regions[r].start; } }

static float f32b(uint32_t bits) { float f; memcpy(&f, &bits, 4); return f; }
static uint32_t b32f(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }
/* a float NaN: two computed NaNs that meet in one operation leave the compiler's choice of payload and sign
 * (LLVM's NaN rules; tools/fpu_cache.py's contract): equal for every comparison here */
static int is_nan32(uint32_t v) { return (v & 0x7F800000u) == 0x7F800000u && (v & 0x007FFFFFu) != 0; }
static uint64_t hash_bytes(uint64_t h, uint32_t start, uint32_t end)
{
    for (uint32_t a = start; a + 4 <= end; a += 4) {
        uint32_t w; memcpy(&w, memory + a, 4);
        if (is_nan32(w)) w = 0x7FC00000u;
        h = (h ^ w) * 0x100000001B3ull;
    }
    return h;
}

/* -------------------------------------------------------------- events */
typedef struct event {
    uint32_t kind, eax, ecx, edx, esp, edi, backedges, fp_top, flags[4];
    int32_t fp_cmp;
    double live[8]; int64_t live_i64[8];
    uint64_t mm[8], digest;
    uint32_t args[6], data[24];
} event;
static event log_events[MAX_EVENTS];
static unsigned events, yields, side, stub_calls;
static uint32_t arena_top;
static unsigned aliased, aliased_keys, special_positions, undefined_cases, on_records, tiny_sizes;
static int short_mode;            /* the short loops' scenarios (setup) */
static int alloc_policy, needs_policy, update_policy, depth_policy, sort_policy, yield_policy, emit_policy, check_run;
static unsigned n_instances;
int logs, build_logs, original_calls;
static uint64_t fake_now;

static uint64_t digest_now(void)
{
    uint64_t h = 0xCBF29CE484222325ull;
    h = hash_bytes(h, THIS, THIS + 0x1100);
    h = hash_bytes(h, ARENA, arena_top);
    h = hash_bytes(h, P_KEEP - 0x1Cu, P_INIT_BITS + 8u);
    h = hash_bytes(h, LOW, 0x2000u);
    return h;
}
static int benchmarking;
static event *record(uint32_t kind, unsigned nargs)
{
    if (benchmarking) {                       /* the stubs' work only */
        static event scratch;
        scratch.kind = kind;
        for (unsigned i = 0; i < nargs && i < 6; i++) scratch.args[i] = MEM32(g_esp + 4u + 4u * i);
        ++stub_calls;
        return &scratch;
    }
    if (events >= MAX_EVENTS) { fprintf(stderr, "DIFFERENTIAL FAIL runaway events\n"); exit(2); }
    event *e = &log_events[events++];
    memset(e, 0, sizeof *e);
    e->kind = kind; e->eax = g_eax; e->ecx = g_ecx; e->edx = g_edx; e->esp = g_esp;
    e->backedges = g_backedges; e->fp_top = (uint32_t)g_fp_top; e->fp_cmp = void_fpu_cmp;
    for (int i = 0; i < g_fp_top && i < 8; i++) { e->live[i] = g_st[i]; e->live_i64[i] = g_st_i64[i]; }
    e->flags[0] = g_flag_k; e->flags[1] = g_flag_a; e->flags[2] = g_flag_b; e->flags[3] = g_flag_cf;
    memcpy(e->mm, g_mm, sizeof e->mm);
    for (unsigned i = 0; i < nargs && i < 6; i++) e->args[i] = MEM32(g_esp + 4u + 4u * i);
    if (!short_mode || kind != 11 || !(events & 15u)) e->digest = digest_now();
    ++stub_calls;
    return e;
}
static void junk(uint32_t tag)
{
    g_ecx = 0x13572468u ^ tag ^ stub_calls; g_edx = 0x2468ACE0u + tag;
    g_flag_k = FK_ADD; g_flag_a = tag; g_flag_b = stub_calls; g_flag_cf = tag & 1u;
}
static uint32_t arena_alloc(uint32_t bytes)
{
    uint32_t p = (arena_top + 15u) & ~15u;
    if (bytes > 0x40000u || (uint64_t)p + bytes + 16u > ARENA_END) { fprintf(stderr, "DIFFERENTIAL FAIL arena %u\n", bytes); exit(2); }
    arena_top = p + bytes + 16u;
    for (uint32_t i = 0; i < bytes; i += 4) MEM32(p + i) = 0xA5A50000u ^ i ^ (stub_calls << 20);
    return p;
}
static uint32_t vector_grow(uint32_t v, uint32_t element, uint32_t count)   /* capacity for count elements */
{
    uint32_t b = MEM32(v), e = MEM32(v + 4), c = MEM32(v + 8);
    if ((c - b) / element >= count) return b;
    uint32_t nb = arena_alloc(element * count + element * 2u);
    if (e > b) memmove(memory + nb, memory + b, e - b);
    MEM32(v) = nb; MEM32(v + 4) = nb + (e - b); MEM32(v + 8) = nb + element * count + element * 2u;
    return nb;
}

/* The guest call targets. */
void sub_008791F0(void)            /* operator new (bytes) */
{
    event *e = record(1, 1);
    uint32_t bytes = e->args[0];
    g_eax = (alloc_policy && bytes == 0) ? 0 : arena_alloc(bytes);
    junk(1); g_backedges += 3; g_esp += 4;
}
void sub_00879240(void)            /* operator delete (pointer) */
{
    record(2, 1);
    g_eax = 0x77AA55CCu; junk(2); g_esp += 4;
}
void sub_00BF49F0(void)            /* frame rectangles: EDI = vector, (source vector), RET 4 */
{
    event *e = record(3, 1);
    uint32_t v = g_edi, src = e->args[0];
    e->edi = v;
    e->data[0] = MEM32(v); e->data[1] = MEM32(v + 4); e->data[2] = MEM32(v + 8);
    e->data[3] = MEM32(src); e->data[4] = MEM32(src + 4);
    uint32_t b = MEM32(v), end = MEM32(v + 4), k = 0;
    if (end - b > 0x1000u) { fprintf(stderr, "DIFFERENTIAL FAIL rectangles %08x %08x\n", b, end); exit(2); }
    for (uint32_t p = b; p + 16 <= end; p += 16, k++) {
        MEMF(p) = 0.0625f * (float)k; MEMF(p + 4) = 0.5f - 0.03125f * (float)k;
        MEMF(p + 8) = 0.0625f * (float)(k + 1); MEMF(p + 12) = 0.75f + (float)k;
    }
    g_eax = end; junk(3); g_backedges += k; g_esp += 8;
}
void sub_00469130(void)            /* vector<12 bytes>::_Insert_n (where, count), RET 8 */
{
    event *e = record(4, 2);
    uint32_t v = g_ecx, where = e->args[0], n = e->args[1];
    e->data[0] = MEM32(v); e->data[1] = MEM32(v + 4); e->data[2] = MEM32(v + 8);
    uint32_t b = MEM32(v), end = MEM32(v + 4);
    if (where != end || n > 0x4000u) { fprintf(stderr, "DIFFERENTIAL FAIL insert %08x %08x %u\n", where, end, n); exit(2); }
    if (n) {
        uint32_t size = (end - b) / 12u;
        b = vector_grow(v, 12u, size + n);
        end = MEM32(v + 4);
        for (uint32_t i = 0; i < 3u * n; i++) MEM32(end + 4u * i) = 0xFE000000u ^ (stub_calls << 12) ^ i;
        MEM32(v + 4) = end + 12u * n;
    }
    g_eax = MEM32(v + 4); junk(4); g_esp += 12;
}
void sub_00464B80(void)            /* vector<byte>::resize (count), RET 4 */
{
    event *e = record(5, 1);
    uint32_t v = g_ecx, n = e->args[0];
    e->data[0] = MEM32(v); e->data[1] = MEM32(v + 4); e->data[2] = MEM32(v + 8);
    if (n > 0x4000u) { fprintf(stderr, "DIFFERENTIAL FAIL resize %u\n", n); exit(2); }
    uint32_t b = MEM32(v), end = MEM32(v + 4), size = end - b;
    if (n < size) MEM32(v + 4) = b + n;
    else {
        b = vector_grow(v, 1u, n);
        end = MEM32(v + 4);
        for (uint32_t i = 0; i < n - size; i++) MEM8(end + i) = (uint8_t)(0xE0u + i);
        MEM32(v + 4) = b + n;
    }
    junk(5); g_esp += 8;
}
void sub_007E78B0(void) { record(7, 1); junk(7); g_esp += 8; }   /* unreachable in 0x00BF4E80 */
void sub_00D11A46(void)            /* atexit (function) */
{
    event *e = record(6, 1);
    g_eax = 0; junk(6); g_ecx = e->args[0]; g_esp += 4;
}
/* the reorganization's helpers: only the original runs them (this+0x34) */
void sub_00BF6720(void) { record(20, 1); junk(20); g_esp += 8; }
void sub_00AA0D40(void) { record(21, 1); junk(21); g_esp += 8; }
void sub_0045C370(void) { record(22, 2); junk(22); g_esp += 12; }
void sub_005EEAF0(void)            /* the static byte vector 0x010C4C8C to (count) */
{
    event *e = record(23, 1);
    uint32_t v = g_ecx, n = e->args[0] & 0x3FFu;
    uint32_t b = arena_alloc(n + 4u);
    MEM32(v) = b; MEM32(v + 4) = b + n; MEM32(v + 8) = b + n;
    junk(23); g_esp += 8;
}
void sub_00BF6330(void) { record(24, 2); junk(24); g_esp += 12; }
void sub_0086E2B0(void) { record(25, 2); junk(25); g_esp += 12; }
void sub_008C6CC0(void) { record(26, 2); junk(26); g_esp += 12; }

/* the emitter's, renderer's and sorter's slots */
static void emitter_needs(void)
{
    record(8, 0);
    g_eax = 0x12345600u | (uint32_t)(needs_policy & 1); junk(8); g_esp += 4;
}
static void emitter_update(void)
{
    record(9, 0);
    if (update_policy == 1) { MEM32(EMITTER + 0x14) = BUFFER; MEM32(BUFFER + 4) &= 0x7FFFFFFFu; }
    if (update_policy == 2) MEM32(EMITTER + 0x14) = 0;
    if (update_policy == 3) MEMF(BUFFER + 0x18) = MEMF(BUFFER + 0x18) * 0.5f;
    if (check_run) MEM32(BUFFER + 4) &= 0x7FFFFFFFu;
    g_eax = 0x0BADC0DEu; junk(9); g_backedges += 5; g_esp += 4;
}
static void renderer_camera(void)
{
    record(10, 0);
    g_eax = CAMERA; junk(10); g_esp += 4;
}
static void renderer_emit(void)    /* (corners, colour, rectangle, depth), RET 0x10 */
{
    event *e = record(11, 4);
    for (unsigned i = 0; i < 12; i++) e->data[i] = MEM32(e->args[0] + 4u * i);
    for (unsigned i = 0; i < 4; i++) e->data[12 + i] = MEM32(e->args[2] + 4u * i);
    if (emit_policy & 2) MEM32(CAMERA + 4u * (stub_calls % 15u)) ^= 0x00200000u;
    if (emit_policy & 4) { static const uint32_t at[] = {0x24, 0x28, 0x30, 0xC0, 0xC4}; MEM32(THIS + at[stub_calls % 5u]) ^= 0x00100000u; }
    if ((emit_policy & 8) && n_instances) MEMF(INSTANCES + 12u * (stub_calls % n_instances)) += 0.75f;
    if (emit_policy & 16) {
        MEM32(0x010C3A58u + 4u * ((stub_calls * 37u) & 0x1FFu)) ^= 0x00400000u;
        MEM32(0x00F78BD4u + 4u * (stub_calls & 7u)) ^= 0x00080000u;
        MEM32(P_POSITIONS) ^= 0;
        if (MEM32(P_HIDDEN + 4) > MEM32(P_HIDDEN)) MEM8(MEM32(P_HIDDEN) + stub_calls % (MEM32(P_HIDDEN + 4) - MEM32(P_HIDDEN))) ^= 1u;
    }
    if (emit_policy & 32) g_backedges = stub_calls % 3u ? g_backedges : RECOMP_YIELD_EVERY - 1u - stub_calls % 70u;
    g_eax = 0xE0E0E0E0u; junk(11); if (emit_policy & 1) g_backedges += 1; g_esp += 20;
}
static void renderer_depth(void)   /* (positions vector, depths vector), RET 8 */
{
    event *e = record(12, 2);
    uint32_t pv = e->args[0], dv = e->args[1];
    uint32_t pb = MEM32(pv), pe = MEM32(pv + 4);
    for (unsigned i = 0; i < 3; i++) { e->data[i] = MEM32(pv + 4u * i); e->data[3 + i] = MEM32(dv + 4u * i); }
    if (pe > pb) for (unsigned i = 0; i < 3; i++) e->data[6 + i] = MEM32(pb + 4u * i);
    uint32_t n = pe >= pb ? (pe - pb) / 12u : 0;
    if (n > 0x1000u) { fprintf(stderr, "DIFFERENTIAL FAIL depth %u\n", n); exit(2); }
    if (aliased_keys) for (uint32_t a = MEM32(P_POSITIONS); a + 4u <= MEM32(P_POSITIONS + 4); a += 4)
        special_positions |= (MEM32(a) & 0x7F800000u) == 0x7F800000u;
    uint32_t db = MEM32(dv);
    if (depth_policy == 0) MEM32(dv + 4) = db;
    else {
        db = vector_grow(dv, 4u, n);
        for (uint32_t k = 0; k < n; k++) {
            float x = MEMF(pb + 12u * k), y = MEMF(pb + 12u * k + 4), z = MEMF(pb + 12u * k + 8);
            MEMF(db + 4u * k) = depth_policy == 2 ? 0.25f * (float)k : 0.5f * x - 0.25f * y + z;
        }
        MEM32(dv + 4) = db + 4u * n;
    }
    junk(12); g_esp += 12;
}
static void sorter_sort(void)      /* (positions, hidden, keep), RET 0xC */
{
    event *e = record(13, 3);
    for (unsigned i = 0; i < 3; i++) { e->data[2 * i] = MEM32(e->args[i]); e->data[2 * i + 1] = MEM32(e->args[i] + 4); }
    uint32_t pv = e->args[0], kv = e->args[2];
    uint32_t pb = MEM32(pv), pe = MEM32(pv + 4), n = pe >= pb ? (pe - pb) / 12u : 0;
    if (n > 0x1000u) { fprintf(stderr, "DIFFERENTIAL FAIL sort %u\n", n); exit(2); }
    if (aliased_keys) for (uint32_t a = pb; a + 4u <= pe; a += 4)
        special_positions |= (MEM32(a) & 0x7F800000u) == 0x7F800000u;
    uint32_t kb = vector_grow(kv, 1u, n + 1u);
    for (uint32_t k = 0; k < n; k++)
        MEM8(kb + k) = (uint8_t)(sort_policy == 0 ? 0 : sort_policy == 1 ? (k & 1) : sort_policy == 2 ? 1 : ((k * 7u + n) % 3u == 0));
    MEM32(kv + 4) = kb + n;
    if (sort_policy == 3) for (uint32_t k = 0; k < n / 2; k++)    /* back to front */
        for (unsigned w = 0; w < 3; w++) {
            uint32_t a = pb + 12u * k + 4u * w, c = pb + 12u * (n - 1 - k) + 4u * w, t = MEM32(a);
            MEM32(a) = MEM32(c); MEM32(c) = t;
        }
    junk(13); g_esp += 16;
}
static struct { uint32_t va; void (*fn)(void); } replaced[8];
static unsigned replacements;
static recomp_func_t default_target(uint32_t va)
{
    switch (va) {
    case VA_NEEDS: return emitter_needs;
    case VA_UPDATE: return emitter_update;
    case VA_CAMERA: return renderer_camera;
    case VA_EMIT: return renderer_emit;
    case VA_DEPTH: return renderer_depth;
    case VA_SORT: return sorter_sort;
    }
    return NULL;
}
recomp_func_t void_resolve(uint32_t va)
{
    for (unsigned i = 0; i < replacements; i++) if (replaced[i].va == va) return replaced[i].fn;
    recomp_func_t fn = default_target(va);
    if (!fn) { fprintf(stderr, "DIFFERENTIAL FAIL unresolved %08x\n", va); exit(2); }
    return fn;
}

/* the hand-over: ESP, and data both sides read */
static void test_yield(void)
{
    event *e = record(14, 0);
    e->eax = e->ecx = e->edx = 0;          /* a hand-over saves and restores them: not compared */
    e->data[0] = yields;
    ++yields;
    if (yield_policy & 1) MEMF(KEYS + 2u + 14u * (yields % 8u)) = MEMF(KEYS + 2u + 14u * (yields % 8u)) + 0.5f;
    if ((yield_policy & 2) && n_instances) MEM8(INSTANCES + 12u * (yields % n_instances) + 4u) ^= 1u;
    if (yield_policy & 4) MEM32(0x010C3A58u + 4u * (yields & 0x1FFu)) ^= 0x00400000u;
    if ((yield_policy & 8) && n_instances) {
        MEMF(INSTANCES + 12u * (yields % n_instances)) += 1.5f;
        MEM32(THIS + 0x64u + 4u * (yields % 12u)) ^= 0x00200000u;
        MEM16(RECORDS + 0x22u * (yields % 64u) + 2u) ^= 0x0101u;
        MEMF(THIS + 0x5C) = (yields & 1u) ? 3.5f : -1.0f;
    }
}

/* the production bodies: the builder renamed, the curve routes off */
#include "names.h"
void oracle_00BF4E80(void);
void sub_00BF5F30(void), sub_00BF60E0(void);
void void_curve_native_word_dispatch(void) { sub_00BF5F30(); }
void void_curve_native_scalar_dispatch(void) { sub_00BF60E0(); }
void sub_00BF4E80(void) { ++original_calls; oracle_00BF4E80(); }

/* the kernel's host */
static void (*hook)(void);
static int log_to_stdout;
static unsigned mismatch_logs, dispatch_writes;
void void_dispatch_add(uint32_t va, void (*fn)(void))
{
    if (va == 0x00BF4E80u) { hook = fn; return; }
    ++dispatch_writes;
    for (unsigned i = 0; i < replacements; i++) if (replaced[i].va == va) { replaced[i].fn = fn; return; }
    assert(replacements < 8);
    replaced[replacements].va = va; replaced[replacements++].fn = fn;
}
void (*void_dispatch_find(uint32_t va))(void)
{
    for (unsigned i = 0; i < replacements; i++) if (replaced[i].va == va) return replaced[i].fn;
    return default_target(va);
}
typedef struct void_thread void_thread;
static int the_thread;
void_thread *void_thread_self(void) { return (void_thread *)&the_thread; }
const char *void_data_dir(void) { return "."; }
void void_log(const char *format, ...)
{
    if (strstr(format, "[particle-build]")) ++build_logs; else ++logs;
    if (strstr(format, "check mismatch")) ++mismatch_logs;
    if (log_to_stdout) { va_list a; va_start(a, format); vprintf(format, a); va_end(a); printf("\n"); }
}
uint64_t void_perf_now_ns(void) { return fake_now; }
void void_particle_native_init(void);

/* ------------------------------------------------------------- scenarios */
static uint32_t rng;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
static uint32_t pick(uint32_t n) { return rnd() % n; }
static int value_class;            /* 0 finite, 1 one NaN pattern, 2 infinities (and their default NaN) */
static uint32_t nan_bits;
static float finite(float lo, float hi) { return lo + (hi - lo) * (float)(rnd() & 0xFFFFu) / 65535.0f; }
static float value(float scale)
{
    uint32_t r = pick(24);
    if (r == 0 && value_class == 1) return f32b(nan_bits);
    if (r == 0 && value_class == 2) return (rnd() & 1) ? INFINITY : -INFINITY;
    if (r == 1) return 0.0f;
    if (r == 2) return -0.0f;
    if (r == 3) return f32b(1u + pick(0x7FFFFFu));          /* subnormal */
    if (r == 4) return finite(-3e5f, 3e5f);
    return finite(-scale, scale);
}
static float time_value(void)
{
    static const float times[] = {0.0f, 0.25f, 1.0f, 2.5f, 7.0f, 12.75f, 33.0f, 100.0f, 255.5f, 999.0f, 2000.0f, -3.0f, -0.0f, 40000.0f};
    uint32_t r = pick(20);
    if (r == 0 && value_class == 1) return f32b(nan_bits);
    if (r == 1 && value_class == 2) return (rnd() & 1) ? INFINITY : -INFINITY;
    if (r == 2) return 1e9f;
    if (r < 10) return times[pick(sizeof times / sizeof times[0])];
    return finite(-20.0f, 1200.0f);
}
static uint32_t key_cursor;
static uint32_t keys(int count, unsigned stride, unsigned payload)   /* payload: 0 floats, 1 colour, 2 word */
{
    uint32_t at = key_cursor + (pick(3) == 0 ? 1u : 0u);                /* unaligned arrays too */
    unsigned stored = count > 0 && count < 64 ? (unsigned)count : 2u;
    uint32_t need = (stored + 2u) * stride + 4u;
    if (at + need > KEYS_END) at = KEYS + 0x40u;
    key_cursor = at + need;
    int32_t t = (int32_t)pick(120) - 60;
    for (unsigned k = 0; k < stored; k++) {
        MEM16(at + stride * k) = (uint16_t)(int16_t)t;
        uint32_t step = pick(8) == 0 ? (value_class == 1 ? 1u : 0u) : pick(4) == 0 ? pick(2000) : pick(160);
        t += (int32_t)step;
        if (t > 32767) t = 32767;
        for (unsigned w = 2; w < stride; w += 4) {
            if (payload == 0) MEMF(at + stride * k + w) = value(50.0f);
            else if (payload == 1) MEM32(at + stride * k + w) = rnd();
        }
        if (payload == 2) MEM16(at + stride * k + 2) = (uint16_t)(pick(6) == 0 ? (int16_t)(pick(48) - 8) : (int16_t)pick(16));
    }
    return at;
}
static void curve(uint32_t at, unsigned stride, unsigned payload)
{
    static const int counts[] = {1, 1, 2, 2, 3, 4, 6, 9, 0, -1};
    int count = counts[pick(10)];
    if (pick(3) == 0) count = pick(2) ? 1 : 2;
    if (short_mode && pick(4) == 0) count = (int[]){12, 17, 24, 33, 40, 63, 5, 8}[pick(8)];
    uint32_t k;
    if (short_mode && pick(64) == 0) {              /* a header that claims more keys than were written */
        count = (int[]){1000, 32767, 20000, -32768, -7}[pick(5)];
        k = LONG_KEYS + pick(64);
    } else k = keys(count, stride, payload);
    MEM16(at) = (uint16_t)(int16_t)count;
    memcpy(memory + at + 2, &k, 4);
}
static const uint16_t control_words[] = {0x0C7F, 0x0C7F, 0x0C7F, 0x027F, 0x007F, 0x0E7F, 0x047F, 0x087F, 0x037F, 0x0F7F};
static const uint32_t nan_patterns[] = {0x7FC00000u, 0xFFC00000u, 0x7FC12345u, 0x7FA00000u, 0xFFE00001u};
static int expect_original;
static uint32_t visible_hint;

static void setup(uint32_t seed)
{
    rng = seed * 0x9E3779B9u + 0x7F4A7C15u; if (!rng) rng = 1;
    for (unsigned i = 0; i < 4; i++) rnd();
    value_class = seed % 9u == 4 ? 1 : seed % 9u == 7 ? 2 : 0;
    nan_bits = nan_patterns[pick(5)];
    memset(memory + LOW, 0, LOW_END - LOW);
    memset(memory + 0x01100000u, 0xCD, STACK_TOP - 0x01100000u);
    arena_top = ARENA; key_cursor = KEYS; stub_calls = 0; events = 0; yields = 0;
    /* the scene */
    MEM32(P_STAMP) = 0x1000u + pick(4);
    for (unsigned i = 0; i <= 0x280u; i++) MEMF(0x010C3A58u + 4u * i) = (float)sin((double)i * 6.283185307179586 / 512.0);
    /* the effect */
    expect_original = 0; aliased_keys = 0; special_positions = 0;
    const uint32_t counts[] = {0, 1, 2, 3, 5, 7, 16, 33, 64, 64};
    uint32_t count = counts[pick(10)];
    if (short_mode) count = (uint32_t[]){1, 2, 7, 16, 40, 64, 120, 200, 239, 239}[pick(10)];
    const int sparse = short_mode ? (int)pick(3) : 0;       /* 2: nearly all records dead, in long runs */
    n_instances = pick(5) == 0 ? 0 : 1u + pick(3);
    unsigned n_frames = (unsigned[]){0, 1, 4, 16, 16, 16, 16, 24}[pick(8)];
    MEM32(THIS) = 0x00E7B09Cu;
    MEM32(THIS + 0x14) = FRAME_SOURCES; MEM32(THIS + 0x18) = FRAME_SOURCES + 4u * n_frames;
    for (unsigned i = 0; i < n_frames; i++) MEM32(FRAME_SOURCES + 4u * i) = 0x02000000u + 0x40u * i;
    MEM32(THIS + 0x20) = pick(3) == 0 ? SORTER : 0;
    MEMF(THIS + 0x24) = value(4.0f); MEMF(THIS + 0x28) = value(4.0f);
    MEMF(THIS + 0x2C) = pick(4) == 0 ? value(4.0f) : (float[]){1.0f, 0.5f, 2.0f, 1000.0f}[pick(4)];
    MEMF(THIS + 0x30) = value(3.0f);
    MEM8(THIS + 0x34) = 0;
    MEM8(THIS + 0x35) = pick(4) == 0;
    for (uint32_t a = THIS + 0x38; a < THIS + 0x5C; a += 4) MEM32(a) = 0;
    MEMF(THIS + 0x5C) = (float[]){-1.0f, 0.0f, 5.0f, 100.0f, 3000.0f}[pick(5)];
    if (value_class == 1 && pick(4) == 0) MEMF(THIS + 0x5C) = f32b(nan_bits);
    for (unsigned i = 0; i < 12; i++) MEMF(THIS + 0x64 + 4u * i) = (i % 5u == 0) ? 1.0f : value(2.0f);
    MEM32(THIS + 0xA4) = INSTANCES; MEM32(THIS + 0xA8) = INSTANCES + 12u * n_instances;
    MEM32(THIS + 0xB0) = EMITTER;
    unsigned wrap = pick(3);
    if (short_mode && pick(8)) wrap = 0;
    MEMF(THIS + 0xB8) = wrap == 0 ? 0.0f : wrap == 1 ? (float[]){1.0f, 7.5f, 100.0f, -3.0f}[pick(4)] : value(20.0f);
    MEMF(THIS + 0xBC) = wrap == 0 ? 0.0f : (pick(4) ? (float[]){1.0f, 2.5f, 64.0f}[pick(3)] : value(20.0f));
    MEMF(THIS + 0xC0) = pick(3) == 0 ? value(2.0f) : 1.0f;
    MEM32(THIS + 0xC4) = pick(400) - 200;
    for (unsigned i = 0; i < n_instances; i++) {
        MEMF(INSTANCES + 12u * i) = time_value();
        if (short_mode && pick(16) == 0) MEMF(INSTANCES + 12u * i) = (float[]){0x1p-133f, 32767.0f, 32767.5f, -32768.0f, 32768.0f, 0x1p-24f}[pick(6)];
        MEM8(INSTANCES + 12u * i + 4) = (uint8_t)(pick(3) == 0);
        MEM8(INSTANCES + 12u * i + 5) = 0; MEM16(INSTANCES + 12u * i + 6) = 0;
        MEM32(INSTANCES + 12u * i + 8) = i;
    }
    /* the emitter and its buffer */
    MEM32(EMITTER) = VT_EMITTER;
    MEM32(EMITTER + 4) = 0;
    MEM32(EMITTER + 0xC) = pick(3) ? MEM32(P_STAMP) - 1u : MEM32(P_STAMP);
    MEM32(EMITTER + 0x10) = 77;
    MEM32(EMITTER + 0x14) = pick(12) == 0 ? 0 : BUFFER;
    MEM32(VT_EMITTER + 0x1C) = VA_NEEDS; MEM32(VT_EMITTER + 0x20) = VA_UPDATE;
    needs_policy = (int)pick(2);
    update_policy = (int)pick(5);
    if (MEM32(EMITTER + 0x14) == 0 && update_policy == 2) update_policy = 1;
    MEM32(BUFFER + 4) = pick(6) == 0 ? 0x80000000u : 0x12u;
    MEMF(BUFFER + 0x18) = pick(4) == 0 ? value(100.0f) : (float[]){1.0f, 10.0f, 1000.0f, 60.0f}[pick(4)];
    MEM32(BUFFER + 0x1C) = count;
    MEM32(BUFFER + 0x20) = RECORDS;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t r = RECORDS + 0x22u * i;
        int32_t birth = (int32_t)pick(80) - 20, death = birth + (int32_t)pick(1500);
        if (pick(9) == 0) death = birth;
        if (pick(9) == 0) birth = (int32_t)pick(30000);
        if (death > 32767) death = 32767;
        if (sparse && pick(sparse == 2 ? 40 : 4)) death = birth;
        if (short_mode && pick(50) == 0) { birth = pick(2) ? -32768 : 32767; death = pick(2) ? 32767 : -32768; }
        MEM16(r) = (uint16_t)(int16_t)birth; MEM16(r + 2) = (uint16_t)(int16_t)death;
        if (i && pick(3) == 0) {                        /* curves shared with the previous record */
            memcpy(memory + r + 4, memory + r - 0x22u + 4, 0x1E);
            continue;
        }
        curve(r + 0x04, 14, 0);                          /* position: 3 floats */
        curve(r + 0x0A, 6, 0);                           /* rotation */
        curve(r + 0x10, 10, 0);                          /* size: 2 floats */
        curve(r + 0x16, 6, 1);                           /* colour */
        curve(r + 0x1C, 4, 2);                           /* frame */
    }
    /* the camera block, the renderer, the sorter */
    for (unsigned i = 0; i < 16; i++) MEMF(CAMERA + 4u * i) = value(3.0f);
    if (pick(3) == 0) MEMF(CAMERA + 0x20) = 0.0f;
    MEM32(RENDERER) = VT_RENDERER;
    MEM32(VT_RENDERER) = VA_CAMERA; MEM32(VT_RENDERER + 4) = VA_EMIT; MEM32(VT_RENDERER + 8) = VA_DEPTH;
    MEM32(SORTER) = VT_SORTER; MEM32(VT_SORTER) = VA_SORT;
    depth_policy = (int)pick(5) % 3;
    sort_policy = (int)pick(4);
    alloc_policy = pick(2) == 0;
    emit_policy = (int)pick(2);
    if (short_mode && pick(3) == 0) emit_policy = (int)pick(64);
    /* the static vectors: constructed (most calls) or not (the first) */
    uint32_t bits = pick(8) == 0 ? (pick(2) ? 0u : (uint32_t)pick(32)) : 0x1Fu;
    MEM32(P_INIT_BITS) = bits | 0x40u;
    for (uint32_t a = P_KEEP; a < P_INIT_BITS; a += 4) MEM32(a) = 0xBAD00000u + a;
    if (bits & 2u) {
        uint32_t size = (uint32_t[]){0, count, count + 5u, count > 3 ? count - 3u : 0}[pick(4)];
        uint32_t b = arena_alloc(size + 8u);
        MEM32(P_HIDDEN) = b; MEM32(P_HIDDEN + 4) = b + size; MEM32(P_HIDDEN + 8) = b + size + (uint32_t)pick(8);
        for (uint32_t i = 0; i < size + 8u; i++) MEM8(b + i) = (uint8_t)rnd();
    }
    if (bits & 4u) {
        uint32_t b = arena_alloc(16);
        MEM32(P_DEPTHS) = b; MEM32(P_DEPTHS + 4) = b + 4u * (uint32_t)pick(4); MEM32(P_DEPTHS + 8) = b + 16u;
    }
    if (bits & 8u) {
        uint32_t size = (uint32_t[]){0, count, count + 2u, count / 2u}[pick(4)], cap = size + (uint32_t)pick(3);
        uint32_t b = arena_alloc(12u * cap + 12u);
        MEM32(P_POSITIONS) = b; MEM32(P_POSITIONS + 4) = b + 12u * size; MEM32(P_POSITIONS + 8) = b + 12u * cap;
        for (uint32_t i = 0; i < 3u * cap; i++) MEMF(b + 4u * i) = value(10.0f);
    }
    if (short_mode && pick(12) == 0 && (bits & 8u) && MEM32(P_HIDDEN + 8) != 0) {
        /* the vectors on what the loops read (keys, the effect, the instances) or on each other; pointers stay whole */
        uint32_t size = count + 1u, where = pick(6);
        if (where == 3 && size > 7u) where = 5;            /* the virtual tables are below the instances */
        uint32_t on = where == 0 ? KEYS + pick(2000) : where == 1 ? KEYS + 4u * pick(500) :
                      where == 2 ? (size <= 0x48u ? THIS + 0x5Cu : THIS + 0x100u - pick(8)) :
                      where == 3 ? INSTANCES - 12u * size + 4u * pick(9) : where == 4 ? MEM32(P_POSITIONS) + 3u : INSTANCES + 0x20u;
        if (where & 1u) { MEM32(P_POSITIONS) = on; MEM32(P_POSITIONS + 4) = on + 12u * size; MEM32(P_POSITIONS + 8) = on + 12u * size; }
        else if (bits & 2u) { MEM32(P_HIDDEN) = on; MEM32(P_HIDDEN + 4) = on + size; MEM32(P_HIDDEN + 8) = on + size; }
        aliased_keys = where == 1 || where == 4;
        ++aliased;
    }
    if (bits & 0x10u) {
        uint32_t b = arena_alloc(8);
        MEM32(P_KEEP) = b; MEM32(P_KEEP + 4) = b; MEM32(P_KEEP + 8) = b + 8u;
    }
    /* the fallbacks and the early returns */
    unsigned special = seed % 61u;
    if (special == 11) { MEM32(THIS + 0xB0) = 0; expect_original = 1; }
    if (special == 23) { MEM32(EMITTER + 4) = 0x80000000u; expect_original = 1; }
    if (special == 37 || special == 51) {
        /* the reorganizing original: per instance a matrix block (this+0x38), a byte array (this+0x44) and
           an instance id (this+0x50), sized as a previous call left them; some ids moved or unknown */
        MEM8(THIS + 0x34) = 1; expect_original = 1;
        if (special == 51) n_instances = 0, MEM32(THIS + 0xA8) = INSTANCES;
        uint32_t v38 = arena_alloc(12u * n_instances + 12u), v44 = arena_alloc(12u * n_instances + 12u);
        uint32_t v50 = arena_alloc(4u * n_instances + 4u);
        for (uint32_t k = 0; k < n_instances; k++) {
            uint32_t m = arena_alloc(64u * count + 64u), b = arena_alloc(count + 4u);
            MEM32(v38 + 12u * k) = m; MEM32(v38 + 12u * k + 4) = m + 64u * count; MEM32(v38 + 12u * k + 8) = m + 64u * count;
            MEM32(v44 + 12u * k) = b; MEM32(v44 + 12u * k + 4) = b + count; MEM32(v44 + 12u * k + 8) = b + count;
            for (uint32_t i = 0; i < count + 4u; i++) MEM8(b + i) = (uint8_t)(pick(3) == 0);
            MEM32(v50 + 4u * k) = pick(4) == 0 ? 99u + k : (k + seed) % n_instances;
        }
        MEM32(THIS + 0x38) = v38; MEM32(THIS + 0x3C) = v38 + 12u * n_instances; MEM32(THIS + 0x40) = v38 + 12u * n_instances;
        MEM32(THIS + 0x44) = v44; MEM32(THIS + 0x48) = v44 + 12u * n_instances; MEM32(THIS + 0x4C) = v44 + 12u * n_instances;
        MEM32(THIS + 0x50) = v50; MEM32(THIS + 0x54) = v50 + 4u * n_instances; MEM32(THIS + 0x58) = v50 + 4u * n_instances;
    }
    /* the machine */
    g_eax = rnd(); g_ecx = THIS; g_edx = rnd(); g_ebx = rnd(); g_esp = ENTRY; g_ebp = rnd(); g_esi = rnd(); g_edi = rnd();
    MEM32(ENTRY) = RECOMP_RETADDR; MEM32(ENTRY + 4) = RENDERER; MEM32(ENTRY + 8) = 0x5EED0000u ^ seed;
    g_flag_k = FK_CMP; g_flag_a = rnd(); g_flag_b = rnd(); g_flag_cf = rnd() & 1u;
    g_backedges = pick(37);
    if (short_mode) g_backedges = pick(3) ? pick(RECOMP_YIELD_EVERY) : RECOMP_YIELD_EVERY - 1u - pick(200);
    g_cur_func = 0x11998877u; g_enter_idx = 0;
    g_fp_sp = 120;
    for (unsigned i = 0; i < RECOMP_X87_SLOTS; i++) { g_st_win[i] = (double)i + 0.125; g_st_i64_win[i] = 0x7000000000000000ll + i; }
    for (unsigned i = 0; i < 8; i++) g_mm[i] = ((uint64_t)rnd() << 32) | rnd();
    for (unsigned i = 0; i < 32; i++) ((uint32_t *)g_xmm)[i] = rnd();
    /* The billboard block pushes seven values: with more than one live caller
     * value the eight-register stack would overflow, which no x87 code survives. */
    g_mxcsr = 0x1F80; g_fp_top = (int)pick(3) - 1; void_fpu_cmp = 0x41;
    /* Each case starts from the same tag image. The oracle runs first and would
     * otherwise leave g_fpu_tw / the TOP bias for the native run, so an fstp st(0)
     * (occupy + pop) changes depth on only one side. */
    g_fpu_sw = 0; g_fpu_tw = 0xffff; g_fpu_top_bias = 0;
    uint16_t cw = control_words[pick(10)];
    if (short_mode && pick(32)) cw = 0x0C7F;
    g_fpu_cw = cw; fp_cw_masks(cw);
    if (value_class != 1 && seed % 29u == 13 && !short_mode) { g_fp_round_mask = ((uint64_t)rnd() << 32) | rnd(); g_fp_store_mask = ((uint64_t)rnd() << 32) | rnd(); }
    MEM32(0x00E0A7E4u) = 0x3F800000u; MEM32(0x00E0AB70u) = 0x3F000000u; MEM32(0x00E0BE10u) = 0;
    MEM32(0x00E7FF48u) = 0x46800000u; MEM32(0x00E87914u) = 0x3C23D70Au; MEM32(0x00E87918u) = 0x42A2F983u;
    if (short_mode && seed % 97u == 5u) switch (seed / 97u % 5u) {      /* the short loops have them as immediates */
    case 0: MEM32(0x00E0A7E4u) = 0x3F400000u; break;
    case 1: MEM32(0x00E0AB70u) = 0x3E800000u; break;
    case 2: MEM32(0x00E7FF48u) = 0x46000000u; break;
    case 3: MEM32(0x00E87914u) = 0x3D23D70Au; break;
    case 4: MEM32(0x00E87918u) = 0x42A2F000u; break;
    }
    if (short_mode && seed % 53u == 9u && count >= 6u && count <= 20u && n_instances && !expect_original &&
        MEM32(P_HIDDEN + 8) != 0 && MEM32(BUFFER + 0x20) == RECORDS) {
        /* the flags on record 2: its birth is in the past only once the flags of the records 0 and 1 are written */
        MEM32(P_HIDDEN) = RECORDS + 0x44u; MEM32(P_HIDDEN + 4) = RECORDS + 0x44u + count; MEM32(P_HIDDEN + 8) = RECORDS + 0x44u + count;
        for (uint32_t k = 0; k < count; k++) if (k != 2) { MEM16(RECORDS + 0x22u * k) = 5; MEM16(RECORDS + 0x22u * k + 2u) = 6; }
        MEM16(RECORDS + 0x44u) = 0x7F7Fu; MEM16(RECORDS + 0x46u) = 0x7FFFu;
        for (unsigned k = 0; k < n_instances; k++) { MEMF(INSTANCES + 12u * k) = 300.0f; MEM8(INSTANCES + 12u * k + 4u) = 1; }
        MEMF(THIS + 0x5C) = -1.0f;
        aliased_keys = 1; ++on_records;
    }
    if (short_mode && seed % 59u == 3u && seed % 53u != 9u && MEM32(BUFFER + 0x20) == RECORDS) {
        /* sizes in a float's denormal range on positions of 0, enlarged by the camera: every float slot shows */
        for (unsigned k = 0; k < 12; k++) MEMF(THIS + 0x64u + 4u * k) = 0.0f;
        for (unsigned k = 0; k < 9; k++) MEMF(CAMERA + 4u * k) = (float)(1.0 + (double)(rnd() & 0xFFFFu)) * 1e24f;
        for (uint32_t k = 0; k < count; k++) {
            const uint32_t n = MEM16(RECORDS + 0x22u * k + 0x10u), at = MEM32(RECORDS + 0x22u * k + 0x12u);
            if (at < KEYS || at >= ARENA || n > 64u) continue;
            for (uint32_t j = 0; j < n; j++) { MEM32(at + 10u * j + 2u) = rnd() & 0x80FFFFFFu; MEM32(at + 10u * j + 6u) = rnd() & 0x80FFFFFFu; }
        }
        ++tiny_sizes;
    }
    if (short_mode && seed % 59u == 17u && seed % 53u != 9u && MEM32(BUFFER + 0x20) == RECORDS) {
        /* times in the denormal range after a key at 0: the fraction's float slot, enlarged by the next key's value */
        for (unsigned k = 0; k < n_instances; k++) { MEM32(INSTANCES + 12u * k) = rnd() & 0x007FFFFFu; MEM8(INSTANCES + 12u * k + 4u) = 1; }
        MEMF(THIS + 0x5C) = -1.0f;
        for (uint32_t k = 0; k < count; k++) {
            const uint32_t rec = RECORDS + 0x22u * k, n = MEM16(rec + 4u), at = MEM32(rec + 6u);
            MEM16(rec) = 0xFFFBu; MEM16(rec + 2u) = 100u;
            if (at < KEYS || at >= ARENA || n < 2u || n > 64u) continue;
            for (uint32_t j = 0; j < n; j++) {
                MEM16(at + 14u * j) = (uint16_t)(j ? 100u + j : 0u);
                for (unsigned w = 0; w < 3; w++) MEMF(at + 14u * j + 2u + 4u * w) = j ? 1e36f : 0.0f;
            }
            MEM16(at + 14u) = (uint16_t)(1u + rnd() % 7u);
        }
    }
    recomp_yield_hook = pick(4) ? test_yield : NULL;
    yield_policy = (int)pick(short_mode ? 16 : 8);
    visible_hint = count;
}

/* --------------------------------------------------------- the machine */
typedef struct state {
    uint32_t regs[8], flags[4], backedges, fp_top, mxcsr;
    int32_t fp_cmp;
    uint16_t fp_cw, fpu_sw, fpu_tw;
    unsigned fpu_bias;
    double live[8]; int64_t live_i64[8];
    uint64_t masks[2], mm[8];
    xmm_t xmm[8];
} state;
static state capture(void)
{
    state s; memset(&s, 0, sizeof s);
    const uint32_t regs[] = {g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi};
    const uint32_t flags[] = {g_flag_k, g_flag_a, g_flag_b, g_flag_cf};
    memcpy(s.regs, regs, sizeof regs); memcpy(s.flags, flags, sizeof flags);
    s.backedges = g_backedges; s.fp_top = (uint32_t)g_fp_top; s.mxcsr = g_mxcsr; s.fp_cmp = void_fpu_cmp; s.fp_cw = g_fpu_cw;
    s.fpu_sw = g_fpu_sw; s.fpu_tw = g_fpu_tw; s.fpu_bias = g_fpu_top_bias;
    for (int i = 0; i < g_fp_top && i < 8; i++) { s.live[i] = g_st[i]; s.live_i64[i] = g_st_i64[i]; }
    s.masks[0] = g_fp_round_mask; s.masks[1] = g_fp_store_mask;
    memcpy(s.mm, g_mm, sizeof s.mm); memcpy(s.xmm, g_xmm, sizeof s.xmm);
    return s;
}
static state comparable(state s)
{
    /* Lean x87 drops tags, C1 and sticky exceptions, not live values/depth. */
    s.fpu_tw = 0; s.fpu_sw &= (uint16_t)~0x82FFu;
    return s;
}
typedef struct input {
    state cpu;
    double st[RECOMP_X87_SLOTS]; int64_t st_i64[RECOMP_X87_SLOTS]; int fp_sp;
    void (*yield)(void);
    uint32_t arena_top, key_cursor;
} input;
static input in;
static void restore(const uint8_t *saved)
{
    load_regions(saved);
    const state *s = &in.cpu;
    g_eax = s->regs[0]; g_ecx = s->regs[1]; g_edx = s->regs[2]; g_ebx = s->regs[3];
    g_esp = s->regs[4]; g_ebp = s->regs[5]; g_esi = s->regs[6]; g_edi = s->regs[7];
    g_flag_k = s->flags[0]; g_flag_a = s->flags[1]; g_flag_b = s->flags[2]; g_flag_cf = s->flags[3];
    g_backedges = s->backedges; g_fp_top = (int)s->fp_top; g_mxcsr = s->mxcsr; void_fpu_cmp = s->fp_cmp; g_fpu_cw = s->fp_cw;
    g_fpu_sw = s->fpu_sw; g_fpu_tw = s->fpu_tw; g_fpu_top_bias = s->fpu_bias;
    g_fp_round_mask = s->masks[0]; g_fp_store_mask = s->masks[1];
    memcpy(g_mm, s->mm, sizeof g_mm); memcpy(g_xmm, s->xmm, sizeof g_xmm);
    memcpy(g_st_win, in.st, sizeof g_st_win); memcpy(g_st_i64_win, in.st_i64, sizeof g_st_i64_win); g_fp_sp = in.fp_sp;
    recomp_yield_hook = in.yield; arena_top = in.arena_top; key_cursor = in.key_cursor;
    events = 0; yields = 0; stub_calls = 0;
}

static uint8_t *input_memory, *oracle_memory;
static event oracle_events[MAX_EVENTS];
static unsigned native_cases, fallback_cases, visible_emits, yield_events, case_number, max_events, depth_positions;
static unsigned heaviest_seed, heaviest_emits;
static unsigned kind_counts[32];

static unsigned nan_variants;
static int float_word(const event *e, int arg, unsigned i)
{
    if (e->kind == 11) return arg ? i == 3 : i < 16;      /* the depth argument, the corners, the rectangle */
    if (e->kind == 12) return !arg && i >= 6 && i < 9;    /* the first position */
    return 0;
}
static int same_event(const event *a, const event *b)
{
    if (a->kind != b->kind || a->eax != b->eax || a->ecx != b->ecx || a->edx != b->edx || a->esp != b->esp ||
        a->edi != b->edi || a->backedges != b->backedges || a->fp_top != b->fp_top || a->fp_cmp != b->fp_cmp ||
        a->digest != b->digest || memcmp(a->flags, b->flags, sizeof a->flags) || memcmp(a->mm, b->mm, sizeof a->mm))
        return 0;
    if (memcmp(a->live, b->live, sizeof a->live) || memcmp(a->live_i64, b->live_i64, sizeof a->live_i64)) return 0;
    for (unsigned i = 0; i < 6; i++)
        if (a->args[i] != b->args[i]) {
            if (!(float_word(a, 1, i) && is_nan32(a->args[i]) && is_nan32(b->args[i]))) return 0;
            ++nan_variants;
        }
    for (unsigned i = 0; i < 24; i++)
        if (a->data[i] != b->data[i]) {
            if (!(float_word(a, 0, i) && is_nan32(a->data[i]) && is_nan32(b->data[i]))) return 0;
            ++nan_variants;
        }
    return 1;
}

static void describe(const event *a, const event *b)
{
    fprintf(stderr, "  kind %u/%u eax %08x/%08x ecx %08x/%08x edx %08x/%08x esp %08x/%08x edi %08x/%08x edges %u/%u cmp %d/%d top %u/%u digest %d\n",
            a->kind, b->kind, a->eax, b->eax, a->ecx, b->ecx, a->edx, b->edx, a->esp, b->esp, a->edi, b->edi,
            a->backedges, b->backedges, a->fp_cmp, b->fp_cmp, a->fp_top, b->fp_top, a->digest == b->digest);
    for (unsigned i = 0; i < 6; i++) if (a->args[i] != b->args[i]) fprintf(stderr, "  arg%u %08x/%08x\n", i, a->args[i], b->args[i]);
    for (unsigned i = 0; i < 24; i++) if (a->data[i] != b->data[i]) fprintf(stderr, "  data%u %08x/%08x\n", i, a->data[i], b->data[i]);
    for (unsigned i = 0; i < 4; i++) if (a->flags[i] != b->flags[i]) fprintf(stderr, "  flag%u %08x/%08x\n", i, a->flags[i], b->flags[i]);
    for (unsigned i = 0; i < 8; i++) if (a->mm[i] != b->mm[i]) fprintf(stderr, "  mm%u differs\n", i);
    for (unsigned i = 0; i < 8; i++)
        if (memcmp(&a->live[i], &b->live[i], 8) || a->live_i64[i] != b->live_i64[i])
            fprintf(stderr, "  live%u %a/%a shadow %016llx/%016llx\n", i, a->live[i], b->live[i],
                    (unsigned long long)a->live_i64[i], (unsigned long long)b->live_i64[i]);
}

static int compare(uint32_t seed)
{
    setup(seed);
    in.cpu = capture();
    memcpy(in.st, g_st_win, sizeof in.st); memcpy(in.st_i64, g_st_i64_win, sizeof in.st_i64); in.fp_sp = g_fp_sp;
    in.yield = recomp_yield_hook; in.arena_top = arena_top; in.key_cursor = key_cursor;
    save_regions(input_memory);
    /* the oracle */
    restore(input_memory);
    oracle_00BF4E80();
    state expected = comparable(capture());
    unsigned expected_events = events;
    memcpy(oracle_events, log_events, events * sizeof(event));
    save_regions(oracle_memory);
    if (aliased_keys && special_positions) { ++undefined_cases; return 0; }
    /* the kernel */
    restore(input_memory);
    original_calls = 0;
    hook();
    state actual = comparable(capture());
    int took_original = original_calls != 0;
    const uint32_t final_esp = expected.regs[4];
    int bad = memcmp(&expected, &actual, sizeof actual) != 0 || expected_events != events || took_original != expect_original;
    for (unsigned i = 0; !bad && i < events; i++) bad = !same_event(&oracle_events[i], &log_events[i]);
    /* memory: everything but the stack below the final ESP, dword by dword */
    size_t at = 0;
    uint32_t first_bad = 0; int memory_bad = 0;
    for (unsigned r = 0; r < REGIONS && !memory_bad; r++) {
        for (uint32_t a = regions[r].start; a < regions[r].end; a += 4, at += 4) {
            if (a >= STACK_LOW && a < final_esp) continue;
            uint32_t x, y;
            memcpy(&x, oracle_memory + at, 4); memcpy(&y, memory + a, 4);
            if (x == y) continue;
            if (is_nan32(x) && is_nan32(y)) { ++nan_variants; continue; }
            memory_bad = 1; first_bad = a; break;
        }
    }
    if (bad || memory_bad) {
        fprintf(stderr, "DIFFERENTIAL FAIL case %u seed %u: events %u/%u original %d/%d memory %d at %08x\n", case_number, seed,
                expected_events, events, expect_original, took_original, memory_bad, first_bad);
        if (memory_bad) {
            size_t off = 0;
            for (unsigned r = 0; r < REGIONS; r++) {
                if (first_bad >= regions[r].start && first_bad < regions[r].end) { off += first_bad - regions[r].start; break; }
                off += regions[r].end - regions[r].start;
            }
            fprintf(stderr, "  byte %08x %02x/%02x (dword %08x/%08x)\n", first_bad, oracle_memory[off], memory[first_bad],
                    *(uint32_t *)(oracle_memory + (off & ~(size_t)3)), MEM32(first_bad & ~3u));
        }
        for (unsigned i = 0; i < 8; i++) if (expected.regs[i] != actual.regs[i]) fprintf(stderr, "  reg%u %08x/%08x\n", i, expected.regs[i], actual.regs[i]);
        for (unsigned i = 0; i < 4; i++) if (expected.flags[i] != actual.flags[i]) fprintf(stderr, "  flag%u %08x/%08x\n", i, expected.flags[i], actual.flags[i]);
        if (expected.backedges != actual.backedges) fprintf(stderr, "  backedges %u/%u\n", expected.backedges, actual.backedges);
        if (expected.fp_cmp != actual.fp_cmp) fprintf(stderr, "  fp_cmp %d/%d\n", expected.fp_cmp, actual.fp_cmp);
        if (expected.fp_top != actual.fp_top) fprintf(stderr, "  fp_top %u/%u\n", expected.fp_top, actual.fp_top);
        for (unsigned i = 0; i < 8; i++)
            if (memcmp(&expected.live[i], &actual.live[i], 8) || expected.live_i64[i] != actual.live_i64[i])
                fprintf(stderr, "  live%u %a/%a shadow %016llx/%016llx\n", i, expected.live[i], actual.live[i],
                        (unsigned long long)expected.live_i64[i], (unsigned long long)actual.live_i64[i]);
        for (unsigned i = 0; i < 8; i++) if (expected.mm[i] != actual.mm[i]) fprintf(stderr, "  mm%u %016llx/%016llx\n", i, (unsigned long long)expected.mm[i], (unsigned long long)actual.mm[i]);
        unsigned n = events < expected_events ? events : expected_events;
        for (unsigned i = 0; i < n; i++)
            if (!same_event(&oracle_events[i], &log_events[i])) {
                fprintf(stderr, " first different event %u of %u/%u\n", i, expected_events, events);
                describe(&oracle_events[i], &log_events[i]);
                break;
            }
        return 1;
    }
    if (took_original) ++fallback_cases; else ++native_cases;
    for (unsigned i = 0; i < events; i++) {
        if (log_events[i].kind < 32) kind_counts[log_events[i].kind]++;
        if (log_events[i].kind == 11) ++visible_emits;
        if (log_events[i].kind == 12 && log_events[i].data[1] >= log_events[i].data[0])
            depth_positions += (log_events[i].data[1] - log_events[i].data[0]) / 12u;
        if (log_events[i].kind == 14) ++yield_events;
    }
    if (events > max_events) max_events = events;
    unsigned emits = 0;
    for (unsigned i = 0; i < events; i++) emits += log_events[i].kind == 11;
    if (!took_original && emits > heaviest_emits) { heaviest_emits = emits; heaviest_seed = seed; }
    return 0;
}

static void write_file(const char *name, const char *text)
{
    FILE *f = fopen(name, "wb"); assert(f); if (text) fputs(text, f); fclose(f);
}

int main(int argc, char **argv)
{
    memset(memory, 0xCD, sizeof memory);
    MEM32(0x00E0A7E4u) = 0x3F800000u; MEM32(0x00E0AB70u) = 0x3F000000u; MEM32(0x00E0BE10u) = 0;
    MEM32(0x00E7FF48u) = 0x46800000u; MEM32(0x00E87914u) = 0x3C23D70Au; MEM32(0x00E87918u) = 0x42A2F983u;
    static const uint32_t jitter[8] = {0x3CA3D70Au, 0xBD4CCCCDu, 0x3D8F5C29u, 0xBDF5C28Fu, 0, 0x3CF5C28Fu, 0x3DA3D70Au, 0xBD23D70Au};
    for (unsigned i = 0; i < 8; i++) MEM32(0x00F78BD4u + 4u * i) = jitter[i];
    for (uint32_t a = LONG_KEYS; a < LONG_KEYS_END; a += 2) MEM16(a) = (uint16_t)((a - LONG_KEYS) / 24u ^ ((a >> 6) % 7u));
    input_memory = malloc(region_bytes()); oracle_memory = malloc(region_bytes());
    assert(input_memory && oracle_memory);
    remove("native-particle-original");
    remove("native-particle-live");
    remove("particle-build-original");
    if (argc > 1 && !strncmp(argv[1], "short", 5)) {      /* the short loops' scenarios; short0: marker set */
        short_mode = 1;
        if (argv[1][5] == '0') write_file("particle-build-original", "1");
        argv[1] = argv[0]; ++argv; --argc;
    }
    if (argc > 1 && !strncmp(argv[1], "build-mode=", 11)) {
        /* particle-build-original: read once, one log line; the builder runs natively either way */
        write_file("particle-build-original", argv[1] + 11);
        short_mode = 1; log_to_stdout = 1;
        void_particle_native_init(); logs = 0;
        for (uint32_t seed = 1; seed < 40; seed++) if (compare(seed)) return 1;
        remove("particle-build-original");
        printf("build mode %s: %d logs\n", argv[1] + 11, build_logs);
        return 0;
    }
    if (argc > 1 && !strncmp(argv[1], "mode=", 5)) {
        /* native-particle-original: "1" (or "1\n") runs the original, anything else the kernel */
        write_file("native-particle-original", argv[1] + 5);
        void_particle_native_init();
        setup(5); recomp_yield_hook = NULL; original_calls = 0; logs = 0;
        hook();
        int first = original_calls;
        setup(6); recomp_yield_hook = NULL; hook();
        remove("native-particle-original");
        printf("router mode %s: original calls %d/%d, logs %d, short loops' logs %d\n", argv[1] + 5, first, original_calls, logs, build_logs);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "live")) {
        /* a live file present at the first call: re-read at most once a second; '0' original, '1' native */
        write_file("native-particle-live", "0");
        void_particle_native_init();
        int seen[6]; fake_now = 1000; logs = 0;
        setup(5); recomp_yield_hook = NULL; original_calls = 0; hook(); seen[0] = original_calls;
        write_file("native-particle-live", "1");
        fake_now += 500000000ull; setup(5); recomp_yield_hook = NULL; original_calls = 0; hook(); seen[1] = original_calls;
        fake_now += 600000000ull; setup(5); recomp_yield_hook = NULL; original_calls = 0; hook(); seen[2] = original_calls;
        remove("native-particle-live");
        fake_now += 2000000000ull; setup(5); recomp_yield_hook = NULL; original_calls = 0; hook(); seen[3] = original_calls;
        write_file("native-particle-live", "0");
        fake_now += 2000000000ull; setup(5); recomp_yield_hook = NULL; original_calls = 0; hook(); seen[4] = original_calls;
        write_file("native-particle-live", NULL);       /* empty: the fixed mode (native) */
        fake_now += 2000000000ull; setup(5); recomp_yield_hook = NULL; original_calls = 0; hook(); seen[5] = original_calls;
        remove("native-particle-live");
        printf("live switch: %d %d %d %d %d %d, logs %d\n", seen[0], seen[1], seen[2], seen[3], seen[4], seen[5], logs);
        return 0;
    }
    if (argc > 1 && !strncmp(argv[1], "bench=", 6)) {
        /* one generated call, recording off, no hand-over hook: the oracle and the kernel, each restored first */
        uint32_t seed = (uint32_t)atoi(argv[1] + 6);
        unsigned rounds = argc > 2 ? (unsigned)atoi(argv[2]) : 2000;
        void_particle_native_init();
        setup(seed);
        recomp_yield_hook = NULL;
        in.cpu = capture();
        memcpy(in.st, g_st_win, sizeof in.st); memcpy(in.st_i64, g_st_i64_win, sizeof in.st_i64); in.fp_sp = g_fp_sp;
        in.yield = NULL; in.arena_top = arena_top; in.key_cursor = key_cursor;
        save_regions(input_memory);
        benchmarking = 1;
        double spent[2] = {0, 0};
        for (unsigned r = 0; r < rounds; r++)
            for (int k = 0; k < 2; k++) {
                restore(input_memory);
                struct timespec a, b;
                timespec_get(&a, TIME_UTC);
                if (k) hook(); else oracle_00BF4E80();
                timespec_get(&b, TIME_UTC);
                spent[k] += (double)(b.tv_sec - a.tv_sec) + 1e-9 * (double)(b.tv_nsec - a.tv_nsec);
            }
        printf("BENCH seed %u: original %.2f us/call, native %.2f us/call (x%.2f), %u stub calls per call\n", seed,
               1e6 * spent[0] / rounds, 1e6 * spent[1] / rounds, spent[0] / spent[1], stub_calls);
        return 0;
    }
    if (argc > 1 && !strncmp(argv[1], "check", 5)) {
        /* per seed: the native builder alone ('1'), then the check ('2') on the same input; the real emits of
           both must be the same calls (the check's original run must not draw), and the check must find no
           difference. The live file is re-read once a fake second. */
        unsigned seeds = argv[1][5] == '=' ? (unsigned)atoi(argv[1] + 6) : 400;
        write_file("native-particle-live", "1");
        void_particle_native_init();
        check_run = 1; log_to_stdout = 1; fake_now = 1000;
        unsigned native_emits = 0, check_emits = 0, checked = 0, differing = 0;
        for (uint32_t seed = 1; seed <= seeds; seed++) {
            write_file("native-particle-live", "1");
            fake_now += 1100000000ull;
            setup(seed); yield_policy = 0; original_calls = 0;
            hook();
            unsigned a = 0, b = 0, calls_a = original_calls;
            for (unsigned i = 0; i < events; i++) a += log_events[i].kind == 11;
            event first[64]; unsigned first_n = 0;
            for (unsigned i = 0; i < events && first_n < 64; i++) if (log_events[i].kind == 11) first[first_n++] = log_events[i];
            write_file("native-particle-live", "2");
            fake_now += 1100000000ull;
            setup(seed); yield_policy = 0; original_calls = 0;
            hook();
            unsigned seen = 0, same = 1;
            for (unsigned i = 0; i < events; i++)
                if (log_events[i].kind == 11) {
                    if (seen < first_n && memcmp(log_events[i].data, first[seen].data, sizeof first[seen].data)) same = 0;
                    ++seen;
                }
            b = seen;
            native_emits += a; check_emits += b;
            if (a != b || !same) ++differing;
            if (calls_a == 0 && original_calls == 1) ++checked;
        }
        fake_now += 11000000000ull;                       /* the summary */
        write_file("native-particle-live", "2");
        setup(1); yield_policy = 0; hook();
        remove("native-particle-live");
        printf("check mode: %u seeds, %u checked against the original, drawn emits native %u check %u, %u seeds differing, "
               "%u mismatch logs, %u dispatch writes, %u replacements\n",
               seeds, checked, native_emits, check_emits, differing, mismatch_logs, dispatch_writes, replacements);
        for (unsigned i = 0; i < replacements; i++)
            if (replaced[i].fn != default_target(replaced[i].va)) { printf("check mode: target %08x not restored\n", replaced[i].va); return 3; }
        return 0;
    }
    void_particle_native_init();
    assert(hook);
    unsigned cases = argc > 1 && !strncmp(argv[1], "cases=", 6) ? (unsigned)atoi(argv[1] + 6) : CASES;
    uint32_t first_seed = 1;
    if (argc > 2 && !strncmp(argv[2], "from=", 5)) first_seed = (uint32_t)atoi(argv[2] + 5);
    if (argc > 1 && !strncmp(argv[1], "seed=", 5)) { first_seed = (uint32_t)atoi(argv[1] + 5); cases = first_seed; }
    for (uint32_t seed = first_seed; seed <= cases; seed++) {
        ++case_number;
        if (compare(seed)) return 1;
    }
    remove("particle-build-original");
    printf("heaviest native case: seed %u, %u emits, %u aliased (%u without a defined result), %u on the records, %u with tiny sizes\n", heaviest_seed, heaviest_emits, aliased, undefined_cases, on_records, tiny_sizes);
    printf("PASS %u cases (%u native, %u original by design): %u visible positions, %u emits, %u hand-overs, max %u events/case, "
           "%u NaN payload/sign variants; "
           "calls: alloc %u free %u rectangles %u insert %u resize %u atexit %u update %u/%u camera %u depth %u sort %u; "
           "GPR/flags/counter/x87 top+compare+CW/MMX/SSE, guest memory but the stack below the final ESP, every call's arguments, pointed data and state\n",
           case_number, native_cases, fallback_cases, depth_positions, visible_emits, yield_events, max_events, nan_variants,
           kind_counts[1], kind_counts[2], kind_counts[3], kind_counts[4], kind_counts[5], kind_counts[6], kind_counts[8],
           kind_counts[9], kind_counts[10], kind_counts[12], kind_counts[13]);
    return 0;
}
'''


def compile_flags(arch="x64"):
    return [CLANG, "/nologo", "/W0", "/O2", "/std:c11", "/D_CRT_SECURE_NO_WARNINGS",
            "/clang:--target=x86_64-pc-windows-msvc", "/clang:-fno-strict-aliasing", "/clang:-fwrapv",
            "/clang:-ffp-contract=off"]


class ParticleProbe:
    """An edition's oracle (its production bodies, compiled once) and the probes built against it."""
    edition = "toe"
    production = None
    every = 37                                       # RECOMP_YIELD_EVERY of both sides (the game's: 0x10000)

    @classmethod
    def setUpClass(cls):
        edition = cls.edition
        if edition != "toe":
            mapping = address_map(edition)
            located = sorted(a for addresses in units_of(edition).values() for a in addresses)
            self_proven = sorted(mapping[a] for addresses in UNITS.values() for a in addresses)
            assert located == self_proven, (located, self_proven)
        cls.production = production(edition)
        cls.base = here(edition) / ("base" if cls.every == 37 else "base-%d" % cls.every)
        cls.quantum = [] if cls.every == 37 else ["/DRECOMP_YIELD_EVERY=%du" % cls.every]
        cls.base.mkdir(parents=True, exist_ok=True)
        builder = address_map(edition).get("00BF4E80", "00BF4E80")
        bodies = cls.production["bodies"]
        oracle = [ORACLE_PREFIX]
        referenced = set()
        for address, body in bodies.items():
            referenced.update(re.findall(r"\bsub_([0-9A-F]{8})\b", body))
        oracle.append("".join(f"void sub_{name}(void);\n" for name in sorted(referenced)))
        oracle.append("void oracle_00BF4E80(void);\n")
        if cls.production["helpers"]:              # ToE's FPU-cache regions (the legacy bodies have none)
            oracle.append(cls.production["helpers"])
        for address, body in bodies.items():
            if address == builder:
                body = body.replace(f"void sub_{builder}(void) {{", "void oracle_00BF4E80(void) {", 1)
            oracle.append(body)
        model = "".join("#define " + flag[2:].replace("=", " ", 1) + "\n" for flag in cls.production["defines"])
        files = {"harness.h": HARNESS_H, "model.h": model,
                 "instruction_math.h": (ROOT / "android/runtime/instruction_math.h").read_text(encoding="utf-8"),
                 "recomp_types.h": '#include "model.h"\n' + pc_header((ROOT / "android/runtime/recomp_types.h").read_text()),
                 "oracle.c": "\n".join(oracle)}
        for name, text in files.items():
            (cls.base / name).write_text(text, encoding="utf-8")
        env, _ = environment("x64")
        stamp = hashlib.sha256("".join(files.values()).encode()).hexdigest()
        stamp_file = cls.base / "stamp"
        if not (cls.base / "oracle.obj").is_file() or not stamp_file.is_file() or stamp_file.read_text() != stamp:
            command([*compile_flags(), *cls.quantum, "/c", "oracle.c", "/Fooracle.obj"], cls.base, env)
            stamp_file.write_text(stamp)
        cls.env = env

    def build(self, label, source=None, cases=None, leaves=None):
        out = here(self.edition) / (label if self.every == 37 else "%s-%d" % (label, self.every))
        out.mkdir(parents=True, exist_ok=True)
        files = {"harness.h": HARNESS_H, "host.h": HOST_H,
                 "model.h": (self.base / "model.h").read_text(),
                 "instruction_math.h": (ROOT / "android/runtime/instruction_math.h").read_text(encoding="utf-8"),
                 "recomp_types.h": '#include "model.h"\n' + pc_header((ROOT / "android/runtime/recomp_types.h").read_text()),
                 "native_mode.h": (ROOT / "android/host/native_mode.h").read_text(encoding="utf-8"),
                 "particle_leaves.inc": leaves if leaves is not None else LEAVES.read_text(encoding="utf-8"),
                 "kernel.c": kernel_text(self.edition, source),
                 "probe.c": probe_text(self.edition, cases or 20000),
                 "names.h": ""}
        for name, text in files.items():
            (out / name).write_text(text, encoding="utf-8")
        stamp = hashlib.sha256(("".join(files.values()) + (self.base / "stamp").read_text()).encode()).hexdigest()
        if not (out / "probe.exe").is_file() or not (out / "stamp").is_file() or (out / "stamp").read_text() != stamp:
            _, linker = environment("x64")
            legacy = [] if self.edition == "toe" else ["/DHOMM5_LEGACY_UI"]
            command([*compile_flags(), *self.quantum, "/DRECOMP_TRACE", *legacy, "/c", "kernel.c", "/Fokernel.obj"], out, self.env)
            command([*compile_flags(), *self.quantum, "/c", "probe.c", "/Foprobe.obj"], out, self.env)
            command([linker, "/nologo", "probe.obj", str(self.base / "oracle.obj"), "kernel.obj", "/OUT:probe.exe",
                     "/STACK:8388608"], out, self.env)
            (out / "stamp").write_text(stamp)
        return out

    def run_probe(self, out, args=(), check=True, timeout=900):
        result = subprocess.run([str(out / "probe.exe"), *args], cwd=out, env=self.env, text=True, capture_output=True,
                                timeout=timeout, creationflags=subprocess.CREATE_NO_WINDOW)
        if check:
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result

    def check_mode(self, seeds):
        out = self.build("check", cases=4)
        result = self.run_probe(out, ("check=%d" % seeds,))
        line = [s for s in result.stdout.splitlines() if s.startswith("check mode:")][-1]
        print(self.edition + ": " + line)
        numbers = [int(v) for v in re.findall(r"\d+", line)]
        found, checked, native, check, differing, mismatches = numbers[:6]
        self.assertEqual((found, differing, mismatches), (seeds, 0, 0), result.stdout)
        self.assertEqual(native, check)
        self.assertGreater(checked, seeds * 5 // 6)
        self.assertGreater(native, seeds)
        summary = [s for s in result.stdout.splitlines() if s.startswith("[particle-native] check: ")][-1]
        self.assertRegex(summary, r"check: \d+ calls, \d+ emits, 0 mismatches")
        print(self.edition + ": " + summary)

    def mutant(self, label, old, new, cases=1500, leaves=None):
        source = SOURCE.read_text(encoding="utf-8")
        self.assertEqual(source.count(old), 1, old)
        out = self.build("mutant-" + label, source=source.replace(old, new), cases=cases, leaves=leaves)
        result = self.run_probe(out, check=False)
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn("DIFFERENTIAL FAIL", result.stderr)
        if self.edition == "toe":
            # The full oracle currently exposes an independent live-ST1 defect
            # at seed 1. Also require an oracle-clean witness for each mutation,
            # so that defect cannot make a broken rejection test appear green.
            seed = {"rounding": 6, "compare": 6, "parity": 6, "edge": 2, "register": 2}[label]
            self.run_probe(self.build("exact"), (f"seed={seed}",))
            witness = self.run_probe(out, (f"seed={seed}",), check=False)
            self.assertNotEqual(witness.returncode, 0, witness.stdout)
            self.assertIn("DIFFERENTIAL FAIL", witness.stderr)

    def ndk_compile(self):
        # the kernel as the edition's engine compiles it: NDK clang, tools/build_android.py's host flags
        import build_android
        from android_tools import CLANG as NDK_CLANG
        if not NDK_CLANG.is_file():
            self.skipTest("the Android NDK is not installed")
        with tempfile.TemporaryDirectory() as directory:
            source, extra = adapt_host_source(SOURCE, Path(directory), self.edition)
            flags = build_android.HOST_FLAGS + extra + ([] if self.edition == "toe" else ["-DHOMM5_LEGACY_UI"])
            done = subprocess.run([str(NDK_CLANG), *flags, "-c", str(source), "-o", str(Path(directory) / "kernel.o")],
                                  cwd=ROOT, capture_output=True, text=True, timeout=600)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(done.stderr.strip(), "", done.stderr)


class ParticleNativeTest(ParticleProbe, unittest.TestCase):
    def test_probe_regions_unchanged(self):
        # the probe's ToE regions are the ones it always had
        self.assertEqual(image_regions("toe"), TOE_REGIONS)

    def test_ndk_compile_without_warnings(self):
        self.ndk_compile()

    def test_generated_include_is_current(self):
        done = subprocess.run([sys.executable, "-X", "utf8", "tools/particle_native_gen.py", "--check"], cwd=ROOT,
                              capture_output=True, text=True, timeout=1800)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_production_oracle(self):
        out = self.build("exact")
        result = self.run_probe(out)
        self.assertIn("PASS", result.stdout)
        print(result.stdout.strip())
        (out / "receipt.json").write_text(json.dumps({
            "source_sha256": hashlib.sha256(SOURCE.read_bytes()).hexdigest(),
            "leaves_sha256": hashlib.sha256(LEAVES.read_bytes()).hexdigest(),
            "oracle_sha256": hashlib.sha256((self.base / "oracle.c").read_bytes()).hexdigest(),
            "result": result.stdout}, indent=2) + "\n", encoding="utf-8")

    def test_router_mode_file(self):
        out = self.build("modes", cases=4)
        for mode, calls in (("1", "1/2"), ("1\n", "1/2"), ("0", "0/0"), ("x", "0/0"), ("11", "0/0")):
            result = self.run_probe(out, ("mode=" + mode,))
            # one line of the router's; one of the short loops' (particle-build-original) where the kernel ran
            self.assertIn("router mode %s: original calls %s, logs 1, short loops' logs %d" % (mode, calls, calls == "0/0"), result.stdout)

    def test_live_switch(self):
        # '0' at the first call: the original; 0.5 s later the file says '1' but is not re-read; 1.1 s later
        # the kernel; a removed file keeps the kernel; '0' again the original; an empty file the fixed mode.
        out = self.build("live", cases=4)
        result = self.run_probe(out, ("live",))
        self.assertIn("live switch: 1 1 0 0 1 0", result.stdout)

    def test_check_mode(self):
        # live '2': the native run draws (the same emits as the native builder alone), the original run's emits
        # are recorded but not drawn, the renderer's slot is put back, and no difference is found
        self.check_mode(600)

    def test_check_mode_reports_a_difference(self):
        # the same check with a kernel that rounds one product differently must log mismatches
        source = SOURCE.read_text(encoding="utf-8").replace("v = fp_pc((double)k * (double)f32(wx));",
                                                            "v = (double)k * (double)f32(wx);", 1)
        out = self.build("check-mutant", source=source, cases=4)
        result = self.run_probe(out, ("check=300",))
        self.assertIn("[particle-native] check mismatch", result.stdout)
        summary = [s for s in result.stdout.splitlines() if s.startswith("[particle-native] check: ")][-1]
        self.assertNotRegex(summary, r" 0 mismatches")

    def test_reject_dropped_rounding(self):
        # the wrap cell's k * cell without the x87 model's 24-bit rounding before the addition
        self.mutant("rounding", "v = fp_pc((double)k * (double)f32(wx));", "v = (double)k * (double)f32(wx);")

    def test_reject_swapped_compare(self):
        # the death time compared the other way round
        self.mutant("compare", "x87_compare((double)death, (double)ldf(inst))", "x87_compare((double)ldf(inst), (double)death)")

    def test_reject_inverted_parity(self):
        # this+0x5C's `jnp` (below zero samples at once) inverted
        self.mutant("parity", "if (!parity_even(x87_ah(x87_compare((double)ldf(self + 0x5Cu), (double)ldf(PN_F_ZERO))) & 0x05u))",
                    "if (parity_even(x87_ah(x87_compare((double)ldf(self + 0x5Cu), (double)ldf(PN_F_ZERO))) & 0x05u))")

    def test_reject_missing_back_edge(self):
        # the wrap-off path's backward jump not counted
        self.mutant("edge", "            pn_edge(esp0);                       /* the jmp back to 0x00BF5302 */\n", "")

    def test_reject_wrong_published_register(self):
        # the renderer's camera call published with another EAX than the original's
        self.mutant("register", "    s.a2 = ld32(E + 4u);\n    r.esp = esp0;\n", "    s.a2 = ld32(E + 4u);\n    r.esp = esp0;\n    r.eax = 0;\n")


class LegacyCases(ParticleProbe):
    """The kernel in Heroes V 1.6 / Hammers of Fate 2.1 against that edition's production code."""
    cases = 6000

    def test_production_oracle(self):
        out = self.build("exact", cases=self.cases)
        result = self.run_probe(out)
        self.assertIn("PASS", result.stdout)
        passed = re.search(r"PASS (\d+) cases \((\d+) native, (\d+) original by design\): (\d+) visible positions, "
                           r"(\d+) emits, (\d+) hand-overs", result.stdout)
        cases, native, original, positions, emits, handovers = map(int, passed.groups())
        self.assertEqual(cases, self.cases)
        self.assertGreater(native, self.cases * 9 // 10)
        self.assertGreater(original, self.cases // 25)
        self.assertGreater(emits, self.cases)
        self.assertGreater(handovers, self.cases)
        print(self.edition + ": " + result.stdout.strip())

    def test_check_mode(self):
        self.check_mode(300)

    def test_kernel_is_the_engines_adaptation(self):
        # kernel_text() is tools/port_patches.adapt_host_source's text; nothing of the ToE addresses is left
        with tempfile.TemporaryDirectory() as directory:
            adapted, _ = adapt_host_source(SOURCE, Path(directory), self.edition)
            text = adapted.read_text(encoding="utf-8")
        self.assertEqual(kernel_text(self.edition), text)
        mapping = address_map(self.edition)
        code = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
        used = {m[2].upper() for m in ADDRESS.finditer(code)}
        relied = set(load_contract(self.edition)["reference_addresses"][gen.KERNEL_RELATIVE])
        self.assertEqual(len(relied), 28)
        self.assertFalse(used & relied, "ToE addresses left in the adapted kernel")
        self.assertLessEqual({mapping[a] for a in relied}, used)
        self.assertIn(f"#define PN_BUILDER     0x{mapping['00BF4E80']}u", text)

    def test_ndk_compile_without_warnings(self):
        self.ndk_compile()

    def test_reject_dropped_rounding(self):
        self.mutant("rounding", "v = fp_pc((double)k * (double)f32(wx));", "v = (double)k * (double)f32(wx);")

    def test_reject_swapped_compare(self):
        self.mutant("compare", "x87_compare((double)death, (double)ldf(inst))", "x87_compare((double)ldf(inst), (double)death)")

    def test_reject_missing_back_edge(self):
        self.mutant("edge", "            pn_edge(esp0);                       /* the jmp back to 0x00BF5302 */\n", "")

    def test_reject_unmapped_leaf_address(self):
        # a constant of particle_leaves.inc left at ToE's address (the six-digit literal escapes the contract's
        # mapping): the corners read the wrong sine-table scale
        self.mutant("unmapped", "#define PL_VA_00E87918 0x00E87918", "#define PL_VA_00E87918 0xE87918")


# Mutants of the short loops: label: (the text, once in particle_native.c, its replacement), or several such pairs.
POSITION_MUTANTS = {
    "last-record": ("    return pn_positions(s, inst, inst_off, hidden, last, last + 1, visible);", "    return visible;"),
    "birth-at-the-time": ("v >= 32767.0 ? 32767 : (int32_t)__builtin_floor(v);", "v >= 32767.0 ? 32767 : (int32_t)__builtin_ceil(v) - 1;"),
    "effect-limit": ("pn_below((double)ldf(self + 0x5Cu))", "pn_at_most((double)ldf(self + 0x5Cu))"),
    "four-limit": ("(v > most) | (v < least)", "(v > most) | (v <= least)"),
    "four-any": ("__builtin_reduce_min((pv_u4)((v > most)", "__builtin_reduce_max((pv_u4)((v > most)"),
    "four-fourth": ("pv_u32(rec + 0x44), pv_u32(rec + 0x66)}", "pv_u32(rec + 0x44), pv_u32(rec + 0x44)}"),
    "lane": ("row_x = __builtin_shufflevector(m45, m89, 0, 2)", "row_x = __builtin_shufflevector(m45, m89, 2, 0)"),
    "order": ("t = pv_c2(pv_c2(t + pv_c2(row_y * pv_all(yz[0]))) + row_t);", "t = pv_c2(pv_c2(t + row_t) + pv_c2(row_y * pv_all(yz[0])));"),
    "fused": ("pv_d2 t = pv_c2(pv_c2(row_z * pv_all(yz[1])) + ", "pv_d2 t = pv_c2(row_z * pv_all(yz[1]) + "),
    "float-slot": ("const pv_d2 b = pv_s2(pv_c2(pv_f2d(k.lo + 6) * pv_all(w0)));", "const pv_d2 b = pv_c2(pv_f2d(k.lo + 6) * pv_all(w0));"),
    "overlap-state": ("        if (!pn_apart(hidden, n, reads[k].va, reads[k].bytes) || !pn_apart(to, 12ull * n, reads[k].va, reads[k].bytes))\n            return 0;", "        (void)to;"),
    "overlap-records": ("    if (!pn_apart(hidden, n, ld32(s->buffer + 0x20u), 0x22ull * n)) return 0;\n", ""),
    "division-to-nearest": ("return pv_c(pv_c(time - (double)t0) / (double)(t1 - t0));", "return (double)(float)(pv_c(time - (double)t0) / (double)(t1 - t0));"),
    "fraction-slot": ("pn_clamp(f, pv_s(f)), w0 = pv_c(1.0 - w1);", "pn_clamp(f, f), w0 = pv_c(1.0 - w1);"),
    "clamped-nan": ("v = test < 0.0 ? 0.0 : v;", "v = test >= 0.0 ? v : 0.0;"),
}
EMIT_MUTANTS = {
    "missed-flags": ("while (stop - i >= 8) {", "while (stop - i >= 4) {"),
    "stale-time": ("if (bits != time_bits) {", "if (!time_bits) {"),
    "one-depth": ("ldf(depth + (slot & mask) * 4u) * pv_f(effect + 0xC0)", "ldf(depth + slot * 4u) * pv_f(effect + 0xC0)"),
    "wide-weight": ("(pv_s4){(int16_t)weight, (int16_t)weight, (int16_t)weight, (int16_t)weight}", "(pv_s4){weight, weight, weight, weight}"),
    "mm4": ("            g_mm[4] = pv_words(second);\n", ""),
    "faint": ("if (!(colour & 0xF8F8F8F8u)) {\n            ++i;", "if (!(colour & 0xFCFCFCFCu)) {\n            ++i;"),
    "search-edges": ("pn_search(rotation_keys, rotations, 6, key);\n            be.n += k.steps;", "pn_search(rotation_keys, rotations, 6, key);"),
    "compare-word": ("do { if (compared) void_fpu_cmp = FPU_CMP(comparand, 0.0); compared = 0; } while (0)", "do { compared = 0; } while (0)"),
    "late-hand-over": ("room < PN_EDGES_2, 0)", "room < 8u, 0)"),
    "size-slot": ("__builtin_shufflevector(from, pv_s2(from), 0, 3)", "__builtin_shufflevector(from, pv_s2(from), 2, 1)"),
    "control-word": (("&& pn_chops() && pn_constants();", "&& pn_constants();"), ("!be.chop || pn_room(&be)", "pn_room(&be)"),
                     ("!be.chop || room", "room")),
    "constants": ("&& pn_chops() && pn_constants();", "&& pn_chops();"),
    "wrap-cell": ("pn_short() && !s.wrap && ", "pn_short() && "),
}
CORNER_MUTANTS = {
    "jitter": ("j3 = (odd + j2) & 7u", "j3 = (odd + j1) & 7u"),
    "lane": ("b23 = __builtin_shufflevector(c2, c3, 1, 3)", "b23 = __builtin_shufflevector(c2, c3, 1, 2)"),
    "fused": ("pv_c2(pv_c2(pv_c2(pv_c2((z) * pv_all(m67[0])) + ", "pv_c2(pv_c2(pv_c2((z) * pv_all(m67[0]) + "),
    "order": ("pv_c2((b) * pv_all(m45[0]))) + pv_c2((a) * pv_all(m01[1])))", "pv_c2((a) * pv_all(m01[1]))) + pv_c2((b) * pv_all(m45[0])))"),
    "turn-fused": ("turn = pv_c2(pv_c2(pv_c2(t1 - t0) * pv_all(rest)) + t0)", "turn = pv_c2(pv_c2(t1 - t0) * pv_all(rest) + t0)"),
    "centre-slot": ("centre = pv_s2(pv_c2(__builtin_shufflevector(p - q, p + q, 0, 3)))", "centre = pv_c2(__builtin_shufflevector(p - q, p + q, 0, 3))"),
    "fourth-slot": ("c3 = __builtin_shufflevector(pv_s2(c3k), c3k, 0, 3);", "c3 = c3k;"),
    "axis-slot": ("const pv_d2 g = pv_s2(pv_c2(__builtin_shufflevector(sc, sc, 1, 0) * pv_all(half_size[0])));",
                  "const pv_d2 g = pv_c2(__builtin_shufflevector(sc, sc, 1, 0) * pv_all(half_size[0]));"),
    "reach-slot": ("const double reach = pv_s(pv_c(", "const double reach = (pv_c("),
    "depth-order": ("double d = pv_c(pv_c(pz * pv_f(cam + 0x38)) + pv_c(pxy[1] * pv_f(cam + 0x34)));\n    d = pv_c(d + pv_c(pxy[0] * pv_f(cam + 0x30)));",
                    "double d = pv_c(pv_c(pz * pv_f(cam + 0x38)) + pv_c(pxy[0] * pv_f(cam + 0x30)));\n    d = pv_c(d + pv_c(pxy[1] * pv_f(cam + 0x34)));"),
}


class ShortLoops(ParticleProbe):
    """pn_build's short loops (pn_positions_short, pn_emit_short) against the production code: up to 239 records, long
    dead runs, curves of many keys, vectors that overlap what the loops read, data the emits and hand-overs change."""
    every = 211                                      # few enough edges to hand over inside a call, enough for short runs
    cases = 12000

    def short_run(self, label="exact", source=None, mode="short", cases=None, check=True):
        out = self.build(label, source=source) if source is None else self.build_mutant(label, source)
        return self.run_probe(out, (mode, "cases=%d" % (cases or self.cases)), check=check)

    def build_mutant(self, label, source):
        # the exact probe's objects, another kernel
        exact, name = self.build("exact"), "mutant-short-" + label
        out = here(self.edition) / name
        out.mkdir(parents=True, exist_ok=True)
        for header in ("harness.h", "host.h", "model.h", "instruction_math.h", "recomp_types.h", "native_mode.h", "particle_leaves.inc", "names.h"):
            (out / header).write_bytes((exact / header).read_bytes())
        (out / "kernel.c").write_text(kernel_text(self.edition, source), encoding="utf-8")
        _, linker = environment("x64")
        legacy = [] if self.edition == "toe" else ["/DHOMM5_LEGACY_UI"]
        command([*compile_flags(), *self.quantum, "/DRECOMP_TRACE", *legacy, "/c", "kernel.c", "/Fokernel.obj"], out, self.env)
        command([linker, "/nologo", str(exact / "probe.obj"), str(self.base / "oracle.obj"), "kernel.obj", "/OUT:probe.exe",
                 "/STACK:8388608"], out, self.env)
        return out

    def broken(self, table, label):
        source = SOURCE.read_text(encoding="utf-8")
        edits = table[label] if isinstance(table[label][0], tuple) else (table[label],)
        for old, new in edits:
            self.assertEqual(source.count(old), 1, old)
            source = source.replace(old, new)
        return source

    def reject(self, prefix, table, labels=None):
        for label in labels or table:
            with self.subTest(mutant=prefix + label):
                result = self.short_run(prefix + label, self.broken(table, label), check=False)
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertIn("DIFFERENTIAL FAIL", result.stderr)
                print("%s mutant %s%s: %s" % (self.edition, prefix, label, result.stderr.split("\n")[0][:110]))

    def check_short_loops(self):
        result = self.short_run()
        passed = re.search(r"PASS (\d+) cases \((\d+) native, \d+ original by design\): (\d+) visible positions, (\d+) emits, "
                           r"(\d+) hand-overs", result.stdout)
        cases, native, positions, emits, handovers = map(int, passed.groups())
        self.assertEqual(cases, self.cases)
        self.assertGreater(native, cases * 9 // 10)
        self.assertGreater(emits, cases * 3)
        self.assertGreater(handovers, cases // 10)
        print("%s, a hand-over every %d edges: %s" % (self.edition, self.every, result.stdout.strip()))


class ShortLoopsTest(ShortLoops, unittest.TestCase):
    def test_short_loops(self):
        self.check_short_loops()

    def test_marker(self):
        # particle-build-original = 1: the converted loops, even with short loops that are wrong; one log line
        self.short_run("marker", self.broken(POSITION_MUTANTS, "last-record"), mode="short0")
        self.short_run("marker", self.broken(CORNER_MUTANTS, "jitter"), mode="short0")
        out = self.build("exact")
        for mode, original in (("1", 1), ("1\n", 1), ("0", 0), ("x", 0), ("11", 0)):
            result = self.run_probe(out, ("build-mode=" + mode,))
            self.assertEqual(result.stdout.count("[particle-build] original=%d (cached for this process)" % original), 1, result.stdout)
            self.assertEqual(result.stdout.count("[particle-build]"), 1, result.stdout)
        result = self.run_probe(out, ("build-mode=",))
        self.assertEqual(result.stdout.count("[particle-build] original=0"), 1, result.stdout)

    def test_reject_position_mutants(self):
        self.reject("position-", POSITION_MUTANTS)

    def test_reject_emit_mutants(self):
        self.reject("emit-", EMIT_MUTANTS)

    def test_reject_corner_mutants(self):
        self.reject("corner-", CORNER_MUTANTS)


class ShortLoopsGameQuantumTest(ShortLoops, unittest.TestCase):
    every = 0x10000                                  # the game's

    def test_short_loops(self):
        self.check_short_loops()


class ShortLoopsSmallQuantumTest(ShortLoops, unittest.TestCase):
    every = 37                                       # below a particle's most edges: the emits run in the converted loop

    def test_short_loops(self):
        self.check_short_loops()


class ShortLoopsLegacy(ShortLoops):
    cases = 8000

    def test_short_loops(self):
        self.check_short_loops()

    def test_marker(self):
        self.short_run("marker", self.broken(POSITION_MUTANTS, "last-record"), mode="short0")

    def test_reject_mutants(self):
        self.reject("position-", POSITION_MUTANTS, ("last-record", "four-limit"))
        self.reject("emit-", EMIT_MUTANTS, ("compare-word", "late-hand-over"))
        self.reject("corner-", CORNER_MUTANTS, ("order", "fused"))


class ShortLoopsVanillaTest(ShortLoopsLegacy, unittest.TestCase):
    edition = "vanilla"


class ShortLoopsHofTest(ShortLoopsLegacy, unittest.TestCase):
    edition = "hof"


class ParticleNativeVanillaTest(LegacyCases, unittest.TestCase):
    edition = "vanilla"


class ParticleNativeHofTest(LegacyCases, unittest.TestCase):
    edition = "hof"


if __name__ == "__main__":
    unittest.main()
