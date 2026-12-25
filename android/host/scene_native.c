/* CSetRender's command maintenance loop. Opaque resource/destructor callbacks
 * keep their original protocol; the three MOV-only getters are local reads.
 * The machine owner also owns the cached per-process choice. */
#define RECOMP_GENERATED_CODE
#define RECOMP_LOCAL_REGS
#include "host.h"
#include <stdio.h>
#include "native_mode.h"

extern void sub_00B1C300(void);
extern void sub_008C6150(void);
extern void sub_008790B0(void);
extern void sub_0087BD50(void);
extern void sub_00B1BB90(void);

typedef struct scene_link {
    uint32_t next, previous, command;
} scene_link;

typedef struct scene_command {
    uint32_t methods;
    uint8_t references[4];
    uint32_t weak_references;
    uint8_t ready, reserved[3];
    uint32_t eligible_at, expires_at;
    uint8_t data[0x44 - 0x18];
    uint32_t generation;
} scene_command;

_Static_assert(sizeof(scene_link) == 12, "original command-list node");
_Static_assert(offsetof(scene_command, generation) == 0x44, "original command layout");
#define SCENE_LINK(va) ((scene_link *)GPTR(va))
#define SCENE_COMMAND(va) ((scene_command *)GPTR(va))

/* Production callbacks do not consume flags. Protocol-check builds publish
 * them all, so retain the original lazy representation at those boundaries. */
#ifdef RECOMP_PROTOCOL_CHECK
#define SCENE_CMP(a, b) do { _flag_a = (a); _flag_b = (b); \
    _cf = _flag_a < _flag_b; _flag_k = FK_CMP; } while (0)
#define SCENE_TEST(a, b) do { _flag_a = (a); _flag_b = (b); \
    _cf = 0; _flag_k = FK_TEST; } while (0)
#define SCENE_BYTE_TEST(a, b) do { _flag_a = (uint32_t)(a) << 24; \
    _flag_b = (uint32_t)(b) << 24; _cf = 0; _flag_k = FK_NARROW(FK_TEST, 24); } while (0)
#define SCENE_ADD(a, b) do { _flag_a = (a); _flag_b = (b); \
    _cf = (uint32_t)(_flag_a + _flag_b) < _flag_a; _flag_k = FK_ADD; } while (0)
#define SCENE_LEAF_PUBLISH() do { RECOMP_FLAGS_OUT(); RECOMP_PUBLISH(0xFFu); } while (0)
#define SCENE_LEAF_EXIT() RECOMP_PUBLISH(0xFFu)
#else
#define SCENE_CMP(a, b) ((void)0)
#define SCENE_TEST(a, b) ((void)0)
#define SCENE_BYTE_TEST(a, b) ((void)0)
#define SCENE_ADD(a, b) ((void)0)
#define SCENE_LEAF_PUBLISH() ((void)0)
#define SCENE_LEAF_EXIT() ((void)0)
#endif

/* Keep the guest return-slot write and trace entry. No observer runs between
 * a MOV-only getter and its return; the next opaque call publishes its inputs. */
#define SCENE_READ(va, value) do { \
    PUSH32(esp, RECOMP_RETADDR); \
    SCENE_LEAF_PUBLISH(); RECOMP_ENTER(va); \
    eax = (value); esp += 4; SCENE_LEAF_EXIT(); RECOMP_FLAGS_IN(); \
} while (0)

/* The walk visits thousands of nodes and commands spread over the guest heap,
 * once a frame: on Cortex-A53 its three first loads were 13 % of the game
 * thread, all cache misses. The list hardly changes between frames, so the
 * order of the last walk says what to fetch ahead. The table is only a hint:
 * it feeds prefetches, which cannot fault, and never decides anything. It
 * belongs to one list; a short list leaves it alone. Machine owner only. */
#ifndef SCENE_WORTH
#define SCENE_WORTH 256u
#endif
enum { SCENE_HINTS = 1 << 14, SCENE_AHEAD = 8 };
static struct { uint32_t node, command; } scene_hint[SCENE_HINTS + SCENE_AHEAD];
static uint32_t scene_hint_owner;

