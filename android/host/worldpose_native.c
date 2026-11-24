/* granny2.dll 2.5.0.5 (Tribes of the East): BuildWorldPose natively, 2.3 % of the game thread on the adventure
 * map (Pixel 10a, 2026-11-22): 1.7 % in the SSE kernel 0x50010900, 0.5 % in the loop 0x5003ECC0.
 *
 *   GrannyBuildWorldPose 0x5004B630 (stdcall, the EXE's import; RET 0x18) pushes its six arguments again and calls
 *   0x5003ECC0 (cdecl: skeleton, first bone, bone count, local pose, offset 4x4 or NULL, world pose): on its first
 *   call it registers its timer block ("BuildWorldPose", byte 0x50076494, block 0x5007648C), then it makes its block
 *   current (0x5005A470), reads the cycle counter, checks the bone range against the local pose's and the world
 *   pose's bone counts (0x500293E0 logs a failure), takes the identity 0x5004C840 for a NULL offset and copies an
 *   offset that is not 16-byte aligned into its frame (the argument slot then points at the copy), and runs one
 *   kernel per bone from the table 0x50056638: the local transform's flags select [3] for flags & 4 (scale-shear),
 *   [1] for 1 (position), [0] for 0 (identity), [2] otherwise (orientation). The parent is the world matrix of the
 *   bone's parent index or, for -1, the offset. A kernel writes the bone's world matrix W[i] = local x parent and its
 *   composite C[i] = InverseWorld4x4 x W[i] (skeleton bones: 0x9C bytes, parent at +4, InverseWorld4x4 at +0x4C;
 *   local pose entries: 0x50 bytes, flags at +8, position +0xC, orientation +0x18, scale-shear +0x28; W and C: 64
 *   bytes a bone at [world pose + 4] and [+8]). The table starts as lazy thunks (0x50010890, 0x50010E40/50/60:
 *   0x500108A0 chooses by 0x5003F210's CPUID test the SSE set 0x50010CB0/0x50010B20/0x50010900/0x50010E00 or the
 *   x87 set 0x50010690/0x50010710/0x500107E0/0x50010850, then they jump through the table). The timers close the
 *   call: the block's count and cycle sum, the parent block's share, EAX/ECX the cycles, EDX the parent block.
 *
 * Native: the loop, the timers and three kernels: 0x50010900 (orientation and position: the quaternion's rotation
 * rows times the parent, the position row, the composite), 0x50010B20 (position only: the parent's rows copied, the
 * position row on the x87 model, the composite) and 0x50010CB0 (identity: the parent copied, the composite), each
 * when the slot its flags select holds it. Their single-precision arithmetic runs as clang vector code (NEON on the
 * phone) in exactly the original's order and association (-ffp-contract=off and the pragma below: no fused
 * multiply-add), without the production code's per-op x86 NaN fix-up; 0x50010B20's position row keeps the x87
 * model's statements (fp_pc after every operation, fp_f32 for the stores). Everything in other slots (the lazy
 * thunks, the x87 set, 0x50010E00, anything else) runs as a guest call to that slot with the original's arguments,
 * ESP, return slot and the EAX/ECX/EDX the original's call site publishes. A software-pipelined look-ahead
 * prefetches bone i + WORLDPOSE_AHEAD's skeleton bone (parent index, InverseWorld4x4), local pose entry and output
 * rows while bone i runs; prefetches only, no values carried between bones.
 *
 * Why NaN-free outputs prove the production result: every lane of the stored rows W[i] and C[i] and of the XMM
 * registers the kernel leaves is a tree of IEEE single add/subtract/multiply over loaded floats and the 1.0 at
 * 0x50056634, joined only by moves and shuffles (movaps/movss/shufps/movups/movaps stores; no min, max, and,
 * andnot, or compare), so a NaN operand anywhere in a lane's tree makes that lane NaN. The production body computes
 * the same trees in the same order on the same host operations and differs only where a result is NaN (its fix-up
 * then substitutes the x86 NaN). So if no output lane is NaN, no node of any output tree was NaN, the fix-up never
 * fired in them, and every output is the production's bit for bit (also on the PC, where both are SSE). The check
 * needs only C[i]: each W[i] lane enters a C[i] lane as a product (C0..C2 = sums of IW * W0..W2, C3 adds W3 itself),
 * xmm1 enters W2 and xmm2/xmm3 enter C3 lane by lane, so a NaN in any of them is a NaN in C[i]. 0x50010B20's x87 row
 * (multiply, add, fp_pc's mask or rounding and the float store keep a NaN a NaN) enters C3 as W3; the copied rows are
 * bit moves either way. Lanes the kernels compute and discard (0x50010900's 2xx-2xx, 2ww) may be NaN; they reach no
 * output. If any C lane is NaN, nothing is stored and the slot's kernel runs as a guest call on the untouched inputs.
 *
 * Aliasing: the original kernels store W[i]'s rows between their loads of the parent, the position and
 * InverseWorld4x4 (0x50010900, 0x50010B20) or copy the parent dword by dword (0x50010CB0, 0x50010B20); when W[i]
 * overlaps any of these the kernel runs as a guest call. C[i] is stored after the kernels' last load, the native
 * kernels store W[i] then C[i] as the original does, and the orientation, flags, slot and 1.0 are loaded before any
 * store. Everything a bone reads is loaded again for each bone after the stores of the bones before it (no value is
 * kept across bones or across a hand-over), so stores into later bones' inputs, the table or the 1.0 are seen as the
 * original sees them. The original's frame (its locals and the offset copy at ((E - 4) & ~15) - 0x40, the argument
 * slots) is not kept: a call whose W/C rows, entries, bones, offset or pose headers overlap [E - 0x200, E + 0x18)
 * runs the whole original; a parent matrix there (only a parent index can put it there) runs the bone's kernel as a
 * guest call after the frame's locals and saved registers are written as the original has them at that point (the
 * offset copy itself is written as the original writes it).
 *
 * Contract (as granny_native.c, particle_native.c): identical guest memory at and above the final ESP (E + 4, the
 * export's E + 0x1C; the offset argument slot included) and all non-stack memory; the registers the exit publishes
 * (EAX/ECX the cycle counts, EDX the parent timer block, EBX ESI EDI EBP as at entry, ESP); g_xmm as the last kernel
 * leaves it (0x50010B20 and 0x50010CB0 leave xmm0/xmm1 as they found them); the lazy flags, void_fpu_cmp, g_fp_top,
 * the control word and MXCSR untouched (no body of the call publishes flags or uses the x87 window but the guest
 * kernels, which run as they are); g_backedges edge by edge: one back edge per bone, the machine handed over
 * (recomp_yield_hook) at the same bones with the eight registers and g_xmm the original publishes there. Not
 * reproduced: the stack below the final ESP (the original's frame and the kernels' frames).
 *
 * Runs the whole original: the first call (timer registration), a failing range check (the logger), a negative
 * first bone or count (the original's count loop), more than WP_MAX_BONES bones, ranges that wrap the 4 GB guest
 * space, or the frame overlaps above.
 *
 * Hooks: 0x5004B630 (dispatch: the EXE's calls through its import table) and 0x5003ECC0 (dispatch; nothing calls it
 * indirectly). Its direct callers 0x50002AA0 (GrannySampleModelAnimationsAccelerated/LOD) and 0x5002748D
 * (GrannyIKUpdate) are not imported by the EXE; a native route of 0x5003ECC0 (tools/native_routes.py) would take
 * them and the export's own call to void_worldpose_dispatch.
 *
 * Modes (<data>/native-worldpose-original = 1 runs the original, cached per process; native_mode.h):
 * <data>/native-worldpose-live, its first byte read at most once a second: '0' the original, '1' native (default),
 * '2' check (the native call on the entry state, then the original on the same input in the same call, compared:
 * W/C rows by bone, the offset slot, the kernel table, the timers, registers, x87 state, g_xmm, back edges; see
 * wp_check), '3' native without the look-ahead (A/B). Statistics every 10 s with debug.homm5.worldpose_stats=1 or
 * <data>/native-worldpose-stats. tests/test_worldpose_native.py compares it with the production bodies. */
