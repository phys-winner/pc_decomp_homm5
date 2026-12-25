/* The mesh test of the mouse pick (Tribes of the East 0x00C86660): the engine looks for what lies under the pointer in
 * every frame of the adventure map, twice. For each mesh whose sphere the ray meets it turns all vertices into the
 * plane across the ray, computes a cross product for each edge and compares the signs of the three edges of every
 * triangle. On the Redmi Note 8 Pro that was 3.2 % of the instructions of the game thread on the map (24.12.2026).
 *
 * void_mesh_pick is the production body (tools/build_android.py: protocol, x87) with the bulk of its three loops
 * written natively:
 *   - vertices and edges four at a time in doubles, each step cut to the x87 precision exactly as fp_pc / fp_f32 do it;
 *   - triangles whose three signs differ are passed over by the sign bits. Such a triangle fails both of the
 *     original's tests whatever its values are, zero and NaN included.
 * The last vertices, edges and triangles and every triangle whose signs agree run through the original's own
 * instructions, so registers, flags, the x87 and the stack end as they do there, and all guest calls stay. The loop
 * counter gets the original's sum; where the original would hand the machine over inside a loop, the hand-over
 * follows once, before its last rounds. A NaN, an overlap or an index outside the vertices leaves the whole loop to the original.
 *
 * The bodies of 1.6 (0x004BF9F0) and 2.1 (0x00C00960) are the same machine code but for the addresses, which their
 * contracts map (reference_addresses; tools/native_routes.py routes the call). tests/test_mesh_pick.py compares with
 * the production bodies of the three engines. The file mesh-pick-original with 1 keeps the original body. */
#define RECOMP_GENERATED_CODE
#define RECOMP_LOCAL_REGS
#include "host.h"
#include <string.h>
#include "native_mode.h"

extern void sub_00C86660(void);
extern void sub_00473740(void);                       /* a row of the plane's matrix */
extern void sub_00478D00(void);                       /* vector of floats: resize */
extern void sub_0047AB60(void);                       /* vector of points: resize */
extern void sub_00879240(void);                       /* free */
extern void sub_00C445C0(void);
extern void sub_00C86170(void);
extern void sub_00C86340(void);

typedef float mp_f4 __attribute__((vector_size(16)));
typedef float mp_f2 __attribute__((vector_size(8)));
typedef double mp_d2 __attribute__((vector_size(16)));
typedef uint64_t mp_u2 __attribute__((vector_size(16)));
typedef uint32_t mp_w4 __attribute__((vector_size(16)));
typedef uint16_t mp_h8 __attribute__((vector_size(16)));

/* n back-edges of the original loops: RECOMP_BACKEDGE for all of them at once. */
#define MP_PASSED(n) do { \
    RECOMP_BACKEDGE_COUNTER += (n); \
    if (RECOMP_BACKEDGE_COUNTER >= RECOMP_YIELD_EVERY && recomp_yield_hook) { \
        RECOMP_BACKEDGE_COUNTER = 0; \
        RECOMP_REGS_OUT(); recomp_yield_hook(); RECOMP_REGS_IN(); \
    } } while (0)

static int mp_apart(uint32_t a, uint64_t a_bytes, uint32_t b, uint64_t b_bytes)
{
    return (uint64_t)a + a_bytes <= b || (uint64_t)b + b_bytes <= a;
}

static int mp_in_guest(uint32_t a, uint64_t bytes) { return (uint64_t)a + bytes <= 0xFFFFFFFFull; }

static inline __attribute__((always_inline)) mp_d2 mp_cut(mp_d2 v, mp_u2 mask) { return (mp_d2)((mp_u2)v & mask); }

/* ((z * m2 + y * m1) + x * m0) + m3, the order of the original. */
static inline __attribute__((always_inline)) mp_d2 mp_row(mp_d2 x, mp_d2 y, mp_d2 z, const mp_d2 *m, mp_u2 pc)
{
    mp_d2 sum = mp_cut(mp_cut(z * m[2], pc) + mp_cut(y * m[1], pc), pc);
    sum = mp_cut(sum + mp_cut(x * m[0], pc), pc);
    return mp_cut(sum + m[3], pc);
}

static inline __attribute__((always_inline)) mp_f4 mp_narrow(mp_d2 low, mp_d2 high, mp_u2 store)
{
    return __builtin_shufflevector(__builtin_convertvector(mp_cut(low, store), mp_f2),
                                   __builtin_convertvector(mp_cut(high, store), mp_f2), 0, 1, 2, 3);
}

#define MP_LOW(v) __builtin_convertvector(__builtin_shufflevector(v, v, 0, 1), mp_d2)
#define MP_HIGH(v) __builtin_convertvector(__builtin_shufflevector(v, v, 2, 3), mp_d2)
#define MP_MASK(low, high) ((mp_w4)__builtin_shufflevector((mp_w4)(low), (mp_w4)(high), 0, 2, 4, 6))
#define MP_PICK(mask, a, b) (((mp_w4)(a) & (mask)) | ((mp_w4)(b) & ~(mask)))

