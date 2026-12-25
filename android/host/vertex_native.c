/* NGScene's software vertex pipeline: four per-vertex loops that the profile
 * of a battle puts at about a fifth of the game thread (ToE, 2026-11-14):
 *
 *   00CF92C0  directional light: per vertex normal (4 packed bytes) . light
 *             direction (PMADDWD), front/back colour pair (PMULHW), two
 *             packed colours out (diffuse, specular); calls the vector resize
 *             00738840 twice and, for a back light, 00CF8AC0/00CF88F0 first.
 *   00CF8D80  point light: |L|^2 test and colour scale on the x87, then per
 *             vertex the clamped N.L times the light colour, saturating-added
 *             to a 4x16-bit accumulator.
 *   00CF8F30  the accumulated light through a cubic curve and a 32 KiB table
 *             (0x010C5990) into packed colours, usually in place.
 *   00C687C0  SSE bone blend: up to four 4x4 bone matrices weighted per
 *             vertex, transposed, applied to the position.
 *
 * Each kernel reproduces what its production body leaves behind (tools/
 * build_android.py: x87 precision rounding and x87 locals, packed SSE with the
 * x86 NaN rules, the masked call protocol whose exits publish all eight
 * registers): guest memory including the stack slots below the final ESP, all
 * GPRs, ESP after `ret n`, the MMX/SSE registers, the x87 compare state and
 * the loop's backward-branch count. Lazy flags and the x87 window are left
 * alone, as the production bodies do (flags_out false; x87 c=0/p=0).
 *
 * A kernel runs natively only when it can prove the result equals the
 * original's: no read range may overlap a range it writes (the stack frame
 * included), no range may wrap the 4 GiB space, and no cooperative hand-over
 * (RECOMP_BACKEDGE) may fall inside its loop. Otherwise, before any side
 * effect, it runs the original lifted body. 00CF92C0 calls guest functions
 * first, so its loop also has an exact literal form for those cases.
 *
 * Addresses are ToE's; tools/port_patches.py maps them for 1.6 and 2.1
 * (config/{vanilla,hof}.patches.json: reference_addresses of this file).
 * <data>/native-vertex-original = 1 runs the originals; no file runs the kernels. */
#include "host.h"
#include <stdio.h>
#include <string.h>
#include "native_mode.h"

extern void sub_00CF8D80(void);
extern void sub_00CF8F30(void);
extern void sub_00C687C0(void);
extern void sub_00CF92C0(void);
extern void sub_00738840(void);
extern void sub_00CF8AC0(void);
extern void sub_00CF88F0(void);

#define VERTEX_POINT_MIN   0x00E12F24u   /* float: smallest |L|^2 the point light accepts */
#define VERTEX_POINT_SCALE 0x00E951A0u   /* float: colour scale to 16-bit fixed point */
#define VERTEX_CURVE_TABLE 0x010C5990u   /* 32 KiB: 15-bit light to a colour byte */

/* ---------------------------------------------------------------- mode */
/* <data>/native-vertex-original = 1 runs the original bodies (A/B and rollback),
 * cached once per process like every native group (native_mode.h).
 *
 * Same-process A/B for measurements: when <data>/native-vertex-live exists at the
 * first call, its first byte is read again at most once a second ('1' runs the
 * originals, anything else the kernels; a removed file keeps the last choice).
 * Both paths leave the same guest state, so a switch between two calls is not
 * visible to the game. Without that file at the first call nothing more is read. */
static int vertex_live_read(char *first)
{
    char path[1024];
    const char *directory = void_data_dir();
    int length = directory ? snprintf(path, sizeof path, "%s/native-vertex-live", directory) : -1;
    if (length < 0 || (size_t)length >= sizeof path) return 0;
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
    int c = fgetc(file);
    fclose(file);
    *first = c == EOF ? 0 : (char)c;
    return 1;
}

static int vertex_original_choice(int cached)
{
    static _Atomic(int) live = -2;          /* -2 not looked at, -1 no live file, 0/1 the live choice */
    static _Atomic(uint64_t) next_read;
    int choice = __c11_atomic_load(&live, __ATOMIC_ACQUIRE);
    if (choice == -1) return cached;
    char first = 0;
    if (choice == -2) {
        if (!vertex_live_read(&first)) {
            __c11_atomic_store(&live, -1, __ATOMIC_RELEASE);
            return cached;
        }
    } else {
        const uint64_t now = void_perf_now_ns();
        if (now < __c11_atomic_load(&next_read, __ATOMIC_RELAXED)) return choice;
        if (!vertex_live_read(&first)) first = choice ? '1' : '0';
    }
    const int next = first == '1';
    __c11_atomic_store(&next_read, void_perf_now_ns() + 1000000000ull, __ATOMIC_RELAXED);
    if (next != choice) void_log("[vertex-native] live original=%d", next);
    __c11_atomic_store(&live, next, __ATOMIC_RELEASE);
    return next;
}

static int vertex_native_enabled(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    const int cached = void_native_mode_get(&cache, "native-vertex-original", "[vertex-native] original=%d (cached for this process)");
    return !vertex_original_choice(cached);
}

/* ------------------------------------------------------------ helpers */
/* Plain guest accesses: only the machine owner runs here and nothing hands
 * the machine over inside a fast loop. memcpy keeps unaligned data legal. */
static inline uint8_t ld8(uint32_t va) { return *(const uint8_t *)GPTR(va); }
static inline uint16_t ld16(uint32_t va) { uint16_t v; memcpy(&v, GPTR(va), 2); return v; }
static inline uint32_t ld32(uint32_t va) { uint32_t v; memcpy(&v, GPTR(va), 4); return v; }
static inline uint64_t ld64(uint32_t va) { uint64_t v; memcpy(&v, GPTR(va), 8); return v; }
static inline float ldf(uint32_t va) { float v; memcpy(&v, GPTR(va), 4); return v; }
static inline void st16(uint32_t va, uint16_t v) { memcpy(GPTR(va), &v, 2); }
static inline void st32(uint32_t va, uint32_t v) { memcpy(GPTR(va), &v, 4); }
static inline void st64(uint32_t va, uint64_t v) { memcpy(GPTR(va), &v, 8); }
static inline void stf(uint32_t va, float v) { memcpy(GPTR(va), &v, 4); }

/* Guest ranges as 64-bit spans: a span past 4 GiB never takes a fast path. */
static inline int fits(uint64_t at, uint64_t size) { return at + size <= 0x100000000ull; }
static inline int apart(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) { return a + an <= b || b + bn <= a; }

/* PMADDWD and the following PADDD wrap, including the -32768 squared pair.
 * Keep the lanes packed through the reduction instead of extracting bytes. */
static inline uint32_t light_dot(uint32_t normal,uint64_t bias,uint64_t direction)
{
    const uint64_t decoded=mmx_psubw(mmx_punpcklbw(normal,normal),bias);
    const uint64_t pairs=mmx_pmaddwd(decoded,direction);
    return (uint32_t)pairs+(uint32_t)(pairs>>32);
}

/* True when `edges` more backward branches cannot reach a hand-over. The lifted
 * loop does `if (++counter >= RECOMP_YIELD_EVERY && hook) { counter = 0; ... }`. */
static inline int no_handover(uint64_t edges)
{
    return !recomp_yield_hook || (uint64_t)g_backedges + edges < RECOMP_YIELD_EVERY;
}

/* ------------------------------------------------ eight vertices at a time */
/* The loops below repeat the packed arithmetic of one vertex for eight. Integers only: the same wraps,
 * truncations and saturations at the same places. A run starts behind the vertices before the first
 * normal that is not 0 (they keep what the registers held at the entry) and ends before the last
 * vertex the original really computes, so the one-vertex loop leaves the registers and the frame.
 * <data>/vertex-batch-original = 1 keeps the one-vertex loops everywhere. */
