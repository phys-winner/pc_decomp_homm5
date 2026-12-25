"""The session log's reads of engine objects (android/host/session_log.c), run on the host in each edition's
layout: a proper world is described; a missing, freed or foreign object gives n/a and is never followed."""
import unittest

from test_static_tls import ROOT, compile_probe

HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned char memory[1 << 24];
static uint32_t hidden_page = 0xFFFFF;                    /* one page that is not mapped */
#define MEM8(a) (memory[(uint32_t)(a)])
#define MEM16(a) (*(uint16_t *)(memory + (uint32_t)(a)))
#define MEM32(a) (*(uint32_t *)(memory + (uint32_t)(a)))
#define MEMF(a) (*(float *)(memory + (uint32_t)(a)))
#define GPTR(a) ((void *)(memory + (uint32_t)(a)))
static int void_vm_readable(uint32_t a, uint32_t n)
{
    return a >= 0x1000 && a < sizeof memory && n <= sizeof memory - a && (a >> 12 > hidden_page || (a + n - 1) >> 12 < hidden_page);
}
enum { S_START, S_MENU, S_LOADING, S_MAP, S_AI, S_TOWN, S_BATTLE, S_CUTSCENE, S_COUNT };
/* the settings the engine has registered */
static struct { const char *name; } variables[4] = { { "gfx_quality" }, { "autosave" }, { "terra_quality" }, { "gfx_unknown" } };
static int variable_count = 4;
static uint32_t void_port_variable(const char *name);
#include "engine.h"

static uint32_t heap = 0x100000;
static uint32_t take(uint32_t size) { uint32_t at = heap; heap += (size + 0xFFF) & ~0xFFFu; return at; }
/* An object of `size` bytes whose vtable's RTTI names `type`, seen from its sub-object at `part`. */
static uint32_t object(const char *type, uint32_t size, uint32_t part)
{
    uint32_t at = take(size), info = take(256), locator = take(32), table = take(64);
    snprintf((char *)GPTR(info + 8), 200, ".?AV%s@@", type);
    MEM32(locator + 4) = part;
    MEM32(locator + 12) = info;
    MEM32(table) = locator;
    MEM32(at + part) = table + 4;
    return at;
}
static void vector(uint32_t at, uint32_t items, uint32_t count) { MEM32(at) = items; MEM32(at + 4) = items + 4 * count; MEM32(at + 8) = items + 4 * count; }
static uint32_t node(uint32_t next, uint32_t screen) { uint32_t at = take(16); MEM32(at + 4) = next; MEM32(at + 8) = screen; return at; }

static uint32_t void_port_variable(const char *name)
{
    for (uint32_t i = 0; i < 3; ++i) if (!strcmp(name, variables[i].name)) return 0x2000 + i * 16;
    return 0;
}
static uint32_t settings_of(uint32_t world, const char *expected)
{
    char line[300];
    size_t length = strlen(expected);
    assert(void_session_map_line(world, line, sizeof line));
    assert(!strncmp(line, expected, length) && line[length] == ' ' && strlen(line) == length + 9 && !strchr(line, '\n'));
    return (uint32_t)strtoul(line + length, NULL, 16);
}

