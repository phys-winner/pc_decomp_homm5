"""Live producer_yield_hook, producer_sleep, mix_one_block and the mixer refill.

The clock is synthetic. Timings are the slice arithmetic, not a frame-time or device result.
"""
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from test_fmod_stream import COMPILER
from test_static_tls import compile_probe

FLAGS = ("/O2", "/clang:-Wno-unused-function", "/clang:-Wno-unused-variable",
         "/clang:-Wno-unused-parameter")

PRELUDE = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned char *memory;
#define GPTR(a) ((void *)(memory + (uint32_t)(a)))
#define MEM8(a) (*(uint8_t *)GPTR(a))
#define MEM32(a) (*(uint32_t *)GPTR(a))
#define MEMF(a) (*(float *)GPTR(a))
#define ARG(i) MEM32(g_esp + 4u + 4u * (uint32_t)(i))
typedef void (*void_fn)(void);
uint32_t g_eax, g_ebx, g_ecx, g_edx, g_esi, g_edi, g_ebp, g_esp;
static uint64_t clock_ns, native_budget, guest_span, mark, first_rel, wait_add;
static unsigned guest_checks, blocks_left, block_i, mid_switches;
static unsigned switches, plain_calls, plain_sleeps, urgent_begins, urgent_ends;
static int waiter = 1, arm_sleep = -1, mode;
static uint64_t void_monotonic_ns(void) { return clock_ns; }
static void void_audio_log(const char *f, ...) { (void)f; }
static void void_audio_urgent_begin(void) { ++urgent_begins; }
static void void_audio_urgent_end(void) { ++urgent_ends; }
static int primary_started = 1;
#define atomic_load(p) (*(p))
static uint64_t blocks_mixed;
static uint32_t void_audio_want(void) { return blocks_left ? 4096u : 0u; }
static uint32_t void_audio_room(void) { return 1u << 20; }
static uint32_t void_audio_region(uint32_t *guest, uint32_t frames) {
    *guest = 0x70000u;
    return frames > 4096u ? 4096u : frames / 16u * 16u;
}
static void void_audio_commit(uint32_t frames) { (void)frames; }
static uint32_t resample_block(int16_t *in, uint32_t frames, uint32_t ch, int16_t *dst, uint32_t room) {
    (void)in; (void)frames; (void)ch;
    clock_ns += native_budget;
    uint32_t n = room > 32u ? 32u : room;
    memset(dst, 0, (size_t)n * 4u);
    return n;
}
static void plain_yield(void);
static void (*recomp_yield_hook)(void) = plain_yield;
static void plain_sleep_stub(void) { ++plain_sleeps; g_eax = 0; g_esp += 8u; }
static uint32_t void_module_handle(const char *n) { (void)n; return 0; }
static uint32_t void_gstrdup(const char *t) { (void)t; return 0; }
static uint32_t void_module_proc(uint32_t m, uint32_t n) { (void)m; (void)n; return 0; }
static void void_dispatch_add(uint32_t va, void_fn fn) { (void)va; (void)fn; }
static void_fn void_dispatch_find(uint32_t va) { (void)va; return NULL; }
static uint32_t void_call_guest(uint32_t va, int nargs, const uint32_t *args, int pops);
#define FMOD_MIX_BLOCK 0x110129F2u
'''

TAIL = r'''
static void plain_yield(void) {
    ++plain_calls;
    if (!waiter) return;
    if (!switches) first_rel = clock_ns - mark;
    ++switches;
    clock_ns += wait_add;
}
static void poke_sleep(uint32_t ms) {
    g_esp = 0x80000u;
    MEM32(g_esp) = 0x111u;
    MEM32(g_esp + 4) = ms;
    g_eax = 9; g_ebx = 1; g_ecx = 2; g_edx = 3; g_esi = 4; g_edi = 5; g_ebp = 6;
    uint32_t esp0 = g_esp;
    unsigned sleeps = plain_sleeps, handed = switches;
    producer_sleep();
    assert(g_eax == 0 && g_esp == esp0 + 8u);
    assert(g_ebx == 1 && g_ecx == 2 && g_edx == 3 && g_esi == 4 && g_edi == 5 && g_ebp == 6);
    if (ms == 0) assert(plain_sleeps == sleeps);
    else assert(plain_sleeps == sleeps + 1 && switches == handed);
}
static uint32_t void_call_guest(uint32_t va, int nargs, const uint32_t *args, int pops) {
    (void)va; (void)nargs; (void)args; (void)pops;
    unsigned n = guest_checks;
    uint64_t step = n ? guest_span / n : 0;
    if (!n) clock_ns += guest_span;
    for (unsigned i = 0; i < n; ++i) {
        clock_ns += step;
        if (arm_sleep >= 0) { poke_sleep((uint32_t)arm_sleep); arm_sleep = -1; }
        recomp_yield_hook();
    }
    if (mode == 1 && block_i == 0) {
        mid_switches = switches;
        guest_checks = 4;
        guest_span = 100000;
        native_budget = 0;
    }
    if (blocks_left) --blocks_left;
    ++block_i;
    return 0;
}
static void reset_run(unsigned blocks, unsigned checks, uint64_t guest, uint64_t native) {
    blocks_left = blocks; guest_checks = checks; guest_span = guest; native_budget = native;
    switches = plain_calls = 0; first_rel = 0; mark = clock_ns; block_i = 0; mode = 0;
}
int main(void) {
    memory = (unsigned char *)calloc(1, 0x100000u);
    assert(memory);
    uint32_t st = 0x20000u, mixer = 0x30000u, primary = 0x40000u, sample = 0x50000u, data = 0x60000u;
    MEM32(st + ST_MIXER) = mixer; MEM32(st + ST_PRIMARY) = primary;
    MEM32(primary + CHANNEL_SAMPLE) = sample; MEM32(st + ST_BLOCK) = 64;
    MEM32(sample + SAMPLE_LENGTH) = 64u * 16u; MEM32(sample + SAMPLE_DATA) = data;
    MEM32(mixer + MIX_CHANNELS) = 2; MEM8(st + ST_QUIT) = 0;
    plain_sleep = plain_sleep_stub;
    producer_hook_install();
    assert(recomp_yield_hook == producer_yield_hook);
    wait_add = 10000;
    reset_run(30, 8, 200000, 200000);
    fair_refill(st);
    printf("many_blocks first_rel_ns=%llu switches=%u\n", (unsigned long long)first_rel, switches);
    assert(switches >= 1 && first_rel >= 2000000ull && first_rel <= 2600000ull);
    reset_run(1, 70, 100000, 0);
    wait_add = 0;
    fair_refill(st);
    printf("count_cap first_rel_ns=%llu switches=%u\n", (unsigned long long)first_rel, switches);
    assert(switches >= 1 && first_rel < 2000000ull);
    reset_run(1, 4, 5000000, 0);
    wait_add = 0;
    fair_refill(st);
    printf("long_block first_rel_ns=%llu switches=%u\n", (unsigned long long)first_rel, switches);
    assert(switches >= 1 && first_rel >= 2000000ull && first_rel < 5000000ull);
    reset_run(2, 4, 5000000, 0);
    mode = 1; wait_add = 3000000;
    fair_refill(st);
    printf("drift mid_switches=%u final=%u\n", mid_switches, switches);
    assert(mid_switches >= 1 && switches == mid_switches);
    reset_run(1, 0, 100000, 3000000);
    wait_add = 0;
    fair_refill(st);
    printf("native_boundary first_rel_ns=%llu switches=%u\n", (unsigned long long)first_rel, switches);
    assert(switches == 1 && first_rel >= 3000000ull && first_rel < 4000000ull);
    reset_run(20, 8, 200000, 200000);
    waiter = 0;
    fair_refill(st);
    printf("no_waiter switches=%u plain_calls=%u\n", switches, plain_calls);
    assert(switches == 0 && plain_calls > 0);
    waiter = 1; wait_add = 0;
    reset_run(1, 2, 1000, 0);
    arm_sleep = 0;
    fair_refill(st);
    assert(switches == 0 && plain_sleeps == 0);
    arm_sleep = 5;
    reset_run(1, 2, 1000, 0);
    fair_refill(st);
    assert(plain_sleeps == 1 && switches == 0);
    unsigned before = switches;
    recomp_yield_hook();
    assert(switches == before + 1);
    puts("PASS fmod refill slice");
    return 0;
}
'''


def chunk(text):
    defines = text[text.index("#define ST_DRIVER"):text.index("static const uint32_t dsound_entries")]
    meters = text[text.index("static uint32_t meter_now_us"):text.index("/* --------------------------------------------------------- the producer */")]
    body = text[text.index("static void (*plain_yield_hook)"):text.index("static void idle(")]
    loop = text[text.index("            int progress = 0, prefill = want > 1;"):
                text.index("            if (!progress) idle(10);")]
    refill = "static void fair_refill(uint32_t st) {\n    int want = 1;\n" + loop + "    (void)progress;\n}\n"
    return PRELUDE + defines + "\n#define RS_IN_FRAMES 4096u\n" + meters + body + refill + TAIL


def old_skip(text):
    boundary = (
        "                if (!producer_slice_kept()) {\n"
        "                    producer_hand_over();\n"
        "                    producer_slice_restart();\n"
        "                }\n"
    )
    if boundary not in text or " && producer_slice_kept()" not in text:
        raise AssertionError("live slice markers missing")
    return text.replace(" && producer_slice_kept()", "").replace(boundary, "")


class FmodFairnessTest(unittest.TestCase):
    def test_refill_slice_bounds_a_waiter_without_64_accumulation(self):
        text = (ROOT / "android/host/fmod_output.c").read_text(encoding="utf-8")
        self.assertIn("4194304", text)
        self.assertIn("#define PRODUCER_SLICE_NS 2000000ull", text)
        compile_probe("fmod_fairness", chunk(text), {}, extra_flags=FLAGS, compiler_override=COMPILER)

    def test_per_block_skip_alone_starves_the_waiter(self):
        text = old_skip((ROOT / "android/host/fmod_output.c").read_text(encoding="utf-8"))
        with self.assertRaises(AssertionError):
            compile_probe("fmod_fairness_old", chunk(text), {}, extra_flags=FLAGS, compiler_override=COMPILER)


if __name__ == "__main__":
    unittest.main()
