/* Synthetic guest-memory/register adapter for the host-only Lua VM probe.
 * Runtime FP arithmetic is extracted at test time, never duplicated here. */
#ifndef LUA_PROTO_MINI_RECOMP_H
#define LUA_PROTO_MINI_RECOMP_H
#include <stdint.h>
#include <string.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#define RECOMP_GENERATED_CODE 1
#define RECOMP_LOCAL_REGS 1

extern uint8_t *g_guest;
extern uint32_t g_eax, g_ecx, g_edx, g_ebx, g_esp, g_esi, g_edi, g_ebp;
extern uint32_t g_fs_base;
extern uint32_t g_flag_k, g_flag_a, g_flag_b, g_flag_cf;
extern double g_st[8];
extern int64_t g_st_i64[8];
extern int g_fp_top;
extern int void_fpu_cmp;
extern uint32_t g_backedges;
extern void (*recomp_yield_hook)(void);

#define ADDR(va) ((uintptr_t)(g_guest + (uint32_t)(va)))
#define FS_BASE g_fs_base
#define MEM8(a)  (*(volatile uint8_t  *)ADDR(a))
#define MEM16(a) (*(volatile uint16_t *)ADDR(a))
#define MEM32(a) (*(volatile uint32_t *)ADDR(a))
#define MEM64(a) (*(volatile uint64_t *)ADDR(a))
#define MEMD(a)  (*(volatile double   *)ADDR(a))

#define eax l_eax
#define ecx l_ecx
#define edx l_edx
#define ebx l_ebx
#define esp l_esp
#define esi l_esi
#define edi l_edi
#define ebp l_ebp
#define RECOMP_REGS_LOCALS \
    uint32_t l_eax = g_eax, l_ecx = g_ecx, l_edx = g_edx, l_ebx = g_ebx, \
             l_esp = g_esp, l_esi = g_esi, l_edi = g_edi, l_ebp = g_ebp;
#define RECOMP_REGS_OUT() (g_eax = l_eax, g_ecx = l_ecx, g_edx = l_edx, g_ebx = l_ebx, \
    g_esp = l_esp, g_esi = l_esi, g_edi = l_edi, g_ebp = l_ebp)
#define RECOMP_REGS_IN() (l_eax = g_eax, l_ecx = g_ecx, l_edx = g_edx, l_ebx = g_ebx, \
    l_esp = g_esp, l_esi = g_esi, l_edi = g_edi, l_ebp = g_ebp)
#define RECOMP_FLAGS_OUT() (g_flag_k = _flag_k, g_flag_a = _flag_a, g_flag_b = _flag_b, g_flag_cf = _cf)
#define RECOMP_FLAGS_IN()  (_flag_k = g_flag_k, _flag_a = g_flag_a, _flag_b = g_flag_b, _cf = g_flag_cf)
#define RECOMP_ENTER(va) (RECOMP_FLAGS_IN())
#define RECOMP_YIELD_EVERY 0x10000u
#define RECOMP_BACKEDGE() do { \
    if (++g_backedges >= RECOMP_YIELD_EVERY && recomp_yield_hook) { \
        g_backedges = 0; \
        RECOMP_REGS_OUT(); recomp_yield_hook(); RECOMP_REGS_IN(); \
    } } while (0)
#define RECOMP_XMM_OUT() ((void)0)
#define RECOMP_XMM_IN() ((void)0)
#define RECOMP_BACKEDGE_OUT() ((void)0)
#define RECOMP_BACKEDGE_IN() ((void)0)
#define RECOMP_PUBLISH(m) do { \
    if ((m) & 0x01u) g_eax = l_eax; if ((m) & 0x02u) g_ecx = l_ecx; \
    if ((m) & 0x04u) g_edx = l_edx; if ((m) & 0x08u) g_ebx = l_ebx; \
    if ((m) & 0x10u) g_esp = l_esp; if ((m) & 0x20u) g_ebp = l_ebp; \
    if ((m) & 0x40u) g_esi = l_esi; if ((m) & 0x80u) g_edi = l_edi; \
} while (0)
#define RECOMP_RELOAD(m) do { \
    if ((m) & 0x01u) l_eax = g_eax; if ((m) & 0x02u) l_ecx = g_ecx; \
    if ((m) & 0x04u) l_edx = g_edx; if ((m) & 0x08u) l_ebx = g_ebx; \
    if ((m) & 0x10u) l_esp = g_esp; if ((m) & 0x20u) l_ebp = g_ebp; \
    if ((m) & 0x40u) l_esi = g_esi; if ((m) & 0x80u) l_edi = g_edi; \
} while (0)
#define RECOMP_EXIT_P(m) RECOMP_PUBLISH(m)
#define RECOMP_ITAIL_P(target_va, pub, fl) do { (void)(target_va); (void)(fl); RECOMP_PUBLISH(pub); } while (0)
#define RECOMP_ITAIL(va) RECOMP_ITAIL_P(va, 0xFFu, 0)
#define X87_CHECK_ENTER() ((void)0)
#define X87_CHECK_EXIT(va, c, p, u) ((void)0)
#define X87_SET(s, i, v) ((s) = (double)(v), (i) = 0)
#define X87_XCH(a, ai, b, bi) do { double _t = (a); (a) = (b); (b) = _t; int64_t _ti = (ai); (ai) = (bi); (bi) = _ti; } while (0)
#define _st g_st
#define _fp_top g_fp_top
#define _fpu_cmp void_fpu_cmp
#define _fpu_cw g_fpu_cw
extern uint16_t g_fpu_cw, g_fpu_sw, g_fpu_tw;
extern unsigned g_fpu_top_bias;
/* The VM body contains lift32_ and fp_occupy, so x87_locals leaves it on the
 * global stack. These are the port's 8-slot helpers (no window in this probe). */
