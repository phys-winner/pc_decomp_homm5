"""android/host/cull_native.c (all three editions): the scene traversal against the production bodies.

The reference is what tools/build_android.py compiles for 0x00A904D0 and everything it calls (59 bodies: octree walk,
node lists, clipper, part masks, draw map with its hash map, blocks and vectors). Outside it stand deterministic
stubs: the allocator, object release, the parts' and combiners' rebuilds, the callbacks of materials, occluders and
getters, the transparent renderer. Each stub logs its arguments, answers and changes objects by a hash of the call's
number and arguments, and leaves junk in EAX, ECX, EDX and below ESP.

A case is a random scene in guest memory: an octree with parts in four lists, geometry, materials, effects, dead and
null objects, reference counts that run out, a clipper with 0 to 32 planes, a draw map in any state of fullness; one
case in three has NaN, infinities, denormals and signed zeros among its floats, one in four has callbacks that change
the clipper. One to three traversals run on it, first with the production bodies, then from the same memory with the
native code. All guest memory they leave (the whole arena and the image's data), the log of the outside calls, ESP, the
callee-saved registers and the x87 stack must be equal; the heap of the original's own temporaries (the visit list and
the group masks, freed within the call) is the only thing left out.

The warm-up behind a map load (map_warmup_native.c) has its own cases. The traversal is given the ground of all views: it
must leave what an ordinary traversal leaves whose clipper holds that ground. When it is told besides that nothing goes on
a list, the parts must have been brought up to date by the same calls in the same order, and the lists must be empty.

    probe.exe cases=N [first=K] [warm] [verbose]
    probe.exe dump=map.mem scene=VA clip=VA|synthetic flags=F [times=N]     (a guest memory image of the running game)
"""
import concurrent.futures
import hashlib
import json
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
import cull_address_map

SOURCE = ROOT / "android/host/cull_native.c"
RELATIVE = "android/host/cull_native.c"
EDITIONS = ("toe", "vanilla", "hof")
ROOTS = ("00A904D0", "008F1DA0", "008F1DF0")
# outside the reference: role, ToE address
STUBS = {"DEAD": "008C6150", "RELEASE": "008C61D0", "BUILD": "00A38570", "GROUPS": "00A391E0", "UPDATE": "00C696A0",
         "SORTED": "0087FEC0", "EFFECT": "0087F120", "FINISH": "0087E3C0", "LIST_A": "00A38EE0", "LIST_B": "00A38D90",
         "LIST_C": "00A39040", "LIST_D": "00B263B0", "HIDDEN": "00C68EC0", "NEW_ARRAY": "008791F0", "DELETE": "008790B0",
         "DELETE_ARRAY": "00879240"}
# real bodies behind a wrapper: what the first two allocate on the stack's behalf is temporary; the third is the allocator, run
# for real where it takes a block off its list, which cull_native.c does itself
WRAPPED = {"GROW": "00B1C6E0", "MASKS": "00A92F20", "NEW": "00878FD0"}
DATA = {"STAMP": "00F482AC", "DROP": "00F4A561", "DISTANCE": "00F49D50", "PARTS_DRAWN": "010244C0", "SUBS_DRAWN": "010244C4",
        "LAST_SIZE": "00F443E8", "TLS_INDEX": "010E5674", "LAST_BUCKET": "00FEAB30", "ALLOC_BASE": "00FEAB28", "HEADS": "00FEA940"}
#           material slot, instances, parts, order, bounds, hash, batches, sentinel kept by the block lists
LAYOUT = {"toe": (0x68, 0x4C, 0x58, 0x64, 0x70, 0x34, 0x24, 1), "vanilla": (0x64, 0x40, 0x4C, 0x58, 0x64, 0x28, 0x1C, 0),
          "hof": (0x64, 0x4C, 0x58, 0x64, 0x70, 0x34, 0x24, 1)}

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
start = re.compile(r"^void sub_([0-9A-F]{8})\(void\) \{$", re.M)
call = re.compile(r"\bRECOMP_(?:CALL|TAIL)(?:_P)?\(\s*(?:sub_|void_leaf_dispatch_)([0-9A-F]{8})\b")
helper = re.compile(r"\b(h5_dedup_[0-9A-F]{8})\(")
definition = re.compile(r"^__attribute__\(\(noinline, not_tail_called, no_profile_instrument_function\)\)\nstatic void (h5_dedup_[0-9A-F]{8})\(", re.M)
where, units = {}, {}
for path in sorted((generated_root(spec["edition"]) / "game-x86").glob("game*.c")):
    for m in start.finditer(path.read_text(encoding="utf-8", errors="replace")):
        where.setdefault(m[1], path)
def unit(path):
    if path not in units:
        changed, _ = builder.override_source(path, local_xmm=True)
        text = changed.read_bytes().replace(b"\r\n", b"\n").decode("utf-8")
        text = text.replace("void_cull_dispatch", "sub_" + spec["roots"][0])
        units[path] = re.sub(r"\bvoid_leaf_dispatch_([0-9A-F]{8})\b", r"sub_\1", text)
    return units[path]
def cut(text, i):
    return text[i:text.index("\n}\n", i) + 3]
todo, done, helpers = list(spec["roots"]), {}, {}
while todo:
    address = todo.pop()
    if address in done or address in spec["stubs"]:
        continue
    text = unit(where[address])
    body = done[address] = cut(text, text.index("\nvoid sub_%s(void) {\n" % address) + 1)
    todo.extend(call.findall(body))
    for name in helper.findall(body):
        i = text.find("static void %s(" % name)
        if i >= 0:
            helpers.setdefault(where[address], set()).add(name)
            todo.extend(call.findall(cut(text, i)))
def gap(text, wanted):
    parts, pos = [], 0
    for m in definition.finditer(text):
        if m[1] not in wanted:
            parts.append(text[pos:m.start()])
            pos = text.index("\n}\n", m.start()) + 3
    return "".join(parts) + text[pos:]
out = {}                        # the units with the other bodies cut out; what stands between them stays
for path in sorted({where[a] for a in done}):
    text, wanted, parts, pos = unit(path), helpers.get(path, ()), [], 0
    for m in start.finditer(text):
        between, end = gap(text[pos:m.start()], wanted), text.index("\n}\n", m.start()) + 3
        if m[1] in done:
            parts += [between, text[m.start():end]]
        else:                   # an attribute line of the body that goes
            parts.append(re.sub(r"__attribute__\(\([^\n;]*\)\)\n\Z", "", between))
        pos = end
    out[path.name] = "".join(parts + [gap(text[pos:], wanted)])
print(json.dumps({"units": out, "defined": sorted(done),
                  "referenced": sorted({a for t in out.values() for a in re.findall(r"\bsub_([0-9A-F]{8})\b", t)})}))
'''


def here(edition="toe"):
    return ROOT / ("build/tests/cull-native" + ("" if edition == "toe" else "-" + edition))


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


_twins = {}


def twins(edition):
    if edition not in _twins:
        _twins[edition] = cull_address_map.twins(edition)
    return _twins[edition]


def contract(edition):
    return json.loads((ROOT / ("config/%s.patches.json" % edition)).read_text(encoding="utf-8"))


def here_address(edition, address):
    """The proved twin; the allocator's variables, whose bodies differ in the editions, from the contract (alloc_native.c)."""
    if edition == "toe":
        return address
    return twins(edition)["addresses"].get(address) or contract(edition)["addresses"][address]


TRANSFORM_INPUTS = [
    "tools/build_android.py", "tools/protocol_transform.py", "tools/x87_locals.py", "tools/fpu_cache.py",
    "tools/port_patches.py", "tools/native_routes.py", "tools/index_region.py", "tools/editions.py",
    "tools/call_protocol.py", "tools/dedup_transform.py", "android/runtime/recomp_types.h",
]


def production(edition):
    spec = {"edition": edition, "output": str(here(edition) / "prepared"),
            "roots": [here_address(edition, a) for a in ROOTS],
            "stubs": sorted(here_address(edition, a) for a in STUBS.values())}
    parts = [json.dumps(spec, sort_keys=True), EXTRACT]
    for name in TRANSFORM_INPUTS + ["config/%s.patches.json" % edition]:
        parts.append((ROOT / name).read_bytes())
    for name in ("summary.json", "x87.json"):
        path = protocol_root(edition) / name
        parts.append(path.read_bytes() if path.is_file() else b"<missing>")
    parts.append((generated_root(edition) / "game-x86/report.json").read_bytes())
    key = digest_text(*parts)
    cache = here(edition) / "production.json"
    if cache.is_file():
        stored = json.loads(cache.read_text(encoding="utf-8"))
        if stored.get("key") == key:
            return stored["extracted"]
    here(edition).mkdir(parents=True, exist_ok=True)
    done = subprocess.run([sys.executable, "-X", "utf8", "-B", "-c", EXTRACT], cwd=ROOT, input=json.dumps(spec),
                          capture_output=True, text=True, encoding="utf-8", timeout=1800,
                          creationflags=subprocess.CREATE_NO_WINDOW)
    if done.returncode:
        raise AssertionError(done.stdout[-4000:] + done.stderr[-4000:])
    extracted = json.loads(done.stdout.splitlines()[-1])
    cache.write_text(json.dumps({"key": key, "extracted": extracted}), encoding="utf-8")
    return extracted


HOST_SHIM = r'''/* host.h for the PC differential test of cull_native.c */
#ifndef VOID_HOST_H
#define VOID_HOST_H
#include "recomp_types.h"
#include <stdio.h>
const char *void_data_dir(void);
void void_log(const char *format, ...);
_Noreturn void void_fatal(const char *format, ...);
#endif
'''

PROBE = r'''#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "host.h"
#include "addresses.h"

__declspec(dllimport) void *__stdcall VirtualAlloc(void *address, size_t size, unsigned long type, unsigned long protect);
__declspec(dllimport) unsigned __stdcall GetWriteWatch(unsigned long flags, void *base, size_t size, void **addresses, uint64_t *count, unsigned long *granularity);
__declspec(dllimport) int __stdcall QueryPerformanceCounter(int64_t *);
__declspec(dllimport) int __stdcall QueryPerformanceFrequency(int64_t *);
__declspec(dllimport) void *__stdcall AddVectoredExceptionHandler(unsigned long first, long(__stdcall *handler)(void *));

/* ------------------------------------------------------------ the machine */
uint32_t g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi;
uint32_t g_flag_k, g_flag_a, g_flag_b, g_flag_cf, g_backedges, g_cur_func;
uint32_t g_enter_trace[1024], g_enter_idx;
uint32_t g_icall_trace[ICALL_TRACE_SIZE], g_icall_from[ICALL_TRACE_SIZE], g_icall_trace_idx, g_icall_count;
uint32_t g_fs_base, g_gs_base, g_es_base;
uint64_t g_mm[8];
xmm_t g_xmm[8];
uint32_t g_mxcsr = 0x1F80;
double g_st_win[RECOMP_X87_SLOTS];
int64_t g_st_i64_win[RECOMP_X87_SLOTS];
int g_fp_sp = RECOMP_X87_SLOTS / 2, g_fp_top, void_fpu_cmp = 1;
uint16_t g_fpu_cw = 0x0C7F, g_fpu_sw, g_fpu_tw = 0xffff;
unsigned g_fpu_top_bias;
uint64_t g_fp_round_mask, g_fp_store_mask;
void (*recomp_yield_hook)(void);
int void_lift32_span(uintptr_t memory, unsigned bytes, unsigned write, uint32_t pc) { (void)memory; (void)bytes; (void)write; (void)pc; return 1; }

static int verbose, case_index, traversal;
static const char *phase = "";
const char *void_data_dir(void) { return "."; }
void void_log(const char *format, ...)
{
    if (verbose) { va_list ap; va_start(ap, format); vprintf(format, ap); va_end(ap); putchar('\n'); }
}
_Noreturn void void_fatal(const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    vprintf(format, ap);
    printf(" (fatal, case %d traversal %d %s)\n", case_index, traversal, phase);
    exit(3);
}
void void_lift_trap(uint32_t address, const char *instruction) { void_fatal("LIFT TRAP %08X %s", address, instruction); }
static long __stdcall fault(void *pointers)
{
    const uint64_t *record = *(uint64_t **)pointers;        /* EXCEPTION_RECORD: code, flags, record, address, count, parameters */
    if ((uint32_t)record[0] == 0xC0000005u) {
        printf("fault at guest %llX, case %d traversal %d %s, ESP %08X\n",
               (unsigned long long)(record[5] - (uint64_t)(uintptr_t)GPTR(0)), case_index, traversal, phase, g_esp);
        fflush(stdout);
        exit(4);
    }
    return 0;
}

/* --------------------------------------------------------- guest memory */
#define STACK 0xF0000000u
#define STACK_SIZE 0x40000u
#define STACK_TOP (STACK + 0x3F000u)
#define TEMP 0xF1000000u                    /* the original's temporaries */
#define TEMP_SIZE 0x400000u
#define ARENA 0xF2000000u
#define ARENA_SIZE 0x1000000u
#define FAKE 0xF8000000u                    /* addresses of the callbacks */
static uint8_t ld8(uint32_t va) { return *(uint8_t *)GPTR(va); }
static uint32_t ld32(uint32_t va) { uint32_t v; memcpy(&v, GPTR(va), 4); return v; }
static void st8(uint32_t va, uint8_t v) { *(uint8_t *)GPTR(va) = v; }
static void st16(uint32_t va, uint32_t v) { memcpy(GPTR(va), &v, 2); }
static void st32(uint32_t va, uint32_t v) { memcpy(GPTR(va), &v, 4); }
static float ldf(uint32_t va) { float v; memcpy(&v, GPTR(va), 4); return v; }
static void stf(uint32_t va, float v) { memcpy(GPTR(va), &v, 4); }
static void commit(uint32_t va, size_t n)
{
    if (!VirtualAlloc(GPTR(va), n, 0x1000, 4)) { printf("cannot map %08X\n", va); exit(2); }
}
static uint32_t heap_at, temp_at, temp_mode;
static uint32_t heap(uint32_t n)
{
    const uint32_t p = ARENA + heap_at;
    heap_at += (n + 15u) & ~15u;
    if (heap_at > ARENA_SIZE) void_fatal("arena");
    memset(GPTR(p), 0xCD, (n + 15u) & ~15u);
    return p;
}

