/* The warm-up behind a map load: every part of a floor once instead of 100 pictures.
 *
 * The last step of a load (ToE 0x0058CFF0, Heroes V 1.6 0x0055CD90, Hammers of Fate 0x00573DD0; once per floor) draws the
 * adventure scene for 10 x 10 cameras above the map, each an orthographic view of 40 x 40 units, all in one frame that
 * nobody sees. Its use: what is made on first use is there before the map appears.
 *
 * What of it lasts is the first update of every part of the scene, in the traversal: its models are loaded and unpacked and
 * its vertices prepared. Without that each jump of the camera to new ground costs some 60 ms more. The rest is done again
 * on the map in any case: combined vertex buffers are given back when their part leaves the view, the textures of a part
 * arrive with its update. The programs of what is drawn last as well: next to nothing when an earlier start has left them
 * in the program cache, 50 ms and more each, some fifteen for a map, when they must be built.
 *
 * So every view is drawn as in the original until a map's warm-up has run in full once with the programs as they are kept
 * now. A record beside these programs says so (see record_read): it goes away together with them, and what it does not
 * name is not known. From then on, for this map and any save of it, the first view of a floor stands for all: the traversal (cull_native.c) takes the ground of the 100 cameras for its
 * clipper, brings every part up to date and puts nothing on the lists, so nothing is drawn. The other 99 calls return at
 * once. Everything around the draw method runs 100 times as before: the cameras, the scene's own update with the creation
 * of the pending parts, the loading bar.
 *
 * A view of the warm-up is known by two things together: the camera handed to CGameView's draw (vtable slot 0x50, its
 * argument's first member) lies in the frame of the warm-up function, at a fixed distance from that argument; and its
 * first matrix is the projection of 40 x 40 units with a depth of -1000 to 1000. No other picture of the game is
 * touched, and nothing of the guest's memory is written here.
 *
 * <data>/map-warmup-original = 1: every view is drawn in full in any case (A/B and rollback); read once per warm-up.
 * tests/test_map_warmup.py; the traversal's part of it: tests/test_cull_native.py. */
#include "host.h"
#include "native_mode.h"
#include "map_warmup_native.h"
#include "perf_diag.h"
#include "session_log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The draw method, and the camera's address less that of the draw's argument:
 * both lie in the stack frames of the warm-up and of the window's "draw the scene" (ToE 0x0066CA80, 0x006300F0, 0x00635760). */
typedef struct { uint32_t draw, camera, start; } mw_layout;     /* start: see world_of_load */
#ifdef HOMM5_LEGACY_UI
static const mw_layout mw_vanilla = {0x00935C30u, 0x798u, 0x005701C0u}, mw_hof = {0x004814C0u, 0x790u, 0x00587E90u};
#define MW_LAYOUT (HOMM5_EDITION[0] == 'v' ? &mw_vanilla : &mw_hof)
#else
static const mw_layout mw_toe = {0x00B74540u, 0x794u, 0x005A1A50u};
#define MW_LAYOUT (&mw_toe)
#endif

int void_map_warmup_on;
#define VIEWS 100u               /* of a floor */

static struct { uint32_t world, views, scenes, scene[4], here; uint64_t begun, last; int original; const char *why; } run;
static void_fn next_draw, next_start;
static uint32_t camera_at, command;

/* The cameras stand at 0, 40 .. 360 in both directions and see 20 units to each side. */
int void_map_warmup_ground(float matrix[16], float planes[][4])
{
    static const float side[4][4] = {{1, 0, 0, 20}, {-1, 0, 0, 380}, {0, 1, 0, 20}, {0, -1, 0, 380}};
    for (int i = 0; i < 16; ++i) matrix[i] = i % 5 ? 0.0f : 1.0f;
    memcpy(planes, side, sizeof side);
    return 4;
}

static int near_to(float value, float wanted, float tolerance)
{
    const float d = value - wanted;
    return d <= tolerance && d >= -tolerance;
}