static int vertex_batch_original(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    return void_native_mode_get(&cache, "vertex-batch-original", "[vertex-batch] original=%d (cached for this process)");
}
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
enum { BATCH_LEAST = 16 };
typedef uint8_t batch_b16 __attribute__((vector_size(16)));
typedef uint8_t batch_b8 __attribute__((vector_size(8)));
typedef int16_t batch_s8 __attribute__((vector_size(16)));
typedef uint16_t batch_u8 __attribute__((vector_size(16)));
typedef int16_t batch_s4 __attribute__((vector_size(8)));
typedef int32_t batch_w4 __attribute__((vector_size(16)));
typedef uint32_t batch_n4 __attribute__((vector_size(16)));
#define BATCH_LOW(v) __builtin_shufflevector((v), (v), 0, 1, 2, 3)
#define BATCH_HIGH(v) __builtin_shufflevector((v), (v), 4, 5, 6, 7)
#define BATCH_SPLAT(x) ((batch_s8){(x), (x), (x), (x), (x), (x), (x), (x)})
#define BATCH_WIDE(a, b) (__builtin_convertvector((a), batch_w4) * __builtin_convertvector((b), batch_w4))
/* a * lane k of the four words, as two halves */
#if defined(__aarch64__)
typedef int16x4_t batch_words;
static inline batch_words batch_load(uint64_t v) { return vcreate_s16(v); }
#define BATCH_TIMES_LOW(a, words, k) ((batch_w4)vmull_lane_s16(vget_low_s16((int16x8_t)(a)), (words), (k)))
#define BATCH_TIMES_HIGH(a, words, k) ((batch_w4)vmull_high_lane_s16((int16x8_t)(a), (words), (k)))
#define BATCH_DOUBLE_HIGH(a, words, k) ((batch_s8)vqdmulhq_lane_s16((int16x8_t)(a), (words), (k)))
#define BATCH_LANE(words, k) ((batch_s8)vdupq_lane_s16((words), (k)))
#else
typedef uint64_t batch_words;
static inline batch_words batch_load(uint64_t v) { return v; }
#define BATCH_LANE(words, k) BATCH_SPLAT((int16_t)(uint16_t)((words) >> (16u * (k))))
#define BATCH_TIMES_LOW(a, words, k) BATCH_WIDE(BATCH_LOW(a), BATCH_LOW(BATCH_LANE(words, k)))
#define BATCH_TIMES_HIGH(a, words, k) BATCH_WIDE(BATCH_HIGH(a), BATCH_HIGH(BATCH_LANE(words, k)))
#define BATCH_DOUBLE_HIGH(a, words, k) batch_double_high((a), BATCH_LANE(words, k))
#endif

/* (2ab) >> 16 per lane; never called with both -32768, where the instruction saturates. */
static inline batch_s8 batch_double_high(batch_s8 a, batch_s8 b)
{
#if defined(__aarch64__)
    return (batch_s8)vqdmulhq_s16((int16x8_t)a, (int16x8_t)b);
#else
    return __builtin_shufflevector(__builtin_convertvector(BATCH_WIDE(BATCH_LOW(a), BATCH_LOW(b)) >> 15, batch_s4),
                                   __builtin_convertvector(BATCH_WIDE(BATCH_HIGH(a), BATCH_HIGH(b)) >> 15, batch_s4),
                                   0, 1, 2, 3, 4, 5, 6, 7);
#endif
}

/* light_dot of eight packed normals: PUNPCKLBW with itself, PSUBW, PMADDWD and PADDD, all wrapping. */
static inline __attribute__((always_inline)) void batch_dots(batch_b16 a, batch_b16 b, const batch_s8 bias[4],
                                                             batch_words direction, batch_w4 *low, batch_w4 *high)
{
    const batch_b16 even = __builtin_shufflevector(a, b, 0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30);
    const batch_b16 odd = __builtin_shufflevector(a, b, 1, 3, 5, 7, 9, 11, 13, 15, 17, 19, 21, 23, 25, 27, 29, 31);
    const batch_s8 word[4] = {
        (batch_s8)__builtin_shufflevector(even, even, 0, 0, 2, 2, 4, 4, 6, 6, 8, 8, 10, 10, 12, 12, 14, 14) - bias[0],
        (batch_s8)__builtin_shufflevector(odd, odd, 0, 0, 2, 2, 4, 4, 6, 6, 8, 8, 10, 10, 12, 12, 14, 14) - bias[1],
        (batch_s8)__builtin_shufflevector(even, even, 1, 1, 3, 3, 5, 5, 7, 7, 9, 9, 11, 11, 13, 13, 15, 15) - bias[2],
        (batch_s8)__builtin_shufflevector(odd, odd, 1, 1, 3, 3, 5, 5, 7, 7, 9, 9, 11, 11, 13, 13, 15, 15) - bias[3]};
    *low = BATCH_TIMES_LOW(word[0], direction, 0) + BATCH_TIMES_LOW(word[1], direction, 1) +
           BATCH_TIMES_LOW(word[2], direction, 2) + BATCH_TIMES_LOW(word[3], direction, 3);
    *high = BATCH_TIMES_HIGH(word[0], direction, 0) + BATCH_TIMES_HIGH(word[1], direction, 1) +
            BATCH_TIMES_HIGH(word[2], direction, 2) + BATCH_TIMES_HIGH(word[3], direction, 3);
}

/* PSRAW 4 and PACKUSWB of eight sums */
static inline batch_b8 batch_byte(batch_s8 sum)
{
#if defined(__aarch64__)
    return (batch_b8)vqshrun_n_s16((int16x8_t)sum, 4);
#else
    const batch_s8 zero = BATCH_SPLAT(0), full = BATCH_SPLAT(255);
    return __builtin_convertvector(__builtin_elementwise_min(__builtin_elementwise_max(sum >> 4, zero), full), batch_b8);
#endif
}

/* light_colour of eight vertices in channel k: PMULHW (the doubled high half, halved), PADDW twice. */
#define BATCH_CHANNEL(k) batch_byte(base[k] + (BATCH_DOUBLE_HIGH(front, front_colour, k) >> 1) + \
                                    (BATCH_DOUBLE_HIGH(behind, back_colour, k) >> 1))
static inline __attribute__((always_inline)) void batch_colours(uint8_t *out, batch_s8 front, batch_s8 behind,
        const batch_s8 base[4], batch_words front_colour, batch_words back_colour)
{
    const batch_b8 r = BATCH_CHANNEL(0), g = BATCH_CHANNEL(1), b = BATCH_CHANNEL(2), a = BATCH_CHANNEL(3);
#if defined(__aarch64__)
    const uint16x8_t rg = vreinterpretq_u16_u8(vzip1q_u8(vcombine_u8((uint8x8_t)r, vdup_n_u8(0)), vcombine_u8((uint8x8_t)g, vdup_n_u8(0)))),
                     ba = vreinterpretq_u16_u8(vzip1q_u8(vcombine_u8((uint8x8_t)b, vdup_n_u8(0)), vcombine_u8((uint8x8_t)a, vdup_n_u8(0))));
    vst1q_u16((uint16_t *)out, vzip1q_u16(rg, ba));
    vst1q_u16((uint16_t *)(out + 16), vzip2q_u16(rg, ba));
#else
    const batch_u8 rg = (batch_u8)__builtin_shufflevector(r, g, 0, 8, 1, 9, 2, 10, 3, 11, 4, 12, 5, 13, 6, 14, 7, 15);
    const batch_u8 ba = (batch_u8)__builtin_shufflevector(b, a, 0, 8, 1, 9, 2, 10, 3, 11, 4, 12, 5, 13, 6, 14, 7, 15);
    const batch_u8 first = __builtin_shufflevector(rg, ba, 0, 8, 1, 9, 2, 10, 3, 11);
    const batch_u8 second = __builtin_shufflevector(rg, ba, 4, 12, 5, 13, 6, 14, 7, 15);
    memcpy(out, &first, 16);
    memcpy(out + 16, &second, 16);
#endif
}
#undef BATCH_CHANNEL

/* Vertices i..stop of 00CF92C0, eight at a time; returns the first one not done. Every normal is
 * computed, also one equal to its neighbour: the result depends on the normal alone. */
static uint32_t light_batch(uint32_t i, uint32_t stop, uint32_t normals, uint32_t diffuse, uint32_t specular,
                            uint32_t light, uint64_t back0)
{
    const batch_words base_colour = batch_load(ld64(light)), front0 = batch_load(ld64(light + 8u)),
                      front1 = batch_load(ld64(light + 0x10u)), back1 = batch_load(ld64(light + 0x18u)),
                      direction = batch_load(ld64(light + 0x20u)), bias_words = batch_load(ld64(light + 0x28u)),
                      back = batch_load(back0);
    const batch_s8 base[4] = {BATCH_LANE(base_colour, 0), BATCH_LANE(base_colour, 1), BATCH_LANE(base_colour, 2), BATCH_LANE(base_colour, 3)};
    const batch_s8 bias[4] = {BATCH_LANE(bias_words, 0), BATCH_LANE(bias_words, 1), BATCH_LANE(bias_words, 2), BATCH_LANE(bias_words, 3)};
    const batch_s8 zero = BATCH_SPLAT(0);
    const uint8_t *in = (const uint8_t *)GPTR(normals) + 4u * (size_t)i;
    uint8_t *out0 = (uint8_t *)GPTR(diffuse) + 4u * (size_t)i, *out1 = (uint8_t *)GPTR(specular) + 4u * (size_t)i;
    for (; i + 8u <= stop; i += 8u, in += 32, out0 += 32, out1 += 32) {
        batch_b16 a, b;
        batch_w4 low, high;
        memcpy(&a, in, 16);
        memcpy(&b, in + 16, 16);
        batch_dots(a, b, bias, direction, &low, &high);
        /* PSRAD 15, then the LOW word of the dword */
        const batch_s8 facing = __builtin_shufflevector(__builtin_convertvector(low >> 15, batch_s4),
                                                        __builtin_convertvector(high >> 15, batch_s4), 0, 1, 2, 3, 4, 5, 6, 7);
        const batch_s8 front = __builtin_elementwise_max(facing, zero), behind = ~__builtin_elementwise_min(facing, zero);
        batch_colours(out0, front, behind, base, front0, back);
        batch_colours(out1, front, behind, base, front1, back1);
    }
    return i;
}

