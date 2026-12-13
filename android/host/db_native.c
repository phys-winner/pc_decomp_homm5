/* ToE DB string/hash leaves. Original allocation and guest call frames remain
 * in order. Bulk loops run only without a possible guest-thread hand-over;
 * range overlap and yield cases keep the original ordered byte loop/body.
 * The trained generated bodies remain available for fallback and PGO. */
#define RECOMP_GENERATED_CODE
#define RECOMP_LOCAL_REGS
#define RECOMP_PLAIN_MEMORY
#include "host.h"
#include <string.h>

#ifndef HOMM5_LEGACY_UI
void sub_008791F0(void);
void sub_00401B20(void);
void sub_00401C60(void);
void sub_004C77C0(void);
void sub_009EABB0(void);
void sub_009EAE90(void);
void sub_00BF67A0(void);
void sub_00CF0E30(void);
void sub_00BF6D60(void);
void sub_00BF69A0(void);
void sub_00C44020(void);

/* Diagnostic call-protocol builds deliberately publish dead intermediate flags
 * and callee-saved locals. Their observational contract is the original body. */
#ifdef RECOMP_PROTOCOL_CHECK
#define DB_DIAGNOSTIC_FALLBACK(original) do { original(); return; } while (0)
#else
#define DB_DIAGNOSTIC_FALLBACK(original) ((void)0)
#endif

static int db_yields(uint64_t count)
{
    return count && recomp_yield_hook &&
           (g_backedges >= RECOMP_YIELD_EVERY || count >= RECOMP_YIELD_EVERY - g_backedges);
}

/* Linear construction of 28-byte input records. Padding and the first word
 * are deliberately untouched; this is not a memset of the whole record. */
void void_db_records_init(void)
{
    DB_DIAGNOSTIC_FALLBACK(sub_00C44020);
    uint32_t first = g_ecx, count = g_edx;
    if ((int32_t)count > 0 && (count > 0x100000u || first < 0x10000u ||
        (uint64_t)first + (uint64_t)count * 28u > UINT32_MAX || db_yields(count) ||
        ((uint64_t)first < (uint64_t)g_esp + 4u &&
         (uint64_t)first + (uint64_t)count * 28u > (uint64_t)g_esp - 4u))) {
        sub_00C44020(); return;
    }
    RECOMP_REGS_LOCALS
    uint32_t _flag_k, _flag_a, _flag_b, _cf;
    RECOMP_ENTER(0x00C44020u);
    eax = first; ecx = 0;
    if ((int32_t)count > 0) {
        PUSH32(esp, esi);
        for (uint32_t i = 0; i < count; ++i, eax += 28u) {
            MEM32(eax + 4) = 0; MEM32(eax + 8) = 0; MEM32(eax + 12) = 6;
            MEM32(eax + 16) = 0; MEM8(eax + 20) = 0; MEM32(eax + 24) = 0;
        }
        edx = 0; g_backedges += count; esi = POP32_VAL(esp);
    }
    esp += 4; RECOMP_EXIT_P(0xFFu);
}

/* Check the live ASCII half, not a remembered locale/epoch. Word lanes are
 * admitted only below 128; every high-bit byte still uses its live table entry.
 * Guest code can replace any byte between calls or at a hand-over. */
static int db_ascii_table_at(uint32_t address)
{
    static const uint8_t plain[128] = {
        0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,
        16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,
        32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,
        48,49,50,51,52,53,54,55,56,57,58,59,60,61,62,63,
        64,97,98,99,100,101,102,103,104,105,106,107,108,109,110,111,
        112,113,114,115,116,117,118,119,120,121,122,91,92,93,94,95,
        96,97,98,99,100,101,102,103,104,105,106,107,108,109,110,111,
        112,113,114,115,116,117,118,119,120,121,122,123,124,125,126,127
    };
    return !memcmp(GPTR(address), plain, sizeof plain);
}

