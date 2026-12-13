/* CRC-only specialization of the two-byte terrain array serializer. */
#include "host.h"
#include "zlib_adler_native.h"
#ifndef TERRAIN_CRC_EDITION
#define TERRAIN_CRC_EDITION 0
#endif
#ifndef HOMM5_LEGACY_UI
extern void sub_004FAD90(void);
#define TERRAIN_ORIGINAL sub_004FAD90
#define CRC_VTABLE 0x00E93664u
#define CRC_WRITER 0x00CAB140u
#define CRC_BEGIN 0x00825CD0u
#define CRC_END 0x00782CF0u
#define CRC_READING 0x00412B40u
#define CRC_IAT 0x00E0A774u
#else
#if TERRAIN_CRC_EDITION == 2
extern void sub_004E25E0(void);
#define TERRAIN_ORIGINAL sub_004E25E0
#define CRC_VTABLE 0x00E0AF9Cu
#define CRC_WRITER 0x008A9A70u
#define CRC_BEGIN 0x009EE680u
#define CRC_END 0x00A49410u
#define CRC_READING 0x00AED7B0u
#define CRC_IAT 0x00DBA768u
#endif
#endif

#if TERRAIN_CRC_EDITION != 1
static int overlaps(uint32_t a, uint64_t n, uint32_t b, uint64_t m)
{
    return n && m && (uint64_t)a < (uint64_t)b + m && (uint64_t)b < (uint64_t)a + n;
}
static int terrain_crc_try(void)
{
    uint32_t stream = g_ecx, entry = g_esp;
    if (!void_vm_readable(stream, 0x34) || !void_vm_readable(entry, 8) ||
        MEM32(stream) != CRC_VTABLE || MEM32(CRC_IAT) != 0x15001000u ||
        MEM32(CRC_VTABLE + 0x28) != CRC_WRITER || MEM32(CRC_VTABLE + 0x1C) != CRC_BEGIN ||
        MEM32(CRC_VTABLE + 0x20) != CRC_END || MEM32(CRC_VTABLE + 0x3C) != CRC_READING)
        return 0;
    uint32_t array = MEM32(entry + 4), cell = MEM32(stream + 0x30);
    if (!void_vm_readable(array, 16) || !void_vm_writable(cell, 4) ||
        overlaps(cell, 4, array, 16) || overlaps(cell, 4, stream, 0x34) ||
        entry < 128 || overlaps(cell, 4, entry - 128, 136) ||
        overlaps(array, 16, entry - 128, 136)) return 0;
    uint32_t width = MEM32(array + 8), height = MEM32(array + 12);
    uint64_t count = (uint64_t)width * height;
    /* Bounded gather and proof pass; unusual signed/overflow layouts retain
     * the original. The validation happens per array/row, never per element. */
    if (width > 65536u || height > 65536u || count > (16u << 20)) return 0;
    uint32_t rows = MEM32(array + 4);
    if (count) {
        if (!void_vm_readable(rows, height * 4u) || overlaps(cell, 4, rows, height * 4u) ||
            overlaps(rows, height * 4u, entry - 128, 136)) return 0;
        for (uint32_t y = 0; y < height; ++y) {
            uint32_t row = MEM32(rows + y * 4u);
            if (!void_vm_readable(row, width * 2u) || overlaps(cell, 4, row, width * 2u) ||
                overlaps(row, width * 2u, entry - 128, 136)) return 0;
        }
    }
    /* The only writer output is cell. It is disjoint from all input and
     * metadata above. CRC_BEGIN is MOV al,1/ret8; CRC_END is RET; CRC_READING
     * is XOR al,al/ret. Finish all reads under machine ownership and publish
     * the digest and return state before any deferred cooperative handoff.
     * Foreign streams always use the lifted path. */
    uint8_t header[10] = {1,0,0,0,0,2,0,0,0,0};
    memcpy(header + 1, &width, 4); memcpy(header + 6, &height, 4);
    uint32_t crc = h5z_adler_tiny(MEM32(cell), header, 10);
    uint8_t gathered[4096];
    uint32_t used = 0;
    for (uint32_t y = 0; count && y < height; ++y) {
        const uint8_t *row = GPTR(MEM32(rows + y * 4u));
        for (uint32_t x = 0; x < width; ++x) {
            gathered[used++] = 2; gathered[used++] = row[x * 2u];
            gathered[used++] = 3; gathered[used++] = row[x * 2u + 1u];
            if (used == sizeof gathered) { crc = h5z_adler32(crc, gathered, used); used = 0; }
        }
    }
    if (used) crc = h5z_adler32(crc, gathered, used);
    MEM32(cell) = crc;
    g_eax = count ? CRC_VTABLE : (uint32_t)count;
    g_ecx = (uint32_t)count;
    g_edx = count ? (uint32_t)count : CRC_VTABLE;
    g_flag_k = FK_ADD; g_flag_a = entry - 8u; g_flag_b = 8;
    g_flag_cf = entry < entry - 8u;
    g_esp = entry + 8u;
    /* One backedge per cell, including the last. Match uint32_t increment
     * wrap and the original reset budget, but coalesce handoffs until all
     * inputs have been consumed. The normal hook saves/restores the complete
     * global guest state; nothing guest-visible is written after it returns. */
    int handoff = 0;
#if defined(RECOMP_YIELD_ON_WAITERS)
    if (g_mach_waiters)
#endif
    {
        uint64_t first = g_backedges == UINT32_MAX ? (uint64_t)RECOMP_YIELD_EVERY + 1u :
            g_backedges >= RECOMP_YIELD_EVERY ? 1u : RECOMP_YIELD_EVERY - g_backedges;
        if (recomp_yield_hook && count >= first) {
            g_backedges = (uint32_t)((count - first) % RECOMP_YIELD_EVERY);
            handoff = 1;
        } else {
            g_backedges += (uint32_t)count;
        }
    }
    static uint64_t calls, elements;
    ++calls; elements += count;
    if (void_verbose && (calls <= 8 || !(calls & (calls - 1))))
        void_log("[terrain-crc] calls %llu size %ux%u cells %llu total %llu writer updates %llu",
                 (unsigned long long)calls, width, height, (unsigned long long)count,
                 (unsigned long long)elements, (unsigned long long)(2 * count + 2));
    if (handoff) recomp_yield_hook();
    return 1;
}
#endif

void void_terrain_crc(void)
{
#if TERRAIN_CRC_EDITION != 1
    if (!terrain_crc_try()) TERRAIN_ORIGINAL();
#endif
}
void void_terrain_crc_dispatch(void) { void_terrain_crc(); }
