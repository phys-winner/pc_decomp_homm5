/* A window's countdown "redraw the static shadow texture for N frames", which the game forgets to set.
 *
 * NUI::CBaseScreen (every window that shows a 3D scene) has an int, +0x15C in Tribes of the East and +0x154 in Heroes V
 * 1.6. The reader (ToE 0x0066CA80, 1.6 0x006300F0: the window's scene is drawn) turns "above 0" into the request to draw
 * the static casters again (SHADOW_FIT_REQUEST in shadow_fit.c) and counts down. The base constructor (0x0066E450,
 * 0x00631970) sets every neighbour and leaves this one out, the heap does not clear its blocks: the window starts with
 * whatever lay there. In the dumps of 2026-12-22 the battle had 308,338,316 (ToE) and 474,299,756 (1.6), the
 * adventure map of 1.6 70,438,385: thirteen days of a redraw in every frame at 60 fps, 6 to 12 % of the game thread. By
 * luck it was 0 on ToE's map and negative in 1.6's main menu, where the texture is only drawn when something asks.
 *
 * The one place that writes it, the adventure map's handler of the world's event 57 (0x005A5E5E, 0x00574A0E: an object
 * was removed, moved, built), writes 2. A larger value is therefore not a request: it becomes 2 before the window's draw
 * method reads it. So a new window still draws its first two frames in full and the game's own requests stay as they are.
 *
 * What the endless redraw hid: outside the adventure map nothing asks when a static caster (NGScene::CSimplePart whose
 * flags +0x9E have 0x2000) appears, goes or crosses the opacity 0.4 below which it is left out of the texture
 * (0x00C44DC0). These five places set the engine's own counter to 2, as CGameView slot 0xDC does:
 *   made        CGScene slot 0x10 (EAX the part)              gone      CSimplePart slot 0 (the destructor)
 *   opacity     CSetRender +0xC slot 0x34 (id, opacity): the battle fades what hides a unit
 *   fader       CGameView slot 0x50, the view's draw: its CObjectFader list (+0x98) sets opacities in every frame
 *   fade-out    CSetRender +0xC slot 0xC: its list of timed fades (+0x90), empty but for the moment of a fade
 * The list walks read only what the original reads right after. Guest registers, flags and stack are not touched; the
 * original always runs.
 *
 * Hammers of Fate 2.1 has neither the field nor the request: nothing is hooked there.
 * <data>/shadow-redraw-original = 1: nothing is hooked. Read once, at the start: main.c calls the init after
 * void_files_init, which sets the data folder. tests/test_shadow_redraw.py. */
#include "host.h"
#include "native_mode.h"

#define RD_LARGEST     2         /* the largest value the game writes */
#define RD_CASTS       0x2000u   /* part +0x9E: casts a shadow */
#define RD_OPACITY     0.4f      /* 0x3ECCCCCD, the argument of 0x00C44DC0 */

/* X(index, draw method = vtable slot 0x2C, class) */
#ifdef HOMM5_LEGACY_UI   /* Heroes V 1.6 */
#define RD_FIELD       0x154u
#define RD_COUNTER     0x00F2D3C0u
#define RD_MADE        0x00ADEDA0u
#define RD_GONE        0x007DDBD0u
#define RD_SET_OPACITY 0x009548C0u
#define RD_SET_STEP    0x00957A20u
#define RD_VIEW_DRAW   0x00935C30u
#define RD_NODE_TABLE  0x00E306D8u   /* NGScene::CRenderNode */
#define RD_PART_TABLE  0x00E28434u   /* NGScene::CSimplePart */
#define RD_WINDOWS(X) \
    X(0, 0x0051F030u, "CCombatArenaScreen") \
    X(1, 0x005646A0u, "CAdventureScreen") \
    X(2, 0x005E4AE0u, "CTownScreen") \
    X(3, 0x0064F5B0u, "CMainMenuScreen") \
    X(4, 0x0065D5D0u, "CCutsceneScreen") \
    X(5, 0x0065EEF0u, "CCombatArenaFlybyScreen") \
    X(6, 0x00678640u, "CHeroScreen2") \
    X(7, 0x0068E670u, "CHireScreen") \
    X(8, 0x007132B0u, "CDialogSceneScreen") \
    X(9, 0x007332A0u, "CCreatureInfoScreen") \
    X(10, 0x00739210u, "CGhostInfo") \
    X(11, 0x0073DBD0u, "CCreditsScreen") \
    X(12, 0x0074EA00u, "CReplayBattleScreen")
