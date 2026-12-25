"""android/host/particle_spawn_native.c (Tribes of the East) against the production body of the particle spawn update
0x00B10030 (NGScene::CParticleAnimator, vtable 0x00E7B074 slot 8).

The oracle is the exact code tools/build_android.py compiles (override_source: the call protocol, x87 locals, separate
guest memory): 0x00B10030 and the production bodies of the callees the kernel runs natively on their fast paths and
calls as guest code otherwise, 0x00B0FF00 (the effect object made live), 0x00B0FEA0 (the animator's time),
0x004B7AA0 / 0x00C7E2F0 (the resource's and the particle's smart pointers), 0x004201A0 / 0x00B10630 / 0x00585490 (the
push_backs). Their digests are pinned (PINS): a changed production body fails the test until the port is checked again.
Every other call target is a deterministic stub that does its job and records an event: __RTDynamicCast 0x00D119FC,
operator delete 0x00879240, the growths 0x0041FD50 / 0x00B10580 / 0x009AB870 (the real doubling policy, optionally with
extra capacity), the resource lookups 0x009B0F80 / 0x009B0F60, the releases 0x008C6150 / 0x008C61D0, 0x00B0FF00's
allocator 0x00878FD0, constructor 0x00B109B0 and assignments 0x00475280 / 0x00B10670, the emitter's slot 8 (an
indirect call). An event holds all eight register globals (the stale ones included), the lazy flags, the back-edge
counter, the x87 top, index, active window, compare word, control word and masks, MMX, the return slot, the arguments,
the data the pointers show (the value or record a growth inserts, the vector object) and a digest of the non-stack
memory. Some stubs scramble ESI/EDI/EBP/EBX like non-ABI callees, so that a kernel publishing more than the original
does is seen. The hand-over hook (RECOMP_YIELD_EVERY 5) records the same, scribbles below ESP and perturbs data both
sides read after it (the resource's period, the buffer's start, the reload word 0x00FD3AFC that sends the accessors
to their slow paths, the counter).

Both sides run on the same restored state; the final GPRs, lazy flags, counter, x87 top/compare/control word/masks,
the live x87 values and integer shadows bit for bit, MMX, SSE, every guest byte but the stack below the final ESP and the event
sequences must be equal. Only physical window position, inactive cells, tags, C1 and sticky exceptions are
excluded. Scenarios: the effect object live, missing (built, or the allocator failing) or flagged;
the cast giving the effect, another object or null; the transform copied with and without overlap; previous
instances or none; smart pointers resolved, unresolved with the object loaded, looked up again (to the same, another
or no object, a failing cast) or empty, with the reload words set; the scene time before, at and after the start and
beyond 2^31 of it; time scales and offsets including NaN, infinities and huge values; the buffer missing or flagged
(rebuilt, still missing or still flagged); t below 0, 0, NaN; the period 0, -0, NaN, infinite, negative, tiny (the
int conversion overflowing) or giving 1..150 spawns; count limits 0, positive, negative, overridden by fx+0x60;
buffer starts before, at and after the spawn times; all control words (the masks-0 paths) and inconsistent masks;
the x87 window at its recentring edges; hand-overs at every edge offset. Mutants of the kernel must fail.

Also: every branch of the kernel reached (a copy with a counter at each of 43 marked statements, which must pass the
same comparison), the router file native-spawn-original, the live switch native-spawn-live, the check mode ('2': no
difference for the exact kernel, differences for a mutant), the early hand-over poke (a write to g_backedges between
two synchronisation points is kept; a kernel that overwrites it is caught), and the kernel built for the phone
(aarch64, the host flags, -Werror) for both the ToE and the legacy branch. `probe.exe bench=SEED [ROUNDS]` times
one call of each side (indicative only: x64, the stubs' work included); `probe.exe info=SEED` prints a case.

Heroes V 1.6 and Hammers of Fate 2.1 (ParticleSpawnVanillaTest, ParticleSpawnHofTest): their update 0x00BCC170 /
0x009B9010 is another compilation of ToE's (tools/particle_spawn_map.py proves the map and pins the regions where
the code differs; its --check also holds the contracts to that proof). The oracle is their own production code
(override_source after configure_edition, their bodies' digests pinned), the kernel particle_spawn_native.c as their
engines compile it (adapt_host_source: the contract's addresses, HOMM5_LEGACY_UI and its branches), the probe this
one with every address mapped by the proof and the guest regions on the edition's pages. Same contract, fewer
cases; the legacy branches' statements reached, mutants of them and of the common code rejected, the adapted
kernels built for the phone with -Werror.
"""
import hashlib
import json
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile
import unittest

from test_mmx_packed import CLANG, command, environment, pc_header
from test_static_tls import ROOT

sys.path.insert(0, str(ROOT / "tools"))
import particle_spawn_map as spawn_map  # noqa: E402
from editions import generated_root, protocol_root  # noqa: E402
from port_patches import _layout_blocks, adapt_host_source, legacy_ui_branch, load_contract  # noqa: E402

HERE = ROOT / "build/tests/particle-spawn-native"
SOURCE = ROOT / "android/host/particle_spawn_native.c"
UNITS = {
    "toe": {"game_0549.c": ["00B10030", "00B0FF00", "00B0FEA0", "00B10630"], "game_0067.c": ["004B7AA0"],
            "game_0661.c": ["00C7E2F0"], "game_0010.c": ["004201A0"], "game_0134.c": ["00585490"]},
    # the same roles (no push_back of the instances: 1.6/2.1 inline it)
    "vanilla": {"game_0635.c": ["00BCC170", "00BCC070", "00BCC010", "00BCC770"], "game_0425.c": ["0093B380", "0093B400"],
                "game_0372.c": ["008798D0"]},
    "hof": {"game_0469.c": ["009B9010", "009B8F10", "009B8EB0", "009B9610"], "game_0046.c": ["004872A0", "004874A0"],
            "game_0084.c": ["004F33C0"]},
}
# SHA-256/64 of the current production bodies, including lean x87 transforms.
# The kernel header lists the older nonlean transform's digests. Reproducing
# those transforms recovers all previous pins; only these three updates change.
PINS = {
    "toe": {"00B10030": "8d9a4597d05be566", "00B0FF00": "5ab3ce4497b2be7c", "00B0FEA0": "1678d7615620640a",
            "004B7AA0": "8dc7459fa8f6d8a5", "00C7E2F0": "4d23ff67685b37b4", "004201A0": "92cd8235a73404b0",
            "00B10630": "5ee4708e2155a59a", "00585490": "d038a864361c6761"},
    "vanilla": {"00BCC170": "b172ac6a4dc1cf1f", "00BCC070": "50899808e2476bca", "00BCC010": "e649db26a8c8b350",
                "00BCC770": "68ae0c0f877135f4", "0093B380": "5414c1c399991f88", "0093B400": "098c1ca0bf787830",
                "008798D0": "e2074dda515dc484"},
    "hof": {"009B9010": "0b159625ba26c94d", "009B8F10": "3f86ea6434ebe139", "009B8EB0": "0405979ccde07ee3",
            "009B9610": "b5cd4d4e253d79fb", "004872A0": "b9935a656858c495", "004874A0": "ea80feb4b2d862e4",
            "004F33C0": "05e658dca75a7b00"},
}
CASES = 12000
LEGACY_CASES = 6000


def here(edition="toe"):
    return HERE if edition == "toe" else ROOT / f"build/tests/particle-spawn-native-{edition}"


_maps = {}


def address_map(edition):
    """ToE -> edition, tools/particle_spawn_map.py's proof ({} for ToE)."""
    if edition == "toe":
        return {}
    if edition not in _maps:
        _maps[edition] = spawn_map.prove(edition)["map"]
    return _maps[edition]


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
bodies = {}
for unit, addresses in spec["units"].items():
    prepared, _ = builder.override_source(generated_root(spec["edition"]) / "game-x86" / unit, local_xmm=True)
    text = prepared.read_bytes().replace(b"\r\n", b"\n").decode("utf-8")
    for address in addresses:
        start = text.index("void sub_" + address + "(void) {")
        end = text.index("\n}\n", start) + 3
        bodies[address] = text[start:end]
print(json.dumps({"bodies": bodies, "defines": defines}))
'''


def generated_digest(edition="toe"):
    digest = hashlib.sha256()
    for unit in UNITS[edition]:
        digest.update((generated_root(edition) / "game-x86" / unit).read_bytes())
    for path in ("tools/build_android.py", "tools/protocol_transform.py", "tools/x87_locals.py", "tools/native_routes.py",
                 "tools/port_patches.py", "tools/fpu_cache.py", "tools/index_region.py", "android/runtime/recomp_types.h"):
        if (ROOT / path).is_file():
            digest.update((ROOT / path).read_bytes())
    for path in (protocol_root(edition) / "summary.json", protocol_root(edition) / "x87.json"):
        if path.is_file():
            digest.update(path.read_bytes())
    contract = load_contract(edition)        # what override_source takes from the edition's contract
    digest.update(json.dumps([contract["generated_patches"], contract.get("optimizations"), contract["addresses"]],
                             sort_keys=True).encode())
    return digest.hexdigest()


def production(edition="toe"):
    folder = here(edition)
    cache = folder / "production.json"
    key = hashlib.sha256((json.dumps([edition, UNITS[edition]], sort_keys=True) + EXTRACT).encode()).hexdigest()
    current = generated_digest(edition)
    if cache.is_file():
        stored = json.loads(cache.read_text(encoding="utf-8"))
        if stored.get("key") == key and stored.get("generated") == current:
            return stored["production"]
    folder.mkdir(parents=True, exist_ok=True)
    spec = {"units": UNITS[edition], "output": str(folder / "prepared"), "edition": edition}
    done = subprocess.run([sys.executable, "-X", "utf8", "-B", "-c", EXTRACT], cwd=ROOT, input=json.dumps(spec),
                          capture_output=True, text=True, encoding="utf-8", timeout=1800)
    if done.returncode:
        raise AssertionError(done.stdout + done.stderr)
    result = json.loads(done.stdout)
    cache.write_text(json.dumps({"key": key, "generated": current, "production": result}), encoding="utf-8")
    return result


ADDRESS = re.compile(r"(0x|sub_)([0-9A-Fa-f]{8})(?![0-9A-Fa-f])")
# 8-digit literals of the probe inside ToE's image range that are no addresses the code reads: the animator's
# vtable (only stored), the test's own arena.
PROBE_NOT_MAPPED = {"00E7B074", "01100000"}
# The guest data both sides touch (ToE address, bytes): the probe's image regions are their 4 KiB pages.
PROBE_DATA = (("00E0A7E4", 8), ("00E0BE10", 4), ("00E155AC", 4), ("00FD3AFC", 4), ("01025CF8", 4))
TOE_REGIONS = ("{0x00E0A000u, 0x00E0C000u}, {0x00E15000u, 0x00E16000u}, {0x00FD3000u, 0x00FD4000u}, "
               "{0x01025000u, 0x01026000u},")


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


def probe_text(edition):
    """The probe for an edition: every address the proof maps, then the edition's image regions."""
    mapping = address_map(edition)
    text = PROBE
    if mapping:
        text = ADDRESS.sub(lambda m: m[1] + mapping.get(m[2].upper(), m[2]), text)
        left = {m[2].upper() for m in ADDRESS.finditer(text) if 0x00400000 <= int(m[2], 16) < 0x01200000} - set(mapping.values())
        assert left <= PROBE_NOT_MAPPED, sorted(left - PROBE_NOT_MAPPED)
    return text.replace("/*IMAGE_REGIONS*/", image_regions(edition), 1)


def kernel_text(edition, source=None):
    """particle_spawn_native.c (or a mutant of it) as the edition's engine compiles it: tools/port_patches.py's
    adapt_host_source on text (test_kernel_is_the_engines_adaptation checks it is the same)."""
    text = (source if source is not None else SOURCE.read_text(encoding="utf-8")).replace("\r\n", "\n")
    if edition == "toe":
        return text
    data = load_contract(edition)
    required = set(data["reference_addresses"].get(spawn_map.KERNEL_RELATIVE, ()))
    raw, replacements = _layout_blocks(legacy_ui_branch(text.encode("utf-8"), True), data, spawn_map.KERNEL_RELATIVE,
                                       edition)

    def mapped(match):
        address = match[2].decode().upper()
        return match[1] + data["addresses"][address].encode() if address in required and address in data["addresses"] else match[0]

    raw = re.sub(rb"(0x|sub_)([0-9A-Fa-f]{8})(?![0-9A-Fa-f])", mapped, raw)
    for marker, after in replacements:
        raw = raw.replace(marker, after)
    return raw.decode("utf-8")


HARNESS_H = r'''#ifndef SPAWN_HARNESS_H
#define SPAWN_HARNESS_H
#include <stdint.h>
extern uint8_t memory[];
#define VOID_GUEST_BASE ((uintptr_t)memory)
#define RECOMP_YIELD_EVERY 5u
#include "recomp_types.h"
#endif
'''

HOST_H = r'''#include "harness.h"
typedef void (*void_fn)(void);
void void_dispatch_add(uint32_t va, void_fn fn);
const char *void_data_dir(void);
void void_log(const char *format, ...);
uint64_t void_perf_now_ns(void);
#define ADDR(va) (VOID_GUEST_BASE + (uintptr_t)(va))
'''

ORACLE_PREFIX = r'''#define RECOMP_GENERATED_CODE
#define RECOMP_LOCAL_REGS
#define RECOMP_PLAIN_MEMORY
#include "harness.h"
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

