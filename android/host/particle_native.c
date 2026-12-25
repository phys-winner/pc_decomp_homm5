/* The particle geometry builder of Tribes of the East, 0x00BF4E80 (NGScene::CStandardParticleEffect, primary
 * vtable 0x00E7B09C slot 0x1C), natively: a quarter of the game thread in the main menu (Pixel 10a,
 * 2026-11-22), a few per cent on the adventure map (research/menu-particles-hotspot.md).
 *
 *   thiscall (renderer), RET 4, this in ECX. The emitter at this+0xB0 is brought up to date (its slots +0x1C
 *   and +0x20, the frame stamp 0x00F482AC), then for the renderer's camera block (renderer slot 0) the frame
 *   rectangles are built into a temporary table (0x008791F0, 0x00BF49F0), and for each instance (12 bytes at
 *   this+0xA4..+0xA8: a float time, a flag byte) loop 1 samples the position of every live particle (34-byte
 *   records at buffer+0x20: two int16 times and five packed key curves) into the static vector 0x010C4C68 and
 *   marks the dead ones in the static byte vector 0x010C4C80; an optional sorter (this+0x20, slot 0) compacts
 *   them, the renderer's slot 2 gives the depths (0x010C4C74), and loop 2 samples the colour, rotation, size
 *   and frame of every visible particle, builds the four billboard corners and emits them (renderer slot 1).
 *
 * The hook replaces the whole call. The control flow, every guest load and store outside the frame, every
 * x87 result (fp_pc), float store (fp_f32), integer conversion (fp_to_int with the control word in force) and
 * compare (the fnstsw tests, the parity jumps, the unordered cases, void_fpu_cmp) are the original's, in the
 * original's order. The per-particle samplers (0x00BF5FC0 with 0x00BF5DB0, 0x00BF5E30 with 0x00B67E50 and
 * 0x00B67DB0, 0x00BF60E0, 0x00BF61D0, 0x00BF5F30), the transform 0x00465940 and the billboard block
 * 0x00BF59AC..0x00BF5D24 are their production bodies with local registers (particle_leaves.inc,
 * tools/particle_native_gen.py); they get their arguments at the stack slots the original's pushes use.
 * Everything else runs as guest calls with the original's arguments, ECX/EDI, the EAX/ECX/EDX it publishes,
 * the return slot at the original's ESP and in the original's order: the emitter's and the renderer's slots,
 * the sorter, the allocator and free, 0x00BF49F0, the vector helpers 0x00469130 and 0x00464B80, the atexit
 * registration 0x00D11A46 of the static vectors (first call). Back edges count edge by edge where the
 * original has one (its loops and the samplers' searches) and hand the machine over at the same points.
 * Loop state stays in host locals; the frame slots a guest call or a converted body reads are written first
 * (the frame rectangles' table vector at ESP+0xBC, the corners at ESP+0xD4, the single depth vector at ESP+0x9C,
 * the instance index and the position offset the billboard block reads, the samplers' outputs).
 *
 * Contract: identical guest memory at and above the final ESP (E + 8), identical non-stack memory, the
 * registers the exit publishes (EAX ECX EDX as the original leaves them, EBX ESI EDI EBP restored, ESP),
 * void_fpu_cmp, g_fp_top (net zero), MMX, the back-edge counter and the guest calls with their arguments and
 * pointed data. Not reproduced: the stack below the final ESP (the original's frame and its callees' frames;
 * nothing reads it after the return. 0x00469130 fills the slots it grows with its own uninitialized local, so
 * position slots beyond the vector's end can hold other stack garbage), the x87 window's inactive slots, and
 * the registers at a hand-over (the hand-over saves and restores them).
 *
 * Runs the original: byte this+0x34 set at entry (the instance reorganization, 0x00BF4F13..0x00BF5231, and
 * its loop-1 variant; read once at entry: the emitter's update is the only guest code before the original's
 * own test and does not touch the effect), no emitter at this+0xB0, or the emitter flagged at +4 bit 31
 * (both return at once). The original's shrink call 0x007E78B0 (0x00BF5444) is unreachable: it follows a
 * `jle` whose fall-through always takes the `jge` after it.
 *
 * Modes: <data>/native-particle-original = 1 runs the original (cached per process);
 * <data>/native-particle-live: its first byte ('0' original, '1' native, '2' check: both on the same call,
 * compared, see pn_check), read at most once a second, selects the path in the running process
 * (same-process A/B). Default native. <data>/particle-build-original = 1 keeps the native builder on its converted
 * loops (cached per process; see "the short loops").
 *
 * Heroes V 1.6 and Hammers of Fate 2.1: their builders (0x00A917C0 and 0x00B8C8D0, slot 0x1C of the effect
 * vtables 0x00E5F97C / 0x00E165E8) and every function particle_leaves.inc converts are this machine code with
 * other addresses: instruction by instruction, only relocated operands and branch targets differ, and their
 * production bodies have the same call protocol (tools/particle_native_gen.py: prove(), --check). The 8-digit
 * addresses of this file (the PL_VA_ names of the include among them) are mapped for them by their contracts'
 * reference_addresses, which the generator's --check holds to that proof; nothing else differs. The guest call
 * 0x00469130 is other compiler output there (the same interface, called as the original calls it). */
#define RECOMP_GENERATED_CODE
#define RECOMP_LOCAL_REGS
#define RECOMP_PLAIN_MEMORY
#include "host.h"
#include <stdio.h>
#include <string.h>
#include "native_mode.h"

extern void sub_00BF4E80(void);   /* the original builder */
extern void sub_008791F0(void);   /* operator new: cdecl (bytes) */
extern void sub_00879240(void);   /* operator delete: cdecl (pointer) */
extern void sub_00BF49F0(void);   /* the frame rectangles: EDI = table vector, RET 4 (source vector) */
extern void sub_00469130(void);   /* vector<12 bytes>::_Insert_n: thiscall (where, count), RET 8 */
extern void sub_00464B80(void);   /* vector<byte>::resize: thiscall (count), RET 4 */
extern void sub_00D11A46(void);   /* atexit: cdecl (function) */

#define PN_BUILDER     0x00BF4E80u
#define PN_FRAME_STAMP 0x00F482ACu   /* the scene's frame counter */
#define PN_F_ZERO      0x00E0BE10u   /* float 0 */
#define PN_INIT_BITS   0x010C4C98u   /* bit 1/2/4/8/0x10: the static vectors below are constructed */
#define PN_KEEP        0x010C4C5Cu   /* vector<byte>: the sorter's verdicts (bit 0x10) */
#define PN_POSITIONS   0x010C4C68u   /* vector<3 floats>: the visible particles' positions (bit 8) */
#define PN_DEPTHS      0x010C4C74u   /* vector<float>: the renderer's depths (bit 4) */
#define PN_HIDDEN      0x010C4C80u   /* vector<byte>: 1 = not drawn, per particle (bit 2) */

static inline uint8_t ld8(uint32_t va) { return *(const uint8_t *)GPTR(va); }
static inline uint16_t ld16(uint32_t va) { uint16_t v; memcpy(&v, GPTR(va), 2); return v; }
static inline uint32_t ld32(uint32_t va) { uint32_t v; memcpy(&v, GPTR(va), 4); return v; }
static inline float ldf(uint32_t va) { float v; memcpy(&v, GPTR(va), 4); return v; }
static inline void st8(uint32_t va, uint8_t v) { *(uint8_t *)GPTR(va) = v; }
static inline void st32(uint32_t va, uint32_t v) { memcpy(GPTR(va), &v, 4); }
static inline void stf(uint32_t va, float v) { memcpy(GPTR(va), &v, 4); }
static inline float f32(uint32_t bits) { float v; memcpy(&v, &bits, 4); return v; }

/* FPU_CMP (-1 less, 0 equal, 1 greater, 2 unordered) as fnstsw's AH */
static inline unsigned x87_ah(int cmp) {
    if (cmp >= 0x10000) return (unsigned)((cmp & 0x4700) >> 8);
    return cmp == 2 ? 0x45u : cmp < 0 ? 0x01u : cmp == 0 ? 0x40u : 0x00u;
}
static inline int x87_compare(double a, double b)
{
    /* fld; fcomp. A tag hole can undo the push, so the pop is not always net zero. */
    fp_push(a);
    const int cmp = FPU_CMP(_st[0], b);
    void_fpu_cmp = cmp;
    (void)fp_pop();
    return cmp;
}
static inline int x87_fucompp(double a, double b)
{
    /* fld b; fld a; fucompp. Both loads hit the tag word. */
    fp_push(b);
    fp_push(a);
    const int cmp = FPU_CMP(_st[0], _st[1]);
    void_fpu_cmp = cmp;
    (void)fp_pop();
    (void)fp_pop();
    return cmp;
}
/* x86 PF of a byte: set for an even number of 1 bits */
static inline int parity_even(unsigned byte) { return !(__builtin_popcount(byte & 0xFFu) & 1); }

/* One backward branch of the original (RECOMP_BACKEDGE): the counter, and the hand-over at the threshold
 * with the original's ESP at that branch in g_esp. */
static inline void pn_edge(uint32_t sp)
{
    if (++g_backedges >= RECOMP_YIELD_EVERY && recomp_yield_hook) {
        g_backedges = 0;
        g_esp = sp;
        recomp_yield_hook();
    }
}

/* The particle loops 1 and 2 and the samplers they run count their back edges in a local (pn_be) instead of
 * g_backedges: guest stores may alias the global, so pn_edge loads and stores it at every edge, and that
 * chain through memory was 13 % of loop 2 (Pixel 10a, main menu, 2026-11-22). The count is the original's,
 * edge by edge: pn_be_in takes the global, pn_edge_l counts and hands the machine over at the same edges as
 * RECOMP_BACKEDGE (the global set to 0 for the hook, the count taken back after it), and pn_be_out writes it
 * back before every guest call and at the loop's end. The audio urgency thread may set g_backedges to 0xFFFF
 * at any time (audio_native.c, poker_main) so that the holder hands over at its next back edge: every edge
 * compares the global with the value of the last synchronization, takes a changed global as the original's
 * ++ would have read it (the edge counts on top of it), and pn_be_out keeps a global it did not write. Pokes
 * come only while the hand-over hook is installed (a producer waits for the machine), so a poke never writes
 * the 0xFFFF last read unnoticed: that value hands over at the very next edge. tests/test_particle_backedges.py
 * runs these against the global counter with pokes at every point of random schedules. */
typedef struct pn_be { uint32_t n, seen; int chop; } pn_be;
/* The control word chops to 24 bits (H5's 0x0C7F: both rounding masks ~0x1FFFFFFF, the rounding field 3):
 * the samplers and the billboard block run their copy with constant masks (particle_leaves.inc). Taken with
 * the counter: only guest code changes the control word (none runs between two synchronizations, and a
 * hand-over gives the thread its own x87 state back). */
