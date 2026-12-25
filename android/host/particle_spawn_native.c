/* The particle spawn update of Tribes of the East, 0x00B10030 (NGScene::CParticleAnimator, vtable 0x00E7B074
 * slot 8 at 0x00E7B094; it drives the NGScene::CStandardParticleEffect at this+0x14), natively: 2.4 % of the
 * game thread on the adventure map with its small callees inlined by PGO (Pixel 10a, 2026-11-22).
 *
 *   thiscall (animator), no stack arguments (both exits are a plain `ret`), this in ECX. The effect object at
 *   this+0x14 is made live (0x00B0FF00) and cast to CStandardParticleEffect (__RTDynamicCast 0x00D119FC); the
 *   cast object (`fx` below, EBX in the original) gets byte +0xC = 1 (spawning), +0x34 = this+0x4C,
 *   +0x35 = !this+0x4D, the animator's 4x4 transform ((this+0x2C)+0x14, rep movsd) at +0x64, its instance
 *   vector +0xA4 freed and emptied, the wrap cell +0xB8/+0xBC (0, or the particle's +0x40/+0x44 through the
 *   resource's smart pointer at +0x44, 0x00C7E2F0). The resource (smart pointer this+0x1C, 0x004B7AA0) gives
 *   the spawn period (+0x74) and count limit (+0x78, overridden by fx+0x60 when not negative); the animator's
 *   time t (0x00B0FEA0: (scene time [[this+0x24]+0x14] - start [this+0x18]) * res+0x6C * 0.001 -
 *   res+0x70 * res+0x6C) and the emitter's particle buffer ((this+0x34)+0x14, rebuilt by the emitter's slot 8
 *   when missing or flagged at +7 bit 7) choose the spawn times, pushed into a temporary vector<float> in the
 *   frame (0x004201A0, 0x00B10630); each becomes one 12-byte instance {buffer+0x18 * time, first, (int)((t -
 *   time) / period + 1)} pushed to fx+0xA4 (0x00585490), and the temporary vector is freed.
 *
 * The hook replaces the whole call. The control flow, every guest load and store outside the frame, every x87
 * result (fp_pc), float store (fp_f32), integer conversion (fp_to_int under the chop control word the original's
 * fldcw pair sets) and compare (fnstsw's AX, the parity and `test ah` jumps, the unordered cases, void_fpu_cmp)
 * are the production body's, in its order; EAX ECX EDX follow it statement by statement. Native: the body,
 * the fast paths of the smart-pointer accessors 0x004B7AA0/0x00C7E2F0 (resolved, no reload pending: EAX the
 * object, ECX the reload word), the fast path of 0x00B0FF00 (the effect object present and live), the time
 * 0x00B0FEA0 (its value goes through the global x87 window like the original's return: X87_GPUSH/X87_GPOP),
 * and the push_backs that do not grow. Guest calls, as RECOMP_CALL_P makes them (the arguments on the guest
 * stack at the original's ESP, the return slot below them, EAX ECX EDX ESP published and reloaded, EBX where
 * the original's call site publishes it): the accessors' other paths and 0x00B0FF00's building path (the whole
 * function from its entry: nothing before the native test has an effect), the cast, operator delete
 * 0x00879240 (the old instances, the temporary vector), the emitter's slot 8 (an indirect call), the growth
 * paths 0x0041FD50/0x00B10580/0x009AB870 (where, &value, 1, 1; the value, the record and the temporary vector
 * written to the frame slots the original's pointers name first). Back edges are counted edge by edge at the
 * original's two loops (0x00B102C3, 0x00B1036E) with a local counter that meets g_backedges at every guest call,
 * hand-over and exit: written back only when the global still holds what was last read, so an early hand-over
 * an audio thread asks for (it sets g_backedges to 0xFFFF at any time) is kept and taken at the next edge after
 * that point; a hand-over publishes all eight registers as RECOMP_BACKEDGE does, with ESP at the frame. The
 * frame's live values stay in host locals; nothing is kept in guest memory below the published ESP across a
 * guest call or hand-over. The x87 rounding masks and control word are local copies refreshed after every guest
 * call and hand-over; the original's fldcw pairs (0x00B10207.., 0x00B10348..) are the chop conversion with the
 * control word they set (fp_round_i32(v, cw | 0x0C00)) and fp_set_cw's effect of the restoring fldcw (g_fpu_cw
 * and both masks from the saved word): the intermediate fldcw is not stored because only that conversion reads
 * it and the restoring one fully determines the final state.
 *
 * Contract (as particle_native.c): identical guest memory at and above the final ESP (E + 4: the call has no
 * stack arguments, so the caller's frame is only read) and identical non-stack memory; the registers the exit
 * publishes (EAX ECX EDX as the original leaves them, EBX ESI EDI EBP restored, ESP); the register globals a
 * guest call or hand-over sees (the published ones as above, the others as the original leaves them: EBX from
 * its last 0x1F call site, all eight after a hand-over); void_fpu_cmp, g_fp_top (net zero), the x87 window and
 * its index (the return of 0x00B0FEA0 is pushed and popped there as in the original), g_fpu_cw and both masks,
 * the lazy flags (never written: no call site or exit of the original publishes them), MMX/SSE (untouched), the
 * back-edge counter and the guest calls with their arguments and pointed data, in order. Not reproduced: the
 * stack below the final ESP (the frame, the saved registers and the inlined callees' frames; only the arguments,
 * return slots and the slots a guest callee reads through a pointer are written), and the registers across a
 * hand-over (the machine hand-over saves and restores them; they are not read back). Assumed: guest callees pop
 * exactly their arguments (each call site sets ESP from the frame), and the frame above the published ESP is
 * left alone during a guest call or hand-over (other threads do not write this thread's stack).
 *
 * Whole-original fallbacks: none (the rare states are guest calls of the callee concerned). Expected guest calls
 * on the map per call: the cast, delete of the previous instances (every call after the first), one or two
 * growths of each vector (both start empty each call) and the final delete; the accessors' slow paths only while
 * a smart pointer is unresolved (once each) or a resource reload is pending (0x00FD3AFC/0x01025CF8 non-zero),
 * 0x00B0FF00's building path once per effect, the emitter's slot 8 when its buffer is missing or flagged.
 *
 * Production bodies followed (tools/build_android.py:override_source, SHA-256/64 of the body text; pinned in
 * tests/test_particle_spawn_native.py, which fails when one changes so that this port is checked again):
 * sub_00B10030 e3802cb5832c4847, sub_00B0FF00 5ab3ce4497b2be7c, sub_00B0FEA0 1678d7615620640a,
 * sub_004B7AA0 8dc7459fa8f6d8a5, sub_00C7E2F0 4d23ff67685b37b4, sub_004201A0 92cd8235a73404b0,
 * sub_00B10630 5ee4708e2155a59a, sub_00585490 d038a864361c6761. The 1.6 and 2.1 bodies of the same roles are
 * pinned there too (PINS["vanilla"], PINS["hof"]).
 *
 * Modes: <data>/native-spawn-original = 1 runs the original (cached per process); <data>/native-spawn-live: its
 * first byte ('0' original, '1' native, '2' check: both on the same call, compared, see ps_check), read at most
 * once a second, selects the path in the running process (same-process A/B). Default native.
 *
 * The callouts (default; <data>/particle-spawn-callouts-original = 1 goes back to them as guest calls, cached per
 * process, one log line). On the recorded adventure maps 80 to 96 % of the animators make exactly one instance, and
 * a call then spent half of its time in the cast, two deletes and two growths from an empty vector. `fast` runs them
 * here, at the same points and in the same order:
 *   - delete 0x00879240 and the allocator 0x008791F0 below the growths: the list operations of alloc_native.c's fast
 *     paths (a pop or push on the size bucket, the last size and bucket, the count of frees) with the same result in
 *     every guest word, so heap addresses, free lists and counters stay the original's. Any state those paths do
 *     not take (another thread, an empty bucket, the drain at every 4096th free, large blocks) is the guest call;
 *   - the growths: n elements become n + max(n, 1), the old elements copied, the new one behind them, the old block
 *     freed. All or nothing: a growth whose blocks cannot be taken and given back natively is the guest call;
 *   - the cast: its result depends on the object's vtable alone (the complete object locator behind it, no
 *     construction displacement), so the distance it moved the pointer is kept for the last vtable seen. The first
 *     object of a vtable and every other one asks the original;
 *   - x87 values that are pushed and popped at once stay in host registers (lean model only): not reproduced are
 *     the window's inactive cells and its position, as everywhere in this port.
 * Left out: the back-edges the lifted growths counted in their copy loops and the cast in its search.
 *
 * Heroes V 1.6 and Hammers of Fate 2.1 (0x00BCC170 / 0x009B9010, slot 8 of their NGScene::CParticleAnimator
 * vtables 0x00E3C024 / 0x00DC8BC4) have another compilation of this update, the same in both
 * (tools/particle_spawn_map.py proves it instruction by instruction and pins where it differs from ToE's): no
 * exit for a null resource and one read of it fewer before the wrap cell, the limit with EAX and ECX swapped, the
 * record count through EAX, the instances' push_back inlined with its growth called from the update, a nop and
 * two longer jumps. The HOMM5_LEGACY_UI branches below follow that code. The callees run natively here are the
 * same machine code in all three (0x00B0FEA0, the accessors, 0x00B10630; 0x004201A0 in 1.6), except 2.1's
 * 0x004201A0, whose end pointer is added in memory and read back (the same values: the vector's storage never
 * holds its own end slot), and 0x00B0FF00, whose fast path (the effect object present and live: EAX it, ECX EDX
 * kept, EBX restored) is the same; its building path is a guest call. The 8-digit addresses of this file are
 * mapped for them by their contracts' reference_addresses, which the proof checks. */
