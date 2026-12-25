"""android/host/pose_native.c (all three editions): poses sampled when read, bone filters by their parent chain.

The file only decides when GrannySampleModelAnimations runs and for which bones, so the test compares whole histories. One
scenario (animators of real skeletons and animations out of the game's data.pak, bone filters, control changes, frees,
modifiers, overrides, reads, samples of a part of the bones) runs over the production bodies tools/build_android.py
compiles: the edition's CSkeletonAnimator (need-update, recalc, world pose, bone transform, destructor), CAddBoneFilter and
granny2.dll with its file reader. The reference has the plain dispatch table. Then the same scenario runs with
pose_native.c's hooks in every combination of its two switches and, for the lazy ones, with the NaN poison in every
deferred bone. After each operation the results, the callee-saved registers, ESP, the x87 depth and control word and every
live heap block (controls, bindings, instances, pose headers with their stamps, world poses) must be the reference's; the
only bytes left out are the bones' pose entries and the filters' private matrices. After a read the entries it may read are
compared too, a filter's result with its object; at the end every pose is read whole and compared. An entry's weight, count
and stamp (+0, +4, +0x4C) count only under the pose's current stamp, as for granny: in a bone no binding moves they are
leftovers of the last sample that did, which may be one nobody read.
HeapFree fills the block with 0xDD and addresses are used again at once, so a sample made after its data, its instance or
its pose is gone fails. Hand-overs (RECOMP_YIELD_EVERY 64) scribble below ESP, swap the register file, and let a second
thread run a recalc and a read of its own animator in the middle of the first thread's.

The kernels granny_native.c and worldpose_native.c are in front of the bodies in half of the cases, as in the game.
Mutants of pose_native.c must each fail. The file has no floating-point arithmetic (checked in its ARM64 object).

    probe.exe cases=N [first=K] [kernels=0|1|2] [verbose] [clock] [stop]
"""
import collections
import concurrent.futures
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
import sys
import time
import unittest
import zipfile

import pefile

from test_mmx_packed import CLANG, command, environment, pc_header
from test_static_tls import ROOT

sys.path.insert(0, str(ROOT / "tools"))
from editions import generated_root, protocol_root

SOURCE = ROOT / "android/host/pose_native.c"
EDITIONS = ("toe", "vanilla", "hof")
SKELETONS, ANIMATIONS = 64, 170          # files loaded out of data.pak

# granny2.dll: what the EXE imports of poses, controls, files (the hooked functions and what a scenario calls)
GRANNY = {
    "InstantiateModel": "50046EA0", "FreeModelInstance": "50046EB0", "SetModelClock": "50046EE0",
    "SampleModelAnimations": "50047010", "FreeControl": "50048040", "FreeControlOnceUnused": "50048050",
    "CompleteControlAt": "50048060", "ControlIsComplete": "50048110", "SetControlLoopCount": "50048170",
    "SetControlSpeed": "500481F0", "SetControlActive": "50048240", "GetControlClampedLocalClock": "50048260",
    "GetControlEffectiveWeight": "50048290", "SetControlEaseIn": "500482A0", "SetControlEaseInCurve": "500482C0",
    "SetControlEaseOut": "500482F0", "SetControlEaseOutCurve": "50048310", "SetControlRawLocalClock": "50048350",
    "EaseControlIn": "50048370", "EaseControlOut": "50048390", "SetControlForceClampedLooping": "50048400",
    "BeginControlledAnimation": "50048490", "EndControlledAnimation": "500484B0", "SetTrackGroupTarget": "50048500",
    "SetTrackGroupAccumulation": "500485A0", "FreeFile": "50048F30", "NewLocalPose": "500497A0",
    "FreeLocalPose": "500497B0", "GetLocalPoseTransform": "500497F0", "BuildWorldPose": "5004B630",
    "GetLocalPoseBoneCount": "50046EC0", "NewWorldPose": "5004B5A0", "FreeWorldPose": "5004B5B0",
    "GetWorldPose4x4": "5004B5F0", "GetWorldPoseComposite4x4": "5004B610", "MakeIdentity": "50046A60",
    "PostMultiplyBy": "50046B50", "EvaluateCurveAtT": "50047CD0", "FindBoneByName": "5004A4A0",
    "GetControlDuration": "50048210", "GetControlDurationLeft": "50048220", "GetControlSpeed": "500481E0",
    "ReadEntireFileFromMemory": "50048E60", "GetFileInfo": "500493A0",
}
# the game's functions by role; toe address, then where the others have the same code
GAME = {
    "NEED": ("00893600", "00BC95E0", "00AD9630"), "RECALC": ("00893720", "00BC9700", "00AD9750"),
    "WORLD": ("00891B70", "00BC7B50", "00AD7BA0"), "BONE": ("00894000", "00BC9FE0", "00ADA030"),
    "DESTROY": ("008934A0", "00BC9480", "00AD94D0"), "FILTER": ("00CFAF00", "009334D0", "00B617C0"),
}
# callees replaced by the harness, found in the other editions by their place in the callers
STUBS = {"RELEASE": "008C61D0", "DELETE": "00879240", "RANGE": "008956C0", "VECTOR": "00894D90", "REINIT": "00892940",
         "PLAY": "00892FC0", "HOLDER": "004C3510", "ASSIGN": "006A3280", "SKELETON": "004C34D0", "STATE": "00A3D220",
         "MATHCALL": "00D11D50"}

EXTRACT = r'''
import json, re, sys
from pathlib import Path
sys.path.insert(0, str(Path.cwd() / "tools"))
import build_android as builder
from editions import generated_root
spec = json.load(sys.stdin)
edition = spec["edition"]
builder.configure_edition(edition)
builder.PGO_USE = True
builder.OUT = Path(spec["output"])
start = re.compile(r"^void sub_([0-9A-F]{8})\(void\) \{$", re.M)
call = re.compile(r"\bRECOMP_(?:CALL|TAIL)(?:_P)?\(\s*(?:sub_|void_leaf_dispatch_)([0-9A-F]{8})\b")
raw_call = re.compile(r"\bRECOMP_(?:CALL|TAIL)\(sub_([0-9A-F]{8})\b")
CONSTANT = re.compile(r"\b0x([0-9A-Fa-f]{8})u?\b")
HELPER = re.compile(r"\b(h5_dedup_[0-9A-F]{8})\(")
DEFINITION = re.compile(r"^__attribute__\(\(noinline, not_tail_called, no_profile_instrument_function\)\)\nstatic void (h5_dedup_[0-9A-F]{8})\(", re.M)
def index(ed, module):
    where = {}
    for path in sorted((generated_root(ed) / (module + "-x86")).glob(module.rstrip("2") + "*.c")):
        text = path.read_text(encoding="utf-8", errors="replace")
        for m in start.finditer(text):
            where.setdefault(m[1], (path, m.start()))
    return where
def raw(where, address):
    path, at = where[address]
    text = path.read_text(encoding="utf-8", errors="replace")
    return text[at:text.index("\n}\n", at) + 3]
class Module:
    def __init__(self, module):
        self.where = index(edition, module)
        self.units = {}
        self.callbacks = module == "granny2"
    def unit(self, name):
        if name not in self.units:
            path, _ = builder.override_source(name, local_xmm=True)
            text = path.read_bytes().replace(b"\r\n", b"\n").decode("utf-8")
            text = text.replace("void_worldpose_dispatch", "sub_5003ECC0")
            self.units[name] = re.sub(r"\bvoid_leaf_dispatch_([0-9A-F]{8})\b", r"sub_\1", text)
        return self.units[name]
    def body(self, address):
        text = self.unit(self.where[address][0])
        i = text.index("\nvoid sub_%s(void) {\n" % address) + 1
        return text[i:text.index("\n}\n", i) + 3]
    def helpers(self, address):
        text = self.unit(self.where[address][0])
        found = []
        for name in HELPER.findall(self.body(address)):
            i = text.find("static void %s(" % name)
            if i >= 0:
                found.append((name, text[i:text.index("\n}\n", i) + 3]))
        return found
    def closure(self, roots, stubs):
        todo, done = list(roots), []
        while todo:
            address = todo.pop()
            if address in done or address in stubs:
                continue
            if address not in self.where:
                raise SystemExit("function sub_%s not found" % address)
            done.append(address)
            todo.extend(call.findall(self.body(address)))
            for _, text in self.helpers(address):
                todo.extend(call.findall(text))
            if self.callbacks:                              # functions the body stores as pointers
                todo.extend(a.upper() for a in CONSTANT.findall(self.body(address)) if a.upper() in self.where)
        return done
    def prune(self, closure):
        """The units with the bodies outside the closure cut out; what stands between them (macros, declarations) stays."""
        out = {}
        for name in sorted({self.where[a][0] for a in closure}):
            text = self.unit(name)
            helpers = {n for a in closure if self.where[a][0] == name for n, _ in self.helpers(a)}
            parts, pos = [], 0
            for m in start.finditer(text):
                gap = self.gap(text[pos:m.start()], helpers)
                end = text.index("\n}\n", m.start()) + 3
                if m[1] in closure:
                    parts += [gap, text[m.start():end]]
                else:                                       # an attribute line of the body that goes
                    parts.append(re.sub(r"__attribute__\(\([^\n;]*\)\)\n\Z", "", gap))
                pos = end
            parts.append(self.gap(text[pos:], helpers))
            out[name.name] = "".join(parts)
        return out
    @staticmethod
    def gap(text, helpers):
        parts, pos = [], 0
        for m in DEFINITION.finditer(text):
            end = text.index("\n}\n", m.start()) + 3
            if m[1] not in helpers:
                parts.append(text[pos:m.start()])
                pos = end
        return "".join(parts) + text[pos:]
granny, game = Module("granny2"), Module("game")
# the twins of the harness's stubs: the same place in the same callers
names = dict(spec["game_roots"])
if edition != "toe":
    base = index("toe", "game")
    todo, walked = list(names), set()
    while todo:
        address = todo.pop()
        if address in walked or address in spec["stubs"]:
            continue
        walked.add(address)
        ours, theirs = raw_call.findall(raw(base, address)), raw_call.findall(raw(game.where, names[address]))
        if len(ours) != len(theirs):
            raise SystemExit("sub_%s and sub_%s differ" % (address, names[address]))
        for a, b in zip(ours, theirs):
            if names.setdefault(a, b) != b:
                raise SystemExit("two twins of sub_%s" % a)
            todo.append(a)
stubs = {names.get(a, a) for a in spec["stubs"]}
pointers = [a for a in spec["granny_pointers"] if a in granny.where]
parts = {"granny": granny.prune(granny.closure(spec["granny_roots"] + pointers, set(spec["granny_stubs"]))),
         "game": game.prune(game.closure([names[a] for a in spec["game_roots"]], stubs))}
frame = re.search(r"\[0x([0-9a-f]+)\]", raw(game.where, names[spec["filter"]]))[1]
units = {k + "_" + n: t for k, part in parts.items() for n, t in part.items()}
defined = sorted({a for t in units.values() for a in start.findall(t)})
referenced = sorted({a for t in units.values() for a in re.findall(r"\bsub_([0-9A-F]{8})\b", t)})
print(json.dumps({"units": units, "defined": defined, "referenced": referenced, "frame": frame, "names": names}))
'''


def here(edition="toe"):
    return ROOT / ("build/tests/pose-native" + ("" if edition == "toe" else "-" + edition))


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


def image(edition, name):
    return pefile.PE(str(generated_root(edition) / "input" / name), fast_load=True)


def granny_pointers(edition):
    """Every value in granny2.dll's data that can be the address of a function (callbacks, sampler tables)."""
    pe = image(edition, "granny2.dll")
    mapped = pe.get_memory_mapped_image()
    base = pe.OPTIONAL_HEADER.ImageBase
    text = next(s for s in pe.sections if s.Name.startswith(b".text"))
    lo, hi = base + text.VirtualAddress, base + text.VirtualAddress + text.Misc_VirtualSize
    found = set()
    for section in pe.sections:
        if section.Name.startswith(b".text"):
            continue
        data = mapped[section.VirtualAddress:section.VirtualAddress + section.Misc_VirtualSize]
        for (value,) in struct.iter_unpack("<I", data[:len(data) & ~3]):
            if lo <= value < hi:
                found.add("%08X" % value)
    return sorted(found)