static inline int pn_chops(void)
{
    return g_fp_round_mask == ~0x1FFFFFFFull && g_fp_store_mask == ~0x1FFFFFFFull && (g_fpu_cw & 0xC00u) == 0xC00u;
}
static inline void pn_be_in(pn_be *b) { b->n = b->seen = g_backedges; b->chop = pn_chops(); }
static inline void pn_be_out(const pn_be *b)
{
    if (__atomic_load_n(&g_backedges, __ATOMIC_RELAXED) == b->seen) g_backedges = b->n;
}
static inline void pn_edge_l(pn_be *b, uint32_t sp)
{
    const uint32_t now = __atomic_load_n(&g_backedges, __ATOMIC_RELAXED);
    if (__builtin_expect(now != b->seen, 0)) b->n = b->seen = now;     /* poked since the last synchronization */
    if (++b->n >= RECOMP_YIELD_EVERY && recomp_yield_hook) {
        g_backedges = 0;
        g_esp = sp;
        recomp_yield_hook();
        b->n = b->seen = g_backedges;
        b->chop = pn_chops();
    }
}

/* The guest addresses of particle_leaves.inc: its bodies' relocated operands, which the generator writes as
 * PL_VA_<address> so that 1.6 and 2.1 map them with this file's other addresses. */
#define PL_VA_00E0A7E4 0x00E0A7E4   /* float 1 */
#define PL_VA_00E0AB70 0x00E0AB70   /* float 0.5 */
#define PL_VA_00E0BE10 0x00E0BE10   /* float 0 (PN_F_ZERO) */
#define PL_VA_00E7FF48 0x00E7FF48   /* float 16384: the colour codec's weight scale */
#define PL_VA_00E87914 0x00E87914   /* float 0.01: this+0xC4's scale in the emit's depth */
#define PL_VA_00E87918 0x00E87918   /* float 256/pi: radians to steps of the sine table */
#define PL_VA_00F78BD4 0x00F78BD4   /* float[8]: the corners' jitter */
#define PL_VA_010C3A58 0x010C3A58   /* float[0x281]: the sine table (filled at run time) */
#define PL_VA_010C3A5C 0x010C3A5C   /* its next entry (the interpolation) */
#define PL_VA_010C3C58 0x010C3C58   /* a quarter turn on: the cosines */
#define PL_VA_010C3C5C 0x010C3C5C
#define PL_VA_010C4C68 0x010C4C68   /* PN_POSITIONS */

/* the converted production bodies keep their x87-model no-ops (fstp st(0), unused shadows and labels) */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-value"
#pragma clang diagnostic ignored "-Wself-assign"
#pragma clang diagnostic ignored "-Wunused-but-set-variable"
#pragma clang diagnostic ignored "-Wunused-variable"
#pragma clang diagnostic ignored "-Wunused-label"
#include "particle_leaves.inc"
#pragma clang diagnostic pop

/* A guest call as RECOMP_CALL_P / RECOMP_ICALL_P(.., 0x17, 0x17, 0, ..) makes it: the arguments are on the
 * guest stack at r->esp (the original's pushes), the return slot below them, EAX ECX EDX ESP published and
 * reloaded. */
static inline void pn_call(void (*fn)(void), pl_regs *r)
{
    r->esp -= 4u;
    st32(r->esp, RECOMP_RETADDR);
    g_eax = r->eax; g_ecx = r->ecx; g_edx = r->edx; g_esp = r->esp;
    fn();
    r->eax = g_eax; r->ecx = g_ecx; r->edx = g_edx; r->esp = g_esp;
}
static inline void pn_icall(uint32_t target, pl_regs *r) { pn_call(void_resolve(target), r); }
static inline void pn_push(pl_regs *r, uint32_t value) { r->esp -= 4u; st32(r->esp, value); }

/* cdq-free signed division by 12 (vector<12 bytes>::size): imul 0x2AAAAAAB; sar edx, 1; shr; add.
 * EAX the quotient, EDX the shifted high half, as the original leaves them. */
static inline void pn_div12(uint32_t bytes, uint32_t *quotient, uint32_t *high)
{
    const int64_t product = (int64_t)(int32_t)0x2AAAAAABu * (int32_t)bytes;
    const uint32_t hi = (uint32_t)((int32_t)(uint32_t)(product >> 32) >> 1);
    *high = hi;
    *quotient = (hi >> 31) + hi;
}

/* The static vectors' construction on the first call: bit, the three dwords, the atexit registration. */
static void pn_construct(uint32_t bit, uint32_t vector, uint32_t destructor, uint32_t esp0, pl_regs *r)
{
    st32(PN_INIT_BITS, ld32(PN_INIT_BITS) | bit);
    r->esp = esp0;
    pn_push(r, destructor);
    st32(vector, 0);
    st32(vector + 4u, 0);
    st32(vector + 8u, 0);
    pn_call(sub_00D11A46, r);
    r->esp += 4u;
}

/* The state of one call: the original's frame slots that live across the loops, in host locals. */
typedef struct pn_call_state {
    uint32_t self, esp0, a2, cam, buffer, count;
    float v150;                 /* [esp+0xA8]: buffer time scale * this+0x2C */
    int wrap;                   /* [esp+0x17] */
    uint32_t ox, oy;            /* [esp+0x78], [esp+0x7C]: the wrap origin */
} pn_call_state;

/* Loop 1 (0x00BF54A0..0x00BF5683) over the particles i..count - 1, `visible` of the ones before them shown: the
 * live particles' positions. Returns the visible count ([esp+0x20]). */
static __attribute__((noinline)) uint32_t pn_positions(const pn_call_state *s, uint32_t inst, uint32_t inst_off,
    uint32_t hidden, int32_t i, int32_t count, uint32_t visible)
{
    /* the call's state in locals: pointers into it may be the guest stores' aliases as far as the compiler
     * knows, so every s->.. would be loaded again after each store */
    const uint32_t self = s->self, esp0 = s->esp0, buffer = s->buffer, ox = s->ox, oy = s->oy;
    const int wrap = s->wrap;
    const float v150 = s->v150;
    uint32_t rec_off = 0x22u * (uint32_t)i, pos_off = 12u * visible;
    pn_be be;
    pn_be_in(&be);
    do {
        const uint32_t rec = ld32(buffer + 0x20u) + rec_off;
        const int32_t birth = (int16_t)ld16(rec);
        fp_push((double)birth);
        const float birth_f = fp_f32(fp_pop());                                       /* fild; fstp [esp+0x1C] */
        int show = 0;
        if (!(x87_ah(x87_compare((double)ldf(inst), (double)birth_f)) & 0x01u)) {     /* fcomp; test ah, 1; jne */
            const int32_t death = (int16_t)ld16(rec + 2u);
            if (!(x87_ah(x87_compare((double)death, (double)ldf(inst))) & 0x41u)) {   /* test ah, 0x41; jne */
                const uint8_t flag = ld8(inst + 4u);
                int pass = 1;
                if (!flag && parity_even(x87_ah(x87_compare((double)birth_f, (double)v150)) & 0x41u))
                    pass = 0;                                                         /* jp */
                if (pass) {
                    if (!parity_even(x87_ah(x87_compare((double)ldf(self + 0x5Cu), (double)ldf(PN_F_ZERO))) & 0x05u))
                        show = 1;                                                     /* jnp: below 0 */
                    else if (!flag)
                        show = 1;
                    else
                        show = !parity_even(x87_ah(x87_compare((double)birth_f, (double)ldf(self + 0x5Cu))) & 0x05u);
                }
            }
        }
        if (show) {
            /* 0x00BF5FC0 (position curve, record+4) at the instance's time into [esp+0x64] */
            const uint32_t time = ld32(ld32(self + 0xA4u) + inst_off);
            st32(esp0 - 4u, esp0 + 0x64u);
            st32(esp0 - 8u, time);
            st32(esp0 - 12u, RECOMP_RETADDR);
            pl_regs p = {time, rec + 4u, inst_off, esp0 - 12u, &be};
            pl_00BF5FC0(&p);
            uint32_t edx = p.edx;
            if (wrap) {
                /* the position wrapped into the cell around the origin: k = round((origin - p) / cell) */
                double v = (double)f32(ox);
                const uint32_t wx = ld32(self + 0xB8u);
                v = fp_pc(v - (double)ldf(esp0 + 0x64u));
                const uint32_t wy = ld32(self + 0xBCu);
                edx = wy;
                v = fp_pc(v / (double)f32(wx));
                /* fstp; fld; fistp. lift32_fist_status is what the lifted body
                 * leaves in void_fpu_cmp; fp_to_int does not. */
                fp_push((double)fp_f32(v));
                int32_t k = (int32_t)lift32_fist_status(_st[0], g_st_i64[0], 32, g_fpu_cw, 0);
                (void)fp_pop();
                v = fp_pc((double)k * (double)f32(wx));
                v = fp_pc(v + (double)ldf(esp0 + 0x64u));
                stf(esp0 + 0x64u, fp_f32(v));
                v = (double)f32(oy);
                v = fp_pc(v - (double)ldf(esp0 + 0x68u));
                v = fp_pc(v / (double)f32(wy));
                fp_push((double)fp_f32(v));
                k = (int32_t)lift32_fist_status(_st[0], g_st_i64[0], 32, g_fpu_cw, 0);
                (void)fp_pop();
                v = fp_pc((double)k * (double)f32(wy));
                v = fp_pc(v + (double)ldf(esp0 + 0x68u));
                stf(esp0 + 0x68u, fp_f32(v));
            }
            /* 0x00465940: this+0x64 (3x4) times [esp+0x64], in place */
            st32(esp0 - 4u, esp0 + 0x64u);
            st32(esp0 - 8u, esp0 + 0x64u);
            st32(esp0 - 12u, RECOMP_RETADDR);
            pl_regs m = {esp0 + 0x64u, self + 0x64u, edx, esp0 - 12u, &be};
            pl_00465940(&m);
            const uint32_t to = pos_off + ld32(PN_POSITIONS);
            ++visible;
            st32(to, ld32(esp0 + 0x64u));
            st32(to + 4u, ld32(esp0 + 0x68u));
            const uint32_t z = ld32(esp0 + 0x6Cu);
            pos_off += 12u;
            st32(to + 8u, z);
            st8(hidden + (uint32_t)i, 0);
        } else {
            st8(hidden + (uint32_t)i, 1);
        }
        rec_off += 0x22u;
        ++i;
        pn_edge_l(&be, esp0);
    } while (i < count);
    pn_be_out(&be);
    return visible;
}

/* The positions vector's end set to `n` elements (0x00BF5694.., 0x00BF579A..): a shrink stores the end, a
 * grow (or the same size) calls 0x00469130. The two sites' shrink branches leave different EAX/ECX/EDX
 * (`after_sort`: the second, after the sorter's compaction). */
