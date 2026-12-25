"""android/host/pick_native.c against the production bodies of the ray pick (CGScene slot 0x60, 0x00A91270) in Tribes of
the East, Heroes V 1.6 and Hammers of Fate 2.1.

The oracle is the code tools/build_android.py compiles for each edition (override_source): the pick, its tree walk, its
object list, the sphere and triangle tests, the bounds getter with its freshness checks and the result vectors' code
(UNITS). Everything behind them is a stub that does the job's visible part and records an event: the providers made on
demand 0x00A38570, the bounds rebuilt 0x00C696A0, a part's triangles 0x00C695F0, the releases 0x008C6150 / 0x008C61D0,
delete 0x00879240, the vectors' growth, and every virtual call that is not the engine's usual one. The stubs change what
a walk has read or is about to read: children, bounds, lists, the filter, the ray itself. __RTDynamicCast works on the
edition's real RTTI (the image is mapped) and is no event: the kernel leaves it out.

Both sides start from the same bytes. Compared: every guest byte but the stack below the final ESP, all eight registers
(EAX's leftover upper bytes included), the last x87 comparison, the x87 depth, control word and masks, and the events in
order, each with its arguments and a digest of the memory at that moment.

Random trees (0..60 nodes, nulls and dying nodes, empty and long lists, stale stamps, two sources, classes that are no
part, filters empty / foreign / matching, non-empty results), a quarter of them on an integer grid where the tests meet
their limits exactly, some with NaN, infinities, denormals and signed zeros; other control words. Recorded: the scene
tree of a real battle (a memory dump, private, skipped where it is missing) under the frame's own rays and random ones.
Mutants must fail. The ARM64 build of the kernel is checked for warnings with the engine's flags."""
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import unittest

from test_mmx_packed import CLANG, command, environment, pc_header
from test_static_tls import ROOT

sys.path.insert(0, str(ROOT / "tools"))
import pick_native_map as pick_map  # noqa: E402
from code_identity import image  # noqa: E402
from editions import generated_root  # noqa: E402
from port_patches import _layout_blocks, legacy_ui_branch, load_contract  # noqa: E402

SOURCE = ROOT / "android/host/pick_native.c"
EDITIONS = ("toe", "vanilla", "hof")
BODIES = ("00A91270 00A8FD00 00A8FA20 00A92CA0 00468F60 004737E0 00A8BC80 00A38680 008F1DA0 008F1DF0 008F1DC0 00578A90 "
          "00C68520 00A952C0 00A938B0 00A940F0 00A94EB0 00964BB0 00A8C540 00B6C890 00A94840").split()
# their places in the generated sources (ToE address -> the edition's)
UNITS = {
    "toe": {"game_0510.c": ["00A91270", "00A8FD00", "00A8FA20", "00A92CA0"], "game_0041.c": ["00468F60"],
            "game_0045.c": ["004737E0"], "game_0509.c": ["00A8BC80", "00A8C540"], "game_0482.c": ["00A38680"],
            "game_0395.c": ["008F1DA0", "008F1DF0", "008F1DC0"], "game_0131.c": ["00578A90"], "game_0657.c": ["00C68520"],
            "game_0511.c": ["00A952C0", "00A938B0", "00A940F0", "00A94EB0", "00A94840"], "game_0421.c": ["00964BB0"],
            "game_0580.c": ["00B6C890"]},
}
OTHER = {"vanilla": {"008F1DF0": "007DC070", "008F1DC0": "007DBF80", "00578A90": "007DC020"},
         "hof": {"008F1DF0": "00478460", "008F1DC0": "004783C0", "00578A90": "008C4740"}}
CASES = {"toe": 200000, "vanilla": 200000, "hof": 200000}
DUMPS = ROOT / "build/relay-gen129/prof18/runs"


def folder(edition):
    return ROOT / "build/tests/pick-native" / edition


_maps = {}


def address_map(edition):
    if edition == "toe":
        return {}
    if edition not in _maps:
        _maps[edition] = {**pick_map.prove(edition), **OTHER[edition]}
    return _maps[edition]


EXTRACT = r'''
import json, sys, re
from pathlib import Path
sys.path.insert(0, str(Path.cwd() / "tools"))
import build_android as builder
from editions import generated_root
spec = json.load(sys.stdin)
builder.configure_edition(spec["edition"])
builder.PGO_USE = True
builder.OUT = Path(spec["output"])
defines = [flag for flag in builder.COMMON + builder.module_compile_flags("game-x86") if flag.startswith("-DRECOMP_X87_")]
wanted, bodies = set(spec["addresses"]), {}
for unit in sorted((generated_root(spec["edition"]) / "game-x86").glob("*.c")):
    if not wanted: break
    if spec["units"] and unit.name not in spec["units"]: continue
    raw = unit.read_bytes()
    here = [a for a in wanted if ("\nvoid sub_" + a + "(void) {").encode() in raw.replace(b"\r\n", b"\n")]
    if not here: continue
    prepared, _ = builder.override_source(unit, local_xmm=True)
    text = prepared.read_bytes().replace(b"\r\n", b"\n").decode("utf-8")
    for a in here:
        start = text.index("void sub_" + a + "(void) {")
        bodies[a] = text[start:text.index("\n}\n", start) + 3]
        wanted.discard(a)
if wanted: raise SystemExit("not found: " + ", ".join(sorted(wanted)))
print(json.dumps({"bodies": bodies, "defines": defines}))
'''


def production(edition, bodies=BODIES, mapping=None, out=None, units=None):
    """{"bodies": {the edition's address: text}, "defines": [...]}: what the engine build compiles, cached by its inputs."""
    mapping = address_map(edition) if mapping is None else mapping
    out = out or folder(edition)
    out.mkdir(parents=True, exist_ok=True)
    addresses = [mapping.get(a, a) for a in bodies]
    spec = {"edition": edition, "addresses": addresses, "output": str(out / "prepared"),
            "units": sorted(units.get(edition, {})) if units else sorted(UNITS.get(edition, {})) if bodies is BODIES else []}
    digest = hashlib.sha256((EXTRACT + json.dumps(spec, sort_keys=True)).encode())
    for name in ("tools/build_android.py", "tools/protocol_transform.py", "tools/x87_locals.py", "tools/native_routes.py",
                 "tools/port_patches.py", "tools/fpu_cache.py", "tools/index_region.py", "android/runtime/recomp_types.h"):
        digest.update((ROOT / name).read_bytes())
    contract = load_contract(edition)
    digest.update(json.dumps([contract["generated_patches"], contract.get("optimizations")], sort_keys=True).encode())
    cache = out / "production.json"
    if cache.is_file():
        stored = json.loads(cache.read_text(encoding="utf-8"))
        if stored["key"] == digest.hexdigest():
            return stored["production"]
    done = subprocess.run([sys.executable, "-X", "utf8", "-B", "-c", EXTRACT], cwd=ROOT, input=json.dumps(spec),
                          capture_output=True, text=True, encoding="utf-8", timeout=1800,
                          creationflags=subprocess.CREATE_NO_WINDOW)
    if done.returncode:
        raise AssertionError(done.stdout + done.stderr)
    result = json.loads(done.stdout.splitlines()[-1])
    cache.write_text(json.dumps({"key": digest.hexdigest(), "production": result}), encoding="utf-8")
    return result


ADDRESS = re.compile(r"(0x|sub_)([0-9A-Fa-f]{8})(?![0-9A-Fa-f])")


def mapped(text, mapping):
    return ADDRESS.sub(lambda m: m[1] + mapping.get(m[2].upper(), m[2]), text) if mapping else text


def kernel_text(edition, tool, source, text=None):
    """The kernel (or a mutant) as the edition's engine compiles it: port_patches.adapt_host_source with the contract
    entries tools/<tool>_map.py proves (whether the contract has them yet or not)."""
    text = (text if text is not None else source.read_text(encoding="utf-8")).replace("\r\n", "\n")
    if edition == "toe":
        return text
    entries = tool.entries(edition)
    data = dict(load_contract(edition))
    data["addresses"] = {**data["addresses"], **entries["addresses"]}
    relative = source.relative_to(ROOT).as_posix()
    data["reference_addresses"] = {**data["reference_addresses"], relative: entries["reference_addresses"]}
    raw, replacements = _layout_blocks(legacy_ui_branch(text.encode("utf-8"), True), data, relative, edition)
    raw = ADDRESS.sub(lambda m: m[1] + (entries["addresses"].get(m[2].upper(), m[2])), raw.decode("utf-8"))
    for marker, after in replacements:
        raw = raw.replace(marker.decode(), after.decode())
    return raw


HARNESS_H = r'''#ifndef GUEST_HARNESS_H
#define GUEST_HARNESS_H
#include <stdint.h>
extern uint8_t *memory;                       /* a reservation of 4 GB */
#define VOID_GUEST_BASE ((uintptr_t)memory)
#include "recomp_types.h"
#endif
'''
HOST_H = r'''#include "harness.h"
typedef void (*void_fn)(void);
void void_dispatch_add(uint32_t va, void_fn fn);
void_fn void_dispatch_find(uint32_t va);
int void_in_image(uint32_t va);
const char *void_data_dir(void);
void void_log(const char *format, ...);
'''
ORACLE_PREFIX = '''#define RECOMP_GENERATED_CODE
#define RECOMP_LOCAL_REGS
#define RECOMP_PLAIN_MEMORY
#include "harness.h"
'''

