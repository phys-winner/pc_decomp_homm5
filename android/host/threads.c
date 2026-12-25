/* Guest threads, the machine lock, handles and Win32 synchronization.
 *
 * One host pthread per guest thread. Only the thread holding the machine runs
 * lifted code or touches the global register file; a host call that blocks
 * releases the machine around the wait (void_blocking_begin/end), and lifted
 * loops hand it over periodically (recomp_yield_hook), as native32 did on
 * Windows. The lock is a FIFO ticket lock so a yield really passes the
 * machine to a waiting thread instead of re-acquiring it immediately. */
#define _GNU_SOURCE
#include "host.h"
#include <errno.h>
#include <sched.h>
#include <setjmp.h>
#include <time.h>
#include <unistd.h>
#include "perf_diag.h"
#include "core_fight.h"
#include <stdatomic.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/system_properties.h>

/* Resolved native + Java classification; unknown keeps the original core policy. */
int void_perf_hyperos_classification(void);

#define TLS_SLOTS 1088
#define STATIC_TLS_MODULES 64
#define GUEST_STACK_DEFAULT (1u << 20)
#define HOST_STACK_SIZE (32u << 20)

struct void_thread {
    void_regs regs;
    int depth;
    uint32_t id;
    uint32_t tib, peb;
    uint32_t stack_lo, stack_hi;
    uint32_t last_error;
    uint32_t tls[TLS_SLOTS];
    uint32_t static_tls;
    uint32_t static_tls_alloc[STATIC_TLS_MODULES];
    void_object *object;
    uint32_t start, param;
    uint32_t exit_code;
    int suspended;
    int guest_owned;                 /* created by CreateThread */
    int loader;                      /* LOADER_*: a guest thread that unpacks the game's resources */
    void_object **wait_objects;      /* what it sleeps for in wait_core, under wait_lock */
    int wait_count;
    jmp_buf exit_jb;
    int exit_armed;
    pthread_t pt;
    struct void_thread *next_thread;   /* every guest thread, for TLS slot resets */
};

static struct void_thread *all_threads;
static pthread_mutex_t threads_lock = PTHREAD_MUTEX_INITIALIZER;

static __thread void_thread *t_self;
static pthread_key_t thread_key;
static pthread_once_t thread_key_once = PTHREAD_ONCE_INIT;
static void thread_native_exit(void *arg);
static void thread_object_destroy(void_object *o);
static void thread_key_init(void)
{
    if (pthread_key_create(&thread_key, thread_native_exit)) void_fatal("thread cleanup key allocation failed");
}
static void thread_bind(void_thread *t)
{
    pthread_once(&thread_key_once, thread_key_init);
    t_self = t;
    if (pthread_setspecific(thread_key, t)) void_fatal("thread cleanup registration failed");
}
static pthread_mutex_t mlock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t mcond = PTHREAD_COND_INITIALIZER;
static uint64_t ticket_next, ticket_serving;
static uint32_t next_thread_id = 0x104;
static uint32_t peb_va;
static uint8_t tls_used[TLS_SLOTS];
static pthread_mutex_t tls_lock = PTHREAD_MUTEX_INITIALIZER;

/* PE static TLS uses fs:2C; TlsAlloc uses the independent TEB+E10 slots. */
typedef struct {
    uint32_t base, raw, raw_size, total_size, alignment, callbacks;
    int attached;
} static_tls_module;
static static_tls_module static_tls_modules[STATIC_TLS_MODULES];
static uint32_t static_tls_count;
/* Module images stay mapped; each thread owns its TLS template copies. */

static void tls_thread_slot(void_thread *t, uint32_t index)
{
    const static_tls_module *m = &static_tls_modules[index];
    uint32_t allocation = void_galloc(m->total_size + m->alignment - 1);
    if (!allocation) void_fatal("static TLS allocation failed");
    uint32_t block = (allocation + m->alignment - 1) & ~(m->alignment - 1);
    t->static_tls_alloc[index] = allocation;
    memset(GPTR(block), 0, m->total_size);
    if (m->raw_size) memcpy(GPTR(block), GPTR(m->raw), m->raw_size);
    MEM32(t->static_tls + 4 * index) = block;
}

static void tls_thread_init(void_thread *t)
{
    t->static_tls = void_galloc(4 * STATIC_TLS_MODULES);
    if (!t->static_tls) void_fatal("static TLS vector allocation failed");
    MEM32(t->tib + 0x2C) = t->static_tls;
    for (uint32_t i = 0; i < static_tls_count; ++i) tls_thread_slot(t, i);
}

int void_tls_register(uint32_t base, uint32_t directory)
{
    if (!directory) return 1;
    if (!void_vm_readable(directory, 24)) return 0;
    uint32_t raw = MEM32(directory), end = MEM32(directory + 4);
    uint32_t index = MEM32(directory + 8), callbacks = MEM32(directory + 12);
    uint32_t zero_fill = MEM32(directory + 16), align_code = (MEM32(directory + 20) >> 20) & 15;
    uint64_t total = (uint64_t)end - raw + zero_fill;
    if (end < raw || total > UINT32_MAX - 8191u || align_code > 14 ||
        (end != raw && !void_vm_readable(raw, end - raw)) || !void_vm_writable(index, 4)) return 0;
    if (callbacks) {
        uint32_t n;
        for (n = 0; n < 1024; ++n) {
            uint64_t slot = (uint64_t)callbacks + 4 * n;
            if (slot + 4 > 0x100000000ull || !void_vm_readable((uint32_t)slot, 4)) return 0;
            if (!MEM32((uint32_t)slot)) break;
        }
        if (n == 1024) return 0;
    }
    pthread_mutex_lock(&threads_lock);
    for (uint32_t i = 0; i < static_tls_count; ++i) {
        if (static_tls_modules[i].base == base) { MEM32(index) = i; pthread_mutex_unlock(&threads_lock); return 1; }
    }
    if (static_tls_count == STATIC_TLS_MODULES) { pthread_mutex_unlock(&threads_lock); return 0; }
    uint32_t slot = static_tls_count++;
    static_tls_modules[slot] = (static_tls_module){ base, raw, end - raw,
        total ? (uint32_t)total : 1, align_code ? 1u << (align_code - 1) : 16, callbacks, 0 };
    MEM32(index) = slot;
    for (void_thread *t = all_threads; t; t = t->next_thread) tls_thread_slot(t, slot);
    pthread_mutex_unlock(&threads_lock);
    return 1;
}

void void_tls_callbacks(uint32_t base, uint32_t reason)
{
    for (uint32_t i = 0; i < static_tls_count; ++i) {
        static_tls_module *m = &static_tls_modules[i];
        if (m->base != base) continue;
        if (reason == 1) m->attached = 1;
        else if (reason == 0) m->attached = 0;
        uint32_t args[3] = { base, reason, 0 };
        if (m->callbacks) {
            for (uint32_t n = 0; n < 1024; ++n) {
                uint64_t slot = (uint64_t)m->callbacks + 4 * n;
                if (slot + 4 > 0x100000000ull || !void_vm_readable((uint32_t)slot, 4))
                    void_fatal("invalid static TLS callback list for %08X", base);
                uint32_t callback = MEM32((uint32_t)slot);
                if (!callback) return;
                void_call_guest(callback, 3, args, 1);
            }
            void_fatal("unterminated static TLS callback list for %08X", base);
        }
        return;
    }
}

static void tls_thread_callbacks(uint32_t reason)
{
    for (uint32_t n = 0; n < static_tls_count; ++n) {
        uint32_t i = reason == 3 ? static_tls_count - 1 - n : n;
        if (static_tls_modules[i].attached) void_tls_callbacks(static_tls_modules[i].base, reason);
    }
}

/* ---------------------------------------------------------- machine lock */
/* Time this thread spent waiting for the machine (frame statistics). */
static __thread uint64_t t_lock_wait_ns;
static __thread int t_machine_owned;
int void_machine_is_owned(void) { return t_self && t_self->depth > 0 && t_machine_owned; }
uint64_t void_lock_wait_ns(void) { return t_lock_wait_ns; }

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void pin_guest_thread(void);
/* Who holds the machine and for how long (perf_diag.c: the holder of a long frame's wait,
 * each thread's longest hold per window). Every guest thread has a slot, named after its
 * module; the slot ends with the thread (a key destructor). Recorded only with diagnostics. */
#define GUEST_SLOTS 48
typedef struct {
    _Atomic int tid;
    char name[16];
    _Atomic uint64_t hold_max_ns;
    _Atomic int rc, err;
} guest_slot;
static guest_slot guest_slots[GUEST_SLOTS];
static __thread int t_slot = -1, t_tid;
static __thread uint64_t t_acquired_ns, t_wait_max_ns, t_last_wait_ns, t_last_wait_end_ns;
static __thread int t_wait_holder;
/* The last releases of the machine (under mlock): a long wait names the holder whose hold
 * overlapped it most, not merely the thread that released last. */
static struct { int tid; uint64_t end_ns, held_ns; } machine_releases[8];
static unsigned machine_release_next;
static pthread_key_t slot_key;
static pthread_once_t slot_key_once = PTHREAD_ONCE_INIT;

static void slot_release(void *slot)
{
    int index = (int)(intptr_t)slot - 1;
    if (index >= 0 && index < GUEST_SLOTS) atomic_store(&guest_slots[index].tid, 0);
}

static void slot_key_init(void) { pthread_key_create(&slot_key, slot_release); }

static void slot_register(void)
{
    t_tid = (int)syscall(SYS_gettid);
    pthread_once(&slot_key_once, slot_key_init);
    for (int i = 0; i < GUEST_SLOTS; ++i) {
        int expected = 0;
        if (!atomic_compare_exchange_strong(&guest_slots[i].tid, &expected, -1)) continue;
        char name[16] = "";
        prctl(PR_GET_NAME, name, 0, 0, 0);
        memcpy(guest_slots[i].name, name, sizeof name);
        atomic_store(&guest_slots[i].hold_max_ns, 0);
        atomic_store(&guest_slots[i].tid, t_tid);
        t_slot = i;
        pthread_setspecific(slot_key, (void *)(intptr_t)(i + 1));
        return;
    }
    t_slot = GUEST_SLOTS;                  /* full: not tracked */
}

/* A wait for the machine ended (under mlock): the frame's longest wait and who held the machine
 * longest during it. */
static void lock_wait_done(uint64_t waited)
{
    uint64_t end = now_ns(), start = end - waited;
    t_last_wait_ns = waited;
    t_last_wait_end_ns = end;
    if (waited <= t_wait_max_ns) return;
    t_wait_max_ns = waited;
    t_wait_holder = 0;
    if (!void_diag_on || waited <= 2000000ull) return;
    uint64_t best = 0;
    for (int i = 0; i < 8; ++i) {
        uint64_t held_end = machine_releases[i].end_ns, held_start = held_end - machine_releases[i].held_ns;
        if (!machine_releases[i].tid || held_end <= start || held_start >= end) continue;
        uint64_t overlap = (held_end < end ? held_end : end) - (held_start > start ? held_start : start);
        if (overlap > best) { best = overlap; t_wait_holder = machine_releases[i].tid; }
    }
}

static void lock_owner_begin(void)
{
    if (void_diag_on) t_acquired_ns = now_ns();
}