#include "host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "native_mode.h"
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

/* All three editions: granny2.dll 2.5.0.5 is byte-identical in them (only the file's overlay differs) and
 * loads at 0x50000000 in each, so every address here holds for Heroes V 1.6 and Hammers of Fate 2.1 too. */

/* the original's operation order: no fused multiply-add, whatever the command line says */
#pragma clang fp contract(off)

extern void sub_5003ECC0(void);   /* BuildWorldPose (cdecl, 6 arguments) */
extern void sub_5004B630(void);   /* GrannyBuildWorldPose (stdcall, RET 0x18) */

#define WP_ENTRY          0x5003ECC0u
#define WP_EXPORT         0x5004B630u
#define WP_TIMER_FLAG     0x50076494u   /* byte: bit 0 once the timer block is registered */
#define WP_TIMER_BLOCK    0x5007648Cu   /* the call's timer block */
#define WP_TIMER_CURRENT  0x5005A470u   /* granny's current timer block */
#define WP_IDENTITY       0x5004C840u   /* the identity 4x4 for a NULL offset */
#define WP_F_ONE          0x50056634u   /* float 1 (.data) */
#define WP_TABLE          0x50056638u   /* the kernels: [0] identity, [1] position, [2] orientation, [3] scale-shear */
#define WP_K_IDENTITY     0x50010CB0u
#define WP_K_POSITION     0x50010B20u
#define WP_K_ROTATION     0x50010900u
#define WP_ZONE_BELOW     0x200u        /* the original's frames lie in [E - 0xC0, E) */
#define WP_MAX_BONES      0x100000u

/* the look-ahead in bones (0: none) */
#ifndef WORLDPOSE_AHEAD
#define WORLDPOSE_AHEAD 6
#endif
/* Test hooks (tests/test_worldpose_native.py), no code in the game: WP_TEST_TAINT(v) gives the NaN lanes of an
 * output vector another NaN before the check (stored only if the check failed to see them), WP_TEST_BETWEEN_RUNS()
 * runs between the check mode's native and original runs. */
#ifndef WP_TEST_BETWEEN_RUNS
#define WP_TEST_BETWEEN_RUNS() ((void)0)
#endif

typedef float wp_v4 __attribute__((vector_size(16)));
typedef uint32_t wp_u4 __attribute__((vector_size(16)));

static inline uint8_t ld8(uint32_t va) { return *(const uint8_t *)GPTR(va); }
static inline uint32_t ld32(uint32_t va) { uint32_t v; memcpy(&v, GPTR(va), 4); return v; }
static inline float ldf(uint32_t va) { float v; memcpy(&v, GPTR(va), 4); return v; }
static inline void st32(uint32_t va, uint32_t v) { memcpy(GPTR(va), &v, 4); }
static inline wp_v4 ldv(uint32_t va) { wp_v4 v; memcpy(&v, GPTR(va), 16); return v; }
static inline void stv(uint32_t va, wp_v4 v) { memcpy(GPTR(va), &v, 16); }
static inline uint32_t bits32(float v) { uint32_t b; memcpy(&b, &v, 4); return b; }
#define WP_LANE(v, i) __builtin_shufflevector((v), (v), (i), (i), (i), (i))

/* [a, a + n) and [b, b + m) share a byte, modulo 2^32 (n, m below 2^31) */
static inline int wp_overlap(uint32_t a, uint32_t n, uint32_t b, uint32_t m)
{
    return (uint32_t)(b - a) < n || (uint32_t)(a - b) < m;
}

/* the rows [first, first + count) of an array: inside the 4 GB space and outside the frame zone */
static int wp_span_ok(uint32_t base, uint32_t stride, uint32_t first, uint32_t count, uint32_t zlo, uint32_t zn)
{
    if (!count) return 1;
    const uint64_t lo = (uint64_t)base + (uint64_t)stride * first, hi = lo + (uint64_t)stride * count;
    return hi <= 0x100000000ull && !wp_overlap((uint32_t)lo, (uint32_t)(hi - lo), zlo, zn);
}

/* ----------------------------------------------------------- statistics */
static int stats_on = -1;
static struct {
    uint64_t calls, original, declined, bones, native[3], nan[3], overlap[3], guest, zone, handovers, start_ns;
} st;

static int stats_enabled(void)
{
    char value[96] = "";
#ifdef __ANDROID__
    __system_property_get("debug.homm5.worldpose_stats", value);
#endif
    if (value[0] == '1') return 1;
    char path[1024];
    const char *directory = void_data_dir();
    if (!directory || snprintf(path, sizeof path, "%s/native-worldpose-stats", directory) >= (int)sizeof path) return 0;
    FILE *file = fopen(path, "rb");
    if (file) fclose(file);
    return file != NULL;
}

static void stats_flush(void)
{
    if (stats_on < 0) {
        stats_on = stats_enabled();
        if (stats_on) void_log("[worldpose-native] statistics on");
    }
    if (!stats_on) return;
    const uint64_t now = void_perf_now_ns();
    if (!st.start_ns) { st.start_ns = now; return; }
    if (now - st.start_ns < 10000000000ull) return;
    void_log("[worldpose-native] %.1f s: %llu calls (%llu original, %llu declined), %llu bones; native identity/position/"
             "orientation %llu/%llu/%llu, NaN fallbacks %llu/%llu/%llu, overlap fallbacks %llu/%llu/%llu; guest kernels %llu, "
             "parent in the frame %llu, hand-overs %llu",
             (now - st.start_ns) / 1e9, (unsigned long long)st.calls, (unsigned long long)st.original,
             (unsigned long long)st.declined, (unsigned long long)st.bones, (unsigned long long)st.native[0],
             (unsigned long long)st.native[1], (unsigned long long)st.native[2], (unsigned long long)st.nan[0],
             (unsigned long long)st.nan[1], (unsigned long long)st.nan[2], (unsigned long long)st.overlap[0],
             (unsigned long long)st.overlap[1], (unsigned long long)st.overlap[2], (unsigned long long)st.guest,
             (unsigned long long)st.zone, (unsigned long long)st.handovers);
    memset(&st, 0, sizeof st);
    st.start_ns = now;
}

