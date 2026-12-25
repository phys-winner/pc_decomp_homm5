/* FMOD 3.75's own output driver on AAudio (all editions; wiki note 25).
 *
 * FMOD 3 picks its output through a driver description: 22 dwords at a fixed
 * address per output type, which FSOUND_SetOutput stores in its state
 * (FSOUND_SetOutput(2), the game's DirectSound choice, installs 0x110421B0).
 * FMOD mixes every voice in software either way: its "Software mixer thread"
 * (0x11012A68) polls the primary channel's play position every 10 ms and runs
 * the DSP chain (0x110129F2, one 25 ms block at a time) into a looping
 * "primary mixer" sample that the driver plays. Under DirectSound that sample
 * was a DirectSound ring that dsound.c's mixer thread resampled and wrote to
 * AAudio every 10 ms.
 *
 * Here the DirectSound description is rewritten once, before the game's first
 * FSOUND_SetOutput, into a native one: the WINMM/NOSOUND entries FMOD already
 * has for a software-only output, plus host functions for the driver's
 * enumerate, init, close, the primary sample (a plain buffer in guest memory)
 * and the primary channel (start, stop, position). No lifted code changes and
 * no DirectSound call remains: FMOD's state still says DSOUND, so the game's
 * own checks and FSOUND_GetOutput are unchanged. The output handle that the
 * game passes to its OGG video player is video_sound.c's device.
 *
 * The body of FMOD's mixer thread (a dispatch hook) is a pull producer: it
 * sleeps with the machine released until audio_native.c's callback wants PCM,
 * then runs FMOD's own block mixer (the same call, the same block index and
 * CPU meter as the original loop) and resamples the 16-bit result from the
 * game's 44.1 kHz to the device rate with the 32-tap Kaiser sinc that dsound.c
 * used (requirement A2). FMOD's thread protocol is kept: its quit flag (+108)
 * ends the loop and the alive flag (+110) tells FSOUND_Close, which still
 * creates and reaps the thread itself.
 *
 * debug.homm5.audio=dsound or the file <userdata>/audio-dsound keeps FMOD's
 * DirectSound driver on dsound.c (the oracle and the fallback); =lowlatency
 * asks AAudio for low latency first. Heroes V 1.6 and Hammers of Fate 2.1 use
 * this same driver: their unpacked fmod.dll images match Tribes of the East on
 * .text/.data (exports _FSOUND_SetOutput@4 = 0x11021DEA, mixer thread
 * 0x11012A68, block mixer 0x110129F2, state 0x110472D0, DSOUND/NOSOUND
 * descriptions). Each game EXE calls SetOutput(2), then later SetOutput(-1), through its own thunk
 * (1.6 at 0x007E6CA3 and 0x007E6D0E, 2.1 at 0x00AAC123 and 0x00AAC18E, ToE at
 * 0x00D02153 and 0x00D021BE). The hook stays on fmod.dll. A description that
 * is not these 19 entries is left on DirectSound and logged. */
#define _GNU_SOURCE
#include "host.h"
#include "audio_native.h"

/* All three editions (2026-11-22, TECHDEBT T21): fmod.dll is byte-identical in them (libhomm5_common.so),
 * so its addresses hold for Heroes V 1.6 and Hammers of Fate 2.1 too. */
#include <math.h>
#ifdef __aarch64__
#include <arm_neon.h>
#endif
#include <stdatomic.h>
#include <string.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

/* fmod.dll 3.75, rebased at 0x11000000: the same bytes in all three editions. */
#define FMOD_STATE_POINTER   0x110472D0u   /* -> FSOUND's global state */
#define FMOD_DSOUND_DRIVER   0x110421B0u   /* the DirectSound output description */
#define FMOD_NOSOUND_DRIVER  0x11042390u
#define FMOD_SET_OUTPUT      0x11021DEAu   /* _FSOUND_SetOutput@4 */
#define FMOD_MIXER_THREAD    0x11012A68u   /* "FMOD Software mixer thread" */
#define FMOD_MIX_BLOCK       0x110129F2u   /* cdecl (offset, frames): the DSP chain into the primary sample */
/* Entries of FMOD's own software-only outputs that the native description reuses. */
#define FMOD_NULLSUB         0x1100F585u
#define FMOD_RETURN_ONE      0x1100F720u
#define FMOD_RETURN_MINUS1   0x1100F71Cu
#define FMOD_NOSOUND_UPDATE  0x1100F73Eu   /* mixes only for FSOUND_OUTPUT_NOSOUND_NONREALTIME */
#define FMOD_REVERB_SET      0x1100F7ADu
#define FMOD_REVERB_GET      0x1100F7EEu
#define FMOD_RECORD_ENUM     0x1100F82Fu
#define FMOD_RECORD_FAIL     0x1100F859u
#define FMOD_RECORD_LOCK     0x1100F866u
#define FMOD_CHANNEL_SAMPLE  0x1100F6F5u   /* channel + 92 = sample */