# The machine, the guest memory and the comparison: shared with tests/test_ui_quads_native.py.
COMMON = r'''
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#undef near
#undef far
#include <assert.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "harness.h"
typedef void (*void_fn)(void);

uint8_t *memory;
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
uint64_t g_fp_round_mask, g_fp_store_mask;
void (*recomp_yield_hook)(void);
void void_lift_trap(uint32_t address, const char *instruction) { fprintf(stderr, "LIFT TRAP %08X %s\n", address, instruction ? instruction : ""); exit(3); }
int void_lift32_span(uintptr_t m, unsigned bytes, unsigned write, uint32_t pc) { (void)m; (void)bytes; (void)write; (void)pc; return 1; }

static uint64_t rng;
static uint64_t next64(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng * 0x2545F4914F6CDD1Dull; }
static uint32_t rnd(uint32_t n) { return (uint32_t)((next64() >> 32) * (uint64_t)n >> 32); }
static int one_in(uint32_t n) { return rnd(n) == 0; }
static float unit(void) { return (float)((next64() >> 40) * (1.0 / 16777216.0)); }
static inline uint32_t rd(uint32_t va) { uint32_t v; memcpy(&v, memory + va, 4); return v; }
static inline void wr(uint32_t va, uint32_t v) { memcpy(memory + va, &v, 4); }
static inline void wrf(uint32_t va, float v) { memcpy(memory + va, &v, 4); }
static inline float rdf(uint32_t va) { float v; memcpy(&v, memory + va, 4); return v; }
static float odd_float(void)
{
    static const uint32_t bits[] = {0x7FC00000, 0xFFC12345, 0x7F800001, 0x7F800000, 0xFF800000, 0x00000001, 0x807FFFFF, 0x80000000,
                                    0x00000000, 0x7F7FFFFF, 0xFF7FFFFF, 0x00800000, 0x3F800001, 0x3F7FFFFF, 0x5F000000, 0xCF000001};
    uint32_t b = one_in(3) ? (uint32_t)next64() : bits[rnd(16)]; float f; memcpy(&f, &b, 4); return f;
}

typedef struct { uint32_t start, end; } region;
static region regions[8192]; static unsigned region_count;
static unsigned seen_count[2], side;
static const char *side_name(void) { return side ? "the kernel" : "the original"; }
static uint8_t *image_start, *image_oracle; static size_t image_room;
static void commit(uint32_t start, uint32_t end)
{
    if (!VirtualAlloc(memory + (start & ~0xFFFFu), ((size_t)end - (start & ~0xFFFFu) + 0xFFFF) & ~(size_t)0xFFFF, MEM_COMMIT, PAGE_READWRITE)) { fprintf(stderr, "commit %08X %08X\n", start, end); exit(4); }
}
static LONG WINAPI fault(EXCEPTION_POINTERS *e)
{
    if (e->ExceptionRecord->ExceptionCode == 0xC0000005) fprintf(stderr, "access to guest %llX in %s\n", (unsigned long long)(e->ExceptionRecord->ExceptionInformation[1] - (uintptr_t)memory), side_name());
    return EXCEPTION_EXECUTE_HANDLER;
}
static void machine(void)
{
    SetUnhandledExceptionFilter(fault);
    memory = VirtualAlloc(NULL, 1ull << 32, MEM_RESERVE, PAGE_READWRITE);
    if (!memory) { fprintf(stderr, "reserve\n"); exit(4); }
}
static size_t copy_out(uint8_t *to) { size_t n = 0; for (unsigned i = 0; i < region_count; ++i) { memcpy(to + n, memory + regions[i].start, regions[i].end - regions[i].start); n += regions[i].end - regions[i].start; } return n; }
static void copy_in(const uint8_t *from) { size_t n = 0; for (unsigned i = 0; i < region_count; ++i) { memcpy(memory + regions[i].start, from + n, regions[i].end - regions[i].start); n += regions[i].end - regions[i].start; } }
static void room(void) { size_t n = 0; for (unsigned i = 0; i < region_count; ++i) n += regions[i].end - regions[i].start; if (n > image_room) { image_room = n + 0x10000; image_start = realloc(image_start, image_room); image_oracle = realloc(image_oracle, image_room); } }
/* the first differing guest address outside [skip_from, skip_to), or 0 */
static uint32_t difference(uint32_t skip_from, uint32_t skip_to)
{
    size_t n = 0;
    for (unsigned i = 0; i < region_count; ++i) {
        const uint32_t start = regions[i].start, size = regions[i].end - start;
        if (memcmp(memory + start, image_oracle + n, size))
            for (uint32_t k = 0; k < size; ++k)
                if (memory[start + k] != image_oracle[n + k] && !(start + k >= skip_from && start + k < skip_to)) return start + k;
        n += size;
    }
    return 0;
}
static uint64_t digest_of(uint32_t start, uint32_t end) { uint64_t h = 0xcbf29ce484222325ull; for (uint32_t a = start; a + 8 <= end; a += 8) { uint64_t w; memcpy(&w, memory + a, 8); h = (h ^ w) * 0x100000001B3ull; h ^= h >> 29; } return h; }

/* registers and x87 state a run starts from and ends with */
typedef struct { uint32_t r[8]; int cmp, sp, top; uint16_t cw, sw; unsigned bias; uint64_t masks[2], mm[8]; uint32_t mxcsr; xmm_t xmm[8]; double st[RECOMP_X87_SLOTS]; int64_t sti[RECOMP_X87_SLOTS]; uint32_t backedges; } state;
static void state_get(state *s) { memset(s, 0, sizeof *s); uint32_t r[8] = {g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi}; memcpy(s->r, r, 32); s->cmp = void_fpu_cmp; s->sp = g_fp_sp; s->top = g_fp_top; s->cw = g_fpu_cw; s->sw = g_fpu_sw; s->bias = g_fpu_top_bias; s->masks[0] = g_fp_round_mask; s->masks[1] = g_fp_store_mask; memcpy(s->mm, g_mm, 64); s->mxcsr = g_mxcsr; memcpy(s->xmm, g_xmm, sizeof g_xmm); memcpy(s->st, g_st_win, sizeof g_st_win); memcpy(s->sti, g_st_i64_win, sizeof g_st_i64_win); s->backedges = g_backedges; }
static void state_set(const state *s) { g_eax = s->r[0]; g_ecx = s->r[1]; g_edx = s->r[2]; g_ebx = s->r[3]; g_esp = s->r[4]; g_ebp = s->r[5]; g_esi = s->r[6]; g_edi = s->r[7]; void_fpu_cmp = s->cmp; g_fp_sp = s->sp; g_fp_top = s->top; g_fpu_cw = s->cw; g_fpu_sw = s->sw; g_fpu_top_bias = s->bias; g_fp_round_mask = s->masks[0]; g_fp_store_mask = s->masks[1]; memcpy(g_mm, s->mm, 64); g_mxcsr = s->mxcsr; memcpy(g_xmm, s->xmm, sizeof g_xmm); memcpy(g_st_win, s->st, sizeof g_st_win); memcpy(g_st_i64_win, s->sti, sizeof g_st_i64_win); g_backedges = s->backedges; }
static void state_random(state *s, uint32_t esp)
{
    memset(s, 0, sizeof *s);
    for (int i = 0; i < 8; ++i) s->r[i] = (uint32_t)next64();
    s->r[4] = esp; s->cmp = (int)rnd(4) - 1; s->sp = 64; s->top = (int)rnd(3);
    s->cw = 0x0C7F; if (one_in(60)) { static const uint16_t other[] = {0x027F, 0x007F, 0x0F7F, 0x047F, 0x0E7F, 0x087F}; s->cw = other[rnd(6)]; }
    s->bias = rnd(8); s->sw = (uint16_t)rnd(64); s->mxcsr = 0x1F80; s->backedges = one_in(9) ? 0xFFF0u + rnd(20) : rnd(0x10000);
    for (int i = 0; i < 8; ++i) s->mm[i] = next64();
    g_fpu_cw = s->cw; fp_cw_masks(s->cw); s->masks[0] = g_fp_round_mask; s->masks[1] = g_fp_store_mask;
}

typedef struct { uint32_t kind, arg[6]; uint64_t digest; } event;
enum { MAX_EVENTS = 60000 };
static event seen[2][MAX_EVENTS];
static uint32_t digest_from, digest_to;
static unsigned watched = ~0u; static uint8_t *watch_copy;      /* watch=N: what differs at event N */
static void watch(void)
{
    const uint32_t n = digest_to - digest_from; int shown = 0;
    if (!side) { watch_copy = realloc(watch_copy, n); memcpy(watch_copy, memory + digest_from, n); return; }
    for (uint32_t k = 0; k < n && shown < 12; k += 4) if (memcmp(watch_copy + k, memory + digest_from + k, 4)) { uint32_t v; memcpy(&v, watch_copy + k, 4); printf("  event %u: %08X is %08X, not %08X\n", watched, digest_from + k, rd(digest_from + k), v); ++shown; }
}
static event *record(uint32_t kind)
{
    if (seen_count[side] >= MAX_EVENTS) { fprintf(stderr, "events\n"); exit(5); }
    event *e = &seen[side][seen_count[side]++];
    memset(e, 0, sizeof *e); e->kind = kind; e->digest = digest_of(digest_from, digest_to);
    if (seen_count[side] == watched + 1) watch();
    return e;
}
/* values a stub makes up: the same for both sides at the same event */
static uint32_t made_up(uint32_t salt) { uint64_t x = (seen_count[side] + 1) * 0x9E3779B97F4A7C15ull ^ salt * 0xD6E8FEB86659FD93ull; x ^= x >> 32; x *= 0xD6E8FEB86659FD93ull; x ^= x >> 32; return (uint32_t)x; }
static void clobber(void) { g_eax = made_up(1); g_ecx = made_up(2); g_edx = made_up(3); void_fpu_cmp = (int)(made_up(4) & 3) - 1; }
#define RETURN(bytes) (g_esp += 4 + (bytes))
#define UNREACHED(name) void name(void) { fprintf(stderr, #name " reached\n"); exit(6); }

/* ----- the router */
static struct { uint32_t va; void_fn fn; } hooks[64]; static int hook_count, mode_original; static char data_folder[MAX_PATH];
void void_dispatch_add(uint32_t va, void_fn fn) { for (int i = 0; i < hook_count; ++i) if (hooks[i].va == va) { hooks[i].fn = fn; return; } hooks[hook_count].va = va; hooks[hook_count++].fn = fn; }
void_fn void_dispatch_find(uint32_t va) { for (int i = 0; i < hook_count; ++i) if (hooks[i].va == va) return hooks[i].fn; return NULL; }
int void_in_image(uint32_t va) { return va >= 0x00400000u && va < IMAGE_END; }
static void_fn any_function;      /* recorded scenes: the engine's functions the probe has no body of */
recomp_func_t void_resolve(uint32_t va) { void_fn f = void_dispatch_find(va); if (!f && void_in_image(va)) f = any_function; if (!f) { fprintf(stderr, "no function at %08X\n", va); exit(7); } return f; }
const char *void_data_dir(void) { return data_folder; }
static char last_log[256];
void void_log(const char *format, ...) { va_list a; va_start(a, format); vsnprintf(last_log, sizeof last_log, format, a); va_end(a); }
unsigned covered[96];
void cover(unsigned n) { ++covered[n]; }

static void load_file(const char *path, uint32_t va)
{
    FILE *f = fopen(path, "rb"); if (!f) { fprintf(stderr, "no %s\n", path); exit(4); }
    fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f); commit(va, va + (uint32_t)n); if (fread(memory + va, 1, n, f) != (size_t)n) exit(4); fclose(f);
}
'''