static inline void scene_visit(uint32_t index, uint32_t node, uint32_t command)
{
    __builtin_prefetch(GPTR(scene_hint[index + SCENE_AHEAD].node));
    uint32_t next = scene_hint[index + SCENE_AHEAD].command;
    __builtin_prefetch(GPTR(next + offsetof(scene_command, eligible_at)));
    __builtin_prefetch(GPTR(next + offsetof(scene_command, generation)));
    if (scene_hint[index].node != node || scene_hint[index].command != command) {
        scene_hint[index].node = node;
        scene_hint[index].command = command;
    }
}

/* A command whose time is over is cleared on every walk for as long as its
 * owner keeps it. An owner builds the commands of its whole animation track
 * anew on every change and the engine only ever appends to the track of a map
 * monster, so a map script that keeps playing monster animations (HoF A1C1M1)
 * made this list longer for ever. Nothing but this walk uses the list: once
 * cleared and over for SCENE_RETIRE ms, the node leaves it, the way the node of
 * a destroyed command does; the owner keeps the command itself. (A saved game
 * holds the render set too: its list is then the shorter one.)
 * Only a clock set back could make such a command current again: then the
 * synchroniser at +0xAC is told to visit every owner, which builds them anew.
 * <data>/scene-retire-original = 1 keeps the ended commands (A/B, rollback). */
#ifndef SCENE_RETIRE
#define SCENE_RETIRE 1000u
#endif
typedef struct { uint32_t list, until, version; } scene_clock;
static scene_clock scene_clocks[8];

static scene_clock *scene_clock_of(uint32_t list, uint32_t now)
{
    static uint32_t next;
    /* The synchroniser's version only grows: a smaller one is a new scene (a
     * loaded game) at the address of an old one. */
    uint32_t version = MEM32(list + 0xB4), i = 0;
    while (i < 8 && scene_clocks[i].list != list) ++i;
    scene_clock *clock = i < 8 ? &scene_clocks[i] : &scene_clocks[next++ & 7u];
    if (i == 8 || version < clock->version) {
        clock->list = list;
        /* Its list may have been saved without its ended commands. */
        clock->until = now ? now - 1 : 0;
        clock->version = 0;
    }
    if (version != UINT32_MAX) clock->version = version;
    return clock;
}

/* The scene's clock if a walk with this fix has seen the scene, else NULL. */
static scene_clock *scene_clock_known(uint32_t list)
{
    uint32_t i = 0;
    while (i < 8 && scene_clocks[i].list != list) ++i;
    return i < 8 && MEM32(list + 0xB4) >= scene_clocks[i].version ? &scene_clocks[i] : NULL;
}

/* The same script made the rebuild itself longer for ever: a call adds two
 * entries to the monster's track, the owner's visit (0x00B1EB20) drops its
 * commands and builds them for every entry since the map began, about 4300
 * original instructions each, and the walk above throws nearly all of them out
 * again. The track is game state (saved, and part of the world the players of
 * a network game compare), so it stays as it is. Only its reader, the loop of
 * 0x008B9AB0 that turns entries into groups, one or more commands each, begins
 * later: at the last entry whose commands and all before them ended more than
 * SCENE_RETIRE ms ago. The loop carries nothing from one entry to the next but
 * the empty group it starts with, so all later groups are what they were.
 *
 * An entry followed by an earlier or equal start is passed over by the game.
 * A group ends where the next one starts, or not at all if that start is 0 (an
 * entry of the track, or one of the second list put after a first entry that
 * starts at 0 itself: then everything is built). The groups put between two
 * entries start before the second of them. So no command of the entries left
 * out ends after the latest start up to the entry the loop begins at. That
 * time goes where the walk keeps its latest retired end: a clock set back to
 * it makes every owner build all its commands again.
 * One ended entry stays: with it the track has at least two groups, as in full
 * (0x008B9AB0 tells its caller whether there is only a single idle one).
 *
 * Called from the generated body (config/<edition>.patches.json) before the
 * first turn: the creature, the body's frame (byte offset at +0x14, index at
 * +0x18, both 0), the size of an entry, the second list (0: the edition has
 * none), the visitor of its only caller and the edition's CSetRender methods.
 * Other visitors, a scene no walk has seen and the walk without its fix
 * (scene-original, scene-retire-original) get all.
 * <data>/scene-track-original = 1 builds every entry (A/B, rollback). */