/* ASCII-only lanes cannot carry across bytes in either addition. */
static uint64_t db_ascii_word(uint64_t word)
{
    uint64_t upper = (word + UINT64_C(0x3F3F3F3F3F3F3F3F)) &
                     ~(word + UINT64_C(0x2525252525252525)) & UINT64_C(0x8080808080808080);
    return word | (upper >> 2);
}

/* Active records with both timers disabled and a coefficient in (-10,10)
 * make no guest calls. Integrate their queued signed counts exactly, including
 * the original dead stack locals and every reset; this is not an idle-input
 * shortcut. The original loop still performs its compare/backedge per node.
 * Refuse stack aliases before reading ahead, and diagnostic flag publication. */
int void_db_input_untimed(uint32_t node, uint32_t frame,
                          uint32_t *ecx, uint32_t *edx, uint32_t *ebp, uint32_t *edi)
{
#ifdef RECOMP_PROTOCOL_CHECK
    return 0;
#else
    if (node > UINT32_MAX - 0xA4u || frame > UINT32_MAX - 0x48u ||
        ((uint64_t)node < (uint64_t)frame + 0x48u && (uint64_t)node + 0xA4u > frame) ||
        MEM8(node + 0xD) || MEM8(node + 0x38) || MEM8(node + 0x58)) return 0;
    int64_t coefficient = (int64_t)MEM64(node + 0x98);
    if (coefficient <= -10 || coefficient >= 10) return 0;
    uint32_t now = MEM32(frame + 0x44), first = MEM32(node + 0x40);
    MEM32(frame + 0x14) = first;
    MEM32(node + 0x40) = 0; MEM32(node + 0x44) = 0; MEM32(node + 0x50) = now;
    MEM32(frame + 0x28) = first; MEM32(frame + 0x2C) = (int32_t)first < 0 ? UINT32_MAX : 0;
    uint32_t second = MEM32(node + 0x60);
    MEM32(frame + 0x14) = second;
    MEM32(node + 0x60) = 0; MEM32(node + 0x64) = 0; MEM32(node + 0x70) = now;
    MEM32(frame + 0x34) = (int32_t)second < 0 ? UINT32_MAX : 0;
    uint32_t third = MEM32(node + 0x90);
    MEM32(frame + 0x14) = third; MEM32(frame + 0x3C) = 0;
    MEM32(node + 0x90) = 0; MEM32(node + 0x94) = 0; MEM32(node + 0xA0) = now;
    *ecx = MEM32(node + 0x78); *edi = MEM32(node + 0x7C); *ebp = second;
    uint64_t sum = ((uint64_t)*edi << 32) | *ecx;
    sum += (uint64_t)(int64_t)(int32_t)third;
    sum += (uint64_t)(int64_t)(int32_t)second;
    sum += (uint64_t)(int64_t)(int32_t)first;
    MEM32(node + 0x78) = 0;
    uint64_t aggregate = ((uint64_t)MEM32(frame + 0x24) << 32) | MEM32(frame + 0x20);
    aggregate += sum;
    MEM32(frame + 0x20) = (uint32_t)aggregate;
    MEM32(node + 0x7C) = 0;
    MEM32(frame + 0x24) = (uint32_t)(aggregate >> 32);
    MEM8(frame + 0x13) |= MEM8(node + 0xC);
    *edx = (uint32_t)(sum >> 32);
    return 1;
#endif
}

/* Replace only the original disabled-byte load, preserving the trained
 * caller's control-flow graph. The skipped active path makes no guest call;
 * its compare flags die at the unchanged next-node compare/backedge. */
uint32_t void_db_input_disabled(uint32_t node, uint32_t frame,
                               uint32_t *ecx, uint32_t *edx, uint32_t *ebp, uint32_t *edi)
{
    uint32_t disabled = MEM8(node + 0xD);
    if (disabled) return disabled;
    return (uint32_t)void_db_input_untimed(node, frame, ecx, edx, ebp, edi);
}

/* Inner input-binding list in 00494150. Disabled records execute only their
 * next-pointer load and a backedge. Batch those pure iterations, stopping at
 * the original hand-over boundary so guest mutations are observed in order.
 * This helper is a host expression, not a guest call: it must not push a guest
 * frame or touch the global register/flag file. */