PROBE = r'''
enum { ARENA = 0x20000000, ARENA_END = 0x20200000, STACK_LOW = 0x70000000, ENTRY = 0x700F0000, STACK_TOP = 0x700F1000,
       VA_NEEDS = 0x7FF00010, VA_UPDATE = 0x7FF00020, VA_GETTER = 0x7FF00030, VA_SPHERES = 0x7FF00040 };
#define P_TICK 0x00F482ACu
#define V_NEEDS 0x00C68520u
#define V_GETTER 0x008F1DA0u
#define V_SPHERES 0x008F1DF0u
void sub_00A91270(void); void sub_00C68520(void); void sub_008F1DA0(void); void sub_008F1DF0(void);
void void_pick_native_init(void);
static uint32_t arena_top, spare_top;
static uint32_t make(uint32_t bytes) { uint32_t p = arena_top; arena_top += (bytes + 15) & ~15u; if (arena_top > ARENA_END - 0x40000) { fprintf(stderr, "arena\n"); exit(4); } memset(memory + p, 0, (bytes + 15) & ~15u); return p; }

/* ------------------------------------------------------------- the stubs */
/* what guest code may change under the walk: words prepared by the case */
static struct { uint32_t va, value; } changes[64]; static unsigned change_count;
static int change_rate; static uint32_t recorded_provider;
static void meddle(void)
{
    if (!change_count || made_up(7) % 100 >= (unsigned)change_rate) return;
    for (unsigned i = made_up(8) % change_count, n = 1 + made_up(9) % 3; n && i < change_count; --n, ++i) wr(changes[i].va, changes[i].value);
}
void sub_00A38570(void) { event *e = record(1); e->arg[0] = g_ecx; wr(g_ecx + 0xC, recorded_provider ? recorded_provider : rd(g_ecx + 0x30)); meddle(); clobber(); RETURN(0); }
void sub_00C696A0(void)
{
    event *e = record(2); const uint32_t p = g_ecx; e->arg[0] = p;
    wrf(p + 0x18, rdf(p + 0x18) + 0.5f); wrf(p + 0x24, rdf(p + 0x24) * (made_up(3) & 1 ? 1.25f : 0.75f));
    if (made_up(5) & 1) memory[p + 0x5C] = 0;
    for (uint32_t q = rd(p + 0x34); q != rd(p + 0x38); q += 16) wrf(q + 12, rdf(q + 12) + 0.25f);
    meddle(); clobber(); RETURN(0);
}
void sub_00C695F0(void)       /* ECX the part, EDX the vertices' vector, (the indices' vector) */
{
    event *e = record(3); e->arg[0] = g_ecx;
    const uint32_t indices = rd(g_esp + 4), n = 1 + made_up(4) % 6, v = spare_top, i = v + n * 36; spare_top = i + n * 6 + 16;
    if (spare_top > ARENA_END) { fprintf(stderr, "spare\n"); exit(4); }
    float at[3] = {rdf(FROM), rdf(FROM + 4), rdf(FROM + 8)}, to[3] = {rdf(TO), rdf(TO + 4), rdf(TO + 8)};
    for (uint32_t k = 0; k < n * 3; ++k) { const float t = (float)(made_up(10 + k / 3) % 100) * 0.01f; for (int c = 0; c < 3; ++c) wrf(v + 12 * k + 4 * c, at[c] + (to[c] - at[c]) * t + ((int)(made_up(20 + 3 * k + c) % 200) - 100) * 0.02f); uint16_t s = (uint16_t)k; memcpy(memory + i + 2 * k, &s, 2); }
    wr(g_edx, v); wr(g_edx + 4, v + n * 36); wr(g_edx + 8, v + n * 36); wr(indices, i); wr(indices + 4, i + n * 6); wr(indices + 8, i + n * 6);
    meddle(); clobber(); RETURN(4);
}
static void grow(uint32_t kind, uint32_t bytes)     /* vector insert(where, &value, 1, 1) at the end */
{
    event *e = record(kind); const uint32_t vector = g_ecx, value = rd(g_esp + 8), begin = rd(vector), used = rd(vector + 4) - begin; e->arg[0] = vector;
    const uint32_t to = spare_top; spare_top = (to + used * 2 + bytes + 31) & ~15u; if (spare_top > ARENA_END) { fprintf(stderr, "spare\n"); exit(4); }
    memmove(memory + to, memory + begin, used); memcpy(memory + to + used, memory + value, bytes); wr(vector, to); wr(vector + 4, to + used + bytes); wr(vector + 8, to + used * 2 + bytes);
    if (bytes == 12 && rd(value + 4)) wr(rd(value + 4) + 8, rd(rd(value + 4) + 8) + 1);
    clobber(); RETURN(16);
}
void sub_00B1C6E0(void) { grow(4, 4); }
void sub_00A94190(void) { grow(5, 12); }
void sub_008C6150(void) { event *e = record(6); e->arg[0] = g_ecx; meddle(); clobber(); RETURN(0); }
void sub_008C61D0(void) { event *e = record(7); e->arg[0] = g_ecx; e->arg[1] = rd(g_esp + 4); wr(g_ecx + 4, rd(g_ecx + 4) + 0x80000000u); meddle(); clobber(); RETURN(4); }
void sub_00879240(void) { event *e = record(8); e->arg[0] = rd(g_esp + 4); clobber(); RETURN(0); }
void sub_00D119FC(void)       /* __RTDynamicCast(object, 0, source, target, 0) over the image's RTTI */
{
    const uint32_t object = rd(g_esp + 4), target = rd(g_esp + 16); uint32_t result = 0;
    if (object) { const uint32_t locator = rd(rd(object) - 4), hierarchy = rd(locator + 16), count = rd(hierarchy + 8), bases = rd(hierarchy + 12); for (uint32_t i = 0; i < count; ++i) if (rd(rd(bases + 4 * i)) == target) { result = object - rd(locator + 4) + rd(rd(bases + 4 * i) + 8); break; } }
    g_ecx = made_up(2); g_edx = made_up(3); g_eax = result; RETURN(0);
}
static void needs_other(void) { event *e = record(9); const uint32_t o = g_ecx; e->arg[0] = o; meddle(); clobber(); g_eax = (g_eax & ~0xFFu) | memory[o + 0x21]; RETURN(0); }
static void update(void)
{
    event *e = record(10); const uint32_t o = g_ecx, script = rd(o + 0x28); e->arg[0] = o; e->arg[1] = rd(o + 0x10); e->arg[2] = rd(o + 4);
    if (script & 1) memory[o + 0x20] = 0;
    if (script & 2) { wr(o + 0x14, rd(o + 0x2C)); wr(o + 0x18, rd(o + 0x30)); }
    if (script & 4) wr(o + 4, rd(o + 4) - 1);               /* an owner lets go */
    meddle(); clobber(); RETURN(0);
}
static void getter_other(void) { event *e = record(11); const uint32_t p = g_ecx; e->arg[0] = p; meddle(); clobber(); g_eax = p + 0x18; RETURN(0); }
static void spheres_other(void) { event *e = record(12); const uint32_t p = g_ecx; e->arg[0] = p; clobber(); g_eax = p + 0x34; RETURN(0); }

static void slot_other(void) { event *e = record(13); e->arg[0] = g_ecx; clobber(); g_eax = made_up(6) & 1; RETURN(0); }

/* ----------------------------------------------------------- a random case */
static const uint32_t part_tables[] = {PART_TABLES};
static uint32_t all_nodes[256], all_objects[512], owners[64]; static unsigned node_count, object_count, owner_count, depth_limit;
static int grid, wild; static float near_from[3], near_to[3];
static uint32_t v_provider, v_combiner;
static float coordinate(int axis) { const float t = unit(); float v = near_from[axis] + (near_to[axis] - near_from[axis]) * t; v += (unit() - 0.5f) * 30.0f; if (grid) v = floorf(v); if (wild && one_in(20)) v = odd_float(); return v; }
static uint32_t vector_of(uint32_t n, uint32_t bytes) { const uint32_t v = make(12); const uint32_t d = make((n + 1) * bytes); wr(v, d); wr(v + 4, d + n * bytes); wr(v + 8, d + n * bytes); return v; }
static uint32_t make_parts(uint32_t to, uint32_t *end)
{
    const uint32_t n = one_in(12) ? 0 : 1 + rnd(one_in(10) ? 40 : 5), list = make(4 * n + 4);
    for (uint32_t i = 0; i < n; ++i) {
        if (one_in(40)) { wr(list + 4 * i, 0); continue; }
        const uint32_t part = make(0xB0); wr(list + 4 * i, part);
        wr(part, one_in(60) ? OTHER_TABLE : part_tables[rnd(sizeof part_tables / 4)]); wr(part + 0xA0, one_in(3) ? 0 : owners[rnd(owner_count)]);
    }
    *end = list + 4 * n; (void)to; return list;
}
static uint32_t make_combiner(uint32_t tick)
{
    const uint32_t c = make(0x40); uint32_t end, b = make_parts(c, &end);
    wr(c, one_in(8) ? v_combiner : COMBINER_TABLE); wr(c + 4, one_in(80) ? 0 : 1 + rnd(4) + (one_in(9) ? 0x100000u * rnd(9) : 0)); wr(c + 8, 1 + rnd(5));
    wr(c + 0xC, one_in(3) ? tick - rnd(50000) : tick); wr(c + 0x10, rnd(1000)); wr(c + 0x14, b); wr(c + 0x18, end); memory[c + 0x20] = one_in(3); memory[c + 0x21] = one_in(2) ? (uint8_t)next64() : 0;
    wr(c + 0x28, rnd(4) | (one_in(20) ? 4 : 0)); wr(c + 0x2C, make_parts(c, &end)); wr(c + 0x30, end); return c;
}
static uint32_t make_provider(uint32_t combiner, uint32_t tick)
{
    const uint32_t p = make(0x60), second = one_in(6) ? make_combiner(tick) : 0, n = 41;
    wr(p, one_in(12) ? v_provider : PROVIDER_TABLE); for (int c = 0; c < 3; ++c) wrf(p + 0x18 + 4 * c, coordinate(c));
    float r = grid ? (float)rnd(9) : unit() * unit() * 25.0f; if (wild && one_in(20)) r = odd_float(); wrf(p + 0x24, r);
    const uint32_t spheres = make(n * 16); wr(p + 0x34, spheres); wr(p + 0x38, spheres + n * 16); for (uint32_t i = 0; i < n; ++i) { for (int c = 0; c < 3; ++c) wrf(spheres + 16 * i + 4 * c, coordinate(c)); wrf(spheres + 16 * i + 12, unit() * 12.0f); }
    const uint32_t source = one_in(9) ? make_combiner(tick) : combiner;
    wr(p + 0x40, source); wr(p + 0x44, rd(source + 0x10) - one_in(12)); wr(p + 0x4C, second); if (second) wr(p + 0x50, rd(second + 0x10) - one_in(5)); memory[p + 0x5C] = one_in(20); return p;
}
static uint32_t make_list(uint32_t tick)
{
    const uint32_t head = make(16); uint32_t last = head; wr(head, head); wr(head + 4, head);
    for (uint32_t n = one_in(3) ? 0 : rnd(one_in(15) ? 12 : 3); n; --n) {
        const uint32_t link = make(16), object = object_count && one_in(12) ? all_objects[rnd(object_count)] : make(0xA0);
        if (!rd(object + 0x24)) { const uint32_t c = make_combiner(tick), p = make_provider(c, tick); wr(object + 0x24, c); wr(object + 0x30, p); wr(object + 0xC, one_in(12) ? 0 : p); if (object_count < 512) all_objects[object_count++] = object; }
        wr(last, link); wr(link + 4, last); wr(link, head); wr(head + 4, link); wr(link + 8, object); last = link;
    }
    return head;
}
static uint32_t make_node(unsigned depth, uint32_t tick)
{
    const uint32_t n = make(0x90); all_nodes[node_count++] = n;
    wr(n + 4, one_in(30) ? 0x80000000u | rnd(9) : 1 + rnd(9));
    float size = grid ? (float)(1u << rnd(6)) : unit() * (depth ? 40.0f : 200.0f); if (wild && one_in(15)) size = odd_float();
    for (int c = 0; c < 3; ++c) wrf(n + 0xC + 4 * c, coordinate(c) - (wild ? 0 : size * 0.5f)); wrf(n + 0x18, size);
    wr(n + 0x58, make_list(tick)); wr(n + 0x74, make_list(tick));
    if (depth < depth_limit) for (uint32_t i = 0; i < 8 && node_count < 60; ++i) if (one_in(i == 7 ? 2 : 3)) wr(n + 0x1C + 4 * i, make_node(depth + 1, tick));
    return n;
}
static void random_ray(uint32_t from, uint32_t to)
{
    grid = one_in(4); wild = one_in(12);
    for (int c = 0; c < 3; ++c) { near_from[c] = (unit() - 0.5f) * 200.0f; near_to[c] = near_from[c] + (unit() - 0.5f) * (one_in(4) ? 4.0f : 160.0f); if (grid) { near_from[c] = floorf(near_from[c]); near_to[c] = floorf(near_to[c]); } }
    if (grid && one_in(2)) { const int keep = rnd(3); for (int c = 0; c < 3; ++c) if (c != keep) near_to[c] = near_from[c]; if (one_in(2)) near_to[keep] = near_from[keep] + (float)(1 << rnd(6)); }
    if (one_in(60)) memcpy(near_to, near_from, 12);
    if (one_in(200)) for (int c = 0; c < 3; ++c) near_to[c] = near_from[c] + (unit() - 0.5f) * 1e-11f;
    for (int c = 0; c < 3; ++c) { wrf(from + 4 * c, wild && one_in(12) ? odd_float() : near_from[c]); wrf(to + 4 * c, wild && one_in(12) ? odd_float() : near_to[c]); }
}
/* A ray that meets a child's sphere (or an object's) at a limit, give or take a few units in the last place. */
static double chopped(double v) { uint64_t b; memcpy(&b, &v, 8); b &= 0xFFFFFFFFE0000000ull; memcpy(&v, &b, 8); return v; }
static float nudged(float v) { int32_t b; memcpy(&b, &v, 4); if (b & 0x7FFFFFFF) b += (int32_t)rnd(7) - 3; memcpy(&v, &b, 4); return v; }
static void limit_case(uint32_t scene, uint32_t tick)
{
    const uint32_t root = rd(scene + 0x14), object = make(0xA0), head = make(16), link = make(16), combiner = make_combiner(tick), provider = make_provider(combiner, tick);
    if (!root) return;
    wr(root + 4, 1); for (int c = 0; c < 3; ++c) wrf(root + 0xC + 4 * c, -4096.0f); wrf(root + 0x18, 8192.0f);
    wr(provider, PROVIDER_TABLE); wr(combiner, COMBINER_TABLE); wr(combiner + 4, 3); wr(combiner + 0xC, tick); memory[combiner + 0x20] = 1; memory[provider + 0x5C] = 0; wr(provider + 0x40, combiner); wr(provider + 0x44, rd(combiner + 0x10)); wr(provider + 0x4C, 0);
    const uint32_t stale = make_combiner(tick - 1); wr(stale, COMBINER_TABLE); wr(stale + 4, 3); wr(stale + 0xC, tick - 1); memory[stale + 0x20] = 1;       /* seen as soon as the sphere is hit */
    wr(object + 0xC, provider); wr(object + 0x24, stale); wr(object + 0x30, provider); wr(head, link); wr(head + 4, link); wr(link, head); wr(link + 4, head); wr(link + 8, object);
    const int axis = rnd(3), kind = rnd(3), of_node = one_in(3) ? 0 : 1; float centre[3], radius;
    if (of_node) {
        const uint32_t child = make(0x90), place = rnd(8); wr(child + 4, 1); wr(child + 0x58, head); wr(child + 0x74, head); wr(root + 0x1C + 4 * place, child);
        const float size = 0.5f + unit() * 60.0f; const double half = chopped((double)size * 0.5), across = chopped((double)0x1.bb67aep+0 * size); wrf(child + 0x18, size);
        for (int c = 0; c < 3; ++c) { const float at = c == axis && one_in(2) ? -(float)half : (unit() - 0.5f) * 200.0f; wrf(child + 0xC + 4 * c, at); centre[c] = (float)chopped(half + at); }
        radius = (float)chopped(chopped(across * 0.25) + chopped(across * 0.5));
        wrf(provider + 0x18, centre[0]); wrf(provider + 0x1C, centre[1]); wrf(provider + 0x20, centre[2]); wrf(provider + 0x24, 1000.0f);
    } else {
        wr(root + 0x58, head); radius = one_in(2) ? (float)(1 + rnd(20)) : unit() * 30.0f; for (int c = 0; c < 3; ++c) { centre[c] = one_in(2) ? 0.0f : (unit() - 0.5f) * 200.0f; wrf(provider + 0x18 + 4 * c, centre[c]); } wrf(provider + 0x24, radius);
    }
    const int beside = (axis + 1 + rnd(2)) % 3, sign = one_in(2) ? 1 : -1; const float off = kind == 2 ? nudged(radius) : one_in(3) ? 0.0f : radius * unit();
    const double left = chopped(chopped((double)radius * radius) - chopped((double)off * off)), span = left > 0 ? chopped(sqrt(left)) : 0.0;
    memcpy(near_from, centre, 12); near_from[beside] = centre[beside] + off; memcpy(near_to, near_from, 12);
    if (kind == 0) { near_from[axis] = one_in(2) && centre[axis] * sign > span ? 0.0f : centre[axis] - sign * (float)(span + 1.0 + unit() * 90.0f); near_to[axis] = nudged((float)(centre[axis] - sign * span)); }
    else if (kind == 1) { near_from[axis] = nudged((float)(centre[axis] + sign * span)); near_to[axis] = one_in(2) ? near_from[axis] * 3.0f : near_from[axis] + sign * 64.0f; }
    else { near_from[axis] = centre[axis] - sign * (radius + 5.0f); near_to[axis] = centre[axis] + sign * (radius + 5.0f); }
    if (of_node && one_in(12)) {      /* so far away that its place along the ray is no float */
        const uint32_t child = rd(root + 0x1C + 4 * 7) ? rd(root + 0x1C + 4 * 7) : rd(root + 0x1C); if (child) { wrf(child + 0xC + 4 * axis, 3.0e38f); wrf(child + 0xC + 4 * beside, 3.0e38f); }
        for (int c = 0; c < 3; ++c) { near_from[c] = 0.0f; near_to[c] = c == axis || c == beside ? 1.0f + unit() * 50.0f : 0.0f; } near_to[beside] = near_to[axis];
    }
    for (int c = 0; c < 3; ++c) { wrf(FROM + 4 * c, near_from[c]); wrf(TO + 4 * c, near_to[c]); }
}
static void random_filter(uint32_t filter)
{
    const uint32_t n = one_in(3) ? 0 : 1 + rnd(one_in(6) ? 30 : 4), d = make(4 * n + 4); wr(filter, d); wr(filter + 4, d + 4 * n); wr(filter + 8, d + 4 * n);
    for (uint32_t i = 0; i < n; ++i) wr(d + 4 * i, one_in(3) ? make(16) : one_in(25) ? 0 : owners[rnd(owner_count)]);
}
static void results(uint32_t hits, uint32_t positions)
{
    uint32_t n = one_in(3) ? rnd(5) : 0, spare = rnd(4), d = make(4 * (n + spare) + 4); wr(hits, n + spare ? d : 0); wr(hits + 4, n + spare ? d + 4 * n : 0); wr(hits + 8, n + spare ? d + 4 * (n + spare) : 0); for (uint32_t i = 0; i < n; ++i) wr(d + 4 * i, rnd(99));
    n = one_in(3) ? rnd(5) : 0; spare = rnd(4); d = make(12 * (n + spare) + 12); wr(positions, n + spare ? d : 0); wr(positions + 4, n + spare ? d + 12 * n : 0); wr(positions + 8, n + spare ? d + 12 * (n + spare) : 0); for (uint32_t i = 0; i < n; ++i) { wr(d + 12 * i, rnd(99)); const uint32_t o = one_in(4) ? 0 : owners[rnd(owner_count)]; wr(d + 12 * i + 4, o); if (o) wr(o + 8, rd(o + 8) + 1); }
}
static void random_changes(uint32_t filter)
{
    change_count = 0; change_rate = one_in(3) ? 60 : 0; if (!change_rate) return;
#define CHANGE(a, v) (changes[change_count].va = (a), changes[change_count++].value = (v))
    for (int i = 0; i < 24; ++i) {
        const uint32_t n = all_nodes[rnd(node_count)]; float f;
        switch (rnd(7)) {
        case 0: CHANGE(n + 0x1C + 4 * rnd(8), 0); break;
        case 1: f = unit() * 60.0f; memcpy(&changes[change_count].value, &f, 4); changes[change_count++].va = n + 0x18; break;
        case 2: f = coordinate(rnd(3)); memcpy(&changes[change_count].value, &f, 4); changes[change_count++].va = n + 0xC + 4 * rnd(3); break;
        case 3: CHANGE(rd(filter + 4) != rd(filter) ? rd(filter) + 4 * rnd((rd(filter + 4) - rd(filter)) / 4) : ARENA, owners[rnd(owner_count)]); break;
        case 4: if (object_count) { const uint32_t p = rd(all_objects[rnd(object_count)] + 0x30); f = unit() * 40.0f; memcpy(&changes[change_count].value, &f, 4); changes[change_count++].va = p + 0x24; } break;
        case 5: if (one_in(2)) { f = one_in(2) ? near_to[1] + unit() : near_to[1] + (unit() - 0.5f) * 200.0f; memcpy(&changes[change_count].value, &f, 4); changes[change_count++].va = TO + 4; } break;
        case 6: if (one_in(3)) CHANGE(filter + 4, rd(filter)); break;
        }
    }
}
static void random_case(uint32_t *scene)
{
    arena_top = ARENA + 0x100; const uint32_t tick = 1000 + rnd(100000); wr(P_TICK, tick);
    v_provider = make(0x40); wr(v_provider + 0x24, VA_GETTER); wr(v_provider + 0x28, one_in(2) ? VA_SPHERES : V_SPHERES); v_combiner = make(0x40); wr(v_combiner + 0x1C, VA_NEEDS); wr(v_combiner + 0x20, VA_UPDATE);
    owner_count = 1 + rnd(40); for (unsigned i = 0; i < owner_count; ++i) { owners[i] = make(16); wr(owners[i] + 4, rnd(4)); wr(owners[i] + 8, 1 + rnd(9)); }
    random_ray(FROM, TO); node_count = object_count = 0; depth_limit = rnd(5); *scene = make(0x40); wr(*scene + 0x14, one_in(50) ? 0 : make_node(0, tick));
    if (!node_count) all_nodes[node_count++] = make(0x90);
    if (one_in(4)) limit_case(*scene, tick);
    random_filter(FILTER); results(HITS, POSITIONS); random_changes(FILTER);
}
/* -------------------------------------------------------------- one case */
static void_fn pick_entry;
static unsigned long long compared, total_events, reported, quiet;
static FILE *dump_file; static unsigned dump_left;
static int run(uint64_t number, uint32_t scene, int is_recorded)
{
    state first, after[2]; state_random(&first, ENTRY); first.r[1] = scene;
    const uint32_t args[6] = {RECOMP_RETADDR, FROM, TO, FILTER, HITS, POSITIONS};
    for (int i = 0; i < 6; ++i) wr(ENTRY + 4 * i, args[i]);
    room(); copy_out(image_start); const uint32_t spare = ARENA_END - 0x40000; seen_count[0] = seen_count[1] = 0;
    side = 0; spare_top = spare; state_set(&first); sub_00A91270(); state_get(&after[0]); copy_out(image_oracle);
    copy_in(image_start); side = 1; spare_top = spare; state_set(&first); pick_entry(); state_get(&after[1]);
    static const char *const names[] = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"};
    const char *wrong = NULL; char text[200];
    for (unsigned i = 0; i < seen_count[0] && i < seen_count[1] && !wrong; ++i) if (memcmp(&seen[0][i], &seen[1][i], sizeof(event))) { snprintf(text, sizeof text, "event %u: kind %u/%u ecx %08X/%08X digest %d", i, seen[0][i].kind, seen[1][i].kind, seen[0][i].arg[0], seen[1][i].arg[0], seen[0][i].digest == seen[1][i].digest); wrong = text; }
    if (!wrong && seen_count[0] != seen_count[1]) { snprintf(text, sizeof text, "events %u/%u", seen_count[0], seen_count[1]); wrong = text; }
    for (int i = 0; i < 8 && !wrong; ++i) if (after[0].r[i] != after[1].r[i]) { snprintf(text, sizeof text, "%s %08X/%08X", names[i], after[0].r[i], after[1].r[i]); wrong = text; }
    if (!wrong && (after[0].cmp != after[1].cmp || after[0].top != after[1].top || after[0].cw != after[1].cw || after[0].sw != after[1].sw || memcmp(after[0].masks, after[1].masks, 16) || memcmp(after[0].mm, after[1].mm, 64) || memcmp(after[0].xmm, after[1].xmm, sizeof g_xmm))) { snprintf(text, sizeof text, "x87 cmp %d/%d top %d/%d", after[0].cmp, after[1].cmp, after[0].top, after[1].top); wrong = text; }
    if (!wrong) { const uint32_t at = difference(STACK_LOW, after[0].r[4]); if (at) { snprintf(text, sizeof text, "memory %08X", at); wrong = text; } }
    if (wrong && watched != ~0u) for (unsigned i = watched > 8 ? watched - 8 : 0; i <= watched + 1; ++i) printf("  %u: %u %08X %08X | %u %08X %08X\n", i, seen[0][i].kind, seen[0][i].arg[0], seen[0][i].arg[1], seen[1][i].kind, seen[1][i].arg[0], seen[1][i].arg[1]);
    if (wrong) { printf("FAIL case %llu%s: %s (cw %04X, filter %u, events %u)\n", (unsigned long long)number, is_recorded ? " (recorded)" : "", wrong, first.cw, (rd(FILTER + 4) - rd(FILTER)) / 4, seen_count[0]); return 1; }
    if (dump_file && dump_left && !seen_count[0] && first.cw == 0x0C7F) {   /* no guest call: a case for the ARM64 run */
        --dump_left; const uint32_t head[2] = {RECOMP_X87_SLOTS, region_count}; fwrite(head, 4, 2, dump_file); size_t n = 0;
        for (int k = 0; k < 2; ++k) { const state *s = k ? &after[0] : &first; const uint32_t w[14] = {s->r[0], s->r[1], s->r[2], s->r[3], s->r[4], s->r[5], s->r[6], s->r[7], (uint32_t)s->cmp, (uint32_t)s->top, s->bias, s->sw, s->cw, s->backedges}; fwrite(w, 4, 14, dump_file); }
        for (unsigned i = 0; i < region_count; ++i) { const uint32_t size = regions[i].end - regions[i].start; fwrite(&regions[i], 4, 2, dump_file); fwrite(image_start + n, 1, size, dump_file); fwrite(image_oracle + n, 1, size, dump_file); n += size; }
    }
    ++compared; total_events += seen_count[0]; reported += after[0].r[0] & 1; quiet += !seen_count[0]; return 0;
}
static uint32_t recorded_scene, recorded_tick; static uint32_t recorded_owner[4096]; static unsigned recorded_owners, recorded_rays; static float recorded_ray[256][6];
static void load_recorded(const char *path)
{
    FILE *f = fopen(path, "rb"); if (!f) { fprintf(stderr, "no %s\n", path); exit(4); } uint32_t h[6]; fread(h, 4, 6, f); recorded_provider = h[5]; recorded_scene = h[0]; recorded_tick = h[1]; recorded_owners = h[2]; recorded_rays = h[3]; fread(recorded_owner, 4, recorded_owners, f); fread(recorded_ray, 24, recorded_rays, f);
    for (uint32_t i = 0; i < h[4]; ++i) { uint32_t r[2]; fread(r, 4, 2, f); commit(r[0], r[1]); fread(memory + r[0], 1, r[1] - r[0], f); if (r[1] > IMAGE_END) { regions[region_count].start = r[0]; regions[region_count++].end = r[1]; } }
    fclose(f);
}
int main(int argc, char **argv)
{
    uint64_t cases = 1000, start = 1; const char *record_path = NULL, *rays_path = NULL; int print_cover = 0;
    GetCurrentDirectoryA(MAX_PATH, data_folder);
    for (int i = 1; i < argc; ++i) { if (!strncmp(argv[i], "cases=", 6)) cases = strtoull(argv[i] + 6, 0, 10); if (!strncmp(argv[i], "start=", 6)) start = strtoull(argv[i] + 6, 0, 10); if (!strncmp(argv[i], "record=", 7)) record_path = argv[i] + 7; if (!strncmp(argv[i], "watch=", 6)) watched = (unsigned)strtoul(argv[i] + 6, 0, 10); if (!strcmp(argv[i], "cover")) print_cover = 1;
        if (!strncmp(argv[i], "dump=", 5)) dump_file = fopen(argv[i] + 5, "wb"); if (!strncmp(argv[i], "dumps=", 6)) dump_left = (unsigned)strtoul(argv[i] + 6, 0, 10); if (!strncmp(argv[i], "rays=", 5)) rays_path = argv[i] + 5; }
    machine(); commit(ARENA, ARENA_END); commit(STACK_LOW, STACK_TOP); load_file("../image.bin", 0x00400000);
    void_dispatch_add(0x00A91270u, sub_00A91270); void_pick_native_init(); pick_entry = void_dispatch_find(0x00A91270u);
    void_dispatch_add(V_NEEDS, sub_00C68520); void_dispatch_add(V_GETTER, sub_008F1DA0); void_dispatch_add(V_SPHERES, sub_008F1DF0); void_dispatch_add(rd(COMBINER_TABLE + 0x20), update);
    void_dispatch_add(VA_NEEDS, needs_other); void_dispatch_add(VA_UPDATE, update); void_dispatch_add(VA_GETTER, getter_other); void_dispatch_add(VA_SPHERES, spheres_other);
    int failed = 0;
    if (!record_path) {
        for (uint64_t n = start; n < start + cases && failed < 5; ++n) {
            rng = n * 0x9E3779B97F4A7C15ull + 1; next64(); next64(); uint32_t scene; random_case(&scene);
            region_count = 3; regions[0].start = ARENA; regions[0].end = (arena_top + 0xFFF) & ~0xFFFu; regions[1].start = P_TICK & ~0xFFFu; regions[1].end = (P_TICK & ~0xFFFu) + 0x1000; regions[2].start = ENTRY - 0x4000; regions[2].end = STACK_TOP;
            digest_from = ARENA; digest_to = arena_top; memset(memory + ENTRY - 0x4000, 0xA5, 0x4000); failed += run(n, scene, 0);
        }
    } else {
        any_function = slot_other; region_count = 3; load_recorded(record_path);
        if (rays_path) { FILE *f = fopen(rays_path, "rb"); recorded_rays = (unsigned)fread(recorded_ray, 24, 256, f); fclose(f); } regions[0].start = ARENA; regions[0].end = ARENA + 0x4000; regions[1].start = P_TICK & ~0xFFFu; regions[1].end = regions[1].start + 0x1000; regions[2].start = ENTRY - 0x4000; regions[2].end = STACK_TOP;
        room(); uint8_t *pristine = malloc(image_room); memset(memory + ARENA, 0, 0x4000); copy_out(pristine); digest_from = ARENA; digest_to = ARENA + 0x4000;
        for (uint64_t n = start; n < start + cases && failed < 5; ++n) {
            rng = n * 0x9E3779B97F4A7C15ull + 7; next64(); next64(); copy_in(pristine); arena_top = ARENA + 0x100; wr(P_TICK, recorded_tick + (one_in(2) || rays_path ? 0 : 1)); change_count = 0;
            float *r = recorded_ray[n % recorded_rays]; for (int c = 0; c < 6; ++c) wrf((c < 3 ? FROM : TO) + 4 * (c % 3), r[c] + (n - start < recorded_rays || rays_path ? 0.0f : c < 3 ? (unit() - 0.5f) * 6.0f : (unit() - 0.5f) * 90.0f));
            const uint32_t k = n - start < recorded_rays || one_in(2) ? 0 : 1 + rnd(12), d = make(4 * k + 4); wr(FILTER, d); wr(FILTER + 4, d + 4 * k); wr(FILTER + 8, d + 4 * k); for (uint32_t i = 0; i < k; ++i) wr(d + 4 * i, recorded_owner[rnd(recorded_owners)]);
            for (int i = 0; i < 6; ++i) wr(HITS + 4 * i, 0);
            failed += run(n, recorded_scene, 1);
        }
    }
    if (dump_file) fclose(dump_file);
    printf("%s %llu cases, %llu events, %llu with a hit, %llu without a guest call; %s\n", failed ? "FAILED" : "PASS", compared, total_events, reported, quiet, last_log);
    if (print_cover) for (int i = 0; i < 96; ++i) if (covered[i]) printf("cover %d %u\n", i, covered[i]);
    return failed != 0;
}
'''


