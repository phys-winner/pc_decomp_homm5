/* Exact bounded index expansion: canonical generated PGO bodies stay intact. */
#define RECOMP_GENERATED_CODE
#define RECOMP_LOCAL_REGS
#include "host.h"
#include <string.h>
#include "native_mode.h"
#ifndef H5_INDEX_EDITION
#define H5_INDEX_EDITION 0
#endif
#if H5_INDEX_EDITION == 0
#define INDEX_ENTRY 0x00C362E0u
#define INDEX_ORIGINAL sub_00C362E0
#define INDEX_FLAG 0x10D755E
#define INDEX_GLOBAL0 0x10D755E
#define INDEX_GLOBAL1 0x10029A8
#define INDEX_GLOBAL2 0x10D755F
#define INDEX_CALL0 sub_00C357A0
#define INDEX_CALL1 sub_00C67B90
#elif H5_INDEX_EDITION == 1
#define INDEX_ENTRY 0x00B26D30u
#define INDEX_ORIGINAL sub_00B26D30
#define INDEX_FLAG 0x10B5F2E
#define INDEX_GLOBAL0 0x10B5F2E
#define INDEX_GLOBAL1 0xFC5140
#define INDEX_GLOBAL2 0x10B5F2F
#define INDEX_CALL0 sub_00B260A0
#define INDEX_CALL1 sub_00BBBBB0
#elif H5_INDEX_EDITION == 2
#define INDEX_ENTRY 0x00ACC430u
#define INDEX_ORIGINAL sub_00ACC430
#define INDEX_FLAG 0x1042592
#define INDEX_GLOBAL0 0x1042592
#define INDEX_GLOBAL1 0xF3D35C
#define INDEX_GLOBAL2 0x1042593
#define INDEX_CALL0 sub_00ACB7C0
#define INDEX_CALL1 sub_00B61670
#else
#error Unsupported H5_INDEX_EDITION
#endif
extern void INDEX_CALL0(void),INDEX_CALL1(void),INDEX_ORIGINAL(void);

static inline int h5_index_region_host_ok(uint32_t source,uint32_t destination,uint32_t count) {
    uintptr_t low=(uintptr_t)g_mm, high=low+sizeof g_mm;
    uintptr_t slot=(uintptr_t)&g_backedges;
    if(slot<low)low=slot;
    if(slot+sizeof g_backedges>high)high=slot+sizeof g_backedges;
    slot=(uintptr_t)&recomp_yield_hook;
    if(slot<low)low=slot;
    if(slot+sizeof recomp_yield_hook>high)high=slot+sizeof recomp_yield_hook;
    uintptr_t src=(uintptr_t)ADDR(source),dst=(uintptr_t)ADDR(destination);
    return (src+(uintptr_t)count*2u<=low || src>=high) &&
           (dst+(uintptr_t)count*4u<=low || dst>=high);
}

typedef uint16_t index_h4 __attribute__((vector_size(8)));
typedef uint16_t index_h8 __attribute__((vector_size(16)));
typedef uint32_t index_w4 __attribute__((vector_size(16)));
/* Guards admit ordinary disjoint RAM and exclude every guest yield. Widen
 * eight indices per iteration; preserve the final four MMX result lanes. */
static inline __attribute__((always_inline)) index_w4 index_expand(uint32_t source,
        uint32_t destination,uint32_t count,index_w4 bias)
{
    const uint8_t *input=GPTR(source);
    uint8_t *output=GPTR(destination);
    index_w4 last={0,0,0,0};
    uint32_t i=0;
    for(;i+32u<=count;i+=32u) {                      /* a cache line of the list */
        __builtin_prefetch(input+320);
        index_h8 h[4];memcpy(h,input,64);
        index_w4 wide[8];
        for(unsigned k=0;k<4;k++) {
            wide[2*k]=__builtin_convertvector(__builtin_shufflevector(h[k],h[k],0,1,2,3),index_w4)+bias;
            wide[2*k+1]=__builtin_convertvector(__builtin_shufflevector(h[k],h[k],4,5,6,7),index_w4)+bias;
        }
        memcpy(output,wide,128);last=wide[7];
        input+=64;output+=128;
    }
    for(;i+8u<=count;i+=8u) {
        index_h8 h;memcpy(&h,input,16);
        const index_w4 low=__builtin_convertvector(__builtin_shufflevector(h,h,0,1,2,3),index_w4)+bias;
        last=__builtin_convertvector(__builtin_shufflevector(h,h,4,5,6,7),index_w4)+bias;
        memcpy(output,&low,16);memcpy(output+16,&last,16);
        input+=16;output+=32;
    }
    if(i+4u<=count) {
        index_h4 h;memcpy(&h,input,8);last=__builtin_convertvector(h,index_w4)+bias;
        memcpy(output,&last,16);
    }
    return last;
}
/* The original first reads its list from the end to the start, a word in every 32 bytes: a prefetch for the
 * processors of 2006. Only the word read last stays visible, in EDX. Here the list is read once, forwards.
 * The file index-warmup-original with 1 keeps the loop. */