/* FSOUND state */
#define ST_DRIVER        0u      /* the output description */
#define ST_OUTPUT        4u      /* FSOUND_OUTPUTTYPES */
#define ST_ENUMERATED    13u     /* byte */
#define ST_INITIALISED   32u     /* byte */
#define ST_CPU           36u     /* float: the mixer's share in FSOUND_GetCPUUsage */
#define ST_MIXER         48u     /* the mixer descriptor */
#define ST_RATE          56u     /* the mix rate FSOUND_Init was given */
#define ST_BLOCK         72u     /* frames per mixer block */
#define ST_QUIT          108u    /* byte: the mixer thread should end */
#define ST_DONE          110u    /* byte: the mixer thread has ended */
#define ST_METER         116u    /* the mixer's CPU meter (6 dwords) */
#define ST_DRIVERS       164u    /* count of output drivers */
#define ST_DRIVER_NAMES  168u    /* 80 bytes each */
#define ST_PRIMARY       5292u   /* the primary mixer channel */
#define ST_HW2D          5340u
#define ST_HW3D          5344u
#define ST_HW_MAX        5356u
/* mixer descriptor */
#define MIX_CHANNELS     28u
#define MIX_INDEX        40u     /* the next block of the primary sample */
/* sample */
#define SAMPLE_LENGTH    268u    /* frames */
#define SAMPLE_MODE      292u
#define SAMPLE_DATA      364u
#define SAMPLE_ALLOC     392u    /* function slots 98..102 */
#define SAMPLE_FREE      396u
#define SAMPLE_UNKNOWN   400u
#define SAMPLE_LOCK      404u
#define SAMPLE_UNLOCK    408u
/* channel */
#define CHANNEL_SAMPLE   92u
#define CHANNEL_SET      392u    /* slots 98, 99, 100, 108 */
#define CHANNEL_START    396u
#define CHANNEL_STOP     400u
#define CHANNEL_POSITION 432u

static const uint32_t dsound_entries[19] = {
    0x1100C9F7u, 0x1100CBFEu, 0x1100CEF0u, 0x1100CF96u, 0x1100CFC3u, 0x1100CAE4u, 0x1100CBF8u, 0x1100E245u,
    0x1100DAE6u, 0x1100E292u, 0x1100E2E3u, 0x1100E2FFu, 0x1100F256u, 0x1100F27Au, 0x1100F302u, 0x1100F42Fu,
    0x1100F49Au, 0x1100F4ECu, 0x1100F528u,
};
static const uint32_t nosound_entries[19] = {
    0x1100F55Bu, 0x1100F589u, FMOD_NULLSUB, 0x1100F5B9u, 0x1100F5EDu, FMOD_NULLSUB, 0x1100F586u, FMOD_NULLSUB,
    FMOD_NOSOUND_UPDATE, FMOD_RETURN_ONE, FMOD_REVERB_SET, FMOD_REVERB_GET, FMOD_RECORD_ENUM, FMOD_RECORD_FAIL,
    FMOD_RECORD_FAIL, FMOD_RETURN_ONE, FMOD_RETURN_MINUS1, FMOD_RECORD_LOCK, FMOD_RETURN_ONE,
};

static void_fn original_set_output, original_mixer_thread;
static int decided;                     /* the first FSOUND_SetOutput chose the driver */
static _Atomic int native;              /* the native description is installed */
static _Atomic int primary_started;     /* between the primary channel's start and stop */
static uint32_t in_rate, out_rate;      /* FMOD's mix and the FIFO's */
static uint64_t blocks_mixed;

static uint32_t state(void) { return MEM32(FMOD_STATE_POINTER); }

/* A cdecl driver entry returns EAX and pops only its return address. */
#define CDECL_RETURN(value) do { g_eax = (uint32_t)(value); g_esp += 4u; } while (0)

/* ------------------------------------------------------------ resampling */
/* Kaiser-windowed sinc as in dsound.c: 32 taps, beta 9, cutoff 0.92 of the
 * lower Nyquist, 256 phases with linear interpolation between them. At 44.1 ->
 * 48 kHz every tone up to 18 kHz keeps over 90 dB SINAD. */
#define RS_TAPS 32u
#define RS_HALF 16u
#define RS_PHASES 256u
#define RS_BETA 9.0
#define RS_IN_FRAMES 4096u                 /* input history plus one block */
static float rs_table[RS_PHASES + 1u][RS_TAPS];
static float rs_in[2][RS_IN_FRAMES + RS_TAPS];
static uint32_t rs_count;                  /* valid frames in rs_in */
static double rs_pos, rs_step;             /* the next output frame's position in rs_in */
static int rs_bypass;
static int rs_scalar;                      /* the plain loop instead of the vector one (marker fmod-resampler-scalar) */

