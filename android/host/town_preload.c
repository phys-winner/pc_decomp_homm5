/* Shared UI roots and edition-validated town arena shares.
 * ToE 3.1: warm parsed town-screen DB objects incrementally on the game thread.
 * No native override: 005A1A50 is CCreateAdvScreen's virtual slot 7.
 * Direct calls (notably 00598F90) cannot be intercepted by dispatch hooks.
 * 005A1BA6 pushes the adventure interface through 00838B90 / 0088B890:
 * FE719C is a circular list, node+8 = interface. A progress screen can sit
 * above it, so inspect the bounded list rather than only its last entry.
 * DB C6DCB0 returns a borrowed pointer; the DB path table owns its +4 ref.
 */
#include "host.h"
#include <string.h>
#include <time.h>

static void_fn original_create, original_after_load;
static unsigned ui_loaded, types_logged;

static void skipped(const char *reason)
{
    void_log("[town-preload] skipped: %s", reason);
}

static int readable(uint32_t p, uint32_t size)
{
    return p && (uint64_t)p + size <= UINT32_MAX && void_vm_readable(p, size);
}

/* MSVC x86 RTTI uses absolute guest VAs, including for interface vtables.
 * Copy the bounded name into host storage before using any string helpers. */
static int type_name(uint32_t object, char name[128])
{
    strcpy(name, "<invalid RTTI>");
    if (!readable(object, 4)) return 0;
    uint32_t table = MEM32(object);
    if (table < 4 || !readable(table - 4, 4)) return 0;
    uint32_t col = MEM32(table - 4);
    if (!readable(col, 16)) return 0;
    uint32_t td = MEM32(col + 12);
    if (!readable(td, 9)) return 0;
    char copy[128];
    for (unsigned i = 0; i < sizeof copy; ++i) {
        if (!readable(td, 9 + i)) return 0;
        copy[i] = (char)MEM8(td + 8 + i);
        if (!copy[i]) {
            if (i < 4 || strncmp(copy, ".?AV", 4)) return 0;
            memcpy(name, copy, i + 1);
            return 1;
        }
    }
    return 0;
}

static int expected_type(uint32_t object, const char *part, char name[128])
{
    if (type_name(object, name) && strstr(name, part)) return 1;
    void_log("[town-preload] skipped: unexpected type %s", name);
    return 0;
}

static uint32_t method(uint32_t object, uint32_t offset)
{
    if (!readable(object, 4)) return 0;
    uint32_t table = MEM32(object);
    if (!readable(table, offset + 4)) return 0;
    uint32_t fn = MEM32(table + offset);
    return readable(fn, 1) && void_dispatch_find(fn) ? fn : 0;
}

#ifdef HOMM5_LEGACY_UI
/* Edition layout: Vanilla defaults; HoF contract replaces this exact block. */
enum { town_secondary_offset = 0xF8, screen_layer_offset = 0xAC,
       screen_player_offset = 0x56C };
#define TOWN_COMPLETE_VTABLE 0x00DF1060u
#define TOWN_SECONDARY_VTABLE 0x00DF0EDCu
#endif

static uint32_t adventure_screen(void)
{
    if (!readable(0x00FE719Cu, 4)) return 0;
    uint32_t head = MEM32(0x00FE719Cu);
    if (!readable(head, 12)) return 0;
    uint32_t node = MEM32(head + 4);
    for (unsigned i = 0; node != head && i < 64; ++i) {
        if (!readable(node, 12)) return 0;
        uint32_t object = MEM32(node + 8);
        /* Same virtual-base conversion and RTTI cast as touch_engine.c.
         * The interface's vbtable+4 selects its CRefCounted base. */
        if (!readable(object, 8)) return 0;
        uint32_t table = MEM32(object + 4);
        if (!readable(table, 8)) return 0;
        uint32_t base = object + 4 + MEM32(table + 4);
        if (!readable(base, 4) || !readable(MEM32(base), 4)) return 0;
        const uint32_t args[] = {base, 0, 0x00F272C0u, 0x00F323A8u, 0};
        uint32_t screen = void_call_guest(0x00D119FCu, 5, args, 0);
        #ifndef HOMM5_LEGACY_UI
        if (readable(screen, 0xB8) && MEM32(screen) == 0x00E230E4u) return screen;
#else
        if (readable(screen, screen_player_offset + 4) && MEM32(screen) == 0x00E230E4u) return screen;
#endif
        node = MEM32(node + 4);
    }
    return 0;
}