/* ---------------------------------------------------------------- kernels */
/* The outputs of a native kernel, computed before anything is stored: W[i] and C[i] rows and the XMM registers the
 * original leaves (xmm4..7 are c3, c0, c1, c2; xmm0 of 0x50010900 is w2). */
typedef struct {
    wp_v4 w0, w1, w2, w3, c0, c1, c2, c3, x1, x2, x3;
} wp_out;

/* The XMM file the original would have now: g_xmm with the registers of the native kernels since the last sync. */
typedef struct {
    wp_v4 r[8];
    unsigned pending;   /* bit r: r[r] is newer than g_xmm[r] */
} wp_xmm;

static inline void wp_xmm_flush(wp_xmm *x)
{
    if (x->pending & 0x03u) {
        memcpy(&g_xmm[0], &x->r[0], 16);
        memcpy(&g_xmm[1], &x->r[1], 16);
    }
    if (x->pending & 0xFCu)
        for (int r = 2; r < 8; ++r) memcpy(&g_xmm[r], &x->r[r], 16);
    x->pending = 0;
}

/* C[i] = InverseWorld4x4 (12 floats read) x W[i], as 0x50010900 0x50010A4D.., 0x50010B20 0x50010BE5..,
 * 0x50010CB0 0x50010D33..: each row ((iw0 * W0 + iw1 * W1) + iw2 * W2), the last ((iw12 * W0 + iw13 * W1) + W3)
 * + iw14 * W2. The fourth load starts at +0x2C so that every byte loaded is one the original reads or lies
 * between two it reads (IW[3], IW[7], IW[11] are not read). */
static inline __attribute__((always_inline)) void wp_composite(uint32_t iw, wp_out *o)
{
    const wp_v4 i0 = ldv(iw), i1 = ldv(iw + 0x10u), i2 = ldv(iw + 0x20u), i3 = ldv(iw + 0x2Cu);
    wp_v4 c0 = WP_LANE(i0, 0) * o->w0;
    c0 = c0 + WP_LANE(i0, 1) * o->w1;
    c0 = c0 + WP_LANE(i0, 2) * o->w2;
    wp_v4 c1 = WP_LANE(i1, 0) * o->w0;
    c1 = c1 + WP_LANE(i1, 1) * o->w1;
    c1 = c1 + WP_LANE(i1, 2) * o->w2;
    wp_v4 c2 = WP_LANE(i2, 0) * o->w0;
    c2 = c2 + WP_LANE(i2, 1) * o->w1;
    c2 = c2 + WP_LANE(i2, 2) * o->w2;
    const wp_v4 x2 = WP_LANE(i3, 2) * o->w1, x3 = WP_LANE(i3, 3) * o->w2;
    wp_v4 c3 = WP_LANE(i3, 1) * o->w0;
    c3 = c3 + x2;
    c3 = c3 + o->w3;
    c3 = c3 + x3;
    o->c0 = c0; o->c1 = c1; o->c2 = c2; o->c3 = c3; o->x2 = x2; o->x3 = x3;
}

/* 0x50010900 (flags 2, 3 and others without bits 0 alone and 2): the quaternion q = (x, y, z, w) at `ori` as
 * 0x50010913..0x50010990 build it (xmm0 = (x x, x z, y x, z y) * 2 + (x x, w y, w z, x w) * 2, xmm1 the difference,
 * the diagonal 1 - (2zz + 2yy), 1 - (2xx + 2zz), 1 - (2xx + 2yy) by addss/subss), the rows
 * ((r_k0 * P0 + r_k1 * P1) + r_k2 * P2), the position row ((px * P0 + py * P1) + P3) + pz * P2, the composite. */
static inline __attribute__((always_inline)) void wp_rotation(uint32_t pos, uint32_t ori, uint32_t parent,
                                                              uint32_t iw, wp_out *o)
{
    const wp_v4 q = ldv(ori);
    const float one = ldf(WP_F_ONE);
    wp_v4 a0 = __builtin_shufflevector(q, q, 0, 0, 1, 2) * __builtin_shufflevector(q, q, 0, 2, 0, 1);
    wp_v4 a2 = __builtin_shufflevector(q, q, 0, 3, 3, 0) * q;
    wp_v4 a4 = q * q;
    a0 = a0 + a0;
    a2 = a2 + a2;
    a4 = a4 + a4;
    const wp_v4 a1 = a0 - a2;
    a0 = a0 + a2;
    const float r11 = one - (a4[0] + a4[2]);      /* subss xmm0, xmm6 (xmm6 = 2xx + 2zz) */
    const float r00 = one - (a4[2] + a4[1]);      /* subss xmm1, xmm4 (xmm4 = 2zz + 2yy) */
    const float r22 = one - (a4[0] + a4[1]);      /* subss xmm7, xmm2 (xmm2 = 2xx + 2yy), spilled to [esp + 8] */
    const wp_v4 p0 = ldv(parent), p1 = ldv(parent + 0x10u), p2 = ldv(parent + 0x20u), p3 = ldv(parent + 0x30u);
    wp_v4 w0 = (wp_v4){r00, r00, r00, r00} * p0;
    w0 = w0 + WP_LANE(a0, 2) * p1;
    w0 = w0 + WP_LANE(a1, 1) * p2;
    wp_v4 w1 = WP_LANE(a1, 2) * p0;
    w1 = w1 + (wp_v4){r11, r11, r11, r11} * p1;
    w1 = w1 + WP_LANE(a0, 3) * p2;
    const wp_v4 x1 = WP_LANE(a1, 3) * p1;
    wp_v4 w2 = WP_LANE(a0, 1) * p0;
    w2 = w2 + x1;
    w2 = w2 + (wp_v4){r22, r22, r22, r22} * p2;
    const float px = ldf(pos), py = ldf(pos + 4u), pz = ldf(pos + 8u);
    wp_v4 w3 = (wp_v4){px, px, px, px} * p0;
    w3 = w3 + (wp_v4){py, py, py, py} * p1;
    w3 = w3 + p3;
    w3 = w3 + (wp_v4){pz, pz, pz, pz} * p2;
    o->w0 = w0; o->w1 = w1; o->w2 = w2; o->w3 = w3; o->x1 = x1;
    wp_composite(iw, o);
}

/* 0x50010B20 (flags 1): the parent's rows 0..2 and its +0x3C copied, the position row on the x87 model exactly as
 * the production body (x87 locals) computes it, the composite. */