static double bessel_i0(double x)
{
    double sum = 1.0, term = 1.0;
    for (int k = 1; k < 64 && term > sum * 1e-12; ++k) {
        double half = x / (2.0 * k);
        term *= half * half;
        sum += term;
    }
    return sum;
}

static void resampler_setup(uint32_t from, uint32_t to)
{
    rs_bypass = from == to;
    rs_step = to ? (double)from / (double)to : 1.0;
    double cutoff = 0.92 * (from > to ? (double)to / (double)from : 1.0);
    const double pi = 3.14159265358979323846;
    for (uint32_t p = 0; p <= RS_PHASES; ++p) {
        double t = (double)p / RS_PHASES, h[RS_TAPS], sum = 0.0;
        for (uint32_t k = 0; k < RS_TAPS; ++k) {
            double x = (double)k - (double)(RS_HALF - 1u) - t, u = x / RS_HALF;
            double w = u * u < 1.0 ? bessel_i0(RS_BETA * sqrt(1.0 - u * u)) / bessel_i0(RS_BETA) : 0.0;
            double s = x == 0.0 ? 1.0 : sin(pi * cutoff * x) / (pi * cutoff * x);
            h[k] = cutoff * s * w;
            sum += h[k];
        }
        for (uint32_t k = 0; k < RS_TAPS; ++k) rs_table[p][k] = (float)(h[k] / sum);
    }
    /* A fresh start: silence before the first frame, which is the first centre. */
    memset(rs_in, 0, sizeof rs_in);
    rs_count = RS_HALF - 1u;
    rs_pos = (double)(RS_HALF - 1u);
}

static int16_t clip16(float v)
{
    v = v * 32768.0f;
    v += v >= 0.0f ? 0.5f : -0.5f;
    return (int16_t)(v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : (int)v);
}

/* One output frame: 32 taps between two phases of the table, for both channels. The vector form adds the
 * same products in another order, so a sample may round to the neighbouring value (test_fmod_resampler.py). */
static void rs_frame(const float *h0, const float *h1, const float *x0, const float *x1, float a, float *left, float *right)
{
#ifdef __aarch64__
    if (!rs_scalar) {
        float32x4_t l0 = vdupq_n_f32(0.0f), l1 = l0, r0 = l0, r1 = l0;
        for (uint32_t k = 0; k < RS_TAPS; k += 8u) {
            float32x4x2_t p = vld1q_f32_x2(h0 + k), q = vld1q_f32_x2(h1 + k), x = vld1q_f32_x2(x0 + k), y = vld1q_f32_x2(x1 + k);
            float32x4_t c0 = vfmaq_n_f32(p.val[0], vsubq_f32(q.val[0], p.val[0]), a);
            float32x4_t c1 = vfmaq_n_f32(p.val[1], vsubq_f32(q.val[1], p.val[1]), a);
            l0 = vfmaq_f32(l0, c0, x.val[0]);
            r0 = vfmaq_f32(r0, c0, y.val[0]);
            l1 = vfmaq_f32(l1, c1, x.val[1]);
            r1 = vfmaq_f32(r1, c1, y.val[1]);
        }
        *left = vaddvq_f32(vaddq_f32(l0, l1));
        *right = vaddvq_f32(vaddq_f32(r0, r1));
        return;
    }
#endif
    float l = 0.0f, r = 0.0f;
    for (uint32_t k = 0; k < RS_TAPS; ++k) {
        float h = h0[k] + a * (h1[k] - h0[k]);
        l += h * x0[k];
        r += h * x1[k];
    }
    *left = l;
    *right = r;
}

/* One block of interleaved int16 (stereo, or mono doubled) in, as many output
 * frames as it completes into out (at most `room`). */
