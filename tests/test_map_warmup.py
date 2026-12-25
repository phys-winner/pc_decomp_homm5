"""The warm-up behind a map load (android/host/map_warmup_native.c): 100 or 200 pictures nobody sees.

The adapted source of every edition runs against a synthetic guest memory: the frames of the warm-up and of the window's
"draw the scene" with a camera in it, and two scenes (the floors). Checked: which calls reach the original draw method and
with what the traversal of the scene is told, that a view left out returns like the original, that any other picture
passes untouched, the marker file, the record of the maps whose warm-up has been drawn in full with the programs as they are
kept now (what is missing in it or does not belong brings every view back), and that the ground given to the traversal is that of the 100 cameras.
What the hooks may read is what the generated code publishes at the calls they stand on: its mask is taken from the code of
each edition as it is built, and every register outside it holds junk here. The frame offsets, the way to the world of a load, the cameras' step and their number are read a second time from the game images where these are present. Every
broken variant of the source must fail the same run. What the traversal does with the answers: tests/test_cull_native.py."""
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from test_static_tls import ROOT, compile_probe

sys.path.insert(0, str(ROOT / "tools"))
from code_identity import image  # noqa: E402
from editions import generated_root, protocol_root  # noqa: E402
from port_patches import adapt_host_source  # noqa: E402
from protocol_transform import ABI4, Protocol, apply_protocol  # noqa: E402

# the warm-up, the window's draw, CGameView's draw method (vtable slot 0x50), the camera less the draw's argument, the command that
# starts a new map, both floors' warm-up, the screen's controller and floors, the commands that load a save
FACTS = {
    "toe": {"warmup": 0x58CFF0, "window": 0x66CA80, "DRAW": 0xB74540, "CAMERA": 0x794, "START": 0x5A1A50, "floors": 0x592E10,
            "controller": 0x5F4, "views": 0x94},
    "vanilla": {"warmup": 0x55CD90, "window": 0x6300F0, "DRAW": 0x935C30, "CAMERA": 0x798, "START": 0x5701C0, "floors": 0x562160,
                "controller": 0x56C, "views": 0x8C},
    "hof": {"warmup": 0x573DD0, "window": 0x635760, "DRAW": 0x4814C0, "CAMERA": 0x790, "START": 0x587E90, "floors": 0x579500,
            "controller": 0x578, "views": 0x8C},
}
# the projection of a warm-up camera: width 40, height 40, depth -1000 .. 1000; test_the_games_projection runs the game's code for it
PROJECTION = [2 / 40, 0, 0, 0, 0, 2 / 40, 0, 0, 0, 0, 1 / 2000, 1000 / 2000, 0, 0, 0, 1]

HOST = r"""
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define __builtin_expect(value, expected) (value)
#define __attribute__(list)
#define unlink remove
static int posix_rename(const char *from, const char *to) { remove(to); return rename(from, to); }
#define rename posix_rename
typedef void (*void_fn)(void);
extern uint8_t guest[];
extern uint32_t g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi;
#define MEM32(a) (*(uint32_t *)(guest + (uint32_t)(a)))
#define MEMF(a)  (*(float *)(guest + (uint32_t)(a)))
#define MEM8(a)  (guest[(uint32_t)(a)])
void void_log(const char *format, ...);
void void_dispatch_add(uint32_t va, void_fn fn);
void_fn void_dispatch_find(uint32_t va);
uint64_t void_monotonic_ns(void);
/* the machine: the registers and what stands for flags and x87 */
extern uint32_t g_flag_k, g_fp_top;
typedef struct { uint32_t word[10]; } void_regs;
void void_regs_save(void_regs *r);
void void_regs_load(const void_regs *r);
"""
MODE = r"""
#pragma once
typedef int void_native_mode_cache;
#define VOID_NATIVE_MODE_CACHE_INIT (-1)
int void_native_mode_get(void_native_mode_cache *cache, const char *name, const char *format);
"""
OTHERS = {"perf_diag.h": "const char *void_build_id(void);\n", "unistd.h": "",
          "session_log.h": "#include <stddef.h>\nint void_session_map_line(uint32_t world, char *out, size_t cap);\n"
          "uint32_t void_session_drawn_world(uint32_t scene);\n"}

