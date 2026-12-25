/* The battle's move highlight 0055BA00 (variable combat_show_movement_shade): every frame of a
 * player's turn it asks for each cell of the arena "can this unit get there" (00C53160) and tints the
 * cells the unit would cover. It runs for the unit whose turn it is (colour 6) and for the one under
 * the cursor (colour 7). 00C53160 builds the occupancy grid (00B3F260), the path grid (00C52CC0, which
 * builds the occupancy grid again) and floods it (00B5F0D0) for every cell, though only its last tests
 * look at the cell: ~1.45 ms of a 10.3 ms frame on the test tablet (2026-12).
 *
 * Here one call builds each of them once, at the point where the original first needs it, and tests
 * every cell against them. Nothing outlives the call, so there is no state to invalidate; the guest
 * functions that fill the grids are the same, called with the same arguments, and what the loop
 * writes between two cells (the tint grid) is not among their inputs.
 *
 * 0055BA00, thiscall, RET 12 (1.6 and 2.1: RET 8, without the side):
 *   ECX tint grid {+4 row table, +8 width, +C height; 20-byte cells: colour, .., +10 fixed, +11 },
 *   the unit, [ToE: the side whose view it is, 0 = the unit's own], the colour.
 * Occupancy grid: {width, bits, row table, stride, height, -}. Path grid: {cells, row table, width,
 * height, mode, range}, 8-byte cells, bit 12 of the second word = the flood got there.
 *
 * Addresses are ToE's; tools/port_patches.py maps them for 1.6 and 2.1. The virtual slots differ too.
 * <data>/native-shade-original = 1 runs the original. When <data>/native-shade-live exists at the
 * first call, its first byte is read again at most once a second: 1 the original, 2 both with a
 * comparison of the tint grids (logged), anything else this code. */
#include "host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "native_mode.h"

extern void sub_0055BA00(void), sub_00B3F260(void), sub_00C52CC0(void), sub_00B5F0D0(void),
            sub_00AF1C60(void), sub_00879240(void);

/* Virtual slots of a combat unit and of the arena (ToE 3.1, 1.6, 2.1). */
#define SHADE_SLOT(toe, vanilla, hof) (HOMM5_EDITION[0] == 'h' ? (hof) : HOMM5_EDITION[0] == 'v' ? (vanilla) : (toe))
#define UNIT_ARENA    SHADE_SLOT(0x08u, 0x08u, 0x2Cu)
#define UNIT_POSITION SHADE_SLOT(0x40u, 0x3Cu, 0x70u)
#define UNIT_SIZE     SHADE_SLOT(0x44u, 0x40u, 0x6Cu)
#define UNIT_RANGE    SHADE_SLOT(0x48u, 0x44u, 0x168u)
#define ARENA_PLACING SHADE_SLOT(0xB8u, 0xE8u, 0xB4u)

enum { CELL = 0x14, GRID = 0x00, PATH = 0x18, POSITION = 0x30, FRAME = 0x40 };

static inline uint8_t ld8(uint32_t va) { return *(const uint8_t *)GPTR(va); }
static inline uint32_t ld32(uint32_t va) { uint32_t v; memcpy(&v, GPTR(va), 4); return v; }
static inline void st8(uint32_t va, uint8_t v) { *(uint8_t *)GPTR(va) = v; }
static inline void st32(uint32_t va, uint32_t v) { memcpy(GPTR(va), &v, 4); }

/* One guest call from the frame at `frame`: ECX, EDX and the stack arguments (the last one is pushed
 * first). ESP is set again for every call, so the callee's RET n does not matter. */
static uint32_t shade_call(void (*function)(void), uint32_t frame, uint32_t ecx, uint32_t edx,
                           unsigned count, const uint32_t *arguments)
{
    uint32_t esp = frame;
    while (count) st32(esp -= 4u, arguments[--count]);
    st32(esp -= 4u, RECOMP_RETADDR);
    g_eax = 0; g_ecx = ecx; g_edx = edx; g_esp = esp;
    function();
    return g_eax;
}

static uint32_t shade_method(uint32_t frame, uint32_t object, uint32_t slot, unsigned count, const uint32_t *arguments)
{
    const uint32_t methods = ld32(object);
    return shade_call(void_resolve(ld32(methods + slot)), frame, object, methods, count, arguments);
}

static void shade_free(uint32_t frame, uint32_t block)
{
    if (block) shade_call(sub_00879240, frame, 0, 0, 1, &block);
}

/* What 00C53160 finds out before it looks at the cell; each part on its first use. */
typedef struct shade_reach {
    uint32_t frame, unit, side, arena;
    int occupancy, rules;      /* built yet? */
    int placing, left;         /* the placing phase before a battle, and on which edge the unit stands */
    int path;
} shade_reach;

