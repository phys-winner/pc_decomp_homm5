/* Native Lua 4.0-family interpreter over the guest32 state the three
 * HoMM5 VMs already use (ToE sub_004C8CB0, Vanilla sub_004A8980, HoF
 * sub_008CB7A0). Dispatch, PC and stack traffic are native. Allocation,
 * tables, calls, tag methods, GC and non-number arithmetic stay in the
 * original helpers via the runtime dispatch bridge. Numeric fast paths use the same
 * IEEE operations the lifted x87 model uses (fld/fadd/fstp on doubles),
 * not a separate fast-math guess.
 *
 * MULT_RET is 511 (0x1FF). A branch displacement is (instr>>6) - (2^25-1),
 * added to the PC the fetch already stored as pc+1. JMP is that sum.
 * Failure is state+0x30 plus a normal return.
 * Each opcode backedge calls host_backedge. That is the same hand-off as
 * RECOMP_BACKEDGE: every RECOMP_YIELD_EVERY iterations, if recomp_yield_hook
 * is set. 65536 matches android/runtime/recomp_types.h. It is not a Lua 5
 * yield and it is not a per-opcode lock drop.
 * The guest SEH record is the original three dwords on the guest stack
 * (saved FS, filter VA, state -1). This file does not install that filter
 * as a host exception handler.
 */
#define RECOMP_GENERATED_CODE 1
#define RECOMP_LOCAL_REGS 1
#include "host.h"
#include "lua_vm.h"
#include <string.h>

#define NIL_TAG 1u

typedef struct Ed {
    uint32_t counter, filter, cold_a, cold_b, cold_c, cold_str, cold_obj, cold_push;
    uint32_t ret, call, getg, gett, gc, newt, setg, sett, map, setlist, setmap;
    uint32_t tonum, arith, powtm, err, concat, eq, ord, lfor, clos;
    uint32_t c_not, c_zero;
    uint32_t str_pow, str_fp0, str_fp1, str_fp2, str_fl, str_lfor, lfor_abs;
} Ed;

static const Ed EDS[3] = {
    { 0xFD3F90, 0x00D94F6A, 0x8C9750, 0x8C9630, 0x8C9190, 0x00E160DC, 0x00FF540C, 0x00403550,
      0x4C80A0, 0x9AC3E0, 0x4C8330, 0x4C81C0, 0x464A00, 0xC67690, 0x4C88D0, 0x4C8740,
      0x4C09A0, 0x4C0C30, 0x4C0B10, 0x4C7E10, 0x4C7F20, 0x4C7E90, 0x9ACA70, 0x4C8480,
      0xB9C470, 0x4C7F50, 0x4C0C60, 0x4C81A0, 0xE12E00, 0xE0BE18,
      0xE160C8, 0xE160AC, 0xE1608C, 0xE16064, 0xE16044, 0xE16028, 0xF76A98 },
    { 0xF946D4, 0x00C8FEEA, 0xA6B7C0, 0xA6B6A0, 0xA6B200, 0x00DF2F88, 0x0109A9B4, 0x00439B10,
      0x4A7D70, 0xBE0AE0, 0x4A8000, 0x4A7E90, 0x4A7490, 0xACBC70, 0x4A85A0, 0x4A8410,
      0x4A9A40, 0x4A9C10, 0x4A9B90, 0x4A7AE0, 0x4A7BF0, 0x4A7B60, 0xBE1170, 0x4A8150,
      0xBE1610, 0x4A7C20, 0x4A9C40, 0x4A7E70, 0xDF05D8, 0xDE3860,
      0xDF2F74, 0xDF2F58, 0xDF2F38, 0xDF2F10, 0xDF2EF0, 0xDF2ED4, 0xF34180 },
    { 0xF8EAE8, 0x00C922CA, 0x856110, 0x855FF0, 0x855B50, 0x00E0C814, 0x00F6EED0, 0x0044A490,
      0x8CAB90, 0xAA7BC0, 0x8CAE20, 0x8CACB0, 0x93E070, 0xB9C650, 0x8CB3C0, 0x8CB230,
      0x8CC890, 0x8CCA60, 0x8CC9E0, 0x8CA900, 0x8CAA10, 0x8CA980, 0xAA8250, 0x8CAF70,
      0xC04BB0, 0x8CAA40, 0x8CCA90, 0x8CAC90, 0xDC64D8, 0xDBB148,
      0xE0C800, 0xE0C7E4, 0xE0C7C4, 0xE0C79C, 0xE0C77C, 0xE0C760, 0xF27820 },
};

#define MULT_RET 0x1FFu
#define SBIAS 0x01FFFFFFu

static int fcmp_ord(double a, double b) {
    return a < b ? -1 : a > b ? 1 : a == b ? 0 : 2;
}
static uint32_t fsw_of(int cmp) {
    if (cmp == 2) return 0x4500u;
    if (cmp < 0) return 0x0100u;
    if (cmp == 0) return 0x4000u;
    return 0;
}
/* The lifted VM leaves the architectural file in the 8-slot model: a balanced
 * fld/fstp rotates the popped value into st(7), and fstp st(0) is fp_occupy
 * plus pop. Guest results already match; these sequences keep g_st, the
 * integer shadows and g_fp_top identical to that body. */