static inline __attribute__((always_inline)) void wp_position(uint32_t pos, uint32_t parent, uint32_t iw, wp_out *o)
{
    o->w0 = ldv(parent);
    o->w1 = ldv(parent + 0x10u);
    o->w2 = ldv(parent + 0x20u);
    double s0, s1;
    s0 = (double)ldf(pos); s0 *= (double)ldf(parent); s0 = fp_pc(s0);                    /* 0x50010B72 */
    s1 = (double)ldf(parent + 0x20u); s1 *= (double)ldf(pos + 8u); s1 = fp_pc(s1);
    s0 += s1; s0 = fp_pc(s0);
    s1 = (double)ldf(pos + 4u); s1 *= (double)ldf(parent + 0x10u); s1 = fp_pc(s1);
    s0 += s1; s0 = fp_pc(s0);
    s0 += (double)ldf(parent + 0x30u); s0 = fp_pc(s0);
    const float x = fp_f32(s0);                                                           /* [W + 0x30] */
    s0 = (double)ldf(parent + 0x24u); s0 *= (double)ldf(pos + 8u); s0 = fp_pc(s0);       /* 0x50010B8D */
    s1 = (double)ldf(parent + 0x14u); s1 *= (double)ldf(pos + 4u); s1 = fp_pc(s1);
    s0 += s1; s0 = fp_pc(s0);
    s1 = (double)ldf(parent + 4u); s1 *= (double)ldf(pos); s1 = fp_pc(s1);
    s0 += s1; s0 = fp_pc(s0);
    s0 += (double)ldf(parent + 0x34u); s0 = fp_pc(s0);
    const float y = fp_f32(s0);                                                           /* [W + 0x34] */
    s0 = (double)ldf(pos); s0 *= (double)ldf(parent + 8u); s0 = fp_pc(s0);               /* 0x50010BA8 */
    s1 = (double)ldf(pos + 8u); s1 *= (double)ldf(parent + 0x28u); s1 = fp_pc(s1);
    s0 += s1; s0 = fp_pc(s0);
    s1 = (double)ldf(pos + 4u); s1 *= (double)ldf(parent + 0x18u); s1 = fp_pc(s1);
    s0 += s1; s0 = fp_pc(s0);
    s0 += (double)ldf(parent + 0x38u); s0 = fp_pc(s0);
    const float z = fp_f32(s0);                                                           /* [W + 0x38] */
    const wp_u4 row = {bits32(x), bits32(y), bits32(z), ld32(parent + 0x3Cu)};
    memcpy(&o->w3, &row, 16);
    wp_composite(iw, o);
}

/* 0x50010CB0 (flags 0): the parent copied, the composite. */
static inline __attribute__((always_inline)) void wp_identity(uint32_t parent, uint32_t iw, wp_out *o)
{
    o->w0 = ldv(parent);
    o->w1 = ldv(parent + 0x10u);
    o->w2 = ldv(parent + 0x20u);
    o->w3 = ldv(parent + 0x30u);
    wp_composite(iw, o);
}

/* a NaN lane in the composite rows (see the header: it covers every output) */
static inline int wp_nan(const wp_out *o)
{
    wp_u4 a, b, c, d;
    memcpy(&a, &o->c0, 16); memcpy(&b, &o->c1, 16); memcpy(&c, &o->c2, 16); memcpy(&d, &o->c3, 16);
    const wp_u4 m = {0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu};
    const wp_u4 top = __builtin_elementwise_max(__builtin_elementwise_max(a & m, b & m), __builtin_elementwise_max(c & m, d & m));
    return __builtin_reduce_max(top) > 0x7F800000u;
}

/* the test's NaN taint on everything a kernel would store or leave (nothing in the game) */
static inline void wp_taint(wp_out *o)
{
#ifdef WP_TEST_TAINT
    o->w0 = WP_TEST_TAINT(o->w0); o->w1 = WP_TEST_TAINT(o->w1); o->w2 = WP_TEST_TAINT(o->w2); o->w3 = WP_TEST_TAINT(o->w3);
    o->c0 = WP_TEST_TAINT(o->c0); o->c1 = WP_TEST_TAINT(o->c1); o->c2 = WP_TEST_TAINT(o->c2); o->c3 = WP_TEST_TAINT(o->c3);
    o->x1 = WP_TEST_TAINT(o->x1); o->x2 = WP_TEST_TAINT(o->x2); o->x3 = WP_TEST_TAINT(o->x3);
#else
    (void)o;
#endif
}

/* W[i] then C[i], in the original's store order, and the XMM registers it leaves */
static inline void wp_store(uint32_t w, uint32_t c, const wp_out *o, wp_xmm *x, int all)
{
    stv(w, o->w0); stv(w + 0x10u, o->w1); stv(w + 0x20u, o->w2); stv(w + 0x30u, o->w3);
    stv(c, o->c0); stv(c + 0x10u, o->c1); stv(c + 0x20u, o->c2); stv(c + 0x30u, o->c3);
    if (all) { x->r[0] = o->w2; x->r[1] = o->x1; }
    x->r[2] = o->x2; x->r[3] = o->x3; x->r[4] = o->c3; x->r[5] = o->c0; x->r[6] = o->c1; x->r[7] = o->c2;
    x->pending |= all ? 0xFFu : 0xFCu;
}

/* One bone through a native kernel. 0: nothing stored (the slot runs as a guest call). `apart`: the call's W rows
 * share no byte with its local pose entries and skeleton bones (then only the parent can lie under W[i]). */
static inline __attribute__((always_inline)) int wp_kernel(uint32_t kind, uint32_t e8, uint32_t parent, uint32_t iw,
                                                           uint32_t w, uint32_t c, int apart, wp_xmm *x)
{
    wp_out o;
    /* W[i] is stored between the original's loads of the parent, the position (0x50010900, 0x50010B20) and
       InverseWorld4x4 */
    if (wp_overlap(w, 64u, parent, 64u) ||
        (!apart && ((kind != 0u && wp_overlap(w, 64u, e8 + 4u, 12u)) || wp_overlap(w, 64u, iw, 0x3Cu)))) {
        st.overlap[kind]++;
        return 0;
    }
    if (kind == 2u) wp_rotation(e8 + 4u, e8 + 0x10u, parent, iw, &o);
    else if (kind == 1u) wp_position(e8 + 4u, parent, iw, &o);
    else wp_identity(parent, iw, &o);
    wp_taint(&o);
    if (wp_nan(&o)) {
        st.nan[kind]++;
        return 0;
    }
    wp_store(w, c, &o, x, kind == 2u);
    st.native[kind]++;
    return 1;
}

/* --------------------------------------------------------------- the loop */
typedef struct {
    uint32_t E, S, ebx, esi, edi, ebp, parent, W, C, bones, entries, first, count, copy, zlo, zn;
    uint64_t t0;
} wp_call;

/* A guest call to a kernel slot: the arguments and the return slot below the loop's ESP (S), the EAX/ECX/EDX the
 * original's call site publishes. Returns the EDX it leaves (the loop publishes it at a hand-over). */
static uint32_t wp_guest(uint32_t fn, uint32_t S, unsigned n, const uint32_t *args, uint32_t eax, uint32_t ecx,
                         uint32_t edx)
{
    uint32_t esp = S;
    for (unsigned k = n; k-- > 0;) {
        esp -= 4u;
        st32(esp, args[k]);
    }
    esp -= 4u;
    st32(esp, RECOMP_RETADDR);
    const recomp_func_t target = void_resolve(fn);
    g_eax = eax;
    g_ecx = ecx;
    g_edx = edx;
    g_esp = esp;
    target();
    return g_edx;
}

