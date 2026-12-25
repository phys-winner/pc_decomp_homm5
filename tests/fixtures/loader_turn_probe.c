/* The real machine lock, wait and Sleep code of android/host/threads.c with several threads: a main loop that polls for a
 * resource, a loader that leaves the machine three times per resource, a sound thread. Filled in by test_loader_turn.py. */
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

#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); fflush(stdout); _Exit(1); } } while (0)
static int timed = 1;                              /* 0: ThreadSanitizer, only states and registers are checked */
#define CHECK_TIME(x) CHECK(!timed || (x))
enum { VOID_OBJ_NONE, VOID_OBJ_FILE, VOID_OBJ_EVENT, VOID_OBJ_MUTEX, VOID_OBJ_SEMAPHORE,
       VOID_OBJ_THREAD, VOID_OBJ_MAPPING, VOID_OBJ_FIND, VOID_OBJ_PROCESS, VOID_OBJ_TIMER };
#define WAIT_OBJECT_0_ 0u
#define WAIT_TIMEOUT_ 0x102u
#define INFINITE_ 0xFFFFFFFFu
#define ERROR_INVALID_HANDLE_ 6u
typedef struct { int kind, signaled, manual_reset, count, max_count, recursion; uint32_t owner; } void_object;
typedef struct { uint32_t r[8]; } void_regs;
typedef struct void_thread { void_regs regs; int depth; uint32_t id; int guest_owned, loader; void_object **wait_objects; int wait_count; } void_thread;

static uint32_t guest_regs[8];                     /* the one register file of the machine */
static uint8_t guest_memory[256];
#define MEM32(a) (*(uint32_t *)(guest_memory + (a)))
static uint32_t g_cur_func;
static __thread void_thread *t_self;
static __thread uint64_t t_lock_wait_ns;
static __thread int t_machine_owned;
static pthread_mutex_t mlock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t mcond = PTHREAD_COND_INITIALIZER;
static uint64_t ticket_next, ticket_serving;
static pthread_mutex_t wait_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wait_cond = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t cs_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cs_cond = PTHREAD_COND_INITIALIZER;
static uint64_t cs_generation;
static uint32_t cs_waiters;
static const char *data_dir = ".";
static void_object *handles[8];

static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec; }
static void void_fatal(const char *text) { printf("FATAL %s\n", text); fflush(stdout); _Exit(3); }
static void void_log(const char *format, ...) { (void)format; }
static const char *void_data_dir(void) { return data_dir; }
static void void_set_last_error(uint32_t e) { (void)e; }
static void_object *void_handle_get(uint32_t h, int kind) { (void)kind; return h < 8 ? handles[h] : NULL; }
static void_thread *void_thread_self(void) { return t_self; }
static uint32_t void_thread_id(void) { return t_self->id; }
static void void_regs_save(void_regs *r) { memcpy(r->r, guest_regs, sizeof r->r); memset(guest_regs, 0xEE, sizeof guest_regs); }
static void void_regs_load(const void_regs *r) { memcpy(guest_regs, r->r, sizeof r->r); }
static void lock_wait_done(uint64_t w) { (void)w; }
static void lock_owner_begin(void) {}
static void lock_owner_end(void) {}
static void pin_guest_thread(void) {}
static void lock_stress_rearm(void) {}
typedef int (*void_wait_extra)(void *);

#include "loader_turn_production.h"

static void enter(void_thread *t, uint32_t id, int guest_owned)
{
    memset(t, 0, sizeof *t);
    t->id = id; t->guest_owned = guest_owned; t->depth = 1;
    t_self = t;
    machine_acquire();
    for (int i = 0; i < 8; ++i) guest_regs[i] = id * 100u + (uint32_t)i;
}
static void regs_ok(void) { for (int i = 0; i < 8; ++i) CHECK(guest_regs[i] == t_self->id * 100u + (uint32_t)i); CHECK(t_machine_owned); }
static void leave(void) { regs_ok(); loader_leave(t_self); machine_release(); t_self = NULL; }
static void spin(unsigned us) { uint64_t end = now_ns() + us * 1000ull; while (now_ns() < end) {} }
static void_object event(int manual) { void_object o = {.kind = VOID_OBJ_EVENT, .manual_reset = manual}; return o; }
static uint32_t wait_one(void_object *o, uint32_t ms) { void_object *list[1] = {o}; return wait_core(1, list, 0, ms, NULL, NULL); }

