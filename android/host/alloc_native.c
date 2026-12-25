/* Native fast paths of the game's small-block allocator (all editions).
 *
 * 0x008791F0 (jmp 0x00878FD0, cdecl alloc(size)) and 0x00879240 (jmp 0x008790B0, cdecl free(p)) are the
 * hottest leaves of the combat-AI hitches on the RMX3851 (4-5.5 % self, gen47 m17). On the thread whose
 * TLS block has the "owner" flag ([[fs:0x2C] + [0x010E5674]*4] + 4 != 0) both are lock-free list
 * operations on 32 size buckets (heads at 0x00FEA940, region -> bucket bytes at 0x00FEA740):
 *
 *   alloc fast A: size == last size [0x00F443E8] and the last bucket [0x00FEAB30] has a block: pop it.
 *                 eax = block, ecx = bucket slot, edx = next; flags test eax,eax.
 *   alloc fast B: size 0 (as 1) or 1..0x8000, allocator ready ([0x00FEAB28] != 0), bucket non-empty:
 *                 [0x00F443E8] = size, pop, [0x00FEAB30] = bucket slot; eax = block, ecx = slot, edx kept;
 *                 flags test eax,eax (0x00878CDE test ebp,ebp with ebp = block).
 *   free fast:    p in [base, base + 0x20000000]: frees counter [0x00FEAB2C] += 1 (a multiple of 0x1000
 *                 drains the cross-thread list under the spin lock: lifted), push p on the bucket of its
 *                 1 MB region; eax = bucket slot, ecx = counter, edx = old head; flags test ecx,0xFFF.
 *   free NULL:    p < base and p == 0: al = 1, flags test al,al.
 *
 * Everything else (other threads, refills, large blocks, the drain, an uninitialised allocator) runs the
 * lifted body before any guest write, so the guest-visible state is the original's. The only difference is
 * the scratch the lifted code pushes below the final esp (dead stack).
 * Flag files in the userdata folder: `alloc_native_off` (lifted only), `alloc_native_check` (plan natively,
 * run the lifted body, compare registers and the planned memory words). */
#include "host.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#if defined(__clang__)
#define ALLOC_COLD __attribute__((noinline,cold))
#elif defined(_MSC_VER)
#define ALLOC_COLD __declspec(noinline)
#else
#define ALLOC_COLD
#endif


#define ALLOC_LAST_SIZE   0x00F443E8u
#define ALLOC_TLS_INDEX   0x010E5674u
#define ALLOC_LAST_BUCKET 0x00FEAB30u
#define ALLOC_BASE        0x00FEAB28u
#define ALLOC_FREES       0x00FEAB2Cu
#define ALLOC_HEADS       0x00FEA940u
#define ALLOC_REGION      0x00FEA740u

void sub_008791F0_lifted(void);
void sub_00879240_lifted(void);
#ifndef HOMM5_LEGACY_UI
/* Builder emits these separate, unprofiled references with exit flags rooted.
 * Weak declarations keep a release build linkable before the builder patch is
 * integrated; missing references remain an explicit checker failure. */
void sub_008791F0_checkref(void) __attribute__((weak));
void sub_00879240_checkref(void) __attribute__((weak));
#endif

#ifdef HOMM5_LEGACY_UI
#define ALLOC_OWNER_OFFSET 8u
/* Exact-count edition layout anchor: Vanilla returns the popped next pointer in EDX. */
#define ALLOC_POP_EDX g_edx
static int legacy_allocator_valid(void)
{
    const uint32_t alloc = 0x008791F0u, free_entry = 0x00879240u;
    const uint32_t alloc_body = 0x00878FD0u, free_body = 0x008790B0u;
    return void_vm_readable(alloc, 5) && void_vm_readable(free_entry, 5) &&
        MEM8(alloc) == 0xE9 && alloc + 5u + MEM32(alloc + 1u) == alloc_body &&
        MEM8(free_entry) == 0xE9 && free_entry + 5u + MEM32(free_entry + 1u) == free_body &&
        void_vm_readable(alloc_body, 18) && void_vm_readable(free_body, 16) &&
        !memcmp((const void *)ADDR(alloc_body), "\x53\x8b\x5c\x24\x08\x39\x1d", 7) &&
        MEM32(alloc_body + 7u) == ALLOC_LAST_SIZE &&
        !memcmp((const void *)ADDR(alloc_body + 11u), "\x56\x8b\x35", 3) &&
        MEM32(alloc_body + 14u) == ALLOC_TLS_INDEX &&
        !memcmp((const void *)ADDR(free_body), "\x55\x8b\xec\x56\x8b\x75\x08\x57\x8b\x3d", 10) &&
        MEM32(free_body + 10u) == ALLOC_BASE;
}
#else
#define ALLOC_OWNER_OFFSET 4u
#define ALLOC_POP_EDX g_edx
#endif