def flags():
    return [CLANG, "/nologo", "/W0", "/O2", "/std:c11", "/D_CRT_SECURE_NO_WARNINGS", "/clang:--target=x86_64-pc-windows-msvc",
            "/clang:-fno-strict-aliasing", "/clang:-fwrapv", "/clang:-ffp-contract=off", "/clang:-fno-math-errno"]


def write_changed(path, data):
    if not path.is_file() or path.read_bytes() != data:
        path.write_bytes(data)


class Probe:
    """An edition's oracle and probe, compiled once; kernels (the exact one, a counted copy, mutants) linked to them."""

    def __init__(self, edition, tool, source, bodies, mapping, base, entry, probe, defines, units=None):
        self.edition, self.tool, self.source, self.base = edition, tool, source, base
        base.mkdir(parents=True, exist_ok=True)
        self.env, self.linker = environment("x64")
        made = production(edition, bodies, mapping, base, units)
        # production routes some leaves past the call protocol by another name (tools/native_routes.py): the same body
        self.bodies = {a: text.replace("void_leaf_dispatch_", "sub_") for a, text in made["bodies"].items()}
        referenced = sorted({n for body in self.bodies.values() for n in re.findall(r"\bsub_([0-9A-F]{8})\b", body)})
        oracle = ORACLE_PREFIX + "".join(f"void sub_{n}(void);\n" for n in referenced) + "\n".join(self.bodies.values())
        model = "".join("#define " + f[2:].replace("=", " ", 1) + "\n" for f in made["defines"])
        write_changed(base / "image.bin", image(edition).memory)
        self.shared = {"harness.h": HARNESS_H, "model.h": model, "host.h": HOST_H,
                       "instruction_math.h": (ROOT / "android/runtime/instruction_math.h").read_text(encoding="utf-8"),
                       "recomp_types.h": '#include "model.h"\n' + pc_header((ROOT / "android/runtime/recomp_types.h").read_text()),
                       "native_mode.h": (ROOT / "android/host/native_mode.h").read_text(encoding="utf-8")}
        head = f"#define IMAGE_END 0x{image(edition).base + image(edition).size:08X}u\n" + defines
        probe = head + mapped(COMMON + probe, mapping)
        known = set(self.bodies) | set(re.findall(r"^(?:static )?void sub_([0-9A-F]{8})\(void\)(?!;)", probe, re.M))
        probe += "".join(f"UNREACHED(sub_{n})\n" for n in referenced if n not in known)
        files = {**self.shared, "oracle.c": oracle, "probe.c": probe}
        stamp = hashlib.sha256("".join(files.values()).encode()).hexdigest()
        if not (base / "stamp").is_file() or (base / "stamp").read_text() != stamp:
            for name, text in files.items():
                (base / name).write_text(text, encoding="utf-8")
            for name in ("oracle", "probe"):
                command([*flags(), "/c", name + ".c", f"/Fo{name}.obj"], base, self.env)
            (base / "stamp").write_text(stamp)
        self.stamp = stamp

    def build(self, label, text=None):
        out = self.base / label
        out.mkdir(parents=True, exist_ok=True)
        files = {**self.shared, "kernel.c": kernel_text(self.edition, self.tool, self.source, text)}
        stamp = hashlib.sha256(("".join(files.values()) + self.stamp).encode()).hexdigest()
        if not (out / "stamp").is_file() or (out / "stamp").read_text() != stamp or not (out / "probe.exe").is_file():
            for name, content in files.items():
                (out / name).write_text(content, encoding="utf-8")
            legacy = [] if self.edition == "toe" else ["/DHOMM5_LEGACY_UI"]
            command([*flags(), *legacy, "/c", "kernel.c", "/Fokernel.obj"], out, self.env)
            command([self.linker, "/nologo", str(self.base / "probe.obj"), str(self.base / "oracle.obj"), "kernel.obj",
                     "/OUT:probe.exe", "/STACK:16777216"], out, self.env)
            (out / "stamp").write_text(stamp)
        return out

    def run(self, out, *args, timeout=900):
        return subprocess.run([str(out / "probe.exe"), *map(str, args)], cwd=out, env=self.env, text=True, capture_output=True,
                              timeout=timeout, creationflags=subprocess.CREATE_NO_WINDOW)