/* Under mlock, before the next owner is served. */
static void lock_owner_end(void)
{
    if (!void_diag_on) return;
    if (t_slot < 0) slot_register();
    if (!t_acquired_ns) return;
    uint64_t now = now_ns(), held = now - t_acquired_ns;
    unsigned at = machine_release_next++ % 8u;
    machine_releases[at].tid = t_tid;
    machine_releases[at].end_ns = now;
    machine_releases[at].held_ns = held;
    if (t_slot >= GUEST_SLOTS) return;
    if (held > atomic_load_explicit(&guest_slots[t_slot].hold_max_ns, memory_order_relaxed))
        atomic_store_explicit(&guest_slots[t_slot].hold_max_ns, held, memory_order_relaxed);
}

void void_lock_take_frame(uint64_t *wait_max_ns, int *holder_tid)
{
    *wait_max_ns = t_wait_max_ns;
    *holder_tid = t_wait_holder;
    t_wait_max_ns = 0;
    t_wait_holder = 0;
}

uint64_t void_lock_last_wait(uint64_t *end_ns)
{
    *end_ns = t_last_wait_end_ns;
    return t_last_wait_ns;
}

int void_guest_threads(void_guest_info *out, int max, int reset_hold)
{
    int n = 0;
    for (int i = 0; i < GUEST_SLOTS && n < max; ++i) {
        int tid = atomic_load(&guest_slots[i].tid);
        if (tid <= 0) continue;
        out[n].tid = tid;
        memcpy(out[n].name, guest_slots[i].name, sizeof out[n].name);
        out[n].name[15] = 0;
        out[n].hold_max_ns = reset_hold ? atomic_exchange(&guest_slots[i].hold_max_ns, 0)
                                        : atomic_load(&guest_slots[i].hold_max_ns);
        out[n].rc = atomic_load(&guest_slots[i].rc);
        out[n].err = atomic_load(&guest_slots[i].err);
        ++n;
    }
    return n;
}

static void machine_acquire(void)
{
    pthread_mutex_lock(&mlock);
    uint64_t ticket = ticket_next++;
    if (ticket != ticket_serving) {
        uint64_t start = now_ns();
        while (ticket != ticket_serving) pthread_cond_wait(&mcond, &mlock);
        uint64_t waited = now_ns() - start;
        t_lock_wait_ns += waited;
        lock_wait_done(waited);
    }
    pthread_mutex_unlock(&mlock);
    t_machine_owned = 1;
    lock_owner_begin();
    /* Android may reset affinity when the app changes lifecycle state. */
    pin_guest_thread();
}

static void machine_release(void)
{
    t_machine_owned = 0;
    pthread_mutex_lock(&mlock);
    lock_owner_end();
    ++ticket_serving;
    pthread_cond_broadcast(&mcond);
    pthread_mutex_unlock(&mlock);
}

static int machine_contended(void)
{
    /* Racy read is fine: a missed waiter is picked up at the next edge. */
    return __atomic_load_n(&ticket_next, __ATOMIC_RELAXED) - __atomic_load_n(&ticket_serving, __ATOMIC_RELAXED) > 1;
}

static uint32_t make_peb(void)
{
    if (peb_va) return peb_va;
    peb_va = void_galloc(0x1000);
    MEM8(peb_va + 2) = 0;                          /* BeingDebugged */
    MEM32(peb_va + 8) = void_module_exe_base();    /* ImageBaseAddress */
    MEM32(peb_va + 0x18) = void_process_heap();    /* ProcessHeap */
    MEM32(peb_va + 0x64) = 8;                      /* NumberOfProcessors */
    MEM32(peb_va + 0xA4) = 6;                      /* OSMajorVersion */
    MEM32(peb_va + 0xA8) = 2;                      /* OSMinorVersion */
    MEM16(peb_va + 0xAC) = 9200;                   /* OSBuildNumber */
    MEM32(peb_va + 0xB0) = 2;                      /* OSPlatformId: VER_PLATFORM_WIN32_NT */
    return peb_va;
}

static void_thread *thread_new(uint32_t guest_stack)
{
    void_thread *t = (void_thread *)calloc(1, sizeof *t);
    if (!t) void_fatal("thread allocation failed");
    if (!guest_stack) guest_stack = GUEST_STACK_DEFAULT;
    guest_stack = (guest_stack + 0xFFFFu) & ~0xFFFFu;
    uint32_t lo = void_vm_alloc(0, guest_stack, 0x3000u, 0x04u);
    uint32_t tib = void_vm_alloc(0, 0x1000, 0x3000u, 0x04u);
    if (!lo || !tib) void_fatal("guest stack/TIB allocation failed");
    pthread_mutex_lock(&mlock);
    t->id = next_thread_id;
    next_thread_id += 4;
    pthread_mutex_unlock(&mlock);
    t->stack_lo = lo;
    t->stack_hi = lo + guest_stack;
    t->tib = tib;
    MEM32(tib + 0x00) = 0xFFFFFFFFu;        /* ExceptionList: end of chain */
    MEM32(tib + 0x04) = t->stack_hi;        /* StackBase */
    MEM32(tib + 0x08) = t->stack_lo;        /* StackLimit */
    MEM32(tib + 0x18) = tib;                /* Self */
    MEM32(tib + 0x20) = 0x100;              /* ClientId.UniqueProcess */
    MEM32(tib + 0x24) = t->id;              /* ClientId.UniqueThread */
    MEM32(tib + 0x30) = make_peb();         /* ProcessEnvironmentBlock */
    /* The bridge-style headroom native32 kept above the first frame. */
    t->regs.esp = t->stack_hi - 0x100;
    t->regs.fs = tib;
    t->regs.fpu_cw = 0x027F;
    t->regs.fpu_tw = 0xffff;
    t->regs.fp_round_mask = t->regs.fp_store_mask = ~0ull;   /* fp_cw_masks(0x027F) */
    t->regs.fpu_cmp = 1;
    t->regs.mxcsr = 0x1F80;
    pthread_mutex_lock(&threads_lock);
    tls_thread_init(t);
    t->next_thread = all_threads;
    all_threads = t;
    pthread_mutex_unlock(&threads_lock);
    return t;
}

/* TlsAlloc and TlsFree zero the slot in every thread, as Windows does: a
 * module that frees its index and one that allocates it next must not see a
 * stale value (the MSVC CRT keeps a function pointer in its slot). */
static void tls_clear_everywhere(uint32_t index)
{
    pthread_mutex_lock(&threads_lock);
    for (void_thread *t = all_threads; t; t = t->next_thread) {
        t->tls[index] = 0;
        if (index < 64) MEM32(t->tib + 0xE10 + 4 * index) = 0;
    }
    pthread_mutex_unlock(&threads_lock);
}

void_thread *void_thread_self(void)
{
    if (!t_self) {
        /* A host thread entering the guest for the first time (the launcher
         * thread, a timer or audio callback) becomes a guest thread. */
        thread_bind(thread_new(GUEST_STACK_DEFAULT));
        t_self->object = void_object_new(VOID_OBJ_THREAD, 0);
        t_self->object->data = t_self;
        t_self->object->destroy = thread_object_destroy;
        t_self->pt = pthread_self();
        pin_guest_thread();
    }
    return t_self;
}

void void_machine_enter(void)
{
    void_thread *t = void_thread_self();
    if (t->depth++ == 0) {
        machine_acquire();
        void_regs_load(&t->regs);
    }
}

void void_machine_leave(void)
{
    void_thread *t = t_self;
    if (!t || t->depth <= 0) void_fatal("machine leave without a claim");
    if (--t->depth == 0) {
        void_regs_save(&t->regs);
        machine_release();
    }
}

void void_blocking_begin(void)
{
    void_thread *t = t_self;
    if (!t || t->depth <= 0) void_fatal("blocking call outside the guest machine");
    void_regs_save(&t->regs);
    machine_release();
}

void void_blocking_end(void)
{
    void_thread *t = t_self;
    machine_acquire();
    void_regs_load(&t->regs);
}

/* Debug flag file `lock-stress` (optional decimal quantum, default 512): after
 * each yield point the backedge counter restarts close to RECOMP_YIELD_EVERY,
 * so contended guest threads hand the machine over ~quantum loop iterations
 * apart (jittered) instead of every 65536. Race stress, off by default. */
static _Atomic int stress_quantum = -1;
static uint32_t stress_seed = 0x9E3779B9u;

static int lock_stress_quantum(void)
{
    int q = atomic_load_explicit(&stress_quantum, memory_order_relaxed);
    if (q >= 0) return q;
    q = 0;
    const char *directory = void_data_dir();
    char path[1024];
    int length = directory ? snprintf(path, sizeof path, "%s/lock-stress", directory) : -1;
    if (length >= 0 && (size_t)length < sizeof path) {
        FILE *file = fopen(path, "rb");
        if (file) {
            int value = 0;
            q = fscanf(file, "%d", &value) == 1 && value >= 16 && value <= 32768 ? value : 512;
            fclose(file);
        }
    }
    if (q) void_log("[threads] lock-stress on: hand-over quantum ~%d backedges", q);
    atomic_store_explicit(&stress_quantum, q, memory_order_relaxed);
    return q;
}

static void lock_stress_rearm(void)
{
    int q = lock_stress_quantum();
    if (!q) return;
    stress_seed = stress_seed * 1664525u + 1013904223u;
    uint32_t next = (uint32_t)q / 2u + (stress_seed >> 8) % (uint32_t)q;
    g_backedges = RECOMP_YIELD_EVERY - (next ? next : 1u);
}

static void yield_hook(void)
{
    lock_stress_rearm();
    if (!machine_contended()) return;
    void_thread *t = t_self;
    if (!t || t->depth <= 0) void_fatal("yield outside the guest machine");
    void_regs_save(&t->regs);
    pthread_mutex_lock(&mlock);
    /* Reserve our return before another thread can run. Releasing first lets
     * the next owner mistake a preempted yielding thread for no contender. */
    uint64_t ticket = ticket_next++;
    uint64_t start = now_ns();
    lock_owner_end();
    ++ticket_serving;
    pthread_cond_broadcast(&mcond);
    while (ticket != ticket_serving) pthread_cond_wait(&mcond, &mlock);
    uint64_t waited = now_ns() - start;
    t_lock_wait_ns += waited;
    lock_wait_done(waited);
    pthread_mutex_unlock(&mlock);
    lock_owner_begin();
    pin_guest_thread();
    void_regs_load(&t->regs);
}

uint32_t void_thread_id(void) { return void_thread_self()->id; }
uint32_t void_get_last_error(void) { return void_thread_self()->last_error; }
void void_set_last_error(uint32_t e) { void_thread_self()->last_error = e; MEM32(void_thread_self()->tib + 0x34) = e; }

/* ---------------------------------------------------- guest call helpers */
uint32_t void_call_guest(uint32_t va, int nargs, const uint32_t *args, int stdcall_pops)
{
    recomp_func_t fn = void_resolve(va);
    uint32_t entry_esp = g_esp, caller = g_cur_func;
    uint32_t ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp;
    for (int i = nargs; i > 0; --i) PUSH32(g_esp, args[i - 1]);
    PUSH32(g_esp, RECOMP_RETADDR);
    fn();
    uint32_t expected = stdcall_pops ? entry_esp : entry_esp - 4u * (uint32_t)nargs;
    /* A thread root has no guest caller; old FMOD workers return with plain RET. */
    int thread_cdecl = stdcall_pops == 2 && nargs == 1 && g_esp == entry_esp - 4u;
    if (g_esp != expected && !thread_cdecl) {
        void_log("[void] guest call %08X: ESP %08X, expected %08X (args %d, %s)", va, g_esp, expected, nargs,
            stdcall_pops ? "stdcall" : "cdecl");
        void_lift_trap(va, "guest callback stack imbalance");
    }
    g_esp = entry_esp;
    g_ebx = ebx; g_esi = esi; g_edi = edi; g_ebp = ebp;
    g_cur_func = caller;
    return g_eax;
}