/* Vertices i..stop of 00CF8D80, eight at a time; returns the first one not done. The accumulators do not
 * overlap the normals (checked by the caller). colour is MM7; its products get 0x1000 and PSRAD 13. */
static uint32_t point_batch(uint32_t i, uint32_t stop, uint32_t normals, uint32_t acc, uint64_t light, uint64_t bias_words,
                            uint64_t colour)
{
    const batch_words direction = batch_load(light), bias_lanes = batch_load(bias_words);
    const batch_s8 bias[4] = {BATCH_LANE(bias_lanes, 0), BATCH_LANE(bias_lanes, 1), BATCH_LANE(bias_lanes, 2), BATCH_LANE(bias_lanes, 3)};
    const uint8_t *in = (const uint8_t *)GPTR(normals) + 20u * (size_t)i;
    uint8_t *out = (uint8_t *)GPTR(acc) + 8u * (size_t)i;
    for (; i + 8u <= stop; i += 8u, in += 160, out += 64) {
        batch_n4 a, b;
        for (unsigned k = 0; k < 4; ++k) {
            uint32_t v;
            memcpy(&v, in + 20u * k, 4); a[k] = v;
            memcpy(&v, in + 80u + 20u * k, 4); b[k] = v;
        }
        batch_w4 low, high;
        batch_dots((batch_b16)a, (batch_b16)b, bias, direction, &low, &high);
        batch_s8 part[4], sum[4];
#if defined(__aarch64__)
        const int16x8_t strength = vmaxq_s16(vqshrn_high_n_s32(vqshrn_n_s32((int32x4_t)low, 15), (int32x4_t)high, 15), vdupq_n_s16(0));
        const int16x4_t tint = vcreate_s16(colour);
#define POINT_PART(k) (batch_s8)vqrshrn_high_n_s32(vqrshrn_n_s32(vmull_lane_s16(vget_low_s16(strength), tint, k), 13), \
                                                   vmull_high_lane_s16(strength, tint, k), 13)
        part[0] = POINT_PART(0); part[1] = POINT_PART(1); part[2] = POINT_PART(2); part[3] = POINT_PART(3);
#undef POINT_PART
#else
        const batch_w4 none = {0, 0, 0, 0}, top = {32767, 32767, 32767, 32767}, least = {-32768, -32768, -32768, -32768},
                       half = {0x1000, 0x1000, 0x1000, 0x1000};
        const batch_w4 s0 = __builtin_elementwise_min(__builtin_elementwise_max(low >> 15, none), top),
                       s1 = __builtin_elementwise_min(__builtin_elementwise_max(high >> 15, none), top);
        for (unsigned k = 0; k < 4; ++k) {
            const int32_t c = (int16_t)(uint16_t)(colour >> (16u * k));
            const batch_w4 tint = {c, c, c, c};
            const batch_w4 p0 = __builtin_elementwise_min(__builtin_elementwise_max((s0 * tint + half) >> 13, least), top),
                           p1 = __builtin_elementwise_min(__builtin_elementwise_max((s1 * tint + half) >> 13, least), top);
            part[k] = __builtin_shufflevector(__builtin_convertvector(p0, batch_s4), __builtin_convertvector(p1, batch_s4),
                                              0, 1, 2, 3, 4, 5, 6, 7);
        }
#endif
        const batch_w4 ab0 = (batch_w4)__builtin_shufflevector(part[0], part[1], 0, 8, 1, 9, 2, 10, 3, 11),
                       ab1 = (batch_w4)__builtin_shufflevector(part[0], part[1], 4, 12, 5, 13, 6, 14, 7, 15),
                       cd0 = (batch_w4)__builtin_shufflevector(part[2], part[3], 0, 8, 1, 9, 2, 10, 3, 11),
                       cd1 = (batch_w4)__builtin_shufflevector(part[2], part[3], 4, 12, 5, 13, 6, 14, 7, 15);
        memcpy(sum, out, 64);
        sum[0] = __builtin_elementwise_add_sat(sum[0], (batch_s8)__builtin_shufflevector(ab0, cd0, 0, 4, 1, 5));
        sum[1] = __builtin_elementwise_add_sat(sum[1], (batch_s8)__builtin_shufflevector(ab0, cd0, 2, 6, 3, 7));
        sum[2] = __builtin_elementwise_add_sat(sum[2], (batch_s8)__builtin_shufflevector(ab1, cd1, 0, 4, 1, 5));
        sum[3] = __builtin_elementwise_add_sat(sum[3], (batch_s8)__builtin_shufflevector(ab1, cd1, 2, 6, 3, 7));
        memcpy(out, sum, 64);
    }
    return i;
}

/* The batch of n normals at `at`, `step` bytes apart: from the first that is not 0 to the last vertex
 * that differs from its neighbour (that one and its repeats stay with the one-vertex loop). */
static int batch_range(const uint8_t *at, uint32_t step, uint32_t n, uint32_t *first, uint32_t *stop)
{
    uint32_t a, b, i = 0, k = n - 1u;
    if (n < BATCH_LEAST) return 0;
    for (; i < n; ++i) { memcpy(&a, at + (size_t)i * step, 4); if (a) break; }
    memcpy(&a, at + (size_t)k * step, 4);
    for (; k > i; --k, a = b) { memcpy(&b, at + (size_t)(k - 1u) * step, 4); if (b != a) break; }
    *first = i;
    *stop = k;
    return i + 8u <= k;
}

/* The production body's entry record (trace/diagnostic builds only). */
#if defined(RECOMP_TRACE)
#define VERTEX_ENTER(va) (g_cur_func = (va), g_enter_trace[g_enter_idx++ & (RECOMP_ENTER_SIZE - 1)] = (va))
#elif defined(RECOMP_CALL_DIAG)
#define VERTEX_ENTER(va) (g_cur_func = (va))
#else
#define VERTEX_ENTER(va) ((void)0)
#endif

/* --------------------------------------------------- 00CF8D80 point light */
/* EDX light {int16 x, y, z, w}, ECX colour float[3], EBX vertex count,
 * [esp+4] accumulator vector {begin..}, [esp+8] vertex stream (normal at +8,
 * stride 20); RET 8. */
/* The production body of 00CF8D80 keeps this prefix on the live window (fild,
 * fmul, faddp, fcomp, fstp, then three fld/fmul/fstp/fistp). fistp leaves
 * void_fpu_cmp as 0x10000|sw, including C1 when the rounding stepped up. */
static int point_too_short(int32_t x, int32_t y, int32_t z, uint32_t *status_ax)
{
    fp_push((double)z);
    fp_push((double)y);
    fp_push((double)x);
    { double v = g_st[0]; int64_t s = g_st_i64[0]; fp_push(v); g_st_i64[0] = s; }
    g_st_i64[0] = 0; g_st[0] *= g_st[1]; g_st[0] = fp_pc(g_st[0]);
    { double v = g_st[2]; int64_t s = g_st_i64[2]; fp_push(v); g_st_i64[0] = s; }
    g_st_i64[0] = 0; g_st[0] *= g_st[3]; g_st[0] = fp_pc(g_st[0]);
    g_st_i64[1] = 0; { double v = fp_pop(); g_st[0] += v; } g_st[0] = fp_pc(g_st[0]);
    { double v = g_st[3]; int64_t s = g_st_i64[3]; fp_push(v); g_st_i64[0] = s; }
    g_st_i64[0] = 0; g_st[0] *= g_st[4]; g_st[0] = fp_pc(g_st[0]);
    g_st_i64[1] = 0; { double v = fp_pop(); g_st[0] += v; } g_st[0] = fp_pc(g_st[0]);
    void_fpu_cmp = FPU_CMP(g_st[0], (double)ldf(VERTEX_POINT_MIN));
    fp_pop();
    lift32_occupy(&g_fpu_tw, &g_fp_top, &g_fpu_top_bias, 0); fp_pop();
    *status_ax = lift32_status();
    lift32_occupy(&g_fpu_tw, &g_fp_top, &g_fpu_top_bias, 0); fp_pop();
    lift32_occupy(&g_fpu_tw, &g_fp_top, &g_fpu_top_bias, 0); fp_pop();
    return __builtin_parity(((*status_ax >> 8) & 5u));
}