/* The original's frame as it is when bone j's kernel is called (a parent matrix inside it). */
static void wp_frame(const wp_call *c, uint32_t j, uint32_t e8, uint32_t w, uint32_t flags)
{
    st32(c->E - 4u, c->ebp);
    st32(c->S + 4u, c->esi);
    st32(c->S, c->edi);
    st32(c->S + 0x10u, e8);
    st32(c->S + 0x14u, w);
    st32(c->S + 0x18u, c->W);
    st32(c->S + 0x1Cu, c->count - j);
    st32(c->S + 0x20u, flags);
    st32(c->S + 0x28u, (uint32_t)c->t0);
    st32(c->S + 0x2Cu, (uint32_t)(c->t0 >> 32));
    st32(c->S + 0x30u, c->parent);
}

/* the look-ahead: the lines bone k reads (parent index, InverseWorld4x4, flags..orientation) and writes (W, C),
 * from host pointers off `guest`, the window's base in a register (a prefetch never faults, so neither the guest
 * window's end nor a repeated line matters) */
static inline __attribute__((always_inline)) void wp_prefetch(const char *guest, const wp_call *call, uint32_t k)
{
    const char *const bone = guest + (uint32_t)(call->bones + 0x9Cu * k);
    const char *const entry = guest + (uint32_t)(call->entries + 0x50u * k);
    const char *const w = guest + (uint32_t)(call->W + 64u * k), *const c = guest + (uint32_t)(call->C + 64u * k);
    __builtin_prefetch(bone + 0x04, 0, 3);
    __builtin_prefetch(bone + 0x4C, 0, 3);
    __builtin_prefetch(bone + 0x87, 0, 3);
    __builtin_prefetch(entry + 0x08, 0, 3);
    __builtin_prefetch(entry + 0x27, 0, 3);
    __builtin_prefetch(w, 1, 3);
    __builtin_prefetch(w + 0x3F, 1, 3);
    __builtin_prefetch(c, 1, 3);
    __builtin_prefetch(c + 0x3F, 1, 3);
}

/* the kernel the identity, position and orientation slots must hold to run natively */
static const uint32_t native_kernel[3] = {WP_K_IDENTITY, WP_K_POSITION, WP_K_ROTATION};

/* 0x5003EE40..0x5003EEE1, the bone loop; `apart` (W's rows share no byte with the entries and bones) is a constant
 * in each copy, so the copy for apart arrays carries no per-bone position or InverseWorld4x4 overlap test */
static inline __attribute__((always_inline)) void wp_loop(const wp_call *call, uint32_t lead, const int apart,
                                                          wp_xmm *x)
{
    uintptr_t base = (uintptr_t)GPTR(0);
    __asm__("" : "+r"(base));                               /* the window's base as a register, not a constant */
    const char *const guest = (const char *)base;
    const uint32_t E = call->E, S = call->S, first = call->first, count = call->count, W = call->W;
    uint32_t kernel_edx = 0;
    for (uint32_t j = 0; j < lead && j < count; ++j) wp_prefetch(guest, call, first + j);
    for (uint32_t j = 0; j < count; ++j) {
        const uint32_t i = first + j;
        const uint32_t bone = call->bones + 0x9Cu * i, iw = bone + 0x4Cu, e8 = call->entries + 0x50u * i + 8u;
        const uint32_t w = W + 64u * i, c = call->C + 64u * i;
        if (lead && j + lead < count) wp_prefetch(guest, call, i + lead);
        const uint32_t index = ld32(bone + 4u);
        const uint32_t parent = index == 0xFFFFFFFFu ? ld32(E + 0x14u) : (index << 6) + W;
        const uint32_t flags = ld32(e8);
        const uint32_t kind = (flags & 4u) ? 3u : flags == 1u ? 1u : flags == 0u ? 0u : 2u;
        const uint32_t fn = ld32(WP_TABLE + 4u * kind);
        const int in_frame = parent != call->copy && wp_overlap(parent, 64u, call->zlo, call->zn);
        int native = 0;
        if (kind != 3u && fn == native_kernel[kind] && !in_frame && parent <= 0xFFFFFFC0u)
            native = wp_kernel(kind, e8, parent, iw, w, c, apart, x);
        if (native) {
            kernel_edx = c;                                 /* each native kernel leaves EDX = C[i] */
        } else {
            if (in_frame) {
                st.zone++;
                wp_frame(call, j, e8, w, flags);
            }
            st.guest++;
            wp_xmm_flush(x);
            uint32_t args[6];
            if (kind == 3u) {                               /* 0x5003EE69 */
                args[0] = e8; args[1] = parent; args[2] = iw; args[3] = c; args[4] = w;
                kernel_edx = wp_guest(fn, S, 5u, args, e8, w, flags);
            } else if (kind == 1u) {                        /* 0x5003EE7E */
                args[0] = e8 + 4u; args[1] = parent; args[2] = iw; args[3] = c; args[4] = w;
                kernel_edx = wp_guest(fn, S, 5u, args, parent, e8 + 4u, flags);
            } else if (kind == 0u) {                        /* 0x5003EE99 */
                args[0] = parent; args[1] = iw; args[2] = c; args[3] = w;
                kernel_edx = wp_guest(fn, S, 4u, args, parent, w, flags);
            } else {                                        /* 0x5003EEA4 */
                args[0] = e8 + 4u; args[1] = e8 + 0x10u; args[2] = parent; args[3] = iw; args[4] = c; args[5] = w;
                kernel_edx = wp_guest(fn, S, 6u, args, e8 + 0x10u, w, e8 + 4u);
            }
        }
        /* 0x5003EEE1: the back edge, with the registers the original publishes at a hand-over */
        if (++g_backedges >= RECOMP_YIELD_EVERY && recomp_yield_hook) {
            g_backedges = 0;
            st.handovers++;
            wp_xmm_flush(x);
            g_eax = count - j - 1u;
            g_ecx = e8 + 0x50u;
            g_edx = kernel_edx;
            g_ebx = call->ebx;
            g_esp = S;
            g_ebp = E - 4u;
            g_esi = c + 0x40u;
            g_edi = iw + 0x9Cu;
            recomp_yield_hook();
        }
    }
}