static void pn_resize_positions(uint32_t n, uint32_t esp0, pl_regs *r, int after_sort)
{
    const uint32_t end = ld32(PN_POSITIONS + 4u), begin = ld32(PN_POSITIONS);
    uint32_t size, high;
    pn_div12(end - begin, &size, &high);
    if ((int32_t)n < (int32_t)size) {
        if (after_sort) {               /* lea eax, [ecx+ecx*2]; lea ecx, [edi+eax*4] */
            r->eax = n * 3u;
            r->ecx = begin + r->eax * 4u;
            r->edx = high;
            st32(PN_POSITIONS + 4u, r->ecx);
        } else {                        /* lea edx, [ecx+ecx*2]; lea eax, [edi+edx*4] */
            r->ecx = n;
            r->edx = n * 3u;
            r->eax = begin + r->edx * 4u;
            st32(PN_POSITIONS + 4u, r->eax);
        }
        return;
    }
    r->esp = esp0;
    pn_push(r, n - size);
    pn_push(r, end);
    r->eax = size;
    r->ecx = PN_POSITIONS;
    r->edx = high;
    pn_call(sub_00469130, r);
}

/* Loop 2 (0x00BF58E0..0x00BF5D43) over the particles i..count - 1, `slot` the last visible one before them (-1:
 * none): colour, rotation, size and frame of every visible particle, the four corners and the emit. Returns the
 * last visible one. */
static __attribute__((noinline)) uint32_t pn_emit(const pn_call_state *s, uint32_t inst_off, uint32_t hidden,
    uint32_t depth, uint32_t mask, pl_regs *r, int32_t i, int32_t count, uint32_t slot)
{
    /* the call's state in locals (see pn_positions) */
    const uint32_t self = s->self, esp0 = s->esp0, buffer = s->buffer, cam = s->cam;
    uint32_t rec_off = 0x22u * (uint32_t)i, pos_off = 12u * (slot + 1u);
    st32(esp0 + 0x34u, pos_off);                 /* the position offset the billboard block reads */
    pn_be be;
    pn_be_in(&be);
    do {
        const uint32_t rec = ld32(buffer + 0x20u) + rec_off;
        if (!ld8(hidden + (uint32_t)i)) {
            const uint32_t inst = ld32(self + 0xA4u) + inst_off;
            pos_off += 12u;
            st32(esp0 + 0x34u, pos_off);
            ++slot;
            double w = (double)ldf(depth + (slot & mask) * 4u);
            uint32_t time = ld32(inst);
            w = fp_pc(w * (double)ldf(self + 0xC0u));
            /* 0x00BF5E30: the colour curve (record+0x16), weighted by the depth, into [esp+0x58] */
            st32(esp0 - 4u, esp0 + 0x58u);
            stf(esp0 - 8u, fp_f32(w));
            st32(esp0 - 12u, time);
            st32(esp0 - 16u, RECOMP_RETADDR);
            pl_regs c = {time, rec + 0x16u, depth, esp0 - 16u, &be};
            pl_00BF5E30(&c);
            if (ld32(esp0 + 0x58u) & 0xF8F8F8F8u) {
                /* 0x00BF60E0: the rotation (record+0xA) into [esp+0xC8] */
                time = ld32(inst);
                st32(esp0 - 4u, esp0 + 0xC8u);
                st32(esp0 - 8u, time);
                st32(esp0 - 12u, RECOMP_RETADDR);
                c.ecx = rec + 0xAu; c.edx = time; c.esp = esp0 - 12u;
                pl_00BF60E0(&c);
                /* 0x00BF61D0: the size (record+0x10) into [esp+0x94] */
                time = ld32(inst);
                st32(esp0 - 4u, esp0 + 0x94u);
                st32(esp0 - 8u, time);
                st32(esp0 - 12u, RECOMP_RETADDR);
                c.eax = esp0 + 0x94u; c.ecx = rec + 0x10u; c.esp = esp0 - 12u;
                pl_00BF61D0(&c);
                /* 0x00BF5F30: the frame (record+0x1C) into the word at [esp+0x70] */
                time = ld32(inst);
                st32(esp0 - 4u, esp0 + 0x70u);
                st32(esp0 - 8u, time);
                st32(esp0 - 12u, RECOMP_RETADDR);
                c.eax = time; c.ecx = rec + 0x1Cu; c.edx = esp0 + 0x70u; c.esp = esp0 - 12u;
                pl_00BF5F30(&c);
                const uint32_t frames = (uint32_t)((int32_t)(ld32(self + 0x18u) - ld32(self + 0x14u)) >> 2);
                const uint32_t frame = (uint32_t)(int32_t)(int16_t)ld16(esp0 + 0x70u);
                if (frame < frames) {
                    pl_regs8 g = {c.eax, frames, frame, self, esp0, cam, inst, (uint32_t)i};
                    pl_corners(&g, be.chop);
                    /* push edx (the corners); call [eax+4]: the renderer's slot 1 */
                    r->eax = g.eax;
                    r->ecx = g.ecx;
                    r->esp = g.esp;
                    r->edx = esp0 + 0xD4u;
                    pn_push(r, r->edx);
                    pn_be_out(&be);
                    pn_icall(ld32(r->eax + 4u), r);
                    pn_be_in(&be);
                }
            }
        }
        rec_off += 0x22u;
        ++i;
        pn_edge_l(&be, esp0);
    } while (i < count);
    pn_be_out(&be);
    return slot;
}

/* ------------------------------------------------- the short loops (2026-12-22)
 * Loops 1 and 2 again, for the control word the game runs with (pn_chops): the same x87 operations in the same
 * order, each a double operation chopped to 24 bits (pv_c) and each float slot a conversion and back (pv_s), but
 * without the register model, the frame slots and the published registers of the converted bodies: nothing
 * between two guest calls or hand-overs can see them. Main menu (tablet, 2026-12-22): 27000 records a frame are
 * looked at, 3650 of them live.
 *   - the four compares that hide a record are two integer limits per round (birth and death are int16), tested
 *     for four records at a time once one is hidden;
 *   - the integer key of the binary searches is computed once per time;
 *   - the two-lane operations (clang vectors: the same source on ARM64 and in the x64 test) hold independent
 *     operations of the original; no operation is fused, dropped or reordered against one it feeds.
 * A particle takes the short way only if no hand-over can fall into it (pn_room); the others, and the last
 * record of loop 1 (its compares leave void_fpu_cmp), run in the loops above, one at a time. What a guest call
 * or a hand-over may change is read again after it. Loop 1 reads the effect, the instance and the vectors once
 * per round, which needs the vectors it writes apart from them (pn_positions_apart; else the loop above).
 * <data>/particle-build-original = 1: the loops above for everything (build b16's path). */
typedef double pv_d2 __attribute__((vector_size(16)));
typedef uint64_t pv_u2 __attribute__((vector_size(16)));
typedef float pv_f2 __attribute__((vector_size(8)));
typedef float pv_f4 __attribute__((vector_size(16)));
typedef uint8_t pv_b8 __attribute__((vector_size(8)));
typedef uint16_t pv_h4 __attribute__((vector_size(8)));
typedef int16_t pv_sh4 __attribute__((vector_size(8)));
typedef int32_t pv_s4 __attribute__((vector_size(16)));
typedef uint32_t pv_u4 __attribute__((vector_size(16)));
typedef int16_t pv_sh8 __attribute__((vector_size(16)));
#define PV_INLINE static inline __attribute__((always_inline))

PV_INLINE double pv_c(double v) { return fp_bits_and(v, GS_CHOP_MASK); }
PV_INLINE pv_d2 pv_c2(pv_d2 v) { return (pv_d2)((pv_u2)v & (pv_u2){GS_CHOP_MASK, GS_CHOP_MASK}); }
/* a chopped value through a float slot: another value only outside a float's normal range */
PV_INLINE double pv_s(double v) { return (double)(float)v; }
PV_INLINE pv_d2 pv_s2(pv_d2 v) { return __builtin_convertvector(__builtin_convertvector(v, pv_f2), pv_d2); }
PV_INLINE pv_d2 pv_all(double v) { return (pv_d2){v, v}; }
PV_INLINE const uint8_t *pn_at(uint32_t va) { return (const uint8_t *)GPTR(va); }
PV_INLINE int32_t pv_i16(const uint8_t *p) { int16_t v; memcpy(&v, p, 2); return v; }
PV_INLINE uint32_t pv_u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
PV_INLINE double pv_f(const uint8_t *p) { float v; memcpy(&v, p, 4); return (double)v; }
PV_INLINE pv_d2 pv_f2d(const uint8_t *p) { pv_f2 v; memcpy(&v, p, 8); return __builtin_convertvector(v, pv_d2); }

/* fistp dword of a float slot with the rounding field 3: chopped, the integer indefinite outside int32 */
PV_INLINE int32_t pv_fist(double v)
{
    return v >= -2147483648.0 && v < 2147483648.0 ? (int32_t)v : INT32_MIN;
}
/* the samplers' search key: the low word of the time less a half */
PV_INLINE int32_t pn_time_key(double time) { return (int16_t)(uint32_t)pv_fist(pv_s(pv_c(time - 0.5))); }

/* The most back edges one particle can take: a search of 32767 keys has 15 steps. */
enum { PN_EDGES_1 = 16, PN_EDGES_2 = 4 * 15 + 1, PN_ROUND = 256 };

/* How many back edges are certain to pass before a hand-over (0: also when the counter was poked). */
PV_INLINE uint32_t pn_room(const pn_be *b)
{
    if (__atomic_load_n(&g_backedges, __ATOMIC_RELAXED) != b->seen) return 0;
    if (!__atomic_load_n(&recomp_yield_hook, __ATOMIC_RELAXED)) return UINT32_MAX;
    return b->n < RECOMP_YIELD_EVERY ? RECOMP_YIELD_EVERY - 1u - b->n : 0;
}

/* The keys around `key` (stride bytes each, an int16 time first): the original's binary search. */
typedef struct { const uint8_t *lo, *hi; uint32_t steps; } pn_span;
PV_INLINE pn_span pn_search(const uint8_t *keys, int32_t count, int32_t stride, int32_t key)
{
    int32_t lo = 0, hi = count - 1;
    uint32_t steps = 0;
    while (hi - lo > 1) {
        const int32_t mid = (int32_t)((uint32_t)(hi + lo) >> 1);
        const int above = pv_i16(keys + (intptr_t)mid * stride) > key;
        /* branches, not selects: a wrong guess costs less than waiting for every key (measured) */
        if (above) { hi = mid; __asm__("/* above */" : "+r"(hi)); }     /* two texts: one would be merged */
        else { lo = mid; __asm__("/* below */" : "+r"(lo)); }
        ++steps;
    }
    return (pn_span){keys + (intptr_t)lo * stride, keys + (intptr_t)hi * stride, steps};
}
/* (time - t0) / (t1 - t0), not clamped yet; and the clamp: above 1, else below 0 (a NaN stays) */
PV_INLINE double pn_fraction(const pn_span *k, double time)
{
    const int32_t t0 = pv_i16(k->lo), t1 = pv_i16(k->hi);
    return pv_c(pv_c(time - (double)t0) / (double)(t1 - t0));
}
PV_INLINE double pn_clamp(double test, double v)
{
    v = test < 0.0 ? 0.0 : v;
    return test > 1.0 ? 1.0 : v;
}

