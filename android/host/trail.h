/* A trail: the addresses a walk over guest objects read the last time, in their order.
 *
 * The engine walks thousands of small objects spread over the guest heap once a frame, each found through the one
 * before: on an in-order core (Cortex-A53) every one is a wait of 350 to 500 cycles for memory and the page table,
 * with nothing else done meanwhile. The walks hardly change from one frame to the next, so the last one says what
 * to fetch: each step notes its address and fetches the one that stood some steps further on, which brings the
 * wait down to about 95 cycles (measured, Kirin 659). A mark (the address of a tree node, say) finds the place in
 * the last walk again after something has come or gone.
 * A trail is only a hint. It feeds prefetches, which cannot fault, and never decides anything. The owner of the
 * machine is its only user.
 * A core that goes on past a miss by itself gains nothing and pays for the notes (Cortex-A76: up to a half more for
 * the traversal). So the traversal is timed with and without them, a few frames each, and does what was faster; it
 * asks again now and then, and soon when another scene is there. The file trail-original with 1 turns the trails off for good. */
#ifndef VOID_TRAIL_H
#define VOID_TRAIL_H
#include <stdint.h>

enum { TRAIL_STEPS = 1 << 15, TRAIL_MARKS = 1 << 11, TRAIL_AHEAD = 12, TRAIL_SEARCH = 32 };
typedef struct trail_mark_at { uint32_t key, at; } trail_mark_at;
typedef struct void_trail {
    uint32_t at, last, end;                         /* steps noted; the place in the last walk and its length */
    uint32_t marks, mark, mark_end;                 /* the same for the marks */
    uint32_t bank;
    uint32_t step[2][TRAIL_STEPS];
    trail_mark_at marked[2][TRAIL_MARKS];
} void_trail;

extern int void_trail_on;                           /* in use now */
extern int void_trail_mode;                         /* 0 never, 1 always, 2 by the clock; -1 until the file has been looked for */
void void_trail_time(uint32_t ticks, uint32_t nodes);   /* what one traversal took and how many nodes it found */
void void_trail_frame(void);                            /* a frame has been presented: sets void_trail_on */
static inline uint32_t trail_ticks(void)
{
#if defined(__aarch64__)
    uint64_t ticks;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(ticks));
    return (uint32_t)ticks;
#else
    return (uint32_t)__rdtsc();
#endif
}

/* A walk begins: what the last one noted becomes the hint. */
static inline void trail_begin(void_trail *t)
{
    t->end = t->at < TRAIL_STEPS ? t->at : TRAIL_STEPS;
    t->mark_end = t->marks < TRAIL_MARKS ? t->marks : TRAIL_MARKS;
    t->bank ^= 1u;
    t->at = t->last = t->marks = t->mark = 0;
}
/* t: NULL when the trails are off */
static inline __attribute__((always_inline)) void trail_step(void_trail *t, uint32_t va)
{
    if (!t) return;
    const uint32_t bank = t->bank, ahead = t->last++ + TRAIL_AHEAD;
    if (!(t->at & 15u)) {       /* the notes themselves: between the walk's misses no hardware prefetcher follows them */
        __builtin_prefetch(&t->step[bank ^ 1u][ahead + 32u]);
        __builtin_prefetch(&t->step[bank][t->at + 32u], 1);
    }
    if (ahead < t->end) __builtin_prefetch(GPTR(t->step[bank ^ 1u][ahead]));
    if (t->at < TRAIL_STEPS) t->step[bank][t->at++] = va;
}
static inline void trail_mark(void_trail *t, uint32_t key)
{
    if (!t) return;
    const trail_mark_at *const old = t->marked[t->bank ^ 1u];
    for (uint32_t i = t->mark; i < t->mark_end && i < t->mark + TRAIL_SEARCH; ++i)
        if (old[i].key == key) { t->last = old[i].at; t->mark = i + 1u; break; }
    if (t->marks < TRAIL_MARKS) t->marked[t->bank][t->marks++] = (trail_mark_at){key, t->at};
}
#endif