/* ------------------------------------------------- the calls to the outside */
enum { R_DEAD, R_RELEASE, R_BUILD, R_GROUPS, R_UPDATE, R_SORTED, R_EFFECT, R_FINISH, R_LIST_A, R_LIST_B, R_LIST_C, R_LIST_D,
       R_NEW, R_DELETE, R_CHANGED, R_ADVANCE, R_DROP, R_SHOWS, R_VISIBLE, R_SPHERE, R_SPHERES, R_VIEW,
       R_OTHER, R_YIELD, R_COUNT };
static const char *const role_name[R_COUNT] = {"dead", "release", "build", "groups", "update", "sorted", "effect", "finish",
    "list_a", "list_b", "list_c", "list_d", "new", "delete", "changed", "advance", "drop", "shows",
    "visible", "sphere", "spheres", "view", "other", "yield"};
typedef struct { uint32_t role, a, b, c, d, e, f, g; } event;
#define EVENTS 400000
static event *events;
static uint32_t event_count, steady, seed, meddling, dump_mode, answer_mode, clip_va, view_va, oracle_runs;
static uint64_t totals[R_COUNT];
static uint32_t mix(uint32_t h) { h ^= h >> 16; h *= 0x85EBCA6Bu; h ^= h >> 13; h *= 0xC2B2AE35u; return h ^ h >> 16; }
static uint32_t happens(uint32_t role, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e, uint32_t f, uint32_t g)
{
    if (event_count >= EVENTS) void_fatal("too many calls");
    events[event_count] = (event){role, a, b, c, d, e, f, g};
    ++totals[role];
    uint32_t h = seed ^ role * 0x9E3779B1u;
    h = mix(h + (steady ? 0 : event_count) * 0x01000193u); h = mix(h ^ a); h = mix(h + b);
    ++event_count;
    for (uint32_t i = 1; i <= 24; ++i) st32(g_esp - i * 4u, h + i);                 /* a callee's frame */
    if (meddling && role != R_NEW && role != R_DELETE && !(h >> 8 & 7u)) {                                               /* the clipper changes under the traversal */
        const uint32_t k = h >> 12 & 63u, matrix = clip_va + (ld32(clip_va + 0x400u) << 7);
        if (k < 16u) stf(matrix + k * 4u, ldf(matrix + k * 4u) * 1.0625f + 0.03125f);
        else if (k < 48u) stf(clip_va + 0x404u + (k - 16u) * 4u, ldf(clip_va + 0x404u + (k - 16u) * 4u) * 0.875f - 0.0625f);
        else st32(clip_va + 0x608u + ld32(clip_va + 0x688u) * 4u, h >> 3 & 0xFFu);
    }
    g_ecx = mix(h ^ 1u); g_edx = mix(h ^ 2u);
    g_eax = h;
    return h;
}
static uint32_t arg(uint32_t i) { return ld32(g_esp + 4u + i * 4u); }
static void leave(uint32_t arguments) { g_esp += 4u + arguments * 4u; }
static void answer(uint32_t h, uint32_t odds) { g_eax = (h & ~0xFFu) | (dump_mode ? answer_mode : (h >> 9 & 15u) < odds ? 1u + (h >> 20 & 3u) : 0u); }

void STUB_DEAD(void) { happens(R_DEAD, g_ecx, 0, 0, 0, 0, 0, 0); leave(0); }
void STUB_RELEASE(void) { happens(R_RELEASE, g_ecx, arg(0), 0, 0, 0, 0, 0); leave(1); }
void STUB_BUILD(void)
{
    const uint32_t part = g_ecx;
    if (dump_mode) void_fatal("a part without its combiner in a dump");
    happens(R_BUILD, part, 0, 0, 0, 0, 0, 0);
    st32(part + 0xCu, ld32(part + 0x94u));
    leave(0);
}
void STUB_GROUPS(void)
{
    const uint32_t part = g_ecx, now = ld32(part + 0x24u);
    if (ld32(now + 0xCu) == ld32(A_STAMP) && ld32(part + 0x28u) == ld32(now + 0x10u) && !ld8(part + 0x90u)) {      /* its first test: nothing to do */
        g_eax = g_ecx = 0xBAD0ECu; g_edx = 0xBAD0EDu;
        leave(0);
        return;
    }
    const uint32_t h = happens(R_GROUPS, part, 0, 0, 0, 0, 0, 0);
    if (!dump_mode && h & 0x40u) { const uint32_t other = ld32(part + 0x98u); st32(part + 0x98u, ld32(part + 0x24u)); st32(part + 0x24u, other); }
    const uint32_t geometry = ld32(part + 0x24u);
    st32(geometry + 0xCu, ld32(A_STAMP)); st32(part + 0x28u, ld32(geometry + 0x10u)); st8(part + 0x90u, 0);
    leave(0);
}
void STUB_UPDATE(void)
{
    const uint32_t combiner = g_ecx, h = happens(R_UPDATE, combiner, 0, 0, 0, 0, 0, 0);
    st8(combiner + 0x5Cu, 0);
    if (!dump_mode) {
        const uint32_t other = ld32(combiner + 0x60u);
        if (h & 0x40u) { st32(combiner + 0x60u, ld32(combiner + 0x34u)); st32(combiner + 0x34u, other); }
        if (h & 0x80u) stf(combiner + 0x18u, ldf(combiner + 0x18u) + 0.5f);
    }
    leave(0);
}
/* Which NaN comes out of two is the compiler's choice of operand order, in the production build too. */
static uint32_t one_nan(uint32_t bits) { return (bits & 0x7FFFFFFFu) > 0x7F800000u ? 0x7FC00000u : bits; }
void STUB_SORTED(void)
{
    const uint32_t key = arg(2);
    happens(R_SORTED, g_ecx, arg(0), arg(1), key, arg(3), one_nan(arg(4)), ld32(key));
    leave(5);
}
void STUB_EFFECT(void)
{
    const uint32_t context = arg(3);
    happens(R_EFFECT, g_ecx, arg(0), arg(1), arg(2), context ? ld32(context) : 0, context ? ld32(context + 4u) : 1,
            context ? ld32(context + 8u) : 2);
    leave(4);
}
void STUB_FINISH(void) { happens(R_FINISH, g_ecx, 0, 0, 0, 0, 0, 0); leave(0); }
static void list_callback(uint32_t role, uint32_t arguments)
{
    answer(happens(role, g_ecx, arg(0), arguments > 1 ? arg(1) : 0, 0, 0, 0, 0), 12);
    leave(arguments);
}
void STUB_LIST_A(void) { list_callback(R_LIST_A, 2); }
void STUB_LIST_B(void) { list_callback(R_LIST_B, 2); }
void STUB_LIST_C(void) { list_callback(R_LIST_C, 2); }
void STUB_LIST_D(void) { list_callback(R_LIST_D, 1); }

void REAL_NEW(void);
static uint32_t tls_block, taken;
/* The allocator: what the original allocates for itself comes from another heap and is not logged. */
static void allocate(uint32_t role)
{
    const uint32_t n = arg(0);
    uint32_t p;
    const uint32_t list = A_HEADS + (n == 0x18u ? 2u : 5u) * 4u;
    if (!temp_mode && (n == 0x18u || n == 0x40u) && ld32(A_ALLOC_BASE) && ld32(list) && ld32(tls_block + L_OWNER)) {
        ++taken;
        REAL_NEW();                             /* cannot leave its fast paths */
        return;
    }
    if (temp_mode) {
        if (temp_at + n + 16u > TEMP_SIZE) temp_at = 0;
        p = TEMP + temp_at;
        temp_at += (n + 47u) & ~15u;
        if (n < 0x10000u) memset(GPTR(p), 0xA5, n);
        g_ecx = 0xBAD0ECu; g_edx = 0xBAD0EDu;
    } else {
        p = heap(n);
        happens(role, n, p, 0, 0, 0, 0, 0);
    }
    g_eax = p;
    leave(0);
}
static void release(uint32_t role)
{
    const uint32_t p = arg(0);
    if (!p || p - TEMP < TEMP_SIZE) { g_eax = 0xBAD0EAu; g_ecx = 0xBAD0ECu; g_edx = 0xBAD0EDu; }
    else {
        happens(role, p, 0, 0, 0, 0, 0, 0);
        if (p - ARENA < ARENA_SIZE) memset(GPTR(p), 0xDD, 16);
    }
    leave(0);
}
void WRAP_NEW(void) { allocate(R_NEW); }
void STUB_NEW_ARRAY(void) { allocate(R_NEW); }          /* a jump to the other */
void STUB_DELETE(void) { release(R_DELETE); }
void STUB_DELETE_ARRAY(void) { release(R_DELETE); }
void REAL_GROW(void);
void REAL_MASKS(void);
void WRAP_GROW(void)
{
    const uint32_t before = temp_mode;
    if (g_ecx - STACK < STACK_SIZE) temp_mode = 1;
    REAL_GROW();
    temp_mode = before;
}
void WRAP_MASKS(void)
{
    const uint32_t before = temp_mode;
    temp_mode = 1;
    REAL_MASKS();
    temp_mode = before;
}

/* the callbacks reached through vtables */
static uint32_t callback_va;
static void changed(void) { answer(happens(R_CHANGED, g_ecx, 0, 0, 0, 0, 0, 0), 8); leave(0); }
static void advance(void) { happens(R_ADVANCE, g_ecx, 0, 0, 0, 0, 0, 0); leave(0); }
static void drop(void) { happens(R_DROP, g_ecx, 0, 0, 0, 0, 0, 0); leave(0); }
void STUB_HIDDEN(void)                      /* CVBCombiner's: nothing when the buffers are gone already */
{
    const uint32_t combiner = g_ecx;
    if (ld8(combiner + 0x5Eu)) { g_eax = 0xBAD0EAu; g_ecx = 0xBAD0ECu; leave(0); return; }
    happens(R_DROP, combiner, 1, 0, 0, 0, 0, 0);
    st8(combiner + 0x5Eu, 1);
    leave(0);
}
static void shows(void) { answer(happens(R_SHOWS, g_ecx, 0, 0, 0, 0, 0, 0), 6); leave(0); }
static void visible(void)                   /* a hidden part that was never pushed is popped all the same: the stack must hold out */
{
    answer(happens(R_VISIBLE, g_ecx, arg(0), arg(1), 0, 0, 0, 0), 11);
    if ((int32_t)ld32(clip_va + 0x688u) < 3) g_eax |= 1u;
    leave(2);
}
static void sphere(void)
{
    const uint32_t combiner = g_ecx, h = happens(R_SPHERE, combiner, 0, 0, 0, 0, 0, 0);
    g_eax = h & 0x40u ? combiner + 0x18u : ld32(combiner + 0x64u);
    leave(0);
}
static void spheres(void)
{
    const uint32_t combiner = g_ecx, h = happens(R_SPHERES, combiner, 0, 0, 0, 0, 0, 0);
    g_eax = combiner + (h & 0x40u ? 0x34u : 0x60u);
    leave(0);
}
static void view(void)
{
    const uint32_t h = happens(R_VIEW, g_ecx, 0, 0, 0, 0, 0, 0);
    g_eax = view_va + (h & 0x40u ? 0x40u : 0);
    leave(0);
}
static void other(void)                     /* a dump's callback: the small getters by their code, the others do nothing */
{
    static const uint8_t no[3] = {0x32, 0xC0, 0xC3}, yes[3] = {0xB0, 0x01, 0xC3};
    const uint8_t *code = (const uint8_t *)GPTR(callback_va);
    const uint32_t self = g_ecx;
    if (code[0] == 0x8A && code[1] == 0x81 && code[6] == 0xC3) { uint32_t at; memcpy(&at, code + 2, 4); g_eax = (g_eax & ~0xFFu) | ld8(self + at); }
    else if (!memcmp(code, no, 3)) g_eax &= ~0xFFu;
    else if (!memcmp(code, yes, 3)) g_eax = (g_eax & ~0xFFu) | 1u;
    else happens(R_OTHER, self, callback_va, 0, 0, 0, 0, 0);
    leave(0);
}
void SUB_SPHERE(void);
void SUB_SPHERES(void);
recomp_func_t void_resolve(uint32_t va)
{
    static const recomp_func_t fake[] = {changed, advance, drop, shows, visible, sphere, spheres, view};
    if (va == A_SPHERE) return SUB_SPHERE;
    if (va == A_SPHERES) return SUB_SPHERES;
    if (va == A_HIDDEN) return STUB_HIDDEN;
    if (va - FAKE < 0x80u) return fake[(va - FAKE) >> 4];
    if (!dump_mode && va - FAKE >= 0x130u) void_fatal("no function at %08X", va);
    callback_va = va;
    return other;
}
/* Another thread's turn: the registers come back, what lies below ESP does not. */
static uint32_t yields;
static void yield(void)
{
    ++totals[R_YIELD];
    if (++yields > 20000u) void_fatal("endless");
    for (uint32_t i = 1; i <= 64; ++i) st32(g_esp - i * 4u, 0xE1E1E1E1u);
}