# --------------------------------------------------------------------- the pick
def pick_probe(edition):
    im = image(edition)
    mapping = address_map(edition)
    types = [int(mapping.get(t, t), 16) for t in ("00F272C0", "00F45F9C")]
    tables = [v for _, v in pick_map.part_classes(im, *types)]
    provider, combiner = (pick_map.one_vtable(im, n) for n in (".?AVCVBCombiner@NGScene@@", ".?AVCPerMaterialCombiner@NGScene@@"))
    defines = ("#define PART_TABLES " + ", ".join(f"0x{v:X}u" for v in tables) + f"\n#define PROVIDER_TABLE 0x{provider:X}u\n"
               f"#define COMBINER_TABLE 0x{combiner:X}u\n#define OTHER_TABLE PROVIDER_TABLE\n"
               "#define FROM 0x20000010u\n#define TO 0x20000020u\n#define FILTER 0x20000030u\n#define HITS 0x20000040u\n"
               "#define POSITIONS 0x2000004Cu\n")
    return Probe(edition, pick_map, SOURCE, BODIES, mapping, folder(edition), "00A91270", PROBE, defines, UNITS)


def record_scene(edition, path):
    """The scene tree of the edition's battle dump and the frame's camera rays as the probe reads them; None without one."""
    analysis = ROOT / "build/relay-gen129/an"
    dumps = sorted((DUMPS / f"{edition}-battle").glob("attempt-*/battle.mem"), key=lambda p: p.stat().st_mtime)
    if not dumps or not (analysis / "census.py").is_file():
        return None
    if path.is_file() and path.stat().st_mtime > dumps[-1].stat().st_mtime:
        return path
    sys.path.insert(0, str(analysis))
    import census
    m = census.Memory(dumps[-1])
    u = m.u32
    im, mapping = image(edition), address_map(edition)
    scene_tables = pick_map.vtables(im, ".?AVCGScene@NGScene@@")
    pick = int(mapping.get("00A91270", "00A91270"), 16)
    table = [t for t in scene_tables if im.u32(t + 0x60) == pick][0]
    best = None
    import numpy as np
    for va, data in m.parts:
        words = np.frombuffer(data[:len(data) & ~3].tobytes(), "<u4")
        for i in np.nonzero(words == table)[0]:
            scene = va + 4 * int(i)
            if im.in_image(scene):
                continue
            root = u(scene + 0x14)
            pages, owners, objects, todo = {scene >> 12, (scene + 0x40) >> 12}, set(), [], [root]
            def touch(a, n):
                pages.update(range(a >> 12, ((a + n - 1) >> 12) + 1))
            while todo:
                n = todo.pop()
                if not n:
                    continue
                touch(n, 0x90)
                if m.read(n + 7, 1)[0] & 0x80:
                    continue
                for l in (0x58, 0x74):
                    head = u(n + l)
                    touch(head, 12)
                    c = u(head)
                    while c != head:
                        touch(c, 12)
                        objects.append(u(c + 8))
                        c = u(c)
                todo += [u(n + 0x1C + 4 * k) for k in range(8)]
            ready = True
            for o in objects:
                touch(o, 0xA0)
                p, c = u(o + 0xC), u(o + 0x24)
                touch(c, 0x40)
                a, b = u(c + 0x14), u(c + 0x18)
                touch(a, max(4, b - a))
                for q in range(a, b, 4):
                    part = u(q)
                    touch(part, 0xA4)
                    w = u(part + 0xA0)
                    if w:
                        owners.add(w)
                        touch(w, 12)
                if p:
                    touch(p, 0x60)
                    touch(u(p + 0x34), max(4, u(p + 0x38) - u(p + 0x34)))
                    for s in (u(p + 0x40), u(p + 0x4C)):
                        if s:
                            touch(s, 0x40)
            providers = [u(o + 0xC) for o in objects if u(o + 0xC)]
            if providers and (best is None or len(providers) > best[0]):
                best = (len(providers), scene, pages, sorted(owners), providers[0])
    if best is None or best[0] < 50:
        return None
    count, scene, pages, owners, provider = best
    # rays from above the field to the places of the objects, as the battle screen shoots them
    rays = []
    centre = struct.unpack("<4f", m.read(u(scene + 0x14) + 0xC, 16))
    camera = (centre[0] + centre[3] * 0.5, centre[1] + centre[3] * 0.25, centre[2] + centre[3] * 0.5 + 40.0)
    todo = [u(scene + 0x14)]
    while todo and len(rays) < 60:
        n = todo.pop()
        if not n or m.read(n + 7, 1)[0] & 0x80:
            continue
        x, y, z, s = struct.unpack("<4f", m.read(n + 0xC, 16))
        rays.append((*camera, x + s / 2, y + s / 2, z + s / 2))
        todo += [u(n + 0x1C + 4 * k) for k in range(8)]
    runs = []
    for p in sorted(pages):
        if im.in_image(p << 12):
            continue
        if runs and runs[-1][1] == p:
            runs[-1][1] = p + 1
        else:
            runs.append([p, p + 1])
    tick = int(mapping.get("00F482AC", "00F482AC"), 16)
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "wb") as f:
        f.write(struct.pack("<6I", scene, u(tick), len(owners), len(rays), len(runs), provider) + struct.pack(f"<{len(owners)}I", *owners))
        for r in rays:
            f.write(struct.pack("<6f", *r))
        for a, b in runs:
            f.write(struct.pack("<2I", a << 12, b << 12) + m.read(a << 12, (b - a) << 12))
    return path


