/* The player's session log: which scene is up, how fast it runs and what limits it, so that a log sent in
 * with "it is slow" names the cause. Kinds (each line: [kind] t=HH:MM:SS key=value ...):
 *
 *   [session]  the device's renderer and the game's settings at the start, then each changed setting
 *   [scene]    start, menu, loading, map, ai (a computer player's turn), town, battle, cutscene
 *   [perf]     every 10 s, or when the scene changes: frame times, load, clocks, heat, memory, battery
 *   [hitch]    one frame longer than 100 ms with its probable cause
 *   [total]    each scene and the session so far: every 5 minutes, on pause and at the end
 *
 * The game's thread only adds numbers and queues finished intervals (session_push); the "h5-session" thread
 * reads /proc and /sys, formats and writes, so storage never blocks a frame. An empty "no-session-log" file
 * in the data folder turns everything here off.
 *
 * Engine objects (addresses proven in each edition's executable) are read on the game's thread at BeginScene,
 * where the engine's object lists are at rest. Every object is checked first: the memory is mapped and its
 * RTTI name is the expected class; a destroyed or moved object gives n/a. */
#include "host.h"
#include "session_log.h"
#include "perf_diag.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define SECOND 1000000000ull
#define HITCH_NS 100000000ull
#define INTERVAL_NS (10 * SECOND)
#define TOTALS_NS (300 * SECOND)
#define BUCKETS 512u
#define HITCHES_PER_SCENE 10u
#define HITCHES_PER_SESSION 200u

enum { S_START, S_MENU, S_LOADING, S_MAP, S_AI, S_TOWN, S_BATTLE, S_CUTSCENE, S_COUNT };
static const char *const scene_names[S_COUNT] = { "start", "menu", "loading", "map", "ai", "town", "battle", "cutscene" };

/* ------------------------------------------------------------------ queue */
typedef struct {
    void_session_frame_t from, to;
    void_perf_count work_from[VOID_PERF_COUNT], work_to[VOID_PERF_COUNT];
    uint64_t worst, ai_ns, runq_ns, loader_ns;
    uint32_t frames, hitches, hidden, draws, faults;
    int scene, day, stacks;
    float cap, choice, hz;
    uint16_t buckets[BUCKETS];
} interval_t;

enum { E_TEXT, E_INTERVAL, E_TOTALS, E_FINISH };
typedef struct { int type; time_t at; const char *kind; char *text; interval_t interval; } event_t;

#define QUEUE 16u
static event_t *queue;                       /* allocated with the thread */
static uint32_t queue_head, queue_count, queue_lost;
static pthread_mutex_t queue_lock = PTHREAD_MUTEX_INITIALIZER;
static sem_t queue_ready;
static _Atomic int session_state;            /* 0 not started, 1 on, -1 off */
static _Atomic int finished;
static _Atomic uint32_t frames_seen;
static _Atomic int suspended, live_scene;
static _Atomic unsigned loading_count;
static _Atomic int game_tid;

static void *session_main(void *unused);
extern int void_android_display_size(int *w, int *h) __attribute__((weak));
void void_port_scales(float *ui, float *render);

static int session_on(void)
{
    int state = atomic_load_explicit(&session_state, memory_order_acquire);
    if (state) return state > 0;
    static pthread_mutex_t start_lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&start_lock);
    state = atomic_load(&session_state);
    if (!state) {
        char path[1024];
        const char *directory = void_data_dir();
        state = -1;
        if (!directory || snprintf(path, sizeof path, "%s/no-session-log", directory) >= (int)sizeof path || access(path, F_OK)) {
            pthread_t thread;
            queue = calloc(QUEUE, sizeof *queue);
            if (queue && !sem_init(&queue_ready, 0, 0) && !pthread_create(&thread, NULL, session_main, NULL)) {
                pthread_detach(thread);
                state = 1;
            }
        }
        if (state < 0) void_log("[session] off");
        atomic_store_explicit(&session_state, state, memory_order_release);
    }
    pthread_mutex_unlock(&start_lock);
    return state > 0;
}

/* `text` is the queue's afterwards. */
static void session_push(int type, const char *kind, char *text, const interval_t *interval)
{
    pthread_mutex_lock(&queue_lock);
    if (queue_count == QUEUE) {
        ++queue_lost;
        pthread_mutex_unlock(&queue_lock);
        free(text);
        return;
    }
    event_t *event = &queue[(queue_head + queue_count++) % QUEUE];
    event->type = type;
    event->at = time(NULL);
    event->kind = kind;
    event->text = text;
    if (interval) event->interval = *interval;
    pthread_mutex_unlock(&queue_lock);
    sem_post(&queue_ready);
}

static void session_text(const char *kind, const char *format, ...)
{
    char line[1024];
    va_list ap;
    va_start(ap, format);
    vsnprintf(line, sizeof line, format, ap);
    va_end(ap);
    session_push(E_TEXT, kind, strdup(line), NULL);
}

/* ------------------------------------------------------------------ engine objects */
typedef struct {
    uint32_t screens;                        /* the interface screens' list: head+4 the top node, node+8 its object */
    uint32_t controller, world, map;         /* CAdventureScreen -> CAdventureController -> CWorld -> SAdvMapDesc */
    uint32_t size_x, size_y, underground, name;   /* SAdvMapDesc */
    uint32_t arena, units, release;          /* CCombatArenaScreen -> CCombat, its unit list getter, the list's free */
    uint32_t floors;                         /* CAdventureScreen: 44 bytes a floor, +4 its CGameView; the floor shown at +0x20 */
} engine_t;
#ifndef HOMM5_LEGACY_UI
static const engine_t engine = { 0x00FE719Cu, 0x5F4, 0x18, 0x154, 0x4C, 0x50, 0x54, 0xD4, 0x2A0, 0x00AF4450u, 0x00879240u, 0x94 };
#define SESSION_EDITION "toe"
#else
static const engine_t engine_vanilla = { 0x00F71348u, 0x56C, 0x10, 0x154, 0x50, 0x54, 0x58, 0xD8, 0x280, 0x008275A0u, 0x00C00360u, 0x8C };
static const engine_t engine_hof = { 0x00F89AB4u, 0x578, 0x18, 0x14C, 0x4C, 0x50, 0x54, 0xD4, 0x294, 0x00BC3680u, 0x00A99C10u, 0x8C };
#define SESSION_EDITION HOMM5_EDITION
#define engine (*(HOMM5_EDITION[0] == 'h' ? &engine_hof : &engine_vanilla))
#endif
enum { WORLD_PLAYERS = 0x24, WORLD_DAY = 0x48, PLAYER_PART = 0x1C, PLAYER_HEROES = 0x18,
       PLAYER_TOWNS = 0x98, ARENA_SIDES = 0x8C };