typedef struct {
    uint32_t share;
    unsigned ui_bit, rounds;
#ifdef HOMM5_LEGACY_UI
    unsigned town_index;
#endif
    int finished;
    char path[4097];
} preload_root;

/* All access is on the guest game thread with the machine lock held. Shares
 * come from the global UI registry / TownTypesInfo table, not town objects.
 * Only the out cell is ours; C6DCB0 does not retain it across calls. */
typedef struct {
    uint32_t db, out, screen, layer;
    preload_root roots[34];
    unsigned count, ui, arenas, towns, frames;
    /* start: job creation (logged); pump_start: the timeout clock. The load
     * hook may be followed by a long frameless phase (scenario dialogs), so
     * the first frame restarts the clock instead of timing out at once. */
    struct timespec start, pump_start;
    const char *trigger;
} preload_work;
static preload_work work, menu_work;
static unsigned menu_attempted;

static double elapsed_ms(const struct timespec *start)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (now.tv_sec - start->tv_sec) * 1000.0 +
           (now.tv_nsec - start->tv_nsec) / 1e6;
}

static void add_root(preload_root *root, uint32_t share, unsigned ui_bit,
                     const char *fallback)
{
    memset(root, 0, sizeof *root);
    root->share = share;
    root->ui_bit = ui_bit;
    snprintf(root->path, sizeof root->path, "%s", fallback);
    if (!readable(share, 0x24)) { root->share = 0; return; }
    uint32_t begin = MEM32(share + 0x14), end = MEM32(share + 0x18);
    uint32_t capacity = MEM32(share + 0x1C);
    if (end <= begin || end - begin > 4096 || capacity <= end ||
        !readable(begin, end - begin + 1) || MEM8(end)) {
        root->share = 0; return;
    }
    memcpy(root->path, GPTR(begin), end - begin + 1);
}

static void finish_job(preload_work *job, const char *reason)
{
    if (!job->trigger) return;
    void_log("[town-preload] (%s) ui %u arenas %u (towns %u) in %.1f ms, %u frames (%s)",
             job->trigger, job->ui, job->arenas, job->towns,
             elapsed_ms(&job->start), job->frames, reason);
    if (job->out) void_gfree(job->out);
    memset(job, 0, sizeof *job);
}

/* A round never waits or drops the machine lock. Returning to the normal loop
 * lets the loader run; repeatedly sleeping here would extend map loading. */
#ifdef HOMM5_LEGACY_UI
/* Borrow only for this round. No town/player/vector is kept across frames. */
static uint32_t legacy_arena(uint32_t screen, unsigned index)
{
    if (!readable(screen, screen_player_offset + 4)) return 0;
    uint32_t player = void_call_guest_this(0x0058D5C0u, screen, 0, NULL);
    char name[128];
    if (!expected_type(player, "Player", name)) return 0;
    uint32_t getter = method(player, 0xC4);
    uint32_t vector = getter ? void_call_guest_this(getter, player, 0, NULL) : 0;
    if (!readable(vector, 8)) return 0;
    uint32_t begin = MEM32(vector), end = MEM32(vector + 4);
    if (end < begin || (end - begin) % 4 || end - begin > 4096 ||
        index >= (end - begin) / 4 || !readable(begin, end - begin)) return 0;
    uint32_t town = MEM32(begin + index * 4);
    if (!expected_type(town, "Town", name)) return 0;
    /* Like ToE, the player's town vector holds the secondary town interface
     * (the ToE path calls its +0x10 directly). Accept a complete object too. */
    uint32_t secondary = town;
    if (MEM32(town) == TOWN_COMPLETE_VTABLE && readable(town, town_secondary_offset + 4))
        secondary = town + town_secondary_offset;
    if (!readable(secondary, 4) || MEM32(secondary) != TOWN_SECONDARY_VTABLE ||
        method(secondary, 0x10) != 0x00CD2460u) {
        static int rejected_logged;
        if (!rejected_logged) {
            rejected_logged = 1;
            void_log("[town-preload] legacy town %08X vtable %08X rejected (%s)", town,
                     readable(town, 4) ? MEM32(town) : 0u, name);
        }
        return 0;
    }
    return void_call_guest_this(0x00CD2460u, secondary, 0, NULL);
}
#endif