#else   /* Tribes of the East 3.1 */
#define RD_FIELD       0x15Cu
#define RD_COUNTER     0x00F2D3A8u
#define RD_MADE        0x00A8FF40u
#define RD_GONE        0x00A3A7D0u
#define RD_SET_OPACITY 0x00B191F0u
#define RD_SET_STEP    0x00B1C3D0u
#define RD_VIEW_DRAW   0x00B74540u
#define RD_NODE_TABLE  0x00E807D8u   /* NGScene::CRenderNode */
#define RD_PART_TABLE  0x00E6EDD8u   /* NGScene::CSimplePart */
#define RD_WINDOWS(X) \
    X(0, 0x0054A9E0u, "CCombatArenaScreen") \
    X(1, 0x00595490u, "CAdventureScreen") \
    X(2, 0x00617FA0u, "CTownScreen") \
    X(3, 0x00694540u, "CMainMenuScreen") \
    X(4, 0x006A24C0u, "CCutsceneScreen") \
    X(5, 0x006A3EA0u, "CCombatArenaFlybyScreen") \
    X(6, 0x006C1D10u, "CHeroScreen2") \
    X(7, 0x006D9420u, "CHireScreen") \
    X(8, 0x007647A0u, "CDialogSceneScreen") \
    X(9, 0x00788640u, "CCreatureInfoScreen") \
    X(10, 0x0078F0E0u, "CGhostInfo") \
    X(11, 0x007938B0u, "CCreditsScreen") \
    X(12, 0x007AEE70u, "CReplayBattleScreen")
#endif

/* ---- the countdown ---- */
static void settle(const char *window)
{
    static int told;
    uint32_t at = g_ecx + RD_FIELD;
    int32_t left = (int32_t)MEM32(at);
    if (left <= RD_LARGEST) return;
    MEM32(at) = RD_LARGEST;
    if (told < 32) {
        ++told;
        void_log("[shadow-redraw] %s %08X: static shadow countdown %d was never set, now %d", window, g_ecx, (int)left, RD_LARGEST);
    }
}

static void_fn next_draw[13];
#define RD_HOOK(i, va, window) static void draw_##i(void) { settle(window); next_draw[i](); }
RD_WINDOWS(RD_HOOK)

/* ---- the requests the endless redraw hid ---- */
enum { ASK_MADE, ASK_GONE, ASK_OPACITY, ASK_FADER, ASK_FADE_OUT, ASK_COUNT };

static void ask(int why)
{
    static const char *const reason[ASK_COUNT] = { "made", "gone", "opacity", "fader", "fade-out" };
    static uint32_t asked[ASK_COUNT];
    if ((int32_t)MEM32(RD_COUNTER) >= RD_LARGEST) return;
    MEM32(RD_COUNTER) = RD_LARGEST;
    uint32_t n = ++asked[why];
    if (!(n & (n - 1))) void_log("[shadow-redraw] static casters changed (%s): %u", reason[why], n);
}

/* What was last seen under a key. A key not remembered counts as changed; a new caster forgets them all, because an
 * address or an id may come back with another object. */
static struct { uint32_t owner, id, value, age; } seen[64];
static uint32_t seen_age = 1, seen_next;

