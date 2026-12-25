/* The depth order of transparent meshes (Tribes of the East 0x0087E480 and 0x008805C0): every frame, for every
 * sorted mesh, the engine computes the view depth of each vertex, adds three of them for the key of a triangle,
 * sorts the keys with three passes of a linked-list radix sort (radix_native.c) and copies the triangles in the
 * order from far to near. On the adventure map of the Redmi Note 8 Pro that was 7 % of the game thread's
 * instructions (24.12.2026), and with a standing camera every frame repeats the order of the one before.
 *
 * void_depth_triangles and void_depth_order are the production bodies (tools/build_android.py: protocol, x87) with
 * the loops written natively:
 *   - depths and keys in vectors of doubles, each step cut to the x87 precision exactly as fp_pc / fp_f32 do it;
 *   - the order as three counting passes in host memory. The lists of the original are read from the entry added
 *     last, so each of its passes is a counting pass that reads its input from the end;
 *   - keys that are bit for bit the keys of an earlier sort take its order. The keys alone decide the order, so
 *     nothing else has to be equal. An order is kept only when its keys come the second time: a moving camera
 *     copies nothing;
 *   - the triangles are copied with 8-byte loads and stores.
 * The guest calls (allocator, vectors, resources) stay with their arguments and their number: the allocator's state is
 * the original's. Not reproduced: the garbage in the freed temporaries of the radix passes and below the stack
 * pointer. The loop counter gets the original's sum; where the original would hand the machine over inside the
 * loops, the hand-over follows once at their end. A NaN, an overlap or memory that is not mapped runs the original loops.
 *
 * The bodies of 1.6 (0x00BC3CB0, 0x00BC5BA0) and 2.1 (0x0085F700, 0x00861860) are the same machine code but for the
 * addresses, which their contracts map (reference_addresses; tools/native_routes.py routes the calls).
 * tests/test_depth_sort.py compares with the production bodies of the three engines. Files in the user data with 1:
 * depth-sort-original keeps the original bodies, depth-order-no-reuse sorts every time. */
#define RECOMP_GENERATED_CODE
#define RECOMP_LOCAL_REGS
#include "host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "native_mode.h"

extern void sub_0087E480(void);
extern void sub_008805C0(void);
extern void sub_008791F0(void);                       /* allocate */
extern void sub_00879240(void);                       /* free */
extern void sub_004790D0(void);                       /* vector of 4-byte items: resize */
extern void sub_00479120(void);                       /* vector of triangles: grow */
extern void sub_008C61D0(void);
extern void sub_00C69070(void);
extern void sub_00C695F0(void);
extern void void_resource_geometry_wait_dispatch(void);
extern void void_radix_pass_dispatch(void);
void void_depth_order_dispatch(void);

typedef float ds_f4 __attribute__((vector_size(16)));
typedef double ds_d2 __attribute__((vector_size(16)));
typedef uint64_t ds_u2 __attribute__((vector_size(16)));
typedef int64_t ds_i2 __attribute__((vector_size(16)));
typedef uint16_t ds_h8 __attribute__((vector_size(16)));
typedef uint32_t ds_w4 __attribute__((vector_size(16)));

/* n back-edges of the original loops: RECOMP_BACKEDGE for all of them at once. */
#define DS_PASSED(n) do { \
    RECOMP_BACKEDGE_COUNTER += (n); \
    if (RECOMP_BACKEDGE_COUNTER >= RECOMP_YIELD_EVERY && recomp_yield_hook) { \
        RECOMP_BACKEDGE_COUNTER = 0; \
        RECOMP_REGS_OUT(); recomp_yield_hook(); RECOMP_REGS_IN(); \
    } } while (0)

static int ds_apart(uint32_t a, uint64_t a_bytes, uint32_t b, uint64_t b_bytes)
{
    return (uint64_t)a + a_bytes <= b || (uint64_t)b + b_bytes <= a;
}

static int ds_in_guest(uint32_t a, uint64_t bytes)
{
    return (uint64_t)a + bytes <= 0xFFFFFFFFull;
}

static inline __attribute__((always_inline)) ds_d2 ds_cut(ds_d2 v, ds_u2 mask) { return (ds_d2)((ds_u2)v & mask); }

/* One half of four vertices: ((y * m1 + z * m2) + x * m0) + m3, the order of the original. */
static inline __attribute__((always_inline)) ds_d2 ds_depth(ds_d2 x, ds_d2 y, ds_d2 z, const ds_d2 *m, ds_u2 pc, ds_u2 store)
{
    ds_d2 sum = ds_cut(y * m[1], pc);
    sum = ds_cut(sum + ds_cut(z * m[2], pc), pc);
    sum = ds_cut(sum + ds_cut(x * m[0], pc), pc);
    return ds_cut(ds_cut(sum + m[3], pc), store);
}

static inline __attribute__((always_inline)) ds_f4 ds_narrow(ds_d2 low, ds_d2 high)
{
    typedef float f2 __attribute__((vector_size(8)));
    return __builtin_shufflevector(__builtin_convertvector(low, f2), __builtin_convertvector(high, f2), 0, 1, 2, 3);
}

#define DS_LOW(v) __builtin_convertvector(__builtin_shufflevector(v, v, 0, 1), ds_d2)
#define DS_HIGH(v) __builtin_convertvector(__builtin_shufflevector(v, v, 2, 3), ds_d2)

static inline __attribute__((always_inline)) int ds_any(ds_w4 bad)
{
    ds_u2 both = (ds_u2)bad;
    return (both[0] | both[1]) != 0;
}

