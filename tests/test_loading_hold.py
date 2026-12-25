"""The loading picture until the map's first commit (android/host/undo_snapshot_loading.c): the real code on a model
of the interface screens' list. Each present of the model asks void_loading_hold() as h5r_device_present does."""
import subprocess
import unittest

from test_mmx_packed import CLANG, command, environment
from test_static_tls import ROOT

HERE = ROOT / "build/tests/loading-hold"
SOURCE = ROOT / "android/host/undo_snapshot_loading.c"

HOST = r'''
#include <stdint.h>
extern uint8_t memory[];
#define GPTR(va) ((void *)(memory + ((va) & 0x1FFFFFFu)))
#define MEM32(va) (*(uint32_t *)GPTR(va))
const char *void_data_dir(void);
void void_log(const char *fmt, ...);
int void_vm_readable(uint32_t va, uint32_t bytes);
uint64_t void_monotonic_ns(void);
int access(const char *path, int mode);
#define F_OK 0
'''

HARNESS = r'''
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "host.h"
#define check(x) do { if (!(x)) { printf("FAIL line %d: %s\n%s", __LINE__, #x, last_log); exit(1); } } while (0)
uint8_t memory[0x2000000];
_Atomic unsigned void_touch_events;
int void_loading_hold(void);
void void_loading_hold_commit(void);
static unsigned loading;
static uint64_t clock_ns = 5000000000ull;
static char last_log[4096];
static int marker;
unsigned void_session_loading_count(void) { return loading; }
uint64_t void_monotonic_ns(void) { return clock_ns; }
int void_vm_readable(uint32_t va, uint32_t bytes) { return va >= 0x1000 && va + bytes < sizeof memory; }
const char *void_data_dir(void) { return "data"; }
int access(const char *path, int mode) { (void)mode; return marker && strstr(path, "loading-hold-original") ? 0 : -1; }
void void_log(const char *fmt, ...) { va_list a; va_start(a, fmt); vsnprintf(last_log + strlen(last_log), sizeof last_log - strlen(last_log), fmt, a); va_end(a); strcat(last_log, "\n"); }

enum { HEAD = 0x20000, NODES = 0x21000, OBJECTS = 0x30000, PART = 0x20 };
static const char *const names[] = { ".?AVCAdventureScreen@NUI@@", ".?AVCProgressScreen@NUI@@", ".?AVCMessageBoxScreen@NUI@@", ".?AVCCombatArenaScreen@NUI@@" };
enum { MAP, PROGRESS, DIALOG, BATTLE };
/* the list: the head's +4 is the top node; a node's +8 is the interface part of its screen, whose class has +4 = its offset */
static void top(int which, int second)
{
    const int order[2] = { which, second };
    MEM32(SCREENS) = HEAD;
    MEM32(HEAD + 4) = NODES;
    for (int i = 0; i < 2; ++i) {
        const uint32_t node = NODES + 16 * i, object = OBJECTS + 0x1000 * order[i], table = object + 0x800, locator = object + 0x900, type = object + 0xA00;
        MEM32(node + 4) = i ? HEAD : node + 16;
        MEM32(node + 8) = object + PART;
        MEM32(object + PART) = table + 4; MEM32(table) = locator; MEM32(locator + 4) = PART; MEM32(locator + 12) = type;
        strcpy(GPTR(type + 8), names[order[i]]);
        MEM32(object + SCREEN_ROOT) = object + 0x400;
    }
}
static void modal(uint32_t window) { MEM32(OBJECTS + 0x1000 * MAP + 0x400 + 0xFC) = window; }
static int present(unsigned ms) { clock_ns += ms * 1000000ull; return void_loading_hold(); }
static void load(void) { top(PROGRESS, MAP); modal(0); for (int i = 0; i < 5; ++i) { ++loading; check(!present(300)); } top(MAP, MAP); }

int main(void)
{
    check(!present(16));                                    /* the menu before any load */
    for (int again = 0; again < 2; ++again) {
        last_log[0] = 0;
        load();
        check(present(400));                                /* the first map frame */
        void_loading_hold_commit();
        check(present(4400)); check(present(60));           /* the frame with the commit is longer than the limit */
        check(!present(60)); check(strstr(last_log, "ended by the commit: 3 frames"));
        for (int i = 0; i < 100; ++i) { if (i == 50) void_loading_hold_commit(); check(!present(16)); }
    }
    load(); void_loading_hold_commit(); check(present(50)); check(present(50)); check(!present(50));     /* a commit before the first frame */
    last_log[0] = 0;
    load(); check(present(50)); modal(0x4000); check(!present(16)); check(strstr(last_log, "a window on the map")); modal(0); check(!present(16));
    load(); modal(0x4000); check(!present(16)); modal(0);
    load(); check(present(50)); top(DIALOG, MAP); check(!present(16)); top(MAP, MAP); check(!present(16));
    load(); top(BATTLE, MAP); check(!present(16));
    load(); check(present(50)); atomic_fetch_add(&void_touch_events, 1); check(!present(16)); check(strstr(last_log, "ended by input"));
    last_log[0] = 0;
    load(); check(present(50)); check(present(1000)); check(present(999)); check(!present(2)); check(strstr(last_log, "the time limit"));
    void_loading_hold_commit(); check(!present(16));
    load(); top(PROGRESS, MAP); for (int i = 0; i < 20; ++i) check(!present(500));                     /* the loading screen waits for the player */
    atomic_fetch_add(&void_touch_events, 2); check(!present(16));                                       /* his tap ends it */
    top(MAP, MAP); check(present(50)); void_loading_hold_commit(); check(present(900)); check(present(50)); check(!present(50));
    MEM32(SCREENS) = 0; ++loading; check(!present(16)); check(!present(16));                            /* no list */
    puts("PASS");
    return 0;
}
'''