/* 0x5003ECC0 natively, its stack at E (the return slot). 0: a case it leaves to the original, nothing changed. */
static int wp_run(uint32_t E, int ahead)
{
    if (!(ld8(WP_TIMER_FLAG) & 1u)) return 0;
    const uint32_t a1 = ld32(E + 4u), first = ld32(E + 8u), count = ld32(E + 12u), a4 = ld32(E + 16u);
    const uint32_t a6 = ld32(E + 24u);
    const uint32_t S = ((E - 4u) & ~0xFu) - 0x80u, zlo = E - WP_ZONE_BELOW, zn = WP_ZONE_BELOW + 0x18u;
    /* the original makes its block current first; the checks read memory as it is after that store */
    const uint32_t parent_block = ld32(WP_TIMER_CURRENT);
    st32(WP_TIMER_CURRENT, ld32(WP_TIMER_BLOCK));
    const uint32_t end = first + count;
    int ok = (int32_t)end >= 0 && (int32_t)first >= 0 && count <= WP_MAX_BONES && !wp_overlap(a4, 8u, zlo, zn) &&
             !wp_overlap(a6, 12u, zlo, zn) && !wp_overlap(a1 + 8u, 4u, zlo, zn);
    if (ok) ok = !((int32_t)end > (int32_t)ld32(a4));       /* 0x500182E0: the local pose's bone count */
    if (ok) ok = !((int32_t)end > (int32_t)ld32(a6));       /* the world pose's */
    uint32_t offset = 0, W = 0, C = 0, bones = 0, entries = 0;
    if (ok) {
        offset = ld32(E + 0x14u);
        const uint32_t matrix = offset ? offset : WP_IDENTITY;
        W = ld32(a6 + 4u);                                  /* 0x5003AED0 */
        C = ld32(a6 + 8u);                                  /* 0x5002BDE0 */
        bones = ld32(a1 + 8u);
        entries = ld32(a4 + 4u);
        ok = (uint64_t)matrix + 64u <= 0x100000000ull && !wp_overlap(matrix, 64u, zlo, zn) &&
             wp_span_ok(W, 64u, first, count, zlo, zn) && wp_span_ok(C, 64u, first, count, zlo, zn) &&
             wp_span_ok(entries, 0x50u, first, count, zlo, zn) && wp_span_ok(bones, 0x9Cu, first, count, zlo, zn);
    }
    if (!ok) {
        st32(WP_TIMER_CURRENT, parent_block);
        return 0;
    }
    wp_call call;
    call.E = E;
    call.S = S;
    call.ebx = g_ebx;
    call.esi = g_esi;
    call.edi = g_edi;
    call.ebp = g_ebp;
    call.parent = parent_block;
    call.W = W;
    call.C = C;
    call.bones = bones;
    call.entries = entries;
    call.first = first;
    call.count = count;
    call.copy = S + 0x40u;
    call.zlo = zlo;
    call.zn = zn;
    if (!offset) {
        st32(E + 0x14u, WP_IDENTITY);
        offset = WP_IDENTITY;
    }
    if (offset & 0xFu) {                                    /* 0x5003ED5E: the aligned copy in the frame */
        for (uint32_t k = 0; k < 64u; k += 4u) st32(call.copy + k, ld32(offset + k));
        st32(E + 0x14u, call.copy);
    }
    call.t0 = __rdtsc();
    wp_xmm x;
    x.pending = 0;
    /* the spans were checked above: they neither wrap nor reach 2^31 bytes */
    const uint32_t rows = W + 64u * first, rows_n = 64u * count;
    const uint32_t lead = ahead ? WORLDPOSE_AHEAD : 0u;
    if (!wp_overlap(rows, rows_n, entries + 0x50u * first, 0x50u * count) &&
        !wp_overlap(rows, rows_n, bones + 0x9Cu * first, 0x9Cu * count))
        wp_loop(&call, lead, 1, &x);
    else
        wp_loop(&call, lead, 0, &x);
    wp_xmm_flush(&x);
    /* 0x5003EEE7: the timers, the block's count and sum, then the parent's share */
    const uint64_t t1 = __rdtsc();
    const uint32_t lo = (uint32_t)t1 - (uint32_t)call.t0;
    const uint32_t hi = (uint32_t)(t1 >> 32) - (uint32_t)(call.t0 >> 32) - ((uint32_t)t1 < (uint32_t)call.t0);
    uint32_t block = ld32(WP_TIMER_CURRENT);
    st32(block + 4u, ld32(block + 4u) + 1u);
    block = ld32(WP_TIMER_CURRENT);
    const uint32_t sum = ld32(block + 8u) + lo;
    st32(block + 8u, sum);
    st32(block + 12u, ld32(block + 12u) + hi + (sum < lo));
    st32(WP_TIMER_CURRENT, parent_block);
    const uint32_t psum = ld32(parent_block + 0x10u) + lo;
    st32(parent_block + 0x10u, psum);
    st32(parent_block + 0x14u, ld32(parent_block + 0x14u) + hi + (psum < lo));
    g_eax = lo;
    g_ecx = hi;
    g_edx = parent_block;
    g_ebx = call.ebx;
    g_esi = call.esi;
    g_edi = call.edi;
    g_ebp = call.ebp;
    g_esp = E + 4u;
    st.bones += count;
    return 1;
}

/* ----------------------------------------------------------- check mode */
static struct {
    uint64_t calls, bones, mismatches, handover_calls, start_ns;
    unsigned logged;
    int busy;
    uint8_t *rows[4];                 /* W and C before, W and C of the native run */
    uint32_t capacity;
} ck;

static unsigned ck_yields;
static void (*ck_saved_hook)(void);
static void ck_hook(void)
{
    ++ck_yields;
    ck_saved_hook();
}

static void ck_mismatch(const char *what, int32_t bone, uint32_t at, uint32_t native, uint32_t original)
{
    ck.mismatches++;
    if (ck.logged < 40) {
        ck.logged++;
        void_log("[worldpose-native] check mismatch %s bone %d +0x%02X: native 0x%08X, original 0x%08X", what, (int)bone,
                 at, native, original);
    }
}

/* the table's kernels whose writes the check knows: the SSE set, the x87 set, the lazy thunks */
static int ck_known_kernel(uint32_t fn)
{
    static const uint32_t known[12] = {0x50010CB0u, 0x50010B20u, 0x50010900u, 0x50010E00u, 0x50010690u, 0x50010710u,
                                       0x500107E0u, 0x50010850u, 0x50010890u, 0x50010E40u, 0x50010E50u, 0x50010E60u};
    for (int k = 0; k < 12; ++k)
        if (known[k] == fn) return 1;
    return 0;
}

#define CK_WORDS 13   /* the offset slot, the table (4), the CPUID bytes' words (2), the timers (6) */

static void ck_addresses(uint32_t E, uint32_t block, uint32_t parent, uint32_t at[CK_WORDS])
{
    const uint32_t list[CK_WORDS] = {E + 0x14u, WP_TABLE, WP_TABLE + 4u, WP_TABLE + 8u, WP_TABLE + 12u,
                                     0x5005D698u & ~3u, 0x50076498u & ~3u, WP_TIMER_CURRENT, block + 4u, block + 8u,
                                     block + 12u, parent + 0x10u, parent + 0x14u};
    memcpy(at, list, sizeof list);
}

/* the words a call writes besides the rows: apart from each other and from the rows, so that the original's
 * timer code writes exactly them (its re-read of the current block then finds the call's block) */