/* the constants of the converted bodies this section has as immediates */
static int pn_constants(void)
{
    return ld32(PL_VA_00E0A7E4) == 0x3F800000u && ld32(PL_VA_00E0AB70) == 0x3F000000u && ld32(PL_VA_00E0BE10) == 0 &&
           ld32(PL_VA_00E7FF48) == 0x46800000u && ld32(PL_VA_00E87914) == 0x3C23D70Au && ld32(PL_VA_00E87918) == 0x42A2F983u;
}
#define PN_K_SCALE 16384.0                          /* 0x00E7FF48 */
#define PN_K_BIAS ((double)0x1.47ae14p-7f)          /* 0x00E87914: float 0.01 */
#define PN_K_TURN ((double)0x1.45f306p+6f)          /* 0x00E87918: float 256/pi */

static int pn_short(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    return !void_native_mode_get(&cache, "particle-build-original",
                                 "[particle-build] original=%d (cached for this process)");
}

/* Loop 1 writes the hidden flags and the positions: neither may lie on what a round reads once, nor the flags on
 * the records (four of them are read before the first one's flag is written). */
PV_INLINE int pn_apart(uint32_t a, uint64_t a_bytes, uint32_t b, uint64_t b_bytes)
{
    return (uint64_t)a + a_bytes <= b || (uint64_t)b + b_bytes <= a;
}
static int pn_positions_apart(const pn_call_state *s, uint32_t inst, uint32_t hidden)
{
    const uint32_t to = ld32(PN_POSITIONS), n = s->count;
    const struct { uint32_t va, bytes; } reads[] = {
        {s->self, 0xC8u}, {inst, 12u}, {s->buffer, 0x24u}, {PN_KEEP, PN_INIT_BITS + 4u - PN_KEEP},
        {s->esp0 - 0x40u, 0x150u},
    };
    if (!pn_apart(hidden, n, ld32(s->buffer + 0x20u), 0x22ull * n)) return 0;
    for (unsigned k = 0; k < sizeof reads / sizeof reads[0]; k++)
        if (!pn_apart(hidden, n, reads[k].va, reads[k].bytes) || !pn_apart(to, 12ull * n, reads[k].va, reads[k].bytes))
            return 0;
    return 1;
}

/* the largest int16 not above v and not below: limits of an int16 compared with a float (a NaN: none) */
PV_INLINE int32_t pn_at_most(double v)     /* x <= v  <=>  x <= the result */
{
    return !(v >= -32768.0) ? -32769 : v >= 32767.0 ? 32767 : (int32_t)__builtin_floor(v);
}
PV_INLINE int32_t pn_below(double v)       /* x < v  <=>  x <= the result */
{
    return !(v > -32768.0) ? -32769 : v > 32767.0 ? 32767 : (int32_t)__builtin_ceil(v) - 1;
}

/* born after birth_max or dead before death_min (one test: which of the two it is follows no pattern) */
PV_INLINE int pn_hidden(const uint8_t *rec, int32_t birth_max, int32_t death_min)
{
    return ((birth_max - pv_i16(rec)) | (pv_i16(rec + 2) - death_min)) < 0;
}

static uint32_t pn_positions_short(const pn_call_state *s, uint32_t inst, uint32_t inst_off, uint32_t hidden)
{
    const uint32_t self = s->self, buffer = s->buffer;
    const int32_t last = (int32_t)s->count - 1;
    uint32_t visible = 0;
    int32_t i = 0;
    pn_be be;
    pn_be_in(&be);
    while (i < last) {
        if (__builtin_expect(!be.chop || pn_room(&be) < PN_EDGES_1, 0)) {
            pn_be_out(&be);
            visible = pn_positions(s, inst, inst_off, hidden, i, i + 1, visible);
            ++i;
            pn_be_in(&be);
            continue;
        }
        /* a round: read what a hand-over may have changed */
        const double when = (double)ldf(inst);
        int32_t birth_max = pn_at_most(when);
        const int32_t death_min = pn_at_most(when) + 1;       /* death > time */
        if (!ld8(inst + 4u)) {
            const int32_t limit = pn_at_most((double)s->v150);
            if (limit < birth_max) birth_max = limit;
        } else if (!(ldf(self + 0x5Cu) < 0.0f)) {
            const int32_t limit = pn_below((double)ldf(self + 0x5Cu));
            if (limit < birth_max) birth_max = limit;
        }
        /* the same limits on the int16 pairs of four records; a limit outside int16 hides every record */
        const int fours = birth_max >= -32768 && death_min <= 32767;
        const pv_sh8 most = (pv_sh8)((pv_u4){1, 1, 1, 1} * ((uint32_t)(uint16_t)birth_max | 0x7FFF0000u));
        const pv_sh8 least = (pv_sh8)((pv_u4){1, 1, 1, 1} * ((uint32_t)death_min << 16 | 0x8000u));
        const double time = (double)ldf(ld32(self + 0xA4u) + inst_off);
        const int32_t key = pn_time_key(time);
        const uint8_t *const matrix = pn_at(self + 0x64u);
        const pv_d2 m01 = pv_f2d(matrix), m23 = pv_f2d(matrix + 8);
        const pv_d2 m45 = pv_f2d(matrix + 16), m67 = pv_f2d(matrix + 24);
        const pv_d2 m89 = pv_f2d(matrix + 32), mAB = pv_f2d(matrix + 40);
        const pv_d2 row_x = __builtin_shufflevector(m45, m89, 0, 2), row_y = __builtin_shufflevector(m45, m89, 1, 3);
        const pv_d2 row_z = __builtin_shufflevector(m67, mAB, 0, 2), row_t = __builtin_shufflevector(m67, mAB, 1, 3);
        uint8_t *const hide = (uint8_t *)GPTR(hidden);
        uint8_t *to = (uint8_t *)GPTR(ld32(PN_POSITIONS) + 12u * visible);
        const uint8_t *rec = pn_at(ld32(buffer + 0x20u) + 0x22u * (uint32_t)i);
        for (;;) {
            /* the hidden ones up to the next visible one: one back edge each */
            const uint32_t room = pn_room(&be);
            if (__builtin_expect(room < PN_EDGES_1, 0)) break;
            uint32_t run = (uint32_t)(last - i);
            if (run > PN_ROUND) run = PN_ROUND;
            if (run > room - PN_EDGES_1 + 1u) run = room - PN_EDGES_1 + 1u;
            const int32_t from = i, stop = i + (int32_t)run;
            if (pn_hidden(rec, birth_max, death_min)) {
                hide[i++] = 1;
                rec += 0x22;
                while (fours && stop - i >= 4) {
                    const pv_sh8 v = (pv_sh8)(pv_u4){pv_u32(rec), pv_u32(rec + 0x22), pv_u32(rec + 0x44), pv_u32(rec + 0x66)};
                    if (!__builtin_reduce_min((pv_u4)((v > most) | (v < least)))) break;       /* one is visible */
                    memset(hide + i, 1, 4);
                    i += 4;
                    rec += 4 * 0x22;
                }
                while (i < stop && pn_hidden(rec, birth_max, death_min)) {
                    hide[i++] = 1;
                    rec += 0x22;
                }
            }
            be.n += (uint32_t)(i - from);
            if (i == stop) {
                if (i == last) break;
                continue;
            }
            /* 0x00BF5FC0 with 0x00BF5DB0: the position */
            const int32_t count = pv_i16(rec + 4);
            const uint8_t *const keys = pn_at(pv_u32(rec + 6));
            double x;
            pv_d2 yz;
            if (count == 1) {
                x = pv_f(keys + 2);
                yz = pv_f2d(keys + 6);
            } else {
                const pn_span k = pn_search(keys, count, 14, key);
                be.n += k.steps;
                const double f = pn_fraction(&k, time);
                const double w1 = pn_clamp(f, pv_s(f)), w0 = pv_c(1.0 - w1);
                const pv_d2 a = pv_c2(pv_f2d(k.hi + 6) * pv_all(w1));
                const pv_d2 b = pv_s2(pv_c2(pv_f2d(k.lo + 6) * pv_all(w0)));
                x = pv_s(pv_c(pv_c(w0 * pv_f(k.lo + 2)) + pv_c(w1 * pv_f(k.hi + 2))));
                yz = pv_s2(pv_c2(b + __builtin_shufflevector(a, pv_s2(a), 0, 3)));
            }
            /* 0x00465940 */
            double tx = pv_c(pv_c(m23[0] * yz[1]) + pv_c(m01[1] * yz[0]));
            tx = pv_c(pv_c(tx + pv_c(m01[0] * x)) + m23[1]);
            pv_d2 t = pv_c2(pv_c2(row_z * pv_all(yz[1])) + pv_c2(row_x * pv_all(x)));
            t = pv_c2(pv_c2(t + pv_c2(row_y * pv_all(yz[0]))) + row_t);
            const float out_x = (float)tx;
            const pv_f2 out = __builtin_convertvector(t, pv_f2);
            memcpy(to, &out_x, 4);
            memcpy(to + 4, &out, 8);
            to += 12;
            ++visible;
            hide[i] = 0;
            rec += 0x22;
            ++be.n;
            if (++i == last) break;
        }
    }
    pn_be_out(&be);
    return pn_positions(s, inst, inst_off, hidden, last, last + 1, visible);
}

/* pmulhw of the codec's words: the high half of the signed product */
PV_INLINE pv_h4 pv_mulhi(pv_h4 a, int32_t weight)
{
    const pv_s4 p = __builtin_convertvector((pv_sh4)a, pv_s4) * (pv_s4){(int16_t)weight, (int16_t)weight, (int16_t)weight, (int16_t)weight};
    return (pv_h4)__builtin_convertvector(p >> 16, pv_sh4);
}
PV_INLINE pv_h4 pv_unpack(uint32_t colour)      /* punpcklbw x, x; psrlw 2 */
{
    const pv_b8 v = (pv_b8)(uint64_t)colour;
    return (pv_h4)__builtin_shufflevector(v, v, 0, 0, 1, 1, 2, 2, 3, 3) >> 2;
}
PV_INLINE uint32_t pv_pack(pv_h4 v)             /* psrlw 4; packuswb: 0..0xFFF, so only the upper limit counts */
{
    v = v >> 4;
    const pv_h4 top = {255, 255, 255, 255};
    v = __builtin_elementwise_min(v, top);
    const pv_b8 b = (pv_b8)v;
    return (uint32_t)(uint64_t)__builtin_shufflevector(b, b, 0, 2, 4, 6, 0, 2, 4, 6);
}
PV_INLINE uint64_t pv_words(int32_t weight) { return (uint64_t)(uint16_t)weight * 0x0001000100010001ull; }