static uint32_t word_at(uint32_t address) { return address && void_vm_readable(address, 4) ? MEM32(address) : 0; }

/* The complete class (or struct) name of an object with a vtable ("CTownScreen@NUI"), and where in it `object` points. */
static int class_name(uint32_t object, char name[80], uint32_t *offset)
{
    uint32_t table = word_at(object), locator = table >= 4 ? word_at(table - 4) : 0;
    *name = 0;
    if (!locator || !void_vm_readable(locator, 16)) return 0;
    uint32_t type = MEM32(locator + 12);
    if (offset) *offset = MEM32(locator + 4);
    if (!type || !void_vm_readable(type, 12) || (memcmp(GPTR(type + 8), ".?AV", 4) && memcmp(GPTR(type + 8), ".?AU", 4))) return 0;
    for (unsigned i = 0; i < 79; ++i) {
        if (!void_vm_readable(type + 12 + i, 1)) break;
        char c = (char)MEM8(type + 12 + i);
        if (!c || (c == '@' && i && name[i - 1] == '@')) { name[c ? i - 1 : i] = 0; return 1; }
        name[i] = c;
        name[i + 1] = 0;
    }
    *name = 0;
    return 0;
}

static int is_class(uint32_t object, const char *expected)
{
    char name[80];
    uint32_t offset;
    return class_name(object, name, &offset) && !offset && !strcmp(name, expected);
}

/* Items of a guest vector of pointers; -1 when it is not one. */
static int vector_count(uint32_t vector, uint32_t limit)
{
    if (!void_vm_readable(vector, 8)) return -1;
    uint32_t begin = MEM32(vector), end = MEM32(vector + 4);
    return end >= begin && !((end - begin) & 3) && (end - begin) / 4 <= limit ? (int)((end - begin) / 4) : -1;
}

typedef struct { uint32_t adventure, battle; int scene; char top[80]; } screens_t;

static void read_screens(screens_t *out)
{
    static const struct { const char *name; int scene; } known[] = {
        { "CAdventureScreen@NUI", S_MAP }, { "CTownScreen@NUI", S_TOWN }, { "CCombatArenaScreen@NUI", S_BATTLE },
        { "CCombatArenaFlybyScreen@NUI", S_BATTLE }, { "CCutsceneScreen@NUI", S_CUTSCENE },
        { "CVideoScreen@NUI", S_CUTSCENE }, { "CDialogSceneScreen@NUI", S_CUTSCENE }, { "CProgressScreen@NUI", S_LOADING },
    };
    memset(out, 0, sizeof *out);
    out->scene = S_START;
    uint32_t head = word_at(engine.screens), node = head ? word_at(head + 4) : 0;
    for (unsigned i = 0; node && node != head && i < 32; ++i) {
        if (!void_vm_readable(node, 12)) return;
        uint32_t object = MEM32(node + 8), part;           /* the list holds the screens' interface part */
        char name[80];
        if (class_name(object, name, &part)) {
            object -= part;
            if (!*out->top) snprintf(out->top, sizeof out->top, "%.*s", (int)strcspn(name, "@"), name);
            if (out->scene == S_START) out->scene = S_MENU;
            for (unsigned k = 0; k < sizeof known / sizeof *known; ++k) {
                if (strcmp(name, known[k].name)) continue;
                if (out->scene == S_MENU) out->scene = known[k].scene;
                if (known[k].scene == S_MAP) out->adventure = object;
                if (k == 2) out->battle = object;
            }
        }
        node = MEM32(node + 4);
    }
}

static uint32_t world_of(uint32_t adventure)
{
    uint32_t controller = adventure ? word_at(adventure + engine.controller) : 0;
    if (!is_class(controller, "CAdventureController@NUI")) return 0;
    uint32_t world = word_at(controller + engine.world);
    return is_class(world, "CWorld@NWorld") ? world : 0;
}

uint32_t void_session_drawn_world(uint32_t scene)
{
    screens_t found;
    read_screens(&found);
    const uint32_t floors = found.adventure ? word_at(found.adventure + engine.floors) : 0;
    if (!floors || !scene || word_at(floors + 44u * word_at(found.adventure + engine.floors + 0x20u) + 4u) != scene) return 0;
    return world_of(found.adventure);
}

static int world_day(uint32_t world)
{
    uint32_t day = world && void_vm_readable(world + WORLD_DAY, 4) ? MEM32(world + WORLD_DAY) : ~0u;
    return day < 100000u ? (int)day : -1;
}

/* Guest text is in the release's code page: Russian releases are the ones that name maps outside ASCII. */
static void guest_text(uint32_t string, char *out, size_t cap)
{
    size_t used = 0;
    *out = 0;
    if (!void_vm_readable(string, 8)) return;
    uint32_t begin = MEM32(string), end = MEM32(string + 4);
    if (end <= begin || end - begin > 400 || !void_vm_readable(begin, end - begin)) return;
    for (; begin < end && used + 3 < cap; ++begin) {
        uint8_t c = MEM8(begin);
        if (!c) break;
        if (c >= 0x80) {
            unsigned u = c >= 0xC0 ? 0x410u + (c - 0xC0u) : c == 0xA8 ? 0x401u : c == 0xB8 ? 0x451u : '?';
            if (u >= 0x80) { out[used++] = (char)(0xC0 | u >> 6); out[used++] = (char)(0x80 | (u & 63)); continue; }
            c = '?';
        }
        out[used++] = c == '"' || c < 32 ? '\'' : (char)c;
    }
    out[used] = 0;
}

/* The map of a world, as "maps/scenario/c2m4" and "176x176x2"; 0 without touching what is not known. */
static int map_text(uint32_t world, char *name, size_t cap, char size[32])
{
    uint32_t map = word_at(world + engine.map);
    if (!world || !is_class(map, "SAdvMapDesc@NDb") || !void_vm_readable(map, engine.name + 8)) return 0;
    uint32_t x = MEM32(map + engine.size_x), y = MEM32(map + engine.size_y);
    if (!x || !y || x > 1024 || y > 1024) return 0;
    snprintf(size, 32, "%ux%ux%d", x, y, MEM8(map + engine.underground) ? 2 : 1);
    guest_text(map + engine.name, name, cap);
    char *cut = strrchr(name, '/');
    if (cut && cut != name) *cut = 0;
    return *name != 0;
}