static uint32_t resample_block(const int16_t *pcm, uint32_t frames, uint32_t channels, int16_t *out, uint32_t room)
{
    if (rs_bypass) {
        uint32_t n = frames < room ? frames : room;
        for (uint32_t i = 0; i < n; ++i) {
            out[2 * i] = pcm[i * channels];
            out[2 * i + 1] = pcm[i * channels + (channels > 1)];
        }
        return n;
    }
    if (rs_count + frames > RS_IN_FRAMES + RS_TAPS) frames = RS_IN_FRAMES + RS_TAPS - rs_count;
    for (uint32_t i = 0; i < frames; ++i) {
        rs_in[0][rs_count + i] = (float)pcm[i * channels] / 32768.0f;
        rs_in[1][rs_count + i] = (float)pcm[i * channels + (channels > 1)] / 32768.0f;
    }
    rs_count += frames;
    uint32_t n = 0;
    while (n < room) {
        uint32_t centre = (uint32_t)rs_pos;
        if (centre + RS_HALF >= rs_count) break;               /* needs frames centre-15 .. centre+16 */
        float position = (float)(rs_pos - (double)centre) * (float)RS_PHASES;
        uint32_t phase = (uint32_t)position;
        if (phase >= RS_PHASES) phase = RS_PHASES - 1u;
        float l, r;
        rs_frame(rs_table[phase], rs_table[phase + 1u], rs_in[0] + centre + 1u - RS_HALF, rs_in[1] + centre + 1u - RS_HALF, position - (float)phase, &l, &r);
        out[2 * n] = clip16(l);
        out[2 * n + 1] = clip16(r);
        ++n;
        rs_pos += rs_step;
    }
    /* Keep the window of the next output frame. */
    uint32_t keep_from = (uint32_t)rs_pos >= RS_HALF - 1u ? (uint32_t)rs_pos - (RS_HALF - 1u) : 0u;
    if (keep_from > rs_count) keep_from = rs_count;
    if (keep_from) {
        memmove(rs_in[0], rs_in[0] + keep_from, (rs_count - keep_from) * sizeof(float));
        memmove(rs_in[1], rs_in[1] + keep_from, (rs_count - keep_from) * sizeof(float));
        rs_count -= keep_from;
        rs_pos -= (double)keep_from;
    }
    return n;
}

/* ------------------------------------------------------------ CPU meter */
/* FMOD's own meter (0x110124F4 / 0x11012500, smoothing 90) on the same
 * microsecond clock, so FSOUND_GetCPUUsage keeps its meaning. */
static uint32_t meter_now_us(void) { return (uint32_t)(void_monotonic_ns() / 1000u); }

static void meter_begin(uint32_t meter) { MEM32(meter) = meter_now_us(); }

static void meter_end(uint32_t meter, uint32_t st)
{
    const float k = 0.9f;
    uint32_t now = meter_now_us(), last = MEM32(meter + 8);
    MEM32(meter + 4) = now;
    MEM32(meter + 12) = now;
    double interval = now >= last ? (double)(now - last) : 0.0;
    float average = (float)(interval + (double)k * MEMF(meter + 20));
    MEMF(meter + 20) = average;
    float usage = MEMF(meter + 16) * k;
    MEMF(meter + 16) = usage;
    if (now > MEM32(meter) && average > 0.0f)
        MEMF(meter + 16) = (float)((double)(now - MEM32(meter)) / ((1.0 - k) * average) * 100.0 + usage);
    MEM32(meter + 8) = now;
    MEMF(st + ST_CPU) = (float)((1.0 - k) * MEMF(meter + 16));
}

/* --------------------------------------------------------- the producer */
/* Keep short FMOD blocks together, but bound a whole refill by BioShock's 2 ms
 * slice. Yield at an existing check or block boundary; a long uninterrupted
 * guest or native call can still exceed the slice. */
static void (*plain_yield_hook)(void);
static __thread int producer_mixing;
static __thread unsigned producer_skips;
/* 64 skipped checks are 64 * RECOMP_YIELD_EVERY (65536) = 4194304 back-edges. */
#define PRODUCER_SKIPS_MAX 64u
#define PRODUCER_SLICE_NS 2000000ull
static __thread uint64_t producer_slice_since;

static int producer_slice_kept(void)
{
    return void_monotonic_ns() - producer_slice_since < PRODUCER_SLICE_NS;
}

static void producer_slice_restart(void)
{
    producer_slice_since = void_monotonic_ns();
}

/* What the mid-block hand-overs cost: the block's time waiting for the machine to come back. */
static __thread uint32_t block_yields;
static __thread uint64_t block_yield_ns, block_yield_max_ns;

/* Mid-block, the slice spent: whoever waits gets the machine, poked to hand it back at its next back-edge
 * (audio_native.c urgency), as before a block. */
static void producer_hand_over(void)
{
    uint64_t start = void_monotonic_ns();
    void_audio_urgent_begin();
    if (plain_yield_hook) plain_yield_hook();
    void_audio_urgent_end();
    uint64_t waited = void_monotonic_ns() - start;
    ++block_yields;
    block_yield_ns += waited;
    if (waited > block_yield_max_ns) block_yield_max_ns = waited;
}

static void producer_yield_hook(void)
{
    if (producer_mixing && producer_skips < PRODUCER_SKIPS_MAX && producer_slice_kept()) {
        ++producer_skips;
        return;
    }
    if (!producer_mixing) { if (plain_yield_hook) plain_yield_hook(); return; }
    producer_hand_over();
    producer_slice_restart();
}