uint32_t void_db_input_next(uint32_t node, uint32_t sentinel)
{
    uint32_t next = MEM32(node);
#ifndef RECOMP_PROTOCOL_CHECK
    unsigned limit = 4096;
    if (recomp_yield_hook) {
        uint32_t remaining = g_backedges < RECOMP_YIELD_EVERY ? RECOMP_YIELD_EVERY - g_backedges : 0;
        if (remaining <= 1) return next;
        if (limit > remaining - 1) limit = remaining - 1;
    }
    unsigned skipped = 0;
    while (skipped < limit && next != sentinel && MEM8(next + 0xD)) {
        next = MEM32(next);
        ++skipped;
    }
    g_backedges += skipped;
#endif
    return next;
}

/* B9EA00 strips the last #fragment. Skip pure backwards-scan iterations but
 * leave one byte for the original branch/flags and stop before every yield.
 * No guest stack frame, allocation, or register/flag publication is added. */
uint32_t void_db_path_last(uint32_t first, uint32_t last)
{
#ifndef RECOMP_PROTOCOL_CHECK
    unsigned limit = 4096;
    if (recomp_yield_hook) {
        uint32_t remaining = g_backedges < RECOMP_YIELD_EVERY ? RECOMP_YIELD_EVERY - g_backedges : 0;
        if (remaining <= 1) return last;
        if (limit > remaining - 1) limit = remaining - 1;
    }
    unsigned skipped = 0;
    while (skipped < limit && last > first) {
        if (limit - skipped >= 8 && last - first >= 8) {
            uint64_t word;
            memcpy(&word, GPTR(last - 7u), 8);
            word ^= UINT64_C(0x2323232323232323);
            if (!((word - UINT64_C(0x0101010101010101)) & ~word & UINT64_C(0x8080808080808080))) {
                last -= 8; skipped += 8; continue;
            }
        }
        if (MEM8(last) == '#') break;
        --last; ++skipped;
    }
    g_backedges += skipped;
#endif
    return last;
}

void void_db_string_range(void)
{
    DB_DIAGNOSTIC_FALLBACK(sub_00401B20);
    RECOMP_REGS_LOCALS
    uint32_t _flag_k, _flag_a, _flag_b, _cf;
    RECOMP_ENTER(0x00401B20u);
    PUSH32(esp, ebx); ebx = MEM32(esp + 8);
    PUSH32(esp, ebp); ebp = MEM32(esp + 16);
    PUSH32(esp, esi); esi = ebp - ebx + 1u;
    PUSH32(esp, edi); PUSH32(esp, esi); edi = ecx;
    RECOMP_CALL_P(sub_008791F0, 0x17u, 0x17u, 0, 0x00401B36u);
    ecx = eax + esi; esp += 4;
    MEM32(edi + 8) = ecx; MEM32(edi) = eax; MEM32(edi + 4) = eax;
    ecx = ebx;
    uint32_t length = ebp - ebx;
    if (length && length <= 0x100000u && !db_yields(length) &&
        (uint64_t)eax + length <= UINT32_MAX && (uint64_t)ebx + length <= UINT32_MAX &&
        ((uint64_t)eax + length <= ebx || (uint64_t)ebx + length <= eax)) {
        /* Disjoint copy; preserve the last DL and both post-loop pointers. */
        SET_LO8(edx, MEM8(ebp - 1));
        memcpy(GPTR(eax), GPTR(ebx), length);
        eax += length; ecx = ebp; g_backedges += length;
    } else {
        if (ecx != ebp) for (;;) {
            SET_LO8(edx, MEM8(ecx)); MEM8(eax) = (uint8_t)edx;
            ++ecx; ++eax;
            const int more = ecx != ebp;
            RECOMP_BACKEDGE();
            if (!more) break; /* compare precedes the original hand-over */
        }
    }
    MEM32(edi + 4) = eax;
    edi = POP32_VAL(esp); esi = POP32_VAL(esp); ebp = POP32_VAL(esp);
    MEM8(eax) = 0; ebx = POP32_VAL(esp);
    esp += 12; RECOMP_EXIT_P(0xFFu);
}

