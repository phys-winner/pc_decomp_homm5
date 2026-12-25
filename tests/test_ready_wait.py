"""Ready waits must not hand the guest machine over. The body under test is extracted from android/host/threads.c."""
import unittest

from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe


HARNESS = r'''
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum {
    VOID_OBJ_NONE, VOID_OBJ_FILE, VOID_OBJ_EVENT, VOID_OBJ_MUTEX, VOID_OBJ_SEMAPHORE,
    VOID_OBJ_THREAD, VOID_OBJ_MAPPING, VOID_OBJ_FIND, VOID_OBJ_PROCESS, VOID_OBJ_TIMER
};
typedef struct void_object {
    int kind, signaled, manual_reset, count, max_count, recursion;
    uint32_t owner;
} void_object;
#define WAIT_OBJECT_0_ 0u
#define WAIT_TIMEOUT_ 0x102u
#define INFINITE_ 0xFFFFFFFFu
#define ERROR_INVALID_HANDLE_ 6u
#ifndef CLOCK_REALTIME
#define CLOCK_REALTIME 0
#endif

typedef struct { CRITICAL_SECTION cs; INIT_ONCE once; } pthread_mutex_t;
typedef struct { CONDITION_VARIABLE cv; INIT_ONCE once; } pthread_cond_t;
#define PTHREAD_MUTEX_INITIALIZER { {0}, INIT_ONCE_STATIC_INIT }
#define PTHREAD_COND_INITIALIZER { {0}, INIT_ONCE_STATIC_INIT }

static BOOL CALLBACK init_mutex(PINIT_ONCE once, PVOID param, PVOID *context) {
    (void)once; (void)context; InitializeCriticalSection((LPCRITICAL_SECTION)param); return TRUE;
}
static BOOL CALLBACK init_cond(PINIT_ONCE once, PVOID param, PVOID *context) {
    (void)once; (void)context; InitializeConditionVariable((PCONDITION_VARIABLE)param); return TRUE;
}
static __declspec(thread) int lock_depth;
static __declspec(thread) int outside;
static DWORD checker_tid;
static volatile long handovers, cond_entries, held_begins;
static volatile long spurious_left, etimeout_left, entered_cond;
static volatile long pulse_tid, pulse_active;
static HANDLE pulse_go, pulse_window, pulse_consumed;
static void_object *pulse_handle;
static void (*on_etimeout)(void);
static __declspec(thread) uint32_t guest_regs[16];
static __declspec(thread) uint32_t saved_regs[16];

static void ensure_mutex(pthread_mutex_t *m) { InitOnceExecuteOnce(&m->once, init_mutex, &m->cs, NULL); }
static void ensure_cond(pthread_cond_t *c) { InitOnceExecuteOnce(&c->once, init_cond, &c->cv, NULL); }
int pthread_mutex_lock(pthread_mutex_t *m) { ensure_mutex(m); EnterCriticalSection(&m->cs); lock_depth++; return 0; }
int pthread_mutex_unlock(pthread_mutex_t *m) {
    assert(lock_depth > 0);
    if (lock_depth == 1) outside = 1;
    lock_depth--;
    LeaveCriticalSection(&m->cs);
    return 0;
}
int pthread_cond_broadcast(pthread_cond_t *c) { ensure_cond(c); WakeAllConditionVariable(&c->cv); return 0; }
int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m) {
    if (spurious_left) { InterlockedDecrement(&spurious_left); return 0; }
    ensure_cond(c); ensure_mutex(m);
    InterlockedIncrement(&cond_entries);
    InterlockedIncrement(&entered_cond);
    assert(lock_depth == 1);
    lock_depth--;
    BOOL ok = SleepConditionVariableCS(&c->cv, &m->cs, INFINITE);
    lock_depth++;
    assert(ok);
    return 0;
}
int pthread_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *deadline) {
    (void)deadline;
    if (spurious_left) { InterlockedDecrement(&spurious_left); return 0; }
    if (etimeout_left) {
        InterlockedDecrement(&etimeout_left);
        InterlockedIncrement(&cond_entries);
        if (on_etimeout) on_etimeout();
        return ETIMEDOUT;
    }
    return pthread_cond_wait(c, m);
}
int clock_gettime(int clock_id, struct timespec *ts) {
    (void)clock_id; ts->tv_sec = 1700000000; ts->tv_nsec = 0; return 0;
}

typedef struct { uint32_t id; void_object **wait_objects; int wait_count; } void_thread;
enum { LOADER_NONE, LOADER_IDLE, LOADER_BUSY };
/* the resource loader: tests/test_loader_turn.py */
static void loader_state(void_thread *t, int state) { (void)t; (void)state; assert(lock_depth == 1); }
static void loader_signaled(const void_object *o) { (void)o; assert(lock_depth == 1); }
static __declspec(thread) void_thread self_thread;
static volatile long next_tid = 1;
void_thread *void_thread_self(void) {
    if (!self_thread.id) self_thread.id = (uint32_t)InterlockedIncrement(&next_tid);
    return &self_thread;
}
static uint32_t last_error;
void void_set_last_error(uint32_t error) { last_error = error; }
void_object *void_handle_get(uint32_t handle, int kind) {
    (void)kind;
    return handle == 1 ? pulse_handle : NULL;
}
int sched_yield(void) { SwitchToThread(); return 0; }
void void_blocking_begin(void) {
    /* A begin after this thread dropped wait_lock, and before cond_wait, is the rejected gap. */
    if (checker_tid && GetCurrentThreadId() == checker_tid && outside && lock_depth == 0) {
        fputs("FAIL lock-order: wait_lock released before cond_wait\n", stderr);
        exit(2);
    }
    if (pulse_active && GetCurrentThreadId() == (DWORD)pulse_tid) {
        SetEvent(pulse_window);
        assert(WaitForSingleObject(pulse_consumed, 5000) == WAIT_OBJECT_0);
    }
    if (lock_depth > 0) InterlockedIncrement(&held_begins);
    memcpy(saved_regs, guest_regs, sizeof saved_regs);
    for (int i = 0; i < 16; ++i) guest_regs[i] = 0xDEAD0000u + (uint32_t)i;
    InterlockedIncrement(&handovers);
}
void void_blocking_end(void) { memcpy(guest_regs, saved_regs, sizeof guest_regs); }

#include "wait_core.h"

static uint32_t wait_under_test(int count, void_object **objects, int wait_all, uint32_t timeout,
    void_wait_extra extra, void *extra_arg)
{
    outside = 0;
    return wait_core(count, objects, wait_all, timeout, extra, extra_arg);
}

static void stamp(void) { for (int i = 0; i < 16; ++i) guest_regs[i] = 0xA100u + (uint32_t)i; }
static void expect_regs(void) { for (int i = 0; i < 16; ++i) assert(guest_regs[i] == 0xA100u + (uint32_t)i); }
static void_object event_obj(int manual, int signaled) {
    void_object o; memset(&o, 0, sizeof o); o.kind = VOID_OBJ_EVENT; o.manual_reset = manual; o.signaled = signaled; return o;
}

static void_object live_auto, live_manual;
static volatile long live_ok;

static DWORD WINAPI live_auto_waiter(void *unused) {
    (void)unused;
    stamp();
    void_object *o = &live_auto;
    uint32_t result = wait_under_test(1, &o, 0, INFINITE_, NULL, NULL);
    if (result == WAIT_OBJECT_0_ && live_auto.signaled == 0) {
        int same = 1;
        for (int i = 0; i < 16; ++i) if (guest_regs[i] != 0xA100u + (uint32_t)i) same = 0;
        if (same) InterlockedIncrement(&live_ok);
    }
    return 0;
}
static DWORD WINAPI live_manual_waiter(void *unused) {
    (void)unused;
    void_object *o = &live_manual;
    uint32_t result = wait_under_test(1, &o, 0, INFINITE_, NULL, NULL);
    if (result == WAIT_OBJECT_0_ && live_manual.signaled == 1) InterlockedIncrement(&live_ok);
    return 0;
}
static void wait_entered(long target) {
    for (int i = 0; i < 1000000 && entered_cond < target; ++i) SwitchToThread();
    assert(entered_cond >= target);
}

static int extra_ready(void *arg) { return *(int *)arg; }
static void_object *race_object;
static void inject_race(void) { race_object->signaled = 1; }

static volatile uint32_t pulse_result;
static DWORD WINAPI pulse_waiter(void *unused) {
    (void)unused;
    void_object *o = pulse_handle;
    pulse_result = wait_under_test(1, &o, 0, INFINITE_, NULL, NULL);
    SetEvent(pulse_consumed);
    return 0;
}
static DWORD WINAPI pulse_sender(void *unused) {
    (void)unused;
    pulse_tid = (long)GetCurrentThreadId();
    if (WaitForSingleObject(pulse_go, 5000) != WAIT_OBJECT_0) return 1;
    return event_op(1, 2) == 1 ? 0 : 1;
}

int main(void) {
    checker_tid = GetCurrentThreadId();
    void_object auto_ready = event_obj(0, 1), manual_ready = event_obj(1, 1);
    void_object *one = &auto_ready;
    stamp();
    assert(wait_under_test(1, &one, 0, INFINITE_, NULL, NULL) == WAIT_OBJECT_0_);
    assert(auto_ready.signaled == 0);
    expect_regs();
    one = &manual_ready;
    assert(wait_under_test(1, &one, 0, 1, NULL, NULL) == WAIT_OBJECT_0_);
    assert(manual_ready.signaled == 1);

    void_object sem; memset(&sem, 0, sizeof sem); sem.kind = VOID_OBJ_SEMAPHORE; sem.count = 2; sem.max_count = 4;
    one = &sem;
    assert(wait_under_test(1, &one, 0, INFINITE_, NULL, NULL) == WAIT_OBJECT_0_);
    assert(sem.count == 1);

    uint32_t self = void_thread_self()->id;
    void_object mutex; memset(&mutex, 0, sizeof mutex); mutex.kind = VOID_OBJ_MUTEX; mutex.owner = self; mutex.recursion = 2;
    one = &mutex;
    assert(wait_under_test(1, &one, 0, INFINITE_, NULL, NULL) == WAIT_OBJECT_0_);
    assert(mutex.owner == self && mutex.recursion == 3);
    mutex.owner = self + 9; mutex.recursion = 1;
    long h0 = handovers;
    assert(wait_under_test(1, &one, 0, 0, NULL, NULL) == WAIT_TIMEOUT_);
    assert(mutex.owner == self + 9 && mutex.recursion == 1 && handovers == h0);

    void_object low = event_obj(0, 0), high = event_obj(0, 1);
    void_object *pair[2] = { &low, &high };
    assert(wait_under_test(2, pair, 0, INFINITE_, NULL, NULL) == WAIT_OBJECT_0_ + 1);
    assert(low.signaled == 0 && high.signaled == 0);
    low.signaled = 1; high.signaled = 0;
    long h1 = handovers;
    assert(wait_under_test(2, pair, 1, 0, NULL, NULL) == WAIT_TIMEOUT_);
    assert(low.signaled == 1 && high.signaled == 0 && handovers == h1);
    low.signaled = 1; high.signaled = 1;
    assert(wait_under_test(2, pair, 1, INFINITE_, NULL, NULL) == WAIT_OBJECT_0_);
    assert(low.signaled == 0 && high.signaled == 0);

    void_object quiet = event_obj(0, 0);
    one = &quiet;
    int extra = 1;
    assert(wait_under_test(1, &one, 0, INFINITE_, extra_ready, &extra) == WAIT_OBJECT_0_ + 1);
    assert(quiet.signaled == 0);
    extra = 0;
    long h2 = handovers;
    assert(wait_under_test(1, &one, 0, 0, extra_ready, &extra) == WAIT_TIMEOUT_);
    assert(handovers == h2);
    void_object plain = event_obj(1, 0);
    one = &plain;
    assert(wait_under_test(0, NULL, 0, 0, NULL, NULL) == WAIT_TIMEOUT_ && handovers == h2);

    long blocked = handovers;
    quiet = event_obj(0, 0);
    one = &quiet;
    etimeout_left = 1;
    stamp();
    assert(wait_under_test(1, &one, 0, 15, NULL, NULL) == WAIT_TIMEOUT_);
    assert(quiet.signaled == 0 && handovers == blocked + 1);
    expect_regs();

    race_object = &quiet; quiet.signaled = 0; quiet.manual_reset = 0;
    on_etimeout = inject_race; etimeout_left = 1;
    assert(wait_under_test(1, &one, 0, 15, NULL, NULL) == WAIT_OBJECT_0_);
    assert(quiet.signaled == 0);
    on_etimeout = NULL;

    quiet = event_obj(0, 0); one = &quiet;
    spurious_left = 1; etimeout_left = 1;
    long calls_before = cond_entries;
    assert(wait_under_test(1, &one, 0, 15, NULL, NULL) == WAIT_TIMEOUT_);
    assert(quiet.signaled == 0 && spurious_left == 0 && cond_entries == calls_before + 1);

    live_auto = event_obj(0, 0);
    entered_cond = 0;
    HANDLE worker = CreateThread(NULL, 0, live_auto_waiter, NULL, 0, NULL);
    assert(worker);
    wait_entered(1);
    test_broadcast(&live_auto, 1, 0);
    assert(WaitForSingleObject(worker, 5000) == WAIT_OBJECT_0);
    CloseHandle(worker);
    assert(live_ok == 1 && live_auto.signaled == 0);

    live_manual = event_obj(1, 0);
    live_ok = 0;
    long seen = entered_cond;
    HANDLE group[4];
    for (int i = 0; i < 4; ++i) {
        group[i] = CreateThread(NULL, 0, live_manual_waiter, NULL, 0, NULL);
        assert(group[i]);
    }
    wait_entered(seen + 4);
    test_broadcast(&live_manual, 1, 0);
    assert(WaitForMultipleObjects(4, group, TRUE, 5000) == WAIT_OBJECT_0);
    for (int i = 0; i < 4; ++i) CloseHandle(group[i]);
    assert(live_ok == 4 && live_manual.signaled == 1);

    void_object pulsed = event_obj(0, 0);
    pulse_handle = &pulsed;
    pulse_go = CreateEvent(NULL, FALSE, FALSE, NULL);
    pulse_window = CreateEvent(NULL, TRUE, FALSE, NULL);
    pulse_consumed = CreateEvent(NULL, TRUE, FALSE, NULL);
    assert(pulse_go && pulse_window && pulse_consumed);
    pulse_active = 1;
    HANDLE sender = CreateThread(NULL, 0, pulse_sender, NULL, 0, NULL);
    assert(sender);
    for (int i = 0; i < 1000000 && !pulse_tid; ++i) SwitchToThread();
    assert(pulse_tid);
    long at = entered_cond;
    HANDLE pulse_worker = CreateThread(NULL, 0, pulse_waiter, NULL, 0, NULL);
    assert(pulse_worker);
    wait_entered(at + 1);
    assert(SetEvent(pulse_go));
    assert(WaitForSingleObject(pulse_worker, 5000) == WAIT_OBJECT_0);
    assert(WaitForSingleObject(sender, 5000) == WAIT_OBJECT_0);
    CloseHandle(sender); CloseHandle(pulse_worker);
    assert(pulse_result == WAIT_OBJECT_0_ && pulsed.signaled == 0);
    assert(WaitForSingleObject(pulse_window, 0) == WAIT_OBJECT_0);
    pulse_active = 0;
    puts("PASS functional ready/manual/semaphore/mutex/any/all/extra/poll/block/timeout/race/spurious/pulse");
    fflush(stdout);

    long before = handovers;
    int avoided = 0;
    void_object samples[4];
    samples[0] = event_obj(0, 1);
    samples[1] = event_obj(1, 1);
    samples[2] = event_obj(0, 0); samples[2].kind = VOID_OBJ_SEMAPHORE; samples[2].count = 1;
    samples[3] = event_obj(0, 0); samples[3].kind = VOID_OBJ_MUTEX; samples[3].owner = void_thread_self()->id;
    for (int i = 0; i < 4; ++i) {
        long h = handovers;
        one = &samples[i];
        assert(wait_under_test(1, &one, 0, INFINITE_, NULL, NULL) == WAIT_OBJECT_0_);
        if (handovers == h) avoided++;
    }
    assert(avoided == 4 && handovers == before);
    printf("HOST immediate waits avoided handovers: %d\n", avoided);
    assert(held_begins > 0);
    puts("PASS immediate handover avoided");
    return 0;
}
'''