static void lua_fld_fstp(double v) {
    fp_push(v);
    fp_pop();
}
static void lua_fchs_fstp(double v) {
    fp_push(v);
    lift32_shadow_sign(&g_st_i64[0], 0);
    _st[0] = -_st[0];
    fp_pop();
}
static double lua_stack_binop(int op, double x, double y) {
    /* st(0) is the second load. A C `y + x` is not that instruction: two
     * NaNs keep a different operand. The fstp value is this result. */
    fp_push(x);
    fp_push(y);
    if (op == 25 || op == 27) fp_xch(1); /* fsub/fdiv reverse the loaded pair */
    g_st_i64[0] = 0;
    if (op == 23) _st[0] += _st[1];
    else if (op == 25) _st[0] -= _st[1];
    else if (op == 26) _st[0] *= _st[1];
    else _st[0] /= _st[1];
    _st[0] = fp_pc(_st[0]);
    double out = fp_pop();
    fp_occupy(0);
    fp_pop();
    return out;
}
static double lua_stack_addi(double y, double k) {
    fp_push(y);
    fp_push(k);
    g_st_i64[0] = 0;
    _st[0] += _st[1];
    _st[0] = fp_pc(_st[0]);
    double out = fp_pop();
    fp_occupy(0);
    fp_pop();
    return out;
}
static uint32_t lua_fcomp(double a, double b) {
    fp_push(a);
    _fpu_cmp = FPU_CMP(_st[0], b);
    fp_pop();
    return lift32_status();
}
/* FORLOOP: fld step; fadd index; fst index; fld step; fcomp 0; fcomp limit.
 * The sum stays live under the step compare, so two free fcomps are not the
 * same file. */
static void lua_forloop_fpu(double step, double idx, double lim, double zero,
                            uint32_t *sw_step, uint32_t *sw_idx, double *stored) {
    fp_push(step);
    g_st_i64[0] = 0;
    _st[0] += idx;
    _st[0] = fp_pc(_st[0]);
    *stored = _st[0];
    fp_push(step);
    _fpu_cmp = FPU_CMP(_st[0], zero);
    fp_pop();
    *sw_step = lift32_status();
    _fpu_cmp = FPU_CMP(_st[0], lim);
    fp_pop();
    *sw_idx = lift32_status();
}
/* Last values published to the helper-visible globals. One automatic
 * Ctx per lua_vm_execute invocation. A nested execute has its own Ctx.
 * A file-static Ctx is shared across recursion and threads. */
typedef struct Ctx {
    uint32_t seen_ebx, seen_ebp, seen_esi, seen_edi;
} Ctx;
static void host_backedge(Ctx *cx) {
    int handing_over = recomp_yield_hook && g_backedges + 1 >= RECOMP_YIELD_EVERY;
    RECOMP_REGS_LOCALS
#ifdef RECOMP_YIELD_ON_WAITERS
    handing_over = handing_over && g_mach_waiters != 0;
#endif
    RECOMP_BACKEDGE();
    RECOMP_REGS_OUT();
    if (handing_over) {
        cx->seen_ebx = g_ebx; cx->seen_ebp = g_ebp;
        cx->seen_esi = g_esi; cx->seen_edi = g_edi;
    }
}
/* Bits: eax ecx edx ebx esp ebp esi edi = 0x01..0x80.
 * 0x17 is eax|ecx|edx|esp. Sites that add a bit: cold-a ebx 0x1F,
 * pow esi 0x57, gettable/settable/error ebp 0x37, arith ebp|edi 0xB7
 * reloaded as ebp 0x37. A bit left out keeps the last published value
 * in this invocation's Ctx, which is what RECOMP_CALL_P does with the
 * caller's unpublished register. */
static void ncall(Ctx *cx, uint32_t va) {
    uint32_t pub = 0x17u, rel = 0x17u;
    if (va == 0x8C9750u || va == 0xA6B7C0u || va == 0x856110u) pub = 0x1Fu;
    else if (va == 0x4C7E90u || va == 0x4A7B60u || va == 0x8CA980u) pub = 0x57u;
    else if (va == 0x4C7F20u || va == 0x4A7BF0u || va == 0x8CAA10u) { pub = 0xB7u; rel = 0x37u; }
    else if (va == 0x4C81C0u || va == 0x4A7E90u || va == 0x8CACB0u
          || va == 0x4C8740u || va == 0x4A8410u || va == 0x8CB230u
          || va == 0x9ACA70u || va == 0xBE1170u || va == 0xAA8250u) {
        pub = rel = 0x37u;
    }
    uint32_t lb = g_ebx, lp = g_ebp, ls = g_esi, ld = g_edi;
    if (pub & 0x08u) cx->seen_ebx = g_ebx; else g_ebx = cx->seen_ebx;
    if (pub & 0x20u) cx->seen_ebp = g_ebp; else g_ebp = cx->seen_ebp;
    if (pub & 0x40u) cx->seen_esi = g_esi; else g_esi = cx->seen_esi;
    if (pub & 0x80u) cx->seen_edi = g_edi; else g_edi = cx->seen_edi;
    g_esp -= 4;
    MEM32(g_esp) = RECOMP_RETADDR;
    /* RECOMP_ICALL's dispatch bridge, after publishing the verified helper
     * masks above. No helper consumes incoming integer flags. A full register
     * publication here would expose this invocation's private callee saves. */
    void_resolve(va)();
    if (rel & 0x08u) cx->seen_ebx = g_ebx; else g_ebx = lb;
    if (rel & 0x20u) cx->seen_ebp = g_ebp; else g_ebp = lp;
    if (rel & 0x40u) cx->seen_esi = g_esi; else g_esi = ls;
    if (rel & 0x80u) cx->seen_edi = g_edi; else g_edi = ld;
}

