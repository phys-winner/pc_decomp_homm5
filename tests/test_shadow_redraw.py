"""The windows' countdown "redraw the static shadow texture for N frames" (android/host/shadow_redraw.c).

The base class of the game's 3D windows never sets it, so a window redraws the texture for as many frames as the heap
left there. The adapted source of every edition runs against a synthetic guest memory with the window, scene, part and
fade objects the hooks read; the addresses and offsets expected here are written down a second time, and are compared
with the vtables, the reader and the constructor in the game images where these are present. Every broken variant of the
source must fail the same run."""
import re
import shutil
import struct
import sys
import tempfile
import unittest
from pathlib import Path

from test_static_tls import ROOT, compile_probe

sys.path.insert(0, str(ROOT / "tools"))
from code_identity import image  # noqa: E402
from port_patches import adapt_host_source  # noqa: E402

# class: (vtable, draw method = slot 0x2C)
WINDOWS = {
    "toe": {
        "CCombatArenaScreen": (0xE1DA84, 0x54A9E0), "CAdventureScreen": (0xE230E4, 0x595490),
        "CTownScreen": (0xE2A64C, 0x617FA0), "CMainMenuScreen": (0xE31994, 0x694540),
        "CCutsceneScreen": (0xE3261C, 0x6A24C0), "CCombatArenaFlybyScreen": (0xE32C9C, 0x6A3EA0),
        "CHeroScreen2": (0xE3584C, 0x6C1D10), "CHireScreen": (0xE3673C, 0x6D9420),
        "CDialogSceneScreen": (0xE3DD4C, 0x7647A0), "CCreatureInfoScreen": (0xE403BC, 0x788640),
        "CGhostInfo": (0xE4094C, 0x78F0E0), "CCreditsScreen": (0xE40B2C, 0x7938B0),
        "CReplayBattleScreen": (0xE4221C, 0x7AEE70)},
    "vanilla": {
        "CCombatArenaScreen": (0xDFB694, 0x51F030), "CAdventureScreen": (0xE00C24, 0x5646A0),
        "CTownScreen": (0xE08B1C, 0x5E4AE0), "CMainMenuScreen": (0xE0F64C, 0x64F5B0),
        "CCutsceneScreen": (0xE1031C, 0x65D5D0), "CCombatArenaFlybyScreen": (0xE10A14, 0x65EEF0),
        "CHeroScreen2": (0xE13F0C, 0x678640), "CHireScreen": (0xE14C0C, 0x68E670),
        "CDialogSceneScreen": (0xE1C644, 0x7132B0), "CCreatureInfoScreen": (0xE1E55C, 0x7332A0),
        "CGhostInfo": (0xE1EA84, 0x739210), "CCreditsScreen": (0xE1EC54, 0x73DBD0),
        "CReplayBattleScreen": (0xE1FC24, 0x74EA00)},
}
# name: (vtable, slot, function)
EVENTS = {
    "toe": {"MADE": (0xE72044, 0x10, 0xA8FF40), "GONE": (0xE6EDD8, 0, 0xA3A7D0), "OPACITY": (0xE7B64C, 0x34, 0xB191F0),
            "STEP": (0xE7B64C, 0xC, 0xB1C3D0), "VIEW": (0xE809BC, 0x50, 0xB74540)},
    "vanilla": {"MADE": (0xE51554, 0x10, 0xADEDA0), "GONE": (0xE28434, 0, 0x7DDBD0), "OPACITY": (0xE3CA74, 0x34, 0x9548C0),
                "STEP": (0xE3CA74, 0xC, 0x957A20), "VIEW": (0xE3C374, 0x50, 0x935C30)},
}
FACTS = {
    "toe": {"FIELD": 0x15C, "COUNTER": 0xF2D3A8, "NODE": 0xE807D8, "PART": 0xE6EDD8},
    "vanilla": {"FIELD": 0x154, "COUNTER": 0xF2D3C0, "NODE": 0xE306D8, "PART": 0xE28434},
}
READER = {"toe": 0x66CA80, "vanilla": 0x6300F0}
CONSTRUCTOR = {"toe": 0x66E450, "vanilla": 0x631970}