enum { MEMORY_BYTES = 0x1200000, MAX_EVENTS = 20000 };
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
uint32_t g_fs_base;                    /* no owner thread here: every growth and delete stays a guest call */
void (*recomp_yield_hook)(void);

/* ------------------------------------------------------------ the layout */
enum {
    LOW = 0x0, LOW_END = 0x1000,                  /* a null effect object writes its fields here */
    SELF = 0x1100000, FX = 0x1100200, FX2 = 0x1100400, TIMESRC = 0x1100600, XFORM = 0x1100700,
    RES = 0x1100800, RES2 = 0x1100900, PART = 0x1100A00, PART2 = 0x1100B00, EMITTER = 0x1100C00,
    BUFFER = 0x1100D00, BUFFER2 = 0x1100E00, VT_EMITTER = 0x1100F00, OBJECTS_END = 0x1101000,
    ARENA = 0x1120000, ARENA_END = 0x1140000, STACK_LOW = 0x11E0000, ENTRY = 0x11F8000, STACK_TOP = 0x1200000,
    VA_REBUILD = 0x7FF00010,
};
#define P_RELOAD_RES  0x00FD3AFCu
#define P_RELOAD_PART 0x01025CF8u
#define T_EFFECT      0x00F745CCu

static const struct { uint32_t start, end; } regions[] = {   /* the edition's image pages: image_regions() */
    {LOW, LOW_END}, /*IMAGE_REGIONS*/ {SELF, OBJECTS_END}, {ARENA, ARENA_END}, {STACK_LOW, STACK_TOP},
};
enum { REGIONS = sizeof regions / sizeof regions[0] };
static size_t region_bytes(void) { size_t n = 0; for (unsigned r = 0; r < REGIONS; r++) n += regions[r].end - regions[r].start; return n; }
static void save_regions(uint8_t *to) { for (unsigned r = 0; r < REGIONS; r++) { memcpy(to, memory + regions[r].start, regions[r].end - regions[r].start); to += regions[r].end - regions[r].start; } }
static void load_regions(const uint8_t *from) { for (unsigned r = 0; r < REGIONS; r++) { memcpy(memory + regions[r].start, from, regions[r].end - regions[r].start); from += regions[r].end - regions[r].start; } }

static float f32b(uint32_t bits) { float f; memcpy(&f, &bits, 4); return f; }
static uint64_t hash_words(uint64_t h, uint32_t start, uint32_t end)
{
    for (uint32_t a = start; a + 4 <= end; a += 4) { uint32_t w; memcpy(&w, memory + a, 4); h = (h ^ w) * 0x100000001B3ull; }
    return h;
}

/* -------------------------------------------------------------- events */
typedef struct event {
    uint32_t kind, regs[8], backedges, flags[4], ret, cw;
    int32_t fp_cmp, fp_top, fp_sp;
    double live[8]; int64_t live_i64[8];
    uint64_t masks[2], mm[8], digest, window;
    uint32_t args[6], data[8];
} event;
static event log_events[MAX_EVENTS];
static unsigned events, yields, stub_calls, case_number;
static uint32_t arena_top, cast_fx, last_effect;
static int alloc_fails, cast_policy, rebuild_policy, yield_policy, scramble_policy, check_run;
static uint32_t grow_extra, grow_edges;
int logs, original_calls;
static uint64_t fake_now;
static int benchmarking;
unsigned test_yields;                  /* hand-overs so far (the coverage build reads it) */

static uint64_t digest_now(void)
{
    uint64_t h = 0xCBF29CE484222325ull;
    h = hash_words(h, SELF, OBJECTS_END);
    h = hash_words(h, ARENA, arena_top);
    h = hash_words(h, LOW, 0x200u);
    h = hash_words(h, P_RELOAD_RES, P_RELOAD_RES + 4u);
    h = hash_words(h, P_RELOAD_PART, P_RELOAD_PART + 4u);
    h = hash_words(h, ENTRY + 4u, ENTRY + 0x40u);
    return h;
}
/* Live x87 values only; physical position and inactive cells are not outputs. */
static uint64_t window_now(void)
{
    uint64_t h = 0x84222325CBF29CE4ull;
    int lo = g_fp_sp, hi = g_fp_sp + (g_fp_top > 0 ? g_fp_top : 0);
    for (int i = lo; i < hi; i++) {
        uint64_t b; memcpy(&b, &g_st_win[i], 8);
        h = (h ^ b) * 0x100000001B3ull;
        h = (h ^ (uint64_t)g_st_i64_win[i]) * 0x100000001B3ull;
    }
    return h;
}
static event *record(uint32_t kind, unsigned nargs)
{
    if (benchmarking) {
        static event scratch;
        scratch.kind = kind;
        for (unsigned i = 0; i < nargs && i < 6; i++) scratch.args[i] = MEM32(g_esp + 4u + 4u * i);
        ++stub_calls;
        return &scratch;
    }
    if (events >= MAX_EVENTS) {
        fprintf(stderr, "DIFFERENTIAL FAIL runaway events (case %u), the last kinds", case_number);
        for (unsigned i = MAX_EVENTS - 12; i < MAX_EVENTS; i++) fprintf(stderr, " %u", log_events[i].kind);
        fprintf(stderr, "\n");
        exit(2);
    }
    event *e = &log_events[events++];
    memset(e, 0, sizeof *e);
    e->kind = kind;
    const uint32_t regs[8] = {g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi};
    memcpy(e->regs, regs, sizeof regs);
    e->backedges = g_backedges;
    e->flags[0] = g_flag_k; e->flags[1] = g_flag_a; e->flags[2] = g_flag_b; e->flags[3] = g_flag_cf;
    e->ret = kind == 15 ? 0 : MEM32(g_esp);
    e->cw = g_fpu_cw; e->fp_cmp = void_fpu_cmp; e->fp_top = g_fp_top;
    for (int i = 0; i < g_fp_top && i < 8; i++) { e->live[i] = g_st[i]; e->live_i64[i] = g_st_i64[i]; }
    e->masks[0] = g_fp_round_mask; e->masks[1] = g_fp_store_mask;
    memcpy(e->mm, g_mm, sizeof e->mm);
    for (unsigned i = 0; i < nargs && i < 6; i++) e->args[i] = MEM32(g_esp + 4u + 4u * i);
    e->digest = digest_now();
    e->window = window_now();
    ++stub_calls;
    return e;
}
/* what a callee leaves in the volatile registers and flags; some leave the callee-saved globals changed (non-ABI) */
static void junk(uint32_t tag)
{
    g_ecx = 0x13572468u ^ tag ^ stub_calls; g_edx = 0x2468ACE0u + tag;
    g_flag_k = FK_ADD; g_flag_a = tag; g_flag_b = stub_calls; g_flag_cf = tag & 1u;
    if (scramble_policy & 1) g_esi = 0x51000000u ^ stub_calls;
    if (scramble_policy & 2) g_edi = 0x5D000000u ^ tag;
    if (scramble_policy & 4) g_ebp = 0x5B000000u + stub_calls;
    if (scramble_policy & 8) g_ebx = 0x5E000000u + tag;
}
static uint32_t arena_alloc(uint32_t bytes)
{
    uint32_t p = (arena_top + 15u) & ~15u;
    if (bytes > 0x10000u || (uint64_t)p + bytes + 16u > ARENA_END) { fprintf(stderr, "DIFFERENTIAL FAIL arena %u\n", bytes); exit(2); }
    arena_top = p + bytes + 16u;
    for (uint32_t i = 0; i < bytes; i += 4) MEM32(p + i) = 0xA5A50000u ^ i ^ (stub_calls << 20);
    return p;
}

