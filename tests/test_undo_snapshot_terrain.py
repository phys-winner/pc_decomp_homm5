"""The terrain's checksum inside a full snapshot (android/host/undo_snapshot_terrain.c) against the lifted original.

The 1.6 and 2.1 terrain serializer, its array and layer helpers and the methods of CWorldCRCSaver run as
they were lifted. A model of 0050C4A0 snapshots a table of entries: each gets a new stream, writes the
object's own bytes and then the terrain, as the stream's destructor does. The same table is taken with
snapshot-terrain-original and without it: every sum, every register and flag after every pass and the
registers after the snapshot must be equal, and the original may run only the measuring passes. Further
runs: two terrains, a terrain that changes between two passes, a stream of another class, the verify marker.
"""
import re
import subprocess
import unittest

from test_mmx_packed import CLANG, command, environment, pc_header
from test_static_tls import ROOT

HERE = ROOT / "build/tests/undo-snapshot-terrain"
SOURCE = ROOT / "android/host/undo_snapshot_terrain.c"
# serializer, CRC saver vtable, its writer, string writer, begin, end, reading, import cell, then the serializer's helpers
EDITIONS = {
    "vanilla": (0x4B0790, 0xDF2E0C, 0x4A64D0, 0x4A6520, 0x658DE0, 0x48A440, 0xC8AEC0, 0xDE3768,
                (0x4B0760, 0x4B0350, 0x4B0230, 0x411CB0, 0x4AED80, 0x4AFE30, 0x4AFCF0, 0x4AF890, 0x4AF2E0, 0x4ADA90)),
    "hof": (0x4E2300, 0xE0AF9C, 0x8A9A70, 0x8A9AC0, 0x9EE680, 0xA49410, 0xAED7B0, 0xDBA768,
            (0x4E2320, 0x4E2350, 0x4E26E0, 0x4E24A0, 0x4E2540, 0x4E25E0, 0x4E26B0, 0x4E27E0, 0x4E2810, 0x43B9F0, 0x4E2860,
             0x4E2890, 0x4E2A80, 0xAFDC00)),
}

HOST = r'''
#include <stdint.h>
#include <string.h>
#define HOMM5_EDITION "%s"
enum { MEMORY_BYTES = 0x2000000 };
extern uint8_t memory[];
#define VOID_GUEST_BASE ((uintptr_t)memory)
#define RECOMP_X87_WINDOW
#include "recomp_types.h"
#undef ADDR
#define ADDR(va) ((uintptr_t)((uint32_t)(va) & (MEMORY_BYTES - 1u)) + (uintptr_t)memory)
#undef GPTR
#define GPTR(va) ((void *)ADDR(va))
typedef void (*void_fn)(void);
const char *void_data_dir(void);
void void_log(const char *fmt, ...);
void_fn void_dispatch_find(uint32_t va);
void void_dispatch_add(uint32_t va, void_fn fn);
'''

HARNESS = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "host.h"
#include "numbers.h"
#undef assert
#define assert(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
uint8_t memory[MEMORY_BYTES + 16];
uint32_t g_eax,g_ecx,g_edx,g_ebx,g_esp,g_ebp,g_esi,g_edi;
uint32_t g_flag_k,g_flag_a,g_flag_b,g_flag_cf,g_backedges,g_cur_func;
uint64_t g_mm[8];
xmm_t g_xmm[8];uint32_t g_mxcsr;
double g_st_win[RECOMP_X87_SLOTS];
int64_t g_st_i64_win[RECOMP_X87_SLOTS];int g_fp_sp;
int g_fp_top,void_fpu_cmp;
uint16_t g_fpu_cw;uint64_t g_fp_round_mask,g_fp_store_mask;
EXTRA_GLOBALS
void void_undo_terrain_snapshot(void_fn);
void TERRAIN(void); void WRITER(void); void STRINGS(void); void BEGIN(void); void END(void); void READING(void);
void unexpected(void) { printf("FAIL: a lifted helper outside the save path was called\n"); exit(1); }
void void_lift_trap(uint32_t address, const char *instruction) { printf("FAIL: trap %08X %s\n", address, instruction); exit(1); }
int clock_gettime(int id, struct timespec *t) { (void)id; return timespec_get(t, TIME_UTC) ? 0 : -1; }
static char last_log[4096];
void void_log(const char *fmt, ...) { va_list a; va_start(a, fmt); vsnprintf(last_log + strlen(last_log), sizeof last_log - strlen(last_log), fmt, a); va_end(a); strcat(last_log, "\n"); }
const char *void_data_dir(void) { return "data"; }