static int shade_free_cell(shade_reach *r, int32_t x, int32_t y)
{
    const uint32_t grid = r->frame + GRID;
    if (!r->occupancy) {
        r->occupancy = 1;
        r->arena = shade_method(r->frame, r->unit, UNIT_ARENA, 0, NULL);
        for (unsigned i = 0; i < 6; ++i) st32(grid + 4u * i, 0);
#ifndef HOMM5_LEGACY_UI
        if (!r->side) r->side = shade_method(r->frame, r->unit, 0x18u, 0, NULL);
        const uint32_t arguments[] = {0, r->unit, 0, r->side};
        shade_call(sub_00B3F260, r->frame, r->arena, grid, 4, arguments);
#else
        const uint32_t arguments[] = {0, r->unit, 0};
        shade_call(sub_00B3F260, r->frame, r->arena, grid, 3, arguments);
#endif
    }
    const int32_t width = (int32_t)ld32(grid), height = (int32_t)ld32(grid + 0x10u);
    /* y < width is the original's own test (0x00C531AF), next to the full one in 0045C100. */
    if (y >= width || y >= height || x >= width) return 0;
    const uint32_t row = ld32(ld32(grid + 8u) + 4u * (uint32_t)y);
    return !(ld8(row + ((uint32_t)x >> 3)) >> (x & 7) & 1);
}

static int shade_reachable(shade_reach *r, int32_t x, int32_t y)
{
    if (!shade_free_cell(r, x, y)) return 0;
    const uint32_t path = r->frame + PATH;
    if (!r->rules) {
        r->rules = 1;
        r->placing = (uint8_t)shade_method(r->frame, r->arena, ARENA_PLACING, 0, NULL) != 0;
        if (r->placing) {
            r->left = (uint8_t)shade_call(sub_00AF1C60, r->frame, r->arena, r->unit, 0, NULL) != 0;
        } else if ((int32_t)shade_method(r->frame, r->unit, UNIT_RANGE, 0, NULL) > 0) {
            const uint32_t position = r->frame + POSITION;
            shade_method(r->frame, r->unit, UNIT_POSITION, 1, &position);
            for (unsigned i = 0; i < 4; ++i) st32(path + 4u * i, 0);
            st32(path + 0x10u, 2u);
            st32(path + 0x14u, UINT32_MAX);
            r->path = 1;
#ifndef HOMM5_LEGACY_UI
            const uint32_t arguments[] = {0, r->side};
            shade_call(sub_00C52CC0, r->frame, path, r->unit, 2, arguments);
#else
            const uint32_t arguments[] = {0};
            shade_call(sub_00C52CC0, r->frame, path, r->unit, 1, arguments);
#endif
            shade_call(sub_00B5F0D0, r->frame, path, 0, 1, &position);
        }
    }
    if (r->placing) {              /* 00C52C50: the unit's own edge of the arena */
        const int32_t width = (int32_t)ld32(r->frame + GRID);
        return r->left ? x > 1 && x < 5 : x < width - 2 && x > width - 6;
    }
    /* 00B5ED00 returns a way back, never an empty one, exactly for the cells the flood got to. */
    if (!r->path || x >= (int32_t)ld32(path + 8u) || y >= (int32_t)ld32(path + 0xCu)) return 0;
    return (ld8(ld32(ld32(path + 4u) + 4u * (uint32_t)y) + 8u * (uint32_t)x + 5u) & 0x10u) != 0;
}

/* The unit's cells with (x, y) as their last corner (0x0055BAB0..0x0055BB17). */
static void shade_tint(uint32_t self, int32_t x, int32_t y, int32_t size, uint32_t colour)
{
    for (int32_t i = 0; i < size; ++i)
        for (int32_t j = 0; j < size; ++j) {
            const uint32_t row = ld32(ld32(self + 4u) + 4u * (uint32_t)(y - j));
            const uint32_t cell = row + CELL * (uint32_t)(x - i), old = ld32(cell);
            const uint8_t fixed = ld8(cell + 0x10u) != 0;
            st8(cell + 0x11u, 0);
            st8(cell + 0x10u, fixed);
            if (old == colour) continue;
            const int both = !fixed && (colour == 6u || colour == 7u) && (old == 8u || old == 6u || old == 7u);
            st32(cell, both ? 8u : colour);
        }
}

static unsigned shade_calls;

