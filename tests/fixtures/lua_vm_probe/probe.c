/* Synthetic programs, memory and helper spies; no lifted game bodies. */
#include "mini_recomp.h"
void lua_vm_execute(int edition);
extern int production_logs, production_lifted_calls;
#include "lift_tables.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint8_t *g_guest;
uint32_t g_eax, g_ecx, g_edx, g_ebx, g_esp, g_esi, g_edi, g_ebp;
uint32_t g_fs_base;
uint32_t g_flag_k, g_flag_a, g_flag_b, g_flag_cf;
double g_st[8];
int64_t g_st_i64[8];
int g_fp_top;
int void_fpu_cmp;
uint16_t g_fpu_sw, g_fpu_tw = 0xffff;
unsigned g_fpu_top_bias;
uint32_t g_backedges;
uint16_t g_fpu_cw;
uint64_t g_fp_round_mask, g_fp_store_mask;

void lifted_toe(void);
void lifted_van(void);
void lifted_hof(void);

#define GUEST_BYTES 0x02000000u
#define ENG 0x100000u
#define ST  0x200000u
#define STACK 0x300000u
#define FRAME 0x400000u
#define PTAB 0x500000u
#define PROTO 0x510000u
#define CODE 0x520000u
#define KNUM 0x530000u
#define KSTR 0x540000u
#define KPROT 0x550000u
#define CLOS 0x560000u
#define UPS 0x570000u
#define RES 0x600000u
#define NEWSTACK 0x700000u
#define ESP0 0x900000u
#define FS 0x01000000u

static int g_edition;
static int g_realloc;
static int g_pow_eax;
static int g_lfor_mode; /* 0 end, 1 key/value node, 2 end plus fail byte */
static int g_fail_on_error;
static int g_cw_in_helper;
static int g_tonum_rewrite;
static double g_tonum_value;
static int g_reenter;
static int g_nest; /* 1: stub calls original VM; 2: stub calls candidate */
static int g_in_nest;
static int g_same_engine, g_nested_fail;
static int g_lfor_calls;
static int g_fuzz, g_helper_delta, g_helper_fail;
static uint32_t g_result_slot;
void (*recomp_yield_hook)(void);
static int g_in_re;

typedef struct Tr {
    uint32_t va, eax, ecx, edx, esi, ebp, edi;
    uint32_t a0, a1, a2, npush_esp, esp_after, hook;
    uint32_t counter;
} Tr;
static Tr g_tr[64];
static int g_ntr;
static uint32_t g_total_calls;
static uint64_t g_trace_hash;
static uint32_t g_counter_va;

static uint32_t role_counter(void) {
    return g_edition == 0 ? toe_counter : g_edition == 1 ? vanilla_counter : hof_counter;
}

static void invoke_nested(void) {
    uint32_t saved[9] = {g_eax,g_ecx,g_edx,g_ebx,g_esp,g_esi,g_edi,g_ebp,g_fs_base};
    uint32_t eng2 = g_same_engine ? ENG : 0x180000u;
    uint32_t st2=0x280000u, frame2=0x480000u, stack2=0xB80000u;
    uint32_t proto2=0x580000u, code2=0x590000u, ptab2=0x5A0000u;
    uint32_t old_st=MEM32(eng2+0x10), old_pt=MEM32(eng2+0x74);
    uint32_t outer_fs=MEM32(g_fs_base), ctr=role_counter();
    g_in_nest=1;
    MEM32(eng2+0x10)=st2; MEM32(eng2+0x74)=ptab2;
    MEM32(ptab2+4)=proto2; MEM32(proto2+0x1C)=code2;
    MEM32(st2+0x0C)=2; MEM32(st2+0x14)=stack2;
    MEM32(st2+0x20)=frame2; MEM32(st2+0x24)=frame2+0x14;
    MEM32(frame2)=0; MEM32(frame2+4)=0; MEM32(frame2+8)=0; MEM32(frame2+12)=0;
    MEM32(stack2)=4; MEM32(stack2+16)=3;
    MEM32(code2)=13; MEM32(code2+4)=0; /* GETTABLE, END: publishes ebp inside nested VM. */
    g_ecx=eng2; g_esp=saved[4]-4; MEM32(g_esp)=0xDEAD0000u;
    g_ebx=0x11111111u;g_esi=0x22222222u;g_edi=0x33333333u;g_ebp=0x44444444u;
    uint32_t entry_esp=g_esp;
    if (MEM32(ctr)!=1 || outer_fs==0xFFFFFFFFu) g_nested_fail++;
    if (g_nest==1) {
        if (g_edition==0) lifted_toe(); else if (g_edition==1) lifted_van(); else lifted_hof();
    } else lua_vm_execute(g_edition);
    if (g_esp!=entry_esp+4 || g_ebx!=0x11111111u || g_esi!=0x22222222u || g_edi!=0x33333333u
        || g_ebp!=0x44444444u || g_fs_base!=saved[8] || MEM32(g_fs_base)!=outer_fs || MEM32(ctr)!=1) g_nested_fail++;
    MEM32(eng2+0x10)=old_st; MEM32(eng2+0x74)=old_pt;
    g_eax=saved[0]; g_ecx=saved[1]; g_edx=saved[2]; g_ebx=saved[3]; g_esp=saved[4];
    g_esi=saved[5]; g_edi=saved[6]; g_ebp=saved[7]; g_fs_base=saved[8];
    g_in_nest=0;
}