/* The four corners (0x00BF59AC..0x00BF5D24) into the frame at `out`; returns the emit's depth. */
PV_INLINE float pn_corners_short(const uint8_t *effect, const uint8_t *cam, const uint8_t *position, uint32_t i,
                                 uint32_t index, double rotation, pv_d2 size, uint8_t *out)
{
    /* the rotation in steps of the sine table, interpolated */
    const double a = pv_c(rotation * PN_K_TURN);
    const int32_t step = pv_fist(pv_s(pv_c(a - 0.5)));
    const double rest = pv_c(pv_s(a) - (double)step);
    const uint32_t entry = 4u * (((uint32_t)step & 0x1FFu) + 0x80u);
    const pv_d2 sine = pv_f2d(pn_at(PL_VA_010C3A58 + entry)), cosine = pv_f2d(pn_at(PL_VA_010C3C58 + entry));
    const pv_d2 t0 = __builtin_shufflevector(sine, cosine, 0, 2), t1 = __builtin_shufflevector(sine, cosine, 1, 3);
    const pv_d2 turn = pv_c2(pv_c2(pv_c2(t1 - t0) * pv_all(rest)) + t0);
    const pv_d2 sc = __builtin_shufflevector(turn, pv_s2(turn), 0, 3);     /* sin (kept), cos (a float slot) */
    /* the half sizes and the centre's offset */
    const double half = pv_s(pv_c(pv_f(effect + 0x30) * 0.5));
    const pv_d2 h = pv_c2(size * pv_all(half));
    const pv_d2 half_size = __builtin_shufflevector(h, pv_s2(h), 0, 3);
    const pv_d2 uv = -pv_c2(half_size * pv_f2d(effect + 0x24));
    const pv_d2 us = pv_c2(uv * pv_all(sc[0])), uc = pv_c2(uv * pv_all(sc[1]));
    const pv_d2 p = __builtin_shufflevector(uc, us, 0, 2), q = __builtin_shufflevector(us, uc, 1, 3);
    const pv_d2 centre = pv_s2(pv_c2(__builtin_shufflevector(p - q, p + q, 0, 3)));
    /* the two half axes */
    const pv_d2 g = pv_s2(pv_c2(__builtin_shufflevector(sc, sc, 1, 0) * pv_all(half_size[0])));
    const pv_d2 e0 = pv_c2(sc * pv_all(half_size[1]));
    const pv_d2 e = (pv_d2)((pv_u2)e0 ^ (pv_u2){0x8000000000000000ull, 0});
    const double reach = pv_s(pv_c(pv_c(__builtin_fabs(size[1]) + __builtin_fabs(size[0])) * half));
    const pv_d2 eg = pv_c2(e + g);
    const pv_d2 c0 = pv_c2(centre - eg), c1 = pv_c2(pv_c2(g - e) + centre), c2 = pv_c2(eg + centre);
    const pv_d2 c3k = pv_c2(pv_c2(e - g) + centre), c3 = __builtin_shufflevector(pv_s2(c3k), c3k, 0, 3);
    /* the depth jitter of the corners */
    const uint32_t odd = i | 1u, j0 = (i * i + index) & 7u, j1 = (j0 + odd) & 7u, j2 = (j1 + odd) & 7u, j3 = (odd + j2) & 7u;
    const uint8_t *const jitter = pn_at(PL_VA_00F78BD4);
    const pv_d2 z01 = pv_c2((pv_d2){pv_f(jitter + 4u * j0), pv_f(jitter + 4u * j1)} * pv_all(reach));
    const pv_d2 z23 = pv_c2((pv_d2){pv_f(jitter + 4u * j2), pv_f(jitter + 4u * j3)} * pv_all(reach));
    const pv_d2 a01 = __builtin_shufflevector(c0, c1, 0, 2), b01 = __builtin_shufflevector(c0, c1, 1, 3);
    const pv_d2 a23 = __builtin_shufflevector(c2, c3, 0, 2), b23 = __builtin_shufflevector(c2, c3, 1, 3);
    /* the camera's axes and the position */
    const pv_d2 m01 = pv_f2d(cam), m23 = pv_f2d(cam + 8), m45 = pv_f2d(cam + 16), m67 = pv_f2d(cam + 24);
    const double m8 = pv_f(cam + 32);
    const pv_d2 pxy = pv_f2d(position);
    const double pz = pv_f(position + 8);
#define PN_X(a, b, z) pv_c2(pv_c2(pv_c2(pv_c2((z) * pv_all(m67[0])) + pv_c2((a) * pv_all(m01[0]))) + pv_c2((b) * pv_all(m23[1]))) + pv_all(pxy[0]))
#define PN_Y(a, b, z) pv_c2(pv_c2(pv_c2(pv_c2((z) * pv_all(m67[1])) + pv_c2((b) * pv_all(m45[0]))) + pv_c2((a) * pv_all(m01[1]))) + pv_all(pxy[1]))
#define PN_Z(a, b, z) pv_c2(pv_c2(pv_c2(pv_c2((a) * pv_all(m23[0])) + pv_c2((z) * pv_all(m8))) + pv_c2((b) * pv_all(m45[1]))) + pv_all(pz))
    const pv_f2 x01 = __builtin_convertvector(PN_X(a01, b01, z01), pv_f2), x23 = __builtin_convertvector(PN_X(a23, b23, z23), pv_f2);
    const pv_f2 y01 = __builtin_convertvector(PN_Y(a01, b01, z01), pv_f2), y23 = __builtin_convertvector(PN_Y(a23, b23, z23), pv_f2);
    const pv_f2 z_01 = __builtin_convertvector(PN_Z(a01, b01, z01), pv_f2), z_23 = __builtin_convertvector(PN_Z(a23, b23, z23), pv_f2);
#undef PN_X
#undef PN_Y
#undef PN_Z
    const pv_f2 rows[6] = {
        __builtin_shufflevector(x01, y01, 0, 2), __builtin_shufflevector(z_01, x01, 0, 3), __builtin_shufflevector(y01, z_01, 1, 3),
        __builtin_shufflevector(x23, y23, 0, 2), __builtin_shufflevector(z_23, x23, 0, 3), __builtin_shufflevector(y23, z_23, 1, 3),
    };
    memcpy(out, rows, sizeof rows);
    /* the emit's depth */
    double d = pv_c(pv_c(pz * pv_f(cam + 0x38)) + pv_c(pxy[1] * pv_f(cam + 0x34)));
    d = pv_c(d + pv_c(pxy[0] * pv_f(cam + 0x30)));
    return (float)pv_c(d + pv_c((double)(int32_t)pv_u32(effect + 0xC4) * PN_K_BIAS));
}

static void pn_emit_short(const pn_call_state *s, uint32_t inst_off, uint32_t hidden, uint32_t depth, uint32_t mask,
                          pl_regs *r)
{
    const uint32_t self = s->self, esp0 = s->esp0, buffer = s->buffer, cam = s->cam;
    const int32_t count = (int32_t)s->count;
    const uint32_t index = ld32(esp0 + 0x28u);
    const uint8_t *const hide = pn_at(hidden);
    uint32_t slot = 0xFFFFFFFFu, time_bits = 0;
    int32_t i = 0, key = pn_time_key(0.0);
    int compared = 0;                                /* a sampler's last compare not in void_fpu_cmp yet: */
    double comparand = 0.0;                          /* its operand (against 0) */
    pn_be be;
    pn_be_in(&be);
#define PN_COMPARE_OUT() do { if (compared) void_fpu_cmp = FPU_CMP(comparand, 0.0); compared = 0; } while (0)
    do {
        const uint32_t room = pn_room(&be);
        if (__builtin_expect(!be.chop || room < PN_EDGES_2, 0)) {
            PN_COMPARE_OUT();
            pn_be_out(&be);
            slot = pn_emit(s, inst_off, hidden, depth, mask, r, i, i + 1, slot);
            ++i;
            pn_be_in(&be);
            continue;
        }
        if (hide[i]) {                               /* the hidden ones up to the next visible one */
            uint32_t run = (uint32_t)(count - i);
            if (run > PN_ROUND) run = PN_ROUND;
            if (run > room - PN_EDGES_2 + 1u) run = room - PN_EDGES_2 + 1u;
            const int32_t from = i, stop = i + (int32_t)run;
            ++i;
            while (stop - i >= 8) {
                uint64_t flags;
                memcpy(&flags, hide + i, 8);
                if ((flags - 0x0101010101010101ull) & ~flags & 0x8080808080808080ull) break;   /* a zero byte */
                i += 8;
            }
            while (i < stop && hide[i]) ++i;
            be.n += (uint32_t)(i - from);
            continue;
        }
        const uint8_t *const effect = pn_at(self);
        const uint8_t *const rec = pn_at(ld32(buffer + 0x20u) + 0x22u * (uint32_t)i);
        const uint32_t bits = ld32(ld32(self + 0xA4u) + inst_off);
        const double time = (double)f32(bits);
        if (bits != time_bits) {
            time_bits = bits;
            key = pn_time_key(time);
        }
        ++slot;
        /* 0x00BF5E30 with 0x00B67E50 / 0x00B67DB0: the colour, weighted by the depth */
        const double weight = pv_s(pv_c((double)ldf(depth + (slot & mask) * 4u) * pv_f(effect + 0xC0)));
        const int32_t colours = pv_i16(rec + 0x16);
        const uint8_t *const colour_keys = pn_at(pv_u32(rec + 0x18));
        uint32_t colour;
        if (colours == 1) {
            const int32_t w = pv_fist(pv_s(pv_c(weight * PN_K_SCALE)));
            colour = pv_pack(pv_mulhi(pv_unpack(pv_u32(colour_keys + 2)), w));
            g_mm[3] = pv_words(w);
        } else {
            const pn_span k = pn_search(colour_keys, colours, 6, key);
            be.n += k.steps;
            const double f = pn_fraction(&k, time);
            compared = 1;
            comparand = f;
            const double w1 = pv_s(pv_c(pn_clamp(f, f) * weight)), w0 = pv_s(pv_c(weight - w1));
            const pv_d2 scaled = pv_s2(pv_c2((pv_d2){w0, pv_c(w0 + w1)} * pv_all(PN_K_SCALE)));
            const int32_t first = pv_fist(scaled[0]), second = (int32_t)((uint32_t)pv_fist(scaled[1]) - (uint32_t)first);
            const pv_h4 other = pv_mulhi(pv_unpack(pv_u32(k.hi + 2)), second);
            colour = pv_pack(pv_mulhi(pv_unpack(pv_u32(k.lo + 2)), first) + other);
            g_mm[1] = (uint64_t)other;
            g_mm[3] = pv_words(first);
            g_mm[4] = pv_words(second);
        }
        g_mm[0] = (uint64_t)colour << 32 | colour;
        if (!(colour & 0xF8F8F8F8u)) {
            ++i;
            ++be.n;
            continue;
        }
        /* 0x00BF60E0: the rotation */
        const int32_t rotations = pv_i16(rec + 0xA);
        const uint8_t *const rotation_keys = pn_at(pv_u32(rec + 0xC));
        double rotation;
        if (rotations == 1) {
            rotation = pv_f(rotation_keys + 2);
        } else {
            const pn_span k = pn_search(rotation_keys, rotations, 6, key);
            be.n += k.steps;
            const double f = pn_fraction(&k, time), w1 = pn_clamp(f, f);
            compared = 1;
            comparand = f;
            rotation = pv_s(pv_c(pv_c(pv_c(1.0 - w1) * pv_f(k.lo + 2)) + pv_c(w1 * pv_f(k.hi + 2))));
        }
        /* 0x00BF61D0: the size */
        const int32_t sizes = pv_i16(rec + 0x10);
        const uint8_t *const size_keys = pn_at(pv_u32(rec + 0x12));
        pv_d2 size;
        if (sizes == 1) {
            size = pv_f2d(size_keys + 2);
        } else {
            const pn_span k = pn_search(size_keys, sizes, 10, key);
            be.n += k.steps;
            const double f = pn_fraction(&k, time), w1 = pn_clamp(f, f);
            compared = 1;
            comparand = f;
            const pv_d2 to = pv_c2(pv_f2d(k.hi + 2) * pv_all(w1)), from = pv_c2(pv_f2d(k.lo + 2) * pv_all(pv_c(1.0 - w1)));
            /* one product of each lane goes through a float slot: width's second, height's first */
            size = pv_s2(pv_c2(__builtin_shufflevector(from, pv_s2(from), 0, 3) + __builtin_shufflevector(to, pv_s2(to), 2, 1)));
        }
        /* 0x00BF5F30: the frame */
        const int32_t frame_count = pv_i16(rec + 0x1C);
        const uint8_t *frame_keys = pn_at(pv_u32(rec + 0x1E));
        if (frame_count != 1) {
            const pn_span k = pn_search(frame_keys, frame_count, 4, key);
            be.n += k.steps;
            frame_keys = k.lo;
        }
        const uint32_t frame = (uint32_t)pv_i16(frame_keys + 2);
        if (frame < (uint32_t)((int32_t)(ld32(self + 0x18u) - ld32(self + 0x14u)) >> 2)) {
            const float away = pn_corners_short(effect, pn_at(cam), pn_at(ld32(PN_POSITIONS) + 12u * slot), (uint32_t)i,
                                                index, rotation, size, (uint8_t *)GPTR(esp0 + 0xD4u));
            /* the renderer's slot 1 (corners, colour, rectangle, depth) */
            const uint32_t renderer = ld32(esp0 + 0x108u);
            stf(esp0 - 4u, away);
            st32(esp0 - 8u, ld32(esp0 + 0xBCu) + (frame << 4));
            st32(esp0 - 12u, colour);
            st32(esp0 - 16u, esp0 + 0xD4u);
            r->eax = ld32(renderer);
            r->ecx = renderer;
            r->edx = esp0 + 0xD4u;
            r->esp = esp0 - 16u;
            PN_COMPARE_OUT();
            pn_be_out(&be);
            pn_icall(ld32(r->eax + 4u), r);
            pn_be_in(&be);
            pn_edge_l(&be, esp0);                    /* may hand over here, as the original does */
        } else {
            ++be.n;
        }
        ++i;
    } while (i < count);
    PN_COMPARE_OUT();
    pn_be_out(&be);
#undef PN_COMPARE_OUT
}

