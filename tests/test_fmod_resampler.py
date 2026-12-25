"""The vector form of fmod_output.c's resampler against its plain loop, on an ARM64 device (HOMM5_SERIAL).

Both add the same 32 products in a different order, so a 16-bit sample may round to the neighbour; the number of frames is the same."""
from pathlib import Path
import unittest

from android_probe import DeviceProbe, compile_probe, require_serial

ROOT = Path(__file__).resolve().parents[1]
WORK = ROOT / "build/tests/fmod_resampler"
PROBE = r'''
#include <arm_neon.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
/* RESAMPLER */
static int16_t in[1024 * 2], out[2][4096 * 2], sound[2][400000 * 2];
static uint32_t seed = 12345;
static int noise(int range) { seed = seed * 1664525u + 1013904223u; return (int)(seed >> 8) % (2 * range + 1) - range; }
static void block(int kind, uint32_t at, uint32_t frames) {
    for (uint32_t i = 0; i < frames; ++i) {
        double t = (at + i) / 44100.0;
        int l = 0, r = 0;
        if (kind == 0) { l = (int)(9000 * sin(2765 * t) + 7000 * sin(27000 * t)) + noise(300); r = (int)(12000 * sin(9001 * t)) + noise(40); }
        if (kind == 1) { l = noise(32767); r = noise(32767); }
        if (kind == 2) { l = (at + i) / 40 % 2 ? 32767 : -32768; r = -l - 1; }           /* overshoot: both clip */
        if (kind == 3) { l = i == 7 ? 32767 : 0; r = noise(1); }
        in[2 * i] = (int16_t)l; in[2 * i + 1] = (int16_t)r;
    }
}
static double now(void) { struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
int main(void) {
    static const uint32_t rates[][2] = {{44100, 48000}, {22050, 48000}, {48000, 44100}};
    double spent[2] = {0, 0};
    for (unsigned q = 0; q < 3; ++q) for (int kind = 0; kind < 4; ++kind) {
        uint32_t total[2] = {0, 0};
        for (rs_scalar = 0; rs_scalar < 2; ++rs_scalar) {
            resampler_setup(rates[q][0], rates[q][1]);
            seed = 99u + (uint32_t)kind;
            uint32_t at = 0;
            for (unsigned b = 0; b < 160; ++b) {
                uint32_t frames = b % 7 == 3 ? 1u + b : 1024u;
                block(kind, at, frames);
                at += frames;
                double t = now();
                uint32_t n = resample_block(in, frames, 2, out[rs_scalar], 4096);
                spent[rs_scalar] += now() - t;
                memcpy(sound[rs_scalar] + 2 * total[rs_scalar], out[rs_scalar], n * 4u);
                total[rs_scalar] += n;
            }
        }
        uint32_t apart = 0, clipped = 0;
        int worst = 0, peak = 0;
        for (uint32_t i = 0; i < 2 * total[0]; ++i) {
            int d = abs(sound[0][i] - sound[1][i]), v = abs(sound[1][i]);
            worst = d > worst ? d : worst; apart += d != 0; peak = v > peak ? v : peak; clipped += v >= 32767;
        }
        printf("%u -> %u kind %d: %u frames, %u samples apart, worst %d, peak %d, at the limit %u\n", rates[q][0], rates[q][1], kind, total[0], apart, worst, peak, clipped);
        if (total[0] != total[1] || worst > 1 || apart * 50u > total[0] || (kind != 3 && peak < 12000) || (kind == 2 && !clipped)) { puts("FAIL"); return 1; }
    }
    printf("plain %.1f ms, vector %.1f ms\n", spent[1], spent[0]);
    puts("PASS");
    return 0;
}
'''


def resampler():
    text = (ROOT / "android/host/fmod_output.c").read_text(encoding="utf-8")
    return text[text.index("#define RS_TAPS"):text.index("/* ------------------------------------------------------------ CPU meter */")]


class FmodResampler(unittest.TestCase):
    def probe(self, name, body):
        WORK.mkdir(parents=True, exist_ok=True)
        source = WORK / (name + ".c")
        source.write_text(PROBE.replace("/* RESAMPLER */", body), encoding="utf-8")
        built = compile_probe(source, WORK / name, ("-O2", "-lm"))
        self.assertEqual(built.returncode, 0, built.stderr)
        with DeviceProbe(WORK / name) as device:
            return device.run(timeout=60)

    def test_vector_matches_plain(self):
        require_serial()
        result = self.probe("probe", resampler())
        print(result.stdout)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("PASS", result.stdout)

    def test_a_lost_tap_is_noticed(self):
        require_serial()
        broken = resampler().replace("k < RS_TAPS; k += 8u", "k < RS_TAPS - 8u; k += 8u")
        self.assertNotEqual(broken, resampler())
        result = self.probe("broken", broken)
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn("FAIL", result.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