/* FMOD's stream DSP calls Sleep(0) in each block: apply the same refill budget.
 * Other threads and nonzero Sleeps keep the original semantics. */
static void_fn plain_sleep;

static void producer_sleep(void)
{
    if (!producer_mixing || ARG(0) != 0) { plain_sleep(); return; }
    if (producer_skips < PRODUCER_SKIPS_MAX && producer_slice_kept()) ++producer_skips;
    else {
        producer_hand_over();
        producer_slice_restart();
    }
    g_eax = 0;
    g_esp += 8u;                                    /* stdcall Sleep(ms) */
}

static void producer_sleep_install(void)
{
    if (plain_sleep) return;
    uint32_t kernel32 = void_module_handle("kernel32.dll"), name = kernel32 ? void_gstrdup("Sleep") : 0;
    uint32_t thunk = name ? void_module_proc(kernel32, name) : 0;
    void_fn original = thunk ? void_dispatch_find(thunk) : NULL;
    if (!original) { void_audio_log("[fmod] kernel32!Sleep not found: Sleep(0) hands the machine over mid-block"); return; }
    plain_sleep = original;
    void_dispatch_add(thunk, producer_sleep);
}

static void producer_hook_install(void)
{
    producer_sleep_install();
    if (recomp_yield_hook == producer_yield_hook || !recomp_yield_hook) return;
    plain_yield_hook = recomp_yield_hook;
    recomp_yield_hook = producer_yield_hook;
}

#define CARRY_FRAMES 8192u
static int16_t carry[2 * CARRY_FRAMES];    /* resampled frames not in the FIFO yet */
static uint32_t carry_frames;
static int16_t block_pcm[2 * RS_IN_FRAMES];

/* Runs FMOD's DSP chain for the next block of the primary sample and
 * resamples it behind the carried frames. Returns 0 when FMOD has nothing to
 * mix with (no primary sample, no block size). */
static int mix_one_block(uint32_t st)
{
    uint32_t mixer = MEM32(st + ST_MIXER), primary = MEM32(st + ST_PRIMARY);
    uint32_t sample = primary ? MEM32(primary + CHANNEL_SAMPLE) : 0u;
    uint32_t block = MEM32(st + ST_BLOCK);
    if (!mixer || !sample || !block || block > RS_IN_FRAMES) return 0;
    uint32_t length = MEM32(sample + SAMPLE_LENGTH), data = MEM32(sample + SAMPLE_DATA);
    uint32_t channels = MEM32(mixer + MIX_CHANNELS) == 1u ? 1u : 2u, blocks = length / block;
    if (!blocks || !data) return 0;
    uint32_t index = MEM32(mixer + MIX_INDEX);
    if (index >= blocks) index = 0;
    MEM32(mixer + MIX_INDEX) = index;
    meter_begin(st + ST_METER);
    const uint32_t args[2] = { block * index, block };
    producer_mixing = 1;
    producer_skips = 0;
    block_yields = 0;
    block_yield_ns = block_yield_max_ns = 0;
    uint64_t mix_start = void_monotonic_ns();
    void_call_guest(FMOD_MIX_BLOCK, 2, args, 0);
    producer_mixing = 0;
    uint64_t mix_ns = void_monotonic_ns() - mix_start;
    /* A slow block: where its time went (FMOD's own work, or the machine away). */
    if (mix_ns >= 15000000ull) {
        static unsigned logged;
        if (logged++ < 64)
            void_audio_log("[fmod] block %u took %.1f ms (monotonic %.3f s): %u hand-overs, %.1f ms waiting for the machine (longest %.1f), %u kept checks",
                           index, (double)mix_ns / 1e6, (double)mix_start / 1e9, block_yields, (double)block_yield_ns / 1e6,
                           (double)block_yield_max_ns / 1e6, producer_skips);
    }
    MEM32(mixer + MIX_INDEX) = index + 1u < blocks ? index + 1u : 0u;
    meter_end(st + ST_METER, st);
    ++blocks_mixed;
    memcpy(block_pcm, GPTR(data + index * block * channels * 2u), (size_t)block * channels * 2u);
    carry_frames += resample_block(block_pcm, block, channels, carry + 2u * carry_frames, CARRY_FRAMES - carry_frames);
    return 1;
}