#include "host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "native_mode.h"

extern void sub_00B10030(void);   /* the original */
extern void sub_00B0FF00(void);   /* the effect object made live: thiscall (animator), RET */
extern void sub_00D119FC(void);   /* __RTDynamicCast through the IAT: cdecl (object, 0, source, target, 0) */
extern void sub_00879240(void);   /* operator delete: cdecl (pointer) */
extern void sub_004B7AA0(void);   /* the resource's smart pointer: thiscall, RET; EAX the SParticleInstance */
extern void sub_00C7E2F0(void);   /* the particle's smart pointer: thiscall, RET; EAX the SParticle */
extern void sub_0041FD50(void);   /* vector<float> growth: thiscall (where, &value, 1, 1), RET 0x10 */
extern void sub_00B10580(void);   /* vector<float> growth from an int: thiscall (where, &value, 1, 1), RET 0x10 */
extern void sub_009AB870(void);   /* vector<12 bytes> growth: thiscall (where, &record, 1, 1), RET 0x10 */

#define PS_ENTRY       0x00B10030u
#define PS_RELOAD_RES  0x00FD3AFCu   /* non-zero: the resource smart pointers resolve again */
#define PS_RELOAD_PART 0x01025CF8u   /* the same for the particle smart pointers */
#define PS_F_ZERO      0x00E0BE10u   /* float 0 */
#define PS_F_ONE       0x00E0A7E4u   /* float 1 */
#define PS_F_2P32      0x00E0A7E8u   /* float 4294967296 */
#define PS_F_MILLI     0x00E155ACu   /* float 0.001 */
#define PS_TYPE_SOURCE 0x00F272C0u   /* the cast's source type descriptor */
#define PS_TYPE_EFFECT 0x00F745CCu   /* NGScene::CStandardParticleEffect's type descriptor */

/* the small-block allocator, as in alloc_native.c */
#define PS_HEAP_LAST_SIZE   0x00F443E8u
#define PS_HEAP_TLS_INDEX   0x010E5674u
#define PS_HEAP_LAST_BUCKET 0x00FEAB30u
#define PS_HEAP_BASE        0x00FEAB28u
#define PS_HEAP_FREES       0x00FEAB2Cu
#define PS_HEAP_HEADS       0x00FEA940u
#define PS_HEAP_REGION      0x00FEA740u
#ifdef HOMM5_LEGACY_UI
#define PS_HEAP_OWNER 8u
#else
#define PS_HEAP_OWNER 4u
#endif

/* The window's inactive cells may stay as they are only where no tag word or sticky status is modelled. */
#if defined(RECOMP_X87_LEAN) && !defined(RECOMP_X87_OBSERVED_STATUS)
#define PS_LEAN 1
#else
#define PS_LEAN 0
#endif

#define PS_INLINE static inline __attribute__((always_inline))

PS_INLINE uint8_t ld8(uint32_t va) { return *(const uint8_t *)GPTR(va); }
PS_INLINE uint32_t ld32(uint32_t va) { uint32_t v; memcpy(&v, GPTR(va), 4); return v; }
PS_INLINE float ldf(uint32_t va) { float v; memcpy(&v, GPTR(va), 4); return v; }
PS_INLINE void st8(uint32_t va, uint8_t v) { *(uint8_t *)GPTR(va) = v; }
PS_INLINE void st32(uint32_t va, uint32_t v) { memcpy(GPTR(va), &v, 4); }
PS_INLINE void stf(uint32_t va, float v) { memcpy(GPTR(va), &v, 4); }
PS_INLINE uint32_t bits_of(float v) { uint32_t b; memcpy(&b, &v, 4); return b; }

/* x86 PF of a byte: set for an even number of 1 bits */
PS_INLINE int parity_even(unsigned byte) { return !(__builtin_popcount(byte & 0xFFu) & 1); }

/* The original's machine state that the native code carries between statements: EAX ECX EDX and ESP as the
 * original has them, EBX as its last 0x1F call site published it (written at the next guest call or
 * hand-over), the back-edge counter (local, and what g_backedges held when last read), void_fpu_cmp, and the
 * control word with its two masks. Never addressed, so it stays in host registers. */
typedef struct ps_ctx {
    uint32_t eax, ecx, edx, esp;
    uint32_t ebx_pub;
    int ebx_dirty;
    uint32_t edges, seen;
    int cmp;
    uint16_t cw;
    uint64_t round_mask, store_mask;
    uint32_t calls;
    int fast;                /* a constant of each instance of the body: the callouts native */
    int heap;                /* fast: the allocator's native paths open to this thread; -1 not looked at yet */
    int tidy;                /* fast: both masks are those of the control word */
    uint32_t status;         /* fast: the status word without the condition bits */
    int apart;               /* fast: the update's stores do not touch the resource's smart pointer */
    uint32_t known;          /* fast: the resource it holds, while no guest call or hand-over could change it (0: ask) */
    uint32_t kept, count;    /* fast: lazy flags of the last delete, not published yet: 1 the count, 2 delete of null */
} ps_ctx;

/* the machine as a guest call or hand-over left it */
PS_INLINE void ps_sync_in(ps_ctx *c)
{
    c->cmp = void_fpu_cmp;
    c->edges = c->seen = g_backedges;
    c->cw = g_fpu_cw;
    c->round_mask = g_fp_round_mask;
    c->store_mask = g_fp_store_mask;
    if (c->fast) {
        c->heap = -1;
        c->known = 0;
#if PS_LEAN
        const unsigned rc = (c->cw >> 10) & 3u;
        c->tidy = c->round_mask == ((c->cw & 0x300u) ? ~0ull : rc == 3u ? ~0x1FFFFFFFull : 0) &&
                  c->store_mask == (rc == 0 ? ~0ull : rc == 3u ? ~0x1FFFFFFFull : 0);
        c->status = (g_fpu_sw & 0x7Fu) | lift32_top() << 11;
        if (c->status & 63u & ~(unsigned)c->cw) c->status |= 0x8080u;
#endif
    }
}

/* test ecx, 0xFFF after a delete's count, test al, al after a delete of null */
PS_INLINE void ps_flags_out(ps_ctx *c)
{
    if (!c->fast || !c->kept) return;
    g_flag_k = c->kept == 1u ? FK_TEST : FK_NARROW(FK_TEST, 24);
    g_flag_a = c->kept == 1u ? c->count : 1u << 24;
    g_flag_b = c->kept == 1u ? 0xFFFu : 1u << 24;
    g_flag_cf = 0;
    c->kept = 0;
}

/* what a guest call or the exit sees: the compare word, EBX as published, the counter (a value someone else
 * wrote since it was read is an early hand-over asked for: kept, the local count is dropped) */
PS_INLINE void ps_sync_out(ps_ctx *c)
{
    ps_flags_out(c);
    void_fpu_cmp = c->cmp;
    if (c->ebx_dirty) {
        g_ebx = c->ebx_pub;
        c->ebx_dirty = 0;
    }
    if (g_backedges == c->seen) g_backedges = c->edges;
}

PS_INLINE void ps_push(ps_ctx *c, uint32_t value) { c->esp -= 4u; st32(c->esp, value); }

/* RECOMP_CALL_P(fn, .., 0, ..) / RECOMP_ICALL_P: the return slot, EAX ECX EDX ESP published and reloaded */
PS_INLINE void ps_call(ps_ctx *c, void (*fn)(void))
{
    ps_push(c, RECOMP_RETADDR);
    ps_sync_out(c);
    g_eax = c->eax; g_ecx = c->ecx; g_edx = c->edx; g_esp = c->esp;
    fn();
    c->eax = g_eax; c->ecx = g_ecx; c->edx = g_edx; c->esp = g_esp;
    ps_sync_in(c);
    c->calls++;
}

/* One backward branch of the original (RECOMP_BACKEDGE): the counter, and at the threshold the hand-over with
 * the counter at 0 and all eight registers published (ESP at the frame) */