HOST = r"""
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef void (*void_fn)(void);
extern uint8_t guest[];
extern uint32_t g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi;
#define MEM8(a)  (*(uint8_t *)(guest + (uint32_t)(a)))
#define MEM16(a) (*(uint16_t *)(guest + (uint32_t)(a)))
#define MEM32(a) (*(uint32_t *)(guest + (uint32_t)(a)))
#define MEMF(a)  (*(float *)(guest + (uint32_t)(a)))
void void_log(const char *format, ...);
void void_dispatch_add(uint32_t va, void_fn fn);
void_fn void_dispatch_find(uint32_t va);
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
#include <stdarg.h>
uint8_t guest[0x2000000];
uint32_t g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi;
static int failures, logs, marker, marker_reads, adds; static char last[512], all[65536];
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); ++failures; } } while (0)
void void_log(const char *format, ...)
{
    va_list a; va_start(a, format); vsnprintf(last, sizeof last, format, a); va_end(a); ++logs;
    if (strlen(all) + strlen(last) + 2 < sizeof all) { strcat(all, last); strcat(all, "\n"); }
}
int void_native_mode_get(void_native_mode_cache *cache, const char *name, const char *format)
{
    if (*cache < 0) { *cache = !strcmp(name, "shadow-redraw-original") ? marker : 0; void_log(format, *cache); ++marker_reads; }
    return *cache;
}
static struct { uint32_t va; void_fn fn; } table[64]; static int entries;
void_fn void_dispatch_find(uint32_t va) { for (int i = 0; i < entries; ++i) if (table[i].va == va) return table[i].fn; return NULL; }
void void_dispatch_add(uint32_t va, void_fn fn)
{
    ++adds;
    for (int i = 0; i < entries; ++i) if (table[i].va == va) { table[i].fn = fn; return; }
    table[entries].va = va; table[entries++].fn = fn;
}

static const uint32_t draw_methods[] = { WINDOW_LIST };
static const char *const class_names[] = { NAME_LIST };
enum { WINDOW_COUNT = sizeof draw_methods / sizeof draw_methods[0] };
#define STACK  0x01F00000u
#define OBJECT 0x01000000u
#define LIST   0x01100000u

/* the originals: they record what they were given and leave their own registers */
static int calls; static uint32_t in[8], stack_in[4], field_in, counter_in, result;
static void original(void)
{
    uint32_t r[8] = { g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi };
    memcpy(in, r, sizeof in); memcpy(stack_in, guest + g_esp, sizeof stack_in); ++calls;
    field_in = MEM32(g_ecx + FIELD); counter_in = MEM32(COUNTER);
    g_eax = result; g_ecx = 0xC1; g_edx = 0xD1; g_esp += 12;
}

/* one guest call of a hooked function: registers in, the original once, its registers out */
static void enter(uint32_t va, uint32_t self, uint32_t a, uint32_t b)
{
    uint32_t r[8] = { 0xA0A0A0A0u, self, 0xD0D0D0D0u, 0xB0B0B0B0u, STACK, 0xE0E0E0E0u, 0x51515151u, 0xD1D1D1D1u };
    uint32_t stack[4] = { 0x00401234u, a, b, 0x77777777u };
    g_eax = r[0]; g_ecx = r[1]; g_edx = r[2]; g_ebx = r[3]; g_esp = r[4]; g_ebp = r[5]; g_esi = r[6]; g_edi = r[7];
    memcpy(guest + STACK, stack, sizeof stack); memset(guest + STACK - 256, 0xEE, 256);
    int before = calls; void_fn fn = void_dispatch_find(va); fn();
    CHECK(calls == before + 1, "%08X: original ran %d times", va, calls - before);
    CHECK(!memcmp(in, r, sizeof r) && !memcmp(stack_in, stack, sizeof stack), "%08X: registers or arguments changed", va);
    CHECK(g_eax == result && g_ecx == 0xC1 && g_edx == 0xD1 && g_esp == STACK + 12 && g_ebx == r[3] && g_ebp == r[5] && g_esi == r[6] && g_edi == r[7],
          "%08X: registers after the call changed", va);
    for (int i = 1; i <= 256; ++i) if (guest[STACK - i] != 0xEE) { CHECK(0, "%08X: guest stack written", va); break; }
}

/* the counter a call leaves when it starts at `from`; the original must see the same */
static uint32_t asked(uint32_t va, uint32_t self, uint32_t a, uint32_t b, uint32_t from)
{
    MEM32(COUNTER) = from; enter(va, self, a, b); return MEM32(COUNTER);
}
static uint32_t bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

#include "shadow_redraw_adapted.c"

/* link -> fader -> node -> parts */
static void fader(uint32_t link, uint32_t next, uint32_t at, uint32_t node_table, uint32_t part_table, uint32_t flags, float opacity)
{
    uint32_t node = at + 0x100, parts = at + 0x200, part = at + 0x300;
    memset(guest + at, 0, 0x400);
    MEM32(link) = next; MEM32(link + 8) = at;
    MEM32(at + 0x14) = node; MEM32(node) = node_table; MEM32(node + 0xC) = parts; MEM32(node + 0x10) = parts + 4;
    MEM32(parts) = part; MEM32(part) = part_table; MEM16(part + 0x9E) = (uint16_t)flags; MEMF(part + 0xA8) = opacity;
}

int main(void)
{
    static const uint32_t events[] = { MADE, GONE, OPACITY, STEP, VIEW };
    for (int i = 0; i < WINDOW_COUNT; ++i) void_dispatch_add(draw_methods[i], original);
    for (int i = 0; i < 5; ++i) void_dispatch_add(events[i], original);
    int base = adds; adds = 0; marker = MARKER;
    void_shadow_redraw_init();
#if !HOOKED
    CHECK(!adds && entries == base, "%d hooks although there must be none", adds);
    CHECK(logs == 1 && strstr(last, "[shadow-redraw]"), "%d log lines, last: %s", logs, last);
    CHECK(marker_reads == MARKER, "marker read %d times", marker_reads);
#if MARKER
    CHECK(strstr(last, "original=1"), "log: %s", last);
#else
    CHECK(strstr(last, "hof"), "log: %s", last);
#endif
#else
    CHECK(adds == WINDOW_COUNT + 5 && entries == base, "%d hooks", adds);
    CHECK(marker_reads == 1 && strstr(all, "original=0") && strstr(last, "13 of 13") && strstr(last, "5 of 5"), "log: %s", all);

    /* the countdown: garbage becomes 2 before the reader, everything the game writes stays */
    static const uint32_t values[][2] = {
        { 0, 0 }, { 1, 1 }, { 2, 2 }, { 3, 2 }, { 60, 2 }, { 70438385u, 2 }, { 308338316u, 2 }, { 474299756u, 2 }, { 0x7FFFFFFFu, 2 },
        { 0x80000000u, 0x80000000u }, { 0xFFFFFFFFu, 0xFFFFFFFFu } };
    for (int w = 0; w < WINDOW_COUNT; ++w)
        for (int v = 0; v < (int)(sizeof values / sizeof values[0]); ++v) {
            uint32_t self = OBJECT + 0x1000u * (uint32_t)w; int told = logs;
            memset(guest + self, 0xAB, 0x400); MEM32(self + FIELD) = values[v][0]; MEM32(COUNTER) = 0;
            enter(draw_methods[w], self, 1, 0);
            CHECK(field_in == values[v][1] && MEM32(self + FIELD) == values[v][1], "%s: %d became %d, expected %d", class_names[w],
                  (int)values[v][0], (int)field_in, (int)values[v][1]);
            for (uint32_t i = 0; i < 0x400; ++i) if ((i < FIELD || i >= FIELD + 4) && guest[self + i] != 0xAB) { CHECK(0, "%s: +0x%X written", class_names[w], i); break; }
            CHECK(!MEM32(COUNTER), "%s: counter raised", class_names[w]);
            if (values[v][0] == values[v][1]) CHECK(logs == told, "%s: log for %d", class_names[w], (int)values[v][0]);
            else if (logs != told) { char old[16]; sprintf(old, " %d ", (int)values[v][0]); CHECK(strstr(last, class_names[w]) && strstr(last, old), "log: %s", last); }
            else CHECK(w > 3, "%s: %d replaced without a log line", class_names[w], (int)values[v][0]);
        }
    CHECK(logs < 60, "%d log lines", logs);

    /* a static caster made or gone */
    uint32_t part = OBJECT + 0x40000; int told = logs;
    static const uint32_t flags[][2] = { { 0x3008, 2 }, { 0x3108, 2 }, { 0x2000, 2 }, { 0x1008, 0 }, { 0xDFFF, 0 }, { 0, 0 } };
    for (int i = 0; i < 6; ++i) {
        memset(guest + part, 0xFF, 0x200); MEM16(part + 0x9E) = (uint16_t)flags[i][0]; result = part;
        CHECK(asked(MADE, OBJECT, 5, 6, 0) == flags[i][1], "made %04X: counter %u", flags[i][0], MEM32(COUNTER));
        CHECK(asked(GONE, part, 1, 0, 0) == flags[i][1], "gone %04X: counter %u", flags[i][0], MEM32(COUNTER));
        CHECK(counter_in == flags[i][1], "gone: asked after the part was destroyed");
    }
    MEM16(part + 0x9E) = 0x3008;
    CHECK(asked(MADE, OBJECT, 5, 6, 1) == 2 && asked(MADE, OBJECT, 5, 6, 7) == 7 && asked(GONE, part, 1, 0, 9) == 9, "a larger counter was lowered");
    CHECK(asked(GONE, part, 1, 0, 0xFFFFFFFFu) == 2, "a negative counter was kept");
    result = 0; MEM16(0x9E) = 0x3008; CHECK(asked(MADE, OBJECT, 5, 6, 0) == 0, "no part, but a request");
    CHECK(logs > told && logs < told + 12 && strstr(all, "(made): 1") && strstr(all, "(gone): 1"), "log: %s", all);

    /* what hides a unit: only the crossing of 0.4 asks, for each set and id on its own */
    uint32_t set = OBJECT + 0x50000;
    result = part; asked(MADE, OBJECT, 5, 6, 0); result = 0x33;
    asked(OPACITY, set, 11, bits(1.0f), 0); asked(OPACITY, set, 12, bits(1.0f), 0); asked(OPACITY, set + 0x1000, 11, bits(1.0f), 0);
    static const struct { uint32_t set, id; float opacity; uint32_t asks; } fades[] = {
        { 0, 11, 0.9f, 0 }, { 0, 11, 0.4f, 0 }, { 0, 11, 0.39f, 2 }, { 0, 11, 0.2f, 0 }, { 0, 12, 1.0f, 0 }, { 0x1000, 11, 1.0f, 0 },
        { 0, 11, 0.0f, 0 }, { 0, 12, 0.0f, 2 }, { 0x1000, 11, 0.3f, 2 }, { 0, 11, 0.3999f, 0 }, { 0, 11, 0.4001f, 2 }, { 0, 11, 1.0f, 0 }, { 0, 12, 0.1f, 0 } };
    for (int i = 0; i < (int)(sizeof fades / sizeof fades[0]); ++i)
        CHECK(asked(OPACITY, set + fades[i].set, fades[i].id, bits(fades[i].opacity), 0) == fades[i].asks, "fade %d: counter %u", i, MEM32(COUNTER));
    CHECK(asked(OPACITY, set, 11, bits(0.1f), 0) == 2 && asked(OPACITY, set, 11, bits(0.1f), 0) == 0, "a hidden object");
    result = part; asked(MADE, OBJECT, 5, 6, 0); result = 0x33;      /* another object may have this id now */
    CHECK(asked(OPACITY, set, 11, bits(0.1f), 0) == 2, "a remembered id outlived a new object");
    for (uint32_t id = 100; id < 140; ++id) asked(OPACITY, set, id, bits(1.0f), 0);   /* a busy fight: nothing is thrown out */
    for (uint32_t id = 100; id < 140; ++id) CHECK(asked(OPACITY, set, id, bits(1.0f), 0) == 0, "id %u forgotten", id);

    /* timed fades: only while the list is not empty */
    uint32_t head = LIST, link = LIST + 0x20;
    MEM32(set + 0x90) = head; MEM32(head) = head; MEM32(head + 4) = head;
    CHECK(asked(STEP, set, 1, 2, 0) == 0, "an empty list asked");
    MEM32(head) = link; MEM32(link) = head;
    CHECK(asked(STEP, set, 1, 2, 0) == 2 && asked(STEP, set, 1, 2, 0) == 2, "a running fade did not ask");
    MEM32(set + 0x90) = 0; CHECK(asked(STEP, set, 1, 2, 0) == 0, "no list, but a request");

    /* the view's faders: markers, animated and dead ones do not count, a static caster does when it crosses 0.4 */
    uint32_t view = OBJECT + 0x60000, other = view + 0x1000, l = LIST + 0x1000, f = LIST + 0x8000;
    MEM32(view + 0x98) = l; MEM32(l) = l; MEM32(other + 0x98) = l + 0x800; MEM32(l + 0x800) = l + 0x800;
    asked(VIEW, view, 1, 2, 0); asked(VIEW, other, 1, 2, 0);
    CHECK(asked(VIEW, view, 1, 2, 0) == 0 && asked(VIEW, other, 1, 2, 0) == 0, "an empty view asked");
    MEM32(l) = l + 0x20;
    fader(l + 0x20, l + 0x40, f, NODE, PART, 0x1008, 0.1f);                /* a tile marker */
    fader(l + 0x40, l + 0x60, f + 0x400, NODE, PART + 0x100, 0x3008, 0.1f);  /* an animated part */
    fader(l + 0x60, l + 0x80, f + 0x800, NODE, PART, 0x3008, 1.0f);        /* the static caster */
    fader(l + 0x80, l + 0xA0, f + 0xC00, NODE + 0x100, PART, 0x3008, 0.1f);  /* not a node */
    fader(l + 0xA0, l + 0xC0, f + 0x1000, NODE, PART, 0x3008, 0.1f); MEM8(f + 0x1007) = 0x80;   /* a dead fader */
    fader(l + 0xC0, l + 0xE0, f + 0x1400, NODE, PART, 0x3008, 0.1f); MEM8(f + 0x1507) = 0x80;   /* its node is dead */
    fader(l + 0xE0, l, f + 0x1800, NODE, PART, 0x3008, 0.1f); MEM32(l + 0xE8) = 0;            /* nothing in the link */
    CHECK(asked(VIEW, view, 1, 2, 0) == 0, "parts that do not count asked");
    uint32_t *opacity = &MEM32(f + 0x800 + 0x300 + 0xA8);
    *opacity = bits(0.4f); CHECK(asked(VIEW, view, 1, 2, 0) == 0, "0.4 is still in the texture");
    *opacity = bits(0.39f); CHECK(asked(VIEW, view, 1, 2, 0) == 2, "a caster left the texture unseen");
    CHECK(asked(VIEW, view, 1, 2, 0) == 0 && asked(VIEW, other, 1, 2, 0) == 0, "asked again without a change");
    *opacity = bits(0.8f); CHECK(asked(VIEW, view, 1, 2, 0) == 2 && asked(VIEW, view, 1, 2, 0) == 0, "a caster came back unseen");
    CHECK(logs < 120, "%d log lines", logs);
#endif
    if (!failures) printf("shadow redraw " EDITION_NAME " marker %d: ok, %d originals\n", MARKER, calls);
    return failures != 0;
}
"""

