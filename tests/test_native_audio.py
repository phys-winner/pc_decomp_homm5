"""ToE native audio: FMOD 3.75's output driver on AAudio (android/host/fmod_output.c).

The probes compile fmod_output.c itself with clang-cl against a small fake guest
memory: the driver description it installs over FMOD's DirectSound slot, the
cdecl stack discipline of every entry, the primary sample, the pull producer
that replaces FMOD's mixer thread, and the 44.1 -> 48 kHz sinc (requirement A2).
"""
from pathlib import Path
import re
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from test_static_tls import compile_probe
from test_fmod_stream import COMPILER
from test_d3d_lifecycle import function
sys.path.insert(0, str(ROOT / "tools"))
from port_patches import legacy_ui_branch

FLAGS = ("/O2", "/clang:-Wno-unused-function", "/clang:-Wno-unused-variable", "/clang:-ffp-contract=off",
         "/clang:-Wno-unused-parameter", "/clang:-Wno-missing-field-initializers")

LOADING_POLICY = r'''
#include <assert.h>
#include <stdint.h>
#define memory_order_relaxed __ATOMIC_RELAXED
#define atomic_load(p) __c11_atomic_load(p, __ATOMIC_SEQ_CST)
#define atomic_load_explicit __c11_atomic_load
#define atomic_store_explicit __c11_atomic_store
#define atomic_exchange_explicit __c11_atomic_exchange
static _Atomic unsigned loading_presents;
static _Atomic uint32_t low_water, high_water, underruns, underrun_frames;
static uint32_t out_rate = 48000u, burst_frames = 1924u;
static uint32_t margin_us = MARGIN_START_MS * 1000u;
static uint32_t seen_underruns, seen_underrun_frames, last_response_us;
static int loading_margin, wakes, logs;
static void void_audio_wake(void) { ++wakes; }
static int audio_may_log(int64_t now) { (void)now; return 1; }
static void audio_log_message(const char *format, ...) { (void)format; ++logs; }
/* POLICY */
int main(void)
{
    set_watermarks();
    uint32_t play_low = low_water, play_high = high_water;
    void_audio_frame_presented();
    assert(!loading_presents);
    void_audio_loading_frame();
    void_audio_frame_presented();
    void_audio_loading_frame();
    assert(wakes == 1 && loading_presents == LOADING_PRESENTS);
    loading_margin = loading_presents != 0;
    set_watermarks();
    assert(low_water >= burst_frames + out_rate * MARGIN_LOADING_MS / 1000u);
    assert(high_water > low_water && high_water < FIFO_FRAMES / 2u);
    underruns = 1;
    underrun_frames = 480;
    last_response_us = 200000u;
    margin_grow(0, 1);
    assert(logs == 1 && seen_underruns == 1 && seen_underrun_frames == 480);
    assert(margin_us == MARGIN_START_MS * 1000u);
    for (unsigned i = 0; i < LOADING_PRESENTS; ++i) void_audio_frame_presented();
    loading_margin = loading_presents != 0;
    set_watermarks();
    assert(low_water == play_low && high_water == play_high);
    ++underruns;
    underrun_frames += 480;
    margin_grow(0, 0);
    assert(logs == 2 && low_water > play_low && high_water > play_high);
    void_audio_loading_frame();
    assert(wakes == 2);
    return 0;
}
'''


class LoadingAudioTest(unittest.TestCase):
    def test_loading_headroom_expires_without_training_the_play_margin(self):
        source = (ROOT / "android/host/audio_native.c").read_text(encoding="utf-8")
        source = legacy_ui_branch(source.encode(), False).decode()
        defines = "\n".join(re.findall(
            r"^#define (?:FIFO_FRAMES|BLOCK|MARGIN_START_MS|MARGIN_LOADING_MS|MARGIN_MAX_MS|LOADING_PRESENTS) .*",
            source, re.M))
        policy = "\n".join(function(source, name) for name in (
            "static void set_watermarks(", "static void margin_grow(",
            "void void_audio_loading_frame(", "void void_audio_frame_presented("))
        compile_probe("audio_loading_headroom", defines + "\n" + LOADING_POLICY.replace("/* POLICY */", policy),
                      {}, extra_flags=FLAGS, compiler_override=COMPILER)