void guest_call_body(uint32_t va) {
    g_total_calls++;
    Tr entry={0}, *t=&entry;
    int record=g_ntr<64;
    uint32_t a0 = MEM32(g_esp + 4), a1 = MEM32(g_esp + 8), a2 = MEM32(g_esp + 12);
    {
        t->va = va; t->eax = g_eax; t->ecx = g_ecx; t->edx = g_edx;
        t->esi = g_esi; t->ebp = g_ebp; t->a0 = a0; t->a1 = a1; t->a2 = a2;
        t->edi=g_edi;
        t->npush_esp = g_esp; t->counter = MEM32(role_counter());
        t->hook = (g_ecx + 0x54u < GUEST_BYTES) ? MEM32(g_ecx + 0x54u) : 0;
    }
    g_esp += 4; /* the callee's ret pops the return address */
    /* Arg bytes from the epilogue `ret N` (esp += 4+N) in the patched
     * helper bodies, all 3 editions, every exit of that function.
     * ret: return, get*, gc, alloc, arith, tonumber, equal, error.
     * ret 4: call, settable, pow, concat, map, setlist, setmap, closure, cold a/b/c.
     * ret 8: order, lfor. Cold a is ret 4, not ret 12: the two later
     * ret 4 calls consume the other two dwords the VM pushed. */
    {
        uint32_t pop = 0;
        if (va == 0x9AC3E0 || va == 0xBE0AE0 || va == 0xAA7BC0) pop = 4;
        else if (va == 0x4C8740 || va == 0x4A8410 || va == 0x8CB230) pop = 4;
        else if (va == 0x4C7E90 || va == 0x4A7B60 || va == 0x8CA980) pop = 4;
        else if (va == 0x4C8480 || va == 0x4A8150 || va == 0x8CAF70) pop = 4;
        else if (va == 0x4C09A0 || va == 0x4A9A40 || va == 0x8CC890) pop = 4;
        else if (va == 0x4C0C30 || va == 0x4A9C10 || va == 0x8CCA60) pop = 4;
        else if (va == 0x4C0B10 || va == 0x4A9B90 || va == 0x8CC9E0) pop = 4;
        else if (va == 0x4C7F50 || va == 0x4A7C20 || va == 0x8CAA40) pop = 8;
        else if (va == 0x4C0C60 || va == 0x4A9C40 || va == 0x8CCA90) pop = 8;
        else if (va == 0x4C81A0 || va == 0x4A7E70 || va == 0x8CAC90) pop = 4;
        else if (va == 0x8C9750 || va == 0xA6B7C0 || va == 0x856110) pop = 4;
        else if (va == 0x8C9630 || va == 0xA6B6A0 || va == 0x855FF0) pop = 4;
        else if (va == 0x8C9190 || va == 0xA6B200 || va == 0x855B50) pop = 4;
        g_esp += pop;
    }
    t->esp_after=g_esp;
    if(record) g_tr[g_ntr++]=*t;
    /* Check every helper invocation, even when a SETLIST/SETMAP exceeds the
     * 64-entry diagnostic buffer. Callee-save inputs are included only when
     * the generated call's publication mask includes them: a scheduler yield
     * publishes dead local registers at different points in the C lowering. */
    int publish_bp=va==0x4C81C0 || va==0x4A7E90 || va==0x8CACB0 ||
        va==0x4C8740 || va==0x4A8410 || va==0x8CB230 ||
        va==0x9ACA70 || va==0xBE1170 || va==0xAA8250 ||
        va==0x4C7F20 || va==0x4A7BF0 || va==0x8CAA10;
    int publish_si=va==0x4C7E90 || va==0x4A7B60 || va==0x8CA980;
    const uint32_t trace_words[]={t->va,t->ecx,t->edx,publish_si?t->esi:0,publish_bp?t->ebp:0,t->a0,t->a1,t->a2,
        t->esp_after,t->hook,t->counter,
        (va==0x4C7F20 || va==0x4A7BF0 || va==0x8CAA10 ||
         va==0x4C7E90 || va==0x4A7B60 || va==0x8CA980)?t->eax:0,
        (va==0x4C7F20 || va==0x4A7BF0 || va==0x8CAA10)?t->edi:0};
    for(unsigned i=0;i<sizeof trace_words/sizeof trace_words[0];i++)
        g_trace_hash=(g_trace_hash^trace_words[i])*1099511628211ull;
    /* Behaviour shared by reference and candidate. */
    /* A real transformed/candidate VM is entered recursively from this callback. */
    if (g_nest && !g_in_nest && (va == 0x9AC3E0 || va == 0xBE0AE0 || va == 0xAA7BC0)) {
        invoke_nested();
    }
    if (g_reenter && !g_in_re && (va == 0x9AC3E0 || va == 0xBE0AE0 || va == 0xAA7BC0)) {
        uint32_t st = MEM32(g_ecx + 0x10);
        g_in_re = 1;
        MEM32(st + 0x24) -= 0x14;
        g_in_re = 0;
    }
    if (va == 0x4C80A0 || va == 0x4A7D70 || va == 0x8CAB90) {
        uint32_t st = MEM32(g_ecx + 0x10);
        MEM32(st + 0x24) -= 0x14;
        g_eax = st;
    } else if (va == 0x4C7E10 || va == 0x4A7AE0 || va == 0x8CA900) {
        if (g_tonum_rewrite && MEM32(g_ecx) != 2) {
            MEM32(g_ecx) = 2;
            memcpy((void *)ADDR(g_ecx + 8), &g_tonum_value, 8);
            g_eax = 0;
        } else g_eax = (MEM32(g_ecx) == 2) ? 0u : 1u;
        if (g_cw_in_helper) fp_set_cw((uint16_t)g_cw_in_helper);
    } else if (va == 0xB9C470 || va == 0xBE1610 || va == 0xC04BB0) {
        g_eax = memcmp((void *)ADDR(g_ecx), (void *)ADDR(g_edx), 16) == 0;
    } else if (va == 0x4C7F50 || va == 0x4A7C20 || va == 0x8CAA40) {
        uint32_t st = MEM32(g_ecx + 0x10);
        uint32_t base = MEM32(st + 0x14);
        uint32_t li = g_edx, ri = a0;
        double L, R;
        memcpy(&L, (void *)ADDR(base + li * 16 + 8), 8);
        memcpy(&R, (void *)ADDR(base + ri * 16 + 8), 8);
        g_eax = (MEM32(base + li * 16) == 2 && MEM32(base + ri * 16) == 2 && L < R) ? 1u : 0u;
    } else if (va == 0x4C7E90 || va == 0x4A7B60 || va == 0x8CA980) {
        g_eax = (uint32_t)g_pow_eax;
    } else if (va == 0x9ACA70 || va == 0xBE1170 || va == 0xAA8250) {
        if (g_fail_on_error) MEM8(MEM32(g_ecx + 0x10) + 0x30) = 1;
        g_eax = 0;
    } else if (va == 0xC67690 || va == 0xACBC70 || va == 0xB9C650) {
        g_eax = 0x610000;
    } else if (va == 0x4C81C0 || va == 0x4A7E90 || va == 0x8CACB0) {
        if (g_realloc) {
            uint32_t st = MEM32(g_ecx + 0x10);
            memcpy((void *)ADDR(NEWSTACK), (void *)ADDR(MEM32(st + 0x14)), 64 * 16);
            MEM32(st + 0x14) = NEWSTACK;
        }
        if(!g_fuzz) {MEM32(RES) = 2; MEM32(RES + 4) = 0; MEM32(RES + 8) = 42; MEM32(RES + 12) = 0;}
        g_eax = RES+(g_fuzz?g_result_slot*16:0);
    } else if (va == 0x4C8330 || va == 0x4A8000 || va == 0x8CAE20) {
        if(!g_fuzz) {MEM32(RES) = 3; MEM32(RES + 8) = 0x99;}
        g_eax = RES+(g_fuzz?g_result_slot*16:0);
    } else if (va == 0x4C81A0 || va == 0x4A7E70 || va == 0x8CAC90) {
        uint32_t st = MEM32(g_ecx + 0x10);
        uint32_t top = MEM32(st + 0x0C);
        if (g_fuzz) {
            uint32_t base = MEM32(st + 0x14);
            memcpy((void *)ADDR(0x6A1000u), (void *)ADDR(base + (top-a0)*16), a0*16);
            top -= a0; /* closure helper captures/pops B upvalues, then pushes */
        }
        uint32_t slot = MEM32(st + 0x14) + top * 16;
        MEM32(slot) = 5; MEM32(slot + 8) = 0x560100;
        MEM32(st + 0x0C) = top + 1;
        g_eax = 0x560100;
    } else if (va == 0x4C09A0 || va == 0x4A9A40 || va == 0x8CC890) {
        /* Verbatim map ABI: engine+94 is a vector of 8-byte descriptors;
         * stack[argument].payload is its index; descriptor+4 is table*. */
        uint32_t st=MEM32(g_ecx+0x10), base=MEM32(st+0x14);
        g_edx=MEM32(base+a0*16+8);
        g_eax=MEM32(MEM32(g_ecx+0x94)+g_edx*8+4);
    } else if (va == 0x4C0C30 || va == 0x4A9C10 || va == 0x8CCA60) {
        g_eax=0x690000u+(a0%512)*16;
    } else if (va == 0x4C0B10 || va == 0x4A9B90 || va == 0x8CC9E0) {
        g_eax=g_fuzz?0x6B0000u+((MEM32(a0+8)^MEM32(a0))%1024)*16:0x694000u;
    } else if (va == 0x4C0C60 || va == 0x4A9C40 || va == 0x8CCA90) {
        /* sub_004C0C60 ret 8. After map's ret 4 the out-pair pointer is
         * arg2 (a1): [0]=key TObject*, [4]=value TObject*. Success points
         * at node+8 and node+0x18 (the helper's eax+8 / eax+0x18). */
        uint32_t out = a1;
        uint32_t node = 0x680000u + (uint32_t)g_lfor_calls*0x40;
        if (out < 0x1000u || out >= GUEST_BYTES - 8) g_eax = 0;
        else if ((g_lfor_mode == 1 && g_lfor_calls < 1) || (g_lfor_mode == 3 && g_lfor_calls < 2)) {
            if(g_ecx!=0x650000u || (MEM32(a0)!=1 && MEM32(a0)!=2 && MEM32(a0)!=3)) g_nested_fail++;
            g_lfor_calls++;
            double one = 1.0;
            memset((void *)ADDR(node), 0, 0x28);
            MEM32(node + 8) = 3; MEM32(node + 12)=0x12345678u; MEM32(node + 16) = 0x11u+(uint32_t)g_lfor_calls;
            MEM32(node + 20)=0x87654321u;
            MEM32(node + 0x18) = 2;
            MEM32(node + 0x1C)=0xABCDEF01u;
            memcpy((void *)ADDR(node + 0x20), &one, 8);
            MEM32(out) = node + 8;
            MEM32(out + 4) = node + 0x18;
            g_eax = node;
        } else {
            MEM32(out) = 0; MEM32(out + 4) = 0;
            if (g_lfor_mode == 2) MEM8(ST + 0x30) = 1;
            g_eax = 0;
        }
    } else if (va == 0x8C9750 || va == 0xA6B7C0 || va == 0x856110) {
        g_eax = 0x10;
    } else if (va == 0x8C9630 || va == 0xA6B6A0 || va == 0x855FF0) {
        g_eax = 0x20;
    } else if (va == 0x8C9190 || va == 0xA6B200 || va == 0x855B50) {
        g_eax = 0x30;
    } else {
        g_eax = 0;
    }
    if (g_fuzz && (va == 0x4C8740 || va == 0x4A8410 || va == 0x8CB230)) {
        uint32_t base=MEM32(ST+0x14), top=MEM32(ST+0x0C);
        memcpy((void *)ADDR(0x6A0000u), (void *)ADDR(base+g_edx*16), 16);
        memcpy((void *)ADDR(0x6A0010u), (void *)ADDR(base+a0*16), 16);
        memcpy((void *)ADDR(0x6A0020u), (void *)ADDR(base+(top-1)*16), 16);
    }
    if (g_fuzz && (va == 0x9AC3E0 || va == 0xBE0AE0 || va == 0xAA7BC0 ||
                   va == 0x4C8740 || va == 0x4A8410 || va == 0x8CB230 ||
                   va == 0x4C8480 || va == 0x4A8150 || va == 0x8CAF70)) {
        MEM32(ST+0x0C) += g_helper_delta;
        if (g_helper_fail) MEM8(ST+0x30)=1;
    }
}