/* ---- the loader of the game: an auto-reset event, a queue, three trips outside per resource */
static void_object work;
static int queue, done, quit, hold_us = 40, out_us = 40;      /* guest data: only on the machine */
static _Atomic int loader_running;
static void *loader_main(void *unused)
{
    (void)unused;
    void_thread self;
    enter(&self, 2, 1);
    atomic_store(&loader_running, 1);
    while (!quit) {
        if (!queue) { CHECK(wait_one(&work, INFINITE_) == WAIT_OBJECT_0_); regs_ok(); continue; }
        --queue;
        void_loader_unpack();
        for (int i = 0; i < 3; ++i) {
            unsigned outside = (unsigned)out_us;
            void_blocking_begin();
            spin(outside);
            void_blocking_end();
            regs_ok();
            spin((unsigned)hold_us);
        }
        ++done;
    }
    leave();
    atomic_store(&loader_running, 0);
    return NULL;
}

static int blocked_passed;
static void *blocked_main(void *unused)
{
    (void)unused;
    void_thread self;
    enter(&self, 4, 1);
    void_loader_unpack();
    CHECK(self.loader == LOADER_BUSY);
    cs_enter(16);
    regs_ok();
    blocked_passed = 1;
    cs_leave(16);
    leave();
    return NULL;
}

static _Atomic int sound_quit;
static uint64_t sound_worst;
static void *sound_main(void *unused)
{
    (void)unused;
    void_thread self;
    enter(&self, 3, 1);
    while (!atomic_load(&sound_quit)) {
        struct timespec ts = {0, 3000000};
        sleep_ms(3);
        (void)ts;
        uint64_t waited = t_lock_wait_ns; t_lock_wait_ns = 0;
        if (waited > sound_worst) sound_worst = waited;
        regs_ok();
        spin(20);
    }
    leave();
    return NULL;
}