static inline void lift32_clear_c1(void) {
    g_fpu_sw &= ~0x200u;
    if (void_fpu_cmp >= 0x10000) void_fpu_cmp &= ~0x200;
}
static inline int lift32_tags_have_empty(void) {
    for (unsigned i = 0; i < 8; i++) if (((g_fpu_tw >> (2 * i)) & 3) == 3) return 1;
    return 0;
}
static inline void lift32_stack_push_tag(int *top) {
    lift32_clear_c1();
    unsigned p = (g_fpu_top_bias - (unsigned)*top) & 7;
    int occupied = ((g_fpu_tw >> (2 * p)) & 3) != 3;
    if (occupied && *top <= 8 && lift32_tags_have_empty()) {
        --*top; g_fpu_top_bias = (g_fpu_top_bias - 1) & 7;
    }
    g_fpu_tw &= ~(3u << (2 * p));
}
static inline unsigned lift32_stack_pop_tag(int *top) {
    unsigned p = (g_fpu_top_bias - (unsigned)*top) & 7;
    unsigned empty = ((g_fpu_tw >> (2 * p)) & 3) == 3;
    if (empty && *top <= 8) {
        g_fpu_tw |= 3u << (2 * p);
        g_fpu_top_bias = (g_fpu_top_bias + 1) & 7;
        return 1;
    }
    if (*top - 1 < 8) g_fpu_tw |= 3u << (2 * p);
    return 0;
}
static inline void fp_push_impl(double *st, int *top, double val) {
    for (int i = 7; i > 0; i--) { st[i] = st[i - 1]; g_st_i64[i] = g_st_i64[i - 1]; }
    st[0] = val; g_st_i64[0] = 0; (*top)++;
    lift32_stack_push_tag(top);
}
static inline double fp_pop_impl(double *st, int *top) {
    double val = st[0]; int64_t shadow = g_st_i64[0];
    unsigned empty = lift32_stack_pop_tag(top);
    for (int i = 0; i < 7; i++) { st[i] = st[i + 1]; g_st_i64[i] = g_st_i64[i + 1]; }
    st[7] = val; g_st_i64[7] = shadow; (*top)--;
    if (empty) ++*top;
    return val;
}
static inline void lift32_occupy(uint16_t *tags, int *depth, unsigned *bias, unsigned index) {
    unsigned p = (*bias - (unsigned)*depth + index) & 7;
    if (((*tags >> (2 * p)) & 3) == 3) { ++*depth; *bias = (*bias + 1) & 7; }
    *tags &= ~(3u << (2 * p));
    lift32_clear_c1();
}
static inline unsigned lift32_top(void) { return (g_fpu_top_bias - (unsigned)g_fp_top) & 7; }
static inline uint16_t lift32_status(void) {
    unsigned c = void_fpu_cmp >= 0x10000 ? (unsigned)void_fpu_cmp & 0x4700u :
        void_fpu_cmp == 2 ? 0x4500u : void_fpu_cmp < 0 ? 0x100u : void_fpu_cmp == 0 ? 0x4000u : 0;
    uint16_t sw = (uint16_t)((g_fpu_sw & ~0xff80u) | c | (lift32_top() << 11));
    if ((sw & 63) & ~g_fpu_cw) sw |= 0x8080;
    return sw;
}
static inline void lift32_shadow_sign(int64_t *slot, unsigned absolute) {
    lift32_clear_c1();
    int64_t s = *slot;
    if (s != INT64_MIN && (!absolute || s < 0)) *slot = -s;
}
#define fp_push(val) fp_push_impl(_st, &_fp_top, (val))
#define fp_pop() fp_pop_impl(_st, &_fp_top)
#define fp_occupy(i) lift32_occupy(&g_fpu_tw, &_fp_top, &g_fpu_top_bias, (i))
#define fp_xch(i) do { double _t = _st[0]; _st[0] = _st[i]; _st[i] = _t; \
    int64_t _ti = g_st_i64[0]; g_st_i64[0] = g_st_i64[i]; g_st_i64[i] = _ti; lift32_clear_c1(); } while (0)