TRANSFORM_INPUTS = [
    "tools/build_android.py", "tools/protocol_transform.py", "tools/x87_locals.py", "tools/fpu_cache.py",
    "tools/port_patches.py", "tools/native_routes.py", "tools/index_region.py", "tools/editions.py",
    "tools/call_protocol.py", "tools/dedup_transform.py", "android/runtime/recomp_types.h",
]


def production_units(edition):
    column = EDITIONS.index(edition)
    spec = {"edition": edition, "output": str(here(edition) / "prepared"),
            "granny_roots": sorted(GRANNY.values()), "granny_pointers": granny_pointers(edition),
            "granny_stubs": [], "stubs": sorted(STUBS.values()), "filter": GAME["FILTER"][0],
            "game_roots": {row[0]: row[column] for row in GAME.values()}}
    parts = [json.dumps(spec, sort_keys=True), EXTRACT]
    for name in TRANSFORM_INPUTS + ["config/%s.patches.json" % edition]:
        parts.append((ROOT / name).read_bytes())
    for name in ("summary.json", "x87.json"):
        path = protocol_root(edition) / name
        parts.append(path.read_bytes() if path.is_file() else b"<missing>")
    for module in ("granny2", "game"):
        parts.append((generated_root(edition) / (module + "-x86") / "report.json").read_bytes())
    key = digest_text(*parts)
    cache = here(edition) / "production.json"
    if cache.is_file():
        stored = json.loads(cache.read_text(encoding="utf-8"))
        if stored.get("key") == key:
            return stored["extracted"]
    here(edition).mkdir(parents=True, exist_ok=True)
    done = subprocess.run([sys.executable, "-X", "utf8", "-B", "-c", EXTRACT], cwd=ROOT, input=json.dumps(spec),
                          capture_output=True, text=True, encoding="utf-8", timeout=1800)
    if done.returncode:
        raise AssertionError(done.stdout[-4000:] + done.stderr[-4000:])
    extracted = json.loads(done.stdout.splitlines()[-1])
    cache.write_text(json.dumps({"key": key, "extracted": extracted}), encoding="utf-8")
    return extracted


HOST_SHIM = r'''/* host.h for the PC differential test of pose_native.c */
#ifndef VOID_HOST_H
#define VOID_HOST_H
#include "recomp_types.h"
#include <stdarg.h>
#include <stdio.h>
const char *void_data_dir(void);
void void_log(const char *format, ...);
_Noreturn void void_fatal(const char *format, ...);
uint64_t void_perf_now_ns(void);
typedef void (*void_fn)(void);
void void_dispatch_add(uint32_t va, void_fn fn);
void_fn void_dispatch_find(uint32_t va);
uint32_t void_thread_id(void);
void void_blocking_begin(void);
void void_blocking_end(void);
/*REGS_TYPE*/
extern recomp_ehframe_t *g_eh_frames;
extern uint32_t g_eh_obj, g_eh_info;
void void_regs_save(void_regs *r);
void void_regs_load(const void_regs *r);
#endif
'''

# the kernel reads its markers through this instead of the files
SWITCHES = r'''#ifndef VOID_NATIVE_MODE_H
#define VOID_NATIVE_MODE_H
typedef int void_native_mode_cache;
#define VOID_NATIVE_MODE_CACHE_INIT (-1)
int harness_switch(const char *name);
static inline int void_native_mode_get(void_native_mode_cache *cache, const char *filename, const char *log_format)
{
    (void)cache; (void)log_format;
    return harness_switch(filename);
}
#endif
'''

KERNEL = r'''/* The kernel with its state reachable from the probe. */
#include "pose_native.c"
int pose_keep_counters;                 /* for the log line: a scenario is shorter than its interval */
void pose_reset(void)
{
    free(records);
    records = NULL;
    record_count = record_capacity = pending_count = tables_ready = 0;
    record_free = -1;
    context_thread = current_animator = current_filter = sampler_thread = 0;
    sampler_depth = 0;
    if (!pose_keep_counters) memset(&st, 0, sizeof st);
}
unsigned long long pose_counter(int which)
{
    unsigned long long waiting = 0;
    int pending = 0;
    switch (which) {
    case 0: return st.poses;
    case 1: return st.bones;
    case 2: return st.at_once;
    case 3: return st.at_once_modified;
    case 4: return st.whole;
    case 5: return st.filter_only;
    case 6: return st.never;
    case 7: return st.changes;
    case 8: return st.bones_now;
    case 9: return st.bones_read;
    case 10: return st.bones_filter;
    case 11: return st.bones_change;
    case 12: return st.bones_never;
    case 13: return st.filters;
    case 14: return st.built;
    case 15: return st.skipped;
    case 16: return st.foreign;
    case 17: return st.words;
    case 20:
        for (int i = 0; i < record_count; ++i)
            if (records[i].pose && records[i].pending) { waiting += records[i].count - records[i].sampled; ++pending; }
        if (pending != pending_count) return ~0ull;
        return st.bones_now + st.bones_read + st.bones_filter + st.bones_change + st.bones_never + waiting;
    default: return 0;
    }
}
'''