uint32_t void_call_guest_this(uint32_t va, uint32_t this_ptr, int nargs, const uint32_t *args)
{
    g_ecx = this_ptr;
    return void_call_guest(va, nargs, args, 1);
}

/* --------------------------------------------------------------- handles */
#define MAX_HANDLES 65536
static void_object *handles[MAX_HANDLES];
static pthread_mutex_t handle_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t wait_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wait_cond = PTHREAD_COND_INITIALIZER;
static uint32_t handle_hint;

/* ----------------------------------------------------- the resource loader
 * While a window opens, the game's main loop asks again and again whether its
 * loader thread has the next resource, with Sleep(0) between two turns. The
 * loader leaves the machine for every native read and inflate, a few dozen
 * microseconds each, and is mostly just outside when Sleep(0) looks for a
 * waiting thread: the main loop then takes one more whole turn and the loader
 * queues behind it, three times for each of some hundred small resources.
 * So the thread that presents frames, when it comes to Sleep(0) for the second
 * time without a new frame and a loader has work, sleeps outside the machine
 * until every loader waits for new work, or for a few milliseconds. As long
 * as frames are presented nothing changes.
 * Marker file `loader-lock-original` in the user data: the old behaviour. */
enum { LOADER_NONE, LOADER_IDLE, LOADER_BUSY };
#define LOADERS 4
#define LOADER_TURN_MAX_MS 8u
static void_thread *loaders[LOADERS];              /* under wait_lock */
static pthread_mutex_t loader_lock = PTHREAD_MUTEX_INITIALIZER;   /* innermost */
static pthread_cond_t loader_cond;                 /* monotonic clock; made by the first loader */
static _Atomic int loader_busy;                    /* loaders in LOADER_BUSY */
static _Atomic int loader_original = -1;
static __thread int t_frame_thread, t_frame_new;
static __thread unsigned t_frameless_turns;
static __thread uint64_t t_loader_wait_ns;

uint64_t void_loader_wait_ns(void) { return t_loader_wait_ns; }

static int loader_is_original(void)
{
    int original = atomic_load_explicit(&loader_original, memory_order_relaxed);
    if (original >= 0) return original;
    char path[1024];
    snprintf(path, sizeof path, "%s/loader-lock-original", void_data_dir());
    original = !access(path, F_OK);
    if (original) void_log("[threads] loader-lock-original");
    atomic_store_explicit(&loader_original, original, memory_order_relaxed);
    return original;
}

static void loader_state(void_thread *t, int state)
{
    int old = t ? __atomic_load_n(&t->loader, __ATOMIC_RELAXED) : LOADER_NONE;
    if (old == LOADER_NONE || old == state) return;
    pthread_mutex_lock(&loader_lock);
    if (t->loader != state) {
        __atomic_store_n(&t->loader, state, __ATOMIC_RELAXED);
        if (atomic_fetch_add(&loader_busy, state == LOADER_BUSY ? 1 : -1) == 1 && state != LOADER_BUSY)
            pthread_cond_broadcast(&loader_cond);
    }
    pthread_mutex_unlock(&loader_lock);
}

/* Under wait_lock: `o` was signaled. A loader asleep on it has work from now
 * on, not only after it woke up. */
static void loader_signaled(const void_object *o)
{
    for (int i = 0; i < LOADERS; ++i) {
        void_thread *t = loaders[i];
        for (int k = 0; t && k < t->wait_count; ++k)
            if (t->wait_objects[k] == o) { loader_state(t, LOADER_BUSY); break; }
    }
}

static void loader_join(void_thread *t)
{
    pthread_mutex_lock(&wait_lock);
    for (int i = 0; i < LOADERS; ++i) {
        if (loaders[i]) continue;
        pthread_mutex_lock(&loader_lock);
        static int made;
        if (!made) {
            pthread_condattr_t attr;
            pthread_condattr_init(&attr);
            pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
            pthread_cond_init(&loader_cond, &attr);
            pthread_condattr_destroy(&attr);
            made = 1;
        }
        __atomic_store_n(&t->loader, LOADER_IDLE, __ATOMIC_RELAXED);
        pthread_mutex_unlock(&loader_lock);
        loaders[i] = t;
        loader_state(t, LOADER_BUSY);
        break;
    }
    pthread_mutex_unlock(&wait_lock);
}

static void loader_leave(void_thread *t)
{
    if (__atomic_load_n(&t->loader, __ATOMIC_RELAXED) == LOADER_NONE) return;
    pthread_mutex_lock(&wait_lock);
    loader_state(t, LOADER_IDLE);
    for (int i = 0; i < LOADERS; ++i) if (loaders[i] == t) loaders[i] = NULL;
    pthread_mutex_unlock(&wait_lock);
}

void void_loader_unpack(void)
{
    void_thread *t = t_self;
    if (t && t->guest_owned && t->loader == LOADER_NONE && !t_frame_thread && !loader_is_original()) loader_join(t);
}

void void_loader_frame(void) { t_frame_thread = t_frame_new = 1; }

/* Sleep(0) on the machine. 1 = the loader had its time. */
static int loader_turn(void)
{
    if (!t_frame_thread) return 0;
    if (t_frame_new) { t_frame_new = 0; t_frameless_turns = 0; return 0; }
    if (!atomic_load_explicit(&loader_busy, memory_order_relaxed)) return 0;
    unsigned ms = 1u << (t_frameless_turns < 3u ? ++t_frameless_turns : 3u);
    void_blocking_begin();
    uint64_t start = now_ns(), end = start + (ms < LOADER_TURN_MAX_MS ? ms : LOADER_TURN_MAX_MS) * 1000000ull;
    struct timespec until = { (time_t)(end / 1000000000u), (long)(end % 1000000000u) };
    pthread_mutex_lock(&loader_lock);
    while (atomic_load(&loader_busy) && pthread_cond_timedwait(&loader_cond, &loader_lock, &until) != ETIMEDOUT) {}
    pthread_mutex_unlock(&loader_lock);
    t_loader_wait_ns += now_ns() - start;
    void_blocking_end();
    return 1;
}

void_object *void_object_new(int kind, size_t extra)
{
    void_object *o = (void_object *)calloc(1, sizeof *o + extra);
    if (!o) void_fatal("object allocation failed");
    o->kind = kind;
    o->refs = 1;
    if (extra) o->data = (void *)(o + 1);
    return o;
}

void void_object_release(void_object *o)
{
    if (!o) return;
    pthread_mutex_lock(&handle_lock);
    int last = --o->refs == 0;
    pthread_mutex_unlock(&handle_lock);
    if (last) {
        if (o->destroy) o->destroy(o);
        free(o);
    }
}

uint32_t void_handle_new(void_object *o)
{
    pthread_mutex_lock(&handle_lock);
    for (uint32_t n = 0; n < MAX_HANDLES; ++n) {
        uint32_t i = (handle_hint + n) % MAX_HANDLES;
        if (!i) continue;
        if (!handles[i]) {
            handles[i] = o;
            handle_hint = i + 1;
            pthread_mutex_unlock(&handle_lock);
            return 0x1000u + 4u * i;
        }
    }
    pthread_mutex_unlock(&handle_lock);
    void_fatal("handle table full");
}

static uint32_t handle_index(uint32_t h)
{
    if (h < 0x1000u || (h & 3u)) return 0;
    uint32_t i = (h - 0x1000u) / 4u;
    return i < MAX_HANDLES ? i : 0;
}

void_object *void_handle_get(uint32_t h, int kind)
{
    if (h == 0xFFFFFFFEu) {           /* GetCurrentThread pseudo-handle */
        void_object *o = void_thread_self()->object;
        return (kind == VOID_OBJ_NONE || kind == VOID_OBJ_THREAD) ? o : NULL;
    }
    uint32_t i = handle_index(h);
    pthread_mutex_lock(&handle_lock);
    void_object *o = i ? handles[i] : NULL;
    pthread_mutex_unlock(&handle_lock);
    if (o && kind != VOID_OBJ_NONE && o->kind != kind) return NULL;
    return o;
}

int void_handle_close(uint32_t h)
{
    uint32_t i = handle_index(h);
    pthread_mutex_lock(&handle_lock);
    void_object *o = i ? handles[i] : NULL;
    if (o) handles[i] = NULL;
    pthread_mutex_unlock(&handle_lock);
    if (!o) return 0;
    void_object_release(o);
    return 1;
}

uint32_t void_handle_dup(uint32_t h)
{
    void_object *o = void_handle_get(h, VOID_OBJ_NONE);
    if (!o) return 0;
    pthread_mutex_lock(&handle_lock);
    ++o->refs;
    pthread_mutex_unlock(&handle_lock);
    return void_handle_new(o);
}

/* ---------------------------------------------------------------- waiting */
static int object_ready(void_object *o, uint32_t tid)
{
    switch (o->kind) {
    case VOID_OBJ_EVENT: case VOID_OBJ_THREAD: case VOID_OBJ_PROCESS: case VOID_OBJ_TIMER:
        return o->signaled;
    case VOID_OBJ_SEMAPHORE:
        return o->count > 0;
    case VOID_OBJ_MUTEX:
        return o->owner == 0 || o->owner == tid;
    default:
        return 1;                     /* files and others: always signaled */
    }
}

static void object_consume(void_object *o, uint32_t tid)
{
    switch (o->kind) {
    case VOID_OBJ_EVENT: case VOID_OBJ_TIMER:
        if (!o->manual_reset) o->signaled = 0;
        break;
    case VOID_OBJ_SEMAPHORE:
        --o->count;
        break;
    case VOID_OBJ_MUTEX:
        o->owner = tid;
        ++o->recursion;
        break;
    default:
        break;
    }
}

void void_object_signal(void_object *o)
{
    pthread_mutex_lock(&wait_lock);
    o->signaled = 1;
    loader_signaled(o);
    pthread_cond_broadcast(&wait_cond);
    pthread_mutex_unlock(&wait_lock);
}

void void_wait_broadcast(void)
{
    pthread_mutex_lock(&wait_lock);
    pthread_cond_broadcast(&wait_cond);
    pthread_mutex_unlock(&wait_lock);
}

/* Optional extra wake condition (MsgWaitForMultipleObjects: queued input). */
typedef int (*void_wait_extra)(void *);

