"""The native callouts of android/host/particle_spawn_native.c (cast, deletes, vector growths) against the production bodies.

tests/test_particle_spawn_native.py proves the update itself with its callees as recorded guest calls. Here the callees are
real: the oracle is the production update 0x00B10030 with the production bodies of the growths (0x0041FD50, 0x00B10580,
0x009AB870 and what they call) and android/host/alloc_native.c below them, on a heap with the game's structures (24 buckets, one per
megabyte, last size and bucket, count of frees, owner thread). The kernel runs the same case with its own versions of all of that.
Equal must be: all guest memory but the dead stack (so every block address, free list, counter and freed word), all eight registers,
the lazy flags, x87 depth, live values, compare word, control word and masks, MMX, SSE, the back-edge counter
and every remaining guest call and hand-over with its memory, arguments and stack pointer (hand-overs with all eight registers).

The probe is that of test_particle_spawn_native.py, loaded as a private copy and changed by the replacements below. Heap states: empty
buckets (a refill in the original), the free that drains (every 4096th), a thread that is not the owner, blocks outside the heap, a last
size with another bucket behind it. The cast is a function of the object's vtable: itself, another subobject, a failing one, and a
class with a construction displacement, whose result depends on the object and must never be remembered; and one whose fields lie
over the animator's resource pointer, so that the update's own store changes the resource under it.
Not compared: the back-edges inside the lifted growths, EAX EDX and the callee-saved globals at guest calls (nobody reads them there)."""
import importlib.util
import os
from pathlib import Path
import re
import subprocess
import sys
import unittest

ROOT = next(p for p in Path(__file__).resolve().parents if (p / "tools/build_android.py").is_file())
sys.path[:0] = [str(ROOT / "tests"), str(ROOT / "tools")]
_spec = importlib.util.spec_from_file_location("spawn_callouts_probe", ROOT / "tests/test_particle_spawn_native.py")
T = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(T)

MARKER = "particle-spawn-callouts-original"
_tree = ROOT / "android/host/particle_spawn_native.c"
SOURCE = _tree if MARKER in _tree.read_text(encoding="utf-8") else Path(__file__).resolve().parents[1] / "android/host/particle_spawn_native.c"
CASES = int(os.environ.get("SPAWN_CASES", "20000"))
HEAP = ("00F443E8", "010E5674", "00FEAB30", "00FEAB28", "00FEAB2C", "00FEA940", "00FEA740")
GROWTHS = {
    "toe": {"game_0010.c": ["0041FD50", "0041F8C0"], "game_0549.c": ["00B10580", "00B104F0"], "game_0442.c": ["009AB870"],
            "game_0096.c": ["00505170"], "game_0081.c": ["004DD1F0"]},
    "vanilla": {"game_0372.c": ["008796E0", "008795F0"], "game_0635.c": ["00BCC6C0", "00BCC650"], "game_0073.c": ["004B9170"],
                "game_0205.c": ["0066AC90"], "game_0489.c": ["00A183A0"]},
    "hof": {"game_0083.c": ["004F3110", "004F2FD0"], "game_0469.c": ["009B9560", "009B94F0", "009B9650"], "game_0008.c": ["00421EF0"],
            "game_0203.c": ["0066D020"]},
}


def _setup():
    """the private copy of the probe module, changed"""
    for edition, units in GROWTHS.items():
        for unit, addresses in units.items():
            T.UNITS[edition].setdefault(unit, [])
            T.UNITS[edition][unit] = T.UNITS[edition][unit] + addresses
    T.here = lambda edition="toe": ROOT / f"build/tests/particle-spawn-callouts-{edition}"
    contract, proven = T.load_contract, T.address_map

    def load_contract(edition):
        data = contract(edition)
        rows = data["reference_addresses"].setdefault(T.spawn_map.KERNEL_RELATIVE, [])
        rows += [a for a in HEAP if a not in rows]
        return data

    def address_map(edition):
        if edition == "toe":
            return {}
        addresses = contract(edition)["addresses"]
        return {**proven(edition), "008791F0": addresses["008791F0"], **{a: addresses[a] for a in HEAP}}
    T.load_contract, T.address_map = load_contract, address_map
    T.PROBE_DATA = T.PROBE_DATA + (("00F443E8", 4), ("010E5674", 4), ("00FEA740", 0x3F4))


