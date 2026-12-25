/* The loading picture stays while the map's first undo commit runs.
 *
 * After a load the map's first frame is followed at once by the first commit of the undo journal. It
 * snapshots every object of the world (0050C4A0, ai_undo_native.c), 0.6..4.5 s on a Mali-T830 phone, so
 * the player saw the map and a frozen picture. Here the presents between the loading screen and the
 * second frame after that commit keep the last picture (h5r_present_hold), which is the loading screen with
 * a full bar. Nothing else changes: the game runs, draws and takes input as before.
 *
 * The hold is armed by a present of the loading screen and ends for good, until the next loading screen, with
 * the first of: two frames drawn after the commit; another screen than the adventure map on top (dialog,
 * briefing, film, the next player's turn, battle, menu); a modal window on the map; any touch or mouse event
 * queued since; LOADING_HOLD_NS after the first held frame without a commit. The frame that contains the
 * commit is the long one, so the limit only counts where no commit comes.
 *
 * Marker in the data folder: loading-hold-original, the presents as before. */
#include "host.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#ifndef HOMM5_LEGACY_UI
#define SCREENS 0x00FE719Cu                 /* the interface screens' list: head+4 the top node, node+8 its object */
#define SCREEN_ROOT 0xA0u                   /* CWindowScreen's root window; root+FCh its modal window (touch_scale.c) */
#else                                       /* the same in 1.6 and 2.1 */
#define SCREENS (HOMM5_EDITION[0] == 'h' ? 0x00F89AB4u : 0x00F71348u)
#define SCREEN_ROOT 0x98u
#endif
#define ROOT_MODAL 0xFCu
#define FRAMES_AFTER 2u
#define LOADING_HOLD_NS 2000000000ull

extern _Atomic unsigned void_touch_events;  /* touch_queue.c: input events queued so far */
unsigned void_session_loading_count(void);  /* session_log.c: presents of the loading screen so far */

static _Atomic int committed;
static struct { int armed; uint64_t since; unsigned loading, events, frames, after; } hold;   /* the game's thread */

static const char LOADING[] = "the loading screen";

static uint32_t word(uint32_t va) { return va && void_vm_readable(va, 4) ? MEM32(va) : 0; }

/* NULL while the adventure map is on top without a modal window; else what is there. */
static const char *loading_hold_other(void)
{
    static const char map[] = ".?AVCAdventureScreen@NUI@@", progress[] = ".?AVCProgressScreen@NUI@@";
    const uint32_t head = word(SCREENS), node = head ? word(head + 4u) : 0;
    const uint32_t part = node && node != head ? word(node + 8u) : 0, table = word(part);
    const uint32_t locator = table >= 4u ? word(table - 4u) : 0;
    const uint32_t type = locator ? word(locator + 12u) : 0;
    if (!type || !void_vm_readable(type + 8u, sizeof map)) return "another screen";
    if (!memcmp(GPTR(type + 8u), progress, sizeof progress)) return LOADING;
    if (memcmp(GPTR(type + 8u), map, sizeof map)) return "another screen";
    const uint32_t root = word(part - word(locator + 4u) + SCREEN_ROOT);
    return root && word(root + ROOT_MODAL) ? "a window on the map" : NULL;
}

static int loading_hold_original(void)
{
    static int original = -1;
    if (original < 0) {
        char path[1024];
        const char *dir = void_data_dir();
        const int n = dir ? snprintf(path, sizeof path, "%s/loading-hold-original", dir) : -1;
        original = n > 0 && (size_t)n < sizeof path && access(path, F_OK) == 0;
        void_log("[loading-hold] original=%d", original);
    }
    return original;
}

static void loading_hold_arm(void)
{
    memset(&hold, 0, sizeof hold);
    hold.armed = 1;
    hold.loading = void_session_loading_count();
    hold.events = atomic_load_explicit(&void_touch_events, memory_order_relaxed);
    atomic_store_explicit(&committed, 0, memory_order_relaxed);
}

/* A pending full snapshot has been taken (void_ai_full_snapshot). */
void void_loading_hold_commit(void) { atomic_store_explicit(&committed, 1, memory_order_relaxed); }

/* Before each present: 1 keeps the last picture. */
int void_loading_hold(void)
{
    if (hold.loading != void_session_loading_count()) { loading_hold_arm(); return 0; }     /* the loading screen's own present */
    if (!hold.armed) return 0;
    const uint64_t now = void_monotonic_ns();
    const int done = atomic_load_explicit(&committed, memory_order_relaxed);
    if (!hold.since) hold.since = now;
    const char *end = loading_hold_original() ? "the marker" : loading_hold_other();
    if (end == LOADING) { loading_hold_arm(); return 0; }   /* it still draws, or waits for the player */
    if (!end && hold.events != atomic_load_explicit(&void_touch_events, memory_order_relaxed)) end = "input";
    if (!end && done && hold.after >= FRAMES_AFTER) end = "the commit";
    if (!end && !done && now - hold.since > LOADING_HOLD_NS) end = "the time limit";
    if (end) {
        hold.armed = 0;
        void_log("[loading-hold] ended by %s: %u frames, %.0f ms, commit %d", end, hold.frames, (double)(now - hold.since) / 1e6, done);
        return 0;
    }
    hold.after += done != 0;
    ++hold.frames;
    return 1;
}