static int32_t point_colour_word(float component, float scale, uint32_t float_at, uint32_t int_at)
{
    fp_push((double)component);
    g_st_i64[0] = 0;
    g_st[0] *= (double)scale;
    g_st[0] = fp_pc(g_st[0]);
    const float bits = fp_f32(fp_pop());
    stf(float_at, bits);
    fp_push(bits);
    const uint64_t q = lift32_fist_status(g_st[0], g_st_i64[0], 32, g_fpu_cw, 0);
    fp_pop();
    const int32_t word = (int32_t)q;
    st32(int_at, (uint32_t)word);
    return word;
}

static int vertex_point(void)
{
    const uint32_t E = g_esp, dir = g_edx, color = g_ecx, count = g_ebx;
    if (E < 0x40u || !fits(E, 12)) return 0;
    const uint32_t F = (E - 4u) & ~7u, S = F - 0x20u;
    const uint64_t frame = S - 8u, frame_size = (uint64_t)E + 12u - frame;
    if (!fits(dir, 8) || !fits(color, 12) || !apart(dir, 8, frame, frame_size) ||
        !apart(color, 12, frame, frame_size)) return 0;
    const int32_t n = (int32_t)count;
    uint32_t acc = 0, normals = 0;
    if (n > 0) {
        if (n > (1 << 24) || !no_handover((uint64_t)n)) return 0;
        const uint32_t vector = ld32(E + 4u);
        normals = ld32(E + 8u) + 8u;
        if (!fits(vector, 4) || !apart(vector, 4, frame, frame_size)) return 0;
        acc = ld32(vector);
        const uint64_t acc_size = 8ull * (uint64_t)n, normal_size = 20ull * (uint64_t)(n - 1) + 4u;
        if (!fits(acc, acc_size) || !fits(normals, normal_size) ||
            !apart(acc, acc_size, frame, frame_size) || !apart(acc, acc_size, dir, 8) ||
            !apart(acc, acc_size, normals, normal_size) || !apart(acc, acc_size, vector, 4) ||
            !apart(normals, normal_size, frame, frame_size)) return 0;
    }
    VERTEX_ENTER(0x00CF8D80u);

    /* push ebp; and esp, -8; sub esp, 0x20; three FILDs through [S]; push esi/edi. */
    st32(E - 4u, g_ebp);
    const int32_t z = (int16_t)ld16(dir + 4u), y = (int16_t)ld16(dir + 2u), x = (int16_t)ld16(dir);
    st32(S, (uint32_t)x);
    st32(S - 4u, g_esi);
    st32(S - 8u, g_edi);
    uint32_t status = 0;
    if (point_too_short(x, y, z, &status)) {      /* test ah, 5; jnp: the light is too short */
        g_eax = ((uint32_t)x & 0xFFFF0000u) | status;
        g_esp = E + 12u;
        return 1;
    }

    /* Colour words: each float * scale, stored as a float, reloaded and FISTP'd. */
    const float scale = ldf(VERTEX_POINT_SCALE);
    st16(S + 0x18u, 0x8000u); st16(S + 0x1Au, 0x8000u); st16(S + 0x1Cu, 0x8000u);
    const int32_t red_word = point_colour_word(ldf(color), scale, S, S + 4u);
    st16(S + 8u, 0x1000u); st16(S + 0xCu, 0x1000u); st16(S + 0xEu, 0); st16(S + 0xAu, 0);
    st16(S + 0x14u, (uint16_t)red_word);
    const int32_t green_word = point_colour_word(ldf(color + 4u), scale, S + 4u, S);
    st16(S + 0x12u, (uint16_t)green_word);
    const int32_t blue_word = point_colour_word(ldf(color + 8u), scale, S + 4u, S);
    st16(S + 0x10u, (uint16_t)blue_word);
    const uint64_t mm7 = ld64(S + 0x10u), mm5 = ld64(S + 8u);
    st32(S + 8u, dir);
    g_mm[7] = mm7;
    g_mm[5] = mm5;
    if (n <= 0) {
        g_eax = 0;
        g_ecx = (color & 0xFFFF0000u) | (uint16_t)blue_word;
        g_esp = E + 12u;
        return 1;
    }

    /* The bias qword includes the stack word at S+0x1E nobody wrote: as the original. */
    const uint64_t bias = ld64(S + 0x18u), light = ld64(dir);
    /* Lane math of the MMX sequence: PMADDWD pairs and PADDD wrap at 32 bits,
     * PACKSSDW saturates, the PMULHW/PMULLW pair is the exact 32-bit product,
     * mm5 adds 0x1000 to both dwords before PSRAD 13 (no wrap: |product| < 2^30). */
    uint64_t contribution = mm7;
    uint64_t mm0 = g_mm[0], mm1 = g_mm[1], mm2 = g_mm[2], mm3 = g_mm[3], mm6 = g_mm[6];
    uint32_t previous = 0, normal = 0, slot = 0;
    int16_t strength = 0;
    int computed = 0, last_cached = 0;
    int32_t from = 0;
    uint32_t first, stop;
    if (batch_range(GPTR(normals), 20u, (uint32_t)n, &first, &stop) && !vertex_batch_original()) {
        for (uint32_t i = 0; i < first; ++i) st64(acc + 8u * i, mmx_paddsw(ld64(acc + 8u * i), contribution));
        from = (int32_t)point_batch(first, stop, normals, acc, light, bias, mm7);
        previous = ~ld32(normals + 20u * (uint32_t)from);      /* compute the next one */
    }
    for (int32_t i = from; i < n; ++i) {
        normal = ld32(normals + 20u * (uint32_t)i);
        slot = acc + 8u * (uint32_t)i;
        const uint64_t old = ld64(slot);
        if (normal == previous) {
            mm0 = mmx_paddsw(old, contribution);
            st64(slot, mm0);
            last_cached = 1;
            continue;
        }
        const uint32_t dot = light_dot(normal,bias,light);
        const int32_t scaled = (int32_t)dot >> 15;
        strength = scaled > 32767 ? 32767 : scaled > 0 ? (int16_t)scaled : 0;
        const uint64_t splat = (uint64_t)(uint16_t)strength * 0x0001000100010001ull;
        const uint64_t high = mmx_pmulhw(splat,mm7), low = mmx_pmullw(splat,mm7);
        const uint64_t lo = mmx_psrad(mmx_paddd(mmx_punpcklwd(low,high),mm5),13);
        const uint64_t hi = mmx_psrad(mmx_paddd(mmx_punpckhwd(low,high),mm5),13);
        const uint64_t packed = mmx_packssdw(lo,hi);
        contribution = packed;
        mm6 = old;
        mm2 = mmx_paddsw(contribution, old);
        st64(slot, mm2);
        previous = normal;
        computed = 1;
        last_cached = 0;
    }
    if (computed) {
        /* The registers of the last computed vertex, then a later cached one's MM0. */
        const uint64_t splat = (uint64_t)(uint16_t)strength * 0x0001000100010001ull;
        const uint64_t high = mmx_pmulhw(splat, mm7), low = mmx_pmullw(splat, mm7);
        mm1 = low;
        mm3 = mmx_psrad(mmx_paddd(mmx_punpckhwd(low, high), mm5), 13);
        if (!last_cached) mm0 = high;
    }
    st32(S + 4u, normal);
    st32(S, slot);
    st64(S + 0x10u, contribution);
    g_mm[0] = mm0; g_mm[1] = mm1; g_mm[2] = mm2; g_mm[3] = mm3; g_mm[6] = mm6;
    g_backedges += (uint32_t)n;
    g_eax = (uint32_t)n;
    g_ecx = normal;
    g_edx = normals + 20u * (uint32_t)n;
    g_esp = E + 12u;
    return 1;
}


/* <data>/hot2-curve-original = 1 keeps the one-vertex kernel (A/B and rollback). */
static int curve_pair_original(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    return void_native_mode_get(&cache, "hot2-curve-original", "[hot2-curve] original=%d (cached for this process)");
}
typedef uint8_t curve_b8 __attribute__((vector_size(8)));
typedef uint16_t curve_h8 __attribute__((vector_size(16)));
typedef int16_t curve_s8 __attribute__((vector_size(16)));
typedef uint32_t curve_w8 __attribute__((vector_size(32)));

/* Same narrowing points as PMULHW/PMULLW/PSLLW/PADDSW. All arithmetic
 * is integer; neither x87 rounding nor the packed-SSE NaN rule is involved. */