def _swap(text, old, new, count=1):
    assert text.count(old) == count, (text.count(old), old[:80])
    return text.replace(old, new)


HEAP_C = r'''
/* ------------------------------------------------------------ the heap */
uint32_t g_fs_base;
void sub_008791F0(void);
void test_alloc_on(void);
#define H_LAST_SIZE   0x00F443E8u
#define H_TLS_INDEX   0x010E5674u
#define H_LAST_BUCKET 0x00FEAB30u
#define H_BASE        0x00FEAB28u
#define H_FREES       0x00FEAB2Cu
#define H_HEADS       0x00FEA940u
#define H_REGION      0x00FEA740u
static uint32_t h_bucket(uint32_t size)
{
    if (size <= 8u) return 0;
    uint32_t v = (size - 1u) | 7u, b = 0;
    if (v & 0x7E00u) { v >>= 8; b = 16; }
    if (v & 0x1E0u) { v >>= 4; b += 8; }
    if (v & 0x18u) { v >>= 2; b += 4; }
    if (v & 4u) { v >>= 1; b += 2; }
    return b + v - 6u;
}
static uint32_t h_class[32], h_used[32];      /* the largest size of a bucket; blocks handed out by setup */
static unsigned h_refills, h_slow_frees, h_drains, h_strangers, h_grown, h_wrong_last;
/* a block of the bucket's megabyte, not on a list */
static uint32_t h_fresh(uint32_t size)
{
    const uint32_t b = h_bucket(size);
    if (b >= HEAP_BUCKETS || (h_used[b] + 1u) * h_class[b] > HEAP_BYTES) return 0;
    return HEAP + b * 0x100000u + h_class[b] * h_used[b]++;
}
/* what alloc_native.c leaves to the lifted allocator: another thread, an empty bucket: a block from elsewhere */
void sub_008791F0_lifted(void)
{
    event *e = record(3, 1);
    ++h_refills;
    g_eax = arena_alloc(e->args[0]); g_ecx = 0x31313131u; g_edx = 0x32323232u; g_esp += 4;
}
/* the drain at every 4096th free (counted and pushed as the others), another thread's or a foreign block */
void sub_00879240_lifted(void)
{
    event *e = record(2, 1);
    const uint32_t p = e->args[0];
    if (p >= HEAP && MEM32(MEM32(MEM32(g_fs_base + 0x2Cu) + MEM32(H_TLS_INDEX) * 4u) + HEAP_OWNER)) {
        const uint32_t slot = H_HEADS + MEM8(H_REGION + ((p - HEAP) >> 20)) * 4u;
        MEM32(H_FREES) += 1u; MEM32(p) = MEM32(slot); MEM32(slot) = p; ++h_drains;
    }
    ++h_slow_frees;
    g_eax = 0x21212121u; g_ecx = 0x22222222u; g_edx = 0x23232323u;
    g_flag_k = FK_ADD; g_flag_a = 2; g_flag_b = 3; g_flag_cf = 1; g_esp += 4;
}
/* the lifted growths: their loops' back-edges are left out of the comparison */
#define GROWTH(name, body) void body(void); \
    void name(void) { const uint32_t edges = g_backedges; void (*hand_over)(void) = recomp_yield_hook; \
        recomp_yield_hook = NULL; ++h_grown; body(); recomp_yield_hook = hand_over; g_backedges = edges; }
GROWTH(sub_0041FD50, oracle_growth_float)
GROWTH(sub_00B10580, oracle_growth_int)
GROWTH(sub_009AB870, oracle_growth_record)
'''