static void fill_table(int ed) {
    const uint32_t *t = ed == 0 ? toe_targets : ed == 1 ? vanilla_targets : hof_targets;
    uint32_t jt = ed == 0 ? toe_jt : ed == 1 ? vanilla_jt : hof_jt;
    for (int i = 0; i < 49; i++) MEM32(jt + (uint32_t)i * 4) = t[i];
}

static void plant_consts(int ed) {
    double zero = 0.0, one = 1.0;
    uint32_t z = ed == 0 ? 0xE0BE18u : ed == 1 ? 0xDE3860u : 0xDBB148u;
    uint32_t o = ed == 0 ? 0xE12E00u : ed == 1 ? 0xDF05D8u : 0xDC64D8u;
    memcpy((void *)ADDR(z), &zero, 8);
    memcpy((void *)ADDR(o), &one, 8);
}

static uint8_t *snap;
static uint32_t r_ebx, r_esi, r_edi, r_ebp, r_esp;

/* Fuzz worlds have bounded, explicitly enumerated allocations. Snapshot all
 * of them, including dead slots and untouched canaries. Original long-loop
 * and nested fixtures retain their full 32 MiB snapshots. Guest call scratch
 * is restored but excluded from equality (different C lowerings spill there). */
static const struct { uint32_t start, size; } fuzz_regions[] = {
    {ENG,0x100}, {ST,0x100}, {STACK,0x10000}, {FRAME,0x1000},
    {PTAB,0x80000}, {RES,0x120000}, {0xB00000,0x220000},
    {ESP0-0x200,0x300}, {FS,4}
};
static void world_copy(uint8_t *dest, const uint8_t *src) {
    if (!g_fuzz) { memcpy(dest,src,GUEST_BYTES); return; }
    for(unsigned i=0;i<sizeof fuzz_regions/sizeof fuzz_regions[0];i++)
        memcpy(dest+fuzz_regions[i].start,src+fuzz_regions[i].start,fuzz_regions[i].size);
    memcpy(dest+role_counter(),src+role_counter(),4);
}

static void build_world(int ed, uint32_t insn, int top) {
    if (g_fuzz) {
        for(unsigned i=0;i<sizeof fuzz_regions/sizeof fuzz_regions[0];i++)
            memset(g_guest+fuzz_regions[i].start,0,fuzz_regions[i].size);
        MEM32(ed==0?toe_counter:ed==1?vanilla_counter:hof_counter)=0;
    } else memset(g_guest, 0, GUEST_BYTES);
    g_edition = ed;
    fill_table(ed);
    plant_consts(ed);
    MEM32(FS) = 0xFFFFFFFFu;
    MEM32(ENG + 0x10) = ST;
    MEM32(ENG + 0x74) = PTAB;
    MEM32(ENG + 0x84) = CLOS;
    MEM32(ENG + 0x94) = 0x640000u;
    MEM32(0x640000u+12)=0x650000u;
    MEM32(0x640000u+4)=0x650000u;
    MEM32(ed==0?0xF76A98u:ed==1?0xF34180u:0xF27820u)=1;
    MEM32(PTAB + 4) = PROTO;
    MEM32(PROTO + 4) = KNUM;
    MEM32(PROTO + 0x10) = KPROT;
    MEM32(PROTO + 0x1C) = CODE;
    MEM32(PROTO + 0x48) = KSTR;
    MEM32(CLOS + 4) = CLOS + 0x20; /* closure object */
    MEM32(CLOS + 0x20 + 0x0C) = UPS;
    MEM32(ST + 0x0C) = (uint32_t)top;
    MEM32(ST + 0x14) = STACK;
    MEM32(ST + 0x20) = FRAME;
    MEM32(ST + 0x24) = FRAME + 0x14;
    MEM32(FRAME + 0x00) = 0;
    MEM32(FRAME + 0x04) = 0;
    MEM32(FRAME + 0x08) = 0;
    MEM32(FRAME + 0x0C) = 0;
    MEM32(CODE) = insn;
    MEM32(CODE + 4) = 0; /* END */
    MEM32(CODE + 8) = 0;
    MEM32(CODE + 12) = 0;
    MEM32(CODE + 16) = 0;
    MEM32(CODE + 20) = 0;
    g_pow_eax = 1; g_lfor_mode = 0; g_realloc = 0; g_fail_on_error = 1;
    g_cw_in_helper = 0; g_tonum_rewrite = 0; g_reenter = 0; g_nest = 0;
    g_helper_delta=0; g_helper_fail=0;
    g_fp_top = 0; g_fpu_sw = 0; g_fpu_tw = 0xffff; g_fpu_top_bias = 0; memset(g_st, 0, sizeof g_st);
    fp_set_cw(0x0C7F);
    MEM32(ENG + 0x54) = 0x54A11u;
}