static void world_text(uint32_t world, char *out, size_t cap)
{
    int day = world_day(world);
    snprintf(out, cap, " map=n/a");
    if (day < 0) return;
    char name[200] = "", size[32] = "n/a";
    map_text(world, name, sizeof name, size);
    int players = vector_count(world + WORLD_PLAYERS, 16), heroes = 0, towns = 0, alive = 0;
    uint32_t list = players > 0 ? MEM32(world + WORLD_PLAYERS) : 0;
    for (int i = 0; i < players; ++i) {
        char type[80];
        uint32_t part = 0, player = word_at(list + 4 * (uint32_t)i);
        if (!class_name(player, type, &part) || strncmp(type, "CPlayer", 7) || (part && part != PLAYER_PART)) continue;
        player += PLAYER_PART - part;
        int h = vector_count(player + PLAYER_HEROES, 256), t = vector_count(player + PLAYER_TOWNS, 256);
        if (h < 0 || t < 0) continue;
        heroes += h;
        towns += t;
        alive += h || t;
    }
    snprintf(out, cap, " map=\"%s\" size=%s day=%d date=%d/%d/%d players=%d heroes=%d towns=%d", *name ? name : "n/a", size,
             day + 1, day / 28 % 12 + 1, day / 7 % 4 + 1, day % 7 + 1, alive, heroes, towns);
}

/* Creature stacks, war machines (not the heroes) of both sides: the engine's own list of an arena's units. The
 * stacks join it when the deployment ends. */
static int battle_stacks(uint32_t screen)
{
    uint32_t arena = word_at(screen + engine.arena);
    if (!is_class(arena, "CCombat@NWorld") || !word_at(word_at(arena + ARENA_SIDES)) || !word_at(word_at(arena + ARENA_SIDES + 4)) ||
        !void_dispatch_find(engine.units)) return -1;
    uint32_t list = void_galloc(12);
    if (!list) return -1;
    MEM32(list) = MEM32(list + 4) = MEM32(list + 8) = 0;
    g_ecx = arena;
    g_edx = list;
    void_call_guest(engine.units, 0, NULL, 0);
    int count = vector_count(list, 200);
    uint32_t items = MEM32(list);
    if (items) void_call_guest(engine.release, 1, &items, 0);
    void_gfree(list);
    return count;
}

/* ------------------------------------------------------------------ settings */
typedef struct { const char *name; char *standard, *shown; uint32_t value; float number; uint8_t level, changes, hidden; } variable_t;
#define VARIABLES 512
static variable_t variables[VARIABLES];
static int variable_count, variables_lost;
static char renderer_name[32], renderer_driver[200];

/* Names, addresses and keys of the player, and what changes by itself while playing. */
static int variable_hidden(const char *name)
{
    static const char *const parts[] = { "name", "login", "pass", "key", "mail", "serial", "nick", "user", "account", "host",
        "server", "address", "_ip", "camera_pos", "editor", "capture", "mission_camera", "window", "ui_open", "last_", "profile" };
    char lower[80];
    size_t i = 0;
    for (; name[i] && i < sizeof lower - 1; ++i) lower[i] = name[i] >= 'A' && name[i] <= 'Z' ? (char)(name[i] + 32) : name[i];
    lower[i] = 0;
    for (i = 0; i < sizeof parts / sizeof *parts; ++i)
        if (strstr(lower, parts[i])) return 1;
    return 0;
}

/* {float, UTF-16 begin, end, capacity}: the text when it is short ASCII, else the number. */
static int value_text(uint32_t value, char *out, size_t cap)
{
    if (!void_vm_readable(value, 12)) return 0;
    uint32_t begin = MEM32(value + 4), end = MEM32(value + 8);
    size_t used = 0;
    if (end > begin && end - begin <= 80 && !((end - begin) & 1) && void_vm_readable(begin, end - begin))
        for (; begin < end && used + 1 < cap; begin += 2) {
            uint16_t c = MEM16(begin);
            if (!c) break;
            if (c <= 32 || c > 126) { used = 0; break; }
            out[used++] = (char)c;
        }
    out[used] = 0;
    if (!used) snprintf(out, cap, "%g", (double)MEMF(value));
    return 1;
}

void void_session_variable(uint32_t name, uint32_t fallback, uint32_t level)
{
    if (level != 2 || !void_vm_readable(name, 8)) return;
    char text[80] = "";
    guest_text(name, text, sizeof text);
    if (!*text) return;
    for (int i = 0; i < variable_count; ++i)
        if (!strcmp(variables[i].name, text)) return;
    if (variable_count == VARIABLES) { ++variables_lost; return; }
    variable_t *v = &variables[variable_count++];
    v->name = strdup(text);
    v->level = (uint8_t)level;
    v->hidden = (uint8_t)variable_hidden(text);
    v->standard = value_text(fallback, text, sizeof text) ? strdup(text) : NULL;
}

/* The picture's settings decide which programs a map needs: a sum over the engine's own variables for them, in any order. */
int void_session_map_line(uint32_t world, char *out, size_t cap)
{
    char name[200] = "", size[32], text[80];
    uint32_t settings = 0;
    if (!is_class(world, "CWorld@NWorld") || !map_text(world, name, sizeof name, size)) return 0;
    for (int i = 0; i < variable_count; ++i) {
        const char *const variable = variables[i].name;
        if (strncmp(variable, "gfx_", 4) && strncmp(variable, "terra_", 6)) continue;
        const uint32_t value = void_port_variable(variable);
        if (!value || !value_text(value, text, sizeof text)) continue;
        uint32_t hash = 2166136261u;
        for (const char *c = variable; *c; ++c) hash = (hash ^ (uint8_t)*c) * 16777619u;
        for (const char *c = text; *c; ++c) hash = (hash ^ (uint8_t)*c) * 16777619u;
        settings += hash;
    }
    const int used = snprintf(out, cap, "%s %s %08x", name, size, settings);
    return used > 0 && (size_t)used < cap;
}

void void_session_renderer(const char *api, const char *driver)
{
    snprintf(renderer_name, sizeof renderer_name, "%s", api);
    snprintf(renderer_driver, sizeof renderer_driver, "%s", driver);
}

