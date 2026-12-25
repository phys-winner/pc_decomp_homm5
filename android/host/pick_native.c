/* The ray pick over a scene's octree, NGScene::CGScene slot 0x60, 0x00A91270 -> 0x00A8FD00 -> 0x00A8FA20 (ToE),
 * natively. The battle screen shoots one ray from the camera to every unit in every frame (0x00549E30: what hides a
 * unit fades out), 6.5 % of the game thread in a duel (test tablet, build b16).
 *
 *   thiscall (scene), five stack arguments: from, to (float[3]), filter (vector<CObjectBase*>), hits (vector of 4
 *   bytes), positions (vector of 12 bytes); AL = something hit, RET 0x14. Both result vectors are emptied, then the
 *   tree at this+0x14 is walked depth first: a node (x y z size at +0xC, children +0x1C, lists +0x58 +0x74) whose
 *   bounding sphere the ray misses ends its branch; an object of a list (node +8) whose provider's sphere (+0xC, slot
 *   0x24) is hit has its combiner (+0x24) brought up to date, and each part of it is cast to ISomePart, its owner
 *   (+0xA0) looked for in the filter and, if it is there, its sphere and its triangles tested.
 *
 * What is native: the walk, the sphere tests of nodes and objects, the freshness tests, and the question whether any
 * part of an object belongs to the filter. An object with such a part goes to the original 0x00A8FA20 as a list of one,
 * which repeats the (now settled) object test and does everything a possible hit needs: this file never writes a
 * result itself. With an empty filter, the usual fight, no object can report anything: only the refreshes count.
 *
 * Why it is the same:
 *  - the ray's block (0x00A92CA0, 0x004737E0: length and direction, two square roots and a division) is a function of
 *    the six input floats; the original builds it again for every node and every object. The inputs are compared again
 *    after every guest call.
 *  - the sphere test 0x00A8BC80 is computed operation by operation with the x87's rounding (24 bits, chopped: control
 *    word 0x0C7F, the only one this walk accepts; any other runs the original). Its result is a truth value, so NaN
 *    payloads do not matter. Children are tested two at a time before the first of them is entered; if a guest call was
 *    made meanwhile, the rest are read and tested again.
 *  - the provider's getter 0x008F1DA0 (vtable slot 0x24; another function there sends the object to the original)
 *    changes nothing while its sources (+0x40, +0x4C) carry this frame's stamp 0x00F482AC and their versions are the ones
 *    it has seen (+0x44, +0x50) and byte +0x5C is 0: then it returns +0x18. Else it is called. Refreshing an object by its
 *    stamp (slots 0x1C, 0x20) is made here call by call.
 *  - with an empty filter and everything fresh neither outcome of an object's sphere test has an effect: it is left out.
 *  - the cast of a part to ISomePart gives the part itself for every class that has this base: the class hierarchy has
 *    no multiple or virtual inheritance (attributes 0), the vtable belongs to offset 0 and the base lies at 0. This is read
 *    from the RTTI once per vtable; anything else sends the object to the original. (tools/pick_native_map.py --check
 *    reads the same of every class in the three images.)
 *  - the parts of an object nothing of which is in the filter only have their owner's count raised and lowered again.
 *    Assumed: that count (+8) includes the reference the part itself holds, so it does not reach 0 there.
 *
 * Contract: identical guest memory but the stack below the final ESP; EAX ECX EDX as the original leaves them (EAX's
 * upper bytes are a remainder of the last child's test), EBX ESI EDI EBP kept, ESP; void_fpu_cmp, the x87 stack and
 * control word. Not reproduced: hand-overs of the machine inside the walk (they happen in the guest calls only); the
 * loops' edges are counted by the visited nodes and objects.
 *
 * <data>/pick-original = 1: the original (read once per process). Heroes V 1.6 and Hammers of Fate 2.1 have the same
 * machine code (0x00AE00D0, 0x00BFA8C0; the inlined copies of 0x00578A90 in their getters were read and do the same).
 * tests/test_pick_native.py. */
#include "host.h"
#include <string.h>
#include "native_mode.h"

#define PK_PICK         0x00A91270u
#define PK_TICK         0x00F482ACu   /* the frame's stamp */
#define PK_GETTER       0x008F1DA0u   /* CVBCombiner slot 0x24: the combined sphere */
#define PK_NEEDS        0x00C68520u   /* CPerMaterialCombiner slot 0x1C: byte +0x20 */
#define PK_TYPE_SOURCE  0x00F272C0u   /* CObjectBase */
#define PK_TYPE_PART    0x00F45F9Cu   /* NGScene::ISomePart */