PRELUDE = r'''
#include <assert.h>
#include <io.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define F_OK 0
#define access _access
static unsigned char *memory;
#define GPTR(a) ((void *)(memory + (uint32_t)(a) - 0x10000000u))
#define MEM8(a) (*(uint8_t *)GPTR(a))
#define MEM16(a) (*(uint16_t *)GPTR(a))
#define MEM32(a) (*(uint32_t *)GPTR(a))
#define MEMF(a) (*(float *)GPTR(a))
uint32_t g_eax, g_esp;
#define ARG(i) MEM32(g_esp + 4u + 4u * (uint32_t)(i))
typedef void (*void_fn)(void);
static void void_log(const char *f, ...) { (void)f; }
static void void_audio_log(const char *f, ...) { (void)f; }
static const char *void_data_dir(void) { return "."; }
static int void_vm_readable(uint32_t a, uint32_t n) { return a >= 0x10000000u && (uint64_t)a + n <= 0x12000000u; }
static uint64_t clock_ns;
static uint64_t void_monotonic_ns(void) { return clock_ns += 1000u; }
static uint32_t heap_next = 0x11800000u;
static uint32_t void_galloc(uint32_t n) { uint32_t a = heap_next; heap_next += (n + 15u) & ~15u; return a; }
static void void_gfree(uint32_t a) { (void)a; }
/* thunks: VA -> host function */
static void_fn thunks[64]; static const char *thunk_names[64]; static uint32_t thunk_count;
static uint32_t void_thunk(void_fn fn, const char *name) { thunks[thunk_count] = fn; thunk_names[thunk_count] = name; return 0x1F000000u + 16u * thunk_count++; }
static void_fn hooks_fn[4]; static uint32_t hooks_va[4], hook_count;
static void_fn void_dispatch_find(uint32_t va);
static void void_dispatch_add(uint32_t va, void_fn fn) { hooks_va[hook_count] = va; hooks_fn[hook_count++] = fn; }
static uint32_t video_device = 0x1E000000u;
static uint32_t void_video_sound_device(void) { return video_device; }
/* the FIFO API */
static int configured_low = -1, configured_urgent = -1, opened, closed, woken, stopped_marks;
static uint32_t fifo_rate = 48000u, fifo_frames, fifo_cap = 1u << 20, want_left, waits, quit_after;
static int16_t *fifo;
static void void_audio_configure(int low, int urgent) { configured_low = low; configured_urgent = urgent; }
static uint32_t void_audio_open(uint32_t lo, uint32_t hi) { assert(lo <= fifo_rate && fifo_rate <= hi); ++opened; return fifo_rate; }
static void void_audio_close(void) { ++closed; }
static uint32_t state_va;
static int void_audio_wait(uint32_t ms) { (void)ms; if (++waits >= quit_after) MEM8(state_va + 108) = 1; want_left = 3000; return 1; }
static uint32_t void_audio_want(void) { return want_left > 0 ? (want_left + 15u) / 16u * 16u : 0u; }
static uint32_t void_audio_room(void) { return (fifo_cap - fifo_frames) / 16u * 16u; }
static uint32_t region_va = 0x11F00000u;
static uint32_t void_audio_region(uint32_t *guest, uint32_t frames) { *guest = region_va; return frames > 4096u ? 4096u : frames / 16u * 16u; }
static void void_audio_commit(uint32_t frames) {
    assert(frames % 16u == 0);
    memcpy(fifo + 2u * fifo_frames, GPTR(region_va), (size_t)frames * 4u);
    fifo_frames += frames; want_left = want_left > frames ? want_left - frames : 0u;
}
static void void_audio_wake(void) { ++woken; }
static int idles;
static void void_blocking_begin(void) { ++idles; }
static void void_blocking_end(void) {}
#define usleep(us) ((void)(us))
static void void_audio_producer_stopped(void) { ++stopped_marks; }
/* the urgency around a mid-block hand-over, the lazy core pins, kernel32!Sleep's thunk (none here) */
static unsigned urgent_begins, urgent_ends;
static void void_audio_urgent_begin(void) { ++urgent_begins; }
static void void_audio_urgent_end(void) { ++urgent_ends; }
static int lazy_pins = -1;
static void void_pin_renewal_lazy(int on) { lazy_pins = on; }
static uint32_t void_module_handle(const char *name) { (void)name; return 0; }
static uint32_t void_module_proc(uint32_t module, uint32_t name) { (void)module; (void)name; return 0; }
static uint32_t void_gstrdup(const char *text) { (void)text; return 0; }
/* FMOD's block mixer (0x110129F2): a 16-bit ramp per block into the primary sample */
static uint32_t mixed_blocks, mix_offsets[64];
/* The runtime's yield hook: FMOD's code calls it at back-edges when another thread waits. */
static unsigned plain_yields;
static void plain_yield(void) { ++plain_yields; }
static void (*recomp_yield_hook)(void) = plain_yield;
static uint32_t void_call_guest(uint32_t va, int nargs, const uint32_t *args, int pops);
'''