typedef struct { char *text; size_t used, line; } passport_t;
#define PASSPORT 16384u
/* Fields of one [session] line after another; a line ends before 900 characters. */
static void passport_add(passport_t *p, const char *title, const char *name, const char *value)
{
    size_t length = strlen(name) + strlen(value) + 2;
    if (p->used + length + strlen(title) + 2 >= PASSPORT) return;
    if (!p->line || p->line + length > 900) {
        if (p->used) p->text[p->used++] = '\n';
        p->line = (size_t)snprintf(p->text + p->used, PASSPORT - p->used, "%s", title);
        p->used += p->line;
    }
    int n = snprintf(p->text + p->used, PASSPORT - p->used, " %s=%s", name, value);
    p->used += (size_t)n;
    p->line += (size_t)n;
}

/* "2.0" is the default 2 */
static int same_value(const char *a, const char *b)
{
    char *end_a, *end_b;
    double x = strtod(a, &end_a), y = strtod(b, &end_b);
    return !strcmp(a, b) || (end_a != a && end_b != b && !*end_a && !*end_b && x == y);
}

static void passport_write(uint32_t width, uint32_t height)
{
    passport_t p = { .text = malloc(PASSPORT) };
    if (!p.text) return;
    char text[256];
    int w = 0, h = 0;
    float ui, render;
    if (void_android_display_size) void_android_display_size(&w, &h);
    void_port_scales(&ui, &render);
    snprintf(text, sizeof text, "%s driver=\"%s\" display=%dx%d@%.0f picture=%ux%u ui_scale=%g render_scale=%g", renderer_name,
             renderer_driver, w, h, (double)void_port_display_rate(), width, height, (double)ui, (double)render);
    passport_add(&p, "edition=" SESSION_EDITION, "renderer", text);
    p.line = 0;
    int shown = 0;
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < variable_count; ++i) {
            variable_t *v = &variables[i];
            if (v->hidden) continue;
            if (!pass) {
                v->value = void_port_variable(v->name);
                if (!v->value || !value_text(v->value, text, sizeof text)) { v->value = 0; continue; }
                v->number = MEMF(v->value);
                v->shown = strdup(text);
                ++shown;
                passport_add(&p, "settings", v->name, text);
            } else if (v->value && v->shown && v->standard && !same_value(v->shown, v->standard)) {
                snprintf(text, sizeof text, "%.80s(default:%.80s)", v->shown, v->standard);
                passport_add(&p, "changed", v->name, text);
            }
        }
        p.line = 0;
    }
    if (!shown) passport_add(&p, "settings", "read", "n/a");
    session_push(E_TEXT, "session", p.text, NULL);
}

/* Once a second: a changed setting. One that keeps changing is state, not a setting: named a few times only. */
static void settings_follow(void)
{
    char text[80];
    for (int i = 0; i < variable_count; ++i) {
        variable_t *v = &variables[i];
        if (!v->value || v->changes >= 8 || !value_text(v->value, text, sizeof text) || !v->shown || !strcmp(text, v->shown)) continue;
        session_text("session", "setting %s: %s -> %s%s", v->name, v->shown, text, ++v->changes == 8 ? " (further changes not shown)" : "");
        free(v->shown);
        v->shown = strdup(text);
    }
}

/* ------------------------------------------------------------------ the game's thread */
static interval_t current;
static void_session_frame_t last_frame;
static void_perf_count last_work[VOID_PERF_COUNT];
static uint64_t ai_total, last_ai, last_loader, ai_seen, loading_at, scene_since, poll_at, facts_at, passport_at, last_runq, suspended_at;
static uint32_t scene_hitches, session_hitches, last_faults;
static int scene_now, loading_depth, saving, fresh, passport_done, facts_day = -1, facts_stacks = -1;
static int runq_fd = -1;
static screens_t screens;

static uint64_t runq_wait(void)
{
    char text[96];
    if (runq_fd < 0) return 0;
    ssize_t got = pread(runq_fd, text, sizeof text - 1, 0);
    if (got <= 0) return 0;
    text[got] = 0;
    char *end;
    strtoull(text, &end, 10);
    return strtoull(end, NULL, 10);
}

static uint32_t major_faults(void)
{
    struct rusage usage;
    return getrusage(RUSAGE_THREAD, &usage) ? 0 : (uint32_t)usage.ru_majflt;
}

static void interval_begin(const void_session_frame_t *in)
{
    memset(&current, 0, sizeof current);
    current.from = current.to = *in;
    void_perf_snapshot(current.work_from);
    current.runq_ns = runq_wait();
    current.faults = major_faults();
    current.ai_ns = ai_total;
    current.loader_ns = void_loader_wait_ns();
    current.scene = scene_now;
}

static void interval_end(void)
{
    if (!current.frames) return;
    void_perf_snapshot(current.work_to);
    uint64_t runq = runq_wait();
    current.runq_ns = runq > current.runq_ns ? runq - current.runq_ns : 0;
    current.faults = major_faults() - current.faults;
    current.ai_ns = ai_total - current.ai_ns;
    current.loader_ns = void_loader_wait_ns() - current.loader_ns;
    current.day = facts_day;
    current.stacks = current.scene == S_BATTLE ? facts_stacks : -1;
    current.choice = void_port_fps_limit();
    current.cap = void_port_effective_fps();
    current.hz = void_port_display_rate();
    session_push(E_INTERVAL, NULL, NULL, &current);
    current.frames = 0;
}

static double ms(uint64_t ns) { return (double)ns / 1e6; }