extern void sub_00A8FA20(void);   /* the original's object list: EAX from, ECX to, (list, filter, hits, positions), RET 0x10 */
extern void sub_00A952C0(void);   /* positions.resize(n): thiscall, RET 4 */
extern void sub_00A38570(void);   /* an object's bounds providers made: thiscall, RET */
extern void sub_008F1DA0(void);   /* the getter: thiscall, RET, EAX the sphere */
extern void sub_008C61D0(void);   /* last strong reference gone: thiscall (mask), RET 4 */

#define PK_CHOP 0xFFFFFFFFE0000000ull

typedef double pk_d2 __attribute__((vector_size(16)));
typedef int64_t pk_i2 __attribute__((vector_size(16)));
typedef float pk_f4 __attribute__((vector_size(16)));
typedef float pk_f2 __attribute__((vector_size(8)));

static inline uint8_t ld8(uint32_t va) { return *(const uint8_t *)GPTR(va); }
static inline uint32_t ld32(uint32_t va) { uint32_t v; memcpy(&v, GPTR(va), 4); return v; }
static inline double ldf(uint32_t va) { float v; memcpy(&v, GPTR(va), 4); return v; }
static inline void st32(uint32_t va, uint32_t v) { memcpy(GPTR(va), &v, 4); }

/* an x87 result under 0x0C7F, and a float store of one */
static inline double chop(double v) { return fp_bits_and(v, PK_CHOP); }
static inline double to_float(double v) { return (float)v; }
static inline pk_d2 chop2(pk_d2 v) { return (pk_d2)((pk_i2)v & (pk_i2){(int64_t)PK_CHOP, (int64_t)PK_CHOP}); }
static inline pk_d2 to_float2(pk_d2 v) { return __builtin_convertvector(__builtin_convertvector(v, pk_f2), pk_d2); }

static void_fn next_pick;

static int pick_original(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    return void_native_mode_get(&cache, "pick-original", "[pick] original=%d (cached for this process)");
}

typedef struct {
    double ox, oy, oz, dx, dy, dz, length;   /* the block of 0x00A92CA0 */
    uint32_t from, to, filter, hits, positions;
    uint32_t input[6];                       /* what the block was made of */
    uint32_t filter_begin, filter_end;
    uint64_t filter_bits;                    /* a bit per owner in the filter, by address */
    uint32_t calls;                          /* guest calls made: what was read before one is read again */
    uint32_t ray_calls;                      /* `calls` when the ray was looked at last */
    uint32_t edges;
    uint32_t last;                           /* the last sphere test not in void_fpu_cmp yet: node, or sphere | 1 */
    int compare;                             /* void_fpu_cmp before it */
    uint32_t hit;
    uint32_t tail, level;                    /* the walk's last node (not entered) and how deep it lies */
} pick_walk;

/* ----------------------------------------------------------------- the ray */
static inline uint64_t owner_bit(uint32_t owner) { return 1ull << ((owner * 0x9E3779B1u) >> 26); }

static void ray_make(pick_walk *w)
{
    float f[6];
    memcpy(w->input, GPTR(w->from), 12);
    memcpy(w->input + 3, GPTR(w->to), 12);
    memcpy(f, w->input, 24);
    w->ox = f[0]; w->oy = f[1]; w->oz = f[2];
    double x = to_float(chop((double)f[3] - w->ox)), y = to_float(chop((double)f[4] - w->oy)),
           z = to_float(chop((double)f[5] - w->oz));
    const double square = chop(chop(chop(x * x) + chop(y * y)) + chop(z * z));
    w->length = to_float(chop(__builtin_sqrt(square)));
    /* 0x004737E0: left alone when its square is 1 or next to nothing (a NaN is neither) */
    const double n = to_float(square);
    if (!(__builtin_fabs(chop(n - 1.0)) < (double)0x1.197998p-40f) && !(n < (double)0x1.357c2ap-80f)) {
        const double inverse = chop(1.0 / chop(__builtin_sqrt(n)));
        x = to_float(chop(inverse * x));
        y = to_float(chop(inverse * y));
        z = to_float(chop(inverse * z));
    }
    w->dx = x; w->dy = y; w->dz = z;
}