BRANCHES = (
    ("a provider made on demand", "        guest_call(w, sub_00A38570);", "        cover(1); guest_call(w, sub_00A38570);"),
    ("another getter", "!= PK_GETTER) { original", "!= PK_GETTER) { cover(2); original"),
    ("a source refreshed", "if (!fresh(source)) refresh(w, source);", "if (!fresh(source)) { cover(3); refresh(w, source); }"),
    ("the getter called", "            guest_call(w, sub_008F1DA0);", "            cover(4); guest_call(w, sub_008F1DA0);"),
    ("a test left out", "if (nothing_wanted && kept && fresh(combiner)) return;", "if (nothing_wanted && kept && fresh(combiner)) { cover(5); return; }"),
    ("a combiner nobody holds", "    if (!kept || (!nothing_wanted && !fresh(combiner))) {", "    if (!kept || (!nothing_wanted && !fresh(combiner))) { cover(6);"),
    ("a combiner refreshed", "        refresh(w, combiner);", "        cover(7); refresh(w, combiner);"),
    ("the combiner released", "            g_ecx = combiner;", "            cover(9); g_ecx = combiner;"),
    ("a wanted part", "ld32(p) == owner) return 1;", "ld32(p) == owner) { cover(10); return 1; }"),
    ("an unknown class", "if (!cast_is_identity(ld32(part))) return 1;", "if (!cast_is_identity(ld32(part))) { cover(11); return 1; }"),
    ("no part wanted", "    return 0;\n}\n\n/* The original for one object", "    cover(12); return 0;\n}\n\n/* The original for one object"),
    ("the rest of the children read again", "{ from = place[k] + 1u; break; }", "{ cover(13); from = place[k] + 1u; break; }"),
    ("an update", "        const uint32_t table = ld32(object);", "        cover(14); const uint32_t table = ld32(object);"),
    ("another question", "        g_ecx = object; g_edx = ld32(object);", "        cover(15); g_ecx = object; g_edx = ld32(object);"),
    ("the positions emptied", "        g_ecx = w.positions;", "        cover(16); g_ecx = w.positions;"),
    ("the hits emptied", "    if (hits) st32(", "    if (hits) cover(17);\n    if (hits) st32("),
    ("another control word", "!= PK_CHOP) { next_pick(); return; }", "!= PK_CHOP) { cover(18); next_pick(); return; }"),
    ("a tree without a root", "    if (!gone(root)) {", "    if (gone(root)) cover(19);\n    if (!gone(root)) {"),
    ("the ray changed on the way", "    settle(w);\n    ray_make(w);", "    cover(8); settle(w);\n    ray_make(w);"),
    ("two nodes both missed", "    if (miss[0] & miss[1]) return 0;", "    if (miss[0] & miss[1]) { cover(20); return 0; }"),
    ("a direction not normalized", "    w->dx = x; w->dy = y; w->dz = z;", "    if (n < (double)0x1.357c2ap-80f) cover(21);\n    w->dx = x; w->dy = y; w->dz = z;"),
    ("the last child missed", "        d = esp - 0x50;", "        cover(22); d = esp - 0x50;"),
    ("edges at the limit", "    g_ebx = ebx; g_esi = esi;", "    if (edges >= RECOMP_YIELD_EVERY) cover(23);\n    g_ebx = ebx; g_esi = esi;"),
)
MUTANTS = {
    # the control word 0x0C7F is 24 bits, chopped: neither double precision nor rounding to nearest will do, in any lane
    "double precision": ("return fp_bits_and(v, PK_CHOP);", "return v;"),
    "nearest": ("return fp_bits_and(v, PK_CHOP);", "return (double)(float)v;"),
    "double precision lanes": ("return (pk_d2)((pk_i2)v & (pk_i2){(int64_t)PK_CHOP, (int64_t)PK_CHOP});", "return v;"),
    "nearest lanes": ("return (pk_d2)((pk_i2)v & (pk_i2){(int64_t)PK_CHOP, (int64_t)PK_CHOP});", "return __builtin_convertvector(__builtin_convertvector(v, pk_f2), pk_d2);"),
    "one lane": ("return (pk_d2)((pk_i2)v & (pk_i2){(int64_t)PK_CHOP, (int64_t)PK_CHOP});", "return (pk_d2)((pk_i2)v & (pk_i2){(int64_t)PK_CHOP, -1});"),
    "lane": ("0, 4, 1, 5), zs", "0, 4, 5, 1), zs"),                                    # y of the pair swapped
    "sum order": ("chop2(chop2(chop2(z * w->dz) + chop2(y * w->dy)) + chop2(x * w->dx))",
                  "chop2(chop2(chop2(x * w->dx) + chop2(y * w->dy)) + chop2(z * w->dz))"),
    "fused": ("const pk_d2 square = chop2(r * r);", "const pk_d2 square = r * r;"),     # the square not rounded before it is used
    "no store": ("const pk_d2 t = to_float2(chop2(", "const pk_d2 t = (chop2("),
    "last child": ("for (unsigned i = from; i < 8; ++i) {", "for (unsigned i = from; i < 7; ++i) {"),
    "odd child": ("for (unsigned k = 0; k < count; k += 2) hits", "for (unsigned k = 0; k + 1 < count; k += 2) hits"),
    "limit": ("(chop2(t - span) > w->length)", "(chop2(t - span) >= w->length)"),
    "nan": ("const pk_i2 miss = away > square;", "const pk_i2 miss = ~(away <= square);"),
    "behind": ("(chop2(t + span) < 0.0)", "(chop2(t + span) <= 0.0)"),
    "second source": ("(!b || (fresh(b) && ld32(b + 0x10) == ld32(provider + 0x50)))", "1"),
    "flag": (" && !ld8(provider + 0x5C) &&", " &&"),
    "stamp": ("    st32(object + 0xC, ld32(PK_TICK));\n}", "    if (stale) st32(object + 0xC, ld32(PK_TICK));\n}"),
    "version": ("        st32(object + 0x10, ld32(object + 0x10) + 1);\n", ""),
    "count": ("        st32(combiner + 4, ld32(combiner + 4) + 1);\n        refresh", "        refresh"),
    "null owner": ("if (ld32(p) == owner) return 1;", "if (owner && ld32(p) == owner) return 1;"),
    "last part": ("for (int32_t i = 0; i < count; ++i) {\n        const uint32_t part", "for (int32_t i = 0; i + 1 < count; ++i) {\n        const uint32_t part"),
    "stale children": ("if (w->calls != calls) {", "if (0) {"),
    "second list": ("    list_visit(w, node + 0x74);\n", ""),
    "ray": ("    settle(w);\n    ray_make(w);", "    settle(w);"),
    "ray settled": ("    settle(w);\n    ray_make(w);", "    ray_make(w);"),
    "filter": ("    ++w->calls;\n    filter_make(w);", "    ++w->calls;"),
    "leftover": (" | (lift32_status_depth(g_fp_top + trace.depth) & 0xFF00u);", ";"),
    "compare": ("    settle(w);\n    g_esp -= 4;", "    g_esp -= 4;"),
    "ray per list": ("    if (node == head) return;\n    ray_look(w);", "    if (node == head) return;"),
    "getter twice": ("if (w->filter_begin != w->filter_end || !held(ld32(object + 0x24))) {", "if (0) {"),
    "tail": ("            if (place[k] == 7) return;\n", ""),
    "along": ("memcpy(&c, &trace.along, 4);", "c = esp - 0x28;"),
}