/* ------------------------------------------------------- guest callees */
void sub_00D119FC(void)            /* __RTDynamicCast (object, 0, source, target, 0), cdecl */
{
    event *e = record(1, 5);
    const uint32_t object = e->args[0], target = e->args[3];
    uint32_t result;
    if (target == T_EFFECT) result = last_effect = object == FX ? cast_fx : object;
    else result = cast_policy || object == FX2 ? 0 : object;   /* the reloaded resource or particle (FX2: another type) */
    g_eax = result; junk(1); g_esp += 4;
}
void sub_00879240(void)            /* operator delete (pointer), cdecl */
{
    record(2, 1);
    g_eax = 0x77AA55CCu ^ stub_calls; junk(2); g_esp += 4;
}
static void grow(uint32_t kind, uint32_t element)   /* vector growth (where, &value, 1, 1), thiscall, RET 0x10 */
{
    event *e = record(kind, 4);
    const uint32_t v = g_ecx, where = e->args[0], value = e->args[1];
    const uint32_t b = MEM32(v), end = MEM32(v + 4), cap = MEM32(v + 8);
    e->data[0] = b; e->data[1] = end; e->data[2] = cap;
    for (uint32_t i = 0; i < element / 4u; i++) e->data[3 + i] = MEM32(value + 4u * i);
    if (where != end || e->args[2] != 1u || e->args[3] != 1u || end < b || (end - b) % element || end - b > 0x8000u) {
        fprintf(stderr, "DIFFERENTIAL FAIL growth %u: %08x %08x..%08x %u %u\n", kind, where, b, end, e->args[2], e->args[3]);
        exit(2);
    }
    const uint32_t size = (end - b) / element, n = size + (size > 1u ? size : 1u) + grow_extra;
    const uint32_t nb = arena_alloc(n * element);
    if (end > b) memmove(memory + nb, memory + b, end - b);
    if (kind == 4) { float f = (float)(int32_t)MEM32(value); memcpy(memory + nb + (end - b), &f, 4); }
    else memmove(memory + nb + (end - b), memory + value, element);
    MEM32(v) = nb; MEM32(v + 4) = nb + (end - b) + element; MEM32(v + 8) = nb + n * element;
    g_eax = 0x01u; junk(kind); g_backedges += grow_edges; g_esp += 20;
}
void sub_0041FD50(void) { grow(3, 4u); }
void sub_00B10580(void) { grow(4, 4u); }
void sub_009AB870(void) { grow(5, 12u); }
void sub_009B0F80(void)            /* the resource reloaded, thiscall (handle at object+0xC) */
{
    event *e = record(6, 0);
    e->data[0] = MEM32(g_ecx);
    MEM32(g_ecx + 8) += 1;
    junk(6); g_esp += 4;
}
void sub_009B0F60(void)            /* the current object of a handle, thiscall */
{
    event *e = record(7, 0);
    g_eax = MEM32(g_ecx + 0x14);
    e->data[0] = g_eax;
    junk(7); g_esp += 4;
}
void sub_008C6150(void) { event *e = record(8, 0); e->data[0] = MEM32(g_ecx + 8); junk(8); g_esp += 4; }
void sub_008C61D0(void) { event *e = record(9, 1); e->data[0] = MEM32(g_ecx + 4); junk(9); g_esp += 8; }
void sub_00878FD0(void)            /* the effect's allocator (bytes), cdecl */
{
    event *e = record(10, 1);
    g_eax = alloc_fails ? 0 : arena_alloc(e->args[0] < 0x200u ? 0x200u : e->args[0]);
    junk(10); g_esp += 4;
}
void sub_00B109B0(void)            /* the effect's constructor (resource+0xB0 or 0), thiscall, RET 4 */
{
    event *e = record(11, 1);
    const uint32_t self = g_ecx;
    for (uint32_t a = 0; a < 0x200u; a += 4) MEM32(self + a) = 0;
    MEM32(self) = 0x00E7B09Cu; MEM32(self + 0x60) = 0xFFFFFFFFu; MEM32(self + 0x40) = e->args[0];
    MEMF(self + 0x70) = 1.0f; MEMF(self + 0x84) = 2.0f;
    g_eax = self; junk(11); g_esp += 8;
}
void sub_00475280(void)            /* a 16-byte assignment (source), thiscall, RET 4 */
{
    event *e = record(12, 1);
    for (uint32_t i = 0; i < 4; i++) MEM32(g_ecx + 4u * i) = MEM32(e->args[0] + 4u * i) ^ 0x1u;
    junk(12); g_esp += 8;
}
void sub_00B10670(void)            /* an 8-byte assignment (source), thiscall, RET 4 */
{
    event *e = record(13, 1);
    MEM32(g_ecx) = MEM32(e->args[0]); MEM32(g_ecx + 4) = MEM32(e->args[0] + 4);
    junk(13); g_esp += 8;
}
static void emitter_rebuild(void)  /* the emitter's slot 8 (the particle buffer), thiscall, RET */
{
    event *e = record(14, 0);
    const uint32_t emitter = g_ecx, buffer = MEM32(emitter + 0x14);
    e->data[0] = buffer;
    if (rebuild_policy == 0) { MEM32(emitter + 0x14) = BUFFER2; MEM32(BUFFER2 + 4) &= 0x7FFFFFFFu; }
    else if (rebuild_policy == 1) MEM32(emitter + 0x14) = 0;
    else if (rebuild_policy == 2) { if (buffer) MEM32(buffer + 4) &= 0x7FFFFFFFu; else MEM32(emitter + 0x14) = BUFFER; }
    g_eax = 0x0BADC0DEu; junk(14); g_backedges += 2; g_esp += 4;
}
recomp_func_t void_resolve(uint32_t va)
{
    if (va == VA_REBUILD) return emitter_rebuild;
    fprintf(stderr, "DIFFERENTIAL FAIL unresolved %08x\n", va);
    exit(2);
}

/* the hand-over: all eight registers, then the stack below ESP scribbled and data both sides read perturbed */
static void test_yield(void)
{
    event *e = record(15, 0);
    e->data[0] = yields;
    ++yields;
    ++test_yields;
    for (uint32_t a = g_esp - 0x100u; a < g_esp; a += 4) MEM32(a) = 0xEEEE0000u ^ a ^ yields;
    if (yield_policy & 1) MEMF(RES + 0x74) = MEMF(RES + 0x74) * 1.5f + 0.25f;
    if ((yield_policy & 2) && MEM32(EMITTER + 0x14)) MEMF(MEM32(EMITTER + 0x14) + 0x14) -= 1.0f;
    if (yield_policy & 4) MEM32(P_RELOAD_RES) ^= 1u;
    if (yield_policy & 8) g_backedges = RECOMP_YIELD_EVERY - 2u;
}

/* an early hand-over asked for between two synchronisation points (the poke test's kernel calls this at each edge) */
static unsigned poke_countdown, poke_at;
static int poked;
void test_async_poke(void)
{
    if (poke_countdown && !--poke_countdown) { g_backedges = 0xFFFFu; poked = 1; poke_at = events; }
}

/* the branch counters of the kernel's coverage build (the test inserts ps_cov(n) calls) */
static unsigned coverage[64];
void ps_cov(int k) { coverage[k & 63]++; }
/* the production bodies: the update renamed */
void oracle_00B10030(void);
void sub_00B10030(void) { ++original_calls; oracle_00B10030(); }

/* the kernel's host */
static void (*hook)(void);
static int log_to_stdout;
static unsigned mismatch_logs;
void void_dispatch_add(uint32_t va, void (*fn)(void))
{
    if (va == 0x00B10030u) { hook = fn; return; }
    fprintf(stderr, "DIFFERENTIAL FAIL dispatch write %08x\n", va);
    exit(2);
}
const char *void_data_dir(void) { return "."; }
void void_log(const char *format, ...)
{
    ++logs;
    if (strstr(format, "check mismatch")) ++mismatch_logs;
    if (log_to_stdout) { va_list a; va_start(a, format); vprintf(format, a); va_end(a); printf("\n"); }
}
uint64_t void_perf_now_ns(void) { return fake_now; }
void void_particle_spawn_native_init(void);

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
static float special(void)         /* the case's NaN or infinity, else a huge value */
{
    if (value_class == 1) return f32b(nan_bits);
    if (value_class == 2) return (rnd() & 1) ? INFINITY : -INFINITY;
    return (rnd() & 1) ? 3e38f : -3e38f;
}
static const uint16_t control_words[] = {0x0C7F, 0x0C7F, 0x0C7F, 0x027F, 0x007F, 0x0E7F, 0x047F, 0x087F, 0x037F, 0x0F7F};
static const uint32_t nan_patterns[] = {0x7FC00000u, 0xFFC00000u, 0x7FC12345u, 0x7FA00000u, 0xFFE00001u};
static int smart_states[3];

/* a smart pointer {object, resolved byte} in one of the states the accessors handle */
static void smart(uint32_t at, uint32_t object, uint32_t state)
{
    MEM32(at) = object; MEM8(at + 4) = 1; MEM8(at + 5) = 0xAB; MEM8(at + 6) = 0xCD; MEM8(at + 7) = 0xEF;
    if (state == 1) { MEM8(at + 4) = 0; MEM8(object + 0x2C) = 1; }           /* not resolved, the object loaded */
    else if (state == 2) { MEM8(at + 4) = 0; MEM8(object + 0x2C) = 0; }      /* not resolved: looked up again */
    else if (state == 3) { MEM32(at) = 0; MEM8(at + 4) = (uint8_t)pick(2); } /* none */
}
static uint32_t smart_state(void) { uint32_t r = pick(20); return r < 15 ? 0 : r < 17 ? 1 : r < 19 ? 2 : 3; }
static void resource(uint32_t r, uint32_t target, float scale, float offset, float period, int32_t limit)
{
    for (uint32_t a = r; a < r + 0x100u; a += 4) MEM32(a) = 0x4E000000u ^ a;
    MEM32(r + 8) = pick(4) == 0 ? 1u : 3u + pick(3);         /* 1: released when a reload replaces it */
    MEM32(r + 0x20) = target;
    MEM8(r + 0x2C) = (uint8_t)pick(2);
    MEM32(r + 0x68) = rnd();
    MEMF(r + 0x6C) = scale; MEMF(r + 0x70) = offset; MEMF(r + 0x74) = period; MEM32(r + 0x78) = (uint32_t)limit;
    MEM32(r + 0x7C) = rnd(); MEM32(r + 0x80) = rnd(); MEM32(r + 0xB0) = rnd();
}
static void particle(uint32_t p, uint32_t target)
{
    for (uint32_t a = p; a < p + 0x100u; a += 4) MEM32(a) = 0x50000000u ^ a;
    MEM32(p + 8) = pick(4) == 0 ? 1u : 2u + pick(3);
    MEM32(p + 0x20) = target;
    MEM8(p + 0x2C) = (uint8_t)pick(2);
    MEMF(p + 0x40) = pick(3) ? (float[]){0.0f, 16.0f, 64.0f, 3.5f}[pick(4)] : value(100.0f);
    MEMF(p + 0x44) = pick(3) ? (float[]){0.0f, 16.0f, 32.0f, 1.25f}[pick(4)] : value(100.0f);
}
static void effect(uint32_t e, int flagged, int32_t override)
{
    for (uint32_t a = e; a < e + 0x200u; a += 4) MEM32(a) = 0xFE000000u ^ a;
    MEM32(e) = 0x00E7B09Cu;
    MEM32(e + 4) = flagged ? (pick(2) ? 0x80000001u : 0x80000003u) : 3u;   /* byte +7 bit 7: flagged; 1: released */
    MEM32(e + 0x60) = (uint32_t)override;
    if (pick(4)) {                                           /* the previous frame's instances */
        uint32_t n = pick(9), extra = pick(3), b = arena_alloc(12u * (n + extra) + 12u);
        for (uint32_t i = 0; i < 3u * n; i++) MEM32(b + 4u * i) = rnd();
        MEM32(e + 0xA4) = b; MEM32(e + 0xA8) = b + 12u * n; MEM32(e + 0xAC) = b + 12u * (n + extra);
    } else {
        MEM32(e + 0xA4) = 0; MEM32(e + 0xA8) = 0; MEM32(e + 0xAC) = 0;
    }
}
static int expect_early;