static void filter_make(pick_walk *w)
{
    w->filter_begin = ld32(w->filter);
    w->filter_end = ld32(w->filter + 4);
    w->filter_bits = 0;
    for (uint32_t p = w->filter_begin; p != w->filter_end; p += 4) w->filter_bits |= owner_bit(ld32(p));
}

/* ------------------------------------------------------------ sphere tests */
typedef struct { int depth; float along; } pk_trace;   /* the x87 depth of the last status read; the original's [esp] */

/* 0x00A8BC80 for the sphere (cx cy cz r). With `trace`: also what the original leaves in void_fpu_cmp and the trace. */
static inline int ray_hits(const pick_walk *w, double cx, double cy, double cz, double r, pk_trace *trace)
{
    const double x = chop(cx - w->ox), y = chop(cy - w->oy), z = chop(cz - w->oz);
    const double t = to_float(chop(chop(chop(z * w->dz) + chop(y * w->dy)) + chop(x * w->dx)));
    const double away = chop(chop(chop(chop(z * z) + chop(y * y)) + chop(x * x)) - chop(t * t));
    const double square = chop(r * r);
    if (trace) { void_fpu_cmp = FPU_CMP(away, square); trace->depth = 2; trace->along = (float)t; }
    if (away > square) return 0;
    const double half = chop(__builtin_sqrt(chop(square - away)));
    const double near = chop(t - half);
    if (trace) { void_fpu_cmp = FPU_CMP(near, w->length); trace->depth = 1; }
    if (near > w->length) return 0;
    const double far = chop(t + half);
    if (trace) void_fpu_cmp = FPU_CMP(far, 0.0);
    return !(far < 0.0);
}

/* 0x00468F60: a node's sphere */
#define PK_ROOT3 0x1.bb67aep+0        /* sqrt(3.0), chopped */
static inline double node_radius(double size) { return to_float(chop(chop(chop(PK_ROOT3 * size) * 0.25) + chop(chop(PK_ROOT3 * size) * 0.5))); }

static int node_hit(const pick_walk *w, uint32_t node, pk_trace *trace)
{
    const double size = ldf(node + 0x18), half = chop(size * 0.5);
    return ray_hits(w, to_float(chop(half + ldf(node + 0xC))), to_float(chop(half + ldf(node + 0x10))),
                    to_float(chop(half + ldf(node + 0x14))), node_radius(size), trace);
}

static int sphere_hit(const pick_walk *w, uint32_t sphere, pk_trace *trace)
{
    return ray_hits(w, ldf(sphere), ldf(sphere + 4), ldf(sphere + 8), ldf(sphere + 0xC), trace);
}

/* node_hit for two nodes: bit 0 the first, bit 1 the second. */
static inline unsigned node_hit2(const pick_walk *w, uint32_t a, uint32_t b)
{
    pk_f4 p, q;
    memcpy(&p, GPTR(a + 0xC), 16);
    memcpy(&q, GPTR(b + 0xC), 16);
    const pk_f4 xy = __builtin_shufflevector(p, q, 0, 4, 1, 5), zs = __builtin_shufflevector(p, q, 2, 6, 3, 7);
    const pk_d2 size = __builtin_convertvector(__builtin_shufflevector(zs, zs, 2, 3), pk_d2);
    const pk_d2 half = chop2(size * 0.5);
#define PK_AXIS(from4, i, j, origin) \
    chop2(to_float2(chop2(half + __builtin_convertvector(__builtin_shufflevector(from4, from4, i, j), pk_d2))) - (origin))
    const pk_d2 x = PK_AXIS(xy, 0, 1, w->ox), y = PK_AXIS(xy, 2, 3, w->oy), z = PK_AXIS(zs, 0, 1, w->oz);
#undef PK_AXIS
    const pk_d2 across = chop2(size * PK_ROOT3);
    const pk_d2 r = to_float2(chop2(chop2(across * 0.25) + chop2(across * 0.5)));
    const pk_d2 t = to_float2(chop2(chop2(chop2(z * w->dz) + chop2(y * w->dy)) + chop2(x * w->dx)));
    const pk_d2 away = chop2(chop2(chop2(chop2(z * z) + chop2(y * y)) + chop2(x * x)) - chop2(t * t));
    const pk_d2 square = chop2(r * r);
    const pk_i2 miss = away > square;
    if (miss[0] & miss[1]) return 0;
    const pk_d2 root = chop2(square - away);
#if __has_builtin(__builtin_elementwise_sqrt)
    const pk_d2 span = chop2(__builtin_elementwise_sqrt(root));
#else
    const pk_d2 span = chop2((pk_d2){__builtin_sqrt(root[0]), __builtin_sqrt(root[1])});
#endif
    const pk_i2 out = miss | (chop2(t - span) > w->length) | (chop2(t + span) < 0.0);
    return (unsigned)(~out[0] & 1) | (unsigned)(~out[1] & 1) << 1;
}