/* Moves whole 16-frame blocks of the carry into the FIFO. */
static void flush_carry(uint32_t limit)
{
    uint32_t moved = 0, frames = carry_frames / 16u * 16u, room = void_audio_room();
    if (frames > limit) frames = limit;
    if (frames > room) frames = room;
    while (moved < frames) {
        uint32_t guest = 0, n = void_audio_region(&guest, frames - moved);
        if (!n) break;
        memcpy(GPTR(guest), carry + 2u * moved, (size_t)n * 4u);
        void_audio_commit(n);
        moved += n;
    }
    if (moved) {
        memmove(carry, carry + 2u * moved, (size_t)(carry_frames - moved) * 4u);
        carry_frames -= moved;
    }
}

static void idle(unsigned ms)
{
    void_blocking_begin();
    usleep(ms * 1000u);
    void_blocking_end();
}

/* The body of "FMOD Software mixer thread" (CreateThread start, plain RET). */
static void mixer_thread(void)
{
    if (!atomic_load(&native) && original_mixer_thread) { original_mixer_thread(); return; }
    uint32_t st = state();
    MEM8(st + ST_DONE) = 0;
    uint32_t primary = MEM32(st + ST_PRIMARY);
    if (primary) {
        uint32_t mixer = MEM32(st + ST_MIXER);
        if (mixer) MEM32(mixer + MIX_INDEX) = 0;
        carry_frames = 0;
        if (in_rate != MEM32(st + ST_RATE) && out_rate) {
            in_rate = MEM32(st + ST_RATE);
            resampler_setup(in_rate, out_rate);
        }
        producer_hook_install();
        void_audio_log("[fmod] native mixer thread: %u Hz blocks of %u frames resampled to %u Hz", in_rate,
                       MEM32(st + ST_BLOCK), out_rate);
        while (!MEM8(st + ST_QUIT)) {
            /* A stopped primary channel or nothing to mix: the FIFO stays below
             * its mark, so the wait would return at once; sleep instead. */
            if (!atomic_load(&primary_started)) { idle(10); continue; }
            int want = void_audio_wait(50);
            if (MEM8(st + ST_QUIT)) break;
            if (!want || !atomic_load(&primary_started)) continue;
            int progress = 0, prefill = want > 1;
            uint32_t budget = void_audio_want();
            producer_slice_restart();
            while (budget && !MEM8(st + ST_QUIT) && atomic_load(&primary_started)) {
                if (carry_frames < 16u && !mix_one_block(st)) break;
                uint32_t before = carry_frames;
                flush_carry(prefill ? budget : UINT32_MAX);
                if (prefill) budget -= before - carry_frames;
                uint32_t demand = void_audio_want();
                if (!prefill || demand < budget) budget = demand;
                progress |= carry_frames != before;
                if (carry_frames >= 16u && !void_audio_room()) break;
                if (!producer_slice_kept()) {
                    producer_hand_over();
                    producer_slice_restart();
                }
            }
            if (!progress) idle(10);
        }
        void_audio_producer_stopped();
        MEM8(st + ST_DONE) = 1;
    }
    CDECL_RETURN(0);
}

/* ----------------------------------------------------- driver entries */
static void driver_enumerate(void)
{
    uint32_t st = state();
    static const char name[] = "Android AAudio (native)";
    memset(GPTR(st + ST_DRIVER_NAMES), 0, 80);
    memcpy(GPTR(st + ST_DRIVER_NAMES), name, sizeof name);
    MEM32(st + ST_DRIVERS) = 1;
    CDECL_RETURN(st);
}

/* init(rate): a software-only output like WINMM's, without waveOut. */
static void driver_init(void)
{
    uint32_t st = state(), driver = MEM32(st + ST_DRIVER);
    if (!MEM8(st + ST_ENUMERATED) || !MEM32(st + ST_DRIVERS)) {
        static const char name[] = "Android AAudio (native)";
        memset(GPTR(st + ST_DRIVER_NAMES), 0, 80);
        memcpy(GPTR(st + ST_DRIVER_NAMES), name, sizeof name);
        MEM32(st + ST_DRIVERS) = 1;
        MEM8(st + ST_ENUMERATED) = 1;
    }
    if (driver) { MEM32(driver) = 0; MEM32(driver + 4) = 0; }
    MEM32(st + ST_HW2D) = 0;
    MEM32(st + ST_HW3D) = 0;
    MEM32(st + ST_HW_MAX) = 16;
    in_rate = MEM32(st + ST_RATE) ? MEM32(st + ST_RATE) : ARG(0);
    out_rate = void_audio_open(8000u, 192000u);
    resampler_setup(in_rate, out_rate);
    void_audio_log("[fmod] native output init: FMOD mixes at %u Hz, the device takes %u Hz%s", in_rate, out_rate,
                   in_rate == out_rate ? "" : " (32-tap sinc)");
    CDECL_RETURN(1);
}