/* ------------------------------------------------------------- random scenes */
static uint64_t state;
static uint32_t rnd(void)
{
    state = state * 0x5851F42D4C957F2Dull + 0x14057B7EF767814Full;
    return (uint32_t)((state >> 32) ^ (state >> 13));
}
static uint32_t below(uint32_t n) { return (uint32_t)((uint64_t)rnd() * n >> 32); }
static int one_in(uint32_t n) { return !below(n); }
static uint32_t hostile;                    /* one float in so many is a special one, 0 for none */
static float special(void)
{
    static const uint32_t bits[] = {0, 0x80000000u, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0xFFC00000u, 1u, 0x80000001u, 0x007FFFFFu,
        0x00800000u, 0x7F7FFFFFu, 0xFF7FFFFFu, 0x3F800000u, 0x3F800001u, 0xBF7FFFFFu, 0x0DA24260u, 0x5F000000u, 0x2B8CBCCCu, 0x7FA00001u};
    uint32_t v = one_in(4) ? rnd() : bits[below(sizeof bits / 4)];
    float f;
    memcpy(&f, &v, 4);
    return f;
}
static float real(float low, float high)
{
    if (hostile && one_in(hostile)) return special();
    return low + (high - low) * (float)(rnd() >> 8) * 0x1p-24f;
}
/* The clipper answers yes or no: its rounding shows only where a sphere just touches a plane. These place spheres there, a few
 * units in the last place to either side; the estimate itself need not be exact. */
static float nudge(float f, int ulps) { uint32_t b; memcpy(&b, &f, 4); b += (uint32_t)ulps; memcpy(&f, &b, 4); return f; }
static uint32_t aimed;
static int aimed_plane(void)
{
    const int32_t n = (int32_t)ld32(clip_va + 0x604u);
    return n <= 0 ? -1 : (int)below(n > 32 ? 32 : (uint32_t)n);
}
static double distance_to(int plane, double x, double y, double z)
{
    const uint32_t m = clip_va + (ld32(clip_va + 0x400u) << 7), p = clip_va + 0x404u + (uint32_t)plane * 16u;
    double sum = 0;
    for (uint32_t row = 0; row < 4; ++row)
        sum += (float)(ldf(m + row * 16u) * x + ldf(m + row * 16u + 4u) * y + ldf(m + row * 16u + 8u) * z + ldf(m + row * 16u + 12u)) * (double)ldf(p + row * 4u);
    return sum;
}
static void aim(uint32_t va)
{
    const int plane = aimed_plane();
    if (plane < 0) return;
    const double s = distance_to(plane, ldf(va), ldf(va + 4u), ldf(va + 8u));
    const float r = (float)(s < 0 ? -s : s);
    if (!(r > 1e-3f && r < 1e6f)) return;
    stf(va + 12u, nudge(r, (int)below(7) - 3));
    ++aimed;
}
static void aim_node(uint32_t node)                         /* the radius follows from the size: the corner moves along x */
{
    const int plane = aimed_plane();
    const double size = ldf(node + 0x18u), half = size * .5, r = 1.7320508075688772 * .75 * size;
    if (plane < 0) return;
    for (int pass = 0; pass < 3; ++pass) {
        const double x = ldf(node + 0xCu) + half, y = ldf(node + 0x10u) + half, z = ldf(node + 0x14u) + half;
        const double s = distance_to(plane, x, y, z), slope = distance_to(plane, x + 1., y, z) - s, want = s < 0 ? -r : r;
        if (!(slope * slope > .04)) return;
        const float to = (float)(ldf(node + 0xCu) + (want - s) / slope);
        if (!(to > -1e5f && to < 1e5f)) return;
        stf(node + 0xCu, to);
    }
    stf(node + 0xCu, nudge(ldf(node + 0xCu), (int)below(5) - 2));
    ++aimed;
}
static void aim_distance(uint32_t sphere)                   /* the near and far limit at one sub-part's distance */
{
    const uint32_t m = clip_va + (ld32(clip_va + 0x400u) << 7) + 0x40u;
    const double w = ldf(m + 0x3Cu);
    double sum = 0;
    for (uint32_t i = 0; i < 3; ++i) {
        const double c = ldf(m + 0xCu + i * 16u), d = ldf(sphere + i * 4u) - (float)((w < 0 ? -w : w) > 1e-12 ? c / w : c);
        sum += d * d;
    }
    double root = sum > 1 ? sum : 1;
    for (int i = 0; i < 60; ++i) root = .5 * (root + sum / root);
    if (sum > 1e-3 && sum < 1e9) { stf(A_DISTANCE, nudge((float)root, (int)below(5) - 2)); ++aimed; }
}
static uint32_t vector(uint32_t at, uint32_t count, uint32_t bytes)       /* begin, end, capacity; the storage */
{
    if (!count && one_in(2)) { st32(at, 0); st32(at + 4u, 0); st32(at + 8u, 0); return 0; }
    const uint32_t spare = below(3), data = heap((count + spare) * bytes + 4u);
    st32(at, data); st32(at + 4u, data + count * bytes); st32(at + 8u, data + (count + spare) * bytes);
    return data;
}
enum { PARTS = 12, EFFECTS = 8, OBJECTS = 8, MATERIALS = 6, TEXTURES = 3, SOURCES = 4 };
static uint32_t parts[PARTS], effects[EFFECTS], objects[OBJECTS], materials[MATERIALS], textures[TEXTURES], sources[SOURCES];
static uint32_t scene_va, collector_va, map_va, stamp, nodes_left, sorter_va, occluders[2];
static uint32_t vtable(uint32_t slots) { const uint32_t v = heap(slots * 4u); return v; }

static void counts(uint32_t object, int referenced)
{
    st32(object + 4u, below(200) + 1u + (one_in(12) ? 0x80000000u : 0) + (one_in(3) ? 0x00100000u : 0));
    st32(object + 8u, referenced && one_in(4) ? 1u + below(3) : 50u + below(1000));
}
static void sphere_at(uint32_t va) { for (int i = 0; i < 3; ++i) stf(va + i * 4u, real(-18.f, 18.f)); stf(va + 12u, real(0.f, one_in(4) ? 12.f : 3.f)); }