SETUP_C = r'''
static void heap_setup(void)
{
    g_fs_base = TIB; MEM32(TIB + 0x2Cu) = TLS_ARRAY; MEM32(H_TLS_INDEX) = 3u + pick(3);
    for (uint32_t i = 0; i < 16; i++) MEM32(TLS_ARRAY + 4u * i) = 0x01A00300u;            /* another module's block */
    MEM32(TLS_ARRAY + 4u * MEM32(H_TLS_INDEX)) = TLS_BLOCK;
    for (uint32_t a = 0; a < 0x20u; a += 4) { MEM32(TLS_BLOCK + a) = 0; MEM32(0x01A00300u + a) = 0; }
    const int stranger = pick(40) == 0;
    MEM32(TLS_BLOCK + HEAP_OWNER) = stranger ? 0 : 1u + pick(3);
    h_strangers += stranger;
    MEM32(H_BASE) = HEAP;
    MEM32(H_FREES) = pick(6) == 0 ? 0xFFFu + 0x1000u * pick(9) - pick(12) : pick(0x7FFFFFF0u);
    for (uint32_t i = 0; i < 0x200u; i++) MEM8(H_REGION + i) = (uint8_t)(i < 24u ? i : 23u);
    memset(h_used, 0, sizeof h_used);
    const int poor = pick(5) == 0;
    for (uint32_t b = 0; b < 24u; b++) {                       /* 24 heads: in 1.6 the base and the last bucket follow them */
        uint32_t head = 0;
        for (uint32_t n = poor ? pick(3) : 3u + pick(2); n; n--) {
            const uint32_t p = h_class[b] ? h_fresh(h_class[b]) : 0;
            if (!p) break;
            for (uint32_t a = 4; a < h_class[b]; a += 4) MEM32(p + a) = 0xFEED0000u ^ p ^ a;
            MEM32(p) = head; head = p;
        }
        MEM32(H_HEADS + 4u * b) = head;
    }
    static const uint32_t sizes[] = {4, 8, 12, 16, 24, 32, 48, 96, 100, 0};
    const uint32_t last = sizes[pick(10)];
    const uint32_t wrong = pick(8) == 0;
    h_wrong_last += wrong;
    MEM32(H_LAST_SIZE) = last;                                /* the shortcut of a repeated size, now and then wrong */
    MEM32(H_LAST_BUCKET) = H_HEADS + 4u * (wrong ? pick(6) : h_bucket(last ? last : 1u));
}
/* a previous frame's instance vector: a block of the heap, or one from elsewhere */
static uint32_t instance_block(uint32_t bytes)
{
    const uint32_t p = pick(6) ? h_fresh(bytes ? bytes : 12u) : 0;
    return p ? p : arena_alloc(bytes + 12u);
}
'''


