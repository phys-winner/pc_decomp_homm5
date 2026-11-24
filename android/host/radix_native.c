/* One pass of the engine's LSD radix sort (0x008800B0, Tribes of the East): 256 bucket lists of the
 * indices by the byte (int32)key >> shift, built in a temporary of the game's allocator, then written
 * back ascending (mode 0), descending (1), or the high half descending forward and the low half from the
 * end (2: float keys). 0x008805C0 runs it three times for the transparent meshes' triangle order
 * (0x0087E480, ~3 % of the game's thread on the adventure map, the test tablet 2026-11-21) and 0x00C6A8B0 four
 * times. This is the production body (tools/build_android.py: protocol, x87, separate guest memory; the
 * back-edge counter global, as the localized one publishes it at every transfer) with one change: when
 * the indices are a permutation of [0, n), the temporary, the indices, the keys, the bucket heads and the
 * vector do not overlap where one is written, and the back-edge budget covers every loop (no hand-over
 * could happen inside them), the loops run natively and leave every register, the memory, the bucket
 * heads and the counter as the original loops do. Anything else runs the original loops.
 * tests/test_radix_native.py compares both on the production oracle. <userdata>/native-radix-original
 * containing 1 keeps the original body.
 * Every edition (2026-11-22, TECHDEBT-LEGACY T22): 1.6's 0x008C7930 and 2.1's 0x008613A0 are the same
 * machine code, and their production bodies are this text but for the addresses, which their contracts map
 * (reference_addresses; tools/native_routes.py routes each engine's seven calls). */
#define RECOMP_GENERATED_CODE
#define RECOMP_LOCAL_REGS
#include "host.h"
#include <stdio.h>
#include <stdlib.h>
#include "native_mode.h"

extern void sub_008800B0(void);
extern void sub_008791F0(void);
extern void sub_00879240(void);

static int radix_disjoint(uint32_t a, uint64_t a_bytes, uint32_t b, uint64_t b_bytes)
{
    return (uint64_t)a + a_bytes <= b || (uint64_t)b + b_bytes <= a;
}