static uint32_t make_part(uint32_t material_vtable)
{
    const uint32_t part = heap(0x9Cu), shape = below(20);
    const uint32_t most = shape < 13 ? 1u + below(4) : shape < 16 ? below(13) : shape < 18 ? 26u + below(16) : shape < 19 ? 60u + below(10) : 240u + below(60);
    const uint32_t groups = most ? 1u + below(most > 20 ? 9 : 3) : below(2);
    (void)material_vtable;
    counts(part, 1);
    /* the combiner */
    static uint32_t usual, foreign;
    if (!case_index || 1) {
        usual = vtable(13); st32(usual + 0x24u, A_SPHERE); st32(usual + 0x28u, A_SPHERES); st32(usual + 0x30u, one_in(8) ? FAKE + 0x20u : A_HIDDEN);
        foreign = vtable(13); st32(foreign + 0x24u, FAKE + 0x50u); st32(foreign + 0x28u, FAKE + 0x60u); st32(foreign + 0x30u, FAKE + 0x20u);
    }
    const uint32_t combiner = heap(0x68u);
    st32(combiner, one_in(8) ? foreign : usual);
    counts(combiner, 0);
    sphere_at(combiner + 0x18u);
    if (one_in(3)) aim(combiner + 0x18u);
    for (int i = 0; i < 3; ++i) stf(combiner + 0x28u + i * 4u, real(0.f, 4.f));
    const float x = ldf(combiner + 0x18u), y = ldf(combiner + 0x1Cu), z = ldf(combiner + 0x20u);
    for (int k = 0; k < 2; ++k) {
        const uint32_t s = heap(most * 16u + 4u);
        for (uint32_t i = 0; i < most; ++i) {
            stf(s + i * 16u, x + real(-3.f, 3.f)); stf(s + i * 16u + 4u, y + real(-3.f, 3.f)); stf(s + i * 16u + 8u, z + real(-3.f, 3.f));
            stf(s + i * 16u + 12u, real(0.f, 2.f));
            if (one_in(3)) aim(s + i * 16u);
        }
        st32(combiner + (k ? 0x60u : 0x34u), s);
    }
    for (int k = 0; k < 2; ++k) {
        const uint32_t source = sources[below(SOURCES)];
        st32(combiner + 0x40u + k * 12u, k && one_in(2) ? 0 : source);
        st32(combiner + 0x44u + k * 12u, one_in(5) ? below(9) : ld32(source + 0x10u));
    }
    st8(combiner + 0x5Eu, one_in(3) ? 0 : 1u + below(255));
    st8(combiner + 0x5Cu, one_in(8) ? 1u + below(255) : 0);
    const uint32_t away = heap(28);
    sphere_at(away);
    for (int i = 0; i < 3; ++i) stf(away + 16u + i * 4u, real(0.f, 4.f));
    st32(combiner + 0x64u, away);
    st32(part + 0xCu, one_in(7) ? 0 : combiner);
    st32(part + 0x94u, combiner);
    for (uint32_t i = 0x10u; i < 0x24u; i += 4u) st32(part + i, rnd());
    /* the geometry, and the one a rebuild may bring */
    for (int k = 0; k < 2; ++k) {
        const uint32_t geometry = heap(0x20u), begin = 0x1000u * (1u + below(9));
        st32(geometry + 0xCu, one_in(6) ? stamp - 1u : stamp);
        st32(geometry + 0x10u, below(9));
        st32(geometry + 0x14u, begin);
        st32(geometry + 0x18u, begin + 4u * (k ? below(most + 1u) : most) - (one_in(60) ? 4u * (most + 2u) : 0));
        st32(part + (k ? 0x98u : 0x24u), geometry);
    }
    st32(part + 0x28u, one_in(6) ? 77u : ld32(ld32(part + 0x24u) + 0x10u));
    st32(part + 0x2Cu, (rnd() & ~0xE00u) | (one_in(5) ? 0x200u : 0) | (one_in(3) ? below(4) << 10 : 0));
    st32(part + 0x50u, one_in(4) ? ~0u : below(3));
    for (uint32_t i = 0; i < 8; ++i) st32(part + 0x54u + i * 4u, one_in(3) ? 0 : one_in(2) ? rnd() : rnd() & rnd() & rnd());
    const uint32_t table = heap(most * 8u + 4u);
    st32(part + 0x74u, table);
    for (uint32_t i = 0; i < most; ++i) {
        st32(table + i * 8u, rnd());
        st16(table + i * 8u + 2u, one_in(3) ? rnd() : 0xFFFFu);
        st32(table + i * 8u + 4u, below(groups));
    }
    const uint32_t group = vector(part + 0x80u, groups, 16);
    static const float scales[] = {1.f, 1.f, 1.f, 0.5f, 0.f, -0.f};
    for (uint32_t i = 0; i < groups; ++i) {
        st32(group + i * 16u, materials[below(one_in(2) ? 2 : MATERIALS)]);
        stf(group + i * 16u + 4u, hostile && one_in(6) ? special() : scales[below(6)]);
        st32(group + i * 16u + 8u, (rnd() & ~0xFFu) | (one_in(4) ? below(3) : 0));
        st32(group + i * 16u + 12u, one_in(3) ? textures[below(TEXTURES)] : 0);
    }
    st8(part + 0x90u, one_in(9) ? rnd() : 0);
    return part;
}
static void list_of_parts(uint32_t at)
{
    const uint32_t count = one_in(3) ? 0 : below(4), data = vector(at, count, 4);
    for (uint32_t i = 0; i < count; ++i) st32(data + i * 4u, parts[below(PARTS)]);
}
static uint32_t make_node(uint32_t depth, float x, float y, float z, float size)
{
    if (!nodes_left) return 0;
    --nodes_left;
    const uint32_t node = heap(0xB0u);
    stf(node + 0xCu, hostile && one_in(hostile) ? special() : x); stf(node + 0x10u, hostile && one_in(hostile) ? special() : y);
    stf(node + 0x14u, z); stf(node + 0x18u, hostile && one_in(hostile) ? special() : size);
    if (one_in(4)) aim_node(node);
    list_of_parts(node + 0x40u); list_of_parts(node + 0x4Cu); list_of_parts(node + 0x5Cu); list_of_parts(node + 0x68u);
    /* the effects, a ring with a head */
    const uint32_t head = heap(12);
    uint32_t last = head, count = one_in(3) ? 0 : below(4);
    st32(node + 0x78u, head);
    while (count--) {
        const uint32_t link = heap(12), effect = one_in(10) ? 0 : effects[below(EFFECTS)];
        st32(last, link); st32(link + 4u, last); st32(link + 8u, effect);
        last = link;
    }
    st32(last, head); st32(head + 4u, last);
    st32(node + 0x7Cu, one_in(3) ? 4u : ld32(scene_va + 0x80u));
    for (uint32_t at = 0x80u; at <= 0xA4u; at += 12u) {
        const uint32_t n = one_in(2) ? 0 : below(5), data = vector(node + at, n, 4);
        for (uint32_t i = 0; i < n; ++i) st32(data + i * 4u, one_in(8) ? 0 : objects[below(OBJECTS)]);
    }
    const float half = size * .5f;
    for (uint32_t i = 0; i < 8; ++i)
        st32(node + 0x1Cu + i * 4u, depth < 5 && below(3) ? make_node(depth + 1u, i & 1 ? x + half : x, i & 2 ? y + half : y, i & 4 ? z + half : z, half) : 0);
    return node;
}
static void random_clipper(void)
{
    const uint32_t c = clip_va, idx = below(8);
    for (uint32_t i = 0; i < 0x68Cu; i += 4) st32(c + i, rnd());
    st32(c + 0x400u, idx);
    for (uint32_t k = 0; k < 2; ++k)
        for (uint32_t i = 0; i < 16; ++i)
            stf(c + idx * 0x80u + k * 0x40u + i * 4u, i % 5 == 0 ? real(.7f, 1.3f) : i > 11 ? (one_in(3) ? real(-.05f, .05f) : 0.f) : i % 4 == 3 ? real(-6.f, 6.f) : real(-.4f, .4f));
    if (one_in(5)) stf(c + idx * 0x80u + 0x7Cu, one_in(2) ? 0.f : real(-1e-12f, 1e-12f));
    if (one_in(4)) stf(c + idx * 0x80u + 0x7Cu, real(.2f, 3.f));
    const uint32_t shape = below(16), n = shape < 9 ? 6 : shape < 12 ? below(9) : shape < 15 ? below(33) : 32, depth = below(20);
    st32(c + 0x604u, one_in(100) ? ~0u - below(5) : n);
    for (uint32_t i = 0; i < 32; ++i) {
        const uint32_t axis = i % 3;
        for (uint32_t k = 0; k < 3; ++k) stf(c + 0x404u + i * 16u + k * 4u, k == axis ? (i / 3 & 1 ? real(.6f, 1.1f) : real(-1.1f, -.6f)) : real(-.3f, .3f));
        stf(c + 0x404u + i * 16u + 12u, real(i < 6 ? 2.f : 8.f, i < 6 ? 16.f : 40.f));
    }
    st32(c + 0x688u, depth);
    st32(c + 0x608u + depth * 4u, one_in(8) ? 0 : one_in(3) ? rnd() : n >= 32 ? ~0u : (1u << n) - 1u + (one_in(6) ? rnd() << n : 0));
}
static void stale_records(uint32_t block, uint32_t record)
{
    /* a record not yet used can still hold what an earlier frame left: a part (weak), or a material (weak) and a texture (strong) */
    for (uint32_t k = 0; k < 0x80u; ++k) {
        const uint32_t r = block + 8u + k * record, weak = r + (record == 0x1Cu ? 0xCu : 0u);
        if (one_in(3)) { const uint32_t o = heap(16); counts(o, 0); st32(o + 8u, 1u + below(2)); st32(weak, o); }
        if (record == 0x1Cu && one_in(3)) {
            const uint32_t o = heap(16);
            counts(o, 0); st32(o + 4u, (one_in(2) ? rnd() & 0xFFF00000u : 0u) | (1u + below(2))); st32(r + 0x18u, o);
        }
    }
}
static void block_list(uint32_t at, uint32_t record, uint32_t block)
{
    /* a ring of blocks of 0x80 records; the current one is nearly full, full, or there is none */
    const uint32_t head = heap(8);
    st32(at, head);
    if (one_in(3)) {
        st32(head, head); st32(head + 4u, head);
        st32(at + 4u, 0); st32(at + 8u, 0);
        if (L_RING) st32(at + 0xCu, head);
        return;
    }
    uint32_t last = head, first = 0;
    const uint32_t blocks = 1u + below(2);
    for (uint32_t k = 0; k < blocks; ++k) {
        const uint32_t b = heap(block);
        memset(GPTR(b), 0, block);
        if (one_in(3)) stale_records(b, record);
        if (!first) first = b;
        st32(last, b); st32(b + 4u, last);
        last = b;
    }
    st32(last, head); st32(head + 4u, last);
    const uint32_t current = L_RING ? first : last, end = current + 8u + 0x7Fu * record;
    st32(at + 8u, end);
    st32(at + 4u, end - record * (one_in(3) ? 0 : below(4)) - (one_in(3) ? record * 60u : 0));
    if (L_RING) st32(at + 0xCu, current);
}
static void clear_map(void)
{
    for (int k = 0; k < 2; ++k) {
        const uint32_t at = map_va + (k ? L_BATCHES : 4u);
        st32(at + 4u, 0); st32(at + 8u, 0);
        if (L_RING) st32(at + 0xCu, ld32(at));
    }
    st32(map_va + L_INSTANCES + 4u, ld32(map_va + L_INSTANCES)); st32(map_va + L_PARTS + 4u, ld32(map_va + L_PARTS));
    if (ld32(map_va + L_ORDER)) st32(map_va + L_ORDER + 4u, ld32(map_va + L_ORDER) + 4u);
    for (uint32_t p = ld32(map_va + L_HASH + 4u); p < ld32(map_va + L_HASH + 8u); p += 4u) st32(p, 0);
    st32(map_va + L_HASH + 0x10u, 0);
}
static void make_scene(void)
{
    static const uint32_t sizes[] = {1, 2, 3, 7, 53, 97};
    stamp = 1000u + below(100);
    st32(A_STAMP, stamp);
    st8(A_DROP, one_in(3) ? 1 : 0);
    stf(A_DISTANCE, real(4.f, 30.f));
    st32(A_PARTS_DRAWN, rnd()); st32(A_SUBS_DRAWN, rnd());
    scene_va = heap(0x140u); collector_va = heap(0x20u); map_va = heap(0xA0u); clip_va = heap(0x68Cu);
    view_va = heap(0x80u);
    for (uint32_t i = 0; i < 32; ++i) stf(view_va + i * 4u, real(-2.f, 2.f));
    random_clipper();
    const uint32_t material_vtable[2] = {vtable(0x1C), vtable(0x1C)}, source_vtable = vtable(10), occluder_vtable = vtable(8);
    st32(material_vtable[0] + L_MATERIAL, FAKE + 0x30u);
    st32(material_vtable[1] + L_MATERIAL, FAKE + (one_in(2) ? 0x100u : one_in(2) ? 0x110u : 0x120u));       /* a getter, no, yes */
    st32(source_vtable + 0x1Cu, FAKE); st32(source_vtable + 0x20u, FAKE + 0x10u);
    st32(occluder_vtable + 0x1Cu, FAKE + 0x40u);
    for (int i = 0; i < 2; ++i) { occluders[i] = heap(16); st32(occluders[i], occluder_vtable); counts(occluders[i], 0); }
    for (int i = 0; i < MATERIALS; ++i) { materials[i] = heap(0xA0u); st32(materials[i], material_vtable[i & 1]); counts(materials[i], 1); st8(materials[i] + 0x97u, below(2)); st8(materials[i] + 0x98u, below(2)); }
    for (int i = 0; i < TEXTURES; ++i) { textures[i] = heap(16); counts(textures[i], 0); if (one_in(3)) st32(textures[i] + 4u, (rnd() & 0xFFF00000u) | below(3)); }
    for (int i = 0; i < SOURCES; ++i) {
        sources[i] = heap(0x18u); st32(sources[i], source_vtable);
        st32(sources[i] + 0xCu, one_in(6) ? stamp - 1u : stamp); st32(sources[i] + 0x10u, below(9));
    }
    for (int i = 0; i < OBJECTS; ++i) { objects[i] = heap(16); counts(objects[i], 1); }
    for (int i = 0; i < EFFECTS; ++i) {
        const uint32_t e = effects[i] = heap(0x58u);
        counts(e, 1);
        st32(e + 0x3Cu, rnd()); st16(e + 0x3Eu, one_in(3) ? rnd() : 0xFFFFu);
        st32(e + 0x40u, rnd());
        sphere_at(e + 0x44u);
        if (one_in(2)) aim(e + 0x44u);
    }
    for (int i = 0; i < PARTS; ++i) parts[i] = make_part(material_vtable[0]);
    for (int i = 0; i < PARTS; ++i)
        if (ld32(parts[i] + 0x2Cu) & 0xC00u && one_in(2)) aim_distance(ld32(ld32(parts[i] + 0x94u) + 0x34u));
    /* the draw map: batch 0 is always there */
    for (uint32_t i = 0; i < 0xA0u; i += 4u) st32(map_va + i, rnd());
    block_list(map_va + 4u, 0x20u, 0x1008u);
    block_list(map_va + L_BATCHES, 0x1Cu, 0xE08u);
    const uint32_t buckets = sizes[below(6)], table = heap(buckets * 4u);
    memset(GPTR(table), 0, buckets * 4u);
    st32(map_va + L_HASH + 4u, table); st32(map_va + L_HASH + 8u, table + buckets * 4u); st32(map_va + L_HASH + 0xCu, table + buckets * 4u);
    st32(map_va + L_HASH + 0x10u, 0);
    const uint32_t already = below(3);
    vector(map_va + L_INSTANCES, already, 4); vector(map_va + L_PARTS, already, 4);
    for (uint32_t i = 0; i < 6; ++i) stf(map_va + L_BOUNDS + i * 4u, hostile && one_in(4) ? special() : i < 3 ? 3e38f : -3e38f);
    const uint32_t zero = heap(0x1Cu), order = heap(12);
    memset(GPTR(zero), 0, 0x1Cu);
    if (one_in(2)) { const uint32_t m = materials[0]; st32(zero + 0xCu, m); }
    st32(order, zero);
    st32(map_va + L_ORDER, order); st32(map_va + L_ORDER + 4u, order + 4u); st32(map_va + L_ORDER + 8u, order + (one_in(2) ? 12u : 4u));
    /* the allocator: an owner thread or not, and what its two lists hold */
    const uint32_t thread = heap(0x40u), slots = heap(32);
    tls_block = heap(16);
    g_fs_base = thread;
    st32(A_TLS_INDEX, below(4));
    st32(thread + 0x2Cu, slots); st32(slots + ld32(A_TLS_INDEX) * 4u, tls_block);
    st32(tls_block + L_OWNER, one_in(5) ? 0 : 1);
    st32(tls_block + (L_OWNER ^ 0xCu), 0);
    st32(A_ALLOC_BASE, one_in(10) ? 0 : 0x20000000u);
    for (uint32_t k = 0; k < 8; ++k) if (k != 2 && k != 5) { const uint32_t b = heap(0x10u); st32(b, 0); st32(A_HEADS + k * 4u, b); }
    for (uint32_t k = 0; k < 2; ++k) {
        const uint32_t list = A_HEADS + (k ? 5u : 2u) * 4u;
        st32(list, 0);
        for (uint32_t n = one_in(4) ? 0 : below(60); n; --n) { const uint32_t b = heap(k ? 0x40u : 0x18u); st32(b, ld32(list)); st32(list, b); }
        if (k == below(2)) { st32(A_LAST_SIZE, k ? 0x39u + below(8) : 0x11u + below(8)); st32(A_LAST_BUCKET, list); }
    }
    /* the transparent renderer: its view is an object at +0xC */
    sorter_va = heap(0x20u);
    const uint32_t view_vtable = vtable(4);
    st32(view_vtable, FAKE + 0x70u);
    st32(sorter_va + 0xCu, view_vtable);
    /* the scene */
    st32(scene_va + 0x74u, one_in(4) ? 0 : materials[below(MATERIALS)]);
    st32(scene_va + 0x80u, 5u + below(4));
    st32(scene_va + 0x124u, one_in(2) ? 0 : occluders[0]);
    nodes_left = one_in(8) ? 90u : 1u + below(14);
    st32(scene_va + 0x14u, one_in(50) ? 0 : make_node(0, -16.f, -16.f, -16.f, one_in(2) ? 32.f : real(20.f, 44.f)));
}
static void next_traversal(uint32_t arguments[4])
{
    static const uint32_t usual[] = {3, 0x13, 9, 0xA, 0xB, 0xF};
    arguments[0] = clip_va; arguments[1] = collector_va;
    arguments[2] = one_in(4) ? below(32) : usual[below(6)];
    arguments[3] = one_in(3) ? below(3) : ~0u;
    for (uint32_t i = 0; i < 0x20u; i += 4u) st32(collector_va + i, rnd());
    st16(collector_va, one_in(3) ? rnd() : 0xFFFFu); st16(collector_va + 2u, one_in(2) ? 0 : 1u << below(16) | (one_in(4) ? 1u << below(16) : 0));
    st32(collector_va + 4u, one_in(4) ? 0 : sorter_va);
    st32(collector_va + 0xCu, one_in(2) ? 0 : occluders[1]);
    st32(collector_va + 0x10u, map_va);
}

/* The nodes' lists stay the original's here (tests/test_node_refresh.py has the native ones); the trails run. */
#include "trail.h"
#include "node_refresh_native.h"
int void_node_refresh_on = 0, void_trail_on = 1;
int void_node_refresh_native(void) { return 0; }
void void_trail_time(uint32_t ticks, uint32_t nodes) { (void)ticks; (void)nodes; }
struct void_trail *void_node_refresh_trail(uint32_t home, uint32_t frame) { (void)home; (void)frame; return NULL; }
void void_node_refresh(void_node_refresh_state *n, uint32_t lists, uint32_t frame) { (void)n; (void)lists; (void)frame; void_fatal("the node lists are not native here"); }

/* The warm-up's side (map_warmup_native.c), here with a ground of the size of the scene */
#include "map_warmup_native.h"
int void_map_warmup_on;
static float ground[4][4];
static uint32_t asked_ground;
int void_map_warmup_ground(float matrix[16], float planes[][4])
{
    ++asked_ground;
    for (int i = 0; i < 16; ++i) matrix[i] = i % 5 ? 0.f : 1.f;
    memcpy(planes, ground, sizeof ground);
    return 4;
}