static void driver_close(void)
{
    atomic_store(&primary_started, 0);
    void_audio_close();
    /* FSOUND_Init closes first: only a real session is worth a line. */
    if (blocks_mixed) void_audio_log("[fmod] native output closed after %llu blocks", (unsigned long long)blocks_mixed);
    blocks_mixed = 0;
    CDECL_RETURN(0);
}

/* The primary mixer sample: interleaved PCM in guest memory. */
static uint32_t sample_bytes(uint32_t sample)
{
    uint32_t mode = MEM32(sample + SAMPLE_MODE), bytes = MEM32(sample + SAMPLE_LENGTH);
    if (mode & 0x10u) bytes *= 2u;
    if (mode & 0x40u) bytes *= 2u;
    return bytes;
}

static void sample_alloc(void)
{
    uint32_t sample = ARG(0), bytes = sample_bytes(sample);
    uint32_t data = bytes && bytes < 0x01000000u ? void_galloc(bytes) : 0u;
    if (data) memset(GPTR(data), 0, bytes);
    else MEM32(0x11065C18u) = 12;                 /* FMOD_ERR_MEMORY */
    MEM32(sample + SAMPLE_DATA) = data;
    CDECL_RETURN(data != 0);
}

static void sample_free(void)
{
    uint32_t sample = ARG(0), data = MEM32(sample + SAMPLE_DATA);
    if (data) void_gfree(data);
    MEM32(sample + SAMPLE_DATA) = 0;
    CDECL_RETURN(0);
}

/* lock(sample, offset, bytes, &p1, &p2, &n1, &n2): WINMM's, wrapping at the end. */
static void sample_lock(void)
{
    uint32_t sample = ARG(0), offset = ARG(1), bytes = ARG(2), size = sample_bytes(sample);
    uint32_t data = MEM32(sample + SAMPLE_DATA);
    if (!size || !data) {
        MEM32(ARG(3)) = MEM32(ARG(4)) = MEM32(ARG(5)) = MEM32(ARG(6)) = 0;
        CDECL_RETURN(0);
        return;
    }
    uint32_t at = offset % size;
    MEM32(ARG(3)) = data + at;
    if (at + bytes <= size) { MEM32(ARG(4)) = 0; MEM32(ARG(5)) = bytes; MEM32(ARG(6)) = 0; }
    else { MEM32(ARG(4)) = data; MEM32(ARG(5)) = size - at; MEM32(ARG(6)) = bytes + at - size; }
    CDECL_RETURN(1);
}

static uint32_t thunk_sample_alloc, thunk_sample_free, thunk_sample_lock;
static uint32_t thunk_channel_start, thunk_channel_stop, thunk_channel_position;

static void driver_sample_init(void)
{
    uint32_t sample = ARG(0);
    MEM32(sample + SAMPLE_ALLOC) = thunk_sample_alloc;
    MEM32(sample + SAMPLE_FREE) = thunk_sample_free;
    MEM32(sample + SAMPLE_LOCK) = thunk_sample_lock;
    MEM32(sample + SAMPLE_UNLOCK) = FMOD_RETURN_ONE;
    CDECL_RETURN(sample);
}

/* The primary channel: start(dsp, channel, sample), stop(channel), position(channel). */
static void channel_start(void)
{
    atomic_store(&primary_started, 1);
    void_audio_wake();
    CDECL_RETURN(1);
}

static void channel_stop(void)
{
    atomic_store(&primary_started, 0);
    void_audio_producer_stopped();
    void_audio_wake();
    CDECL_RETURN(1);
}

/* The next block FMOD will mix, as the original loop read the play cursor. */
static void channel_position(void)
{
    uint32_t st = state(), mixer = MEM32(st + ST_MIXER);
    CDECL_RETURN(mixer ? MEM32(mixer + MIX_INDEX) * MEM32(st + ST_BLOCK) : 0u);
}

static void driver_channel_init(void)
{
    uint32_t channel = ARG(0);
    MEM32(channel + CHANNEL_SET) = FMOD_CHANNEL_SAMPLE;
    MEM32(channel + CHANNEL_START) = thunk_channel_start;
    MEM32(channel + CHANNEL_STOP) = thunk_channel_stop;
    MEM32(channel + CHANNEL_POSITION) = thunk_channel_position;
    CDECL_RETURN(channel);
}

static void driver_output_handle(void)
{
    CDECL_RETURN(void_video_sound_device());
}