/* 2 / 40, 2 / 40, 1 / 2000 on the diagonal, the depth's offset 1000 / 2000 at the end of its row */
static int warm_camera(uint32_t argument)
{
    const uint32_t camera = MEM32(argument);
    if (camera != argument + camera_at) return 0;
    return near_to(MEMF(camera), 0.05f, 1e-6f) && near_to(MEMF(camera + 0x14u), 0.05f, 1e-6f)
        && near_to(MEMF(camera + 0x28u), 0.0005f, 1e-8f) && near_to(MEMF(camera + 0x2Cu), 0.5f, 1e-5f)
        && MEMF(camera + 0x3Cu) == 1.0f;
}

/* ---- the record of maps whose warm-up has been drawn in full ----
 * map-warmup.txt in the folder of the kept programs: "map-warmup 1 <engine build> <driver> <how much is kept>", then a line
 * per map, the last one first. It counts for the same build and driver and as long as nothing of what was kept is gone.
 * The line of a map names its size and the picture's settings too, since they choose the programs. */
enum { RECORD_MAPS = 256, RECORD_BYTES = 1 << 17, RECORD_LINE = 320 };
static struct { char path[1200], head[160], map[RECORD_LINE]; uint64_t kept; } record;

/* android/render/h5r_host.c; the shell build has no native renderer and draws every view */
const char *h5r_programs_kept(uint64_t *driver, uint64_t *amount) __attribute__((weak));

static int record_place(void)
{
    uint64_t driver = 0;
    const char *const folder = h5r_programs_kept ? h5r_programs_kept(&driver, &record.kept) : NULL;
    if (!folder || (size_t)snprintf(record.path, sizeof record.path, "%s/map-warmup.txt", folder) >= sizeof record.path) return 0;
    return (size_t)snprintf(record.head, sizeof record.head, "map-warmup 1 %s %016llx ", void_build_id(), (unsigned long long)driver) < sizeof record.head;
}

/* The maps, each behind a line end, or NULL; to be freed is *text. */
static const char *record_read(char **text, uint64_t *kept)
{
    *text = NULL;
    FILE *const f = fopen(record.path, "rb");
    if (!f) return NULL;
    char *const all = *text = calloc(1, RECORD_BYTES);
    const size_t head = strlen(record.head);
    if (all && !fread(all, 1, RECORD_BYTES - 1, f)) *all = 0;
    fclose(f);
    if (!all || strncmp(all, record.head, head)) return NULL;
    char *end;
    *kept = strtoull(all + head, &end, 10);
    return end != all + head && *end == '\n' && *kept <= record.kept ? end : NULL;
}

/* the first line, then the next; 0 at the end. A line cut off counts for nothing. */
static int record_next(const char **at, const char **line, size_t *length)
{
    const char *const end = **at ? strchr(*at + 1, '\n') : NULL;
    if (!end) return 0;
    *line = *at + 1;
    *length = (size_t)(end - *line);
    *at = end;
    return 1;
}

static int same_map(const char *line, size_t length) { return length == strlen(record.map) && !memcmp(line, record.map, length); }

static int record_has(void)
{
    char *text;
    const char *at, *line;
    uint64_t kept;
    size_t length;
    int known = 0;
    for (at = record_read(&text, &kept); at && !known && record_next(&at, &line, &length);) known = same_map(line, length);
    free(text);
    return known;
}

/* All views of a map were drawn, or its record is still good: it comes first, with what is kept now. */
static void record_write(void)
{
    char temporary[sizeof record.path + 4], *text;
    const char *at, *line;
    uint64_t kept = 0;
    size_t length;
    if (!record_place()) return;
    at = record_read(&text, &kept);
    if (!run.original && (!at || kept == record.kept)) { free(text); return; }
    snprintf(temporary, sizeof temporary, "%s.tmp", record.path);
    FILE *const f = fopen(temporary, "wb");
    int good = f && fprintf(f, "%s%llu\n%s\n", record.head, (unsigned long long)record.kept, record.map) > 0;
    for (int maps = 1; good && at && maps < RECORD_MAPS && record_next(&at, &line, &length);)
        if (!same_map(line, length)) { good = fwrite(line, 1, length + 1, f) == length + 1; ++maps; }
    if (f && fclose(f)) good = 0;
    if (!good || rename(temporary, record.path)) unlink(temporary);
    free(text);
}