/* ------------------------------------------------------------------ runs */
void void_cull_dispatch(void);
void SUB_TRAVERSE(void);
static uint32_t failures;
static struct { uint32_t esp, ebx, ebp, esi, edi; int fp_sp, fp_top; uint16_t tags; } after[2][3];
static void traverse(int native, const uint32_t arguments[4], uint32_t scene)
{
    phase = native ? "native" : "original";
    const uint32_t esp = STACK_TOP - 0x40u;
    for (int i = 0; i < 4; ++i) st32(esp + 4u + i * 4u, arguments[i]);
    st32(esp, 0xDEAD0000u);
    st32(esp + 0x14u, 0x600DF00Du);
    g_esp = esp; g_ecx = scene;
    g_eax = 0x11111111u; g_edx = 0x22222222u; g_ebx = 0x33333333u; g_ebp = 0x44444444u; g_esi = 0x55555555u; g_edi = 0x66666666u;
    if (native) void_cull_dispatch(); else SUB_TRAVERSE();
    after[native][traversal].esp = g_esp - esp; after[native][traversal].ebx = g_ebx; after[native][traversal].ebp = g_ebp;
    after[native][traversal].esi = g_esi; after[native][traversal].edi = g_edi; after[native][traversal].fp_sp = g_fp_sp;
    after[native][traversal].fp_top = g_fp_top; after[native][traversal].tags = g_fpu_tw;
    if (ld32(esp + 0x14u) != 0x600DF00Du) { printf("case %d: the caller's frame changed (%s)\n", case_index, phase); ++failures; }
}
#define FIRST_EVENTS 0
static event *kept;
static uint64_t warm_seen, warm_calls;
static uint8_t *memory_before, *memory_after, *image_before, *image_after;
static const uint32_t variables[] = {A_STAMP, A_DROP & ~3u, A_DISTANCE, A_PARTS_DRAWN, A_SUBS_DRAWN, A_LAST_SIZE, A_TLS_INDEX, A_LAST_BUCKET,
    A_ALLOC_BASE, A_HEADS, A_HEADS + 4u, A_HEADS + 8u, A_HEADS + 12u, A_HEADS + 16u, A_HEADS + 20u, A_HEADS + 24u, A_HEADS + 28u};
#define VARIABLES (sizeof variables / 4)
static int compare_logs(uint32_t first_count)
{
    const uint32_t n = first_count < event_count ? first_count : event_count;
    for (uint32_t i = 0; i < n; ++i)
        if (memcmp(kept + i, events + i, sizeof *events)) {
            const event *a = kept + i, *b = events + i;
            printf("case %d: call %u is %s(%08X %08X %08X %08X %08X %08X %08X), native %s(%08X %08X %08X %08X %08X %08X %08X)\n", case_index, i,
                   role_name[a->role], a->a, a->b, a->c, a->d, a->e, a->f, a->g, role_name[b->role], b->a, b->b, b->c, b->d, b->e, b->f, b->g);
            return 1;
        }
    if (first_count != event_count) {
        const event *a = first_count > event_count ? kept + n : events + n;
        printf("case %d: %u calls, native %u; the first extra %s(%08X %08X)\n", case_index, first_count, event_count, role_name[a->role], a->a, a->b);
        return 1;
    }
    return 0;
}
static void random_case(int index)
{
    uint32_t arguments[3][4];
    case_index = index; traversal = 0; phase = "setup";
    state = (uint64_t)index * 0x9E3779B97F4A7C15ull + 0x1234567u;
    for (int i = 0; i < 4; ++i) rnd();
    seed = rnd();
    hostile = one_in(3) ? 3u + below(40) : 0;
    meddling = 0; yields = 0; heap_at = 0; temp_at = 0; temp_mode = 0; event_count = 0;
    make_scene();
    const int whole = index % 64 == 0;                      /* the image's data in full now and then, its known variables always */
    const uint32_t meddles = one_in(4), times = 1u + below(3), plan = rnd();
    for (int native = 0; native < 2; ++native) {
        static uint32_t start_at, first_count, end_at;
        static uint64_t start_state;
        static uint32_t values[2][VARIABLES];
        if (!native) {
            memcpy(memory_before, GPTR(ARENA), heap_at); start_at = heap_at; start_state = state;
            for (uint32_t i = 0; i < VARIABLES; ++i) values[0][i] = ld32(variables[i]);
            if (whole) memcpy(image_before, GPTR(DATA_BASE), DATA_SIZE);
        }
        else {
            first_count = event_count; end_at = heap_at;
            memcpy(kept, events, first_count * sizeof *events);
            memcpy(memory_after, GPTR(ARENA), end_at);
            if (whole) memcpy(image_after, GPTR(DATA_BASE), DATA_SIZE);
            memcpy(GPTR(ARENA), memory_before, start_at); memset(GPTR(ARENA + start_at), 0, end_at > start_at ? end_at - start_at : 0);
            for (uint32_t i = 0; i < VARIABLES; ++i) { values[1][i] = ld32(variables[i]); st32(variables[i], values[0][i]); }
            if (whole && memcmp(GPTR(DATA_BASE), image_before, DATA_SIZE)) void_fatal("the original writes other data of the image");
            heap_at = start_at; state = start_state; event_count = 0; temp_at = 0;
        }
        meddling = meddles;
        g_backedges = plan & 0xFFFFu;                       /* hand-overs come at another place in every case */
        for (traversal = 0; traversal < (int)times; ++traversal) {
            if (traversal) {                                /* the next pass, or the next frame */
                if (plan >> (16 + traversal) & 1u) st32(A_STAMP, ld32(A_STAMP) + 1u);
                if (plan >> (20 + traversal) & 1u) st32(scene_va + 0x80u, ld32(scene_va + 0x80u) + 1u);
                if (plan >> (24 + traversal) & 1u) clear_map();
            }
            next_traversal(arguments[traversal]);
            traverse(native, arguments[traversal], scene_va);
            for (uint32_t i = 0; i < 24u; i += 4u) st32(map_va + L_BOUNDS + i, one_nan(ld32(map_va + L_BOUNDS + i)));
        }
        if (native) {
            int bad = compare_logs(first_count);
            if (heap_at != end_at) { if (!bad) printf("case %d: heap %X, native %X\n", index, end_at, heap_at); bad = 1; }
            else if (memcmp(GPTR(ARENA), memory_after, end_at)) {
                uint32_t i = 0;
                while (ld32(ARENA + i) == *(uint32_t *)(memory_after + i)) i += 4;
                if (!bad) printf("case %d: memory at arena+%X (map+%X scene+%X clip+%X): %08X, native %08X; hostile %u\n", index, i, ARENA + i - map_va,
                                 ARENA + i - scene_va, ARENA + i - clip_va, *(uint32_t *)(memory_after + i), ld32(ARENA + i), hostile);
                bad = 1;
            }
            if (bad && verbose)
                for (uint32_t i = 0; i < event_count; ++i) {
                    const event *e = events + i;
                    printf("  %u %s(%08X %08X %08X %08X %08X %08X %08X)\n", i, role_name[e->role], e->a, e->b, e->c, e->d, e->e, e->f, e->g);
                }
            for (uint32_t i = 0; i < VARIABLES; ++i)
                if (ld32(variables[i]) != values[1][i]) {
                    if (!bad) printf("case %d: variable %08X is %08X, native %08X\n", index, variables[i], values[1][i], ld32(variables[i]));
                    bad = 1;
                }
            if (whole && memcmp(GPTR(DATA_BASE), image_after, DATA_SIZE)) { if (!bad) printf("case %d: the image's data differ\n", index); bad = 1; }
            for (int t = 0; t < (int)times; ++t) {
                const uint32_t saved[4] = {after[1][t].ebx, after[1][t].ebp, after[1][t].esi, after[1][t].edi}, want[4] = {0x33333333u, 0x44444444u, 0x55555555u, 0x66666666u};
                if (after[0][t].esp != after[1][t].esp || after[1][t].esp != 0x14u || memcmp(saved, want, 16) || after[0][t].fp_sp != after[1][t].fp_sp ||
                    after[0][t].fp_top != after[1][t].fp_top || after[0][t].tags != after[1][t].tags) {
                    if (!bad) printf("case %d: registers after traversal %d\n", index, t);
                    bad = 1;
                }
            }
            failures += (uint32_t)bad;
        }
    }
}

/* ------------------------------------------------------------- the warm-up */
enum { WARM_ENTRIES = 65536 };
typedef struct { uint32_t material, part, row, mask; } warm_entry;
static warm_entry warm_all[WARM_ENTRIES];
/* What a traversal put on its lists: the batches of the draw map (kind 0), the parts handed to the transparent renderer (kind 1) */
static uint32_t warm_lists(warm_entry *out, uint32_t *bare)
{
    static uint8_t used[0x10000];
    uint32_t n = 0;
    memset(used, 0, sizeof used);
    const uint32_t order = ld32(map_va + L_ORDER), end = ld32(map_va + L_ORDER + 4u), listed = ld32(map_va + L_PARTS);
    for (uint32_t at = order + 4u; at < end; at += 4u) {
        const uint32_t b = ld32(at);
        for (uint32_t e = ld32(b); e < ld32(b + 4u) && n < WARM_ENTRIES; e += 8u) {
            out[n++] = (warm_entry){ld32(b + 0xCu), ld32(listed + (ld32(e) & 0xFFFFu) * 4u) - 0xCu, ld32(e) >> 16, ld32(e + 4u)};
            used[ld32(e) & 0xFFFFu] = 1;
        }
    }
    *bare = 0;                                              /* parts without a batch: nothing of them was in sight */
    for (uint32_t i = 0; i < (ld32(map_va + L_PARTS + 4u) - listed) / 4u; ++i) *bare += !used[i];
    for (uint32_t i = 0; i < event_count && n < WARM_ENTRIES; ++i)
        if (events[i].role == R_SORTED) out[n++] = (warm_entry){events[i].c | 1u, events[i].b - 0xCu, events[i].e, 0};
    return n;
}
/* the calls that make a part ready. Not dead and release: the draw list's records hold references too, so an object whose
 * part lets go of it during the update dies here at once and in an ordinary traversal with the list. */
static int ready_role(uint32_t role) { return role == R_BUILD || role == R_GROUPS || role == R_UPDATE || role == R_EFFECT || role == R_FINISH; }
static int warm_again(uint32_t k)              /* the same call has been made before in this traversal */
{
    for (uint32_t i = 0; i < k; ++i) if (!memcmp(kept + i, kept + k, sizeof *kept)) return 1;
    return 0;
}
static void warm_case(int index)
{
    static const char *const names[3] = {"ground in the clipper", "warm-up with lists", "warm-up"};
    uint32_t arguments[4], start_at, first_count = 0, end_at = 0, all = 0, bare = 0, values[VARIABLES];
    case_index = index; traversal = 0; phase = "setup";
    state = (uint64_t)index * 0x9E3779B97F4A7C15ull + 0x7654321u;
    for (int i = 0; i < 4; ++i) rnd();
    seed = rnd(); steady = 1; hostile = 0; meddling = 0; yields = 0; heap_at = 0; temp_at = 0; temp_mode = 0; event_count = 0;
    make_scene();
    next_traversal(arguments);
    clear_map();
    /* a warm-up asks no occluder and takes the near and the far variant of a part: the ordinary traversal gets parts without variants */
    static uint32_t variant[PARTS];
    st32(collector_va + 0xCu, 0); st32(scene_va + 0x124u, 0);
    for (int i = 0; i < PARTS; ++i) { variant[i] = ld32(parts[i] + 0x2Cu) & 0xC00u; st32(parts[i] + 0x2Cu, ld32(parts[i] + 0x2Cu) & ~0xC00u); }
    for (int i = 0; i < 4; ++i) { const float side = i & 1 ? -1.f : 1.f; memset(ground[i], 0, 16); ground[i][i >> 1] = side; ground[i][3] = real(1.f, 14.f); }
    const uint32_t clip = clip_va, matrix = clip + (ld32(clip + 0x400u) << 7), top = clip + 0x608u + ld32(clip + 0x688u) * 4u, plan = rnd();
    st32(top, 15u);
    memcpy(memory_before, GPTR(ARENA), heap_at); start_at = heap_at;
    for (uint32_t i = 0; i < VARIABLES; ++i) values[i] = ld32(variables[i]);
    const uint64_t start_state = state;
    for (int run = 0; run < 3; ++run) {
        static uint8_t clipper[0x604];
        if (run) {
            memcpy(GPTR(ARENA), memory_before, start_at);
            memset(GPTR(ARENA + start_at), 0, heap_at - start_at);
            for (uint32_t i = 0; i < VARIABLES; ++i) st32(variables[i], values[i]);
        }
        heap_at = start_at; state = start_state; event_count = 0; temp_at = 0; g_backedges = plan & 0xFFFFu;
        if (!run) {
            for (int i = 0; i < 16; ++i) stf(matrix + i * 4u, i % 5 ? 0.f : 1.f);
            memcpy(GPTR(clip + 0x404u), ground, sizeof ground); st32(clip + 0x604u, 4);
        }
        for (int i = 0; run && i < PARTS; ++i) st32(parts[i] + 0x2Cu, ld32(parts[i] + 0x2Cu) | variant[i]);
        memcpy(clipper, GPTR(clip), sizeof clipper);
        void_map_warmup_on = run == 2 ? 3 : run ? 2 : 0; asked_ground = 0;
        traverse(1, arguments, scene_va);
        void_map_warmup_on = 0;
        for (int i = 0; i < PARTS; ++i) st32(parts[i] + 0x2Cu, ld32(parts[i] + 0x2Cu) & ~0xC00u);
        int bad = after[1][0].esp != 0x14u || after[1][0].ebx != 0x33333333u || after[1][0].ebp != 0x44444444u || after[1][0].esi != 0x55555555u || after[1][0].edi != 0x66666666u;
        if (bad) printf("case %d: registers after the %s\n", index, names[run]);
        if (memcmp(clipper, GPTR(clip), sizeof clipper)) { bad = 1; printf("case %d: the clipper changed (%s)\n", index, names[run]); }
        if (!run) {
            first_count = event_count; end_at = heap_at;
            memcpy(kept, events, first_count * sizeof *events);
            memcpy(memory_after, GPTR(ARENA), end_at);
            all = warm_lists(warm_all, &bare);
            if (asked_ground) { bad = 1; printf("case %d: an ordinary traversal takes the ground\n", index); }
        } else if (run == 1) {
            bad |= compare_logs(first_count);
            memcpy(memory_after + (clip - ARENA), GPTR(clip), 0x608u);
            if (heap_at != end_at || memcmp(GPTR(ARENA), memory_after, end_at)) { if (!bad) printf("case %d: memory after the %s\n", index, names[run]); bad = 1; }
        } else {
            /* the calls that make a part ready, one for one; those of the lists may be missing, nothing may be new */
            static warm_entry nothing[WARM_ENTRIES];
            uint32_t k = 0, i = 0;
            if (warm_lists(nothing, &bare) || bare) { if (!bad) printf("case %d: %u parts and more on the lists\n", index, bare); bad = 1; }
            for (;; ++k, ++i) {
                while (k < first_count && !ready_role(kept[k].role)) ++k;
                while (i < event_count && !ready_role(events[i].role)) ++i;
                if (k >= first_count || i >= event_count) break;
                /* the lists ask for a part's sphere again: a repeated call of theirs is passed over */
                while (k < first_count && (!ready_role(kept[k].role) || memcmp(kept + k, events + i, sizeof *kept))) { if (ready_role(kept[k].role) && !warm_again(k)) { if (!bad) printf("case %d: call %u (%s %08X) is missing\n", index, k, role_name[kept[k].role], kept[k].a); bad = 1; } ++k; }
                ++warm_calls;
            }
            for (; k < first_count; ++k) if (ready_role(kept[k].role) && !warm_again(k)) { if (!bad) printf("case %d: call %u (%s %08X) is missing at the end\n", index, k, role_name[kept[k].role], kept[k].a); bad = 1; }
            for (; i < event_count; ++i) if (ready_role(events[i].role)) { if (!bad) printf("case %d: a new call %u (%s)\n", index, i, role_name[events[i].role]); bad = 1; }
            warm_seen += all;
        }
        failures += (uint32_t)bad;
    }
}