AFTER = r'''
static void_fn void_dispatch_find(uint32_t va) {
    if (va == FMOD_SET_OUTPUT) return original_set_output_stub;
    if (va == FMOD_MIXER_THREAD) return original_mixer_stub;
    return NULL;
}
static uint32_t void_call_guest(uint32_t va, int nargs, const uint32_t *args, int pops) {
    assert(va == FMOD_MIX_BLOCK && nargs == 2 && pops == 0);
    uint32_t st = MEM32(FMOD_STATE_POINTER), mixer = MEM32(st + ST_MIXER), primary = MEM32(st + ST_PRIMARY);
    uint32_t sample = MEM32(primary + CHANNEL_SAMPLE), block = MEM32(st + ST_BLOCK), index = MEM32(mixer + MIX_INDEX);
    assert(args[1] == block && args[0] == block * index);
    /* FMOD's clip unit locks the primary sample at the mixer's block index. */
    uint32_t p1 = 0, p2 = 0, n1 = 0, n2 = 0;
    call_sample_lock(sample, index * block * 4u, block * 4u, &p1, &p2, &n1, &n2);
    assert(p1 && n1 == block * 4u && !p2 && !n2);
    int16_t *pcm = (int16_t *)GPTR(p1);
    for (uint32_t i = 0; i < block; ++i) {
        double t = (double)(mixed_blocks * block + i) / 44100.0;
        pcm[2 * i] = (int16_t)lrint(16000.0 * sin(2.0 * 3.14159265358979 * 1000.0 * t));
        pcm[2 * i + 1] = (int16_t)-pcm[2 * i];
    }
    if (mixed_blocks < 64) mix_offsets[mixed_blocks] = args[0];
    /* FMOD yields at its back-edges: the producer keeps its slice, 64 checks at most. */
    unsigned before = plain_yields;
    for (int i = 0; i < 10; ++i) recomp_yield_hook();
    assert(plain_yields == before);
    if (mixed_blocks == 3) {
        for (int i = 0; i < 54; ++i) recomp_yield_hook();
        assert(plain_yields == before);
        recomp_yield_hook();
        assert(plain_yields == before + 1 && urgent_begins == urgent_ends && urgent_begins >= 1);
    }
    ++mixed_blocks;
    return 0;
}
'''


def source():
    text = (ROOT / "android/host/fmod_output.c").read_text(encoding="utf-8")
    text = text.replace('#include "host.h"', "").replace('#include "audio_native.h"', "")
    text = text.replace("#include <unistd.h>", "").replace("#define _GNU_SOURCE", "")
    # The NDK's stdatomic.h needs bionic; the probe is single-threaded.
    shim = ("#define _Atomic volatile\n#define atomic_load(p) (*(p))\n"
            "#define atomic_store(p, v) (*(p) = (v))\n")
    text = text.replace("#include <stdatomic.h>", shim)
    # The harness defines the stubs fmod_output.c calls before its body.
    return text


class NativeAudioTest(unittest.TestCase):
    def test_resampler_quality_continuity_and_bypass(self):
        text = source()
        rs = text[text.index("#define RS_TAPS"):text.index("/* ------------------------------------------------------------ CPU meter */")]
        harness = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