static int changed(uint32_t owner, uint32_t id, uint32_t value)
{
    for (int i = 0; i < 64; ++i) {
        if (seen[i].owner != owner || seen[i].id != id || seen[i].age != seen_age) continue;
        if (seen[i].value == value) return 0;
        seen[i].value = value;
        return 1;
    }
    uint32_t slot = seen_next++ & 63u;
    seen[slot].owner = owner; seen[slot].id = id; seen[slot].value = value; seen[slot].age = seen_age;
    return 1;
}

static int casts(uint32_t part)
{
    return part && (MEM16(part + 0x9Eu) & RD_CASTS);
}

static void_fn next_made, next_gone, next_set_opacity, next_set_step, next_view_draw;

static void part_made(void)
{
    next_made();
    if (!casts(g_eax)) return;
    ++seen_age;
    ask(ASK_MADE);
}

static void part_gone(void)
{
    if (casts(g_ecx)) ask(ASK_GONE);
    next_gone();
}

static void set_opacity(void)
{
    if (changed(g_ecx, MEM32(g_esp + 4u), MEMF(g_esp + 8u) < RD_OPACITY)) ask(ASK_OPACITY);
    next_set_opacity();
}

static void set_step(void)
{
    uint32_t list = MEM32(g_ecx + 0x90u);
    if (list && MEM32(list) != list) ask(ASK_FADE_OUT);
    next_set_step();
}

static int gone(uint32_t object)   /* CObjectBase: no object, or one that is only kept by weak references */
{
    return !object || (MEM8(object + 7u) & 0x80u);
}

static void view_draw(void)
{
    uint32_t view = g_ecx, list = MEM32(view + 0x98u), hidden = 0;
    if (list) for (uint32_t link = MEM32(list), left = 65536; link != list && left; link = MEM32(link), --left) {
        uint32_t fader = MEM32(link + 8u);
        if (gone(fader)) continue;
        uint32_t node = MEM32(fader + 0x14u);
        if (gone(node) || MEM32(node) != RD_NODE_TABLE) continue;
        uint32_t end = MEM32(node + 0x10u);
        for (uint32_t at = MEM32(node + 0xCu); at < end; at += 4u) {
            uint32_t part = MEM32(at);
            if (part && MEM32(part) == RD_PART_TABLE && casts(part) && MEMF(part + 0xA8u) < RD_OPACITY)
                hidden += (part >> 3) * 2654435761u + 1u;
        }
    }
    if (changed(view, 0, hidden)) ask(ASK_FADER);
    next_view_draw();
}

static int hook(uint32_t va, void_fn *next, void_fn fn)
{
    *next = void_dispatch_find(va);
    if (!*next) return 0;
    void_dispatch_add(va, fn);
    return 1;
}

void void_shadow_redraw_init(void)
{
    static void_native_mode_cache original = VOID_NATIVE_MODE_CACHE_INIT;
#ifdef HOMM5_LEGACY_UI
    if (HOMM5_EDITION[0] != 'v') {
        void_log("[shadow-redraw] %s has no static shadow countdown: nothing hooked", HOMM5_EDITION);
        return;
    }
#endif
    if (void_native_mode_get(&original, "shadow-redraw-original", "[shadow-redraw] original=%d")) return;
    int windows = 0, events = 0;
#define RD_INSTALL(i, va, window) windows += hook(va, &next_draw[i], draw_##i);
    RD_WINDOWS(RD_INSTALL)
    events += hook(RD_MADE, &next_made, part_made);
    events += hook(RD_GONE, &next_gone, part_gone);
    events += hook(RD_SET_OPACITY, &next_set_opacity, set_opacity);
    events += hook(RD_SET_STEP, &next_set_step, set_step);
    events += hook(RD_VIEW_DRAW, &next_view_draw, view_draw);
    void_log("[shadow-redraw] countdown +0x%X settled in %d of 13 windows, %d of 5 caster events watched", RD_FIELD, windows, events);
}