class PickNative(unittest.TestCase):
    probes = {}

    def probe(self, edition):
        if edition not in self.probes:
            self.probes[edition] = pick_probe(edition)
        return self.probes[edition]

    def source(self, old=None, new=None):
        text = SOURCE.read_text(encoding="utf-8").replace("\r\n", "\n")
        if old is not None:
            self.assertEqual(text.count(old), 1, old)
            text = text.replace(old, new)
        return text

    def exact(self, edition):
        probe = self.probe(edition)
        done = probe.run(probe.build("exact"), "cases=%d" % CASES[edition])
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertIn("PASS %d cases" % CASES[edition], done.stdout)
        self.assertIn("[pick] original=0", done.stdout)
        print(edition + ":", done.stdout.strip())

    def test_toe(self):
        self.exact("toe")

    def test_vanilla(self):
        self.exact("vanilla")

    def test_hof(self):
        self.exact("hof")

    def recorded(self, edition):
        probe = self.probe(edition)
        path = record_scene(edition, folder(edition) / "recorded.bin")
        if path is None:
            self.skipTest("no battle dump of " + edition)
        done = probe.run(probe.build("exact"), "cases=3000", "record=" + str(path))
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        print(edition + " recorded:", done.stdout.strip())

    def test_recorded_toe(self):
        self.recorded("toe")

    def test_recorded_vanilla(self):
        self.recorded("vanilla")

    def test_recorded_hof(self):
        self.recorded("hof")

    def test_every_branch(self):
        text = self.source()
        for _, old, new in BRANCHES:
            self.assertEqual(text.count(old), 1, old)
            text = text.replace(old, new)
        text = text.replace("static void_fn next_pick;", "extern void cover(unsigned);\nstatic void_fn next_pick;")
        for edition in EDITIONS:
            probe = self.probe(edition)
            done = probe.run(probe.build("covered", text), "cases=40000", "cover")
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
            counts = {int(a): int(b) for a, b in re.findall(r"cover (\d+) (\d+)", done.stdout)}
            missing = [BRANCHES[i][0] for i in range(len(BRANCHES)) if i + 1 not in counts]
            self.assertFalse(missing, missing)

    def test_mutants(self):
        probe = self.probe("toe")
        survived = []
        for name, (old, new) in MUTANTS.items():
            out = probe.build("mutant-" + name.replace(" ", "-"), self.source(old, new))
            done = probe.run(out, "cases=60000")
            if done.returncode == 0:
                survived.append(name)
        self.assertFalse(survived)
        print("mutants rejected:", ", ".join(MUTANTS))

    def test_marker(self):
        probe = self.probe("toe")
        out = probe.build("marker")
        for content, original in ((b"1", 1), (b"1\n", 1), (b"0", 0), (b"", 0)):
            (out / "pick-original").write_bytes(content)
            done = probe.run(out, "cases=200")
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
            self.assertIn(f"[pick] original={original} ", done.stdout)
        (out / "pick-original").unlink()

    def test_proof(self):
        for edition in ("vanilla", "hof"):
            entries = pick_map.entries(edition)
            self.assertEqual(len(entries["reference_addresses"]), 10)
            code = re.sub(r"/\*.*?\*/", "", kernel_text(edition, pick_map, SOURCE), flags=re.S)
            left = {m[2].upper() for m in ADDRESS.finditer(code)}
            self.assertFalse(left & (set(entries["addresses"]) - set(entries["addresses"].values())))
        for edition in EDITIONS:
            mapping = address_map(edition)
            self.assertEqual(len(pick_map.part_classes(image(edition), *(int(mapping.get(t, t), 16) for t in ("00F272C0", "00F45F9C")))), 10)

    def test_arm64_run(self):
        try:
            import elftools, unicorn  # noqa: F401
        except ImportError:
            self.skipTest("unicorn / pyelftools missing")
        for edition in EDITIONS:
            probe = self.probe(edition)
            out = probe.build("exact")
            folder_ = folder(edition) / "arm64-run"
            arm = Arm(probe, folder_)
            total = 0
            recorded = record_scene(edition, folder(edition) / "recorded.bin")
            for extra, name in (([], "random"), (["record=" + str(recorded)], "recorded")):
                if extra and recorded is None:
                    continue
                path = folder_ / (name + ".cases")
                done = probe.run(out, "cases=2500" if not extra else "cases=60", *extra, "dump=" + str(path), "dumps=%d" % (900 if not extra else 40))
                self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
                for i, (before, after, regions) in enumerate(arm_cases(path)):
                    self.assertIsNone(arm_wrong(arm, before, after, regions), (edition, name, i))
                    if i % 4 == 0:
                        self.assertIsNone(arm_other(arm, before, regions), (edition, name, i))
                    total += 1
                path.unlink()
            print(edition, "ARM64 run:", total, "cases")
            self.assertGreater(total, 500)

    def test_builds_for_the_phone(self):
        phone_build(self, "pick_native.c", pick_map, SOURCE, folder("toe") / "arm64")


ARM_SUPPORT = r'''#include "recomp_types.h"
typedef void (*void_fn)(void);
uint32_t g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi, g_flag_k, g_flag_a, g_flag_b, g_flag_cf, g_backedges, g_cur_func;
uint32_t g_enter_trace[1024], g_enter_idx; uint64_t g_mm[8]; xmm_t g_xmm[8]; uint32_t g_mxcsr;
double g_st_win[RECOMP_X87_SLOTS]; int64_t g_st_i64_win[RECOMP_X87_SLOTS]; int g_fp_sp = 64, g_fp_top, void_fpu_cmp; uint16_t g_fpu_cw = 0x0C7F;
uint16_t g_fpu_sw, g_fpu_tw = 0xffff; unsigned g_fpu_top_bias; uint64_t g_fp_round_mask = 0xFFFFFFFFE0000000ull, g_fp_store_mask = 0xFFFFFFFFE0000000ull;
void (*recomp_yield_hook)(void);
static void_fn hook; void HOOKED(void);
void void_dispatch_add(uint32_t va, void_fn fn) { (void)va; hook = fn; }
void_fn void_dispatch_find(uint32_t va) { (void)va; return HOOKED; }
int void_in_image(uint32_t va) { return va >= 0x00400000u && va < IMAGE_END; }
const char *void_data_dir(void) { return ""; }
void void_log(const char *f, ...) { (void)f; }
#define NOTHING(name) uintptr_t arm_##name(void) __asm__(#name); uintptr_t arm_##name(void) { return 0; }
NOTHING(fopen) NOTHING(fclose) NOTHING(fread) NOTHING(snprintf)
int memcmp(const void *a, const void *b, size_t n) { const unsigned char *x = a, *y = b; for (; n; --n, ++x, ++y) if (*x != *y) return *x - *y; return 0; }
void *memcpy(void *a, const void *b, size_t n) { unsigned char *x = a; const unsigned char *y = b; for (; n; --n) *x++ = *y++; return a; }
void *memset(void *a, int v, size_t n) { unsigned char *x = a; for (; n; --n) *x++ = (unsigned char)v; return a; }
double sqrt(double v) { return __builtin_sqrt(v); }
void INIT(void);
void arm_init(void) { INIT(); }
void arm_old(void) { HOOKED(); }
void arm_new(void) { hook(); }
'''