static void putd(int i, double d) {
    uint32_t base=MEM32(ST+0x14);
    MEM32(base + (uint32_t)i * 16) = 2;
    memcpy((void *)ADDR(base + (uint32_t)i * 16 + 8), &d, 8);
}
static void puttag(int i, uint32_t tag, uint32_t v) {
    uint32_t base=MEM32(ST+0x14);
    MEM32(base + (uint32_t)i * 16) = tag;
    MEM32(base + (uint32_t)i * 16 + 8) = v;
}

static void enter_regs(void) {
    g_eax = 0; g_ecx = ENG; g_edx = 0;
    g_ebx = 0x11111111; g_esi = 0x22222222; g_edi = 0x33333333; g_ebp = 0x44444444;
    g_esp = ESP0; g_fs_base = FS;
    g_ntr = 0;
    g_total_calls=0;
    g_trace_hash=14695981039346656037ull;
    g_lfor_calls = 0; g_nested_fail = 0; g_backedges = 0;
    g_flag_k=FK_NONE;g_flag_a=0;g_flag_b=0;g_flag_cf=0;
}

static int g_fail, g_pass;
static uint8_t covered[49];

static int same_tr(const Tr *a, const Tr *b) {
    if (a->va==0x4C7F20 || a->va==0x4A7BF0 || a->va==0x8CAA10) {
        if(a->eax!=b->eax || a->edi!=b->edi)return 0;
    }
    if (a->va==0x4C7E90 || a->va==0x4A7B60 || a->va==0x8CA980) {
        if(a->eax!=b->eax)return 0;
    }
    return a->va == b->va && a->ecx == b->ecx && a->edx == b->edx && a->esi == b->esi
        && a->ebp == b->ebp && a->a0 == b->a0 && a->a1 == b->a1 && a->a2 == b->a2
        && a->esp_after == b->esp_after && a->hook == b->hook && a->counter == b->counter;
}

static void dump_tr(const char *name, Tr *t, int n) {
    printf("  %s traces %d\n", name, n);
    for (int i = 0; i < n; i++)
        printf("    [%d] va=%08X ecx=%08X edx=%08X ebp=%08X a0=%08X a1=%08X a2=%08X ctr=%u\n",
               i, t[i].va, t[i].ecx, t[i].edx, t[i].ebp, t[i].a0, t[i].a1, t[i].a2, t[i].counter);
}

static void fpu_save(uint16_t *cw, uint64_t *rm, uint64_t *sm, double *st, int64_t *si, int *top, int *cmp) {
    *cw = g_fpu_cw; *rm = g_fp_round_mask; *sm = g_fp_store_mask;
    memcpy(st, g_st, sizeof g_st); memcpy(si, g_st_i64, sizeof g_st_i64);
    *top = g_fp_top; *cmp = void_fpu_cmp;
}
static void fpu_load(uint16_t cw, uint64_t rm, uint64_t sm, const double *st, const int64_t *si, int top, int cmp) {
    fp_set_cw(cw);
    g_fp_round_mask = rm; g_fp_store_mask = sm;
    memcpy(g_st, st, sizeof g_st); memcpy(g_st_i64, si, sizeof g_st_i64);
    g_fp_top = top; void_fpu_cmp = cmp;
}

static void run_pair(const char *name, int ed, int opc) {
    void (*fn)(void) = ed == 0 ? lifted_toe : ed == 1 ? lifted_van : lifted_hof;
    void (*native)(int) = lua_vm_execute;
    uint16_t cw; uint64_t rm, sm; double st[8]; int64_t si[8]; int ftop, fcmp;
    fpu_save(&cw, &rm, &sm, st, si, &ftop, &fcmp);
    Tr tr_l[64], tr_n[64];
    int nl, nn, bad = 0;
    uint32_t ctr = ed == 0 ? toe_counter : ed == 1 ? vanilla_counter : hof_counter;
    world_copy(snap, g_guest);
    enter_regs();
    fpu_load(cw, rm, sm, st, si, ftop, fcmp);
    fn();
    nl = g_ntr; memcpy(tr_l, g_tr, sizeof(Tr) * (size_t)nl);
    uint32_t l_calls=g_total_calls;
    uint64_t l_trace_hash=g_trace_hash;
    uint16_t l_cw = g_fpu_cw;
    uint64_t l_rm=g_fp_round_mask, l_sm=g_fp_store_mask;
    double l_st[8]; int64_t l_si[8]; int l_ftop=g_fp_top;
    memcpy(l_st,g_st,sizeof l_st); memcpy(l_si,g_st_i64,sizeof l_si);
    if (g_nested_fail) bad=1;
    uint32_t l_esp = g_esp, l_ebx = g_ebx, l_esi = g_esi, l_edi = g_edi, l_ebp = g_ebp;
    uint32_t l_fs = MEM32(FS);
    static uint8_t *img_l;
    if (!img_l) img_l = (uint8_t *)malloc(GUEST_BYTES);
    world_copy(img_l, g_guest);
    world_copy(g_guest, snap);
    enter_regs();
    fpu_load(cw, rm, sm, st, si, ftop, fcmp);
    native(ed);
    nn = g_ntr; memcpy(tr_n, g_tr, sizeof(Tr) * (size_t)nn);
    if(g_total_calls!=l_calls || g_trace_hash!=l_trace_hash)bad=1;
    if(g_nest) {
        int saw2=0,saw1=0;
        for(int i=0;i<nn;i++) {if(tr_n[i].counter==2)saw2=1;if(saw2 && tr_n[i].counter==1)saw1=1;}
        if(!saw2 || !saw1 || MEM32(ctr)!=0)bad=1;
    }
    if (nl != nn) bad = 1;
    else for (int i = 0; i < nl; i++) if (!same_tr(&tr_l[i], &tr_n[i])) bad = 1;
    if (MEM32(ST + 0x0C) != ((uint32_t *)(img_l + ST))[0x0C / 4]) bad = 1;
    if (MEM32(ST + 0x14) != *(uint32_t *)(img_l + ST + 0x14)) bad = 1;
    if (MEM32(ST + 0x24) != *(uint32_t *)(img_l + ST + 0x24)) bad = 1;
    if (MEM8(ST + 0x30) != img_l[ST + 0x30]) bad = 1;
    if (MEM32(FRAME + 0x0C) != *(uint32_t *)(img_l + FRAME + 0x0C)) bad = 1;
    if (MEM32(ctr) != *(uint32_t *)(img_l + ctr)) bad = 1;
    if(memcmp(g_guest+0x680000,img_l+0x680000,0x18000)) bad=1;
    if (g_fuzz) {
        for(unsigned i=0;i<sizeof fuzz_regions/sizeof fuzz_regions[0];i++) {
            if(fuzz_regions[i].start==ESP0-0x200) continue;
            if(memcmp(g_guest+fuzz_regions[i].start,img_l+fuzz_regions[i].start,fuzz_regions[i].size)) {
                bad=1;
                for(uint32_t j=0;j<fuzz_regions[i].size;j++)
                    if(g_guest[fuzz_regions[i].start+j]!=img_l[fuzz_regions[i].start+j]) {
                        printf("  memory mismatch at %08X L=%02X N=%02X\n",fuzz_regions[i].start+j,
                            img_l[fuzz_regions[i].start+j],g_guest[fuzz_regions[i].start+j]); break;
                    }
            }
        }
    }
    {
        uint32_t n = MEM32(ST + 0x0C);
        uint32_t stack = MEM32(ST + 0x14);
        uint32_t ls = *(uint32_t *)(img_l + ST + 0x14);
        uint32_t lim = n + 3;
        if (lim > 0x10003u) lim = 0x10003u;
        if (g_fuzz) lim=0; /* entire allocated windows compared above */
        for (uint32_t i = 0; i < lim; i++) {
            if (memcmp((void *)ADDR(stack + i * 16), img_l + ls + i * 16, 16) != 0) bad = 1;
        }
    }
    if (g_esp != l_esp || g_ebx != l_ebx || g_esi != l_esi || g_edi != l_edi || g_ebp != l_ebp) bad = 1;
    if (MEM32(FS) != l_fs) bad = 1;
    if (g_esp != ESP0+4 || g_ebx != 0x11111111u || g_esi != 0x22222222u ||
        g_edi != 0x33333333u || g_ebp != 0x44444444u || g_fs_base != FS ||
        MEM32(FS) != 0xFFFFFFFFu || MEM32(ctr) != 0) bad = 1;
    if (g_fpu_cw != l_cw) bad = 1;
    if (g_fp_round_mask!=l_rm || g_fp_store_mask!=l_sm || g_fp_top!=l_ftop
        || memcmp(l_st,g_st,sizeof l_st) || memcmp(l_si,g_st_i64,sizeof l_si) || g_nested_fail) bad=1;
    if (bad) {
        g_fail++;
        printf("FAIL %s ed=%d opc=%d\n", name, ed, opc);
        printf("  helper calls L=%u N=%u trace L=%016llX N=%016llX\n",l_calls,g_total_calls,
            (unsigned long long)l_trace_hash,(unsigned long long)g_trace_hash);
        printf("  top L=%u N=%u pc L=%u N=%u fail L=%u N=%u ctr L=%u N=%u\n",
               *(uint32_t *)(img_l + ST + 0x0C), MEM32(ST + 0x0C),
               *(uint32_t *)(img_l + FRAME + 0x0C), MEM32(FRAME + 0x0C),
               img_l[ST + 0x30], MEM8(ST + 0x30),
               *(uint32_t *)(img_l + ctr), MEM32(ctr));
        printf("  regs L esp=%08X ebx=%08X esi=%08X edi=%08X ebp=%08X fs=%08X\n",
               l_esp, l_ebx, l_esi, l_edi, l_ebp, l_fs);
        printf("  regs N esp=%08X ebx=%08X esi=%08X edi=%08X ebp=%08X fs=%08X\n",
               g_esp, g_ebx, g_esi, g_edi, g_ebp, MEM32(FS));
        dump_tr("lifted", tr_l, nl);
        dump_tr("native", tr_n, nn);
        uint32_t n = *(uint32_t *)(img_l + ST + 0x0C);
        uint32_t ls = *(uint32_t *)(img_l + ST + 0x14);
        for (uint32_t i = 0; i < n + 1 && i < 6; i++) {
            printf("  slot%u L %08X %08X %08X %08X\n", i,
                   *(uint32_t *)(img_l + ls + i * 16), *(uint32_t *)(img_l + ls + i * 16 + 4),
                   *(uint32_t *)(img_l + ls + i * 16 + 8), *(uint32_t *)(img_l + ls + i * 16 + 12));
            uint32_t stack = MEM32(ST + 0x14);
            printf("  slot%u N %08X %08X %08X %08X\n", i,
                   MEM32(stack + i * 16), MEM32(stack + i * 16 + 4),
                   MEM32(stack + i * 16 + 8), MEM32(stack + i * 16 + 12));
        }
    } else g_pass++;
    if (opc >= 0 && opc < 49) covered[opc] = 1;
    world_copy(g_guest, snap);
}

