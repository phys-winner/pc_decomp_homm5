"""Run the town preloader with bounded guest memory and guest-call spies."""
from pathlib import Path
import sys
import unittest

if __package__:
    from .test_static_tls import compile_probe
else:
    from test_static_tls import compile_probe

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import port_patches

HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static unsigned char memory[0x1100000];
#define GPTR(a) (memory + (uint32_t)(a))
#define MEM32(a) (*(uint32_t *)GPTR(a))
#define MEM8(a) (*GPTR(a))
typedef void (*void_fn)(void);
typedef struct { uint32_t words[64]; } void_regs;
static void_regs machine, expected;
static uint32_t g_ecx, g_edx;
static void void_regs_save(void_regs *r) { *r = machine; }
static void void_regs_load(const void_regs *r) { machine = *r; }
static int void_vm_readable(uint32_t p, uint32_t n) {
    return p >= 0x100 && (uint64_t)p + n <= sizeof memory;
}
static uint32_t next_alloc = 0x10000;
static unsigned allocs, frees, gets, constructors, destructors, summaries, skips;
static unsigned originals, registrations;
static int original_finished;
static const char *original_kind;
static char last_trigger[32];
static unsigned last_ui, last_arenas, last_towns;
static int disabled, fail_ui, fail_get;
static unsigned pending_rounds, root_calls[4], releases, acquires, sleeps;
static int released;
static long fake_ms;
static unsigned root_ok, root_failed, root_timeout;
static uint32_t local_player = 0x3000;
static uint32_t void_galloc(uint32_t n) {
    uint32_t p = next_alloc; next_alloc += (n + 7) & ~7u;
    assert(next_alloc < 0x100000); ++allocs; return p;
}
static void void_gfree(uint32_t p) { assert(p); ++frees; }
static const char *void_data_dir(void) { return "."; }
static FILE *probe_open(const char *p, const char *mode) {
    assert(strstr(p, "/town-preload-off") && !strcmp(mode, "r"));
    return disabled ? (FILE *)(uintptr_t)1 : NULL;
}
static int probe_close(FILE *f) { assert(f == (FILE *)(uintptr_t)1); return 0; }
#define fopen probe_open
#define fclose probe_close
#define CLOCK_MONOTONIC 1
static int probe_clock(int id, struct timespec *t) { assert(id == 1); t->tv_sec = 1 + fake_ms / 1000; t->tv_nsec = (fake_ms % 1000) * 1000000; return 0; }
#define clock_gettime probe_clock
static void void_log(const char *fmt, ...) {
    if (strstr(fmt, "ui %u")) {
        va_list args; va_start(args, fmt);
        const char *trigger = va_arg(args, const char *);
        assert(strlen(trigger) < sizeof last_trigger);
        strcpy(last_trigger, trigger);
        last_ui = va_arg(args, unsigned);
        last_arenas = va_arg(args, unsigned);
        last_towns = va_arg(args, unsigned);
        va_end(args);
        ++summaries;
    }
    if (strstr(fmt, "skipped")) ++skips;
    if (strstr(fmt, "root %s")) {
        va_list args; va_start(args, fmt);
        assert(va_arg(args, const char *)[0]);
        const char *status = va_arg(args, const char *);
        if (!strcmp(status, "ok")) ++root_ok;
        else if (!strcmp(status, "failed")) ++root_failed;
        else { assert(!strcmp(status, "timeout")); ++root_timeout; }
        va_end(args);
    }
}
static void original(void) {
    assert(!original_finished);
    ++originals; original_kind = "new-map";
    memset(&machine, (int)(0x50 + originals % 32), sizeof machine);
    expected = machine; original_finished = 1;
}
static void original_after(void) { original(); original_kind = "after-load"; }
static void_fn installed, installed_after;
static void_fn void_dispatch_find(uint32_t va) {
    return va == 0x427190 ? original_after : va ? original : NULL;
}
static void void_dispatch_add(uint32_t va, void_fn fn) {
    assert(fn); ++registrations;
    if (va == 0x5A1A50) installed = fn;
    else { assert(va == 0x427190); installed_after = fn; }
}
static uint32_t void_call_guest_this(uint32_t va, uint32_t self, int n, const uint32_t *a) {
    assert(original_finished);
    memset(&machine, 0xCC, sizeof machine);
    switch (va) {
    case 0x58D5C0:
        assert(self == 0x1900 && n == 0 && a == NULL); return local_player;
    case 0x401AB0: {
        assert(n == 1); ++constructors;
        uint32_t p = void_galloc(40);
        strcpy((char *)GPTR(p), (char *)GPTR(a[0]));
        MEM32(self) = p; MEM32(self + 4) = p + (uint32_t)strlen((char *)GPTR(p));
        MEM32(self + 8) = p + 40; return self;
    }
    case 0x7C3CE0:
        assert(n == 0);
        if (fail_ui) return 0;
        return !strcmp((char *)GPTR(MEM32(self)), "N_TOWN_SCREEN_ID") ? 0x4000 : 0x4100;
    case 0xC6DCB0:
        assert(!released && self == 0x2000 && n == 2 && !MEM32(a[0]));
        unsigned index = a[1] == 0x400C ? 0 : a[1] == 0x410C ? 1 : a[1] == 0x4200 ? 2 : 3;
        ++gets;
        ++fake_ms;
        MEM32(a[0]) = !fail_get && root_calls[index]++ >= pending_rounds ? 0x2500 : 0;
        return fail_get ? 0x100 : 0x101;
    case 0x6000: assert(self == 0x3000 && n == 0); return 0x3100;
    case 0x6010: assert(n == 0); return self == 0x3200 ? 0x4200 : 0x4300;
    default: assert(0); return 0;
    }
}
static uint32_t void_call_guest(uint32_t va, int n, const uint32_t *a, int pops) {
    assert(original_finished);
    memset(&machine, 0xDD, sizeof machine);
    if (va == 0xD119FC) { assert(n == 5 && !pops); return a[0] == 0x1504 ? 0x1800 : 0x1900; }
    assert(va == 0x879240 && n == 1 && !pops); ++destructors; void_gfree(a[0]); return 0;
}
#include "preload_under_test.h"
static void invoke(void_fn fn, const char *kind) {
    unsigned before = originals;
    assert(!original_finished);
    memset(&machine, 0xA7, sizeof machine);
    fn();
    assert(original_finished && originals == before + 1);
    assert(!strcmp(original_kind, kind));
    assert(!memcmp(&machine, &expected, sizeof machine));
    original_finished = 0;
}
static void share(uint32_t p) {
    MEM32(p + 0x14) = 0x5000; MEM32(p + 0x18) = 0x5001; MEM32(p + 0x1C) = 0x5002;
    MEM8(0x5000) = 'x'; MEM8(0x5001) = 0;
}
int main(void) {
    MEM32(0xFE719C) = 0x1000;
    MEM32(0x1000 + 4) = 0x1100;
    MEM32(0x1100 + 4) = 0x1200; MEM32(0x1100 + 8) = 0x1500;
    MEM32(0x1200 + 4) = 0x1000; MEM32(0x1200 + 8) = 0x1600;
    MEM32(0x1504) = 0x1700; MEM32(0x1604) = 0x1700;
    MEM32(0x1704) = 0;
    MEM32(0x1900) = 0xE230E4;
    MEM32(0x3000) = 0x3300; MEM32(0x3300 + 0xC4) = 0x6000;
    MEM32(0x103FFE4) = 0x2000; MEM32(0x2000) = 0x3400; MEM32(0x3400 + 0x38) = 0xC6DCB0;
    MEM32(0x3100) = 0x3500; MEM32(0x3104) = 0x350C;
    MEM32(0x3500) = 0x3200; MEM32(0x3504) = 0x3210; MEM32(0x3508) = 0x3210;
    MEM32(0x3200) = MEM32(0x3210) = 0x3600; MEM32(0x3610) = 0x6010;
    /* Each vtable[-1] points to a COL whose +0x0C points to a TD. */
    MEM32(0x32FC) = 0x7000; MEM32(0x700C) = 0x7100;
    strcpy((char *)GPTR(0x7108), ".?AVCPlayer@NWorld@@");
    MEM32(0x35FC) = 0x7200; MEM32(0x720C) = 0x7300;
    strcpy((char *)GPTR(0x7308), ".?AVCTown@NWorld@@");
    share(0x400C); share(0x410C); share(0x4200); share(0x4300);
    void_town_preload_init(); void_town_preload_init();
    assert(installed && installed_after && installed != installed_after && registrations == 2);
    invoke(installed, "new-map"); assert(gets == 4 && constructors == 2 && destructors == 2 && allocs == frees);
    assert(!memcmp(&machine, &expected, sizeof machine) && summaries == 1 && !skips);
    invoke(installed_after, "after-load"); assert(gets == 6 && constructors == 2 && destructors == 2 && allocs == frees);
    disabled = 1; invoke(installed, "new-map"); assert(gets == 6 && summaries == 3 && skips == 1); disabled = 0;
    MEM32(0x3104) = 0x34FF; invoke(installed, "new-map"); assert(gets == 6 && skips == 2 && allocs == frees);
    MEM32(0x3104) = 0x3500 + 33 * 4;
    for (unsigned i = 0; i < 33; ++i) MEM32(0x3500 + i * 4) = 0x3210;
    invoke(installed, "new-map"); assert(gets == 7 && skips == 3);
    MEM32(0x3610) = 0; invoke(installed, "new-map"); assert(gets == 7 && skips == 36);
    MEM32(0x3610) = 0x6010; MEM32(0x3104) = 0x3504;
    ui_loaded = 0; fail_ui = 1; invoke(installed, "new-map"); assert(ui_loaded == 0 && gets == 8 && allocs == frees);
    fail_ui = 0; invoke(installed, "new-map"); assert(ui_loaded == 3 && gets == 11 && allocs == frees);
    unsigned null_skips = skips;
    local_player = 0; invoke(installed, "new-map"); assert(gets == 11 && skips == null_skips + 1);
    MEM32(0x1200 + 8) = UINT32_MAX; invoke(installed, "new-map"); assert(gets == 11);
    assert(!memcmp(&machine, &expected, sizeof machine));
    local_player = 0x3000; MEM32(0x1200 + 8) = 0x1600;
    unsigned before = gets, built = constructors, skipped_before = skips;
    ui_loaded = 0;
    strcpy((char *)GPTR(0x7108), ".?AVCHero@NWorld@@");
    invoke(installed_after, "after-load");
    assert(gets == before && constructors == built && ui_loaded == 0 && skips == skipped_before + 1);
    strcpy((char *)GPTR(0x7108), ".?AVCPlayer@NWorld@@");
    ui_loaded = 3;
    strcpy((char *)GPTR(0x7308), ".?AVCHero@NWorld@@");
    invoke(installed_after, "after-load"); assert(gets == before && skips == skipped_before + 2);
    char name[128];
    assert(type_name(0x3000, name) && !strcmp(name, ".?AVCPlayer@NWorld@@"));
    MEM32(0x700C) = UINT32_MAX;
    invoke(installed_after, "after-load"); assert(gets == before);
    assert(!type_name(0x3000, name));
    MEM32(0x700C) = 0x7100;
    memset(GPTR(0x7308), 'A', 128); assert(!type_name(0x3210, name));
    assert(!type_name(UINT32_MAX, name));
    strcpy((char *)GPTR(0x7308), ".?AVCTown@NWorld@@");
    MEM32(0x3500) = 0x3200;
    ui_loaded = 0; pending_rounds = 3;
    memset(root_calls, 0, sizeof root_calls);
    before = gets;
    unsigned ok_before = root_ok;
    invoke(installed, "new-map");
    /* The load hook queues one round and retains its out cell. */
    assert(gets == before + 3 && ui_loaded == 0 && work.out && work.frames == 0);
    original_finished = 1;
    for (unsigned i = 0; i < 3; ++i) {
        void_regs frame_regs = machine;
        void_town_preload_frame();
        assert(!memcmp(&machine, &frame_regs, sizeof machine));
    }
    original_finished = 0;
    assert(gets == before + 12 && ui_loaded == 3 && root_ok == ok_before + 3);
    assert(!work.out && last_ui == 2 && last_arenas == 1 && last_towns == 1);
    assert(releases == 0 && acquires == 0 && sleeps == 0 && !released);
    before = gets;
    invoke(installed_after, "after-load");
    assert(gets == before + 1 && last_ui == 0 && last_arenas == 1);
    ui_loaded = 0; fail_get = 1;
    unsigned failed_before = root_failed;
    before = gets;
    invoke(installed, "new-map");
    assert(gets == before + 3 && ui_loaded == 0 && root_failed == failed_before + 3);
    fail_get = 0; pending_rounds = 100000;
    memset(root_calls, 0, sizeof root_calls);
    invoke(installed, "new-map");
    assert(work.out && work.frames == 0);
    /* A long frameless phase after the hook (scenario dialogs) must not time
     * out the roots on the first frame: that frame restarts the clock. */
    fake_ms += 30000;
    original_finished = 1;
    void_town_preload_frame();
    assert(work.out && work.frames == 1 && root_timeout == 0);
    fake_ms += 8000;
    void_town_preload_frame();
    original_finished = 0;
    assert(ui_loaded == 0 && root_timeout == 3 && !work.out);
    assert(last_ui == 0 && last_arenas == 0);
    /* A second hook safely discards unfinished work; freed screens and a
     * replaced DB must cause no further fetches. */
    invoke(installed, "new-map");
    unsigned live_allocs = allocs - frees;
    invoke(installed_after, "after-load");
    assert(allocs - frees == live_allocs && work.out);
    before = gets;
    MEM32(0x1900) = 0;
    original_finished = 1;
    void_town_preload_frame();
    original_finished = 0;
    assert(gets == before && !work.out && allocs == frees);
    MEM32(0x1900) = 0xE230E4;
    invoke(installed, "new-map");
    before = gets;
    MEM32(0x103FFE4) = 0;
    original_finished = 1;
    void_town_preload_frame();
    original_finished = 0;
    assert(gets == before && !work.out && allocs == frees);
    MEM32(0x103FFE4) = 0x2000;
    pending_rounds = 0;
    invoke(installed, "new-map");
    assert(ui_loaded == 3 && allocs == frees);
    puts("PASS town preload: both hooks after original, RTTI rejection, UI once/retry, arena dedup, bounds, kill switch, allocation balance, state restore");
    return 0;
}
'''


LEGACY_MAIN = r"""
int main(void) {
    MEM32(LIST_GLOBAL) = 0x1000; MEM32(0x1004) = 0x1200;
    MEM32(0x1204) = 0x1000; MEM32(0x1208) = 0x1600;
    MEM32(0x1604) = 0x1700; MEM32(0x1704) = 0;
    MEM32(0x1900) = SCREEN_VTABLE;
    MEM32(DB_GLOBAL) = 0x2000;
    MEM32(0x2000) = 0x3400; MEM32(0x3438) = DB_GET;
    MEM32(0x3000) = 0x3300; MEM32(0x33C4) = 0x6000;
    MEM32(0x32FC) = 0x7000; MEM32(0x700C) = 0x7100;
    strcpy((char *)GPTR(0x7108), ".?AVCPlayer@NWorld@@");
    MEM32(0x3100) = 0x3500; MEM32(0x3104) = 0x350C;
    MEM32(0x3500) = MEM32(0x3504) = MEM32(0x3508) = 0x8000;
    MEM32(0x8000) = TOWN_COMPLETE_VTABLE;
    MEM32(TOWN_COMPLETE_VTABLE - 4) = 0x7200; MEM32(0x720C) = 0x7300;
    strcpy((char *)GPTR(0x7308), ".?AVCAdvMapTown@NWorld@@");
    MEM32(0x8000 + town_secondary_offset) = TOWN_SECONDARY_VTABLE;
    MEM32(TOWN_SECONDARY_VTABLE + 0x10) = ARENA_GET;
    share(0x400C); share(0x410C); share(0x4200);
    MEM32(0x4204) = 17;
    void_town_preload_init(); void_town_preload_init();
    assert(installed && installed_after && registrations == 2);
    pending_rounds = 5;
    invoke(installed, "new-map");
    assert(gets == 3 && work.out && !work.frames && !ui_loaded);
    original_finished = 1;
    void_regs saved = machine;
    unsigned before = gets;
    void_town_preload_frame();
    assert(gets - before <= 6 && !memcmp(&saved, &machine, sizeof machine));
    while (work.out) void_town_preload_frame();
    assert(ui_loaded == 3 && last_ui == 2 && last_arenas == 1 && last_towns == 3);
    assert(MEM32(0x4204) == 17);
    original_finished = 0; pending_rounds = 0;
    before = gets;
    MEM32(0x8000 + town_secondary_offset) = 0;
    invoke(installed_after, "after-load"); assert(gets == before);
    MEM32(0x8000 + town_secondary_offset) = TOWN_SECONDARY_VTABLE;
    MEM32(0x35FC) = 0x7200; MEM32(0x8000) = 0x3600;
    invoke(installed_after, "after-load"); assert(gets == before);
    MEM32(0x8000) = TOWN_COMPLETE_VTABLE;
    MEM32(TOWN_SECONDARY_VTABLE + 0x10) = 0x6010;
    invoke(installed_after, "after-load"); assert(gets == before);
    MEM32(TOWN_SECONDARY_VTABLE + 0x10) = ARENA_GET;
    invoke(installed_after, "after-load"); assert(gets == before + 1);
    MEM32(0x3104) = 0x3500 + 33 * 4;
    for (unsigned i = 0; i < 33; ++i) MEM32(0x3500 + i * 4) = 0x8000;
    before = gets;
    invoke(installed_after, "after-load"); assert(gets == before + 1 && last_towns == 33);
    MEM32(0x3104) = 0x350C;
    before = gets; disabled = 1;
    invoke(installed, "new-map"); assert(gets == before);
    original_finished = 1;
    void_town_preload_menu_frame(); assert(!menu_work.out && gets == before);
    disabled = 0; menu_attempted = 0; ui_loaded = 0;
    MEM32(LIST_GLOBAL) = 0; /* Menu never needs a live adventure screen. */
    void_town_preload_menu_frame();
    assert(ui_loaded == 3 && !menu_work.out && last_ui == 2 && !last_arenas);
    MEM32(LIST_GLOBAL) = 0x1000; original_finished = 0;
    disabled = 0; ui_loaded = 0; pending_rounds = 100000;
    invoke(installed, "new-map"); assert(work.out);
    original_finished = 1; fake_ms += 30000;
    void_town_preload_frame(); assert(work.out && !root_timeout);
    fake_ms += 8000;
    void_town_preload_frame(); assert(!work.out && root_timeout == 3);
    original_finished = 0;
    invoke(installed, "new-map"); assert(work.out);
    original_finished = 1; before = gets; MEM32(DB_GLOBAL) = 0;
    void_town_preload_frame(); assert(gets == before && !work.out);
    MEM32(DB_GLOBAL) = 0x2000; original_finished = 0;
    invoke(installed, "new-map"); assert(work.out);
    original_finished = 1; before = gets; ++MEM32(0x1900 + screen_layer_offset);
    void_town_preload_frame(); assert(gets == before && !work.out);
    original_finished = 0;
    invoke(installed_after, "after-load"); assert(work.out);
    /* A changed vector is resolved again; the stale arena is never fetched. */
    MEM32(0x3104) = 0x3500; before = root_calls[2];
    original_finished = 1; void_town_preload_frame();
    assert(root_calls[2] == before);
    original_finished = 0; disabled = 1; invoke(installed, "new-map");
    assert(!work.out && allocs == frees && MEM32(0x4204) == 17);
    puts("PASS legacy arena: secondary thiscall, RTTI/vtables, dedup, borrowed refcount, budget, expiry, cancellation, registers/ESP");
    return 0;
}
"""


class TownPreloadTest(unittest.TestCase):
    def test_guest_calls_and_guards(self):
        source = (ROOT / "android/host/town_preload.c").read_text(encoding="utf8")
        compile_probe("town_preload", HARNESS, {
            "preload_under_test.h": source.replace('#include "host.h"', '').replace('#include <unistd.h>', '')})

    def test_frame_pump_has_no_blocking_wait(self):
        source = (ROOT / "android/host/town_preload.c").read_text()
        for forbidden in ("usleep", "void_blocking_begin", "void_blocking_end"):
            self.assertNotIn(forbidden, source)
        highlight = (ROOT / "android/host/highlight.c").read_text()
        self.assertIn("void_town_preload_frame();", highlight)

    def test_legacy_roots_and_hooks(self):
        import tempfile
        import re
        for edition in ("vanilla", "hof"):
            with self.subTest(edition=edition), tempfile.TemporaryDirectory() as out:
                path, _ = port_patches.adapt_host_source(
                    ROOT / "android/host/town_preload.c", Path(out), edition)
                source = path.read_text().replace('#include "host.h"', '')
                self.assertIn("adventure_screen()", source)
                self.assertNotIn("method(town, 0x10)", source)
                self.assertNotIn("screen + 0xB4", source)
                contract = port_patches.load_contract(edition)
                mapping = contract["addresses"]
                def mapped(match):
                    key = f"{int(match[0], 16):08X}"
                    return "0x" + mapping[key] if key in mapping else match[0]
                # Translate the guest-call spies independently with the contract.
                harness = HARNESS[:HARNESS.index("int main(void) {")]
                harness = re.sub(r"0x[0-9A-Fa-f]+", mapped, harness)
                harness = harness.replace("case 0x6010: assert(n == 0); return self == 0x3200 ? 0x4200 : 0x4300;",
                    "case 0x" + mapping["00CD2460"] + ": assert(self == 0x8000 + town_secondary_offset && n == 0 && a == NULL); return 0x4200;")
                harness = harness.replace("0x8000 + town_secondary_offset", "0x8000 + " + ("0xF8" if edition == "vanilla" else "0xDC"))
                harness += LEGACY_MAIN
                for token, key in (("LIST_GLOBAL", "00FE719C"), ("SCREEN_VTABLE", "00E230E4"), ("ARENA_GET", "00CD2460")):
                    harness = harness.replace(token, "0x" + mapping[key])
                harness = harness.replace("DB_GLOBAL", "0x" + mapping["0103FFE4"])
                harness = harness.replace("DB_GET", "0x" + mapping["00C6DCB0"])
                compile_probe("town_preload_" + edition, harness,
                              {"preload_under_test.h": source})

    def test_legacy_pumps_are_enabled(self):
        for name, calls in (("highlight.c", ("void_town_preload_init();", "void_town_preload_frame();")),
                            ("main_menu.c", ("void_town_preload_menu_frame();",))):
            source = port_patches.legacy_ui_branch(
                (ROOT / "android/host" / name).read_bytes(), True).decode()
            for call in calls:
                self.assertIn(call, source)


if __name__ == "__main__":
    unittest.main()