/* import 15001000h: adler32(adler, data, length), cdecl, as zlib 1.2.3 */
static void adler(void)
{
    uint32_t sum = MEM32(g_esp + 4), at = MEM32(g_esp + 8), length = MEM32(g_esp + 12), a = sum & 0xFFFF, b = sum >> 16;
    if (!at) { g_eax = 1; g_esp += 4; return; }
    for (uint32_t i = 0; i < length; ++i) { a = (a + MEM8(at + i)) % 65521; b = (b + a) % 65521; }
    g_eax = b << 16 | a; g_edx = 0x55AA0000u + length; g_ecx = at; g_esp += 4;
}

static struct { uint32_t va; void_fn fn; } table[16];
static unsigned table_used, terrain_calls;
static void counted(void) { ++terrain_calls; TERRAIN(); }
void_fn void_dispatch_find(uint32_t va) { for (unsigned i = 0; i < table_used; ++i) if (table[i].va == va) return table[i].fn; return 0; }
void void_dispatch_add(uint32_t va, void_fn fn)
{ for (unsigned i = 0; i < table_used; ++i) if (table[i].va == va) { table[i].fn = fn; return; } table[table_used].va = va; table[table_used++].fn = fn; }
recomp_func_t void_resolve(uint32_t va) { void_fn fn = void_dispatch_find(va); if (!fn) { printf("FAIL: call to %08X\n", va); exit(1); } return (recomp_func_t)fn; }

enum { WORLD = 0x10000, ENTRIES = 0x20000, STATES = 0x100000, STACK = 0x80000, COUNT = 220, FOREIGN = 0x1500000 };
static const uint32_t ground[2] = { 0x200000, 0x210000 };
static uint32_t seed = 1;
static uint8_t noise(void) { seed = seed * 1664525u + 1013904223u; return (uint8_t)(seed >> 24); }
static void array(uint32_t at, uint32_t data, uint32_t rows, uint32_t w, uint32_t h, uint32_t size)
{
    MEM32(at + 4) = rows; MEM32(at + 8) = w; MEM32(at + 12) = h;
    for (uint32_t y = 0; y < h; ++y) MEM32(rows + 4 * y) = data + y * w * size;
    for (uint32_t i = 0; i < w * h * size; ++i) MEM8(data + i) = noise();
}
static void build(uint32_t self, uint32_t data, uint32_t w, uint32_t h, uint32_t layers)
{
    uint32_t t = self + 0x14;
    MEM32(t) = w; MEM32(t + 4) = h;
    MEM32(t + 8) = self + 0x1000; MEM32(t + 12) = self + 0x1000 + 24 * layers;
    for (uint32_t i = 0; i < layers; ++i) {
        uint32_t l = self + 0x1000 + 24 * i;
        array(l, data + 0x10000 * i, self + 0x2000 + 0x200 * i, w, h, 1);
        MEM32(l + 16) = 0x300000 + 64 * i; MEM8(l + 20) = 1; MEM8(l + 21) = noise();
        MEM8(0x300000 + 64 * i + 0x2C) = 1;
    }
    data += 0x100000;
    array(t + 0x14, data, self + 0x8000, w, h, 4);
    array(t + 0x24, data + 0x20000, self + 0x8200, w + 1, h + 1, 1);
    array(t + 0x34, data + 0x30000, self + 0x8400, w, h, 1);
    array(t + 0x44, data + 0x40000, self + 0x8600, 2 * w - 1, 2 * h - 1, 1);
    array(t + 0x54, data + 0x50000, self + 0x8800, w, h, 4);
    MEM8(t + 0x64) = 1;
    array(t + 0x68, data + 0x70000, self + 0x8A00, w, h, 1);
    if (IS_HOF) array(t + 0x78, data + 0x80000, self + 0x8C00, w, h, 2);
}