static uint32_t INS(uint32_t op, uint32_t b, uint32_t a) {
    return op | (b << 6) | (a << 15);
}
static uint32_t JMPINS(uint32_t op, int sdisp) {
    return op | ((uint32_t)(sdisp + 0x1FFFFFF) << 6);
}

static void test_ed(int ed) {
    build_world(ed, 0, 0); run_pair("end", ed, 0);
    build_world(ed, INS(1, 0, 0), 0); run_pair("return", ed, 1);
    build_world(ed, INS(2, 0x1FF, 0), 1); puttag(0, 5, 1); run_pair("call511", ed, 2);
    build_world(ed, INS(3, 0, 0), 1); puttag(0, 5, 1); run_pair("tailcall", ed, 3);
    build_world(ed, INS(4, 3, 0), 0); run_pair("pushnil3", ed, 4);
    build_world(ed, INS(5, 2, 0), 3); putd(0, 1); putd(1, 2); putd(2, 3); run_pair("pop2", ed, 5);
    build_world(ed, INS(6, (uint32_t)(-3 + 0x1FFFFFF), 0), 0); run_pair("pushint-3", ed, 6);
    MEM32(KSTR) = 0x580000; build_world(ed, INS(7, 0, 0), 0); MEM32(KSTR) = 0x580000; run_pair("pushstr", ed, 7);
    { double d = 1.5; build_world(ed, INS(8, 0, 0), 0); memcpy((void *)ADDR(KNUM), &d, 8); run_pair("pushnum", ed, 8); }
    { double d = 2.25; build_world(ed, INS(9, 0, 0), 0); memcpy((void *)ADDR(KNUM), &d, 8); run_pair("pushneg", ed, 9); }
    build_world(ed, INS(10, 0, 0), 0); putd(0, 7); memcpy((void *)ADDR(UPS), (void *)ADDR(STACK), 16); run_pair("upval", ed, 10);
    build_world(ed, INS(11, 0, 0), 1); putd(0, 9); run_pair("getlocal", ed, 11);
    build_world(ed, INS(12, 0, 0), 0); MEM32(KSTR) = 0x111; run_pair("getglobal", ed, 12);
    build_world(ed, INS(13, 0, 0), 2); puttag(0, 4, 1); puttag(1, 3, 2); run_pair("gettable", ed, 13);
    build_world(ed, INS(14, 0, 0), 1); puttag(0, 4, 1); MEM32(KSTR) = 0x222; run_pair("getdotted", ed, 14);
    build_world(ed, INS(15, 1, 0), 2); puttag(0, 4, 1); puttag(1, 2, 3); MEM32(FRAME + 8) = 1; run_pair("getindexed", ed, 15);
    build_world(ed, INS(16, 0, 0), 1); puttag(0, 4, 5); MEM32(KSTR) = 0x333; run_pair("pushself", ed, 16);
    build_world(ed, INS(17, 0, 0), 0); run_pair("createtable", ed, 17);
    build_world(ed, INS(18, 0, 0), 2); putd(0, 1); putd(1, 4); run_pair("setlocal", ed, 18);
    build_world(ed, INS(19, 0, 0), 1); putd(0, 1); MEM32(KSTR) = 0x444; run_pair("setglobal", ed, 19);
    build_world(ed, INS(20, 0, 1), 3); puttag(0, 4, 1); puttag(1, 3, 2); putd(2, 3); run_pair("settable", ed, 20);
    /* SETTABLE's B operand pops values after the setter returns. A=3
     * addresses the table below the key and value; B=3 is an assignment
     * statement, B=1 keeps its table/key temporaries for subsequent stores. */
    build_world(ed, INS(20, 3, 3), 3); puttag(0, 4, 1); puttag(1, 3, 2); putd(2, 3); run_pair("settable-pop3", ed, 20);
    build_world(ed, INS(20, 1, 3), 3); puttag(0, 4, 1); puttag(1, 3, 2); putd(2, 3); run_pair("settable-pop1", ed, 20);
    build_world(ed, INS(21, 2, 0), 3); puttag(0, 4, 1); putd(1, 1); putd(2, 2); run_pair("setlist", ed, 21);
    build_world(ed, INS(22, 1, 0), 3); puttag(0, 4, 1); putd(1, 1); puttag(2, 3, 2); run_pair("setmap", ed, 22);
    build_world(ed, INS(23, 0, 0), 2); putd(0, 1.5); putd(1, 2.5); run_pair("add", ed, 23);
    build_world(ed, INS(24, (uint32_t)(4 + 0x1FFFFFF), 0), 1); putd(0, 10); run_pair("addi", ed, 24);
    build_world(ed, INS(25, 0, 0), 2); putd(0, 9); putd(1, 4); run_pair("sub", ed, 25);
    build_world(ed, INS(26, 0, 0), 2); putd(0, 3); putd(1, 5); run_pair("mul", ed, 26);
    build_world(ed, INS(27, 0, 0), 2); putd(0, 8); putd(1, 2); run_pair("div", ed, 27);
    build_world(ed, INS(28, 0, 0), 2); putd(0, 2); putd(1, 3); run_pair("pow-ok", ed, 28);
    g_pow_eax = 0; build_world(ed, INS(28, 0, 0), 2); putd(0, 2); putd(1, 3); g_pow_eax = 0; run_pair("pow-err", ed, 28);
    build_world(ed, INS(29, 2, 0), 2); puttag(0, 3, 1); puttag(1, 3, 2); run_pair("concat", ed, 29);
    build_world(ed, INS(30, 0, 0), 1); putd(0, 3.5); run_pair("minus", ed, 30);
    build_world(ed, INS(31, 0, 0), 1); puttag(0, 1, 0); run_pair("not-nil", ed, 31);
    build_world(ed, JMPINS(32, 3), 2); putd(0, 1); putd(1, 2); run_pair("jmpne-take", ed, 32);
    build_world(ed, JMPINS(32, 3), 2); putd(0, 1); putd(1, 1); run_pair("jmpne-not", ed, 32);
    build_world(ed, JMPINS(33, 3), 2); putd(0, 1); putd(1, 1); run_pair("jmpeq-take", ed, 33);
    build_world(ed, JMPINS(33, 3), 2); putd(0, 1); putd(1, 2); run_pair("jmpeq-not", ed, 33);
    build_world(ed, JMPINS(34, 3), 2); putd(0, 1); putd(1, 2); run_pair("jmplt-take", ed, 34);
    build_world(ed, JMPINS(34, 3), 2); putd(0, 3); putd(1, 2); run_pair("jmplt-not", ed, 34);
    build_world(ed, JMPINS(35, 3), 2); putd(0, 1); putd(1, 2); run_pair("jmple", ed, 35);
    build_world(ed, JMPINS(36, 3), 2); putd(0, 3); putd(1, 1); run_pair("jmpgt", ed, 36);
    build_world(ed, JMPINS(37, 3), 2); putd(0, 1); putd(1, 1); run_pair("jmpge", ed, 37);
    build_world(ed, JMPINS(38, 3), 1); putd(0, 1); run_pair("jmpt-take", ed, 38);
    build_world(ed, JMPINS(38, 3), 1); puttag(0, 1, 0); run_pair("jmpt-not", ed, 38);
    build_world(ed, JMPINS(39, 3), 1); puttag(0, 1, 0); run_pair("jmpf-take", ed, 39);
    build_world(ed, JMPINS(39, 3), 1); putd(0, 1); run_pair("jmpf-not", ed, 39);
    build_world(ed, JMPINS(40, 3), 1); putd(0, 1); run_pair("jmpont", ed, 40);
    build_world(ed, JMPINS(41, 3), 1); puttag(0, 1, 0); run_pair("jmponf", ed, 41);
    build_world(ed, JMPINS(42, 3), 0); run_pair("jmp", ed, 42);
    build_world(ed, INS(43, 0, 0), 0); run_pair("pushniljmp", ed, 43);
    build_world(ed, JMPINS(44, 3), 3); putd(0, 0); putd(1, 10); putd(2, 1); run_pair("forprep-stay", ed, 44);
    build_world(ed, JMPINS(44, 3), 3); putd(0, 11); putd(1, 10); putd(2, 1); run_pair("forprep-jump", ed, 44);
    {
        double nan = 0.0 / 0.0, p0 = 0.0, n0 = -0.0, inf = 1.0 / 0.0;
        build_world(ed, JMPINS(44, 3), 3); putd(0, 1); putd(1, 10); putd(2, nan); run_pair("forprep-nan-step", ed, 44);
        build_world(ed, JMPINS(44, 3), 3); putd(0, nan); putd(1, 10); putd(2, nan); run_pair("forprep-nan-step-init", ed, 44);
        build_world(ed, JMPINS(44, 3), 3); putd(0, 0); putd(1, 1); putd(2, p0); run_pair("forprep-poszero", ed, 44);
        build_world(ed, JMPINS(44, 3), 3); putd(0, 1); putd(1, 0); putd(2, n0); run_pair("forprep-negzero", ed, 44);
        build_world(ed, JMPINS(44, 3), 3); putd(0, 0); putd(1, 1); putd(2, inf); run_pair("forprep-inf-step", ed, 44);
        build_world(ed, JMPINS(45, 3), 3); putd(0, 0); putd(1, 2); putd(2, nan); run_pair("forloop-nan-step", ed, 45);
        build_world(ed, JMPINS(45, 3), 3); putd(0, nan); putd(1, 2); putd(2, 1); run_pair("forloop-nan-idx", ed, 45);
        build_world(ed, INS(24, (uint32_t)(1 + 0x1FFFFFF), 0), 1); putd(0, nan); run_pair("addi-nan", ed, 24);
        build_world(ed, INS(25, 0, 0), 2); putd(0, nan); putd(1, 1); run_pair("sub-nan", ed, 25);
        build_world(ed, INS(26, 0, 0), 2); putd(0, inf); putd(1, 0); run_pair("mul-inf0", ed, 26);
        build_world(ed, INS(27, 0, 0), 2); putd(0, 1); putd(1, n0); run_pair("div-negzero", ed, 27);
        uint16_t cws[] = { 0x0C7F, 0x027F, 0x007F };
        for (unsigned ci = 0; ci < 3; ci++) {
            char nm[32];
            build_world(ed, INS(25, 0, 0), 2); fp_set_cw(cws[ci]); putd(0, 16777216.0); putd(1, 1.5);
            snprintf(nm, sizeof nm, "sub-cw-%04X", cws[ci]); run_pair(nm, ed, 25);
            build_world(ed, INS(26, 0, 0), 2); fp_set_cw(cws[ci]); putd(0, 16777216.0); putd(1, 1.5);
            snprintf(nm, sizeof nm, "mul-cw-%04X", cws[ci]); run_pair(nm, ed, 26);
            build_world(ed, INS(27, 0, 0), 2); fp_set_cw(cws[ci]); putd(0, 16777216.0); putd(1, 1.5);
            snprintf(nm, sizeof nm, "div-cw-%04X", cws[ci]); run_pair(nm, ed, 27);
        }
    }
    build_world(ed, JMPINS(45, -1), 3); putd(0, 0); putd(1, 2); putd(2, 1); run_pair("forloop", ed, 45);
    build_world(ed, JMPINS(46, 3), 1); puttag(0, 4, 1); g_lfor_mode = 0; run_pair("lforprep-empty", ed, 46);
    build_world(ed, JMPINS(46, 3), 1); puttag(0, 4, 1); g_lfor_mode = 1; run_pair("lforprep-first", ed, 46);
    build_world(ed, JMPINS(46, 3), 1); puttag(0, 4, 1); g_lfor_mode = 2; run_pair("lforprep-error", ed, 46);
    build_world(ed, JMPINS(47, 3), 3); puttag(0, 4, 1); putd(1, 0); putd(2, 1); g_lfor_mode = 0; run_pair("lforloop-end", ed, 47);
    build_world(ed, JMPINS(47, 3), 3); puttag(0, 4, 1); putd(1, 0); putd(2, 1); g_lfor_mode = 1; run_pair("lforloop-next", ed, 47);
    build_world(ed, JMPINS(47, 3), 3); puttag(0, 4, 1); putd(1, 0); putd(2, 1); g_lfor_mode = 2; run_pair("lforloop-error", ed, 47);
    MEM32(KPROT) = PROTO; build_world(ed, INS(48, 0, 0), 0); MEM32(KPROT) = PROTO; run_pair("closure", ed, 48);
    /* non-number add uses tonumber then arith */
    build_world(ed, INS(23, 0, 0), 2); puttag(0, 1, 0); putd(1, 1); run_pair("add-tm", ed, 23);
    /* stack realloc inside gettable */
    g_realloc = 1; build_world(ed, INS(13, 0, 0), 2); puttag(0, 4, 1); puttag(1, 3, 2); g_realloc = 1; run_pair("gettable-realloc", ed, 13);
    /* fail byte at entry */
    build_world(ed, INS(4, 1, 0), 0); MEM8(ST + 0x30) = 1; run_pair("failbyte", ed, -1);
    /* delay return */
    build_world(ed, INS(4, 1, 0), 0); MEM32(ST + 0x2C) = 5; run_pair("delay", ed, -1);
    /* ignore delay */
    build_world(ed, INS(4, 1, 0), 0); MEM32(ST + 0x2C) = 5; MEM32(ENG + 0x50) = 1; run_pair("delay-ignored", ed, 4);
    /* frame already empty */
    build_world(ed, INS(4, 1, 0), 0); MEM32(ST + 0x24) = FRAME; run_pair("frame-empty", ed, -1);
    /* doubles */
    build_world(ed, INS(23, 0, 0), 2); putd(0, 0.0); putd(1, -0.0); run_pair("add-negzero", ed, 23);
    { double inf = 1.0 / 0.0; build_world(ed, INS(26, 0, 0), 2); putd(0, inf); putd(1, 0.0); run_pair("mul-inf", ed, 26); }
    /* 2^24+1.5: 24-bit chop differs from a host double and from 24-bit nearest. */
    {
        uint16_t cws[] = { 0x0C7F, 0x027F, 0x037F, 0x007F, 0x047F, 0x087F };
        for (unsigned ci = 0; ci < 6; ci++) {
            char nm[32];
            build_world(ed, INS(23, 0, 0), 2);
            fp_set_cw(cws[ci]);
            putd(0, 16777216.0);
            putd(1, 1.5);
            snprintf(nm, sizeof nm, "add-cw-%04X", cws[ci]);
            run_pair(nm, ed, 23);
        }
    }
    /* helper changes the control word before the fast add. */
    build_world(ed, INS(23, 0, 0), 2);
    fp_set_cw(0x027F);
    g_tonum_rewrite = 1; g_tonum_value = 16777216.0; g_cw_in_helper = 0x0C7F;
    puttag(0, 0, 0); putd(1, 1.5);
    run_pair("add-cw-callback", ed, 23);
    build_world(ed, INS(2, 0, 1), 1); puttag(0, 5, 1);
    MEM32(ENG + 0x54) = 0xC411u; g_reenter = 1;
    run_pair("call-reenter-hook", ed, 2);
    { double subn = 1e-320; build_world(ed, INS(23, 0, 0), 2); putd(0, subn); putd(1, subn); run_pair("add-subnormal", ed, 23); }
}