BROKEN = {
    "the offset of the other edition": ("g_ecx + RD_FIELD", "g_ecx + (RD_FIELD ^ 8u)"),
    "no clamp": ("MEM32(at) = RD_LARGEST;", ""),
    "clamp to 0": ("MEM32(at) = RD_LARGEST;", "MEM32(at) = 0;"),
    "the game's own 2 is cut": ("#define RD_LARGEST     2 ", "#define RD_LARGEST     1 "),
    "3 passes": ("if (left <= RD_LARGEST) return;", "if (left <= RD_LARGEST + 1) return;"),
    "unsigned compare": ("if (left <= RD_LARGEST) return;", "if ((uint32_t)left <= RD_LARGEST) return;"),
    "no log": ("if (told < 32)", "if (told < 0)"),
    "a window left out": ("RD_WINDOWS(RD_INSTALL)", "RD_WINDOWS(RD_INSTALL) void_dispatch_add(draw_methods[4], next_draw[4]);"),
    "clamp after the draw": ("{ settle(window); next_draw[i](); }", "{ next_draw[i](); settle(window); }"),
    "windows swapped": ("{ settle(window); next_draw[i](); }", "{ settle(window); next_draw[i](); next_draw[i](); }"),
    "every part counts": ("(MEM16(part + 0x9Eu) & RD_CASTS)", "(MEM16(part + 0x9Eu) & 0xFFFFu)"),
    "no part is read": ("return part && (", "return (part || 1) && ("),
    "wrong caster bit": ("#define RD_CASTS       0x2000u", "#define RD_CASTS       0x1000u"),
    "a larger counter is lowered": ("if ((int32_t)MEM32(RD_COUNTER) >= RD_LARGEST) return;", ""),
    "the counter gets 1": ("MEM32(RD_COUNTER) = RD_LARGEST;", "MEM32(RD_COUNTER) = 1;"),
    "gone is asked too late": ("if (casts(g_ecx)) ask(ASK_GONE);\n    next_gone();", "uint32_t p = g_ecx; next_gone(); if (casts(p)) ask(ASK_GONE);"),
    "gone never asks": ("if (casts(g_ecx)) ask(ASK_GONE);", ""),
    "made never asks": ("ask(ASK_MADE);", ""),
    "a new object keeps old ids": ("++seen_age;", ""),
    "opacity asks always": ("if (seen[i].value == value) return 0;", ""),
    "opacity never asks": ("seen[i].value = value;\n        return 1;", "seen[i].value = value;\n        return 0;"),
    "one id for all": ("changed(g_ecx, MEM32(g_esp + 4u),", "changed(g_ecx, 0,"),
    "one set for all": ("changed(g_ecx, MEM32(g_esp + 4u),", "changed(0, MEM32(g_esp + 4u),"),
    "limit 0.5": ("#define RD_OPACITY     0.4f", "#define RD_OPACITY     0.5f"),
    "the memory is too small": ("seen_next++ & 63u", "seen_next++ & 15u"),
    "an empty list asks": ("if (list && MEM32(list) != list) ask", "if (list) ask"),
    "markers count": ("MEM32(part) == RD_PART_TABLE && casts(part)", "MEM32(part) == RD_PART_TABLE"),
    "animated parts count": ("part && MEM32(part) == RD_PART_TABLE && casts(part)", "casts(part)"),
    "dead faders count": ("return !object || (MEM8(object + 7u) & 0x80u);", "return !object;"),
    "any node counts": ("gone(node) || MEM32(node) != RD_NODE_TABLE", "gone(node)"),
    "the view's faders are not watched": ("if (changed(view, 0, hidden)) ask(ASK_FADER);", ""),
    "a register is lost": ("uint32_t view = g_ecx,", "g_edx = 0; uint32_t view = g_ecx,"),
}