def probe():
    t = T.PROBE
    t = _swap(t, "MEMORY_BYTES = 0x1200000", "MEMORY_BYTES = 0x4000000")
    t = _swap(t, "    VA_REBUILD = 0x7FF00010,\n", '''    VA_REBUILD = 0x7FF00010,
    VT_OTHER = 0x01900110, VT_NONE = 0x01900210, VT_SHIFTED = 0x01900310, VT_OVER = 0x01900510, VT_FLAG = 0x01900610, LOCATORS = 0x01900400,
    OVER = SELF + 0x1C - 0xB8,                    /* an effect whose wrap cell is the animator's resource pointer */
    OVER_FLAG = SELF + 0x20 - 0xC,                /* one whose spawning byte is that pointer's resolved byte */
    TIB = 0x01A00000, TLS_ARRAY = 0x01A00100, TLS_BLOCK = 0x01A00200, HEAP = 0x02000000,
    HEAP_BUCKETS = 19, HEAP_BYTES = 0x4000,
#ifdef HOMM5_LEGACY_UI
    HEAP_OWNER = 8,
#else
    HEAP_OWNER = 4,
#endif
''')
    heaps = " ".join("{0x%08Xu, 0x%08Xu}," % (0x2000000 + (k << 20), 0x2000000 + (k << 20) + 0x4000) for k in range(19))
    t = _swap(t, "{STACK_LOW, STACK_TOP},\n", "{STACK_LOW, STACK_TOP}, {TIB, TIB + 0x1000u}, " + heaps + "\n")
    # the callees that are real here
    t = _swap(t, t[t.index("void sub_00879240(void)            /* operator delete"):t.index("void sub_009B0F80(void)")], HEAP_C)
    t = _swap(t, "/* ------------------------------------------------------- guest callees */\n", "static unsigned h_casts;\n")
    t = _swap(t, '''    event *e = record(1, 5);
    const uint32_t object = e->args[0], target = e->args[3];
    uint32_t result;
    if (target == T_EFFECT) result = last_effect = object == FX ? cast_fx : object;
    else result = cast_policy''', '''    if (MEM32(g_esp + 16u) == T_EFFECT) {                  /* by the vtable; no event: the kernel may know the answer */
        const uint32_t effect = MEM32(g_esp + 4u), vtable = effect ? MEM32(effect) : 0;
        ++h_casts;
        g_eax = last_effect = !effect || vtable == VT_NONE ? 0 : vtable == VT_OTHER ? effect + (uint32_t)(FX2 - FX) :
                              vtable == VT_OVER ? effect - (uint32_t)(FX - OVER) :
                              vtable == VT_FLAG ? effect - (uint32_t)(FX - OVER_FLAG) :
                              vtable == VT_SHIFTED ? MEM32(effect + 0x1F0u) : effect;
        g_ecx = 0x13572468u; g_edx = 0x2468ACE0u; g_esp += 4;
        return;
    }
    event *e = record(1, 5);
    const uint32_t object = e->args[0];
    uint32_t result;
    result = cast_policy''')
    t = _swap(t, "static void effect(uint32_t e, int flagged, int32_t override)\n", SETUP_C +
              "static void effect(uint32_t e, int flagged, int32_t override)\n")
    t = _swap(t, "b = arena_alloc(12u * (n + extra) + 12u);", "b = instance_block(12u * (n + extra));")
    t = _swap(t, "    /* the animator */\n", "    heap_setup();\n    /* the animator */\n")
    t = _swap(t, "    cast_policy = pick(25) == 0;\n", '''    cast_policy = pick(25) == 0;
    MEM32(FX + 0x1F0u) = pick(2) ? FX : FX2;
    if (cast_fx == 0) {
        MEM32(FX) = VT_NONE;
        if (pick(2) && MEM32(SELF + 0x14) == FX) {           /* the same failing class at another address */
            memcpy(memory + FX2, memory + FX, 8); MEM32(SELF + 0x14) = FX2;
        }
    } else if (cast_fx == FX2) MEM32(FX) = VT_OTHER;
    else if (pick(12) == 0) MEM32(FX) = VT_SHIFTED;
''')
    t = _swap(t, "{SELF, OBJECTS_END}, ", "{SELF - 0x1000u, OBJECTS_END}, ")
    t = _swap(t, "    memset(memory + SELF, 0xCD, OBJECTS_END - SELF);\n", "    memset(memory + SELF, 0xCD, OBJECTS_END - SELF);\n    memset(memory + SELF - 0x1000u, 0, 0x1000u);\n")
    t = _swap(t, "    /* the machine */\n", '''    if (check_run) {                                         /* the check runs an update twice: no effect over its own input */
    } else if (pick(20) == 0 && MEM32(SELF + 0x14) == FX && cast_fx == FX) {      /* the end of the spawning unresolves the resource */
        MEM32(FX) = VT_FLAG; MEM32(OVER_FLAG + 0x60) = MEM32(FX + 0x60);
    } else if (pick(20) == 0 && MEM32(SELF + 0x14) == FX) {  /* the wrap cell's store changes the resource under the update */
        MEM32(FX) = VT_OVER; MEM32(OVER + 0x60) = MEM32(FX + 0x60);
        for (uint32_t p = PART; p <= PART2; p += PART2 - PART) { MEM32(p + 0x40) = RES2; MEM32(p + 0x44) = 1u; }
        MEMF(RES2 + 0x74) = period > 0 ? period * 2.0f : period;
    }

    /* the machine */
''')
    t = _swap(t, "    scramble_policy = pick(4) == 0 ? (int)pick(16) : 0;\n", "    scramble_policy = 0;\n")
    t = _swap(t, "static int same_event(const event *a, const event *b) { return !memcmp(a, b, sizeof *a); }\n", '''static event seen_by_all(const event *e)
{
    event x = *e;
    if (x.kind != 15) {                                      /* a guest call: the stack pointer, and ECX of a thiscall */
        const uint32_t ecx = x.regs[1], esp = x.regs[4];
        memset(x.regs, 0, sizeof x.regs); memset(x.flags, 0, sizeof x.flags);
        x.regs[4] = esp;
        if (x.kind >= 6 && x.kind != 10) x.regs[1] = ecx;
    }
    return x;
}
static int same_event(const event *a, const event *b) { const event x = seen_by_all(a), y = seen_by_all(b); return !memcmp(&x, &y, sizeof x); }
''')
    t = _swap(t, '    input_memory = malloc(region_bytes());', '''    for (uint32_t s = 1; s <= 0x1000u; s++) if (h_bucket(s) < HEAP_BUCKETS) h_class[h_bucket(s)] = (s + 3u) & ~3u;
    const uint32_t vtables[6] = {0x00E7B09Cu, VT_OTHER, VT_NONE, VT_SHIFTED, VT_OVER, VT_FLAG};
    for (uint32_t i = 0; i < 6; i++) {                       /* complete object locators: signature, offset, displacement */
        MEM32(vtables[i] - 4u) = LOCATORS + 0x20u * i;
        MEM32(LOCATORS + 0x20u * i) = 0; MEM32(LOCATORS + 0x20u * i + 4u) = 0; MEM32(LOCATORS + 0x20u * i + 8u) = i == 3u ? 0x10u : 0;
    }
    test_alloc_on();
    remove("''' + MARKER + '''");
    input_memory = malloc(region_bytes());''')
    t = _swap(t, '    if (argc > 1 && !strncmp(argv[1], "mode=", 5)) {\n', '''    if (argc > 1 && !strncmp(argv[1], "callouts=", 9)) {
        /* the marker: "1" asks the original callees, anything else does not */
        write_file("''' + MARKER + '''", argv[1] + 9);
        void_particle_spawn_native_init();
        logs = 0; log_to_stdout = 1;
        for (uint32_t seed = 5; seed < 205; seed++) { setup(seed); recomp_yield_hook = NULL; hook(); }
        remove("''' + MARKER + '''");
        printf("callouts %s: %u casts, %u growths asked\\n", argv[1] + 9, h_casts, h_grown);
        return 0;
    }
    if (argc > 1 && !strncmp(argv[1], "mode=", 5)) {
''')
    t = _swap(t, "    unsigned any = 0;\n", '''    printf("skipped: %u\\n", skipped);
    printf("heap: %u refills, %u frees left to the original (%u drains), %u cases of another thread, %u with a wrong last bucket, "
           "%u casts asked, %u lifted growths\\n", h_refills, h_slow_frees, h_drains, h_strangers, h_wrong_last, h_casts, h_grown);
    unsigned any = 0;
''')
    # a case the original itself does not leave within the event log (a period of 0 after a hand-over, a reload chain) is counted, not compared
    t = _swap(t, "enum { MEMORY_BYTES", "#include <setjmp.h>\nstatic jmp_buf endless;\nstatic int in_oracle;\nstatic unsigned skipped;\nenum { MEMORY_BYTES")
    t = _swap(t, "    if (events >= MAX_EVENTS) {\n", "    if (events >= MAX_EVENTS && in_oracle) longjmp(endless, 1);\n    if (events >= MAX_EVENTS) {\n")
    t = _swap(t, "ARENA_END) { fprintf(stderr, ", "ARENA_END) { if (in_oracle) longjmp(endless, 1); fprintf(stderr, ")
    t = _swap(t, "    restore(input_memory);\n    oracle_00B10030();\n", """    restore(input_memory);
    in_oracle = 1;
    if (setjmp(endless)) { in_oracle = 0; ++skipped; return 0; }
    oracle_00B10030();
    in_oracle = 0;
""")
    # seeds from a first one on, for runs side by side
    t = _swap(t, "    uint32_t first_seed = 1;\n", '''    uint32_t first_seed = 1;
    if (argc > 2 && !strncmp(argv[2], "first=", 6)) { first_seed = (uint32_t)atoi(argv[2] + 6); cases += first_seed - 1u; }
''')
    return t