static inline __attribute__((always_inline)) uint64_t curve_pair(uint64_t colour,
        uint32_t accumulators, uint32_t table)
{
    curve_b8 bytes;
    memcpy(&bytes, &colour, sizeof bytes);
    const curve_h8 c = (__builtin_convertvector(bytes, curve_h8) * 257u) >> 1;
    /* Both factors stay below 0x8000: the doubled high half without its lowest bit is (a * b >> 16) << 1. */
    const batch_s8 even = BATCH_SPLAT(-2);
    const curve_h8 square = (curve_h8)(batch_double_high((batch_s8)c, (batch_s8)c) & even);
    const curve_h8 cube = (curve_h8)(batch_double_high((batch_s8)square, (batch_s8)c) & even);
    const curve_h8 residue = ((curve_h8)(square * c) >> 2) | 0x4000u;
    curve_s8 acc, signed_cube;
    memcpy(&acc, GPTR(accumulators), sizeof acc);
    memcpy(&signed_cube, &cube, sizeof cube);
    const curve_s8 sum = __builtin_elementwise_add_sat(signed_cube, acc);
    curve_h8 shifted;
    memcpy(&shifted, &sum, sizeof shifted);
    shifted >>= 1;
    const curve_h8 zero = shifted == 0;
    const curve_h8 indices = (zero & residue) | (~zero & shifted);
    uint32_t lo = ld8(table + indices[0]);
    lo |= (uint32_t)ld8(table + indices[1]) << 8;
    lo |= (uint32_t)ld8(table + indices[2]) << 16;
    uint32_t hi = ld8(table + indices[4]);
    hi |= (uint32_t)ld8(table + indices[5]) << 8;
    hi |= (uint32_t)ld8(table + indices[6]) << 16;
    return lo | ((uint64_t)hi << 32);
}

/* ------------------------------------------------- 00CF8F30 light curve */
/* EAX accumulator vector {begin, end} (8 bytes per vertex), EDX output
 * vector, [esp+4] input colour vector; RET 4. */
static int vertex_curve(void)
{
    const uint32_t E = g_esp, accumulators = g_eax, output = g_edx;
    if (E < 0x20u || !fits(E, 8)) return 0;
    const uint64_t frame = E - 20u, frame_size = 28;
    if (!fits(accumulators, 8) || !fits(output, 4) || !apart(accumulators, 8, frame, frame_size) ||
        !apart(output, 4, frame, frame_size)) return 0;
    const uint32_t acc = ld32(accumulators), acc_end = ld32(accumulators + 4u), out = ld32(output);
    const uint32_t input = ld32(E + 4u);
    if (!fits(input, 4) || !apart(input, 4, frame, frame_size)) return 0;
    const uint32_t in = ld32(input);
    const int32_t count = (int32_t)(acc_end - acc) >> 3;
    const uint32_t end = out + (uint32_t)count * 4u;
    uint32_t n = 0;
    if (out < end) {
        /* Only the plain forward walk; a wrapped bound runs the original. */
        if (count <= 0 || count > (1 << 24) || !fits(out, 4ull * (uint64_t)count)) return 0;
        n = (uint32_t)count;
        if (!no_handover(n)) return 0;
        /* Input, accumulators, table and output may overlap each other: the
         * loop reads and writes them in the original's order. The frame not. */
        if (!fits(acc, 8ull * n) || !fits(in, 4ull * n) ||
            !apart(acc, 8ull * n, frame, frame_size) || !apart(in, 4ull * n, frame, frame_size) ||
            !apart(out, 4ull * n, frame, frame_size) || !apart(VERTEX_CURVE_TABLE, 0x8000, frame, frame_size))
            return 0;
    }
    VERTEX_ENTER(0x00CF8F30u);
    st32(E - 4u, g_ecx);
    st32(E - 8u, g_ebp);
    st32(E - 12u, g_esi);
    st32(E - 16u, g_edi);
    st32(E - 4u, acc);
    const uint64_t mm7 = 0, mm6 = 0x4000400040004000ull;
    uint32_t eax = (uint32_t)count;
    if (n) {
        st32(E - 20u, g_ebx);
        uint64_t m0 = g_mm[0], m1 = g_mm[1], m2 = g_mm[2], m3 = g_mm[3];
        uint32_t i = 0;
        /* Disjoint output admits reading two inputs before either store.
         * Keep the final vertex literal to reconstruct all live MMX lanes. */
        if (n > 2 && !curve_pair_original() &&
            (out == in || apart(out, 4ull * n, in, 4ull * n)) &&
            apart(out, 4ull * n, acc, 8ull * n) &&
            apart(out, 4ull * n, VERTEX_CURVE_TABLE, 0x8000)) {
            for (; i + 2 < n; i += 2) {
                const uint64_t values = curve_pair(ld64(in + 4u * i), acc + 8u * i, VERTEX_CURVE_TABLE);
                st64(out + 4u * i, values);
            }
        }
        for (; i < n; ++i) {
            const uint32_t colour = ld32(in + 4u * i);
            m0 = mmx_psrlw(mmx_punpcklbw(colour, colour), 1);
            m1 = m0;
            m0 = mmx_psllw(mmx_pmulhw(m0, m0), 1);
            m2 = m0;
            m0 = mmx_pmulhw(m0, m1);
            m2 = mmx_pmullw(m2, m1);
            m0 = mmx_psllw(m0, 1);
            m0 = mmx_paddsw(m0, ld64(acc + 8u * i));
            m0 = mmx_psrlw(m0, 1);
            m2 = mmx_psrlw(m2, 2) | mm6;
            m3 = mmx_pcmpeqw(m0, mm7);
            m2 &= m3;
            m3 = (~m3 & m0) | m2;
            const uint32_t low = (uint32_t)m3;
            m3 = mmx_psrlq(m3, 32);
            uint32_t value = ld8(VERTEX_CURVE_TABLE + (low & 0x7FFFu));
            value |= (uint32_t)ld8(VERTEX_CURVE_TABLE + ((low >> 16) & 0x7FFFu)) << 8;
            value |= (uint32_t)ld8(VERTEX_CURVE_TABLE + ((uint32_t)m3 & 0x7FFFu)) << 16;
            st32(out + 4u * i, value);
            eax = value;
        }
        st32(E + 4u, eax);
        st32(E - 4u, acc + 8u * n);
        g_mm[0] = m0; g_mm[1] = m1; g_mm[2] = m2; g_mm[3] = m3;
        g_backedges += n;
    }
    g_mm[6] = mm6;
    g_mm[7] = mm7;
    g_eax = eax;
    g_ecx = acc + 8u * n;
    g_edx = out + 4u * n;
    g_esp = E + 8u;
    return 1;
}

/* ------------------------------------------------- 00C687C0 bone blend */
typedef float vertex_f4 __attribute__((vector_size(16)));
typedef uint32_t vertex_u4 __attribute__((vector_size(16)));

/* tools/build_android.py packed_sse: the host product or sum, then x86's NaN
 * priority (destination, source, else the negative default NaN). */
static inline vertex_f4 sse_nan_rule(vertex_f4 r, vertex_f4 d, vertex_f4 s)
{
    vertex_u4 ru, du, su;
    memcpy(&ru, &r, sizeof ru); memcpy(&du, &d, sizeof du); memcpy(&su, &s, sizeof su);
    vertex_u4 rn = (ru & 0x7FFFFFFFu) > 0x7F800000u;
    if (__builtin_reduce_or(rn)) {
        vertex_u4 dn = (du & 0x7FFFFFFFu) > 0x7F800000u, sn = (su & 0x7FFFFFFFu) > 0x7F800000u;
        vertex_u4 nan = (dn & (du | 0x00400000u)) | (~dn & sn & (su | 0x00400000u)) | (~(dn | sn) & 0xFFC00000u);
        ru = (rn & nan) | (~rn & ru);
        memcpy(&r, &ru, sizeof r);
    }
    return r;
}
static inline vertex_f4 mulps(vertex_f4 d, vertex_f4 s) { return sse_nan_rule(d * s, d, s); }
static inline vertex_f4 addps(vertex_f4 d, vertex_f4 s) { return sse_nan_rule(d + s, d, s); }
static inline vertex_f4 ld128(uint32_t va) { vertex_f4 v; memcpy(&v, GPTR(va), 16); return v; }
static inline vertex_f4 splat(uint32_t bits)
{
    vertex_u4 u = {bits, bits, bits, bits};
    vertex_f4 v;
    memcpy(&v, &u, sizeof v);
    return v;
}
static inline uint32_t lane(vertex_f4 v, int i) { uint32_t b; memcpy(&b, (const char *)&v + 4 * i, 4); return b; }

/* One vertex of 00C687C0. `exact` applies the packed-SSE NaN rule to every
 * product and sum; regs receives xmm0..7 as the original leaves them. */