class LoadingHoldTest(unittest.TestCase):
    def run_probe(self, edition, source=None, name="", marker=False):
        out = HERE / (edition + name)
        out.mkdir(parents=True, exist_ok=True)
        text = source if source is not None else SOURCE.read_text(encoding="utf-8")
        screens, root = {"toe": (0x00FE719C, 0xA0), "vanilla": (0x00F71348, 0x98), "hof": (0x00F89AB4, 0x98)}[edition]
        numbers = f"#define SCREENS 0x{screens:X}u\n#define SCREEN_ROOT 0x{root:X}u\n"
        harness = numbers + HARNESS
        if marker:
            harness = harness.replace("static int marker;", "static int marker = 1;")
            harness = harness[:harness.index("int main(void)")] + "int main(void) { for (int i = 0; i < 3; ++i) { load(); check(!present(50)); " \
                "void_loading_hold_commit(); check(!present(50)); } puts(\"PASS\"); return 0; }\n"
        for filename, content in {"host.h": HOST, "unistd.h": "", "probe.c": harness, "hold.c": text}.items():
            (out / filename).write_text(content, encoding="utf-8")
        env, linker = environment("x64")
        flags = [CLANG, "/nologo", "/W0", "/Od", "/std:c11", "/experimental:c11atomics", "/D_CRT_SECURE_NO_WARNINGS", "/I.",
                 "/clang:--target=x86_64-pc-windows-msvc", "/clang:-fno-strict-aliasing"]
        if edition != "toe":
            flags += ["/DHOMM5_LEGACY_UI", f'/DHOMM5_EDITION="{edition}"']
        for unit in ("probe", "hold"):
            command([*flags, "/c", unit + ".c", f"/Fo{unit}.obj"], out, env)
        command([linker, "/nologo", "probe.obj", "hold.obj", "/OUT:probe.exe"], out, env)
        return subprocess.run([str(out / "probe.exe")], cwd=out, env=env, text=True, capture_output=True, timeout=60,
                              creationflags=subprocess.CREATE_NO_WINDOW)

    def test_editions(self):
        for edition in ("toe", "vanilla", "hof"):
            with self.subTest(edition=edition):
                result = self.run_probe(edition)
                self.assertEqual((result.returncode, result.stdout), (0, "PASS\n"), result.stderr)

    def test_marker(self):
        result = self.run_probe("toe", name="-marker", marker=True)
        self.assertEqual((result.returncode, result.stdout), (0, "PASS\n"), result.stderr)

    def test_broken_variants_fail(self):
        source = SOURCE.read_text(encoding="utf-8")
        for name, old, new in (
                ("-modal", 'root && word(root + ROOT_MODAL) ? "a window on the map" : NULL', "NULL"),
                ("-screen", 'if (memcmp(GPTR(type + 8u), map, sizeof map)) return "another screen";', ""),
                ("-limit", 'end = "the time limit";', ";"),
                ("-input", 'end = "input";', ";")):
            with self.subTest(variant=name):
                self.assertEqual(source.count(old), 1)
                self.assertNotEqual(self.run_probe("toe", source.replace(old, new), name).returncode, 0)

    def test_call_sites(self):
        self.assertIn("h5r_present_hold = void_touch_present_hold() | void_loading_hold();",
                      (ROOT / "android/render/h5r_device.c").read_text(encoding="utf-8"))
        queue = (ROOT / "android/host/touch_queue.c").read_text(encoding="utf-8")
        body = queue[queue.index("void void_touch_enqueue("):queue.index("void void_touch_pump(void)")]
        self.assertIn("&void_touch_events", body)
        self.assertIn("if (pending) void_loading_hold_commit();", (ROOT / "android/host/ai_undo_native.c").read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