static inline __attribute__((always_inline)) int mp_any(mp_w4 bad)
{
    mp_u2 both = (mp_u2)bad;
    return (both[0] | both[1]) != 0;
}

/* 0x00C866F5..0x00C8679D: vertices to points of the plane. mesh: the pointers to the vertices and the edges; frame:
 * ESP, the points' vector at +0x28, the rows of the matrix at +0x50 and +0x40. The number of vertices done, less
 * than count. */
static __attribute__((noinline)) uint32_t mp_points(uint32_t mesh, uint32_t frame, uint32_t count)
{
    const uint64_t pc = g_fp_round_mask, store = g_fp_store_mask;
    if (count < 5u || count > (1u << 24) || !pc || !store) return 0;
    const uint32_t n = (count - 1u) & ~3u, vector = MEM32(mesh), from = MEM32(vector), to = MEM32(frame + 0x28u);
    const uint64_t in = 12u * (uint64_t)n, out = 8u * (uint64_t)n;
    if (!mp_in_guest(from, in) || !mp_in_guest(to, out) || !mp_apart(to, out, from, in) || !mp_apart(to, out, mesh, 4) ||
        !mp_apart(to, out, vector, 8) || !mp_apart(to, out, frame + 0x1Cu, 0x44u) || !mp_apart(to, out, 0x00E652E0u, 8)) return 0;
    const float *p = (const float *)GPTR(from), *r = (const float *)GPTR(frame + 0x40u);
    uint8_t *q = (uint8_t *)GPTR(to);
    double least; memcpy(&least, GPTR(0x00E652E0u), 8);
    const mp_u2 cut = {pc, pc}, last = {store, store};
    const mp_d2 eps = {least, least};
    const mp_w4 aside = {0xBA83126Fu, 0xBA83126Fu, 0xBA83126Fu, 0xBA83126Fu};
    mp_d2 m[4], w[4];
    for (unsigned k = 0; k < 4; ++k) { w[k] = (mp_d2){(double)r[k], (double)r[k]}; m[k] = (mp_d2){(double)r[4 + k], (double)r[4 + k]}; }
    mp_w4 bad = {0, 0, 0, 0};
    for (uint32_t i = 0; i < n; i += 4u, p += 12, q += 32) {
        mp_f4 a, b, c;
        memcpy(&a, p, 16); memcpy(&b, p + 4, 16); memcpy(&c, p + 8, 16);
        const mp_f4 x = __builtin_shufflevector(__builtin_shufflevector(a, b, 0, 3, 6, 6), c, 0, 1, 2, 5);
        const mp_f4 y = __builtin_shufflevector(__builtin_shufflevector(a, b, 1, 4, 7, 7), c, 0, 1, 2, 6);
        const mp_f4 z = __builtin_shufflevector(__builtin_shufflevector(a, b, 2, 5, 5, 5), c, 0, 1, 4, 7);
        const mp_d2 xl = MP_LOW(x), xh = MP_HIGH(x), yl = MP_LOW(y), yh = MP_HIGH(y), zl = MP_LOW(z), zh = MP_HIGH(z);
        const mp_d2 ul = mp_row(xl, yl, zl, m, cut), uh = mp_row(xh, yh, zh, m, cut);
        const mp_d2 vl = mp_row(xl, yl, zl, w, cut), vh = mp_row(xh, yh, zh, w, cut);
        const mp_d2 sl = mp_cut(mp_cut(ul * ul, cut) + mp_cut(vl * vl, cut), cut);
        const mp_d2 sh = mp_cut(mp_cut(uh * uh, cut) + mp_cut(vh * vh, cut), cut);
        const mp_f4 u = mp_narrow(ul, uh, last), v = mp_narrow(vl, vh, last);
        const mp_f4 one = (mp_f4)MP_PICK(MP_MASK(sl < eps, sh < eps), aside, u);
        bad |= (mp_w4)(u != u) | (mp_w4)(v != v);
        const mp_f4 l = __builtin_shufflevector(one, v, 0, 4, 1, 5), h = __builtin_shufflevector(one, v, 2, 6, 3, 7);
        memcpy(q, &l, 16); memcpy(q + 16, &h, 16);
    }
    return mp_any(bad) ? 0 : n;
}