static void test_edges(int ed) {
    for(int op=23;op<=30;op++) {
        if(op==28 || op==29)continue;
        for(int rewrite=0;rewrite<2;rewrite++) {
            char name[64];build_world(ed,op==24?JMPINS(24,7):INS(op,0,0),op==24||op==30?1:2);
            puttag(0,3,1);if(op!=24 && op!=30)putd(1,1);
            g_tonum_rewrite=rewrite;g_tonum_value=3.25;
            snprintf(name,sizeof name,"coercion-op%d-rewrite%d",op,rewrite);run_pair(name,ed,op);
        }
        if(op!=24 && op!=30) {
            char name[64];build_world(ed,INS(op,0,0),2);putd(0,1);puttag(1,3,1);
            snprintf(name,sizeof name,"coercion-op%d-right",op);run_pair(name,ed,op);
        }
    }
    /* Bit fixtures avoid compiler-generated NaNs and preserve both payloads and signed zeros. */
    const uint64_t bits[]={0,0x8000000000000000ull,0x3FF0000000000000ull,0xBFF0000000000000ull,
        0x7FF0000000000000ull,0xFFF0000000000000ull,0x7FF8000000000042ull,0xFFF8000000000081ull};
    double v[8];memcpy(v,bits,sizeof v);
    /* NaN propagation follows the transformed operand order even for addition.
     * Exercise both payload/sign orders at the production and 53-bit CWs. */
    const int dual_ops[]={23,25,26,27,45};
    const uint16_t dual_cw[]={0x0C7F,0x027F};
    for(unsigned oi=0;oi<sizeof dual_ops/sizeof dual_ops[0];oi++)
        for(unsigned ci=0;ci<2;ci++) for(int order=0;order<2;order++) {
            int op=dual_ops[oi];char name[80];
            build_world(ed,op==45?JMPINS(45,3):INS(op,0,0),op==45?3:2);
            fp_set_cw(dual_cw[ci]);
            putd(0,v[6+order]);
            if(op==45) {putd(1,2.0);putd(2,v[7-order]);}
            else putd(1,v[7-order]);
            snprintf(name,sizeof name,"dual-nan-op%d-cw%04X-order%d",op,dual_cw[ci],order);
            run_pair(name,ed,op);
        }
    for (int op=44;op<=45;op++) for(int role=0;role<3;role++) for(int i=0;i<8;i++) {
        char name[64];build_world(ed,JMPINS(op,3),3);
        putd(0,0);putd(1,2);putd(2,1);putd(role,v[i]);
        snprintf(name,sizeof name,"edge-op%d-role%d-bits%d",op,role,i);run_pair(name,ed,op);
    }
    for(int op=23;op<=27;op++) for(int i=0;i<8;i++) for(int j=0;j<8;j++) {
        char name[64];build_world(ed,op==24?JMPINS(24,j-4):INS(op,0,0),op==24?1:2);
        putd(0,v[i]);if(op!=24)putd(1,v[j]);
        snprintf(name,sizeof name,"edge-op%d-a%d-b%d",op,i,j);run_pair(name,ed,op);
    }
    const uint16_t cw[]={0x007F,0x047F,0x087F,0x0C7F,0x027F,0x067F,0x0A7F,0x0E7F,0x037F,0x077F,0x0B7F,0x0F7F};
    for(int ci=0;ci<12;ci++) for(int op=23;op<=27;op++) for(int sign=0;sign<2;sign++) {
        char name[64];build_world(ed,op==24?JMPINS(24,sign?-1:1):INS(op,0,0),op==24?1:2);
        fp_set_cw(cw[ci]);putd(0,sign?-16777216.0:16777216.0);if(op!=24)putd(1,1.5);
        snprintf(name,sizeof name,"precision-op%d-cw%04X-sign%d",op,cw[ci],sign);run_pair(name,ed,op);
    }
    for(int ci=0;ci<12;ci++) {
        char name[64];build_world(ed,JMPINS(45,3),3);fp_set_cw(cw[ci]);
        putd(0,16777216.0);putd(1,16777218.0);putd(2,1.5);
        snprintf(name,sizeof name,"forloop-precision-%04X",cw[ci]);run_pair(name,ed,45);
    }
    build_world(ed,JMPINS(46,2),1);puttag(0,4,1);g_lfor_mode=3;
    MEM32(CODE+4)=JMPINS(47,-1);MEM32(CODE+8)=0;
    run_pair("lfor-first-next-termination",ed,46);
    build_world(ed,JMPINS(46,3),1);puttag(0,2,1);run_pair("lfor-invalid-table",ed,46);
    build_world(ed,JMPINS(45,3),3);puttag(0,3,1);putd(1,2);putd(2,1);run_pair("forloop-invalid-index",ed,45);
    for(int i=0;i<3;i++) {
        char name[64];build_world(ed,JMPINS(44,3),3);putd(0,0);putd(1,2);putd(2,1);puttag(i,3,1);
        snprintf(name,sizeof name,"forprep-invalid-role%d",i);run_pair(name,ed,44);
    }
}

