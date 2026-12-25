"""A tooltip's unchanged text is not laid out again (android/host/first_open_tooltip.c).

The adapted source of every edition runs against a model of the game's functions in a synthetic guest memory: the value stored
in the text, the fitting of the window (greatest width, needed width, once more) and the layout itself. Two worlds get the same
random events - the same value, a new one, another width, margins, letters, screen, a moved or resized window, somebody else's
layout, another tooltip, a new window at an old address - one through the repair and one through the game's own functions; after
every call both must look the same. Broken variants must fail. The addresses, the offsets and the sameness of the code in the
three editions are read from the game images where these are present."""
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from test_static_tls import ROOT, compile_probe

sys.path.insert(0, str(ROOT / "tools"))
from code_identity import image  # noqa: E402
from port_patches import adapt_host_source  # noqa: E402

SOURCE = ROOT / "android/host/first_open_tooltip.c"
# CWindowTooltip's method 0x80 of the interface at 0x134, and the text view's table of the base object
FACTS = {
    "toe": {"SET_VALUE": 0x886C80, "body": 0xB97060, "STORE": 0xB29560, "FIT": 0xB96C90, "SETTINGS": 0xB970A0, "LAY_OUT": 0xB95AC0,
            "table": 0xE81BFC, "tips": 0xE4DA54, "place": 0xA4F810},
    "vanilla": {"SET_VALUE": 0x9BBC80, "body": 0xBD9D60, "STORE": 0x411030, "FIT": 0xBD9990, "SETTINGS": 0xBD9DA0, "LAY_OUT": 0xB033D0,
                "table": 0xE53260, "tips": 0xE40F64, "place": 0xA76510},
    "hof": {"SET_VALUE": 0x9FDF30, "body": 0x9FD830, "STORE": 0xB047A0, "FIT": 0x9FD460, "SETTINGS": 0x9FD8A0, "LAY_OUT": 0xB0B020,
            "table": 0xE2BCD8, "tips": 0xE1AC3C, "place": 0xBE0F90},
}