PS_INLINE void ps_edge(ps_ctx *c, uint32_t ebx, uint32_t esi, uint32_t edi, uint32_t ebp)
{
    if (++c->edges >= RECOMP_YIELD_EVERY && recomp_yield_hook) {
        c->edges = 0;
        g_backedges = 0;
        void_fpu_cmp = c->cmp;
        ps_flags_out(c);
        c->ebx_dirty = 0;
        g_eax = c->eax; g_ecx = c->ecx; g_edx = c->edx; g_ebx = ebx;
        g_esp = c->esp; g_ebp = ebp; g_esi = esi; g_edi = edi;
        recomp_yield_hook();
        ps_sync_in(c);
    }
}

/* fp_pc_round / fp_f32_round with the copies of the masks and the control word */
PS_INLINE double ps_pc(const ps_ctx *c, double v)
{
    if (__builtin_expect(!c->round_mask, 0)) return fp_round24(v, (unsigned)c->cw >> 10);
    return fp_bits_and(v, c->round_mask);
}
PS_INLINE float ps_f32(const ps_ctx *c, double v)
{
    if (__builtin_expect(!c->store_mask, 0)) return (float)fp_round24(v, (unsigned)c->cw >> 10);
    return (float)fp_bits_and(v, c->store_mask);
}

/* fldcw: fp_set_cw (the control word and both masks) */
PS_INLINE void ps_fldcw(ps_ctx *c, uint16_t cw)
{
    g_fpu_cw = cw;
    fp_cw_masks(cw);
    c->cw = cw;
    c->round_mask = g_fp_round_mask;
    c->store_mask = g_fp_store_mask;
}

/* One fld/fstp of a finished value. The lifted body keeps the value on the global window and pops it;
 * the slot the push wrote and the copy pop leaves at st(7) are both that value (in-place fmul/fadd overwrite
 * the same slot before the pop). */
PS_INLINE void ps_window_move(const ps_ctx *c, double v)
{
    if (PS_LEAN && c->fast) return;
    fp_push(v);
    (void)fp_pop();
}

/* fnstcw; movzx eax; or ah, 0xC; fldcw; fistp dword; fldcw (the saved word): EAX the chop word, the result.
 * fistp is lift32_fist_status of the value just pushed, then the pop: tags, the status word and void_fpu_cmp
 * follow that helper, including an empty ST(0). */
PS_INLINE int32_t ps_fistp_chop(ps_ctx *c, double v)
{
    const uint16_t saved = c->cw;
    c->eax = (uint32_t)saved | 0x0C00u;
#if PS_LEAN
    if (c->fast && __builtin_expect(c->tidy, 1))      /* the two fldcw leave nothing behind */
        return (int32_t)lift32_fist_st0(v, 0, 32, (uint16_t)(saved | 0x0C00u), 0);
    if (c->fast) void_fpu_cmp = c->cmp;               /* read back below; the fast compares keep it in c */
#endif
    fp_push(v);
    ps_fldcw(c, (uint16_t)c->eax);
    const int32_t value = (int32_t)lift32_fist_status(g_st[0], g_st_i64[0], 32, g_fpu_cw, 0);
    (void)fp_pop();
    ps_fldcw(c, saved);
    c->cmp = void_fpu_cmp;
    return value;
}

/* fnstsw AX after the pops: lift32_status keeps TOP, the exception byte and C1, not only C0/C2/C3.
 * SET_LO16 leaves the high half of EAX. Returns AH. */
PS_INLINE unsigned ps_status_ah(ps_ctx *c)
{
#if PS_LEAN
    if (c->fast) {
        const uint32_t sw = c->status | (c->cmp == 2 ? 0x4500u : c->cmp < 0 ? 0x100u : c->cmp == 0 ? 0x4000u : 0);
        c->eax = (c->eax & 0xFFFF0000u) | sw;
        return sw >> 8;
    }
#endif
    const uint16_t sw = lift32_status();
    c->eax = (c->eax & 0xFFFF0000u) | sw;
    return (unsigned)sw >> 8;
}

/* fld a; fcomp b; fnstsw AX. */
PS_INLINE unsigned ps_compare(ps_ctx *c, double a, double b)
{
    if (PS_LEAN && c->fast) {
        c->cmp = FPU_CMP(a, b);
        return ps_status_ah(c);
    }
    fp_push(a);
    c->cmp = FPU_CMP(a, b);
    void_fpu_cmp = c->cmp;
    (void)fp_pop();
    return ps_status_ah(c);
}

/* fld b; fld a; fucompp; fnstsw AX. The period check (0x00B10192) is this pair, not one fcomp. */
PS_INLINE unsigned ps_fucompp(ps_ctx *c, double a, double b)
{
    if (PS_LEAN && c->fast) return ps_compare(c, a, b);
    fp_push(b);
    fp_push(a);
    c->cmp = FPU_CMP(a, b);
    void_fpu_cmp = c->cmp;
    (void)fp_pop();
    (void)fp_pop();
    return ps_status_ah(c);
}

/* 0x004B7AA0 / 0x00C7E2F0 (thiscall on the smart pointer {object, resolved byte}, RET): resolved and no reload
 * pending (the word at `reload` is 0) returns the object with ECX = that word, EDX kept; anything else is the
 * whole original. The call site publishes EBX (RECOMP_CALL_P(.., 0x1F, ..)), the fast path's exit republishes
 * the same value. `sp` is the original's ESP at the call. */
PS_INLINE uint32_t ps_get(ps_ctx *c, uint32_t pointer, uint32_t reload, void (*slow)(void), uint32_t ebx, uint32_t sp)
{
    c->ebx_pub = ebx;
    c->ebx_dirty = 1;
    if (c->fast && reload == PS_RELOAD_RES && c->known) {
        c->ecx = 0;
        return c->eax = c->known;
    }
    const uint32_t pending = ld32(reload);
    if (__builtin_expect(ld8(pointer + 4u) && !pending, 1)) {
        c->ecx = pending;
        c->eax = ld32(pointer);
        if (c->fast && reload == PS_RELOAD_RES && c->apart) c->known = c->eax;
        return c->eax;
    }
    c->ecx = pointer;
    c->esp = sp;
    ps_call(c, slow);
    return c->eax;
}

/* ------------------------------------------------- the allocator natively (fast) */
/* the state alloc_native.c's owner_thread() asks for, once until the next guest call or hand-over */
PS_INLINE uintptr_t ps_heap_words(void)
{
    uintptr_t words = ADDR(PS_HEAP_REGION);
#if defined(__aarch64__)
    __asm__("" : "+r"(words));                        /* one register instead of an address constant per word */
#endif
    return words;
}
#define PS_WORD(words, va) (*(uint32_t *)((words) + ((va) - PS_HEAP_REGION)))

PS_INLINE int ps_heap(ps_ctx *c)
{
    if (c->heap < 0)
        c->heap = PS_WORD(ps_heap_words(), PS_HEAP_BASE) != 0 &&
                  ld32(ld32(ld32(FS_BASE + 0x2Cu) + ld32(PS_HEAP_TLS_INDEX) * 4u) + PS_HEAP_OWNER) != 0;
    return c->heap;
}

/* 0x00878C90: the bucket of a size 1..0x8000 */
PS_INLINE uint32_t ps_bucket(uint32_t size)
{
    if (size <= 8u) return 0;
    uint32_t v = (size - 1u) | 7u, b = 0;
    if (v & 0x7E00u) { v >>= 8; b = 16; }
    if (v & 0x1E0u) { v >>= 4; b += 8; }
    if (v & 0x18u) { v >>= 2; b += 4; }
    if (v & 4u) { v >>= 1; b += 2; }
    return b + v - 6u;
}

/* 0x008791F0: a block of 1..0x8000 bytes, or 0 with nothing changed */
PS_INLINE uint32_t ps_take(uint32_t size)
{
    const uintptr_t words = ps_heap_words();
    const int same = ld32(PS_HEAP_LAST_SIZE) == size;
    const uint32_t slot = same ? PS_WORD(words, PS_HEAP_LAST_BUCKET) : PS_HEAP_HEADS + ps_bucket(size) * 4u;
    const uint32_t head = ld32(slot);
    if (__builtin_expect(!head, 0)) return 0;
    st32(slot, ld32(head));
    if (!same) {
        st32(PS_HEAP_LAST_SIZE, size);
        PS_WORD(words, PS_HEAP_LAST_BUCKET) = slot;
    }
    return head;
}

/* can 0x00879240(p) be a plain push? (no change; the count of frees moves only with a free) */
PS_INLINE int ps_can_give(uint32_t p)
{
    const uintptr_t words = ps_heap_words();
    const uint32_t base = PS_WORD(words, PS_HEAP_BASE);
    return p >= base && p <= base + 0x20000000u && ((PS_WORD(words, PS_HEAP_FREES) + 1u) & 0xFFFu) != 0;
}