uint32_t void_scene_track_first(uint32_t creature, uint32_t frame, uint32_t size, uint32_t inserted, uint32_t visitor, uint32_t methods)
{
    static void_native_mode_cache build_all = VOID_NATIVE_MODE_CACHE_INIT;
    static uint32_t visits, skipped;
    const uint32_t track = MEM32(creature + 0x2C), count = (MEM32(creature + 0x30) - track) / size;
    if (count < 3 || MEM32(visitor) != methods) return 0;
    scene_clock *ends = scene_clock_known(visitor);
    if (!ends || void_native_mode_get(&build_all, "scene-track-original", "[scene-native] track-original=%d (cached for this process)")) return 0;

    const uint32_t now = MEM32(MEM32(visitor + 0x1C) + 0x14);
    uint32_t previous = MEM32(track), latest = previous, first = 0, until = 0;
    if (previous >= now || now - previous <= SCENE_RETIRE) return 0;
    if (!previous && inserted)
        for (uint32_t entry = MEM32(inserted); entry != MEM32(inserted + 4); entry += size) if (!MEM32(entry)) return 0;
    for (uint32_t i = 1; i < count; ++i) {
        const uint32_t start = MEM32(track + i * size);
        if (!start || start >= now || now - start <= SCENE_RETIRE) break;
        if (previous < start) {
            first = i - 1;
            until = latest;
        }
        if (start > latest) latest = start;
        previous = start;
    }
    if (!first) return 0;
    if (until > ends->until) ends->until = until;
    skipped += first;
    if (!(++visits & 255u)) void_log("[scene-native] track=%u from=%u skipped=%u", count, first, skipped);
    MEM32(frame + 0x18) = first;
    return MEM32(frame + 0x14) = first * size;
}