static uint32_t wait_core(int count, void_object **objects, int wait_all, uint32_t timeout,
    void_wait_extra extra, void *extra_arg)
{
    void_thread *self = void_thread_self();
    uint32_t tid = self->id;
    struct timespec deadline;
    if (timeout != INFINITE_) {
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec += timeout / 1000u;
        deadline.tv_nsec += (long)(timeout % 1000u) * 1000000L;
        if (deadline.tv_nsec >= 1000000000L) { deadline.tv_sec++; deadline.tv_nsec -= 1000000000L; }
    }
    /* Release the VM only when this wait sleeps, while wait_lock is still held.
     * void_blocking_begin saves registers and releases the machine lock; the
     * current call does not take wait_lock. pthread_cond_wait/timedwait then
     * unlocks wait_lock in the same step as the sleep, so PulseEvent cannot
     * clear the event between the not-ready check and the waiter. */
    int released = 0;
    pthread_mutex_lock(&wait_lock);
    uint32_t result = WAIT_TIMEOUT_;
    for (;;) {
        if (wait_all) {
            int all = 1;
            for (int i = 0; i < count; ++i) if (!object_ready(objects[i], tid)) { all = 0; break; }
            if (all) {
                for (int i = 0; i < count; ++i) object_consume(objects[i], tid);
                result = WAIT_OBJECT_0_;
                break;
            }
        } else {
            int hit = -1;
            for (int i = 0; i < count; ++i) if (object_ready(objects[i], tid)) { hit = i; break; }
            if (hit >= 0) {
                object_consume(objects[hit], tid);
                result = WAIT_OBJECT_0_ + (uint32_t)hit;
                break;
            }
        }
        if (extra && extra(extra_arg)) { result = WAIT_OBJECT_0_ + (uint32_t)count; break; }
        if (!timeout) break;
        loader_state(self, LOADER_IDLE);
        if (!released) {
            self->wait_objects = objects;
            self->wait_count = count;
            void_blocking_begin();
            released = 1;
        }
        int rc = timeout == INFINITE_ ? pthread_cond_wait(&wait_cond, &wait_lock)
                                      : pthread_cond_timedwait(&wait_cond, &wait_lock, &deadline);
        if (rc == ETIMEDOUT) {
            result = WAIT_TIMEOUT_;
            /* One last check: a signal may have raced the timeout. */
            timeout = 0;
        }
    }
    if (released) {
        self->wait_count = 0;
        loader_state(self, LOADER_BUSY);
    }
    pthread_mutex_unlock(&wait_lock);
    if (released) void_blocking_end();
    return result;
}

uint32_t void_wait(int count, const uint32_t *hs, int wait_all, uint32_t timeout)
{
    void_object *objects[64];
    if (count <= 0 || count > 64) { void_set_last_error(ERROR_INVALID_PARAMETER_); return WAIT_FAILED_; }
    for (int i = 0; i < count; ++i) {
        objects[i] = void_handle_get(hs[i], VOID_OBJ_NONE);
        if (!objects[i]) {
            void_log("[void] wait on invalid handle %08X (caller %08X)", hs[i], g_cur_func);
            void_set_last_error(ERROR_INVALID_HANDLE_);
            return WAIT_FAILED_;
        }
    }
    return wait_core(count, objects, wait_all, timeout, NULL, NULL);
}

uint32_t void_wait_extra_cond(int count, const uint32_t *hs, uint32_t timeout, int (*extra)(void *), void *arg)
{
    void_object *objects[64];
    if (count < 0 || count > 63) { void_set_last_error(ERROR_INVALID_PARAMETER_); return WAIT_FAILED_; }
    for (int i = 0; i < count; ++i) {
        objects[i] = void_handle_get(hs[i], VOID_OBJ_NONE);
        if (!objects[i]) { void_set_last_error(ERROR_INVALID_HANDLE_); return WAIT_FAILED_; }
    }
    return wait_core(count, objects, 0, timeout, extra, arg);
}

/* ------------------------------------------------------------- kernel32 */
#define K32 "kernel32.dll"

WINAPI_EXPORT(K32, GetLastError, 0) { return void_get_last_error(); }
WINAPI_EXPORT(K32, SetLastError, 1) { void_set_last_error(ARG(0)); return 0; }
WINAPI_EXPORT(K32, GetCurrentThreadId, 0) { return void_thread_id(); }
WINAPI_EXPORT(K32, GetCurrentThread, 0) { return 0xFFFFFFFEu; }
WINAPI_EXPORT(K32, GetCurrentProcess, 0) { return 0xFFFFFFFFu; }
WINAPI_EXPORT(K32, GetCurrentProcessId, 0) { return 0x100u; }

WINAPI_EXPORT(K32, TlsAlloc, 0)
{
    pthread_mutex_lock(&tls_lock);
    for (uint32_t i = 0; i < TLS_SLOTS; ++i) {
        if (!tls_used[i]) {
            tls_used[i] = 1;
            pthread_mutex_unlock(&tls_lock);
            tls_clear_everywhere(i);
            return i;
        }
    }
    pthread_mutex_unlock(&tls_lock);
    return 0xFFFFFFFFu;              /* TLS_OUT_OF_INDEXES */
}

WINAPI_EXPORT(K32, TlsFree, 1)
{
    uint32_t i = ARG(0);
    if (i >= TLS_SLOTS || !tls_used[i]) { void_set_last_error(ERROR_INVALID_PARAMETER_); return 0; }
    tls_clear_everywhere(i);
    tls_used[i] = 0;
    return 1;
}

WINAPI_EXPORT(K32, TlsGetValue, 1)
{
    uint32_t i = ARG(0);
    if (i >= TLS_SLOTS) { void_set_last_error(ERROR_INVALID_PARAMETER_); return 0; }
    void_set_last_error(0);
    return void_thread_self()->tls[i];
}

WINAPI_EXPORT(K32, TlsSetValue, 2)
{
    uint32_t i = ARG(0);
    if (i >= TLS_SLOTS) { void_set_last_error(ERROR_INVALID_PARAMETER_); return 0; }
    void_thread *t = void_thread_self();
    t->tls[i] = ARG(1);
    if (i < 64) MEM32(t->tib + 0xE10 + 4 * i) = ARG(1);
    return 1;
}

/* Critical sections live in guest memory; contention waits on a generation
 * counter so an unlock between the owner check and the wait is never lost.
 * cs_waiters counts threads parked on it: a waiter registers while it still
 * holds the machine and only then lets it go, and a release runs on the
 * machine too, so a release that sees no waiters skips the wake-up (the
 * game's CRT takes a few thousand uncontended sections a frame). */
static pthread_mutex_t cs_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cs_cond = PTHREAD_COND_INITIALIZER;
static uint64_t cs_generation;
static uint32_t cs_waiters;

static void cs_init(uint32_t cs, uint32_t spin)
{
    MEM32(cs + 0) = 0xFFFFFFFFu;     /* DebugInfo: none, as Windows 8+ leaves it */
    MEM32(cs + 4) = 0xFFFFFFFFu;     /* LockCount: free */
    MEM32(cs + 8) = 0;               /* RecursionCount */
    MEM32(cs + 12) = 0;              /* OwningThread */
    MEM32(cs + 16) = 0;              /* LockSemaphore */
    MEM32(cs + 20) = spin;           /* SpinCount */
}

WINAPI_EXPORT(K32, InitializeCriticalSection, 1) { cs_init(ARG(0), 0); return 0; }
WINAPI_EXPORT(K32, InitializeCriticalSectionAndSpinCount, 2) { cs_init(ARG(0), ARG(1)); return 1; }
WINAPI_EXPORT(K32, DeleteCriticalSection, 1) { MEM32(ARG(0) + 12) = 0; MEM32(ARG(0) + 8) = 0; return 0; }

static void cs_enter(uint32_t cs)
{
    uint32_t tid = void_thread_id();
    for (;;) {
        uint32_t owner = MEM32(cs + 12);
        if (!owner) {
            MEM32(cs + 12) = tid;
            MEM32(cs + 8) = 1;
            MEM32(cs + 4) = 0;
            return;
        }
        if (owner == tid) {
            MEM32(cs + 8) += 1;
            MEM32(cs + 4) += 1;
            return;
        }
        pthread_mutex_lock(&cs_lock);
        uint64_t seen = cs_generation;
        __atomic_add_fetch(&cs_waiters, 1, __ATOMIC_RELEASE);
        pthread_mutex_unlock(&cs_lock);
        void_thread *self = t_self;
        loader_state(self, LOADER_IDLE);       /* the owner may be the thread that waits for the loader */
        void_blocking_begin();
        pthread_mutex_lock(&cs_lock);
        while (cs_generation == seen) pthread_cond_wait(&cs_cond, &cs_lock);
        __atomic_sub_fetch(&cs_waiters, 1, __ATOMIC_RELEASE);
        pthread_mutex_unlock(&cs_lock);
        loader_state(self, LOADER_BUSY);
        void_blocking_end();
    }
}

static void cs_leave(uint32_t cs)
{
    uint32_t tid = void_thread_id();
    if (MEM32(cs + 12) != tid) {
        void_log("[void] LeaveCriticalSection(%08X) by non-owner %u (owner %u, caller %08X)",
            cs, tid, MEM32(cs + 12), g_cur_func);
        return;
    }
    if (--MEM32(cs + 8) == 0) {
        MEM32(cs + 12) = 0;
        MEM32(cs + 4) = 0xFFFFFFFFu;
        if (__atomic_load_n(&cs_waiters, __ATOMIC_ACQUIRE)) {
            pthread_mutex_lock(&cs_lock);
            ++cs_generation;
            pthread_cond_broadcast(&cs_cond);
            pthread_mutex_unlock(&cs_lock);
        }
    } else {
        MEM32(cs + 4) -= 1;
    }
}

WINAPI_EXPORT(K32, EnterCriticalSection, 1) { cs_enter(ARG(0)); return 0; }
WINAPI_EXPORT(K32, LeaveCriticalSection, 1) { cs_leave(ARG(0)); return 0; }
WINAPI_EXPORT(K32, TryEnterCriticalSection, 1)
{
    uint32_t cs = ARG(0), tid = void_thread_id(), owner = MEM32(cs + 12);
    if (owner && owner != tid) return 0;
    cs_enter(cs);
    return 1;
}

/* Interlocked operations run under the machine lock: plain arithmetic is
 * already atomic with respect to every other guest thread. */
WINAPI_EXPORT(K32, InterlockedIncrement, 1) { return ++MEM32(ARG(0)); }
WINAPI_EXPORT(K32, InterlockedDecrement, 1) { return --MEM32(ARG(0)); }
WINAPI_EXPORT(K32, InterlockedExchange, 2) { uint32_t old = MEM32(ARG(0)); MEM32(ARG(0)) = ARG(1); return old; }
WINAPI_EXPORT(K32, InterlockedExchangeAdd, 2) { uint32_t old = MEM32(ARG(0)); MEM32(ARG(0)) = old + ARG(1); return old; }
WINAPI_EXPORT(K32, InterlockedCompareExchange, 3)
{
    uint32_t old = MEM32(ARG(0));
    if (old == ARG(2)) MEM32(ARG(0)) = ARG(1);
    return old;
}

/* Events, mutexes, semaphores. Names are accepted and ignored except for
 * the single-instance mutex the launcher creates, which is process-local. */
static uint32_t create_event(int manual, int initial)
{
    void_object *o = void_object_new(VOID_OBJ_EVENT, 0);
    o->manual_reset = manual;
    o->signaled = initial;
    return void_handle_new(o);
}

WINAPI_EXPORT(K32, CreateEventA, 4) { return create_event(ARG(1) != 0, ARG(2) != 0); }
WINAPI_EXPORT(K32, CreateEventW, 4) { return create_event(ARG(1) != 0, ARG(2) != 0); }

static uint32_t event_op(uint32_t h, int op)
{
    void_object *o = void_handle_get(h, VOID_OBJ_EVENT);
    if (!o) { void_set_last_error(ERROR_INVALID_HANDLE_); return 0; }
    pthread_mutex_lock(&wait_lock);
    if (op) { o->signaled = 1; loader_signaled(o); pthread_cond_broadcast(&wait_cond); }
    else o->signaled = 0;
    pthread_mutex_unlock(&wait_lock);
    if (op == 2) {
        /* PulseEvent: release current waiters, then reset. */
        void_blocking_begin();
        sched_yield();
        void_blocking_end();
        pthread_mutex_lock(&wait_lock);
        o->signaled = 0;
        pthread_mutex_unlock(&wait_lock);
    }
    return 1;
}

