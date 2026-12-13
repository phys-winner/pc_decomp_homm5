/* granny2.dll 2.5.0.5 (Tribes of the East): the animation sampling of
 * GrannySampleModelAnimations, about a seventh of the game thread on the
 * adventure map (Pixel 10a, 2026-11-22).
 *
 *   0x50047010 GrannySampleModelAnimations -> 0x50002700 (timer, begin, the
 *   model's bindings, end) -> 0x50002300 -> the binding's callback through
 *   its table: 0x50016F40 for a controlled animation (the only kind the game
 *   uses), which samples every bound track (0x5003CE40: three curves through
 *   0x5003CFC0, the knot search 0x500127B0, the window 0x500128A0 and the
 *   B-spline samplers of the tables 0x50056648/0x500566E8) and accumulates
 *   it into the local pose (0x50028950).
 *
 * The profile of the lifted chain is memory latency: 40-60 % of each body's
 * samples sit on the instruction after its first load of a bound track, a
 * source track, a curve's knots or controls or a pose entry. Each bone is a
 * chain of dependent misses and the bones run one after another.
 *
 * Native accumulate (mode 2, the default): the callback 0x50016F40 runs here.
 * A prefetch pass first touches what the bones will read, level by level
 * over all the bones of the call (bound tracks and pose entries; the source
 * tracks; the curves' knots or a constant curve's controls; the controls
 * around the clock's knot), so the misses of different bones overlap; it only
 * loads pointers the original loads too. Then the bone loop, the track and
 * curve sampling, the knot search, the window into the curve and the
 * accumulation into the pose run natively, each with the original's
 * statements: the x87 model's rounding of every result (fp_pc) and float
 * store (fp_f32), the x87 compare encoding (void_fpu_cmp, the C0/C3 tests and
 * the parity jumps), every guest load and store above the final ESP, the
 * back-edge counter edge by edge (so the machine is handed over at the same
 * points) and the registers the original's exit publishes. The B-spline
 * samplers are their production bodies with local registers
 * (granny_samplers.inc, tools/granny_native_gen.py). Lifted bodies still run,
 * as guest calls, for what is not per bone or not common: the control's
 * weight, clock and loop flags (0x50016680, 0x500169A0, 0x50016760: the clock
 * update writes the control), a window that wraps around the curve's ends
 * (0x500128A0, then 0x5002A250 for quaternions), a sampler outside the tables'
 * known entries and their error paths. A call with a non-zero allowed error
 * (LOD sampling) or before the callback's timer is registered runs the
 * original body whole. The stack below the final ESP (the original's frame)
 * is not reproduced: nothing reads it after the return.
 *
 * Modes (<data>/native-granny-original = 1 forces 0, cached per process):
 *   0 the original body; 1 the prefetch pass, then the original body;
 *   2 the native accumulate (default); 3 check: the native accumulate on a
 *   snapshot, then the original on the same input, and every difference in
 *   the pose entries, the window buffers, the argument slots, the callee-saved
 *   registers, ESP, the x87 compare state and the back-edge count is logged;
 *   4 the native accumulate without the look-ahead; 5 with farther look-ahead distances.
 * <data>/native-granny-live: its first byte ('0'..'4'), read at most once a
 * second, selects the mode in the running process (same-process A/B).
 * Statistics every 10 s with debug.homm5.granny_stats=1 or <data>/native-granny-stats. */
#define RECOMP_GENERATED_CODE
#define RECOMP_LOCAL_REGS
#define RECOMP_PLAIN_MEMORY
#include "host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "native_mode.h"
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

/* All three editions: granny2.dll 2.5.0.5 is byte-identical in them (only the file's overlay differs) and
 * loads at 0x50000000 in each, so every address below holds for Heroes V 1.6 and Hammers of Fate 2.1 too. */

/* the production statements keep their x87-model no-ops (fstp st(0), unused shadows) */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-value"
#pragma clang diagnostic ignored "-Wself-assign"
#pragma clang diagnostic ignored "-Wunused-but-set-variable"
#include "granny_samplers.inc"
#pragma clang diagnostic pop

extern void sub_50016F40(void);
extern void sub_50016680(void);
extern void sub_500169A0(void);
extern void sub_50016760(void);
extern void sub_500128A0(void);
extern void sub_5002A250(void);
extern void sub_50012680(void);

#define GRANNY_ACCUMULATE 0x50016F40u   /* controlled animation: AccumulateBindingState */
#define GN_TIMER_CURRENT  0x5005A470u   /* granny's current timer block */
#define GN_TIMER_FLAG     0x5005DE24u   /* byte: bit 0 once the callback's block is registered */
#define GN_TIMER_BLOCK    0x5005DE34u   /* the callback's timer block */
#define GN_F_ZERO         0x5004C0CCu   /* float 0 */
#define GN_F_MIN_WEIGHT   0x5004C0C8u   /* float 0.001 */
#define GN_F_ONE          0x5004C0D0u   /* float 1 */
#define GN_IDENTITY_Q     0x5004C610u   /* 4 floats: the identity quaternion */
#define GN_KNOT_BUFFER    0x50076460u   /* the window's knots when it wraps */
#define GN_CONTROL_BUFFER 0x50076388u   /* and its controls */
#define GN_TABLE_PLAIN    0x50056648u   /* samplers [dimension + 10 * degree] */
#define GN_TABLE_NORMAL   0x500566E8u   /* normalized samplers */

static inline uint8_t ld8(uint32_t va) { return *(const uint8_t *)GPTR(va); }
static inline uint32_t ld32(uint32_t va) { uint32_t v; memcpy(&v, GPTR(va), 4); return v; }
static inline float ldf(uint32_t va) { float v; memcpy(&v, GPTR(va), 4); return v; }
static inline void st32(uint32_t va, uint32_t v) { memcpy(GPTR(va), &v, 4); }
static inline void stf(uint32_t va, float v) { memcpy(GPTR(va), &v, 4); }
static inline float f32(uint32_t bits) { float v; memcpy(&v, &bits, 4); return v; }
static inline uint32_t bits32(float v) { uint32_t b; memcpy(&b, &v, 4); return b; }
static inline void pf(uint32_t va) { __builtin_prefetch(GPTR(va), 0, 3); }
static inline void pfw(uint32_t va) { __builtin_prefetch(GPTR(va), 1, 3); }

/* fnstsw's AH after a compare (FPU_CMP: -1 less, 0 equal, 1 greater, 2 unordered) */
static inline unsigned x87_ah(int cmp) {
    if (cmp >= 0x10000) return (unsigned)((cmp & 0x4700) >> 8);
    return cmp == 2 ? 0x45u : cmp < 0 ? 0x01u : cmp == 0 ? 0x40u : 0x00u;
}
static inline int x87_compare(double a, double b)
{
    const int cmp = FPU_CMP(a, b);
    void_fpu_cmp = cmp;
    return cmp;
}
/* Production fcomp is fp_push plus fp_pop inside one H5_LF_CANONICAL block.
 * The push slides the window down and the pop slides it back, so g_fp_sp is
 * unchanged and tags already match without this kernel touching them. The
 * old cache-pop model left the window one slot lower; that is not what the
 * lifted body does. A scalar compare stands in for that fcomp and must not
 * move the window. */