static void hitch(const void_session_frame_t *in, uint64_t wall)
{
    void_perf_count work[VOID_PERF_COUNT];
    void_perf_snapshot(work);
    uint64_t spent[VOID_PERF_COUNT];
    for (int i = 0; i < VOID_PERF_COUNT; ++i) spent[i] = work[i].ns - last_work[i].ns;
    ++current.hitches;
    if (scene_hitches >= HITCHES_PER_SCENE || session_hitches >= HITCHES_PER_SESSION) { ++current.hidden; return; }
    ++scene_hitches;
    ++session_hitches;
    uint64_t runq = runq_wait();
    uint32_t faults = major_faults();
    runq = runq > last_runq && last_runq ? runq - last_runq : 0;
    faults -= last_faults;
    uint64_t file = spent[VOID_PERF_FILE_OPEN] + spent[VOID_PERF_FILE_MAP] + spent[VOID_PERF_FIND] + spent[VOID_PERF_FILE_READ],
             shader = spent[VOID_PERF_SHADER_COMPILE] + spent[VOID_PERF_PROGRAM_LINK] + spent[VOID_PERF_PROGRAM_CACHE],
             texture = spent[VOID_PERF_TEXTURE], ai = ai_total - last_ai, cpu = in->cpu - last_frame.cpu,
             lock = in->wait - last_frame.wait, gpu = in->present - last_frame.present + in->query - last_frame.query,
             loader = void_loader_wait_ns() - last_loader, uploaded = in->textures - last_frame.textures;
    if (runq > wall) runq = wall;
    /* The named kinds of work first (their time is also CPU time), then where the time went. */
    const struct { const char *name; uint64_t ns; } causes[] = {
        { "shader", shader }, { "file", file }, { "texture", texture }, { "ai", ai }, { "lost-cpu", runq }, { "lock", lock }, { "gpu", gpu }, { "loader", loader } };
    const char *cause = saving ? "save" : NULL;
    uint64_t most = wall * 3 / 10;
    for (unsigned i = 0; !saving && i < sizeof causes / sizeof *causes; ++i)
        if (causes[i].ns > most) { most = causes[i].ns; cause = causes[i].name; }
    if (!cause && faults >= 100) cause = "low-memory";
    if (!cause && uploaded >= 8u << 20) cause = "texture";
    if (!cause) cause = cpu * 2 > wall ? "game-cpu" : "unknown";
    session_text("hitch", "ms=%.0f scene=%s cause=%s cpu=%.0f shader=%.0f file=%.0f/%.1fMB texture=%.0f/%.1fMB ai=%.0f gpu=%.0f lock=%.0f "
        "loader=%.0f lost_cpu=%.0f faults=%u%s", ms(wall), scene_names[scene_now], cause, ms(cpu), ms(shader), ms(file),
        (double)(work[VOID_PERF_FILE_READ].bytes - last_work[VOID_PERF_FILE_READ].bytes) / 1048576.0, ms(texture),
        (double)uploaded / 1048576.0, ms(ai), ms(gpu), ms(lock), ms(loader), ms(runq), faults,
        scene_hitches == HITCHES_PER_SCENE ? " (further ones in this scene are only counted)" : "");
}

void void_session_frame(const void_session_frame_t *in)
{
    void_loader_frame();
    if (!session_on()) return;
    if (!atomic_load_explicit(&game_tid, memory_order_relaxed)) {
        atomic_store(&game_tid, (int)syscall(SYS_gettid));
        char path[64];
        snprintf(path, sizeof path, "/proc/self/task/%d/schedstat", atomic_load(&game_tid));
        runq_fd = open(path, O_RDONLY | O_CLOEXEC);
        scene_since = in->now;
        fresh = 1;
    }
    if (atomic_load_explicit(&suspended, memory_order_relaxed)) {
        session_text("session", "resumed after %.0f s", (double)(in->now - suspended_at) / 1e9);
        atomic_store(&suspended, 0);
        fresh = 1;
    }
    atomic_store_explicit(&frames_seen, in->frame, memory_order_relaxed);
    if (in->frame < last_frame.frame) fresh = 1;                       /* new video settings, new device: its counters start at zero */
    int slow = fresh || in->now - last_frame.now > 30000000u;          /* two short reads: only next to long frames */
    if (!fresh) {
        uint64_t wall = in->now - last_frame.now;
        uint32_t bucket = wall < 64000000u ? (uint32_t)(wall / 250000u) : 256u + (uint32_t)((wall - 64000000u) / 4000000u);
        ++current.buckets[bucket < BUCKETS ? bucket : BUCKETS - 1];
        ++current.frames;
        current.draws += in->draws;
        if (wall > current.worst) current.worst = wall;
        if (wall > HITCH_NS && scene_now != S_LOADING && scene_now != S_START) hitch(in, wall);
        current.to = *in;
    }
    if (fresh || scene_now != current.scene || in->now - current.from.now >= INTERVAL_NS) {
        interval_end();
        interval_begin(in);
        fresh = 0;
    }
    if (!(in->frame & 15) || slow) { last_runq = runq_wait(); last_faults = major_faults(); }
    void_perf_snapshot(last_work);
    last_ai = ai_total;
    last_loader = void_loader_wait_ns();
    last_frame = *in;
    saving = 0;
}

void void_session_suspend(void)
{
    if (!session_on() || atomic_load(&suspended) || !last_frame.now) return;
    suspended_at = void_perf_now_ns();
    atomic_store(&suspended, 1);
    interval_end();
    session_text("session", "paused scene=%s", scene_names[scene_now]);
    session_push(E_TOTALS, "pause", NULL, NULL);
}

void void_session_finish(void)
{
    if (atomic_load(&session_state) <= 0) return;
    if (atomic_load(&game_tid) == (int)syscall(SYS_gettid)) interval_end();
    session_push(E_FINISH, "end", NULL, NULL);
    for (int i = 0; i < 50 && !atomic_load(&finished); ++i) usleep(10000);
}

void void_session_loading(int entering)
{
    loading_depth += entering ? 1 : -1;
    loading_at = void_perf_now_ns();
    if (entering) atomic_fetch_add_explicit(&loading_count, 1, memory_order_relaxed);
}

unsigned void_session_loading_count(void) { return atomic_load_explicit(&loading_count, memory_order_relaxed); }

int void_session_between_screens(void)
{
    int scene = atomic_load_explicit(&live_scene, memory_order_relaxed);
    return scene == S_LOADING || scene == S_CUTSCENE;
}

int void_session_on_map(void)
{
    int scene = atomic_load_explicit(&live_scene, memory_order_relaxed);
    return scene == S_MAP || scene == S_AI;
}

/* A computer player's turn takes a step in almost every frame, the next player's follows at once. */
void void_session_ai_time(uint64_t end, uint64_t ns)
{
    ai_total += ns;
    ai_seen = end;
}

void void_session_saving(void) { saving = 1; }