HOST = r"""
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef void (*void_fn)(void);
extern uint32_t g_eax, g_ecx, g_esp;
uint8_t *at_guest(uint32_t address);
#define MEM32(a) (*(uint32_t *)at_guest((uint32_t)(a)))
#define MEMF(a)  (*(float *)at_guest((uint32_t)(a)))
#define MEM8(a)  (*at_guest((uint32_t)(a)))
void void_dispatch_add(uint32_t va, void_fn fn);
void_fn void_dispatch_find(uint32_t va);
uint32_t void_call_guest_this(uint32_t va, uint32_t this_ptr, int nargs, const uint32_t *args);
"""
MODE = r"""
#pragma once
typedef int void_native_mode_cache;
#define VOID_NATIVE_MODE_CACHE_INIT (-1)
int void_native_mode_get(void_native_mode_cache *cache, const char *name, const char *format);
"""
HARNESS = r"""
#include "host.h"
#include "native_mode.h"
uint32_t g_eax, g_ecx, g_esp;
/* one world: tooltips, views, line lists, screen */
typedef struct { uint8_t memory[0x6000]; uint32_t screen[8]; int layouts, spare; } world;
static world worlds[2], *w; static uint32_t screen_at[8]; static int screens;
uint8_t *at_guest(uint32_t a)
{
    for (int i = 0; i < screens; ++i) if (screen_at[i] == a) return (uint8_t *)&w->screen[i];
    if (a < 0x1000u || a + 4u > sizeof w->memory) { printf("FAIL %d: address %08X\n", __LINE__, a); exit(1); }
    return w->memory + a;
}
#define TIP(i)    (0x1000u + 0x400u * (uint32_t)(i))
#define VIEW(i)   (0x2000u + 0x400u * (uint32_t)(i))
#define SHARED(o) ((o) + 0x200u)
#define LINES(i)  (0x3000u + 0x40u * (uint32_t)(i))
#define CONFIG    0x3800u
#define TABLES    0x3C00u
#define STACK     0x5800u
#define METHOD    0x00700000u                          /* the shared part of a window: base table + 8 */
#define WIDTH     0x00700100u                          /* the third method of the view's interface at 0xF8 takes an argument */
#define TEXT(i)   (VIEW(i) + 0xF8u)                    /* what the tooltip keeps */
static void_fn hook_set, hook_lay; static int native_only, marker = MARKER, marker_reads;
int void_native_mode_get(void_native_mode_cache *cache, const char *name, const char *format)
{
    (void)format; if (*cache < 0) { *cache = marker; ++marker_reads; if (strcmp(name, "tooltip-layout-original")) exit(3); } return *cache;
}
static void game_set(void); static void game_lay(void);
void_fn void_dispatch_find(uint32_t va) { return va == SET_VALUE ? game_set : va == LAY_OUT ? game_lay : NULL; }
void void_dispatch_add(uint32_t va, void_fn fn) { if (va == SET_VALUE) hook_set = fn; else if (va == LAY_OUT) hook_lay = fn; else exit(4); }
static void lay(uint32_t view) { g_ecx = view; if (native_only) game_lay(); else hook_lay(); }

/* the text into lines: a new list, never the address of the one it replaces, but that of the one before */
static void game_lay(void)
{
    const uint32_t view = g_ecx, old = MEM32(view + 0x118u), value = MEM32(view + 0x300u);
    uint32_t list = LINES(0); while (list == old || list == MEM32(VIEW(0) + 0x118u) || list == MEM32(VIEW(1) + 0x118u)) list += 0x40u;
    const float width = MEMF(SHARED(view) + 0xA4u) * MEMF(screen_at[2]) / 1024.0f, letter = MEMF(view + 0x84u) * MEMF(view + 0x88u);
    const float need = (float)(value % 97u + 5u) * letter; const int rows = width > 0 ? (int)(need / width) + 1 : 1;
    MEMF(list) = need < width ? need : width; MEMF(list + 4u) = (float)rows * letter * (float)(MEM32(view + 0x100u) % 5u + 1u); MEM32(view + 0x118u) = list; ++w->layouts;
    g_eax = 0xDEAD0001u;
}
static void place(uint32_t view, float width)
{
    const float before = MEMF(SHARED(view) + 0xA4u); MEMF(SHARED(view) + 0xA4u) = width; if (before != width) lay(view);
}
static uint32_t settings_of(uint32_t holder) { return MEM8(holder + 4u) ? 0 : MEM32(holder); }
static void fit(uint32_t tip)
{
    const uint32_t text = MEM32(tip + 0x118u), view = text - 0xF8u, c = settings_of(tip + 0x100u); if (!text || !c) return;
    MEMF(view + 0x64u) += MEMF(c + 0xC8u) - MEMF(SHARED(view) + 0x88u); MEMF(SHARED(view) + 0x88u) = MEMF(c + 0xC8u);
    MEMF(view + 0x68u) += MEMF(c + 0xCCu) - MEMF(SHARED(view) + 0x8Cu); MEMF(SHARED(view) + 0x8Cu) = MEMF(c + 0xCCu);
    place(view, (float)(int)MEM32(tip + 0x11Cu));
    const float need = MEMF(MEM32(view + 0x118u)), before = MEMF(SHARED(view) + 0xA4u);
    place(view, need); if (before != need) lay(view);
    MEMF(SHARED(tip) + 0xA4u) = MEMF(SHARED(view) + 0xA4u) + MEMF(c + 0xC8u) + MEMF(c + 0xD0u);
    MEMF(SHARED(tip) + 0xA8u) = MEMF(MEM32(view + 0x118u) + 4u) + MEMF(c + 0xCCu) + MEMF(c + 0xD4u);
}
static void store(uint32_t view, uint32_t value) { if (MEM32(view + 0x300u) != value) { MEM32(view + 0x300u) = value; lay(view); } }
static void game_set(void)
{
    const uint32_t tip = g_ecx - MEM32(g_ecx - 4u) - 0x134u, text = MEM32(tip + 0x118u);
    if (text) store(text - 0xF8u, MEM32(g_esp + 8u));
    fit(tip); g_esp += 12u;
}
/* Every call the repair makes: the object must be the one the game gives there, and the stack must come back where it was.
 * How many arguments a function takes off is read from the game images (test_the_games_code). */
static int object_is(uint32_t self, uint32_t offset_in_tooltip, uint32_t offset_in_view)
{
    for (int i = 0; i < 2; ++i)
        if ((offset_in_tooltip != ~0u && self == TIP(i) + offset_in_tooltip) || (offset_in_view != ~0u && self == VIEW(i) + offset_in_view)) return 1;
    return 0;
}
uint32_t void_call_guest_this(uint32_t va, uint32_t self, int nargs, const uint32_t *args)
{
    const uint32_t stack = g_esp, below = stack - 0x100u; int takes = -1, object = 0;
    for (int i = nargs; i-- > 0;) { g_esp -= 4u; MEM32(g_esp) = args[i]; }
    g_esp -= 4u; MEM32(g_esp) = 0xDEAD0000u; g_ecx = 0xBAD0BAD0u; g_eax = 0;
    if (va == METHOD) { takes = 0; object = object_is(self, 0, 0); }
    else if (va == SETTINGS) { takes = 0; object = object_is(self, 0x100u, ~0u); }
    else if (va == FIT) { takes = 0; object = object_is(self, 0, ~0u); }
    else if (va == STORE) { takes = 2; object = object_is(self, ~0u, 0xF8u + 4u + 0x20u); }
    else if (va == WIDTH) { takes = 1; object = object_is(self, ~0u, 0xF8u); }
    if (takes < 0 || !object) { printf("FAIL %d: call of %08X with the object %08X\n", __LINE__, va, self); exit(1); }
    if (MEM32(g_esp) != 0xDEAD0000u || g_esp < below) { printf("FAIL %d: return address\n", __LINE__); exit(1); }
    const uint32_t first = MEM32(g_esp + 4u), second = MEM32(g_esp + 8u); g_esp += 4u + 4u * (uint32_t)takes; (void)first;
    if (g_esp != stack) { printf("FAIL %d: stack imbalance after %08X\n", __LINE__, va); exit(1); }
    if (va == METHOD) g_eax = SHARED(self);
    else if (va == SETTINGS) g_eax = settings_of(self);
    else if (va == FIT) fit(self);
    else if (va == STORE) store(self - 4u - 0x20u - 0xF8u, second);
    return g_eax;
}
#include "first_open_tooltip_adapted.c"

static void build_view(int i, uint32_t value)
{
    const uint32_t v = VIEW(i); memset(at_guest(v), 0, 0x3F0u); MEM32(v) = TABLES; MEM32(v + 0xF8u) = TABLES + 0x80u; MEM32(v + 0xFCu) = TABLES + 0x40u; MEM32(v + 0x100u) = 0x51u;
    MEMF(v + 0x84u) = 1.5f; MEMF(v + 0x88u) = 8.0f; MEM32(v + 0x10Cu) = 0x77000000u; MEM32(v + 0x110u) = 0x77000040u; MEM32(v + 0x300u) = value;
}
static void build(void)
{
    memset(w, 0, sizeof *w); MEM32(TABLES + 8u) = METHOD; MEM32(TABLES + 0x48u) = 0x20u; MEM32(TABLES + 0x88u) = WIDTH;
    for (int i = 0; i < 2; ++i) {
        const uint32_t t = TIP(i); MEM32(t) = TABLES; MEM32(t + 0x100u) = CONFIG; MEM32(t + 0x118u) = TEXT(i); MEM32(t + 0x11Cu) = 300u; MEM32(t + 0x134u + 0x40u - 4u) = 0x40u;
        build_view(i, 7u + (uint32_t)i); lay(VIEW(i));
    }
    MEMF(CONFIG + 0xC8u) = 4; MEMF(CONFIG + 0xCCu) = 5; MEMF(CONFIG + 0xD0u) = 6; MEMF(CONFIG + 0xD4u) = 7;
}
static void set(int i, uint32_t value)
{
    g_esp = STACK; MEM32(STACK) = 0x401000u; MEM32(STACK + 4u) = 0x500000u; MEM32(STACK + 8u) = value; g_ecx = TIP(i) + 0x134u + 0x40u;
    if (native_only) game_set(); else hook_set();
    if (g_esp != STACK + 12u) { printf("FAIL %d: stack %08X\n", __LINE__, g_esp); exit(1); }
}
static uint32_t seed = 12345u; static uint32_t dice(uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; }
static void event(uint32_t kind, uint32_t a, int i)
{
    const uint32_t t = TIP(i), v = VIEW(i);
    switch (kind) {
    case 0: MEM32(t + 0x11Cu) = 100u + 40u * (a % 6u); break;
    case 1: MEMF(CONFIG + 0xC8u + 4u * (a % 4u)) = (float)(a % 9u); break;
    case 2: MEMF(v + (a & 1u ? 0x84u : 0x88u)) = 1.0f + (float)(a % 7u); break;                 /* letters, without a layout */
    case 3: MEMF(screen_at[a % 2u + 2u]) = 512.0f * (float)(a % 3u + 1u); break;
    case 4: MEMF(t + 0x64u) = (float)a; MEMF(SHARED(t) + 0x88u) = (float)a; break;             /* the cursor moved the tooltip */
    case 5: MEMF(SHARED(t) + (a & 1u ? 0xA4u : 0xA8u)) = (float)(a % 50u); break;              /* somebody resized it */
    case 6: MEMF(v + 0x64u) += 3; break;
    case 7: { const uint32_t was = MEM32(v + 0x300u); MEM32(v + 0x300u) = was + 50u; lay(v); if (a & 1u) { MEM32(v + 0x300u) = was + 23u; lay(v); } break; }
    case 8: { const uint32_t was = MEM32(v + 0x118u); build_view(i, a % 60u); if (a & 1u) lay(v); else { MEM32(v + 0x118u) = was; lay(v); lay(v); } break; }  /* a new view, old address */
    case 9: MEM32(v + 0x100u) = 0x50u + a % 5u; break;
    case 10: place(v, a & 1u ? (float)(int)MEM32(t + 0x11Cu) : (float)(a % 300u + 1u)); break;
    case 11: MEM8(t + 0x104u) = (uint8_t)(a & 1u); break;
    case 12: MEM32(t + 0x118u) = MEM32(t + 0x118u) ? 0 : TEXT(i); break;
    case 13: MEMF(SHARED(v) + 0x8Cu) += 2; break;
    default: break;
    }
}
static int same_worlds(void)
{
    for (int i = 0; i < 2; ++i) {
        uint8_t copy[2][0x7F0]; for (int k = 0; k < 2; ++k) {
            w = &worlds[k]; memcpy(copy[k], at_guest(TIP(i)), 0x3F0); memcpy(copy[k] + 0x3F0, at_guest(VIEW(i)), 0x3F0);
            const uint32_t list = MEM32(VIEW(i) + 0x118u); memset(copy[k] + 0x3F0 + 0x118, 0, 4); if (list) memcpy(copy[k] + 0x7E0, at_guest(list), 8); }
        if (memcmp(copy[0], copy[1], 0x7E8)) return 0;
    }
    return 1;
}
int main(void)
{
    static const uint32_t screen[] = {SCREEN}; int calls = 0;
    for (int i = 0; i < 6; ++i) { int k = 0; while (k < screens && screen_at[k] != screen[i]) ++k; if (k == screens) screen_at[screens++] = screen[i]; }
    w = &worlds[0]; void_first_open_tooltip_init();
    if (!hook_set || !hook_lay) { printf("FAIL %d: hooks\n", __LINE__); return 1; }
    for (int k = 0; k < 2; ++k) { w = &worlds[k]; native_only = k; build(); for (int i = 0; i < screens; ++i) MEMF(screen_at[i]) = i < 2 ? 0.0f : 1024.0f; }
    for (long round = 0; round < 200000; ++round) {
        uint32_t kind[3], a[3]; const uint32_t value = dice(5), again = dice(4) + 1u; const int i = (int)(dice(8) == 0);
        for (int e = 0; e < 3; ++e) { kind[e] = dice(60); a[e] = dice(1000); }
        for (int k = 0; k < 2; ++k) { w = &worlds[k]; native_only = k; for (int e = 0; e < 3; ++e) event(kind[e], a[e], i); for (uint32_t n = 0; n < again; ++n) set(i, value * 31u); }
        if (!same_worlds()) { printf("FAIL %d: round %ld kinds %u %u %u value %u\n", __LINE__, round, kind[0], kind[1], kind[2], value); return 1; }
        calls += (int)again;
    }
    /* at rest: nothing is laid out, whatever the cursor does to the place of the window */
    const int laid = worlds[0].layouts; w = &worlds[0]; native_only = 0; build(); set(0, 40); set(0, 40); set(0, 40); const int before = w->layouts;
    for (uint32_t n = 0; n < 500; ++n) { event(4, n, 0); set(0, 40); }
    printf("layouts of %d calls: repair %d, game %d; at rest %d of 500 calls\n", calls, laid, worlds[1].layouts, w->layouts - before);
    if ((w->layouts == before) == marker || marker_reads != 1) { printf("FAIL %d: at rest %d, marker read %d\n", __LINE__, w->layouts - before, marker_reads); return 1; }
    return 0;
}
"""
BROKEN = {
    "the interface taken for the view": ("view = text - 0xF8u;", "view = text;"),
    "a method with an argument called without": ("MEM32(MEM32(view) + 8u), view,", "MEM32(MEM32(view + 0xF8u) + 8u), view + 0xF8u,"),
    "an argument too few": ("2, value);", "1, value);"),
    "the settings of another object": ("tooltip + 0x100u, 0, NULL", "tooltip + 0x104u, 0, NULL"),
    "the fitting of the interface": ("at->fit, tooltip, 0", "at->fit, face, 0"),
    "the value stored in the interface": ("at->store, text + 4u + MEM32(MEM32(text + 4u) + 8u)", "at->store, text + 4u"),
    "somebody else's layout is not noticed": ("    if (g_ecx == last.view) last.touched = 1;\n", ""),
    "left out before the state is settled": ("if (!as_left || !last.settled)", "if (!as_left)"),
    "settled after one run": ("last.settled = as_left && !memcmp(before, after, sizeof before);", "last.settled = 1;"),
    "the value is not stored": ("    void_call_guest_this(at->store,", "    if (last.tooltip != tooltip) void_call_guest_this(at->store,"),
    "another tooltip counts as the same": ("last.tooltip == tooltip && last.view == view && last.lines == MEM32(view + 0x118u) &&", ""),
    "the state is not compared": (" &&\n                        !memcmp(before, last.state, sizeof before);", ";"),
    "margins": ("settings ? MEM32(settings + 0xC8u + 4u * i) : 0", "0 * settings"),
    "letters": ("*out++ = MEM32(view + 0x84u); *out++ = MEM32(view + 0x88u);", ""),
    "screen": ("*out++ = MEM32(at->screen[i]);", "*out++ = 0;"),
    "greatest width": ("    *out++ = MEM32(tooltip + 0x11Cu);", "    *out++ = 0;"),
    "size of the windows": ("*out++ = MEM32(shared + 0xA4u); *out++ = MEM32(shared + 0xA8u);", "*out++ = 0; *out++ = 0 * shared;"),
    "place of the view": ("*out++ = MEM32(shared + 0x88u); *out++ = MEM32(shared + 0x8Cu);", "(void)shared;"),
    "arguments stay on the stack": ("g_esp += 12u;", "g_esp += 4u;"),
}