static void gn_slide_fcomp(void)
{
}
/* x86 PF of a byte: set for an even number of 1 bits */
static inline int parity_even(unsigned byte) { return !(__builtin_popcount(byte & 0xFFu) & 1); }

/* One backward branch of the original (RECOMP_BACKEDGE): the counter, and the
 * hand-over at the threshold with this kernel's stack in g_esp. */
static uint32_t gn_handovers;          /* hand-overs so far: a search done ahead is stale after one */
static int gn_foreign_code;            /* this call ran code outside the kernel's known writes */
static void (*gn_saved_hook)(void);
/* recomp_yield_hook during a native call: counts every hand-over, also those inside lifted callees */
static void gn_counting_hook(void)
{
    ++gn_handovers;
    gn_saved_hook();
}
static inline void gn_edge(uint32_t esp)
{
    if (++g_backedges >= RECOMP_YIELD_EVERY && recomp_yield_hook) {
        g_backedges = 0;
        g_esp = esp;
        recomp_yield_hook();
    }
}

/* A lifted cdecl function with the stack at `esp` (its frame below), like
 * RECOMP_CALL_P(.., 0x17, 0x17, 0, ..): arguments, the return slot, ESP
 * through the global. Returns EAX; an x87 result is on the global window. */
static uint32_t guest_call(void (*fn)(void), uint32_t esp, int n, const uint32_t *args)
{
    for (int i = n - 1; i >= 0; --i) { esp -= 4u; st32(esp, args[i]); }
    esp -= 4u;
    st32(esp, RECOMP_RETADDR);
    g_esp = esp;
    fn();
    return g_eax;
}

/* ---------------------------------------------------------------- mode */
static int live_read(char *first)
{
    char path[1024];
    const char *directory = void_data_dir();
    int length = directory ? snprintf(path, sizeof path, "%s/native-granny-live", directory) : -1;
    if (length < 0 || (size_t)length >= sizeof path) return 0;
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
    int c = fgetc(file);
    fclose(file);
    *first = c == EOF ? 0 : (char)c;
    return 1;
}

#define GN_DEFAULT_MODE 2

static int granny_mode(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    static _Atomic(int) live = -2;            /* -2 not looked at, -1 no live file, else the mode */
    static _Atomic(uint64_t) next_read;
    const int original = void_native_mode_get(&cache, "native-granny-original",
                                              "[granny-native] original=%d (cached for this process)");
    const int fixed = original ? 0 : GN_DEFAULT_MODE;
    int choice = __c11_atomic_load(&live, __ATOMIC_ACQUIRE);
    if (choice == -1) return fixed;
    const uint64_t now = void_perf_now_ns();
    if (choice != -2 && now < __c11_atomic_load(&next_read, __ATOMIC_RELAXED)) return choice;
    char first = 0;
    if (!live_read(&first)) {
        if (choice == -2) {
            __c11_atomic_store(&live, -1, __ATOMIC_RELEASE);
            return fixed;
        }
        first = (char)('0' + choice);
    }
    const int next = first >= '0' && first <= '5' ? first - '0' : fixed;
    __c11_atomic_store(&next_read, now + 1000000000ull, __ATOMIC_RELAXED);
    if (next != choice) void_log("[granny-native] live mode=%d", next);
    __c11_atomic_store(&live, next, __ATOMIC_RELEASE);
    return next;
}

/* ---------------------------------------------------------- statistics */
static int stats_on = -1;
static struct {
    uint64_t calls, bones, tracks, curves[3][3];  /* [position, orientation, scale-shear][none, constant, spline] */
    uint64_t degree[3][4], wide, big_calls, native, fallback, wraps, foreign;
    uint64_t start_ns;
} st;

static void stats_flush(uint64_t now)
{
    if (!st.start_ns) { st.start_ns = now; return; }
    if (now - st.start_ns < 10000000000ull) return;
    void_log("[granny-native] %.1f s: %llu calls (%llu native, %llu original), %llu bones, %llu tracks; "
             "pos none/const/spline %llu/%llu/%llu ori %llu/%llu/%llu ss %llu/%llu/%llu; degree pos %llu/%llu/%llu/%llu "
             "ori %llu/%llu/%llu/%llu ss %llu/%llu/%llu/%llu; wide %llu; wrapped windows %llu; other samplers %llu",
             (now - st.start_ns) / 1e9, (unsigned long long)st.calls, (unsigned long long)st.native,
             (unsigned long long)st.fallback, (unsigned long long)st.bones, (unsigned long long)st.tracks,
             (unsigned long long)st.curves[0][0], (unsigned long long)st.curves[0][1], (unsigned long long)st.curves[0][2],
             (unsigned long long)st.curves[1][0], (unsigned long long)st.curves[1][1], (unsigned long long)st.curves[1][2],
             (unsigned long long)st.curves[2][0], (unsigned long long)st.curves[2][1], (unsigned long long)st.curves[2][2],
             (unsigned long long)st.degree[0][0], (unsigned long long)st.degree[0][1], (unsigned long long)st.degree[0][2],
             (unsigned long long)st.degree[0][3], (unsigned long long)st.degree[1][0], (unsigned long long)st.degree[1][1],
             (unsigned long long)st.degree[1][2], (unsigned long long)st.degree[1][3], (unsigned long long)st.degree[2][0],
             (unsigned long long)st.degree[2][1], (unsigned long long)st.degree[2][2], (unsigned long long)st.degree[2][3],
             (unsigned long long)st.wide, (unsigned long long)st.wraps, (unsigned long long)st.foreign);
    memset(&st, 0, sizeof st);
    st.start_ns = now;
}

static void stats_call(uint32_t bt0, int first, int count)
{
    st.calls++;
    st.bones += (uint64_t)count;
    if (count > 512) st.big_calls++;
    for (int i = 0; i < count; ++i) {
        const uint32_t src = ld32(bt0 + 20u * (uint32_t)(first + i) + 4u);
        if (!src) continue;
        st.tracks++;
        for (int c = 0; c < 3; ++c) {
            const uint32_t curve = src + 4u + 20u * (uint32_t)c;
            const int32_t degree = (int32_t)ld32(curve), knots = (int32_t)ld32(curve + 4u),
                          controls = (int32_t)ld32(curve + 12u);
            if (knots > 1) {
                st.curves[c][2]++;
                if (degree >= 0 && degree < 4) st.degree[c][degree]++; else st.wide++;
            } else if (knots == 1 || controls) {
                st.curves[c][1]++;
            } else {
                st.curves[c][0]++;
            }
        }
    }
}

static int stats_enabled(void)
{
    char value[96] = "";
#ifdef __ANDROID__
    __system_property_get("debug.homm5.granny_stats", value);
#endif
    if (value[0] == '1') return 1;
    char path[1024];
    const char *directory = void_data_dir();
    if (!directory || snprintf(path, sizeof path, "%s/native-granny-stats", directory) >= (int)sizeof path) return 0;
    FILE *file = fopen(path, "rb");
    if (file) fclose(file);
    return file != NULL;
}

