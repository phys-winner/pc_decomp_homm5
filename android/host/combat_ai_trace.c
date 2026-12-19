/* Observational slot-0 wrapper: all editions use thiscall with two arguments,
 * ret 8 (ESP advances by 12 including the return address). Only the saved
 * original executes guest code; it owns every guest register and memory write. */
#include "host.h"
#include <stdio.h>
#include <unistd.h>

static void_fn original_combat_ai;
static uint32_t result_offset;
static const char *edition;
static uint64_t calls;
static unsigned lines;

static void combat_ai_trace(void)
{
    const uint32_t controller = g_ecx;
    const uint64_t n = ++calls;
    const uint64_t before = void_monotonic_ns();
    original_combat_ai();
    const uint64_t after = void_monotonic_ns();
    if (lines >= 4000) return;
    uint32_t command = 0, vtable = 0;
    char bytes[0x40 * 2 + 1];
    unsigned size = 0;
    if (controller && controller <= UINT32_MAX - result_offset - 4u &&
        void_vm_readable(controller + result_offset, 4))
        command = MEM32(controller + result_offset);
    if (command && command <= UINT32_MAX - 0x40u) {
        if (void_vm_readable(command, 4)) vtable = MEM32(command);
        static const char hex[] = "0123456789abcdef";
        while (size < 0x40 && void_vm_readable(command + size, 1)) {
            unsigned byte = MEM8(command + size);
            bytes[size * 2] = hex[byte >> 4];
            bytes[size * 2 + 1] = hex[byte & 15];
            ++size;
        }
    }
    bytes[size * 2] = 0;
    ++lines;
    void_log("[combat-ai] ed=%s n=%llu us=%llu cmd=%08X b=%s", edition,
             (unsigned long long)n, (unsigned long long)((after - before) / 1000), vtable, bytes);
}

void void_combat_ai_trace_init(void)
{
    char path[512];
    snprintf(path, sizeof path, "%s/combat_ai_trace", void_data_dir());
    if (!void_verbose && access(path, F_OK)) return;
    if (original_combat_ai) return;
    uint32_t body, table;
#ifndef HOMM5_LEGACY_UI
    edition = "toe"; body = 0x00C97930u; table = 0x00E91D38u; result_offset = 0x24u;
#else
    if (HOMM5_EDITION[0] == 'h') {
        edition = "hof"; body = 0x009DD6B0u; table = 0x00E18D78u; result_offset = 0x54u;
    } else {
        edition = "vanilla"; body = 0x00A15250u; table = 0x00E46B54u; result_offset = 0x24u;
    }
#endif
    if (!void_vm_readable(table, 4) || MEM32(table) != body) {
        void_log("[combat-ai] ed=%s off: slot 0 signature mismatch at %08X", edition, table);
        return;
    }
    original_combat_ai = void_dispatch_find(body);
    if (!original_combat_ai) {
        void_log("[combat-ai] ed=%s off: original handler missing at %08X", edition, body);
        return;
    }
    void_dispatch_add(body, combat_ai_trace);
}