''' + rs + r'''
static int16_t in[1024 * 2], out[4096 * 2];
static double sinad(double freq, uint32_t from, uint32_t to, uint32_t *produced) {
    resampler_setup(from, to);
    static int16_t all[2 * 200000];
    uint32_t total = 0;
    for (uint32_t b = 0; b < 150; ++b) {
        for (uint32_t i = 0; i < 1024; ++i) {
            double t = (double)(b * 1024 + i) / from;
            in[2 * i] = (int16_t)lrint(16000.0 * sin(2.0 * 3.14159265358979323846 * freq * t));
            in[2 * i + 1] = (int16_t)lrint(-12000.0 * sin(2.0 * 3.14159265358979323846 * freq * t));
        }
        uint32_t n = resample_block(in, 1024, 2, out, 4096);
        memcpy(all + 2 * total, out, (size_t)n * 4u);
        total += n;
    }
    *produced = total;
    double signal = 0, noise = 0;
    for (uint32_t n = 200; n + 200 < total; ++n) {
        double t = (double)n / to;
        double l = 16000.0 * sin(2.0 * 3.14159265358979323846 * freq * t);
        double r = -12000.0 * sin(2.0 * 3.14159265358979323846 * freq * t);
        signal += l * l + r * r;
        noise += (all[2 * n] - l) * (all[2 * n] - l) + (all[2 * n + 1] - r) * (all[2 * n + 1] - r);
    }
    return 10.0 * log10(signal / (noise > 1e-9 ? noise : 1e-9));
}
int main(void) {
    const double tones[] = {100.0, 1000.0, 5000.0, 12000.0, 16000.0};
    for (unsigned i = 0; i < 5; ++i) {
        uint32_t produced = 0;
        double db = sinad(tones[i], 44100, 48000, &produced);
        double expected = 150.0 * 1024.0 * 48000.0 / 44100.0;
        printf("44.1 -> 48 kHz, %.0f Hz: SINAD %.1f dB, %u frames (ideal %.0f)\n", tones[i], db, produced, expected);
        assert(db > 80.0);
        assert(fabs((double)produced - expected) < 40.0);
    }
    /* The device at the game's own rate: an exact copy. */
    resampler_setup(44100, 44100);
    for (uint32_t i = 0; i < 2048; ++i) in[i] = (int16_t)(i * 13 - 9000);
    assert(resample_block(in, 1024, 2, out, 2048) == 1024);
    assert(!memcmp(in, out, 1024 * 4));
    /* A mono mixer's block plays on both channels. */
    for (uint32_t i = 0; i < 1024; ++i) in[i] = (int16_t)(i * 7);
    assert(resample_block(in, 1024, 1, out, 2048) == 1024);
    for (uint32_t i = 0; i < 1024; ++i) assert(out[2 * i] == in[i] && out[2 * i + 1] == in[i]);
    /* Room bounds the output; the next block continues without loss. */
    resampler_setup(44100, 48000);
    for (uint32_t i = 0; i < 2048; ++i) in[i] = 0;
    uint32_t first = resample_block(in, 1024, 2, out, 100);
    assert(first == 100);
    uint32_t second = resample_block(in, 1024, 2, out, 4096);
    assert(first + second > 2 * 1024 * 48000 / 44100 - 40);
    puts("PASS sinc 44.1->48 kHz over 80 dB to 16 kHz, frame count continuous, bypass and mono exact");
    return 0;
}
'''
        compile_probe("native_audio_resampler", harness, {}, extra_flags=FLAGS, compiler_override=COMPILER)

    def test_driver_description_entries_and_producer(self):
        text = source()
        body = text[text.index("#include <math.h>"):]
        harness = PRELUDE + r'''