/* 0x0087E5A4..0x0087E5E7: count depths from the positions at from (12 bytes each). 1 when they are written. */
static int ds_depths(uint32_t positions, uint32_t count, uint32_t row, uint32_t vector, uint32_t frame, uint32_t depths)
{
    const uint64_t in = 12u * (uint64_t)count, out = 4u * (uint64_t)count, pc = g_fp_round_mask, store = g_fp_store_mask;
    if (!pc || !store || count > (1u << 24) || !ds_in_guest(positions, in) || !ds_in_guest(depths, out)) return 0;
    if (!ds_apart(depths, out, positions, in) || !ds_apart(depths, out, row, 16) || !ds_apart(depths, out, vector, 8) ||
        !ds_apart(depths, out, frame, 4)) return 0;
    if (!void_vm_readable(positions, (uint32_t)in) || !void_vm_writable(depths, (uint32_t)out)) return 0;
    const float *p = (const float *)GPTR(positions), *r = (const float *)GPTR(row);
    float *d = (float *)GPTR(depths);
    const ds_u2 cut = {pc, pc}, last = {store, store};
    ds_d2 m[4];
    for (unsigned k = 0; k < 4; ++k) m[k] = (ds_d2){(double)r[k], (double)r[k]};
    ds_w4 bad = {0, 0, 0, 0};
    uint32_t i = 0;
    for (; i + 4u <= count; i += 4u, p += 12, d += 4) {
        ds_f4 a, b, c;
        memcpy(&a, p, 16); memcpy(&b, p + 4, 16); memcpy(&c, p + 8, 16);
        const ds_f4 x = __builtin_shufflevector(__builtin_shufflevector(a, b, 0, 3, 6, 6), c, 0, 1, 2, 5);
        const ds_f4 y = __builtin_shufflevector(__builtin_shufflevector(a, b, 1, 4, 7, 7), c, 0, 1, 2, 6);
        const ds_f4 z = __builtin_shufflevector(__builtin_shufflevector(a, b, 2, 5, 5, 5), c, 0, 1, 4, 7);
        const ds_f4 out4 = ds_narrow(ds_depth(DS_LOW(x), DS_LOW(y), DS_LOW(z), m, cut, last),
                                     ds_depth(DS_HIGH(x), DS_HIGH(y), DS_HIGH(z), m, cut, last));
        bad |= (ds_w4)(out4 != out4);
        memcpy(d, &out4, 16);
    }
    for (; i < count; ++i, p += 3, ++d) {
        const ds_d2 one = ds_depth((ds_d2){(double)p[0], 0}, (ds_d2){(double)p[1], 0}, (ds_d2){(double)p[2], 0}, m, cut, last);
        const float value = (float)one[0];
        if (value != value) return 0;
        *d = value;
    }
    return !ds_any(bad);
}

/* 0x0087E624..0x0087E675: the key of each triangle, the sum of its corners' depths. base: the first vertex of
 * the piece; remap: vertex to position. The original may read any index: here the used range is checked first. */
static int ds_keys(uint32_t triangles, uint32_t count, uint32_t base, uint32_t remap, uint32_t depths, uint32_t keys)
{
    const uint64_t in = 6u * (uint64_t)count, out = 4u * (uint64_t)count, pc = g_fp_round_mask, store = g_fp_store_mask;
    if (!pc || !store || count > (1u << 24) || !ds_in_guest(triangles, in) || !ds_in_guest(keys, out)) return 0;
    if (!ds_apart(keys, out, triangles, in)) return 0;
    if (!void_vm_readable(triangles, (uint32_t)in) || !void_vm_writable(keys, (uint32_t)out)) return 0;
    const uint16_t *t = (const uint16_t *)GPTR(triangles);
    const uint32_t indices = 3u * count;
    ds_h8 low8 = {65535, 65535, 65535, 65535, 65535, 65535, 65535, 65535}, high8 = {0};
    uint32_t i = 0, low = 65535, high = 0;
    for (; i + 8u <= indices; i += 8u) {
        ds_h8 v; memcpy(&v, t + i, 16);
        low8 = __builtin_elementwise_min(low8, v); high8 = __builtin_elementwise_max(high8, v);
    }
    for (unsigned k = 0; k < 8; ++k) { if (low8[k] < low) low = low8[k]; if (high8[k] > high) high = high8[k]; }
    for (; i < indices; ++i) { if (t[i] < low) low = t[i]; if (t[i] > high) high = t[i]; }
    if (low < base) return 0;
    const uint64_t first = (uint64_t)remap + 2u * (uint64_t)(low - base), span = 2u * (uint64_t)(high - low + 1u);
    if (first + span > 0xFFFFFFFFull || !ds_apart(keys, out, (uint32_t)first, span) ||
        !void_vm_readable((uint32_t)first, (uint32_t)span)) return 0;
    const uint16_t *map = (const uint16_t *)GPTR((uint32_t)first);
    uint32_t top = 0, n = (uint32_t)(span / 2u);
    high8 = (ds_h8){0};
    for (i = 0; i + 8u <= n; i += 8u) { ds_h8 v; memcpy(&v, map + i, 16); high8 = __builtin_elementwise_max(high8, v); }
    for (unsigned k = 0; k < 8; ++k) if (high8[k] > top) top = high8[k];
    for (; i < n; ++i) if (map[i] > top) top = map[i];
    if (!ds_in_guest(depths, 4u * (uint64_t)top + 4u) || !ds_apart(keys, out, depths, 4u * (uint64_t)top + 4u) ||
        !void_vm_readable(depths, 4u * top + 4u)) return 0;
    const float *d = (const float *)GPTR(depths);
    float *key = (float *)GPTR(keys);
    const ds_u2 cut = {pc, pc}, last = {store, store};
    ds_w4 bad = {0, 0, 0, 0};
#define DS_AT(k) d[map[t[k] - low]]
    for (i = 0; i + 4u <= count; i += 4u, t += 12, key += 4) {
        const ds_f4 c = {DS_AT(2), DS_AT(5), DS_AT(8), DS_AT(11)}, b = {DS_AT(1), DS_AT(4), DS_AT(7), DS_AT(10)};
        const ds_f4 a = {DS_AT(0), DS_AT(3), DS_AT(6), DS_AT(9)};
        const ds_d2 l = ds_cut(ds_cut(ds_cut(DS_LOW(c) + DS_LOW(b), cut) + DS_LOW(a), cut), last);
        const ds_d2 h = ds_cut(ds_cut(ds_cut(DS_HIGH(c) + DS_HIGH(b), cut) + DS_HIGH(a), cut), last);
        const ds_f4 sum = ds_narrow(l, h);
        bad |= (ds_w4)(sum != sum);
        memcpy(key, &sum, 16);
    }
    for (; i < count; ++i, t += 3, ++key) {
        const ds_d2 one = ds_cut(ds_cut(ds_cut((ds_d2){(double)DS_AT(2), 0} + (ds_d2){(double)DS_AT(1), 0}, cut) +
                                        (ds_d2){(double)DS_AT(0), 0}, cut), last);
        const float value = (float)one[0];
        if (value != value) return 0;
        *key = value;
    }
#undef DS_AT
    return !ds_any(bad);
}