/* ------------------------------------------------------------- prefetch */
/* The knot the clock is at, as 0x500127B0 finds it (lower bound in a sorted
 * array; only used to choose cache lines, so NaN and ties need not match). */
static int32_t knot_estimate(uint32_t knots, int32_t count, float t)
{
    int32_t lo = 0, hi = count - 1;
    while (lo < hi) {
        const int32_t mid = (lo + hi + 1) >> 1;
        if (ldf(knots + 4u * (uint32_t)mid) <= t) lo = mid; else hi = mid - 1;
    }
    return lo;
}

#define PREFETCH_CHUNK 256

static void prefetch_pass(uint32_t bt0, int first, int count, uint32_t pose, float t)
{
    static const uint32_t dims[3] = {3, 4, 9};
    uint32_t srcs[PREFETCH_CHUNK];
    if (!(t >= 0.0f)) t = 0.0f;
    const uint32_t entries = ld32(pose + 4u);
    for (int base = 0; base < count; base += PREFETCH_CHUNK) {
        const int n = count - base < PREFETCH_CHUNK ? count - base : PREFETCH_CHUNK;
        const uint32_t b0 = (uint32_t)(first + base);
        /* level 0: the bound tracks (20 bytes each) and the pose entries (80 bytes, written) */
        for (uint32_t a = (bt0 + 20u * b0) & ~63u; a < bt0 + 20u * (b0 + (uint32_t)n); a += 64u) pf(a);
        for (uint32_t a = (entries + 80u * b0) & ~63u; a < entries + 80u * (b0 + (uint32_t)n); a += 64u) pfw(a);
        /* level 1: the source tracks (16 dwords) */
        for (int i = 0; i < n; ++i) {
            const uint32_t src = ld32(bt0 + 20u * (b0 + (uint32_t)i) + 4u);
            srcs[i] = src;
            if (src) { pf(src); pf(src + 60u); }
        }
        /* level 2: the curves' knots, or a constant curve's controls */
        for (int i = 0; i < n; ++i) {
            const uint32_t src = srcs[i];
            if (!src) continue;
            for (int c = 0; c < 3; ++c) {
                const uint32_t curve = src + 4u + 20u * (uint32_t)c;
                const int32_t knots = (int32_t)ld32(curve + 4u);
                if (knots > 1) {
                    const uint32_t k0 = ld32(curve + 8u);
                    const uint32_t end = k0 + 4u * (uint32_t)(knots > 256 ? 256 : knots);
                    for (uint32_t a = k0 & ~63u; a < end; a += 64u) pf(a);
                } else if (knots == 1 || ld32(curve + 12u)) {
                    pf(ld32(curve + 16u));
                }
            }
        }
        /* level 3: the controls around the clock's knot */
        for (int i = 0; i < n; ++i) {
            const uint32_t src = srcs[i];
            if (!src) continue;
            for (int c = 0; c < 3; ++c) {
                const uint32_t curve = src + 4u + 20u * (uint32_t)c;
                const int32_t knots = (int32_t)ld32(curve + 4u);
                if (knots <= 1 || knots > 4096) continue;
                const int32_t degree = (int32_t)ld32(curve);
                if (degree < 0 || degree > 3) continue;
                const int32_t k = knot_estimate(ld32(curve + 8u), knots, t);
                int32_t lo = k - degree - 1, hi = k + degree + 1;
                if (lo < 0) lo = 0;
                if (hi > knots) hi = knots;
                const uint32_t controls = ld32(curve + 16u), size = 4u * dims[c];
                for (uint32_t a = (controls + size * (uint32_t)lo) & ~63u; a < controls + size * (uint32_t)hi; a += 64u) pf(a);
            }
        }
    }
}

/* ------------------------------------------------------- native kernels */
typedef struct gn_ctx {       /* 0x50016F40's sample context at ebp-0x28 */
    uint32_t clock;           /* float */
    uint8_t underflow, overflow;
    int32_t frame;
} gn_ctx;

/* 0x5002B2C0: n dwords forward, one back edge each */
static void gn_copy(uint32_t n, uint32_t src, uint32_t dst, uint32_t esp)
{
    if (!n) return;
    const uint32_t delta = dst - src;
    do {
        st32(src + delta, ld32(src));
        src += 4u;
        gn_edge(esp);
    } while (--n);
}

/* 0x500127B0: the knot, plus one, the clock falls behind (binary search),
 * without its effects: the back edges it takes and its last x87 compare are
 * returned for gn_knot_effects to apply where the original runs the search.
 * Only reads the curve's knots, so a search done ahead gives the same result. */
typedef struct gn_knot {
    uint32_t curve;           /* the curve it was found for (0: none) */
    uint32_t handovers;       /* gn_handovers when it was found */
    int32_t result;
    uint32_t edges;
    unsigned cmps;            /* fcomps the lifted search executed (each slides the window) */
    int cmp;                  /* the last FPU_CMP (count > 1 compares at least once) */
} gn_knot;

static void gn_knot_search(gn_knot *out, int32_t count, uint32_t knots, uint32_t clock)
{
    int32_t c = count, base = 0;
    uint32_t p = knots, edges = 0;
    unsigned cmps = 0;
    int cmp = 0;
    out->edges = 0;
    out->cmps = 0;
    if (c <= 1) { out->result = base + 1; out->cmp = -3; return; }
    const double t = (double)f32(clock);
    for (;;) {
        const int odd = c & 1;
        const int32_t half = c / 2;               /* cdq; sub; sar: toward zero */
        c = half;
        cmp = FPU_CMP(t, (double)ldf(p + 4u * (uint32_t)half));
        ++cmps;
        const unsigned ah = x87_ah(cmp);
        if (!odd) {
            if (!(ah & 0x41u)) {
                cmp = FPU_CMP(t, (double)ldf(p + 4u * (uint32_t)half + 4u));
                ++cmps;
                if (!parity_even(x87_ah(cmp) & 0x41u)) {      /* jnp */
                    out->result = base + half + 1;
                    out->edges = edges;
                    out->cmps = cmps;
                    out->cmp = cmp;
                    return;
                }
                base = base + half + 1;
                p = p + 4u * (uint32_t)half + 4u;
                c = half - 1;
            }
        } else {
            if (!(ah & 0x41u)) {
                base += half;
                p += 4u * (uint32_t)half;
            }
            c = half + 1;
        }
        ++edges;
        if (!(c > 1)) break;
    }
    out->result = base + 1;
    out->edges = edges;
    out->cmps = cmps;
    out->cmp = cmp;
}

static int32_t gn_knot_effects(const gn_knot *found, uint32_t esp)
{
    if (found->cmp != -3) void_fpu_cmp = found->cmp;
    for (unsigned i = 0; i < found->cmps; ++i) gn_slide_fcomp();
    for (uint32_t i = 0; i < found->edges; ++i) gn_edge(esp);
    return found->result;
}