/* -------------------------------------------------------- recorded scenes */
static uint8_t *pristine;                   /* the dump file */
typedef struct { uint32_t va, bytes; const uint8_t *data; } piece;
static piece *pieces;
static uint32_t piece_count;
static const uint8_t *original_page(uint32_t va)
{
    uint32_t low = 0, high = piece_count;
    while (low < high) { const uint32_t mid = (low + high) / 2; if (pieces[mid].va + pieces[mid].bytes <= va) low = mid + 1; else high = mid; }
    static uint8_t page[4096];
    memset(page, 0, sizeof page);
    for (; low < piece_count && pieces[low].va < va + 4096u; ++low)
        for (uint32_t i = 0; i < 4096u; i += 4u)
            if (va + i - pieces[low].va < pieces[low].bytes) memcpy(page + i, pieces[low].data + (va + i - pieces[low].va), 4);
    return page;
}
static void load_dump(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) void_fatal("no dump %s", path);
    _fseeki64(f, 0, 2);
    const int64_t size = _ftelli64(f);
    _fseeki64(f, 0, 0);
    pristine = malloc((size_t)size);
    fread(pristine, 1, (size_t)size, f);
    fclose(f);
    pieces = malloc(sizeof *pieces * 1000000);
    for (int64_t at = 0;;) {
        uint32_t h[4];
        memcpy(h, pristine + at, 16);
        at += 16;
        if (!h[0]) break;
        if (h[0] == 1) continue;
        pieces[piece_count++] = (piece){h[1], h[2], pristine + at};
        const uint32_t low = h[1] & ~0xFFFFu, high = (h[1] + h[2] + 0xFFFFu) & ~0xFFFFu;
        commit(low, high - low);
        memcpy(GPTR(h[1]), pristine + at, h[2]);
        at += h[2];
    }
}
static uint32_t dirty_pages(uint32_t *out)
{
    static void *found[200000];
    uint64_t count = 200000;
    unsigned long granularity;
    if (GetWriteWatch(1, GPTR(0), (size_t)1 << 32, found, &count, &granularity)) void_fatal("write watch");
    uint32_t n = 0;
    for (uint64_t i = 0; i < count; ++i) {
        const uint32_t va = GVA(found[i]);
        if (va < STACK) out[n++] = va;
    }
    return n;
}
/* A frustum for a scene whose clipper was gone: at the middle of its root, matrix 0 a plain one. */
static void synthetic_clipper(uint32_t clip, uint32_t scene, float share)
{
    memset(GPTR(clip), 0, 0x68Cu);
    const uint32_t root = ld32(scene + 0x14u);
    const float size = ldf(root + 0x18u), x = ldf(root + 0xCu) + size * .5f, y = ldf(root + 0x10u) + size * .5f, z = ldf(root + 0x14u) + size * .5f;
    for (int k = 0; k < 2; ++k) for (int i = 0; i < 4; ++i) stf(clip + k * 0x40u + i * 20u, 1.f);
    stf(clip + 0xCu, -x); stf(clip + 0x1Cu, -y); stf(clip + 0x2Cu, -z);
    stf(clip + 0x4Cu, x); stf(clip + 0x5Cu, y); stf(clip + 0x6Cu, z);
    static const float planes[6][3] = {{.8f, 0, .6f}, {-.8f, 0, .6f}, {0, .8f, .6f}, {0, -.8f, .6f}, {0, 0, 1.f}, {0, 0, -1.f}};
    for (int i = 0; i < 6; ++i) { for (int k = 0; k < 3; ++k) stf(clip + 0x404u + i * 16u + k * 4u, planes[i][k]); stf(clip + 0x410u + i * 16u, size * share); }
    st32(clip + 0x604u, 6); st32(clip + 0x608u, 63);
}
static void recorded(const char *path, uint32_t scene, uint32_t clip, float share, uint32_t flags, uint32_t map_from, int times)
{
    static uint32_t dirty[2][200000], pages[2];
    static uint8_t *copy;
    dump_mode = 1; answer_mode = 1;
    load_dump(path);
    tls_block = heap(16); st32(tls_block + L_OWNER, 0);     /* not the owner thread: every block comes from the stub */
    { const uint32_t thread = heap(0x40u), slots = heap(1024 * 4); g_fs_base = thread; st32(thread + 0x2Cu, slots); st32(slots + ld32(A_TLS_INDEX) * 4u, tls_block); }
    const uint32_t c = heap(0x68Cu);
    if (clip) memcpy(GPTR(c), GPTR(clip), 0x68Cu); else synthetic_clipper(c, scene, share);
    clip_va = c;
    collector_va = heap(0x20u); map_va = heap(0xA0u); view_va = heap(0x80u); sorter_va = heap(0x20u);
    for (uint32_t i = 0; i < 32; ++i) stf(view_va + i * 4u, .25f);
    st32(sorter_va + 0xCu, heap(4)); st32(ld32(sorter_va + 0xCu), FAKE + 0x70u);
    memset(GPTR(collector_va), 0, 0x20u); memset(GPTR(map_va), 0, 0xA0u);
    st16(collector_va, 0xFFFFu); st32(collector_va + 4u, flags & 8u ? 0 : sorter_va); st32(collector_va + 0x10u, map_va);
    hostile = 0;
    for (int k = 0; k < 2; ++k) { const uint32_t head = heap(8), at = map_va + (k ? L_BATCHES : 4u); st32(head, head); st32(head + 4u, head); st32(at, head); if (L_RING) st32(at + 0xCu, head); }
    const uint32_t table = heap(1543 * 4), zero = heap(0x1Cu), order = heap(4096 * 4);
    memset(GPTR(table), 0, 1543 * 4); memset(GPTR(zero), 0, 0x1Cu);
    st32(map_va + L_HASH + 4u, table); st32(map_va + L_HASH + 8u, table + 1543 * 4); st32(map_va + L_HASH + 0xCu, table + 1543 * 4);
    st32(order, zero); st32(map_va + L_ORDER, order); st32(map_va + L_ORDER + 4u, order + 4u); st32(map_va + L_ORDER + 8u, order + 4096 * 4);
    (void)map_from;
    const uint32_t start = heap_at, arguments[4] = {c, collector_va, flags, ~0u};
    memcpy(memory_before, GPTR(ARENA), start);
    dirty_pages(dirty[0]);
    int64_t t0, t1, hz, best[2] = {INT64_MAX, INT64_MAX};
    QueryPerformanceFrequency(&hz);
    uint32_t first_count = 0, end_at = 0;
    for (int round = 0; round < times; ++round)
        for (int native = 0; native < 2; ++native) {
            traversal = 0; event_count = 0; heap_at = start; temp_at = 0; g_backedges = 0;
            memcpy(GPTR(ARENA), memory_before, start);
            QueryPerformanceCounter(&t0);
            traverse(native, arguments, scene);
            QueryPerformanceCounter(&t1);
            if (t1 - t0 < best[native]) best[native] = t1 - t0;
            pages[native] = dirty_pages(dirty[native]);
            if (!round) {
                if (!native) {
                    first_count = event_count; end_at = heap_at;
                    memcpy(kept, events, first_count * sizeof *events);
                    memcpy(memory_after, GPTR(ARENA), end_at);
                    copy = malloc((size_t)pages[0] * 4096u + 1u);
                    for (uint32_t i = 0; i < pages[0]; ++i) memcpy(copy + (size_t)i * 4096u, GPTR(dirty[0][i]), 4096);
                } else {
                    int bad = compare_logs(first_count);
                    if (heap_at != end_at || memcmp(GPTR(ARENA), memory_after, end_at)) { bad = 1; printf("dump: the draw map differs\n"); }
                    for (uint32_t i = 0, k = 0; i < pages[0] || k < pages[1];) {
                        const uint32_t a = i < pages[0] ? dirty[0][i] : ~0u, b = k < pages[1] ? dirty[1][k] : ~0u, va = a < b ? a : b;
                        const uint8_t *want = a == va ? copy + (size_t)i * 4096u : original_page(va);
                        if (memcmp(want, GPTR(va), 4096)) { if (!bad) printf("dump: page %08X differs\n", va); bad = 1; }
                        i += a == va; k += b == va;
                    }
                    failures += (uint32_t)bad;
                }
            }
            for (uint32_t i = 0; i < pages[native]; ++i) memcpy(GPTR(dirty[native][i]), original_page(dirty[native][i]), 4096);
            if (dirty_pages(dirty[native]) != 0 && round > times) void_fatal("restore");
        }
    printf("dump: %u calls, %u pages, map: %u instances, %u batches, heap %X; %.1f us, native %.1f us\n", first_count, pages[1],
           (ld32(map_va + L_INSTANCES + 4u) - ld32(map_va + L_INSTANCES)) / 4u, (ld32(map_va + L_ORDER + 4u) - ld32(map_va + L_ORDER)) / 4u, end_at,
           best[0] * 1e6 / hz, best[1] * 1e6 / hz);
}