/* ------------------------------------------------------------ install */
static int wanted(int *low_latency, int *urgent)
{
    char value[92] = "", urgency[92] = "";
#ifdef __ANDROID__
    __system_property_get("debug.homm5.audio", value);
    __system_property_get("debug.homm5.audio_urgent", urgency);
#endif
    *low_latency = !strcmp(value, "lowlatency");
    *urgent = strcmp(urgency, "0") != 0;
    if (!strcmp(value, "dsound")) return 0;
    const char *dir = void_data_dir();
    if (dir && *dir) {
        char path[1200];
        snprintf(path, sizeof path, "%s/audio-dsound", dir);
        if (!access(path, F_OK)) return 0;
        snprintf(path, sizeof path, "%s/fmod-resampler-scalar", dir);
        rs_scalar = !access(path, F_OK);
    }
    return 1;
}

static int description_matches(void)
{
    if (MEM32(FMOD_DSOUND_DRIVER + 8) != 1u || MEM32(FMOD_NOSOUND_DRIVER + 8) != 1u) return 0;
    for (uint32_t i = 0; i < 19u; ++i)
        if (MEM32(FMOD_DSOUND_DRIVER + 12u + 4u * i) != dsound_entries[i] ||
            MEM32(FMOD_NOSOUND_DRIVER + 12u + 4u * i) != nosound_entries[i]) return 0;
    return 1;
}

static void install(void)
{
    int low = 0, urgent = 1;
    uint32_t st = state();
    if (!wanted(&low, &urgent)) {
        void_log("[fmod] DirectSound output kept (debug.homm5.audio=dsound or audio-dsound)");
        return;
    }
    if (!st || !void_vm_readable(st, 0x1600) || MEM8(st + ST_INITIALISED)) {
        void_log("[fmod] native output not installed: FSOUND state %08X not ready", st);
        return;
    }
    if (!description_matches()) {
        void_log("[fmod] native output not installed: the driver descriptions are not FMOD 3.75's");
        return;
    }
    void_audio_configure(low, urgent);
    thunk_sample_alloc = void_thunk(sample_alloc, "fmod native sample alloc");
    thunk_sample_free = void_thunk(sample_free, "fmod native sample free");
    thunk_sample_lock = void_thunk(sample_lock, "fmod native sample lock");
    thunk_channel_start = void_thunk(channel_start, "fmod native channel start");
    thunk_channel_stop = void_thunk(channel_stop, "fmod native channel stop");
    thunk_channel_position = void_thunk(channel_position, "fmod native channel position");
    const uint32_t entries[19] = {
        void_thunk(driver_enumerate, "fmod native enumerate"), void_thunk(driver_init, "fmod native init"),
        void_thunk(driver_close, "fmod native close"), void_thunk(driver_sample_init, "fmod native sample init"),
        void_thunk(driver_channel_init, "fmod native channel init"), FMOD_NULLSUB,
        void_thunk(driver_output_handle, "fmod native output handle"), FMOD_NULLSUB,
        FMOD_NOSOUND_UPDATE, FMOD_RETURN_ONE, FMOD_REVERB_SET, FMOD_REVERB_GET,
        FMOD_RECORD_ENUM, FMOD_RECORD_FAIL, FMOD_RECORD_FAIL, FMOD_RETURN_ONE, FMOD_RETURN_MINUS1,
        FMOD_RECORD_LOCK, FMOD_RETURN_ONE,
    };
    MEM32(FMOD_DSOUND_DRIVER + 0) = 0;           /* no hardware 2D voices */
    MEM32(FMOD_DSOUND_DRIVER + 4) = 0;           /* no hardware 3D voices */
    MEM32(FMOD_DSOUND_DRIVER + 8) = 1;           /* FMOD starts its mixer thread (mixer_thread's body) */
    for (uint32_t i = 0; i < 19u; ++i) MEM32(FMOD_DSOUND_DRIVER + 12u + 4u * i) = entries[i];
    atomic_store(&native, 1);
    void_log("[fmod] native output installed in FMOD's DirectSound slot (%s first, urgency %s); DirectSound is not used",
             low ? "low latency" : "normal output", urgent ? "on" : "off");
}

/* _FSOUND_SetOutput@4: the game's first call into FMOD's output. */
static void set_output_hook(void)
{
    if (!decided) {
        decided = 1;
        install();
    }
    original_set_output();
}

int void_fmod_output_native(void)
{
    return atomic_load(&native);
}

void void_pin_renewal_lazy(int on);      /* threads.c */

void void_fmod_output_init(void)
{
    /* Renew guest threads' core pins lazily (threads.c). */
    void_pin_renewal_lazy(1);
    if (original_set_output) return;
    void_fn set_output = void_dispatch_find(FMOD_SET_OUTPUT), thread = void_dispatch_find(FMOD_MIXER_THREAD);
    if (!set_output || !thread) return;
    original_set_output = set_output;
    original_mixer_thread = thread;
    void_dispatch_add(FMOD_SET_OUTPUT, set_output_hook);
    void_dispatch_add(FMOD_MIXER_THREAD, mixer_thread);
}