def slice_of(source):
    ready = function(source, "static int object_ready(")
    consume = function(source, "static void object_consume(")
    core = function(source, "static uint32_t wait_core(")
    pulse = function(source, "static uint32_t event_op(")
    header = (
        "static pthread_mutex_t wait_lock = PTHREAD_MUTEX_INITIALIZER;\n"
        "static pthread_cond_t wait_cond = PTHREAD_COND_INITIALIZER;\n"
        "typedef int (*void_wait_extra)(void *);\n"
        + ready + consume + core + pulse
        + "static void test_broadcast(void_object *o, int signaled, int count) {\n"
        "    pthread_mutex_lock(&wait_lock);\n"
        "    o->signaled = signaled; o->count = count;\n"
        "    pthread_cond_broadcast(&wait_cond);\n"
        "    pthread_mutex_unlock(&wait_lock);\n"
        "}\n"
    )
    return header


def arm_span(header):
    key = "if (!released) {"
    start = header.index(key)
    brace = header.index("{", start)
    depth = 0
    for index in range(brace, len(header)):
        depth += header[index] == "{"
        depth -= header[index] == "}"
        if depth == 0:
            return start, index + 1
    raise AssertionError("sleep arm not found")


def unconditional(header):
    start, end = arm_span(header)
    text = header[:start] + header[end:]
    old = "    int released = 0;\n"
    new = "    int released = timeout != 0;\n    if (released) void_blocking_begin();\n"
    assert old in text
    return text.replace(old, new, 1)


