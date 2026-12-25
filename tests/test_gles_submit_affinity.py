"""Run the submit worker's production affinity renewal and spin decision."""
import unittest

from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe


HARNESS = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
typedef unsigned cpu_set_t;
#define CPU_SETSIZE 8
#define CPU_ZERO(p) (*(p) = 0)
#define CPU_ISSET(i,p) (*(p) & (1u << (i)))
static int cpu_count(const cpu_set_t *p) {
    unsigned bits = *p; int count = 0;
    while (bits) { count += bits & 1u; bits >>= 1; }
    return count;
}
#define CPU_COUNT cpu_count
#define CLOCK_MONOTONIC_COARSE 6
#define memory_order_release 1
#define memory_order_acquire 2
#define atomic_store_explicit(p,v,order) (*(p) = (v))
#define atomic_load_explicit(p,order) (*(p))
static cpu_set_t h5q_worker_cpus;
static int h5q_worker_cpus_ready;
static uint64_t h5q_worker_pin_epoch, h5q_worker_pin_next;
static unsigned h5q_worker_pin_failures;
static uint64_t h5q_yield_cached_at;
static int h5q_yield_cached;
static uint64_t lifecycle, coarse_ns;
static unsigned set_calls, get_calls, logs;
static int worker, set_failure, worker_get_error, game_get_error;
static cpu_set_t applied_mask, allowed, game_cpus, reported;
static int override_report;
static uint64_t void_audio_pause_state(void) { return lifecycle; }
static int clock_gettime(int clock, struct timespec *ts) {
    assert(clock == CLOCK_MONOTONIC_COARSE);
    ts->tv_sec = (time_t)(coarse_ns / 1000000000ull);
    ts->tv_nsec = (long)(coarse_ns % 1000000000ull);
    return 0;
}
static int sched_setaffinity(int tid, size_t size, const cpu_set_t *mask) {
    assert(worker && tid == 0 && size == sizeof *mask);
    ++set_calls;
    if (set_failure || !(*mask & allowed)) { errno = set_failure ? set_failure : EINVAL; return -1; }
    applied_mask = *mask & allowed;
    return 0;
}
static int sched_getaffinity(int tid, size_t size, cpu_set_t *mask) {
    assert(tid == 0 && size == sizeof *mask);
    ++get_calls;
    int error = worker ? worker_get_error : game_get_error;
    if (error) { errno = error; return -1; }
    *mask = worker ? (override_report ? reported : applied_mask) : game_cpus;
    return 0;
}
static void log_message(const char *format, ...) { (void)format; ++logs; }
#define LOGGL log_message
#include "affinity.h"
static int budget(void) {
    worker = 0;
    int result = h5q_yield_budget();
    worker = 1;
    return result;
}
static void reset(cpu_set_t target) {
    lifecycle = 0; coarse_ns = 1000000000ull;
    applied_mask = allowed = 0xff; game_cpus = 0x80; reported = 0;
    set_calls = get_calls = logs = 0;
    set_failure = worker_get_error = game_get_error = override_report = 0;
    worker = 1;
    h5q_affinity_reset();
    assert(!budget());
    h5q_worker_cpus = target;
}
/* CHECKS */
'''


class GLESSubmitAffinityTest(unittest.TestCase):
    def probe(self, name, checks):
        source = (ROOT / "android/render/h5r_gles_submit.h").read_text(encoding="utf-8")
        policy = "\n".join(function(source, signature) for signature in (
            "static void h5q_affinity_reset(", "static void h5q_reassert_worker(",
            "static int h5q_yield_budget("))
        compile_probe("gles_submit_affinity_" + name, HARNESS.replace("/* CHECKS */", checks),
                      {"affinity.h": policy})

    def test_lifecycle_and_periodic_checks_restore_the_immutable_target(self):
        self.probe("lifecycle", r'''
int main(void) {
    reset(0x40);
    h5q_reassert_worker();
    assert(set_calls == 1 && get_calls == 1 && applied_mask == 0x40 && h5q_worker_cpus_ready);
    for (unsigned i = 0; i < 1000; ++i) {
        coarse_ns += 10000ull;
        h5q_reassert_worker();
    }
    assert(set_calls == 1 && get_calls == 1); /* No affinity syscalls within the freshness window. */
    applied_mask = 0xff; lifecycle = 3; /* Paused epoch: Android widened the worker's affinity. */
    h5q_reassert_worker();
    assert(set_calls == 2 && applied_mask == 0x40 && h5q_worker_cpus_ready);
    applied_mask = 0xff; lifecycle = 4; /* Resume must retry immediately, not after one second. */
    h5q_reassert_worker();
    assert(set_calls == 3 && applied_mask == 0x40 && h5q_worker_cpus_ready);
    coarse_ns += 999999999ull;
    h5q_reassert_worker();
    assert(set_calls == 3);
    applied_mask = 0xff;
    coarse_ns++;
    h5q_reassert_worker();
    assert(set_calls == 4 && applied_mask == 0x40 && h5q_worker_cpus_ready);
    assert(h5q_worker_cpus == 0x40 && !logs);
    assert(budget() == 200);
    return 0;
}
''')

    def test_rejected_unknown_and_narrowed_actual_masks(self):
        self.probe("verification", r'''