static int ck_separate(const uint32_t at[CK_WORDS], uint32_t W, uint32_t C, uint32_t bytes)
{
    for (int k = 0; k < CK_WORDS; ++k) {
        if (wp_overlap(at[k], 4u, W, bytes) || wp_overlap(at[k], 4u, C, bytes)) return 0;
        for (int m = k + 1; m < CK_WORDS; ++m)
            if (wp_overlap(at[k], 4u, at[m], 4u)) return 0;
    }
    return 1;
}

static void ck_words(const uint32_t at[CK_WORDS], uint32_t out[CK_WORDS], int store)
{
    for (int k = 0; k < CK_WORDS; ++k) {
        if (store) st32(at[k], out[k]);
        else out[k] = ld32(at[k]);
    }
}

typedef struct {
    uint32_t r[8], edges;
    int top, cmp;
    uint16_t cw;
    uint64_t round_mask, store_mask;
    xmm_t xmm[8];
} ck_state;

static void ck_take(ck_state *s)
{
    s->r[0] = g_eax; s->r[1] = g_ecx; s->r[2] = g_edx; s->r[3] = g_ebx;
    s->r[4] = g_esp; s->r[5] = g_ebp; s->r[6] = g_esi; s->r[7] = g_edi;
    s->edges = g_backedges;
    s->top = g_fp_top;
    s->cmp = void_fpu_cmp;
    s->cw = g_fpu_cw;
    s->round_mask = g_fp_round_mask;
    s->store_mask = g_fp_store_mask;
    memcpy(s->xmm, g_xmm, sizeof s->xmm);
}

static void ck_put(const ck_state *s)
{
    g_eax = s->r[0]; g_ecx = s->r[1]; g_edx = s->r[2]; g_ebx = s->r[3];
    g_esp = s->r[4]; g_ebp = s->r[5]; g_esi = s->r[6]; g_edi = s->r[7];
    g_backedges = s->edges;
    g_fp_top = s->top;
    void_fpu_cmp = s->cmp;
    g_fpu_cw = s->cw;
    g_fp_round_mask = s->round_mask;
    g_fp_store_mask = s->store_mask;
    memcpy(g_xmm, s->xmm, sizeof s->xmm);
}

/* the timer words of one run against the cycles it reported in EAX/ECX: count + 1, sums + (ECX:EAX) */
static void ck_timers(const char *run, const uint32_t before[CK_WORDS], const uint32_t after[CK_WORDS], uint32_t eax,
                      uint32_t ecx)
{
    if (after[8] != before[8] + 1u) ck_mismatch(run, -1, 4u, after[8], before[8] + 1u);
    const uint64_t cycles = ((uint64_t)ecx << 32) | eax;
    const uint64_t block0 = ((uint64_t)before[10] << 32) | before[9], block1 = ((uint64_t)after[10] << 32) | after[9];
    const uint64_t parent0 = ((uint64_t)before[12] << 32) | before[11], parent1 = ((uint64_t)after[12] << 32) | after[11];
    if (block1 - block0 != cycles) ck_mismatch(run, -1, 8u, (uint32_t)(block1 - block0), eax);
    if (parent1 - parent0 != cycles) ck_mismatch(run, -1, 0x10u, (uint32_t)(parent1 - parent0), eax);
}

/* Check mode: the native call on the entry state, then the original on the same input; the original's result
 * stays. Compared: W/C rows, the offset slot, the table and the CPUID words, the current timer block and the call
 * count (each run's cycle sums against the EAX/ECX it reports: the cycles differ), EBX ESP EBP ESI EDI EDX, the x87
 * state, g_xmm, and the back edges when neither run handed the machine over. The original alone runs for more than
 * 4096 bones, a kernel slot outside the known sets (its writes are unknown), or timer words, the offset slot and the
 * table words that overlap each other or the rows (what the snapshot restores must be all the call writes). */
static void wp_check(uint32_t E)
{
    if (ck.busy) {                                          /* a call during the check's hand-over: native only */
        if (!wp_run(E, 1)) sub_5003ECC0();
        return;
    }
    /* the bone range, read as the original's checks read it (local pose first); wp_run decides on its own */
    const uint32_t first = ld32(E + 8u), count = ld32(E + 12u), a6 = ld32(E + 24u);
    int usable = (ld8(WP_TIMER_FLAG) & 1u) && (int32_t)first >= 0 && count && count <= 4096u &&
                 (int32_t)(first + count) >= 0 && (int32_t)(first + count) <= (int32_t)ld32(ld32(E + 16u)) &&
                 (int32_t)(first + count) <= (int32_t)ld32(a6);
    for (uint32_t k = 0; usable && k < 4u; ++k) usable = ck_known_kernel(ld32(WP_TABLE + 4u * k));
    uint32_t W = 0, C = 0;
    if (usable) {
        W = ld32(a6 + 4u) + 64u * first;
        C = ld32(a6 + 8u) + 64u * first;
        usable = (uint64_t)W + 64u * count <= 0x100000000ull && (uint64_t)C + 64u * count <= 0x100000000ull;
    }
    const uint32_t bytes = 64u * count;
    const uint32_t block = ld32(WP_TIMER_BLOCK), parent = ld32(WP_TIMER_CURRENT);
    uint32_t at[CK_WORDS];
    ck_addresses(E, block, parent, at);
    usable = usable && ck_separate(at, W, C, bytes);
    if (usable && bytes > ck.capacity) {
        for (int k = 0; k < 4; ++k) {
            free(ck.rows[k]);
            ck.rows[k] = (uint8_t *)malloc(bytes);
        }
        ck.capacity = ck.rows[0] && ck.rows[1] && ck.rows[2] && ck.rows[3] ? bytes : 0;
        usable = ck.capacity != 0;
    }
    if (!usable) {
        sub_5003ECC0();
        return;
    }
    ck.busy = 1;
    uint32_t words_in[CK_WORDS], words_native[CK_WORDS], words_out[CK_WORDS];
    ck_state in, native, out;
    ck_take(&in);
    memcpy(ck.rows[0], GPTR(W), bytes);
    memcpy(ck.rows[1], GPTR(C), bytes);
    ck_words(at, words_in, 0);
    ck_saved_hook = recomp_yield_hook;
    if (ck_saved_hook) recomp_yield_hook = ck_hook;
    ck_yields = 0;
    if (!wp_run(E, 1)) {                                    /* declined: nothing changed */
        recomp_yield_hook = ck_saved_hook;
        ck.busy = 0;
        sub_5003ECC0();
        return;
    }
    const unsigned yields_native = ck_yields;
    ck_take(&native);
    memcpy(ck.rows[2], GPTR(W), bytes);
    memcpy(ck.rows[3], GPTR(C), bytes);
    ck_words(at, words_native, 0);
    /* the entry state again (W and C may overlap: both hold entry values there) */
    memcpy(GPTR(W), ck.rows[0], bytes);
    memcpy(GPTR(C), ck.rows[1], bytes);
    ck_words(at, words_in, 1);
    ck_put(&in);
    WP_TEST_BETWEEN_RUNS();
    ck_yields = 0;
    sub_5003ECC0();
    recomp_yield_hook = ck_saved_hook;
    const unsigned yields_original = ck_yields;
    ck_take(&out);
    ck_words(at, words_out, 0);
    ck.calls++;
    ck.bones += count;
    for (uint32_t off = 0; off < bytes; off += 4u) {
        uint32_t a, b, p, q;
        memcpy(&a, ck.rows[2] + off, 4);
        memcpy(&b, (const uint8_t *)GPTR(W) + off, 4);
        memcpy(&p, ck.rows[3] + off, 4);
        memcpy(&q, (const uint8_t *)GPTR(C) + off, 4);
        if (a != b) ck_mismatch("world", (int32_t)(first + off / 64u), off % 64u, a, b);
        if (p != q) ck_mismatch("composite", (int32_t)(first + off / 64u), off % 64u, p, q);
    }
    static const char *const word_names[8] = {"offset slot", "kernel table", "kernel table", "kernel table",
                                              "kernel table", "cpuid flag", "cpuid flag", "current timer"};
    for (int k = 0; k < 8; ++k)
        if (words_native[k] != words_out[k]) ck_mismatch(word_names[k], -1, (uint32_t)k, words_native[k], words_out[k]);
    ck_timers("native timer", words_in, words_native, native.r[0], native.r[1]);
    ck_timers("original timer", words_in, words_out, out.r[0], out.r[1]);
    static const char *const names[8] = {"EAX", "ECX", "EDX", "EBX", "ESP", "EBP", "ESI", "EDI"};
    for (int r = 2; r < 8; ++r)                             /* EAX/ECX: the cycles, checked above */
        if (native.r[r] != out.r[r]) ck_mismatch(names[r], -1, 0, native.r[r], out.r[r]);
    if (native.top != out.top) ck_mismatch("x87 top", -1, 0, (uint32_t)native.top, (uint32_t)out.top);
    if (native.cmp != out.cmp) ck_mismatch("x87 compare", -1, 0, (uint32_t)native.cmp, (uint32_t)out.cmp);
    if (native.cw != out.cw) ck_mismatch("x87 control word", -1, 0, native.cw, out.cw);
    for (int r = 0; r < 8; ++r)
        for (int k = 0; k < 4; ++k)
            if (native.xmm[r].u32[k] != out.xmm[r].u32[k])
                ck_mismatch("xmm", r, 4u * (uint32_t)k, native.xmm[r].u32[k], out.xmm[r].u32[k]);
    if (!yields_native && !yields_original && native.edges != out.edges)
        ck_mismatch("back edges", -1, 0, native.edges - in.edges, out.edges - in.edges);
    if (!yields_native != !yields_original) ck.handover_calls++;
    const uint64_t now = void_perf_now_ns();
    if (!ck.start_ns) ck.start_ns = now;
    if (now - ck.start_ns >= 10000000000ull) {
        void_log("[worldpose-native] check: %llu calls, %llu bones, %llu mismatches (%llu calls handed the machine over "
                 "in one run only)", (unsigned long long)ck.calls, (unsigned long long)ck.bones,
                 (unsigned long long)ck.mismatches, (unsigned long long)ck.handover_calls);
        ck.start_ns = now;
    }
    ck.busy = 0;
}