/* ------------------------------------------------------------- guest calls */
/* void_fpu_cmp as the original has it here. */
static void settle(pick_walk *w)
{
    pk_trace trace;
    if (w->last & 1u) (void)sphere_hit(w, w->last - 1u, &trace);
    else if (w->last) (void)node_hit(w, w->last, &trace);
    else void_fpu_cmp = w->compare;
    w->last = 0;
    w->compare = void_fpu_cmp;
}

/* The caller has set the registers and pushed the arguments. Nothing the guest can reach is taken from before. */
static void guest_call(pick_walk *w, void_fn fn)
{
    settle(w);
    g_esp -= 4;
    st32(g_esp, RECOMP_RETADDR);
    fn();
    w->compare = void_fpu_cmp;
    ++w->calls;
    filter_make(w);
}

/* The original makes the ray anew for every node and takes one copy for each list. */
static inline void ray_look(pick_walk *w)
{
    if (w->ray_calls == w->calls) return;
    w->ray_calls = w->calls;
    if (!memcmp(w->input, GPTR(w->from), 12) && !memcmp(w->input + 3, GPTR(w->to), 12)) return;
    settle(w);
    ray_make(w);
}

/* ----------------------------------------------------------------- objects */
/* A refresh by stamp as the engine inlines it everywhere: slot 0x1C asks, +0x10 counts, slot 0x20 rebuilds. */
static void refresh(pick_walk *w, uint32_t object)
{
    const uint32_t needs = ld32(ld32(object) + 0x1C);
    int stale;
    if (needs == PK_NEEDS) stale = ld8(object + 0x20) != 0;
    else {
        g_ecx = object; g_edx = ld32(object);
        guest_call(w, void_resolve(needs));
        stale = (g_eax & 0xFF) != 0;
    }
    if (stale) {
        const uint32_t table = ld32(object);
        st32(object + 0x10, ld32(object + 0x10) + 1);
        g_ecx = object; g_eax = table;
        guest_call(w, void_resolve(ld32(table + 0x20)));
    }
    st32(object + 0xC, ld32(PK_TICK));
}

static inline int fresh(uint32_t object) { return ld32(object + 0xC) == ld32(PK_TICK); }

static inline int getter_idle(uint32_t provider)
{
    const uint32_t a = ld32(provider + 0x40), b = ld32(provider + 0x4C);
    return fresh(a) && ld32(a + 0x10) == ld32(provider + 0x44) && !ld8(provider + 0x5C) &&
           (!b || (fresh(b) && ld32(b + 0x10) == ld32(provider + 0x50)));
}

/* What the cast of 0x00A8FA20 gives for an object with this vtable: 1 the object itself, 0 not known here. */
static int cast_is_identity(uint32_t vtable)
{
    static struct { uint32_t vtable; int known; } seen[16];   /* vtables lie in the image, which does not change */
    const unsigned slot = (vtable >> 2) & 15;
    if (seen[slot].vtable == vtable && vtable) return seen[slot].known;
    int known = 0;
    if (!(vtable & 3) && void_in_image(vtable - 4) && void_in_image(vtable)) {
        const uint32_t locator = ld32(vtable - 4);     /* signature, offset, constructor offset, type, hierarchy */
        if (void_in_image(locator) && !ld32(locator) && !ld32(locator + 4) && !ld32(locator + 8)) {
            const uint32_t hierarchy = ld32(locator + 16);   /* signature, attributes, count, bases */
            const uint32_t count = ld32(hierarchy + 8), bases = ld32(hierarchy + 12);
            unsigned target = 0, source = 0;
            for (uint32_t i = 0; i < count && i < 64 && !ld32(hierarchy + 4); ++i) {
                const uint32_t base = ld32(bases + 4 * i);   /* type, contained, member / vbtable displacement, attributes */
                const int plain = !ld32(base + 8) && ld32(base + 12) == 0xFFFFFFFFu && !ld32(base + 20);
                if (ld32(base) == PK_TYPE_PART) target += plain ? 1 : 2;
                if (ld32(base) == PK_TYPE_SOURCE) source += plain && target == 1 ? 1 : 2;
            }
            known = target == 1 && source == 1;
        }
    }
    seen[slot].vtable = vtable;
    seen[slot].known = known;
    return known;
}