void void_shade_move(void)
{
    const uint32_t self = g_ecx, entry = g_esp, ebx = g_ebx, ebp = g_ebp, esi = g_esi, edi = g_edi;
    const uint32_t unit = ld32(entry + 4u);
#ifndef HOMM5_LEGACY_UI
    const uint32_t side = ld32(entry + 8u), colour = ld32(entry + 12u), leave = entry + 16u;
#else
    const uint32_t side = 0, colour = ld32(entry + 8u), leave = entry + 12u;
#endif
    /* No unit, or one whose object is gone (the reference count's top bit). */
    if (unit && !(ld8(ld32(ld32(unit + 4u) + 4u) + unit + 0xBu) & 0x80u)) {
        shade_reach reach = {.frame = entry - FRAME, .unit = unit, .side = side};
        const int32_t size = (int32_t)shade_method(reach.frame, unit, UNIT_SIZE, 0, NULL);
        shade_method(reach.frame, unit, UNIT_RANGE, 0, NULL);   /* 00C53160 gets it and never reads it */
        for (int32_t y = 0; y < (int32_t)ld32(self + 0xCu); ++y)
            for (int32_t x = 0; x < (int32_t)ld32(self + 8u); ++x)
                if (shade_reachable(&reach, x, y)) shade_tint(self, x, y, size, colour);
        if (reach.path) {
            shade_free(reach.frame, ld32(reach.frame + PATH));
            shade_free(reach.frame, ld32(reach.frame + PATH + 4u));
        }
        if (reach.occupancy) {
            shade_free(reach.frame, ld32(reach.frame + GRID + 4u));
            shade_free(reach.frame, ld32(reach.frame + GRID + 8u));
        }
    }
    g_ebx = ebx; g_ebp = ebp; g_esi = esi; g_edi = edi;
    g_esp = leave;
    if (!(shade_calls++ & 0x3FFFu)) void_log("[shade-native] call %u", shade_calls);
}

/* ---------------------------------------------------------------- mode */
static uint8_t *shade_copy(uint32_t self, uint8_t *to, int restore)
{
    const uint32_t height = ld32(self + 0xCu), bytes = ld32(self + 8u) * CELL;
    for (uint32_t y = 0; y < height; ++y, to += bytes) {
        void *row = GPTR(ld32(ld32(self + 4u) + 4u * y));
        if (restore) memcpy(row, to, bytes); else memcpy(to, row, bytes);
    }
    return to;
}

/* Both bodies on the same tint grid; the original's result stays. */
static void shade_verify(void)
{
    static unsigned calls, tinted, wrong;
    const uint32_t self = g_ecx, entry = g_esp;
    const uint64_t size = (uint64_t)ld32(self + 8u) * ld32(self + 0xCu) * CELL;
    uint8_t *before = size && size <= 1u << 20 ? malloc(3u * (size_t)size) : NULL;
    if (!before) { sub_0055BA00(); return; }
    uint8_t *native = shade_copy(self, before, 0);
    uint32_t arguments[4];
    for (unsigned i = 0; i < 4; ++i) arguments[i] = ld32(entry + 4u * i);
    void_shade_move();
    uint8_t *original = shade_copy(self, native, 0);
    const uint32_t leave = g_esp;
    shade_copy(self, before, 1);
    for (unsigned i = 0; i < 4; ++i) st32(entry + 4u * i, arguments[i]);
    g_ecx = self; g_esp = entry;
    sub_0055BA00();
    shade_copy(self, original, 0);
    const int differs = memcmp(native, original, (size_t)size) || leave != g_esp;
    tinted += memcmp(before, original, (size_t)size) != 0;
    wrong += differs != 0;
    if (!(calls++ & 0x3FFu) || (differs && wrong <= 20u))
        void_log("[shade-native] compared %u calls, %u with a tint, %u differ", calls, tinted, wrong);
    free(before);
}

static int shade_live_read(int last)
{
    char path[1024];
    const char *directory = void_data_dir();
    const int length = directory ? snprintf(path, sizeof path, "%s/native-shade-live", directory) : -1;
    FILE *file = length >= 0 && (size_t)length < sizeof path ? fopen(path, "rb") : NULL;
    if (!file) return last;
    const int first = fgetc(file);
    fclose(file);
    return first == '1' || first == '2' ? first - '0' : 0;
}

/* The highlight runs on the game thread under the machine lock: plain statics are enough. */
void void_shade_move_dispatch(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    static int live = -2;              /* -2 not looked at, -1 no live file, else its choice */
    static uint64_t next;
    if (live == -2) live = shade_live_read(-1);
    if (live >= 0 && void_perf_now_ns() >= next) {
        const int choice = shade_live_read(live);
        if (choice != live || !next) void_log("[shade-native] live %d", choice);
        live = choice;
        next = void_perf_now_ns() + 1000000000ull;
    }
    const int mode = live >= 0 ? live : void_native_mode_get(&cache, "native-shade-original",
                                            "[shade-native] original=%d (cached for this process)");
    if (mode == 1) sub_0055BA00();
    else if (mode == 2) shade_verify();
    else void_shade_move();
}