/* ---------------------------------------------------------------- mode */
static int live_read(char *first)
{
    char path[1024];
    const char *directory = void_data_dir();
    int length = directory ? snprintf(path, sizeof path, "%s/native-worldpose-live", directory) : -1;
    if (length < 0 || (size_t)length >= sizeof path) return 0;
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
    int c = fgetc(file);
    fclose(file);
    *first = c == EOF ? 0 : (char)c;
    return 1;
}

/* 0 the original, 1 native (default), 2 check, 3 native without the look-ahead */
static int wp_mode(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    static _Atomic(int) live = -2;            /* -2 not looked at, -1 no live file, else the mode */
    static _Atomic(uint64_t) next_read;
    const int original = void_native_mode_get(&cache, "native-worldpose-original",
                                              "[worldpose-native] original=%d (cached for this process)");
    const int fixed = original ? 0 : 1;
    int choice = __c11_atomic_load(&live, __ATOMIC_ACQUIRE);
    if (choice == -1) return fixed;
    const uint64_t now = void_perf_now_ns();
    if (choice != -2 && now < __c11_atomic_load(&next_read, __ATOMIC_RELAXED)) return choice;
    char first = 0;
    if (!live_read(&first)) {
        if (choice == -2) {
            __c11_atomic_store(&live, -1, __ATOMIC_RELEASE);
            return fixed;
        }
        first = (char)('0' + choice);
    }
    const int next = first >= '0' && first <= '3' ? first - '0' : fixed;
    __c11_atomic_store(&next_read, now + 1000000000ull, __ATOMIC_RELAXED);
    if (next != choice) void_log("[worldpose-native] live mode=%d", next);
    __c11_atomic_store(&live, next, __ATOMIC_RELEASE);
    return next;
}

/* --------------------------------------------------------------- hooks */
/* 0x5003ECC0 with its stack at E (its return slot) and the caller's registers in the globals */
static void wp_entry(uint32_t E, int mode)
{
    st.calls++;
    if (mode == 2) wp_check(E);
    else if (mode == 0) { st.original++; sub_5003ECC0(); }
    else if (!wp_run(E, mode == 1)) { st.declined++; sub_5003ECC0(); }
    stats_flush();
}

/* cdecl, reached through dispatch (nothing calls it indirectly today) or a native route of its direct calls */
static void entry_hook(void)
{
    wp_entry(g_esp, wp_mode());
}

void void_worldpose_dispatch(void)
{
    entry_hook();
}

/* 0x5004B630 GrannyBuildWorldPose, stdcall (6 arguments), RET 0x18: the EXE's import */
static void wp_export(int mode)
{
    if (mode == 0) {
        st.calls++;
        st.original++;
        sub_5004B630();
        return;
    }
    /* 0x5004B630..0x5004B64E: the arguments pushed again (a6 first), EAX = a3, ECX = a2, EDX = a1 at the call */
    const uint32_t T = g_esp;
    uint32_t a[6];
    for (uint32_t k = 0; k < 6u; ++k) a[k] = ld32(T + 4u + 4u * k);
    uint32_t esp = T;
    for (uint32_t k = 6u; k-- > 0;) {
        esp -= 4u;
        st32(esp, a[k]);
    }
    esp -= 4u;
    st32(esp, RECOMP_RETADDR);
    g_eax = a[2];
    g_ecx = a[1];
    g_edx = a[0];
    g_esp = esp;
    wp_entry(esp, mode);
    g_esp = T + 0x1Cu;                                      /* add esp, 0x18; ret 0x18 */
}

static void export_hook(void)
{
    wp_export(wp_mode());
}

void void_worldpose_native_init(void)
{
    void_dispatch_add(WP_EXPORT, export_hook);
    void_dispatch_add(WP_ENTRY, entry_hook);
    void_log("[worldpose-native] hooks at 0x%08X (GrannyBuildWorldPose) and 0x%08X", WP_EXPORT, WP_ENTRY);
}