/* Does a part of the combiner have its owner in the filter (or a class the memo does not know)? */
static int part_wanted(const pick_walk *w, uint32_t combiner)
{
    const uint32_t begin = ld32(combiner + 0x14), end = ld32(combiner + 0x18);
    const int32_t count = (int32_t)(end - begin) >> 2;
    for (int32_t i = 0; i < count; ++i) {
        const uint32_t part = ld32(begin + 4u * (uint32_t)i);
        if (!part) continue;                                /* the cast of a null pointer is one */
        if (!cast_is_identity(ld32(part))) return 1;
        const uint32_t owner = ld32(part + 0xA0);
        if (!(w->filter_bits & owner_bit(owner))) continue;
        for (uint32_t p = w->filter_begin; p != w->filter_end; p += 4) if (ld32(p) == owner) return 1;
    }
    return 0;
}

/* The original for one object: a circular list with this one node, and the list's ray, on the guest stack. */
static void original_object(pick_walk *w, uint32_t object)
{
    const uint32_t saved = g_esp;
    const uint32_t head = saved - 0x10, node = saved - 0x20, list = saved - 0x24;
    st32(head, node); st32(head + 4, node); st32(head + 8, 0);
    st32(node, head); st32(node + 4, head); st32(node + 8, object);
    st32(list, head);
    memcpy(GPTR(saved - 0x3C), w->input, 24);
    g_esp = saved - 0x4C;
    st32(g_esp, list); st32(g_esp + 4, w->filter); st32(g_esp + 8, w->hits); st32(g_esp + 12, w->positions);
    g_eax = saved - 0x3C; g_ecx = saved - 0x30;
    guest_call(w, sub_00A8FA20);
    w->hit |= g_eax & 0xFF;
    g_esp = saved;
}

/* A combiner nobody holds would go when the original lets go of it. */
static inline int held(uint32_t combiner) { return combiner && (ld32(combiner + 4) & 0xFFFFFu) != 0; }

static void object_visit(pick_walk *w, uint32_t object)
{
    if (!ld32(object + 0xC)) {
        g_ecx = object;
        guest_call(w, sub_00A38570);
    }
    const uint32_t provider = ld32(object + 0xC);
    uint32_t sphere = provider + 0x18;
    if (ld32(ld32(provider) + 0x24) != PK_GETTER) { original_object(w, object); return; }
    if (!getter_idle(provider)) {
        const uint32_t source = ld32(provider + 0x40);
        if (!fresh(source)) refresh(w, source);
        if (!getter_idle(provider)) {
            /* the original from here on where its loop over the parts may be needed: the getter must not run twice */
            if (w->filter_begin != w->filter_end || !held(ld32(object + 0x24))) { original_object(w, object); return; }
            g_ecx = provider; g_eax = ld32(provider);
            guest_call(w, sub_008F1DA0);
            sphere = g_eax;
        }
    }
    w->last = sphere | 1u;
    const uint32_t combiner = ld32(object + 0x24);
    const int nothing_wanted = w->filter_begin == w->filter_end;
    const int kept = held(combiner);
    if (nothing_wanted && kept && fresh(combiner)) return;
    if (!sphere_hit(w, sphere, NULL)) return;
    if (!kept || (!nothing_wanted && !fresh(combiner))) { original_object(w, object); return; }
    if (!fresh(combiner)) {
        st32(combiner + 4, ld32(combiner + 4) + 1);
        refresh(w, combiner);
        const uint32_t count = ld32(combiner + 4) - 1;
        st32(combiner + 4, count);
        if (!(count & 0xFFFFFu)) {       /* its last owner let go during the refresh */
            g_esp -= 4;
            st32(g_esp, 0xFFFFFu);
            g_ecx = combiner;
            guest_call(w, sub_008C61D0);
            return;
        }
    }
    if (w->filter_begin != w->filter_end && part_wanted(w, combiner)) original_object(w, object);
}

static inline void list_visit(pick_walk *w, uint32_t list)
{
    const uint32_t head = ld32(list);
    uint32_t node = ld32(head);
    if (node == head) return;
    ray_look(w);
    do {
        ++w->edges;
        object_visit(w, ld32(node + 8));
        node = ld32(node);
    } while (node != ld32(list));
}

/* ------------------------------------------------------------------- nodes */
static inline int gone(uint32_t node) { return !node || (ld8(node + 7) & 0x80); }