_setup()
T.PROBE = probe()
STUB_UNISTD = "#define F_OK 0\nstatic int access(const char *path, int mode) { (void)path; (void)mode; return -1; }\n"
HOST_H = T.HOST_H + '''#define ADDR(va) (VOID_GUEST_BASE + (uintptr_t)(va))
static inline int void_vm_readable(uint32_t va, uint32_t bytes) { (void)va; (void)bytes; return 1; }
'''


class Callouts:
    edition = "toe"

    @classmethod
    def setUpClass(cls):
        edition = cls.edition
        cls.production = T.production(edition)
        cls.base = T.here(edition) / "base"
        cls.base.mkdir(parents=True, exist_ok=True)
        mapping = T.address_map(edition)
        renamed = {mapping.get(a, a): name for a, name in (("00B10030", "oracle_00B10030"), ("0041FD50", "oracle_growth_float"),
                                                           ("00B10580", "oracle_growth_int"), ("009AB870", "oracle_growth_record"))}
        bodies = cls.production["bodies"]
        referenced = {n for body in bodies.values() for n in re.findall(r"\bsub_([0-9A-F]{8})\b", body)}
        oracle = [T.ORACLE_PREFIX, "".join(f"void sub_{n}(void);\n" for n in sorted(referenced))]
        for address, body in bodies.items():
            name = renamed.get(address)
            oracle.append(_swap(body, f"void sub_{address}(void) {{", f"void {name}(void) {{") if name else body)
        allocator = (ROOT / "android/host/alloc_native.c").read_text(encoding="utf-8")
        relative = T.spawn_map.KERNEL_RELATIVE
        if edition != "toe":
            T.spawn_map.KERNEL_RELATIVE = "android/host/alloc_native.c"
            try:
                allocator = T.kernel_text(edition, allocator)
            finally:
                T.spawn_map.KERNEL_RELATIVE = relative
        model = "".join("#define " + flag[2:].replace("=", " ", 1) + "\n" for flag in cls.production["defines"])
        cls.headers = {"harness.h": T.HARNESS_H, "model.h": model, "host.h": HOST_H, "unistd.h": STUB_UNISTD,
                       "native_mode.h": (ROOT / "android/host/native_mode.h").read_text(encoding="utf-8"),
                       "instruction_math.h": (ROOT / "android/runtime/instruction_math.h").read_text(encoding="utf-8"),
                       "recomp_types.h": '#include "model.h"\n' + T.pc_header((ROOT / "android/runtime/recomp_types.h").read_text())}
        files = {**cls.headers, "oracle.c": "\n".join(oracle), "probe.c": T.probe_text(edition),
                 "allocator.c": allocator + "\nvoid test_alloc_on(void) { mode = 1; }\n"}
        for name, text in files.items():
            (cls.base / name).write_text(text, encoding="utf-8")
        cls.env, cls.linker = T.environment("x64")
        cls.legacy = [] if edition == "toe" else ["/DHOMM5_LEGACY_UI"]
        cls.stamp = T.hashlib.sha256("".join(files.values()).encode()).hexdigest()
        stamp = cls.base / "stamp"
        if not stamp.is_file() or stamp.read_text() != cls.stamp:
            for name in ("oracle", "probe", "allocator"):
                T.command([*T.compile_flags(), "/I.", *cls.legacy, "/c", name + ".c", f"/Fo{name}.obj"], cls.base, cls.env)
            stamp.write_text(cls.stamp)

    def build(self, label, source=None):
        out = T.here(self.edition) / label
        out.mkdir(parents=True, exist_ok=True)
        kernel = T.kernel_text(self.edition, source if source is not None else SOURCE.read_text(encoding="utf-8"))
        for name, text in {**self.headers, "kernel.c": kernel}.items():
            (out / name).write_text(text, encoding="utf-8")
        stamp = T.hashlib.sha256((self.stamp + kernel).encode()).hexdigest()
        if not (out / "stamp").is_file() or (out / "stamp").read_text() != stamp or not (out / "probe.exe").is_file():
            T.command([*T.compile_flags(), "/DRECOMP_TRACE", *self.legacy, "/c", "kernel.c", "/Fokernel.obj"], out, self.env)
            T.command([self.linker, "/nologo", *(str(self.base / (n + ".obj")) for n in ("probe", "oracle", "allocator")), "kernel.obj",
                       "/OUT:probe.exe", "/STACK:8388608"], out, self.env)
            (out / "stamp").write_text(stamp)
        return out

    def run_probe(self, out, *args, check=True):
        done = subprocess.run([str(out / "probe.exe"), *args], cwd=out, env=self.env, text=True, capture_output=True, timeout=1800,
                              creationflags=subprocess.CREATE_NO_WINDOW)
        if check:
            self.assertEqual(done.returncode, 0, (done.stdout + done.stderr)[-3000:])
        return done

    def test_differential(self):
        out = self.build("exact")
        result = self.run_probe(out, "cases=%d" % CASES).stdout
        print(self.edition + ": " + result[:200] + " ...\n" + result[result.index("skipped:"):])
        for least, text in ((1, r"(\d+) refills"), (1, r"\((\d+) drains"), (1, r"(\d+) cases of another"), (1, r"(\d+) with a wrong")):
            self.assertGreaterEqual(int(re.search(text, result)[1]), least)
        self.assertLess(int(re.search(r"skipped: (\d+)", result)[1]), 1 + CASES // 5000, result)
        # the native path is what runs: about 180000 deletes and growths in 20000 cases, few of them left to the original
        self.assertLess(int(re.search(r"(\d+) frees left", result)[1]), 1.2 * CASES, result)

    def test_marker(self):
        out = self.build("exact")
        asked = {}
        for text, original in (("1", 1), ("0", 0), ("x", 0)):
            result = self.run_probe(out, "callouts=" + text).stdout
            self.assertEqual(result.count("[particle-spawn-callouts] original=%d (cached" % original), 1, result)
            asked[text] = [int(v) for v in re.search(r"(\d+) casts, (\d+) growths asked", result).groups()]
        self.assertEqual(asked["0"], asked["x"])
        self.assertEqual(asked["1"][0], 200)
        self.assertTrue(asked["0"][0] < 100 and asked["0"][1] * 4 < asked["1"][1], asked)

    def test_original_path(self):
        """build b16's path (the marker's) on the same oracle"""
        source = _swap(SOURCE.read_text(encoding="utf-8"), "        ps_spawn_fast(report);", "        ps_spawn_callouts(report);")
        self.run_probe(self.build("original", source), "cases=5000")

    def test_check_mode(self):
        """the debug check (native, then the original on the same call) with callouts native: the second run gets other heap blocks, which is no mismatch"""
        out = self.build("kernel")
        result = self.run_probe(out, "check=4000")
        line = [s for s in result.stdout.splitlines() if s.startswith("[spawn-native] check: ")][-1]
        print(self.edition + ": " + line)
        self.assertRegex(line, r" 0 mismatches")
        # native deletes and growths that do not count as calls: the registers they leave would be compared
        source = SOURCE.read_text(encoding="utf-8").replace("\r\n", "\n")
        source = _swap(source, "    c->calls++;\n}\n\n/* operator delete(p)", "}\n\n/* operator delete(p)")
        out = self.build("mutant", _swap(source, "    c->calls++;\n    *bytes = size;", "    *bytes = size;"))
        self.assertIn("check mismatch ECX", self.run_probe(out, "check=4000").stdout)

    def test_mutants(self):
        source, kept = SOURCE.read_text(encoding="utf-8").replace("\r\n", "\n"), []
        for label, old, new in MUTANTS:
            if os.environ.get("SPAWN_MUTANT", "") not in label:
                continue
            if (label in TOE_ONLY and self.edition != "toe") or (label in LEGACY_ONLY and self.edition == "toe"):
                continue
            out = self.build("mutant", _swap(source, old, new, source.count(old) if label in EVERYWHERE else 1))
            done = self.run_probe(out, "cases=40000", check=False)
            if done.returncode == 0:
                kept.append(label)
            else:
                print(f"{self.edition}: {label}: fails", re.search(r"case (\d+)|$", done.stderr)[0])
        self.assertEqual(kept, [], "mutants that pass")


EVERYWHERE, TOE_ONLY = {"capacity one element short", "capacity not left in EDX", "record's capacity short"}, {"record's address one element late"}
LEGACY_ONLY = {"end pointer kept in EAX after the first record"}
MUTANTS = [
    ("old block not given back", "    if (begin) ps_give(c, begin);\n    else c->kept = 2u;", "    if (!begin) c->kept = 2u;"),
    ("old block given back before the new one is taken", '''    const uint32_t block = count ? ps_take(size) : ps_take(element);      /* the first block's bucket is a constant */
''', '''    const uint32_t old = begin;
    if (begin) { ps_give(c, begin); begin = 0; }
    const uint32_t block = count ? ps_take(size) : ps_take(element);
    begin = old; if (block) begin = 0;
'''),
    ("growth by one element", "(count + (count ? count : 1u)) * element", "(count + 1u) * element"),
    ("last word of the old elements missed", "for (uint32_t at = 0; at < held; at += 4u)", "for (uint32_t at = 0; at + 4u < held; at += 4u)"),
    ("last word of a record missed", "for (uint32_t w = 0; w < words; ++w)", "for (uint32_t w = 0; w + 1u < words || !w; ++w)"),
    ("frees not counted", "    PS_WORD(words, PS_HEAP_FREES) = count;\n", ""),
    ("the link not written into the freed block", "    st32(p, old);\n", ""),
    ("last size not kept", "        st32(PS_HEAP_LAST_SIZE, size);\n", ""),
    ("last bucket not kept", "        PS_WORD(words, PS_HEAP_LAST_BUCKET) = slot;\n", ""),
    ("repeated size ignores the last bucket", "same ? PS_WORD(words, PS_HEAP_LAST_BUCKET) : PS_HEAP_HEADS", "0 ? 0 : PS_HEAP_HEADS"),
    ("bucket of 9..16 bytes wrong", "if (size <= 8u) return 0;", "if (size <= 12u) return 0;"),
    ("drain missed", "((PS_WORD(words, PS_HEAP_FREES) + 1u) & 0xFFFu) != 0;", "1;"),
    ("another thread's list used", "PS_HEAP_TLS_INDEX) * 4u) + PS_HEAP_OWNER) != 0;", "PS_HEAP_TLS_INDEX) * 4u) + PS_HEAP_OWNER) != 0x77u;"),
    ("block outside the heap pushed", "return p >= base && p <= base + 0x20000000u && ", "return "),
    ("cast remembered for any vtable", "if (!known || (uint32_t)(known >> 32) != ld32(object)) return 0;", "if (!known) return 0;"),
    ("cast remembered with a construction displacement", " || ld32(locator + 8u) != 0) return;", ") return;"),
    ("failed cast remembered", "if (!object || !result || vtable < 4u", "if (!object || vtable < 4u"),
    ("cast without the distance", "c->eax = object + (uint32_t)known;", "c->eax = object;"),
    ("flags of a delete left out", "    c->kept = 1u; c->count = count;\n", ""),
    ("flags of a delete of null left out", "    else c->kept = 2u; ", "    "),
    ("flags not published at the exit", "PS_INLINE void ps_sync_out(ps_ctx *c)\n{\n    ps_flags_out(c);\n", "PS_INLINE void ps_sync_out(ps_ctx *c)\n{\n"),
    ("flags not published at a hand-over", "        void_fpu_cmp = c->cmp;\n        ps_flags_out(c);\n", "        void_fpu_cmp = c->cmp;\n"),
    ("resource remembered across a guest call or hand-over", "        c->heap = -1;\n        c->known = 0;\n", "        c->heap = -1;\n"),
    ("resource remembered although the effect lies over it", "c.apart = smart - fx >= 0xC0u && fx - smart >= 5u;", "c.apart = 1;"),
    ("compare word stale for the slow conversion", "    if (c->fast) void_fpu_cmp = c->cmp;", "    "),
    ("capacity one element short", "v->cap = block + bytes;", "v->cap = block + bytes - 4u;"),
    ("record's capacity short", "st32(vector + 8u, block + bytes);", "st32(vector + 8u, block + bytes - 12u);"),
    ("count not left in ECX", "    c->ecx = count;\n    c->calls++;\n    *bytes = size;", "    c->calls++;\n    *bytes = size;"),
    ("capacity not left in EDX", "            c->edx = v->cap;                   /*", "            /*"),
    ("record's address one element late", "            c->eax = block + (end - begin);\n", "            c->eax = block + (end - begin) + 12u;\n"),
    ("end pointer kept in EAX after the first record", "((block + 12u) & 0xFFFFFF00u) | 1u;", "block + 12u;"),
    ("status word without the stack top", "(g_fpu_sw & 0x7Fu) | lift32_top() << 11;", "(g_fpu_sw & 0x7Fu);"),
    ("equal read as greater", "c->cmp < 0 ? 0x100u : c->cmp == 0 ? 0x4000u : 0);", "c->cmp < 0 ? 0x100u : 0);"),
    ("nearest instead of chopping", "lift32_fist_st0(v, 0, 32, (uint16_t)(saved | 0x0C00u), 0);", "lift32_fist_st0(v, 0, 32, (uint16_t)(saved & ~0x0C00u), 0);"),
    ("fused multiply-add", "    s = ps_pc(&c, (double)t - s);", "    s = ps_pc(&c, fma(-(double)(int32_t)c.edx, (double)ldf(res + 0x74u), (double)t));"),
    ("inconsistent masks taken for tidy", "c->tidy = c->round_mask == (", "c->tidy = 1 || c->round_mask == ("),
]
MUTANTS = [(a, b, c.replace("fma(", "__builtin_fma(")) for a, b, c in MUTANTS]


class ToeCallouts(Callouts, unittest.TestCase):
    edition = "toe"


class VanillaCallouts(Callouts, unittest.TestCase):
    edition = "vanilla"


class HofCallouts(Callouts, unittest.TestCase):
    edition = "hof"


if __name__ == "__main__":
    unittest.main()