/* 0x50012680 and its tables: the sampler for (degree, dimension) */
static void gn_sample(uint32_t degree, uint32_t dimension, uint32_t ti, uint32_t pi, uint32_t clock, uint32_t out,
                      uint32_t esp)
{
    const uint32_t normalize_arg = (clock & 0xFFFFFF00u) | (dimension == 4u);
    if ((int32_t)degree >= 0 && (int32_t)degree < 4 && (int32_t)dimension >= 0 && (int32_t)dimension < 10) {
        const uint32_t table = dimension == 4u ? GN_TABLE_NORMAL : GN_TABLE_PLAIN;
        const uint32_t fn = ld32(table + 4u * (dimension + 10u * degree));
        if (fn) {
            const uint32_t frame = esp - 0x20u;     /* the sampler's entry ESP (return slot) */
            st32(frame + 4u, ti);
            st32(frame + 8u, pi);
            st32(frame + 12u, clock);
            st32(frame + 16u, out);
            st32(frame, RECOMP_RETADDR);
            gs_sampler_fn native = gs_sampler(fn);
            if (native) {
                native(frame);
            } else {
                st.foreign++;
                gn_foreign_code = 1;
                g_esp = frame;
                void_resolve(fn)();
            }
            return;
        }
    }
    gn_foreign_code = 1;
    const uint32_t args[7] = {degree, dimension, normalize_arg, ti, pi, clock, out};
    guest_call(sub_50012680, esp, 7, args);
}

/* 0x5003CFC0: one curve at the context's clock into `out` (dimension floats);
 * `ahead` is the knot search done earlier for this curve, if any. */
static void gn_curve(const gn_ctx *ctx, uint32_t dimension, uint32_t curve, uint32_t out, uint32_t esp,
                     const gn_knot *ahead)
{
    const int32_t knot_count = (int32_t)ld32(curve + 4u);
    if (knot_count <= 1) {
        gn_copy(dimension, ld32(curve + 16u), out, esp);
        return;
    }
    gn_knot found;
    if (!ahead || ahead->curve != curve || ahead->handovers != gn_handovers || gn_foreign_code) {
        gn_knot_search(&found, knot_count, ld32(curve + 8u), ctx->clock);
        ahead = &found;
    }
    const int32_t k = gn_knot_effects(ahead, esp);
    const uint32_t degree = ld32(curve);
    /* 0x500128A0's direct case: the window [k - degree, k + degree) inside the curve */
    int32_t count = knot_count;
    const uint32_t next = ctx->overflow ? curve : 0u;
    if (count != 0 && next) --count;
    const uint32_t start = (uint32_t)k - degree;
    uint32_t ti, pi;
    if ((int32_t)start >= 0 && !((int32_t)(start + 2u * degree) > count)) {
        ti = ld32(curve + 8u) + 4u * (uint32_t)k;
        pi = ld32(curve + 16u) + 4u * (uint32_t)((int32_t)dimension * k);
    } else {
        st.wraps++;
        const uint32_t slots = esp - 8u, call_esp = esp - 0x10u;    /* ti, pi out-slots above the call */
        const uint32_t args[9] = {dimension, ctx->underflow ? curve : 0u, curve, next, (uint32_t)k,
                                  GN_KNOT_BUFFER, GN_CONTROL_BUFFER, slots, slots + 4u};
        const uint32_t built = guest_call(sub_500128A0, call_esp, 9, args) & 0xFFu;
        ti = ld32(slots);
        pi = ld32(slots + 4u);
        if (built && dimension == 4u) {
            const uint32_t args2[2] = {ld32(curve) + 1u, GN_CONTROL_BUFFER};
            guest_call(sub_5002A250, call_esp, 2, args2);
        }
    }
    gn_sample(ld32(curve), dimension, ti, pi, ctx->clock, out, esp);
}

/* 0x5003CE40: the source track's three curves into the transform at `xf`;
 * `ahead` (3 entries or NULL) the knot searches done earlier. */
static void gn_track(const gn_ctx *ctx, uint32_t src, uint32_t xf, uint32_t esp, const gn_knot *ahead)
{
    if (ld32(src + 0x08u)) {
        st32(xf, ld32(xf) | 1u);
        gn_curve(ctx, 3u, src + 0x04u, xf + 0x04u, esp, ahead ? &ahead[0] : NULL);
    } else if (ld32(src + 0x10u)) {
        st32(xf, ld32(xf) | 1u);
        const int32_t n = (int32_t)ld32(src + 0x10u);
        uint32_t i = 3u * (uint32_t)ctx->frame;
        if (!((int32_t)i < n)) i = (uint32_t)n - 3u;
        const uint32_t from = ld32(src + 0x14u) + 4u * i;
        st32(xf + 0x04u, ld32(from));
        st32(xf + 0x08u, ld32(from + 4u));
        st32(xf + 0x0Cu, ld32(from + 8u));
    } else {
        st32(xf + 0x0Cu, 0);
        st32(xf + 0x08u, 0);
        st32(xf + 0x04u, 0);
    }
    if (ld32(src + 0x1Cu)) {
        st32(xf, ld32(xf) | 2u);
        gn_curve(ctx, 4u, src + 0x18u, xf + 0x10u, esp, ahead ? &ahead[1] : NULL);
    } else if (ld32(src + 0x24u)) {
        st32(xf, ld32(xf) | 2u);
        const int32_t n = (int32_t)ld32(src + 0x24u);
        uint32_t i = 4u * (uint32_t)ctx->frame;
        if (!((int32_t)i < n)) i = (uint32_t)n - 4u;
        const uint32_t from = ld32(src + 0x28u) + 4u * i;
        st32(xf + 0x10u, ld32(from));
        st32(xf + 0x14u, ld32(from + 4u));
        st32(xf + 0x18u, ld32(from + 8u));
        st32(xf + 0x1Cu, ld32(from + 12u));
    } else {
        st32(xf + 0x10u, 0);
        st32(xf + 0x14u, 0);
        st32(xf + 0x18u, 0);
        st32(xf + 0x1Cu, 0x3F800000u);
    }
    if (ld32(src + 0x30u)) {
        st32(xf, ld32(xf) | 4u);
        gn_curve(ctx, 9u, src + 0x2Cu, xf + 0x20u, esp, ahead ? &ahead[2] : NULL);
    } else if (ld32(src + 0x38u)) {
        st32(xf, ld32(xf) | 4u);
        const int32_t n = (int32_t)ld32(src + 0x38u);
        uint32_t i = 9u * (uint32_t)ctx->frame;
        if (!((int32_t)i < n)) i = (uint32_t)n - 9u;
        const uint32_t from = ld32(src + 0x3Cu) + 4u * i;
        for (uint32_t j = 0; j < 9u; ++j) st32(xf + 0x20u + 4u * j, ld32(from + 4u * j));
    } else {
        st32(xf + 0x24u, 0);
        st32(xf + 0x28u, 0);
        st32(xf + 0x2Cu, 0);
        st32(xf + 0x34u, 0);
        st32(xf + 0x38u, 0);
        st32(xf + 0x3Cu, 0);
        st32(xf + 0x20u, 0x3F800000u);
        st32(xf + 0x30u, 0x3F800000u);
        st32(xf + 0x40u, 0x3F800000u);
    }
}