static void original_set_output_stub(void);
static void original_mixer_stub(void);
static void call_sample_lock(uint32_t sample, uint32_t offset, uint32_t bytes, uint32_t *p1, uint32_t *p2, uint32_t *n1, uint32_t *n2);
''' + body + AFTER + r'''
static int set_output_calls, mixer_original_calls;
static void original_set_output_stub(void) { ++set_output_calls; g_eax = 1; g_esp += 8; }
static void original_mixer_stub(void) { ++mixer_original_calls; g_esp += 4; }
static uint32_t scratch = 0x11E00000u;
static void call_thunk(uint32_t va) {
    assert(va >= 0x1F000000u && (va - 0x1F000000u) / 16u < thunk_count);
    thunks[(va - 0x1F000000u) / 16u]();
}
/* A cdecl call from FMOD: push args, push a return address, call, the entry pops the address. */
static uint32_t cdecl_call(uint32_t va, int n, const uint32_t *args) {
    uint32_t esp = g_esp;
    for (int i = n - 1; i >= 0; --i) { g_esp -= 4; MEM32(g_esp) = args[i]; }
    g_esp -= 4; MEM32(g_esp) = 0xCAFEF00Du;
    call_thunk(va);
    assert(g_esp == esp - 4u * (uint32_t)n);
    g_esp = esp;
    return g_eax;
}
static void call_sample_lock(uint32_t sample, uint32_t offset, uint32_t bytes, uint32_t *p1, uint32_t *p2, uint32_t *n1, uint32_t *n2) {
    uint32_t out = scratch + 0x100;
    const uint32_t args[7] = {sample, offset, bytes, out, out + 4, out + 8, out + 12};
    uint32_t ok = cdecl_call(MEM32(sample + SAMPLE_LOCK), 7, args);
    assert(ok == 1);
    *p1 = MEM32(out); *p2 = MEM32(out + 4); *n1 = MEM32(out + 8); *n2 = MEM32(out + 12);
}
int main(void) {
    memory = calloc(1, 0x02000000u);
    fifo = calloc(1u << 21, 4);
    /* FMOD 3.75's DirectSound and NOSOUND descriptions as fmod.dll carries them. */
    MEM32(FMOD_DSOUND_DRIVER + 8) = 1; MEM32(FMOD_NOSOUND_DRIVER + 8) = 1;
    for (unsigned i = 0; i < 19; ++i) {
        MEM32(FMOD_DSOUND_DRIVER + 12 + 4 * i) = dsound_entries[i];
        MEM32(FMOD_NOSOUND_DRIVER + 12 + 4 * i) = nosound_entries[i];
    }
    state_va = 0x11100000u;
    MEM32(FMOD_STATE_POINTER) = state_va;
    void_fmod_output_init();
    assert(hook_count == 2 && hooks_va[0] == FMOD_SET_OUTPUT && hooks_va[1] == FMOD_MIXER_THREAD);
    /* The game's FSOUND_SetOutput(2): stdcall, one argument. */
    g_esp = 0x11A00000u; MEM32(g_esp) = 0x00D02158u; MEM32(g_esp + 4) = 2;
    hooks_fn[0]();
    assert(set_output_calls == 1 && g_esp == 0x11A00008u && void_fmod_output_native());
    assert(configured_low == 0 && configured_urgent == 1);
    uint32_t d = FMOD_DSOUND_DRIVER;
    assert(MEM32(d) == 0 && MEM32(d + 4) == 0 && MEM32(d + 8) == 1);
    /* FMOD's own software-only entries where nothing native is needed. */
    const unsigned reused[] = {5, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18};
    for (unsigned i = 0; i < sizeof reused / sizeof *reused; ++i)
        assert(MEM32(d + 12 + 4 * reused[i]) == nosound_entries[reused[i]]);
    const unsigned host[] = {0, 1, 2, 3, 4, 6};
    for (unsigned i = 0; i < 6; ++i) assert(MEM32(d + 12 + 4 * host[i]) >= 0x1F000000u);
    for (unsigned i = 0; i < 19; ++i) assert(MEM32(d + 12 + 4 * i) != dsound_entries[i]);
    /* A second SetOutput leaves the description as it is. */
    uint32_t init_va = MEM32(d + 16);
    g_esp = 0x11A00000u; hooks_fn[0]();
    assert(set_output_calls == 2 && MEM32(d + 16) == init_va);
    /* FSOUND_Init: enumerate, init(44100), the primary sample and channel. */
    g_esp = 0x11A00000u;
    MEM32(d) = 1; MEM32(d + 4) = 1;
    MEM32(state_va + ST_DRIVER) = d;
    MEM32(state_va + ST_RATE) = 44100;
    MEM32(state_va + ST_HW2D) = 32; MEM32(state_va + ST_HW3D) = 32;
    cdecl_call(MEM32(d + 12), 0, NULL);
    assert(MEM32(state_va + ST_DRIVERS) == 1 && !strncmp((char *)GPTR(state_va + ST_DRIVER_NAMES), "Android AAudio", 14));
    const uint32_t rate[1] = {44100};
    assert(cdecl_call(MEM32(d + 16), 1, rate) == 1);
    assert(opened == 1 && MEM32(d) == 0 && MEM32(d + 4) == 0);
    assert(MEM32(state_va + ST_HW2D) == 0 && MEM32(state_va + ST_HW3D) == 0 && MEM32(state_va + ST_HW_MAX) == 16);
    uint32_t sample = 0x11300000u, channel = 0x11310000u, mixer = 0x11320000u;
    MEM32(sample + SAMPLE_LENGTH) = 8192; MEM32(sample + SAMPLE_MODE) = 0x84152;
    const uint32_t sample_arg[1] = {sample};
    assert(cdecl_call(MEM32(d + 24), 1, sample_arg) == sample);
    assert(cdecl_call(MEM32(sample + SAMPLE_ALLOC), 1, sample_arg) == 1);
    uint32_t data = MEM32(sample + SAMPLE_DATA);
    assert(data && MEM32(sample + SAMPLE_UNLOCK) == FMOD_RETURN_ONE);
    uint32_t p1, p2, n1, n2;
    call_sample_lock(sample, 32768 - 1000, 4000, &p1, &p2, &n1, &n2);
    assert(p1 == data + 32768 - 1000 && n1 == 1000 && p2 == data && n2 == 3000);
    const uint32_t channel_arg[1] = {channel};
    assert(cdecl_call(MEM32(d + 28), 1, channel_arg) == channel);
    assert(MEM32(channel + CHANNEL_SET) == FMOD_CHANNEL_SAMPLE);
    MEM32(channel + CHANNEL_SAMPLE) = sample;
    MEM32(state_va + ST_PRIMARY) = channel;
    MEM32(state_va + ST_MIXER) = mixer;
    MEM32(state_va + ST_BLOCK) = 1024;
    MEM32(mixer + MIX_CHANNELS) = 2;
    const uint32_t start_args[3] = {0, channel, sample};
    assert(cdecl_call(MEM32(channel + CHANNEL_START), 3, start_args) == 1 && woken == 1);
    assert(cdecl_call(MEM32(d + 36), 0, NULL) == video_device);
    /* FMOD's mixer thread: CreateThread's start, one argument, plain RET. */
    quit_after = 6;
    g_esp = 0x11A00000u; MEM32(g_esp) = 0xFFFFFFF0u; MEM32(g_esp + 4) = 0;
    hooks_fn[1]();
    assert(g_esp == 0x11A00004u && g_eax == 0);
    assert(MEM8(state_va + ST_DONE) == 1 && mixer_original_calls == 0);
    assert(mixed_blocks >= 10);
    for (uint32_t i = 0; i < mixed_blocks && i < 64; ++i) assert(mix_offsets[i] == 1024u * (i % 8u));
    assert(MEM32(mixer + MIX_INDEX) == mixed_blocks % 8u);
    assert(MEMF(state_va + ST_CPU) >= 0.0f);
    /* Outside the producer's blocks every thread yields as before. */
    assert(recomp_yield_hook == producer_yield_hook && plain_yields == 1);
    recomp_yield_hook();
    assert(plain_yields == 2);
    /* The FIFO holds FMOD's mix resampled: left a 1 kHz tone, right its negation. */
    assert(fifo_frames > 10000);
    double err = 0, sig = 0;
    for (uint32_t n = 100; n + 100 < fifo_frames; ++n) {
        double expect = 16000.0 * sin(2.0 * 3.14159265358979 * 1000.0 * n / 48000.0);
        err += (fifo[2 * n] - expect) * (fifo[2 * n] - expect);
        sig += expect * expect;
        assert(abs(fifo[2 * n] + fifo[2 * n + 1]) <= 1);
    }
    double db = 10.0 * log10(sig / err);
    printf("producer: %u blocks, %u FIFO frames, 1 kHz SINAD %.1f dB\n", mixed_blocks, fifo_frames, db);
    assert(db > 70.0);
    /* stop, position, close; the sample's buffer goes back to the heap. */
    assert(cdecl_call(MEM32(channel + CHANNEL_STOP), 1, channel_arg) == 1 && stopped_marks >= 1);
    assert(cdecl_call(MEM32(channel + CHANNEL_POSITION), 1, channel_arg) == (mixed_blocks % 8u) * 1024u);
    cdecl_call(MEM32(d + 20), 0, NULL);
    assert(closed == 1);
    cdecl_call(MEM32(sample + SAMPLE_FREE), 1, sample_arg);
    assert(MEM32(sample + SAMPLE_DATA) == 0);
    puts("PASS native FMOD driver: description over the DirectSound slot, cdecl entries, primary sample, pull producer");
    return 0;
}
'''
        compile_probe("native_audio_driver", harness, {}, extra_flags=FLAGS, compiler_override=COMPILER)

    def test_foreign_description_is_left_alone(self):
        text = source()
        body = text[text.index("#include <math.h>"):]
        harness = PRELUDE + r'''