/* 0x00879240(p) after ps_can_give: EAX the bucket, ECX the count, EDX the old head */
PS_INLINE void ps_give(ps_ctx *c, uint32_t p)
{
    const uintptr_t words = ps_heap_words();
    const uint32_t count = PS_WORD(words, PS_HEAP_FREES) + 1u;
    const uint32_t slot = PS_HEAP_HEADS + (uint32_t)*(uint8_t *)(words + ((p - PS_WORD(words, PS_HEAP_BASE)) >> 20)) * 4u;
    const uint32_t old = ld32(slot);
    PS_WORD(words, PS_HEAP_FREES) = count;
    st32(p, old);
    st32(slot, p);
    c->eax = slot; c->ecx = count; c->edx = old;
    c->kept = 1u; c->count = count;
    c->calls++;
}

/* operator delete(p), p not null, called from the update's own frame */
PS_INLINE void ps_delete(ps_ctx *c, uint32_t p, uint32_t esp0)
{
    if (c->fast && ps_heap(c) && __builtin_expect(ps_can_give(p), 1)) {
        ps_give(c, p);
        return;
    }
    c->esp = esp0;
    ps_push(c, p);
    ps_call(c, sub_00879240);
}

/* The growths 0x0041FD50 / 0x00B10580 (4-byte elements) and 0x009AB870 (12): one element of `words` words behind
 * begin..end. Returns the new block, or 0 with nothing changed. ECX the old count; EAX EDX what the delete of the
 * old block left. */
PS_INLINE uint32_t ps_grow(ps_ctx *c, uint32_t begin, uint32_t end, const uint32_t *value, uint32_t words, uint32_t *bytes)
{
    const uint32_t element = words * 4u, held = end - begin;
    if (end < begin || held > 0x4000u || held % element || !ps_heap(c) || (begin && !ps_can_give(begin))) return 0;
    const uint32_t count = held / element, size = (count + (count ? count : 1u)) * element;
    if (size > 0x8000u) return 0;
    const uint32_t block = count ? ps_take(size) : ps_take(element);      /* the first block's bucket is a constant */
    if (__builtin_expect(!block, 0)) return 0;
    for (uint32_t at = 0; at < held; at += 4u) st32(block + at, ld32(begin + at));
    for (uint32_t w = 0; w < words; ++w) st32(block + held + 4u * w, value[w]);
    if (begin) ps_give(c, begin);
    else c->kept = 2u;                                /* delete of null */
    c->ecx = count;
    c->calls++;
    *bytes = size;
    return block;
}

/* The cast's result for the last vtable seen: vtable << 32 | the distance (0: none yet). */
static _Atomic(uint64_t) ps_cast_known;

/* __RTDynamicCast(object, 0, source, NGScene::CStandardParticleEffect, 0): 1 with the result in EAX */
PS_INLINE int ps_cast_known_for(ps_ctx *c, uint32_t object)
{
    if (!object) return 0;
    const uint64_t known = __c11_atomic_load(&ps_cast_known, __ATOMIC_RELAXED);
    if (!known || (uint32_t)(known >> 32) != ld32(object)) return 0;
    c->eax = object + (uint32_t)known;
    c->calls++;
    return 1;
}

/* after the original's cast of `object` with this vtable: kept when it found the class and the complete object
 * locator has no construction displacement (then nothing of the object but its vtable went into the result) */
static __attribute__((noinline, cold)) void ps_cast_learn(uint32_t object, uint32_t vtable, uint32_t result)
{
    if (!object || !result || vtable < 4u || ld32(object) != vtable) return;
    const uint32_t locator = ld32(vtable - 4u);
    if (!locator || ld32(locator) != 0 || ld32(locator + 8u) != 0) return;
    __c11_atomic_store(&ps_cast_known, (uint64_t)vtable << 32 | (uint32_t)(result - object), __ATOMIC_RELAXED);
}

/* The temporary vector<float> at [esp+0x2C] (begin, end, capacity): host locals, in the frame for a growth. */
typedef struct ps_vec { uint32_t begin, end, cap; } ps_vec;
PS_INLINE void ps_vec_out(const ps_vec *v, uint32_t esp0)
{
    st32(esp0 + 0x2Cu, v->begin);
    st32(esp0 + 0x30u, v->end);
    st32(esp0 + 0x34u, v->cap);
}
PS_INLINE void ps_vec_in(ps_vec *v, uint32_t esp0)
{
    v->begin = ld32(esp0 + 0x2Cu);
    v->end = ld32(esp0 + 0x30u);
    v->cap = ld32(esp0 + 0x34u);
}

/* 0x004201A0: the temporary vector's push_back(*(float *)value_at): thiscall, RET 4. EAX the new element,
 * ECX the argument, EDX the value; a full vector grows through 0x0041FD50 (EDX kept). */
PS_INLINE void ps_push_float(ps_ctx *c, ps_vec *v, uint32_t value, uint32_t value_at, uint32_t esp0)
{
    if (v->end != v->cap) {
        st32(v->end, value);
        c->eax = v->end;
        v->end += 4u;
        c->ecx = value_at;
        c->edx = value;
        return;
    }
    if (c->fast) {
        uint32_t bytes;
        const uint32_t block = ps_grow(c, v->begin, v->end, &value, 1u, &bytes);
        if (__builtin_expect(block, 1)) {
            v->end = block + (v->end - v->begin) + 4u;
            v->begin = block;
            v->cap = block + bytes;
            c->edx = v->cap;                   /* reloaded after the delete of the old block */
            c->eax = v->end - 4u;
            return;
        }
    }
    st32(value_at, value);
    ps_vec_out(v, esp0);
    c->esp = esp0 - 12u;                   /* below 0x004201A0's argument, return slot and ESI */
    ps_push(c, 1u);
    ps_push(c, 1u);
    ps_push(c, value_at);
    ps_push(c, v->end);
    c->eax = v->end;
    c->ecx = esp0 + 0x2Cu;
    ps_call(c, sub_0041FD50);
    ps_vec_in(v, esp0);
    c->eax = v->end - 4u;
    c->esp = esp0;
}

/* 0x00B10630: the temporary vector's push_back((float)*(int *)value_at): thiscall, RET 4. A null end skips the
 * store (ECX stays the vector); a full vector grows through 0x00B10580 (EDX the argument). */
PS_INLINE void ps_push_int(ps_ctx *c, ps_vec *v, int32_t value, uint32_t value_at, uint32_t esp0)
{
    c->ecx = esp0 + 0x2Cu;
    if (v->end != v->cap) {
        if (v->end) {
            c->ecx = value_at;
            stf(v->end, ps_f32(c, (double)value));   /* fild dword; fstp dword */
        }
        v->end += 4u;
        c->eax = v->end - 4u;
        return;
    }
    const uint32_t word = bits_of(ps_f32(c, (double)value));
    if (c->fast) {
        uint32_t bytes;
        const uint32_t block = ps_grow(c, v->begin, v->end, &word, 1u, &bytes);
        if (__builtin_expect(block, 1)) {
            v->end = block + (v->end - v->begin) + 4u;
            v->begin = block;
            v->cap = block + bytes;
            c->edx = v->cap;                   /* reloaded after the delete of the old block */
            c->eax = v->end - 4u;
            return;
        }
    }
    st32(value_at, (uint32_t)value);
    ps_vec_out(v, esp0);
    c->esp = esp0 - 12u;
    c->edx = value_at;
    ps_push(c, 1u);
    ps_push(c, 1u);
    ps_push(c, c->edx);
    ps_push(c, v->end);
    c->eax = v->end;
    ps_call(c, sub_00B10580);
    ps_vec_in(v, esp0);
    c->eax = v->end - 4u;
    c->esp = esp0;
}

#ifdef HOMM5_LEGACY_UI
/* 1.6/2.1 inline the instances' push_back(*record) in the update (their +0x306..+0x35D, where ToE calls
 * 0x00585490): ECX the vector at `vector` (fx+0xA4), EAX its end; a null end skips the copy, which leaves EDX the
 * last word copied; a full vector grows through 0x009AB870 called from the update's own frame (where, &record,
 * 1, 1: the record in the frame, EDX its address), and EAX ECX EDX are then the growth's. */