PROBE = r'''#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "host.h"
#include "addresses.h"

__declspec(dllimport) void *__stdcall VirtualAlloc(void *address, size_t size, unsigned long type, unsigned long protect);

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
recomp_ehframe_t *g_eh_frames;
uint32_t g_eh_obj, g_eh_info;
void (*recomp_yield_hook)(void);
int void_lift32_span(uintptr_t memory, unsigned bytes, unsigned write, uint32_t pc) { (void)memory; (void)bytes; (void)write; (void)pc; return 1; }
/*REGS*/

static int verbose, failed, tid = 1, case_index, step_index, stepping_clock;
static unsigned log_lines;
static const char *op_name = "";
static void fail(const char *format, ...)
{
    if (!failed) {
        va_list ap;
        printf("case %d step %d (%s): ", case_index, step_index, op_name);
        va_start(ap, format);
        vprintf(format, ap);
        va_end(ap);
        printf("\n");
        fflush(stdout);
    }
    failed = 1;
}
const char *void_data_dir(void) { return "."; }
void void_log(const char *format, ...)
{
    ++log_lines;
    if (verbose) { va_list ap; va_start(ap, format); vprintf(format, ap); va_end(ap); putchar('\n'); }
}
_Noreturn void void_fatal(const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    vprintf(format, ap);
    printf(" (fatal, case %d step %d %s)\n", case_index, step_index, op_name);
    exit(3);
}
uint64_t void_perf_now_ns(void)
{
    static uint64_t now = 1;
    if (stepping_clock) now += 42000000000ull;
    return now;
}
void void_lift_trap(uint32_t address, const char *instruction) { void_fatal("LIFT TRAP %08X %s", address, instruction); }
void void_fpu_remainder(uint32_t address, int nearest) { (void)address; (void)nearest; void_fatal("fprem"); }
void void_cpuid(uint32_t leaf, uint32_t subleaf)
{
    (void)subleaf;
    if (leaf == 0) { g_eax = 0x10u; g_ebx = 0x68747541u; g_ecx = 0x444D4163u; g_edx = 0x69746E65u; return; }
    if (leaf == 1) { g_eax = 0x00A20F12u; g_ebx = 0x08100800u; g_ecx = 0x7EF8320Bu; g_edx = 0x178BFBFFu; return; }
    g_eax = g_ebx = g_ecx = g_edx = 0;
}
uint64_t harness_rdtsc(void) { static uint64_t cycles; return cycles += 37; }
uint32_t void_thread_id(void) { return (uint32_t)tid; }

/* a fault names the guest address and the operation */
__declspec(dllimport) void *__stdcall AddVectoredExceptionHandler(unsigned long first, long(__stdcall *handler)(void *));
static long __stdcall fault(void *pointers)
{
    const uint64_t *record = *(uint64_t **)pointers;        /* EXCEPTION_RECORD: code, flags, record, address, count, parameters */
    if ((uint32_t)record[0] == 0xC0000005u) {
        printf("fault at guest %llX, case %d step %d (%s), ESP %08X\n", (unsigned long long)(record[5] - (uint64_t)(uintptr_t)GPTR(0)),
               case_index, step_index, op_name, g_esp);
        fflush(stdout);
        exit(4);
    }
    return 0;
}

/* ------------------------------------------------------------- dispatch */
typedef struct { uint32_t va; void_fn fn; } slot;
#define SLOTS 8192u
static slot table[SLOTS], plain_table[SLOTS];
void void_dispatch_add(uint32_t va, void_fn fn)
{
    uint32_t i = (va * 0x9E3779B1u) >> 19;
    while (table[i].va && table[i].va != va) i = (i + 1u) & (SLOTS - 1u);
    table[i].va = va;
    table[i].fn = fn;
}
void_fn void_dispatch_find(uint32_t va)
{
    uint32_t i = (va * 0x9E3779B1u) >> 19;
    while (table[i].va && table[i].va != va) i = (i + 1u) & (SLOTS - 1u);
    return table[i].va ? table[i].fn : NULL;
}
recomp_func_t void_resolve(uint32_t va)
{
    void_fn fn = void_dispatch_find(va);
    if (!fn) void_fatal("no function at %08X", va);
    return fn;
}
#define X(a) void sub_##a(void);
DEFINED(X)
#undef X
void void_granny_native_init(void);
void void_worldpose_native_init(void);
void void_pose_native_init(void);
void pose_reset(void);
unsigned long long pose_counter(int which);
extern int pose_keep_counters;
static int switch_pose, switch_filter, switch_poison;
int harness_switch(const char *name)
{
    if (!strcmp(name, "pose-original")) return switch_pose;
    if (!strcmp(name, "pose-filter-original")) return switch_filter;
    if (!strcmp(name, "pose-poison")) return switch_poison;
    void_fatal("unknown marker %s", name);
}

/* --------------------------------------------------------- guest memory */
#define HEAP 0x10000000u
#define HEAP_SIZE 0x0A000000u
#define GRANNY 0x50000000u
#define GRANNY_SIZE 0x86000u
#define OBJ 0x60000000u
#define SLOT_BYTES 0x8000u
#define STACK_TOP 0x610F0000u
#define STACK_TWO 0x611F0000u
#define THUNKS 0x70000000u
static uint32_t ld32(uint32_t va) { uint32_t v; memcpy(&v, GPTR(va), 4); return v; }
static void st32(uint32_t va, uint32_t v) { memcpy(GPTR(va), &v, 4); }
static uint32_t fb(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }
static void commit(uint32_t va, size_t n)
{
    if (!VirtualAlloc(GPTR(va), n, 0x3000, 4)) { printf("cannot map %08X\n", va); exit(2); }
}

/* the guest heap: exact-size reuse, last freed first; new blocks 0xCD, freed ones 0xDD */
typedef struct { uint32_t va, bytes, live; } block;
#define BLOCKS 60000
static block blocks[BLOCKS];
static int block_count, base_blocks;
static uint32_t heap_top = HEAP + 0x1000u, base_top;
static uint32_t heap_alloc(uint32_t bytes, int zero)
{
    int k = -1;
    if (base_blocks)
        for (k = block_count - 1; k >= base_blocks; --k)
            if (!blocks[k].live && blocks[k].bytes == bytes) break;
    if (k < 0 || (base_blocks && k < base_blocks)) {
        if (block_count == BLOCKS || heap_top + bytes + 64u > HEAP + HEAP_SIZE) void_fatal("guest heap is full");
        k = block_count++;
        blocks[k].va = heap_top;
        blocks[k].bytes = bytes;
        heap_top = (heap_top + bytes + 47u) & ~15u;
    }
    blocks[k].live = 1;
    memset(GPTR(blocks[k].va), zero ? 0 : 0xCD, bytes);
    return blocks[k].va;
}
static void heap_free(uint32_t va)
{
    if (!va) return;
    for (int k = block_count - 1; k >= 0; --k)
        if (blocks[k].va == va) {
            if (!blocks[k].live) fail("double free of %08X", va);
            if (k < base_blocks) { fail("a file of the pool was freed"); return; }
            blocks[k].live = 0;
            memset(GPTR(va), 0xDD, blocks[k].bytes);
            return;
        }
    fail("free of an unknown block %08X", va);
}
static uint32_t arg(int k) { return ld32(g_esp + 4u + 4u * (uint32_t)k); }
static void ret(int args, uint32_t value) { g_eax = value; g_esp += 4u + 4u * (uint32_t)args; }
static void host_HeapAlloc(void) { ret(3, heap_alloc(arg(2), (arg(1) & 8u) != 0)); }
static void host_HeapFree(void) { heap_free(arg(2)); ret(3, 1); }
static void host_GetProcessHeap(void) { ret(0, 0x11u); }
static void host_QueryPerformanceCounter(void) { st32(arg(0), 0x1234u); st32(arg(0) + 4u, 0); ret(1, 1); }
static void host_QueryPerformanceFrequency(void) { st32(arg(0), 1000000u); st32(arg(0) + 4u, 0); ret(1, 1); }
static void host_missing(void) { void_fatal("an import granny does not need here"); }

/* ---------------------------------------------------------------- trace */
static uint64_t *trace;
static uint32_t trace_count, trace_capacity, trace_at;
static int recording;
static uint64_t total_notes;
static void note(const char *what, uint64_t v)
{
    if (failed) return;
    ++total_notes;
    if (recording) {
        if (trace_count == trace_capacity) trace = realloc(trace, (trace_capacity = trace_capacity ? 2 * trace_capacity : 65536) * sizeof *trace);
        trace[trace_count++] = v;
        return;
    }
    if (trace_at >= trace_count) { fail("%s: the reference has no more events", what); return; }
    const uint64_t want = trace[trace_at++];
    if (want != v) fail("%s: %016llX, the reference has %016llX", what, (unsigned long long)v, (unsigned long long)want);
}
static uint64_t hash_bytes(const void *data, size_t n)
{
    const uint8_t *p = data;
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n;
    for (; n >= 8; n -= 8, p += 8) { uint64_t v; memcpy(&v, p, 8); h = (h ^ v) * 0xFF51AFD7ED558CCDull; h ^= h >> 32; }
    for (; n; --n, ++p) { h = (h ^ *p) * 0xFF51AFD7ED558CCDull; h ^= h >> 32; }
    return h;
}

/* ---------------------------------------------------------------- calls */
static uint32_t junk = 0x31415926u;
/* as RECOMP_ICALL_P: only EAX, ECX, EDX and ESP are the caller's, the other registers hold whatever is there */
static uint32_t call_this(uint32_t va, uint32_t self, int n, const uint32_t *args)
{
    const uint32_t E = g_esp, base = junk;
    const int top = g_fp_top;
    const uint16_t cw = g_fpu_cw;
    junk = junk * 1664525u + 1013904223u;
    for (int k = n; k-- > 0;) { g_esp -= 4u; st32(g_esp, args[k]); }
    g_esp -= 4u;
    st32(g_esp, RECOMP_RETADDR);
    g_ecx = self;
    g_ebx = base ^ 0x11111111u; g_esi = base ^ 0x22222222u; g_edi = base ^ 0x33333333u; g_ebp = base ^ 0x44444444u;
    void_resolve(va)();
    if (g_esp != E) fail("%08X leaves ESP %d off", va, (int)(g_esp - E));
    if (g_ebx != (base ^ 0x11111111u) || g_esi != (base ^ 0x22222222u) || g_edi != (base ^ 0x33333333u) || g_ebp != (base ^ 0x44444444u))
        fail("%08X changes a callee-saved register", va);
    if (g_fpu_cw != cw) fail("%08X changes the control word", va);
    if (((g_fp_top - top) & 7) > 1) fail("%08X leaves %d values on the x87 stack", va, (g_fp_top - top) & 7);
    g_esp = E;
    return g_eax;
}
static uint32_t call(uint32_t va, int n, ...)
{
    uint32_t args[8];
    va_list ap;
    va_start(ap, n);
    for (int k = 0; k < n; ++k) args[k] = va_arg(ap, uint32_t);
    va_end(ap);
    return call_this(va, 0x0BADF00Du, n, args);
}
static uint64_t call_real(uint32_t va, uint32_t control)
{
    call(va, 1, control);
    const double v = fp_pop();
    uint64_t b;
    memcpy(&b, &v, 8);
    return b;
}

/* the harness's bodies of the game's callees outside the test */
void STUB_RELEASE(void) { note("release", g_ecx); note("release", arg(0)); g_esp += 8u; }
void STUB_DELETE(void) { note("delete", arg(0)); g_esp += 4u; }
void STUB_RANGE(void) { note("range", g_ecx); note("range", g_edx); g_esp += 4u; }
void STUB_VECTOR(void) { note("vector", g_ecx); g_esp += 4u; }
void STUB_REINIT(void) { void_fatal("re-init"); }
void STUB_PLAY(void) { void_fatal("play"); }
void STUB_HOLDER(void) { void_fatal("holder"); }
void STUB_ASSIGN(void) { void_fatal("assign"); }
void STUB_SKELETON(void) { g_eax = ld32(g_ecx + 0x40u); g_esp += 4u; }
void STUB_STATE(void) { g_eax = g_ecx + 0x20u; g_esp += 4u; }
void STUB_MATHCALL(void) { const double v = fp_pop(); fp_push(cos(v)); g_esp += 4u; }

/* ------------------------------------------------------------ random */
static uint32_t rs, rs_two;
static uint32_t next(uint32_t *s) { *s ^= *s << 13; *s ^= *s >> 17; *s ^= *s << 5; return *s; }
static uint32_t below(uint32_t n) { return n ? next(&rs) % n : 0; }
static int chance(uint32_t percent) { return below(100) < percent; }
static float unit(void) { return (float)below(1000) / 1000.0f; }

/* ------------------------------------------------- the pool of game data */
typedef struct { uint32_t source, bytes, info; } raw_file;
static raw_file files[512];
static int file_count;
typedef struct { uint32_t model, skeleton, bones; int animations[4], animation_count; } rig;
static rig rigs[128];
static int rig_count;
static uint8_t *base_heap, granny_loaded[GRANNY_SIZE], granny_reference[GRANNY_SIZE];

static uint32_t name_hash(uint32_t va)
{
    uint32_t h = 2166136261u;
    for (const uint8_t *p = GPTR(va); *p; ++p) h = (h ^ *p) * 16777619u;
    return h;
}
static uint32_t animation_of(uint32_t info) { return ld32(ld32(info + 80u)); }

static void load_pool(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) { printf("no %s\n", path); exit(2); }
    uint32_t n;
    static uint32_t skeleton_names[128][256], track_names[512][256], tracks[512];
    int skeleton_file[128], skeletons = 0;
    while (fread(&n, 4, 1, f) == 1) {
        raw_file *r = &files[file_count];
        r->bytes = n;
        r->source = heap_alloc(n, 0);
        if (fread(GPTR(r->source), 1, n, f) != n) exit(2);
        const uint32_t file = call(G_ReadEntireFileFromMemory, 2, n, r->source);
        r->info = file ? call(G_GetFileInfo, 1, file) : 0;
        if (!r->info) continue;
        if (ld32(r->info + 60u) && skeletons < 128) {
            const uint32_t skeleton = ld32(ld32(ld32(r->info + 64u)) + 4u), bones = ld32(skeleton + 4u);
            if (bones >= 8u && bones <= 250u) {
                for (uint32_t k = 0; k < bones; ++k) skeleton_names[skeletons][k] = name_hash(ld32(ld32(skeleton + 8u) + 0x9Cu * k));
                skeleton_file[skeletons++] = file_count;
            }
        } else if (ld32(r->info + 76u) && ld32(animation_of(r->info) + 16u)) {
            const uint32_t group = ld32(ld32(animation_of(r->info) + 20u));
            const uint32_t count = ld32(group + 12u);
            for (uint32_t k = 0; k < count && k < 256u; ++k) track_names[file_count][k] = name_hash(ld32(ld32(group + 16u) + 0x40u * k));
            tracks[file_count] = count < 256u ? count : 256u;
        }
        ++file_count;
    }
    fclose(f);
    for (int s = 0; s < skeletons; ++s) {
        rig r = {0};
        r.model = ld32(ld32(files[skeleton_file[s]].info + 64u));
        r.skeleton = ld32(r.model + 4u);
        r.bones = ld32(r.skeleton + 4u);
        for (int a = 0; a < file_count && r.animation_count < 4; ++a) {
            uint32_t common = 0;
            for (uint32_t k = 0; k < r.bones; ++k)
                for (uint32_t t = 0; t < tracks[a]; ++t)
                    if (track_names[a][t] == skeleton_names[s][k]) { ++common; break; }
            if (common * 10u >= 6u * r.bones) r.animations[r.animation_count++] = a;
        }
        if (r.animation_count) rigs[rig_count++] = r;
    }
}

/* ------------------------------------------------------------ animators */
#define FILTERS 3
#define CONTROLS 36
typedef struct {
    uint32_t a, time, vtable, modifier, vector, overrides, out;
    uint32_t model, skeleton, bones, instance;
    int controls, filters, rig, alive;
    uint32_t filter[FILTERS];
} actor;
#define ACTORS 4                                         /* the last one is the second thread's */
static actor actors[ACTORS];
static uint32_t now_ms, frame_number;

static uint32_t pose_of(const actor *w) { return ld32(w->a + 0x54u); }
static uint32_t entries_of(const actor *w) { return ld32(pose_of(w) + 4u); }
/* A bone that no binding moves in a sample gets the skeleton's transform but keeps the weight (+0), the count (+4) and the
 * stamp (+0x4C) of the last sample that moved it. granny looks at them only under the pose's current stamp; they are the
 * one thing a sample nobody read leaves behind, so they are compared under the current stamp only. */
static void entry_copy(uint8_t to[0x50], uint32_t entry, uint32_t stamp)
{
    memcpy(to, GPTR(entry), 0x50u);
    if (ld32(entry + 0x4Cu) != stamp) { memset(to, 0, 8u); memset(to + 0x4C, 0, 4u); }
}
static uint64_t hash_entries(uint32_t pose, uint32_t first, uint32_t n)
{
    static uint8_t copy[0x50 * 512];
    for (uint32_t k = 0; k < n; ++k) entry_copy(copy + 0x50u * k, ld32(pose + 4u) + 0x50u * (first + k), ld32(pose + 0xCu));
    return hash_bytes(copy, 0x50u * n);
}
static uint64_t hash_pose(const actor *w) { return hash_entries(pose_of(w), 0, w->bones); }

#define THUNK_MODIFY (THUNKS + 0x1000u)
#define THUNK_ALIVE (THUNKS + 0x1010u)
#define THUNK_INDEX (THUNKS + 0x1020u)
static void thunk_modify(void)
{
    const uint32_t pose = arg(0), n = ld32(pose), entries = ld32(pose + 4u);
    note("the modifier's pose", hash_entries(pose, 0, n));
    for (uint32_t k = 0; k < n; k += 3u) {
        float x;
        memcpy(&x, GPTR(entries + 0x50u * k + 0xCu), 4);
        x += 1.5f;
        memcpy(GPTR(entries + 0x50u * k + 0xCu), &x, 4);
        st32(entries + 0x50u * k + 8u, ld32(entries + 0x50u * k + 8u) | 1u);
    }
    ret(1, 0);
}
static void thunk_alive(void) { ret(0, 0); }
static void thunk_index(void) { ret(1, arg(0)); }

static uint32_t clone_model(const rig *r, int kind)
{
    /* 1: other parents (still before their children, some roots, rarely not); 2: more than 256 bones */
    const uint32_t bones = kind == 2 ? 300u : r->bones;
    const uint32_t model = heap_alloc(0x60u, 0), skeleton = heap_alloc(0x10u, 0), array = heap_alloc(0x9Cu * bones, 0);
    memcpy(GPTR(model), GPTR(r->model), 0x60u);
    memcpy(GPTR(skeleton), GPTR(r->skeleton), 0x10u);
    st32(model + 4u, skeleton);
    st32(skeleton + 4u, bones);
    st32(skeleton + 8u, array);
    const int broken = kind == 1 && chance(8);
    for (uint32_t k = 0; k < bones; ++k) {
        const uint32_t from = k % r->bones;
        memcpy(GPTR(array + 0x9Cu * k), GPTR(ld32(r->skeleton + 8u) + 0x9Cu * from), 0x9Cu);
        uint32_t parent = ld32(array + 0x9Cu * k + 4u);
        if (kind == 1) parent = !k || chance(4) ? 0xFFFFFFFFu : k - 1u - below(k < 7u ? k : 7u);
        else if (k != from && parent != 0xFFFFFFFFu) parent += k - from;
        if (broken && k + 1u < bones && chance(5)) parent = k + 1u;
        st32(array + 0x9Cu * k + 4u, parent);
    }
    return model;
}

static void actor_new(int index)
{
    actor *w = &actors[index];
    const uint32_t A = OBJ + SLOT_BYTES * (uint32_t)index;
    memset(GPTR(A), 0, SLOT_BYTES);
    memset(w, 0, sizeof *w);
    w->a = A; w->time = A + 0x200u; w->vtable = A + 0x240u; w->modifier = A + 0x280u; w->out = A + 0x340u;
    w->vector = A + 0x800u; w->overrides = A + 0x2000u;
    w->rig = (int)below((uint32_t)rig_count);
    const rig *r = &rigs[w->rig];
    const uint32_t kind = below(10);
    w->model = kind < 6 ? r->model : clone_model(r, kind < 9 ? 1 : 2);
    w->skeleton = ld32(w->model + 4u);
    w->bones = ld32(w->skeleton + 4u);
    w->instance = call(G_InstantiateModel, 1, w->model);
    note("instance", w->instance);
    st32(A, w->vtable);
    st32(w->vtable + 0x1Cu, A_NEED);
    st32(w->vtable + 0x20u, A_RECALC);
    st32(A + 0x5Cu, w->vtable + 0x24u);                     /* the interface that finds a bone by name */
    st32(w->vtable + 0x24u, THUNK_INDEX);
    for (int k = 0; k < 4; ++k) st32(A + 0x14u + 20u * (uint32_t)k, fb(1.0f));
    st32(A + 0x44u, fb(3.0f + unit())); st32(A + 0x48u, fb(4.0f)); st32(A + 0x4Cu, fb(-5.0f * unit()));
    st32(A + 0x90u, w->time);
    st32(w->time + 4u, 0x100u);
    st32(w->time + 0xCu, frame_number);
    st32(w->time + 0x14u, now_ms);
    st32(A + 0xA0u, w->skeleton);
    st32(A + 0xF8u, w->instance);
    st32(A + 0x100u, w->bones);
    st32(A + 0x108u, w->overrides);
    st32(A + 0x10Cu, w->overrides + 16u * w->bones);
    st32(A + 0x118u, w->vector); st32(A + 0x11Cu, w->vector); st32(A + 0x120u, w->vector + 120u * CONTROLS);
    st32(A + 0x124u, 0xFFFFFFFFu);
    st32(w->modifier, w->modifier + 0x40u);
    st32(w->modifier + 0x40u + 0x1Cu, THUNK_ALIVE);
    st32(w->modifier + 0x40u + 0x20u, THUNK_MODIFY);
    w->filters = index == ACTORS - 1 ? 0 : (int)below(FILTERS + 1);
    for (int k = 0; k < w->filters; ++k) {
        const uint32_t F = w->filter[k] = A + 0x400u + 0x140u * (uint32_t)k, holder = F + 0xE0u;
        st32(F + 0x94u, A);
        st32(F + 0xC0u, below(w->bones));
        st32(F + 0xC8u, holder);
        st32(holder + 0xCu, frame_number);                  /* follows the frame, below */
        st32(holder + 0x14u, holder - 0x20u);               /* +0x40 of this: the skeleton */
        st32(holder + 0x20u, w->skeleton);
    }
    w->alive = 1;
}

static uint32_t control_of(const actor *w, int k) { return ld32(w->vector + 120u * (uint32_t)k + 0x64u); }
static void control_remove(actor *w, int k)
{
    const uint32_t at = w->vector + 120u * (uint32_t)k;
    memmove(GPTR(at), GPTR(at + 120u), 120u * (size_t)(w->controls - k - 1));
    --w->controls;
    st32(w->a + 0x11Cu, w->vector + 120u * (uint32_t)w->controls);
    st32(w->a + 0x124u, 0xFFFFFFFFu);
}

/* as 0x00892FC0 */
static void play(actor *w, uint32_t animation)
{
    if (w->controls == CONTROLS) return;
    const float now = (float)(now_ms * 0.001), ease = chance(30) ? 0.0f : unit() * 0.5f;
    const uint32_t b = call(G_BeginControlledAnimation, 2, fb(now), animation);
    call(G_SetTrackGroupTarget, 3, b, 0, w->instance);
    call(G_SetTrackGroupAccumulation, 3, b, 0, chance(20) ? 2u : 0u);
    const uint32_t c = call(G_EndControlledAnimation, 1, b);
    note("control", c);
    if (!c) return;
    call(G_SetControlEaseIn, 2, c, 1);
    call(G_SetControlEaseInCurve, 7, c, fb(now - ease * 0.5f), fb(now + ease), fb(0.0f), fb(0.0f), fb(1.0f), fb(1.0f));
    if (chance(30)) {
        call(G_SetControlEaseOut, 2, c, 1);
        call(G_SetControlEaseOutCurve, 7, c, fb(now + 1.0f), fb(now + 1.5f), fb(1.0f), fb(1.0f), fb(0.0f), fb(0.0f));
    }
    call(G_SetControlSpeed, 2, c, fb(chance(50) ? 1.0f : 0.5f + unit() * 1.5f));
    call(G_SetControlLoopCount, 2, c, below(4));
    call(G_SetControlForceClampedLooping, 2, c, below(2));
    const uint32_t entry = w->vector + 120u * (uint32_t)w->controls++;
    memset(GPTR(entry), 0, 120u);
    st32(entry, now_ms + below(2000));
    st32(entry + 0x64u, c);
    st32(w->a + 0x11Cu, w->vector + 120u * (uint32_t)w->controls);
    if (chance(20)) st32(w->a + 0x124u, (uint32_t)(w->controls - 1));
}
static void play_any(actor *w)
{
    const rig *r = &rigs[w->rig];
    play(w, animation_of(files[r->animations[below((uint32_t)r->animation_count)]].info));
}

static void frame(uint32_t ms)
{
    now_ms += ms;
    st32(FRAME, ++frame_number);
    for (int k = 0; k < ACTORS - 1; ++k) {
        if (!actors[k].alive) continue;
        st32(actors[k].time + 0xCu, frame_number);
        st32(actors[k].time + 0x10u, ld32(actors[k].time + 0x10u) + (ms != 0));
        st32(actors[k].time + 0x14u, now_ms);
        for (int f = 0; f < actors[k].filters; ++f) st32(actors[k].filter[f] + 0xE0u + 0xCu, frame_number);
    }
}
/* the engine's pull: once a frame, need-update, then recalc */
static void pull(actor *w)
{
    if (ld32(w->a + 0xCu) != frame_number) {
        if (call_this(A_NEED, w->a, 0, NULL) & 0xFFu) {
            st32(w->a + 0x10u, ld32(w->a + 0x10u) + 1u);
            call_this(A_RECALC, w->a, 0, NULL);
        }
        st32(w->a + 0xCu, frame_number);
    }
}

static void read_whole(actor *w)
{
    const uint32_t pose = pose_of(w), bone = below(w->bones);
    if (!pose) return;
    note("transform", call(G_GetLocalPoseTransform, 2, pose, bone) - pose);
    note("local pose", hash_pose(w));
}
static void read_world(actor *w)
{
    if (!pose_of(w)) return;                                /* the engine would make an empty pose */
    const int fresh = !*(uint8_t *)GPTR(w->a + 0x138u);
    call_this(A_WORLD, w->a, 0, NULL);
    const uint32_t world = ld32(w->a + 0xFCu);
    note("world matrices", hash_bytes(GPTR(ld32(world + 4u)), 64u * w->bones));
    note("composites", hash_bytes(GPTR(ld32(world + 8u)), 64u * w->bones));
    if (fresh) note("local pose", hash_pose(w));
}
static void read_bone(actor *w)
{
    if (!pose_of(w)) return;
    uint32_t args[2] = {below(w->bones), w->out};
    note("bone transform", call_this(A_BONE, w->a, 2, args) & 0xFFu);
    note("bone transform", hash_bytes(GPTR(w->out), 0x40u));
}
static uint64_t filters_run;
static void run_filter(actor *w, int k)
{
    const uint32_t F = w->filter[k], bone = ld32(F + 0xC0u);
    call_this(A_FILTER, F, 0, NULL);
    ++filters_run;
    note("filter", hash_bytes(GPTR(F), 0xD0u));
    if (!pose_of(w)) return;
    uint32_t b = bone, guard = 0;
    while (b < w->bones && guard++ < 400u) {
        note("chain entry", hash_entries(pose_of(w), b, 1));
        const uint32_t parent = ld32(ld32(w->skeleton + 8u) + 0x9Cu * b + 4u);
        if (parent == 0xFFFFFFFFu || parent >= b) break;
        b = parent;
    }
}

static void actor_free(actor *w, int order)
{
    for (int k = 0; k < w->filters; ++k)
        if (ld32(w->filter[k] + 0xC4u)) call(G_FreeWorldPose, 1, ld32(w->filter[k] + 0xC4u));
    if (order == 0) {
        call_this(A_DESTROY, w->a, 0, NULL);
    } else {                                                /* the pose outlives its instance */
        call(G_FreeModelInstance, 1, w->instance);
        if (order == 2) read_whole(w);
        while (w->controls) {                               /* granny has freed the marked ones with their last binding */
            if (!ld32(w->vector + 0x74u)) call(G_FreeControl, 1, control_of(w, 0));
            control_remove(w, 0);
        }
        if (order == 1) read_whole(w);
        if (pose_of(w)) call(G_FreeLocalPose, 1, pose_of(w));
        if (ld32(w->a + 0xFCu)) call(G_FreeWorldPose, 1, ld32(w->a + 0xFCu));
    }
    if (w->model != rigs[w->rig].model) { heap_free(ld32(w->skeleton + 8u)); heap_free(w->skeleton); heap_free(w->model); }
    memset(GPTR(w->a), 0, SLOT_BYTES);
    w->alive = 0;
}

/* ------------------------------------------------------------ hand-overs */
/* A second guest thread as a fiber with its own stack and registers. It gets the machine at the first one's back edges and
 * gives it back at its own: a recalc and a read of its own animator, whose clock stands still (not while the first thread
 * is inside granny: neither the original nor the engine samples on two threads), or GrannyFreeFile, anywhere. */
__declspec(dllimport) void *__stdcall ConvertThreadToFiber(void *parameter);
__declspec(dllimport) void *__stdcall CreateFiber(size_t stack, void(__stdcall *start)(void *), void *parameter);
__declspec(dllimport) void __stdcall DeleteFiber(void *fiber);
__declspec(dllimport) void __stdcall SwitchToFiber(void *fiber);
#define TIMER_CURRENT 0x5005A470u
static void *main_fiber, *second_fiber;
static int second_busy, quiet;
static uint32_t timer_root;
static uint64_t yields, foreign_runs, foreign_reads, foreign_frees, waits, expected_foreign;
static void hand_over(void)
{
    void_regs r;
    const int thread = tid, was_quiet = quiet;
    const uint32_t kept = junk;
    void_regs_save(&r);
    quiet = 0;
    SwitchToFiber(thread == 2 ? main_fiber : second_fiber);
    tid = thread;
    quiet = was_quiet;
    junk = kept;
    void_regs_load(&r);
}
void void_blocking_begin(void) { ++waits; hand_over(); }
void void_blocking_end(void) {}
static uint64_t hash_foreign(void)
{
    const actor *w = &actors[ACTORS - 1];
    uint64_t h = 0;
    for (uint32_t k = 0; k < w->bones; ++k) h = h * 31u + hash_bytes(GPTR(entries_of(w) + 0x50u * k + 8u), 0x44u);
    return h;
}
static void __stdcall second_thread(void *unused)
{
    (void)unused;
    for (;;) {
        const actor *w = &actors[ACTORS - 1];
        tid = 2;
        second_busy = 1;
        g_esp = STACK_TWO;
        g_fpu_cw = 0x0C7Fu;
        fp_cw_masks(g_fpu_cw);
        if (ld32(TIMER_CURRENT) == timer_root && next(&rs_two) % 4u) {
            quiet = 1;
            ++foreign_runs;
            if (next(&rs_two) % 3u) call_this(A_RECALC, w->a, 0, NULL);
            if (next(&rs_two) % 2u) {
                ++foreign_reads;
                call(G_GetLocalPoseTransform, 2, pose_of(w), 0);
                if (hash_foreign() != expected_foreign) fail("the second thread's pose differs");
            }
            quiet = 0;
        } else {
            ++foreign_frees;
            call(G_FreeFile, 1, 0);
        }
        second_busy = 0;
        hand_over();
    }
}
static void yield(void)
{
    void_regs r;
    ++yields;
    void_regs_save(&r);
    memset(GPTR(g_esp - 0x400u), 0xA5, 0x400u);
    g_eax = g_ecx = g_edx = g_ebx = g_esi = g_edi = g_ebp = 0xDEADBEEFu;
    memset(g_xmm, 0x5A, sizeof g_xmm);
    void_fpu_cmp = 2;
    if (!quiet && !(next(&rs_two) % (tid == 2 ? 2u : second_busy ? 4u : 24u))) hand_over();
    void_regs_load(&r);
}

/* ----------------------------------------------------------- comparison */
static struct { uint32_t lo, hi; } masks[64];
static int mask_count;
static void mask(uint32_t lo, uint32_t bytes) { masks[mask_count].lo = lo; masks[mask_count++].hi = lo + bytes; }
static void compare_heap(int entries_too)
{
    static uint8_t *copy;
    static uint32_t copy_bytes;
    mask_count = 0;
    for (int k = 0; k < ACTORS; ++k) {
        const actor *w = &actors[k];
        if (!w->alive || !pose_of(w)) continue;
        if (k == ACTORS - 1) mask(pose_of(w), 0x10u);       /* its number of samples is not the scenario's */
        if (entries_too && k < ACTORS - 1)                  /* the unmoved bones' old weights, as in entry_copy */
            for (uint32_t b = 0; b < w->bones; ++b) entry_copy(GPTR(entries_of(w) + 0x50u * b), entries_of(w) + 0x50u * b, ld32(pose_of(w) + 0xCu));
        if (!entries_too || k == ACTORS - 1) mask(entries_of(w), 0x50u * w->bones);
        for (int f = 0; f < w->filters; ++f) {
            const uint32_t world = ld32(w->filter[f] + 0xC4u);
            if (world) { mask(ld32(world + 4u), 64u * ld32(world)); mask(ld32(world + 8u), 64u * ld32(world)); }
        }
    }
    for (int k = base_blocks; k < block_count && !failed; ++k) {
        if (!blocks[k].live) continue;
        const uint32_t lo = blocks[k].va, hi = lo + blocks[k].bytes;
        if (blocks[k].bytes > copy_bytes) copy = realloc(copy, copy_bytes = blocks[k].bytes + 4096u);
        memcpy(copy, GPTR(lo), blocks[k].bytes);
        for (int m = 0; m < mask_count; ++m) {
            const uint32_t a = masks[m].lo > lo ? masks[m].lo : lo, b = masks[m].hi < hi ? masks[m].hi : hi;
            if (a < b) memset(copy + (a - lo), 0, b - a);
        }
        char what[64];
        snprintf(what, sizeof what, "heap block %d at %08X, %u bytes", k, lo, blocks[k].bytes);
        note(what, hash_bytes(copy, blocks[k].bytes));
    }
    for (int k = 0; k < ACTORS - 1; ++k) note("object", hash_bytes(GPTR(OBJ + SLOT_BYTES * (uint32_t)k), SLOT_BYTES));
}

/* ------------------------------------------------------------- scenario */
static uint64_t steps_run, frees_run, files_freed, modified_run, partial_run, words_run, changes_run, poses_renewed;
static void change_control(actor *w)
{
    if (!w->controls) return;
    const uint32_t which = below((uint32_t)w->controls), c = control_of(w, (int)which);
    const float now = (float)(now_ms * 0.001), v = unit();
    ++changes_run;
    switch (below(17)) {
    case 0: op_name = "ease out"; call(G_EaseControlOut, 2, c, fb(v)); break;
    case 1: op_name = "ease in"; call(G_EaseControlIn, 3, c, fb(v), below(2)); break;
    case 2: op_name = "speed"; call(G_SetControlSpeed, 2, c, fb(0.5f + v)); break;
    case 3: op_name = "raw clock"; call(G_SetControlRawLocalClock, 2, c, fb(v)); break;
    case 4: op_name = "complete at"; call(G_CompleteControlAt, 2, c, fb(now + v)); break;
    case 5: op_name = "loop count"; call(G_SetControlLoopCount, 2, c, below(4)); break;
    case 6: op_name = "clamped looping"; call(G_SetControlForceClampedLooping, 2, c, below(2)); break;
    case 7: op_name = "ease-in flag"; call(G_SetControlEaseIn, 2, c, below(2)); break;
    case 8: op_name = "ease-in curve"; call(G_SetControlEaseInCurve, 7, c, fb(now - v), fb(now + 0.3f), fb(0.0f), fb(0.2f), fb(0.7f), fb(1.0f)); break;
    case 9: op_name = "ease-out flag"; call(G_SetControlEaseOut, 2, c, below(2)); break;
    case 10: op_name = "ease-out curve"; call(G_SetControlEaseOutCurve, 7, c, fb(now - v), fb(now + 0.3f), fb(1.0f), fb(0.8f), fb(0.2f), fb(0.0f)); break;
    case 11: op_name = "active"; call(G_SetControlActive, 2, c, below(2)); break;
    case 12: op_name = "free once unused"; call(G_FreeControlOnceUnused, 1, c); st32(w->vector + 120u * which + 0x74u, 1); break;
    case 13: op_name = "model clock"; call(G_SetModelClock, 2, w->instance, fb(now + 0.05f * v)); break;
    case 14: op_name = "getters";
        note("complete", call(G_ControlIsComplete, 1, c) & 0xFFu);
        note("clock", call_real(G_GetControlClampedLocalClock, c));
        note("weight", call_real(G_GetControlEffectiveWeight, c));
        note("left", call_real(G_GetControlDurationLeft, c));
        break;
    default:
        op_name = "free control";
        call(G_FreeControl, 1, c);
        control_remove(w, (int)which);
    }
}

static void step(void)
{
    actor *w = &actors[below(ACTORS - 1)];
    ++steps_run;
    if (!second_busy) {                                     /* between two calls: nobody is inside granny */
        st32(TIMER_CURRENT, timer_root);                    /* interleaved timers leave another one current */
        if (!(next(&rs_two) % 3u)) hand_over();
    }
    if (chance(8)) tid = 3;                                 /* an operation on another thread */
    if (chance(55)) { op_name = "frame"; frame(below(5) ? 7u + below(70) : below(3) * 400u); }
    if (chance(70)) { op_name = "pull"; pull(w); }
    const uint32_t what = below(100);
    if (chance(12)) {                                       /* a reader or a change under another control word */
        ++words_run;
        g_fpu_cw = 0x027Fu;
        fp_cw_masks(g_fpu_cw);
    }
    if (what < 12) { op_name = "world"; read_world(w); }
    else if (what < 18) { op_name = "bone transform"; read_bone(w); }
    else if (what < 24) { op_name = "local transform"; read_whole(w); }
    else if (what < 48) { op_name = "filter"; if (w->filters && g_fpu_cw == 0x0C7Fu) run_filter(w, (int)below((uint32_t)w->filters)); }
    else if (what < 73) change_control(w);
    else if (what < 82) { op_name = "play"; play_any(w); }
    else if (what < 85) {
        op_name = "destroy";
        ++frees_run;
        const int index = (int)(w - actors);
        actor_free(w, (int)below(3));
        actor_new(index);
        play_any(w);
    } else if (what < 88) {
        op_name = "modifier";
        ++modified_run;
        const uint32_t m = w->modifier;
        st32(m + 4u, 0x200u);
        if (ld32(w->a + 0x104u)) { if (chance(50)) st32(m + 4u, 0x80000200u); else st32(w->a + 0x104u, 0); }
        else st32(w->a + 0x104u, m);
        *(uint8_t *)GPTR(w->a + 0x139u) = 1;
    } else if (what < 91) {
        op_name = "overrides";
        ++modified_run;
        uint8_t *on = GPTR(w->a + 0x114u);
        *on = !*on;
        /* keys: rotation, position, time; a bone has a vector of one to three of them and a flag */
        const uint32_t keys = w->a + 0x4000u;
        for (uint32_t k = 0; k < 64u; ++k) {
            const float angle = unit() * 3.0f;
            const float key[7] = {sinf(angle), 0.0f, 0.0f, cosf(angle), unit(), -unit(), 2.0f * unit()};
            memcpy(GPTR(keys + 32u * k), key, sizeof key);
            st32(keys + 32u * k + 0x1Cu, now_ms - 300u + 25u * k);
        }
        for (uint32_t k = 0; k < w->bones; ++k) {
            const uint32_t o = w->overrides + 16u * k, from = below(61);
            st32(o, keys + 32u * from);
            st32(o + 4u, keys + 32u * (from + 1u + below(3)));
            st32(o + 8u, ld32(o + 4u));
            st32(o + 0xCu, chance(15));
        }
    } else if (what < 94 && w->controls < CONTROLS && g_fpu_cw == 0x0C7Fu) {
        op_name = "free file";
        ++files_freed;
        const rig *r = &rigs[w->rig];
        const raw_file *source = &files[r->animations[below((uint32_t)r->animation_count)]];
        const uint32_t file = call(G_ReadEntireFileFromMemory, 2, source->bytes, source->source);
        const int k = w->controls;
        play(w, animation_of(call(G_GetFileInfo, 1, file)));
        frame(33);
        pull(w);
        if (w->filters && chance(50)) run_filter(w, 0);
        call(G_FreeFile, 1, file);
        if (chance(70)) read_whole(w);
        if (w->controls > k) {
            call(G_FreeControl, 1, control_of(w, k));
            control_remove(w, k);
        }
        read_whole(w);
    } else if (what < 97 && pose_of(w)) {
        op_name = "sample a part";
        ++partial_run;
        const uint32_t first = below(w->bones), n = 1u + below(w->bones - first);
        call(G_SampleModelAnimations, 4, w->instance, first, n, pose_of(w));
    } else if (what >= 97 && pose_of(w)) {
        op_name = "free the pose alone";
        ++poses_renewed;
        call(G_FreeLocalPose, 1, pose_of(w));
        st32(w->a + 0x54u, 0);
        change_control(w);
        op_name = "a new pose";
        *(uint8_t *)GPTR(w->a + 0x139u) = 1;
        frame(33);
        pull(w);
    }
    g_fpu_cw = 0x0C7Fu;
    fp_cw_masks(g_fpu_cw);
    tid = 1;
}

static uint64_t image_differences;
static int timer_word(uint32_t v) { return v >= 0x50070108u && v < 0x50076140u; }
/* words of granny's data a deferred sample changes at another time: the scratch of the curve window, the timers (a table in
 * the order of their first use) and the pointers to them */
static int image_word_free(uint32_t va)
{
    uint32_t want;
    memcpy(&want, granny_reference + (va - GRANNY), 4);
    return (va >= 0x50076388u && va < 0x50076478u) || timer_word(va) || (timer_word(ld32(va)) && timer_word(want));
}
static int scenario(int index, int hooks, int kernels)
{
    case_index = index;
    step_index = -1;
    op_name = "start";
    trace_at = 0;
    if (recording) trace_count = 0;
    /* the machine and the memory as after loading */
    memcpy(table, plain_table, sizeof table);
    memcpy(GPTR(GRANNY), granny_loaded, GRANNY_SIZE);
    memset(GPTR(OBJ), 0, SLOT_BYTES * ACTORS);
    memset(actors, 0, sizeof actors);
    block_count = base_blocks;
    heap_top = base_top;
    rs = 0x9E3779B9u * (uint32_t)(index + 1) + 1u;
    rs_two = rs ^ 0x55555555u;
    junk = rs;
    now_ms = 1000u * (1u + below(5000));
    frame_number = 100;
    st32(FRAME, frame_number);
    g_esp = STACK_TOP;
    g_fpu_cw = 0x0C7Fu;
    fp_cw_masks(g_fpu_cw);
    g_backedges = 0;
    tid = 1;
    quiet = second_busy = 0;
    if (second_fiber) DeleteFiber(second_fiber);
    second_fiber = CreateFiber(1 << 20, second_thread, NULL);
    pose_reset();
    if (kernels) { void_granny_native_init(); void_worldpose_native_init(); }
    if (hooks) void_pose_native_init();
    recomp_yield_hook = NULL;
    for (int k = 0; k < ACTORS; ++k) {
        actor_new(k);
        play_any(&actors[k]);
        if (chance(50)) play_any(&actors[k]);
    }
    tid = 2;                                                /* the second thread's animator */
    for (int k = 0; k < 3; ++k) call_this(A_RECALC, actors[ACTORS - 1].a, 0, NULL);     /* settled: completion is seen after the clock */
    call(G_GetLocalPoseTransform, 2, pose_of(&actors[ACTORS - 1]), 0);
    expected_foreign = hash_foreign();
    note("second thread", expected_foreign);
    tid = 1;
    timer_root = ld32(TIMER_CURRENT);
    recomp_yield_hook = yield;
    const int steps = 40 + (int)below(60);
    for (step_index = 0; step_index < steps && !failed; ++step_index) {
        step();
        compare_heap(0);
    }
    op_name = "end";
    for (int k = 0; second_busy && k < 100000; ++k) hand_over();
    if (second_busy) fail("the second thread does not finish");
    recomp_yield_hook = NULL;
    for (int k = 0; k < ACTORS - 1 && !failed; ++k) read_whole(&actors[k]);
    call(G_GetLocalPoseTransform, 2, pose_of(&actors[ACTORS - 1]), 0);
    if (hash_foreign() != expected_foreign) fail("the second thread's pose differs");
    if (!failed) compare_heap(1);
    /* granny's own data: only the timers and the scratch of the curve window differ */
    if (recording) memcpy(granny_reference, GPTR(GRANNY), GRANNY_SIZE);
    else
        for (uint32_t k = 0; k < GRANNY_SIZE && !failed; k += 4u) {
            uint32_t want;
            memcpy(&want, granny_reference + k, 4);
            if (ld32(GRANNY + k) != want) {
                ++image_differences;
                if (!image_word_free(GRANNY + k)) fail("granny's data at %08X", GRANNY + k);
            }
        }
    /* the loaded files stay as they are, but for a link of the allocator's list; put back for the next run */
    if (memcmp(GPTR(HEAP), base_heap, base_top - HEAP))
        for (int k = 0; k < base_blocks; ++k) {
            uint8_t *was = base_heap + (blocks[k].va - HEAP);
            if (!memcmp(GPTR(blocks[k].va), was, blocks[k].bytes)) continue;
            note("a loaded block", hash_bytes(GPTR(blocks[k].va), blocks[k].bytes));
            memcpy(GPTR(blocks[k].va), was, blocks[k].bytes);
        }
    if (!recording && !failed && trace_at != trace_count) fail("the reference has %u more events", trace_count - trace_at);
    return !failed;
}

int main(int argc, char **argv)
{
    int cases = 40, first = 0, kernels = 2, bad = 0, runs = 0, stop = 0;
    for (int k = 1; k < argc; ++k) {
        if (!strncmp(argv[k], "cases=", 6)) cases = atoi(argv[k] + 6);
        else if (!strncmp(argv[k], "first=", 6)) first = atoi(argv[k] + 6);
        else if (!strncmp(argv[k], "kernels=", 8)) kernels = atoi(argv[k] + 8);
        else if (!strcmp(argv[k], "verbose")) verbose = 1;
        else if (!strcmp(argv[k], "stop")) stop = 1;
        else if (!strcmp(argv[k], "clock")) stepping_clock = pose_keep_counters = 1;
    }
    AddVectoredExceptionHandler(1, fault);
    main_fiber = ConvertThreadToFiber(NULL);
    commit(HEAP, HEAP_SIZE);
    commit(GRANNY, GRANNY_SIZE);
    commit(OBJ, 0x100000u);
    commit(STACK_TOP - 0xF0000u, 0x200000u);
    commit(EXE_BASE, EXE_SIZE);
    FILE *f = fopen("granny.bin", "rb");
    if (!f || fread(GPTR(GRANNY), 1, GRANNY_SIZE, f) != GRANNY_SIZE) return 2;
    fclose(f);
    f = fopen("exe.bin", "rb");
    if (!f || fread(GPTR(EXE_BASE), 1, EXE_SIZE, f) != EXE_SIZE) return 2;
    fclose(f);
#define X(a) void_dispatch_add(0x##a##u, sub_##a);
    DEFINED(X)
#undef X
    int thunk = 0;
#define X(iat, name) void_dispatch_add(THUNKS + 16u * (uint32_t)thunk, host_##name); st32(iat, THUNKS + 16u * (uint32_t)thunk); ++thunk;
    GRANNY_IMPORTS(X)
#undef X
#define X(iat, va) st32(iat, va);
    EXE_IMPORTS(X)
#undef X
    void_dispatch_add(THUNK_MODIFY, thunk_modify);
    void_dispatch_add(THUNK_ALIVE, thunk_alive);
    void_dispatch_add(THUNK_INDEX, thunk_index);
    memcpy(plain_table, table, sizeof table);
    g_esp = STACK_TOP;
    fp_cw_masks(g_fpu_cw);
    recording = 1;
    load_pool("files.bin");
    if (rig_count < 4) { printf("only %d rigs\n", rig_count); return 2; }
    base_blocks = block_count;
    base_top = heap_top;
    base_heap = malloc(base_top - HEAP);
    memcpy(base_heap, GPTR(HEAP), base_top - HEAP);
    memcpy(granny_loaded, GPTR(GRANNY), GRANNY_SIZE);
    unsigned long long sums[32] = {0};
    for (int c = first; c < first + cases && !(stop && bad); ++c) {
        const int native = kernels == 2 ? c & 1 : kernels;
        failed = 0;
        recording = 1;
        if (!scenario(c, 0, native)) { ++bad; printf("the reference fails\n"); continue; }
        recording = 0;
        /* both new, both new with the poison, only the poses, only the filters, both off */
        static const uint8_t modes[5][3] = {{0, 0, 0}, {0, 0, 1}, {0, 1, 1}, {1, 0, 0}, {1, 1, 0}};
        int wrong = 0;
        for (int m = 0; m < 5; ++m) {
            failed = 0;
            switch_pose = modes[m][0]; switch_filter = modes[m][1]; switch_poison = modes[m][2];
            ++runs;
            if (!scenario(c, 1, native)) { printf("  pose-original=%d pose-filter-original=%d poison=%d kernels=%d\n", switch_pose, switch_filter, switch_poison, native); wrong = 1; continue; }
            if (!stepping_clock && pose_counter(1) != pose_counter(20)) { printf("case %d mode %d: %llu bones asked for, %llu accounted for\n", c, m, pose_counter(1), pose_counter(20)); wrong = 1; }
            if (m == 0) for (int k = 0; k < 20; ++k) sums[k] += pose_counter(k);
        }
        bad += wrong;
    }
    printf("%s %d cases (%d rigs of %d files), %d runs, %llu steps, %llu comparisons, %llu hand-overs, a second thread: %llu turns, %llu reads, %llu files freed, %llu waits; "
           "changes %llu, filters %llu, frees %llu, files freed %llu, modifiers and overrides %llu, partial samples %llu, poses renewed %llu, other control word %llu; image words %llu; log lines %u\n",
           bad ? "FAIL" : "PASS", cases, rig_count, file_count, runs, (unsigned long long)steps_run, (unsigned long long)total_notes, (unsigned long long)yields,
           (unsigned long long)foreign_runs, (unsigned long long)foreign_reads, (unsigned long long)foreign_frees, (unsigned long long)waits, (unsigned long long)changes_run, (unsigned long long)filters_run, (unsigned long long)frees_run,
           (unsigned long long)files_freed, (unsigned long long)modified_run, (unsigned long long)partial_run, (unsigned long long)poses_renewed, (unsigned long long)words_run,
           (unsigned long long)image_differences, log_lines);
    static const char *const names[20] = {"poses", "bones", "at_once", "modified", "whole", "filter_only", "never", "changes", "bones_now",
        "bones_read", "bones_filter", "bones_change", "bones_never", "filters", "built", "skipped", "foreign", "words", "sample_calls", "build_calls"};
    printf("counters");
    for (int k = 0; k < 20; ++k) printf(" %s=%llu", names[k], sums[k]);
    printf("\n%d failing\n", bad);
    return bad ? 1 : 0;
}
'''