/* 0x00C867D6..0x00C86829: the cross product of the two ends of every edge; one that is zero becomes small. */
static __attribute__((noinline)) uint32_t mp_edges(uint32_t mesh, uint32_t frame, uint32_t to)
{
    const uint64_t pc = g_fp_round_mask, store = g_fp_store_mask;
    const uint32_t vector = MEM32(mesh + 4u), from = MEM32(vector), points = MEM32(frame + 0x28u);
    const uint32_t count = (MEM32(vector + 4u) - from) >> 2, known = (MEM32(frame + 0x2Cu) - points) >> 3;
    if (count < 5u || count > (1u << 24) || !pc || !store || !known || known > (1u << 24)) return 0;
    const uint32_t n = (count - 1u) & ~3u;
    const uint64_t in = 4u * (uint64_t)n, in2 = 8u * (uint64_t)known;
    if (!mp_in_guest(from, in) || !mp_in_guest(to, in) || !mp_in_guest(points, in2) || !mp_apart(to, in, from, in) ||
        !mp_apart(to, in, points, in2) || !mp_apart(to, in, mesh, 8) || !mp_apart(to, in, vector, 8) ||
        !mp_apart(to, in, frame, 0x60u) || !mp_apart(to, in, 0x00E0BE10u, 4)) return 0;
    const uint16_t *e = (const uint16_t *)GPTR(from);
    const uint8_t *q = (const uint8_t *)GPTR(points);
    uint8_t *d = (uint8_t *)GPTR(to);
    mp_h8 high = {0};
    for (uint32_t i = 0; i < 2u * n; i += 8u) { mp_h8 v; memcpy(&v, e + i, 16); high = __builtin_elementwise_max(high, v); }
    if (__builtin_reduce_max(high) >= known) return 0;
    float none; memcpy(&none, GPTR(0x00E0BE10u), 4);
    const mp_u2 cut = {pc, pc}, last = {store, store};
    const mp_d2 zero = {(double)none, (double)none};
    const mp_w4 small = {0x358637BDu, 0x358637BDu, 0x358637BDu, 0x358637BDu};
    mp_w4 bad = {0, 0, 0, 0};
    for (uint32_t i = 0; i < n; i += 4u, e += 8, d += 16) {
        mp_f2 a[4], b[4];
        for (unsigned k = 0; k < 4; ++k) { memcpy(&a[k], q + 8u * (size_t)e[2 * k], 8); memcpy(&b[k], q + 8u * (size_t)e[2 * k + 1], 8); }
        const mp_f4 a0 = __builtin_shufflevector(a[0], a[1], 0, 1, 2, 3), a1 = __builtin_shufflevector(a[2], a[3], 0, 1, 2, 3);
        const mp_f4 b0 = __builtin_shufflevector(b[0], b[1], 0, 1, 2, 3), b1 = __builtin_shufflevector(b[2], b[3], 0, 1, 2, 3);
        const mp_f4 ax = __builtin_shufflevector(a0, a1, 0, 2, 4, 6), ay = __builtin_shufflevector(a0, a1, 1, 3, 5, 7);
        const mp_f4 bx = __builtin_shufflevector(b0, b1, 0, 2, 4, 6), by = __builtin_shufflevector(b0, b1, 1, 3, 5, 7);
        const mp_d2 l = mp_cut(mp_cut(MP_LOW(by) * MP_LOW(ax), cut) - mp_cut(MP_LOW(ay) * MP_LOW(bx), cut), cut);
        const mp_d2 h = mp_cut(mp_cut(MP_HIGH(by) * MP_HIGH(ax), cut) - mp_cut(MP_HIGH(ay) * MP_HIGH(bx), cut), cut);
        const mp_f4 v = mp_narrow(l, h, last);
        bad |= (mp_w4)(v != v);
        const mp_f4 value = (mp_f4)MP_PICK(MP_MASK(l == zero, h == zero), small, v);
        memcpy(d, &value, 16);
    }
    return mp_any(bad) ? 0 : n;
}

/* 0x00C86840..0x00C8695D: how many triangles from `at` on have edges on both sides. An index carries the direction of
 * its edge in bit 15, for the factors 1 and -1 at 0x00F7ADCC. The last triangle is never counted. */
static inline __attribute__((always_inline)) uint32_t mp_mixed(uint32_t at, uint32_t end, uint32_t edges)
{
    if (end <= at || MEM32(0x00F7ADCCu) != 0x3F800000u || MEM32(0x00F7ADCCu + 4u) != 0xBF800000u) return 0;
    const uint32_t bytes = end - at, most = bytes % 6u ? 0u : bytes / 6u - 1u;
    if (!mp_in_guest(edges, 4u * 0x8000u)) return 0;
    const uint16_t *t = (const uint16_t *)GPTR(at);
    const uint8_t *sign = (const uint8_t *)GPTR(edges);
    uint32_t n = 0;
#define MP_SIGN(k) (sign[4u * (size_t)(t[k] & 0x7FFFu) + 3u] ^ (uint32_t)(t[k] >> 8))
    for (; n < most; ++n, t += 3) {
        const uint32_t a = MP_SIGN(0);
        if (!(((a ^ MP_SIGN(1)) | (a ^ MP_SIGN(2))) & 0x80u)) break;
    }
#undef MP_SIGN
    return n;
}