typedef struct { uint32_t r[13]; } trace;
static trace seen[6 * COUNT];
static unsigned seen_count;
static int change_at = -1, foreign_at = -1, grounds = 1;
static void call(uint32_t va) { g_esp -= 4; MEM32(g_esp) = 0xDEAD0000u; void_resolve(va)(); }
/* 0050C4A0: thiscall, ret; the pending byte world+80h, 40-byte entries at world+1Ch..+20h */
static void snapshot(void)
{
    const uint32_t world = g_ecx, esp = g_esp;
    if (MEM8(world + 0x80)) {
        MEM8(world + 0x80) = 0;
        for (uint32_t i = 0; i < COUNT; ++i) {
            const uint32_t e = MEM32(world + 0x1C) + 40 * i, state = STATES + 256 * i, bytes = 1 + i % 90;
            const uint32_t stream = 0x90000 + 0x100 * (i % 5), cell = esp - 0x40 - 16 * (i % 3), other = esp - 0x44 - 16 * (i % 3);
            if ((int)i == change_at) { MEM8(MEM32(MEM32(ground[0] + 0x14 + 0x18)) + 7) ^= 0x40; change_at = -1; }
            MEM32(e + 4) = state; MEM32(e + 12) = state + bytes; MEM32(e + 0x18) = 0x400000 + i;
            for (uint32_t k = 0; k < bytes; ++k) MEM8(state + k) = (uint8_t)(i * 7 + k * k);
            memset(GPTR(stream), 0, 0x40);
            MEM32(stream) = (int)i == foreign_at ? FOREIGN : VTABLE;
            MEM32(stream + 12) = 1;
            MEM32(stream + 16) = 0x98000 + 32 * (i % 5); MEM32(0x98000 + 32 * (i % 5)) = 0x99000 + i; MEM32(0x98004 + 32 * (i % 5)) = 0x9A000 + i;
            MEM32(stream + 0x30) = cell; MEM32(stream + 0x34) = other; MEM8(stream + 0x3D) = 1;
            MEM32(cell) = 0; MEM32(other) = i;
            g_esp = esp - 0x100;
            g_ecx = stream; g_esp -= 16; MEM32(g_esp) = 1; MEM32(g_esp + 4) = state; MEM32(g_esp + 8) = bytes; MEM32(g_esp + 12) = 1;
            call(WRITER_VA);
            assert(g_esp == esp - 0x100);
            for (int j = 0; i % 6 && j < 1 + (int)(i % 2); ++j) {
                g_ecx = ground[(i / 2 + j) % grounds]; g_ebx = 0xB0B0 + i; g_esi = 0x5151 + i; g_edi = 0xD1D1; g_ebp = 0xEBEB;
                g_esp -= 4; MEM32(g_esp) = stream;
                call(TERRAIN_VA);
                assert(g_esp == esp - 0x100 && g_ebx == 0xB0B0 + i && g_esi == 0x5151 + i && g_edi == 0xD1D1 && g_ebp == 0xEBEB);
                const trace now = {{ g_eax, g_ecx, g_edx, g_esp, MEM32(cell), MEM32(other), g_flag_k, g_flag_a, g_flag_b, g_flag_cf,
                                     MEM32(esp - 0x104), MEM32(stream + 0x10), MEM32(stream + 0x2C) }};
                assert(seen_count < 6 * COUNT);
                seen[seen_count++] = now;
            }
            MEM32(e + 0x1C) = MEM32(cell) + bytes; MEM8(e + 0x20) = i & 1; MEM32(e + 0x24) = MEM32(cell);
        }
    }
    g_eax = COUNT; g_ecx = world; g_edx = 77; g_esp = esp + 4;
}

static uint32_t after[12];
static void take(void)
{
    g_ecx = WORLD; g_esp = STACK; g_ebx = 3; g_esi = 4; g_edi = 5; g_ebp = 6;
    MEM32(g_esp) = 0xDEAD0001u;
    MEM8(WORLD + 0x80) = 1; MEM32(WORLD + 0x1C) = ENTRIES; MEM32(WORLD + 0x20) = ENTRIES + 40 * COUNT;
    memset(GPTR(ENTRIES), 0, 40 * COUNT);
    seen_count = terrain_calls = 0;
    void_undo_terrain_snapshot(snapshot);
    const uint32_t r[12] = { g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi, g_flag_k, g_flag_a, g_flag_b, g_flag_cf };
    memcpy(after, r, sizeof r);
    assert(g_esp == STACK + 4 && !MEM8(WORLD + 0x80));
}

