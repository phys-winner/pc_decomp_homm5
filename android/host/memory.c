/* The guest address space: one 4 GiB reservation, a Win32-style page map
 * (64 KiB allocation granularity, reserve/commit, protection) and Win32 heaps
 * built on dlmalloc mspaces whose system memory comes from the same map.
 *
 * The guest's page stays 4 KiB on every kernel. With 16 KiB host pages
 * (Android 15+ devices) a host page holds four guest pages and gets the union
 * of their protections: guest accesses are checked against the guest map
 * (range_access) and a guest fault is fatal either way, so all that is lost
 * is the trap of a stray access next to a committed page. */
#define _GNU_SOURCE
#include "host.h"
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <sys/mman.h>

#define PAGES (1u << 20)               /* 4 GiB / 4 KiB */
#define GRANULES (1u << 16)            /* 4 GiB / 64 KiB */

enum { ST_FREE = 0, ST_RESERVE = 1, ST_COMMIT = 2 };
#define MEM_COMMIT_ 0x1000u
#define MEM_RESERVE_ 0x2000u
#define MEM_DECOMMIT_ 0x4000u
#define MEM_RELEASE_ 0x8000u
#define MEM_TOP_DOWN_ 0x100000u
#define MEM_PRIVATE_ 0x20000u
#define MEM_IMAGE_ 0x1000000u

#define PAGE_NOACCESS_ 0x01u
#define PAGE_READONLY_ 0x02u
#define PAGE_READWRITE_ 0x04u
#define PAGE_WRITECOPY_ 0x08u
#define PAGE_EXECUTE_ 0x10u
#define PAGE_EXECUTE_READ_ 0x20u
#define PAGE_EXECUTE_READWRITE_ 0x40u
#define PAGE_EXECUTE_WRITECOPY_ 0x80u
#define PAGE_GUARD_ 0x100u

static uint8_t page_state[PAGES];
static uint16_t page_protect[PAGES];   /* Win32 PAGE_* of committed pages */
static uint32_t page_alloc[PAGES];     /* allocation base (VA >> 12); ignored for ST_FREE */
static uint16_t alloc_protect[PAGES];  /* initial protection, valid at the base */
static uint8_t granule_used[GRANULES];
static pthread_mutex_t vm_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t host_pages = 1;        /* guest pages per host page: 1 (4 KiB) or 4 (16 KiB) */
static uint32_t user_top = GUEST_USER_TOP;

/* Immutable archive views: retain at most 32 read-only file aliases, each at
 * most 256 KiB. Only live requested pages appear in the guest page map. A
 * retired address is MEM_FREE and fails range_access; stale raw pointers have
 * no lifetime guarantee, just as when another allocation reuses that address.
 * Every live alias remains hardware read-only. Normal exact allocations evict
 * retired aliases before committing, so they still obtain fresh zero pages. */
#define FILE_VIEW_SLOTS 32u
#define FILE_VIEW_MAX (256u << 10)
typedef struct {
    uint32_t base, capacity, span;
    uint64_t identity, offset, age;
    unsigned live, reusable;
} file_view_slot;
static file_view_slot file_views[FILE_VIEW_SLOTS];
static uint64_t file_view_age;
static uint32_t file_view_claiming;

/* Caller holds vm_lock. The caller has already checked ordinary allocation
 * conflicts. Dropping retired native backing never unmaps the guest window. */
static int file_view_evict(uint32_t address, uint32_t span)
{
    for (unsigned i = 0; i < FILE_VIEW_SLOTS; ++i) {
        file_view_slot *v = &file_views[i];
        if (!v->base || v->base == file_view_claiming || v->live ||
            (uint64_t)address + span <= v->base || (uint64_t)v->base + v->capacity <= address) continue;
        if (mmap(GPTR(v->base), v->capacity, PROT_NONE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0) == MAP_FAILED) return 0;
        memset(v, 0, sizeof *v);
    }
    return 1;
}

static int file_view_changed(uint32_t address, uint32_t span, int released)
{
    for (unsigned i = 0; i < FILE_VIEW_SLOTS; ++i) {
        file_view_slot *v = &file_views[i];
        if (!v->base || (uint64_t)address + span <= v->base ||
            (uint64_t)v->base + v->capacity <= address) continue;
        if (released) memset(v, 0, sizeof *v);
        else if (v->live && v->reusable) {
            /* Mutation leaves the immutable alias path. Detach once, retaining
             * all published bytes and permissions. In particular MADV_DONTNEED
             * followed by recommit must produce anonymous zeros, not reload the
             * archive. No guest hand-over occurs during this rare conversion. */
            void *saved = malloc(v->span);
            if (!saved) return 0;
            memcpy(saved, GPTR(v->base), v->span);
            if (mmap(GPTR(v->base), v->capacity, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0) == MAP_FAILED) {
                free(saved); return 0;
            }
            memcpy(GPTR(v->base), saved, v->span);
            free(saved);
            if (mprotect(GPTR(v->base), v->capacity, PROT_READ))
                void_fatal("cannot restore detached archive view protection");
            v->reusable = 0;
        }
    }
    return 1;
}

/* A file alias occupies entire allocation granules even when its published
 * view ends earlier. Reset that native tail too before forgetting the slot. */
static uint32_t file_view_release_span(uint32_t address, uint32_t span)
{
    for (unsigned i = 0; i < FILE_VIEW_SLOTS; ++i)
        if (file_views[i].base == address && file_views[i].capacity > span)
            span = file_views[i].capacity;
    return span;
}

uint32_t void_vm_user_top(void) { return user_top; }

uint32_t void_vm_available(void)
{
    uint32_t free_granules = 0;
    pthread_mutex_lock(&vm_lock);
    for (uint32_t g = 1; g < user_top >> 16; ++g) free_granules += !granule_used[g];
    pthread_mutex_unlock(&vm_lock);
    return free_granules << 16;
}