PS_INLINE void ps_push_record(ps_ctx *c, uint32_t vector, const uint32_t record[3], uint32_t record_at, uint32_t esp0)
{
    const uint32_t end = ld32(vector + 4u);
    c->eax = end;                                 /* mov eax, [ecx+4]: over the chop word */
    if (end == ld32(vector + 8u)) {
        if (c->fast) {
            uint32_t bytes;
            const uint32_t begin = ld32(vector), block = ps_grow(c, begin, end, record, 3u, &bytes);
            if (__builtin_expect(block, 1)) {
                st32(vector + 8u, block + bytes);
                st32(vector, block);
                st32(vector + 4u, block + (end - begin) + 12u);
                if (!begin) {                     /* delete of null: AL 1 over the end pointer, EDX kept (0) */
                    c->eax = ((block + 12u) & 0xFFFFFF00u) | 1u;
                    c->edx = 0;
                }
                return;
            }
        }
        st32(record_at, record[0]);
        st32(record_at + 4u, record[1]);
        st32(record_at + 8u, record[2]);
        c->esp = esp0;
        ps_push(c, 1u);
        ps_push(c, 1u);
        c->edx = record_at;                       /* lea edx, [esp+0x34] */
        ps_push(c, record_at);
        ps_push(c, end);
        ps_call(c, sub_009AB870);                 /* from the update: no 0x00585490 frame */
        c->esp = esp0;
        return;
    }
    if (end) {
        c->edx = record[0]; st32(end, record[0]);
        c->edx = record[1]; st32(end + 4u, record[1]);
        c->edx = record[2]; st32(end + 8u, record[2]);
    }
    st32(vector + 4u, ld32(vector + 4u) + 12u);   /* add dword ptr [ecx+4], 0xc */
}
#else
/* 0x00585490: the instances' push_back(*record): thiscall on the vector at `vector` (fx+0xA4), RET 4. ECX/EDX
 * the record's last two words; a null end skips the copy; a full vector grows through 0x009AB870 with the
 * record in the frame (EDX its address). */
PS_INLINE void ps_push_record(ps_ctx *c, uint32_t vector, const uint32_t record[3], uint32_t record_at, uint32_t esp0)
{
    c->ecx = vector;
    const uint32_t end = ld32(vector + 4u);
    if (end != ld32(vector + 8u)) {
        if (end) {
            c->ecx = record_at;
            st32(end, record[0]);
            c->edx = record[1];
            st32(end + 4u, record[1]);
            c->ecx = record[2];
            st32(end + 8u, record[2]);
        }
        st32(vector + 4u, ld32(vector + 4u) + 12u);
        c->eax = ld32(vector + 4u) - 12u;
        return;
    }
    if (c->fast) {
        uint32_t bytes;
        const uint32_t begin = ld32(vector), block = ps_grow(c, begin, end, record, 3u, &bytes);
        if (__builtin_expect(block, 1)) {
            st32(vector + 8u, block + bytes);
            st32(vector, block);
            st32(vector + 4u, block + (end - begin) + 12u);
            if (!begin) c->edx = 0;           /* delete of null keeps the copy's last EDX */
            c->eax = block + (end - begin);
            return;
        }
    }
    st32(record_at, record[0]);
    st32(record_at + 4u, record[1]);
    st32(record_at + 8u, record[2]);
    c->esp = esp0 - 12u;
    c->edx = record_at;
    ps_push(c, 1u);
    ps_push(c, 1u);
    ps_push(c, c->edx);
    ps_push(c, end);
    c->eax = end;
    ps_call(c, sub_009AB870);
    c->eax = ld32(vector + 4u) - 12u;
    c->esp = esp0;
}
#endif

/* 0x00B0FEA0 (thiscall on the animator, RET 4: the scene time through a pointer, esp+0x20): its x87 result.
 * Its frame (argument esp0-4, return slot, ESI, EDI) puts the accessors' return slots at esp0-20; it publishes
 * EBX (fx) like its call site. */
PS_INLINE double ps_time(ps_ctx *c, uint32_t self, uint32_t now, uint32_t fx, uint32_t esp0)
{
    const uint32_t smart = self + 0x1Cu, sp = esp0 - 16u;
    const uint32_t first = ps_get(c, smart, PS_RELOAD_RES, sub_004B7AA0, fx, sp);
    c->ecx = esp0 + 0x20u;                                       /* mov ecx, [esp+0xC] */
    const uint32_t diff = now - ld32(self + 0x18u);              /* mov edx, [ecx]; sub edx, [edi+0x18] */
    c->edx = diff;
    double s = (double)(int32_t)diff;                            /* fild */
    if ((int32_t)diff < 0) s = ps_pc(c, s + (double)ldf(PS_F_2P32));
    s = ps_pc(c, s * (double)ldf(first + 0x6Cu));
    c->ecx = smart;
    s = ps_pc(c, s * (double)ldf(PS_F_MILLI));
    const float scaled = ps_f32(c, s);                           /* fstp [esp+0xC] */
    const uint32_t second = ps_get(c, smart, PS_RELOAD_RES, sub_004B7AA0, fx, sp);
    c->ecx = smart;
    const uint32_t third = ps_get(c, smart, PS_RELOAD_RES, sub_004B7AA0, fx, sp);
    s = (double)ldf(second + 0x70u);
    s = ps_pc(c, s * (double)ldf(third + 0x6Cu));
    s = ps_pc(c, (double)scaled - s);                            /* fsubr [esp+4] */
    return s;
}

/* What the check mode needs from a native run. */
typedef struct ps_report {
    uint32_t fx;          /* the cast effect object (0: none) */
    int exact;            /* EAX ECX EDX at the exit come from the data alone (no guest call after 0x00B100C0) */
    uint32_t calls;       /* guest calls made */
} ps_report;

/* 0x00B10030 natively. */
/* The previous frame's calls replayed as prefetches. The scene's particle animators live for many frames and the
 * scene visits them in the same order every frame, so the k-th call of a frame touches the lines the k-th call
 * of the previous frame touched. Other scene work runs between two calls, so the next call's lines, requested
 * now into L2 from the addresses the previous frame recorded (no pointer is followed for it), arrive in time:
 * the misses of the first loads in the call (the animator, the effect, the resource and its particle, the
 * emitter's buffer, the transform, the scene time) were most of this function's time. The frame is the
 * scene's frame counter 0x00F482AC. Hints only: a wrong guess costs a useless prefetch, never a guest state. */
#define PS_FRAME_STAMP 0x00F482ACu
#define PS_HISTORY     4096u
typedef struct { uint32_t self, effect, res, particle, buffer, from, scene; } ps_lines;
static struct { uint32_t stamp, cur, n, prev_n; ps_lines rec[2][PS_HISTORY]; } ps_hist;

static inline void ps_ahead(uint32_t va) { __builtin_prefetch(GPTR(va), 0, 2); }

PS_INLINE void ps_history_prefetch(void)
{
    const uint32_t stamp = ld32(PS_FRAME_STAMP);
    if (stamp != ps_hist.stamp) {
        ps_hist.stamp = stamp;
        ps_hist.cur ^= 1u;
        ps_hist.prev_n = ps_hist.n;
        ps_hist.n = 0;
    }
    const uint32_t k = ps_hist.n + 1u;
    if (k < ps_hist.prev_n && k < PS_HISTORY) {
        const ps_lines *l = &ps_hist.rec[ps_hist.cur ^ 1u][k];
        ps_ahead(l->self);
        ps_ahead(l->self + 0x40u);
        ps_ahead(l->effect);
        ps_ahead(l->effect + 0x60u);
        ps_ahead(l->effect + 0xA0u);
        ps_ahead(l->res + 0x44u);
        ps_ahead(l->res + 0x6Cu);
        ps_ahead(l->res + 0x78u);
        ps_ahead(l->particle + 0x40u);
        ps_ahead(l->buffer);
        ps_ahead(l->from + 0x14u);
        ps_ahead(l->from + 0x50u);
        ps_ahead(l->scene + 0x14u);
    }
}

PS_INLINE void ps_history_record(const ps_lines *l)
{
    if (ps_hist.n < PS_HISTORY) ps_hist.rec[ps_hist.cur][ps_hist.n] = *l;
    ++ps_hist.n;
}