HARNESS = r"""
#include "host.h"
#include "native_mode.h"
#include <math.h>
#include <stdarg.h>
uint8_t guest[0x20000];
uint32_t g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi, g_flag_k, g_fp_top;
static uint32_t *const parts[10] = { &g_eax, &g_ecx, &g_edx, &g_ebx, &g_esp, &g_ebp, &g_esi, &g_edi, &g_flag_k, &g_fp_top };
static uint32_t handed_over[10];
void void_regs_save(void_regs *r) { for (int i = 0; i < 10; ++i) r->word[i] = *parts[i]; }
void void_regs_load(const void_regs *r) { for (int i = 0; i < 10; ++i) *parts[i] = r->word[i]; }
static int failures, logs, marker = MARKER, marker_reads, asked; static char last[512];
static uint64_t fake_clock = 5000000000u;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); ++failures; } } while (0)
void void_log(const char *format, ...) { va_list a; va_start(a, format); vsnprintf(last, sizeof last, format, a); va_end(a); ++logs; }
uint64_t void_monotonic_ns(void) { return fake_clock; }
int void_native_mode_get(void_native_mode_cache *cache, const char *name, const char *format)
{
    if (*cache < 0) { *cache = !strcmp(name, "map-warmup-original") ? marker : 0; void_log(format, *cache); ++marker_reads; }
    return *cache;
}
static void_fn table_draw, table_start;
void_fn void_dispatch_find(uint32_t va) { return va == DRAW ? table_draw : va == START ? table_start : NULL; }
void void_dispatch_add(uint32_t va, void_fn fn)
{
    CHECK(va == DRAW || va == START, "hook at %08X", va);
    if (va == DRAW) table_draw = fn; else table_start = fn;
}
/* a dispatched call: the registers of the mask are handed over, the others hold what some earlier code has left there */
static void at_call(uint32_t ecx, uint32_t esp)
{
    const uint32_t handed[8] = { 0xA0, ecx, 0xD0, 0xB0, esp, 0xE0E0, 0x51, 0xD1 };
    for (int i = 0; i < 8; ++i) *parts[i] = PUBLISHED >> i & 1 ? handed[i] : 0x1EAC0u + 4u * i;
    g_flag_k = 7; g_fp_top = 5;
    for (int i = 0; i < 10; ++i) handed_over[i] = *parts[i];
}
static void same_machine(const char *who)
{
    for (int i = 0; i < 10; ++i) CHECK(*parts[i] == handed_over[i], "%s gets another machine: %d is %X, not %X", who, i, *parts[i], handed_over[i]);
}

#include "map_warmup_adapted.c"

/* what the renderer keeps, the engine's build and the map with its settings */
static const char *folder = ".", *build = "0123abcd", *map = "maps/scenario/c2m4 176x176x2 1f3c09aa";
static uint64_t driver = 0x1122334455667788u, kept = 28;
static uint32_t world = 0xE0E0; static int building;
const char *h5r_programs_kept(uint64_t *mark, uint64_t *amount) { ++asked; if (folder) { *mark = driver; *amount = kept; } return folder; }
const char *void_build_id(void) { return build; }
int void_session_map_line(uint32_t of, char *out, size_t cap)
{
    CHECK(of == world, "the world %08X", of);
    for (int i = 0; i < 10; ++i) *parts[i] = 0x1EA40u + 4u * i;                /* the engine's getter for the settings has run */
    if (of && map) snprintf(out, cap, "%s", map);
    return of && map;
}

#define STACK    0x10000u
#define ARGUMENT 0x10100u
#define UNDERGROUND 0x1000u
#define SURFACE     0x2000u
#define COMMAND     0x3000u
/* the screen of a save is in the list of screens, that of a new map is not */
uint32_t void_session_drawn_world(uint32_t scene) { CHECK(scene == SURFACE || scene == UNDERGROUND, "scene %08X", scene); return building ? 0 : world; }
enum { NONE = -1 };
static int calls, told; static uint32_t drawn;
static void original(void)
{
    ++calls; told = void_map_warmup_on; drawn = g_ecx; same_machine("the draw method");
    CHECK(MEM32(g_esp + 4) == ARGUMENT, "argument");
    g_eax = 0xE0; g_ecx = 0xC1; g_edx = 0xD1; g_esp += 8; fake_clock += 1000000;
}

static void camera(uint32_t at)
{
    static const float projection[16] = { PROJECTION };
    memset(guest + at, 0, 0x404);
    memcpy(guest + at, projection, sizeof projection); MEM32(at + 0x400) = 2;
}
static void warm(void) { camera(ARGUMENT + CAMERA); MEM32(ARGUMENT) = ARGUMENT + CAMERA; }

/* one call of the draw method; what the traversal was told, or NONE when the original did not run */
static int view(uint32_t scene)
{
    static uint8_t before[sizeof guest];
    int n = calls, m;
    MEM32(STACK) = 0x00401234u; MEM32(STACK + 4) = ARGUMENT;
    at_call(scene, STACK);
    const uint32_t kept_registers[4] = { g_ebx, g_ebp, g_esi, g_edi };
    memcpy(before, guest, sizeof guest);
    void_map_warmup_on = 0;
    void_dispatch_find(DRAW)();
    m = calls == n ? NONE : told;
    CHECK(calls - n <= 1, "the original ran %d times", calls - n);
    CHECK(calls == n || drawn == scene, "another object");
    CHECK(g_esp == STACK + 8 && g_ebx == kept_registers[0] && g_ebp == kept_registers[1] && g_esi == kept_registers[2] && g_edi == kept_registers[3], "registers");
    CHECK(!memcmp(before, guest, sizeof guest), "guest memory written");
    CHECK(!void_map_warmup_on, "the traversal is still told of a warm-up");
    return m;
}

static int every;          /* the views expected to be drawn: all of them */
static uint64_t pause;     /* before each floor */
static void warmup(int floors)
{
    static const uint32_t scene[2] = { UNDERGROUND, SURFACE };
    int first = calls;
    for (int f = 2 - floors; f < 2; ++f) {
        fake_clock += pause;
        for (int i = 0; i < 100; ++i) {
            int m = view(scene[f]);
            fake_clock += 100000;
            CHECK(m == (MARKER || every ? 0 : i ? NONE : 3), "view %d of floor %d: %d", i, f, m);
        }
    }
    CHECK(calls - first == (MARKER || every ? 100 * floors : floors), "%d pictures", calls - first);
}

/* the command of a new map: its warm-up lies inside, and its member is the world */
static int floors_inside;
static void build_map(void)
{
    const uint32_t esp = g_esp;
    CHECK(g_ecx == COMMAND, "the command %08X", g_ecx); same_machine("the command");
    building = 1; warmup(floors_inside); building = 0;
    MEM32(COMMAND + 0x10) = 0x1BADu; g_esp = esp + 4; g_ecx = 0xC2;
}
static void new_map(int floors)
{
    floors_inside = floors; MEM32(COMMAND + 0x10) = world; MEM32(COMMAND + 0xC) = 0x1BA0u;
    at_call(COMMAND, STACK + 0x40);
    void_dispatch_find(START)();
    CHECK(g_esp == STACK + 0x44 && g_ecx == 0xC2, "the command's return");
}

#include <direct.h>
/* a load of the map as a save or anew by turns, and the map after it: all views or one per floor, and what the log says of it */
static void load(int all, const char *text, int line)
{
    static int turn;
    int before = failures;
    (void)text;
    fake_clock += 3000000000u; warm(); every = all; if (++turn & 1) new_map(2); else warmup(2); every = 0;
    MEM32(ARGUMENT) = 0x8000; view(SURFACE);
    CHECK(MARKER ? strstr(last, "(original)") != NULL : text ? strstr(last, text) != NULL : !strchr(last, '('), "%s", last);
    if (failures != before) printf("  in the load of line %d\n", line);
}
#define ALL(text) load(1, text, __LINE__)
#define ONE() load(0, NULL, __LINE__)
#define FIRST "(every view: first time"
static int lines(void)
{
    static char text[1 << 17];
    FILE *f = fopen("map-warmup.txt", "rb");
    int n = 0;
    if (!f) return -1;
    size_t length = fread(text, 1, sizeof text, f);
    fclose(f);
    for (size_t i = 0; i < length; ++i) n += text[i] == '\n';
    return n;
}
static void put(const char *text) { FILE *f = fopen("map-warmup.txt", "wb"); fputs(text, f); fclose(f); }
static void put_kept(const char *head, const char *rest) { char text[1024]; snprintf(text, sizeof text, "%s%s", head, rest); put(text); }

int main(int count, char **names)
{
    char *const end = count ? strrchr(names[0], '\\') : NULL;
    if (end) { *end = 0; if (_chdir(names[0])) return 2; }
    static const struct { int at; float value; } wrong[] = { {0, 0.04f}, {5, 0.06f}, {10, 0.001f}, {11, 0.4f}, {15, 0.0f} };
    int reads;
    void_map_warmup_init();
    CHECK(!table_draw && !table_start && !logs, "hooked without an original");
    table_draw = original; table_start = build_map;
    void_map_warmup_init();
    CHECK(table_draw != original && table_start != build_map, "not hooked");

    /* pictures of the game: the camera elsewhere, or another projection in the same place */
    warm(); MEM32(ARGUMENT) = 0x8000; memcpy(guest + 0x8000, guest + ARGUMENT + CAMERA, 0x404);
    for (int i = 0; i < 3; ++i) CHECK(view(SURFACE) == 0, "a camera elsewhere");
    for (int i = 0; i < 5; ++i) {
        warm(); MEMF(ARGUMENT + CAMERA + wrong[i].at * 4) = wrong[i].value;
        CHECK(view(SURFACE) == 0, "projection %d", i);
    }
    CHECK(!logs && !marker_reads && !asked, "%d lines for ordinary pictures", logs);

    /* the record of maps: the first load of a map draws every view, the next ones do not */
    remove("map-warmup.txt");
    ALL(FIRST); CHECK(lines() == 2, "%d lines", lines()); ONE(); ONE();
    if (!MARKER) {
        const char *const good = "map-warmup 1 0123abcd 1122334455667788 ", *const c2m4 = map;
        char other[64];
        map = "maps/scenario/c2m4 176x176x2 1f3c09ab"; ALL(FIRST); ONE();                    /* other settings of the picture */
        map = "maps/scenario/c2m 176x176x2 1f3c09aa"; ALL(FIRST); ONE();                     /* a name that is part of another */
        CHECK(lines() == 4, "%d lines", lines()); map = c2m4; ONE();
        kept = 27; ALL(FIRST); CHECK(lines() == 2, "%d lines after a loss", lines()); ONE(); /* a program is gone: no map counts */
        kept = 33; ONE(); kept = 32; ALL(FIRST); ONE();                                      /* what came later is watched as well */
        driver ^= 1; ALL(FIRST); ONE(); driver ^= 1; ALL(FIRST); ONE();
        build = "0123abce"; ALL(FIRST); ONE(); build = "0123abcd"; ALL(FIRST); ONE();
        folder = NULL; ALL("(every view: programs are not kept)"); folder = "."; ONE();
        folder = "no/such/folder"; ALL(FIRST); ALL(FIRST); folder = ".";
        map = NULL; ALL("(every view: which map is not known)"); ALL("(every view: which map is not known)"); map = c2m4; ONE(); ONE();
        { const uint32_t known = world; world = 0; ALL("which map is not known"); ALL("which map is not known"); world = known; } ONE(); ONE(); CHECK(lines() == 2, "%d lines", lines());
        /* seconds between the floors do not make two loads of one */
        remove("map-warmup.txt"); pause = 9000000000u; reads = marker_reads; ALL(FIRST); CHECK(marker_reads == reads + 1 && strstr(last, "200 views of 2 scenes"), "%s", last); ONE(); pause = 0;
        remove("map-warmup.txt"); warm(); for (int i = 0; i < 100; ++i) view(UNDERGROUND);
        fake_clock += 9000000000u; CHECK(view(SURFACE) == 0 && lines() == -1, "a record after one floor of two");
        MEM32(ARGUMENT) = 0x8000; view(SURFACE); CHECK(lines() == -1, "a record of one floor of two and a bit"); ALL(FIRST); ONE();
        /* a warm-up that was broken off is not a full one */
        remove("map-warmup.txt"); fake_clock += 3000000000u; warm();
        for (int i = 0; i < 150; ++i) view(i < 100 ? UNDERGROUND : SURFACE);
        MEM32(ARGUMENT) = 0x8000; view(SURFACE); CHECK(lines() == -1, "a record after half a warm-up"); ALL(FIRST); ONE();
        /* a loss during a short warm-up is not forgotten */
        fake_clock += 3000000000u; warm(); every = 0; warmup(2); kept = 20; MEM32(ARGUMENT) = 0x8000; view(SURFACE); ALL(FIRST); ONE();
        /* whatever else lies there */
        put(""); ALL(FIRST); put("\n\n\n"); ALL(FIRST); put("map-warmup"); ALL(FIRST);
        put_kept(good, "20\nmaps/scenario/c2m4 176x176x2 1f3c09aa"); ALL(FIRST);              /* cut off */
        put_kept(good, "20\nmaps/scenario/c2m4 176x176x2 1f3c09aa\n"); ONE();
        put_kept(good, "\nmaps/scenario/c2m4 176x176x2 1f3c09aa\n"); ALL(FIRST);
        put_kept(good, "20\nmaps/scenario/c2m4 176x176x2 1f3c09a\n"); ALL(FIRST);
        put_kept(good, "20 \nmaps/scenario/c2m4 176x176x2 1f3c09aa\n"); ALL(FIRST);
        put_kept("map-warmup 2 0123abcd 1122334455667788 ", "20\nmaps/scenario/c2m4 176x176x2 1f3c09aa\n"); ALL(FIRST);
        /* many maps: the last 256, one of them loaded again stays */
        map = other;
        for (int i = 0; i < 300; ++i) { snprintf(other, sizeof other, "map %d 96x96x1 0", i); every = 1; fake_clock += 3000000000u; warm(); warmup(1); MEM32(ARGUMENT) = 0x8000; view(SURFACE); }
        every = 0; CHECK(lines() == 257, "%d lines of 300 maps", lines());
        strcpy(other, "map 299 96x96x1 0"); ONE(); strcpy(other, "map 44 96x96x1 0"); ONE(); strcpy(other, "map 43 96x96x1 0"); ALL(FIRST);
        map = c2m4; ALL(FIRST);
    }
    marker_reads = 0;

    /* a load with two floors, the map, a load with one, another right behind it without a picture between them */
    warm(); warmup(2); reads = marker_reads; CHECK(reads == 1, "%d marker reads", reads);
    MEM32(ARGUMENT) = 0x8000; logs = 0; CHECK(view(SURFACE) == 0 && logs == 1, "the map after the warm-up");
    CHECK(strstr(last, "200 views of 2 scenes"), "%s", last);
    warm(); warmup(1); CHECK(marker_reads == reads + 1, "the marker is read per warm-up");
    warmup(1); CHECK(marker_reads == reads + 2, "a second warm-up right behind it");
    warmup(1); for (int i = 0; i < 50; ++i) view(UNDERGROUND);
    CHECK(marker_reads == reads + 3, "a floor of the same world"); world ^= 0x100; for (int i = 0; i < 50; ++i) view(SURFACE);
    CHECK(marker_reads == reads + 4, "a floor that was there"); MEM32(ARGUMENT) = 0x8000; view(SURFACE);
    warm(); for (int i = 0; i < 50; ++i) view(UNDERGROUND);
    world ^= 0x100; for (int i = 0; i < 50; ++i) view(SURFACE);
    CHECK(marker_reads == reads + 6, "a floor of another world");
    /* a new map right behind a load that no picture has ended, another right behind that, then a save */
    warm(); new_map(1); CHECK(marker_reads == reads + 7 && strstr(last, "100 views of 1 scenes"), "a new map: %s", last);
    logs = 0; new_map(2); CHECK(marker_reads == reads + 8 && strstr(last, "200 views of 2 scenes"), "another: %s", last);
    warmup(1); CHECK(marker_reads == reads + 9, "a save behind it");
    MEM32(ARGUMENT) = 0x8000; view(SURFACE);

    /* the ground: a sphere counts when a camera at 0, 40 .. 360 sees it, 20 units to each side, whatever its height */
    {
        float m[16], p[32][4]; int n = void_map_warmup_ground(m, p);
        CHECK(n == 4, "%d planes", n);
        for (int i = 0; i < 16; ++i) CHECK(m[i] == (i % 5 ? 0.0f : 1.0f), "matrix %d", i);
        for (int x = -100; x <= 480; x += 5) for (int y = -100; y <= 480; y += 5) for (int r = 1; r <= 33; r += 16) {
            int inside = 1, seen_by_one = 0;
            for (int k = 0; k < n; ++k) if (p[k][0] * x + p[k][1] * y + p[k][2] * 7 + p[k][3] < -(float)r) inside = 0;
            for (int i = 0; i < 10 && !seen_by_one; ++i) for (int j = 0; j < 10; ++j)
                if (abs(x - i * 40) <= 20 + r && abs(y - j * 40) <= 20 + r) { seen_by_one = 1; break; }
            CHECK(inside == seen_by_one, "%d %d radius %d", x, y, r);
        }
    }
    printf("%d failures\n", failures);
    return failures != 0;
}
"""