int main(void)
{
    char text[400], name[80];
    screens_t s;
    read_screens(&s);
    assert(s.scene == S_START && !s.adventure);

    /* The list holds the interface part of a screen, as in the running game. */
    enum { PART = 0x7A8 };
    uint32_t adventure = object("CAdventureScreen@NUI", 0x1000, PART), town = object("CTownScreen@NUI", 0x1000, 0),
             battle = object("CCombatArenaScreen@NUI", 0x1000, PART), dialog = object("CMessageBox@NUI", 0x100, 0),
             head = take(16);
    MEM32(engine.screens) = head;
    MEM32(head + 4) = node(head, adventure + PART);
    read_screens(&s);
    assert(s.scene == S_MAP && s.adventure == adventure && !strcmp(s.top, "CAdventureScreen"));
    MEM32(head + 4) = node(node(head, adventure + PART), dialog);
    read_screens(&s);
    assert(s.scene == S_MAP && !strcmp(s.top, "CMessageBox"));
    MEM32(head + 4) = node(node(head, adventure + PART), town);
    read_screens(&s);
    assert(s.scene == S_TOWN && s.adventure == adventure);
    MEM32(head + 4) = node(node(head, adventure + PART), battle + PART);
    read_screens(&s);
    assert(s.scene == S_BATTLE && s.battle == battle);
    MEM32(head + 4) = node(head, dialog);
    read_screens(&s);
    assert(s.scene == S_MENU && !s.adventure);
    MEM32(MEM32(head + 4) + 4) = 0xFFFFFFF0u;             /* a broken link ends the walk */
    read_screens(&s);
    uint32_t loop = node(0, dialog);
    MEM32(loop + 4) = loop;                                /* a ring without the head too */
    MEM32(head + 4) = loop;
    read_screens(&s);

    world_text(world_of(adventure), text, sizeof text);
    assert(!strcmp(text, " map=n/a"));
    uint32_t controller = object("CAdventureController@NUI", 0x100, 0), world = object("CWorld@NWorld", 0x200, 0), map = object("SAdvMapDesc@NDb", 0x400, 0);
    MEM32(adventure + engine.controller) = controller;
    MEM32(controller + engine.world) = world;
    MEM8(MEM32(MEM32(MEM32(map) - 4) + 12) + 11) = 'U';      /* a struct */
    MEM32(world + engine.map) = map;
    MEM32(world + WORLD_DAY) = 39;                         /* day 40: month 2, week 2, day 5 */
    MEM32(map + engine.size_x) = 136; MEM32(map + engine.size_y) = 136; MEM8(map + engine.underground) = 1;
    uint32_t path = take(64);
    strcpy(GPTR(path), "Maps/\xCC\xE8\xF0/name.txt");
    MEM32(map + engine.name) = path; MEM32(map + engine.name + 4) = path + (uint32_t)strlen(GPTR(path));
    uint32_t players = take(64);
    vector(world + WORLD_PLAYERS, players, 3);
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t player = object(i ? "CPlayerAI@NWorld" : "CPlayer@NWorld", 0x200, PLAYER_PART);
        MEM32(players + 4 * i) = player + PLAYER_PART;
        vector(player + PLAYER_PART + PLAYER_HEROES, take(64), 2 + i);
        vector(player + PLAYER_PART + PLAYER_TOWNS, take(64), 1);
    }
    MEM32(players + 8) = dialog;                           /* not a player */
    assert(world_of(adventure) == world && world_day(world) == 39);
    world_text(world, text, sizeof text);
    printf("%s\n", text);
    assert(!strcmp(text, " map=\"Maps/\xD0\x9C\xD0\xB8\xD1\x80\" size=136x136x2 day=40 date=2/2/5 players=2 heroes=5 towns=2"));

    /* the line for a record: the map, its size, a sum over the settings of the picture */
    {
        const char *const expected = "Maps/\xD0\x9C\xD0\xB8\xD1\x80 136x136x2";
        const uint32_t before = settings_of(world, expected);
        MEMF(0x2010) = 1; MEM32(world + WORLD_DAY) = 50;
        assert(settings_of(world, expected) == before);
        MEMF(0x2000) = 1; const uint32_t quality = settings_of(world, expected); assert(quality != before);
        MEMF(0x2000) = 0; MEMF(0x2020) = 1; assert(settings_of(world, expected) != before && settings_of(world, expected) != quality);
        MEMF(0x2020) = 0; assert(settings_of(world, expected) == before);
        variables[0].name = "terra_quality"; variables[2].name = "gfx_quality"; assert(settings_of(world, expected) == before);
        assert(!void_session_map_line(world, text, 30) && !void_session_map_line(adventure, text, sizeof text) && !void_session_map_line(0, text, sizeof text) && !void_session_map_line(controller, text, sizeof text));
        MEM32(map + engine.name + 4) = path; assert(!void_session_map_line(world, text, sizeof text));
        MEM32(map + engine.name + 4) = path + (uint32_t)strlen(GPTR(path)); MEM32(world + engine.map) = dialog;
        assert(!void_session_map_line(world, text, sizeof text));
        MEM32(world + engine.map) = map; MEM32(world + WORLD_DAY) = 39;
    }

    /* the world whose map a scene shows: only the one of the screen in the list, and only its floor on show */
    {
        const uint32_t floors = take(88), surface = take(16), underground = take(16);
        MEM32(floors + 4) = surface; MEM32(floors + 44 + 4) = underground;
        MEM32(adventure + engine.floors) = floors; MEM32(adventure + engine.floors + 0x20) = 1;
        MEM32(head + 4) = node(head, dialog);
        assert(!void_session_drawn_world(underground));
        MEM32(head + 4) = node(node(head, dialog), adventure + PART);
        assert(void_session_drawn_world(underground) == world && !void_session_drawn_world(surface) && !void_session_drawn_world(0));
        MEM32(adventure + engine.floors + 0x20) = 0;
        assert(void_session_drawn_world(surface) == world && !void_session_drawn_world(underground));
        MEM32(adventure + engine.floors) = 0;
        assert(!void_session_drawn_world(surface) && !void_session_drawn_world(0));
    }

    MEM32(world + WORLD_DAY) = 0xCDCDCDCD;                 /* freed memory */
    world_text(world, text, sizeof text);
    assert(!strcmp(text, " map=n/a"));
    MEM32(world + WORLD_DAY) = 0;
    vector(world + WORLD_PLAYERS, 0xCDCDCDCD, 0);
    MEM32(world + WORLD_PLAYERS + 4) = 0xCDCDCDC0;
    MEM32(map + engine.size_x) = 0xFEEEFEEE;
    world_text(world, text, sizeof text);
    assert(!strcmp(text, " map=\"n/a\" size=n/a day=1 date=1/1/1 players=0 heroes=0 towns=0"));
    MEM32(world) = MEM32(dialog);                          /* the address belongs to another object now */
    assert(!world_of(adventure));
    MEM32(world) = 0xCDCDCDCD;
    assert(!world_of(adventure));
    hidden_page = controller >> 12;                        /* released pages */
    assert(!world_of(adventure));
    hidden_page = 0xFFFFF;
    assert(!class_name(0, name, NULL) && !class_name(0xFFFFFFFC, name, NULL) && !class_name(0x1004, name, NULL));
    return 0;
}
'''

# The game's thread: intervals over frames of two devices (the game makes a new one when its video settings change).
FRAMES = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
enum { VOID_PERF_COUNT = 8 };
#include "session_log.h"
#define SECOND 1000000000ull
#define HITCH_NS 100000000ull
#define INTERVAL_NS (10 * SECOND)
#define BUCKETS 512u
#define O_RDONLY 0
#define O_CLOEXEC 0
#define SYS_gettid 0
#define atomic_load(p) (*(p))
#define atomic_store(p, v) (*(p) = (v))
#define atomic_load_explicit(p, o) (*(p))
#define atomic_store_explicit(p, v, o) (*(p) = (v))
#define syscall(n) 1
#define open(path, flags) (-1)
enum { S_START, S_MENU, S_LOADING, S_MAP, S_AI, S_TOWN, S_BATTLE, S_CUTSCENE, S_COUNT };
enum { E_INTERVAL };
static int game_tid, suspended, runq_fd = -1;
static uint32_t frames_seen;
static int session_on(void) { return 1; }
static uint64_t runq_wait(void) { return 0; }
static uint32_t major_faults(void) { return 0; }
void void_perf_snapshot(void_perf_count *out) { memset(out, 0, VOID_PERF_COUNT * sizeof *out); }
static float void_port_fps_limit(void) { return 0; }
static float void_port_effective_fps(void) { return 40; }
static float void_port_display_rate(void) { return 40; }
static void session_text(const char *kind, const char *format, ...) { (void)kind; (void)format; }
static void hitch(const void_session_frame_t *in, uint64_t wall) { (void)in; (void)wall; }
static uint32_t loader_frames;
static uint64_t loader_ns;
void void_loader_frame(void) { ++loader_frames; }
uint64_t void_loader_wait_ns(void) { return loader_ns; }
#include "frames.h"

static uint32_t pushed, counted;
static void session_push(int kind, const char *a, const char *b, const interval_t *in)
{
    (void)a; (void)b;
    assert(kind == E_INTERVAL && in->to.now > in->from.now);
    uint64_t wall = in->to.now - in->from.now;
    assert(in->to.gpu - in->from.gpu <= wall && in->to.query - in->from.query <= wall && in->to.present - in->from.present <= wall);
    assert(in->to.textures - in->from.textures <= 1000ull * in->frames && in->to.frame - in->from.frame == in->frames);
    assert(in->loader_ns >= (in->frames - 1ull) * 3000 && in->loader_ns <= (in->frames + 1ull) * 3000);
    ++pushed;
    counted += in->frames;
}

int main(void)
{
    void_session_frame_t in = {0};
    in.now = SECOND;
    (void)facts_at; (void)poll_at; (void)passport_at; (void)loading_at; (void)ai_seen; (void)scene_hitches; (void)session_hitches;
    (void)loading_depth; (void)passport_done;
    scene_now = S_MAP;
    for (int device = 0; device < 3; ++device) {
        in.gpu = in.query = in.textures = 0;               /* of the device; the clocks and the present time go on */
        for (in.frame = 1; in.frame <= 500; ++in.frame) {
            in.now += SECOND / 40; in.cpu += SECOND / 80; in.present += SECOND / 400;
            in.gpu += SECOND / 50; in.query += SECOND / 1000; in.textures += 1000; loader_ns += 3000;
            void_session_frame(&in);
        }
        in.now += SECOND;                                  /* the new device takes a second */
    }
    interval_end();
    printf("%u intervals, %u frames\n", pushed, counted);
    assert(loader_frames == 3 * 500);
    assert(pushed == 6 && counted == 3 * 499);             /* 400 and 99 frames of every device */
    return 0;
}
'''