int main(void) {
    reset(0x40);
    set_failure = EPERM;
    h5q_reassert_worker();
    assert(!h5q_worker_cpus_ready && applied_mask == 0xff && h5q_worker_cpus == 0x40);
    unsigned queries = get_calls;
    assert(!budget() && get_calls == queries); /* Unknown placement never busy-spins. */
    set_failure = 0; worker_get_error = EIO; lifecycle += 2;
    h5q_reassert_worker();
    assert(!h5q_worker_cpus_ready && !budget());
    worker_get_error = 0; override_report = 1; reported = 0x80; lifecycle += 2;
    h5q_reassert_worker();
    assert(!h5q_worker_cpus_ready && !budget()); /* Do not publish the requested mask as applied. */
    reported = 0; lifecycle += 2;
    h5q_reassert_worker();
    assert(!h5q_worker_cpus_ready && !budget());
    reset(0xc0); allowed = 0x80;
    h5q_reassert_worker();
    assert(h5q_worker_cpus_ready && applied_mask == 0x80 && h5q_worker_cpus == 0xc0);
    game_cpus = 0x40;
    assert(!budget()); /* The immutable target conservatively includes this shared CPU. */
    coarse_ns++; game_cpus = 1;
    assert(budget() == 200);
    coarse_ns++; game_get_error = EIO;
    assert(!budget());
    return 0;
}
''')

    def test_failures_retry_without_reusing_a_previous_worker_cache(self):
        self.probe("retry_restart", r'''
int main(void) {
    reset(0x40); set_failure = EPERM;
    h5q_reassert_worker();
    for (unsigned i = 0; i < 100; ++i) h5q_reassert_worker();
    assert(set_calls == 1 && !h5q_worker_cpus_ready);
    coarse_ns += 1000000000ull;
    h5q_reassert_worker();
    assert(set_calls == 2 && !h5q_worker_cpus_ready);
    set_failure = 0; lifecycle += 2;
    h5q_reassert_worker();
    assert(set_calls == 3 && h5q_worker_cpus_ready && budget() == 200);
    h5q_affinity_reset(); /* Joined worker, then a restart within the same coarse clock tick. */
    assert(!h5q_worker_cpus_ready && !h5q_worker_cpus && !h5q_yield_cached_at && !h5q_yield_cached);
    assert(h5q_worker_pin_epoch == UINT64_MAX && !h5q_worker_pin_next && !h5q_worker_pin_failures);
    assert(!budget());
    h5q_worker_cpus = 0x80;
    h5q_reassert_worker();
    assert(h5q_worker_cpus_ready && applied_mask == 0x80 && !budget()); /* Old independent-CPU result is gone. */
    reset(0x40); set_failure = EPERM;
    for (unsigned i = 0; i < 20; ++i) { lifecycle += 2; h5q_reassert_worker(); }
    assert(set_calls == 20 && logs == 8 && !h5q_worker_cpus_ready);
    reset(0); h5q_reassert_worker();
    assert(!set_calls && !h5q_worker_cpus_ready && !budget());
    return 0;
}
''')

    def test_checks_run_at_wake_and_swap_boundaries(self):
        source = (ROOT / "android/render/h5r_gles_submit.h").read_text(encoding="utf-8")
        worker = function(source, "static void *h5q_worker(")
        self.assertEqual(worker.count("h5q_reassert_worker();"), 3)  # Startup and either idle-wake path.
        self.assertIn("if (h5q_event_idle_worker(done)) { h5q_reassert_worker(); continue; }", worker)
        self.assertIn("if (quit) break;\n            h5q_reassert_worker();", worker)
        swap = function(source, "static void h5q_run_eglSwapBuffers(")
        self.assertLess(swap.index("h5q_reassert_worker();"), swap.index("p->result = eglSwapBuffers("))
        record = worker[worker.index("h5q_record *r ="):]
        self.assertNotIn("h5q_reassert_worker", record)
        self.assertNotIn("h5q_reassert_worker", function(source, "static void *h5q_begin("))
        start = function(source, "static int h5q_start(")
        stop = function(source, "static void h5q_stop(")
        self.assertLess(start.index("h5q_affinity_reset();"), start.index("pthread_create("))
        self.assertLess(stop.index("pthread_join("), stop.index("h5q_affinity_reset();"))


if __name__ == "__main__":
    unittest.main()