PS_INLINE void ps_body(ps_report *report, const int fast)
{
    const uint32_t E = g_esp, self = g_ecx;
    const uint32_t in_ebx = g_ebx, in_esi = g_esi, in_edi = g_edi, in_ebp = g_ebp;
    const uint32_t esp0 = E - 0x38u;              /* after sub esp, 0x28 and the four pushes */
    const uint32_t smart = self + 0x1Cu;          /* EDI from 0x00B100BD: the resource's smart pointer */
    ps_ctx c;
    c.eax = g_eax; c.ecx = self; c.edx = g_edx; c.esp = esp0;
    c.ebx_pub = 0; c.ebx_dirty = 0; c.calls = 0;
    c.fast = fast; c.heap = -1; c.tidy = 0; c.status = 0; c.apart = 0; c.known = 0; c.kept = 0; c.count = 0;
    ps_sync_in(&c);
    ps_vec v = {0, 0, 0};
    uint32_t fx = 0, res = 0, buffer = 0, ebp = 0, n = 0, limit = 0, mark = 0;
    float t = 0, first = 0;
    double s;

    /* The call's pointer chains (the effect, the transform, the resource and its particle and time fields, the
     * scene time, the emitter's buffer) miss the caches one after another in the original: on the Pixel 10a's
     * map 60 % of this function's samples sat on their first loads. Their lines are requested together here,
     * the second level (the resource's particle, the emitter's buffer) after the cast below, which takes long
     * enough for the first level to arrive. Prefetches are hints: no guest state, no fault on any address. */
    ps_history_prefetch();
    const uint32_t pf_effect = ld32(self + 0x14u), pf_res = ld32(self + 0x1Cu), pf_emitter = ld32(self + 0x34u);
    ps_lines lines = {self, pf_effect, pf_res, 0, 0, ld32(self + 0x2Cu), ld32(self + 0x24u)};
    {
        const uint32_t from = lines.from, scene = lines.scene;
        __builtin_prefetch(GPTR(pf_effect), 0, 3);
        __builtin_prefetch(GPTR(pf_effect + 0x60u), 1, 3);
        __builtin_prefetch(GPTR(pf_effect + 0xA0u), 1, 3);
        __builtin_prefetch(GPTR(from + 0x14u), 0, 3);
        __builtin_prefetch(GPTR(from + 0x50u), 0, 3);
        __builtin_prefetch(GPTR(pf_res + 0x44u), 0, 3);
        __builtin_prefetch(GPTR(pf_res + 0x6Cu), 0, 3);
        __builtin_prefetch(GPTR(pf_res + 0x78u), 0, 3);
        __builtin_prefetch(GPTR(scene + 0x14u), 0, 3);
        __builtin_prefetch(GPTR(pf_emitter + 0x14u), 0, 3);
    }

    /* 0x00B10039: 0x00B0FF00, the effect object (this+0x14) present and live */
    {
        const uint32_t effect = ld32(self + 0x14u);
        if (__builtin_expect(effect && !(ld8(effect + 7u) & 0x80u), 1)) c.eax = effect;
        else ps_call(&c, sub_00B0FF00);
    }

    /* 0x00B1003E: cast to NGScene::CStandardParticleEffect */
    c.eax = ld32(self + 0x14u);
    if (!fast || !ps_cast_known_for(&c, c.eax)) {
        const uint32_t object = c.eax, vtable = fast && object ? ld32(object) : 0;
        c.esp = esp0;
        ps_push(&c, 0);
        ps_push(&c, PS_TYPE_EFFECT);
        ps_push(&c, PS_TYPE_SOURCE);
        ps_push(&c, 0);
        ps_push(&c, c.eax);
        ps_call(&c, sub_00D119FC);
        if (fast) ps_cast_learn(object, vtable, c.eax);
    }
    fx = c.eax;
    if (fast) c.apart = smart - fx >= 0xC0u && fx - smart >= 5u;    /* the stores below reach fx..fx+0xBF and heap blocks */
    {
        /* the prefetch's second level (hints only): the cast gave the first level time to arrive */
        const uint32_t particle = ld32(pf_res + 0x44u), buffer = ld32(pf_emitter + 0x14u);
        __builtin_prefetch(GPTR(particle + 0x40u), 0, 3);
        __builtin_prefetch(GPTR(buffer), 0, 3);
        lines.particle = particle;
        lines.buffer = buffer;
    }
    st8(fx + 0xCu, 1);
    c.eax = (c.eax & 0xFFFFFF00u) | ld8(self + 0x4Cu);
    st8(fx + 0x34u, (uint8_t)c.eax);
    c.esp = esp0;
    c.ecx = (c.ecx & 0xFFFFFF00u) | (ld8(self + 0x4Du) == 0);
    st8(fx + 0x35u, (uint8_t)c.ecx);
    {
        /* 0x00B10071: the animator's transform into the effect (rep movsd, 16 dwords) */
        uint32_t to = fx + 0x64u, from = ld32(self + 0x2Cu) + 0x14u, count = 0x10u;
        if (!recomp_movs_fast(to, from, count, 4u)) {
            while (count) {
                st32(to, ld32(from));
                from += 4u;
                to += 4u;
                --count;
            }
        }
        c.ecx = 0;
    }

    /* 0x00B1007E: the previous instances freed */
    const uint32_t instances = fx + 0xA4u;        /* [esp+0x28] */
    c.eax = ld32(instances);
    if (c.eax) {
        ps_delete(&c, c.eax, esp0);
        c.esp = esp0;
    }
    st32(instances, 0);
    st32(instances + 4u, 0);
    st32(instances + 8u, 0);
    c.edx = 0;
    c.eax = 0;
    c.ecx = smart;
    st32(fx + 0xB8u, 0);
    st32(fx + 0xBCu, 0);
    mark = c.calls;

    /* 0x00B100CE: the resource; 0x00B100DB..: the particle's wrap cell. 1.6/2.1 have no exit for a null resource
     * and one read fewer (their +0xA5): a null read skips the wrap cell only, and the update goes on with it. */
#ifndef HOMM5_LEGACY_UI
    if (!ps_get(&c, smart, PS_RELOAD_RES, sub_004B7AA0, fx, esp0)) goto done;
#endif
    if (ps_get(&c, smart, PS_RELOAD_RES, sub_004B7AA0, fx, esp0)) {
        res = ps_get(&c, smart, PS_RELOAD_RES, sub_004B7AA0, fx, esp0);
        if (ps_get(&c, res + 0x44u, PS_RELOAD_PART, sub_00C7E2F0, fx, esp0)) {
            res = ps_get(&c, smart, PS_RELOAD_RES, sub_004B7AA0, fx, esp0);
            const uint32_t particle = ps_get(&c, res + 0x44u, PS_RELOAD_PART, sub_00C7E2F0, fx, esp0);
            c.ecx = ld32(particle + 0x40u);
            st32(fx + 0xB8u, c.ecx);
            c.edx = ld32(particle + 0x44u);
            st32(fx + 0xBCu, c.edx);
        }
    }

    /* 0x00B1011E: the scene time against the animator's start (unsigned) */
    c.eax = ld32(ld32(self + 0x24u) + 0x14u);
    if (c.eax < ld32(self + 0x18u)) goto early;
    {
        /* 0x00B10131: t = 0x00B0FEA0(&time), returned on the x87 stack */
        const uint32_t now = c.eax;
        c.ecx = self;
        s = ps_time(&c, self, now, fx, esp0);
        if (!(PS_LEAN && fast)) {
            int64_t shadow = 0;
            X87_GPUSH(s, shadow);
            X87_GPOP(s, shadow);
            (void)shadow;
        }
        t = ps_f32(&c, s);                         /* [esp+0x14] */
    }

    /* 0x00B1013D: the emitter (this+0x34) and its particle buffer, rebuilt by the emitter's slot 8 */
    {
        const uint32_t emitter = ld32(self + 0x34u);
        c.eax = ld32(emitter + 0x14u);
        if (__builtin_expect(!c.eax || (ld8(c.eax + 7u) & 0x80u), 0)) {
            c.edx = ld32(emitter);
            c.ecx = emitter;
            c.esp = esp0;
            ps_call(&c, void_resolve(ld32(c.edx + 0x20u)));
        }
        buffer = ld32(emitter + 0x14u);           /* ESI, [esp+0x1C] */
        if (!buffer) goto early;
    }

    /* 0x00B10162: t below 0 ends the call (test ah, 5; jp) */
    if (!parity_even(ps_compare(&c, (double)t, (double)ldf(PS_F_ZERO)) & 0x05u)) goto early;

    /* 0x00B1017F: the spawn times in the temporary vector */
    res = ps_get(&c, smart, PS_RELOAD_RES, sub_004B7AA0, fx, esp0);
    {
        const double zero = (double)ldf(PS_F_ZERO), period = (double)ldf(res + 0x74u);
        c.ecx = smart;
        if (parity_even(ps_fucompp(&c, period, zero) & 0x44u)) goto periodic;   /* fucompp; jp: not 0 */
    }
    res = ps_get(&c, smart, PS_RELOAD_RES, sub_004B7AA0, fx, esp0);
    if (ld32(res + 0x78u)) {
        /* 0x00B101B1: no period, a count limit: one spawn at t while t is before the buffer's start */
        if (parity_even(ps_compare(&c, (double)t, (double)ldf(buffer + 0x14u)) & 0x05u)) goto records;
        c.eax = esp0 + 0x14u;
        c.ecx = esp0 + 0x2Cu;
        ps_push_float(&c, &v, bits_of(t), esp0 + 0x14u, esp0);
        ebp = v.begin;
        goto finished;
    }
    /* 0x00B101DA: no period, no limit: one spawn at 0 */
    ps_push_int(&c, &v, 0, esp0 + 0x20u, esp0);
    ebp = v.begin;
    goto finished;

periodic:
    /* 0x00B101F9: n = (int)(t / period) + 1 spawns, at most the limit, from t - (n - 1) * period on */
    res = ps_get(&c, smart, PS_RELOAD_RES, sub_004B7AA0, fx, esp0);
    s = ps_pc(&c, (double)t / (double)ldf(res + 0x74u));
    c.ecx = smart;
    n = (uint32_t)ps_fistp_chop(&c, s) + 1u;
    res = ps_get(&c, smart, PS_RELOAD_RES, sub_004B7AA0, fx, esp0);
#ifdef HOMM5_LEGACY_UI
    /* 1.6/2.1 (their +0x1F0): the same limit with EAX and ECX swapped */
    c.ecx = ld32(res + 0x78u);
    c.eax = ld32(fx + 0x60u);
    limit = c.ecx;                                /* [esp+0x18] */
    if ((int32_t)c.eax >= 0) {
        limit = c.eax;
        c.ecx = c.eax;
    }
    if (c.ecx && (int32_t)n > (int32_t)c.ecx) n = c.ecx;
#else
    c.ecx = ld32(fx + 0x60u);
    c.eax = ld32(res + 0x78u);
    limit = c.eax;                                /* [esp+0x18] */
    if ((int32_t)c.ecx >= 0) {
        limit = c.ecx;
        c.eax = c.ecx;
    }
    if (c.eax && (int32_t)n > (int32_t)c.eax) n = c.eax;
#endif
    res = ps_get(&c, smart, PS_RELOAD_RES, sub_004B7AA0, fx, esp0);
    c.edx = n - 1u;
    s = (double)(int32_t)c.edx;
    s = ps_pc(&c, s * (double)ldf(res + 0x74u));
    s = ps_pc(&c, (double)t - s);
    ps_window_move(&c, s);                            /* fild; fmul; fsubr; fstp [esp+0x10] */
    first = ps_f32(&c, s);
    if ((int32_t)n > 0) {
        uint32_t i = 0;                           /* [esp+0x20] */
        for (;;) {
            /* 0x00B10280: until a spawn time reaches the buffer's start */
            c.eax = buffer;
            if (parity_even(ps_compare(&c, (double)first, (double)ldf(buffer + 0x14u)) & 0x05u)) break;
            c.ecx = esp0 + 0x2Cu;
            ps_push_float(&c, &v, bits_of(first), esp0 + 0x10u, esp0);
            res = ps_get(&c, smart, PS_RELOAD_RES, sub_004B7AA0, fx, esp0);
            s = ps_pc(&c, (double)first + (double)ldf(res + 0x74u));
            c.eax = i + 1u;
            ebp = v.begin;
            const int again = (int32_t)c.eax < (int32_t)n;
            ps_window_move(&c, s);                    /* fld; fadd; fstp [esp+0x10], before the back-edge */
            first = ps_f32(&c, s);
            i = c.eax;
            ps_edge(&c, fx, n, smart, ebp);       /* 0x00B102C3 */
            if (!again) break;
        }
    }
    /* 0x00B102C5: spawning goes on while the limit's last spawn time is after t */
    if (limit) {
        res = ps_get(&c, smart, PS_RELOAD_RES, sub_004B7AA0, fx, esp0);
        c.edx = buffer;
        s = (double)(int32_t)(limit - 1u);
        s = ps_pc(&c, s * (double)ldf(res + 0x74u));
        s = ps_pc(&c, s + (double)ldf(buffer + 0x14u));
        if (ps_compare(&c, s, (double)t) & 0x41u) goto records;
    }
finished:
    st8(fx + 0xCu, 0);                            /* 0x00B102F4: spawning finished */
records:
    {
        /* 0x00B102F8: one instance per spawn time */
        const uint32_t count = (uint32_t)((int32_t)(v.end - ebp) >> 2);
#ifdef HOMM5_LEGACY_UI
        c.eax = count;                            /* 1.6/2.1 (their +0x2B8): the count goes through EAX */
#endif
        uint32_t k = 0, record[3];
        if ((int32_t)count > 0) {
            for (;;) {
                c.eax = buffer;
                s = (double)ldf(buffer + 0x18u);
                s = ps_pc(&c, s * (double)ldf(ebp + k * 4u));
                c.ecx = (c.ecx & 0xFFFFFF00u) | (k == 0);
                record[1] = (v.end & 0xFFFFFF00u) | (k == 0);      /* mov byte ptr [esp+0x30], cl */
                c.ecx = smart;
                ps_window_move(&c, s);                                 /* fld scale; fmul; fstp [esp+0x2C] */
                record[0] = bits_of(ps_f32(&c, s));
                s = (double)t;
                s = ps_pc(&c, s - (double)ldf(ebp + k * 4u));
                ps_window_move(&c, s);                                 /* fld t; fsub; fstp [esp+0x20], before the accessor */
                const float age = ps_f32(&c, s);
                res = ps_get(&c, smart, PS_RELOAD_RES, sub_004B7AA0, count, esp0);
                s = (double)age;
                s = ps_pc(&c, s / (double)ldf(res + 0x74u));
                c.ecx = instances;
#ifndef HOMM5_LEGACY_UI
                c.edx = esp0 + 0x2Cu;                              /* 0x00585490's argument (1.6/2.1 inline it) */
#endif
                s = ps_pc(&c, s + (double)ldf(PS_F_ONE));
                record[2] = (uint32_t)ps_fistp_chop(&c, s);       /* fistp [esp+0x34] */
                ps_push_record(&c, instances, record, esp0 + 0x2Cu, esp0);
                ++k;
                const int again = (int32_t)k < (int32_t)count;
                ps_edge(&c, count, k, smart, ebp);                 /* 0x00B1036E */
                if (!again) break;
            }
        }
    }
    if (ebp) {
        /* 0x00B10374: the temporary vector freed */
        ps_delete(&c, ebp, esp0);
    }
    goto done;

early:
    st8(fx + 0xCu, 0);                            /* 0x00B10176 */
done:
    ps_history_record(&lines);
    ps_sync_out(&c);
    g_eax = c.eax;
    g_ecx = c.ecx;
    g_edx = c.edx;
    g_ebx = in_ebx;
    g_esi = in_esi;
    g_edi = in_edi;
    g_ebp = in_ebp;
    g_esp = E + 4u;
    if (report) {
        report->fx = fx;
        report->exact = c.calls == mark;
        report->calls = c.calls;
    }
}