CLANG_FLAGS = ["/nologo", "/W0", "/O2", "/std:c11", "/D_CRT_SECURE_NO_WARNINGS", "/clang:--target=x86_64-pc-windows-msvc",
               "/clang:-fno-strict-aliasing", "/clang:-fwrapv", "/clang:-ffp-contract=off", "/DRECOMP_X87_WINDOW",
               "/DRECOMP_X87_LEAN", "/DVOID_GUEST_BASE=0x200000000ull", "/DRECOMP_YIELD_EVERY=64u"]


def runtime_header():
    text = pc_header((ROOT / "android/runtime/recomp_types.h").read_text())
    marker = "/* Unused ARM-only RDTSC implementation omitted. */"
    assert text.count(marker) == 1
    return text.replace(marker, "uint64_t harness_rdtsc(void);\n#define __rdtsc() harness_rdtsc()", 1)


def cut(text, first, last):
    start = text.index(first)
    return text[start:text.index(last, start) + len(last)]


def game_archive():
    """data.pak of the player's game (port.json, private), or None."""
    config = ROOT / "port.json"
    if not config.is_file():
        return None
    path = Path(json.loads(config.read_text(encoding="utf-8")).get("game_directory", "")) / "data/data.pak"
    return path if path.is_file() else None


def game_files(archive, target):
    """The first small skeletons and animations of the archive by name, as (size, bytes) records."""
    with zipfile.ZipFile(archive) as pak:
        names = sorted(n for n in pak.namelist() if n.lower().startswith(("bin/skeletons/", "bin/animations/")))
        chosen = []
        for prefix, count in (("bin/skeletons/", SKELETONS), ("bin/animations/", ANIMATIONS)):
            fitting = [n for n in names if n.lower().startswith(prefix) and 0 < pak.getinfo(n).file_size < 200000]
            step = max(1, len(fitting) // count)
            chosen += fitting[::step][:count]
        write_if_changed(target, b"".join(struct.pack("<I", len(data)) + data for data in map(pak.read, chosen)))


def imports(edition, name):
    pe = image(edition, name)
    pe.parse_data_directories([pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_IMPORT"]])
    for entry in pe.DIRECTORY_ENTRY_IMPORT:
        for item in entry.imports:
            yield entry.dll.decode().lower(), item.address, item.name.decode() if item.name else None


def exports(edition):
    pe = image(edition, "granny2.dll")
    pe.parse_data_directories([pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_EXPORT"]])
    return {e.name.decode(): pe.OPTIONAL_HEADER.ImageBase + e.address for e in pe.DIRECTORY_ENTRY_EXPORT.symbols}


def address_header(edition, extracted):
    names, column = extracted["names"], EDITIONS.index(edition)
    lines = ["#pragma once", '#include "recomp_types.h"', "#define FRAME 0x%08Xu" % int(extracted["frame"], 16)]
    lines += ["#define A_%s 0x%su" % (role, row[column]) for role, row in GAME.items()]
    lines += ["#define G_%s 0x%su" % (name, va) for name, va in GRANNY.items()]
    lines += ["#define STUB_%s sub_%s" % (role, names.get(toe, toe)) for role, toe in STUBS.items()]
    lines.append("#define DEFINED(X) " + " ".join("X(%s)" % a for a in extracted["defined"]))
    known = {"HeapAlloc", "HeapFree", "GetProcessHeap", "QueryPerformanceCounter", "QueryPerformanceFrequency"}
    lines.append("#define GRANNY_IMPORTS(X) " + " ".join(
        "X(0x%08Xu, %s)" % (va, name if name in known else "missing") for _, va, name in imports(edition, "granny2.dll")))
    table = exports(edition)
    lines.append("#define EXE_IMPORTS(X) " + " ".join(
        "X(0x%08Xu, 0x%08Xu)" % (va, table[name]) for dll, va, name in imports(edition, "H5_Game.exe") if "granny" in dll))
    exe = image(edition, "H5_Game.exe")
    lines.append("#define EXE_BASE 0x%08Xu" % exe.OPTIONAL_HEADER.ImageBase)
    lines.append("#define EXE_SIZE 0x%08Xu" % ((exe.OPTIONAL_HEADER.SizeOfImage + 0xFFFF) & ~0xFFFF))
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


def common_objects(edition, env):
    """The production bodies, the two granny kernels and the harness: shared by every variant of pose_native.c."""
    extracted = production_units(edition)
    common = here(edition) / "common"
    common.mkdir(parents=True, exist_ok=True)
    core = (ROOT / "android/host/core.c").read_text(encoding="utf-8").replace("\r\n", "\n")
    host = (ROOT / "android/host/host.h").read_text(encoding="utf-8").replace("\r\n", "\n")
    shim = HOST_SHIM.replace("/*REGS_TYPE*/", cut(host, "typedef struct void_regs {", "} void_regs;"))
    probe = PROBE.replace("/*REGS*/", cut(core, "void void_regs_save(void_regs *r)\n{", "\n}\n") +
                          cut(core, "void void_regs_load(const void_regs *r)\n{", "\n}\n"))
    names = extracted["names"]
    stubs = {names.get(a, a) for a in STUBS.values()}
    declared = sorted(set(extracted["referenced"]) | set(extracted["defined"]) | stubs)
    unused = sorted(set(extracted["referenced"]) - set(extracted["defined"]) - stubs)
    funcs = "#pragma once\n#include \"recomp_types.h\"\nvoid void_lift_trap(uint32_t address, const char *instruction);\n"
    funcs += "".join("void sub_%s(void);\n" % a for a in declared)
    probe += "".join("void sub_%s(void) { void_fatal(\"sub_%s is outside the test\"); }\n" % (a, a) for a in unused)
    headers = {"recomp_types.h": runtime_header(), "granny2_funcs.h": funcs, "game_funcs.h": funcs, "host.h": shim,
               "addresses.h": address_header(edition, extracted),
               "native_mode.h": (ROOT / "android/host/native_mode.h").read_text(encoding="utf-8"),
               "granny_samplers.inc": (ROOT / "android/host/granny_samplers.inc").read_text(encoding="utf-8")}
    for name, text in headers.items():
        write_if_changed(common / name, text)
    pe = image(edition, "granny2.dll").get_memory_mapped_image()[:0x86000]
    write_if_changed(common / "granny.bin", pe + bytes(0x86000 - len(pe)))
    exe = image(edition, "H5_Game.exe")
    size = (exe.OPTIONAL_HEADER.SizeOfImage + 0xFFFF) & ~0xFFFF
    mapped = exe.get_memory_mapped_image()[:size]
    write_if_changed(common / "exe.bin", mapped + bytes(size - len(mapped)))
    game_files(game_archive(), common / "files.bin")
    stamp = digest_text(*headers.values())
    flags = CLANG_FLAGS + ["/I" + str(common)] + (["/DHOMM5_LEGACY_UI"] if edition != "toe" else [])
    sources = {"oracle_" + unit: (text, flags + ["/DRECOMP_LOCAL_REGS", "/DRECOMP_PLAIN_MEMORY"])
               for unit, text in extracted["units"].items()}
    for name in ("granny_native.c", "worldpose_native.c"):
        sources[name] = ((ROOT / "android/host" / name).read_text(encoding="utf-8"), flags)
    sources["probe.c"] = (probe, flags)
    jobs = []
    for name, (text, unit_flags) in sorted(sources.items()):
        write_if_changed(common / name, text)
        jobs.append((common / name, common / (name[:-2] + ".obj"), unit_flags, common, digest_text(text, stamp, *unit_flags)))
    return common, flags, jobs


def kernel_source(edition, folder="adapted"):
    """pose_native.c as the edition's build compiles it."""
    if edition == "toe":
        return SOURCE.read_text(encoding="utf-8")
    from port_patches import adapt_host_source
    adapted, _ = adapt_host_source(SOURCE, here(edition) / folder, edition, ROOT)
    return Path(adapted).read_text(encoding="utf-8")


def build_probe(label, edition="toe", source=None):
    env, linker = environment("x64")
    common, flags, jobs = common_objects(edition, env)
    out = here(edition) / label
    out.mkdir(parents=True, exist_ok=True)
    text = kernel_source(edition) if source is None else source
    write_if_changed(out / "pose_native.c", text)
    write_if_changed(out / "native_mode.h", SWITCHES)
    write_if_changed(out / "kernel.c", KERNEL)
    objects = [job[1] for job in jobs]
    jobs.append((out / "kernel.c", out / "kernel.obj", flags, out,
                 digest_text(text, KERNEL, SWITCHES, (common / "recomp_types.h").read_text(), (common / "host.h").read_text(), *flags)))
    compile_all(jobs, env)
    exe = out / "probe.exe"
    stamp = digest_text(*(p.read_bytes() for p in [*objects, out / "kernel.obj"]))
    if not exe.is_file() or not (out / "probe.link").is_file() or (out / "probe.link").read_text() != stamp:
        command([linker, "/nologo", *map(str, objects), str(out / "kernel.obj"), "/OUT:" + str(exe), "/STACK:8388608",
                 "/DYNAMICBASE:NO"], out, env)
        (out / "probe.link").write_text(stamp)
    return exe


def run_probe(exe, *args, edition="toe", timeout=1500):
    env, _ = environment("x64")
    return subprocess.run([str(exe), *args], cwd=here(edition) / "common", env=env, text=True, capture_output=True,
                          timeout=timeout, creationflags=subprocess.CREATE_NO_WINDOW)


def counters(stdout):
    line = next(l for l in stdout.splitlines() if l.startswith("counters"))
    return {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", line)}


# Every function H5_Game.exe imports from granny2.dll (nothing else imports it), by what it means for a recorded sample.
READERS = {"BuildWorldPose", "GetLocalPoseTransform"}
CHANGERS = {"SampleModelAnimations", "FreeLocalPose", "FreeModelInstance", "FreeFile", "SetTrackGroupTarget", "SetModelClock",
            "SetControlActive", "SetControlEaseIn", "SetControlEaseInCurve", "SetControlEaseOut", "SetControlEaseOutCurve",
            "EaseControlIn", "EaseControlOut", "SetControlSpeed", "SetControlRawLocalClock", "SetControlLoopCount",
            "SetControlForceClampedLooping", "CompleteControlAt", "FreeControlOnceUnused", "FreeControl"}
NEUTRAL = {
    # new objects no recorded sample knows; a new binding enters the instance after SetTrackGroupTarget
    "InstantiateModel", "NewLocalPose", "NewWorldPose", "BeginControlledAnimation", "EndControlledAnimation",
    "SetTrackGroupAccumulation", "ReadEntireFileFromMemory",
    # world poses, constants, the allocator, skeletons, curves of a file
    "FreeWorldPose", "GetWorldPose4x4", "GetWorldPoseComposite4x4", "MakeIdentity", "PostMultiplyBy", "GetAllocator",
    "SetAllocator", "FindBoneByName", "GetFileInfo", "EvaluateCurveAtT", "GetLocalPoseBoneCount",
    # a control's values, which the original has after every update and the recorded sample leaves as they are
    "ControlIsComplete", "GetControlClampedLocalClock", "GetControlEffectiveWeight", "GetControlDuration",
    "GetControlDurationLeft", "GetControlSpeed"}

# pose_native.c with one mistake each: (old text, new text)
MUTANT_FIRST = {"old-sample-under-the-new-clock": 600}      # the first case, 0 for the others
MUTANTS = {
    "no-sample-before-a-control-change": ("static void name##_hook(void) { control_changes(ld32(g_esp + 4u)); next_##name(); }",
                                          "static void name##_hook(void) { next_##name(); }"),
    "no-sample-before-a-file-is-freed": ("    everything_changes();\n    next_free_file();", "    next_free_file();"),
    "no-sample-before-an-instance-is-freed": ("    instance_changes(ld32(g_esp + 4u));\n    next_free_instance();",
                                              "    next_free_instance();"),
    "no-sample-before-a-new-binding": ("    instance_changes(ld32(g_esp + 12u));\n    next_target();", "    next_target();"),
    "no-sample-before-the-model-clock": ("    instance_changes(instance);\n    next_clock();", "    next_clock();"),
    "old-sample-under-the-new-clock": (                     # another thread's sample inside the recalc folds the clocks
        "            record_close(i);                                /* 0x00893868 samples all its bones next */\n",
        "            { next_clock(); return; }\n"),
    "a-freed-pose-stays-recorded": ("    if (i >= 0) record_drop(i);\n", ""),
    "world-pose-without-its-sample": ("        pose_read(pose);\n        next_build();", "        next_build();"),
    "transform-without-its-sample": ("    pose_read(ld32(g_esp + 4u));\n    next_transform();", "    next_transform();"),
    "stamp-not-taken-back": ("    st32(r->pose + 0xCu, ld32(r->pose + 0xCu) - 1u);\n", ""),
    "controls-not-folded-at-once": (
        "    st32(E + 12u, 0);                                       /* the callee's own argument slot */\n"
        "    sampler_enter();\n    next_sample();\n    sampler_leave();\n", "    g_esp = E + 0x14u;\n"),
    "bones-sampled-twice": ("        if (bone_done(&copy, k)) { ++k; continue; }\n        uint32_t n = 1;\n"
                            "        while (k + n < end && !bone_done(&copy, k + n)) ++n;",
                            "        uint32_t n = 1;\n        while (k + n < end) ++n;"),
    "live-modifier-deferred": ("(modifier && !(ld8(modifier + 7u) & 0x80u)) || ", ""),
    "other-control-word": ("    if (g_fpu_cw != r->cw) {", "    if (0) {"),
    "registers-not-restored": ("    void_regs_load(&saved);\n    g_backedges", "    g_backedges"),
    "part-of-the-bones-replaces-all": ("        if (records[i].pending && (first || count < records[i].count)) change_record(i);\n", ""),
    "samples-of-two-threads-mixed": ("    while (sampler_depth && sampler_thread != void_thread_id()) {", "    while (0) {"),
    "chain-without-a-parent": ("        need[k] = 1;\n        const uint32_t parent", "        if (k == bone || k % 3u) need[k] = 1;\n        const uint32_t parent"),
    "parents-after-children": ("        if (parent >= k) return 0; ", "        if (parent >= k) break; "),
    "filter-builds-before-it-samples": ("            if (!build) {\n", "            if (build) {\n"),
    "filter-samples-only-its-bone": ("st.bones_filter += sample_missing(i, k, k + n);", "st.bones_filter += sample_missing(i, k + n - 1u, k + n);"),
}


def needs_game(test):
    return unittest.skipUnless(game_archive(), "the game's data.pak (port.json) is not here")(test)


class PoseNativeStaticTest(unittest.TestCase):
    """What the proof rests on besides the differential test."""

    def test_granny_imports_are_classified(self):
        self.assertFalse(READERS & CHANGERS or READERS & NEUTRAL or CHANGERS & NEUTRAL)
        self.assertEqual(len(READERS | CHANGERS | NEUTRAL), 46)
        for edition in EDITIONS:
            with self.subTest(edition=edition):
                names = {name.strip("_").split("@")[0] for dll, _, name in imports(edition, "H5_Game.exe") if "granny" in dll}
                self.assertEqual(names, {"Granny" + n for n in READERS | CHANGERS | NEUTRAL})
                for path in sorted((generated_root(edition) / "input").glob("*.dll")):
                    pe = pefile.PE(str(path), fast_load=True)
                    pe.parse_data_directories([pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_IMPORT"]])
                    self.assertFalse([e for e in getattr(pe, "DIRECTORY_ENTRY_IMPORT", ()) if b"granny" in e.dll.lower()], path.name)
                # no GetProcAddress by name either: the EXE has each name once, in its import table
                exe = (generated_root(edition) / "input/H5_Game.exe").read_bytes()
                self.assertEqual(len(re.findall(rb"_Granny\w+@\d+\0", exe)), 46)

    def test_every_changer_and_reader_is_hooked(self):
        source = SOURCE.read_text(encoding="utf-8")
        table = {n.strip("_").split("@")[0][6:]: va for n, va in exports("toe").items() if n.startswith("_Granny")}
        hooks = source[source.index("#define CONTROL_HOOKS(X)"):]
        hooked = {int(a, 16) for a in re.findall(r"0x(500[0-9A-F]{5})u", hooks)} | {0x50047010, 0x5004B630}
        self.assertIn("PN_SAMPLE         0x50047010u", source)
        self.assertIn("PN_BUILD          0x5004B630u", source)
        self.assertEqual({table[n] for n in READERS | CHANGERS}, hooked)
        for name in READERS | CHANGERS:
            self.assertEqual(table[name], int(GRANNY[name], 16), name)

    def test_nothing_calls_past_the_hooks(self):
        # hooks sit in the dispatch table: granny2 itself must not call a hooked export, the EXE no hooked virtual directly
        hooked = {GRANNY[n] for n in READERS | CHANGERS}
        direct = re.compile(r"\b(?:RECOMP_(?:CALL|TAIL)\w*\(\s*)(?:sub_|void_leaf_dispatch_)([0-9A-F]{8})\b")
        for edition in EDITIONS:
            column = EDITIONS.index(edition)
            own = {GAME["RECALC"][column], GAME["FILTER"][column]}
            with self.subTest(edition=edition):
                for module, wanted in (("granny2", hooked), ("game", own)):
                    calls = 0
                    for path in sorted((generated_root(edition) / (module + "-x86")).glob("*.c")):
                        found = direct.findall(path.read_text(encoding="utf-8", errors="replace"))
                        calls += len(found)
                        self.assertFalse(wanted & set(found), path.name)
                    self.assertGreater(calls, 500)

    def test_granny_is_the_same_code(self):
        def sections(edition):
            pe = image(edition, "granny2.dll")
            return pe.OPTIONAL_HEADER.ImageBase, [(s.Name, s.VirtualAddress, hashlib.sha256(s.get_data()).hexdigest()) for s in pe.sections]
        self.assertEqual(sections("toe")[0], 0x50000000)
        self.assertEqual(sections("toe"), sections("vanilla"))
        self.assertEqual(sections("toe"), sections("hof"))

    def test_legacy_addresses(self):
        toe = kernel_source("toe")
        for edition in EDITIONS[1:]:
            column = EDITIONS.index(edition)
            here(edition).mkdir(parents=True, exist_ok=True)
            text = kernel_source(edition, "static")             # the modules of the two editions run at the same time
            for role, name in (("RECALC", "PN_RECALC"), ("FILTER", "PN_FILTER")):
                self.assertRegex(text, r"#define %s\s+0x%su" % (name, GAME[role][column]))
                self.assertRegex(toe, r"#define %s\s+0x%su" % (name, GAME[role][0]))
            code = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
            game = {a.upper() for a in re.findall(r"0x(00[0-9A-Fa-f]{6})u", code)}
            self.assertEqual(game, {GAME["RECALC"][column], GAME["FILTER"][column]})

    def test_core_installs_it_last(self):
        core = (ROOT / "android/host/core.c").read_text(encoding="utf-8")
        calls = [core.index("    void_%s_native_init();" % n) for n in ("granny", "worldpose", "pose")]
        self.assertEqual(calls, sorted(calls))
        self.assertEqual(core.count("void_pose_native_init();"), 1)
        self.assertNotIn("void_dispatch_add(0x5004", core[calls[-1]:])

    def test_builds_for_arm64(self):
        import build_android
        from android_tools import CLANG as NDK_CLANG, TOOLCHAIN
        for edition in EDITIONS:
            out = here(edition) / "arm64"
            out.mkdir(parents=True, exist_ok=True)
            source = out / "pose_native.c"
            write_if_changed(source, kernel_source(edition, "static"))
            for shared in ([], ["-DVOID_ANDROID_APP"]):
                extra = shared + ([] if edition == "toe" else ["-DHOMM5_LEGACY_UI"])
                done = subprocess.run([str(NDK_CLANG), *build_android.HOST_FLAGS, *extra, "-Wextra", "-Wno-unused-parameter",
                                       "-Wno-sign-compare", "-Werror", "-I", str(ROOT / "android/host"), "-c", str(source), "-o",
                                       str(out / "pose_native.o")], cwd=ROOT, capture_output=True, text=True, timeout=300)
                self.assertEqual((done.returncode, done.stderr.strip()), (0, ""), done.stderr[-3000:])
            listing = subprocess.run([str(TOOLCHAIN / "bin/llvm-objdump.exe"), "-d", "--no-show-raw-insn",
                                      str(out / "pose_native.o")], capture_output=True, text=True, timeout=300)
            self.assertIn("<void_pose_native_init>:", listing.stdout)
            arithmetic = re.findall(r"\t(f(?:n?m(?:add|sub|ul|la|ls)|add|sub|div|sqrt|cvt\w*|rint\w*|max\w*|min\w*)|[su]cvtf)\b", listing.stdout)
            self.assertEqual(arithmetic, [], edition)       # it only moves samples about


@needs_game
class PoseNativeTest(unittest.TestCase):
    """Whole histories over the production bodies of one edition: the reference without the hooks against every switch."""

    def history(self, edition, first, cases):
        started = time.time()
        exe, half = build_probe("exact", edition), cases // 2      # two processes, half of the cases each
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
            results = list(pool.map(lambda part: run_probe(exe, "cases=%d" % part[1], "first=%d" % part[0], edition=edition),
                                    ((first, half), (first + half, cases - half))))
        c = collections.Counter()
        for result in results:
            self.assertEqual(result.returncode, 0, result.stdout[-5000:] + result.stderr[-1000:])
            self.assertIn("\n0 failing", result.stdout)
            c.update(counters(result.stdout))
        for name in ("poses", "at_once", "modified", "whole", "filter_only", "never", "changes", "bones_read", "bones_filter",
                     "bones_change", "bones_never", "filters", "built", "skipped", "foreign", "words"):
            self.assertGreater(c[name], cases // 8, name)
        self.assertLess(c["at_once"], c["poses"] // 2)
        self.assertGreater(c["skipped"], c["built"])
        for result in results:                              # "skipped=" would read as unittest's count of skipped tests
            print("%s: %s [%.0f s]" % (edition, result.stdout.strip()[-1400:].replace("skipped=", "left out="), time.time() - started))

    def test_history_toe(self):
        self.history("toe", 0, 350)

    def test_history_toe_more(self):
        self.history("toe", 350, 350)

    def test_log_line(self):
        result = run_probe(build_probe("exact"), "cases=60", "verbose", "clock")
        self.assertEqual(result.returncode, 0, result.stdout[-3000:])
        lines = [l for l in result.stdout.splitlines() if l.startswith("[pose-lazy]")]
        self.assertGreater(len(lines), 3)
        for line in lines:
            m = re.fullmatch(LINE, line)
            self.assertIsNotNone(m, line)
            v = {k: int(n) for k, n in m.groupdict().items()}
            self.assertGreaterEqual(v["seconds"], 600)
            self.assertLessEqual(v["modified"], v["at_once"])


LINE = (r"\[pose-lazy\] (?P<seconds>\d+)\.\d s: (?P<poses>\d+) poses, (?P<bones>\d+) bones; at once (?P<at_once>\d+) "
        r"\((?P<modified>\d+) modified\), read whole (?P<whole>\d+), by filters only (?P<filter_only>\d+), never read (?P<never>\d+), "
        r"sampled before a change (?P<changes>\d+); bones sampled at once (?P<bones_now>\d+), on read (?P<bones_read>\d+), "
        r"for filters (?P<bones_filter>\d+), before a change (?P<bones_change>\d+), never (?P<bones_never>\d+); "
        r"filters (?P<filters>\d+): bones built (?P<built>\d+), skipped (?P<skipped>\d+); other thread (?P<foreign>\d+), "
        r"control word (?P<words>\d+)")


@needs_game
class PoseNativeMutantTest(unittest.TestCase):
    """Each mistake must show within the cases the exact file passes."""

    def reject(self, edition, labels):
        text = kernel_source(edition)
        sources = {}
        for label in labels:
            old, new = MUTANTS[label]
            self.assertEqual(text.count(old), 1, label)
            sources[label] = text.replace(old, new)
        common_objects(edition, environment("x64")[0])
        build_probe("exact", edition)                       # the shared objects first, once
        def one(label):
            try:
                return run_probe(build_probe("mutant-" + label, edition, sources[label]), "cases=350", "stop",
                                 "first=%d" % MUTANT_FIRST.get(label, 0), edition=edition, timeout=300)
            except subprocess.TimeoutExpired as e:
                return subprocess.CompletedProcess(e.cmd, -1, "hangs", "")
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
            for label, result in zip(labels, pool.map(one, labels)):
                with self.subTest(mutant=label, edition=edition):
                    self.assertNotEqual(result.returncode, 0, "not noticed: " + result.stdout[-600:])
                    first = next((l for l in result.stdout.splitlines() if l.strip()), "crash 0x%X" % (result.returncode & 0xFFFFFFFF))
                    print("%s %s: %s" % (edition, label, first.strip()[:150]))

    def test_mutants_toe(self):
        self.reject("toe", sorted(MUTANTS)[::2])

    def test_mutants_toe_more(self):
        self.reject("toe", sorted(MUTANTS)[1::2])


# Vanilla and Hammers of Fate: test_pose_native_vanilla.py and test_pose_native_hof.py, so that the editions run side by side
LEGACY_MUTANTS = ["no-sample-before-a-control-change", "world-pose-without-its-sample", "chain-without-a-parent", "live-modifier-deferred"]


if __name__ == "__main__":
    unittest.main()