def adapted(edition):
    out = Path(tempfile.mkdtemp(prefix="shadow-redraw-" + edition + "-"))
    try:
        source, _ = adapt_host_source(ROOT / "android/host/shadow_redraw.c", out, edition)
        return source.read_text(encoding="utf-8")
    finally:
        shutil.rmtree(out, ignore_errors=True)


def run(edition, source, marker=0, name="shadow-redraw"):
    facts = edition if edition in FACTS else "vanilla"   # 2.1: a foreign table, none of it may be hooked
    defines = dict(FACTS[facts], **{key: value[2] for key, value in EVENTS[facts].items()})
    prefix = "".join("#define %s 0x%08Xu\n" % item for item in defines.items())
    prefix += '#define EDITION_NAME "%s"\n#define HOMM5_EDITION "%s"\n#define MARKER %d\n' % (edition, edition, marker)
    prefix += "#define HOOKED %d\n" % int(edition != "hof" and not marker)
    if edition != "toe":
        prefix += "#define HOMM5_LEGACY_UI 1\n"
    prefix += "#define WINDOW_LIST %s\n" % ", ".join("0x%08Xu" % draw for _, draw in WINDOWS[facts].values())
    prefix += "#define NAME_LIST %s\n" % ", ".join('"%s"' % window for window in WINDOWS[facts])
    compile_probe("%s-%s" % (name, edition), prefix + HARNESS,
                  {"host.h": HOST, "native_mode.h": MODE, "shadow_redraw_adapted.c": source},
                  ("/wd4505", "/wd4702"))   # 2.1 and the marker leave hooks and helpers unused