/* The loops of 0x008800FA..0x008801DD, natively. 1 when they ran (registers as at 0x008801DF). */
static int radix_fast(uint32_t *eax_, uint32_t *ecx_, uint32_t *edx_, uint32_t *ebx_, uint32_t *esi_, uint32_t *edi_,
                      uint32_t esp_, uint32_t vector)
{
    int32_t n = (int32_t)*esi_;
    uint32_t mode = MEM32(esp_ + 0x424), temp = *eax_, keys = MEM32(esp_ + 0x18), shift = MEM32(esp_ + 0x10) & 31u;
    uint32_t table = esp_ + 0x1C, begin = MEM32(vector);
    uint64_t count = n > 0 ? (uint64_t)n : 0u, bytes = count * 4u;
    uint32_t outer = mode <= 2u ? 256u : 0u;
    uint64_t total = 2u * count + outer;
    if (count > (1u << 22)) return 0;
    if (recomp_yield_hook && (RECOMP_BACKEDGE_COUNTER >= RECOMP_YIELD_EVERY ||
                              total >= (uint64_t)(RECOMP_YIELD_EVERY - RECOMP_BACKEDGE_COUNTER))) return 0;
    if (count) {
        if ((uint64_t)temp + bytes > 0xFFFFFFFFull || (uint64_t)begin + bytes > 0xFFFFFFFFull ||
            (uint64_t)keys + bytes > 0xFFFFFFFFull) return 0;
        /* written in the first loop: the temporary and the heads; in the second: the indices. The frame
           (esp+0x10: shift, n * 4, keys, then the heads) is read on every round of the original loops. */
        uint32_t frame = esp_ + 0x10u;
        if (!radix_disjoint(temp, bytes, begin, bytes) || !radix_disjoint(temp, bytes, keys, bytes) ||
            !radix_disjoint(temp, bytes, frame, 0x40C) || !radix_disjoint(temp, bytes, vector, 8) ||
            !radix_disjoint(table, 0x400, begin, bytes) || !radix_disjoint(table, 0x400, keys, bytes) ||
            !radix_disjoint(table, 0x400, vector, 8) || !radix_disjoint(begin, bytes, vector, 8) ||
            !radix_disjoint(begin, bytes, frame, 0x40C)) return 0;
        if (!void_vm_writable(temp, (uint32_t)bytes) || !void_vm_writable(begin, (uint32_t)bytes) ||
            !void_vm_readable(keys, (uint32_t)bytes)) return 0;
        /* a permutation: every list ends, every write stays inside the indices and the temporary */
        static uint32_t *stamp;
        static uint32_t stamp_cap, stamp_epoch;
        if (count > stamp_cap) {
            uint32_t *grown = (uint32_t *)calloc((size_t)count, sizeof *grown);
            if (!grown) return 0;
            free(stamp);
            stamp = grown;
            stamp_cap = (uint32_t)count;
            stamp_epoch = 0;
        }
        if (++stamp_epoch == 0) { memset(stamp, 0, (size_t)stamp_cap * sizeof *stamp); stamp_epoch = 1; }
        const uint32_t *perm = (const uint32_t *)GPTR(begin);
        for (uint64_t i = 0; i < count; ++i) {
            uint32_t v = perm[i];
            if (v >= count || stamp[v] == stamp_epoch) return 0;
            stamp[v] = stamp_epoch;
        }
    }
    uint32_t *heads = (uint32_t *)GPTR(table);
    uint32_t *perm = (uint32_t *)GPTR(begin), *next = (uint32_t *)GPTR(temp);
    const uint32_t *key = (const uint32_t *)GPTR(keys);
    uint32_t ebx = *ebx_, ecx = *ecx_, edx = *edx_, edi = *edi_, esi = *esi_;
    if (n > 0) {
        uint32_t slot = 0, old = 0, idx = 0;
        for (uint32_t i = 0; i < (uint32_t)n; ++i) {
            idx = perm[i];
            slot = ((uint32_t)((int32_t)key[idx] >> shift)) & 0xFFu;
            old = heads[slot];
            next[idx] = old;
            heads[slot] = idx;
        }
        ebx = (uint32_t)n;
        ecx = table + slot * 4u;
        edx = old;
        edi = idx;
        edi = MEM32(esp_ + 0x14);              /* 0x0088012B */
    }
    edx = mode;
    ecx = begin;
    esi = edi + ecx - 4u;
    uint32_t written = 0;
    if (mode == 0) {
        uint32_t w = 0, v = 0;
        for (uint32_t b = 0; b < 256u; ++b)
            for (v = heads[b]; (int32_t)v >= 0; v = next[v]) perm[w++] = v;
        esi = 256u; ecx = begin + 4u * w; edx = v; written = w;
    } else if (mode == 1) {
        uint32_t w = 0, v = 0;
        for (int32_t b = 255; b >= 0; --b)
            for (v = heads[b]; (int32_t)v >= 0; v = next[v]) perm[w++] = v;
        esi = 0xFFFFFFFFu; ecx = begin + 4u * w; edx = v; written = w;
    } else if (mode == 2) {
        uint32_t w = 0, v = 0, back = esi;
        for (int32_t b = 255; b >= 128; --b)
            for (v = heads[b]; (int32_t)v >= 0; v = next[v]) perm[w++] = v;
        uint32_t forward = begin + 4u * w;
        edi = 0x7Fu;
        for (int32_t b = 127; b >= 0; --b)
            for (v = heads[b]; (int32_t)v >= 0; v = next[v]) { MEM32(back) = v; back -= 4u; ++written; }
        written += w;
        edx = 0xFFFFFFFFu; ecx = v; esi = back;
        (void)forward;
    } else {
        edx = mode - 2u;
    }
    RECOMP_BACKEDGE_COUNTER += (uint32_t)(count + (mode <= 2u ? written + outer : 0u));
    *ebx_ = ebx; *ecx_ = ecx; *edx_ = edx; *edi_ = edi; *esi_ = esi;
    return 1;
}