typedef struct { int turns; double ms; } result;
/* The main loop waits for `count` resources: turns of turn_us, Sleep(0). */
static result poll_for(int count, unsigned turn_us)
{
    int target = done + count;
    result r = {0, 0};
    uint64_t start = now_ns();
    queue += count;
    handles[1] = &work;
    CHECK(event_op(1, 1));
    while (done < target) { spin(turn_us); ++r.turns; sleep_ms(0); regs_ok(); }
    r.ms = (double)(now_ns() - start) / 1e6;
    return r;
}
static void stop_loader(pthread_t t)
{
    quit = 1; event_op(1, 1);
    while (atomic_load(&loader_running)) sleep_ms(0);
    void_blocking_begin(); pthread_join(t, NULL); void_blocking_end();
    CHECK(atomic_load(&loader_busy) == 0);
    for (int i = 0; i < LOADERS; ++i) CHECK(!loaders[i]);
    quit = 0;
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "new";
    if (argc > 2) data_dir = argv[2];
    timed = strcmp(mode, "race") != 0;
    void_thread self;
    pthread_t loader, sound;
    enter(&self, 1, 0);
    work = event(0);
    void_loader_frame();
    CHECK(!pthread_create(&loader, NULL, loader_main, NULL));
    CHECK(!pthread_create(&sound, NULL, sound_main, NULL));
    while (!atomic_load(&loader_running)) sleep_ms(1);

    /* A window opens: 400 small resources, turns of 1.5 ms. */
    result many = poll_for(400, 1500);
    printf("400 resources: %d turns, %.1f ms\n", many.turns, many.ms);
    if (!strcmp(mode, "old")) { CHECK(!loader_busy); stop_loader(loader); atomic_store(&sound_quit, 1); void_blocking_begin(); pthread_join(sound, NULL); void_blocking_end(); printf("PASS old\n"); return 0; }
    CHECK(loaders[0] && loaders[0]->guest_owned);

    /* One resource at a time: the wait ends with the loader's work (a quarter of a millisecond), not with the limit. */
    int turns = 0; double ms = 0;
    for (int i = 0; i < 100; ++i) { result one = poll_for(1, 100); turns += one.turns; ms += one.ms; void_loader_frame(); sleep_ms(0); }
    printf("100 single resources: %d turns, %.1f ms\n", turns, ms);
    CHECK_TIME(turns <= 320 && ms < 200);

    /* With frames being presented Sleep(0) never waits for the loader. */
    out_us = 20000; queue += 3; event_op(1, 1);
    uint64_t start = now_ns();
    int frames = 0;
    for (; frames < 200; ++frames) { void_loader_frame(); sleep_ms(0); regs_ok(); }
    double frame_ms = (double)(now_ns() - start) / 1e6;
    printf("200 frames beside a busy loader: %.1f ms\n", frame_ms);
    CHECK_TIME(frame_ms < 60);

    /* A loader stuck in a slow read: the main loop still turns at least every 8 ms (and does not spin). */
    int target = done + queue + 1; turns = 0; start = now_ns();
    while (done < target && now_ns() - start < 100000000ull) { ++turns; sleep_ms(0); regs_ok(); }
    printf("loader in slow reads, 100 ms: %d turns\n", turns);
    CHECK_TIME(turns >= 9 && turns <= 60);
    while (queue) sleep_ms(0);
    out_us = 40;

    /* A loader blocked on a critical section that the main loop owns across Sleep(0) does not count as busy. */
    while (atomic_load(&loader_busy)) sleep_ms(1);
    pthread_t blocked;
    cs_enter(16);
    CHECK(!pthread_create(&blocked, NULL, blocked_main, NULL));
    while (!__atomic_load_n(&cs_waiters, __ATOMIC_ACQUIRE)) sleep_ms(1);
    void_loader_frame(); sleep_ms(0);
    start = now_ns();
    for (int i = 0; i < 20; ++i) { sleep_ms(0); regs_ok(); }
    printf("20 turns with the section held: %.2f ms\n", (double)(now_ns() - start) / 1e6);
    CHECK_TIME(now_ns() - start < 15000000ull);
    CHECK(!blocked_passed);
    cs_leave(16);
    while (!blocked_passed) sleep_ms(0);
    void_blocking_begin(); pthread_join(blocked, NULL); void_blocking_end();

    /* Auto-reset event taken back before the loader woke up: it sleeps on, the main loop does not wait for it. */
    for (int i = 0; i < 200; ++i) {
        CHECK(event_op(1, 1)); CHECK(atomic_load(&loader_busy) <= 1);
        CHECK(event_op(1, 0));
        void_loader_frame(); sleep_ms(0);
        start = now_ns(); sleep_ms(0); sleep_ms(0); regs_ok();
        if (i > 5 && now_ns() - start > 7000000ull) ++frames;      /* counted, checked below */
    }
    printf("empty signals: %d waits up to the limit\n", frames - 200);
    CHECK_TIME(frames - 200 <= 10);

    /* The loader ends while the main loop waits for it. */
    uint64_t before = now_ns();
    stop_loader(loader);
    CHECK_TIME(now_ns() - before < 100000000ull);
    atomic_store(&sound_quit, 1);
    void_blocking_begin(); pthread_join(sound, NULL); void_blocking_end();
    printf("sound thread: longest wait for the machine %.2f ms\n", (double)sound_worst / 1e6);
    CHECK_TIME(sound_worst < 30000000ull);
    CHECK(ticket_next == ticket_serving + 1);
    regs_ok();
    printf("PASS new\n");
    return 0;
}