class SessionLogTests(unittest.TestCase):
    def test_intervals_end_with_the_device(self):
        source = (ROOT / "android/host/session_log.c").read_text(encoding="utf-8")

        def part(first, end):
            return source[source.index(first):source.index(end, source.index(first))]

        frames = (part("typedef struct {\n    void_session_frame_t from, to;", "enum { E_TEXT") + part("static interval_t current;", "static int runq_fd")
                  + "static void session_push(int kind, const char *a, const char *b, const interval_t *in);\n"
                  + part("static void interval_begin(", "static double ms(") + part("void void_session_frame(", "void void_session_suspend("))
        compile_probe("session_log_frames", FRAMES, {"frames.h": frames})

    def test_engine_objects(self):
        source = (ROOT / "android/host/session_log.c").read_text(encoding="utf-8")
        body = source[source.index("typedef struct {\n    uint32_t screens;"):source.index("/* Creature stacks, war machines")]
        for first, end in (("/* {float, UTF-16 begin, end, capacity}", "\n}\n"), ("int void_session_map_line(", "\n}\n")):
            body += source[source.index(first):source.index(end, source.index(first)) + 3]
        for edition in ("toe", "vanilla", "hof"):
            with self.subTest(edition=edition):
                define = f'#define HOMM5_EDITION "{edition}"\n' + ("" if edition == "toe" else "#define HOMM5_LEGACY_UI 1\n")
                compile_probe("session_log_" + edition, define + HARNESS, {"engine.h": body})


if __name__ == "__main__":
    unittest.main()