/* 0x0087E730..0x0087E755: the triangles by the order, from its end. order[k] < count for every k. */
static int ds_emit(uint32_t order, uint32_t count, uint32_t triangles, uint32_t target, uint32_t vector, uint32_t section,
                   uint32_t slot)
{
    const uint64_t bytes = 6u * (uint64_t)count, order_bytes = 4u * (uint64_t)count;
    if (count > (1u << 24) || !ds_in_guest(triangles, bytes + 2u) || !ds_in_guest(target, bytes) || !ds_in_guest(order, order_bytes)) return 0;
    if (!ds_apart(target, bytes, triangles, bytes) || !ds_apart(target, bytes, order, order_bytes) || !ds_apart(target, bytes, vector, 4) ||
        !ds_apart(target, bytes, section, 4) || !ds_apart(target, bytes, slot, 4)) return 0;
    if (!void_vm_readable(triangles, (uint32_t)bytes + 2u) || !void_vm_readable(order, (uint32_t)order_bytes) ||
        !void_vm_writable(target, (uint32_t)bytes)) return 0;
    const uint32_t *o = (const uint32_t *)GPTR(order);
    ds_w4 top4 = {0, 0, 0, 0};
    uint32_t i = 0, top = 0;
    for (; i + 4u <= count; i += 4u) { ds_w4 v; memcpy(&v, o + i, 16); top4 = __builtin_elementwise_max(top4, v); }
    for (unsigned k = 0; k < 4; ++k) if (top4[k] > top) top = top4[k];
    for (; i < count; ++i) if (o[i] > top) top = o[i];
    if (top >= count) return 0;
    const uint8_t *in = (const uint8_t *)GPTR(triangles);
    uint8_t *out = (uint8_t *)GPTR(target);
    for (i = count - 1u; i; --i, out += 6) {            /* the two bytes too many go under the next triangle */
        uint64_t both;
        memcpy(&both, in + 6u * (size_t)o[i], 8);
        memcpy(out, &both, 8);
    }
    memcpy(out, in + 6u * (size_t)o[0], 6);
    return 1;
}

/* The orders of earlier sorts by a fingerprint of their keys. */
enum { DS_SLOTS = 256, DS_LEAST = 8, DS_KEEP = 1 << 15 };
typedef struct { uint32_t count, print, room; uint32_t *keys, *order; int kept; } ds_slot;
static ds_slot ds_slots[DS_SLOTS];
static unsigned ds_reused, ds_sorted;

static uint32_t ds_print(const uint32_t *key, uint32_t count)
{
    uint32_t h = count * 0x9E3779B1u;
    for (uint32_t k = 0; k < 8; ++k) h = (h ^ key[(uint64_t)(count - 1u) * k / 7u]) * 0x85EBCA6Bu, h ^= h >> 15;
    return h;
}

static int ds_no_reuse(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    return void_native_mode_get(&cache, "depth-order-no-reuse", "[depth-sort] order always sorted=%d (cached for this process)");
}

/* What the three passes of 0x008800B0 (shift 8 descending; 16 ascending; 24 descending from the start for negative
 * keys, from the end for the others) make of the indices 0..count-1. */
static int ds_sort(const uint32_t *key, uint32_t count, uint32_t *order)
{
    static uint32_t *room;
    static uint32_t room_count;
    if (count > room_count) {
        uint32_t *grown = (uint32_t *)malloc(2u * (size_t)count * sizeof *grown);
        if (!grown) return 0;
        free(room); room = grown; room_count = count;
    }
    uint32_t *a = room, *b = room + count, h[3][256], sum = 0;
    memset(h, 0, sizeof h);
    for (uint32_t i = 0; i < count; ++i) { const uint32_t k = key[i]; ++h[0][k >> 8 & 255u]; ++h[1][k >> 16 & 255u]; ++h[2][k >> 24]; }
    for (int c = 255; c >= 0; --c) { const uint32_t n = h[0][c]; h[0][c] = sum; sum += n; }
    sum = 0;
    for (int c = 0; c < 256; ++c) { const uint32_t n = h[1][c]; h[1][c] = sum; sum += n; }
    sum = 0;
    for (int c = 255; c >= 128; --c) { const uint32_t n = h[2][c]; h[2][c] = sum; sum += n; }
    sum = count - 1u;
    for (int c = 127; c >= 0; --c) { const uint32_t n = h[2][c]; h[2][c] = sum; sum -= n; }
    for (uint32_t i = count; i-- > 0;) a[h[0][key[i] >> 8 & 255u]++] = i;
    for (uint32_t i = count; i-- > 0;) { const uint32_t v = a[i]; b[h[1][key[v] >> 16 & 255u]++] = v; }
    for (uint32_t i = count; i-- > 0;) {
        const uint32_t v = b[i], c = key[v] >> 24, at = h[2][c];
        h[2][c] = at + (c & 128u ? 1u : ~0u);
        order[at] = v;
    }
    return 1;
}

/* 0x008805D7..0x00880624 without the allocator's calls: the order of the keys into the vector's items. */
static int ds_order(uint32_t keys, uint32_t count, uint32_t vector)
{
    const uint32_t items = MEM32(vector), bytes = MEM32(vector + 4) - items;
    if (count > (1u << 22) || bytes != 4u * count || !ds_in_guest(keys, bytes) || !ds_in_guest(items, bytes)) return 0;
    if (!ds_apart(items, bytes, keys, bytes) || !ds_apart(items, bytes, vector, 8)) return 0;
    if (!void_vm_readable(keys, bytes) || !void_vm_writable(items, bytes)) return 0;
    const uint32_t *key = (const uint32_t *)GPTR(keys);
    uint32_t *order = (uint32_t *)GPTR(items);
    ds_slot *slot = NULL;
    if (count >= DS_LEAST && count <= DS_KEEP && !ds_no_reuse()) {
        const uint32_t print = ds_print(key, count);
        slot = &ds_slots[(print ^ print >> 8) & (DS_SLOTS - 1u)];
        if (slot->count != count || slot->print != print) { slot->count = count; slot->print = print; slot->kept = 0; slot = NULL; }
        else if (slot->kept && !memcmp(slot->keys, key, bytes)) { memcpy(order, slot->order, bytes); ++ds_reused; return 1; }
    }
    if (!ds_sort(key, count, order)) return 0;
    ++ds_sorted;
    if (slot) {                                         /* these keys came before: they may come again */
        if (count > slot->room) {
            uint32_t *grown = (uint32_t *)malloc(2u * (size_t)bytes);
            free(slot->keys); slot->keys = grown; slot->room = grown ? count : 0; slot->kept = 0;
            if (!grown) return 1;
        }
        slot->order = slot->keys + slot->room;
        memcpy(slot->keys, key, bytes); memcpy(slot->order, order, bytes); slot->kept = 1;
    }
    return 1;
}

void void_depth_sort_counts(unsigned *reused, unsigned *sorted) { *reused = ds_reused; *sorted = ds_sorted; ds_reused = ds_sorted = 0; }