static inline __attribute__((always_inline)) vertex_f4 blend_vertex(uint32_t matrices, uint32_t weights, uint32_t in,
                                                                     int exact, vertex_f4 regs[8])
{
#define BLEND_MUL(d, s) (exact ? mulps((d), (s)) : (d) * (s))
#define BLEND_ADD(d, s) (exact ? addps((d), (s)) : (d) + (s))
    uint32_t bone = matrices + ((uint32_t)ld8(weights + 0x14u) << 6);
    vertex_f4 r0 = ld128(bone), r1 = ld128(bone + 0x10u), r2 = ld128(bone + 0x20u);
    const vertex_f4 r3 = ld128(bone + 0x30u);
    if (ld8(weights + 0x11u)) {
        vertex_f4 w = splat(ld32(weights));
        r0 = BLEND_MUL(r0, w); r1 = BLEND_MUL(r1, w); r2 = BLEND_MUL(r2, w);
        for (uint32_t k = 1; k < 4; ++k) {
            bone = matrices + ((uint32_t)ld8(weights + 0x14u + k) << 6);
            w = splat(ld32(weights + 4u * k));
            const vertex_f4 t0 = BLEND_MUL(ld128(bone), w), t1 = BLEND_MUL(ld128(bone + 0x10u), w),
                            t2 = BLEND_MUL(ld128(bone + 0x20u), w);
            r0 = BLEND_ADD(r0, t0); r1 = BLEND_ADD(r1, t1); r2 = BLEND_ADD(r2, t2);
            if (k == 3 || !ld8(weights + 0x11u + k)) break;
        }
    }
    /* The original's unpcklps/unpckhps transpose, as pure lane moves. */
    const vertex_f4 lo02 = __builtin_shufflevector(r0, r2, 0, 4, 1, 5), lo13 = __builtin_shufflevector(r1, r3, 0, 4, 1, 5),
                    hi02 = __builtin_shufflevector(r0, r2, 2, 6, 3, 7), hi13 = __builtin_shufflevector(r1, r3, 2, 6, 3, 7);
    const vertex_f4 c0 = __builtin_shufflevector(lo02, lo13, 0, 4, 1, 5), c1 = __builtin_shufflevector(lo02, lo13, 2, 6, 3, 7),
                    c2 = __builtin_shufflevector(hi02, hi13, 0, 4, 1, 5), c3 = __builtin_shufflevector(hi02, hi13, 2, 6, 3, 7);
    vertex_f4 p0 = BLEND_MUL(splat(ld32(in)), c0);
    vertex_f4 p1 = BLEND_MUL(splat(ld32(in + 4u)), c1);
    const vertex_f4 p2 = BLEND_MUL(splat(ld32(in + 8u)), c2);
    p0 = BLEND_ADD(p0, c3);
    p1 = BLEND_ADD(p1, p2);
    p0 = BLEND_ADD(p0, p1);
    regs[0] = splat(lane(p0, 2)); regs[1] = splat(lane(p0, 1)); regs[2] = p2; regs[3] = r3;
    regs[4] = c0; regs[5] = c1; regs[6] = c2; regs[7] = c3;
    return p0;
#undef BLEND_MUL
#undef BLEND_ADD
}

#if defined(__aarch64__)
/* Vertices 0..stop, not the last one of the mesh (its registers stay visible). The same products and the
 * same sums as blend_vertex, row by row instead of column by column: lane j of the result is
 * (x * r[j][0] + r[j][3]) + (y * r[j][1] + z * r[j][2]), and x86 and ARM sums of numbers do not depend on
 * the order of the two operands. r[j][3] * 1 is r[j][3]. A NaN in a stored lane (FMAX passes it on) sends
 * its eight vertices through the exact rule once more; the caller has proved that the output overlaps no
 * input. Positions are read and written 16 bytes at a time: the next vertex owns the last four. */
static void blend_batch(uint32_t stop, uint32_t matrices, uint32_t weights, uint32_t in, uint32_t out)
{
    const uint8_t *bones = (const uint8_t *)GPTR(matrices), *record = (const uint8_t *)GPTR(weights),
                  *source = (const uint8_t *)GPTR(in);
    uint8_t *target = (uint8_t *)GPTR(out);
    const float32x4_t one = vdupq_n_f32(1.0f);
    for (uint32_t i = 0; i < stop;) {
        const uint32_t block = stop - i < 8u ? stop - i : 8u;
        float32x4_t nan = vdupq_n_f32(0.0f);
        for (uint32_t k = 0; k < block; ++k, record += 24, source += 12, target += 12) {
            uint64_t tail;                           /* a byte, three "one more bone" bytes, four bone numbers */
            memcpy(&tail, record + 16, 8);
            const float *m = (const float *)(bones + ((tail >> 32 & 255u) << 6));
            float32x4_t r0 = vld1q_f32(m), r1 = vld1q_f32(m + 4), r2 = vld1q_f32(m + 8);
            if (__builtin_expect(tail & 0xFF00u, 0)) {
                const float32x4_t w = vld1q_f32((const float *)record);
                r0 = vmulq_laneq_f32(r0, w, 0); r1 = vmulq_laneq_f32(r1, w, 0); r2 = vmulq_laneq_f32(r2, w, 0);
#define BLEND_BONE(k, shift) do { m = (const float *)(bones + ((tail >> (shift) & 255u) << 6)); \
                r0 = vaddq_f32(r0, vmulq_laneq_f32(vld1q_f32(m), w, k)); \
                r1 = vaddq_f32(r1, vmulq_laneq_f32(vld1q_f32(m + 4), w, k)); \
                r2 = vaddq_f32(r2, vmulq_laneq_f32(vld1q_f32(m + 8), w, k)); } while (0)
                BLEND_BONE(1, 40);
                if (tail & 0xFF0000u) {
                    BLEND_BONE(2, 48);
                    if (tail & 0xFF000000u) BLEND_BONE(3, 56);
                }
#undef BLEND_BONE
            }
            const float32x4_t v = vcopyq_laneq_f32(vld1q_f32((const float *)source), 3, one, 0);
            r0 = vmulq_f32(r0, v); r1 = vmulq_f32(r1, v); r2 = vmulq_f32(r2, v);
            r0 = vextq_f32(r0, r0, 1); r1 = vextq_f32(r1, r1, 1); r2 = vextq_f32(r2, r2, 1);
            const float32x4_t p = vpaddq_f32(vpaddq_f32(r0, r1), vpaddq_f32(r2, r2));
            vst1q_f32((float *)target, p);
            nan = vmaxq_f32(nan, p);
        }
        if (__builtin_expect(vminvq_u32(vceqq_f32(nan, nan)) == 0, 0))
            for (uint32_t k = i; k < i + block; ++k) {
                vertex_f4 scratch[8];
                const vertex_f4 p = blend_vertex(matrices, weights + 0x18u * k, in + 12u * k, 1, scratch);
                memcpy(GPTR(out + 12u * k), &p, 12);
                /* the vertex behind the block is not written yet, or is the mesh's last one */
            }
        i += block;
    }
}
#endif

/* EAX vertex count, ECX -> bone matrix base (64 bytes each), [esp+4] positions
 * in, [esp+8] positions out (12 bytes each), [esp+12] weights (24 bytes:
 * float[4], 0x11..0x13 more-bone flags, 0x14..0x17 bone indices); RET 12. */