static int g_yields;
static uint32_t g_yield_top, g_yield_ebx, g_yield_slot;
static void yield_spy(void) {
    g_yields++;
    g_yield_ebx = g_ebx;
    g_yield_top = MEM32(ST + 0x0C);
    g_yield_slot = MEM32(STACK);
    if (MEM32(role_counter())!=1 || MEM32(g_fs_base)==0xFFFFFFFFu) g_nested_fail++;
    if (g_nest) invoke_nested();
}
static void test_yield(void) {
    for (int ed=0;ed<3;ed++) {
        build_world(ed, INS(4, 0x10000, 0), 0);
        recomp_yield_hook=yield_spy; g_yields=0; g_nest=2;
        run_pair("yield-pushnil-nested",ed,4);
        if (g_yields!=2 || g_yield_top!=65535 || g_yield_slot!=1) {
            printf("FAIL yield-pushnil spy ed=%d calls=%d mid=%u\n",ed,g_yields,g_yield_top); g_fail++;
        } else g_pass++;
        build_world(ed, INS(4,1,0),0);
        for (uint32_t i=0;i<40000;i++) {
            MEM32(CODE+i*8)=INS(4,1,0); MEM32(CODE+i*8+4)=INS(5,1,0);
        }
        MEM32(CODE+40000*8)=0;
        g_yields=0; g_nest=2;
        run_pair("yield-dispatch-nested",ed,4);
        if(g_yields!=2) {printf("FAIL dispatch yield count ed=%d count=%d\n",ed,g_yields);g_fail++;}else g_pass++;
        recomp_yield_hook=0;
        build_world(ed,INS(22,0x10000,0),0x20001);
        MEM32(ST+0x14)=0xC00000u;
        for(uint32_t i=0;i<0x20001;i++) {MEM32(0xC00000u+i*16)=i?2:4;MEM32(0xC00008u+i*16)=1;}
        recomp_yield_hook=yield_spy;g_yields=0;
        run_pair("yield-setmap65536",ed,22);
        if(g_yields!=2 || g_total_calls!=65538) {
            printf("FAIL setmap yield ed=%d count=%d helpers=%u\n",ed,g_yields,g_total_calls);g_fail++;
        }else g_pass++;
        recomp_yield_hook=0;
    }
}