static int mode;   /* 0 not read, 1 native, 2 check, -1 off */
static struct { uint64_t allocs, alloc_fast, frees, free_fast, mismatches, flag_diffs; } stats;
static time_t next_report;

struct plan {
    uint32_t eax, ecx, edx;
    uint32_t fk, fa, fb;
    int writes;
    uint32_t addr[3], val[3];
};

static ALLOC_COLD void read_mode(void)
{
    char path[512];
#ifdef HOMM5_LEGACY_UI
    if (!legacy_allocator_valid()) {
        mode = -1;
        void_log("[alloc-native] legacy signature mismatch; lifted fallback");
        return;
    }
#endif
    snprintf(path, sizeof path, "%s/alloc_native_off", void_data_dir());
    if (!access(path, F_OK)) mode = -1;
    else {
        snprintf(path, sizeof path, "%s/alloc_native_check", void_data_dir());
        mode = access(path, F_OK) ? 1 : 2;
    }
    void_log("[alloc-native] %s", mode < 0 ? "off (alloc_native_off)" : mode == 2 ? "native (check mode)" : "native");
}

static ALLOC_COLD void report_slow(void)
{
    const time_t now = time(NULL);
    if (now < next_report) return;
    next_report = now + 600;
    void_log("[alloc-native] allocs %llu fast %llu, frees %llu fast %llu, mismatches %llu, flag diffs %llu",
             (unsigned long long)stats.allocs, (unsigned long long)stats.alloc_fast,
             (unsigned long long)stats.frees, (unsigned long long)stats.free_fast,
             (unsigned long long)stats.mismatches, (unsigned long long)stats.flag_diffs);
}

static inline void report(void)
{
    if ((stats.allocs & 0xFFFFFu) == 0) report_slow();
}

static inline int owner_thread(void)
{
    return MEM32(MEM32(MEM32(FS_BASE + 0x2Cu) + MEM32(ALLOC_TLS_INDEX) * 4u) + ALLOC_OWNER_OFFSET) != 0;
}

/* 0x00878C90: bucket of a size 1..0x8000. */
static inline uint32_t bucket_of(uint32_t size)
{
    if (size <= 8u) return 0;
    uint32_t v = (size - 1u) | 7u, b = 0;
    if (v & 0x7E00u) { v >>= 8; b = 16; }
    if (v & 0x1E0u) { v >>= 4; b += 8; }
    if (v & 0x18u) { v >>= 2; b += 4; }
    if (v & 4u) { v >>= 1; b += 2; }
    return b + v - 6u;
}

static int plan_alloc(uint32_t size, struct plan *p)
{
    uint32_t slot, head;
    if (MEM32(ALLOC_LAST_SIZE) == size && owner_thread() && (head = MEM32(slot = MEM32(ALLOC_LAST_BUCKET))) != 0) {
        const uint32_t next = MEM32(head);
        p->eax = head; p->ecx = slot; p->edx = next;
        p->fk = FK_TEST; p->fa = head; p->fb = head;
        p->writes = 1; p->addr[0] = slot; p->val[0] = next;
        return 1;
    }
    uint32_t m = size;
    if (size - 1u > 0x7FFFu) {
        if (size != 0) return 0;
        m = 1;
    }
    if (MEM32(ALLOC_BASE) == 0 || !owner_thread()) return 0;
    slot = ALLOC_HEADS + bucket_of(m) * 4u;
    head = MEM32(slot);
    if (!head) return 0;
    const uint32_t next = MEM32(head);
    /* ecx: 0x00878C90 pushes ecx, stores the bucket slot into that word ([esp+0xC]) and pops it at the end */
    p->eax = head; p->ecx = slot; p->edx = ALLOC_POP_EDX;
    p->fk = FK_TEST; p->fa = head; p->fb = head;
    p->writes = 3;
    p->addr[0] = ALLOC_LAST_SIZE; p->val[0] = m;
    p->addr[1] = slot; p->val[1] = next;
    p->addr[2] = ALLOC_LAST_BUCKET; p->val[2] = slot;
    return 1;
}