void void_db_string_copy(void)
{
    DB_DIAGNOSTIC_FALLBACK(sub_00401C60);
    RECOMP_REGS_LOCALS
    uint32_t _flag_k, _flag_a, _flag_b, _cf;
    RECOMP_ENTER(0x00401C60u);
    PUSH32(esp, esi); esi = ecx; eax = 0;
    MEM32(esi) = eax; MEM32(esi + 4) = eax; MEM32(esi + 8) = eax;
    eax = MEM32(esp + 8); ecx = MEM32(eax + 4); edx = MEM32(eax);
    PUSH32(esp, ecx); PUSH32(esp, edx); ecx = esi;
    RECOMP_CALL_P(void_db_string_range, 0x17u, 0x17u, 0, 0x00401C7Au);
    eax = esi; esi = POP32_VAL(esp); esp += 8; RECOMP_EXIT_P(0x17u);
}

void void_db_fold_hash(void)
{
    DB_DIAGNOSTIC_FALLBACK(sub_009EAE90);
    uint32_t first = MEM32(g_ecx), last = MEM32(g_ecx + 4), length = last - first;
    if (length > 0x100000u || db_yields(length)) { sub_009EAE90(); return; }
    RECOMP_REGS_LOCALS
    uint32_t _flag_k, _flag_a, _flag_b, _cf;
    RECOMP_ENTER(0x009EAE90u);
    edx = first; ecx = last; eax = 0;
    if (length) {
        PUSH32(esp, esi);
        int ascii = length >= 32 && db_ascii_table_at(0x01000D48u);
        while (edx != ecx) {
            if (ascii && ecx - edx >= 8) {
                uint64_t word;
                memcpy(&word, GPTR(edx), 8);
                if (!(word & UINT64_C(0x8080808080808080))) {
                    word = db_ascii_word(word);
                    eax = eax * 390625u + (uint32_t)(word & 255u) * 78125u +
                          (uint32_t)((word >> 8) & 255u) * 15625u +
                          (uint32_t)((word >> 16) & 255u) * 3125u +
                          (uint32_t)((word >> 24) & 255u) * 625u +
                          (uint32_t)((word >> 32) & 255u) * 125u +
                          (uint32_t)((word >> 40) & 255u) * 25u +
                          (uint32_t)((word >> 48) & 255u) * 5u + (uint32_t)(word >> 56);
                    edx += 8;
                    continue;
                }
            }
            eax = eax * 5u + (uint32_t)(int32_t)(int8_t)MEM8(0x01000D48u + MEM8(edx));
            ++edx;
        }
        g_backedges += length; esi = POP32_VAL(esp);
    }
    esp += 4; RECOMP_EXIT_P(0xFFu);
}