void void_mesh_pick(void) {
    uint32_t _cf = 0;
    int _df = 1;
    uint32_t _flag_k = FK_NONE;
    uint32_t _flag_a = 0, _flag_b = 0;
    uint32_t _itail_tgt = 0;
    RECOMP_REGS_LOCALS
    double _x87_ca = 0, _x87_cb = 0;
    double _x87s0 = 0, _x87s1 = 0, _x87s2 = 0, _x87s3 = 0; int64_t _x87i0 = 0, _x87i1 = 0, _x87i2 = 0, _x87i3 = 0;
    RECOMP_ENTER(0x00C86660u);
    X87_CHECK_ENTER();

L_00C86660:
    _flag_a = (uint32_t)(esp); _flag_b = (uint32_t)(0x98u);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    esp = esp - 0x98u;
    _flag_k = FK_CMP;
    PUSH32(esp, ebx);
    PUSH32(esp, ebp);
    PUSH32(esp, esi);
    esi = MEM32(esp + 0xA8);
    eax = MEM32(esi);
    ebp = ecx;
    ecx = MEM32(eax + 0x4);
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(MEM32(eax));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    ecx = ecx - MEM32(eax);
    _flag_k = FK_CMP;
    eax = 0x2AAAAAABu;
    { uint32_t _ov; uint64_t _r = lift32_imul(eax, (uint32_t)(ecx), 32, &_ov);
      eax = (uint32_t)_r; edx = (uint32_t)(_r >> 32);
      _flag_k = FK_EFLAGS; _flag_a = _ov ? 0x801u : 0u; _flag_b = 0; _cf = _ov; }
    if (1u) _cf = (((edx) >> 0) & 1u);
    if (1u) { _flag_a = recomp_flags_pack(((uint32_t)((int32_t)edx >> 1u)), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    edx = (uint32_t)((int32_t)edx >> 1u);
    eax = edx;
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    ebx = 0;
    _cf = 0;
    _flag_k = FK_TEST;
    if (31u) _cf = (((eax) >> 30) & 1u);
    if (31u) { _flag_a = recomp_flags_pack((eax >> 31u), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    eax = eax >> 31u;
    PUSH32(esp, edi);
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(edx);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    eax = eax + edx;
    _flag_k = FK_ADD;
    PUSH32(esp, eax);
    ecx = esp + 0x2C;
    MEM32(esp + 0x14) = ebp;
    MEM32(esp + 0x2C) = ebx;
    MEM32(esp + 0x30) = ebx;
    MEM32(esp + 0x34) = ebx;
    MEM32(esp + 0x38) = ebx;
    MEM32(esp + 0x3C) = ebx;
    MEM32(esp + 0x40) = ebx;
    RECOMP_CALL_P(sub_0047AB60, 0x17u, 0x17u, 0, 0x00C86660u);
    RECOMP_FLAGS_IN();
    edi = MEM32(esi + 0x8);
    PUSH32(esp, ebp);
    ecx = esp + 0x54;
    PUSH32(esp, ecx);
    ecx = edi;
    RECOMP_CALL_P(sub_00473740, 0x17u, 0x17u, 0, 0x00C86660u);
    RECOMP_FLAGS_IN();
    edx = ebp + 0x10;
    PUSH32(esp, edx);
    eax = esp + 0x44;
    PUSH32(esp, eax);
    ecx = edi;
    RECOMP_CALL_P(sub_00473740, 0x17u, 0x17u, 0, 0x00C86660u);
    RECOMP_FLAGS_IN();
    ecx = MEM32(esi);
    edx = MEM32(ecx + 0x4);
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(MEM32(ecx));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    edx = edx - MEM32(ecx);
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
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    edi = 0;
    _cf = 0;
    _flag_k = FK_TEST;

    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(eax);
    _cf = 0;
    _flag_k = FK_TEST;
    if ((((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) == 0u || (((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) & 0x80000000u) != 0u)) goto L_00C867A7;
L_00C866F3:
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    ebp = 0;
    _cf = 0;
    _flag_k = FK_TEST;
    edi = mp_points(esi, esp, eax);
    ebp = 12u * edi;
    MP_PASSED(edi);
L_00C866F5:
    ecx = MEM32(ecx);
    X87_SET(_x87s0, _x87i0, (*(float*)&MEM32(esp + 0x58)));
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(ebp);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    ecx = ecx + ebp;
    _flag_k = FK_ADD;
    edx = MEM32(ecx);
    eax = MEM32(ecx + 0x4);
    ecx = MEM32(ecx + 0x8);
    MEM32(esp + 0x24) = ecx;
    { _x87i0 = 0; _x87s0 *= (double)*(float*)ADDR(esp + 0x24); _x87s0 = fp_pc(_x87s0); }
    X87_SET(_x87s1, _x87i1, (*(float*)&MEM32(esp + 0x54)));
    ecx = MEM32(esp + 0x28);
    MEM32(esp + 0x20) = eax;
    { _x87i1 = 0; _x87s1 *= (double)*(float*)ADDR(esp + 0x20); _x87s1 = fp_pc(_x87s1); }
    MEM32(esp + 0x1C) = edx;
    { _x87i0 = 0; { double _v = _x87s1; _x87s0 += _v; } _x87s0 = fp_pc(_x87s0); }
    X87_SET(_x87s1, _x87i1, (*(float*)&MEM32(esp + 0x50)));
    { _x87i1 = 0; _x87s1 *= (double)*(float*)ADDR(esp + 0x1C); _x87s1 = fp_pc(_x87s1); }
    { _x87i0 = 0; { double _v = _x87s1; _x87s0 += _v; } _x87s0 = fp_pc(_x87s0); }
    { _x87i0 = 0; _x87s0 += (double)*(float*)ADDR(esp + 0x5C); _x87s0 = fp_pc(_x87s0); }
    { double _v = _x87s0; int64_t _s = _x87i0; X87_SET(_x87s1, _x87i1, (_v)); _x87i1 = _s; }
    { float _v = fp_f32(_x87s1); *(float*)ADDR(ecx + edi * 8) = _v; }
    X87_SET(_x87s1, _x87i1, (*(float*)&MEM32(esp + 0x48)));
    { _x87i1 = 0; _x87s1 *= (double)*(float*)ADDR(esp + 0x24); _x87s1 = fp_pc(_x87s1); }
    X87_SET(_x87s2, _x87i2, (*(float*)&MEM32(esp + 0x44)));
    { _x87i2 = 0; _x87s2 *= (double)*(float*)ADDR(esp + 0x20); _x87s2 = fp_pc(_x87s2); }
    { _x87i1 = 0; { double _v = _x87s2; _x87s1 += _v; } _x87s1 = fp_pc(_x87s1); }
    X87_SET(_x87s2, _x87i2, (*(float*)&MEM32(esp + 0x40)));
    { _x87i2 = 0; _x87s2 *= (double)*(float*)ADDR(esp + 0x1C); _x87s2 = fp_pc(_x87s2); }
    { _x87i1 = 0; { double _v = _x87s2; _x87s1 += _v; } _x87s1 = fp_pc(_x87s1); }
    { _x87i1 = 0; _x87s1 += (double)*(float*)ADDR(esp + 0x4C); _x87s1 = fp_pc(_x87s1); }
    { float _v = fp_f32(_x87s1); *(float*)ADDR(ecx + edi * 8 + 0x4) = _v; }
    X87_XCH(_x87s1, _x87i1, _x87s0, _x87i0);
    { double _v = _x87s1; int64_t _s = _x87i1; X87_SET(_x87s2, _x87i2, (_v)); _x87i2 = _s; }
    { _x87i2 = 0; _x87s2 *= _x87s1; _x87s2 = fp_pc(_x87s2); }
    { double _v = _x87s0; int64_t _s = _x87i0; X87_SET(_x87s3, _x87i3, (_v)); _x87i3 = _s; }
    { _x87i3 = 0; _x87s3 *= _x87s0; _x87s3 = fp_pc(_x87s3); }
    { _x87i2 = 0; { double _v = _x87s3; _x87s2 += _v; } _x87s2 = fp_pc(_x87s2); }
    _fpu_cmp = FPU_CMP(_x87s2, *(double*)ADDR(0x00E652E0u));
    _x87s2;
    SET_LO16(eax, lift32_status_depth(g_fp_top + 2));
    { _x87s1 = _x87s1; _x87i1 = _x87i1; ((void)0); _x87s1; }

    _flag_a = (uint32_t)(HI8(eax)) << 24; _flag_b = (uint32_t)(5) << 24;
    _cf = 0;
    _flag_k = FK_NARROW(FK_TEST, 24);
    { _x87s0 = _x87s0; _x87i0 = _x87i0; ((void)0); _x87s0; }
    if (RECOMP_PF((_flag_a & _flag_b), 24)) goto L_00C8677E;
L_00C86777:
    MEM32(ecx + edi * 8) = 0xBA83126Fu;
L_00C8677E:
    ecx = MEM32(esi);
    edx = MEM32(ecx + 0x4);
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(MEM32(ecx));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    edx = edx - MEM32(ecx);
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
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(1);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    edi = edi + 1;
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(edx);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    eax = eax + edx;
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(ebp); _flag_b = (uint32_t)(0xCu);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    ebp = ebp + 0xCu;
    _flag_k = FK_ADD;

    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(eax);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    RECOMP_BACKEDGE();
    if (CMP_L(_flag_a, _flag_b)) goto L_00C866F5;
L_00C867A3:
    ebp = MEM32(esp + 0x10);
L_00C867A7:
    ecx = MEM32(esi + 0x4);
    eax = MEM32(ecx + 0x4);
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(MEM32(ecx));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    eax = eax - MEM32(ecx);
    _flag_k = FK_CMP;
    if (2u) _cf = (((eax) >> 1) & 1u);
    if (2u) { _flag_a = recomp_flags_pack(((uint32_t)((int32_t)eax >> 2u)), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    eax = (uint32_t)((int32_t)eax >> 2u);
    if (recomp_cond_cf(_flag_k, _flag_a, _flag_b, CC_S, _cf)) goto L_00C867C4;
L_00C867B4:
    PUSH32(esp, eax);
    PUSH32(esp, 0);
    ecx = esp + 0x3C;
    RECOMP_CALL_P(sub_00478D00, 0x17u, 0x17u, 0, 0x00C86660u);
    RECOMP_FLAGS_IN();
    ebx = MEM32(esp + 0x34);
L_00C867C4:
    eax = MEM32(esi + 0x4);
    edx = MEM32(eax + 0x4);
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(MEM32(eax));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    edx = edx - MEM32(eax);
    _flag_k = FK_CMP;
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    ecx = 0;
    _cf = 0;
    _flag_k = FK_TEST;

    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(0xFFFFFFFCu);
    _cf = 0;
    _flag_k = FK_TEST;
    if ((((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) == 0u || (((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) & 0x80000000u) != 0u)) goto L_00C8682B;
    ecx = mp_edges(esi, esp, ebx);
    MP_PASSED(ecx);
L_00C867D6:
    eax = MEM32(esi + 0x4);
    edx = MEM32(eax);
    edi = MEM32(esp + 0x28);
    eax = edx + ecx * 4;
    edx = (uint32_t)MEM16(eax + 0x2);
    eax = (uint32_t)MEM16(eax);
    X87_SET(_x87s0, _x87i0, (*(float*)&MEM32(edi + edx * 8 + 0x4)));
    { _x87i0 = 0; _x87s0 *= (double)*(float*)ADDR(edi + eax * 8); _x87s0 = fp_pc(_x87s0); }
    edx = edi + edx * 8;
    X87_SET(_x87s1, _x87i1, (*(float*)&MEM32(edi + eax * 8 + 0x4)));
    eax = edi + eax * 8;
    { _x87i1 = 0; _x87s1 *= (double)*(float*)ADDR(edx); _x87s1 = fp_pc(_x87s1); }
    { _x87i0 = 0; { double _v = _x87s1; _x87s0 -= _v; } _x87s0 = fp_pc(_x87s0); }
    { float _v = fp_f32(_x87s0); *(float*)ADDR(ebx + ecx * 4) = _v; }
    X87_SET(_x87s1, _x87i1, (*(float*)&MEM32(0x00E0BE10u)));
    X87_XCH(_x87s1, _x87i1, _x87s0, _x87i0);
    (_x87_ca = (_x87s1), _x87_cb = ( _x87s0), _fpu_cmp = FPU_CMP(_x87_ca, _x87_cb));
    _x87s1; _x87s0;
    SET_LO16(eax, lift32_status_depth(g_fp_top + 0));

    _flag_a = (uint32_t)(HI8(eax)) << 24; _flag_b = (uint32_t)(0x44u) << 24;
    _cf = 0;
    _flag_k = FK_NARROW(FK_TEST, 24);
    if (((int)lift32_cmp_parity(_x87_ca, _x87_cb, 68u))) goto L_00C86819;
L_00C86812:
    MEM32(ebx + ecx * 4) = 0x358637BDu;
L_00C86819:
    eax = MEM32(esi + 0x4);
    edx = MEM32(eax + 0x4);
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(MEM32(eax));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    edx = edx - MEM32(eax);
    _flag_k = FK_CMP;
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(1);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    ecx = ecx + 1;
    _flag_k = FK_ADD;
    if (2u) _cf = (((edx) >> 1) & 1u);
    if (2u) { _flag_a = recomp_flags_pack(((uint32_t)((int32_t)edx >> 2u)), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    edx = (uint32_t)((int32_t)edx >> 2u);

    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(edx);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    RECOMP_BACKEDGE();
    if (CMP_L(_flag_a, _flag_b)) goto L_00C867D6;
L_00C8682B:
    eax = MEM32(esi + 0x4);
    edi = MEM32(eax + 0xC);

    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(MEM32(eax + 0x10));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    if (CMP_EQ(_flag_a, _flag_b)) goto L_00C86963;
L_00C8683A:
    ebx = ebx;
L_00C86840:
    eax = mp_mixed(edi, MEM32(MEM32(esi + 0x4) + 0x10), ebx);
    edi += 6u * eax;
    MP_PASSED(eax);
    eax = (uint32_t)MEM16(edi);
    ecx = eax;
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(0x7FFFu);
    eax = eax & 0x7FFFu;
    _cf = 0;
    _flag_k = FK_TEST;
    if (15u) _cf = (((ecx) >> 14) & 1u);
    if (15u) { _flag_a = recomp_flags_pack((ecx >> 15u), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    ecx = ecx >> 15u;
    X87_SET(_x87s0, _x87i0, (*(float*)&MEM32(ecx * 4 + 0x00F7ADCCu)));
    { _x87i0 = 0; _x87s0 *= (double)*(float*)ADDR(ebx + eax * 4); _x87s0 = fp_pc(_x87s0); }
    eax = (uint32_t)MEM16(edi + 0x2);
    edx = eax;
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(0x7FFFu);
    eax = eax & 0x7FFFu;
    _cf = 0;
    _flag_k = FK_TEST;
    { float _v = fp_f32(_x87s0); *(float*)ADDR(esp + 0x18) = _v; }
    if (15u) _cf = (((edx) >> 14) & 1u);
    if (15u) { _flag_a = recomp_flags_pack((edx >> 15u), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    edx = edx >> 15u;
    X87_SET(_x87s0, _x87i0, (*(float*)&MEM32(edx * 4 + 0x00F7ADCCu)));
    { _x87i0 = 0; _x87s0 *= (double)*(float*)ADDR(ebx + eax * 4); _x87s0 = fp_pc(_x87s0); }
    eax = (uint32_t)MEM16(edi + 0x4);
    ecx = eax;
    if (15u) _cf = (((ecx) >> 14) & 1u);
    if (15u) { _flag_a = recomp_flags_pack((ecx >> 15u), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    ecx = ecx >> 15u;
    { float _v = fp_f32(_x87s0); *(float*)ADDR(esp + 0x14) = _v; }
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(0x7FFFu);
    eax = eax & 0x7FFFu;
    _cf = 0;
    _flag_k = FK_TEST;
    X87_SET(_x87s0, _x87i0, (*(float*)&MEM32(ecx * 4 + 0x00F7ADCCu)));
    { _x87i0 = 0; _x87s0 *= (double)*(float*)ADDR(ebx + eax * 4); _x87s0 = fp_pc(_x87s0); }
    { float _v = fp_f32(_x87s0); *(float*)ADDR(esp + 0x10) = _v; }
    X87_SET(_x87s0, _x87i0, (*(float*)&MEM32(esp + 0x18)));
    (_x87_ca = (_x87s0), _x87_cb = ( (double)*(float*)ADDR(0x00E0BE10u)), _fpu_cmp = FPU_CMP(_x87_ca, _x87_cb));
    _x87s0;
    SET_LO16(eax, lift32_status_depth(g_fp_top + 0));

    _flag_a = (uint32_t)(HI8(eax)) << 24; _flag_b = (uint32_t)(0x41u) << 24;
    _cf = 0;
    _flag_k = FK_NARROW(FK_TEST, 24);
    if (TEST_NZ(lift32_cmp_test(_x87_ca, _x87_cb, 65u), 1u)) goto L_00C868F2;
L_00C868A4:
    X87_SET(_x87s0, _x87i0, (*(float*)&MEM32(esp + 0x14)));
    (_x87_ca = (_x87s0), _x87_cb = ( (double)*(float*)ADDR(0x00E0BE10u)), _fpu_cmp = FPU_CMP(_x87_ca, _x87_cb));
    _x87s0;
    SET_LO16(eax, lift32_status_depth(g_fp_top + 0));

    _flag_a = (uint32_t)(HI8(eax)) << 24; _flag_b = (uint32_t)(0x41u) << 24;
    _cf = 0;
    _flag_k = FK_NARROW(FK_TEST, 24);
    if (TEST_NZ(lift32_cmp_test(_x87_ca, _x87_cb, 65u), 1u)) goto L_00C868F2;
L_00C868B5:
    X87_SET(_x87s0, _x87i0, (*(float*)&MEM32(esp + 0x10)));
    (_x87_ca = (_x87s0), _x87_cb = ( (double)*(float*)ADDR(0x00E0BE10u)), _fpu_cmp = FPU_CMP(_x87_ca, _x87_cb));
    _x87s0;
    SET_LO16(eax, lift32_status_depth(g_fp_top + 0));

    _flag_a = (uint32_t)(HI8(eax)) << 24; _flag_b = (uint32_t)(0x41u) << 24;
    _cf = 0;
    _flag_k = FK_NARROW(FK_TEST, 24);
    if (TEST_NZ(lift32_cmp_test(_x87_ca, _x87_cb, 65u), 1u)) goto L_00C868F2;
L_00C868C6:
    edx = MEM32(esi + 0x8);
    PUSH32(esp, edi);
    PUSH32(esp, edx);
    PUSH32(esp, esi);
    eax = esp + 0x6C;
    PUSH32(esp, eax);
    ecx = ebp;
    RECOMP_CALL_P(sub_00C86170, 0x17u, 0x17u, 0, 0x00C86660u);
    RECOMP_FLAGS_IN();
    PUSH32(esp, eax);
    ecx = esp + 0x44;
    PUSH32(esp, ecx);
    ecx = ebp;
    RECOMP_CALL_P(sub_00C86340, 0x17u, 0x17u, 0, 0x00C86660u);
    RECOMP_FLAGS_IN();
    ecx = MEM32(esp + 0xB4);
    PUSH32(esp, eax);
    RECOMP_CALL_P(sub_00C445C0, 0x17u, 0x17u, 0, 0x00C86660u);
    RECOMP_FLAGS_IN();
L_00C868F2:
    X87_SET(_x87s0, _x87i0, (*(float*)&MEM32(esp + 0x18)));
    (_x87_ca = (_x87s0), _x87_cb = ( (double)*(float*)ADDR(0x00E0BE10u)), _fpu_cmp = FPU_CMP(_x87_ca, _x87_cb));
    _x87s0;
    SET_LO16(eax, lift32_status_depth(g_fp_top + 0));

    _flag_a = (uint32_t)(HI8(eax)) << 24; _flag_b = (uint32_t)(5) << 24;
    _cf = 0;
    _flag_k = FK_NARROW(FK_TEST, 24);
    if (((int)lift32_cmp_parity(_x87_ca, _x87_cb, 5u))) goto L_00C86954;
L_00C86903:
    X87_SET(_x87s0, _x87i0, (*(float*)&MEM32(esp + 0x14)));
    (_x87_ca = (_x87s0), _x87_cb = ( (double)*(float*)ADDR(0x00E0BE10u)), _fpu_cmp = FPU_CMP(_x87_ca, _x87_cb));
    _x87s0;
    SET_LO16(eax, lift32_status_depth(g_fp_top + 0));

    _flag_a = (uint32_t)(HI8(eax)) << 24; _flag_b = (uint32_t)(5) << 24;
    _cf = 0;
    _flag_k = FK_NARROW(FK_TEST, 24);
    if (((int)lift32_cmp_parity(_x87_ca, _x87_cb, 5u))) goto L_00C86954;
L_00C86914:
    X87_SET(_x87s0, _x87i0, (*(float*)&MEM32(esp + 0x10)));
    (_x87_ca = (_x87s0), _x87_cb = ( (double)*(float*)ADDR(0x00E0BE10u)), _fpu_cmp = FPU_CMP(_x87_ca, _x87_cb));
    _x87s0;
    SET_LO16(eax, lift32_status_depth(g_fp_top + 0));

    _flag_a = (uint32_t)(HI8(eax)) << 24; _flag_b = (uint32_t)(5) << 24;
    _cf = 0;
    _flag_k = FK_NARROW(FK_TEST, 24);
    if (((int)lift32_cmp_parity(_x87_ca, _x87_cb, 5u))) goto L_00C86954;
L_00C86925:
    edx = MEM32(esi + 0x8);
    PUSH32(esp, edi);
    PUSH32(esp, edx);
    PUSH32(esp, esi);
    eax = esp + 0x90;
    PUSH32(esp, eax);
    ecx = ebp;
    RECOMP_CALL_P(sub_00C86170, 0x17u, 0x17u, 0, 0x00C86660u);
    RECOMP_FLAGS_IN();
    PUSH32(esp, eax);
    ecx = esp + 0x54;
    PUSH32(esp, ecx);
    ecx = ebp;
    RECOMP_CALL_P(sub_00C86340, 0x17u, 0x17u, 0, 0x00C86660u);
    RECOMP_FLAGS_IN();
    ecx = MEM32(esp + 0xB0);
    PUSH32(esp, eax);
    RECOMP_CALL_P(sub_00C445C0, 0x17u, 0x17u, 0, 0x00C86660u);
    RECOMP_FLAGS_IN();
L_00C86954:
    edx = MEM32(esi + 0x4);
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(6);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    edi = edi + 6;
    _flag_k = FK_ADD;

    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(MEM32(edx + 0x10));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    RECOMP_BACKEDGE();
    if (CMP_NE(_flag_a, _flag_b)) goto L_00C86840;
L_00C86963:

    _flag_a = (uint32_t)(ebx); _flag_b = (uint32_t)(ebx);
    _cf = 0;
    _flag_k = FK_TEST;
    if (TEST_Z(_flag_a, _flag_b)) goto L_00C86970;
L_00C86967:
    PUSH32(esp, ebx);
    RECOMP_CALL_P(sub_00879240, 0x17u, 0x17u, 0, 0x00C86660u);
    RECOMP_FLAGS_IN();
    _flag_a = (uint32_t)(esp); _flag_b = (uint32_t)(4);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    esp = esp + 4;
    _flag_k = FK_ADD;
L_00C86970:
    eax = MEM32(esp + 0x28);

    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(eax);
    _cf = 0;
    _flag_k = FK_TEST;
    edi = POP32_VAL(esp);
    esi = POP32_VAL(esp);
    ebp = POP32_VAL(esp);
    ebx = POP32_VAL(esp);
    if (TEST_Z(_flag_a, _flag_b)) goto L_00C86985;
L_00C8697C:
    PUSH32(esp, eax);
    RECOMP_CALL_P(sub_00879240, 0x17u, 0x17u, 0, 0x00C86660u);
    RECOMP_FLAGS_IN();
    _flag_a = (uint32_t)(esp); _flag_b = (uint32_t)(4);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    esp = esp + 4;
    _flag_k = FK_ADD;
L_00C86985:
    _flag_a = (uint32_t)(esp); _flag_b = (uint32_t)(0x98u);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    esp = esp + 0x98u;
    _flag_k = FK_ADD;
    X87_CHECK_EXIT(0x00C86660u, 0, 0, 0); esp += 16; { RECOMP_EXIT_P(0xFFu); return; }
    RECOMP_EXIT_P(0xFFu);
}

static int mp_original(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    return void_native_mode_get(&cache, "mesh-pick-original", "[mesh-pick] original=%d (cached for this process)");
}

void void_mesh_pick_dispatch(void) { if (mp_original()) sub_00C86660(); else void_mesh_pick(); }