VULKAN = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int VkResult; enum { VK_SUCCESS };
static struct { int dev, pcache, pipe_count; char cache_dir[64]; struct { uint32_t driverVersion, deviceID; uint8_t pipelineCacheUUID[16]; } props; } V = { 1, 1, 0, "vulkan", { 7, 9, "0123456789abcde" } };
static size_t blob = 32; static VkResult result;
static VkResult vkGetPipelineCacheData(int dev, int cache, size_t *size, void *data) { assert(dev && cache && !data); *size = blob; return result; }
/*SOURCE*/
static int kept(uint64_t *driver) { uint64_t amount = 0; const char *folder = h5r_vk_programs_kept(driver, &amount); assert(!folder || folder == V.cache_dir); return folder ? (int)amount : -1; }
int main(void)
{
    uint64_t driver, other;
    assert(kept(&driver) == 32);                                 /* nothing built, nothing kept */
    V.pipe_count = 30; assert(kept(&other) == -1);               /* a header only */
    blob = 40000; assert(kept(&other) == 40000 && other == driver);
    ++V.props.driverVersion; assert(kept(&other) == 40000 && other != driver); --V.props.driverVersion;
    ++V.props.deviceID; assert(kept(&other) == 40000 && other != driver); --V.props.deviceID;
    ++V.props.pipelineCacheUUID[12]; assert(kept(&other) == 40000 && other != driver); --V.props.pipelineCacheUUID[12];
    result = -1; assert(kept(&other) == -1); result = VK_SUCCESS;
    V.pcache = 0; assert(kept(&other) == -1); V.pcache = 1;
    *V.cache_dir = 0; assert(kept(&other) == -1);
    puts("0 failures");
    return 0;
}
"""

BROKEN = {
    "the projection is not looked at": ("return near_to(MEMF(camera), 0.05f, 1e-6f) && near_to(MEMF(camera + 0x14u), 0.05f, 1e-6f)", "return 1 || near_to(MEMF(camera), 0.05f, 1e-6f)"),
    "the place is not looked at": ("if (camera != argument + camera_at) return 0;", ""),
    "one floor only": ("run.scene[i] == scene", "run.scene[i] == scene || run.scene[i]"),
    "every view is drawn": ("if (first || run.original) {", "if (first || 1) {"),
    "the argument stays on the stack": ("g_esp += 8u;", "g_esp += 4u;"),
    "the traversal is not told": ("void_map_warmup_on = run.original ? 0 : 3;", "void_map_warmup_on = 0;"),
    "the traversal is told for ever": ("        next_draw();\n        void_map_warmup_on = 0;\n", "        next_draw();\n"),
    "the warm-up never ends": ("if (__builtin_expect(run.views != 0, 0)) finish();", ""),
    "a second load is taken for the first": ("if (!run.views || another_load(g_ecx)) begin", "if (!run.views) begin"),
    "the machine is not given back": ("    void_regs_load(&machine);\n", ""),
    "the machine is kept too late": ("    void_regs_save(&machine);\n    if (run.views) finish();\n    run.world = world_of_load(scene);\n    run.why = reason(run.world);\n",
                                     "    if (run.views) finish();\n    run.world = world_of_load(scene);\n    run.why = reason(run.world);\n    void_regs_save(&machine);\n"),
    "the original's register, not published": ("return command ? MEM32(command + 0x10u) :", "return command ? g_ebp :"),
    "the same for a save": (": void_session_drawn_world(scene); }", ": g_ebp + 0u * scene; }"),
    "the list of screens for a new map": ("return command ? MEM32(command + 0x10u) : ", "return "),
    "another member of the command": ("command + 0x10u", "command + 0xCu"),
    "the command stays": ("    command = outer;\n", "    (void)outer;\n"),
    "a new map behind a load": ("    if (run.views) finish();\n    command = g_ecx;", "    command = g_ecx;"),
    "a new map waits for a picture": ("    command = outer;\n    if (run.views) finish();", "    command = outer;"),
    "the record is not asked": ("return record_has() ? NULL : ", "return 1 || record_has() ? NULL : "),
    "nothing is recorded": ("run.views == VIEWS * run.scenes) record_write();", "run.views == VIEWS * run.scenes) record_place();"),
    "another world is the same load": (": world_of_load(scene) != run.world;", ": 0;"),
    "a floor comes twice": (" || run.here == VIEWS :", " :"),
    "half a warm-up is recorded": (" && run.views == VIEWS * run.scenes) record_write", ") record_write"),
    "a loss does not matter": (" && *kept <= record.kept ? end", " ? end"),
    "a loss is forgotten": ("(!at || kept == record.kept)", "(at && kept == record.kept)"),
    "a gain is not noted": ("(!at || kept == record.kept)", "1"),
    "another driver or build": ("if (!all || strncmp(all, record.head, head)) return NULL;", "if (!all || strncmp(all, record.head, 13)) return NULL;"),
    "part of a name": ("return length == strlen(record.map) && !memcmp", "return !memcmp"),
    "a line cut off": ("const char *const end = **at ? strchr(*at + 1, '\\n') : NULL;", "const char *const end = **at && (*at)[1] ? strchr(*at + 1, '\\n') ? strchr(*at + 1, '\\n') : *at + strlen(*at) : NULL;"),
    "no end of the record": ("maps < RECORD_MAPS && record_next", "record_next"),
    "the other maps are lost": ("for (int maps = 1; good", "for (int maps = RECORD_MAPS; good"),
    "a folder that is not there": ("    if (!folder || (size_t)", "    if ((size_t)"),
    "the last row is missing": ("{-1, 0, 0, 380}", "{-1, 0, 0, 340}"),
}


def adapted(edition):
    out = Path(tempfile.mkdtemp(prefix="map-warmup-" + edition + "-"))
    try:
        source, _ = adapt_host_source(ROOT / "android/host/map_warmup_native.c", out, edition)
        return source.read_text(encoding="utf-8")
    finally:
        shutil.rmtree(out, ignore_errors=True)


def run(edition, source, marker=0, name="map-warmup"):
    prefix = "".join("#define %s 0x%Xu\n" % (name, FACTS[edition][name]) for name in ("DRAW", "CAMERA", "START"))
    prefix += "#define PUBLISHED 0x%02Xu\n" % ABI4                              # test_what_is_published
    prefix += '#define HOMM5_EDITION "%s"\n#define MARKER %d\n' % (edition, marker)
    prefix += "#define PROJECTION %s\n" % ", ".join("%.9gf" % x if x % 1 else "%.1ff" % x for x in PROJECTION)
    if edition != "toe":
        prefix += "#define HOMM5_LEGACY_UI 1\n"
    compile_probe("%s-%s" % (name, edition), prefix + HARNESS,
                  {**OTHERS, "host.h": HOST, "native_mode.h": MODE, "map_warmup_adapted.c": source,
                   "map_warmup_native.h": (ROOT / "android/host/map_warmup_native.h").read_text(encoding="utf-8")}, extra_flags=("/I.",))


class MapWarmupTest(unittest.TestCase):
    def test_every_edition(self):
        for edition in FACTS:
            for marker in (0, 1):
                with self.subTest(edition=edition, marker=marker):
                    run(edition, adapted(edition), marker)

    def test_broken_variants_fail(self):
        good = adapted("toe")
        for label, (before, after) in BROKEN.items():
            with self.subTest(broken=label):
                self.assertEqual(good.count(before), 1, label)
                with self.assertRaises((AssertionError, subprocess.TimeoutExpired)) as caught:   # a table without end
                    run("toe", good.replace(before, after), 0, "map-warmup-broken")
                self.assertRegex(str(caught.exception), r"(?m)^FAIL \d+: |timed out", label)

    def test_what_is_published(self):
        """The hooks stand on dispatched calls; the generated code hands over ABI4 there, the mask of the harness."""
        for edition, facts in FACTS.items():
            with self.subTest(edition=edition):
                folder = generated_root(edition) / "game-x86"
                try:
                    protocol = Protocol(protocol_root(edition) / "summary.json", edition=edition)
                    head = "\nvoid sub_%08X(void) {" % facts["window"]
                    text = next(t for t in (p.read_text(encoding="latin-1") for p in sorted(folder.glob("game_*.c"))) if head in t)
                except (OSError, StopIteration):
                    self.skipTest("no generated code")
                first = text.index(head) + 1
                body = text[first:text.index("\n}\n", first) + 3]
                built = apply_protocol(body.encode("latin-1"), protocol, "game").decode("latin-1")
                draws = re.findall(r"RECOMP_ICALL(_P)?\(MEM32\(e.x \+ 0x50\)(?:, (0x[0-9A-F]+)u)?", built)
                self.assertEqual([(p, int(mask, 16)) for p, mask in draws], [("_P", ABI4)] * 3)
                self.assertEqual(ABI4, 0x17)                                             # EAX ECX EDX ESP

    def test_the_world_of_a_load(self):
        """The command that starts a new map is reached through its vtable only, and what it holds is the world of the screen it makes."""
        import capstone
        decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        session = (ROOT / "android/host/session_log.c").read_text(encoding="utf-8")
        for edition, facts in FACTS.items():
            with self.subTest(edition=edition):
                try:
                    game = image(edition)
                except (FileNotFoundError, OSError):
                    self.skipTest("no game image")
                memory = bytes(game.memory)
                def callers(target):
                    return [game.base + m.start() for m in re.finditer(b"[\xe8\xe9]", memory[:-4])
                            if m.start() + 5 + struct.unpack_from("<i", memory, m.start() + 1)[0] == target - game.base]
                self.assertEqual(callers(facts["START"]), [])
                self.assertEqual(memory.count(struct.pack("<I", facts["START"])), 1)     # its vtable
                self.assertEqual([hex(a) for a in callers(facts["warmup"]) if not facts["floors"] <= a < facts["floors"] + 0x70], [])
                self.assertEqual(len(callers(facts["warmup"])), 2)
                loads = callers(facts["floors"])
                self.assertEqual(len(loads), 3)                                          # a new map, and two that load a save
                self.assertTrue(facts["START"] < loads[0] < facts["START"] + 0x120)
                code = [(i.address, i.mnemonic, i.op_str.replace("dword ptr ", ""))
                        for i in decoder.disasm(memory[facts["START"] - game.base:loads[0] - game.base], facts["START"])]
                text = [m + " " + a for _, m, a in code]
                calls = [k for k, t in enumerate(text) if t.startswith("call 0x")]
                self.assertIn("mov esi, ecx", text[:6])
                self.assertFalse([t for t in text[6:] if re.match(r"(mov|lea|xor|pop|add) esi\b", t)])
                fill = calls[3]
                self.assertEqual(text[fill - 1], "mov ecx, edi")                         # the new screen
                pushes = [k for k in range(fill) if text[k].startswith("push")]
                third = text[pushes[-3]].split()[1]                                      # the third argument: the controller's maker gets it as the world
                self.assertEqual(next(t for t in reversed(text[:pushes[-3]]) if t.startswith("mov %s, " % third)), "mov %s, [esi + 0x10]" % third)
                # a save: the floors where session_log.c looks for them
                table = {"toe": "engine", "vanilla": "engine_vanilla", "hof": "engine_hof"}[edition]
                self.assertRegex(session, r"engine_t %s = \{[^}]*, 0x%X \};" % (table, facts["views"]))
                start = facts["window"] - game.base
                window = [i.op_str for i in decoder.disasm(memory[start:start + 0x40], facts["window"])]
                self.assertIn("eax, dword ptr [ebp + 0x%x]" % (facts["views"] + 0x20), window)
                self.assertIn("edx, dword ptr [ebp + 0x%x]" % facts["views"], window)

    def test_the_games_frames(self):
        """The offset of the camera and the cameras themselves, from the code of the warm-up and of the window's draw."""
        import capstone
        decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        for edition, facts in FACTS.items():
            with self.subTest(edition=edition):
                try:
                    game = image(edition)
                except (FileNotFoundError, OSError):
                    self.skipTest("no game image")
                code = {}
                for name in ("warmup", "window"):
                    size = game.sizes[facts[name]]
                    code[name] = [(i.address, i.mnemonic, i.op_str.replace("dword ptr ", ""))
                                  for i in decoder.disasm(bytes(game.read(facts[name], size)), facts[name])]
                window, warmup = code["window"], code["warmup"]
                locals_ = int(window[0][2].split(", ")[1], 16)
                self.assertEqual(window[0][1], "sub")
                self.assertEqual(sum(m == "push" and a in ("ebx", "ebp", "esi", "edi") for _, m, a in window[:30]), 4)
                # the object of both is the CAdventureScreen; its controller where session_log.c looks for it
                self.assertEqual(window[3][1:], ("mov", "ebp, ecx"))
                self.assertEqual([m for _, m, a in window[4:] if a.split(",")[0] == "ebp" and m not in ("push", "cmp", "test")], ["pop"])
                self.assertEqual([(m, a) for _, m, a in warmup if a.split(",")[0] == "esi" and m != "push"], [("mov", "esi, ecx"), ("pop", "esi")])
                self.assertIn(("mov", "ecx, [esi + 0x%x]" % facts["controller"]), [(m, a) for _, m, a in warmup])
                self.assertEqual(window[-1][1:], ("ret", "0x20"))                    # eight arguments
                draws = [k for k, (_, m, a) in enumerate(window) if m == "call" and re.fullmatch(r"\[e.x \+ 0x50\]", a)]
                argument = {re.fullmatch(r"e.x, \[esp \+ (0x[0-9a-f]+)\]", window[k - 2][2])[1] for k in draws[-2:]}
                self.assertEqual({window[k - 2][1] for k in draws[-2:]}, {"lea"})
                self.assertEqual(len(argument), 1)
                last_argument = locals_ + 16 + 4 + 7 * 4                             # below it the window's own frame
                call = next(k for k, (_, m, a) in enumerate(warmup) if m == "call" and a == hex(facts["window"]))
                pushes = [k for k in range(call) if warmup[k][1] == "push"][-8:]
                camera = re.fullmatch(r"edx, \[esp \+ (0x[0-9a-f]+)\]", warmup[pushes[0] - 1][2])
                self.assertEqual((warmup[pushes[0] - 1][1], warmup[pushes[0]][2]), ("lea", "edx"))
                self.assertEqual(last_argument + 4 + int(camera[1], 16) - int(argument.pop(), 16), facts["CAMERA"])
                text = [m + " " + a for _, m, a in warmup]
                self.assertEqual([t for t in text if t.startswith("cmp") and t.endswith("0xa")], ["cmp edi, 0xa", "cmp ebp, 0xa"])
                self.assertEqual(text.count("push 0x42200000"), 2)                   # 40 units each way
                self.assertIn("push 0x447a0000", text)                               # depth 1000
                self.assertIn("push 0xc47a0000", text)
                steps = {int(re.search(r"\[(0x[0-9a-f]+)\]", t)[1], 16) for t in text if t.startswith("fmul") and "[0x" in t}
                self.assertEqual({struct.unpack("<f", bytes(game.read(a, 4)))[0] for a in steps}, {40.0})

    def test_the_games_projection(self):
        """The game's own code builds the projection of the warm-up's cameras (its image under Unicorn): the one of the probe."""
        import capstone
        import unicorn
        from unicorn import x86_const as x86
        decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        for edition, facts in FACTS.items():
            with self.subTest(edition=edition):
                try:
                    game = image(edition)
                except (FileNotFoundError, OSError):
                    self.skipTest("no game image")
                code = list(decoder.disasm(bytes(game.read(facts["warmup"], game.sizes[facts["warmup"]])), facts["warmup"]))
                last = max(k for k, i in enumerate(code) if i.mnemonic == "push" and i.op_str == "0x42200000")
                build = int(next(i for i in code[last:] if i.mnemonic == "call").op_str, 16)
                machine = unicorn.Uc(unicorn.UC_ARCH_X86, unicorn.UC_MODE_32)
                size = len(game.memory) + 0xFFF & ~0xFFF
                machine.mem_map(game.base, size)
                machine.mem_write(game.base, bytes(game.memory))
                stack, camera, stop = 0x20000000, 0x20100000, 0x20200000
                machine.mem_map(stack, 0x201000)
                machine.mem_write(stack + 0x8000, struct.pack("<I4f", stop, 40.0, 40.0, -1000.0, 1000.0))
                machine.reg_write(x86.UC_X86_REG_ESP, stack + 0x8000)
                machine.reg_write(x86.UC_X86_REG_ECX, camera)
                machine.reg_write(x86.UC_X86_REG_FPCW, 0x0C7F)
                machine.emu_start(build, stop, count=100000)
                self.assertEqual(machine.reg_read(x86.UC_X86_REG_EIP), stop)
                built = struct.unpack("<16f", bytes(machine.mem_read(camera, 64)))
                for k, (a, b) in enumerate(zip(built, PROJECTION)):
                    self.assertAlmostEqual(a, b, delta=1e-9 + abs(b) * 1e-6, msg="element %d" % k)

    def test_pipelines_kept(self):
        """The Vulkan side: a pipeline cache counts by its size, and not when it has no room for the pipelines."""
        source = (ROOT / "android/render/h5r_vulkan.c").read_text(encoding="utf-8")
        first = source.index("const char *h5r_vk_programs_kept(")
        compile_probe("map-warmup-pipelines", VULKAN.replace("/*SOURCE*/", source[first:source.index("\n}\n", first) + 3]), {})

    def test_start_calls_it(self):
        main = (ROOT / "android/host/main.c").read_text(encoding="utf-8")
        calls = re.findall(r"^    (?:if \(!)?(void_files_init|void_map_warmup_init|void_modules_init)\(", main, re.M)
        self.assertEqual(calls, ["void_files_init", "void_map_warmup_init", "void_modules_init"])


if __name__ == "__main__":
    unittest.main()