static void setup(uint32_t seed)
{
    rng = seed * 0x9E3779B9u + 0x7F4A7C15u; if (!rng) rng = 1;
    for (unsigned i = 0; i < 4; i++) rnd();
    value_class = seed % 9u == 4 ? 1 : seed % 9u == 7 ? 2 : 0;
    nan_bits = nan_patterns[pick(5)];
    memset(memory + LOW, 0, LOW_END - LOW);
    memset(memory + SELF, 0xCD, OBJECTS_END - SELF);
    memset(memory + ARENA, 0xCD, ARENA_END - ARENA);
    memset(memory + STACK_LOW, 0xCD, STACK_TOP - STACK_LOW);
    arena_top = ARENA; stub_calls = 0; events = 0; yields = 0;
    MEM32(P_RELOAD_RES) = pick(12) == 0 ? 1u + pick(3) : 0;
    MEM32(P_RELOAD_PART) = pick(12) == 0 ? 1u : 0;

    /* the time: the scene's against the animator's start, the resource's scale and offset */
    const uint32_t start = pick(4) == 0 ? rnd() : pick(1000000);
    const uint32_t r = pick(40);
    const uint32_t diff = r == 0 ? 0x80000000u + pick(0x7FFFFFFFu) : r < 4 ? 0 : r < 8 ? pick(100) : pick(40000);
    uint32_t now = start + diff;
    if (pick(14) == 0) now = start - 1u - pick(1000);
    float scale = pick(4) ? 1.0f : (float[]){0.5f, 2.0f, 0.001f, 1000.0f}[pick(4)];
    if (pick(16) == 0) scale = value(4.0f);
    if (pick(40) == 0) scale = special();
    float offset = pick(3) ? 0.0f : finite(-5.0f, 5.0f);
    if (pick(30) == 0) offset = value(100.0f);
    const double t = (double)(now - start) * scale * 0.001 - (double)offset * scale;

    /* the period, the limits */
    float period;
    const uint32_t pr = pick(16);
    if (pr < 4) period = 0.0f;
    else if (pr == 4) period = -0.0f;
    else if (pr == 5) period = value(2.0f);
    else if (pr == 6) period = special();
    else if (pr == 7) period = 1e-9f;                        /* t / period beyond int32 */
    else {
        const double k = 0.6 + pick(40) + finite(0.0f, 1.0f);
        period = t > 0 && t < 1e30 ? (float)(t / k) : finite(0.05f, 3.0f);
        if (pick(6) == 0) period = (float[]){0.1f, 0.25f, 0.5f, 1.0f, 2.5f, 33.0f}[pick(6)];
    }
    int32_t limit = pick(3) == 0 ? 0 : (int32_t)(1 + pick(64));
    if (pick(30) == 0) limit = -1 - (int32_t)pick(3);
    int32_t override = pick(3) ? -1 : pick(2) ? 0 : (int32_t)(1 + pick(32));
    const double q = period > 0 ? t / period : 0;
    if (q > 150.0 && q < 3e9) {                              /* many spawns: limited whichever limit applies */
        if (limit == 0 || limit > 150) limit = 1 + (int32_t)pick(100);
        if (override == 0 || override > 150) override = -1;
    }

    /* the animator */
    memset(memory + SELF, 0, 0x100);
    MEM32(SELF) = 0x00E7B074u;
    const uint32_t fs = pick(24);
    MEM32(SELF + 0x14) = fs == 0 ? 0 : FX;
    effect(FX, fs == 1, override);
    effect(FX2, 0, override);
    MEM32(LOW + 0x60) = (uint32_t)override;                  /* a null effect object reads its limit here */
    alloc_fails = pick(4) == 0;
    cast_fx = pick(30) == 0 ? 0 : pick(10) == 0 ? FX2 : FX;
    cast_policy = pick(25) == 0;
    MEM32(SELF + 0x18) = start;
    MEM32(SELF + 0x24) = TIMESRC;
    MEM32(TIMESRC + 0x14) = now;
    MEM32(SELF + 0x2C) = pick(30) == 0 ? FX + 0x64u - 0x14u - 4u * (1u + pick(4)) : XFORM;   /* an overlapping copy */
    for (uint32_t i = 0; i < 16; i++) MEMF(XFORM + 0x14u + 4u * i) = value(10.0f);
    MEM32(SELF + 0x34) = EMITTER;
    MEM32(SELF + 0x3C) = rnd(); MEM32(SELF + 0x40) = rnd(); MEM32(SELF + 0x44) = rnd();
    MEM32(SELF + 0x48) = rnd(); MEM32(SELF + 0x4C) = rnd();
    MEM8(SELF + 0x4D) = pick(2) ? 0 : (uint8_t)rnd();

    /* the resource, its reloaded version, the particles */
    const uint32_t res_target = pick(3) == 0 ? RES2 : pick(4) == 0 ? 0 : RES;
    resource(RES, res_target, scale, offset, period, limit);
    /* RES2 reloads to itself or (a reload chain ending in a failed cast) to FX2; not in the check mode, whose second
       run would read the smart pointer the first run's chain left null */
    resource(RES2, pick(3) == 0 && !check_run ? FX2 : RES2, pick(2) ? scale : scale * 2.0f, offset,
             period > 0 ? period * 1.25f : period, limit);
    particle(PART, pick(3) == 0 ? PART2 : pick(4) == 0 ? 0 : PART);
    particle(PART2, PART2);
    smart_states[0] = smart_state(); smart_states[1] = smart_state(); smart_states[2] = smart_state();
    if (smart_states[0] == 3 && pick(3)) smart_states[0] = 0;
    smart(SELF + 0x1C, RES, (uint32_t)smart_states[0]);
    smart(RES + 0x44, PART, (uint32_t)smart_states[1]);
    smart(RES2 + 0x44, pick(2) ? PART : PART2, (uint32_t)smart_states[2]);

    /* the emitter and its particle buffers */
    float bstart;
    const uint32_t br = pick(10);
    if (br < 3) bstart = (float)(t + 1000.0);
    else if (br < 5) bstart = (float)(t - (period > 0 ? (double)period * pick(5) : 1.0));
    else if (br == 5) bstart = (float)t;
    else if (br == 6) bstart = finite(-10.0f, 10.0f);
    else if (br == 7) bstart = value(50.0f);
    else bstart = (float)(t + finite(-2.0f, 2.0f));
    const float bscale = pick(3) ? (float[]){1.0f, 0.5f, 60.0f, 1000.0f}[pick(4)] : value(10.0f);
    for (uint32_t a = EMITTER; a < VT_EMITTER + 0x40u; a += 4) MEM32(a) = 0x3C000000u ^ a;
    MEM32(EMITTER) = VT_EMITTER;
    MEM32(VT_EMITTER + 0x20) = VA_REBUILD;
    const uint32_t er = pick(16);
    MEM32(EMITTER + 0x14) = er == 0 ? 0 : BUFFER;
    MEM32(BUFFER + 4) = er == 1 ? 0x80000001u : 0x00000001u;
    MEMF(BUFFER + 0x14) = bstart; MEMF(BUFFER + 0x18) = bscale;
    MEM32(BUFFER2 + 4) = 0x80000002u; MEMF(BUFFER2 + 0x14) = bstart + 0.5f; MEMF(BUFFER2 + 0x18) = bscale * 2.0f;
    rebuild_policy = (int)pick(4);
    expect_early = now < start;

    /* the machine */
    g_eax = rnd(); g_ecx = SELF; g_edx = rnd(); g_ebx = rnd(); g_esp = ENTRY; g_ebp = rnd(); g_esi = rnd(); g_edi = rnd();
    MEM32(ENTRY) = RECOMP_RETADDR;
    for (uint32_t i = 1; i < 16; i++) MEM32(ENTRY + 4u * i) = 0x5EED0000u ^ seed ^ i;
    g_flag_k = FK_CMP; g_flag_a = rnd(); g_flag_b = rnd(); g_flag_cf = rnd() & 1u;
    g_backedges = pick(8) == 0 ? RECOMP_YIELD_EVERY + pick(3) : pick(RECOMP_YIELD_EVERY);
    g_cur_func = 0x11998877u; g_enter_idx = 0;
    g_fp_sp = (int[]){120, 120, 120, 8, 248, 9, 60}[pick(7)];
    for (unsigned i = 0; i < RECOMP_X87_SLOTS; i++) { g_st_win[i] = (double)i + 0.125; g_st_i64_win[i] = 0x7000000000000000ll + i; }
    for (unsigned i = 0; i < 8; i++) g_mm[i] = ((uint64_t)rnd() << 32) | rnd();
    for (unsigned i = 0; i < 32; i++) ((uint32_t *)g_xmm)[i] = rnd();
    g_mxcsr = 0x1F80; g_fp_top = (int)pick(5) - 1; void_fpu_cmp = pick(2) ? 0x41 : (int)pick(3) - 1;
    /* Same tag image for the oracle and the kernel. The oracle runs first. */
    g_fpu_sw = 0; g_fpu_tw = 0xffff; g_fpu_top_bias = 0;
    const uint16_t cw = control_words[pick(10)];
    g_fpu_cw = cw; fp_cw_masks(cw);
    if (value_class != 1 && seed % 29u == 13) { g_fp_round_mask = ((uint64_t)rnd() << 32) | rnd(); g_fp_store_mask = ((uint64_t)rnd() << 32) | rnd(); }
    recomp_yield_hook = pick(5) ? test_yield : NULL;
    yield_policy = (int)pick(16);
    if (value_class == 1) yield_policy &= ~1;
    scramble_policy = pick(4) == 0 ? (int)pick(16) : 0;
    grow_extra = pick(4) == 0 ? pick(3) : 0;
    grow_edges = pick(3);
}

/* --------------------------------------------------------- the machine */
typedef struct state {
    uint32_t regs[8], flags[4], backedges, mxcsr, cw;
    int32_t fp_cmp, fp_top, fp_sp;
    uint16_t fpu_sw, fpu_tw;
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
    s.backedges = g_backedges; s.mxcsr = g_mxcsr; s.cw = g_fpu_cw;
    s.fp_cmp = void_fpu_cmp; s.fp_top = g_fp_top; s.fp_sp = g_fp_sp;
    s.fpu_sw = g_fpu_sw; s.fpu_tw = g_fpu_tw; s.fpu_bias = g_fpu_top_bias;
    for (int i = 0; i < g_fp_top && i < 8; i++) { s.live[i] = g_st[i]; s.live_i64[i] = g_st_i64[i]; }
    s.masks[0] = g_fp_round_mask; s.masks[1] = g_fp_store_mask;
    memcpy(s.mm, g_mm, sizeof s.mm); memcpy(s.xmm, g_xmm, sizeof s.xmm);
    return s;
}
static state comparable(state s)
{
    /* Preserve raw input for restore; compare logical live stack outputs. */
    s.fp_sp = 0; s.fpu_tw = 0; s.fpu_sw &= (uint16_t)~0x82FFu;
    return s;
}
typedef struct input {
    state cpu;
    double st[RECOMP_X87_SLOTS]; int64_t st_i64[RECOMP_X87_SLOTS];
    void (*yield)(void);
    uint32_t arena_top;
} input;
static input in;
static void remember(void)
{
    in.cpu = capture();
    memcpy(in.st, g_st_win, sizeof in.st); memcpy(in.st_i64, g_st_i64_win, sizeof in.st_i64);
    in.yield = recomp_yield_hook; in.arena_top = arena_top;
}
static void restore(const uint8_t *saved)
{
    load_regions(saved);
    const state *s = &in.cpu;
    g_eax = s->regs[0]; g_ecx = s->regs[1]; g_edx = s->regs[2]; g_ebx = s->regs[3];
    g_esp = s->regs[4]; g_ebp = s->regs[5]; g_esi = s->regs[6]; g_edi = s->regs[7];
    g_flag_k = s->flags[0]; g_flag_a = s->flags[1]; g_flag_b = s->flags[2]; g_flag_cf = s->flags[3];
    g_backedges = s->backedges; g_mxcsr = s->mxcsr; g_fpu_cw = (uint16_t)s->cw;
    void_fpu_cmp = s->fp_cmp; g_fp_top = s->fp_top; g_fp_sp = s->fp_sp;
    g_fpu_sw = s->fpu_sw; g_fpu_tw = s->fpu_tw; g_fpu_top_bias = s->fpu_bias;
    g_fp_round_mask = s->masks[0]; g_fp_store_mask = s->masks[1];
    memcpy(g_mm, s->mm, sizeof g_mm); memcpy(g_xmm, s->xmm, sizeof g_xmm);
    memcpy(g_st_win, in.st, sizeof g_st_win); memcpy(g_st_i64_win, in.st_i64, sizeof g_st_i64_win);
    recomp_yield_hook = in.yield; arena_top = in.arena_top;
    events = 0; yields = 0; stub_calls = 0;
}

static uint8_t *input_memory, *oracle_memory;
static event oracle_events[MAX_EVENTS];
static unsigned max_events, handovers, records, early_exits, empty_exits;
static unsigned kind_counts[16], slow_accessors;