void void_session_scene_poll(void)
{
    if (!session_on()) return;
    uint64_t now = void_perf_now_ns();
    if (now < poll_at) return;
    poll_at = now + SECOND / 4;
    int scene = S_LOADING;
    if (!loading_depth) {
        read_screens(&screens);
        scene = screens.scene;
        if (scene == S_START && loading_at && now - loading_at < SECOND) scene = S_LOADING;
        if (scene == S_MAP && ai_seen && now - ai_seen < 3 * SECOND) scene = S_AI;
    }
    if (scene == S_START) return;
    int entered = scene != scene_now;
    /* Screens change through short states in between: a new scene is announced after it stayed for a poll. */
    static int candidate = -1;
    if (entered && scene != S_LOADING && candidate != scene) { candidate = scene; return; }
    candidate = scene;
    if (scene != S_LOADING && (entered || now >= facts_at)) {
        uint32_t world = world_of(screens.adventure);
        facts_at = now + 5 * SECOND;
        facts_day = world ? world_day(world) + 1 : -1;
        facts_stacks = scene == S_BATTLE && screens.battle && !entered ? battle_stacks(screens.battle) : -1;
        static int announced;                              /* the most so far: named again after the deployment */
        if (entered) announced = 0;
        else if (facts_stacks > announced) { announced = facts_stacks; session_text("scene", "name=battle stacks=%d", facts_stacks); }
    }
    if (entered) {
        char world[400] = "";
        if (scene == S_MAP || scene == S_AI || scene == S_TOWN || (scene == S_BATTLE && screens.adventure))
            world_text(world_of(screens.adventure), world, sizeof world);
        session_text("scene", "name=%s ui=%s%s prev=%s prev_s=%.1f", scene_names[scene], loading_depth ? "loading" : screens.top, world,
                     scene_names[scene_now], (double)(now - scene_since) / 1e9);
        scene_now = scene;
        scene_since = now;
        scene_hitches = 0;
        if (scene == S_BATTLE) facts_at = now + 2 * SECOND;
        atomic_store(&live_scene, scene);
    }
    if (scene == S_LOADING || now < passport_at) return;
    passport_at = now + SECOND;
    if (passport_done == 2) settings_follow();
    else if (passport_done++) passport_write(last_frame.width, last_frame.height);      /* a second after the first screen: the profile is read */
}

/* ------------------------------------------------------------------ the device, on the log's thread */
static int read_file(const char *path, char *out, size_t cap)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t got = fd < 0 ? -1 : read(fd, out, cap - 1);
    if (fd >= 0) close(fd);
    while (got > 0 && (out[got - 1] == '\n' || out[got - 1] == ' ')) --got;
    out[got > 0 ? got : 0] = 0;
    return got > 0;
}

static long read_number(const char *path)
{
    char text[64];
    return read_file(path, text, sizeof text) ? strtol(text, NULL, 10) : -1;
}

#define CLUSTERS 4
#define ZONES 6
static struct {
    int clusters, cpu[CLUSTERS], big;
    long rated[CLUSTERS], limit[CLUSTERS], sum[CLUSTERS], samples;
    char zones[ZONES][64];
    int zone_count, worker_tid, worker_tries;
    const char *gpu_clock, *gpu_load;
} device;

static long cpu_number(int cpu, const char *name)
{
    char path[96];
    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/%s", cpu, name);
    return read_number(path);
}

static void device_open(void)
{
    for (int cpu = 0; cpu < 16 && device.clusters < CLUSTERS; ++cpu) {
        char path[96], text[64];
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpufreq/policy%d/related_cpus", cpu);
        if (!read_file(path, text, sizeof text)) continue;
        int i = device.clusters++;
        device.cpu[i] = cpu;
        device.rated[i] = cpu_number(cpu, "cpuinfo_max_freq");
        if (device.rated[i] > device.rated[device.big]) device.big = i;
    }
    for (int i = 0; i < 64 && device.zone_count < ZONES; ++i) {
        char path[64], type[64];
        snprintf(path, sizeof path, "/sys/class/thermal/thermal_zone%d/type", i);
        if (!read_file(path, type, sizeof type)) continue;
        for (char *c = type; *c; ++c) if (*c >= 'A' && *c <= 'Z') *c += 32;
        if (!strstr(type, "cpu") && !strstr(type, "soc") && !strstr(type, "gpu") && !strstr(type, "cluster") && !strstr(type, "ap_")) continue;
        snprintf(path, sizeof path, "/sys/class/thermal/thermal_zone%d/temp", i);
        if (read_number(path) > 0) snprintf(device.zones[device.zone_count++], sizeof device.zones[0], "%s", path);
    }
    static const char *const clocks[] = { "/sys/class/kgsl/kgsl-3d0/gpuclk", "/sys/kernel/gpu/gpu_clock", "/sys/kernel/ged/hal/current_freqency" };
    static const char *const loads[] = { "/sys/class/kgsl/kgsl-3d0/gpu_busy_percentage", "/sys/kernel/gpu/gpu_busy", "/sys/kernel/ged/hal/gpu_utilization" };
    for (unsigned i = 0; i < 3; ++i) {
        if (!device.gpu_clock && read_number(clocks[i]) >= 0) device.gpu_clock = clocks[i];
        if (!device.gpu_load && read_number(loads[i]) >= 0) device.gpu_load = loads[i];
    }
}

static void device_sample(void)
{
    for (int i = 0; i < device.clusters; ++i) device.sum[i] += cpu_number(device.cpu[i], "scaling_cur_freq");
    ++device.samples;
}

/* CPU time of the renderer's worker so far. */
static uint64_t worker_cpu(void)
{
    char path[64], text[96];
    if (!device.worker_tid && device.worker_tries < 6) {
        ++device.worker_tries;
        DIR *tasks = opendir("/proc/self/task");
        for (struct dirent *entry; tasks && (entry = readdir(tasks));) {
            snprintf(path, sizeof path, "/proc/self/task/%.12s/comm", entry->d_name);
            if (*entry->d_name != '.' && read_file(path, text, sizeof text) && !strcmp(text, "h5r-submit")) device.worker_tid = atoi(entry->d_name);
        }
        if (tasks) closedir(tasks);
    }
    if (!device.worker_tid) return 0;
    snprintf(path, sizeof path, "/proc/self/task/%d/schedstat", device.worker_tid);
    if (!read_file(path, text, sizeof text)) { device.worker_tid = device.worker_tries = 0; return 0; }
    return strtoull(text, NULL, 10);
}

static long memory_mb(const char *text, const char *name)
{
    const char *at = strstr(text, name);
    return at ? strtol(at + strlen(name), NULL, 10) / 1024 : -1;
}

/* ------------------------------------------------------------------ lines and totals */
enum { B_LIMITER, B_GPU, B_GAME, B_RENDER, B_STARVED, B_MIXED, B_COUNT };
static const char *const bound_names[B_COUNT] = { "limiter", "gpu", "cpu-game", "cpu-render", "cpu-starved", "mixed" };

typedef struct {
    double seconds, bound[B_COUNT];
    uint32_t frames, hitches, buckets[BUCKETS];
    uint64_t worst;
    float hottest;
} total_t;
static total_t totals[S_COUNT];
static uint64_t session_from;
static int hot_minute = -1;