/* 0x5003D080: the source track's first controls (its LOD transform) */
static void gn_lod_transform(uint32_t src, uint32_t xf)
{
    if ((int32_t)ld32(src + 0x10u) <= 0) {
        st32(xf + 0x0Cu, 0);
        st32(xf + 0x08u, 0);
        st32(xf + 0x04u, 0);
    } else {
        st32(xf, ld32(xf) | 1u);
        const uint32_t from = ld32(src + 0x14u);
        for (uint32_t j = 0; j < 3u; ++j) st32(xf + 0x04u + 4u * j, ld32(from + 4u * j));
    }
    if ((int32_t)ld32(src + 0x24u) <= 0) {
        st32(xf + 0x10u, 0);
        st32(xf + 0x14u, 0);
        st32(xf + 0x18u, 0);
        st32(xf + 0x1Cu, 0x3F800000u);
    } else {
        st32(xf, ld32(xf) | 2u);
        const uint32_t from = ld32(src + 0x28u);
        for (uint32_t j = 0; j < 4u; ++j) st32(xf + 0x10u + 4u * j, ld32(from + 4u * j));
    }
    if ((int32_t)ld32(src + 0x38u) <= 0) {
        st32(xf + 0x20u, 0x3F800000u);
        st32(xf + 0x30u, 0x3F800000u);
        st32(xf + 0x40u, 0x3F800000u);
        st32(xf + 0x24u, 0);
        st32(xf + 0x28u, 0);
        st32(xf + 0x2Cu, 0);
        st32(xf + 0x34u, 0);
        st32(xf + 0x38u, 0);
        st32(xf + 0x3Cu, 0);
    } else {
        st32(xf, ld32(xf) | 4u);
        const uint32_t from = ld32(src + 0x3Cu);
        for (uint32_t j = 0; j < 9u; ++j) st32(xf + 0x20u + 4u * j, ld32(from + 4u * j));
    }
}

/* 0x5003C5B0: a track mask's weight */
static double gn_mask(uint32_t mask, uint32_t index)
{
    if ((int32_t)index >= (int32_t)ld32(mask + 4u)) return (double)ldf(mask);
    return (double)ldf(ld32(mask + 8u) + 4u * index);
}

/* The pose accumulation rounds with local copies of the masks as well (no guest call inside). */
#undef fp_pc
#undef fp_f32
#define fp_pc(v) gs_pc((v), gs_round_mask)
#define fp_f32(v) gs_f32((v), gs_store_mask)
/* A C expression `a * b` keeps the right-hand NaN. The lifted body is
 * `_st[0] *= mem` / `_st[0] += mem` on a memory slot, which keeps the left
 * one. The volatile slot is that store. Finite results match either form. */
static float gn_st_mul(float left, float right, uint64_t rm, uint64_t sm)
{
    volatile double s = (double)left;
    s *= (double)right;
    return gs_f32(gs_pc(s, rm), sm);
}
static float gn_st_muladd(float left, float right, float add, uint64_t rm, uint64_t sm)
{
    volatile double s = (double)left;
    s *= (double)right;
    double t = gs_pc(s, rm);
    t += (double)add;
    return gs_f32(gs_pc(t, rm), sm);
}
static float gn_st_add(float left, float right, uint64_t rm, uint64_t sm)
{
    volatile double s = (double)left;
    s += (double)right;
    return gs_f32(gs_pc(s, rm), sm);
}
static double gn_st_mul_d(float left, float right, uint64_t rm)
{
    volatile double s = (double)left;
    s *= (double)right;
    return gs_pc(s, rm);
}

/* 0x50028950: the transform at `xf` into the pose entry of `bone` with `weight`
 * (float bits); mode 1 negates the orientation's weight, mode 2 when the
 * orientation points away from the reference skeleton's bone. */
static void gn_pose_add(uint32_t pose, uint32_t bone, uint32_t weight, uint32_t reference, uint32_t mode, uint32_t xf)
{
    GS_MASKS();
    const double w = (double)f32(weight);
    double v6 = w;
    if (mode == 1u) {
        v6 = -w;
    } else if (mode == 2u) {
        const uint32_t r = ld32(reference + 8u) + 0x9Cu * bone;
        volatile double dot = gn_st_mul_d(ldf(r + 0x24u), ldf(xf + 0x1Cu), gs_round_mask);
        dot += gn_st_mul_d(ldf(r + 0x20u), ldf(xf + 0x18u), gs_round_mask);
        dot = fp_pc(dot);
        dot += gn_st_mul_d(ldf(r + 0x1Cu), ldf(xf + 0x14u), gs_round_mask);
        dot = fp_pc(dot);
        dot += gn_st_mul_d(ldf(r + 0x18u), ldf(xf + 0x10u), gs_round_mask);
        dot = fp_pc(dot);
        if (x87_ah(x87_compare(dot, (double)ldf(GN_F_ZERO))) & 0x01u) v6 = -w;
        gn_slide_fcomp(); /* 0x5002899E: fld/fcomp, cache pop leaves the window lower */
    }
    const uint32_t entry = ld32(pose + 4u) + 80u * bone;
    if (ld32(entry + 0x4Cu) == ld32(pose + 0x0Cu)) {
        st32(entry + 0x08u, ld32(entry + 0x08u) | ld32(xf));
        for (uint32_t j = 0; j < 3u; ++j) {
            const uint32_t d = entry + 0x0Cu + 4u * j;
            stf(d, gn_st_muladd(f32(weight), ldf(xf + 0x04u + 4u * j), ldf(d), gs_round_mask, gs_store_mask));
        }
        for (uint32_t j = 0; j < 4u; ++j) {
            const uint32_t d = entry + 0x18u + 4u * j;
            stf(d, gn_st_muladd((float)v6, ldf(xf + 0x10u + 4u * j), ldf(d), gs_round_mask, gs_store_mask));
        }
        for (uint32_t j = 0; j < 9u; ++j) {
            const uint32_t d = entry + 0x28u + 4u * j;
            stf(d, gn_st_muladd(f32(weight), ldf(xf + 0x20u + 4u * j), ldf(d), gs_round_mask, gs_store_mask));
        }
        st32(entry + 0x04u, ld32(entry + 0x04u) + 1u);
        stf(entry, gn_st_add(f32(weight), ldf(entry), gs_round_mask, gs_store_mask));
        return;
    }
    const unsigned ah = x87_ah(x87_compare(w, (double)ldf(GN_F_ONE)));
    gn_slide_fcomp(); /* 0x50028ABE: fld/fcomp, cache pop leaves the window lower */
    if (!parity_even(ah & 0x44u)) {           /* equal: the whole transform as it is */
        for (uint32_t j = 0; j < 17u; ++j) st32(entry + 0x08u + 4u * j, ld32(xf + 4u * j));
    } else {
        st32(entry + 0x08u, ld32(xf));
        for (uint32_t j = 0; j < 3u; ++j)
            stf(entry + 0x0Cu + 4u * j, gn_st_mul(f32(weight), ldf(xf + 0x04u + 4u * j), gs_round_mask, gs_store_mask));
        for (uint32_t j = 0; j < 9u; ++j)
            stf(entry + 0x28u + 4u * j, gn_st_mul(f32(weight), ldf(xf + 0x20u + 4u * j), gs_round_mask, gs_store_mask));
    }
    for (uint32_t j = 0; j < 4u; ++j)
        stf(entry + 0x18u + 4u * j, gn_st_mul((float)v6, ldf(xf + 0x10u + 4u * j), gs_round_mask, gs_store_mask));
    st32(entry, weight);
    st32(entry + 0x04u, 1u);
    st32(entry + 0x4Cu, ld32(pose + 0x0Cu));
}