static unsigned pump_job(preload_work *job)
{
    unsigned pending = 0;
    for (unsigned i = 0; i < job->count; ++i) {
        preload_root *root = &job->roots[i];
        if (root->finished) continue;
        const char *status = NULL;
        if (elapsed_ms(&job->pump_start) >= 8000.0) status = "timeout";
        else {
            ++root->rounds;
#ifdef HOMM5_LEGACY_UI
            if (!root->ui_bit) root->share = legacy_arena(adventure_screen(), root->town_index);
#endif
            MEM32(job->out) = 0;
            const uint32_t args[] = {job->out, root->share};
            uint32_t result = root->share && readable(root->share, 0x24) ?
                void_call_guest_this(0x00C6DCB0u, job->db, 2, args) : 0;
            if (!(result & 255u)) status = "failed";
            else if (MEM32(job->out)) {
                if (readable(MEM32(job->out), 4)) {
                    status = "ok";
                    if (root->ui_bit) { ui_loaded |= root->ui_bit; ++job->ui; }
                    else ++job->arenas;
                } else status = "failed";
            }
        }
        if (status) {
            root->finished = 1;
            void_log("[town-preload] root %s %s after %u rounds, %.1f ms",
                     root->path, status, root->rounds, elapsed_ms(&job->start));
        } else ++pending;
    }
    return pending;
}

static void finish_preload(const char *reason) { finish_job(&work, reason); }
static unsigned pump_round(void) { return pump_job(&work); }