/* 0x00BF4E80 natively. 0: nothing done, run the original. `positions_final` (may be NULL): whether the last
 * instance set the position vector's end (it had a visible particle); otherwise the vector still holds the
 * slots 0x00469130 grew (the check mode compares it only when set). */
static int pn_build(int *positions_final)
{
    const uint32_t E = g_esp, self = g_ecx;
    const uint32_t first = ld32(self + 0xB0u);
    if (!first || (ld32(first + 4u) & 0x80000000u) || ld8(self + 0x34u)) return 0;
    const uint32_t in_ebx = g_ebx, in_esi = g_esi, in_edi = g_edi, in_ebp = g_ebp;
    const uint32_t esp0 = E - 0x104u;            /* after sub esp, 0xF4 and the four pushes */
    int final_positions = 0;
    pl_regs r = {g_eax, self, g_edx, E - 0x100u};

    /* the emitter brought up to the scene's frame */
    uint32_t emitter = first;
    r.eax = ld32(emitter + 0xCu);
    if (r.eax != ld32(PN_FRAME_STAMP)) {
        r.edx = ld32(emitter);
        r.ecx = emitter;
        pn_icall(ld32(r.edx + 0x1Cu), &r);
        if ((uint8_t)r.eax) {
            r.eax = ld32(emitter);
            st32(emitter + 0x10u, ld32(emitter + 0x10u) + 1u);
            r.ecx = emitter;
            pn_icall(ld32(r.eax + 0x20u), &r);
        }
        r.ecx = ld32(PN_FRAME_STAMP);
        st32(emitter + 0xCu, r.ecx);
    }
    emitter = ld32(self + 0xB0u);
    r.edx = emitter;
    r.eax = ld32(emitter + 0x10u);
    st32(self + 0xB4u, r.eax);
    r.eax = ld32(emitter + 0x14u);
    if (!r.eax || (ld32(r.eax + 4u) & 0x80000000u)) {
        r.edx = ld32(emitter);
        r.ecx = emitter;
        pn_icall(ld32(r.edx + 0x20u), &r);
    }
    pn_call_state s;
    s.self = self;
    s.esp0 = esp0;
    s.buffer = ld32(emitter + 0x14u);
    if (!s.buffer) goto done;
    if (ld8(self + 0x34u)) {
        static int warned;
        if (!warned) {
            warned = 1;
            void_log("[particle-native] this+0x34 set by the emitter update at 0x%08X; kept off for this call", self);
        }
    }

    /* the camera block, the frame rectangles (0x00BF5231..0x00BF5282) */
    s.a2 = ld32(E + 4u);
    r.esp = esp0;
    r.ecx = s.a2;
    r.edx = ld32(s.a2);
    pn_icall(ld32(r.edx), &r);
    s.cam = r.eax;
    const int32_t frames = (int32_t)(ld32(self + 0x18u) - ld32(self + 0x14u)) >> 2;
    const uint32_t bytes = (uint32_t)frames << 4;
    pn_push(&r, bytes);
    pn_call(sub_008791F0, &r);
    r.esp += 4u;
    const uint32_t table = r.eax, table_end = bytes + table;
    st32(esp0 + 0xBCu, table);
    st32(esp0 + 0xC4u, table_end);
    st32(esp0 + 0xC0u, frames > 0 ? table_end : table);
    r.eax = self + 0x14u;
    pn_push(&r, r.eax);
    r.esp -= 4u;
    st32(r.esp, RECOMP_RETADDR);
    g_eax = r.eax; g_ecx = r.ecx; g_edx = r.edx; g_esp = r.esp;
    g_edi = esp0 + 0xBCu;                        /* RECOMP_CALL_P(.., 0x97, ..): EDI is the table vector */
    sub_00BF49F0();
    r.eax = g_eax; r.ecx = g_ecx; r.edx = g_edx; r.esp = g_esp;

    /* the wrap cell: this+0xB8 != 0 (or unordered) wraps the positions around the camera's (0x00BF5282) */
    {
        int c = x87_fucompp((double)ldf(self + 0xB8u), (double)ldf(PN_F_ZERO));
        if (!parity_even(x87_ah(c) & 0x44u)) {   /* jnp 0x00BF545C: equal */
            s.wrap = 0;
            s.ox = s.oy = 0;
            pn_edge(esp0);                       /* the jmp back to 0x00BF5302 */
        } else {
            s.wrap = 1;
            s.ox = ld32(s.cam + 0x24u);
            s.oy = ld32(s.cam + 0x28u);
            const uint32_t cz = ld32(s.cam + 0x2Cu);
            r.ecx = s.ox;
            r.edx = s.oy;
            c = x87_fucompp((double)ldf(s.cam + 0x20u), (double)ldf(PN_F_ZERO));
            if (parity_even(x87_ah(c) & 0x44u)) {
                /* 0x00BF52CC..0x00BF52FE: the same fld/fdiv/fld/fmul/fxch/fstp
                 * sequence, including the fstp st(0) that drops the quotient. */
                fp_push((double)f32(cz));
                g_st_i64[0] = 0;
                _st[0] /= (double)ldf(s.cam + 0x20u);
                _st[0] = fp_pc(_st[0]);
                {
                    double _v = _st[0];
                    int64_t _s = g_st_i64[0];
                    fp_push(_v);
                    g_st_i64[0] = _s;
                }
                g_st_i64[0] = 0;
                _st[0] *= (double)ldf(s.cam + 0x18u);
                _st[0] = fp_pc(_st[0]);
                fp_xch(1);
                g_st_i64[0] = 0;
                _st[0] *= (double)ldf(s.cam + 0x1Cu);
                _st[0] = fp_pc(_st[0]);
                const float ty = fp_f32(fp_pop());
                fp_push((double)f32(s.ox));
                g_st_i64[0] = 0;
                _st[0] -= _st[1];
                _st[0] = fp_pc(_st[0]);
                const float ox = fp_f32(fp_pop());
                fp_occupy(0);
                (void)fp_pop();
                fp_push((double)f32(s.oy));
                g_st_i64[0] = 0;
                _st[0] -= (double)ty;
                _st[0] = fp_pc(_st[0]);
                const float oy = fp_f32(fp_pop());
                memcpy(&s.ox, &ox, 4);
                memcpy(&s.oy, &oy, 4);
            }
        }
    }

    /* the static vectors on the first call (0x00BF5302..0x00BF5396) */
    r.eax = 2;
    if (!(ld8(PN_INIT_BITS) & 2u)) {
        r.eax = 0;
        pn_construct(2u, PN_HIDDEN, 0x00E03ED0u, esp0, &r);
    }
    if (!(ld8(PN_INIT_BITS) & 4u)) pn_construct(4u, PN_DEPTHS, 0x00E03E70u, esp0, &r);
    r.eax = 8;
    if (!(ld8(PN_INIT_BITS) & 8u)) pn_construct(8u, PN_POSITIONS, 0x00E03EB0u, esp0, &r);

    /* one hidden flag per particle */
    r.ecx = ld32(PN_HIDDEN + 4u);
    s.count = ld32(s.buffer + 0x1Cu);
    r.ecx -= ld32(PN_HIDDEN);
    r.eax = s.count;
    if ((int32_t)r.ecx < (int32_t)s.count) {
        r.esp = esp0;
        pn_push(&r, s.count);
        r.ecx = PN_HIDDEN;
        pn_call(sub_00464B80, &r);
    }

    /* the birth limit and the instances (0x00BF53BC) */
    r.ecx = ld32(self + 0xA8u);
    double limit = (double)ldf(s.buffer + 0x18u);
    r.ecx -= ld32(self + 0xA4u);
    limit = fp_pc(limit * (double)ldf(self + 0x2Cu));
    uint32_t instances;
    pn_div12(r.ecx, &instances, &r.edx);
    r.eax = instances;
    s.v150 = fp_f32(limit);
    if ((int32_t)instances <= 0) goto finish;

    uint32_t positions_end = ld32(PN_POSITIONS + 4u);
    uint32_t inst_off = 0, inst_index = 0;
    st32(esp0 + 0x28u, 0);                       /* the instance index the billboard block reads */
    /* the short loops: the wrap cell's rounding and other control words stay with the converted bodies */
    const int quick = pn_short() && !s.wrap && pn_chops() && pn_constants();
    do {
        const uint32_t hidden = ld32(PN_HIDDEN);
        const uint32_t positions = ld32(PN_POSITIONS);
        const uint32_t inst = ld32(self + 0xA4u) + inst_off;
        uint32_t size, high;
        pn_div12(positions_end - positions, &size, &high);
        if (!((int32_t)s.count <= (int32_t)size)) {
            /* fewer positions than particles: grow (0x00BF5466) */
            r.esp = esp0;
            pn_push(&r, s.count - size);
            pn_push(&r, positions_end);
            r.eax = size;
            r.ecx = PN_POSITIONS;
            r.edx = s.count - size;
            pn_call(sub_00469130, &r);
            positions_end = ld32(PN_POSITIONS + 4u);
        }
        final_positions = 0;
        if ((int32_t)s.count > 0) {
            const uint32_t visible = quick && pn_positions_apart(&s, inst, hidden)
                ? pn_positions_short(&s, inst, inst_off, hidden) : pn_positions(&s, inst, inst_off, hidden, 0, (int32_t)s.count, 0);
            if (visible) {
                pn_resize_positions(visible, esp0, &r, 0);
                final_positions = 1;
                const uint32_t sorter = ld32(self + 0x20u);
                if (sorter) {
                    if (!(ld8(PN_INIT_BITS) & 0x10u)) pn_construct(0x10u, PN_KEEP, 0x00E03E90u, esp0, &r);
                    r.ecx = ld32(self + 0x20u);
                    r.edx = ld32(r.ecx);
                    r.esp = esp0;
                    pn_push(&r, PN_KEEP);
                    pn_push(&r, PN_HIDDEN);
                    pn_push(&r, PN_POSITIONS);
                    pn_icall(ld32(r.edx), &r);
                    /* keep what the sorter kept, in order (0x00BF5732) */
                    uint32_t kept = 0, seen = 0, from = 0, to = 0;
                    int32_t j = 0;
                    do {
                        if (!ld8(hidden + (uint32_t)j)) {
                            const uint32_t keep = ld32(PN_KEEP);
                            ++seen;
                            from += 12u;
                            if (ld8(keep + seen - 1u)) {
                                st8(hidden + (uint32_t)j, 1);
                            } else {
                                const uint32_t base = ld32(PN_POSITIONS);
                                const uint32_t dst = to + base, src = from + base - 12u;
                                st32(dst, ld32(src));
                                st32(dst + 4u, ld32(src + 4u));
                                st32(dst + 8u, ld32(src + 8u));
                                ++kept;
                                to += 12u;
                            }
                        }
                        ++j;
                        pn_edge(esp0);
                    } while (j < (int32_t)s.count);
                    r.ecx = kept;
                    pn_resize_positions(kept, esp0, &r, 1);
                }
                /* the depths: one for the effect's origin (this+0x35) or one per position */
                uint32_t mask;
                if (ld8(self + 0x35u)) {
                    r.esp = esp0;
                    pn_push(&r, 0xCu);
                    pn_call(sub_008791F0, &r);
                    const uint32_t one = r.eax;
                    const uint32_t x = ld32(self + 0x70u), y = ld32(self + 0x80u), z = ld32(self + 0x90u);
                    st32(esp0 + 0xA4u, one + 0xCu);
                    st32(esp0 + 0xA0u, one + 0xCu);
                    st32(esp0 + 0xACu, x);
                    st32(esp0 + 0xB0u, y);
                    st32(esp0 + 0x9Cu, one);
                    st32(one, x);
                    st32(esp0 + 0xB4u, z);
                    st32(one + 4u, y);
                    r.esp += 4u;
                    st32(one + 8u, z);
                    r.ecx = s.a2;
                    r.edx = ld32(s.a2);
                    pn_push(&r, PN_DEPTHS);
                    r.eax = esp0 + 0x9Cu;
                    pn_push(&r, r.eax);
                    pn_icall(ld32(r.edx + 8u), &r);
                    r.eax = ld32(esp0 + 0x9Cu);
                    mask = 0;
                    if (r.eax) {
                        pn_push(&r, r.eax);
                        pn_call(sub_00879240, &r);
                        r.esp += 4u;
                    }
                } else {
                    r.ecx = s.a2;
                    r.edx = ld32(s.a2);
                    r.esp = esp0;
                    pn_push(&r, PN_DEPTHS);
                    pn_push(&r, PN_POSITIONS);
                    pn_icall(ld32(r.edx + 8u), &r);
                    mask = 0xFFFFFFFFu;
                }
                uint32_t depth = ld32(PN_DEPTHS);
                if (depth == ld32(PN_DEPTHS + 4u)) {
                    st32(esp0 + 0xD0u, 0x3F800000u);   /* no depths: 1.0 for all */
                    depth = esp0 + 0xD0u;
                    mask = 0;
                }
                if (quick) pn_emit_short(&s, inst_off, hidden, depth, mask, &r);
                else pn_emit(&s, inst_off, hidden, depth, mask, &r, 0, (int32_t)s.count, 0xFFFFFFFFu);
            }
            positions_end = ld32(PN_POSITIONS + 4u);
        }
        /* the next instance (0x00BF5D4F) */
        r.edx = ld32(self + 0xA8u) - ld32(self + 0xA4u);
        inst_off += 0xCu;
        pn_div12(r.edx, &r.eax, &r.edx);
        ++inst_index;
        st32(esp0 + 0x28u, inst_index);
        r.ecx = positions_end;
        pn_edge(esp0);
    } while ((int32_t)inst_index < (int32_t)r.eax);

finish:
    /* the frame table freed (0x00BF5D83) */
    r.eax = ld32(esp0 + 0xBCu);
    if (r.eax) {
        r.esp = esp0;
        pn_push(&r, r.eax);
        pn_call(sub_00879240, &r);
    }
done:
    g_eax = r.eax;
    g_ecx = r.ecx;
    g_edx = r.edx;
    g_ebx = in_ebx;
    g_esi = in_esi;
    g_edi = in_edi;
    g_ebp = in_ebp;
    g_esp = E + 8u;
    if (positions_final) *positions_final = final_positions;
    return 1;
}