def adapted(edition):
    out = Path(tempfile.mkdtemp(prefix="tooltip-" + edition + "-"))
    try:
        source, _ = adapt_host_source(SOURCE, out, edition)
        return source.read_text(encoding="utf-8")
    finally:
        shutil.rmtree(out, ignore_errors=True)


def screen_words(edition):
    block = re.search(r"tip_%s = \{.*?\{(.*?)\}\}" % edition, SOURCE.read_text(encoding="utf-8"), re.S)[1]
    return [int(x, 16) for x in re.findall(r"0x([0-9A-F]{8})u", block)]


def run(edition, source, marker=0, name="first-open-tooltip"):
    prefix = "".join("#define %s 0x%Xu\n" % (key, FACTS[edition][key]) for key in ("SET_VALUE", "STORE", "FIT", "SETTINGS", "LAY_OUT"))
    prefix += "#define SCREEN %s\n" % ", ".join("0x%Xu" % x for x in screen_words(edition))
    prefix += '#define HOMM5_EDITION "%s"\n#define MARKER %d\n' % (edition, marker) + ("#define HOMM5_LEGACY_UI 1\n" if edition != "toe" else "")
    return compile_probe("%s-%s" % (name, edition), prefix + HARNESS,
                         {"host.h": HOST, "native_mode.h": MODE, "first_open_tooltip_adapted.c": source}, extra_flags=("/I.",))