/* the callouts as guest calls (build b16's path), and native; <data>/particle-spawn-callouts-original selects */
static __attribute__((noinline)) void ps_spawn_callouts(ps_report *report) { ps_body(report, 0); }
static __attribute__((noinline)) void ps_spawn_fast(ps_report *report) { ps_body(report, 1); }

static void ps_spawn(ps_report *report)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    if (__builtin_expect(void_native_mode_get(&cache, "particle-spawn-callouts-original",
                                              "[particle-spawn-callouts] original=%d (cached for this process)"), 0))
        ps_spawn_callouts(report);
    else
        ps_spawn_fast(report);
}

/* ----------------------------------------------------------- check mode */
/* Mode 2: the native update with real guest calls, then the original on the same call from the entry
 * registers, flags, compare word and control word. The first run's lasting effects are the original's own
 * (the effect object built, smart pointers resolved, the emitter's buffer rebuilt, the instances of the
 * previous frame freed), so the second run reads the same inputs; it frees the first run's instances and
 * builds its own. Compared: the effect object's spawning byte +0xC, +0x34, +0x35, the transform +0x64, the
 * wrap cell +0xB8/+0xBC, the instances (size, capacity and every record bitwise but the upper three bytes of its
 * second word, which hold the run's temporary vector's end pointer from the frame; the first run's copied before
 * the second frees them), EBX ESI EDI EBP ESP, the x87 top, compare word, control word and masks, and EAX ECX
 * EDX when the native run made no guest call after 0x00B100C0 (otherwise they are a callee's leftovers, e.g.
 * free's). The first 40 differences are logged, a summary every 10 s; the machine state after the call is the
 * original's. Limits: guest callees run twice (the cast, the growths and deletes, the slow paths of the second
 * run when the first resolved nothing), so a callee that is not a function of its inputs (a hand-over that
 * lets another thread change the effect or its resource between the runs, a pending resource reload whose
 * lookups move a smart pointer on at every call) reads as a mismatch; the back-edge counter is not compared.
 * Nested calls (another thread during a hand-over of the check) run natively alone. */
typedef struct ck_state {
    uint32_t regs[8];
    int top, cmp;
    uint16_t cw;
    uint64_t masks[2];
    uint32_t object, words[19], count, capacity;
    uint8_t *records;
    uint32_t records_capacity;
    int failed;
} ck_state;

static struct {
    ck_state runs[2];
    int busy;
    uint64_t calls, records, guest_calls, mismatches, register_checks, start_ns;
    unsigned logged;
} ck;