static void original_set_output_stub(void);
static void original_mixer_stub(void);
static void call_sample_lock(uint32_t sample, uint32_t offset, uint32_t bytes, uint32_t *p1, uint32_t *p2, uint32_t *n1, uint32_t *n2) {}
''' + body + AFTER + r'''
static int calls, mixer_calls;
static void original_set_output_stub(void) { ++calls; g_esp += 8; }
static void original_mixer_stub(void) { ++mixer_calls; g_esp += 4; }
int main(void) {
    memory = calloc(1, 0x02000000u);
    MEM32(FMOD_DSOUND_DRIVER + 8) = 1; MEM32(FMOD_NOSOUND_DRIVER + 8) = 1;
    for (unsigned i = 0; i < 19; ++i) {
        MEM32(FMOD_DSOUND_DRIVER + 12 + 4 * i) = dsound_entries[i];
        MEM32(FMOD_NOSOUND_DRIVER + 12 + 4 * i) = nosound_entries[i];
    }
    MEM32(FMOD_DSOUND_DRIVER + 12 + 4 * 7) ^= 1u;        /* another FMOD build */
    state_va = 0x11100000u;
    MEM32(FMOD_STATE_POINTER) = state_va;
    void_fmod_output_init();
    g_esp = 0x11A00000u; hooks_fn[0]();
    assert(calls == 1 && !void_fmod_output_native() && opened == 0);
    assert(MEM32(FMOD_DSOUND_DRIVER + 16) == dsound_entries[1]);
    /* The mixer thread then runs FMOD's own body. */
    g_esp = 0x11A00000u; hooks_fn[1]();
    assert(mixer_calls == 1 && g_esp == 0x11A00004u);
    puts("PASS a description that is not FMOD 3.75's keeps DirectSound and FMOD's own mixer thread");
    return 0;
}
'''
        compile_probe("native_audio_foreign", harness, {}, extra_flags=FLAGS, compiler_override=COMPILER)

    def test_all_editions(self):
        """Since 2026-11-22 (TECHDEBT-LEGACY.md T21) every edition runs the native output driver: fmod.dll is the
        same code in all three (libhomm5_common.so) and none of the EXEs imports dsound.dll; dsound.c stays for
        debug.homm5.audio=dsound. A big deflate or WriteFile releases the machine in every edition."""
        for name in ("fmod_output.c", "video_sound.c"):
            text = (ROOT / "android/host" / name).read_text(encoding="utf-8")
            self.assertNotIn("HOMM5_LEGACY_UI", text, name)
        # zlib_native.c has ToE-only inflateBack replay cache/trace blocks (TECHDEBT-LEGACY.md); the
        # deflate path that releases the machine is the same in every edition.
        zlib_source = (ROOT / "android/host/zlib_native.c").read_bytes()
        zlib_toe = legacy_ui_branch(zlib_source, False).decode()
        zlib_legacy = legacy_ui_branch(zlib_source, True).decode()
        deflate = function(zlib_toe, "static void native_deflate_run(")
        self.assertIn("if (release) void_blocking_begin();", deflate)
        self.assertEqual(deflate, function(zlib_legacy, "static void native_deflate_run("))
        # Loading queue capacity and diagnostic waits may differ; the native
        # output and file-I/O contracts still run in every edition.
        for name, entries in (("audio_native.c", ("uint32_t void_audio_open(", "int void_audio_wait(", "void void_audio_commit(")),
                              ("files.c", ("WINAPI_EXPORT(K32, ReadFile, 5)", "WINAPI_EXPORT(K32, WriteFile, 5)"))):
            source = (ROOT / "android/host" / name).read_bytes()
            toe = legacy_ui_branch(source, False).decode()
            legacy = legacy_ui_branch(source, True).decode()
            for entry in entries:
                self.assertEqual(function(toe, entry), function(legacy, entry), (name, entry))
        core = (ROOT / "android/host/core.c").read_text(encoding="utf-8")
        self.assertIn("void_fmod_output_init();", core)
        self.assertTrue((ROOT / "android/host/dsound.c").exists())
        zlib_text = (ROOT / "android/host/zlib_native.c").read_text(encoding="utf-8")
        files_text = (ROOT / "android/host/files.c").read_text(encoding="utf-8")
        self.assertIn("if (release) void_blocking_begin();", zlib_text)
        self.assertIn("    blocking = size >= 16384;", files_text)


if __name__ == "__main__":
    unittest.main()