/* the rest calls guest functions between its results: back to the globals */
#undef fp_pc
#undef fp_f32
#define fp_pc(v) fp_pc_round(v)
#define fp_f32(v) fp_f32_round(v)

/* The bone loop's look-ahead: three stages run for later bones while a bone is
 * sampled, each reading only what an earlier stage prefetched: the source
 * track (GN_AHEAD_TRACK bones ahead), the curves' knots or a constant curve's
 * control (GN_AHEAD_KNOTS), then the knot search itself and the window's
 * controls (GN_AHEAD_SEARCH). Prefetches and reads of animation data only:
 * the searches' effects are applied where the original searches. */
#define GN_RING 32           /* > the search distance; a power of two */
/* look-ahead distances in bones: mode 2 (default) and mode 5 (a farther set, for A/B) */
static const uint32_t gn_ahead[2][3] = {{10, 6, 3}, {16, 10, 5}};

typedef struct gn_pipe {
    uint32_t bt0, end;
    gn_ctx ctx;
    uint64_t written[3][2];   /* what the loop writes: this call's pose entries, its stack, the window buffers */
    gn_knot knots[GN_RING][3];
} gn_pipe;

/* A search done ahead reads knots before the bones between; it is kept only when none of the loop's writes can
 * reach them (granny's animation data never aliases the pose, but the original would see such a write). */
static int gn_pipe_knots_apart(const gn_pipe *pipe, uint32_t knots, int32_t count)
{
    const uint64_t lo = knots, hi = lo + 4u * (uint64_t)(uint32_t)count;
    for (int i = 0; i < 3; ++i)
        if (lo < pipe->written[i][1] && pipe->written[i][0] < hi) return 0;
    return hi <= 0x100000000ull;
}

static inline uint32_t gn_pipe_src(const gn_pipe *pipe, uint32_t bone)
{
    return ld32(pipe->bt0 + 20u * bone + 4u);
}

static void gn_stage_track(const gn_pipe *pipe, uint32_t bone)
{
    if ((int32_t)bone >= (int32_t)pipe->end) return;
    const uint32_t src = gn_pipe_src(pipe, bone);
    if (src) { pf(src); pf(src + 60u); }
}

static void gn_stage_knots(const gn_pipe *pipe, uint32_t bone)
{
    static const uint32_t dims[3] = {3, 4, 9};
    if ((int32_t)bone >= (int32_t)pipe->end) return;
    const uint32_t src = gn_pipe_src(pipe, bone);
    if (!src) return;
    for (uint32_t c = 0; c < 3u; ++c) {
        const uint32_t curve = src + 4u + 20u * c;
        const int32_t knots = (int32_t)ld32(curve + 4u);
        if (knots > 1) {
            const uint32_t k0 = ld32(curve + 8u);
            const uint32_t end = k0 + 4u * (uint32_t)(knots > 128 ? 128 : knots);
            for (uint32_t a = k0 & ~63u; a < end; a += 64u) pf(a);
        } else if (knots == 1) {
            pf(ld32(curve + 16u));
        } else {
            const int32_t n = (int32_t)ld32(curve + 12u);
            if (n) {
                uint32_t i = dims[c] * (uint32_t)pipe->ctx.frame;
                if (!((int32_t)i < n)) i = (uint32_t)n - dims[c];
                pf(ld32(curve + 16u) + 4u * i);
            }
        }
    }
}

static void gn_stage_search(gn_pipe *pipe, uint32_t bone)
{
    static const uint32_t dims[3] = {3, 4, 9};
    gn_knot *slot = pipe->knots[bone % GN_RING];
    slot[0].curve = slot[1].curve = slot[2].curve = 0;
    if ((int32_t)bone >= (int32_t)pipe->end) return;
    const uint32_t src = gn_pipe_src(pipe, bone);
    if (!src) return;
    for (uint32_t c = 0; c < 3u; ++c) {
        const uint32_t curve = src + 4u + 20u * c;
        const int32_t knots = (int32_t)ld32(curve + 4u);
        if (knots <= 1) continue;
        if (!gn_pipe_knots_apart(pipe, ld32(curve + 8u), knots)) continue;
        gn_knot_search(&slot[c], knots, ld32(curve + 8u), pipe->ctx.clock);
        slot[c].curve = curve;
        slot[c].handovers = gn_handovers;
        const int32_t k = slot[c].result, degree = (int32_t)ld32(curve);
        if (degree < 0 || degree > 3) continue;
        int32_t lo = k - degree, hi = k + degree;
        if (lo < 0) lo = 0;
        if (hi > knots) hi = knots;
        const uint32_t controls = ld32(curve + 16u), size = 4u * dims[c];
        for (uint32_t a = (controls + size * (uint32_t)lo) & ~63u; a < controls + size * (uint32_t)hi; a += 64u) pf(a);
    }
}