ARM_CAST = r'''/* the cast over the image's RTTI, as in the x64 probe */
void CAST(void) { const uint32_t object = MEM32(g_esp + 4), target = MEM32(g_esp + 16); uint32_t result = 0; if (object) { const uint32_t locator = MEM32(MEM32(object) - 4), hierarchy = MEM32(locator + 16), count = MEM32(hierarchy + 8), bases = MEM32(hierarchy + 12); for (uint32_t i = 0; i < count; ++i) if (MEM32(MEM32(bases + 4 * i)) == target) { result = object - MEM32(locator + 4) + MEM32(MEM32(bases + 4 * i) + 8); break; } } g_eax = result; g_esp += 4; }
'''
PICK_ARM = {"source": SOURCE, "tool": pick_map, "hook": "00A91270", "init": "void_pick_native_init", "resolve": ("00C68520", "008F1DA0", "008F1DF0"),
            "own": {"00D119FC": ARM_CAST}}


class Arm:
    """The NDK build of the kernel and of the production bodies in one static image, run by Unicorn AArch64. Whatever they
    may call beyond that is a trap: only cases without a guest call come here."""

    def __init__(self, probe, out, change=None, spec=None, mapping=None):
        import build_android as builder
        self.out, self.edition = out, probe.edition
        out.mkdir(parents=True, exist_ok=True)
        spec = spec or PICK_ARM
        mapping = address_map(probe.edition) if mapping is None else mapping
        im = image(probe.edition)
        place = lambda n: mapping.get(n, n)
        referenced = sorted({n for body in probe.bodies.values() for n in re.findall(r"\bsub_([0-9A-F]{8})\b", body)})
        text = spec["source"].read_text(encoding="utf-8").replace("\r\n", "\n")
        if change:
            assert text.count(change[0]) == 1
            text = text.replace(*change)
        kernel = kernel_text(probe.edition, spec["tool"], spec["source"], text)
        given = set(probe.bodies) | {place(n) for n in spec["own"]}
        traps = (set(referenced) | set(re.findall(r"extern void sub_([0-9A-F]{8})\(void\)", kernel))) - given
        (out / "oracle.c").write_text('#include "recomp_types.h"\n' + "".join(f"void sub_{n}(void);\n" for n in referenced) + "\n".join(probe.bodies.values()), encoding="utf-8")
        (out / "kernel.c").write_text(kernel, encoding="utf-8")
        support = f"#define IMAGE_END 0x{im.base + im.size:08X}u\n#define HOOKED sub_{place(spec['hook'])}\n#define INIT {spec['init']}\n" + ARM_SUPPORT
        support += "".join(f"#define CAST sub_{place(n)}\n" + mapped(code, mapping) + "#undef CAST\n" for n, code in spec["own"].items())
        support += "".join(f"void sub_{place(n)}(void);\n" for n in spec["resolve"]) + "static void trap(void) { __builtin_trap(); }\nvoid_fn void_resolve(uint32_t va) { switch (va) {"
        support += "".join(f" case 0x{place(n)}u: return sub_{place(n)};" for n in spec["resolve"]) + " } return trap; }\n"
        support += "".join(f"void sub_{n}(void) {{ __builtin_trap(); }}\n" for n in sorted(traps)) + "void void_lift_trap(uint32_t a, const char *b) { (void)a; (void)b; __builtin_trap(); }\n"
        (out / "support.c").write_text(support, encoding="utf-8")
        generated = [f for f in builder.GENERATED_FLAGS if f != "-DRECOMP_TRACE"] + ["-DRECOMP_LOCAL_REGS", "-DRECOMP_PLAIN_MEMORY", "-Wno-everything", "-mno-outline-atomics"]
        if builder_profile().is_file():
            generated += ["-fprofile-instr-use=" + str(builder_profile())]
        host = [*builder.HOST_FLAGS, "-mno-outline-atomics", *([] if probe.edition == "toe" else ["-DHOMM5_LEGACY_UI=1"])]
        for name, flags_ in (("oracle", generated), ("kernel", host), ("support", [*host, "-w", "-fno-builtin", "-ffreestanding"])):
            self.tool([str(builder.CLANG), *flags_, "-c", str(out / (name + ".c")), "-o", str(out / (name + ".o"))])
        self.tool([str(builder.CLANG), "--target=" + builder.TARGET, "-static", "-nostdlib", "-Wl,--image-base=0x1000000", "-Wl,-e,arm_new", "-Wl,-z,norelro", "-Wl,--no-dynamic-linker", "-Wl,--defsym=g_guest_mem=0x2000000000",
                   *[str(out / (n + ".o")) for n in ("oracle", "kernel", "support")], "-o", str(out / "arm.elf")])
        self.load()

    @staticmethod
    def tool(arguments):
        done = subprocess.run(arguments, cwd=ROOT, capture_output=True, text=True, timeout=600, creationflags=subprocess.CREATE_NO_WINDOW)
        if done.returncode:
            raise AssertionError(done.stdout[-3000:] + done.stderr[-3000:])

    def load(self):
        from elftools.elf.elffile import ELFFile
        import unicorn
        from unicorn import arm64_const as a64
        self.a64 = a64
        uc = self.uc = unicorn.Uc(unicorn.UC_ARCH_ARM64, unicorn.UC_MODE_ARM)
        with open(self.out / "arm.elf", "rb") as f:
            elf = ELFFile(f)
            top = 0x1000000
            for s in elf.iter_segments():
                if s["p_type"] == "PT_LOAD":
                    top = max(top, s["p_vaddr"] + s["p_memsz"])
            uc.mem_map(0x1000000, (top - 0x1000000 + 0xFFFF) & ~0xFFFF)
            for s in elf.iter_segments():
                if s["p_type"] == "PT_LOAD":
                    uc.mem_write(s["p_vaddr"], s.data())
            self.symbols = {s.name: (s["st_value"], s["st_size"]) for s in elf.get_section_by_name(".symtab").iter_symbols() if s.name}
        uc.mem_map(0x70000000, 0x100000)
        uc.mem_map(0x71000000, 0x1000)
        self.guest = 0x2000000000
        im = image(self.edition)
        self.pages = set()
        self.map(im.base, im.base + im.size)
        uc.mem_write(self.guest + im.base, bytes(im.memory))
        uc.reg_write(a64.UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.blocks = None
        uc.hook_add(unicorn.UC_HOOK_BLOCK, self.block)
        self.call("arm_init")

    def block(self, uc, address, size, data):
        if self.blocks is not None:
            self.blocks[address, size] = self.blocks.get((address, size), 0) + 1

    def map(self, start, end):
        for page in range(start >> 16, (end + 0xFFFF) >> 16):
            if page not in self.pages:
                self.pages.add(page)
                self.uc.mem_map(self.guest + (page << 16), 0x10000)

    def call(self, name):
        a = self.a64
        self.uc.reg_write(a.UC_ARM64_REG_SP, 0x700FF000)
        self.uc.reg_write(a.UC_ARM64_REG_LR, 0x71000000)
        self.uc.emu_start(self.symbols[name][0], 0x71000000)

    def word(self, name, value=None, size=4):
        at = self.symbols[name][0]
        if value is None:
            return int.from_bytes(self.uc.mem_read(at, size), "little")
        self.uc.mem_write(at, (value & ((1 << 8 * size) - 1)).to_bytes(size, "little"))

    NAMES = ("g_eax", "g_ecx", "g_edx", "g_ebx", "g_esp", "g_ebp", "g_esi", "g_edi", "void_fpu_cmp", "g_fp_top", "g_fpu_top_bias")

    def case(self, before, regions, entry, counted=None):
        for start, end, first, _ in regions:
            self.map(start, end)
            self.uc.mem_write(self.guest + start, first)
        for name, value in zip(self.NAMES, before):
            self.word(name, value)
        self.word("g_fpu_sw", before[11], 2)
        self.word("g_backedges", 0)
        self.blocks = counted
        self.call(entry)
        self.blocks = None
        after = [self.word(name) for name in self.NAMES]
        return after, [bytes(self.uc.mem_read(self.guest + start, end - start)) for start, end, _, _ in regions]


def builder_profile():
    return ROOT / "build/pgo/homm5.profdata"


def arm_cases(path):
    data = memoryview(path.read_bytes())
    at = 0
    while at < len(data):
        _, count = struct.unpack_from("<2I", data, at)
        before, after = struct.unpack_from("<14I", data, at + 8), struct.unpack_from("<14I", data, at + 64)
        at += 120
        regions = []
        for _ in range(count):
            start, end = struct.unpack_from("<2I", data, at)
            size = end - start
            regions.append((start, end, bytes(data[at + 8:at + 8 + size]), bytes(data[at + 8 + size:at + 8 + 2 * size])))
            at += 8 + 2 * size
        yield before, after, regions


def one_nan(data):
    """The words of `data` with x86's default NaN (sign set) as ARM's."""
    import numpy as np
    words = np.frombuffer(data[:len(data) & ~3], "<u4").copy()
    words[words == 0xFFC00000] = 0x7FC00000
    return words.tobytes()


def arm_other(arm, before, regions):
    """None, or where the kernel and the original, both on ARM64, part."""
    (old, first), (new, second) = (arm.case(before, regions, entry, None) for entry in ("arm_old", "arm_new"))
    if old != new:
        return "registers"
    for (start, end, _, _), a, b in zip(regions, first, second):
        cut = max(old[4], start) - start if start <= old[4] < end else 0
        if a[cut:] != b[cut:]:
            return f"memory of {start:08X}"
    return None


def arm_wrong(arm, before, after, regions, entry="arm_new", counted=None, nan=False):
    """None, or what the ARM64 run left otherwise than the production bodies did on x64."""
    got, memory_ = arm.case(before, regions, entry, counted)
    for i, (a, b) in enumerate(zip(got, after)):
        if a != b:
            return f"{arm.NAMES[i]} {a:08X}, not {b:08X}"
    esp = after[4]
    for (start, end, _, wanted), have in zip(regions, memory_):
        if start <= esp < end:
            wanted, have = wanted[esp - start:], have[esp - start:]
        if wanted != have and not (nan and one_nan(wanted) == one_nan(have)):
            return f"memory of {start:08X}"
    return None


def phone_build(case, name, tool, source, out):
    """The kernel as each edition's engine compiles it: aarch64, the host flags, warnings are errors."""
    import build_android as builder
    out.mkdir(parents=True, exist_ok=True)
    for edition in EDITIONS:
        path = out / f"{edition}-{name}"
        path.write_text(kernel_text(edition, tool, source), encoding="utf-8")
        done = subprocess.run([str(builder.CLANG), *builder.HOST_FLAGS, *([] if edition == "toe" else ["-DHOMM5_LEGACY_UI=1"]),
                               "-Werror", "-c", str(path), "-o", str(path.with_suffix(".o"))], cwd=ROOT, capture_output=True,
                              text=True, timeout=300, creationflags=subprocess.CREATE_NO_WINDOW)
        case.assertEqual((done.returncode, done.stderr.strip()), (0, ""), done.stdout + done.stderr)


if __name__ == "__main__":
    unittest.main()