static void ck_capture(ck_state *s, uint32_t self, uint32_t fx)
{
    const uint32_t regs[8] = {g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi};
    memcpy(s->regs, regs, sizeof regs);
    s->top = g_fp_top;
    s->cmp = void_fpu_cmp;
    s->cw = g_fpu_cw;
    s->masks[0] = g_fp_round_mask;
    s->masks[1] = g_fp_store_mask;
    s->object = ld32(self + 0x14u);
    s->failed = 0;
    s->count = s->capacity = 0;
    memset(s->words, 0, sizeof s->words);
    if (!fx) return;
    s->words[0] = ld8(fx + 0xCu) | (uint32_t)ld8(fx + 0x34u) << 8 | (uint32_t)ld8(fx + 0x35u) << 16;
    for (uint32_t i = 0; i < 16u; ++i) s->words[1 + i] = ld32(fx + 0x64u + 4u * i);
    s->words[17] = ld32(fx + 0xB8u);
    s->words[18] = ld32(fx + 0xBCu);
    const uint32_t begin = ld32(fx + 0xA4u);
    s->count = ld32(fx + 0xA8u) - begin;
    s->capacity = ld32(fx + 0xACu) - begin;
    if (s->count > 0x100000u) { s->failed = 1; return; }
    if (s->count > s->records_capacity) {
        uint8_t *bytes = (uint8_t *)realloc(s->records, s->count);
        if (!bytes) { s->failed = 1; return; }
        s->records = bytes;
        s->records_capacity = s->count;
    }
    if (s->count) memcpy(s->records, GPTR(begin), s->count);
}

static void ck_mismatch(const char *what, uint32_t index, uint32_t native, uint32_t original)
{
    ck.mismatches++;
    if (ck.logged < 40) {
        ck.logged++;
        void_log("[spawn-native] check mismatch %s %u: native 0x%08X, original 0x%08X", what, index, native, original);
    }
}

static void ck_compare(int exact)
{
    static const char *const names[8] = {"EAX", "ECX", "EDX", "EBX", "ESP", "EBP", "ESI", "EDI"};
    const ck_state *a = &ck.runs[0], *b = &ck.runs[1];
    for (uint32_t r = exact ? 0 : 3; r < 8; ++r)
        if (a->regs[r] != b->regs[r]) ck_mismatch(names[r], 0, a->regs[r], b->regs[r]);
    if (exact) ck.register_checks++;
    if (a->top != b->top) ck_mismatch("x87 top", 0, (uint32_t)a->top, (uint32_t)b->top);
    if (a->cmp != b->cmp) ck_mismatch("x87 compare", 0, (uint32_t)a->cmp, (uint32_t)b->cmp);
    if (a->cw != b->cw) ck_mismatch("control word", 0, a->cw, b->cw);
    for (uint32_t m = 0; m < 2u; ++m)
        if (a->masks[m] != b->masks[m]) ck_mismatch("x87 mask (low word)", m, (uint32_t)a->masks[m], (uint32_t)b->masks[m]);
    if (a->object != b->object) {
        ck_mismatch("effect object", 0, a->object, b->object);
        return;
    }
    for (uint32_t i = 0; i < 19u; ++i)
        if (a->words[i] != b->words[i]) ck_mismatch(i == 0 ? "effect bytes" : i < 17 ? "transform" : "wrap cell", i, a->words[i], b->words[i]);
    if (a->failed || b->failed) {
        ck_mismatch("instances (not captured)", 0, a->count, b->count);
        return;
    }
    if (a->count != b->count) ck_mismatch("instance bytes", 0, a->count, b->count);
    if (a->capacity != b->capacity) ck_mismatch("instance capacity", 0, a->capacity, b->capacity);
    /* a record's second word is the flag byte under the upper bytes of the temporary vector's end pointer
     * (the frame slot the byte is stored into): only the byte is a result, the pointer is the run's allocation */
    const uint32_t bytes = a->count < b->count ? a->count : b->count;
    for (uint32_t at = 0; at + 4u <= bytes; at += 4u) {
        uint32_t x, y;
        memcpy(&x, a->records + at, 4);
        memcpy(&y, b->records + at, 4);
        const uint32_t mask = (at / 4u) % 3u == 1u ? 0xFFu : 0xFFFFFFFFu;
        if ((x ^ y) & mask) {
            ck_mismatch("instance word", at / 4u, x, y);
            break;
        }
    }
}

static void ps_check(void)
{
    if (ck.busy) {
        ps_spawn(NULL);
        return;
    }
    ck.busy = 1;
    const uint32_t self = g_ecx;
    const uint32_t in_regs[8] = {g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi};
    const uint32_t in_flags[4] = {g_flag_k, g_flag_a, g_flag_b, g_flag_cf};
    const int in_cmp = void_fpu_cmp, in_top = g_fp_top;
    const uint16_t in_cw = g_fpu_cw, in_sw = g_fpu_sw, in_tw = g_fpu_tw;
    const unsigned in_bias = g_fpu_top_bias;
    const uint64_t in_round = g_fp_round_mask, in_store = g_fp_store_mask;
#ifdef RECOMP_X87_WINDOW
    const int in_sp = g_fp_sp;
    double in_st[RECOMP_X87_SLOTS];
    int64_t in_i64[RECOMP_X87_SLOTS];
    memcpy(in_st, g_st_win, sizeof in_st);
    memcpy(in_i64, g_st_i64_win, sizeof in_i64);
#else
    double in_st[8];
    int64_t in_i64[8];
    memcpy(in_st, g_st, sizeof in_st);
    memcpy(in_i64, g_st_i64, sizeof in_i64);
#endif
    ps_report report = {0, 0, 0};
    ps_spawn(&report);
    ck_capture(&ck.runs[0], self, report.fx);
    g_eax = in_regs[0]; g_ecx = in_regs[1]; g_edx = in_regs[2]; g_ebx = in_regs[3];
    g_esp = in_regs[4]; g_ebp = in_regs[5]; g_esi = in_regs[6]; g_edi = in_regs[7];
    g_flag_k = in_flags[0]; g_flag_a = in_flags[1]; g_flag_b = in_flags[2]; g_flag_cf = in_flags[3];
    void_fpu_cmp = in_cmp;
    g_fp_top = in_top;
    g_fpu_cw = in_cw;
    g_fpu_sw = in_sw;
    g_fpu_tw = in_tw;
    g_fpu_top_bias = in_bias;
    g_fp_round_mask = in_round;
    g_fp_store_mask = in_store;
#ifdef RECOMP_X87_WINDOW
    g_fp_sp = in_sp;
    memcpy(g_st_win, in_st, sizeof in_st);
    memcpy(g_st_i64_win, in_i64, sizeof in_i64);
#else
    memcpy(g_st, in_st, sizeof in_st);
    memcpy(g_st_i64, in_i64, sizeof in_i64);
#endif
    sub_00B10030();
    ck_capture(&ck.runs[1], self, report.fx);
    ck.calls++;
    ck.records += ck.runs[1].count / 12u;
    ck.guest_calls += report.calls;
    ck_compare(report.exact);
    const uint64_t now = void_perf_now_ns();
    if (!ck.start_ns) ck.start_ns = now;
    if (now - ck.start_ns >= 10000000000ull) {
        void_log("[spawn-native] check: %llu calls, %llu instances, %llu mismatches (%llu with EAX ECX EDX compared), "
                 "%llu guest calls of the native runs", (unsigned long long)ck.calls, (unsigned long long)ck.records,
                 (unsigned long long)ck.mismatches, (unsigned long long)ck.register_checks,
                 (unsigned long long)ck.guest_calls);
        ck.start_ns = now;
    }
    ck.busy = 0;
}

/* ---------------------------------------------------------------- mode */
static int live_read(char *first)
{
    char path[1024];
    const char *directory = void_data_dir();
    int length = directory ? snprintf(path, sizeof path, "%s/native-spawn-live", directory) : -1;
    if (length < 0 || (size_t)length >= sizeof path) return 0;
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
    int c = fgetc(file);
    fclose(file);
    *first = c == EOF ? 0 : (char)c;
    return 1;
}

/* 1 native, 0 the original, 2 the check (the live file only) */
static int spawn_mode(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    static _Atomic(int) live = -2;            /* -2 not looked at, -1 no live file, else the mode */
    static _Atomic(uint64_t) next_read;
    const int original = void_native_mode_get(&cache, "native-spawn-original",
                                              "[spawn-native] original=%d (cached for this process)");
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
    if (next != choice) void_log("[spawn-native] live mode=%d", next);
    __c11_atomic_store(&live, next, __ATOMIC_RELEASE);
    return next;
}

/* --------------------------------------------------------------- hook */
/* thiscall (animator), reached through its vtable with the caller's registers in the globals */
static void spawn_hook(void)
{
    const int mode = spawn_mode();
    if (mode == 2) {
        ps_check();
        return;
    }
    if (mode) {
        ps_spawn(NULL);
        return;
    }
    sub_00B10030();
}

void void_particle_spawn_native_init(void)
{
    void_dispatch_add(PS_ENTRY, spawn_hook);
    void_log("[spawn-native] spawn update hook at 0x%08X", PS_ENTRY);
}