static int plan_free(uint32_t ptr, struct plan *p)
{
    const uint32_t base = MEM32(ALLOC_BASE);
    if (!base) return 0;
    if (ptr < base || ptr > base + 0x20000000u) {
        if (ptr != 0) return 0;
        p->eax = (g_eax & ~0xFFu) | 1u; p->ecx = g_ecx; p->edx = g_edx;
        p->fk = FK_NARROW(FK_TEST, 24); p->fa = 1u << 24; p->fb = 1u << 24;
        p->writes = 0;
        return 1;
    }
    if (!owner_thread()) return 0;
    const uint32_t count = MEM32(ALLOC_FREES) + 1u;
    if (!(count & 0xFFFu)) return 0;
    const uint32_t slot = ALLOC_HEADS + (uint32_t)MEM8(ALLOC_REGION + ((ptr - base) >> 20)) * 4u;
    const uint32_t old = MEM32(slot);
    p->eax = slot; p->ecx = count; p->edx = old;
    p->fk = FK_TEST; p->fa = count; p->fb = 0xFFFu;
    p->writes = 3;
    p->addr[0] = ALLOC_FREES; p->val[0] = count;
    p->addr[1] = ptr; p->val[1] = old;
    p->addr[2] = slot; p->val[2] = ptr;
    return 1;
}

static void apply(const struct plan *p, uint32_t esp0)
{
    for (int i = 0; i < p->writes; ++i) MEM32(p->addr[i]) = p->val[i];
    g_eax = p->eax; g_ecx = p->ecx; g_edx = p->edx; g_esp = esp0 + 4u;
    g_flag_k = p->fk; g_flag_a = p->fa; g_flag_b = p->fb; g_flag_cf = 0;
}

static ALLOC_COLD void check(const struct plan *p, uint32_t esp0, void (*lifted)(void), const char *what, uint32_t arg)
{
    const uint32_t ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp, ret = MEM32(esp0);
#ifndef HOMM5_LEGACY_UI
    void (*reference)(void) = lifted == sub_008791F0_lifted ? sub_008791F0_checkref : sub_00879240_checkref;
    if (reference) lifted = reference;
    else {
        static int warned;
        if (!warned) {
            warned = 1;
            void_log("[alloc-native] CHECKER INVALID: exit-flag reference missing; integrate allocator_check_references builder patch");
        }
        ++stats.mismatches;
    }
#endif
    lifted();
    int bad = g_eax != p->eax || g_ecx != p->ecx || g_edx != p->edx || g_esp != esp0 + 4u
              || g_ebx != ebx || g_esi != esi || g_edi != edi || g_ebp != ebp;
    for (int i = 0; i < p->writes; ++i) bad |= MEM32(p->addr[i]) != p->val[i];
    if (g_flag_k != p->fk || g_flag_a != p->fa || g_flag_b != p->fb || g_flag_cf != 0) ++stats.flag_diffs;
    if (bad && stats.mismatches++ < 32)
        void_log("[alloc-native] MISMATCH %s(%08X): native eax %08X ecx %08X edx %08X, lifted eax %08X ecx %08X edx %08X esp %08X/%08X (caller %08X)",
                 what, arg, p->eax, p->ecx, p->edx, g_eax, g_ecx, g_edx, g_esp, esp0 + 4u, ret);
}

void sub_008791F0(void)
{
    if (!mode) read_mode();
    if (mode < 0) { sub_008791F0_lifted(); return; }
    ++stats.allocs;
    report();
    const uint32_t esp0 = g_esp, size = MEM32(esp0 + 4u);
    struct plan p;
    if (!plan_alloc(size, &p)) { sub_008791F0_lifted(); return; }
    ++stats.alloc_fast;
    if (mode == 2) check(&p, esp0, sub_008791F0_lifted, "alloc", size);
    else apply(&p, esp0);
}

void sub_00879240(void)
{
    if (!mode) read_mode();
    if (mode < 0) { sub_00879240_lifted(); return; }
    ++stats.frees;
    const uint32_t esp0 = g_esp, ptr = MEM32(esp0 + 4u);
    struct plan p;
    if (!plan_free(ptr, &p)) { sub_00879240_lifted(); return; }
    ++stats.free_fast;
    if (mode == 2) check(&p, esp0, sub_00879240_lifted, "free", ptr);
    else apply(&p, esp0);
}