/* A node the ray hits. */
static void node_visit(pick_walk *w, uint32_t node, uint32_t level)
{
    list_visit(w, node + 0x58);
    list_visit(w, node + 0x74);
    w->edges += 8;
    uint32_t child[9];
    uint8_t place[8];
    for (unsigned from = 0; from < 8;) {
        ray_look(w);
        const uint32_t calls = w->calls;
        unsigned count = 0, hits = 0;
        uint32_t c = 0;
        for (unsigned i = from; i < 8; ++i) {
            c = ld32(node + 0x1C + 4 * i);
            if (gone(c)) continue;
            child[count] = c;
            place[count++] = (uint8_t)i;
        }
        child[count] = count ? child[count - 1] : 0;
        for (unsigned k = 0; k < count; k += 2) hits |= node_hit2(w, child[k], child[k + 1]) << k;
        from = 8;
        for (unsigned k = 0; k < count; ++k) {
            w->last = child[k];
            if (!(hits >> k & 1)) continue;
            node_visit(w, child[k], level + 1);
            if (place[k] == 7) return;
            if (w->calls != calls) { from = place[k] + 1u; break; }
        }
        if (from == 8) { w->tail = c; w->level = level + 1; }
    }
}

/* EAX ECX EDX and void_fpu_cmp as the original's last node leaves them; the frames of the walk are 0x8C bytes. */
static void leave(pick_walk *w, uint32_t scene, uint32_t entry)
{
    uint32_t a = w->tail & 0xFFFFFF00u, c = scene, d = w->level ? w->filter : w->to;
    settle(w);
    if (!gone(w->tail)) {
        pk_trace trace;
        const uint32_t esp = entry - 0x28 - 0x8C * w->level;
        (void)node_hit(w, w->tail, &trace);
        memcpy(&c, &trace.along, 4);         /* 0x00A8BC80 pops what it kept there */
        d = esp - 0x50;
        a = ((esp - 0x28) & 0xFFFF0000u) | (lift32_status_depth(g_fp_top + trace.depth) & 0xFF00u);
    }
    g_eax = a | (w->hit ? 1u : 0u);
    g_ecx = c;
    g_edx = d;
    void_fpu_cmp = w->compare;
}

static void pick_native(void)
{
    const uint32_t entry = g_esp, scene = g_ecx;
    pick_walk w = {.from = ld32(entry + 4), .to = ld32(entry + 8), .filter = ld32(entry + 12),
                   .hits = ld32(entry + 16), .positions = ld32(entry + 20), .compare = void_fpu_cmp};
    if (g_fp_round_mask != PK_CHOP || g_fp_store_mask != PK_CHOP) { next_pick(); return; }
    /* the two results emptied; with nothing in them the original's calls do nothing */
    const uint32_t positions = ld32(w.positions + 4) - ld32(w.positions), hits = ld32(w.hits + 4) - ld32(w.hits);
    if ((int32_t)positions < 0 || (int32_t)hits < 0 || (hits & 3) || (hits && hits < 4)) { next_pick(); return; }
    const uint32_t ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp;
    ray_make(&w);
    if (positions) {
        g_esp = entry - 16;
        st32(g_esp, 0);
        g_ecx = w.positions;
        guest_call(&w, sub_00A952C0);
    }
    g_esp = entry - 12;
    if (hits) st32(w.hits + 4, ld32(w.hits));
    filter_make(&w);
    const uint32_t root = ld32(scene + 0x14);
    w.tail = root;
    ray_look(&w);
    if (!gone(root)) {
        w.last = root;
        if (node_hit(&w, root, NULL)) node_visit(&w, root, 0);
    }
    leave(&w, scene, entry);
    /* the loops' edges, for the other threads' turn; at the limit the next real edge hands over */
    const uint32_t edges = g_backedges + w.edges;
    g_backedges = edges < RECOMP_YIELD_EVERY ? edges : g_backedges < RECOMP_YIELD_EVERY ? RECOMP_YIELD_EVERY - 1u : g_backedges;
    g_ebx = ebx; g_esi = esi; g_edi = edi; g_ebp = ebp;
    g_esp = entry + 0x18;
}

static void pick_hook(void)
{
    if (pick_original()) next_pick(); else pick_native();
}

void void_pick_native_init(void)
{
    next_pick = void_dispatch_find(PK_PICK);
    if (next_pick) void_dispatch_add(PK_PICK, pick_hook);
}