static double bucket_ms(unsigned i) { return i < 256 ? (i + .5) * .25 : 64. + (i - 256 + .5) * 4.; }

static double percentile16(const uint16_t *buckets, uint32_t frames, double q, uint64_t worst)
{
    uint32_t want = (uint32_t)ceil(frames * q), seen = 0;
    for (unsigned i = 0; i < BUCKETS; ++i) if ((seen += buckets[i]) >= want) return i < BUCKETS - 1 ? bucket_ms(i) : (double)worst / 1e6;
    return (double)worst / 1e6;
}

static double percentile32(const uint32_t *buckets, uint32_t frames, double q, uint64_t worst)
{
    uint32_t want = (uint32_t)ceil(frames * q), seen = 0;
    for (unsigned i = 0; i < BUCKETS; ++i) if ((seen += buckets[i]) >= want) return i < BUCKETS - 1 ? bucket_ms(i) : ms(worst);
    return ms(worst);
}

static const char *clock_text(time_t at, char out[16])
{
    struct tm tm;
    localtime_r(&at, &tm);
    strftime(out, 16, "%H:%M:%S", &tm);
    return out;
}

static void totals_write(time_t at, const char *why)
{
    char clock[16];
    static total_t all;
    memset(&all, 0, sizeof all);
    for (int s = 1; s <= S_COUNT; ++s) {
        const total_t *t = s < S_COUNT ? &totals[s] : &all;
        if (s < S_COUNT) {
            if (!t->frames) continue;
            if (s != S_LOADING) {
                all.seconds += t->seconds; all.frames += t->frames; all.hitches += t->hitches;
                if (t->worst > all.worst) all.worst = t->worst;
                if (t->hottest > all.hottest) all.hottest = t->hottest;
                for (unsigned i = 0; i < BUCKETS; ++i) all.buckets[i] += t->buckets[i];
                for (int b = 0; b < B_COUNT; ++b) all.bound[b] += t->bound[b];
            }
            if (t->seconds < 10. && !t->hitches) continue;
        } else if (!t->frames) break;
        int bound = 0;
        for (int b = 1; b < B_COUNT; ++b) if (t->bound[b] > t->bound[bound]) bound = b;
        char hot[32] = "no", heat[16] = "n/a";
        if (hot_minute >= 0) snprintf(hot, sizeof hot, "since-min-%d", hot_minute);
        if (t->hottest > 0) snprintf(heat, sizeof heat, "%.1f", (double)t->hottest);
        void_log("[total] t=%s why=%s scene=%s min=%.1f fps=%.1f p50=%.1f p95=%.1f p99=%.1f worst=%.0f hitches=%u bound=%s(%.0f%%) hot=%s battery_max=%s",
                 clock_text(at, clock), why, s < S_COUNT ? scene_names[s] : "all", t->seconds / 60., t->frames / t->seconds,
                 percentile32(t->buckets, t->frames, .5, t->worst), percentile32(t->buckets, t->frames, .95, t->worst), percentile32(t->buckets, t->frames, .99, t->worst),
                 ms(t->worst), t->hitches, bound_names[bound], t->bound[bound] / t->seconds * 100., hot, heat);
    }
}