static int index_warmup_original(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    return void_native_mode_get(&cache, "index-warmup-original", "[index-warmup] original=%d (cached for this process)");
}
#undef RECOMP_BACKEDGE_COUNTER
#undef RECOMP_BACKEDGE_OUT
#undef RECOMP_BACKEDGE_IN
#define RECOMP_BACKEDGE_COUNTER l_backedges
#define RECOMP_BACKEDGE_OUT() (g_backedges = l_backedges)
#define RECOMP_BACKEDGE_IN() (l_backedges = g_backedges)
void void_index_native(void) {
    uint32_t l_backedges = g_backedges;
    uint32_t _cf = 0;
    int _df = 1;
    uint32_t _flag_k = FK_NONE;
    uint32_t _flag_a = 0, _flag_b = 0;
    uint32_t _itail_tgt = 0;
    RECOMP_REGS_LOCALS
    RECOMP_ENTER(INDEX_ENTRY);

    PUSH32(esp, ebp); /* 0x00C362E0: push ebp */
    ebp = esp; /* 0x00C362E1: mov ebp, esp */
    _flag_a = (uint32_t)(esp); _flag_b = (uint32_t)(0x20u);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    esp = esp - 0x20u; /* 0x00C362E3: sub esp, 0x20 */
    _flag_k = FK_CMP;
    PUSH32(esp, esi); /* 0x00C362E6: push esi */
    esi = ecx; /* 0x00C362E7: mov esi, ecx */
    eax = MEM32(esi + 0x8); /* 0x00C362E9: mov eax, dword ptr [esi + 8] */
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(MEM32(esi + 0x4));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    eax = eax - MEM32(esi + 0x4); /* 0x00C362EC: sub eax, dword ptr [esi + 4] */
    _flag_k = FK_CMP;
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    edx = 0; /* 0x00C362EF: xor edx, edx */
    _cf = 0;
    _flag_k = FK_TEST;
    /* test eax, 0xFFFFFFFCu */ /* 0x00C362F1: test eax, 0xfffffffc */
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(0xFFFFFFFCu);
    _cf = 0;
    _flag_k = FK_TEST;
    PUSH32(esp, edi); /* 0x00C362F6: push edi */
    MEM32(ebp + (-0xC)) = esi; /* 0x00C362F7: mov dword ptr [ebp - 0xc], esi */
    if (TEST_Z(_flag_a, _flag_b)) goto L_00C36311; /* 0x00C362FA: je 0xc36311 */
    ecx = MEM32(esi + 0x8); /* 0x00C362FC: mov ecx, dword ptr [esi + 8] */
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(MEM32(esi + 0x4));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    ecx = ecx - MEM32(esi + 0x4); /* 0x00C362FF: sub ecx, dword ptr [esi + 4] */
    _flag_k = FK_CMP;
    eax = MEM32(esi + 0x28); /* 0x00C36302: mov eax, dword ptr [esi + 0x28] */
    edx = ((int32_t)eax < 0) ? 0xFFFFFFFFu : 0; /* 0x00C36305: cdq  */
    if (2u) _cf = (((ecx) >> 1) & 1u); /* 0x00C36306: sar ecx, 2 */
    if (2u) { _flag_a = recomp_flags_pack(((uint32_t)((int32_t)ecx >> 2u)), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    ecx = (uint32_t)((int32_t)ecx >> 2u);
    lift32_divide(&eax, &edx, (uint32_t)(ecx), 4, 1, (INDEX_ENTRY + 0x29u)); /* 0x00C36309: idiv ecx */
    eax = MEM32(esi + 0x4); /* 0x00C3630B: mov eax, dword ptr [esi + 4] */
    edx = MEM32(eax + edx * 4); /* 0x00C3630E: mov edx, dword ptr [eax + edx*4] */
L_00C36311:
    edi = MEM32(ebp + 0x18); /* 0x00C36311: mov edi, dword ptr [ebp + 0x18] */
    /* cmp edi, MEM32(esi + 0x2C) */ /* 0x00C36314: cmp edi, dword ptr [esi + 0x2c] */
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(MEM32(esi + 0x2C));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    MEM32(ebp + (-0x4)) = edx; /* 0x00C36317: mov dword ptr [ebp - 4], edx */
    if (CMP_NE(_flag_a, _flag_b)) goto L_00C36325; /* 0x00C3631A: jne 0xc36325 */
    /* cmp MEM8(INDEX_GLOBAL0), 0 */ /* 0x00C3631C: cmp byte ptr [0x10d755e], 0 */
    _flag_a = (uint32_t)(MEM8(INDEX_GLOBAL0)) << 24; _flag_b = (uint32_t)(0) << 24;
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_NARROW(FK_CMP, 24);
    if (CMP_EQ(_flag_a, _flag_b)) goto L_00C3632F; /* 0x00C36323: je 0xc3632f */
L_00C36325:
    ecx = esi; /* 0x00C36325: mov ecx, esi */
    RECOMP_CALL_P(INDEX_CALL0, 0x1Fu, 0x17u, 0, (INDEX_ENTRY + 0x47u)); /* 0x00C36327: call 0xc357a0 */
    RECOMP_FLAGS_IN();
    MEM32(esi + 0x2C) = edi; /* 0x00C3632C: mov dword ptr [esi + 0x2c], edi */
L_00C3632F:
    ecx = MEM32(ebp + 0x10); /* 0x00C3632F: mov ecx, dword ptr [ebp + 0x10] */
    edx = MEM32(ebp + 0x14); /* 0x00C36332: mov edx, dword ptr [ebp + 0x14] */
    eax = MEM32(esi + 0x1C); /* 0x00C36335: mov eax, dword ptr [esi + 0x1c] */
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(edx);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    ecx = ecx + edx; /* 0x00C36338: add ecx, edx */
    _flag_k = FK_ADD;
    /* cmp eax, ecx */ /* 0x00C3633A: cmp eax, ecx */
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(ecx);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    MEM32(ebp + (-0x8)) = 0; /* 0x00C3633C: mov dword ptr [ebp - 8], 0 */
    MEM32(ebp + (-0x10)) = ecx; /* 0x00C36343: mov dword ptr [ebp - 0x10], ecx */
    if (CMP_G(_flag_a, _flag_b)) goto L_00C3634A; /* 0x00C36346: jg 0xc3634a */
    eax = ecx; /* 0x00C36348: mov eax, ecx */
L_00C3634A:
    MEM32(esi + 0x1C) = eax; /* 0x00C3634A: mov dword ptr [esi + 0x1c], eax */
    eax = MEM32(ebp + 0xC); /* 0x00C3634D: mov eax, dword ptr [ebp + 0xc] */
    /* test eax, eax */ /* 0x00C36350: test eax, eax */
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(eax);
    _cf = 0;
    _flag_k = FK_TEST;
    if ((((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) == 0u || (((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) & 0x80000000u) != 0u)) goto L_00C36536; /* 0x00C36352: jle 0xc36536 */
    PUSH32(esp, ebx); /* 0x00C36358: push ebx */
    goto L_00C36361; /* 0x00C36359: jmp 0xc36361 */
L_00C3635B:
    esi = MEM32(ebp + (-0xC)); /* 0x00C3635B: mov esi, dword ptr [ebp - 0xc] */
    eax = MEM32(ebp + 0xC); /* 0x00C3635E: mov eax, dword ptr [ebp + 0xc] */
L_00C36361:
    ebx = MEM32(esi + 0x14); /* 0x00C36361: mov ebx, dword ptr [esi + 0x14] */
    _flag_a = (uint32_t)(ebx); _flag_b = (uint32_t)(MEM32(esi + 0x10));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    ebx = ebx - MEM32(esi + 0x10); /* 0x00C36364: sub ebx, dword ptr [esi + 0x10] */
    _flag_k = FK_CMP;
    /* cmp ebx, eax */ /* 0x00C36367: cmp ebx, eax */
    _flag_a = (uint32_t)(ebx); _flag_b = (uint32_t)(eax);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    if (CMP_GE(_flag_a, _flag_b)) goto L_00C36370; /* 0x00C36369: jge 0xc36370 */
    MEM32(ebp + 0x18) = ebx; /* 0x00C3636B: mov dword ptr [ebp + 0x18], ebx */
    goto L_00C36375; /* 0x00C3636E: jmp 0xc36375 */
L_00C36370:
    MEM32(ebp + 0x18) = eax; /* 0x00C36370: mov dword ptr [ebp + 0x18], eax */
    ebx = eax; /* 0x00C36373: mov ebx, eax */
L_00C36375:
    /* test ebx, ebx */ /* 0x00C36375: test ebx, ebx */
    _flag_a = (uint32_t)(ebx); _flag_b = (uint32_t)(ebx);
    _cf = 0;
    _flag_k = FK_TEST;
    ecx = 0x1000u; /* 0x00C36377: mov ecx, 0x1000 */
    if (TEST_NZ(_flag_a, _flag_b)) goto L_00C36444; /* 0x00C3637C: jne 0xc36444 */
    _flag_a = (uint32_t)(MEM32(esi + 0x28)); _flag_b = (uint32_t)(1);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    MEM32(esi + 0x28) = MEM32(esi + 0x28) + 1; /* 0x00C36382: add dword ptr [esi + 0x28], 1 */
    _flag_k = FK_ADD;
    ecx = esi; /* 0x00C36386: mov ecx, esi */
    RECOMP_CALL_P(INDEX_CALL0, 0x1Fu, 0x17u, 0, (INDEX_ENTRY + 0xA8u)); /* 0x00C36388: call 0xc357a0 */
    RECOMP_FLAGS_IN();
    eax = MEM32(esi + 0x8); /* 0x00C3638D: mov eax, dword ptr [esi + 8] */
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(MEM32(esi + 0x4));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    eax = eax - MEM32(esi + 0x4); /* 0x00C36390: sub eax, dword ptr [esi + 4] */
    _flag_k = FK_CMP;
    ecx = MEM32(INDEX_GLOBAL1); /* 0x00C36393: mov ecx, dword ptr [0x10029a8] */
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    edx = 0; /* 0x00C36399: xor edx, edx */
    _cf = 0;
    _flag_k = FK_TEST;
    /* test eax, 0xFFFFFFFCu */ /* 0x00C3639B: test eax, 0xfffffffc */
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(0xFFFFFFFCu);
    _cf = 0;
    _flag_k = FK_TEST;
    if (TEST_Z(_flag_a, _flag_b)) goto L_00C363B7; /* 0x00C363A0: je 0xc363b7 */
    edi = MEM32(esi + 0x8); /* 0x00C363A2: mov edi, dword ptr [esi + 8] */
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(MEM32(esi + 0x4));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    edi = edi - MEM32(esi + 0x4); /* 0x00C363A5: sub edi, dword ptr [esi + 4] */
    _flag_k = FK_CMP;
    eax = MEM32(esi + 0x28); /* 0x00C363A8: mov eax, dword ptr [esi + 0x28] */
    edx = ((int32_t)eax < 0) ? 0xFFFFFFFFu : 0; /* 0x00C363AB: cdq  */
    if (2u) _cf = (((edi) >> 1) & 1u); /* 0x00C363AC: sar edi, 2 */
    if (2u) { _flag_a = recomp_flags_pack(((uint32_t)((int32_t)edi >> 2u)), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    edi = (uint32_t)((int32_t)edi >> 2u);
    lift32_divide(&eax, &edx, (uint32_t)(edi), 4, 1, (INDEX_ENTRY + 0xCFu)); /* 0x00C363AF: idiv edi */
    eax = MEM32(esi + 0x4); /* 0x00C363B1: mov eax, dword ptr [esi + 4] */
    edx = MEM32(eax + edx * 4); /* 0x00C363B4: mov edx, dword ptr [eax + edx*4] */
L_00C363B7:
    edx = MEM32(edx + 0xC); /* 0x00C363B7: mov edx, dword ptr [edx + 0xc] */
    eax = MEM32(ecx); /* 0x00C363BA: mov eax, dword ptr [ecx] */
    PUSH32(esp, edx); /* 0x00C363BC: push edx */
    PUSH32(esp, ecx); /* 0x00C363BD: push ecx */
    RECOMP_ICALL_P(MEM32(eax + 0x1A0), 0x17u, 0x17u, 0, (INDEX_ENTRY + 0xDEu)); /* 0x00C363BE: call dword ptr [eax + 0x1a0] */
    RECOMP_FLAGS_IN();
    eax = MEM32(esi + 0x8); /* 0x00C363C4: mov eax, dword ptr [esi + 8] */
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(MEM32(esi + 0x4));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    eax = eax - MEM32(esi + 0x4); /* 0x00C363C7: sub eax, dword ptr [esi + 4] */
    _flag_k = FK_CMP;
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    edi = 0; /* 0x00C363CA: xor edi, edi */
    _cf = 0;
    _flag_k = FK_TEST;
    /* test eax, 0xFFFFFFFCu */ /* 0x00C363CC: test eax, 0xfffffffc */
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(0xFFFFFFFCu);
    _cf = 0;
    _flag_k = FK_TEST;
    if (TEST_Z(_flag_a, _flag_b)) goto L_00C363E8; /* 0x00C363D1: je 0xc363e8 */
    ecx = MEM32(esi + 0x8); /* 0x00C363D3: mov ecx, dword ptr [esi + 8] */
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(MEM32(esi + 0x4));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    ecx = ecx - MEM32(esi + 0x4); /* 0x00C363D6: sub ecx, dword ptr [esi + 4] */
    _flag_k = FK_CMP;
    eax = MEM32(esi + 0x28); /* 0x00C363D9: mov eax, dword ptr [esi + 0x28] */
    edx = ((int32_t)eax < 0) ? 0xFFFFFFFFu : 0; /* 0x00C363DC: cdq  */
    if (2u) _cf = (((ecx) >> 1) & 1u); /* 0x00C363DD: sar ecx, 2 */
    if (2u) { _flag_a = recomp_flags_pack(((uint32_t)((int32_t)ecx >> 2u)), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    ecx = (uint32_t)((int32_t)ecx >> 2u);
    lift32_divide(&eax, &edx, (uint32_t)(ecx), 4, 1, (INDEX_ENTRY + 0x100u)); /* 0x00C363E0: idiv ecx */
    eax = MEM32(esi + 0x4); /* 0x00C363E2: mov eax, dword ptr [esi + 4] */
    edi = MEM32(eax + edx * 4); /* 0x00C363E5: mov edi, dword ptr [eax + edx*4] */
L_00C363E8:
    ecx = MEM32(ebp + (-0x10)); /* 0x00C363E8: mov ecx, dword ptr [ebp - 0x10] */
    edx = MEM32(ebp + 0xC); /* 0x00C363EB: mov edx, dword ptr [ebp + 0xc] */
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    eax = 0; /* 0x00C363EE: xor eax, eax */
    _cf = 0;
    _flag_k = FK_TEST;
    MEM32(esi + 0x1C) = ecx; /* 0x00C363F0: mov dword ptr [esi + 0x1c], ecx */
    MEM32(esi + 0x10) = eax; /* 0x00C363F3: mov dword ptr [esi + 0x10], eax */
    MEM32(esi + 0x18) = eax; /* 0x00C363F6: mov dword ptr [esi + 0x18], eax */
    SET_LO8(ecx, MEM8(INDEX_GLOBAL2)); /* 0x00C363F9: mov cl, byte ptr [0x10d755f] */
    eax = MEM32(esi + 0x14); /* 0x00C363FF: mov eax, dword ptr [esi + 0x14] */
    _flag_a = (uint32_t)(0) << 24; _flag_b = (uint32_t)(LO8(ecx)) << 24;
    _cf = (LO8(ecx)) != 0;
    SET_LO8(ecx, (uint32_t)(-(int32_t)LO8(ecx))); /* 0x00C36402: neg cl */
    _flag_k = FK_NARROW(FK_CMP, 24);
    MEM32(ebp + (-0x4)) = edi; /* 0x00C36404: mov dword ptr [ebp - 4], edi */
    MEM32(ebp + 0x18) = eax; /* 0x00C36407: mov dword ptr [ebp + 0x18], eax */
    { uint32_t _sa = ecx, _sb = ecx, _sc = (uint32_t)CMP_B(_flag_a, _flag_b); /* 0x00C3640A: sbb ecx, ecx */
      ecx = _sc ? 0xFFFFFFFFu : 0;
      _flag_a = recomp_flags_sbb(_sa, _sb, _sc); _flag_b = 0;
      _flag_k = FK_EFLAGS; _cf = _flag_a & 1u; }
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(0xFFFFE000u);
    ecx = ecx & 0xFFFFE000u; /* 0x00C3640C: and ecx, 0xffffe000 */
    _cf = 0;
    _flag_k = FK_TEST;
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(0x2000u);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    ecx = ecx + 0x2000u; /* 0x00C36412: add ecx, 0x2000 */
    _flag_k = FK_ADD;
    /* cmp eax, edx */ /* 0x00C36418: cmp eax, edx */
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(edx);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    MEM32(ebp + (-0x14)) = ecx; /* 0x00C3641A: mov dword ptr [ebp - 0x14], ecx */
    if (CMP_L(_flag_a, _flag_b)) goto L_00C36422; /* 0x00C3641D: jl 0xc36422 */
    MEM32(ebp + 0x18) = edx; /* 0x00C3641F: mov dword ptr [ebp + 0x18], edx */
L_00C36422:
    eax = MEM32(edi + 0xC); /* 0x00C36422: mov eax, dword ptr [edi + 0xc] */
    edx = MEM32(eax); /* 0x00C36425: mov edx, dword ptr [eax] */
    PUSH32(esp, ecx); /* 0x00C36427: push ecx */
    ebx = edi + 0x10; /* 0x00C36428: lea ebx, [edi + 0x10] */
    PUSH32(esp, ebx); /* 0x00C3642B: push ebx */
    PUSH32(esp, 0); /* 0x00C3642C: push 0 */
    PUSH32(esp, 0); /* 0x00C3642E: push 0 */
    PUSH32(esp, eax); /* 0x00C36430: push eax */
    RECOMP_ICALL_P(MEM32(edx + 0x2C), 0x17u, 0x17u, 0, (INDEX_ENTRY + 0x151u)); /* 0x00C36431: call dword ptr [edx + 0x2c] */
    RECOMP_FLAGS_IN();
    edx = MEM32(edi + 0x14); /* 0x00C36434: mov edx, dword ptr [edi + 0x14] */
    ecx = MEM32(ebx); /* 0x00C36437: mov ecx, dword ptr [ebx] */
    RECOMP_CALL_P(INDEX_CALL1, 0x17u, 0x17u, 0, (INDEX_ENTRY + 0x159u)); /* 0x00C36439: call 0xc67b90 */
    RECOMP_FLAGS_IN();
    ebx = MEM32(ebp + 0x18); /* 0x00C3643E: mov ebx, dword ptr [ebp + 0x18] */
    ecx = MEM32(ebp + (-0x14)); /* 0x00C36441: mov ecx, dword ptr [ebp - 0x14] */
L_00C36444:
    edi = MEM32(ebp + (-0x4)); /* 0x00C36444: mov edi, dword ptr [ebp - 4] */
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(0x10u);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    edi = edi + 0x10u; /* 0x00C36447: add edi, 0x10 */
    _flag_k = FK_ADD;
    /* cmp MEM32(edi), 0 */ /* 0x00C3644A: cmp dword ptr [edi], 0 */
    _flag_a = (uint32_t)(MEM32(edi)); _flag_b = (uint32_t)(0);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    if (CMP_NE(_flag_a, _flag_b)) goto L_00C3646E; /* 0x00C3644D: jne 0xc3646e */
    eax = MEM32(ebp + (-0x4)); /* 0x00C3644F: mov eax, dword ptr [ebp - 4] */
    eax = MEM32(eax + 0xC); /* 0x00C36452: mov eax, dword ptr [eax + 0xc] */
    edx = MEM32(eax); /* 0x00C36455: mov edx, dword ptr [eax] */
    PUSH32(esp, ecx); /* 0x00C36457: push ecx */
    PUSH32(esp, edi); /* 0x00C36458: push edi */
    PUSH32(esp, 0); /* 0x00C36459: push 0 */
    PUSH32(esp, 0); /* 0x00C3645B: push 0 */
    PUSH32(esp, eax); /* 0x00C3645D: push eax */
    RECOMP_ICALL_P(MEM32(edx + 0x2C), 0x17u, 0x17u, 0, (INDEX_ENTRY + 0x17Eu)); /* 0x00C3645E: call dword ptr [edx + 0x2c] */
    RECOMP_FLAGS_IN();
    eax = MEM32(ebp + (-0x4)); /* 0x00C36461: mov eax, dword ptr [ebp - 4] */
    edx = MEM32(eax + 0x14); /* 0x00C36464: mov edx, dword ptr [eax + 0x14] */
    ecx = MEM32(edi); /* 0x00C36467: mov ecx, dword ptr [edi] */
    RECOMP_CALL_P(INDEX_CALL1, 0x17u, 0x17u, 0, (INDEX_ENTRY + 0x189u)); /* 0x00C36469: call 0xc67b90 */
    RECOMP_FLAGS_IN();
L_00C3646E:
    edx = MEM32(edi); /* 0x00C3646E: mov edx, dword ptr [edi] */
    eax = MEM32(esi + 0x10); /* 0x00C36470: mov eax, dword ptr [esi + 0x10] */
    ecx = eax + eax * 2; /* 0x00C36473: lea ecx, [eax + eax*2] */
    eax = edx + ecx * 4; /* 0x00C36476: lea eax, [edx + ecx*4] */
    ecx = MEM32(ebp + 0x14); /* 0x00C36479: mov ecx, dword ptr [ebp + 0x14] */
    MEM32(ebp + (-0x1C)) = eax; /* 0x00C3647C: mov dword ptr [ebp - 0x1c], eax */
    eax = MEM32(ebp + 0x10); /* 0x00C3647F: mov eax, dword ptr [ebp + 0x10] */
    MEM32(esi + 0x20) = eax; /* 0x00C36482: mov dword ptr [esi + 0x20], eax */
    MEM32(esi + 0x24) = ecx; /* 0x00C36485: mov dword ptr [esi + 0x24], ecx */
    SET_LO8(edx, MEM8(INDEX_GLOBAL0)); /* 0x00C36488: mov dl, byte ptr [0x10d755e] */
    _flag_a = (uint32_t)(0) << 24; _flag_b = (uint32_t)(LO8(edx)) << 24;
    _cf = (LO8(edx)) != 0;
    SET_LO8(edx, (uint32_t)(-(int32_t)LO8(edx))); /* 0x00C3648E: neg dl */
    _flag_k = FK_NARROW(FK_CMP, 24);
    { uint32_t _sa = edx, _sb = edx, _sc = (uint32_t)CMP_B(_flag_a, _flag_b); /* 0x00C36490: sbb edx, edx */
      edx = _sc ? 0xFFFFFFFFu : 0;
      _flag_a = recomp_flags_sbb(_sa, _sb, _sc); _flag_b = 0;
      _flag_k = FK_EFLAGS; _cf = _flag_a & 1u; }
    edx = ~edx; /* 0x00C36492: not edx */
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(eax);
    edx = edx & eax; /* 0x00C36494: and edx, eax */
    _cf = 0;
    _flag_k = FK_TEST;
    eax = ebx + ebx * 2; /* 0x00C36496: lea eax, [ebx + ebx*2] */
    MEM32(ebp + (-0x18)) = eax; /* 0x00C36499: mov dword ptr [ebp - 0x18], eax */
    eax = MEM32(ebp + (-0x8)); /* 0x00C3649C: mov eax, dword ptr [ebp - 8] */
    MEM32(ebp + (-0x14)) = edx; /* 0x00C3649F: mov dword ptr [ebp - 0x14], edx */
    edx = MEM32(ebp + 0x8); /* 0x00C364A2: mov edx, dword ptr [ebp + 8] */
    ecx = eax + eax * 2; /* 0x00C364A5: lea ecx, [eax + eax*2] */
    eax = edx + ecx * 2; /* 0x00C364A8: lea eax, [edx + ecx*2] */
    MEM32(ebp + (-0x20)) = eax; /* 0x00C364AB: mov dword ptr [ebp - 0x20], eax */
    esi = MEM32(ebp + (-0x20)); /* 0x00C364AE: mov esi, dword ptr [ebp - 0x20] */
    edi = MEM32(ebp + (-0x1C)); /* 0x00C364B1: mov edi, dword ptr [ebp - 0x1c] */
    ecx = MEM32(ebp + (-0x18)); /* 0x00C364B4: mov ecx, dword ptr [ebp - 0x18] */
    ebx = MEM32(ebp + (-0x14)); /* 0x00C364B7: mov ebx, dword ptr [ebp - 0x14] */

    /* H5_INDEX_REGION_FAST_BEGIN */
    {
        uint32_t h5_n = ecx;
        if (h5_n >= 64u && h5_n <= 32766u) {
            uint32_t h5_steps = (h5_n + 13u) / 16u + h5_n / 4u + h5_n % 4u;
            uint64_t h5_src_end = (uint64_t)esi + h5_n * 2u;
            uint64_t h5_dst_end = (uint64_t)edi + h5_n * 4u;
            if ((!recomp_yield_hook ||
                 (RECOMP_BACKEDGE_COUNTER < RECOMP_YIELD_EVERY &&
                  h5_steps < RECOMP_YIELD_EVERY - RECOMP_BACKEDGE_COUNTER)) &&
                h5_src_end <= UINT32_MAX && h5_dst_end <= UINT32_MAX &&
                (h5_src_end <= edi || h5_dst_end <= esi) &&
                h5_index_region_host_ok(esi, edi, h5_n)) {
                typedef uint16_t h5_unaligned16 __attribute__((aligned(1),may_alias));
                typedef uint32_t h5_unaligned32 __attribute__((aligned(1),may_alias));


                typedef uint32_t h5_u32x4 __attribute__((vector_size(16)));
                h5_u32x4 h5_bias = {ebx,ebx,ebx,ebx}, h5_last = {0,0,0,0};
                _mm[1] = (uint64_t)ebx | ((uint64_t)ebx << 32);
                _mm[0] = 0;
                eax = h5_n - 2u;
                if (!index_warmup_original()) eax = (eax - 1u) % 16u + 1u;  /* its last step: 1..16 */
                do {
                    edx = *(volatile h5_unaligned32 *)ADDR(esi + eax * 2u);
                    eax -= 16u;
                } while ((int32_t)eax > 0);
                h5_last = index_expand(esi, edi, h5_n & ~3u, h5_bias);
                esi += (h5_n & ~3u) * 2u; edi += (h5_n & ~3u) * 4u;
                memcpy(&_mm[3], &h5_last, 16);
                ecx = h5_n % 4u;
                if (ecx) {
                    do {
                        eax = (uint32_t)*(volatile h5_unaligned16 *)ADDR(esi) + ebx;
                        *(volatile h5_unaligned32 *)ADDR(edi) = eax;
                        esi += 2u; edi += 4u; --ecx;
                    } while (ecx);
                    _flag_a=1u; _flag_b=1u; _flag_k=FK_DEC; _cf=0;
                } else {
                    _flag_a=0; _flag_b=0; _flag_k=FK_CMP; _cf=0;
                }
                RECOMP_BACKEDGE_COUNTER += h5_steps;
                goto L_00C36519;
            }
        }
    }
    /* H5_INDEX_REGION_FAST_END */
    /* cmp ecx, 4 */ /* 0x00C364BA: cmp ecx, 4 */
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(4);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    if (CMP_L(_flag_a, _flag_b)) goto L_00C36502; /* 0x00C364BD: jl 0xc36502 */
    _mm[1] = (uint64_t)(uint32_t)(ebx); /* 0x00C364BF: movd mm1, ebx */
    _mm[1] = mmx_punpckldq(_mm[1], _mm[1]); /* 0x00C364C2: punpckldq mm1, mm1 */
    _mm[0] = (_mm[0] ^ _mm[0]); /* 0x00C364C5: pxor mm0, mm0 */
    eax = ecx; /* 0x00C364C8: mov eax, ecx */
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(2);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    eax = eax - 2; /* 0x00C364CA: sub eax, 2 */
    _flag_k = FK_CMP;
L_00C364CD:
    edx = MEM32(esi + eax * 2); /* 0x00C364CD: mov edx, dword ptr [esi + eax*2] */
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(0x10u);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    eax = eax - 0x10u; /* 0x00C364D0: sub eax, 0x10 */
    _flag_k = FK_CMP;
    /* cmp eax, 0 */ /* 0x00C364D3: cmp eax, 0 */
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(0);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    RECOMP_BACKEDGE();
    if (CMP_G(_flag_a, _flag_b)) goto L_00C364CD; /* 0x00C364D6: jg 0xc364cd */
L_00C364D8:
    _mm[4] = MEM64(esi); /* 0x00C364D8: movq mm4, qword ptr [esi] */
    _flag_a = (uint32_t)(esi); _flag_b = (uint32_t)(8);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    esi = esi + 8; /* 0x00C364DB: add esi, 8 */
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(0x10u);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    edi = edi + 0x10u; /* 0x00C364DE: add edi, 0x10 */
    _flag_k = FK_ADD;
    _mm[3] = _mm[4]; /* 0x00C364E1: movq mm3, mm4 */
    _mm[3] = mmx_punpcklwd(_mm[3], _mm[0]); /* 0x00C364E4: punpcklwd mm3, mm0 */
    _mm[4] = mmx_punpckhwd(_mm[4], _mm[0]); /* 0x00C364E7: punpckhwd mm4, mm0 */
    _mm[3] = mmx_paddd(_mm[3], _mm[1]); /* 0x00C364EA: paddd mm3, mm1 */
    _mm[4] = mmx_paddd(_mm[4], _mm[1]); /* 0x00C364ED: paddd mm4, mm1 */
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(4);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    ecx = ecx - 4; /* 0x00C364F0: sub ecx, 4 */
    _flag_k = FK_CMP;
    MEM64(edi + (-0x10)) = _mm[3]; /* 0x00C364F3: movq qword ptr [edi - 0x10], mm3 */
    MEM64(edi + (-0x8)) = _mm[4]; /* 0x00C364F7: movq qword ptr [edi - 8], mm4 */
    /* cmp ecx, 4 */ /* 0x00C364FB: cmp ecx, 4 */
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(4);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    RECOMP_BACKEDGE();
    if (CMP_AE(_flag_a, _flag_b)) goto L_00C364D8; /* 0x00C364FE: jae 0xc364d8 */
    /* emms */ /* 0x00C36500: emms  */
L_00C36502:
    /* cmp ecx, 0 */ /* 0x00C36502: cmp ecx, 0 */
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(0);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    if (CMP_LE(_flag_a, _flag_b)) goto L_00C36519; /* 0x00C36505: jle 0xc36519 */
L_00C36507:
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    eax = 0; /* 0x00C36507: xor eax, eax */
    _cf = 0;
    _flag_k = FK_TEST;
    SET_LO16(eax, MEM16(esi)); /* 0x00C36509: mov ax, word ptr [esi] */
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(ebx);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    eax = eax + ebx; /* 0x00C3650C: add eax, ebx */
    _flag_k = FK_ADD;
    MEM32(edi) = eax; /* 0x00C3650E: mov dword ptr [edi], eax */
    _flag_a = (uint32_t)(esi); _flag_b = (uint32_t)(2);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    esi = esi + 2; /* 0x00C36510: add esi, 2 */
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(4);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    edi = edi + 4; /* 0x00C36513: add edi, 4 */
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(1);
    ecx = ecx - 1; /* 0x00C36516: dec ecx */
    _flag_k = FK_DEC;
    RECOMP_BACKEDGE();
    if (/* dec result */ CMP_NE(_flag_a, _flag_b)) goto L_00C36507; /* 0x00C36517: jne 0xc36507 */
L_00C36519:
    eax = MEM32(ebp + 0x18); /* 0x00C36519: mov eax, dword ptr [ebp + 0x18] */
    ecx = MEM32(ebp + (-0xC)); /* 0x00C3651C: mov ecx, dword ptr [ebp - 0xc] */
    _flag_a = (uint32_t)(MEM32(ecx + 0x10)); _flag_b = (uint32_t)(eax);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    MEM32(ecx + 0x10) = MEM32(ecx + 0x10) + eax; /* 0x00C3651F: add dword ptr [ecx + 0x10], eax */
    _flag_k = FK_ADD;
    ecx = MEM32(ebp + 0xC); /* 0x00C36522: mov ecx, dword ptr [ebp + 0xc] */
    _flag_a = (uint32_t)(MEM32(ebp + (-0x8))); _flag_b = (uint32_t)(eax);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    MEM32(ebp + (-0x8)) = MEM32(ebp + (-0x8)) + eax; /* 0x00C36525: add dword ptr [ebp - 8], eax */
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(eax);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    ecx = ecx - eax; /* 0x00C36528: sub ecx, eax */
    _flag_k = FK_CMP;
    /* test ecx, ecx */ /* 0x00C3652A: test ecx, ecx */
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(ecx);
    _cf = 0;
    _flag_k = FK_TEST;
    MEM32(ebp + 0xC) = ecx; /* 0x00C3652C: mov dword ptr [ebp + 0xc], ecx */
    RECOMP_BACKEDGE();
    if ((((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) != 0u && (((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) & 0x80000000u) == 0u)) goto L_00C3635B; /* 0x00C3652F: jg 0xc3635b */
    ebx = POP32_VAL(esp); /* 0x00C36535: pop ebx */
L_00C36536:
    edi = POP32_VAL(esp); /* 0x00C36536: pop edi */
    esi = POP32_VAL(esp); /* 0x00C36537: pop esi */
    esp = ebp; /* 0x00C36538: mov esp, ebp */
    ebp = POP32_VAL(esp); /* 0x00C3653A: pop ebp */
    esp += 24; { RECOMP_EXIT_P(0xFFu); return; } /* 0x00C3653B: ret 0x14 */
    RECOMP_EXIT_P(0xFFu);
}
#undef RECOMP_BACKEDGE_COUNTER
#undef RECOMP_BACKEDGE_OUT
#undef RECOMP_BACKEDGE_IN
#define RECOMP_BACKEDGE_COUNTER g_backedges
#define RECOMP_BACKEDGE_OUT() ((void)0)
#define RECOMP_BACKEDGE_IN() ((void)0)


/* <data>/hot2-index-original = 1 runs the lifted body (A/B and rollback). */
void void_index_native_dispatch(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    if (void_native_mode_get(&cache, "hot2-index-original", "[hot2-index] original=%d (cached for this process)")) INDEX_ORIGINAL();
    else void_index_native();
}