void void_db_fold_compare(void)
{
    DB_DIAGNOSTIC_FALLBACK(sub_009EABB0);
    /* A conservative ceiling also covers the pre-loop TEST's backedge. */
    if (db_yields((uint64_t)g_edx + 1u)) { sub_009EABB0(); return; }
    RECOMP_REGS_LOCALS
    uint32_t _flag_k, _flag_a, _flag_b, _cf;
    RECOMP_ENTER(0x009EABB0u);
    if (edx != MEM32(esp + 12)) { SET_LO8(eax, 0); esp += 20; RECOMP_EXIT_P(0xFFu); return; }
    eax = MEM32(esp + 4); PUSH32(esp, esi); esi = MEM32(esp + 20);
    if (eax == esi) { SET_LO8(eax, 1); esi = POP32_VAL(esp); esp += 20; RECOMP_EXIT_P(0xFFu); return; }
    ++g_backedges;
    if (!edx) { SET_LO8(eax, 1); esi = POP32_VAL(esp); esp += 20; RECOMP_EXIT_P(0xFFu); return; }
    eax = MEM32(eax) + ecx; ecx = MEM32(esi) + MEM32(esp + 12);
    PUSH32(esp, ebx); esi = 0; PUSH32(esp, edi);
    int equal = 1;
    if ((int32_t)edx > 0) {
        edi = ecx - eax;
        int ascii = -1; /* Only inspect the live table if raw words differ. */
        do {
            if (edx - esi >= 8) {
                uint64_t left, right;
                memcpy(&left, GPTR(eax), 8); memcpy(&right, GPTR(edi + eax), 8);
                int same = left == right; /* Equality holds for every fold table. */
                if (!same && edx >= 32 && !((left | right) & UINT64_C(0x8080808080808080))) {
                    if (ascii < 0) ascii = db_ascii_table_at(0x01000D48u);
                    same = ascii && db_ascii_word(left) == db_ascii_word(right);
                }
                if (same) {
                    ecx = (uint32_t)(right >> 56); eax += 8; esi += 8; g_backedges += 8;
                    if (esi == edx) break;
                    continue;
                }
            }
            ebx = MEM8(eax); ecx = MEM8(edi + eax);
            SET_LO8(ebx, MEM8(0x01000D48u + ebx));
            if ((uint8_t)ebx != MEM8(0x01000D48u + ecx)) { equal = 0; break; }
            ++esi; ++eax; ++g_backedges;
        } while ((int32_t)esi < (int32_t)edx);
    }
    edi = POP32_VAL(esp); ebx = POP32_VAL(esp); SET_LO8(eax, equal);
    esi = POP32_VAL(esp); esp += 20; RECOMP_EXIT_P(0xFFu);
}

void void_db_fold_find(void)
{
    DB_DIAGNOSTIC_FALLBACK(sub_004C77C0);
    RECOMP_REGS_LOCALS
    uint32_t _flag_k, _flag_a, _flag_b, _cf;
    RECOMP_ENTER(0x004C77C0u);
    PUSH32(esp, ebx); PUSH32(esp, esi); ebx = ecx;
    esi = (uint32_t)((int32_t)(MEM32(ebx + 8) - MEM32(ebx + 4)) >> 2);
    /* x86 `div esi` at 004C77DB faults when the bucket span is empty. */
    if (!esi) { sub_004C77C0(); return; }
    PUSH32(esp, edi); edi = MEM32(esp + 16); ecx = edi;
    RECOMP_CALL_P(void_db_fold_hash, 0x17u, 0x17u, 0, 0x004C77D4u);
    edx = eax % esi; eax = MEM32(ebx + 4); esi = MEM32(eax + 4u * edx);
    if (esi) for (;;) {
        ecx = MEM32(edi + 4) - MEM32(edi);
        edx = MEM32(esi + 8) - MEM32(esi + 4);
        PUSH32(esp, edi); eax = esi + 4;
        PUSH32(esp, ecx); PUSH32(esp, 0); PUSH32(esp, eax); ecx = 0;
        RECOMP_CALL_P(void_db_fold_compare, 0x17u, 0x17u, 0, 0x004C77FCu);
        if ((uint8_t)eax) break;
        esi = MEM32(esi);
        const int more = esi != 0;
        RECOMP_BACKEDGE();
        if (!more) break;
    }
    edi = POP32_VAL(esp); eax = esi; esi = POP32_VAL(esp); ebx = POP32_VAL(esp);
    esp += 8; RECOMP_EXIT_P(0xFFu);
}

/* Resource identifier equality walks backwards and uses a separate locale
 * table. No identity cache: object contents and that table are guest mutable. */