static void interval_write(time_t at, const interval_t *in)
{
    static uint64_t worker_before;
    double wall = (double)(in->to.now - in->from.now), seconds = wall / 1e9;
    uint64_t worker_now = worker_cpu();
    double worker = worker_before && worker_now > worker_before ? (double)(worker_now - worker_before) / wall : -1;
    worker_before = worker_now;
    if (wall <= 0) return;
    if (worker > 1) worker = 1;
    double cpu = (double)(in->to.cpu - in->from.cpu) / wall, lock = (double)(in->to.wait - in->from.wait) / wall,
           gpu = (double)(in->to.gpu - in->from.gpu) / wall, lost = (double)in->runq_ns / wall, fps = in->frames / seconds;
    /* What the frame rate waits for: the player's limit, the GPU by its own timer, a thread that has no
     * time left, a thread that wants to run and gets no core; neither of the CPU threads busy: the GPU. */
    int bound = B_MIXED;
    if (in->cap > 0 && fps >= in->cap * .95) bound = B_LIMITER;
    else if (gpu >= .85) bound = B_GPU;
    else if (cpu + lock >= .85) bound = B_GAME;
    else if (worker >= .85) bound = B_RENDER;
    else if (lost >= .15 && cpu + lock + lost >= .85) bound = B_STARVED;
    else if (cpu + lock <= .6 && worker <= .6 && in->scene != S_START && in->scene != S_LOADING) bound = B_GPU;

    void_device_state state;
    void_perf_device_state(&state);
    char text[4096], clocks[96] = "", heat[16] = "n/a", zone[16] = "n/a", graphics[32] = "n/a", status[16] = "n/a", battery[48] = "n/a", rss[16] = "n/a";
    size_t used = 0;
    int throttled = 0;
    if (!device.samples) device_sample();
    for (int i = 0; i < device.clusters; ++i) {
        long limit = cpu_number(device.cpu[i], "scaling_max_freq");
        long now = device.sum[i] / device.samples;
        used += (size_t)snprintf(clocks + used, sizeof clocks - used, now > 0 ? "%s%ld/%ld" : "%sn/a", i ? "," : "", now / 1000, limit / 1000);
        if (i == device.big && limit > 0 && device.rated[i] > 0 && limit < device.rated[i] / 100 * 95) throttled = 1;
        device.sum[i] = 0;
    }
    device.samples = 0;
    long hottest = 0;
    for (int i = 0; i < device.zone_count; ++i) {
        long value = read_number(device.zones[i]);
        if (value > 1000) value /= 1000;
        if (value > hottest && value < 130) hottest = value;
    }
    if (hottest) snprintf(zone, sizeof zone, "%ld", hottest);
    if (state.battery_temp > -50) snprintf(heat, sizeof heat, "%.1f", (double)state.battery_temp);
    if (state.thermal >= 0) snprintf(status, sizeof status, "%d", state.thermal);
    if (state.battery >= 0) snprintf(battery, sizeof battery, "%d%%%s%s", state.battery, state.plugged > 0 ? ",plugged" : "", state.power_save > 0 ? ",saver" : "");
    if (device.gpu_clock || device.gpu_load) {
        long mhz = device.gpu_clock ? read_number(device.gpu_clock) : -1, load = device.gpu_load ? read_number(device.gpu_load) : -1;
        while (mhz > 5000) mhz /= 1000;
        snprintf(graphics, sizeof graphics, "%ldMHz,%ld%%", mhz, load);
    }
    int hot = state.thermal >= 2 || state.battery_temp >= 42.f || throttled;
    if (hot && hot_minute < 0) hot_minute = (int)((in->to.now - session_from) / SECOND / 60);

    total_t *total = &totals[in->scene];
    total->seconds += seconds;
    total->frames += in->frames;
    total->hitches += in->hitches;
    total->bound[bound] += seconds;
    if (in->worst > total->worst) total->worst = in->worst;
    if (state.battery_temp > total->hottest) total->hottest = state.battery_temp;
    for (unsigned i = 0; i < BUCKETS; ++i) total->buckets[i] += in->buckets[i];
    if (seconds < 1. && !in->hitches) return;

    long available = -1, swap = -1, pages = 0, resident = 0;
    if (read_file("/proc/meminfo", text, sizeof text)) { available = memory_mb(text, "MemAvailable:"); swap = memory_mb(text, "SwapFree:"); }
    if (read_file("/proc/self/statm", text, sizeof text) && sscanf(text, "%ld %ld", &pages, &resident) == 2)
        snprintf(rss, sizeof rss, "%ld", resident * (sysconf(_SC_PAGESIZE) / 1024) / 1024);
    char load[64] = "", render[16] = "n/a", measured[16] = "n/a", clock[16];
    if (worker >= 0) snprintf(render, sizeof render, "%.0f%%", worker * 100);
    if (gpu > 0) snprintf(measured, sizeof measured, "%.0f%%", gpu * 100);
    if (in->stacks >= 0) snprintf(load, sizeof load, " stacks=%d", in->stacks);
    if (in->day > 0) snprintf(load + strlen(load), sizeof load - strlen(load), " day=%d", in->day);
    uint64_t file = 0, shader = 0;
    for (int i = VOID_PERF_FILE_OPEN; i <= VOID_PERF_FILE_READ; ++i) file += in->work_to[i].ns - in->work_from[i].ns;
    for (int i = VOID_PERF_SHADER_COMPILE; i <= VOID_PERF_PROGRAM_CACHE; ++i) shader += in->work_to[i].ns - in->work_from[i].ns;
    void_log("[perf] t=%s s=%.1f scene=%s%s fps=%.1f p50=%.1f p95=%.1f p99=%.1f worst=%.0f hitches=%u%s bound=%s "
             "limit=%.0f/%.0f/%.0fHz game=%.0f%% lock=%.0f%% lost=%.0f%% render=%s gpu=%s present=%.0f%% pace=%.0f%% draws=%.0f ai=%.0f loader=%.0f file=%.0f shader=%.0f textures=%.1fMB faults=%u "
             "cpu_mhz=%s gpu_state=%s battery_c=%s soc_c=%s thermal=%s hot=%d mem_free=%ld swap_free=%ld rss=%s battery=%s",
             clock_text(at, clock), seconds, scene_names[in->scene], load, fps, percentile16(in->buckets, in->frames, .5, in->worst),
             percentile16(in->buckets, in->frames, .95, in->worst), percentile16(in->buckets, in->frames, .99, in->worst), ms(in->worst), in->hitches,
             in->hidden ? "+" : "", bound_names[bound], (double)in->cap, (double)in->choice, (double)in->hz, cpu * 100, lock * 100, lost * 100,
             render, measured, (double)(in->to.present - in->from.present + in->to.query - in->from.query) / wall * 100, (double)(in->to.pace - in->from.pace) / wall * 100, (double)in->draws / in->frames, ms(in->ai_ns), ms(in->loader_ns), ms(file),
             ms(shader), (double)(in->to.textures - in->from.textures) / 1048576., in->faults, *clocks ? clocks : "n/a", graphics, heat, zone,
             status, hot, available, swap, rss, battery);
}

static void text_write(time_t at, const char *kind, char *text)
{
    char clock[16];
    clock_text(at, clock);
    for (char *line = text; line && *line;) {
        char *end = strchr(line, '\n');
        if (end) *end = 0;
        void_log("[%s] t=%s %s", kind, clock, line);
        line = end ? end + 1 : NULL;
    }
}

static void *session_main(void *unused)
{
    (void)unused;
    pthread_setname_np(pthread_self(), "h5-session");
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);
    session_from = void_perf_now_ns();
    device_open();
    static event_t event;
    uint64_t totals_at = session_from + TOTALS_NS, moved_at = session_from;
    uint32_t frames = 0;
    int stalled = 0;
    for (;;) {
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec += atomic_load(&suspended) ? 60 : 3;
        int woken = !sem_timedwait(&queue_ready, &until);
        uint64_t now = void_perf_now_ns();
        int have = 0;
        uint32_t lost = 0;
        pthread_mutex_lock(&queue_lock);
        if (queue_count) {
            event = queue[queue_head];
            queue[queue_head].text = NULL;
            queue_head = (queue_head + 1) % QUEUE;
            --queue_count;
            lost = queue_lost;
            queue_lost = 0;
            have = 1;
        }
        pthread_mutex_unlock(&queue_lock);
        if (lost) void_log("[session] %u lines lost", lost);
        if (have) switch (event.type) {
        case E_TEXT: text_write(event.at, event.kind, event.text); free(event.text); break;
        case E_INTERVAL:
            interval_write(event.at, &event.interval);
            if (now >= totals_at) { totals_write(event.at, "5min"); totals_at = now + TOTALS_NS; }
            break;
        case E_TOTALS: totals_write(event.at, event.kind); totals_at = now + TOTALS_NS; break;
        case E_FINISH: totals_write(event.at, event.kind); atomic_store(&finished, 1); return NULL;
        }
        if (woken) continue;
        uint32_t seen = atomic_load(&frames_seen);
        if (seen != frames || atomic_load(&suspended)) { frames = seen; moved_at = now; stalled = 0; if (!atomic_load(&suspended)) device_sample(); }
        else if (seen && !stalled && now - moved_at >= (atomic_load(&live_scene) == S_LOADING ? 120 : 15) * SECOND) {
            char clock[16];
            stalled = 1;
            void_log("[hitch] t=%s no frame for %d s scene=%s", clock_text(time(NULL), clock), (int)((now - moved_at) / SECOND), scene_names[atomic_load(&live_scene)]);
        }
    }
}