void void_depth_order(void) {
    uint32_t _cf = 0;
    int _df = 1;
    uint32_t _flag_k = FK_NONE;
    uint32_t _flag_a = 0, _flag_b = 0;
    uint32_t _itail_tgt = 0;
    RECOMP_REGS_LOCALS
    RECOMP_ENTER(0x008805C0u);
L_008805C0:
    PUSH32(esp, ebx);
    PUSH32(esp, esi);
    esi = MEM32(esp + 0xC);
    PUSH32(esp, edi);
    edi = edx;
    ebx = ecx;
    PUSH32(esp, edi);
    ecx = esi;
    RECOMP_CALL_P(sub_004790D0, 0x17u, 0x17u, 0, 0x008805C0u);
    RECOMP_FLAGS_IN();
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(edi);
    _cf = 0;
    _flag_k = FK_TEST;
    if ((((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) == 0u || (((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) & 0x80000000u) != 0u)) goto L_00880629;
L_008805D7:
    /* NATIVE: ebx the keys, edi their number, esi the vector of the order. The allocator sees the three passes. */
    if (ds_order(ebx, edi, esi)) {
        for (unsigned pass = 0; pass < 3; ++pass) {
            PUSH32(esp, edi * 4u);
            RECOMP_CALL_P(sub_008791F0, 0x17u, 0x17u, 0, 0x008805C0u);
            esp += 4u;
            if (eax) {
                PUSH32(esp, eax);
                RECOMP_CALL_P(sub_00879240, 0x17u, 0x17u, 0, 0x008805C0u);
                esp += 4u;
            }
        }
        DS_PASSED(7u * edi + 768u);
        goto L_00880629;
    }
    ecx = MEM32(esi);
    edx = MEM32(esi + 0x4);
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(ecx);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    edx = edx - ecx;
    _flag_k = FK_CMP;
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    eax = 0;
    _cf = 0;
    _flag_k = FK_TEST;
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(0xFFFFFFFCu);
    _cf = 0;
    _flag_k = FK_TEST;
    if ((((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) == 0u || (((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) & 0x80000000u) != 0u)) goto L_008805FC;
L_008805E8:
    MEM32(ecx + eax * 4) = eax;
    ecx = MEM32(esi);
    edx = MEM32(esi + 0x4);
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(ecx);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    edx = edx - ecx;
    _flag_k = FK_CMP;
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(1);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    eax = eax + 1;
    _flag_k = FK_ADD;
    if (2u) _cf = (((edx) >> 1) & 1u);
    if (2u) { _flag_a = recomp_flags_pack(((uint32_t)((int32_t)edx >> 2u)), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    edx = (uint32_t)((int32_t)edx >> 2u);
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(edx);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    RECOMP_BACKEDGE();
    if (CMP_L(_flag_a, _flag_b)) goto L_008805E8;
L_008805FC:
    PUSH32(esp, 1);
    PUSH32(esp, esi);
    edx = ebx;
    ecx = 8;
    RECOMP_CALL_P(void_radix_pass_dispatch, 0x17u, 0x17u, 0, 0x008805C0u);
    RECOMP_FLAGS_IN();
    PUSH32(esp, 0);
    PUSH32(esp, esi);
    edx = ebx;
    ecx = 0x10u;
    RECOMP_CALL_P(void_radix_pass_dispatch, 0x17u, 0x17u, 0, 0x008805C0u);
    RECOMP_FLAGS_IN();
    PUSH32(esp, 2);
    PUSH32(esp, esi);
    edx = ebx;
    ecx = 0x18u;
    RECOMP_CALL_P(void_radix_pass_dispatch, 0x17u, 0x17u, 0, 0x008805C0u);
    RECOMP_FLAGS_IN();
L_00880629:
    edi = POP32_VAL(esp);
    esi = POP32_VAL(esp);
    ebx = POP32_VAL(esp);
    esp += 8; { RECOMP_EXIT_P(0xFFu); return; }
    RECOMP_EXIT_P(0xFFu);
}

void void_depth_triangles(void) {
    uint32_t _cf = 0;
    int _df = 1;
    uint32_t _flag_k = FK_NONE;
    uint32_t _flag_a = 0, _flag_b = 0;
    uint32_t _itail_tgt = 0;
    RECOMP_REGS_LOCALS
    double _x87s0 = 0, _x87s1 = 0; int64_t _x87i0 = 0, _x87i1 = 0;
    RECOMP_ENTER(0x0087E480u);
    X87_CHECK_ENTER();
L_0087E480:
    _flag_a = (uint32_t)(esp); _flag_b = (uint32_t)(0x3Cu);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    esp = esp - 0x3Cu;
    _flag_k = FK_CMP;
    PUSH32(esp, ebx);
    PUSH32(esp, ebp);
    ebp = MEM32(esp + 0x4C);
    PUSH32(esp, esi);
    esi = MEM32(esp + 0x54);
    PUSH32(esp, edi);
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    edi = 0;
    _cf = 0;
    _flag_k = FK_TEST;
    _flag_a = (uint32_t)(esi); _flag_b = (uint32_t)(edi);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    ebx = 1;
    if (CMP_EQ(_flag_a, _flag_b)) goto L_0087E49D;
L_0087E49A:
    _flag_a = (uint32_t)(MEM32(esi + 0x4)); _flag_b = (uint32_t)(ebx);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    MEM32(esi + 0x4) = MEM32(esi + 0x4) + ebx;
    _flag_k = FK_ADD;
L_0087E49D:
    eax = MEM32(esi + 0xC);
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(MEM32(0x00F482ACu));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    if (CMP_EQ(_flag_a, _flag_b)) goto L_0087E4C6;
L_0087E4A8:
    edx = MEM32(esi);
    ecx = esi;
    RECOMP_ICALL_P(MEM32(edx + 0x1C), 0x17u, 0x17u, 0, 0x0087E480u);
    RECOMP_FLAGS_IN();
    _flag_a = (uint32_t)(LO8(eax)) << 24; _flag_b = (uint32_t)(LO8(eax)) << 24;
    _cf = 0;
    _flag_k = FK_NARROW(FK_TEST, 24);
    if (TEST_Z(_flag_a, _flag_b)) goto L_0087E4BD;
L_0087E4B3:
    eax = MEM32(esi);
    _flag_a = (uint32_t)(MEM32(esi + 0x10)); _flag_b = (uint32_t)(ebx);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    MEM32(esi + 0x10) = MEM32(esi + 0x10) + ebx;
    _flag_k = FK_ADD;
    ecx = esi;
    RECOMP_ICALL_P(MEM32(eax + 0x20), 0x17u, 0x17u, 0, 0x0087E480u);
    RECOMP_FLAGS_IN();
L_0087E4BD:
    ecx = MEM32(0x00F482ACu);
    MEM32(esi + 0xC) = ecx;
L_0087E4C6:
    edx = MEM32(esi);
    ecx = esi;
    RECOMP_ICALL_P(MEM32(edx + 0x2C), 0x17u, 0x17u, 0, 0x0087E480u);
    RECOMP_FLAGS_IN();
    esi = eax;
    _flag_a = (uint32_t)(esi); _flag_b = (uint32_t)(edi);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    MEM32(esp + 0x14) = esi;
    if (CMP_EQ(_flag_a, _flag_b)) goto L_0087E4DA;
L_0087E4D7:
    _flag_a = (uint32_t)(MEM32(esi + 0x4)); _flag_b = (uint32_t)(ebx);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    MEM32(esi + 0x4) = MEM32(esi + 0x4) + ebx;
    _flag_k = FK_ADD;
L_0087E4DA:
    eax = MEM32(esi + 0xC);
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(MEM32(0x00F482ACu));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    if (CMP_EQ(_flag_a, _flag_b)) goto L_0087E503;
L_0087E4E5:
    edx = MEM32(esi);
    ecx = esi;
    RECOMP_ICALL_P(MEM32(edx + 0x1C), 0x17u, 0x17u, 0, 0x0087E480u);
    RECOMP_FLAGS_IN();
    _flag_a = (uint32_t)(LO8(eax)) << 24; _flag_b = (uint32_t)(LO8(eax)) << 24;
    _cf = 0;
    _flag_k = FK_NARROW(FK_TEST, 24);
    if (TEST_Z(_flag_a, _flag_b)) goto L_0087E4FA;
L_0087E4F0:
    eax = MEM32(esi);
    _flag_a = (uint32_t)(MEM32(esi + 0x10)); _flag_b = (uint32_t)(ebx);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    MEM32(esi + 0x10) = MEM32(esi + 0x10) + ebx;
    _flag_k = FK_ADD;
    ecx = esi;
    RECOMP_ICALL_P(MEM32(eax + 0x20), 0x17u, 0x17u, 0, 0x0087E480u);
    RECOMP_FLAGS_IN();
L_0087E4FA:
    ecx = MEM32(0x00F482ACu);
    MEM32(esi + 0xC) = ecx;
L_0087E503:
    edx = MEM32(esi + 0x14);
    eax = MEM32(esp + 0x5C);
    ebx = MEM32(edx + eax * 4);
    ecx = ebx;
    RECOMP_CALL_P(void_resource_geometry_wait_dispatch, 0x17u, 0x17u, 0, 0x0087E480u);
    RECOMP_FLAGS_IN();
    esi = MEM32(ebx + 0x1C);
    eax = MEM32(esi + 0x14);
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(edi);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    if (CMP_EQ(_flag_a, _flag_b)) goto L_0087E524;
L_0087E51E:
    _flag_a = (uint32_t)(MEM8(eax + 0x7)) << 24; _flag_b = (uint32_t)(0x80u) << 24;
    _cf = 0;
    _flag_k = FK_NARROW(FK_TEST, 24);
    if (TEST_Z(_flag_a, _flag_b)) goto L_0087E52B;
L_0087E524:
    edx = MEM32(esi);
    ecx = esi;
    RECOMP_ICALL_P(MEM32(edx + 0x20), 0x17u, 0x17u, 0, 0x0087E480u);
    RECOMP_FLAGS_IN();
L_0087E52B:
    eax = MEM32(esi + 0x14);
    ecx = ebx;
    MEM32(esp + 0x10) = eax;
    MEM32(esp + 0x28) = edi;
    MEM32(esp + 0x2C) = edi;
    MEM32(esp + 0x30) = edi;
    RECOMP_CALL_P(sub_00C69070, 0x17u, 0x17u, 0, 0x0087E480u);
    RECOMP_FLAGS_IN();
    esi = eax;
    ecx = MEM32(esi);
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(MEM32(esi + 0x4));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    if (CMP_NE(_flag_a, _flag_b)) goto L_0087E55E;
L_0087E54E:
    PUSH32(esp, edi);
    edx = esp + 0x2C;
    ecx = ebx;
    RECOMP_CALL_P(sub_00C695F0, 0x17u, 0x17u, 0, 0x0087E480u);
    RECOMP_FLAGS_IN();
    esi = esp + 0x28;
L_0087E55E:
    ecx = MEM32(esi + 0x4);
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(MEM32(esi));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    ecx = ecx - MEM32(esi);
    _flag_k = FK_CMP;
    eax = 0x2AAAAAABu;
    { uint32_t _ov; uint64_t _r = lift32_imul(eax, (uint32_t)(ecx), 32, &_ov);
      eax = (uint32_t)_r; edx = (uint32_t)(_r >> 32);
      _flag_k = FK_EFLAGS; _flag_a = _ov ? 0x801u : 0u; _flag_b = 0; _cf = _ov; }
    if (1u) _cf = (((edx) >> 0) & 1u);
    if (1u) { _flag_a = recomp_flags_pack(((uint32_t)((int32_t)edx >> 1u)), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    edx = (uint32_t)((int32_t)edx >> 1u);
    eax = edx;
    if (31u) _cf = (((eax) >> 30) & 1u);
    if (31u) { _flag_a = recomp_flags_pack((eax >> 31u), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    eax = eax >> 31u;
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(edx);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    eax = eax + edx;
    _flag_k = FK_ADD;
    edx = eax * 4;
    PUSH32(esp, edx);
    RECOMP_CALL_P(sub_008791F0, 0x17u, 0x17u, 0, 0x0087E480u);
    RECOMP_FLAGS_IN();
    ecx = MEM32(esi);
    edx = MEM32(esi + 0x4);
    MEM32(esp + 0x44) = eax;
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(ecx);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    edx = edx - ecx;
    _flag_k = FK_CMP;
    eax = 0x2AAAAAABu;
    { uint32_t _ov; uint64_t _r = lift32_imul(eax, (uint32_t)(edx), 32, &_ov);
      eax = (uint32_t)_r; edx = (uint32_t)(_r >> 32);
      _flag_k = FK_EFLAGS; _flag_a = _ov ? 0x801u : 0u; _flag_b = 0; _cf = _ov; }
    if (1u) _cf = (((edx) >> 0) & 1u);
    if (1u) { _flag_a = recomp_flags_pack(((uint32_t)((int32_t)edx >> 1u)), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    edx = (uint32_t)((int32_t)edx >> 1u);
    eax = edx;
    if (31u) _cf = (((eax) >> 30) & 1u);
    if (31u) { _flag_a = recomp_flags_pack((eax >> 31u), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    eax = eax >> 31u;
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(edx);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    eax = eax + edx;
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(esp); _flag_b = (uint32_t)(4);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    esp = esp + 4;
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    ebx = 0;
    _cf = 0;
    _flag_k = FK_TEST;
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(eax);
    _cf = 0;
    _flag_k = FK_TEST;
    if ((((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) == 0u || (((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) & 0x80000000u) != 0u)) goto L_0087E5E9;
    /* NATIVE: eax vertices, ecx their positions, esi the vector, ebp + 0x30 the depth row, [esp + 0x40] the depths */
    if (ds_depths(ecx, eax, ebp + 0x30, esi, esp + 0x40, MEM32(esp + 0x40))) {
        const uint32_t bytes = MEM32(esi + 0x4) - ecx;
        ebx = eax; edi = eax * 12u; edx = (uint32_t)((int32_t)(uint32_t)((uint64_t)((int64_t)(int32_t)bytes * 0x2AAAAAAB) >> 32) >> 1);
        _flag_a = ebx; _flag_b = eax; _cf = 0; _flag_k = FK_CMP;
        DS_PASSED(eax);
        goto L_0087E5E9;
    }
L_0087E5A4:
    X87_SET(_x87s0, _x87i0, (*(float*)&MEM32(ecx + edi + 0x4)));
    eax = 0x2AAAAAABu;
    { _x87i0 = 0; _x87s0 *= (double)*(float*)ADDR(ebp + 0x34); _x87s0 = fp_pc(_x87s0); }
    _flag_a = (uint32_t)(ebx); _flag_b = (uint32_t)(1);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    ebx = ebx + 1;
    _flag_k = FK_ADD;
    X87_SET(_x87s1, _x87i1, (*(float*)&MEM32(ecx + edi + 0x8)));
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(0xCu);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    edi = edi + 0xCu;
    _flag_k = FK_ADD;
    { _x87i1 = 0; _x87s1 *= (double)*(float*)ADDR(ebp + 0x38); _x87s1 = fp_pc(_x87s1); }
    { _x87i0 = 0; { double _v = _x87s1; _x87s0 += _v; } _x87s0 = fp_pc(_x87s0); }
    X87_SET(_x87s1, _x87i1, (*(float*)&MEM32(ecx + edi + (-0xC))));
    ecx = MEM32(esp + 0x40);
    { _x87i1 = 0; _x87s1 *= (double)*(float*)ADDR(ebp + 0x30); _x87s1 = fp_pc(_x87s1); }
    { _x87i0 = 0; { double _v = _x87s1; _x87s0 += _v; } _x87s0 = fp_pc(_x87s0); }
    { _x87i0 = 0; _x87s0 += (double)*(float*)ADDR(ebp + 0x3C); _x87s0 = fp_pc(_x87s0); }
    { float _v = fp_f32(_x87s0); *(float*)ADDR(ecx + ebx * 4 + (-0x4)) = _v; }
    ecx = MEM32(esi);
    edx = MEM32(esi + 0x4);
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(ecx);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    edx = edx - ecx;
    _flag_k = FK_CMP;
    { uint32_t _ov; uint64_t _r = lift32_imul(eax, (uint32_t)(edx), 32, &_ov);
      eax = (uint32_t)_r; edx = (uint32_t)(_r >> 32);
      _flag_k = FK_EFLAGS; _flag_a = _ov ? 0x801u : 0u; _flag_b = 0; _cf = _ov; }
    if (1u) _cf = (((edx) >> 0) & 1u);
    if (1u) { _flag_a = recomp_flags_pack(((uint32_t)((int32_t)edx >> 1u)), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    edx = (uint32_t)((int32_t)edx >> 1u);
    eax = edx;
    if (31u) _cf = (((eax) >> 30) & 1u);
    if (31u) { _flag_a = recomp_flags_pack((eax >> 31u), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    eax = eax >> 31u;
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(edx);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    eax = eax + edx;
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(ebx); _flag_b = (uint32_t)(eax);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    RECOMP_BACKEDGE();
    if (CMP_L(_flag_a, _flag_b)) goto L_0087E5A4;
L_0087E5E9:
    esi = MEM32(esp + 0x60);
    ebx = MEM32(esi + 0x4);
    edi = ebx * 4;
    PUSH32(esp, edi);
    RECOMP_CALL_P(sub_008791F0, 0x17u, 0x17u, 0, 0x0087E480u);
    RECOMP_FLAGS_IN();
    ebp = eax;
    _flag_a = (uint32_t)(esp); _flag_b = (uint32_t)(4);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    esp = esp + 4;
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(ebx); _flag_b = (uint32_t)(ebx);
    _cf = 0;
    _flag_k = FK_TEST;
    edx = ebp;
    MEM32(esp + 0x34) = ebp;
    MEM32(esp + 0x5C) = edx;
    if ((((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) == 0u || (((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) & 0x80000000u) != 0u)) goto L_0087E617;
L_0087E610:
    edx = edi + ebp;
    MEM32(esp + 0x5C) = edx;
L_0087E617:
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    eax = 0;
    _cf = 0;
    _flag_k = FK_TEST;
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    edi = 0;
    _cf = 0;
    _flag_k = FK_TEST;
    _flag_a = (uint32_t)(MEM32(esi + 0x4)); _flag_b = (uint32_t)(eax);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    if (CMP_LE(_flag_a, _flag_b)) goto L_0087E67D;
L_0087E620:
    /* NATIVE: esi the piece (triangles, count, ., first vertex), [[esp + 0x10] + 0x30] vertex to position, ebp the keys */
    if (ds_keys(MEM32(esi), MEM32(esi + 0x4), MEM32(esi + 0xC), MEM32(MEM32(esp + 0x10) + 0x30), MEM32(esp + 0x40), ebp)) {
        edi = MEM32(esi + 0x4);
        const uint32_t end = MEM32(esi) + edi * 6u, first = MEM32(esi + 0xC), map = MEM32(MEM32(esp + 0x10) + 0x30);
        ebx = (uint32_t)MEM16(map + ((uint32_t)MEM16(end - 2u) - first) * 2u);
        eax = (uint32_t)MEM16(end - 6u) - first;
        ecx = (uint32_t)MEM16(map + eax * 2u);
        edx = MEM32(esp + 0x40);
        MEM32(esp + 0x54) = edi * 6u;
        _flag_a = edi; _flag_b = edi; _cf = 0; _flag_k = FK_CMP;
        DS_PASSED(edi);
        goto L_0087E677;
    }
    MEM32(esp + 0x54) = eax;
L_0087E624:
    eax = MEM32(esi);
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(MEM32(esp + 0x54));
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    eax = eax + MEM32(esp + 0x54);
    _flag_k = FK_ADD;
    ecx = MEM32(esi + 0xC);
    edx = MEM32(esp + 0x10);
    esi = MEM32(edx + 0x30);
    edx = (uint32_t)MEM16(eax + 0x4);
    _flag_a = (uint32_t)(MEM32(esp + 0x54)); _flag_b = (uint32_t)(6);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    MEM32(esp + 0x54) = MEM32(esp + 0x54) + 6;
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(ecx);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    edx = edx - ecx;
    _flag_k = FK_CMP;
    ebx = (uint32_t)MEM16(esi + edx * 2);
    edx = (uint32_t)MEM16(eax + 0x2);
    eax = (uint32_t)MEM16(eax);
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(ecx);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    edx = edx - ecx;
    _flag_k = FK_CMP;
    ebp = (uint32_t)MEM16(esi + edx * 2);
    edx = MEM32(esp + 0x40);
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(ecx);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    eax = eax - ecx;
    _flag_k = FK_CMP;
    ecx = (uint32_t)MEM16(esi + eax * 2);
    X87_SET(_x87s0, _x87i0, (*(float*)&MEM32(edx + ebx * 4)));
    { _x87i0 = 0; _x87s0 += (double)*(float*)ADDR(edx + ebp * 4); _x87s0 = fp_pc(_x87s0); }
    ebp = MEM32(esp + 0x34);
    esi = MEM32(esp + 0x60);
    { _x87i0 = 0; _x87s0 += (double)*(float*)ADDR(edx + ecx * 4); _x87s0 = fp_pc(_x87s0); }
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(1);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    edi = edi + 1;
    _flag_k = FK_ADD;
    { float _v = fp_f32(_x87s0); *(float*)ADDR(ebp + edi * 4 + (-0x4)) = _v; }
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(MEM32(esi + 0x4));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    RECOMP_BACKEDGE();
    if (CMP_L(_flag_a, _flag_b)) goto L_0087E624;
L_0087E677:
    edx = MEM32(esp + 0x5C);
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    eax = 0;
    _cf = 0;
    _flag_k = FK_TEST;
L_0087E67D:
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    edi = 0;
    _cf = 0;
    _flag_k = FK_TEST;
    _flag_a = (uint32_t)(ebp); _flag_b = (uint32_t)(edx);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    MEM32(esp + 0x1C) = eax;
    MEM32(esp + 0x20) = edi;
    MEM32(esp + 0x24) = eax;
    if (CMP_EQ(_flag_a, _flag_b)) goto L_0087E6A4;
L_0087E68F:
    eax = esp + 0x1C;
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(ebp);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    edx = edx - ebp;
    _flag_k = FK_CMP;
    PUSH32(esp, eax);
    if (2u) _cf = (((edx) >> 1) & 1u);
    if (2u) { _flag_a = recomp_flags_pack(((uint32_t)((int32_t)edx >> 2u)), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    edx = (uint32_t)((int32_t)edx >> 2u);
    ecx = ebp;
    RECOMP_CALL_P(void_depth_order_dispatch, 0x17u, 0x17u, 0, 0x0087E480u);
    RECOMP_FLAGS_IN();
    edi = MEM32(esp + 0x20);
L_0087E6A4:
    ebx = MEM32(esp + 0x50);
    ecx = MEM32(ebx + 0x4);
    eax = MEM32(ebx);
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(MEM32(esp + 0x1C));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    edi = edi - MEM32(esp + 0x1C);
    _flag_k = FK_CMP;
    edx = ecx;
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(eax);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    edx = edx - eax;
    _flag_k = FK_CMP;
    eax = 0x2AAAAAABu;
    { uint32_t _ov; uint64_t _r = lift32_imul(eax, (uint32_t)(edx), 32, &_ov);
      eax = (uint32_t)_r; edx = (uint32_t)(_r >> 32);
      _flag_k = FK_EFLAGS; _flag_a = _ov ? 0x801u : 0u; _flag_b = 0; _cf = _ov; }
    eax = edx;
    if (31u) _cf = (((eax) >> 30) & 1u);
    if (31u) { _flag_a = recomp_flags_pack((eax >> 31u), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    eax = eax >> 31u;
    if (2u) _cf = (((edi) >> 1) & 1u);
    if (2u) { _flag_a = recomp_flags_pack(((uint32_t)((int32_t)edi >> 2u)), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    edi = (uint32_t)((int32_t)edi >> 2u);
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(edx);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    eax = eax + edx;
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(eax);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    if (CMP_GE(_flag_a, _flag_b)) goto L_0087E70D;
L_0087E6CA:
    eax = MEM32(ebx);
    edx = edi + edi * 2;
    edx = eax + edx * 2;
    eax = ecx;
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(ecx);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    MEM32(esp + 0x60) = edx;
    if (CMP_EQ(_flag_a, _flag_b)) goto L_0087E708;
L_0087E6DC:
    esp = esp;
L_0087E6E0:
    ebx = eax;
    ebp = MEM32(ebx);
    MEM32(edx) = ebp;
    SET_LO16(ebx, MEM16(ebx + 0x4));
    MEM16(edx + 0x4) = (uint16_t)(LO16(ebx));
    edx = MEM32(esp + 0x60);
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(6);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    edx = edx + 6;
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(6);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    eax = eax + 6;
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(ecx);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    MEM32(esp + 0x60) = edx;
    RECOMP_BACKEDGE();
    if (CMP_NE(_flag_a, _flag_b)) goto L_0087E6E0;
L_0087E700:
    ebp = MEM32(esp + 0x34);
    ebx = MEM32(esp + 0x50);
L_0087E708:
    MEM32(ebx + 0x4) = edx;
    goto L_0087E71A;
L_0087E70D:
    edx = edi;
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(eax);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    edx = edx - eax;
    _flag_k = FK_CMP;
    PUSH32(esp, edx);
    PUSH32(esp, ecx);
    ecx = ebx;
    RECOMP_CALL_P(sub_00479120, 0x17u, 0x17u, 0, 0x0087E480u);
    RECOMP_FLAGS_IN();
L_0087E71A:
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(edi);
    _cf = 0;
    _flag_k = FK_TEST;
    if ((((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) == 0u || (((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) & 0x80000000u) != 0u)) goto L_0087E75B;
L_0087E71E:
    eax = MEM32(esp + 0x1C);
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    edx = 0;
    _cf = 0;
    _flag_k = FK_TEST;
    ecx = eax + edi * 4 + (-0x4);
    MEM32(esp + 0x60) = edi;
    esp = esp;
    /* NATIVE: the order at [esp + 0x1C], edi of it, esi the piece, ebx the target vector */
    if (ds_emit(MEM32(esp + 0x1C), edi, MEM32(esi), MEM32(ebx), ebx, esi, esp + 0x60)) {
        const uint32_t from = MEM32(esi) + MEM32(MEM32(esp + 0x1C)) * 6u;
        ecx -= edi * 4u; edx = edi * 6u; edi = MEM32(ebx) + edx - 6u;
        ebp = MEM32(from); eax = from; SET_LO16(eax, MEM16(from + 0x4));
        const uint32_t passed = MEM32(esp + 0x60);
        MEM32(esp + 0x60) = 0;
        _flag_a = 1; _flag_b = 1; _cf = 0; _flag_k = FK_CMP;
        DS_PASSED(passed);
        goto L_0087E757;
    }
L_0087E730:
    eax = MEM32(ecx);
    edi = MEM32(esi);
    eax = eax + eax * 2;
    eax = edi + eax * 2;
    edi = MEM32(ebx);
    ebp = MEM32(eax);
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(edx);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    edi = edi + edx;
    _flag_k = FK_ADD;
    MEM32(edi) = ebp;
    SET_LO16(eax, MEM16(eax + 0x4));
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(4);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    ecx = ecx - 4;
    _flag_k = FK_CMP;
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(6);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    edx = edx + 6;
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(MEM32(esp + 0x60)); _flag_b = (uint32_t)(1);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    MEM32(esp + 0x60) = MEM32(esp + 0x60) - 1;
    _flag_k = FK_CMP;
    MEM16(edi + 0x4) = (uint16_t)(LO16(eax));
    RECOMP_BACKEDGE();
    if (CMP_NE(_flag_a, _flag_b)) goto L_0087E730;
L_0087E757:
    ebp = MEM32(esp + 0x34);
L_0087E75B:
    eax = MEM32(esp + 0x1C);
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(eax);
    _cf = 0;
    _flag_k = FK_TEST;
    if (TEST_Z(_flag_a, _flag_b)) goto L_0087E76C;
L_0087E763:
    PUSH32(esp, eax);
    RECOMP_CALL_P(sub_00879240, 0x17u, 0x17u, 0, 0x0087E480u);
    RECOMP_FLAGS_IN();
    _flag_a = (uint32_t)(esp); _flag_b = (uint32_t)(4);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    esp = esp + 4;
    _flag_k = FK_ADD;
L_0087E76C:
    _flag_a = (uint32_t)(ebp); _flag_b = (uint32_t)(ebp);
    _cf = 0;
    _flag_k = FK_TEST;
    if (TEST_Z(_flag_a, _flag_b)) goto L_0087E779;
L_0087E770:
    PUSH32(esp, ebp);
    RECOMP_CALL_P(sub_00879240, 0x17u, 0x17u, 0, 0x0087E480u);
    RECOMP_FLAGS_IN();
    _flag_a = (uint32_t)(esp); _flag_b = (uint32_t)(4);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    esp = esp + 4;
    _flag_k = FK_ADD;
L_0087E779:
    eax = MEM32(esp + 0x40);
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(eax);
    _cf = 0;
    _flag_k = FK_TEST;
    if (TEST_Z(_flag_a, _flag_b)) goto L_0087E78A;
L_0087E781:
    PUSH32(esp, eax);
    RECOMP_CALL_P(sub_00879240, 0x17u, 0x17u, 0, 0x0087E480u);
    RECOMP_FLAGS_IN();
    _flag_a = (uint32_t)(esp); _flag_b = (uint32_t)(4);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    esp = esp + 4;
    _flag_k = FK_ADD;
L_0087E78A:
    eax = MEM32(esp + 0x28);
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(eax);
    _cf = 0;
    _flag_k = FK_TEST;
    if (TEST_Z(_flag_a, _flag_b)) goto L_0087E79B;
L_0087E792:
    PUSH32(esp, eax);
    RECOMP_CALL_P(sub_00879240, 0x17u, 0x17u, 0, 0x0087E480u);
    RECOMP_FLAGS_IN();
    _flag_a = (uint32_t)(esp); _flag_b = (uint32_t)(4);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    esp = esp + 4;
    _flag_k = FK_ADD;
L_0087E79B:
    ecx = MEM32(esp + 0x14);
    _flag_a = (uint32_t)((esi | 0xFFFFFFFFu)); _flag_b = (uint32_t)((esi | 0xFFFFFFFFu));
    esi = esi | 0xFFFFFFFFu;
    _cf = 0;
    _flag_k = FK_TEST;
    _flag_a = (uint32_t)(MEM32(ecx + 0x4)); _flag_b = (uint32_t)(esi);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    MEM32(ecx + 0x4) = MEM32(ecx + 0x4) + esi;
    _flag_k = FK_ADD;
    eax = MEM32(ecx + 0x4);
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(0x000FFFFFu);
    _cf = 0;
    _flag_k = FK_TEST;
    if (TEST_NZ(_flag_a, _flag_b)) goto L_0087E7B9;
L_0087E7AF:
    PUSH32(esp, 0x000FFFFFu);
    RECOMP_CALL_P(sub_008C61D0, 0x1Fu, 0x17u, 0, 0x0087E480u);
    RECOMP_FLAGS_IN();
L_0087E7B9:
    ecx = MEM32(esp + 0x58);
    _flag_a = (uint32_t)(MEM32(ecx + 0x4)); _flag_b = (uint32_t)(esi);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    MEM32(ecx + 0x4) = MEM32(ecx + 0x4) + esi;
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(MEM32(ecx + 0x4)); _flag_b = (uint32_t)(0x000FFFFFu);
    _cf = 0;
    _flag_k = FK_TEST;
    edi = POP32_VAL(esp);
    esi = POP32_VAL(esp);
    ebp = POP32_VAL(esp);
    ebx = POP32_VAL(esp);
    if (TEST_NZ(_flag_a, _flag_b)) goto L_0087E7D7;
L_0087E7CD:
    PUSH32(esp, 0x000FFFFFu);
    RECOMP_CALL_P(sub_008C61D0, 0x1Fu, 0x17u, 0, 0x0087E480u);
    RECOMP_FLAGS_IN();
L_0087E7D7:
    _flag_a = (uint32_t)(esp); _flag_b = (uint32_t)(0x3Cu);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    esp = esp + 0x3Cu;
    _flag_k = FK_ADD;
    X87_CHECK_EXIT(0x0087E480u, 0, 0, 0); esp += 24; { RECOMP_EXIT_P(0xFFu); return; }
    RECOMP_EXIT_P(0xFFu);
}

static int ds_original(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    return void_native_mode_get(&cache, "depth-sort-original", "[depth-sort] original=%d (cached for this process)");
}

void void_depth_order_dispatch(void) { if (ds_original()) sub_008805C0(); else void_depth_order(); }
void void_depth_triangles_dispatch(void) { if (ds_original()) sub_0087E480(); else void_depth_triangles(); }