static uint32_t rd32(uint32_t a) { return MEM32(a); }
static void wr32(uint32_t a, uint32_t v) { MEM32(a) = v; }
static double rdd(uint32_t a) { double d; memcpy(&d, (void *)ADDR(a), 8); return d; }
static void wrd(uint32_t a, double d) { memcpy((void *)ADDR(a), &d, 8); }
static void copy16(uint32_t d, uint32_t s) {
    wr32(d, rd32(s)); wr32(d + 4, rd32(s + 4));
    wr32(d + 8, rd32(s + 8)); wr32(d + 12, rd32(s + 12));
}
static int32_t sex_s(uint32_t instr) { return (int32_t)((instr >> 6) - SBIAS); }

static void epilogue(uint32_t counter, uint32_t frame_esp_slot) {
    uint32_t fs = rd32(frame_esp_slot);
    wr32(counter, rd32(counter) - 1);
    g_edi = rd32(g_esp); g_esp += 4;
    wr32(g_fs_base, fs);
    g_esi = rd32(g_esp); g_esp += 4;
    g_ebp = rd32(g_esp); g_esp += 4;
    g_ebx = rd32(g_esp); g_esp += 4;
    g_esp = g_ebp;
    g_ebp = rd32(g_esp); g_esp += 4;
    g_esp += 4; /* ret */
}