static int vertex_blend(void)
{
    const uint32_t E = g_esp, count = g_eax, matrix_pointer = g_ecx;
    if (E < 0x20u || !fits(E, 16)) return 0;
    const uint64_t frame = E - 20u, frame_size = 36;
    if (!fits(matrix_pointer, 4) || !apart(matrix_pointer, 4, frame, frame_size)) return 0;
    const int32_t n = (int32_t)count;
    uint32_t in = 0, out = 0, weights = 0;
    const uint32_t matrices = ld32(matrix_pointer);
    if (n > 0) {
        if (n > (1 << 24) || !no_handover((uint64_t)n)) return 0;
        in = ld32(E + 4u); out = ld32(E + 8u); weights = ld32(E + 12u);
        const uint64_t positions = 12ull * (uint64_t)n, records = 0x18ull * (uint64_t)n;
        /* Positions, weights and matrices may overlap each other: each vertex
         * reads all of its inputs before it writes, as the original. */
        if (!fits(in, positions) || !fits(out, positions) || !fits(weights, records) || !fits(matrices, 0x4000) ||
            !apart(in, positions, frame, frame_size) || !apart(out, positions, frame, frame_size) ||
            !apart(weights, records, frame, frame_size) || !apart(matrices, 0x4000, frame, frame_size)) return 0;
    }
    VERTEX_ENTER(0x00C687C0u);
    st32(E - 4u, g_ebp);
    st32(E - 8u, matrices);
    if (n <= 0) {
        g_edx = matrices;
        g_esp = E + 16u;
        return 1;
    }
    st32(E - 12u, g_ebx);
    st32(E - 16u, g_esi);
    st32(E - 20u, g_edi);
    vertex_f4 x[8];
    memcpy(x, g_xmm, sizeof x);
    int32_t from = 0;
#if defined(__aarch64__)
    if (n > 1 && apart(out, 12ull * (uint64_t)n, in, 12ull * (uint64_t)n) &&
        apart(out, 12ull * (uint64_t)n, weights, 0x18ull * (uint64_t)n) && apart(out, 12ull * (uint64_t)n, matrices, 0x4000) &&
        !vertex_batch_original()) {
        from = n - 1;
        blend_batch((uint32_t)from, matrices, weights, in, out);
        in += 12u * (uint32_t)from; out += 12u * (uint32_t)from; weights += 0x18u * (uint32_t)from;
    }
#endif
    for (int32_t i = from; i < n; ++i, in += 12u, out += 12u, weights += 0x18u) {
        vertex_f4 p0;
        if (i + 1 < n) {
            /* Without the NaN rule first: a NaN anywhere in rows 0-2 or the
             * position reaches a stored lane (no arithmetic drops a NaN), so a
             * vertex whose three stored lanes are numbers has the exact bits.
             * Only the last vertex's registers are visible afterwards. */
            vertex_f4 scratch[8];
            p0 = blend_vertex(matrices, weights, in, 0, scratch);
            vertex_u4 bits;
            memcpy(&bits, &p0, sizeof bits);
            const vertex_u4 nan = (bits & 0x7FFFFFFFu) > 0x7F800000u;
            if (nan[0] | nan[1] | nan[2]) p0 = blend_vertex(matrices, weights, in, 1, scratch);
        } else {
            p0 = blend_vertex(matrices, weights, in, 1, x);
        }
        st32(out, lane(p0, 0));
        st32(out + 4u, lane(p0, 1));
        st32(out + 8u, lane(p0, 2));
    }
    memcpy(g_xmm, x, sizeof x);
    st32(E + 4u, in);
    st32(E + 8u, out);
    st32(E + 12u, weights);
    g_backedges += (uint32_t)n;
    g_eax = 0;
    g_ecx = 12;
    g_edx = matrices;
    g_esp = E + 16u;
    return 1;
}

/* -------------------------------------------- 00CF92C0 directional light */
/* EBX light {+0 base colour pair, +8/+10 front colours, +18 back colour,
 * +20 direction, +28 bias}, EDI index vector (only its length, 2 bytes per
 * vertex), stack: normal vector*, back-light flag (byte), back-light source,
 * diffuse vector*, specular vector*; RET 0x14. */
static void light_call(void (*function)(void), uint32_t eax, uint32_t ecx, uint32_t edx, uint32_t *esp)
{
    /* RECOMP_CALL_P(.., 0x17, 0x17, 0, ..): return slot, EAX/ECX/EDX/ESP in and out. */
    *esp -= 4u;
    st32(*esp, RECOMP_RETADDR);
    g_eax = eax; g_ecx = ecx; g_edx = edx; g_esp = *esp;
    function();
    *esp = g_esp;
}

typedef struct light_loop {
    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi;
    uint64_t mm[8];
} light_loop;

/* One iteration exactly as the production body (memory re-read every time). */
static int light_step(light_loop *s)
{
    const uint32_t ebp = s->ebp, edi = s->edi;
    uint64_t *mm = s->mm;
    const uint32_t esp = s->esp;
    s->edx = ld32(esp + 0x2Cu);
    s->ecx = ld32(ld32(s->edx) + s->eax * 4u);
    const uint32_t previous = s->esi;
    st32(esp + 0x30u, s->ecx);
    if (s->ecx != previous) {
        s->esi = ld32(esp + 0x10u);
        mm[7] = (uint64_t)ld32(esp + 0x30u);
        mm[7] = mmx_punpcklbw(mm[7], mm[7]);
        mm[7] = mmx_psubw(mm[7], ld64(s->esi + 0x28u));
        mm[7] = mmx_pmaddwd(mm[7], ld64(s->esi + 0x20u));
        mm[6] = mmx_psrlq(mm[7], 32);
        mm[7] = mmx_paddd(mm[7], mm[6]);
        mm[7] = mmx_psrad(mm[7], 15);
        mm[7] = mmx_punpcklwd(mm[7], mm[7]);
        mm[7] = mmx_punpckldq(mm[7], mm[7]);
        mm[6] = mm[7];
        mm[5] = mm[7];
        mm[6] = mmx_psraw(mm[6], 16);
        mm[7] = mm[7] & mm[6];
        mm[6] = ~mm[6] & mm[5];
        mm[0] = mmx_pcmpeqw(mm[0], mm[0]);
        mm[7] = mm[7] ^ mm[0];
        mm[0] = ld64(s->esi);
        mm[1] = mm[0];
        mm[2] = ld64(s->esi + 8u);
        mm[3] = ld64(s->esi + 0x10u);
        mm[4] = ld64(s->esi + 0x18u);
        s->esi = ld32(esp + 0x3Cu);
        mm[5] = ld64(s->esi);
        mm[2] = mmx_pmulhw(mm[2], mm[6]);
        mm[3] = mmx_pmulhw(mm[3], mm[6]);
        mm[5] = mmx_pmulhw(mm[5], mm[7]);
        mm[4] = mmx_pmulhw(mm[4], mm[7]);
        mm[0] = mmx_paddw(mm[0], mm[2]);
        mm[1] = mmx_paddw(mm[1], mm[3]);
        mm[0] = mmx_paddw(mm[0], mm[5]);
        mm[1] = mmx_paddw(mm[1], mm[4]);
        mm[0] = mmx_psraw(mm[0], 4);
        mm[1] = mmx_psraw(mm[1], 4);
        mm[0] = mmx_packuswb(mm[0], mm[0]);
        mm[1] = mmx_packuswb(mm[1], mm[1]);
        st32(esp + 8u, (uint32_t)mm[0]);
        st32(esp + 0xCu, (uint32_t)mm[1]);
    }
    s->edx = ld32(ld32(esp + 0x38u));
    s->esi = ld32(esp + 8u);
    st32(s->edx + s->eax * 4u, s->esi);
    s->esi = ld32(esp + 0xCu);
    s->edx = ld32(ebp);
    st32(s->edx + s->eax * 4u, s->esi);
    s->esi = s->ecx;
    s->ecx = ld32(edi + 4u) - ld32(edi);
    s->eax += 1u;
    s->ecx = (uint32_t)((int32_t)s->ecx >> 1);
    return (int32_t)s->eax < (int32_t)s->ecx;
}

/* The original PADDW wraps twice, PSRAW sign-extends, PACKUSWB clamps.
 * Keeping those exact lane operations lets ARM use packed integer instructions. */
static inline uint32_t light_colour(uint64_t base, uint64_t front_colour,
                                    uint64_t back_colour, int16_t front, int16_t behind)
{
    const uint64_t f = (uint64_t)(uint16_t)front * 0x0001000100010001ull;
    const uint64_t b = (uint64_t)(uint16_t)behind * 0x0001000100010001ull;
    uint64_t colour = mmx_paddw(mmx_paddw(base, mmx_pmulhw(front_colour, f)),
                               mmx_pmulhw(back_colour, b));
    colour = mmx_psraw(colour, 4);
    return (uint32_t)mmx_packuswb(colour, colour);
}