WINAPI_EXPORT(K32, SetEvent, 1) { return event_op(ARG(0), 1); }
WINAPI_EXPORT(K32, ResetEvent, 1) { return event_op(ARG(0), 0); }
WINAPI_EXPORT(K32, PulseEvent, 1) { return event_op(ARG(0), 2); }

static uint32_t create_mutex(int initial_owner)
{
    void_object *o = void_object_new(VOID_OBJ_MUTEX, 0);
    if (initial_owner) { o->owner = void_thread_id(); o->recursion = 1; }
    void_set_last_error(0);
    return void_handle_new(o);
}

WINAPI_EXPORT(K32, CreateMutexA, 3) { return create_mutex(ARG(1) != 0); }
WINAPI_EXPORT(K32, CreateMutexW, 3) { return create_mutex(ARG(1) != 0); }
WINAPI_EXPORT(K32, ReleaseMutex, 1)
{
    void_object *o = void_handle_get(ARG(0), VOID_OBJ_MUTEX);
    if (!o) { void_set_last_error(ERROR_INVALID_HANDLE_); return 0; }
    pthread_mutex_lock(&wait_lock);
    if (o->owner != void_thread_id()) { pthread_mutex_unlock(&wait_lock); void_set_last_error(ERROR_NOT_OWNER_); return 0; }
    if (--o->recursion == 0) { o->owner = 0; pthread_cond_broadcast(&wait_cond); }
    pthread_mutex_unlock(&wait_lock);
    return 1;
}

static uint32_t create_semaphore(int initial, int maximum)
{
    void_object *o = void_object_new(VOID_OBJ_SEMAPHORE, 0);
    o->count = initial;
    o->max_count = maximum;
    return void_handle_new(o);
}

WINAPI_EXPORT(K32, CreateSemaphoreA, 4) { return create_semaphore((int)ARG(1), (int)ARG(2)); }
WINAPI_EXPORT(K32, CreateSemaphoreW, 4) { return create_semaphore((int)ARG(1), (int)ARG(2)); }
WINAPI_EXPORT(K32, ReleaseSemaphore, 3)
{
    void_object *o = void_handle_get(ARG(0), VOID_OBJ_SEMAPHORE);
    if (!o) { void_set_last_error(ERROR_INVALID_HANDLE_); return 0; }
    pthread_mutex_lock(&wait_lock);
    int previous = o->count;
    if ((int)ARG(1) <= 0 || previous + (int)ARG(1) > o->max_count) {
        pthread_mutex_unlock(&wait_lock);
        void_set_last_error(0x12Au);  /* ERROR_TOO_MANY_POSTS */
        return 0;
    }
    o->count += (int)ARG(1);
    loader_signaled(o);
    pthread_cond_broadcast(&wait_cond);
    pthread_mutex_unlock(&wait_lock);
    if (ARG(2)) MEM32(ARG(2)) = (uint32_t)previous;
    return 1;
}

WINAPI_EXPORT(K32, WaitForSingleObject, 2)
{
    uint32_t h = ARG(0);
    return void_wait(1, &h, 0, ARG(1));
}

WINAPI_EXPORT(K32, WaitForSingleObjectEx, 3)
{
    uint32_t h = ARG(0);
    return void_wait(1, &h, 0, ARG(1));
}

WINAPI_EXPORT(K32, WaitForMultipleObjects, 4)
{
    uint32_t count = ARG(0), list[64];
    if (!count || count > 64) { void_set_last_error(ERROR_INVALID_PARAMETER_); return WAIT_FAILED_; }
    for (uint32_t i = 0; i < count; ++i) list[i] = MEM32(ARG(1) + 4 * i);
    return void_wait((int)count, list, ARG(2) != 0, ARG(3));
}