#define LO8(r) ((uint8_t)((r) & 0xFF))
#define HI8(r) ((uint8_t)(((r) >> 8) & 0xFF))
#define SET_LO16(r, v) ((r) = ((r) & 0xFFFF0000u) | ((uint32_t)(uint16_t)(v)))

#define PUSH32(sp, val) do { uint32_t _pv = (uint32_t)(val); (sp) -= 4; MEM32(sp) = _pv; } while (0)
static inline uint32_t pop32_mini(uint32_t *sp) { uint32_t v = MEM32(*sp); *sp += 4; return v; }
#define POP32_VAL(sp) pop32_mini(&(sp))

#define CMP_EQ(a, b) ((uint32_t)(a) == (uint32_t)(b))
#define CMP_NE(a, b) ((uint32_t)(a) != (uint32_t)(b))
#define CMP_B(a, b)  ((uint32_t)(a) <  (uint32_t)(b))
#define CMP_A(a, b)  ((uint32_t)(a) >  (uint32_t)(b))
#define CMP_G(a, b)  ((int32_t)(a) > (int32_t)(b))
#define TEST_Z(a, b)  (((uint32_t)(a) & (uint32_t)(b)) == 0)
#define TEST_NZ(a, b) (((uint32_t)(a) & (uint32_t)(b)) != 0)

enum { FK_NONE = 0, FK_CMP, FK_ADD, FK_TEST, FK_BT, FK_FCOM, FK_INC, FK_DEC, FK_EFLAGS };
#define FK_NARROW(k, shift) ((uint32_t)(k) | ((uint32_t)(shift) << 8))
#define FK_KIND(k) ((k) & 0xFFu)
enum { CC_E = 0, CC_NE, CC_S, CC_NS, CC_G, CC_GE, CC_L, CC_LE, CC_A, CC_AE, CC_B, CC_BE, CC_O, CC_NO, CC_P, CC_NP };

static inline uint32_t recomp_parity8(uint8_t v) {
    v ^= (uint8_t)(v >> 4); v ^= (uint8_t)(v >> 2); v ^= (uint8_t)(v >> 1);
    return (uint32_t)((~v) & 1u);
}
static inline uint32_t recomp_flags_pack(uint32_t r, uint32_t cf, uint32_t af, uint32_t of) {
    uint32_t e = 0x00000202u | (cf & 1u) | ((af & 1u) << 4) | ((of & 1u) << 11);
    if (r == 0) e |= 0x40u;
    e |= (r >> 31) << 7;
    e |= recomp_parity8((uint8_t)r) << 2;
    return e;
}
#define FPU_CMP(x, y) ((x) < (y) ? -1 : (x) > (y) ? 1 : (x) == (y) ? 0 : 2)
#define RECOMP_PF(r, shift) ((int)recomp_parity8((uint8_t)((uint32_t)(r) >> (shift))))
static inline int recomp_cond(uint32_t kind, uint32_t a, uint32_t b, int cc) {
    if (FK_KIND(kind) == FK_EFLAGS) {
        int zf = (int)((a >> 6) & 1u);
        if (cc == CC_NE) return !zf;
        if (cc == CC_E) return zf;
    }
    if (FK_KIND(kind) == FK_TEST) {
        uint32_t r = a & b;
        if (cc == CC_NE) return r != 0;
        if (cc == CC_E) return r == 0;
    }
    if (cc == CC_NE) return a != b;
    if (cc == CC_E) return a == b;
    return 0;
}
static inline int recomp_cond_cf(uint32_t kind, uint32_t a, uint32_t b, int cc, uint32_t cf) {
    (void)cf;
    return recomp_cond(kind, a, b, cc);
}

#include "host_fpu_live.h"
void guest_call_body(uint32_t va);
#define host_call_p(va, pub, rel, fl, site) do { \
    (void)(site); \
    PUSH32(esp, 0xDEAD0000u); \
    if (fl) RECOMP_FLAGS_OUT(); \
    RECOMP_PUBLISH(pub); \
    guest_call_body(va); \
    RECOMP_RELOAD(rel); \
} while (0)
#define RECOMP_CALL_VA(va) do { \
    PUSH32(esp, 0xDEAD0000u); \
    RECOMP_FLAGS_OUT(); \
    RECOMP_REGS_OUT(); \
    guest_call_body(va); \
    RECOMP_REGS_IN(); \
} while (0)

#endif