int main(int argc, char **argv)
{
    static uint8_t entries[40 * COUNT];
    static trace kept[6 * COUNT];
    uint32_t left[12];
    const char *what = argc > 1 ? argv[1] : "";
    const uint32_t vtables[2] = { VTABLE, FOREIGN };
    for (int i = 0; i < 2; ++i) {
        MEM32(vtables[i] + 0x1C) = BEGIN_VA; MEM32(vtables[i] + 0x20) = END_VA; MEM32(vtables[i] + 0x28) = WRITER_VA;
        MEM32(vtables[i] + 0x30) = STRINGS_VA; MEM32(vtables[i] + 0x3C) = READING_VA;
    }
    MEM32(IMPORT) = 0x15001000;
    void_dispatch_add(0x15001000, adler);
    void_dispatch_add(BEGIN_VA, BEGIN); void_dispatch_add(END_VA, END); void_dispatch_add(WRITER_VA, WRITER);
    void_dispatch_add(STRINGS_VA, STRINGS); void_dispatch_add(READING_VA, READING); void_dispatch_add(TERRAIN_VA, counted);
    if (!strcmp(what, "two")) grounds = 2;
    const uint32_t sizes[][3] = { {17, 13, 3}, {97, 97, 9}, {1, 1, 0}, {64, 33, 1} };
    for (int s = 0; s < 4; ++s) {
        build(ground[0], 0x600000, sizes[s][0], sizes[s][1], sizes[s][2]);
        build(ground[1], 0x900000, sizes[s][1], sizes[s][0], 2);
        /* the reference: the model with the original at every pass, not through the code under test */
        g_ecx = WORLD; g_esp = STACK; g_ebx = 3; g_esi = 4; g_edi = 5; g_ebp = 6; MEM32(g_esp) = 0xDEAD0001u;
        MEM8(WORLD + 0x80) = 1; MEM32(WORLD + 0x1C) = ENTRIES; MEM32(WORLD + 0x20) = ENTRIES + 40 * COUNT;
        memset(GPTR(ENTRIES), 0, 40 * COUNT);
        seen_count = 0;
        const void_fn now = void_dispatch_find(TERRAIN_VA);
        void_dispatch_add(TERRAIN_VA, counted);
        if (!strcmp(what, "foreign")) foreign_at = 50;
        snapshot();
        void_dispatch_add(TERRAIN_VA, now);
        const uint32_t r[12] = { g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi, g_flag_k, g_flag_a, g_flag_b, g_flag_cf };
        memcpy(left, r, sizeof r); memcpy(entries, GPTR(ENTRIES), sizeof entries); memcpy(kept, seen, sizeof kept);
        const unsigned passes = seen_count;
        last_log[0] = 0;
        if (!strcmp(what, "change")) {
            change_at = 100;
            take();
            assert(strstr(last_log, "taken again by the original"));
            memcpy(entries, GPTR(ENTRIES), sizeof entries);         /* all of it on the changed terrain */
            void_dispatch_add(TERRAIN_VA, counted);
            MEM8(WORLD + 0x80) = 1; g_ecx = WORLD; g_esp = STACK; snapshot();
            assert(!memcmp(entries, GPTR(ENTRIES), sizeof entries));
            break;                                                  /* one process, one hook */
        }
        take();
        if (memcmp(entries, GPTR(ENTRIES), sizeof entries)) { printf("FAIL: entries differ, size %d\n%s", s, last_log); return 1; }
        if (!strcmp(what, "verify")) {
            assert(seen_count == 3 * passes && strstr(last_log, "different states 0, checksums 0, flags 0, sums 0, table moved 0, journal equal"));
            assert(strstr(last_log, "fast/original: equal; original/original: equal"));
            assert(strstr(last_log, "different 0\n") && !strstr(last_log, "passes compared 0"));
        } else {
            assert(seen_count == passes);
            if (!strcmp(what, "original")) assert(terrain_calls == passes);
            else if (!strcmp(what, "foreign")) assert(terrain_calls == 3 + 1 + 1);
            else assert(terrain_calls == (unsigned)(grounds * 4));
        }
        if (memcmp(kept, seen, passes * sizeof *kept)) { printf("FAIL: a pass left another state, size %d\n%s", s, last_log); return 1; }
        assert(!memcmp(left, after, sizeof left));
        for (uint32_t at = 0; at < 2; ++at) assert(!MEM8(WORLD + 0x80));
    }
    printf("PASS %s\n%s", what, last_log);
    return 0;
}
'''


def body(address, edition):
    name = f"sub_{address:08X}"
    for path in sorted((ROOT / "generated" / edition / "game-x86").glob("game_*.c")):
        text = path.read_text()
        start = text.find("void " + name + "(void) {")
        if start >= 0:
            return text[start:text.index("\n}", start) + 2] + "\n"
    raise AssertionError(name)


class UndoSnapshotTerrainTest(unittest.TestCase):
    def build(self, edition, source=None, name=""):
        out = HERE / (edition + name)
        (out / "data").mkdir(parents=True, exist_ok=True)
        terrain, vtable, writer, strings, begin, end, reading, cell, helpers = EDITIONS[edition]
        roots = (terrain, writer, strings, begin, end, reading, *helpers)
        bodies = "".join(body(address, edition) for address in roots)
        known = {f"sub_{address:08X}" for address in roots}
        others = sorted(set(re.findall(r"\bsub_[0-9A-F]{8}\b", bodies)) - known)
        names = dict(TERRAIN=terrain, WRITER=writer, STRINGS=strings, BEGIN=begin, END=end, READING=reading)
        numbers = "".join(f"#define {k} sub_{v:08X}\n#define {k}_VA 0x{v:08X}u\n" for k, v in names.items())
        numbers += f"#define VTABLE 0x{vtable:08X}u\n#define IMPORT 0x{cell:08X}u\n#define IS_HOF {int(edition == 'hof')}\n"
        header = pc_header((ROOT / "android/runtime/recomp_types.h").read_text())
        files = {
            "probe.c": HARNESS.replace("EXTRA_GLOBALS", "uint16_t g_fpu_sw, g_fpu_tw = 0xffff; void (*recomp_yield_hook)(void);"),
            "numbers.h": numbers, "host.h": HOST % edition, "recomp_types.h": header,
            "native_mode.h": (ROOT / "android/host/native_mode.h").read_text(encoding="utf-8"),
            "originals.c": '#define RECOMP_GENERATED_CODE\n#include "host.h"\nextern void unexpected(void);\n' +
                           "".join(f"void {n}(void);\n" for n in sorted(known)) +
                           "".join(f"#define {n} unexpected\n" for n in others) + bodies,
            "terrain.c": source if source is not None else SOURCE.read_text(encoding="utf-8"),
        }
        for filename, text in files.items():
            (out / filename).write_text(text, encoding="utf-8")
        env, linker = environment("x64")
        flags = [CLANG, "/nologo", "/W0", "/O2", "/std:c11", "/D_CRT_SECURE_NO_WARNINGS", "/DHOMM5_LEGACY_UI",
                 "/clang:--target=x86_64-pc-windows-msvc", "/clang:-fno-strict-aliasing", "/clang:-fwrapv"]
        if "CLOCK_MONOTONIC" not in files["host.h"]:
            (out / "host.h").write_text(files["host.h"] + "#include <time.h>\n#define CLOCK_MONOTONIC 1\nint clock_gettime(int, struct timespec *);\n", encoding="utf-8")
        for unit in ("probe", "originals", "terrain"):
            command([*flags, "/c", unit + ".c", f"/Fo{unit}.obj"], out, env)
        command([linker, "/nologo", "probe.obj", "originals.obj", "terrain.obj", "/OUT:probe.exe"], out, env)
        return out, env

    def play(self, out, env, scenario):
        for marker in ("original", "verify"):
            path = out / "data" / ("snapshot-terrain-" + marker)
            path.write_text("1") if scenario == marker else path.unlink(missing_ok=True)
        return subprocess.run([str(out / "probe.exe"), scenario], cwd=out, env=env, text=True, capture_output=True,
                              timeout=120, creationflags=subprocess.CREATE_NO_WINDOW)

    def test_lifted_terrain(self):
        for edition in EDITIONS:
            out, env = self.build(edition)
            for scenario in ("plain", "original", "two", "foreign", "change", "verify"):
                with self.subTest(edition=edition, scenario=scenario):
                    result = self.play(out, env, scenario)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    self.assertIn("PASS", result.stdout)

    def test_broken_variants_fail(self):
        source = SOURCE.read_text(encoding="utf-8")
        for name, old, new, scenario in (
                ("-length", "s->length = (uint32_t)((uint64_t)(diff + ADLER", "s->length = (uint32_t)(1u + (uint64_t)(diff + ADLER", "plain"),
                ("-edx", "g_edx = TERRAIN_CRC_SAVER;", "", "plain"),
                ("-end", "if (m->applied && !(content_same(m) && still_holds(m))) holds = 0;", "", "change")):
            with self.subTest(variant=name):
                self.assertEqual(source.count(old), 1)
                out, env = self.build("vanilla", source.replace(old, new), name)
                self.assertNotEqual(self.play(out, env, scenario).returncode, 0)


if __name__ == "__main__":
    unittest.main()