void void_db_resource_equal(void)
{
    DB_DIAGNOSTIC_FALLBACK(sub_00BF67A0);
    uint32_t length = MEM32(g_ecx + 0x18) - MEM32(g_ecx + 0x14);
    if (db_yields(length)) { sub_00BF67A0(); return; }
    RECOMP_REGS_LOCALS
    uint32_t _flag_k, _flag_a, _flag_b, _cf;
    RECOMP_ENTER(0x00BF67A0u);
    eax = MEM32(esp + 4); edx = MEM32(eax); eax = MEM32(eax + 4);
    PUSH32(esp, esi); esi = MEM32(ecx + 0x18) - MEM32(ecx + 0x14); eax -= edx;
    if (eax != esi) { SET_LO8(eax, 0); esi = POP32_VAL(esp); esp += 8; RECOMP_EXIT_P(0xFFu); return; }
    --eax; PUSH32(esp, edi);
    if ((int32_t)eax >= 0) {
        esi = MEM32(ecx + 0x14);
        int ascii = -1;
        for (;;) {
            if (eax >= 7) {
                uint64_t left, right;
                memcpy(&left, GPTR(esi + eax - 7), 8); memcpy(&right, GPTR(edx + eax - 7), 8);
                int same = left == right;
                if (!same && length >= 32 && !((left | right) & UINT64_C(0x8080808080808080))) {
                    if (ascii < 0) ascii = db_ascii_table_at(0x010C4CA0u);
                    same = ascii && db_ascii_word(left) == db_ascii_word(right);
                }
                if (same) {
                    ecx = MEM8(0x010C4CA0u + (uint8_t)left);
                    eax -= 8; g_backedges += 8;
                    if ((int32_t)eax < 0) break;
                    continue;
                }
            }
            ecx = MEM8(esi + eax); edi = MEM8(edx + eax);
            SET_LO8(ecx, MEM8(0x010C4CA0u + ecx));
            if ((uint8_t)ecx != MEM8(0x010C4CA0u + edi)) {
                edi = POP32_VAL(esp); SET_LO8(eax, 0); esi = POP32_VAL(esp); esp += 8; RECOMP_EXIT_P(0xFFu); return;
            }
            --eax; ++g_backedges;
            if ((int32_t)eax < 0) break;
        }
    }
    edi = POP32_VAL(esp); SET_LO8(eax, 1); esi = POP32_VAL(esp); esp += 8; RECOMP_EXIT_P(0xFFu);
}

/* Keep both lazy-hash guest calls on every candidate: they can fill fields,
 * allocate, and change reference counts. Only the surrounding dispatch is
 * native; the bucket and chain are read anew, including after hand-overs. */
void void_db_resource_find(void)
{
    DB_DIAGNOSTIC_FALLBACK(sub_00CF0E30);
    RECOMP_REGS_LOCALS
    uint32_t _flag_k, _flag_a, _flag_b, _cf;
    RECOMP_ENTER(0x00CF0E30u);
    PUSH32(esp, ebx); ebx = MEM32(esp + 8); PUSH32(esp, esi); PUSH32(esp, edi); edi = ecx;
    esi = (uint32_t)((int32_t)(MEM32(edi + 8) - MEM32(edi + 4)) >> 2);
    /* x86 `div esi` at 00CF0E4B faults when the bucket span is empty. */
    if (!esi) { sub_00CF0E30(); return; }
    ecx = ebx;
    RECOMP_CALL_P(sub_00BF6D60, 0x17u, 0x17u, 0, 0x00CF0E44u);
    edx = eax % esi; eax = MEM32(edi + 4); esi = MEM32(eax + edx * 4);
    if (esi) for (;;) {
        edi = esi + 4; ecx = edi;
        RECOMP_CALL_P(sub_00BF69A0, 0x17u, 0x17u, 0, 0x00CF0E65u);
        ecx = ebx;
        RECOMP_CALL_P(sub_00BF69A0, 0x17u, 0x17u, 0, 0x00CF0E6Cu);
        ecx = MEM32(edi + 0x10);
        if (ecx == MEM32(ebx + 0x10)) {
            edx = ebx + 0x14; PUSH32(esp, edx); ecx = edi;
            RECOMP_CALL_P(void_db_resource_equal, 0x17u, 0x17u, 0, 0x00CF0E7Fu);
            if ((uint8_t)eax) break;
        }
        esi = MEM32(esi); const int more = esi != 0;
        RECOMP_BACKEDGE();
        if (!more) break;
    }
    edi = POP32_VAL(esp); eax = esi; esi = POP32_VAL(esp); ebx = POP32_VAL(esp); esp += 8; RECOMP_EXIT_P(0xFFu);
}
#endif