static int same_event(const event *a, const event *b) { return !memcmp(a, b, sizeof *a); }
static void describe(const event *a, const event *b)
{
    static const char *const names[8] = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"};
    fprintf(stderr, "  kind %u/%u edges %u/%u cmp %d/%d top %d/%d sp %d/%d cw %04x/%04x ret %08x/%08x digest %d window %d\n",
            a->kind, b->kind, a->backedges, b->backedges, a->fp_cmp, b->fp_cmp, a->fp_top, b->fp_top, a->fp_sp, b->fp_sp,
            a->cw, b->cw, a->ret, b->ret, a->digest == b->digest, a->window == b->window);
    for (unsigned i = 0; i < 8; i++) if (a->regs[i] != b->regs[i]) fprintf(stderr, "  %s %08x/%08x\n", names[i], a->regs[i], b->regs[i]);
    for (unsigned i = 0; i < 6; i++) if (a->args[i] != b->args[i]) fprintf(stderr, "  arg%u %08x/%08x\n", i, a->args[i], b->args[i]);
    for (unsigned i = 0; i < 8; i++) if (a->data[i] != b->data[i]) fprintf(stderr, "  data%u %08x/%08x\n", i, a->data[i], b->data[i]);
    for (unsigned i = 0; i < 4; i++) if (a->flags[i] != b->flags[i]) fprintf(stderr, "  flag%u %08x/%08x\n", i, a->flags[i], b->flags[i]);
    for (unsigned i = 0; i < 2; i++) if (a->masks[i] != b->masks[i]) fprintf(stderr, "  mask%u differs\n", i);
    for (unsigned i = 0; i < 8; i++) if (a->mm[i] != b->mm[i]) fprintf(stderr, "  mm%u differs\n", i);
    for (unsigned i = 0; i < 8; i++)
        if (memcmp(&a->live[i], &b->live[i], 8) || a->live_i64[i] != b->live_i64[i])
            fprintf(stderr, "  live%u %a/%a shadow %016llx/%016llx\n", i, a->live[i], b->live[i],
                    (unsigned long long)a->live_i64[i], (unsigned long long)b->live_i64[i]);
}

static int compare(uint32_t seed)
{
    setup(seed);
    remember();
    save_regions(input_memory);
    /* the oracle */
    restore(input_memory);
    oracle_00B10030();
    const state expected = comparable(capture());
    const unsigned expected_events = events;
    memcpy(oracle_events, log_events, events * sizeof(event));
    save_regions(oracle_memory);
    /* the kernel */
    restore(input_memory);
    original_calls = 0;
    hook();
    const state actual = comparable(capture());
    const uint32_t final_esp = expected.regs[4];
    int bad = memcmp(&expected, &actual, sizeof actual) != 0 || expected_events != events || original_calls != 0;
    const int window_bad = memcmp(expected.live, actual.live, sizeof expected.live) ||
                           memcmp(expected.live_i64, actual.live_i64, sizeof expected.live_i64);
    for (unsigned i = 0; !bad && i < events; i++) bad = !same_event(&oracle_events[i], &log_events[i]);
    /* memory: everything but the stack below the final ESP */
    size_t at = 0;
    uint32_t first_bad = 0; int memory_bad = 0;
    for (unsigned r = 0; r < REGIONS && !memory_bad; r++) {
        for (uint32_t a = regions[r].start; a < regions[r].end; a += 4, at += 4) {
            if (a >= STACK_LOW && a < final_esp) continue;
            uint32_t x, y;
            memcpy(&x, oracle_memory + at, 4); memcpy(&y, memory + a, 4);
            if (x != y) { memory_bad = 1; first_bad = a; break; }
        }
    }
    if (bad || memory_bad || window_bad) {
        fprintf(stderr, "DIFFERENTIAL FAIL case %u seed %u: events %u/%u original %d memory %d at %08x window %d\n",
                case_number, seed, expected_events, events, original_calls, memory_bad, first_bad, window_bad);
        if (memory_bad) {
            size_t off = 0;
            for (unsigned r = 0; r < REGIONS; r++) {
                if (first_bad >= regions[r].start && first_bad < regions[r].end) { off += first_bad - regions[r].start; break; }
                off += regions[r].end - regions[r].start;
            }
            fprintf(stderr, "  dword %08x %08x/%08x\n", first_bad, *(uint32_t *)(oracle_memory + off), MEM32(first_bad));
        }
        static const char *const names[8] = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"};
        for (unsigned i = 0; i < 8; i++) if (expected.regs[i] != actual.regs[i]) fprintf(stderr, "  %s %08x/%08x\n", names[i], expected.regs[i], actual.regs[i]);
        for (unsigned i = 0; i < 4; i++) if (expected.flags[i] != actual.flags[i]) fprintf(stderr, "  flag%u %08x/%08x\n", i, expected.flags[i], actual.flags[i]);
        if (expected.backedges != actual.backedges) fprintf(stderr, "  backedges %u/%u\n", expected.backedges, actual.backedges);
        if (expected.fp_cmp != actual.fp_cmp) fprintf(stderr, "  fp_cmp %d/%d\n", expected.fp_cmp, actual.fp_cmp);
        if (expected.fp_top != actual.fp_top) fprintf(stderr, "  fp_top %d/%d\n", expected.fp_top, actual.fp_top);
        if (expected.fp_sp != actual.fp_sp) fprintf(stderr, "  fp_sp %d/%d\n", expected.fp_sp, actual.fp_sp);
        if (expected.cw != actual.cw) fprintf(stderr, "  cw %04x/%04x\n", expected.cw, actual.cw);
        for (unsigned i = 0; i < 8; i++)
            if (memcmp(&expected.live[i], &actual.live[i], 8) || expected.live_i64[i] != actual.live_i64[i])
                fprintf(stderr, "  live%u %a/%a shadow %016llx/%016llx\n", i, expected.live[i], actual.live[i],
                        (unsigned long long)expected.live_i64[i], (unsigned long long)actual.live_i64[i]);
        for (unsigned i = 0; i < 2; i++) if (expected.masks[i] != actual.masks[i]) fprintf(stderr, "  mask%u %016llx/%016llx\n", i, (unsigned long long)expected.masks[i], (unsigned long long)actual.masks[i]);
        const unsigned n = events < expected_events ? events : expected_events;
        for (unsigned i = 0; i < n; i++)
            if (!same_event(&oracle_events[i], &log_events[i])) {
                fprintf(stderr, " first different event %u of %u/%u\n", i, expected_events, events);
                describe(&oracle_events[i], &log_events[i]);
                break;
            }
        return 1;
    }
    for (unsigned i = 0; i < events; i++) {
        if (log_events[i].kind < 16) kind_counts[log_events[i].kind]++;
        if (log_events[i].kind == 15) ++handovers;
    }
    for (unsigned i = 0; i < events; i++) if (log_events[i].kind == 6 || log_events[i].kind == 7) { ++slow_accessors; break; }
    if (events > max_events) max_events = events;
    return 0;
}

static void write_file(const char *name, const char *text)
{
    FILE *f = fopen(name, "wb"); assert(f); if (text) fputs(text, f); fclose(f);
}

/* the instance count of the effect object the oracle filled (statistics only) */
static uint32_t instances_of(uint32_t fx) { return fx ? (MEM32(fx + 0xA8) - MEM32(fx + 0xA4)) / 12u : 0; }