/* ----------------------------------------------------------- check mode */
/* Mode 2: the native builder with real data against the original on the device. The renderer's emit target
 * ([renderer slot 1]) is swapped in the dispatch table for the call: during the native run (real guest calls)
 * a shim records each emit (the corners' address, the colour, the frame rectangle as an offset into that run's
 * rectangle table at ESP+0xBC, the depth, the 12 corner floats, the rectangle's 16 bytes) and forwards it, so
 * the frame is drawn once. Then the entry registers, flags, compare word and control word come back and the
 * original builds the same call: the emitter is up to date (the first run set its frame stamp), so it reads
 * the same particle buffer, and its emits go to a stub that records the same data and returns like the real
 * stdcall (RET 0x10, EAX = 0: the builder never reads it) without drawing. The target is put back and the two
 * emit sequences (count, order, every value bitwise), the static vectors' contents (positions, depths, hidden
 * flags, the sorter's verdicts: the last instance's) and the exit registers (EBX ESI EDI EBP ESP and the x87
 * top; EAX ECX EDX only when both runs had a null rectangle table, otherwise they are free's results) are
 * compared; the first 40 differences are logged, a summary every 10 s. Emits from another thread pass through.
 * Limits: everything but the emitter's update runs twice (the renderer's camera and depth slots, the sorter,
 * the allocator, 0x00BF49F0), so a callee that is not a function of its inputs (a sorter with state, depths
 * that change between the calls, an update that leaves the buffer flagged and runs again) reads as a mismatch;
 * the back-edge counter, the compare word and MMX are not compared (the real emits run in the first run only);
 * the machine state after the call is the original run's. */
typedef struct pn_emit_record {
    uint32_t corners_at, colour, uv_offset, depth, corners[12], uv[4];
} pn_emit_record;
typedef struct pn_emit_log { pn_emit_record *items; uint32_t count, capacity; int failed; } pn_emit_log;
typedef struct pn_blob { uint8_t *bytes; uint32_t size, capacity; int failed; } pn_blob;

#define CK_NO_TABLE 0xFFFFFFFFu          /* written to ESP+0xBC before a run: the run returned before its table */

static struct {
    pn_emit_log logs[2];                 /* 0 the native run, 1 the original's */
    pn_blob vectors[2][4];
    void_fn emit;                        /* the renderer's emit while it is swapped */
    void_thread *thread;                 /* whose emits are recorded */
    int run, busy;                       /* run: -1 none, else the log being written */
    uint64_t calls, emits, particles, mismatches, nan_variants, start_ns;
    unsigned logged;
} ck = {.run = -1};

static const uint32_t ck_vector_at[4] = {PN_POSITIONS, PN_DEPTHS, PN_HIDDEN, PN_KEEP};
static const uint32_t ck_vector_bit[4] = {8u, 4u, 2u, 0x10u};    /* PN_INIT_BITS: constructed */
static const char *const ck_vector_name[4] = {"positions", "depths", "hidden", "keep"};

/* one emit at its entry ESP (the return slot; the builder's ESP is 20 above it) */
static void ck_note(pn_emit_log *log, uint32_t sp)
{
    if (log->failed) return;
    if (log->count == log->capacity) {
        const uint32_t capacity = log->capacity ? log->capacity * 2u : 256u;
        pn_emit_record *items = (pn_emit_record *)realloc(log->items, capacity * sizeof *items);
        if (!items) { log->failed = 1; return; }
        log->items = items;
        log->capacity = capacity;
    }
    pn_emit_record *e = &log->items[log->count++];
    const uint32_t uv = ld32(sp + 12u);
    e->corners_at = ld32(sp + 4u);
    e->colour = ld32(sp + 8u);
    e->uv_offset = uv - ld32(sp + 20u + 0xBCu);
    e->depth = ld32(sp + 16u);
    for (uint32_t i = 0; i < 12u; ++i) e->corners[i] = ld32(e->corners_at + 4u * i);
    for (uint32_t i = 0; i < 4u; ++i) e->uv[i] = ld32(uv + 4u * i);
}