static int vertex_light(void)
{
    const uint32_t E = g_esp, ebx = g_ebx, edi = g_edi;
    if (E < 0x40u || !fits(E, 0x18)) return 0;
    VERTEX_ENTER(0x00CF92C0u);
    const uint32_t entry_ebp = g_ebp, entry_esi = g_esi;
    uint32_t esp = E - 0x20u;
    uint32_t eax = ld32(edi + 4u) - ld32(edi);
    uint32_t ecx = ld32(esp + 0x30u);
    esp -= 4u; st32(esp, entry_ebp);
    const uint32_t ebp = ld32(esp + 0x38u);
    esp -= 4u; st32(esp, entry_esi);
    eax = (uint32_t)((int32_t)eax >> 1);
    esp -= 4u; st32(esp, eax);
    light_call(sub_00738840, eax, ecx, g_edx, &esp);
    eax = g_eax; ecx = g_ecx; uint32_t edx = g_edx;
    ecx = ld32(edi + 4u) - ld32(edi);
    ecx = (uint32_t)((int32_t)ecx >> 1);
    esp -= 4u; st32(esp, ecx);
    ecx = ebp;
    light_call(sub_00738840, eax, ecx, edx, &esp);
    eax = g_eax; ecx = g_ecx; edx = g_edx;
    uint32_t esi = 0;
    const int back_light = ld8(esp + 0x30u) != 0;
    edx = ebx + 0x18u;
    st32(esp + 8u, esi);
    st32(esp + 0xCu, esi);
    st32(esp + 0x10u, ebx);
    st32(esp + 0x3Cu, edx);
    if (back_light) {
        ecx = ld32(esp + 0x34u);
        edx = ebx + 0x8Cu;
        eax = esp + 0x1Cu;
        light_call(sub_00CF8AC0, eax, ecx, edx, &esp);
        eax = g_eax; ecx = g_ecx; edx = g_edx;
        ecx = eax;
        eax = esp + 0x14u;
        light_call(sub_00CF88F0, eax, ecx, edx, &esp);
        eax = g_eax; ecx = g_ecx; edx = g_edx;
        st32(esp + 0x3Cu, eax);
    }
    ecx = ld32(edi + 4u) - ld32(edi);
    eax = 0;
    light_loop s;
    memcpy(s.mm, g_mm, sizeof s.mm);
    s.eax = eax; s.ecx = ecx; s.edx = edx; s.ebx = ebx; s.esp = esp; s.ebp = ebp; s.esi = esi; s.edi = edi;
    const int32_t masked = (int32_t)(ecx & 0xFFFFFFFEu);
    if (masked > 0) {
        /* Fast loop: everything it reads stays put while it writes the two
         * colour streams, and no hand-over falls inside it. */
        const uint32_t n = (uint32_t)((int32_t)ecx >> 1);
        const uint32_t normals_vector = ld32(esp + 0x2Cu), diffuse_vector = ld32(esp + 0x38u);
        const uint32_t light = ld32(esp + 0x10u), back = ld32(esp + 0x3Cu);
        const uint64_t frame = (uint64_t)esp, frame_size = 0x58;   /* spills .. the stack arguments */
        int fast = no_handover(n) && fits(normals_vector, 4) && fits(diffuse_vector, 4) && fits(ebp, 4) &&
                   fits(edi, 8) && fits(light, 0x30) && fits(back, 8);
        uint32_t normals = 0, diffuse = 0, specular = 0;
        if (fast) {
            normals = ld32(normals_vector); diffuse = ld32(diffuse_vector); specular = ld32(ebp);
            const uint64_t words = 4ull * n;
            fast = fits(normals, words) && fits(diffuse, words) && fits(specular, words);
            /* What the loop reads (frame, the three vector heads, the index vector
             * head, the light, the back colour, the normals) must not overlap what
             * it writes: the two streams and its own frame slots (the normal at
             * esp+0x30, the colour spills at esp+8). The streams may overlap each
             * other (written in the original's order), not the frame slots. */
            const uint64_t reads[][2] = {{frame, frame_size}, {normals_vector, 4}, {diffuse_vector, 4}, {ebp, 4},
                                         {edi, 8}, {light, 0x30}, {back, 8}, {normals, words}};
            const uint64_t writes[][2] = {{diffuse, words}, {specular, words}};
            const uint64_t slots[][2] = {{frame + 8u, 8}, {frame + 0x30u, 4}};
            for (unsigned w = 0; fast && w < 2; ++w)
                for (unsigned r = 0; fast && r < sizeof reads / sizeof reads[0]; ++r)
                    fast = apart(writes[w][0], writes[w][1], reads[r][0], reads[r][1]);
            for (unsigned w = 0; fast && w < 2; ++w)
                for (unsigned r = 1; fast && r < sizeof reads / sizeof reads[0]; ++r)
                    fast = apart(slots[w][0], slots[w][1], reads[r][0], reads[r][1]);
        }
        if (fast) {
            uint64_t *mm = s.mm;
            const uint64_t base_colour = ld64(light), front0 = ld64(light + 8u), front1 = ld64(light + 0x10u),
                           back1 = ld64(light + 0x18u), direction = ld64(light + 0x20u),
                           bias = ld64(light + 0x28u), back0 = ld64(back);
            /* Lane math: PMADDWD/PADDD wrap at 32 bits; PSRAD 15 and the two
             * unpacks keep the LOW word of the dword (no saturation here);
             * PMULHW is the high half of the signed product; PADDW wraps;
             * PSRAW 4 then PACKUSWB clamps to a byte. */
            uint32_t previous = 0, diffuse_value = ld32(esp + 8u), specular_value = ld32(esp + 0xCu), normal = 0;
            int16_t front = 0, behind = 0;
            int computed = 0;
            uint32_t from = 0, first, stop;
            if (batch_range(GPTR(normals), 4u, n, &first, &stop) && apart(diffuse, 4ull * n, specular, 4ull * n) &&
                !vertex_batch_original()) {
                for (uint32_t i = 0; i < first; ++i) {
                    st32(diffuse + 4u * i, diffuse_value);
                    st32(specular + 4u * i, specular_value);
                }
                from = light_batch(first, stop, normals, diffuse, specular, light, back0);
                previous = ~ld32(normals + 4u * from);         /* compute the next one */
            }
            for (uint32_t i = from; i < n; ++i) {
                normal = ld32(normals + 4u * i);
                if (normal != previous) {
                    const uint32_t dot = light_dot(normal,bias,direction);
                    const int16_t facing = (int16_t)(uint16_t)(uint32_t)((int32_t)dot >> 15);
                    front = facing < 0 ? 0 : facing;
                    behind = facing < 0 ? (int16_t)~facing : (int16_t)-1;
                    diffuse_value = light_colour(base_colour, front0, back0, front, behind);
                    specular_value = light_colour(base_colour, front1, back1, front, behind);
                    previous = normal;
                    computed = 1;
                }
                st32(diffuse + 4u * i, diffuse_value);
                st32(specular + 4u * i, specular_value);
            }
            if (computed) {
                /* The MMX registers as the last computed vertex left them. */
                mm[6] = (uint64_t)(uint16_t)front * 0x0001000100010001ull;
                mm[7] = (uint64_t)(uint16_t)behind * 0x0001000100010001ull;
                mm[2] = mmx_pmulhw(front0, mm[6]);
                mm[3] = mmx_pmulhw(front1, mm[6]);
                mm[5] = mmx_pmulhw(back0, mm[7]);
                mm[4] = mmx_pmulhw(back1, mm[7]);
                mm[0] = ((uint64_t)diffuse_value << 32) | diffuse_value;
                mm[1] = ((uint64_t)specular_value << 32) | specular_value;
            }
            st32(esp + 0x30u, normal);
            st32(esp + 8u, diffuse_value);
            st32(esp + 0xCu, specular_value);
            g_backedges += n;
            s.eax = n;
            s.ecx = n;
            s.edx = specular;
            s.esi = normal;
        } else {
            /* Literal loop with the hand-over at every backward branch: the
             * comparison is taken before it, the registers are reloaded after. */
            for (;;) {
                const int again = light_step(&s);
                if (++g_backedges >= RECOMP_YIELD_EVERY && recomp_yield_hook) {
                    g_backedges = 0;
                    g_eax = s.eax; g_ecx = s.ecx; g_edx = s.edx; g_ebx = s.ebx;
                    g_esp = s.esp; g_ebp = s.ebp; g_esi = s.esi; g_edi = s.edi;
                    memcpy(g_mm, s.mm, sizeof s.mm);
                    recomp_yield_hook();
                    s.eax = g_eax; s.ecx = g_ecx; s.edx = g_edx; s.ebx = g_ebx;
                    s.esp = g_esp; s.ebp = g_ebp; s.esi = g_esi; s.edi = g_edi;
                    memcpy(s.mm, g_mm, sizeof s.mm);
                }
                if (!again) break;
            }
        }
    }
    memcpy(g_mm, s.mm, sizeof s.mm);
    esp = s.esp;
    g_esi = ld32(esp);
    g_ebp = ld32(esp + 4u);
    g_eax = s.eax;
    g_ecx = s.ecx;
    g_edx = s.edx;
    g_ebx = s.ebx;
    g_edi = s.edi;
    g_esp = esp + 8u + 0x20u + 24u;
    return 1;
}

/* ------------------------------------------------------------- routes */
/* A kernel that cannot prove its fast path runs the original lifted body. */
void void_vertex_point(void) { if (!vertex_point()) sub_00CF8D80(); }
void void_vertex_curve(void) { if (!vertex_curve()) sub_00CF8F30(); }
void void_vertex_blend(void) { if (!vertex_blend()) sub_00C687C0(); }
void void_vertex_light(void) { if (!vertex_light()) sub_00CF92C0(); }

void void_vertex_point_dispatch(void) { if (vertex_native_enabled()) void_vertex_point(); else sub_00CF8D80(); }
void void_vertex_curve_dispatch(void) { if (vertex_native_enabled()) void_vertex_curve(); else sub_00CF8F30(); }
void void_vertex_blend_dispatch(void) { if (vertex_native_enabled()) void_vertex_blend(); else sub_00C687C0(); }
void void_vertex_light_dispatch(void) { if (vertex_native_enabled()) void_vertex_light(); else sub_00CF92C0(); }