void void_scene_native_commands(void)
{
    uint32_t _cf = 0, _flag_k = FK_NONE, _flag_a = 0, _flag_b = 0;
    uint32_t list = 0, visited = 0;
    static void_native_mode_cache keep_ended = VOID_NATIVE_MODE_CACHE_INIT;
    static uint32_t walks, retired;
    RECOMP_REGS_LOCALS
    RECOMP_ENTER(0x00B1C300u);

    scene_clock *ends = NULL;
    if (!void_native_mode_get(&keep_ended, "scene-retire-original", "[scene-native] retire-original=%d (cached for this process)")) {
        ends = scene_clock_of(ecx, MEM32(esp + 4));
        if (ends->until && MEM32(esp + 4) <= ends->until) {
            ends->until = 0;
            MEM32(ecx + 0xB4) = UINT32_MAX;
        }
    }
    PUSH32(esp, ebx);
    ebx = ecx;
    eax = MEM32(ebx + 0x68);
    PUSH32(esp, edi);
    edi = SCENE_LINK(eax)->next;
    SCENE_CMP(edi, eax);
    if (edi != eax) {
        PUSH32(esp, ebp);
        ebp = MEM32(esp + 0x10);
        PUSH32(esp, esi);
        int more, hinted = scene_hint_owner == ebx;
        list = ebx;
        do {
            esi = SCENE_LINK(edi)->command;
            if (hinted && visited < SCENE_HINTS) scene_visit(visited, edi, esi);
            ++visited;
            SCENE_TEST(esi, esi);
            if (esi) SCENE_BYTE_TEST(SCENE_COMMAND(esi)->references[3], 0x80u);
            if (!esi || (SCENE_COMMAND(esi)->references[3] & 0x80u)) {
            retire:
                /* Unlink before releasing the weak reference. Destruction may
                 * mutate the list; the original keeps this captured successor. */
                esi = SCENE_LINK(edi)->next;
                eax = SCENE_LINK(edi)->previous;
                SCENE_LINK(eax)->next = esi;
                SCENE_LINK(esi)->previous = eax;
                ecx = SCENE_LINK(edi)->command;
                SCENE_TEST(ecx, ecx);
                if (ecx) {
                    SCENE_ADD(SCENE_COMMAND(ecx)->weak_references, UINT32_MAX);
                    if (--SCENE_COMMAND(ecx)->weak_references == 0) {
                        RECOMP_CALL_P(sub_008C6150, 0x1Fu, 0x17u, 0, 0x00B1C33Bu);
                        RECOMP_FLAGS_IN();
                    }
                }
                PUSH32(esp, edi);
                RECOMP_CALL_P(sub_008790B0, 0x17u, 0x17u, 0, 0x00B1C341u);
                RECOMP_FLAGS_IN();
                SCENE_ADD(esp, 4u);
                esp += 4;
                edi = esi;
            } else {
                eax = SCENE_COMMAND(esi)->generation;
                SCENE_CMP(eax, UINT32_MAX);
                if (eax != UINT32_MAX) {
                    SCENE_CMP(eax, MEM32(ebx + 0xA4));
                    if (eax != MEM32(ebx + 0xA4)) {
                        ecx = esi;
                        RECOMP_CALL_P(sub_0087BD50, 0x1Fu, 0x17u, 0, 0x00B1C35Fu);
                        RECOMP_FLAGS_IN();
                        PUSH32(esp, esi);
                        ecx = ebx;
                        RECOMP_CALL_P(sub_00B1BB90, 0x57u, 0x17u, 0, 0x00B1C367u);
                        RECOMP_FLAGS_IN();
                    }
                }
                ecx = esi;
                SCENE_READ(0x0087BA00u, SCENE_COMMAND(ecx)->expires_at);
                SCENE_TEST(eax, eax);
                int expired = 0;
                if (eax) {
                    ecx = esi;
                    SCENE_READ(0x0087BA00u, SCENE_COMMAND(ecx)->expires_at);
                    SCENE_CMP(eax, ebp);
                    expired = eax < ebp;
                }
                if (expired) {
                    uint32_t ended = eax, overdue = ebp - eax;
                    ecx = esi;
                    RECOMP_CALL_P(sub_0087BD50, 0x1Fu, 0x17u, 0, 0x00B1C384u);
                    RECOMP_FLAGS_IN();
                    if (ends && overdue > SCENE_RETIRE) {
                        if (ended > ends->until) ends->until = ended;
                        ++retired;
                        goto retire;
                    }
                } else {
                    ecx = esi;
                    SCENE_READ(0x0087BA20u, (eax & 0xFFFFFF00u) | SCENE_COMMAND(ecx)->ready);
                    SCENE_BYTE_TEST((uint8_t)eax, (uint8_t)eax);
                    if (!(uint8_t)eax) {
                        ecx = esi;
                        SCENE_READ(0x0087B9F0u, SCENE_COMMAND(ecx)->eligible_at);
                        SCENE_CMP(eax, ebp);
                        if (eax <= ebp) {
                            eax = SCENE_COMMAND(esi)->methods;
                            ecx = esi;
                            RECOMP_ICALL_P(MEM32(eax + 0x20), 0x17u, 0x17u, 0, 0x00B1C3A5u);
                            RECOMP_FLAGS_IN();
                            SCENE_CMP(eax, MEM32(esp + 0x18));
                            if (eax == MEM32(esp + 0x18)) {
                                PUSH32(esp, esi);
                                ecx = ebx;
                                RECOMP_CALL_P(sub_00B1BB90, 0x57u, 0x17u, 0, 0x00B1C3B1u);
                                RECOMP_FLAGS_IN();
                            }
                        }
                    }
                }
                edi = SCENE_LINK(edi)->next;
            }
            /* The yield may change registers/memory. The pending comparison
             * remains the one made before that hand-over, as in the original. */
            SCENE_CMP(edi, MEM32(ebx + 0x68));
            more = edi != MEM32(ebx + 0x68);
            RECOMP_BACKEDGE();
        } while (more);
        if (!hinted && visited >= SCENE_WORTH) scene_hint_owner = list;
        if (!(++walks & 2047u)) void_log("[scene-native] list=%u retired=%u", visited, retired);
        esi = POP32_VAL(esp);
        ebp = POP32_VAL(esp);
    }
    edi = POP32_VAL(esp);
    ebx = POP32_VAL(esp);
    esp += 12;
    RECOMP_EXIT_P(0xFFu);
}

/* <data>/scene-original = 1 runs the lifted body (A/B and rollback). */
void void_scene_native_dispatch(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    if (void_native_mode_get(&cache, "scene-original", "[scene-native] original=%d (cached for this process)")) sub_00B1C300();
    else void_scene_native_commands();
}