/* 0x50016F40 natively. 0: preconditions not met, nothing done (run the original). */
static int gn_accumulate(uint32_t E, int prefetch)
{
    const uint32_t *ahead_set = gn_ahead[prefetch == 2];
    const uint32_t ahead_track = ahead_set[0], ahead_knots = ahead_set[1], ahead_search = ahead_set[2];
    if (!(ld8(GN_TIMER_FLAG) & 1u)) return 0;
    const uint32_t binding = ld32(E + 4u), first = ld32(E + 8u), count = ld32(E + 12u), pose = ld32(E + 16u);
    const uint32_t allowed = ld32(E + 20u);
    if (allowed != 0u) return 0;
    const uint32_t in_ebx = g_ebx, in_esi = g_esi, in_edi = g_edi, in_ebp = g_ebp;
    const uint32_t frame = E - 4u;                    /* ebp after push ebp; mov ebp, esp */
    const uint32_t esp = frame - 0xCCu - 8u;          /* after sub esp, 0xCC; push esi; push edi */
    const uint32_t xf = frame - 0x78u, ctx_flags = frame - 0x20u;
    gn_foreign_code = 0;
    void (*const hook)(void) = recomp_yield_hook;
    if (hook && hook != gn_counting_hook) {
        gn_saved_hook = hook;
        recomp_yield_hook = gn_counting_hook;
    }
    const uint32_t parent = ld32(GN_TIMER_CURRENT);
    st32(GN_TIMER_CURRENT, ld32(GN_TIMER_BLOCK));
    const uint64_t t0 = __rdtsc();
    x87_compare((double)f32(allowed), (double)ldf(GN_F_ZERO));   /* allowed error > 0? (no) */
    uint32_t control = ld32(binding);              /* reloaded before each call, as the original does */
    guest_call(sub_50016680, esp, 1, &control);
    const double weight_d = fp_pop();
    const uint32_t weight = bits32(fp_f32(weight_d));
    if (!(x87_ah(x87_compare(weight_d, (double)ldf(GN_F_MIN_WEIGHT))) & 0x41u)) {
        control = ld32(binding);
        guest_call(sub_500169A0, esp, 1, &control);
        gn_ctx ctx;
        ctx.clock = bits32(fp_f32(fp_pop()));
        const double step = (double)ldf(ld32(ld32(binding + 0x1Cu)) + 8u);
        const float position = fp_f32(fp_pc((double)f32(ctx.clock) / step));
        ctx.frame = (int32_t)fp_round_i32((double)position, (uint16_t)(g_fpu_cw | 0xC00u));
        control = ld32(binding);
        const uint32_t flag_args[3] = {control, ctx_flags, ctx_flags + 1u};
        guest_call(sub_50016760, esp, 3, flag_args);
        ctx.underflow = ld8(ctx_flags);
        ctx.overflow = ld8(ctx_flags + 1u);
        const uint32_t end = first + count;
        st32(E + 4u, first);
        if (!((int32_t)first >= (int32_t)end)) {
            const uint32_t inner = esp - 0x10u;       /* the callees' frames: below four arguments */
            gn_pipe pipe;
            pipe.bt0 = ld32(ld32(binding + 0x1Cu) + 0x24u);
            pipe.end = end;
            pipe.ctx = ctx;
            memset(pipe.knots, 0, sizeof pipe.knots);
            const uint64_t entries_lo = (uint64_t)ld32(pose + 4u) + 80u * (uint64_t)first;
            pipe.written[0][0] = entries_lo;
            pipe.written[0][1] = entries_lo + 80u * (uint64_t)count;
            pipe.written[1][0] = (uint64_t)inner - 0x1000u;          /* the callees' frames and this one */
            pipe.written[1][1] = (uint64_t)E + 0x18u;
            pipe.written[2][0] = GN_CONTROL_BUFFER;
            pipe.written[2][1] = GN_KNOT_BUFFER + 24u;
            if (prefetch) {
                const uint32_t n = count > 4096u ? 4096u : count;
                for (uint32_t a = (pipe.bt0 + 20u * first) & ~63u; a < pipe.bt0 + 20u * (first + n); a += 64u) pf(a);
                const uint32_t entries = ld32(pose + 4u);
                for (uint32_t a = (entries + 80u * first) & ~63u; a < entries + 80u * (first + n); a += 64u) pfw(a);
                for (uint32_t j = 0; j < ahead_track; ++j) gn_stage_track(&pipe, first + j);
                for (uint32_t j = 0; j < ahead_knots; ++j) gn_stage_knots(&pipe, first + j);
                for (uint32_t j = 0; j < ahead_search; ++j) gn_stage_search(&pipe, first + j);
            }
            uint32_t bone = first;
            do {
                const gn_knot *ahead = NULL;
                if (prefetch) {
                    gn_stage_track(&pipe, bone + ahead_track);
                    gn_stage_knots(&pipe, bone + ahead_knots);
                    gn_stage_search(&pipe, bone + ahead_search);
                    ahead = pipe.knots[bone % GN_RING];
                }
                const uint32_t bt = ld32(ld32(binding + 0x1Cu) + 0x24u) + 20u * bone;
                const uint32_t src = ld32(bt + 4u);
                st32(E + 12u, src);
                if (src) {
                    st32(E + 8u, weight);
                    const uint32_t track_mask = ld32(binding + 0x24u);
                    if (track_mask)
                        stf(E + 8u, fp_f32(fp_pc(gn_mask(track_mask, ld32(bt)) * (double)f32(weight))));
                    const uint32_t model_mask = ld32(binding + 0x28u);
                    if (model_mask)
                        stf(E + 8u, fp_f32(fp_pc(gn_mask(model_mask, bone) * (double)ldf(E + 8u))));
                    if (!(x87_ah(x87_compare((double)ldf(E + 8u), (double)ldf(GN_F_MIN_WEIGHT))) & 0x41u)) {
                        st32(xf, 0);
                        if (x87_ah(x87_compare((double)f32(allowed), (double)ldf(bt + 0x10u))) & 0x41u) {
                            gn_track(&ctx, src, xf, inner, ahead);
                        } else {
                            /* the track's LOD error is below 0 (ordered): with no allowed error the
                               blend threshold (0) is above it too, so the LOD transform alone */
                            x87_compare(0.0, (double)ldf(bt + 0x10u));
                            gn_lod_transform(src, xf);
                        }
                        if (ld32(binding + 0x20u) == 2u && ld32(E + 4u) == 0u) {
                            st32(xf + 0x10u, ld32(GN_IDENTITY_Q));
                            st32(xf + 0x04u, 0);
                            st32(xf + 0x08u, 0);
                            st32(xf + 0x0Cu, 0);
                            st32(xf + 0x14u, ld32(GN_IDENTITY_Q + 4u));
                            st32(xf + 0x18u, ld32(GN_IDENTITY_Q + 8u));
                            st32(xf + 0x1Cu, ld32(GN_IDENTITY_Q + 12u));
                        }
                        const uint32_t reference = ld32(ld32(ld32(binding + 0x0Cu)) + 4u);
                        gn_pose_add(pose, ld32(E + 4u), ld32(E + 8u), reference, ld32(bt + 0x0Cu), xf);
                    }
                }
                bone = ld32(E + 4u) + 1u;
                st32(E + 4u, bone);
                gn_edge(esp);
            } while ((int32_t)bone < (int32_t)end);
        }
    }
    /* the timers: this callback's block and its parent's share */
    const uint64_t t1 = __rdtsc();
    const uint32_t lo = (uint32_t)t1 - (uint32_t)t0;
    const uint32_t hi = (uint32_t)(t1 >> 32) - (uint32_t)(t0 >> 32) - ((uint32_t)t1 < (uint32_t)t0);
    uint32_t block = ld32(GN_TIMER_CURRENT);
    st32(block + 4u, ld32(block + 4u) + 1u);
    block = ld32(GN_TIMER_CURRENT);
    const uint32_t sum = ld32(block + 8u) + lo;
    st32(block + 8u, sum);
    st32(block + 12u, ld32(block + 12u) + hi + (sum < lo));
    st32(GN_TIMER_CURRENT, parent);
    const uint32_t psum = ld32(parent + 16u) + lo;
    st32(parent + 16u, psum);
    const uint32_t out = ld32(parent + 20u) + hi + (psum < lo);
    st32(parent + 20u, out);
    g_eax = out;
    g_ecx = hi;
    g_edx = block + 8u;
    g_ebx = in_ebx;
    g_esi = in_esi;
    g_edi = in_edi;
    g_ebp = in_ebp;
    g_esp = E + 4u;
    recomp_yield_hook = hook;
    return 1;
}

/* ----------------------------------------------------------- check mode */
static struct {
    uint64_t calls, bones, mismatches, yield_differences, start_ns;
    unsigned logged;
} chk;

#define CHECK_SCRATCH_BYTES (GN_KNOT_BUFFER + 24u - GN_CONTROL_BUFFER)

static void check_log(const char *what, uint32_t at, uint32_t native, uint32_t original)
{
    chk.mismatches++;
    if (chk.logged < 40) {
        chk.logged++;
        void_log("[granny-native] check mismatch %s at 0x%08X: native 0x%08X, original 0x%08X", what, at, native, original);
    }
}