/* the emit during the native run: recorded, then drawn */
static void ck_native_emit(void)
{
    if (ck.run == 0 && void_thread_self() == ck.thread) ck_note(&ck.logs[0], g_esp);
    ck.emit();
}

/* the emit during the original run: recorded, not drawn */
static void ck_original_emit(void)
{
    if (ck.run != 1 || void_thread_self() != ck.thread) { ck.emit(); return; }
    ck_note(&ck.logs[1], g_esp);
    g_eax = 0;
    g_esp += 20u;                        /* RET 0x10 */
}

/* a static vector's elements; one the builder has not constructed yet (its bit clear) holds no pointers */
static void ck_snapshot(pn_blob *blob, uint32_t v)
{
    blob->failed = 0;
    blob->size = 0;
    if (!(ld8(PN_INIT_BITS) & ck_vector_bit[v])) return;
    const uint32_t begin = ld32(ck_vector_at[v]), size = ld32(ck_vector_at[v] + 4u) - begin;
    blob->size = size;
    if (size > 0x400000u) { blob->failed = 1; return; }
    if (size > blob->capacity) {
        uint8_t *bytes = (uint8_t *)realloc(blob->bytes, size);
        if (!bytes) { blob->failed = 1; return; }
        blob->bytes = bytes;
        blob->capacity = size;
    }
    if (size) memcpy(blob->bytes, GPTR(begin), size);
}

static void ck_mismatch(const char *what, uint32_t index, uint32_t part, uint32_t native, uint32_t original)
{
    ck.mismatches++;
    if (ck.logged < 40) {
        ck.logged++;
        void_log("[particle-native] check mismatch %s %u.%u: native 0x%08X, original 0x%08X", what, index, part,
                 native, original);
    }
}

/* two float words that are both NaN: equal (two computed NaNs meeting leave payload and sign to the compiler) */
static int ck_same_float(uint32_t a, uint32_t b)
{
    if (a == b) return 1;
    if ((a & 0x7F800000u) == 0x7F800000u && (a & 0x007FFFFFu) && (b & 0x7F800000u) == 0x7F800000u && (b & 0x007FFFFFu)) {
        ck.nan_variants++;
        return 1;
    }
    return 0;
}

static void ck_compare(const uint32_t *native_regs, const uint32_t *original_regs, int native_top, int original_top,
                       uint32_t native_table, uint32_t original_table, int positions_final)
{
    static const char *const names[8] = {"EAX", "ECX", "EDX", "EBX", "ESP", "EBP", "ESI", "EDI"};
    const pn_emit_log *a = &ck.logs[0], *b = &ck.logs[1];
    if (a->failed || b->failed) {
        ck_mismatch("record (out of memory)", 0, 0, a->count, b->count);
        return;
    }
    if (a->count != b->count) ck_mismatch("emit count", 0, 0, a->count, b->count);
    const uint32_t n = a->count < b->count ? a->count : b->count;
    for (uint32_t i = 0; i < n; ++i) {
        const pn_emit_record *x = &a->items[i], *y = &b->items[i];
        if (x->corners_at != y->corners_at) ck_mismatch("emit corners at", i, 0, x->corners_at, y->corners_at);
        if (x->colour != y->colour) ck_mismatch("emit colour", i, 0, x->colour, y->colour);
        if (x->uv_offset != y->uv_offset) ck_mismatch("emit rectangle offset", i, 0, x->uv_offset, y->uv_offset);
        if (!ck_same_float(x->depth, y->depth)) ck_mismatch("emit depth", i, 0, x->depth, y->depth);
        for (uint32_t k = 0; k < 12u; ++k)
            if (!ck_same_float(x->corners[k], y->corners[k])) ck_mismatch("emit corner", i, k, x->corners[k], y->corners[k]);
        for (uint32_t k = 0; k < 4u; ++k)
            if (x->uv[k] != y->uv[k]) ck_mismatch("emit rectangle", i, k, x->uv[k], y->uv[k]);
    }
    for (uint32_t v = 0; v < 4u; ++v) {
        const pn_blob *x = &ck.vectors[0][v], *y = &ck.vectors[1][v];
        if (v == 0 && !positions_final) continue;           /* the last instance left it as grown */
        if (x->failed || y->failed || x->size != y->size) {
            if (x->size != y->size) ck_mismatch(ck_vector_name[v], 0, 0, x->size, y->size);
            continue;
        }
        for (uint32_t at = 0; at < x->size; at += 4u) {
            uint32_t p = 0, q = 0;
            const uint32_t bytes = x->size - at < 4u ? x->size - at : 4u;
            memcpy(&p, x->bytes + at, bytes);
            memcpy(&q, y->bytes + at, bytes);
            if (p != q && !(v < 2u && bytes == 4u && ck_same_float(p, q))) { ck_mismatch(ck_vector_name[v], at, 1, p, q); break; }
        }
    }
    const int compare_volatile = native_table == 0 && original_table == 0;
    for (uint32_t r = compare_volatile ? 0 : 3; r < 8; ++r)
        if (native_regs[r] != original_regs[r]) ck_mismatch(names[r], 0, 0, native_regs[r], original_regs[r]);
    if (native_top != original_top) ck_mismatch("x87 top", 0, 0, (uint32_t)native_top, (uint32_t)original_top);
}

static void pn_check(void)
{
    const uint32_t E = g_esp, self = g_ecx, esp0 = E - 0x104u;
    const uint32_t target = ld32(ld32(ld32(E + 4u)) + 4u);    /* [renderer slot 1] */
    const void_fn emit = ck.busy ? NULL : void_dispatch_find(target);
    if (!emit) {                         /* nested, or an unknown target: the native builder alone */
        if (!pn_build(NULL)) sub_00BF4E80();
        return;
    }
    ck.busy = 1;
    const uint32_t in_regs[8] = {g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi};
    const uint32_t in_flags[4] = {g_flag_k, g_flag_a, g_flag_b, g_flag_cf};
    const int in_cmp = void_fpu_cmp;
    const uint16_t in_cw = g_fpu_cw;
    const uint64_t in_round = g_fp_round_mask, in_store = g_fp_store_mask;
    ck.thread = void_thread_self();
    ck.emit = emit;
    for (int i = 0; i < 2; ++i) { ck.logs[i].count = 0; ck.logs[i].failed = 0; }
    st32(esp0 + 0xBCu, CK_NO_TABLE);
    ck.run = 0;
    void_dispatch_add(target, ck_native_emit);
    int positions_final = 0;
    if (!pn_build(&positions_final)) {   /* a configuration the kernel leaves to the original: nothing done */
        void_dispatch_add(target, emit);
        ck.run = -1;
        ck.busy = 0;
        sub_00BF4E80();
        return;
    }
    const uint32_t native_regs[8] = {g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi};
    const int native_top = g_fp_top;
    const uint32_t native_table = ld32(esp0 + 0xBCu);
    for (uint32_t v = 0; v < 4u; ++v) ck_snapshot(&ck.vectors[0][v], v);
    const uint32_t emitter = ld32(self + 0xB0u), buffer = emitter ? ld32(emitter + 0x14u) : 0;
    uint32_t instances, high;
    pn_div12(ld32(self + 0xA8u) - ld32(self + 0xA4u), &instances, &high);
    const uint64_t particles = buffer && (int32_t)instances > 0 ? (uint64_t)ld32(buffer + 0x1Cu) * instances : 0;
    /* the original from the entry state, its emits recorded instead of drawn */
    g_eax = in_regs[0]; g_ecx = in_regs[1]; g_edx = in_regs[2]; g_ebx = in_regs[3];
    g_esp = in_regs[4]; g_ebp = in_regs[5]; g_esi = in_regs[6]; g_edi = in_regs[7];
    g_flag_k = in_flags[0]; g_flag_a = in_flags[1]; g_flag_b = in_flags[2]; g_flag_cf = in_flags[3];
    void_fpu_cmp = in_cmp;
    g_fpu_cw = in_cw;
    g_fp_round_mask = in_round;
    g_fp_store_mask = in_store;
    st32(esp0 + 0xBCu, CK_NO_TABLE);
    ck.run = 1;
    void_dispatch_add(target, ck_original_emit);
    sub_00BF4E80();
    void_dispatch_add(target, emit);
    ck.run = -1;
    const uint32_t original_regs[8] = {g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi};
    const uint32_t original_table = ld32(esp0 + 0xBCu);
    for (uint32_t v = 0; v < 4u; ++v) ck_snapshot(&ck.vectors[1][v], v);
    ck.calls++;
    ck.emits += ck.logs[0].count;
    ck.particles += particles;
    ck_compare(native_regs, original_regs, native_top, g_fp_top, native_table, original_table, positions_final);
    const uint64_t now = void_perf_now_ns();
    if (!ck.start_ns) ck.start_ns = now;
    if (now - ck.start_ns >= 10000000000ull) {
        void_log("[particle-native] check: %llu calls, %llu emits, %llu mismatches (%llu particles, %llu NaN payload variants)",
                 (unsigned long long)ck.calls, (unsigned long long)ck.emits, (unsigned long long)ck.mismatches,
                 (unsigned long long)ck.particles, (unsigned long long)ck.nan_variants);
        ck.start_ns = now;
    }
    ck.busy = 0;
}

/* ---------------------------------------------------------------- mode */
static int live_read(char *first)
{
    char path[1024];
    const char *directory = void_data_dir();
    int length = directory ? snprintf(path, sizeof path, "%s/native-particle-live", directory) : -1;
    if (length < 0 || (size_t)length >= sizeof path) return 0;
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
    int c = fgetc(file);
    fclose(file);
    *first = c == EOF ? 0 : (char)c;
    return 1;
}

/* 1 native, 0 the original, 2 the check (the live file only) */
static int particle_mode(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    static _Atomic(int) live = -2;            /* -2 not looked at, -1 no live file, else the mode */
    static _Atomic(uint64_t) next_read;
    const int original = void_native_mode_get(&cache, "native-particle-original",
                                              "[particle-native] original=%d (cached for this process)");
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
    const int next = first >= '0' && first <= '2' ? first - '0' : fixed;
    __c11_atomic_store(&next_read, now + 1000000000ull, __ATOMIC_RELAXED);
    if (next != choice) void_log("[particle-native] live mode=%d", next);
    __c11_atomic_store(&live, next, __ATOMIC_RELEASE);
    return next;
}

/* --------------------------------------------------------------- hook */
/* thiscall (renderer), reached through the effect's vtable with the caller's registers in the globals */
static void builder_hook(void)
{
    const int mode = particle_mode();
    if (mode == 2) {
        pn_check();
        return;
    }
    if (mode && pn_build(NULL)) return;
    sub_00BF4E80();
}

void void_particle_native_init(void)
{
    void_dispatch_add(PN_BUILDER, builder_hook);
    void_log("[particle-native] builder hook at 0x%08X", PN_BUILDER);
}