static void sleep_ms(uint32_t ms)
{
    if (!ms) {
        if (loader_turn()) return;
        if (machine_contended()) yield_hook();
        else sched_yield();
        return;
    }
    void_thread *self = t_self;
    loader_state(self, LOADER_IDLE);
    void_blocking_begin();
    struct timespec ts = { (time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L };
    while (nanosleep(&ts, &ts) && errno == EINTR) {}
    loader_state(self, LOADER_BUSY);
    void_blocking_end();
}

WINAPI_EXPORT(K32, Sleep, 1) { sleep_ms(ARG(0)); return 0; }
WINAPI_EXPORT(K32, SleepEx, 2) { sleep_ms(ARG(0)); return 0; }
WINAPI_EXPORT(K32, SwitchToThread, 0) { sleep_ms(0); return 1; }

/* ---------------------------------------------------------------- threads */
static void thread_object_destroy(void_object *o) { free(o->data); }

void void_network_thread_cleanup(void);
void d3d_rt_thread_cleanup(void);

static void thread_storage_release(void_thread *t)
{
    pthread_mutex_lock(&threads_lock);
    void_thread **slot = &all_threads;
    while (*slot && *slot != t) slot = &(*slot)->next_thread;
    if (*slot) *slot = t->next_thread;
    for (uint32_t i = 0; i < STATIC_TLS_MODULES; ++i) void_gfree(t->static_tls_alloc[i]);
    void_gfree(t->static_tls);
    if (t->stack_lo) void_vm_free(t->stack_lo, 0, 0x8000u);
    if (t->tib) void_vm_free(t->tib, 0, 0x8000u);
    t->tib = t->stack_lo = t->stack_hi = t->static_tls = 0;
    pthread_mutex_unlock(&threads_lock);
}

static void thread_native_exit(void *arg)
{
    void_thread *t = (void_thread *)arg;
    /* Native exit runs after the guest's detach callbacks and machine leave. */
    void_network_thread_cleanup();
    d3d_rt_thread_cleanup();
    loader_leave(t);
    thread_storage_release(t);
    pthread_mutex_lock(&wait_lock);
    t->object->signaled = 1;
    t->object->count = (int)t->exit_code;
    pthread_cond_broadcast(&wait_cond);
    pthread_mutex_unlock(&wait_lock);
    t_self = NULL;
    void_object_release(t->object);
}

/* Every guest thread waits while another holds the machine, so a holder on a
 * little core stretches everyone's time: on the Helio G90T the Sound.dll
 * stream thread decoded Vorbis on an A55 (cpu_capacity 435 against the A76's
 * 1024) while the main thread waited for the machine. Guest threads run on
 * the biggest cores (cpu_capacity, else the highest maximum frequency).
 * Host threads may inherit their creator's mask; this code does not restore
 * a default mask for the mixer or workers created inside a driver.
 * VOID_BIG_CORES=0 turns this off. */
static cpu_set_t big_cores;
static int big_cores_count;
static pthread_once_t big_cores_once = PTHREAD_ONCE_INIT;
/* VOID_BIG_CORES also takes near (cores within 5 % of the best, the flag
 * file cores-near), none (cores-none) and big (cores-big, the default). */
static const char *big_cores_policy = "big";
static _Atomic int affinity_failures;
static int core_pinning_enabled; /* Immutable after big_cores_once. */
static int core_fight_mode_value; /* 0=off, 1=auto, 2=always */
static core_fight game_thread_fights;
static pthread_mutex_t core_fight_lock = PTHREAD_MUTEX_INITIALIZER;
static __thread cpu_set_t t_pin_observed;
static __thread int t_pin_observed_valid;
/* Process policy is published under core_fight_lock; the epoch also bypasses
 * the measured one-second lazy gate for existing and newly created guests. */
static _Atomic unsigned core_epoch = 1;
static _Atomic uint64_t core_probe_at;
static _Atomic int core_abandoned;
static cpu_set_t core_android_mask;
static int core_android_valid, core_cpu_count, core_monitor_started;
static core_cpu core_hardware[CPU_SETSIZE];
static uint64_t core_pool_moved, core_summary_at, core_summary_since;
static unsigned core_putbacks, core_pin_failures;
static __thread unsigned t_core_epoch, t_core_acquires;
static __thread int t_pin_attempted, t_pin_failed;
static __thread uint64_t t_pin_lifecycle;
/* Recovery is driven by the existing pool monitor, never an acquisition clock.
 * Only retry_ready is read without the policy lock. Candidates aren't epochs
 * until one guest has applied and read back a usable fast mask. */
static _Atomic int core_retry_ready;
static int core_recovering;
static cpu_set_t core_retry_pool;
static unsigned core_retry_failures;
static uint64_t core_retry_at, core_retry_last, core_retry_lifecycle, core_recovered_at;
static char core_inject_seen[PROP_VALUE_MAX];
static unsigned core_inject_left;
static int core_inject_errno;
static void core_learn_locked(uint64_t now);
static void core_summary_locked(uint64_t now);
static unsigned long long core_mask_bits(const cpu_set_t *mask);

/* QA: adb shell setprop debug.homm5.core_pin_fail N:ERRNO:NONCE.
 * Only pool pins on resolved non-HyperOS consume it. A changed nonce rearms;
 * defaults/invalid values are inert. Read at init and by the existing monitor. */
static void core_injection_read(char *value)
{
    value[0] = 0;
    if (void_perf_hyperos_classification() == 0)
        __system_property_get("debug.homm5.core_pin_fail", value);
}

static void core_injection_update_locked(const char *value)
{
    if (!strcmp(core_inject_seen, value)) return;
    snprintf(core_inject_seen, sizeof core_inject_seen, "%s", value);
    unsigned count = 0;
    int error = EINVAL;
    int fields = sscanf(value, "%u:%d", &count, &error);
    core_inject_left = fields >= 1 && count <= 1000 && (error == EINVAL || error == EPERM) ? count : 0;
    core_inject_errno = error;
}

static int core_pool_pin(const cpu_set_t *mask)
{
    if (core_inject_left && void_perf_hyperos_classification() == 0) {
        --core_inject_left;
        errno = core_inject_errno;
        return -1;
    }
    return sched_setaffinity(0, sizeof *mask, mask);
}

static void core_retry_schedule_locked(uint64_t now)
{
    static const unsigned seconds[] = {5, 15, 30, 60, 120};
    unsigned step = core_retry_failures < 5 ? core_retry_failures++ : 4;
    core_retry_last = now;
    core_retry_at = now + (uint64_t)seconds[step] * UINT64_C(1000000000);
    atomic_store_explicit(&core_retry_ready, 0, memory_order_release);
}

/* One restore attempt per guest/epoch even if Android denies it. */
static void core_restore_locked(void)
{
    if (core_android_valid && sched_setaffinity(0, sizeof core_android_mask, &core_android_mask))
        void_log("[cores] fallback restore failed: %s; periodic pinning stopped", strerror(errno));
    t_core_epoch = atomic_load(&core_epoch);
}

static void core_fallback_locked(uint64_t now, const char *reason, int error, const cpu_set_t *requested)
{
    cpu_set_t observed;
    CPU_ZERO(&observed);
    int readable = sched_getaffinity(0, sizeof observed, &observed) == 0;
    core_recovering = 1;
    core_recovered_at = 0;
    core_retry_lifecycle = void_audio_pause_state();
    core_retry_schedule_locked(now);
    big_cores_policy = "android-fallback";
    if (core_android_valid) big_cores = core_android_mask;
    else CPU_ZERO(&big_cores);
    atomic_store(&core_abandoned, 1);
    atomic_fetch_add_explicit(&core_epoch, 1, memory_order_release);
    void_log("[cores] fallback: reason=%s errno=%d requested=%llx observed=%llx readback=%d next-retry=%.3f epoch=%u",
             reason, error, core_mask_bits(requested), core_mask_bits(&observed), readable,
             (double)core_retry_at / 1e9, atomic_load(&core_epoch));
    core_restore_locked();
}

static void core_retry_locked(uint64_t now, uint64_t lifecycle)
{
    atomic_store_explicit(&core_retry_ready, 0, memory_order_release);
    cpu_set_t observed;
    CPU_ZERO(&observed);
    int rc = core_pool_pin(&core_retry_pool), error = rc ? errno : 0;
    int readable = sched_getaffinity(0, sizeof observed, &observed) == 0;
    if (!rc && !readable) error = errno;
    int observed_count = 0;
    for (int i = 0; i < CPU_SETSIZE; ++i) observed_count += CPU_ISSET(i, &observed) != 0;
    int usable = !rc && readable && observed_count != 0;
    for (int i = 0; usable && i < CPU_SETSIZE; ++i)
        if (CPU_ISSET(i, &observed) && !CPU_ISSET(i, &core_retry_pool)) usable = 0;
    if (!usable) {
        ++core_pin_failures;
        core_fallback_locked(now, rc ? "retry-denied" : !readable ? "retry-readback" : "retry-mask", error,
                             &core_retry_pool);
        return;
    }
    big_cores = core_retry_pool;
    big_cores_count = 0;
    for (int i = 0; i < CPU_SETSIZE; ++i) big_cores_count += CPU_ISSET(i, &big_cores) != 0;
    big_cores_policy = "fast-pool";
    core_pool_moved = core_recovered_at = now;
    core_recovering = 0;
    atomic_store(&core_abandoned, 0);
    atomic_fetch_add_explicit(&core_epoch, 1, memory_order_release);
    t_core_epoch = atomic_load(&core_epoch);
    t_pin_attempted = t_pin_observed_valid = 1;
    t_pin_failed = 0;
    t_pin_observed = observed;
    t_pin_lifecycle = lifecycle;
    void_log("[cores] recovered: reason=retry-accepted errno=0 requested=%llx observed=%llx next-retry=none epoch=%u",
             core_mask_bits(&big_cores), core_mask_bits(&observed), atomic_load(&core_epoch));
}

/* Called on this thread after a successful intentional affinity change.
 * Record the applied (possibly cpuset-restricted) mask, including GLES split
 * renewal/restoration, so the next guest pin detects only outside changes. */
void void_guest_affinity_changed(void)
{
    t_pin_observed_valid = sched_getaffinity(0, sizeof t_pin_observed, &t_pin_observed) == 0;
}

enum { NATIVE_SCOPE_DEPTH = 16 };
static __thread cpu_set_t native_scope_saved[NATIVE_SCOPE_DEPTH];
static __thread unsigned char native_scope_valid[NATIVE_SCOPE_DEPTH];
static __thread unsigned native_scope_depth;
static _Atomic int native_scope_mismatch_logged;
static cpu_set_t native_worker_original_mask, offload_cores;
static int native_worker_original_valid, offload_count;
static void big_cores_init(void);
static char core_fight_line[160];
static _Atomic int core_fight_line_ready;

/* Native threads (HyperOS diagnostics, audio) can resolve the core policy before main opens
   homm5.log; the line then reached only logcat. Repeat it once the log file is open. */
void void_core_fight_report(void)
{
    int earlier = atomic_load(&core_fight_line_ready);
    pthread_once(&big_cores_once, big_cores_init);
    if (earlier) void_log("%s", core_fight_line);
}

void void_native_worker_affinity_begin(void)
{
    int saved_errno = errno;
    pthread_once(&big_cores_once, big_cores_init);
    unsigned slot = native_scope_depth++;
    if (slot < NATIVE_SCOPE_DEPTH) {
        native_scope_valid[slot] = native_worker_original_valid &&
            sched_getaffinity(0, sizeof native_scope_saved[slot], &native_scope_saved[slot]) == 0;
        if (native_scope_valid[slot] && sched_setaffinity(0, sizeof native_worker_original_mask,
                                                          &native_worker_original_mask) != 0) {
            if (!atomic_exchange(&native_scope_mismatch_logged, 1))
                void_log("[void] native-scope could not apply the full CPU mask: %s", strerror(errno));
        } else if (!native_scope_valid[slot] && !atomic_exchange(&native_scope_mismatch_logged, 1)) {
            void_log("[void] native-scope could not read the CPU mask");
        }
    } else if (!atomic_exchange(&native_scope_mismatch_logged, 1)) {
        void_log("[void] native-scope nesting limit exceeded");
    }
    errno = saved_errno;
}

void void_native_worker_affinity_end(void)
{
    int saved_errno = errno;
    if (native_scope_depth) {
        unsigned slot = --native_scope_depth;
        if (slot < NATIVE_SCOPE_DEPTH && native_scope_valid[slot]) {
            if (sched_setaffinity(0, sizeof native_scope_saved[slot], &native_scope_saved[slot]) &&
                !atomic_exchange(&native_scope_mismatch_logged, 1))
                void_log("[void] native-scope restore failed: %s", strerror(errno));
            native_scope_valid[slot] = 0;
        }
    }
    errno = saved_errno;
}

void void_native_worker_offload_begin(void)
{
    void_native_worker_affinity_begin();
    if (offload_count && native_worker_original_valid) {
        cpu_set_t actual;
        int set_error = sched_setaffinity(0, sizeof offload_cores, &offload_cores) ? errno : 0;
        if (set_error || sched_getaffinity(0, sizeof actual, &actual) || !CPU_EQUAL(&actual, &offload_cores)) {
            if (!atomic_exchange(&native_scope_mismatch_logged, 1))
                void_log("[void] native-scope offload affinity mismatch%s", set_error ? ": set failed" : "");
        }
    }
}

static long cpu_value(int cpu, const char *name)
{
    char path[96];
    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/%s", cpu, name);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    long value = -1;
    if (fscanf(f, "%ld", &value) != 1) value = -1;
    fclose(f);
    return value;
}

long void_cpu_max_freq(int cpu)
{
    return cpu_value(cpu, "cpufreq/cpuinfo_max_freq");
}

static void big_cores_init(void)
{
    /* PF9 native scopes: every configured CPU (the kernel intersects it with the app's cpuset);
       offload_cores stays empty, so the offload scope uses the same full mask. */
    long configured = sysconf(_SC_NPROCESSORS_CONF);
    CPU_ZERO(&native_worker_original_mask);
    for (long i = 0; i < configured && i < CPU_SETSIZE; ++i) CPU_SET((int)i, &native_worker_original_mask);
    native_worker_original_valid = configured > 0;
    /* Keep PF9's all-configured-CPU creation scopes. F1 fallback separately
     * captures Android's actual mask before any guest has been pinned. */
    core_android_valid = sched_getaffinity(0, sizeof core_android_mask, &core_android_mask) == 0;
    char injection[PROP_VALUE_MAX];
    core_injection_read(injection);
    core_injection_update_locked(injection); /* pthread_once owns initialization. */
    const char *option = getenv("PORT_OPTION_CORE_FIGHT");
    const char *source = getenv("PORT_OPTION_SOURCE_CORE_FIGHT");
    const char *fight = getenv("VOID_GUEST_CORE_FIGHT"), *force = getenv("VOID_GUEST_CORE_POOL");
    int forced = 0;
    int enabled = core_fight_mode(option, fight, force, &forced);
    core_fight_mode_value = enabled ? (forced ? 2 : 1) : 0;
    const char *env = getenv("VOID_BIG_CORES");
    int owner_off = env && (*env == '0' || !strcmp(env, "none") || !strcmp(env, "all"));
    if (owner_off) core_fight_mode_value = 0;
    const char *effective_source = owner_off ? "qa:VOID_BIG_CORES" :
        fight && *fight ? "qa:VOID_GUEST_CORE_FIGHT" :
        force && *force ? "qa:VOID_GUEST_CORE_POOL" : source && *source ? source : "default";
    snprintf(core_fight_line, sizeof core_fight_line, "[cores] core_fight=%s (source: %s)",
             core_fight_mode_value == 2 ? "pool" : core_fight_mode_value ? "auto" : "off", effective_source);
    void_log("%s", core_fight_line);
    atomic_store(&core_fight_line_ready, 1);
    if (env && *env == '0') return;
    int near = env && !strcmp(env, "near");
    if (env && (!strcmp(env, "none") || !strcmp(env, "all"))) { big_cores_policy = "none"; return; }
    if (near) big_cores_policy = "near";
    long value[CPU_SETSIZE];
    int cpus = 0, use_capacity = cpu_value(0, "cpu_capacity") > 0;
    for (; cpus < CPU_SETSIZE; ++cpus) {
        value[cpus] = use_capacity ? cpu_value(cpus, "cpu_capacity") : void_cpu_max_freq(cpus);
        if (value[cpus] <= 0) break;
    }
    long best = 0, worst = 0;
    for (int i = 0; i < cpus; ++i) {
        if (value[i] > best) best = value[i];
        if (!worst || value[i] < worst) worst = value[i];
    }
    if (cpus < 2 || best == worst) return;       /* homogeneous or unknown: leave the scheduler alone */
    CPU_ZERO(&big_cores);
    /* cores-near: also the cores within 5 % of the best (CPU4-6 996 beside CPU7 1024). */
    long floor = near ? best - best / 20 : best;
    for (int i = 0; i < cpus; ++i) if (value[i] >= floor) { CPU_SET(i, &big_cores); ++big_cores_count; }
    core_pinning_enabled = big_cores_count != 0;
    char list[64] = "";
    for (int i = 0, n = 0; i < cpus && n < 56; ++i)
        if (CPU_ISSET(i, &big_cores)) n += snprintf(list + n, sizeof list - (size_t)n, "%s%d", n ? "," : "", i);
    void_log("[void] guest threads run on cpus %s (%s %ld; others %ld)", list,
        use_capacity ? "capacity" : "max frequency", best, worst);
    if (core_fight_mode_value) {
        core_cpu_count = (int)(configured < CPU_SETSIZE ? configured : CPU_SETSIZE);
        if (core_cpu_count < cpus) core_cpu_count = cpus;
        for (int i = 0; i < core_cpu_count; ++i) {
            core_hardware[i].capacity = cpu_value(i, "cpu_capacity");
            core_hardware[i].max_freq = void_cpu_max_freq(i);
            core_hardware[i].scaling_max_freq = cpu_value(i, "cpufreq/scaling_max_freq");
            core_hardware[i].online = cpu_value(i, "online") != 0;
        }
    }
}

/* Called only with the policy lock. Empty sysfs selections retain the last
 * usable mask. Offline removal bypasses the five-second clock hysteresis. */
static void core_pool_update_locked(const core_cpu *table, uint64_t now)
{
    unsigned char selected[CPU_SETSIZE];
    cpu_set_t pool;
    CPU_ZERO(&pool);
    int count = (int)core_pool_select(table, (size_t)core_cpu_count, selected), offline = 0;
    for (int i = 0; i < core_cpu_count; ++i) {
        if (selected[i]) CPU_SET(i, &pool);
        if (CPU_ISSET(i, &big_cores) && !table[i].online) offline = 1;
    }
    if (!count || (CPU_EQUAL(&pool, &big_cores) && !strcmp(big_cores_policy, "fast-pool"))) return;
    if (!strcmp(big_cores_policy, "fast-pool") && !offline && now - core_pool_moved < CORE_POOL_PAUSE_NS) return;
    big_cores = pool;
    big_cores_count = count;
    big_cores_policy = "fast-pool";
    core_pool_moved = now;
    atomic_fetch_add_explicit(&core_epoch, 1, memory_order_release);
    void_log("[cores] pool: policy=fast-pool mask=%llx cpus=%d offline-removal=%d epoch=%u",
             core_mask_bits(&pool), count, offline, atomic_load(&core_epoch));
}

/* sysfs I/O always happens outside the policy lock and guest machine. */
static void core_refresh_once(void)
{
    uint64_t now = 0;
    if (void_perf_hyperos_classification() == 0) {
        now = now_ns();
        char injection[PROP_VALUE_MAX];
        core_injection_read(injection);
        uint64_t lifecycle = void_audio_pause_state();
        pthread_mutex_lock(&core_fight_lock);
        core_injection_update_locked(injection);
        if (core_recovered_at && now - core_recovered_at >= UINT64_C(120000000000)) {
            core_retry_failures = 0; /* A stable recovery earns the short initial cooldown again. */
            core_recovered_at = 0;
        }
        if (core_recovering) {
            if (lifecycle != core_retry_lifecycle && !(lifecycle & 1u)) {
                uint64_t soon = now + UINT64_C(1000000000);
                uint64_t floor = core_retry_last + UINT64_C(5000000000);
                if (soon < floor) soon = floor;
                if (soon < core_retry_at) {
                    core_retry_at = soon;
                    void_log("[cores] retry: reason=foreground errno=0 requested=0 observed=0 next-retry=%.3f",
                             (double)core_retry_at / 1e9);
                }
            }
            core_retry_lifecycle = lifecycle;
            core_summary_locked(now);
            int waiting = !core_android_valid || (lifecycle & 1u) || now < core_retry_at ||
                atomic_load_explicit(&core_retry_ready, memory_order_relaxed);
            pthread_mutex_unlock(&core_fight_lock);
            if (waiting) return;
        } else pthread_mutex_unlock(&core_fight_lock);
    }
    core_cpu table[CPU_SETSIZE];
    for (int i = 0; i < core_cpu_count; ++i) {
        table[i] = core_hardware[i];
        table[i].scaling_max_freq = cpu_value(i, "cpufreq/scaling_max_freq");
        table[i].online = cpu_value(i, "online") != 0;
    }
    pthread_mutex_lock(&core_fight_lock);
    if (!atomic_load(&core_abandoned)) core_pool_update_locked(table, now_ns());
    else if (core_recovering && now >= core_retry_at && !(void_audio_pause_state() & 1u) &&
             !atomic_load_explicit(&core_retry_ready, memory_order_relaxed)) {
        unsigned char selected[CPU_SETSIZE];
        int count = (int)core_pool_select(table, (size_t)core_cpu_count, selected);
        CPU_ZERO(&core_retry_pool);
        for (int i = 0; i < core_cpu_count; ++i) if (selected[i]) CPU_SET(i, &core_retry_pool);
        if (count) {
            /* Publishing one token doesn't change the global policy or epoch. */
            atomic_store_explicit(&core_retry_ready, 1, memory_order_release);
            void_log("[cores] retry: reason=trial-ready errno=0 requested=%llx observed=0 next-retry=guest",
                     core_mask_bits(&core_retry_pool));
        } else {
            core_retry_schedule_locked(now);
            void_log("[cores] retry: reason=no-fast-cpus errno=0 requested=0 observed=0 next-retry=%.3f",
                     (double)core_retry_at / 1e9);
        }
    }
    pthread_mutex_unlock(&core_fight_lock);
}

static void *core_monitor(void *unused)
{
    (void)unused;
    if (native_worker_original_valid)
        sched_setaffinity(0, sizeof native_worker_original_mask, &native_worker_original_mask);
    while (!atomic_load(&core_abandoned) || void_perf_hyperos_classification() == 0) {
        core_refresh_once();
        struct timespec delay = {1, 0};
        while (nanosleep(&delay, &delay) && errno == EINTR) {}
    }
    return NULL;
}

static void core_learn_locked(uint64_t now)
{
    game_thread_fights.sticky = 1;
    void_log("[cores] fight: corrections=%u window=10s forced=%d", game_thread_fights.count, core_fight_mode_value == 2);
    core_pool_update_locked(core_hardware, now);
    if (!core_monitor_started) {
        pthread_t thread;
        core_monitor_started = 1; /* Failed creation must not become a hot retry. */
        int error = pthread_create(&thread, NULL, core_monitor, NULL);
        if (!error) pthread_detach(thread);
        else void_log("[cores] monitor unavailable: %s; retaining cached pool", strerror(error));
    }
}

static void core_summary_locked(uint64_t now)
{
    if (!core_summary_at) {
        core_summary_since = now;
        core_summary_at = now + UINT64_C(60000000000);
    } else if (now >= core_summary_at) {
        double seconds = (double)(now - core_summary_since) / 1e9;
        void_log("[cores] summary: policy=%s mask=%llx learned=%d put-backs=%u put-backs/min=%.1f pin-failures=%u epoch=%u",
                 !strcmp(big_cores_policy, "big") ? "prime" : big_cores_policy,
                 core_mask_bits(&big_cores), game_thread_fights.sticky, core_putbacks,
                 60.0 * core_putbacks / seconds, core_pin_failures, atomic_load(&core_epoch));
        core_putbacks = core_pin_failures = 0;
        core_summary_since = now;
        core_summary_at = now + UINT64_C(60000000000);
    }
}

static unsigned long long core_mask_bits(const cpu_set_t *mask)
{
    unsigned long long bits = 0;
    for (int i = 0; i < 64 && i < CPU_SETSIZE; ++i) if (CPU_ISSET(i, mask)) bits |= 1ull << i;
    return bits;
}

uint64_t void_big_cores_mask(const char **policy)
{
    pthread_once(&big_cores_once, big_cores_init);
    pthread_mutex_lock(&core_fight_lock);
    uint64_t mask = 0;
    for (int i = 0; i < 64 && i < CPU_SETSIZE; ++i) if (CPU_ISSET(i, &big_cores)) mask |= 1ull << i;
    if (policy) *policy = big_cores_count ?
        (!strcmp(big_cores_policy, "big") ? "prime" : big_cores_policy) : "none";
    int count = big_cores_count;
    pthread_mutex_unlock(&core_fight_lock);
    return count ? mask : 0;
}

/* C1: the result of each pin; a failure is logged once per thread (at most 32 threads), the mask
 * actually applied after the thread's first pin. */
static __thread int t_affinity_reported;

static void pin_checked(int rc, int err)
{
    if (t_slot < GUEST_SLOTS && (atomic_load_explicit(&guest_slots[t_slot].rc, memory_order_relaxed) != rc ||
                                 atomic_load_explicit(&guest_slots[t_slot].err, memory_order_relaxed) != err)) {
        atomic_store(&guest_slots[t_slot].rc, rc);
        atomic_store(&guest_slots[t_slot].err, err);
    }
    if (t_affinity_reported || (rc && atomic_fetch_add(&affinity_failures, 1) > 32)) return;
    t_affinity_reported = 1;
    cpu_set_t now;
    CPU_ZERO(&now);
    unsigned long long applied = 0, wanted = 0;
    if (!sched_getaffinity(0, sizeof now, &now))
        for (int i = 0; i < 64 && i < CPU_SETSIZE; ++i) if (CPU_ISSET(i, &now)) applied |= 1ull << i;
    for (int i = 0; i < 64 && i < CPU_SETSIZE; ++i) if (CPU_ISSET(i, &big_cores)) wanted |= 1ull << i;
    char name[16] = "";
    prctl(PR_GET_NAME, name, 0, 0, 0);
    if (rc) void_log("[void] affinity of %d (%s): %llx rejected: %s; now %llx", t_tid, name, wanted, strerror(err), applied);
    else void_log("[void] affinity of %d (%s): %llx, now %llx", t_tid, name, wanted, applied);
}

/* Lazy renewal of the pins (void_pin_renewal_lazy, set by an engine that wants it: Tribes of the East's
 * fmod_output.c): a thread is pinned again when the activity's lifecycle moved on (Android may reset
 * affinity then; void_audio_pause_state counts the transitions) or a second after its last pin, not at every
 * acquisition of the machine: sched_setaffinity was 7-8 % of FMOD's mixer thread and a syscall per hand-over
 * of the game's thread (the test tablet profile, 2026-11-21). Off: every acquisition pins, as before. */
static _Atomic int pin_renewal_lazy;
void void_pin_renewal_lazy(int on) { atomic_store(&pin_renewal_lazy, on != 0); }

static int pin_still_fresh(void)
{
    static __thread uint64_t epoch = UINT64_MAX, pinned_ns;
    if (!atomic_load_explicit(&pin_renewal_lazy, memory_order_relaxed)) return 0;
    struct timespec coarse;
    clock_gettime(CLOCK_MONOTONIC_COARSE, &coarse);
    uint64_t now = (uint64_t)coarse.tv_sec * 1000000000ull + (uint64_t)coarse.tv_nsec;
    uint64_t current = void_audio_pause_state() >> 1;
    if (current == epoch && now - pinned_ns < 1000000000ull) return 1;
    epoch = current;
    pinned_ns = now;
    return 0;
}

static void pin_guest_thread(void)
{
    pthread_once(&big_cores_once, big_cores_init);
    if (t_slot < 0) slot_register();
    if (!core_pinning_enabled) return;
    /* The mask changes under the policy lock; the hot path only reads its
     * published epoch, never the mutable mask itself. */
    unsigned epoch = atomic_load_explicit(&core_epoch, memory_order_acquire);
    int current = t_core_epoch == epoch;
    /* Restored fallback needs neither a clock nor a syscall. Only the monitor
     * can publish a retry token; the policy lock then selects one guest. */
    int abandoned = atomic_load(&core_abandoned);
    if (abandoned && void_perf_hyperos_classification() == 0 && current &&
        !atomic_load_explicit(&core_retry_ready, memory_order_acquire)) return;
    uint64_t lifecycle = void_audio_pause_state() >> 1;
    int established = t_pin_attempted && current && t_pin_lifecycle == lifecycle;
    uint64_t now = core_fight_mode_value ? now_ns() : 0;
    int sampled = 0, outside = 0;
    if (core_fight_mode_value && established && !abandoned) {
        /* At most 100 getcpu syscalls/s in total, shared across every guest
         * thread. Stable kernel clipping and intentional renderer split masks
         * are compared against the last accepted mask, never the requested one. */
        uint64_t probe = atomic_load_explicit(&core_probe_at, memory_order_relaxed);
        if (now >= probe && atomic_compare_exchange_strong_explicit(&core_probe_at, &probe,
                now + UINT64_C(10000000), memory_order_relaxed, memory_order_relaxed)) {
            int cpu = sched_getcpu();
            sampled = 1;
            outside = t_pin_observed_valid && cpu >= 0 && cpu < CPU_SETSIZE && !CPU_ISSET(cpu, &t_pin_observed);
        }
    }
    int periodic = core_fight_mode_value && !(++t_core_acquires & 255u);
    int fresh = pin_still_fresh();
    /* F1 adds a cheap mask inspection every 256 acquisitions; keep the measured
     * lazy renewal (7-8% mixer cost for unconditional sets) on healthy threads. */
    if (current && !abandoned && fresh && !outside && !periodic && !(sampled && t_pin_failed)) return;
    pthread_mutex_lock(&core_fight_lock);
    epoch = atomic_load(&core_epoch);
    current = t_core_epoch == epoch;
    established = t_pin_attempted && current && t_pin_lifecycle == lifecycle;
    if (!big_cores_count) { pthread_mutex_unlock(&core_fight_lock); return; }
    if (core_fight_mode_value) core_summary_locked(now);
    if (core_fight_mode_value == 2 && !game_thread_fights.sticky) core_learn_locked(now);
    if (atomic_load(&core_abandoned)) {
        if (core_recovering && (void_audio_pause_state() & 1u))
            atomic_store_explicit(&core_retry_ready, 0, memory_order_release);
        if (core_recovering && atomic_load_explicit(&core_retry_ready, memory_order_relaxed)) {
            core_retry_locked(now, lifecycle);
            pthread_mutex_unlock(&core_fight_lock);
            return;
        }
        /* Apply Android's mask at most once per thread, including new guests.
         * A denied restore is logged and never retried periodically. */
        if (t_core_epoch != atomic_load(&core_epoch)) {
            int rc = core_android_valid ? sched_setaffinity(0, sizeof core_android_mask, &core_android_mask) : 0;
            if (rc) void_log("[cores] fallback restore failed: %s; periodic pinning stopped", strerror(errno));
            t_core_epoch = atomic_load(&core_epoch);
        }
        pthread_mutex_unlock(&core_fight_lock);
        return;
    }
    int changed = 0;
    if (core_fight_mode_value && established && (periodic || !fresh || outside)) {
        cpu_set_t actual;
        if (!sched_getaffinity(0, sizeof actual, &actual)) {
            changed = t_pin_observed_valid && !CPU_EQUAL(&actual, &t_pin_observed);
            /* A sample outside a stably accepted mask alone is not a fight. */
            outside = outside && changed;
        } else outside = 0;
    }
    int publish = t_core_epoch != atomic_load(&core_epoch);
    if (!publish && fresh && !changed && !outside && !(sampled && t_pin_failed)) {
        pthread_mutex_unlock(&core_fight_lock);
        return;
    }
    int rc = !strcmp(big_cores_policy, "fast-pool") ? core_pool_pin(&big_cores) :
        sched_setaffinity(0, sizeof big_cores, &big_cores), err = rc ? errno : 0;
    pin_checked(rc, err);
    if (!rc) void_guest_affinity_changed();
    if (rc && !t_pin_failed && core_fight_mode_value)
        void_log("[cores] pin failed: %s; observing corrections", strerror(err));
    t_pin_failed = rc != 0;
    t_pin_attempted = 1;
    t_pin_lifecycle = lifecycle;
    t_core_epoch = atomic_load(&core_epoch);
    if (core_fight_mode_value) {
        if (rc) ++core_pin_failures;
        /* Count failed attempts even without a readable/previous accepted mask.
         * Successful initial, lifecycle and epoch pins are not corrections. */
        int correction = rc || (established && changed);
        if (correction) {
            ++core_putbacks;
            if (!game_thread_fights.sticky && core_fight_note(&game_thread_fights, now)) {
                core_learn_locked(now);
                if (!strcmp(big_cores_policy, "fast-pool")) {
                    rc = core_pool_pin(&big_cores);
                    err = rc ? errno : 0;
                    pin_checked(rc, err);
                    if (!rc) void_guest_affinity_changed();
                    else ++core_pin_failures;
                    t_pin_failed = rc != 0;
                    t_core_epoch = atomic_load(&core_epoch);
                }
            }
        }
        if (rc && game_thread_fights.sticky && !strcmp(big_cores_policy, "fast-pool")) {
            if (void_perf_hyperos_classification() == 0) {
                cpu_set_t requested = big_cores;
                core_fallback_locked(now, "pool-denied", err, &requested);
                pthread_mutex_unlock(&core_fight_lock);
                return;
            }
            atomic_store(&core_abandoned, 1);
            big_cores_policy = "android-fallback";
            if (core_android_valid) big_cores = core_android_mask;
            else CPU_ZERO(&big_cores);
            atomic_fetch_add_explicit(&core_epoch, 1, memory_order_release);
            void_log("[cores] fallback: policy=android-fallback; pool rejected; restore Android mask once; stop periodic pinning");
            if (core_android_valid && sched_setaffinity(0, sizeof core_android_mask, &core_android_mask))
                void_log("[cores] fallback restore failed: %s; periodic pinning stopped", strerror(errno));
            t_core_epoch = atomic_load(&core_epoch);
        }
    }
    pthread_mutex_unlock(&core_fight_lock);
}

/* Names for traces and vendor heuristics: h5-<module>-<id>, by the module of the entry point. */
static void name_guest_thread(const void_thread *t)
{
    static const struct { const char *module, *tag; } modules[] = {
        {"fmod.dll", "fmod"}, {"granny2.dll", "granny"}, {"um.dll", "um"}, {"msvcr71.dll", "crt"},
        {"libcurl.dll", "curl"} };
    const char *tag = "game";
    for (size_t i = 0; i < sizeof modules / sizeof *modules; ++i) {
        uint32_t base = void_module_handle(modules[i].module);
        if (!base || !void_vm_readable(base + 0x3C, 4)) continue;
        uint32_t header = base + MEM32(base + 0x3C);
        if (!void_vm_readable(header + 0x50, 4)) continue;
        if (t->start >= base && t->start - base < MEM32(header + 0x50)) { tag = modules[i].tag; break; }
    }
    char name[16];
    snprintf(name, sizeof name, "h5-%s-%u", tag, (unsigned)(t->id & 0xFFFFu));
    pthread_setname_np(pthread_self(), name);
}

static void *thread_main(void *arg)
{
    void_thread *t = (void_thread *)arg;
    thread_bind(t);
    name_guest_thread(t);
    pin_guest_thread();
    if (t->suspended) {
        pthread_mutex_lock(&wait_lock);
        while (t->suspended) pthread_cond_wait(&wait_cond, &wait_lock);
        pthread_mutex_unlock(&wait_lock);
    }
    void_machine_enter();
    if (!setjmp(t->exit_jb)) {
        t->exit_armed = 1;
        uint32_t args[1] = { t->param };
        g_esp = t->stack_hi - 0x100;
        g_fs_base = t->tib;
        tls_thread_callbacks(2);            /* DLL_THREAD_ATTACH */
        t->exit_code = void_call_guest(t->start, 1, args, 2);
    }
    t->exit_armed = 0;
    g_esp = t->stack_hi - 0x100;
    g_fs_base = t->tib;
    tls_thread_callbacks(3);                /* DLL_THREAD_DETACH, including ExitThread */
    VLOG("[void] guest thread %u exits with %u", t->id, t->exit_code);
    void_machine_leave();
    return NULL;
}

WINAPI_EXPORT(K32, CreateThread, 6)
{
    uint32_t stack = ARG(1), start = ARG(2), param = ARG(3), flags = ARG(4), tid_out = ARG(5);
    void_thread *t = thread_new((flags & 0x10000u) ? stack : (stack > GUEST_STACK_DEFAULT ? stack : 0));
    t->start = start;
    t->param = param;
    t->guest_owned = 1;
    t->suspended = (flags & 4u) != 0;     /* CREATE_SUSPENDED */
    t->object = void_object_new(VOID_OBJ_THREAD, 0);
    t->object->data = t;
    t->object->destroy = thread_object_destroy;
    t->object->refs = 2;                  /* the handle and the running thread */
    uint32_t handle = void_handle_new(t->object);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, HOST_STACK_SIZE);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t->pt, &attr, thread_main, t)) {
        pthread_attr_destroy(&attr);
        void_handle_close(handle);
        thread_storage_release(t);
        void_object_release(t->object);
        void_set_last_error(ERROR_NOT_ENOUGH_MEMORY_);
        return 0;
    }
    pthread_attr_destroy(&attr);
    if (tid_out) MEM32(tid_out) = t->id;
    VLOG("[void] CreateThread start=%08X param=%08X id=%u handle=%08X%s", start, param, t->id, handle,
        t->suspended ? " suspended" : "");
    return handle;
}