class ShadowRedrawTest(unittest.TestCase):
    def test_every_edition(self):
        for edition in ("toe", "vanilla", "hof"):
            with self.subTest(edition=edition):
                run(edition, adapted(edition))

    def test_marker_restores_the_original(self):
        for edition in ("toe", "vanilla"):
            with self.subTest(edition=edition):
                run(edition, adapted(edition), marker=1)

    def test_broken_variants_fail(self):
        def fails(edition, label, source, marker=0):
            with self.subTest(edition=edition, broken=label):
                with self.assertRaises(AssertionError) as caught:
                    run(edition, source, marker, "shadow-redraw-broken")
                self.assertRegex(str(caught.exception), r"(?m)^FAIL \d+: ", label)

        for edition in ("toe", "vanilla"):
            good = adapted(edition)
            for label, (before, after) in BROKEN.items():
                self.assertEqual(good.count(before), 1, label)
                fails(edition, label, good.replace(before, after))
            marker = 'if (void_native_mode_get(&original, "shadow-redraw-original", "[shadow-redraw] original=%d")) return;'
            self.assertEqual(good.count(marker), 1)
            fails(edition, "marker ignored", good.replace(marker, marker.replace("if (", "").replace(")) return;", ");")), 1)
        good = adapted("hof")
        self.assertEqual(good.count("if (HOMM5_EDITION[0] != 'v')"), 1)
        fails("hof", "2.1 hooked", good.replace("if (HOMM5_EDITION[0] != 'v')", "if (HOMM5_EDITION[0] == 'x')"))

    def test_start_calls_it(self):
        """After the dispatch table (the hooks go into it) and after the data folder is known (the marker file is in it)."""
        main = (ROOT / "android/host/main.c").read_text(encoding="utf-8")
        calls = re.findall(r"^    (?:if \(!)?(void_dispatch_init|void_files_init|void_shadow_redraw_init|void_modules_init)\(", main, re.M)
        self.assertEqual(calls, ["void_dispatch_init", "void_files_init", "void_shadow_redraw_init", "void_modules_init"])
        self.assertNotIn("void_shadow_redraw_init", (ROOT / "android/host/core.c").read_text(encoding="utf-8"))

    def test_no_marker_is_read_before_the_data_folder(self):
        """The inits called by void_dispatch_init run while void_data_dir() is still empty: a marker read there is always 0."""
        host = ROOT / "android/host"
        core = (host / "core.c").read_text(encoding="utf-8")
        body = core[core.index("void void_dispatch_init(void)\n"):]
        names = re.findall(r"^    (void_\w+_init)\(\);", body[:body.index("\n}\n")], re.M)
        self.assertGreater(len(names), 5)
        sources = {p.name: p.read_text(encoding="utf-8") for p in host.glob("*.c")}
        for name in names:
            found = [t[m.end():t.index("\n}\n", m.end())] for t in sources.values() for m in re.finditer(r"^void " + name + r"\(void\)\n\{", t, re.M)]
            self.assertEqual(len(found), 1, name)
            self.assertNotRegex(found[0], r"void_native_mode_get|void_data_dir", name)

    def test_addresses_are_the_games(self):
        for edition in ("toe", "vanilla"):
            with self.subTest(edition=edition):
                source = adapted(edition)
                half = source[source.index("#ifdef HOMM5_LEGACY_UI"):source.index("/* ---- the countdown")]
                half = half[:half.index("#else")] if edition == "vanilla" else half[half.index("#else"):]
                self.assertEqual({window: int(va, 16) for va, window in re.findall(r'X\(\d+, 0x(\w{8})u, "(\w+)"\)', half)},
                                 {window: draw for window, (_, draw) in WINDOWS[edition].items()})
                self.check_image(edition)

    def check_image(self, edition):
        try:
            game = image(edition)
        except OSError as error:
            self.skipTest("no game image: %s" % error)

        def word(va):
            return struct.unpack_from("<I", game.memory, va - game.base)[0]

        def body(va):   # up to the padding between two functions
            data = bytes(game.memory[va - game.base:va - game.base + 0x2000])
            return data[:data.index(b"\xCC\xCC")]

        for window, (vtable, draw) in WINDOWS[edition].items():
            self.assertEqual(word(vtable + 0x2C), draw, window)
        for event, (vtable, slot, function) in EVENTS[edition].items():
            self.assertEqual(word(vtable + slot), function, event)
        field = struct.pack("<I", FACTS[edition]["FIELD"])
        self.assertIn(field, body(READER[edition]))
        self.assertNotIn(field, body(CONSTRUCTOR[edition]))
        self.assertIn(struct.pack("<I", FACTS[edition]["FIELD"] - 4), body(CONSTRUCTOR[edition]))


if __name__ == "__main__":
    unittest.main()