/* NULL, or why every view has to be drawn */
static const char *reason(uint32_t world)
{
    *record.map = 0;
    if (!record_place()) return " (every view: programs are not kept)";
    if (!void_session_map_line(world, record.map, sizeof record.map) || strchr(record.map, '\n')) { *record.map = 0; return " (every view: which map is not known)"; }
    return record_has() ? NULL : " (every view: first time with the programs kept now)";
}

static void finish(void)
{
    if (*record.map && run.views == VIEWS * run.scenes) record_write();
    void_log("[map-warmup] %u views of %u scenes in %u ms%s", run.views, run.scenes,
             (unsigned)((run.last - run.begun) / 1000000u), run.why ? run.why : "");
    memset(&run, 0, sizeof run);
}

static int listed(uint32_t scene)
{
    for (uint32_t i = 0; i < run.scenes; ++i) if (run.scene[i] == scene) return 1;
    return 0;
}

/* The CWorld that is loaded, 0 when it cannot be told. The CAdventureScreen is in EBP where the draw method is called, but
 * the generated code hands over EAX, ECX, EDX and ESP at a dispatched call and nothing else: g_ebp is some older value.
 * A new map: a command, called through its vtable with itself in ECX, makes the screen of the world it holds and draws the
 * warm-up of all floors. A save: there the original takes the screen out of its list of screens. */
static uint32_t world_of_load(uint32_t scene) { return command ? MEM32(command + 0x10u) : void_session_drawn_world(scene); }

/* This view is not of the load the last one was of, though no other picture lies between them: a floor that has had its
 * views, or one of another world. Not a matter of time: preparing the second floor alone can take seconds. */
static int another_load(uint32_t scene)
{
    return listed(scene) ? scene != run.scene[run.scenes - 1u] || run.here == VIEWS : world_of_load(scene) != run.world;
}

static int first_of_scene(uint32_t scene)
{
    if (listed(scene)) return 0;
    if (run.scenes < sizeof run.scene / sizeof *run.scene) run.scene[run.scenes++] = scene;
    run.here = 0;
    return 1;
}

/* The first view of a load. What a map's settings are is asked of the engine, which is a guest call; the draw method gets
 * the machine as it was handed over: registers, flags, x87. */
static void begin(uint32_t scene)
{
    void_native_mode_cache original = VOID_NATIVE_MODE_CACHE_INIT;
    void_regs machine;
    void_regs_save(&machine);
    if (run.views) finish();
    run.world = world_of_load(scene);
    run.why = reason(run.world);
    if (void_native_mode_get(&original, "map-warmup-original", "[map-warmup] original=%d")) run.why = " (original)";
    run.original = run.why != NULL;
    run.begun = void_monotonic_ns();
    void_regs_load(&machine);
}

static void draw(void)
{
    if (__builtin_expect(!warm_camera(MEM32(g_esp + 4u)), 1)) {
        if (__builtin_expect(run.views != 0, 0)) finish();
        next_draw();
        return;
    }
    if (!run.views || another_load(g_ecx)) begin(g_ecx);
    const int first = first_of_scene(g_ecx);
    ++run.views; ++run.here;
    if (first || run.original) {
        void_map_warmup_on = run.original ? 0 : 3;
        next_draw();
        void_map_warmup_on = 0;
    } else {
        g_esp += 8u;                                           /* RET 4 */
    }
    run.last = void_monotonic_ns();
}

static void start(void)
{
    const uint32_t outer = command;
    if (run.views) finish();
    command = g_ecx;
    next_start();
    command = outer;
    if (run.views) finish();
}

void void_map_warmup_init(void)
{
    const mw_layout *const layout = MW_LAYOUT;
    next_draw = void_dispatch_find(layout->draw);
    if (!next_draw) return;
    camera_at = layout->camera;
    void_dispatch_add(layout->draw, draw);
    next_start = void_dispatch_find(layout->start);
    if (next_start) void_dispatch_add(layout->start, start);
}