int main(int argc, char **argv)
{
    int cases = 0, first = 0, times = 5, warm = 0;
    uint32_t scene = 0, clip = 0, flags = 3;
    float share = .1f;
    const char *dump = NULL;
    for (int i = 1; i < argc; ++i) {
        if (!strncmp(argv[i], "cases=", 6)) cases = atoi(argv[i] + 6);
        else if (!strncmp(argv[i], "first=", 6)) first = atoi(argv[i] + 6);
        else if (!strncmp(argv[i], "times=", 6)) times = atoi(argv[i] + 6);
        else if (!strncmp(argv[i], "dump=", 5)) dump = argv[i] + 5;
        else if (!strncmp(argv[i], "scene=", 6)) scene = (uint32_t)strtoul(argv[i] + 6, NULL, 16);
        else if (!strncmp(argv[i], "clip=", 5)) clip = argv[i][5] == 's' ? 0 : (uint32_t)strtoul(argv[i] + 5, NULL, 16);
        else if (!strncmp(argv[i], "share=", 6)) share = (float)atof(argv[i] + 6);
        else if (!strncmp(argv[i], "flags=", 6)) flags = (uint32_t)strtoul(argv[i] + 6, NULL, 0);
        else if (!strcmp(argv[i], "verbose")) verbose = 1;
        else if (!strcmp(argv[i], "warm")) warm = 1;
        else return 2;
    }
    AddVectoredExceptionHandler(1, fault);
    if (!VirtualAlloc(GPTR(0), (size_t)1 << 32, 0x2000 | (dump ? 0x200000 : 0), 4)) { printf("cannot reserve\n"); return 2; }
    commit(EXE_BASE, EXE_SIZE);
    commit(STACK, STACK_SIZE); commit(TEMP, TEMP_SIZE); commit(ARENA, ARENA_SIZE); commit(FAKE, 0x1000);
    FILE *f = fopen("exe.bin", "rb");
    if (!f || fread(GPTR(EXE_BASE), 1, EXE_SIZE, f) != EXE_SIZE) { printf("no exe.bin\n"); return 2; }
    fclose(f);
    events = malloc(EVENTS * sizeof *events); kept = malloc(EVENTS * sizeof *events);
    memory_before = malloc(ARENA_SIZE); memory_after = malloc(ARENA_SIZE);
    image_before = malloc(DATA_SIZE); image_after = malloc(DATA_SIZE);
    static const uint8_t getter[7] = {0x8A, 0x81, 0x97, 0, 0, 0, 0xC3}, no[3] = {0x32, 0xC0, 0xC3}, yes[3] = {0xB0, 0x01, 0xC3};
    memcpy(GPTR(FAKE + 0x100u), getter, 7); memcpy(GPTR(FAKE + 0x110u), no, 3); memcpy(GPTR(FAKE + 0x120u), yes, 3);
    fp_cw_masks(g_fpu_cw);
    recomp_yield_hook = yield;
    if (dump) recorded(dump, scene, clip, share, flags, 0, times);
    for (int i = first; i < first + cases && failures < 5; ++i) if (warm) warm_case(i); else random_case(i);
    printf("calls:");
    for (int r = 0; r < R_COUNT; ++r) printf(" %s=%llu", role_name[r], (unsigned long long)totals[r]);
    printf(" taken=%u aimed=%u batches=%llu warm=%llu\n%u failing\n", taken, aimed, (unsigned long long)warm_seen, (unsigned long long)warm_calls, failures);
    return failures != 0;
}
'''

CLANG_FLAGS = ["/nologo", "/W0", "/O2", "/std:c11", "/D_CRT_SECURE_NO_WARNINGS", "/clang:--target=x86_64-pc-windows-msvc",
               "/clang:-fno-strict-aliasing", "/clang:-fwrapv", "/clang:-ffp-contract=off", "/DRECOMP_X87_WINDOW",
               "/DRECOMP_X87_LEAN", "/DVOID_GUEST_BASE=0x200000000ull", "/DRECOMP_YIELD_EVERY=0x400u"]


def edition_flags(edition):
    return [] if edition == "toe" else ["/DHOMM5_LEGACY_UI=1", '/DHOMM5_EDITION="%s"' % edition]


def image(edition):
    return pefile.PE(str(generated_root(edition) / "input/H5_Game.exe"), fast_load=True)


def data_section(edition):
    pe = image(edition)
    base = pe.OPTIONAL_HEADER.ImageBase
    addresses = [int(here_address(edition, a), 16) for a in DATA.values()]
    low = min(addresses) & ~0xFFF
    return low, ((max(addresses) + 0x1FFF) & ~0xFFF) - low


def address_header(edition):
    names = {**STUBS, **WRAPPED}
    lines = ["#pragma once", '#include "recomp_types.h"']
    lines += ["#define A_%s 0x%su" % (k, here_address(edition, v)) for k, v in DATA.items()]
    lines += ["#define STUB_%s sub_%s" % (k, here_address(edition, v)) for k, v in STUBS.items()]
    for k, v in WRAPPED.items():
        lines += ["#define WRAP_%s sub_%s" % (k, here_address(edition, v)), "#define REAL_%s real_%s" % (k, here_address(edition, v))]
    lines.append("#define A_HIDDEN 0x%su" % here_address(edition, STUBS["HIDDEN"]))
    lines.append("#define L_OWNER %du" % (4 if edition == "toe" else 8))
    for k, v in zip(("TRAVERSE", "SPHERE", "SPHERES"), ROOTS):
        lines += ["#define SUB_%s sub_%s" % (k, here_address(edition, v)), "#define A_%s 0x%su" % (k, here_address(edition, v))]
    for name, value in zip(("MATERIAL", "INSTANCES", "PARTS", "ORDER", "BOUNDS", "HASH", "BATCHES", "RING"), LAYOUT[edition]):
        lines.append("#define L_%s 0x%Xu" % (name, value))
    pe = image(edition)
    lines.append("#define EXE_BASE 0x%08Xu" % pe.OPTIONAL_HEADER.ImageBase)
    lines.append("#define EXE_SIZE 0x%08Xu" % ((pe.OPTIONAL_HEADER.SizeOfImage + 0xFFFF) & ~0xFFFF))
    lines.append("#define DATA_BASE 0x%08Xu\n#define DATA_SIZE 0x%08Xu" % data_section(edition))
    return "\n".join(lines) + "\n"


def compile_all(jobs, env):
    todo = [job for job in jobs if not job[1].is_file() or not job[1].with_suffix(".stamp").is_file()
            or job[1].with_suffix(".stamp").read_text() != job[4]]

    def run(job):
        source, obj, flags, cwd, stamp = job
        command([CLANG, *flags, "/c", str(source), "/Fo" + str(obj)], cwd, env)
        obj.with_suffix(".stamp").write_text(stamp)

    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
        for future in [pool.submit(run, job) for job in todo]:
            future.result()


def oracle_units(edition, extracted):
    """The production units with only the closure's bodies; the two wrapped ones under another name."""
    units = dict(extracted["units"])
    for toe in WRAPPED.values():
        a = here_address(edition, toe)
        before = "void sub_%s(void) {" % a
        assert sum(t.count(before) for t in units.values()) == 1, a
        units = {n: t.replace(before, "void real_%s(void) {" % a) for n, t in units.items()}
    return units


def common_objects(edition, env):
    extracted = production(edition)
    common = here(edition) / "common"
    common.mkdir(parents=True, exist_ok=True)
    known = set(extracted["defined"]) | {here_address(edition, a) for a in STUBS.values()}
    funcs = "#pragma once\n#include \"recomp_types.h\"\nvoid void_lift_trap(uint32_t address, const char *instruction);\n"
    funcs += "".join("void sub_%s(void);\n" % a for a in sorted(known | set(extracted["referenced"])))
    probe = PROBE + "".join("void sub_%s(void) { void_fatal(\"sub_%s is outside the test\"); }\n" % (a, a)
                            for a in sorted(set(extracted["referenced"]) - known))
    headers = {"game_funcs.h": funcs, "recomp_types.h": pc_header((ROOT / "android/runtime/recomp_types.h").read_text()), "host.h": HOST_SHIM,
               "addresses.h": address_header(edition),
               **{n: (ROOT / "android/host" / n).read_text(encoding="utf-8") for n in ("native_mode.h", "trail.h", "node_refresh_native.h", "map_warmup_native.h")}}
    for name, text in headers.items():
        write_if_changed(common / name, text)
    exe = image(edition)
    size = (exe.OPTIONAL_HEADER.SizeOfImage + 0xFFFF) & ~0xFFFF
    mapped = exe.get_memory_mapped_image()[:size]
    write_if_changed(common / "exe.bin", mapped + bytes(size - len(mapped)))
    stamp = digest_text(*headers.values())
    flags = CLANG_FLAGS + ["/I" + str(common)] + edition_flags(edition)
    sources = {"oracle_" + unit: (text, flags + ["/DRECOMP_LOCAL_REGS", "/DRECOMP_PLAIN_MEMORY"])
               for unit, text in oracle_units(edition, extracted).items()}
    sources["probe.c"] = (probe, flags)
    jobs = []
    for name, (text, unit_flags) in sorted(sources.items()):
        write_if_changed(common / name, text)
        jobs.append((common / name, common / (name[:-2] + ".obj"), unit_flags, common, digest_text(text, stamp, *unit_flags)))
    return common, flags, jobs


def contract_rows(edition):
    """(addresses, reference addresses) the native file needs, from the contract if it has them, else from the proof."""
    needed, rows = cull_address_map.source_addresses(), contract(edition)
    listed = rows["reference_addresses"].get(RELATIVE)
    if listed is not None:
        return {a: rows["addresses"].get(a) for a in needed}, listed
    return {a: here_address(edition, a) for a in needed}, needed


def kernel_source(edition, change=None):
    """cull_native.c, or `change` of its text, as the edition's build compiles it (tools/port_patches.py:adapt_host_source)."""
    text = SOURCE.read_bytes().replace(b"\r\n", b"\n")
    if change:
        text = change(text.decode("utf-8")).encode("utf-8")
    if edition == "toe":
        return text.decode("utf-8")
    from port_patches import legacy_ui_branch
    text = legacy_ui_branch(text, True).decode("utf-8")
    addresses, listed = contract_rows(edition)
    return re.sub(r"(0x|sub_)([0-9A-Fa-f]{8})(?![0-9A-Fa-f])",
                  lambda m: m[1] + addresses[m[2].upper()] if m[2].upper() in listed else m[0], text)


def build_probe(label, edition="toe", source=None):
    env, linker = environment("x64")
    common, flags, jobs = common_objects(edition, env)
    out = here(edition) / label
    out.mkdir(parents=True, exist_ok=True)
    text = kernel_source(edition) if source is None else source
    write_if_changed(out / "cull_native.c", text)
    objects = [job[1] for job in jobs]
    jobs.append((out / "cull_native.c", out / "cull_native.obj", flags, out,
                 digest_text(text, (common / "recomp_types.h").read_text(), (common / "host.h").read_text(), *flags)))
    compile_all(jobs, env)
    exe = out / "probe.exe"
    stamp = digest_text(*(p.read_bytes() for p in [*objects, out / "cull_native.obj"]))
    if not exe.is_file() or not (out / "probe.link").is_file() or (out / "probe.link").read_text() != stamp:
        command([linker, "/nologo", *map(str, objects), str(out / "cull_native.obj"), "/OUT:" + str(exe), "/STACK:8388608",
                 "/DYNAMICBASE:NO"], out, env)
        (out / "probe.link").write_text(stamp)
    return exe


def run_probe(exe, *args, edition="toe", timeout=600):
    return subprocess.run([str(exe), *args], cwd=here(edition) / "common", text=True, capture_output=True,
                          timeout=timeout, creationflags=subprocess.CREATE_NO_WINDOW)


def counters(stdout):
    return {k: int(v) for k, v in re.findall(r"\b(\w+)=(\d+)", stdout[stdout.rindex("calls:"):])}


# the same for the warm-up's cases
WARM_MUTANTS = {
    "the-clipper-of-the-view": ("if (__builtin_expect(c->warm & 2, 0)) n = void_map_warmup_ground(f, p);", "if (0) n = void_map_warmup_ground(f, p);"),
    "everything-on-the-lists": ("return __builtin_expect(c->warm & 1, 0) ? 0 : groups;", "return groups;"),
    "the-parts-are-left-out": ("    const uint32_t groups = cu_part(c, part, used);\n    return __builtin_expect(c->warm & 1, 0) ? 0 : groups;", "    return c->warm & 1 ? 0 : cu_part(c, part, used);"),
    "one-variant": ("    if (__builtin_expect(c->warm & 2, 0)) return 1;                             /* both variants */\n", ""),
    "an-ordinary-ground": ("if (__builtin_expect(c->warm & 2, 0)) n = void_map_warmup_ground(f, p);", "if (1) n = void_map_warmup_ground(f, p);"),
}


# cull_native.c with one mistake each: (old text, new text)
MUTANTS = {
    "nothing-in-ordinary-traversals": ("return __builtin_expect(c->warm & 1, 0) ? 0 : groups;", "return 0;"),
    # the clipper's arithmetic
    "node-dot-in-the-part's-order": ("if (!clip_sphere(k, s, &mask, 0)) return;", "if (!clip_sphere(k, s, &mask, 1)) return;"),
    "part-dot-in-the-node's-order": ("if (!clip_sphere(k, ball_at(at(sphere)), &mask, 1))", "if (!clip_sphere(k, ball_at(at(sphere)), &mask, 0))"),
    "sub-sphere-dot-in-the-part's-order": ("if (!clip_sphere(k, ball_at(at(ld32(vector) + (uint32_t)i * 16u)), &mask, 0))",
                                           "if (!clip_sphere(k, ball_at(at(ld32(vector) + (uint32_t)i * 16u)), &mask, 1))"),
    "effect-dot-in-the-part's-order": ("ball_at(e + 0x44), &mask, 0)", "ball_at(e + 0x44), &mask, 1)"),
    "matrix-rows-summed-in-another-order": ("chop2(zz * k->mz[0]) + chop2(xx * k->m1[0])) + chop2(yy * k->m2[0])",
                                            "chop2(zz * k->mz[0]) + chop2(yy * k->m2[0])) + chop2(xx * k->m1[0])"),
    "row-x-summed-like-row-w": ("chop2(s.xy * k->m1[1])) + chop2(yx * k->m2[1])", "chop2(yx * k->m2[1])) + chop2(s.xy * k->m1[1])"),
    "fused-multiply-add": ("chop2(chop2(chop2(pb + pd) + pa) + pc)",
                           "chop2(chop2(chop2((cu_v2){__builtin_fma(ty[0], p->b[0], pd[0]), __builtin_fma(ty[1], p->b[1], pd[1])}) + pa) + pc)"),
    "products-not-chopped": ("pc = chop2(tz * p->c)", "pc = tz * p->c"),
    "transformed-point-not-stored": ("const cu_v2 wx = store2(", "const cu_v2 wx = ("),
    "nearest-instead-of-chopping": ("{ return (cu_v2)((cu_m2)v & (cu_m2){CU_CHOP, CU_CHOP}); }", "{ return store2_nearest(v); }"),
    "planes-swapped-in-the-pair": ("const uint32_t two = active & 3u;", "const uint32_t two = (active & 1u) << 1 | (active >> 1 & 1u);"),
    "last-odd-plane-missed": ("for (uint32_t i = 0; active; i += 2, active >>= 2) {", "if (k->all & (k->all + 1u) >> 1 & 0x55555555u) active &= k->all >> 1;\n    for (uint32_t i = 0; active; i += 2, active >>= 2) {"),
    "touching-counts-as-inside": ("(cu_u4)(dot > rr)", "(cu_u4)(dot >= rr)"),
    "unordered-counts-as-outside": ("(cu_u4)(dot < nr)", "(cu_u4)~(dot >= nr)"),
    "inside-planes-stay": ("left &= ~(((inside & 1u) | (inside >> 15 & 2u)) << i);", "left &= ~((inside & 1u) << i);"),
    "node-radius-in-two-halves": ("chop(0x1.bb67aep0 * size) * 0.75", "chop(0x1.bb67aep0 * size * 0.75)"),
    "clipper-not-read-again": ("    if (__builtin_expect(c->clip_calls != c->calls, 0)) clip_load(c);\n", ""),
    # the walk
    "last-child-missed": ("for (uint32_t i = 0; i < 32u; i += 4u) {", "for (uint32_t i = 0; i < 28u; i += 4u) {"),
    "mask-not-pushed": ("    w32(c->clip, CL_MASKS + depth * 4u, mask);\n", ""),
    "stale-node-lists": ("if (__builtin_expect(r32(n, 0x7C) != frame, 0)) {", "if (0) {"),
    # the parts
    "hidden-part-without-the-stray-pop": ("            clip_pop(c);                  /* also", "            if (!always) clip_pop(c);     /* also"),
    "stale-geometry": ("|| r32(p, 0x28) != r32(geometry, 0x10) ||", "||"),
    "stale-second-source": ("&& (!r32(o, 0x4C) || cu_fresh(o + 0x4C, stamp))", ""),
    "sphere-due-for-an-update": (" && !r8(o, 0x5C), 1))", ", 1))"),
    "every-means-any": ("if (!(any & kind) || (every & kind) != every) continue;\n            uint32_t mask", "if (!(any & kind) || (every && !(every & kind))) continue;\n            uint32_t mask"),
    "near-and-far-swapped": ("return near ? most > square : most < square;", "return near ? most < square : most > square;"),
    "far-variant-at-the-limit": ("(double)1e-12f", "0.0"),
    "distance-summed-in-another-order": ("chop(chop(chop(y * y) + chop(x * x)) + chop(z * z))", "chop(chop(chop(z * z) + chop(x * x)) + chop(y * y))"),
    "listed-bit-inverted": ("* 4u) >> (i & 31) & 1u) continue;", "* 4u) >> (i & 31) & 1u ^ 1u) continue;"),
    "getter-wrong-byte-order": ("if ((first & 0xFFFFFFu) == 0xC301B0u) return 1;", "if ((first & 0xFFFFFFu) == 0xC301B0u) return 0;"),
    "getter-of-another-field": ("return r8(at(self + r32(code, 2)), 0) != 0;", "return r8(at(self + r32(code, 2)), 1) != 0;"),
    "buffers-released-twice": ("if (target == CU_HIDDEN && r8(at(combiner), 0x5E)) return;", "if (target == CU_HIDDEN && !r8(at(combiner), 0x5E)) return;"),
    # the draw map
    "bounds-keep-the-old-on-nan": ("!((double)low >= (double)least) ? low", "(double)low < (double)least ? low"),
    "bounds-not-chopped": ("high = chopf(extent + centre)", "high = (float)(extent + centre)"),
    "extents-not-copied": ("memmove(at(record) + 4, at(sphere), 28);", "memmove(at(record) + 4, at(sphere), 16);"),
    "part-count-not-raised": ("cu_weak(c, at(record), 0, part);", "st32(record, part);"),
    "last-weak-reference-kept": ("if (__builtin_expect(!n, 0)) cu_call0(c, sub_008C6150, old);", "(void)n;"),
    "strong-count-of-32-bits": ("if (__builtin_expect(!(n & 0xFFFFFu), 0))", "if (__builtin_expect(!n, 0))"),
    "scale-compared-as-bits": ("rf(e, 8) == value", "r32(e, 8) == scale"),
    "flag-left-out-of-the-hash": ("sum = material + scale + flag + texture", "sum = material + scale + texture"),
    "table-grows-late": ("if (__builtin_expect((int32_t)count > (int32_t)size, 0)) {", "if (__builtin_expect((int32_t)count > (int32_t)size + 1, 0)) {"),
    "block-size-of-the-other-list": ("(bytes == 0x18u ? 2u : 5u)", "(bytes == 0x18u ? 2u : 4u)"),
    "last-size-not-kept": ("        st32(ALLOC_LAST_SIZE, bytes);\n", ""),
    "blocks-taken-by-any-thread": ("block && c->owner && ld32(ALLOC_BASE)", "block && ld32(ALLOC_BASE)"),
    "mask-word-number-lost": ("w32(e, 0, number | i << 16);", "w32(e, 0, number);"),
    "last-group-missed": ("    for (uint32_t g = 0; g < groups; ++g) {\n        const uint32_t *mask", "    for (uint32_t g = 0; g + 1u < groups || !g; ++g) {\n        const uint32_t *mask"),
    # the sorted parts and the effects
    "depth-summed-in-another-order": ("chopf(chop(z + y) + x)", "chopf(chop(x + y) + z)"),
    "effect-lists-swapped": ("(r32(e, 0x40) >> 2 & 1u ? 2u : 1u)", "(r32(e, 0x40) >> 2 & 1u ? 1u : 2u)"),
    "dead-effect-stays-linked": ("            st32(next + 4u, previous);\n", ""),
    "occluder-asked-without-a-hidden-set": ("if (c->hidden != ~0u) {", "if (1) {"),
    "context-only-with-flag-8": ("if (c->flags & 8u || r32(e, 0x40) >> 1 & 1u) {", "if (c->flags & 8u) {"),
}
# a second line some of them need, put before the first function that uses it
MUTANT_HELP = {"nearest-instead-of-chopping": "static inline cu_v2 store2_nearest(cu_v2 v) { return __builtin_convertvector(__builtin_convertvector(v, cu_f2), cu_v2); }\n"}
LEGACY_MUTANTS = ["node-dot-in-the-part's-order", "fused-multiply-add", "clipper-not-read-again", "stale-second-source", "extents-not-copied",
                  "scale-compared-as-bits", "block-size-of-the-other-list", "context-only-with-flag-8", "last-weak-reference-kept",
                  "strong-count-of-32-bits"]
COVERED = ("dead", "release", "build", "groups", "update", "sorted", "effect", "finish", "list_a", "list_b", "list_c", "list_d", "new", "delete",
           "changed", "advance", "drop", "shows", "visible", "sphere", "spheres", "view", "yield", "taken", "aimed")


class CullNativeStaticTest(unittest.TestCase):
    def test_every_address_has_its_twin(self):
        for edition in EDITIONS[1:]:
            addresses, listed = contract_rows(edition)
            for a in cull_address_map.source_addresses():
                self.assertIn(a, listed, edition)
                self.assertEqual(addresses[a], here_address(edition, a), "%s %s" % (edition, a))

    def test_layouts(self):
        """The differing displacements of the walked bodies are the ones the source selects; no other body differs in its layout."""
        # bodies the native code repeats, and the ones it only calls, from which nothing is taken over
        for edition, (material, instances, parts, order, bounds, table, batches, ring) in list(LAYOUT.items())[1:]:
            layout = twins(edition)["layout"]
            pairs = {tuple(int(x, 16) for x in row.split(": ")[1].split(" -> ")) for a in ("004C4C70", "004C4DD0", "004C4EA0", "00A8D440") for row in layout.get(a, [])}
            self.assertIn((0x68, material), pairs)
            if edition == "vanilla":
                self.assertEqual(pairs, {(0x68, material), (0x4C, instances), (0x50, instances + 4), (0x54, instances + 8), (0x58, parts), (0x5C, parts + 4),
                                         (0x60, parts + 8), (0x64, order), (0x70, bounds), (0x34, table), (0x24, batches)})
            else:
                self.assertEqual(pairs, {(0x68, material)})
            for a in ("00A904D0", "00A8D200", "00A8DA20", "00A8D7E0", "00A8D8C0", "00A8CA70", "00CF7370", "00CF7450", "00CF7F80", "00BA2270", "00468F60", "004C4260",
                      "004C55F0", "004C59A0", "004C5830", "004C5950", "004B26B0", "008F1DA0", "008F1DF0", "00C68EC0"):
                self.assertNotIn(a, layout, edition)
                self.assertNotIn(a, twins(edition)["differs"], edition)
                self.assertIn(a, twins(edition)["addresses"], edition)

    def test_constants(self):
        """What the source has as literals is in the three images."""
        import struct
        want = {"00E0AB70": 0.5, "00E0A7E4": 1.0, "00E0BE10": 0.0, "00E12EF8": struct.unpack("<f", struct.pack("<f", 1e-12))[0], "00E11BB8": 0.25}
        for edition in EDITIONS:
            pe = image(edition)
            for a, value in want.items():
                raw = pe.get_data(int(here_address(edition, a), 16) - pe.OPTIONAL_HEADER.ImageBase, 4)
                self.assertEqual(struct.unpack("<f", raw)[0], value, "%s %s" % (edition, a))
            raw = pe.get_data(int(here_address(edition, "00E11BC0"), 16) - pe.OPTIONAL_HEADER.ImageBase, 8)
            self.assertEqual(struct.unpack("<d", raw)[0], 3.0)
        root = struct.unpack("<Q", struct.pack("<d", 3.0 ** 0.5))[0] & 0xFFFFFFFFE0000000
        self.assertEqual(struct.unpack("<d", struct.pack("<Q", root))[0], float.fromhex("0x1.bb67aep0"))

    def test_marker(self):
        text = SOURCE.read_text(encoding="utf-8")
        self.assertEqual(text.count('void_native_mode_get(&cache, "cull-original", "[cull] original=%d (cached for this process)")'), 1)

    def test_builds_for_arm64(self):
        import build_android
        from android_tools import CLANG as NDK_CLANG, TOOLCHAIN
        for edition in EDITIONS:
            out = here(edition) / "arm64"
            out.mkdir(parents=True, exist_ok=True)
            write_if_changed(out / "cull_native.c", kernel_source(edition))
            for shared in ([], ["-DVOID_ANDROID_APP"]):
                extra = shared + ([] if edition == "toe" else ["-DHOMM5_LEGACY_UI=1", '-DHOMM5_EDITION="%s"' % edition])
                done = subprocess.run([str(NDK_CLANG), *build_android.HOST_FLAGS, *extra, "-Wextra", "-Wno-unused-parameter", "-Wno-sign-compare", "-Werror",
                                       "-I", str(ROOT / "android/host"), "-c", str(out / "cull_native.c"), "-o", str(out / "cull_native.o")],
                                      cwd=ROOT, capture_output=True, text=True, timeout=300, creationflags=subprocess.CREATE_NO_WINDOW)
                self.assertEqual((done.returncode, done.stderr.strip()), (0, ""), done.stderr[-3000:])
            listing = subprocess.run([str(TOOLCHAIN / "bin/llvm-objdump.exe"), "-d", "--no-show-raw-insn", str(out / "cull_native.o")],
                                     capture_output=True, text=True, timeout=300, creationflags=subprocess.CREATE_NO_WINDOW).stdout
            self.assertIn("<void_cull_dispatch>:", listing)
            self.assertEqual(re.findall(r"\t(f(?:n?m(?:add|sub)|ml[as]))\b", listing), [], edition)      # two roundings stay two


class CullNativeTest(unittest.TestCase):
    """Random scenes: everything the production bodies leave, the native code leaves."""

    def equal(self, edition, first, cases):
        started, exe, half = time.time(), build_probe("exact", edition), cases // 2
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
            results = list(pool.map(lambda part: run_probe(exe, "cases=%d" % part[1], "first=%d" % part[0], edition=edition),
                                    ((first, half), (first + half, cases - half))))
        for result in results:
            self.assertEqual(result.returncode, 0, result.stdout[-3000:] + result.stderr[-1000:])
            self.assertIn("\n0 failing", result.stdout)
            seen = counters(result.stdout)
            for name in COVERED:
                self.assertGreater(seen[name], cases // 1000, name)
            print("%s: %s [%.0f s]" % (edition, result.stdout.strip()[-420:], time.time() - started))

    def test_warmup(self):
        for edition in EDITIONS:
            with self.subTest(edition=edition):
                result = run_probe(build_probe("exact", edition), "cases=100000", "warm", edition=edition)
                self.assertEqual(result.returncode, 0, result.stdout[-3000:] + result.stderr[-1000:])
                seen = counters(result.stdout)
                self.assertGreater(seen["warm"], 100000)
                self.assertGreater(seen["batches"], 1000000)
                print("%s: %s" % (edition, result.stdout.strip()[-120:]))

    def test_toe(self):
        self.equal("toe", 0, 200000)

    def test_vanilla(self):
        self.equal("vanilla", 1000000, 200000)

    def test_hof(self):
        self.equal("hof", 2000000, 200000)


class CullNativeMutantTest(unittest.TestCase):
    """Each mistake must show within the cases the exact file passes."""

    def reject(self, edition, labels, cases=20000, mutants=MUTANTS, options=()):
        def mistake(label, text):
            old, new = mutants[label]
            self.assertEqual(text.count(old), 1, label)
            anchor = "static inline cu_v2 chop2(cu_v2 v)"
            return text.replace(old, new).replace(anchor, MUTANT_HELP.get(label, "") + anchor)
        right = kernel_source(edition)
        sources = {label: kernel_source(edition, lambda text: mistake(label, text)) for label in labels}
        for label in labels:
            self.assertNotEqual(sources[label], right, label)
        build_probe("exact", edition)                       # the shared objects first, once

        def one(label):
            try:
                return run_probe(build_probe("mutant-" + re.sub(r"[^a-z0-9-]", "", label), edition, sources[label]), "cases=%d" % cases, *options, edition=edition, timeout=120)
            except subprocess.TimeoutExpired as e:
                return subprocess.CompletedProcess(e.cmd, -1, "hangs", "")
        with concurrent.futures.ThreadPoolExecutor(max_workers=3) as pool:
            for label, result in zip(labels, pool.map(one, labels)):
                with self.subTest(mutant=label, edition=edition):
                    self.assertNotEqual(result.returncode, 0, "not noticed: " + result.stdout[-600:])
                    first = next((l for l in result.stdout.splitlines() if l.strip()), "crash 0x%X" % (result.returncode & 0xFFFFFFFF))
                    print("%s %s: %s" % (edition, label, first.strip()[:130]))

    def test_mutants_toe(self):
        self.reject("toe", sorted(MUTANTS))

    def test_mutants_of_the_warmup(self):
        self.reject("vanilla", sorted(WARM_MUTANTS), 50000, WARM_MUTANTS, ("warm",))

    def test_mutants_vanilla(self):
        self.reject("vanilla", LEGACY_MUTANTS)

    def test_mutants_hof(self):
        self.reject("hof", LEGACY_MUTANTS)


if __name__ == "__main__":
    unittest.main()