static void lua_vm_execute(void) {
    const Ed *e = &EDS[LUA_VM_EDITION];
    Ctx cx;
    cx.seen_ebx = g_ebx; cx.seen_ebp = g_ebp;
    cx.seen_esi = g_esi; cx.seen_edi = g_edi;
    /* Guest frame identical to the MSVC prologue. Filter VA is data. */
    g_esp -= 4; wr32(g_esp, g_ebp);
    g_ebp = g_esp;
    g_esp &= 0xFFFFFFF8u;
    g_esp -= 4; wr32(g_esp, 0xFFFFFFFFu);
    g_esp -= 4; wr32(g_esp, e->filter);
    g_eax = rd32(g_fs_base);
    g_esp -= 4; wr32(g_esp, g_eax);
    wr32(g_fs_base, g_esp);
    g_esp -= 0x34;
    g_esp -= 4; wr32(g_esp, g_ebx);
    g_esp -= 4; wr32(g_esp, g_ebp);
    g_esp -= 4; wr32(g_esp, g_esi);
    g_esp -= 4; wr32(g_esp, g_edi);
    g_edi = 1;
    wr32(e->counter, rd32(e->counter) + g_edi);
    g_esi = g_ecx;
    g_eax = rd32(g_esi + 0x10);
    wr32(g_esp + 0x4C, 0);
    if (MEM8(g_eax + 0x30) != 0) {
        g_esp -= 4; wr32(g_esp, e->cold_push);
        g_esp -= 4; wr32(g_esp, e->cold_str);
        g_eax = g_esp + 0x1C;
        g_esp -= 4; wr32(g_esp, g_eax);
        g_ecx = e->cold_obj;
        wr32(g_esp + 0x20, g_edi);
        ncall(&cx, e->cold_a);
        g_ecx = g_eax;
        ncall(&cx, e->cold_b);
        g_ecx = g_eax;
        ncall(&cx, e->cold_c);
        epilogue(e->counter, g_esp + 0x44);
        return;
    }
    g_ebx = g_eax + 0x0C;
    for (;;) {
        uint32_t st, top, fr, proto, code, instr, op, pc_slot;
        int32_t sdisp;
        if ((int32_t)rd32(g_esi + 0x50) <= 0 && (int32_t)rd32(g_eax + 0x2C) > 0) break;
        if (rd32(g_eax + 0x20) == rd32(g_eax + 0x24)) break;
        fr = rd32(g_eax + 0x24);
        proto = rd32(rd32(g_esi + 0x74) + rd32(fr - 0x14) * 8 + 4);
        code = rd32(proto + 0x1C);
        instr = rd32(code + rd32(fr - 8) * 4);
        g_ebp = fr - 0x14;
        wr32(g_ebp + 0x0C, rd32(fr - 8) + 1);
        op = instr & 0x3F;
        g_edi = instr;
        if (op > 0x30) break;
        st = rd32(g_esi + 0x10);
        top = rd32(g_ebx);
        pc_slot = g_ebp + 0x0C;
        g_edx = rd32(pc_slot); /* fetch left edx = pc+1 */
        g_ecx = proto;         /* fetch left ecx = proto */
        sdisp = sex_s(instr);
#define SLOT(i) (rd32(st + 0x14) + (uint32_t)(i) * 16u)
#define BASE() rd32(g_ebp + 8)
        switch (op) {
        case 0: /* END */
            g_edx = top; g_ecx = g_esi; ncall(&cx, e->ret); break;
        case 1: /* RETURN nresults in B, base-relative */
            g_edx = (instr >> 6) + BASE(); g_ecx = g_esi; ncall(&cx, e->ret); break;
        case 2: { /* CALL */
            uint32_t n = (instr >> 6) & MULT_RET;
            if (n == MULT_RET) n = 0xFFFFFFFFu;
            g_edx = (instr >> 15) + BASE();
            g_eax = n;
            g_esp -= 4; wr32(g_esp, g_eax);
            g_ecx = g_esi; ncall(&cx, e->call); break;
        }
        case 3: { /* TAILCALL */
            uint32_t base = BASE();
            g_ebp = base;
            g_edx = (instr >> 15) + base;
            g_esp -= 4; wr32(g_esp, 0xFFFFFFFFu);
            g_ecx = g_esi; ncall(&cx, e->call);
            g_edx = ((instr >> 6) & MULT_RET) + base;
            g_ecx = g_esi; ncall(&cx, e->ret); break;
        }
        case 4: { /* PUSHNIL. B==0 still stores one (do/while). */
            uint32_t n = instr >> 6;
            uint32_t tag = NIL_TAG;
            do {
                host_backedge(&cx);
                uint32_t a = SLOT(top);
                top++; wr32(g_ebx, top);
                wr32(a, tag);
                n--;
            } while ((int32_t)n > 0);
            break;
        }
        case 5: wr32(g_ebx, top - (instr >> 6)); break;
        case 6: { /* PUSHINT */
            int32_t k = sex_s(instr);
            wr32(g_esp + 0x14, (uint32_t)k);
            wr32(SLOT(top), 2);
            lua_fld_fstp((double)k);
            wrd(SLOT(top) + 8, (double)k);
            wr32(g_ebx, top + 1); break;
        }
        case 7: { /* PUSHSTRING */
            uint32_t str = rd32(rd32(proto + 0x48) + (instr >> 6) * 4);
            uint32_t a = SLOT(top);
            wr32(a, 3); wr32(a + 8, str); wr32(g_ebx, top + 1); break;
        }
        case 8: { /* PUSHNUM */
            double d = rdd(rd32(proto + 4) + (instr >> 6) * 8);
            lua_fld_fstp(d);
            wr32(SLOT(top), 2); wrd(SLOT(top) + 8, d); wr32(g_ebx, top + 1); break;
        }
        case 9: { /* PUSHNEGNUM */
            double d = rdd(rd32(proto + 4) + (instr >> 6) * 8);
            lua_fchs_fstp(d);
            wr32(SLOT(top), 2); wrd(SLOT(top) + 8, -d); wr32(g_ebx, top + 1); break;
        }
        case 10: { /* PUSHUPVALUE */
            uint32_t cl = rd32(rd32(g_esi + 0x84) + rd32(g_ebp + 4) * 8 + 4);
            uint32_t src = rd32(cl + 0x0C) + (instr >> 6) * 16;
            copy16(SLOT(top), src); wr32(g_ebx, top + 1); break;
        }
        case 11: { /* GETLOCAL */
            copy16(SLOT(top), SLOT((instr >> 6) + BASE()));
            wr32(g_ebx, top + 1); break;
        }
        case 12: { /* GETGLOBAL */
            g_ebp = SLOT(top);
            g_edx = rd32(rd32(proto + 0x48) + (instr >> 6) * 4);
            g_ecx = g_esi; ncall(&cx, e->getg);
            copy16(g_ebp, g_eax);
            wr32(g_ebx, rd32(g_ebx) + 1); break;
        }
        case 13: { /* GETTABLE */
            uint32_t dest = SLOT(top - 2);
            g_edx = top - 2; g_ecx = g_esi; ncall(&cx, e->gett);
            copy16(dest, g_eax); wr32(g_ebx, top - 1); break;
        }
        case 14: { /* GETDOTTED: push kstr then gettable */
            uint32_t str = rd32(rd32(proto + 0x48) + (instr >> 6) * 4);
            wr32(SLOT(top), 3); wr32(SLOT(top) + 8, str); top++; wr32(g_ebx, top);
            { uint32_t dest = SLOT(top - 2);
              g_edx = top - 2; g_ecx = g_esi; ncall(&cx, e->gett);
              copy16(dest, g_eax); wr32(g_ebx, top - 1); }
            break;
        }
        case 15: { /* GETINDEXED: push local then gettable */
            copy16(SLOT(top), SLOT((instr >> 6) + BASE()));
            top++; wr32(g_ebx, top);
            { uint32_t dest = SLOT(top - 2);
              g_edx = top - 2; g_ecx = g_esi; ncall(&cx, e->gett);
              copy16(dest, g_eax); wr32(g_ebx, top - 1); }
            break;
        }
        case 16: { /* PUSHSELF */
            uint32_t saved = SLOT(top - 1);
            uint32_t str = rd32(rd32(proto + 0x48) + (instr >> 6) * 4);
            uint32_t w0 = rd32(saved), w1 = rd32(saved + 4), w2 = rd32(saved + 8), w3 = rd32(saved + 12);
            wr32(g_esp + 0x30, w0); wr32(g_esp + 0x34, w1); wr32(g_esp + 0x3C, w3);
            g_ebp = w2;
            wr32(SLOT(top), 3); wr32(SLOT(top) + 8, str);
            top++; wr32(g_ebx, top);
            { uint32_t dest = SLOT(top - 2);
              g_edx = top - 2; g_ecx = g_esi; ncall(&cx, e->gett);
              copy16(dest, g_eax); }
            st = rd32(g_esi + 0x10);
            { uint32_t back = SLOT(rd32(g_ebx) - 1);
              wr32(back, rd32(g_esp + 0x30)); wr32(back + 4, rd32(g_esp + 0x34));
              wr32(back + 8, g_ebp); wr32(back + 12, rd32(g_esp + 0x3C)); }
            break;
        }
        case 17: { /* CREATETABLE */
            g_ecx = g_esi; ncall(&cx, e->gc);
            st = rd32(g_esi + 0x10);
            g_ebp = SLOT(rd32(g_ebx));
            g_edx = instr >> 6; g_ecx = g_esi; ncall(&cx, e->newt);
            wr32(g_ebp, 4); wr32(g_ebp + 8, g_eax);
            wr32(g_ebx, rd32(g_ebx) + 1); break;
        }
        case 18: { /* SETLOCAL */
            top--; wr32(g_ebx, top);
            copy16(SLOT((instr >> 6) + BASE()), SLOT(top)); break;
        }
        case 19:
            g_edx = rd32(rd32(proto + 0x48) + (instr >> 6) * 4);
            g_ecx = g_esi; ncall(&cx, e->setg);
            wr32(g_ebx, rd32(g_ebx) + 0xFFFFFFFFu); break;
        case 20: { /* SETTABLE */
            uint32_t a = instr >> 15;
            g_edx = top - a;
            g_esp -= 4; wr32(g_esp, g_edx + 1);
            g_ecx = g_esi; ncall(&cx, e->sett);
            /* The setter leaves stack cleanup to the opcode (ToE 004C91A9).
             * B is the pop count; reread top after possible Lua callbacks. */
            wr32(g_ebx, rd32(g_ebx) - ((instr >> 6) & MULT_RET));
            break;
        }
        case 21: { /* SETLIST. B counts items; the helper is called once per item. */
            uint32_t a = instr >> 15;
            uint32_t b = (instr >> 6) & MULT_RET;
            uint32_t c = ((a << 5) - a) * 2u;
            g_ebp = b;
            g_edx = top - b - 1;
            wr32(g_esp + 0x14, c);
            g_esp -= 4; wr32(g_esp, g_edx);
            g_ecx = g_esi; ncall(&cx, e->map);
            wr32(g_esp + 0x18, g_eax);
            while (g_ebp != 0) {
                host_backedge(&cx);
                uint32_t slot, dest;
                wr32(g_ebx, rd32(g_ebx) + 0xFFFFFFFFu);
                st = rd32(g_esi + 0x10);
                dest = rd32(g_esp + 0x14) + g_ebp;
                g_edx = rd32(g_esp + 0x14);
                wr32(g_esp + 0x1C, rd32(st + 0x14));
                g_ecx = rd32(g_esp + 0x18);
                g_esp -= 4; wr32(g_esp, dest);
                ncall(&cx, e->setlist);
                slot = rd32(g_ebx) * 16u + rd32(g_esp + 0x1C);
                copy16(g_eax, slot);
                g_ebp -= 1;
            }
            break;
        }
        case 22: { /* SETMAP. B is the pair count. */
            uint32_t b = instr >> 6;
            g_edi = b;
            g_ecx = top - (b + b) - 1;
            g_esp -= 4; wr32(g_esp, g_ecx);
            g_ecx = g_esi; ncall(&cx, e->map);
            if (g_edi != 0) {
                g_eax = g_eax + 4;
                wr32(g_esp + 0x1C, g_eax);
                g_ebp = g_edi;
                do {
                    host_backedge(&cx);
                    uint32_t slot, src;
                    wr32(g_ebx, rd32(g_ebx) + 0xFFFFFFFEu);
                    st = rd32(g_esi + 0x10);
                    slot = rd32(g_ebx) * 16u + rd32(st + 0x14);
                    g_edx = rd32(g_esi + 0x10);
                    g_ecx = rd32(g_esp + 0x1C);
                    g_esp -= 4; wr32(g_esp, slot);
                    ncall(&cx, e->setmap);
                    src = (rd32(g_ebx) + 1u) * 16u + rd32(st + 0x14);
                    copy16(g_eax, src);
                    g_ebp -= 1;
                } while (g_ebp != 0);
            }
            break;
        }
        case 23: case 25: case 26: case 27: { /* ADD SUB MUL DIV */
            uint32_t x = SLOT(top - 2), y = SLOT(top - 1);
            int xt = (int)rd32(x), yt = (int)rd32(y);
            if (op == 23 || op == 25) g_edx = st;
            if (xt != 2) {
                g_ecx = x; ncall(&cx, e->tonum);
                if (g_eax != 0) goto bin_tm;
            }
            st = rd32(g_esi + 0x10); top = rd32(g_ebx);
            y = SLOT(top - 1); x = SLOT(top - 2);
            if ((int)rd32(y) != 2) {
                g_ecx = y; ncall(&cx, e->tonum);
                if (g_eax != 0) goto bin_tm;
            }
            st = rd32(g_esi + 0x10); top = rd32(g_ebx);
            x = SLOT(top - 2); y = SLOT(top - 1);
            {
                double xv = rdd(x + 8), yv = rdd(y + 8);
                double r = lua_stack_binop(op, xv, yv);
                wr32(x, 2); wrd(x + 8, r); wr32(g_ebx, top - 1);
            }
            break;
        bin_tm:
            g_edi = rd32(g_ebx);
            g_eax = (op == 23) ? 5u : (op == 25) ? 6u : (op == 26) ? 7u : 8u;
            g_ecx = g_esi; ncall(&cx, e->arith);
            wr32(g_ebx, rd32(g_ebx) + 0xFFFFFFFFu);
            break;
        }
        case 24: { /* ADDI: number + signed B, no pop */
            uint32_t y = SLOT(top - 1);
            int32_t k = sex_s(instr);
            if ((int)rd32(y) != 2) {
                g_ecx = y; ncall(&cx, e->tonum);
                if (g_eax != 0) {
                    st = rd32(g_esi + 0x10); top = rd32(g_ebx);
                    lua_fld_fstp((double)k);
                    wr32(SLOT(top), 2); wrd(SLOT(top)+8, (double)k);
                    g_edi = top + 1;
                    g_eax = 5; g_ecx = g_esi; ncall(&cx, e->arith);
                    break;
                }
                st = rd32(g_esi + 0x10); y = SLOT(rd32(g_ebx) - 1);
            }
            wr32(y, 2); wrd(y + 8, lua_stack_addi(rdd(y + 8), (double)k));
            break;
        }
        case 28: { /* POW */
            g_eax = top;
            g_esp -= 4; wr32(g_esp, 9);
            ncall(&cx, e->powtm);
            if (g_eax == 0) { g_edx = e->str_pow; g_ecx = g_esi; ncall(&cx, e->err); }
            wr32(g_ebx, rd32(g_ebx) + 0xFFFFFFFFu);
            break;
        }
        case 29: { /* CONCAT, then top += 1-B and the GC tick */
            uint32_t b = instr >> 6;
            g_eax = top;
            g_esp -= 4; wr32(g_esp, g_eax);
            g_edx = b; g_ecx = g_esi; ncall(&cx, e->concat);
            wr32(g_ebx, rd32(g_ebx) + (1u - b));
            g_ecx = g_esi; ncall(&cx, e->gc);
            break;
        }
        case 30: { /* MINUS */
            uint32_t y = SLOT(top - 1);
            g_edx = st;
            if ((int)rd32(y) == 2 || (g_ecx = y, ncall(&cx, e->tonum), g_eax == 0)) {
                st = rd32(g_esi + 0x10); top = rd32(g_ebx); y = SLOT(top - 1);
                lua_fchs_fstp(rdd(y + 8));
                wr32(y, 2); wrd(y + 8, -rdd(y + 8));
            } else {
                wr32(SLOT(top), 1);
                g_edx = rd32(st + 0x14);
                g_edi = top + 1;
                g_eax = 0x0A; g_ecx = g_esi; ncall(&cx, e->arith);
            }
            break;
        }
        case 31: { /* NOT: nil -> const 1.0 number, else nil */
            uint32_t y = SLOT(top - 1);
            if ((int)rd32(y) == 1) {
                double one = rdd(e->c_not);
                lua_fld_fstp(one);
                wr32(y, 2); wrd(y + 8, one);
            } else wr32(y, 1);
            break;
        }
        case 32: case 33: { /* JMPNE / JMPEQ */
            top -= 2; wr32(g_ebx, top);
            g_ecx = SLOT(top); g_edx = g_ecx + 0x10; ncall(&cx, e->eq);
            if (op == 32) { if (g_eax == 0) wr32(pc_slot, rd32(pc_slot) + (uint32_t)sdisp); }
            else if (g_eax != 0) wr32(pc_slot, rd32(pc_slot) + (uint32_t)sdisp);
            break;
        }
        case 34: case 35: case 36: case 37: {
            int jump_if_nz = (op == 34 || op == 36);
            top -= 2; wr32(g_ebx, top);
            if (op == 34 || op == 37) {
                g_edx = top; g_eax = top + 2; g_ecx = top + 1;
                g_esp -= 4; wr32(g_esp, g_eax);
                g_esp -= 4; wr32(g_esp, g_ecx);
            } else {
                g_eax = top; g_edx = top + 1;
                g_esp -= 4; wr32(g_esp, top + 2);
                g_esp -= 4; wr32(g_esp, g_eax);
            }
            g_ecx = g_esi; ncall(&cx, e->ord);
            if (jump_if_nz) { if (g_eax != 0) wr32(pc_slot, rd32(pc_slot) + (uint32_t)sdisp); }
            else if (g_eax == 0) wr32(pc_slot, rd32(pc_slot) + (uint32_t)sdisp);
            break;
        }
        case 38: /* JMPT: pop, jump if the value is not nil */
            top--; wr32(g_ebx, top);
            if ((int)rd32(SLOT(top)) != 1)
                wr32(pc_slot, rd32(pc_slot) + (uint32_t)sdisp);
            break;
        case 39: /* JMPF: pop, jump if that value is nil */
            top--; wr32(g_ebx, top);
            if ((int)rd32(SLOT(top)) == 1)
                wr32(pc_slot, rd32(pc_slot) + (uint32_t)sdisp);
            break;
        case 40: /* JMPONT: jump if not nil, else pop */
            if ((int)rd32(SLOT(top - 1)) != 1)
                wr32(pc_slot, rd32(pc_slot) + (uint32_t)sdisp);
            else wr32(g_ebx, top - 1);
            break;
        case 41: /* JMPONF: jump if nil, else pop */
            if ((int)rd32(SLOT(top - 1)) == 1)
                wr32(pc_slot, rd32(pc_slot) + (uint32_t)sdisp);
            else wr32(g_ebx, top - 1);
            break;
        case 42: /* JMP */
            wr32(pc_slot, (uint32_t)((int32_t)rd32(pc_slot) + sdisp));
            break;
        case 43: /* PUSHNILJMP */
            wr32(SLOT(top), NIL_TAG);
            wr32(g_ebx, top + 1);
            wr32(pc_slot, rd32(pc_slot) + 1);
            break;
        case 44: { /* FORPREP */
            uint32_t objs[3];
            uint32_t strs[3];
            int i;
            g_edx = st;
            objs[0] = SLOT(top - 1); objs[1] = SLOT(top - 2); objs[2] = SLOT(top - 3);
            strs[0] = e->str_fp0; strs[1] = e->str_fp1; strs[2] = e->str_fp2;
            for (i = 0; i < 3; i++) {
                if ((int)rd32(objs[i]) == 2) continue;
                g_ecx = objs[i]; ncall(&cx, e->tonum);
                if (g_eax != 0) {
                    g_edx = strs[i]; g_ecx = g_esi; ncall(&cx, e->err);
                }
                st = rd32(g_esi + 0x10); top = rd32(g_ebx);
                objs[0] = SLOT(top - 1); objs[1] = SLOT(top - 2); objs[2] = SLOT(top - 3);
            }
            {
                /* Lifted body 004C9862: fcomp step, 0; test ah, 0x41.
                 * Z (step > 0): fcomp init, lim; test ah, 0x41; Z skips.
                 * NZ (step < 0, step == 0, or unordered): fcomp init, lim;
                 * test ah, 5; jp (even parity of ah&5) continues, else skip.
                 * Skip stores top-3 and adds the displacement. */
                double step = rdd(objs[0] + 8), init = rdd(objs[2] + 8), lim = rdd(objs[1] + 8);
                double zero = rdd(e->c_zero);
                uint32_t sw_step = lua_fcomp(step, zero);
                uint32_t sw_il = lua_fcomp(init, lim);
                int skip;
                if ((sw_step & 0x4100u) == 0) {
                    skip = (sw_il & 0x4100u) == 0;
                } else {
                    uint8_t bits = (uint8_t)((sw_il >> 8) & 5u);
                    int jp = recomp_parity8(bits) != 0;
                    skip = !jp;
                }
                if (skip) { wr32(g_ebx, top - 3); wr32(pc_slot, rd32(pc_slot) + (uint32_t)sdisp); }
            }
            break;
        }
        case 45: { /* FORLOOP */
            uint32_t idx = SLOT(top - 3);
            if ((int)rd32(idx) != 2) {
                g_edx = e->str_fl; g_ecx = g_esi; ncall(&cx, e->err);
            }
            {
                double step = rdd(SLOT(top - 1) + 8);
                double lim = rdd(SLOT(top - 2) + 8);
                double zero = rdd(e->c_zero);
                double v;
                int cont;
                uint32_t sw_step, sw_idx;
                lua_forloop_fpu(step, rdd(idx + 8), lim, zero, &sw_step, &sw_idx, &v);
                wr32(idx, 2);
                wrd(idx + 8, v);
                if ((sw_step & 0x4100u) != 0) {
                    uint32_t ah = (sw_idx >> 8) & 0xFFu;
                    cont = recomp_parity8((uint8_t)(ah & 5u)) != 0;
                } else {
                    cont = (sw_idx & 0x4100u) != 0;
                }
                if (!cont) wr32(g_ebx, top - 3);
                else wr32(pc_slot, rd32(pc_slot) + (uint32_t)sdisp);
            }
            break;
        }
        case 46: { /* LFORPREP: table at top-1, else the edition error string. */
            if ((int)rd32(SLOT(top - 1)) != 4) {
                g_edx = e->str_lfor; g_ecx = g_esi; ncall(&cx, e->err);
            }
            {
                uint32_t res = g_esp + 0x20;
                g_edx = res;
                g_esp -= 4; wr32(g_esp, res);
                g_esp -= 4; wr32(g_esp, e->lfor_abs);
                g_esp -= 4; wr32(g_esp, top - 1);
                g_ecx = g_esi; ncall(&cx, e->map);
                g_ecx = g_eax; ncall(&cx, e->lfor);
                if (rd32(res) == 0) {
                    wr32(g_ebx, rd32(g_ebx) + 0xFFFFFFFFu);
                    wr32(pc_slot, rd32(pc_slot) + (uint32_t)sdisp);
                } else {
                    uint32_t topn = rd32(g_ebx) + 2;
                    uint32_t base = rd32(rd32(g_esi + 0x10) + 0x14);
                    wr32(g_ebx, topn);
                    copy16((topn - 2) * 16u + base, rd32(res));
                    copy16((topn - 1) * 16u + base, rd32(res + 4));
                }
            }
            break;
        }
        case 47: { /* LFORLOOP */
            uint32_t res = g_esp + 0x28;
            uint32_t stptr, idx;
            g_esp -= 4; wr32(g_esp, res);
            st = rd32(g_esi + 0x10);
            idx = top - 3;
            stptr = (top - 2) * 16u + rd32(st + 0x14);
            g_edx = stptr;
            g_esp -= 4; wr32(g_esp, stptr);
            g_esp -= 4; wr32(g_esp, idx);
            g_ecx = g_esi; ncall(&cx, e->map);
            g_ecx = g_eax; ncall(&cx, e->lfor);
            if (rd32(res) == 0) wr32(g_ebx, rd32(g_ebx) + 0xFFFFFFFDu);
            else {
                uint32_t topn = rd32(g_ebx);
                uint32_t base = rd32(rd32(g_esi + 0x10) + 0x14);
                copy16((topn - 2) * 16u + base, rd32(res));
                copy16((topn - 1) * 16u + base, rd32(res + 4));
                wr32(pc_slot, rd32(pc_slot) + (uint32_t)sdisp);
            }
            break;
        }
        case 48: { /* CLOSURE */
            uint32_t b = (instr >> 6) & MULT_RET;
            g_edx = rd32(rd32(proto + 0x10) + (instr >> 15) * 4);
            g_esp -= 4; wr32(g_esp, b);
            g_ecx = g_esi; ncall(&cx, e->clos);
            g_ecx = g_esi; ncall(&cx, e->gc);
            break;
        }
        default: break;
        }
#undef SLOT
#undef BASE
        host_backedge(&cx);
        g_eax = rd32(g_esi + 0x10);
        if (MEM8(g_eax + 0x30) != 0) break;
    }
    epilogue(e->counter, g_esp + 0x44);
}