static unsigned check_yields;
static void (*check_saved_hook)(void);
static void check_hook(void)
{
    ++check_yields;
    check_saved_hook();
}

static void check_call(uint32_t E)
{
    const uint32_t pose = ld32(E + 16u), first = ld32(E + 8u), count = ld32(E + 12u);
    if (!pose || (int32_t)count <= 0 || count > 4096u) { sub_50016F40(); return; }
    const uint32_t entries = ld32(pose + 4u) + 80u * first, bytes = 80u * count;
    static uint8_t *before, *native_out;
    static uint32_t capacity;
    if (bytes > capacity) {
        free(before);
        free(native_out);
        before = (uint8_t *)malloc(bytes);
        native_out = (uint8_t *)malloc(bytes);
        capacity = before && native_out ? bytes : 0;
        if (!capacity) { sub_50016F40(); return; }
    }
    uint8_t scratch_in[CHECK_SCRATCH_BYTES], scratch_native[CHECK_SCRATCH_BYTES];
    uint32_t args_in[5], args_native[5];
    memcpy(before, GPTR(entries), bytes);
    memcpy(scratch_in, GPTR(GN_CONTROL_BUFFER), sizeof scratch_in);
    memcpy(args_in, GPTR(E + 4u), sizeof args_in);
    const uint32_t regs_in[8] = {g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi};
    const int cmp_in = void_fpu_cmp;
    const uint32_t edges_in = g_backedges;
    const int top_in = g_fp_top;
    check_saved_hook = recomp_yield_hook;
    if (check_saved_hook) recomp_yield_hook = check_hook;
    check_yields = 0;
    if (!gn_accumulate(E, 1)) {
        recomp_yield_hook = check_saved_hook;
        sub_50016F40();
        return;
    }
    const unsigned yields_native = check_yields;
    memcpy(native_out, GPTR(entries), bytes);
    memcpy(scratch_native, GPTR(GN_CONTROL_BUFFER), sizeof scratch_native);
    memcpy(args_native, GPTR(E + 4u), sizeof args_native);
    const uint32_t regs_native[8] = {g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi};
    const int cmp_native = void_fpu_cmp, top_native = g_fp_top;
    const uint32_t edges_native = g_backedges;
    memcpy(GPTR(entries), before, bytes);
    memcpy(GPTR(GN_CONTROL_BUFFER), scratch_in, sizeof scratch_in);
    memcpy(GPTR(E + 4u), args_in, sizeof args_in);
    g_eax = regs_in[0]; g_ecx = regs_in[1]; g_edx = regs_in[2]; g_ebx = regs_in[3];
    g_esp = regs_in[4]; g_ebp = regs_in[5]; g_esi = regs_in[6]; g_edi = regs_in[7];
    void_fpu_cmp = cmp_in;
    g_backedges = edges_in;
    check_yields = 0;
    sub_50016F40();
    recomp_yield_hook = check_saved_hook;
    const unsigned yields_original = check_yields;
    chk.calls++;
    chk.bones += count;
    for (uint32_t i = 0; i < bytes; i += 4u) {
        uint32_t a, b;
        memcpy(&a, native_out + i, 4);
        memcpy(&b, (const uint8_t *)GPTR(entries) + i, 4);
        if (a != b) check_log("pose entry", entries + i, a, b);
    }
    for (uint32_t i = 0; i < CHECK_SCRATCH_BYTES; i += 4u) {
        uint32_t a, b;
        memcpy(&a, scratch_native + i, 4);
        memcpy(&b, (const uint8_t *)GPTR(GN_CONTROL_BUFFER) + i, 4);
        if (a != b) check_log("window buffer", GN_CONTROL_BUFFER + i, a, b);
    }
    for (uint32_t i = 0; i < 5u; ++i)
        if (args_native[i] != ld32(E + 4u + 4u * i)) check_log("argument slot", E + 4u + 4u * i, args_native[i], ld32(E + 4u + 4u * i));
    const uint32_t regs_out[8] = {g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi};
    for (int i = 3; i < 8; ++i)                       /* EAX/ECX/EDX carry the timers' cycle counts */
        if (regs_native[i] != regs_out[i]) check_log("register", (uint32_t)i, regs_native[i], regs_out[i]);
    if (cmp_native != void_fpu_cmp) check_log("x87 compare", 0, (uint32_t)cmp_native, (uint32_t)void_fpu_cmp);
    if (top_native != g_fp_top || top_native != top_in) check_log("x87 top", 0, (uint32_t)top_native, (uint32_t)g_fp_top);
    if (!yields_native && !yields_original && edges_native != g_backedges)
        check_log("back edges", 0, edges_native - edges_in, g_backedges - edges_in);
    if (!yields_native != !yields_original) chk.yield_differences++;
    const uint64_t now = void_perf_now_ns();
    if (!chk.start_ns) chk.start_ns = now;
    if (now - chk.start_ns >= 10000000000ull) {
        void_log("[granny-native] check: %llu calls, %llu bones, %llu mismatches (%llu calls handed the machine over "
                 "in one run only)", (unsigned long long)chk.calls, (unsigned long long)chk.bones,
                 (unsigned long long)chk.mismatches, (unsigned long long)chk.yield_differences);
        chk.start_ns = now;
    }
}

/* --------------------------------------------------------------- hook */
/* cdecl (binding, first bone, bone count, local pose, allowed error), reached
 * by the indirect tail call in 0x50002300 with the caller's registers in the
 * globals. */
static void accumulate_hook(void)
{
    const uint32_t E = g_esp;
    const int mode = granny_mode();
    if (stats_on < 0) {
        stats_on = stats_enabled();
        if (stats_on) void_log("[granny-native] statistics on");
    }
    if (stats_on || mode == 1) {
        const uint32_t binding = ld32(E + 4u), pose = ld32(E + 16u);
        const int32_t first = (int32_t)ld32(E + 8u), count = (int32_t)ld32(E + 12u);
        if (first >= 0 && count > 0 && count <= 65536 && binding && pose) {
            const uint32_t bt0 = ld32(ld32(binding + 0x1Cu) + 0x24u);
            if (stats_on) {
                stats_call(bt0, first, count);
                stats_flush(void_perf_now_ns());
            }
            if (mode == 1) {
                const uint32_t control = ld32(binding);
                float t = ldf(control + 56u);
                const float duration = ldf(control + 64u);
                if (t > duration) t = duration;
                prefetch_pass(bt0, first, count, pose, t);
            }
        }
    }
    if (mode == 2 || mode == 4 || mode == 5) {
        if (gn_accumulate(E, mode == 2 ? 1 : mode == 5 ? 2 : 0)) { st.native++; return; }
    } else if (mode == 3) {
        check_call(E);
        return;
    }
    st.fallback++;
    sub_50016F40();
}

void void_granny_native_init(void)
{
    void_dispatch_add(GRANNY_ACCUMULATE, accumulate_hook);
    void_log("[granny-native] accumulate hook at 0x%08X", GRANNY_ACCUMULATE);
}