void void_town_preload_frame(void)
{
    if (!work.out) return;
    void_regs saved;
    void_regs_save(&saved);
    struct timespec frame_start;
    clock_gettime(CLOCK_MONOTONIC, &frame_start);
    /* Find the live screen through its owning interface list before reading
     * saved pointers. Replacement maps can reuse the screen allocation. */
#ifndef HOMM5_LEGACY_UI
    uint32_t screen = adventure_screen();
    if (screen != work.screen || !readable(screen, 0xB8) ||
        MEM32(screen + 0xB4) != work.layer ||
#else
    uint32_t screen = adventure_screen();
    if (screen != work.screen || !readable(screen, screen_player_offset + 4) ||
        MEM32(screen + screen_layer_offset) != work.layer ||
#endif
        !readable(0x0103FFE4u, 4) || MEM32(0x0103FFE4u) != work.db ||
        !readable(work.db, 0x80) || method(work.db, 0x38) != 0x00C6DCB0u) {
        finish_preload("map changed");
    } else {
        if (!work.frames++) work.pump_start = frame_start;
        /* At least one round; the cap also bounds very cheap cached probes.
         * One guest fetch/round is indivisible, so the budget is cooperative. */
        for (unsigned round = 0; round < 64; ++round) {
            if (!pump_round()) { finish_preload("complete"); break; }
            if (elapsed_ms(&frame_start) >= 3.0) break;
        }
    }
    void_regs_load(&saved);
}

static uint32_t ui_share(const char *name)
{
    uint32_t str = void_galloc(12), text = void_galloc((uint32_t)strlen(name) + 1);
    if (!str || !text) {
        if (str) void_gfree(str);
        if (text) void_gfree(text);
        skipped("string allocation failed"); return 0;
    }
    memcpy(GPTR(text), name, strlen(name) + 1);
    void_call_guest_this(0x00401AB0u, str, 1, &text);
    uint32_t begin = MEM32(str), end = MEM32(str + 4), capacity = MEM32(str + 8);
    int valid = end >= begin && end - begin == strlen(name) && capacity > end &&
                readable(begin, end - begin + 1) && !MEM8(end);
    uint32_t entry = valid ? void_call_guest_this(0x007C3CE0u, str, 0, NULL) : 0;
    if (!valid) skipped("invalid constructed UI string");
    /* 0061F21C/0061F221 frees the string's begin using cdecl 00879240.
     * Storage came from the guest allocator, never host free/void_gfree. */
    if (begin && readable(begin, 1)) void_call_guest(0x00879240u, 1, &begin, 0);
    void_gfree(text);
    void_gfree(str);
    if (!readable(entry, 0x30)) { skipped("UI registry entry missing"); return 0; }
    return entry + 0xC;
}


/* UI registry roots outlive maps. This queue owns no adventure screen, player,
 * town or arena references and can run before a map exists. Called only by the
 * main-menu game-thread tick, with the same machine lock as the map pump. */
void void_town_preload_menu_frame(void)
{
    if (menu_attempted && !menu_work.out) return;
    void_regs saved;
    void_regs_save(&saved);
    struct timespec frame_start;
    clock_gettime(CLOCK_MONOTONIC, &frame_start);
    if (!menu_attempted) {
        char path[1200];
        const char *directory = void_data_dir();
        if (!directory || snprintf(path, sizeof path, "%s/town-preload-off", directory) >= (int)sizeof path)
            goto done;
        FILE *flag = fopen(path, "r");
        if (flag) { fclose(flag); menu_attempted = 1; goto done; }
        if (!readable(0x0103FFE4u, 4)) goto done;
        uint32_t db = MEM32(0x0103FFE4u);
        if (!readable(db, 0x80) || method(db, 0x38) != 0x00C6DCB0u) goto done;
        menu_attempted = 1;
        menu_work.trigger = "main-menu";
        menu_work.start = menu_work.pump_start = frame_start;
        menu_work.db = db;
        menu_work.out = void_galloc(4);
        if (!menu_work.out) { finish_job(&menu_work, "allocation failed"); goto done; }
        static const char *names[] = {"N_TOWN_SCREEN_ID", "TOWN_BUILD_SCREEN"};
        for (unsigned i = 0; i < 2; ++i)
            if (!(ui_loaded & (1u << i)))
                add_root(&menu_work.roots[menu_work.count++], ui_share(names[i]), 1u << i, names[i]);
    }
    if (!readable(0x0103FFE4u, 4) || MEM32(0x0103FFE4u) != menu_work.db ||
        !readable(menu_work.db, 0x80) || method(menu_work.db, 0x38) != 0x00C6DCB0u) {
        finish_job(&menu_work, "database changed");
        goto done;
    }
    ++menu_work.frames;
    for (unsigned round = 0; round < 64; ++round) {
        if (!pump_job(&menu_work)) { finish_job(&menu_work, "complete"); break; }
        if (elapsed_ms(&frame_start) >= 3.0) break;
    }
done:
    void_regs_load(&saved);
}

static void preload(const char *trigger)
{
    finish_job(&menu_work, "map started");
    finish_preload("superseded");
    work.trigger = trigger;
    clock_gettime(CLOCK_MONOTONIC, &work.start);
    work.pump_start = work.start;
    unsigned towns = 0;
    char path[1200];
    const char *directory = void_data_dir();
    if (!directory || snprintf(path, sizeof path, "%s/town-preload-off", directory) >= (int)sizeof path) {
        skipped("userdata path unavailable"); goto done;
    }
    FILE *flag = fopen(path, "r");
    if (flag) { fclose(flag); skipped("town-preload-off"); goto done; }
#ifndef HOMM5_LEGACY_UI
    uint32_t screen = adventure_screen();
    if (!screen) { skipped("adventure screen unavailable"); goto done; }
    /* The adventure screen's own local-player getter (thiscall, no args), the
     * same call touch_engine.c makes for the fog check; screen+B4 is the map
     * layer, and [screen+94] slots hold CGameView objects (device W44). */
    uint32_t player = void_call_guest_this(0x0058D5C0u, screen, 0, NULL);
    char player_name[128];
    if (!expected_type(player, "Player", player_name)) goto done;
    uint32_t getter = method(player, 0xC4);
    if (!getter) { skipped("invalid player towns method"); goto done; }
#else
    uint32_t screen = adventure_screen();
    if (!screen) { skipped("adventure screen unavailable"); goto done; }
#endif
    if (!readable(0x0103FFE4u, 4)) { skipped("database global unavailable"); goto done; }
    uint32_t db = MEM32(0x0103FFE4u);
    if (!readable(db, 0x80) || method(db, 0x38) != 0x00C6DCB0u) {
        skipped("database unavailable"); goto done;
    }
    work.db = db;
#ifndef HOMM5_LEGACY_UI
    work.screen = screen;
    work.layer = MEM32(screen + 0xB4);
#else
    work.screen = screen;
    work.layer = MEM32(screen + screen_layer_offset);
#endif
    work.out = void_galloc(4);
    if (!work.out) { skipped("out allocation failed"); goto done; }
    preload_root *roots = work.roots;
    unsigned root_count = 0;
    static const char *names[] = {"N_TOWN_SCREEN_ID", "TOWN_BUILD_SCREEN"};
    for (unsigned i = 0; i < 2; ++i)
        if (!(ui_loaded & (1u << i)))
            add_root(&roots[root_count++], ui_share(names[i]), 1u << i, names[i]);
#ifndef HOMM5_LEGACY_UI
    /* Player interface vt E1A09C (CPlayer+1C) +C4 = 004FB7C0,
     * returning this+98. CTownScreen+220 uses this interface at 0061D40D;
     * +224 is the selected town. Check RTTI before trusting either object. */
    uint32_t vector = void_call_guest_this(getter, player, 0, NULL);
    if (!readable(vector, 8)) { skipped("invalid towns vector"); goto pump; }
    uint32_t begin = MEM32(vector), end = MEM32(vector + 4);
    if (end < begin || (end - begin) % 4 || end - begin > 4096 ||
        (end != begin && !readable(begin, end - begin))) { skipped("invalid towns range"); goto pump; }
    towns = (end - begin) / 4;
    unsigned count = towns < 32 ? towns : 32, seen_count = 0;
    uint32_t seen[32];
    if (towns > 32) skipped("town limit 32");
    for (unsigned i = 0; i < count; ++i) {
        uint32_t town = MEM32(begin + 4 * i);
        char town_name[128];
        int valid = expected_type(town, "Town", town_name);
        if (!types_logged) {
            void_log("[town-preload] types player=%s town=%s", player_name, town_name);
            types_logged = 1;
        }
        if (!valid) continue;
        uint32_t arena = method(town, 0x10);
        if (!arena) { skipped("invalid town arena method"); continue; }
        uint32_t share = void_call_guest_this(arena, town, 0, NULL);
        unsigned j = 0;
        while (j < seen_count && seen[j] != share) ++j;
        if (j != seen_count) continue;
        seen[seen_count++] = share;
        add_root(&roots[root_count++], share, 0, "<invalid arena>");
    }
pump:
#else
    uint32_t player = void_call_guest_this(0x0058D5C0u, screen, 0, NULL);
    char name[128];
    uint32_t getter = expected_type(player, "Player", name) ? method(player, 0xC4) : 0;
    uint32_t vector = getter ? void_call_guest_this(getter, player, 0, NULL) : 0;
    if (readable(vector, 8)) {
        uint32_t begin = MEM32(vector), end = MEM32(vector + 4);
        if (end >= begin && !((end - begin) % 4) && end - begin <= 4096 &&
            (end == begin || readable(begin, end - begin))) {
            towns = (end - begin) / 4;
            for (unsigned i = 0; i < towns && i < 32; ++i) {
                uint32_t share = legacy_arena(screen, i);
                if (!share) continue;
                unsigned j = 0;
                while (j < root_count && roots[j].share != share) ++j;
                if (j != root_count) continue;
                add_root(&roots[root_count], share, 0, "<invalid arena>");
                roots[root_count++].town_index = i;
            }
        }
    }
#endif
    work.count = root_count;
    work.towns = towns;
    /* Exactly one enqueue round at the load hook, even for slow roots. */
    if (pump_round()) return;
done:
    finish_preload("complete");
}

static void create_adventure(void)
{
    original_create();
    void_regs saved;
    void_regs_save(&saved);
    preload("new-map");
    void_regs_load(&saved);
}

static void after_game_load(void)
{
    original_after_load();
    void_regs saved;
    void_regs_save(&saved);
    preload("after-load");
    void_regs_load(&saved);
}

void void_town_preload_init(void)
{
    if (!original_create) {
        original_create = void_dispatch_find(0x005A1A50u);
        if (original_create) void_dispatch_add(0x005A1A50u, create_adventure);
    }
    /* CAfterGameLoadCmd slot 7, vtable E0D904. No direct lifted callers. */
    if (!original_after_load) {
        original_after_load = void_dispatch_find(0x00427190u);
        if (original_after_load) void_dispatch_add(0x00427190u, after_game_load);
    }
}