/* Each engine process has its own userdata root and fixes the mode on its first
 * VM invocation. Publish only after the file read and single log are complete.
 * The translated loop is the default (owner decision 2026-12-03); the native VM
 * is a diagnostic opt-in through an empty `lua-native` file. The old
 * `lua-lifted` file is ignored. */
static _Atomic(int) lua_mode = -1;
static int lua_use_lifted(void)
{
    int mode = __c11_atomic_load(&lua_mode, __ATOMIC_ACQUIRE);
    if (mode >= 0) return mode;
    int expected = -1;
    if (__c11_atomic_compare_exchange_strong(&lua_mode, &expected, -2,
            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        char path[1024];
        const char *directory = void_data_dir();
        mode = 1;
        int length = directory ? snprintf(path, sizeof path, "%s/lua-native", directory) : -1;
        if (length >= 0 && (size_t)length < sizeof path) {
            FILE *file = fopen(path, "rb");
            if (file) { mode = 0; fclose(file); }
        }
        void_log("%s", mode ? "Lua VM: lifted (default)" : "Lua VM: native (flag lua-native)");
        __c11_atomic_store(&lua_mode, mode, __ATOMIC_RELEASE);
    } else {
        do { mode = __c11_atomic_load(&lua_mode, __ATOMIC_ACQUIRE); } while (mode < 0);
    }
    return mode;
}

extern void LUA_VM_LIFTED(void);
void LUA_VM_ENTRY(void)
{
    /* The fallback receives the untouched guest call frame, before counter/SEH
     * setup. Its generated body owns the original ret and argument cleanup. */
    if (lua_use_lifted()) LUA_VM_LIFTED();
    else lua_vm_execute();
}