int void_guest_reserve(void)
{
    const char *large = getenv("PORT_OPTION_LARGE_ADDRESS_AWARE");
    user_top = large && (!strcmp(large, "1") || !strcmp(large, "true")) ? 0xFFFE0000u : GUEST_USER_TOP;
    long size = sysconf(_SC_PAGESIZE);
    if (size > (long)GUEST_PAGE && size <= (long)GUEST_GRANULARITY && !(size & (size - 1)))
        host_pages = (uint32_t)size / GUEST_PAGE;
    else if (size != (long)GUEST_PAGE) {
        void_log("[void] unsupported host page size %ld", size);
        return 0;
    }
    void *want = (void *)(uintptr_t)VOID_GUEST_BASE;
    void *got = mmap(want, VOID_GUEST_SPAN + VOID_GUEST_GUARD, PROT_NONE,
        MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (got == MAP_FAILED) {
        void_log("[void] guest window reservation failed: %s", strerror(errno));
        return 0;
    }
    if (got != want) {
        void_log("[void] guest window landed at %p instead of %p", got, want);
        munmap(got, VOID_GUEST_SPAN + VOID_GUEST_GUARD);
        return 0;
    }
    /* Null guard: the first 64 KiB are never allocatable, as on Windows. */
    granule_used[0] = 1;
    /* Synthetic thunk VAs: reserved, never accessible. */
    for (uint32_t g = GUEST_THUNK_BASE >> 16; g < (GUEST_THUNK_LIMIT >> 16); ++g) granule_used[g] = 1;
    /* Everything above the user top stays unavailable. */
    for (uint32_t g = user_top >> 16; g < GRANULES; ++g) granule_used[g] = 1;
    void_log("[void] guest address limit %08X (4 GB mode %s)", user_top, user_top > GUEST_USER_TOP ? "on" : "off");
    void_log("[void] guest window %p..%p reserved, host page %u KiB", want,
             (void *)((uintptr_t)want + VOID_GUEST_SPAN), host_pages * 4);
    return 1;
}

static int host_prot(uint32_t protect)
{
    if (protect & PAGE_GUARD_) return PROT_NONE;
    switch (protect & 0xFFu) {
    case PAGE_NOACCESS_: return PROT_NONE;
    case PAGE_READONLY_: case PAGE_EXECUTE_: case PAGE_EXECUTE_READ_: return PROT_READ;
    default: return PROT_READ | PROT_WRITE;
    }
}

static int valid_protect(uint32_t protect)
{
    switch (protect & ~PAGE_GUARD_ & 0xFFFu) {
    case PAGE_NOACCESS_: case PAGE_READONLY_: case PAGE_READWRITE_: case PAGE_WRITECOPY_:
    case PAGE_EXECUTE_: case PAGE_EXECUTE_READ_: case PAGE_EXECUTE_READWRITE_: case PAGE_EXECUTE_WRITECOPY_:
        return 1;
    default:
        return 0;
    }
}

static uint32_t find_free(uint32_t size, int top_down)
{
    uint32_t need = (uint32_t)(((uint64_t)size + GUEST_GRANULARITY - 1) / GUEST_GRANULARITY);
    if (!need) return 0;
    uint32_t limit = user_top >> 16;
    if (top_down) {
        uint32_t run = 0;
        for (uint32_t g = limit; g-- > 1;) {
            run = granule_used[g] ? 0 : run + 1;
            if (run == need) return g << 16;
        }
    } else {
        uint32_t run = 0;
        for (uint32_t g = 1; g < limit; ++g) {
            run = granule_used[g] ? 0 : run + 1;
            if (run == need) return (g - need + 1) << 16;
        }
    }
    return 0;
}

static void set_pages(uint32_t first, uint32_t count, uint8_t state, uint16_t protect, uint32_t base_page)
{
    for (uint32_t p = first; p < first + count; ++p) {
        page_state[p] = state;
        page_protect[p] = protect;
        page_alloc[p] = base_page;
    }
}

/* The host protection of the host page holding guest page p: the union of its guest
 * pages', where the pages [first, last] are about to get the host protection prot
 * (0: decommitted). */
static int host_page_prot(uint32_t p, uint32_t first, uint32_t last, int prot)
{
    int out = 0;
    for (uint32_t q = p - p % host_pages, end = q + host_pages; q < end; ++q) {
        if (q >= first && q <= last) out |= prot;
        else if (page_state[q] == ST_COMMIT) out |= host_prot(page_protect[q]);
    }
    return out;
}

/* Gives the host pages over the guest pages [first, last] their protection as if those
 * pages had prot (0: not committed), in runs of equal protection. Caller holds vm_lock
 * and updates the guest map after a success. */
static int host_protect(uint32_t first, uint32_t last, int prot)
{
    uint32_t from = first - first % host_pages, to = last + host_pages - 1 - last % host_pages;
    for (uint32_t run = from; run <= to;) {
        int want = host_page_prot(run, first, last, prot);
        uint32_t end = run + host_pages;
        while (end <= to && host_page_prot(end, first, last, prot) == want) end += host_pages;
        if (mprotect(GPTR(run << 12), (size_t)(end - run) << 12, want)) {
            void_log("[void] mprotect %08X+%08X failed: %s", run << 12, (end - run) << 12, strerror(errno));
            /* The guest map still describes the original protections, including a partially failed run. */
            for (uint32_t back = from; back < end;) {
                int previous = host_page_prot(back, PAGES, PAGES, 0);
                uint32_t next = back + host_pages;
                while (next < end && host_page_prot(next, PAGES, PAGES, 0) == previous) next += host_pages;
                if (mprotect(GPTR(back << 12), (size_t)(next - back) << 12, previous))
                    void_fatal("cannot restore guest memory protection after mprotect failure");
                back = next;
            }
            return 0;
        }
        run = end;
    }
    return 1;
}

static int commit_range(uint32_t address, uint32_t size, uint32_t protect)
{
    return host_protect(address >> 12, (uint32_t)(((uint64_t)address + size - 1) >> 12), host_prot(protect));
}

/* Whether the host page holding guest page p has committed guest pages outside [first, last]. */
static int host_page_shared(uint32_t p, uint32_t first, uint32_t last)
{
    for (uint32_t q = p - p % host_pages, end = q + host_pages; q < end; ++q)
        if ((q < first || q > last) && page_state[q] == ST_COMMIT) return 1;
    return 0;
}

/* Decommits the guest pages [first, last]: committed again they read as zero, as on
 * Windows. Whole host pages are dropped; guest pages sharing a host page with
 * committed ones are cleared. Caller holds vm_lock and updates the guest map. */
static void decommit_range(uint32_t first, uint32_t last)
{
    uint32_t from = first - first % host_pages, to = last + host_pages - 1 - last % host_pages;
    for (uint32_t run = from; run <= to;) {
        uint32_t end = run + host_pages;
        if (host_page_shared(run, first, last)) {
            mprotect(GPTR(run << 12), (size_t)host_pages << 12, PROT_READ | PROT_WRITE);
            for (uint32_t q = run; q < end; ++q)
                if (q >= first && q <= last && page_state[q] == ST_COMMIT) memset(GPTR(q << 12), 0, GUEST_PAGE);
        } else {
            while (end <= to && !host_page_shared(end, first, last)) end += host_pages;
            madvise(GPTR(run << 12), (size_t)(end - run) << 12, MADV_DONTNEED);
        }
        run = end;
    }
    host_protect(first, last, PROT_NONE);
}

/* Reserve [address, address+size) as one allocation. Caller holds vm_lock. */
static int reserve_exact(uint32_t address, uint32_t size, uint32_t protect)
{
    if (!size || (uint64_t)address + size > user_top) return 0;
    uint32_t g0 = address >> 16, g1 = (uint32_t)(((uint64_t)address + size + GUEST_GRANULARITY - 1) >> 16);
    if ((address & (GUEST_GRANULARITY - 1)) || g1 > (user_top >> 16) || g1 <= g0) return 0;
    for (uint32_t g = g0; g < g1; ++g) if (granule_used[g]) return 0;
    if (!file_view_evict(address, size)) return 0;
    for (uint32_t g = g0; g < g1; ++g) granule_used[g] = 1;
    uint32_t pages = (uint32_t)(((uint64_t)size + GUEST_PAGE - 1) / GUEST_PAGE);
    set_pages(address >> 12, pages, ST_RESERVE, 0, address >> 12);
    alloc_protect[address >> 12] = (uint16_t)protect;
    return 1;
}

/* Caller holds vm_lock; the native reservation has already been reset. */
static void unreserve_metadata(uint32_t address, uint32_t span)
{
    set_pages(address >> 12, span >> 12, ST_FREE, 0, 0);
    uint32_t end = (uint32_t)(((uint64_t)address + span + GUEST_GRANULARITY - 1) >> 16);
    for (uint32_t g = address >> 16; g < end; ++g) granule_used[g] = 0;
}

static int unreserve(uint32_t address, uint32_t span)
{
    uint32_t native_span = file_view_release_span(address, span);
    if (mmap(GPTR(address), native_span, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0) == MAP_FAILED) {
        void_log("[void] cannot release guest memory %08X+%08X: %s", address, span, strerror(errno));
        return 0;
    }
    file_view_changed(address, span, 1);
    unreserve_metadata(address, span);
    return 1;
}

/* Machine-owned entry/exit. src is host memory owned by the caller throughout.
 * ST_FREE plus occupied granules is an unpublished reservation: find_free and
 * reserve_exact cannot reuse it; commit/free/protect reject the free pages.
 * No vm_lock survives a machine reacquire (another owner may need vm_lock). */
uint32_t void_vm_copy_view(const void *src, uint32_t size)
{
    uint64_t rounded = ((uint64_t)size + GUEST_PAGE - 1) & ~(uint64_t)(GUEST_PAGE - 1);
    if (!size || rounded > user_top) { void_set_last_error(ERROR_INVALID_PARAMETER_); return 0; }
    uint32_t span = (uint32_t)rounded;
    pthread_mutex_lock(&vm_lock);
    uint32_t base = find_free(span, 0);
    if (!base || !reserve_exact(base, span, PAGE_READWRITE_)) {
        pthread_mutex_unlock(&vm_lock);
        void_set_last_error(ERROR_NOT_ENOUGH_MEMORY_);
        return 0;
    }
    /* Preserve the original allocation protection (READWRITE), but hide the
     * pages until their contents and final READONLY native protection exist. */
    set_pages(base >> 12, span >> 12, ST_FREE, 0, 0);
    pthread_mutex_unlock(&vm_lock);
    void_blocking_begin();
    int ok = !mprotect(GPTR(base), span, PROT_READ | PROT_WRITE);
    if (ok) {
        /* A guest write into this unpublished fresh range requires a guest use-after-free. */
        memcpy(GPTR(base), src, size);
        ok = !mprotect(GPTR(base), span, PROT_READ);
    }
    int error = errno;
    if (!ok && mmap(GPTR(base), span, PROT_NONE,
            MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0) == MAP_FAILED)
        void_fatal("cannot reset unpublished guest view");
    void_blocking_end();
    pthread_mutex_lock(&vm_lock);
    if (ok) set_pages(base >> 12, span >> 12, ST_COMMIT, PAGE_READONLY_, base >> 12);
    else unreserve_metadata(base, span);
    pthread_mutex_unlock(&vm_lock);
    if (!ok) {
        void_log("[void] cannot prepare private view: %s", strerror(error));
        void_set_last_error(ERROR_NOT_ENOUGH_MEMORY_);
        return 0;
    }
    return base;
}

/* Machine-owned entry/exit. fd is borrowed, duplicated on misses before release;
 * identity is a process-unique immutable file incarnation, never a pathname
 * or a reusable descriptor number. mmap/prefault happens only on a cache miss,
 * with the machine released and pages unpublished. Hits and retirement perform
 * no native VM operations and copy no alignment-prefix or payload bytes. */
uint32_t void_vm_cached_file_view(int fd, uint64_t offset, uint32_t size, uint64_t identity)
{
    if (!identity || !size || size > FILE_VIEW_MAX || (offset & (GUEST_GRANULARITY - 1))) return 0;
    uint32_t capacity = (size + GUEST_GRANULARITY - 1) & ~(GUEST_GRANULARITY - 1);
    uint32_t span = (size + GUEST_PAGE - 1) & ~(GUEST_PAGE - 1);
    pthread_mutex_lock(&vm_lock);
    file_view_slot *slot = NULL;
    for (unsigned i = 0; i < FILE_VIEW_SLOTS; ++i) {
        file_view_slot *v = &file_views[i];
        if (v->base && !v->live && v->reusable && v->identity == identity &&
            v->offset == offset && v->capacity == capacity) {
            file_view_claiming = v->base;
            int ok = reserve_exact(v->base, span, PAGE_READWRITE_);
            file_view_claiming = 0;
            if (!ok) continue;
            v->live = 1; v->span = span; v->age = ++file_view_age;
            set_pages(v->base >> 12, span >> 12, ST_COMMIT, PAGE_READONLY_, v->base >> 12);
            pthread_mutex_unlock(&vm_lock);
            return v->base;
        }
        if (!v->live && (!slot || !v->base || (slot->base && v->age < slot->age))) slot = v;
    }
    if (!slot) { pthread_mutex_unlock(&vm_lock); return 0; }
    /* A different immutable window can replace retired backing directly at
     * the same address. Avoid an anonymous reset under the machine lock; the
     * single file remap below runs outside it. Prefer equal-capacity slabs. */
    if (slot->base && slot->capacity != capacity)
        for (unsigned i = 0; i < FILE_VIEW_SLOTS; ++i)
            if (file_views[i].base && !file_views[i].live && file_views[i].capacity == capacity) {
                slot = &file_views[i]; break;
            }
    uint32_t base = slot->base && slot->capacity == capacity ? slot->base : 0;
    if (!base && slot->base && !file_view_evict(slot->base, slot->capacity)) {
        pthread_mutex_unlock(&vm_lock); return 0;
    }
    if (!base) base = find_free(span, 0);
    file_view_claiming = slot->base == base ? base : 0;
    int reserved = base && reserve_exact(base, span, PAGE_READWRITE_);
    file_view_claiming = 0;
    if (!reserved) {
        pthread_mutex_unlock(&vm_lock); return 0;
    }
    file_view_slot previous = *slot;
    *slot = (file_view_slot){.base=base, .capacity=capacity, .span=span, .identity=identity,
                            .offset=offset, .age=++file_view_age, .live=2, .reusable=1};
    set_pages(base >> 12, span >> 12, ST_FREE, 0, 0);
    int owned_fd = dup(fd);
    if (owned_fd < 0) {
        *slot = previous; unreserve_metadata(base, span);
        pthread_mutex_unlock(&vm_lock); return 0;
    }
    pthread_mutex_unlock(&vm_lock);
    void_blocking_begin();
    int flags = MAP_PRIVATE | MAP_FIXED;
#ifdef MAP_POPULATE
    flags |= MAP_POPULATE;
#endif
    int ok = mmap(GPTR(base), capacity, PROT_READ, flags, owned_fd, (off_t)offset) != MAP_FAILED;
    close(owned_fd);
    if (!ok && mmap(GPTR(base), capacity, PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0) == MAP_FAILED)
        void_fatal("cannot reset unpublished cached view");
    void_blocking_end();
    pthread_mutex_lock(&vm_lock);
    if (ok) {
        slot->live = 1;
        set_pages(base >> 12, span >> 12, ST_COMMIT, PAGE_READONLY_, base >> 12);
    } else {
        memset(slot, 0, sizeof *slot);
        unreserve_metadata(base, span);
    }
    pthread_mutex_unlock(&vm_lock);
    return ok ? base : 0;
}

uint32_t void_vm_alloc(uint32_t address, uint32_t size, uint32_t type, uint32_t protect)
{
    if (!size || !(type & (MEM_COMMIT_ | MEM_RESERVE_)) || !valid_protect(protect)) {
        void_set_last_error(ERROR_INVALID_PARAMETER_);
        return 0;
    }
    if ((uint64_t)address + size > user_top) { void_set_last_error(ERROR_INVALID_ADDRESS_); return 0; }
    pthread_mutex_lock(&vm_lock);
    uint32_t result = 0;
    if (type & MEM_RESERVE_) {
        uint32_t base = address & ~(GUEST_GRANULARITY - 1);
        uint32_t span = (uint32_t)((((uint64_t)address + size + GUEST_PAGE - 1) & ~(uint64_t)(GUEST_PAGE - 1)) - base);
        if (!address) {
            span = (uint32_t)(((uint64_t)size + GUEST_PAGE - 1) & ~(uint64_t)(GUEST_PAGE - 1));
            base = find_free(span, (type & MEM_TOP_DOWN_) != 0);
            if (!base) { pthread_mutex_unlock(&vm_lock); void_set_last_error(ERROR_NOT_ENOUGH_MEMORY_); return 0; }
        }
        if (!reserve_exact(base, span, protect)) {
            pthread_mutex_unlock(&vm_lock);
            void_set_last_error(ERROR_INVALID_ADDRESS_);
            return 0;
        }
        if (type & MEM_COMMIT_) {
            if (!commit_range(base, span, protect)) {
                unreserve(base, span);
                pthread_mutex_unlock(&vm_lock);
                void_set_last_error(ERROR_NOT_ENOUGH_MEMORY_);
                return 0;
            }
            set_pages(base >> 12, span >> 12, ST_COMMIT, (uint16_t)protect, base >> 12);
        }
        result = base;
    } else {
        /* Commit inside an existing reservation. */
        uint32_t first = address >> 12;
        uint32_t last = (uint32_t)(((uint64_t)address + size - 1) >> 12);
        for (uint32_t p = first; p <= last; ++p) {
            if (page_state[p] == ST_FREE) {
                pthread_mutex_unlock(&vm_lock);
                void_set_last_error(ERROR_INVALID_ADDRESS_);
                return 0;
            }
        }
        uint32_t start = first << 12, span = (last - first + 1) << 12;
        if (!file_view_changed(start, span, 0)) {
            pthread_mutex_unlock(&vm_lock); void_set_last_error(ERROR_NOT_ENOUGH_MEMORY_); return 0;
        }
        if (!commit_range(start, span, protect)) { pthread_mutex_unlock(&vm_lock); return 0; }
        for (uint32_t p = first; p <= last; ++p) { page_state[p] = ST_COMMIT; page_protect[p] = (uint16_t)protect; }
        result = start;
    }
    pthread_mutex_unlock(&vm_lock);
    return result;
}

int void_vm_claim(uint32_t address, uint32_t size, uint32_t protect)
{
    if (!size || (uint64_t)address + size > user_top || !valid_protect(protect)) return 0;
    pthread_mutex_lock(&vm_lock);
    uint32_t span = (uint32_t)(((uint64_t)size + GUEST_PAGE - 1) & ~(uint64_t)(GUEST_PAGE - 1));
    int ok = reserve_exact(address, span, protect);
    if (ok && !commit_range(address, span, protect)) { unreserve(address, span); ok = 0; }
    if (ok) set_pages(address >> 12, span >> 12, ST_COMMIT, (uint16_t)protect, address >> 12);
    pthread_mutex_unlock(&vm_lock);
    return ok;
}

int void_vm_free(uint32_t address, uint32_t size, uint32_t type)
{
    if (address >= user_top || (uint64_t)address + size > user_top) {
        void_set_last_error(ERROR_INVALID_ADDRESS_); return 0;
    }
    pthread_mutex_lock(&vm_lock);
    uint32_t page = address >> 12;
    if (type & MEM_RELEASE_) {
        if (size || (address & 0xFFFu) || page_state[page] == ST_FREE || page_alloc[page] != page) {
            pthread_mutex_unlock(&vm_lock);
            void_set_last_error(ERROR_INVALID_PARAMETER_);
            return 0;
        }
        uint32_t p = page;
        while (p < PAGES && page_state[p] != ST_FREE && page_alloc[p] == page) ++p;
        uint32_t span = (p - page) << 12;
        if (!unreserve(address, span)) {
            pthread_mutex_unlock(&vm_lock);
            void_set_last_error(ERROR_NOT_ENOUGH_MEMORY_);
            return 0;
        }
    } else if (type & MEM_DECOMMIT_) {
        if (page_state[page] == ST_FREE) { pthread_mutex_unlock(&vm_lock); void_set_last_error(ERROR_INVALID_ADDRESS_); return 0; }
        uint32_t first = page;
        uint32_t last = size ? (uint32_t)(((uint64_t)address + size - 1) >> 12) : first;
        if (!size) {
            uint32_t base = page_alloc[page];
            first = base;
            last = base;
            while (last + 1 < PAGES && page_state[last + 1] != ST_FREE && page_alloc[last + 1] == base) ++last;
        }
        for (uint32_t p = first; p <= last; ++p) {
            if (page_state[p] == ST_FREE) { pthread_mutex_unlock(&vm_lock); void_set_last_error(ERROR_INVALID_ADDRESS_); return 0; }
        }
        if (!file_view_changed(first << 12, (last - first + 1) << 12, 0)) {
            pthread_mutex_unlock(&vm_lock); void_set_last_error(ERROR_NOT_ENOUGH_MEMORY_); return 0;
        }
        decommit_range(first, last);
        for (uint32_t p = first; p <= last; ++p) { page_state[p] = ST_RESERVE; page_protect[p] = 0; }
    } else {
        pthread_mutex_unlock(&vm_lock);
        void_set_last_error(ERROR_INVALID_PARAMETER_);
        return 0;
    }
    pthread_mutex_unlock(&vm_lock);
    return 1;
}

int void_vm_protect(uint32_t address, uint32_t size, uint32_t protect, uint32_t *old)
{
    if (!size || !valid_protect(protect)) { void_set_last_error(ERROR_INVALID_PARAMETER_); return 0; }
    if ((uint64_t)address + size > user_top) { void_set_last_error(ERROR_INVALID_ADDRESS_); return 0; }
    pthread_mutex_lock(&vm_lock);
    uint32_t first = address >> 12, last = (uint32_t)(((uint64_t)address + size - 1) >> 12);
    for (uint32_t p = first; p <= last; ++p) {
        if (page_state[p] != ST_COMMIT) { pthread_mutex_unlock(&vm_lock); void_set_last_error(ERROR_INVALID_ADDRESS_); return 0; }
    }
    if (old) *old = page_protect[first];
    if (!file_view_changed(first << 12, (last - first + 1) << 12, 0)) {
        pthread_mutex_unlock(&vm_lock); void_set_last_error(ERROR_NOT_ENOUGH_MEMORY_); return 0;
    }
    if (!host_protect(first, last, host_prot(protect))) {
        pthread_mutex_unlock(&vm_lock);
        void_set_last_error(ERROR_INVALID_PARAMETER_);
        return 0;
    }
    for (uint32_t p = first; p <= last; ++p) page_protect[p] = (uint16_t)protect;
    pthread_mutex_unlock(&vm_lock);
    return 1;
}

uint32_t void_vm_query(uint32_t address, uint32_t info)
{
    if (address >= user_top || !void_vm_writable(info, 28)) { void_set_last_error(ERROR_INVALID_PARAMETER_); return 0; }
    pthread_mutex_lock(&vm_lock);
    uint32_t limit = user_top >> 12;
    uint32_t page = address >> 12;
    uint8_t state = page_state[page];
    uint32_t base_page = page_alloc[page];
    uint16_t protect = page_protect[page];
    /* Thunks occupy allocator granules, but remain inaccessible in the page map. */
    int thunk = page >= (GUEST_THUNK_BASE >> 12) && page < (GUEST_THUNK_LIMIT >> 12);
    if (thunk) {
        state = ST_RESERVE;
        base_page = GUEST_THUNK_BASE >> 12;
        protect = 0;
        if (limit > (GUEST_THUNK_LIMIT >> 12)) limit = GUEST_THUNK_LIMIT >> 12;
    } else if (page < (GUEST_THUNK_BASE >> 12) && limit > (GUEST_THUNK_BASE >> 12)) {
        limit = GUEST_THUNK_BASE >> 12;
    }
    uint32_t p = thunk ? limit : page;
    while (p < limit && page_state[p] == state && page_alloc[p] == base_page && page_protect[p] == protect) ++p;
    uint32_t region = (p - page) << 12;
    if (state == ST_FREE) {
        /* A free region extends to the next allocated page. */
        p = page;
        while (p < limit && page_state[p] == ST_FREE) ++p;
        region = (p - page) << 12;
    }
    MEM32(info + 0) = page << 12;                                    /* BaseAddress */
    MEM32(info + 4) = state == ST_FREE ? 0 : base_page << 12;        /* AllocationBase */
    MEM32(info + 8) = state == ST_FREE ? 0 : thunk ? PAGE_NOACCESS_ : alloc_protect[base_page]; /* AllocationProtect */
    MEM32(info + 12) = region;                                       /* RegionSize */
    MEM32(info + 16) = state == ST_FREE ? 0x10000u : state == ST_RESERVE ? MEM_RESERVE_ : MEM_COMMIT_;
    MEM32(info + 20) = state == ST_COMMIT ? protect : 0;             /* Protect */
    MEM32(info + 24) = state == ST_FREE ? 0 : MEM_PRIVATE_;          /* Type */
    pthread_mutex_unlock(&vm_lock);
    return 28;
}

/* MapViewOfFile: a fresh reservation with the file mapped over it. */
uint32_t void_vm_map_file(int fd, uint64_t offset, uint32_t size, int writable, int shared)
{
    if (!size || size > user_top) return 0;
    /* Win32 views start at a multiple of the 64 KiB granularity, so of any host page too. */
    if (offset % ((uint64_t)host_pages * GUEST_PAGE)) {
        void_log("[void] mmap view at unaligned offset %llX", (unsigned long long)offset);
        void_set_last_error(ERROR_INVALID_PARAMETER_);
        return 0;
    }
    pthread_mutex_lock(&vm_lock);
    uint32_t span = (uint32_t)(((uint64_t)size + GUEST_PAGE - 1) & ~(uint64_t)(GUEST_PAGE - 1));
    uint32_t base = find_free(span, 0);
    if (!base || !reserve_exact(base, span, writable ? PAGE_READWRITE_ : PAGE_READONLY_)) {
        pthread_mutex_unlock(&vm_lock);
        void_set_last_error(ERROR_NOT_ENOUGH_MEMORY_);
        return 0;
    }
    int prot = PROT_READ | (writable ? PROT_WRITE : 0);
    void *host = mmap(GPTR(base), span, prot, (shared ? MAP_SHARED : MAP_PRIVATE) | MAP_FIXED, fd, (off_t)offset);
    if (host == MAP_FAILED) {
        int e = errno;
        set_pages(base >> 12, span >> 12, ST_FREE, 0, 0);
        uint32_t g1 = (uint32_t)(((uint64_t)base + span + GUEST_GRANULARITY - 1) >> 16);
        for (uint32_t g = base >> 16; g < g1; ++g) granule_used[g] = 0;
        pthread_mutex_unlock(&vm_lock);
        void_log("[void] mmap view failed: %s", strerror(e));
        void_set_last_error(ERROR_ACCESS_DENIED_);
        return 0;
    }
    set_pages(base >> 12, span >> 12, ST_COMMIT, (uint16_t)(writable ? PAGE_READWRITE_ : PAGE_READONLY_), base >> 12);
    pthread_mutex_unlock(&vm_lock);
    return base;
}

int void_vm_unmap_file(uint32_t address)
{
    address &= ~(GUEST_PAGE - 1);
    if (address >= user_top) return void_vm_free(address, 0, MEM_RELEASE_);
    pthread_mutex_lock(&vm_lock);
    for (unsigned i = 0; i < FILE_VIEW_SLOTS; ++i) {
        file_view_slot *v = &file_views[i];
        if (v->base != address || v->live != 1 || !v->reusable) continue;
        v->live = 0; v->age = ++file_view_age;
        unreserve_metadata(address, v->span);
        pthread_mutex_unlock(&vm_lock);
        return 1;
    }
    uint32_t page = address >> 12, end = page;
    if (page_state[page] != ST_COMMIT || page_alloc[page] != page) goto locked_fallback;
    while (end < PAGES && page_state[end] != ST_FREE && page_alloc[end] == page) {
        /* Unusual mixed reserve/commit views keep the existing locked path;
         * uniform committed views need no allocation for a rollback snapshot. */
        if (page_state[end] != ST_COMMIT) goto locked_fallback;
        ++end;
    }
    uint32_t span = (end - page) << 12;
    uint32_t native_span = file_view_release_span(address, span);
    /* Revoke raw guest accesses while still owning the machine and vm_lock.
     * host_protect rounds to host pages and rolls back a partial failure. */
    if (!host_protect(page, end - 1, PROT_NONE)) {
        pthread_mutex_unlock(&vm_lock);
        void_set_last_error(ERROR_NOT_ENOUGH_MEMORY_);
        return 0;
    }
    /* Retire access before dropping the machine. Keep occupied granules until
     * mmap finishes so neither exact reservations nor find_free can reuse it.
     * Retain alloc/protect metadata for rollback, hidden by ST_FREE. */
    memset(page_state + page, ST_FREE, end - page);
    pthread_mutex_unlock(&vm_lock);
    void_blocking_begin();
    int ok = mmap(GPTR(address), native_span, PROT_NONE,
        MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0) != MAP_FAILED;
    int error = errno;
    void_blocking_end();
    pthread_mutex_lock(&vm_lock);
    if (ok) { file_view_changed(address, span, 1); unreserve_metadata(address, span); }
    else {
        /* Restore host permissions from retained metadata before publishing COMMIT. */
        uint32_t host_end = (end + host_pages - 1) / host_pages * host_pages;
        for (uint32_t p = page - page % host_pages; p < host_end; p += host_pages) {
            int previous = 0;
            for (uint32_t q = p; q < p + host_pages; ++q)
                if ((q >= page && q < end) || page_state[q] == ST_COMMIT)
                    previous |= host_prot(page_protect[q]);
            if (mprotect(GPTR(p << 12), (size_t)host_pages << 12, previous))
                void_fatal("cannot restore guest view protection after mmap failure");
        }
        memset(page_state + page, ST_COMMIT, end - page);
    }
    pthread_mutex_unlock(&vm_lock);
    if (!ok) {
        void_log("[void] cannot release guest view %08X+%08X: %s", address, span, strerror(error));
        void_set_last_error(ERROR_NOT_ENOUGH_MEMORY_);
    }
    return ok;

locked_fallback:
    pthread_mutex_unlock(&vm_lock);
    return void_vm_free(address, 0, MEM_RELEASE_);
}

static int range_access(uint32_t address, uint32_t size, int write)
{
    if (!size) return 1;
    uint64_t end = (uint64_t)address + size;
    if (end > user_top) return 0;
    for (uint32_t p = address >> 12; p <= (uint32_t)((end - 1) >> 12); ++p) {
        if (page_state[p] != ST_COMMIT) return 0;
        int prot = host_prot(page_protect[p]);
        if (!(prot & PROT_READ) || (write && !(prot & PROT_WRITE))) return 0;
    }
    return 1;
}

int void_vm_readable(uint32_t address, uint32_t size) { return range_access(address, size, 0); }
int void_vm_writable(uint32_t address, uint32_t size) { return range_access(address, size, 1); }

/* Debugging (script "memfind"): every committed, readable guest address
 * holding the pattern, up to max hits. Patterns crossing a page into an
 * unreadable one are missed. */
int void_vm_find(const uint8_t *pattern, uint32_t length, uint32_t *hits, int max)
{
    int found = 0;
    if (!length) return 0;
    for (uint32_t page = 0; page < PAGES && found < max; ++page) {
        if (page_state[page] != ST_COMMIT || !(host_prot(page_protect[page]) & PROT_READ)) continue;
        uint32_t base = page << 12;
        const uint8_t *bytes = (const uint8_t *)GPTR(base);
        uint32_t span = 4096;
        if (page + 1 < PAGES && page_state[page + 1] == ST_COMMIT && (host_prot(page_protect[page + 1]) & PROT_READ))
            span += length - 1;
        for (uint32_t i = 0; i + length <= span && found < max; ++i)
            if (bytes[i] == pattern[0] && !memcmp(bytes + i, pattern, length)) hits[found++] = base + i;
    }
    return found;
}

/* Debugging: every committed writable guest page (the heaps, the images'
 * data) to a file, as records of {base, size, bytes}; the size in MiB. */
int void_vm_dump(const char *path)
{
    FILE *out = fopen(path, "wb");
    if (!out) return -1;
    uint64_t total = 0;
    pthread_mutex_lock(&vm_lock);
    for (uint32_t page = 0; page < PAGES;) {
        if (page_state[page] != ST_COMMIT || !(host_prot(page_protect[page]) & PROT_WRITE)) { ++page; continue; }
        uint32_t first = page;
        while (page < PAGES && page_state[page] == ST_COMMIT && (host_prot(page_protect[page]) & PROT_WRITE)) ++page;
        uint32_t record[2] = {first << 12, (page - first) << 12};
        fwrite(record, sizeof record, 1, out);
        fwrite(GPTR(record[0]), 1, record[1], out);
        total += record[1];
    }
    pthread_mutex_unlock(&vm_lock);
    fclose(out);
    return (int)(total >> 20);
}

/* ---------------------------------------------------------------- heaps */
#define ONLY_MSPACES 1
#define MSPACES 1
#define HAVE_MORECORE 0
#define HAVE_MMAP 1
#define HAVE_MREMAP 0
#define USE_LOCKS 1
#define DEFAULT_GRANULARITY (256u * 1024u)
#define DEFAULT_MMAP_THRESHOLD (4u * 1024u * 1024u)
#define MALLOC_INSPECT_ALL 0
#define NO_MALLINFO 1
#define NO_MALLOC_STATS 1
#define LACKS_SCHED_H 0
static void *guest_sys_alloc(size_t size);
static int guest_sys_free(void *p, size_t size);
#define MMAP(s) guest_sys_alloc(s)
#define DIRECT_MMAP(s) guest_sys_alloc(s)
#define MUNMAP(a, s) guest_sys_free((a), (s))
#define PROCEED_ON_ERROR 0
#define ABORT void_fatal("dlmalloc detected heap corruption")
#include "../../reference/dlmalloc/malloc.c"

static void *guest_sys_alloc(size_t size)
{
    if (size > 0x7FFF0000u) return (void *)MFAIL;
    uint32_t va = void_vm_alloc(0, (uint32_t)size, MEM_RESERVE_ | MEM_COMMIT_, PAGE_READWRITE_);
    return va ? GPTR(va) : (void *)MFAIL;
}

static int guest_sys_free(void *p, size_t size)
{
    uintptr_t address = (uintptr_t)p - VOID_GUEST_BASE;
    if (!size || address >= user_top || size > user_top - address ||
        ((address | size) & (GUEST_GRANULARITY - 1))) return -1;
    uint32_t first = (uint32_t)address >> 12, end = (uint32_t)((address + size) >> 12);
    pthread_mutex_lock(&vm_lock);
    for (uint32_t page = first; page < end; ++page) {
        if (page_state[page] == ST_FREE) { pthread_mutex_unlock(&vm_lock); return -1; }
    }
    /* dlmalloc releases merged segments or trailing granules, unlike MEM_RELEASE. */
    if (end < PAGES && page_state[end] != ST_FREE && page_alloc[end] == page_alloc[end - 1]) {
        pthread_mutex_unlock(&vm_lock);
        return -1;
    }
    int result = unreserve((uint32_t)address, (uint32_t)size) ? 0 : -1;
    pthread_mutex_unlock(&vm_lock);
    return result;
}

/* A heap handle is the guest VA of a small descriptor, so it looks like the
 * pointer-valued HANDLE Windows returns. */
static void heap_quarantine_forget(uint32_t handle);
#define MAX_HEAPS 256
#define BLOCK_MAGIC 0x48454150u      /* 'HEAP' */
typedef struct { uint32_t handle; mspace space; } heap_t;
static heap_t heaps[MAX_HEAPS];
static int heap_count;
static heap_t *process_heap;
static pthread_mutex_t heap_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t process_heap_lock = PTHREAD_MUTEX_INITIALIZER;

/* Caller holds heap_lock. */
static heap_t *heap_find(uint32_t handle)
{
    for (int i = 0; i < heap_count; ++i) if (heaps[i].handle == handle && heaps[i].space) return &heaps[i];
    return NULL;
}

static mspace heap_space(uint32_t handle)
{
    /* The published process record is immutable and cannot be destroyed. */
    heap_t *process = __atomic_load_n(&process_heap, __ATOMIC_ACQUIRE);
    if (process && process->handle == handle) return process->space;
    pthread_mutex_lock(&heap_lock);
    heap_t *h = heap_find(handle);
    mspace space = h ? h->space : NULL;
    pthread_mutex_unlock(&heap_lock);
    return space;
}

uint32_t void_heap_create(uint32_t initial, uint32_t maximum)
{
    (void)initial; (void)maximum;
    pthread_mutex_lock(&heap_lock);
    int slot = 0;
    while (slot < heap_count && heaps[slot].space) ++slot;
    if (slot >= MAX_HEAPS) { pthread_mutex_unlock(&heap_lock); return 0; }
    mspace space = create_mspace(0, 1);
    if (!space) { pthread_mutex_unlock(&heap_lock); return 0; }
    mspace_track_large_chunks(space, 1);
    /* The descriptor lives in the new heap itself: a real, readable address. */
    void *descriptor = mspace_calloc(space, 1, 64);
    if (!descriptor) { destroy_mspace(space); pthread_mutex_unlock(&heap_lock); return 0; }
    if (slot == heap_count) ++heap_count;
    heap_t *h = &heaps[slot];
    h->space = space;
    h->handle = GVA(descriptor);
    MEM32(h->handle) = 0xEEFFEEFFu;   /* the Windows heap signature field */
    pthread_mutex_unlock(&heap_lock);
    return h->handle;
}

int void_heap_destroy(uint32_t handle)
{
    pthread_mutex_lock(&heap_lock);
    heap_t *h = heap_find(handle);
    if (!h || h == __atomic_load_n(&process_heap, __ATOMIC_ACQUIRE)) { pthread_mutex_unlock(&heap_lock); return 0; }
    heap_quarantine_forget(handle);
    destroy_mspace(h->space);
    h->space = NULL;
    pthread_mutex_unlock(&heap_lock);
    return 1;
}

uint32_t void_process_heap(void)
{
    heap_t *h = __atomic_load_n(&process_heap, __ATOMIC_ACQUIRE);
    if (!h) {
        pthread_mutex_lock(&process_heap_lock);
        h = __atomic_load_n(&process_heap, __ATOMIC_RELAXED);
        if (!h) {
            uint32_t handle = void_heap_create(0, 0);
            pthread_mutex_lock(&heap_lock);
            h = handle ? heap_find(handle) : NULL;
            if (h) __atomic_store_n(&process_heap, h, __ATOMIC_RELEASE);
            pthread_mutex_unlock(&heap_lock);
        }
        pthread_mutex_unlock(&process_heap_lock);
    }
    return h ? h->handle : 0;
}

uint32_t void_heap_alloc(uint32_t handle, uint32_t size, int zero)
{
    mspace space = heap_space(handle);
    if (!space || size > 0x7FF00000u) return 0;
    uint8_t *p = (uint8_t *)(zero ? mspace_calloc(space, 1, (size_t)size + 8) : mspace_malloc(space, (size_t)size + 8));
    if (!p) return 0;
    uint32_t block = GVA(p) + 8;
    MEM32(block - 8) = size;
    MEM32(block - 4) = BLOCK_MAGIC ^ handle;
    return block;
}

static int block_valid(uint32_t handle, uint32_t block)
{
    return block >= 0x10008u && (block & 7u) == 0 && void_vm_readable(block - 8, 8) &&
        MEM32(block - 4) == (BLOCK_MAGIC ^ handle);
}

/* No allocation, stack scan, or ring lock on the disabled path. The file is
 * read once per engine process; publish only after initialization completes. */
#define QUARANTINE_ENTRIES 65536u
#define QUARANTINE_BYTES (64u * 1024u * 1024u)
typedef struct {
    uint32_t block, size, handle, caller, stack[8], stack_count;
    mspace space;
} quarantine_entry;
static int quarantine_mode = -1;
static pthread_mutex_t quarantine_lock = PTHREAD_MUTEX_INITIALIZER;
static quarantine_entry *quarantine;
static uint32_t quarantine_head, quarantine_count, quarantine_bytes, poison_page;

static int heap_quarantine_enabled(void)
{
    int mode = __atomic_load_n(&quarantine_mode, __ATOMIC_ACQUIRE);
    if (__builtin_expect(mode >= 0, 1)) return mode;
    int expected = -1;
    if (__atomic_compare_exchange_n(&quarantine_mode, &expected, -2, 0,
                                   __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        char path[1024];
        const char *directory = void_data_dir();
        int length = directory ? snprintf(path, sizeof path, "%s/heap-quarantine", directory) : -1;
        FILE *file = length >= 0 && (size_t)length < sizeof path ? fopen(path, "rb") : NULL;
        mode = 0;
        if (file) {
            fclose(file);
            quarantine = calloc(QUARANTINE_ENTRIES, sizeof *quarantine);
            poison_page = void_vm_alloc(0, GUEST_PAGE, MEM_RESERVE_ | MEM_COMMIT_, PAGE_READWRITE_);
            if (quarantine && poison_page) {
                for (uint32_t off = 0; off < GUEST_PAGE; off += 4)
                    MEM32(poison_page + off) = 0x0BAD0000u + off;
                mode = 1;
                void_log("[heap] quarantine on: %u entries, %u MiB", QUARANTINE_ENTRIES, QUARANTINE_BYTES >> 20);
            } else {
                free(quarantine); quarantine = NULL;
                if (poison_page) void_vm_free(poison_page, 0, MEM_RELEASE_);
                poison_page = 0;
                void_log("[heap] quarantine unavailable: allocation failed");
            }
        }
        __atomic_store_n(&quarantine_mode, mode, __ATOMIC_RELEASE);
    } else {
        do { mode = __atomic_load_n(&quarantine_mode, __ATOMIC_ACQUIRE); } while (mode < 0);
    }
    return mode;
}

/* Caller holds quarantine_lock. Store the mspace too: eviction never takes
 * heap_lock. Heap destruction takes heap_lock then removes records here. */
static void heap_quarantine_evict(void)
{
    quarantine_entry *entry = &quarantine[quarantine_head];
    quarantine_bytes -= entry->size;
    mspace_free(entry->space, GPTR(entry->block - 8));
    quarantine_head = (quarantine_head + 1) % QUARANTINE_ENTRIES;
    --quarantine_count;
}

static void heap_quarantine_forget(uint32_t handle)
{
    if (__atomic_load_n(&quarantine_mode, __ATOMIC_ACQUIRE) != 1) return;
    pthread_mutex_lock(&quarantine_lock);
    uint32_t kept = 0;
    for (uint32_t i = 0; i < quarantine_count; ++i) {
        quarantine_entry entry = quarantine[(quarantine_head + i) % QUARANTINE_ENTRIES];
        if (entry.handle == handle) quarantine_bytes -= entry.size;
        else quarantine[(quarantine_head + kept++) % QUARANTINE_ENTRIES] = entry;
    }
    quarantine_count = kept;
    pthread_mutex_unlock(&quarantine_lock);
}

static void heap_quarantine_log(const quarantine_entry *entry, const char *reason, const char *location)
{
    char stack[8 * 9 + 1];
    size_t used = 0;
    stack[0] = 0;
    for (uint32_t i = 0; i < entry->stack_count; ++i)
        used += (size_t)snprintf(stack + used, sizeof stack - used, " %08X", entry->stack[i]);
    void_log("[heap] %s freed block %08X size %u (%s): freed by %08X stack%s",
             reason, entry->block, entry->size, location, entry->caller, stack);
}

/* Caller holds quarantine_lock, including validation and header invalidation. */
static void heap_quarantine_push(mspace space, uint32_t handle, uint32_t block)
{
    uint32_t size = MEM32(block - 8);
    MEM32(block - 4) = 0;
    /* A single oversized block cannot fit the byte budget. Drain older entries
     * and release it immediately rather than exceeding the configured bound. */
    while (quarantine_count && (quarantine_count == QUARANTINE_ENTRIES ||
           size > QUARANTINE_BYTES - quarantine_bytes)) heap_quarantine_evict();
    if (size > QUARANTINE_BYTES) { mspace_free(space, GPTR(block - 8)); return; }
    for (uint32_t off = 0; off + 4 <= size; off += 4) MEM32(block + off) = poison_page;
    memset(GPTR(block + (size & ~3u)), 0xCC, size & 3u);
    quarantine_entry *entry = &quarantine[(quarantine_head + quarantine_count++) % QUARANTINE_ENTRIES];
    *entry = (quarantine_entry){ .block = block, .size = size, .handle = handle,
                                .caller = g_cur_func, .space = space };
    for (uint32_t i = 0; i < 64 && entry->stack_count < 8; ++i) {
        if (g_esp > UINT32_MAX - 4 * i || !void_vm_readable(g_esp + 4 * i, 4)) break;
        uint32_t value = MEM32(g_esp + 4 * i);
        if (void_in_image(value)) entry->stack[entry->stack_count++] = value;
    }
    quarantine_bytes += size;
}

void void_heap_quarantine_report(void)
{
    static _Thread_local int reported;
    /* Fatal may originate inside dlmalloc while this thread owns the ring.
     * Never wait on a lock in the crash path. Avoid repeating lift_trap's report. */
    if (__atomic_load_n(&quarantine_mode, __ATOMIC_ACQUIRE) != 1 || reported ||
        pthread_mutex_trylock(&quarantine_lock)) return;
    reported = 1;
    const uint32_t regs[] = {g_eax, g_ecx, g_edx, g_ebx, g_esi, g_edi, g_ebp};
    const char *names[] = {"eax", "ecx", "edx", "ebx", "esi", "edi", "ebp"};
    unsigned shown = 0;
    for (unsigned r = 0; r < 7 && shown < 8; ++r) {
        for (int off = -4; off <= 0x80 && shown < 8; off += 4) {
            uint32_t value = regs[r];
            if (off >= 0) {
                if (value > UINT32_MAX - (uint32_t)off || !void_vm_readable(value + off, 4)) continue;
                value = MEM32(value + off);
            }
            for (uint32_t i = 0; i < quarantine_count; ++i) {
                quarantine_entry *entry = &quarantine[(quarantine_head + i) % QUARANTINE_ENTRIES];
                if (value < entry->block || value - entry->block >= entry->size) continue;
                char location[80];
                if (off < 0) snprintf(location, sizeof location, "%s", names[r]);
                else snprintf(location, sizeof location, "%s/+0x%X", names[r], off);
                heap_quarantine_log(entry, "trap uses", location);
                ++shown;
                break;
            }
        }
    }
    pthread_mutex_unlock(&quarantine_lock);
}

int void_heap_free(uint32_t handle, uint32_t block)
{
    if (!block) return 1;
    mspace space = heap_space(handle);
    int quarantined = heap_quarantine_enabled();
    if (quarantined) pthread_mutex_lock(&quarantine_lock);
    if (!space || !block_valid(handle, block)) {
        void_log("[void] HeapFree(%08X, %08X): not a block of this heap (caller %08X)", handle, block, g_cur_func);
        if (quarantined) {
            for (uint32_t i = 0; i < quarantine_count; ++i) {
                quarantine_entry *entry = &quarantine[(quarantine_head + i) % QUARANTINE_ENTRIES];
                if (entry->block == block) { heap_quarantine_log(entry, "double free of", "HeapFree"); break; }
            }
            pthread_mutex_unlock(&quarantine_lock);
        }
        return 0;
    }
    if (quarantined) {
        heap_quarantine_push(space, handle, block);
        pthread_mutex_unlock(&quarantine_lock);
        return 1;
    }
    MEM32(block - 4) = 0;
    mspace_free(space, GPTR(block - 8));
    return 1;
}

uint32_t void_heap_size(uint32_t handle, uint32_t block)
{
    if (!heap_space(handle) || !block_valid(handle, block)) return 0xFFFFFFFFu;
    return MEM32(block - 8);
}

uint32_t void_heap_realloc(uint32_t handle, uint32_t block, uint32_t size, int zero, int in_place_only)
{
    if (!in_place_only && heap_quarantine_enabled()) {
        /* Try the original address first; a move must not let realloc free the
         * old chunk before its contents and first-free provenance are retained. */
        uint32_t same = void_heap_realloc(handle, block, size, zero, 1);
        if (same) return same;
        if (!heap_space(handle) || !block_valid(handle, block) || size > 0x7FF00000u) return 0;
        uint32_t old_size = MEM32(block - 8);
        uint32_t moved = void_heap_alloc(handle, size, zero);
        if (!moved) return 0;
        memcpy(GPTR(moved), GPTR(block), old_size < size ? old_size : size);
        void_heap_free(handle, block);
        return moved;
    }
    mspace space = heap_space(handle);
    if (!space || !block_valid(handle, block) || size > 0x7FF00000u) return 0;
    uint32_t old = MEM32(block - 8);
    uint8_t *p;
    if (in_place_only) {
        p = (uint8_t *)mspace_realloc_in_place(space, GPTR(block - 8), (size_t)size + 8);
        if (!p) return 0;
    } else {
        p = (uint8_t *)mspace_realloc(space, GPTR(block - 8), (size_t)size + 8);
        if (!p) return 0;
    }
    uint32_t moved = GVA(p) + 8;
    MEM32(moved - 8) = size;
    MEM32(moved - 4) = BLOCK_MAGIC ^ handle;
    if (zero && size > old) memset(GPTR(moved + old), 0, size - old);
    return moved;
}

uint32_t void_galloc(uint32_t size) { return void_heap_alloc(void_process_heap(), size, 1); }
void void_gfree(uint32_t va) { if (va) void_heap_free(void_process_heap(), va); }

uint32_t void_gstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    uint32_t va = void_galloc((uint32_t)n);
    if (va) memcpy(GPTR(va), s, n);
    return va;
}
