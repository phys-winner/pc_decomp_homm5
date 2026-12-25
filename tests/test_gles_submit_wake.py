"""The queue between the game and the submit thread (h5r_gles_submit.h, h5r_gles_event_wait.h) with real threads on an ARM64
device (HOMM5_SERIAL): a sleeping worker is woken for a batch of commands and at once by everything that waits for it or
flushes; no command is lost or reordered; a wait for an event ends with its signal, not with the deadline."""
import unittest
from test_static_tls import ROOT
from android_probe import DeviceProbe, compile_probe, require_serial

PROBE = r'''
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#define CHECK(x) do { if (!(x)) { printf("CHECK %s line %d\n", #x, __LINE__); fflush(stdout); _exit(3); } } while (0)
#define LOGGL(...) ((void)0)
#define void_log(...) ((void)0)
static int h5r_split_on;
static cpu_set_t h5r_split_worker, h5r_split_game;
static void gles_pin_submit(void *mask) { (void)mask; }
static void gles_split_submit(cpu_set_t *mask) { (void)mask; }
static void void_guest_affinity_changed(void) {}
static int owned = 1;
int void_machine_is_owned(void) { return owned; }
static void void_blocking_begin(void) { CHECK(owned); owned = 0; }
static void void_blocking_end(void) { owned = 1; }
static uint64_t void_audio_pause_state(void) { return 2; }
static _Atomic unsigned worker_wakes;
static pthread_cond_t *worker_condition;
static int counted_broadcast(pthread_cond_t *c) { if (c == worker_condition) ++worker_wakes; return pthread_cond_broadcast(c); }
#define pthread_cond_broadcast counted_broadcast
#define H5Q_BACKEND_ONLY
#include "h5r_gles_submit.h"
#include "h5r_gles_event_wait.h"

static uint32_t expected;
static _Atomic uint32_t executed;
typedef struct { uint32_t number, extra; } numbered;
static void run_numbered(void *data) { numbered *p = data; CHECK(p->number == expected); ++expected; atomic_store(&executed, expected); }
static uint32_t sent;
static void send_one(uint32_t extra, int reply)
{
    numbered *p = h5q_begin(run_numbered, sizeof *p + extra);
    p->number = sent++; p->extra = extra; h5q_end(p, reply);
    if (reply) CHECK(atomic_load(&executed) == sent);
}
static void spin(uint64_t ns) { uint64_t end = h5q_now_ns() + ns; while (h5q_now_ns() < end) {} }
static int all_done(uint64_t ns) { uint64_t end = h5q_now_ns() + ns; while (h5q_now_ns() < end) if (atomic_load(&executed) == sent) return 1; return atomic_load(&executed) == sent; }
static void begin(int batch) { h5q_batch = batch; expected = 0; sent = 0; atomic_store(&executed, 0); atomic_store(&worker_wakes, 0); worker_condition = &h5q_to_worker; CHECK(h5q_start()); usleep(3000); }

static _Atomic uint64_t completed, failed, armed, refused;
static void run_signal(void *data) { (void)data; usleep(3000); atomic_store(&completed, 7); h5q_event_signal(); }
static uint32_t state = 1;
static uint32_t rnd(void) { state ^= state << 13; state ^= state >> 17; state ^= state << 5; return state; }

int main(void)
{
    unsigned wakes[2];
    for (int batch = 0; batch < 2; ++batch) {
        begin(batch);
        for (int i = 0; i < 9600; ++i) { send_one(0, 0); spin(4000); }        /* a producer slower than the worker, a frame at a time */
        h5q_publish(); CHECK(all_done(1000000000)); wakes[batch] = worker_wakes; h5q_stop();
    }
    printf("wakes for 9600 commands: %u, in batches %u\n", wakes[0], wakes[1]);
    CHECK(wakes[0] > 100); CHECK(wakes[1] >= 4); CHECK(wakes[1] <= 9600 / H5Q_BATCH + 4);   /* fewer on a phone where the worker stays awake longer */

    begin(1);                                                                 /* a held batch goes with a flush, a reply, by its size */
    for (int i = 0; i < 200; ++i) send_one(0, 0);
    usleep(20000); CHECK(atomic_load(&executed) == 0); CHECK(!worker_wakes);
    h5q_publish(); CHECK(all_done(1000000000)); usleep(3000);
    for (int i = 0; i < 100; ++i) send_one(0, 0);
    send_one(0, 1); usleep(3000);
    unsigned before = worker_wakes;
    for (int i = 0; i < 144; ++i) send_one(2000, 0);
    CHECK(worker_wakes == before + 1); CHECK(all_done(1000000000) || atomic_load(&executed) >= sent - 48);
    h5q_publish(); CHECK(all_done(1000000000)); h5q_stop();
    CHECK(expected == sent);                                                  /* a stop runs what is queued */

    for (int batch = 0; batch < 2; ++batch) {                                 /* random work, sizes (the ring wraps), replies, pauses */
        begin(batch);
        for (int i = 0; i < 300000; ++i) {
            uint32_t r = rnd();
            send_one(r % 97 == 0 ? rnd() % 200000 : r % 5 * 16, r % 1009 == 0);
            if (r % 211 == 0) h5q_publish();
            if (r % 503 == 0) spin(rnd() % 60000);
        }
        h5q_publish(); CHECK(all_done(2000000000)); h5q_stop(); CHECK(expected == sent);
    }

    begin(1);                                                                 /* the signal ends the wait, the deadline is 8 ms */
    atomic_store(&completed, 0);
    void *p = h5q_begin(run_signal, 0); h5q_end(p, 0); h5q_publish();
    uint64_t t0 = h5q_now_ns(); h5q_event_wait_status(&completed, &failed, &armed, &refused, 7); uint64_t dt = h5q_now_ns() - t0;
    CHECK(atomic_load(&completed) == 7); CHECK(dt > 1500000 && dt < 7500000);
    t0 = h5q_now_ns(); h5q_event_wait_status(&completed, &failed, &armed, &refused, 9); dt = h5q_now_ns() - t0;
    CHECK(dt >= 7900000 && dt < 40000000);
    CHECK(h5q_event_idle_timeout(0) == 500000); h5q_event_waiting = 1; CHECK(h5q_event_idle_timeout(0) == 8000000); CHECK(h5q_event_idle_timeout(1) == 500000);
    h5q_batch = 0; CHECK(h5q_event_idle_timeout(0) == 500000); h5q_event_waiting = 0;
    t0 = h5q_now_ns(); h5q_event_wait_status(&completed, &failed, &armed, &refused, 9); dt = h5q_now_ns() - t0;
    CHECK(dt >= 900000 && dt < 7900000);
    h5q_stop();
    printf("PASS\n");
    return 0;
}
'''


class SubmitWakeTest(unittest.TestCase):
    def test_real_threads(self):
        require_serial()
        out = ROOT / "build/tests/gles-submit-wake"
        out.mkdir(parents=True, exist_ok=True)
        (out / "probe.c").write_text(PROBE, encoding="utf-8")
        built = compile_probe(out / "probe.c", out / "probe", ("-O2", "-Wno-unused-function", "-Wno-unused-variable", "-Wno-unused-parameter",
                                                                "-I", str(ROOT / "android/render")))
        self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
        with DeviceProbe(out / "probe") as device:
            result = device.run(timeout=60)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("PASS", result.stdout)
        print(result.stdout.splitlines()[0])


if __name__ == "__main__":
    unittest.main()