class FirstOpenTooltipTest(unittest.TestCase):
    def test_every_edition(self):
        for edition in FACTS:
            for marker in (0, 1):
                with self.subTest(edition=edition, marker=marker):
                    run(edition, adapted(edition), marker)

    def test_broken_variants_fail(self):
        good = adapted("vanilla")
        for label, (before, after) in BROKEN.items():
            with self.subTest(broken=label):
                self.assertEqual(good.count(before), 1, label)
                with self.assertRaises(AssertionError) as caught:
                    run("vanilla", good.replace(before, after), 0, "first-open-tooltip-broken")
                self.assertRegex(str(caught.exception), r"(?m)^FAIL \d+: ", label)

    def test_the_games_code(self):
        """Addresses and offsets from the images; setter, fitting, layout and the place of a window are the same code everywhere."""
        import capstone
        decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        seen = {}
        for edition, facts in FACTS.items():
            with self.subTest(edition=edition):
                try:
                    game = image(edition)
                except (FileNotFoundError, OSError):
                    self.skipTest("no game image")

                def word(address):
                    return int.from_bytes(bytes(game.read(address, 4)), "little")

                def code(address):
                    size = game.sizes.get(address) or 0x400
                    lines = []
                    for i in decoder.disasm(bytes(game.read(address, size)), address):
                        if i.mnemonic == "int3":
                            break
                        lines.append((i.mnemonic, i.op_str.replace("dword ptr ", "")))
                    return lines

                self.assertEqual(word(facts["tips"] + 0x80), facts["SET_VALUE"])
                self.assertEqual(word(word(facts["tips"] - 4) + 4), 0x134)
                self.assertEqual(word(facts["table"] + 4), facts["LAY_OUT"])
                # the tooltip keeps the text view's interface at 0xF8 (its table lies before the one of the object itself)
                locator, own = word(facts["table"] - 0x14 - 4), word(facts["table"] - 4)
                self.assertEqual((word(locator + 4), word(own + 4)), (0xF8, 0))
                self.assertEqual({game.type_name(word(x + 12)) for x in (locator, own)}, {".?AVCWindowTextView@@"})
                width = code(word(facts["table"] - 0x14 + 8))
                self.assertIn(("lea", "ecx, [esi - 0xf8]"), width)
                self.assertEqual((width[-2], width[-1]), (("add", "esp, 0x14"), ("ret", "4")))
                # everything the repair calls takes exactly the arguments it gives
                tooltip = next(a for a in range(facts["tips"], facts["tips"] + 0x200, 4)
                               if game.in_image(word(a)) and word(word(a)) == 0 and word(word(a) + 4) == 0
                               and game.type_name(word(word(a) + 12)) == ".?AVCWindowTooltip@@") + 4
                self.assertEqual(code(word(tooltip + 8)), [("mov", "eax, [ecx + 0x108]"), ("ret", "")])
                self.assertEqual(code(word(facts["table"] + 8)), [("mov", "eax, [ecx + 0x100]"), ("ret", "")])
                self.assertEqual({a for m, a in code(facts["STORE"]) if m == "ret"}, {"8"})
                self.assertEqual({a for name in ("FIT", "SETTINGS") for m, a in code(facts[name]) if m == "ret"}, {""})
                self.assertEqual(code(facts["SET_VALUE"])[:2], [("sub", "ecx, [ecx - 4]"), ("jmp", hex(facts["body"]))])
                body, fit, lay_out, place = (code(facts[k]) for k in ("body", "FIT", "LAY_OUT", "place"))
                self.assertEqual([a for m, a in body if m == "call"], [hex(facts["STORE"]), hex(facts["FIT"])])
                self.assertIn(("mov", "eax, [esi - 0x1c]"), body)                    # the view: 0x118 of the tooltip
                self.assertIn(("lea", "ecx, [esi - 0x134]"), body)
                self.assertEqual(body[-1], ("ret", "8"))
                self.assertEqual({a for m, a in fit if m == "call" and a.startswith("0x")}, {hex(facts["SETTINGS"])})
                self.assertIn(("lea", "edi, [esi + 0x100]"), fit)
                self.assertIn(("fild", "[esi + 0x11c]"), fit)
                self.assertEqual({re.search(r"0x[cd][0-9a-f]\]", a)[0][:-1] for _, a in fit if re.search(r"\[e[ab]x \+ 0x[cd][048c]\]", a)},
                                 {"0xc8", "0xcc", "0xd0", "0xd4"})
                for offset in (0x100, 0x10C, 0x110, 0x118, 0x124, 0x84, 0x88):
                    self.assertTrue(any("[esi + 0x%x]" % offset in a for _, a in lay_out), hex(offset))
                self.assertEqual({re.search(r"\[eax \+ (0x[8a][48c])\]|$", a)[1] for m, a in place} >= {"0x88", "0x8c", "0xa4", "0xa8"}, True)
                self.assertTrue(any("[esi - 0xa8]" in a for _, a in place) and any("[esi - 0xa4]" in a for _, a in place))  # 0x64, 0x68
                # the layout's helpers between virtual and real pixels read the words of the state and constants, nothing else
                read, constants = set(), range(*game.initialized[1])                  # .rdata
                for target in {int(a, 16) for m, a in lay_out if m == "call" and a.startswith("0x")}:
                    helper = code(target)
                    if len(helper) < 60 and not any(m == "call" for m, _ in helper):
                        read |= {int(x, 16) for _, a in helper for x in re.findall(r"\[(0x[0-9a-f]+)\]", a)}
                self.assertEqual({a for a in read if a not in constants}, {a for a in screen_words(edition) if a not in constants})
                self.assertGreaterEqual(len({a for a in read if a not in constants}), 4)
                mask = lambda lines: [(m, re.sub(r"0x[0-9a-f]{6,}", "X", a)) for m, a in lines]  # noqa: E731
                seen[edition] = mask(body), mask(fit)
        if len(seen) == 3:
            self.assertEqual(seen["toe"], seen["vanilla"])
            self.assertEqual(seen["hof"], seen["vanilla"])

    def test_start_calls_it(self):
        text = (ROOT / "android/host/main.c").read_text(encoding="utf-8")
        self.assertLess(text.index("void_dispatch_init();"), text.index("    void_first_open_tooltip_init();"))


if __name__ == "__main__":
    unittest.main()
