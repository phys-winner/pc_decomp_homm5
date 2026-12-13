/* CWorldCRCSaver::Write, same thiscall/ret 16 in all three engines. */
#include "host.h"
#include "zlib_adler_native.h"

static void_fn writer_original;
static uint32_t writer_iat;

static void writer_native(void)
{
    /* A foreign checksum import keeps the complete original callback route. */
    if (MEM32(writer_iat) != 0x15001000u) { writer_original(); return; }
    const uint32_t entry = g_esp, self = g_ecx;
    /* Like the lifted writer, access live guest memory under machine ownership.
     * There is no VM lookup per byte and no stale permission/range cache. The
     * original already requires readable arguments/data and writable CRC cells;
     * raw accesses retain its fault semantics if that contract is violated. */
    uint32_t cell = MEM32(self + 0x30);
    uint32_t marker = h5z_adler_tiny(MEM32(cell), GPTR(entry + 4), 1);
    cell = MEM32(self + 0x30);
    /* The original reads length BEFORE publishing marker, buffer AFTER it.
     * Preserve these reads and both cell writes even when data aliases CRC. */
    uint32_t length = MEM32(entry + 12);
    MEM32(cell) = marker;
    uint32_t buffer = MEM32(entry + 8);
    cell = MEM32(self + 0x30);
    uint32_t seed = MEM32(cell);
    const uint8_t *bytes = buffer || length == 1 ? GPTR(buffer) : NULL;
    uint32_t byte = length == 1 ? *bytes : 0;
    uint32_t result = length < 16 ? h5z_adler_tiny(seed, bytes, length) : h5z_adler32(seed, bytes, length);
    g_eax = result;
    g_edx = length == 1 ? byte : buffer ? result >> 16 : seed;
    g_ecx = MEM32(self + 0x30);
    MEM32(g_ecx) = result;
    /* Final lifted ADD esp,24 precedes two POPs and RET 16. POP/RET leave
     * flags untouched; publish the exact lazy ADD inputs, not result flags. */
    g_flag_k = FK_ADD;
    g_flag_a = entry - 32u;
    g_flag_b = 24u;
    g_flag_cf = (entry - 8u) < (entry - 32u);
    g_esp = entry + 20u;
}

void void_zlib_writer_init(void)
{
    if (writer_original) return;
    uint32_t address;
#ifndef HOMM5_LEGACY_UI
    address = 0x00CAB140u; writer_iat = 0x00E0A774u;
#else
    /* Manual, verified edition selection; no ToE addresses survive in legacy. */
#ifdef HOMM5_EDITION
    int hof = HOMM5_EDITION[0] == 'h';
#else
    int hof = 0; /* syntax-only/default legacy check models Vanilla */
#endif
    address = hof ? 0x008A9A70u : 0x004A64D0u;
    writer_iat = hof ? 0x00DBA768u : 0x00DE3768u;
#endif
    writer_original = void_dispatch_find(address);
    if (writer_original) void_dispatch_add(address, writer_native);
}