static void radix_pass(void) {
    uint32_t _cf = 0;
    int _df = 1;
    uint32_t _flag_k = FK_NONE;
    uint32_t _flag_a = 0, _flag_b = 0;
    uint32_t _itail_tgt = 0;
    RECOMP_REGS_LOCALS
    RECOMP_ENTER(0x008800B0u);

L_008800B0:
    _flag_a = (uint32_t)(esp); _flag_b = (uint32_t)(0x40Cu);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    esp = esp - 0x40Cu; /* 0x008800B0: sub esp, 0x40c */
    _flag_k = FK_CMP;
    PUSH32(esp, ebx); /* 0x008800B6: push ebx */
    PUSH32(esp, ebp); /* 0x008800B7: push ebp */
    ebp = MEM32(esp + 0x418); /* 0x008800B8: mov ebp, dword ptr [esp + 0x418] */
    PUSH32(esp, esi); /* 0x008800BF: push esi */
    esi = MEM32(ebp + 0x4); /* 0x008800C0: mov esi, dword ptr [ebp + 4] */
    _flag_a = (uint32_t)(esi); _flag_b = (uint32_t)(MEM32(ebp));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    esi = esi - MEM32(ebp); /* 0x008800C3: sub esi, dword ptr [ebp] */
    _flag_k = FK_CMP;
    PUSH32(esp, edi); /* 0x008800C6: push edi */
    MEM32(esp + 0x10) = ecx; /* 0x008800C7: mov dword ptr [esp + 0x10], ecx */
    _flag_a = (uint32_t)((eax | 0xFFFFFFFFu)); _flag_b = (uint32_t)((eax | 0xFFFFFFFFu));
    eax = eax | 0xFFFFFFFFu; /* 0x008800CB: or eax, 0xffffffff */
    _cf = 0;
    _flag_k = FK_TEST;
    ecx = 0x100u; /* 0x008800CE: mov ecx, 0x100 */
    edi = esp + 0x1C; /* 0x008800D3: lea edi, [esp + 0x1c] */
    { uint32_t _n = ecx, _b = _n * 4u; /* 0x008800D7: rep stosd dword ptr es:[edi], eax */ if (_df > 0) { MEMSET32((void*)ADDR(edi), eax, _n); edi += _b; } else { MEMSET32((void*)ADDR(edi - _b + 4u), eax, _n); edi -= _b; } ecx = 0; }
    if (2u) _cf = (((esi) >> 1) & 1u); /* 0x008800D9: sar esi, 2 */
    if (2u) { _flag_a = recomp_flags_pack(((uint32_t)((int32_t)esi >> 2u)), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    esi = (uint32_t)((int32_t)esi >> 2u);
    edi = esi * 4; /* 0x008800DC: lea edi, [esi*4] */
    PUSH32(esp, edi); /* 0x008800E3: push edi */
    MEM32(esp + 0x1C) = edx; /* 0x008800E4: mov dword ptr [esp + 0x1c], edx */
    MEM32(esp + 0x18) = edi; /* 0x008800E8: mov dword ptr [esp + 0x18], edi */
    RECOMP_CALL_P(sub_008791F0, 0x17u, 0x17u, 0, 0x008800ECu); /* 0x008800EC: call 0x8791f0 */
    RECOMP_FLAGS_IN();
    _flag_a = (uint32_t)(esp); _flag_b = (uint32_t)(4);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    esp = esp + 4; /* 0x008800F1: add esp, 4 */
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    ebx = 0; /* 0x008800F4: xor ebx, ebx */
    _cf = 0;
    _flag_k = FK_TEST;
    /* test esi, esi */ /* 0x008800F6: test esi, esi */
    _flag_a = (uint32_t)(esi); _flag_b = (uint32_t)(esi);
    _cf = 0;
    _flag_k = FK_TEST;
    /* NATIVE_FAST_PATH_BEGIN: esi = n, eax = the temporary, ebp = the vector, [esp+0x10] the shift,
       [esp+0x18] the keys, [esp+0x14] n * 4, [esp+0x1C..] the 256 bucket heads, [esp+0x424] the mode */
    if (radix_fast(&eax, &ecx, &edx, &ebx, &esi, &edi, esp, ebp)) goto L_008801DF;
    /* NATIVE_FAST_PATH_END */
    if ((((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) == 0u || (((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) & 0x80000000u) != 0u)) goto L_0088012F; /* 0x008800F8: jle 0x88012f */
L_008800FA:
    ebx = ebx; /* 0x008800FA: lea ebx, [ebx] */
L_00880100:
    ecx = MEM32(ebp); /* 0x00880100: mov ecx, dword ptr [ebp] */
    edi = MEM32(ecx + ebx * 4); /* 0x00880103: mov edi, dword ptr [ecx + ebx*4] */
    edx = MEM32(esp + 0x18); /* 0x00880106: mov edx, dword ptr [esp + 0x18] */
    edx = MEM32(edx + edi * 4); /* 0x0088010A: mov edx, dword ptr [edx + edi*4] */
    ecx = MEM32(esp + 0x10); /* 0x0088010D: mov ecx, dword ptr [esp + 0x10] */
    if (((LO8(ecx)) & 31)) _cf = ((((LO8(ecx)) & 31)) <= 32 ? (((edx) >> ((((LO8(ecx)) & 31)) - 1)) & 1u) : (((edx) >> 31) & 1u)); /* 0x00880111: sar edx, cl */
    if (((LO8(ecx)) & 31)) { _flag_a = recomp_flags_pack(((uint32_t)((int32_t)edx >> ((LO8(ecx)) & 31))), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    edx = (uint32_t)((int32_t)edx >> ((LO8(ecx)) & 31));
    _flag_a = (uint32_t)(ebx); _flag_b = (uint32_t)(1);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    ebx = ebx + 1; /* 0x00880113: add ebx, 1 */
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(0xFFu);
    edx = edx & 0xFFu; /* 0x00880116: and edx, 0xff */
    _cf = 0;
    _flag_k = FK_TEST;
    /* cmp ebx, esi */ /* 0x0088011C: cmp ebx, esi */
    _flag_a = (uint32_t)(ebx); _flag_b = (uint32_t)(esi);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    ecx = esp + edx * 4 + 0x1C; /* 0x0088011E: lea ecx, [esp + edx*4 + 0x1c] */
    edx = MEM32(ecx); /* 0x00880122: mov edx, dword ptr [ecx] */
    MEM32(eax + edi * 4) = edx; /* 0x00880124: mov dword ptr [eax + edi*4], edx */
    MEM32(ecx) = edi; /* 0x00880127: mov dword ptr [ecx], edi */
    RECOMP_BACKEDGE();
    if (CMP_L(_flag_a, _flag_b)) goto L_00880100; /* 0x00880129: jl 0x880100 */
L_0088012B:
    edi = MEM32(esp + 0x14); /* 0x0088012B: mov edi, dword ptr [esp + 0x14] */
L_0088012F:
    edx = MEM32(esp + 0x424); /* 0x0088012F: mov edx, dword ptr [esp + 0x424] */
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(0);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    edx = edx - 0; /* 0x00880136: sub edx, 0 */
    _flag_k = FK_CMP;
    ecx = MEM32(ebp); /* 0x00880139: mov ecx, dword ptr [ebp] */
    esi = edi + ecx + (-0x4); /* 0x0088013C: lea esi, [edi + ecx - 4] */
    if (/* sub result */ CMP_EQ(_flag_a, _flag_b)) goto L_008801BB; /* 0x00880140: je 0x8801bb */
L_00880142:
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(1);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    edx = edx - 1; /* 0x00880142: sub edx, 1 */
    _flag_k = FK_CMP;
    if (/* sub result */ CMP_EQ(_flag_a, _flag_b)) goto L_0088019B; /* 0x00880145: je 0x88019b */
L_00880147:
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(1);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    edx = edx - 1; /* 0x00880147: sub edx, 1 */
    _flag_k = FK_CMP;
    if (/* sub result */ CMP_NE(_flag_a, _flag_b)) goto L_008801DF; /* 0x0088014A: jne 0x8801df */
L_00880150:
    edi = 0xFFu; /* 0x00880150: mov edi, 0xff */
L_00880155:
    edx = MEM32(esp + edi * 4 + 0x1C); /* 0x00880155: mov edx, dword ptr [esp + edi*4 + 0x1c] */
    /* test edx, edx */ /* 0x00880159: test edx, edx */
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(edx);
    _cf = 0;
    _flag_k = FK_TEST;
    if (((((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) & 0x80000000u) != 0u)) goto L_0088016C; /* 0x0088015B: jl 0x88016c */
L_0088015D:
    ecx = ecx; /* 0x0088015D: lea ecx, [ecx] */
L_00880160:
    MEM32(ecx) = edx; /* 0x00880160: mov dword ptr [ecx], edx */
    edx = MEM32(eax + edx * 4); /* 0x00880162: mov edx, dword ptr [eax + edx*4] */
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(4);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    ecx = ecx + 4; /* 0x00880165: add ecx, 4 */
    _flag_k = FK_ADD;
    /* test edx, edx */ /* 0x00880168: test edx, edx */
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(edx);
    _cf = 0;
    _flag_k = FK_TEST;
    RECOMP_BACKEDGE();
    if (((((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) & 0x80000000u) == 0u)) goto L_00880160; /* 0x0088016A: jge 0x880160 */
L_0088016C:
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(1);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    edi = edi - 1; /* 0x0088016C: sub edi, 1 */
    _flag_k = FK_CMP;
    /* cmp edi, 0x80u */ /* 0x0088016F: cmp edi, 0x80 */
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(0x80u);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    RECOMP_BACKEDGE();
    if (CMP_GE(_flag_a, _flag_b)) goto L_00880155; /* 0x00880175: jge 0x880155 */
L_00880177:
    edx = 0x7Fu; /* 0x00880177: mov edx, 0x7f */
    esp = esp; /* 0x0088017C: lea esp, [esp] */
L_00880180:
    ecx = MEM32(esp + edx * 4 + 0x1C); /* 0x00880180: mov ecx, dword ptr [esp + edx*4 + 0x1c] */
    /* test ecx, ecx */ /* 0x00880184: test ecx, ecx */
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(ecx);
    _cf = 0;
    _flag_k = FK_TEST;
    if (((((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) & 0x80000000u) != 0u)) goto L_00880194; /* 0x00880186: jl 0x880194 */
L_00880188:
    MEM32(esi) = ecx; /* 0x00880188: mov dword ptr [esi], ecx */
    ecx = MEM32(eax + ecx * 4); /* 0x0088018A: mov ecx, dword ptr [eax + ecx*4] */
    _flag_a = (uint32_t)(esi); _flag_b = (uint32_t)(4);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    esi = esi - 4; /* 0x0088018D: sub esi, 4 */
    _flag_k = FK_CMP;
    /* test ecx, ecx */ /* 0x00880190: test ecx, ecx */
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(ecx);
    _cf = 0;
    _flag_k = FK_TEST;
    RECOMP_BACKEDGE();
    if (((((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) & 0x80000000u) == 0u)) goto L_00880188; /* 0x00880192: jge 0x880188 */
L_00880194:
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(1);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    edx = edx - 1; /* 0x00880194: sub edx, 1 */
    _flag_k = FK_CMP;
    RECOMP_BACKEDGE();
    if (/* sub result */ CMP_NS(_flag_a, _flag_b)) goto L_00880180; /* 0x00880197: jns 0x880180 */
L_00880199:
    goto L_008801DF; /* 0x00880199: jmp 0x8801df */
L_0088019B:
    esi = 0xFFu; /* 0x0088019B: mov esi, 0xff */
L_008801A0:
    edx = MEM32(esp + esi * 4 + 0x1C); /* 0x008801A0: mov edx, dword ptr [esp + esi*4 + 0x1c] */
    /* test edx, edx */ /* 0x008801A4: test edx, edx */
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(edx);
    _cf = 0;
    _flag_k = FK_TEST;
    if (((((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) & 0x80000000u) != 0u)) goto L_008801B4; /* 0x008801A6: jl 0x8801b4 */
L_008801A8:
    MEM32(ecx) = edx; /* 0x008801A8: mov dword ptr [ecx], edx */
    edx = MEM32(eax + edx * 4); /* 0x008801AA: mov edx, dword ptr [eax + edx*4] */
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(4);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    ecx = ecx + 4; /* 0x008801AD: add ecx, 4 */
    _flag_k = FK_ADD;
    /* test edx, edx */ /* 0x008801B0: test edx, edx */
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(edx);
    _cf = 0;
    _flag_k = FK_TEST;
    RECOMP_BACKEDGE();
    if (((((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) & 0x80000000u) == 0u)) goto L_008801A8; /* 0x008801B2: jge 0x8801a8 */
L_008801B4:
    _flag_a = (uint32_t)(esi); _flag_b = (uint32_t)(1);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    esi = esi - 1; /* 0x008801B4: sub esi, 1 */
    _flag_k = FK_CMP;
    RECOMP_BACKEDGE();
    if (/* sub result */ CMP_NS(_flag_a, _flag_b)) goto L_008801A0; /* 0x008801B7: jns 0x8801a0 */
L_008801B9:
    goto L_008801DF; /* 0x008801B9: jmp 0x8801df */
L_008801BB:
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    esi = 0; /* 0x008801BB: xor esi, esi */
    _cf = 0;
    _flag_k = FK_TEST;
    ecx = ecx; /* 0x008801BD: lea ecx, [ecx] */
L_008801C0:
    edx = MEM32(esp + esi * 4 + 0x1C); /* 0x008801C0: mov edx, dword ptr [esp + esi*4 + 0x1c] */
    /* test edx, edx */ /* 0x008801C4: test edx, edx */
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(edx);
    _cf = 0;
    _flag_k = FK_TEST;
    if (((((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) & 0x80000000u) != 0u)) goto L_008801D4; /* 0x008801C6: jl 0x8801d4 */
L_008801C8:
    MEM32(ecx) = edx; /* 0x008801C8: mov dword ptr [ecx], edx */
    edx = MEM32(eax + edx * 4); /* 0x008801CA: mov edx, dword ptr [eax + edx*4] */
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(4);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    ecx = ecx + 4; /* 0x008801CD: add ecx, 4 */
    _flag_k = FK_ADD;
    /* test edx, edx */ /* 0x008801D0: test edx, edx */
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(edx);
    _cf = 0;
    _flag_k = FK_TEST;
    RECOMP_BACKEDGE();
    if (((((uint32_t)(_flag_a) & (uint32_t)(_flag_b)) & 0x80000000u) == 0u)) goto L_008801C8; /* 0x008801D2: jge 0x8801c8 */
L_008801D4:
    _flag_a = (uint32_t)(esi); _flag_b = (uint32_t)(1);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    esi = esi + 1; /* 0x008801D4: add esi, 1 */
    _flag_k = FK_ADD;
    /* cmp esi, 0x100u */ /* 0x008801D7: cmp esi, 0x100 */
    _flag_a = (uint32_t)(esi); _flag_b = (uint32_t)(0x100u);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    RECOMP_BACKEDGE();
    if (CMP_L(_flag_a, _flag_b)) goto L_008801C0; /* 0x008801DD: jl 0x8801c0 */
L_008801DF:
    /* test eax, eax */ /* 0x008801DF: test eax, eax */
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(eax);
    _cf = 0;
    _flag_k = FK_TEST;
    edi = POP32_VAL(esp); /* 0x008801E1: pop edi */
    esi = POP32_VAL(esp); /* 0x008801E2: pop esi */
    ebp = POP32_VAL(esp); /* 0x008801E3: pop ebp */
    ebx = POP32_VAL(esp); /* 0x008801E4: pop ebx */
    if (TEST_Z(_flag_a, _flag_b)) goto L_008801F0; /* 0x008801E5: je 0x8801f0 */
L_008801E7:
    PUSH32(esp, eax); /* 0x008801E7: push eax */
    RECOMP_CALL_P(sub_00879240, 0x17u, 0x17u, 0, 0x008801E8u); /* 0x008801E8: call 0x879240 */
    RECOMP_FLAGS_IN();
    _flag_a = (uint32_t)(esp); _flag_b = (uint32_t)(4);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    esp = esp + 4; /* 0x008801ED: add esp, 4 */
    _flag_k = FK_ADD;
L_008801F0:
    _flag_a = (uint32_t)(esp); _flag_b = (uint32_t)(0x40Cu);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    esp = esp + 0x40Cu; /* 0x008801F0: add esp, 0x40c */
    _flag_k = FK_ADD;
    esp += 12; { RECOMP_EXIT_P(0xFFu); return; } /* 0x008801F6: ret 8 */
    RECOMP_EXIT_P(0xFFu);
}

static int radix_original(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    return void_native_mode_get(&cache, "native-radix-original", "[radix-native] original=%d (cached for this process)");
}

void void_radix_pass(void) { radix_pass(); }
void void_radix_pass_dispatch(void) { if (radix_original()) sub_008800B0(); else radix_pass(); }