int main(int argc, char **argv)
{
    memset(memory, 0, sizeof memory);
    MEM32(0x00E0A7E4u) = 0x3F800000u; MEM32(0x00E0A7E8u) = 0x4F800000u; MEM32(0x00E0BE10u) = 0;
    MEM32(0x00E155ACu) = 0x3A83126Fu;
    input_memory = malloc(region_bytes()); oracle_memory = malloc(region_bytes());
    assert(input_memory && oracle_memory);
    remove("native-spawn-original");
    remove("native-spawn-live");
    if (argc > 1 && !strncmp(argv[1], "mode=", 5)) {
        /* native-spawn-original: "1" (or "1\n") runs the original, anything else the kernel */
        write_file("native-spawn-original", argv[1] + 5);
        void_particle_spawn_native_init();
        setup(5); recomp_yield_hook = NULL; original_calls = 0; logs = 0;
        hook();
        int first = original_calls;
        setup(6); recomp_yield_hook = NULL; hook();
        remove("native-spawn-original");
        printf("router mode %s: original calls %d/%d, logs %d\n", argv[1] + 5, first, original_calls, logs);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "live")) {
        /* a live file present at the first call: re-read at most once a second; '0' original, '1' native */
        write_file("native-spawn-live", "0");
        void_particle_spawn_native_init();
        int seen[6]; fake_now = 1000; logs = 0;
        setup(5); recomp_yield_hook = NULL; original_calls = 0; hook(); seen[0] = original_calls;
        write_file("native-spawn-live", "1");
        fake_now += 500000000ull; setup(5); recomp_yield_hook = NULL; original_calls = 0; hook(); seen[1] = original_calls;
        fake_now += 600000000ull; setup(5); recomp_yield_hook = NULL; original_calls = 0; hook(); seen[2] = original_calls;
        remove("native-spawn-live");
        fake_now += 2000000000ull; setup(5); recomp_yield_hook = NULL; original_calls = 0; hook(); seen[3] = original_calls;
        write_file("native-spawn-live", "0");
        fake_now += 2000000000ull; setup(5); recomp_yield_hook = NULL; original_calls = 0; hook(); seen[4] = original_calls;
        write_file("native-spawn-live", NULL);       /* empty: the fixed mode (native) */
        fake_now += 2000000000ull; setup(5); recomp_yield_hook = NULL; original_calls = 0; hook(); seen[5] = original_calls;
        remove("native-spawn-live");
        printf("live switch: %d %d %d %d %d %d, logs %d\n", seen[0], seen[1], seen[2], seen[3], seen[4], seen[5], logs);
        return 0;
    }
    if (argc > 1 && !strncmp(argv[1], "bench=", 6)) {
        /* one generated call, recording off, no hand-over hook: the oracle and the kernel, each restored first */
        const uint32_t seed = (uint32_t)atoi(argv[1] + 6);
        const unsigned rounds = argc > 2 ? (unsigned)atoi(argv[2]) : 20000;
        void_particle_spawn_native_init();
        setup(seed);
        recomp_yield_hook = NULL;
        remember();
        save_regions(input_memory);
        benchmarking = 1;
        double spent[2] = {0, 0};
        for (unsigned r = 0; r < rounds; r++)
            for (int k = 0; k < 2; k++) {
                restore(input_memory);
                struct timespec a, b;
                timespec_get(&a, TIME_UTC);
                if (k) hook(); else oracle_00B10030();
                timespec_get(&b, TIME_UTC);
                spent[k] += (double)(b.tv_sec - a.tv_sec) + 1e-9 * (double)(b.tv_nsec - a.tv_nsec);
            }
        printf("BENCH seed %u: original %.3f us/call, native %.3f us/call (x%.2f), %u stub calls per call\n", seed,
               1e6 * spent[0] / rounds, 1e6 * spent[1] / rounds, spent[0] / spent[1], stub_calls);
        return 0;
    }
    if (argc > 1 && !strncmp(argv[1], "check=", 6)) {
        /* live '2' on every seed (no perturbing hand-overs: both runs must read the same inputs) */
        const unsigned seeds = (unsigned)atoi(argv[1] + 6);
        write_file("native-spawn-live", "2");
        void_particle_spawn_native_init();
        check_run = 1; log_to_stdout = 1; fake_now = 1000;
        unsigned checked = 0;
        for (uint32_t seed = 1; seed <= seeds; seed++) {
            fake_now += 1100000000ull;
            setup(seed); yield_policy = 0; original_calls = 0;
            hook();
            if (original_calls == 1) ++checked;
        }
        fake_now += 11000000000ull;                       /* the summary */
        setup(1); yield_policy = 0; hook();
        remove("native-spawn-live");
        printf("check mode: %u seeds, %u checked against the original, %u mismatch logs\n", seeds, checked, mismatch_logs);
        return 0;
    }
    if (argc > 1 && !strncmp(argv[1], "info=", 5)) {
        /* one case's inputs and the oracle's calls (diagnostics) */
        const uint32_t seed = (uint32_t)atoi(argv[1] + 5);
        setup(seed);
        printf("seed %u: class %d now %u start %u scale %g offset %g period %g limit %d override %d start %g scale %g "
               "reload %u/%u smart %d/%d/%d cast %08x hook %d policy %d\n", seed, value_class, MEM32(TIMESRC + 0x14),
               MEM32(SELF + 0x18), MEMF(RES + 0x6C), MEMF(RES + 0x70), MEMF(RES + 0x74), (int32_t)MEM32(RES + 0x78),
               (int32_t)MEM32(FX + 0x60), MEMF(BUFFER + 0x14), MEMF(BUFFER + 0x18), MEM32(P_RELOAD_RES),
               MEM32(P_RELOAD_PART), smart_states[0], smart_states[1], smart_states[2], cast_fx, recomp_yield_hook != NULL,
               yield_policy);
        oracle_00B10030();
        unsigned kinds[16] = {0};
        for (unsigned i = 0; i < events; i++) kinds[log_events[i].kind & 15u]++;
        printf("events %u:", events);
        for (unsigned k = 1; k < 16; k++) printf(" %u:%u", k, kinds[k]);
        printf("; instances %u, last effect %08x\n", instances_of(last_effect), last_effect);
        return 0;
    }
    if (argc > 1 && !strncmp(argv[1], "poke=", 5)) {
        /* an early hand-over asked for at a chosen edge: the next synchronisation point keeps it */
        const unsigned seeds = (unsigned)atoi(argv[1] + 5);
        void_particle_spawn_native_init();
        unsigned reached = 0, kept = 0, consumed = 0, lost = 0;
        for (uint32_t seed = 1; seed <= seeds; seed++) {
            setup(seed);
            yield_policy &= ~8;
            poke_countdown = 1u + (seed % 7u); poked = 0; poke_at = 0;
            hook();
            if (!poked) continue;
            ++reached;
            int done = 0;
            for (unsigned i = poke_at; i < events && !done; i++) {
                if (log_events[i].kind == 15) { ++consumed; done = 1; }
                else if (log_events[i].backedges == 0xFFFFu) { ++kept; done = 1; }
                else { ++lost; done = 1; }
            }
            if (!done) { if (g_backedges == 0xFFFFu) ++kept; else ++lost; }
        }
        poke_countdown = 0;
        printf("poke: %u seeds, %u poked, %u kept, %u taken by a hand-over, %u lost\n", seeds, reached, kept, consumed, lost);
        return 0;
    }
    void_particle_spawn_native_init();
    assert(hook);
    unsigned cases = argc > 1 && !strncmp(argv[1], "cases=", 6) ? (unsigned)atoi(argv[1] + 6) : 12000u;
    uint32_t first_seed = 1;
    if (argc > 1 && !strncmp(argv[1], "seed=", 5)) { first_seed = (uint32_t)atoi(argv[1] + 5); cases = first_seed; }
    for (uint32_t seed = first_seed; seed <= cases; seed++) {
        ++case_number;
        last_effect = 0;
        if (compare(seed)) return 1;
        const uint32_t n = instances_of(last_effect);
        records += n;
        if (!n) ++empty_exits;
        if (expect_early) ++early_exits;
    }
    printf("PASS %u cases: %u instances, %u calls without instances (%u before the start), %u hand-overs, %u cases with "
           "slow accessors, max %u events/case; calls: cast %u free %u growth %u/%u/%u reload %u lookup %u release %u/%u "
           "alloc %u ctor %u rebuild %u; GPR/flags/counter/x87 top+compare+CW+masks+window/MMX/SSE, guest memory but "
           "the stack below the final ESP, every call's registers, arguments, pointed data and state\n",
           case_number, records, empty_exits, early_exits, handovers, slow_accessors, max_events, kind_counts[1],
           kind_counts[2], kind_counts[3], kind_counts[4], kind_counts[5], kind_counts[6], kind_counts[7], kind_counts[8],
           kind_counts[9], kind_counts[10], kind_counts[11], kind_counts[14]);
    unsigned any = 0;
    for (unsigned k = 0; k < 64; k++) any |= coverage[k];
    if (any) {
        printf("coverage:");
        for (unsigned k = 1; k < 64; k++) if (coverage[k]) printf(" %u=%u", k, coverage[k]);
        printf("\n");
    }
    return 0;
}
'''

NDK_CLANG = Path(os.environ["LOCALAPPDATA"]) / "Android/Sdk/ndk/30.0.16248370/toolchains/llvm/prebuilt/windows-x86_64/bin/clang.exe"
PHONE_FLAGS = ["--target=aarch64-linux-android26", "-fno-strict-aliasing", "-fwrapv", "-fvisibility=hidden", "-fPIC",
               "-ffp-contract=off", "-fno-math-errno", "-g0", "-DRECOMP_X87_WINDOW", "-O2", "-std=gnu11", "-Wall",
               "-Wno-unused-function", "-Wno-unused-variable", "-DRECOMP_TRACE", "-Werror"]


def compile_flags():
    return [CLANG, "/nologo", "/W0", "/O2", "/std:c11", "/D_CRT_SECURE_NO_WARNINGS",
            "/clang:--target=x86_64-pc-windows-msvc", "/clang:-fno-strict-aliasing", "/clang:-fwrapv",
            "/clang:-ffp-contract=off"]


# The kernel's branches, each marked by a counter in a copy of the kernel (applied in order; each pattern must
# occur once in the text so far). The copy runs the whole differential comparison too.
BRANCHES = (
    ("0x00B0FF00 builds the effect", "        else ps_call(&c, sub_00B0FF00);",
     "        else { ps_cov(1); ps_call(&c, sub_00B0FF00); }"),
    ("the transform copied in place (overlap)", "                st32(to, ld32(from));",
     "                ps_cov(2); st32(to, ld32(from));"),
    ("previous instances freed", "        ps_delete(&c, c.eax, esp0);",
     "        ps_cov(3); ps_delete(&c, c.eax, esp0);"),
    ("no resource", "    if (!ps_get(&c, smart, PS_RELOAD_RES, sub_004B7AA0, fx, esp0)) goto done;",
     "    if (!ps_get(&c, smart, PS_RELOAD_RES, sub_004B7AA0, fx, esp0)) { ps_cov(4); goto done; }"),
    ("the wrap cell set", "            c.ecx = ld32(particle + 0x40u);", "            ps_cov(5); c.ecx = ld32(particle + 0x40u);"),
    ("the scene time before the start", "    if (c.eax < ld32(self + 0x18u)) goto early;",
     "    if (c.eax < ld32(self + 0x18u)) { ps_cov(6); goto early; }"),
    ("the emitter's buffer rebuilt", "            ps_call(&c, void_resolve(ld32(c.edx + 0x20u)));",
     "            ps_cov(7); ps_call(&c, void_resolve(ld32(c.edx + 0x20u)));"),
    ("no buffer", "        if (!buffer) goto early;", "        if (!buffer) { ps_cov(8); goto early; }"),
    ("t below 0", "    if (!parity_even(ps_compare(&c, (double)t, (double)ldf(PS_F_ZERO)) & 0x05u)) goto early;",
     "    if (!parity_even(ps_compare(&c, (double)t, (double)ldf(PS_F_ZERO)) & 0x05u)) { ps_cov(9); goto early; }"),
    ("no period, a limit, t not before the start",
     "        if (parity_even(ps_compare(&c, (double)t, (double)ldf(buffer + 0x14u)) & 0x05u)) goto records;",
     "        if (parity_even(ps_compare(&c, (double)t, (double)ldf(buffer + 0x14u)) & 0x05u)) { ps_cov(10); goto records; }"),
    ("no period, a limit: one spawn at t", "        ps_push_float(&c, &v, bits_of(t), esp0 + 0x14u, esp0);",
     "        ps_cov(11); ps_push_float(&c, &v, bits_of(t), esp0 + 0x14u, esp0);"),
    ("no period, no limit: one spawn at 0", "    ps_push_int(&c, &v, 0, esp0 + 0x20u, esp0);",
     "    ps_cov(12); ps_push_int(&c, &v, 0, esp0 + 0x20u, esp0);"),
    ("a period", "periodic:\n", "periodic:\n    ps_cov(13);\n"),
    ("the effect's own limit", "        limit = c.ecx;\n        c.eax = c.ecx;", "        ps_cov(14); limit = c.ecx;\n        c.eax = c.ecx;"),
    ("spawns clamped to the limit", "    if (c.eax && (int32_t)n > (int32_t)c.eax) n = c.eax;",
     "    if (c.eax && (int32_t)n > (int32_t)c.eax) { ps_cov(15); n = c.eax; }"),
    ("t / period beyond int32", "    n = (uint32_t)ps_fistp_chop(&c, s) + 1u;\n",
     "    n = (uint32_t)ps_fistp_chop(&c, s) + 1u;\n    if (n == 0x80000001u) ps_cov(16);\n"),
    ("no spawn time (n <= 0)", "    if ((int32_t)n > 0) {\n        uint32_t i = 0;",
     "    if ((int32_t)n <= 0) ps_cov(17);\n    if ((int32_t)n > 0) {\n        uint32_t i = 0;"),
    ("loop 1 ends at the buffer's start",
     "            if (parity_even(ps_compare(&c, (double)first, (double)ldf(buffer + 0x14u)) & 0x05u)) break;",
     "            if (parity_even(ps_compare(&c, (double)first, (double)ldf(buffer + 0x14u)) & 0x05u)) { ps_cov(18); break; }"),
    ("loop 1 ends after n spawns", "            ps_edge(&c, fx, n, smart, ebp);       /* 0x00B102C3 */\n            if (!again) break;",
     "            ps_edge(&c, fx, n, smart, ebp);       /* 0x00B102C3 */\n            if (!again) { ps_cov(19); break; }"),
    ("no limit after loop 1", "    if (limit) {\n        res = ps_get", "    if (!limit) ps_cov(20);\n    if (limit) {\n        res = ps_get"),
    ("the limit's last spawn not after t", "        if (ps_compare(&c, s, (double)t) & 0x41u) goto records;",
     "        if (ps_compare(&c, s, (double)t) & 0x41u) { ps_cov(21); goto records; }"),
    ("the limit's last spawn after t", "    }\nfinished:\n", "        ps_cov(22);\n    }\nfinished:\n"),
    ("spawning finished", "finished:\n    st8(fx + 0xCu, 0);", "finished:\n    ps_cov(23); st8(fx + 0xCu, 0);"),
    ("an instance", "                c.eax = buffer;\n                s = (double)ldf(buffer + 0x18u);",
     "                ps_cov(24); c.eax = buffer;\n                s = (double)ldf(buffer + 0x18u);"),
    ("a hand-over", "        c->edges = 0;\n        g_backedges = 0;", "        ps_cov(25); c->edges = 0;\n        g_backedges = 0;"),
    ("the temporary vector freed", "        ps_delete(&c, ebp, esp0);",
     "        ps_cov(26); ps_delete(&c, ebp, esp0);"),
    ("an early exit", "early:\n    st8(fx + 0xCu, 0);", "early:\n    ps_cov(27); st8(fx + 0xCu, 0);"),
    ("a spawn time pushed in place", "        st32(v->end, value);", "        ps_cov(28); st32(v->end, value);"),
    ("the spawn times grown", "    ps_call(c, sub_0041FD50);", "    ps_cov(29); ps_call(c, sub_0041FD50);"),
    ("the spawn at 0 grown", "    ps_call(c, sub_00B10580);", "    ps_cov(30); ps_call(c, sub_00B10580);"),
    ("an instance pushed in place", "            st32(end, record[0]);", "            ps_cov(31); st32(end, record[0]);"),
    ("the instances grown", "    c->eax = end;\n    ps_call(c, sub_009AB870);", "    c->eax = end;\n    ps_cov(32); ps_call(c, sub_009AB870);"),
    ("a smart pointer resolved", "        c->ecx = pending;\n", "        ps_cov(33); c->ecx = pending;\n"),
    ("a smart pointer's whole original", "    c->ecx = pointer;\n    c->esp = sp;\n",
     "    ps_cov(34); c->ecx = pointer;\n    c->esp = sp;\n"),
    ("the time beyond 2^31", "    if ((int32_t)diff < 0) s = ps_pc(c, s + (double)ldf(PS_F_2P32));",
     "    if ((int32_t)diff < 0) { ps_cov(35); s = ps_pc(c, s + (double)ldf(PS_F_2P32)); }"),
    ("rounding mask 0", "    if (__builtin_expect(!c->round_mask, 0)) return fp_round24(v, (unsigned)c->cw >> 10);",
     "    if (__builtin_expect(!c->round_mask, 0)) { ps_cov(36); return fp_round24(v, (unsigned)c->cw >> 10); }"),
    ("store mask 0", "    if (__builtin_expect(!c->store_mask, 0)) return (float)fp_round24(v, (unsigned)c->cw >> 10);",
     "    if (__builtin_expect(!c->store_mask, 0)) { ps_cov(37); return (float)fp_round24(v, (unsigned)c->cw >> 10); }"),
    ("a null cast", "    fx = c.eax;\n", "    fx = c.eax;\n    if (!fx) ps_cov(38);\n"),
    ("(the calls before the time's first read)", "    const uint32_t first = ps_get(c, smart, PS_RELOAD_RES, sub_004B7AA0, fx, sp);",
     "    const uint32_t calls_before = c->calls;\n    const uint32_t first = ps_get(c, smart, PS_RELOAD_RES, sub_004B7AA0, fx, sp);"),
    ("a guest call inside the time", "    return s;\n}\n\n/* What the check mode", "    if (c->calls != calls_before) ps_cov(39);\n    return s;\n}\n\n/* What the check mode"),
    ("no particle (no wrap cell)", "        if (ps_get(&c, res + 0x44u, PS_RELOAD_PART, sub_00C7E2F0, fx, esp0)) {",
     "        if (!ps_get(&c, res + 0x44u, PS_RELOAD_PART, sub_00C7E2F0, fx, esp0)) ps_cov(40); else {"),
    ("the second resource read null (1.6/2.1: the first)", "    if (ps_get(&c, smart, PS_RELOAD_RES, sub_004B7AA0, fx, esp0)) {\n        res = ps_get",
     "    if (!ps_get(&c, smart, PS_RELOAD_RES, sub_004B7AA0, fx, esp0)) ps_cov(41); else {\n        res = ps_get"),
    ("a hand-over at loop 1's edge", "            ps_edge(&c, fx, n, smart, ebp);       /* 0x00B102C3 */",
     "            { const unsigned y0 = test_yields; ps_edge(&c, fx, n, smart, ebp); if (test_yields != y0) ps_cov(42); }"),
    ("a hand-over at loop 2's edge", "                ps_edge(&c, count, k, smart, ebp);                 /* 0x00B1036E */",
     "                { const unsigned y0 = test_yields; ps_edge(&c, count, k, smart, ebp); if (test_yields != y0) ps_cov(43); }"),
)
# Markers in ToE-only code (the #ifndef/#else branches 1.6/2.1 do not compile), and the legacy branches' own.
TOE_ONLY_BRANCHES = {"no resource", "the effect's own limit", "spawns clamped to the limit", "an instance pushed in place",
                     "the instances grown"}
LEGACY_BRANCHES = (
    ("the effect's own limit (1.6/2.1)", "        limit = c.eax;\n        c.ecx = c.eax;",
     "        ps_cov(44); limit = c.eax;\n        c.ecx = c.eax;"),
    ("spawns clamped to the limit (1.6/2.1)", "    if (c.ecx && (int32_t)n > (int32_t)c.ecx) n = c.ecx;",
     "    if (c.ecx && (int32_t)n > (int32_t)c.ecx) { ps_cov(45); n = c.ecx; }"),
    ("an instance pushed in place (1.6/2.1)", "        c->edx = record[0]; st32(end, record[0]);",
     "        ps_cov(46); c->edx = record[0]; st32(end, record[0]);"),
    ("the instances grown (1.6/2.1)", "        ps_call(c, sub_009AB870);                 /* from the update",
     "        ps_cov(47); ps_call(c, sub_009AB870);                 /* from the update"),
)


class SpawnProbe:
    """An edition's oracle (its production bodies) and probe, compiled once, and kernels linked against them."""
    edition = "toe"
    production = None

    @classmethod
    def setUpClass(cls):
        edition = cls.edition
        cls.production = production(edition)
        cls.base = here(edition) / "base"
        cls.base.mkdir(parents=True, exist_ok=True)
        update = address_map(edition).get("00B10030", "00B10030")
        bodies = cls.production["bodies"]
        oracle = [ORACLE_PREFIX]
        referenced = set()
        for body in bodies.values():
            referenced.update(re.findall(r"\bsub_([0-9A-F]{8})\b", body))
        oracle.append("".join(f"void sub_{name}(void);\n" for name in sorted(referenced)))
        oracle.append("void oracle_00B10030(void);\n")
        for address, body in bodies.items():
            if address == update:
                body = body.replace(f"void sub_{update}(void) {{", "void oracle_00B10030(void) {", 1)
            oracle.append(body)
        model = "".join("#define " + flag[2:].replace("=", " ", 1) + "\n" for flag in cls.production["defines"])
        files = {"harness.h": HARNESS_H, "model.h": model,
                 "instruction_math.h": (ROOT / "android/runtime/instruction_math.h").read_text(encoding="utf-8"),
                 "recomp_types.h": '#include "model.h"\n' + pc_header((ROOT / "android/runtime/recomp_types.h").read_text()),
                 "oracle.c": "\n".join(oracle), "probe.c": probe_text(edition)}
        for name, text in files.items():
            (cls.base / name).write_text(text, encoding="utf-8")
        env, _ = environment("x64")
        stamp = hashlib.sha256("".join(files.values()).encode()).hexdigest()
        stamp_file = cls.base / "stamp"
        if not (cls.base / "oracle.obj").is_file() or not (cls.base / "probe.obj").is_file() or \
                not stamp_file.is_file() or stamp_file.read_text() != stamp:
            command([*compile_flags(), "/c", "oracle.c", "/Fooracle.obj"], cls.base, env)
            command([*compile_flags(), "/c", "probe.c", "/Foprobe.obj"], cls.base, env)
            stamp_file.write_text(stamp)
        cls.env = env

    def build(self, label, source=None):
        out = here(self.edition) / label
        out.mkdir(parents=True, exist_ok=True)
        files = {"harness.h": HARNESS_H, "host.h": HOST_H,
                 "model.h": (self.base / "model.h").read_text(),
                 "instruction_math.h": (ROOT / "android/runtime/instruction_math.h").read_text(encoding="utf-8"),
                 "recomp_types.h": '#include "model.h"\n' + pc_header((ROOT / "android/runtime/recomp_types.h").read_text()),
                 "native_mode.h": (ROOT / "android/host/native_mode.h").read_text(encoding="utf-8"),
                 "kernel.c": kernel_text(self.edition, source)}
        for name, text in files.items():
            (out / name).write_text(text, encoding="utf-8")
        stamp = hashlib.sha256(("".join(files.values()) + (self.base / "stamp").read_text()).encode()).hexdigest()
        if not (out / "probe.exe").is_file() or not (out / "stamp").is_file() or (out / "stamp").read_text() != stamp:
            _, linker = environment("x64")
            legacy = [] if self.edition == "toe" else ["/DHOMM5_LEGACY_UI"]
            command([*compile_flags(), "/DRECOMP_TRACE", *legacy, "/c", "kernel.c", "/Fokernel.obj"], out, self.env)
            command([linker, "/nologo", str(self.base / "probe.obj"), str(self.base / "oracle.obj"), "kernel.obj",
                     "/OUT:probe.exe", "/STACK:8388608"], out, self.env)
            (out / "stamp").write_text(stamp)
        return out

    def run_probe(self, out, args=(), check=True, timeout=900):
        result = subprocess.run([str(out / "probe.exe"), *args], cwd=out, env=self.env, text=True, capture_output=True,
                                timeout=timeout, creationflags=subprocess.CREATE_NO_WINDOW)
        if check:
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result

    def production_pins(self):
        digests = {address: hashlib.sha256(body.encode("utf-8")).hexdigest()[:16]
                   for address, body in self.production["bodies"].items()}
        self.assertEqual(digests, PINS[self.edition], "a production body the kernel follows changed: check "
                         "particle_spawn_native.c against it, then update PINS and the kernel's header comment")

    def router_mode_file(self):
        out = self.build("exact")
        for mode, calls in (("1", "1/2"), ("1\n", "1/2"), ("0", "0/0"), ("x", "0/0"), ("11", "0/0")):
            result = self.run_probe(out, ("mode=" + mode,))
            self.assertIn("router mode %s: original calls %s, logs %d" % (mode, calls, 1 if calls == "1/2" else 2), result.stdout)

    def live_switch(self):
        # '0' at the first call: the original; 0.5 s later the file says '1' but is not re-read; 1.1 s later
        # the kernel; a removed file keeps the kernel; '0' again the original; an empty file the fixed mode.
        out = self.build("exact")
        result = self.run_probe(out, ("live",))
        self.assertIn("live switch: 1 1 0 0 1 0", result.stdout)

    def check_mode(self, seeds):
        # live '2': the native run, then the original on the same call; no difference for the exact kernel
        out = self.build("exact")
        result = self.run_probe(out, ("check=%d" % seeds,))
        line = [s for s in result.stdout.splitlines() if s.startswith("check mode:")][-1]
        print(self.edition + ": " + line)
        found, checked, mismatches = [int(v) for v in re.findall(r"\d+", line)][:3]
        self.assertEqual((found, mismatches), (seeds, 0), result.stdout[-3000:])
        self.assertEqual(checked, seeds)
        summary = [s for s in result.stdout.splitlines() if s.startswith("[spawn-native] check: ")][-1]
        self.assertRegex(summary, r"check: \d+ calls, \d+ instances, 0 mismatches \(\d+ with EAX ECX EDX compared\), "
                                  r"\d+ guest calls of the native runs")
        print(self.edition + ": " + summary)

    def branches_reached(self, branches, cases):
        source = SOURCE.read_text(encoding="utf-8")
        for label, old, new in branches:
            self.assertEqual(source.count(old), 1, label)
            source = source.replace(old, new)
        out = self.build("coverage", source="void ps_cov(int);\nextern unsigned test_yields;\n" + source)
        result = self.run_probe(out, ("cases=%d" % cases,))
        self.assertIn("PASS", result.stdout)
        counts = {int(k): int(v) for k, v in re.findall(r" (\d+)=(\d+)", result.stdout.split("coverage:")[1])}
        table = []
        for label, _, new in branches:
            marker = re.search(r"ps_cov\((\d+)\)", new)
            if marker:
                table.append("%s %d" % (label, counts.get(int(marker.group(1)), 0)))
        print(self.edition + " branches: " + "; ".join(table))
        self.assertEqual([line for line in table if line.endswith(" 0")], [])

    def mutant(self, label, old, new, cases=1500):
        source = SOURCE.read_text(encoding="utf-8")
        self.assertEqual(source.count(old), 1, old)
        out = self.build("mutant-" + label, source=source.replace(old, new))
        result = self.run_probe(out, ("cases=%d" % cases,), check=False)
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn("DIFFERENTIAL FAIL", result.stderr)


class ParticleSpawnNativeTest(SpawnProbe, unittest.TestCase):
    def test_production_pins(self):
        self.production_pins()

    def test_probe_regions_unchanged(self):
        # the probe's ToE regions are the ones it always had
        self.assertEqual(image_regions("toe"), TOE_REGIONS)

    def test_legacy_maps_proven(self):
        # 1.6/2.1: the proof (the update outside its pinned regions, the callees, constants, RTTI) and their contracts
        done = subprocess.run([sys.executable, "-X", "utf8", "tools/particle_spawn_map.py", "--check"], cwd=ROOT,
                              capture_output=True, text=True, timeout=1800)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        print(done.stdout.strip())

    def test_production_oracle(self):
        out = self.build("exact")
        result = self.run_probe(out, ("cases=%d" % CASES,))
        self.assertIn("PASS", result.stdout)
        print(result.stdout.strip())
        (out / "receipt.json").write_text(json.dumps({
            "source_sha256": hashlib.sha256(SOURCE.read_bytes()).hexdigest(),
            "oracle_sha256": hashlib.sha256((self.base / "oracle.c").read_bytes()).hexdigest(),
            "result": result.stdout}, indent=2) + "\n", encoding="utf-8")

    def test_router_mode_file(self):
        self.router_mode_file()

    def test_live_switch(self):
        self.live_switch()

    def test_check_mode(self):
        self.check_mode(800)

    def test_check_mode_reports_a_difference(self):
        # the same check with a kernel that rounds the record's spawn age differently must log mismatches
        source = SOURCE.read_text(encoding="utf-8")
        old = "s = ps_pc(&c, s / (double)ldf(res + 0x74u));\n                c.ecx = instances;"
        self.assertEqual(source.count(old), 1)
        out = self.build("check-mutant", source=source.replace(old, "s = s / (double)ldf(res + 0x74u) * 1.0000001;\n"
                                                                    "                c.ecx = instances;"))
        result = self.run_probe(out, ("check=400",))
        self.assertIn("[spawn-native] check mismatch", result.stdout)
        summary = [s for s in result.stdout.splitlines() if s.startswith("[spawn-native] check: ")][-1]
        self.assertNotRegex(summary, r" 0 mismatches")

    POKE = ("    if (++c->edges >= RECOMP_YIELD_EVERY && recomp_yield_hook) {",
            "    test_async_poke();\n    if (++c->edges >= RECOMP_YIELD_EVERY && recomp_yield_hook) {")

    def poke_source(self, extra=None):
        source = SOURCE.read_text(encoding="utf-8")
        self.assertEqual(source.count(self.POKE[0]), 1)
        source = "void test_async_poke(void);\n" + source.replace(*self.POKE)
        if extra:
            self.assertEqual(source.count(extra[0]), 1)
            source = source.replace(*extra)
        return source

    def test_poke_kept(self):
        # a write to g_backedges between two synchronisation points (an audio thread asking for an early
        # hand-over) is still there at the next guest call or the exit, unless a hand-over took it first
        out = self.build("poke", source=self.poke_source())
        result = self.run_probe(out, ("poke=3000",))
        print(result.stdout.strip())
        seeds, poked, kept, consumed, lost = [int(v) for v in re.findall(r"\d+", result.stdout)][:5]
        self.assertEqual(lost, 0, result.stdout)
        self.assertGreater(kept, 500)
        self.assertGreater(consumed, 100)
        self.assertEqual(poked, kept + consumed)

    def test_poke_lost_by_an_overwriting_kernel(self):
        out = self.build("poke-mutant", source=self.poke_source(
            ("    if (g_backedges == c->seen) g_backedges = c->edges;", "    g_backedges = c->edges;")))
        result = self.run_probe(out, ("poke=3000",))
        lost = [int(v) for v in re.findall(r"\d+", result.stdout)][4]
        self.assertGreater(lost, 0, result.stdout)

    def test_builds_for_the_phone(self):
        # the kernel as tools/build_android.py compiles host files (aarch64, -Wall), warnings as errors, both branches
        # (the legacy engines' adapted copies: ParticleSpawnVanillaTest/ParticleSpawnHofTest)
        out = HERE / "arm64"
        out.mkdir(parents=True, exist_ok=True)
        for label, defines in (("toe", []), ("legacy", ["-DHOMM5_LEGACY_UI=1"])):
            done = subprocess.run([str(NDK_CLANG), *PHONE_FLAGS, *defines, "-Iandroid/runtime", "-Iandroid/host", "-c",
                                   str(SOURCE), "-o", str(out / f"particle_spawn_native-{label}.o")], cwd=ROOT,
                                  capture_output=True, text=True, timeout=300)
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
            self.assertEqual(done.stderr.strip(), "")

    def test_kernel_branches_reached(self):
        self.branches_reached(BRANCHES, CASES)

    def test_reject_dropped_rounding(self):
        # the time's first product without the x87 model's 24-bit rounding before the next multiplication
        self.mutant("rounding", "s = ps_pc(c, s * (double)ldf(first + 0x6Cu));", "s = s * (double)ldf(first + 0x6Cu);")

    def test_reject_swapped_compare(self):
        # loop 1's spawn time against the buffer's start compared the other way round
        self.mutant("compare", "ps_compare(&c, (double)first, (double)ldf(buffer + 0x14u))",
                    "ps_compare(&c, (double)ldf(buffer + 0x14u), (double)first)")

    def test_reject_inverted_parity(self):
        # `t < 0` (test ah, 5; jp) inverted
        self.mutant("parity", "if (!parity_even(ps_compare(&c, (double)t, (double)ldf(PS_F_ZERO)) & 0x05u)) goto early;",
                    "if (parity_even(ps_compare(&c, (double)t, (double)ldf(PS_F_ZERO)) & 0x05u)) goto early;")

    def test_reject_capacity_off_by_one(self):
        # the instances' push_back taking the last free slot for full (grows one push early)
        self.mutant("capacity", "if (end != ld32(vector + 8u)) {", "if (end + 12u < ld32(vector + 8u)) {")

    def test_reject_late_hand_over(self):
        # the hand-over one edge late
        self.mutant("edge", "if (++c->edges >= RECOMP_YIELD_EVERY && recomp_yield_hook) {",
                    "if (++c->edges > RECOMP_YIELD_EVERY && recomp_yield_hook) {")

    def test_reject_unpublished_ebx(self):
        # an accessor call site that does not publish EBX (RECOMP_CALL_P(.., 0x1F, ..))
        self.mutant("ebx", "    c->ebx_pub = ebx;\n    c->ebx_dirty = 1;\n", "    c->ebx_pub = ebx;\n    c->ebx_dirty = 0;\n")

    def test_reject_plain_float_store(self):
        # t stored with C's rounding instead of the control word's
        self.mutant("store", "        t = ps_f32(&c, s);", "        t = (float)s;")


class LegacyCases(SpawnProbe):
    """The kernel in Heroes V 1.6 / Hammers of Fate 2.1 against that edition's production code."""

    def test_production_pins(self):
        self.production_pins()

    def test_production_oracle(self):
        out = self.build("exact")
        result = self.run_probe(out, ("cases=%d" % LEGACY_CASES,))
        self.assertIn("PASS", result.stdout)
        print(self.edition + ": " + result.stdout.strip())

    def test_router_mode_file(self):
        self.router_mode_file()

    def test_live_switch(self):
        self.live_switch()

    def test_check_mode(self):
        self.check_mode(400)

    def test_kernel_is_the_engines_adaptation(self):
        # kernel_text() is tools/port_patches.adapt_host_source's text; no ToE address is left in its code
        with tempfile.TemporaryDirectory() as directory:
            adapted, _ = adapt_host_source(SOURCE, Path(directory), self.edition)
            text = adapted.read_text(encoding="utf-8")
        self.assertEqual(kernel_text(self.edition), text)
        mapping = address_map(self.edition)
        code = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
        used = {m[2].upper() for m in ADDRESS.finditer(code)}
        relied = set(load_contract(self.edition)["reference_addresses"][spawn_map.KERNEL_RELATIVE])
        self.assertEqual(len(relied), 25)
        self.assertFalse(used & relied, "ToE addresses left in the adapted kernel")
        self.assertLessEqual({mapping[a] for a in relied}, used)
        self.assertIn(f"#define PS_ENTRY       0x{mapping['00B10030']}u", text)

    def test_builds_for_the_phone(self):
        # the adapted kernel as the edition's engine compiles it (aarch64, the host flags, HOMM5_LEGACY_UI), -Werror
        with tempfile.TemporaryDirectory() as directory:
            adapted, extra = adapt_host_source(SOURCE, Path(directory), self.edition)
            done = subprocess.run([str(NDK_CLANG), *PHONE_FLAGS, "-DHOMM5_LEGACY_UI=1", "-Iandroid/runtime", "-Iandroid/host",
                                   *extra, "-c", str(adapted), "-o", str(Path(directory) / "kernel.o")], cwd=ROOT,
                                  capture_output=True, text=True, timeout=300)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertEqual(done.stderr.strip(), "")

    def test_kernel_branches_reached(self):
        self.branches_reached(tuple(b for b in BRANCHES if b[0] not in TOE_ONLY_BRANCHES) + LEGACY_BRANCHES, LEGACY_CASES)

    def test_reject_dropped_rounding(self):
        self.mutant("rounding", "s = ps_pc(c, s * (double)ldf(first + 0x6Cu));", "s = s * (double)ldf(first + 0x6Cu);")

    def test_reject_swapped_compare(self):
        self.mutant("compare", "ps_compare(&c, (double)first, (double)ldf(buffer + 0x14u))",
                    "ps_compare(&c, (double)ldf(buffer + 0x14u), (double)first)")

    def test_reject_late_hand_over(self):
        self.mutant("edge", "if (++c->edges >= RECOMP_YIELD_EVERY && recomp_yield_hook) {",
                    "if (++c->edges > RECOMP_YIELD_EVERY && recomp_yield_hook) {")

    def test_reject_toe_null_resource_exit(self):
        # ToE's exit for a null resource kept in 1.6/2.1 (they go on without the wrap cell)
        self.mutant("exit", "#ifndef HOMM5_LEGACY_UI\n    if (!ps_get(&c, smart, PS_RELOAD_RES, sub_004B7AA0, fx, esp0)) goto done;\n#endif\n",
                    "    if (!ps_get(&c, smart, PS_RELOAD_RES, sub_004B7AA0, fx, esp0)) goto done;\n")

    def test_reject_legacy_limit_without_a_zero_override(self):
        # the legacy limit's branch taking an override of 0 for none. (Its EAX/ECX swap against ToE is not observable:
        # the next accessor call overwrites both before anything reads them, so no mutant can catch it.)
        self.mutant("limit", "    if ((int32_t)c.eax >= 0) {\n        limit = c.eax;",
                    "    if ((int32_t)c.eax > 0) {\n        limit = c.eax;")

    def test_reject_count_not_in_eax(self):
        # the record count not left in EAX
        self.mutant("count", "        c.eax = count;                            /* 1.6/2.1 (their +0x2B8): the count goes through EAX */\n", "")

    def test_reject_toe_push_back_result(self):
        # the inlined push_back leaving EAX as ToE's 0x00585490 returns it after a growth
        old = "        ps_call(c, sub_009AB870);                 /* from the update: no 0x00585490 frame */\n"
        self.mutant("push", old, old + "        c->eax = ld32(vector + 4u) - 12u;\n")


class ParticleSpawnVanillaTest(LegacyCases, unittest.TestCase):
    edition = "vanilla"


class ParticleSpawnHofTest(LegacyCases, unittest.TestCase):
    edition = "hof"


if __name__ == "__main__":
    unittest.main()