WINAPI_EXPORT(K32, ResumeThread, 1)
{
    void_object *o = void_handle_get(ARG(0), VOID_OBJ_THREAD);
    if (!o || !o->data) return 0xFFFFFFFFu;
    void_thread *t = (void_thread *)o->data;
    pthread_mutex_lock(&wait_lock);
    uint32_t previous = (uint32_t)t->suspended;
    t->suspended = 0;
    pthread_cond_broadcast(&wait_cond);
    pthread_mutex_unlock(&wait_lock);
    return previous;
}

RAW_EXPORT(K32, ExitThread)
{
    void_thread *t = void_thread_self();
    t->exit_code = ARG(0);
    if (!t->exit_armed) void_fatal("ExitThread on a thread without a guest root frame");
    void_eh_reset_thread();
    longjmp(t->exit_jb, 1);
}

WINAPI_EXPORT(K32, GetExitCodeThread, 2)
{
    void_object *o = void_handle_get(ARG(0), VOID_OBJ_THREAD);
    if (!o) { void_set_last_error(ERROR_INVALID_HANDLE_); return 0; }
    pthread_mutex_lock(&wait_lock);
    uint32_t code = o->signaled ? (uint32_t)o->count : 259u;   /* STILL_ACTIVE */
    pthread_mutex_unlock(&wait_lock);
    MEM32(ARG(1)) = code;
    return 1;
}