#include "fuzz_cases.h"

int main(int argc, char **argv) {
    int missing = 0;
    setvbuf(stdout, NULL, _IONBF, 0);

    g_guest = (uint8_t *)calloc(1, GUEST_BYTES);
    snap = (uint8_t *)malloc(GUEST_BYTES);
    if (!g_guest || !snap) { fprintf(stderr, "alloc failed\n"); return 2; }
    if (argc > 1 && !strcmp(argv[1], "fuzz")) {
        test_randomized();
        printf("PASS %d FAIL %d\n",g_pass,g_fail);
        return g_fail ? 1 : 0;
    }
    if (argc > 1) {
        int flag = !strcmp(argv[1], "flag");
        if(flag){FILE *f=fopen("lua-native","wb");if(!f)return 3;fclose(f);}
        for(int ed=0;ed<3;ed++) {
            build_world(ed,0,0);enter_regs();lua_vm_execute(ed);
            if(!g_ntr||g_tr[0].counter!=1)return 4;
            if(g_esp!=ESP0+4 || g_ebx!=0x11111111u || g_esi!=0x22222222u ||
               g_edi!=0x33333333u || g_ebp!=0x44444444u || g_fs_base!=FS ||
               MEM32(FS)!=0xFFFFFFFFu || MEM32(role_counter())!=0)return 8;
        }
        if(flag)remove("lua-native");
        else {FILE *f=fopen("lua-native","wb");if(!f)return 5;fclose(f);}
        for(int ed=0;ed<3;ed++) {
            build_world(ed,0,0);enter_regs();lua_vm_execute(ed);
            if(!g_ntr||g_tr[0].counter!=1)return 6;
            if(g_esp!=ESP0+4 || MEM32(FS)!=0xFFFFFFFFu || MEM32(role_counter())!=0)return 9;
        }
        remove("lua-native");
        if(production_logs!=3||production_lifted_calls!=(flag?0:6))return 7;
        printf("PASS cache mode=%s entries=6 logs=3 lifted=%d counter=1\n",argv[1],production_lifted_calls);
        return 0;
    }
    for (int ed = 0; ed < 3; ed++) {test_ed(ed);test_edges(ed);}
    for(int ed=0;ed<3;ed++) for(int same=0;same<2;same++) for(int inner=1;inner<=2;inner++) {
        char name[80];
        build_world(ed,INS(2,0x1FF,0),2);puttag(0,4,1);puttag(1,3,2);
        MEM32(CODE+4)=INS(12,0,0);MEM32(CODE+8)=INS(5,1,0);
        MEM32(CODE+12)=INS(13,0,0);MEM32(CODE+16)=0;
        g_nest=inner;g_same_engine=same;
        snprintf(name,sizeof name,"nested-%s-inner%d",same?"same-engine":"other-engine",inner);
        run_pair(name,ed,2);
    }
    g_nest=0;g_same_engine=0;
    test_yield();
    printf("PASS %d FAIL %d\n", g_pass, g_fail);
    for (int i = 0; i < 49; i++) if (!covered[i]) { printf("UNCOVERED opcode %d\n", i); missing++; }
    printf("opcodes covered %d/49 missing %d\n", 49 - missing, missing);
    printf("Runtime FP helpers and transformed lifted oracles loaded from project inputs.\n");
    printf("helper ret sizes checked from patched epilogues. stubs are still not the helper bodies.\n");
    printf("not validated: real engine callbacks, saves, device, 80-bit temporaries beyond fp_pc. LFOR success copies the stub's guest node, not the game's table iterator.\n");
    printf("yield interval is 65536 backedges (RECOMP_YIELD_EVERY). No wall-time upper bound is claimed; helper duration and host scheduling are external.\n");
    return (g_fail || missing) ? 1 : 0;
}