def unlocked_gap(header):
    start, end = arm_span(header)
    body = (
        "if (!released) {\n"
        "            pthread_mutex_unlock(&wait_lock);\n"
        "            void_blocking_begin();\n"
        "            released = 1;\n"
        "            pthread_mutex_lock(&wait_lock);\n"
        "            continue;\n"
        "        }"
    )
    return header[:start] + body + header[end:]


class ReadyWaitTest(unittest.TestCase):
    def test_release_only_when_sleeping(self):
        source = (ROOT / "android/host/threads.c").read_text(encoding="utf-8")
        core_c = (ROOT / "android/host/core.c").read_text(encoding="utf-8")
        begin = function(source, "void void_blocking_begin(")
        release = function(source, "static void machine_release(")
        self.assertNotIn("wait_lock", begin)
        self.assertNotIn("wait_lock", release)
        self.assertNotIn("wait_lock", function(source, "static void lock_owner_end("))
        self.assertNotIn("wait_lock", function(source, "static void slot_register("))
        self.assertNotIn("wait_lock", function(source, "static uint64_t now_ns("))
        self.assertNotIn("wait_lock", function(core_c, "void void_regs_save("))
        self.assertIn("void_regs_save(", begin)
        self.assertIn("machine_release()", begin)
        self.assertIn("pthread_mutex_lock(&mlock)", release)
        core = function(source, "static uint32_t wait_core(")
        self.assertIn("int released = 0;", core)
        self.assertNotIn("pthread_mutex_unlock(&wait_lock);\n            void_blocking_begin();", core)
        self.assertNotIn("first_wait", function(source, "WINAPI_EXPORT(K32, CreateThread, 6)"))
        self.assertNotIn("RELEASE_GAP", source)
        header = slice_of(source)
        compile_probe("ready_wait", HARNESS, {"wait_core.h": header})
        with self.assertRaises(AssertionError) as old:
            compile_probe("ready_wait_unconditional", HARNESS, {"wait_core.h": unconditional(header)})
        old_text = str(old.exception)
        self.assertIn("PASS functional", old_text)
        self.assertNotIn("PASS immediate handover avoided", old_text)
        with self.assertRaises(AssertionError) as gap:
            compile_probe("ready_wait_gap", HARNESS, {"wait_core.h": unlocked_gap(header)})
        gap_text = str(gap.exception)
        self.assertIn("FAIL lock-order: wait_lock released before cond_wait", gap_text)
        self.assertNotIn("PASS immediate handover avoided", gap_text)


if __name__ == "__main__":
    unittest.main()