WINAPI_EXPORT(K32, TerminateThread, 2)
{
    void_log("[void] TerminateThread(%08X, %u) requested by %08X: unsupported, ignored", ARG(0), ARG(1), g_cur_func);
    return 0;
}

WINAPI_EXPORT(K32, GetThreadPriority, 1) { return 0; }
WINAPI_EXPORT(K32, SetThreadPriority, 2) { return 1; }
WINAPI_EXPORT(K32, SetThreadAffinityMask, 2) { return 1; }
WINAPI_EXPORT(K32, SetThreadIdealProcessor, 2) { return 0; }

WINAPI_EXPORT(K32, DuplicateHandle, 7)
{
    uint32_t source = ARG(1), target_out = ARG(3), options = ARG(6);
    uint32_t h;
    if (source == 0xFFFFFFFEu) {
        void_object *o = void_thread_self()->object;
        pthread_mutex_lock(&handle_lock);
        ++o->refs;
        pthread_mutex_unlock(&handle_lock);
        h = void_handle_new(o);
    } else if (source == 0xFFFFFFFFu) {
        void_object *o = void_object_new(VOID_OBJ_PROCESS, 0);
        h = void_handle_new(o);
    } else {
        h = void_handle_dup(source);
    }
    if (!h) { void_set_last_error(ERROR_INVALID_HANDLE_); return 0; }
    if (options & 1u) void_handle_close(source);   /* DUPLICATE_CLOSE_SOURCE */
    if (target_out) MEM32(target_out) = h;
    return 1;
}

WINAPI_EXPORT(K32, CloseHandle, 1)
{
    uint32_t h = ARG(0);
    if (h == 0xFFFFFFFEu || h == 0xFFFFFFFFu) return 1;
    if (!void_handle_close(h)) {
        void_set_last_error(ERROR_INVALID_HANDLE_);
        return 0;
    }
    return 1;
}

void void_threads_init(void)
{
    recomp_yield_hook = yield_hook;
}

/* The thread that runs the game's entry point. */
void void_thread_bind_main(void)
{
    void_thread *t = void_thread_self();
    (void)t;
}

void void_thread_exit_current_for_process(void) {}
