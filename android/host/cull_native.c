/* The scene traversal of Tribes of the East, 0x00A904D0 (NGScene::CGScene), natively: 15 % of the game thread on
 * the adventure map, 6 % in a duel (tablet, build b16, 2026-12-22), run for the view and again for the shadows.
 *
 *   thiscall (scene), RET 0x10: (clipper, collector, flags, hidden set or -1).
 *
 * 1. 0x00A8D200 walks the octree (CVolumeNode: corner +0x0C, edge +0x18, eight children +0x1C). A node whose
 *    sphere (0x00468F60) is not outside the clipper (0x00CF7370: point times matrix 0x00BA2270, then the planes
 *    of the mask on top of the stack) gets its lists refreshed once a frame (0x00A39500), joins the visit list
 *    and hands the reduced mask to its children.
 * 2. For each node 0x00A8DA20 runs over the parts of its lists (CCombinedPart). 0x00A8D440 clips the part's
 *    sphere (0x00CF7F80) and its sub-spheres (0x00CF7450) and makes one 256-bit mask per material group;
 *    0x00A8D7E0 / 0x00A8D8C0 add the part to the draw map (0x004C4DD0, bounds 0x004C4260) and each group to
 *    its batch, found or made in a hash map of material, scale, flag and texture (0x004C4EA0, 0x004C55F0,
 *    0x004C59A0, 0x004C5830); 0x00A8CA70 hands the sorted ones to the transparent renderer.
 * 3. The node's particle effects (list at +0x78) go to the transparent renderer (0x0087F120).
 *
 * Everything the original leaves behind is written here in its order: the clipper's mask stack, the freshness
 * stamps, the counters, reference counts, the draw map with its blocks and vectors. Every x87 result is chopped
 * to 24 bits as under the engine's control word (0x0C7F); with another word the lifted body runs. The original's
 * own temporaries (the visit list, the group masks) live in host memory: they were allocated and freed within the
 * call. Callbacks, constructors, vector and block growth stay calls of the guest functions with their arguments on
 * the guest stack. Whatever is kept in host variables (the clipper as doubles, a part's getters) is read again
 * after any of them.
 *
 * tests/test_cull_native.py compares it with the production bodies of the three editions.
 *
 * The warm-up behind a map load (map_warmup_native.c) asks for something else: one traversal for the ground of all its
 * views, which brings the parts up to date and puts nothing on the lists. */
#include "host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "native_mode.h"
#include "map_warmup_native.h"
#include "node_refresh_native.h"
#include "trail.h"

extern void sub_00A904D0(void);   /* the original traversal */
extern void sub_00A39500(void);   /* node lists, once a frame: thiscall (frame, root, scene+0x10), RET 12 */
extern void sub_00A38570(void);   /* a part's vertex combiner: thiscall () */
extern void sub_00A391E0(void);   /* a part's groups: thiscall () */
extern void sub_0087FEC0(void);   /* transparent renderer, one sub-part: thiscall (5), RET 20 */
extern void sub_0087F120(void);   /* transparent renderer, one effect: thiscall (4), RET 16 */
extern void sub_0087E3C0(void);   /* transparent renderer, end of the pass: thiscall () */
extern void sub_004C4C70(void);   /* the draw map's first batch takes a material: thiscall (1), RET 4 */
extern void sub_004C5E70(void);   /* next block of instances: thiscall () */
extern void sub_004C5EC0(void);   /* next block of batches: thiscall () */
extern void sub_004C5650(void);   /* hash map growth: thiscall (count), RET 4 */
extern void sub_00B1C6E0(void);   /* vector<dword> growth: thiscall (end, value, 1, 1), RET 16 */
extern void sub_00B597F0(void);   /* vector<qword> growth: the same */
extern void sub_004B26B0(void);   /* vector<qword>::reserve: thiscall (count), RET 4 */
extern void sub_008791F0(void);   /* operator new (jmp 0x00878FD0; its fast path is alloc_native.c): cdecl (bytes) */
extern void sub_008790B0(void);   /* operator delete: cdecl (pointer) */
extern void sub_008C6150(void);   /* the last weak reference is gone: ECX */
extern void sub_008C61D0(void);   /* the last strong reference is gone: thiscall (0xFFFFF), RET 4 */

#define CU_SPHERE        0x008F1DA0u  /* CVBCombiner slot 0x24: the part's sphere */
#define CU_SPHERES       0x008F1DF0u  /* CVBCombiner slot 0x28: the vector of sub-spheres */
#define CU_HIDDEN        0x00C68EC0u  /* CVBCombiner slot 0x30: gives the buffers of a part out of sight back */
#define CU_STAMP         0x00F482ACu  /* the scene's frame counter */
#define CU_DROP_HIDDEN   0x00F4A561u  /* byte: parts outside release their buffers */
#define CU_DISTANCE      0x00F49D50u  /* float: where the near and far variants of a part change */
#define CU_PARTS         0x010244C0u  /* counters: parts drawn, */
#define CU_SUBS          0x010244C4u  /* and their sub-parts */
#define CU_CONTEXT       0x00E71E94u  /* vtable of the effect's draw context */
/* the small-block allocator, as in alloc_native.c */
#define ALLOC_LAST_SIZE   0x00F443E8u
#define ALLOC_TLS_INDEX   0x010E5674u
#define ALLOC_LAST_BUCKET 0x00FEAB30u
#define ALLOC_BASE        0x00FEAB28u
#define ALLOC_HEADS       0x00FEA940u

/* Layout: the clipper */
#define CL_MATRIX        0x400u       /* index of the matrix pair in use, 0x80 bytes each */
#define CL_PLANES        0x404u
#define CL_COUNT         0x604u
#define CL_MASKS         0x608u
#define CL_DEPTH         0x688u

#ifdef HOMM5_LEGACY_UI
#define MATERIAL_SHOWS     0x64u      /* material slot: drawn although its sphere is outside */
#define ALLOC_OWNER_OFFSET 8u
#else
#define MATERIAL_SHOWS     0x68u
#define ALLOC_OWNER_OFFSET 4u
#endif
/* Layout: the draw map. Vanilla's containers are smaller. */
#if defined(HOMM5_EDITION) && defined(HOMM5_LEGACY_UI)
#define CU_VANILLA (HOMM5_EDITION[0] == 'v')
#else
#define CU_VANILLA 0
#endif
#define DM_RECORDS       0x04u                        /* block list of instances: part, sphere and extents, 0x20 bytes */
#define DM_BATCHES       (CU_VANILLA ? 0x1Cu : 0x24u) /* block list of batches, 0x1C bytes */
#define DM_HASH          (CU_VANILLA ? 0x28u : 0x34u) /* hash map: key -> batch number */
#define DM_INSTANCES     (CU_VANILLA ? 0x40u : 0x4Cu) /* vector<instance *> */
#define DM_PARTS         (CU_VANILLA ? 0x4Cu : 0x58u) /* vector<address of the part's combiner slot> */
#define DM_ORDER         (CU_VANILLA ? 0x58u : 0x64u) /* vector<batch *> */
#define DM_BOUNDS        (CU_VANILLA ? 0x64u : 0x70u) /* min, max */

/* ---- guest memory: an object by its host address, one instruction per field ---- */
typedef uint8_t *object;
static inline object at(uint32_t va) { return (object)GPTR(va); }
static inline uint8_t r8(const uint8_t *p, uint32_t o) { return p[o]; }
static inline uint32_t r16(const uint8_t *p, uint32_t o) { uint16_t v; memcpy(&v, p + o, 2); return v; }
static inline uint32_t r32(const uint8_t *p, uint32_t o) { uint32_t v; memcpy(&v, p + o, 4); return v; }
static inline float rf(const uint8_t *p, uint32_t o) { float v; memcpy(&v, p + o, 4); return v; }
static inline void w8(object p, uint32_t o, uint8_t v) { p[o] = v; }
static inline void w32(object p, uint32_t o, uint32_t v) { memcpy(p + o, &v, 4); }
static inline void wf(object p, uint32_t o, float v) { memcpy(p + o, &v, 4); }
static inline uint32_t ld32(uint32_t va) { return r32(at(va), 0); }
static inline void st32(uint32_t va, uint32_t v) { w32(at(va), 0, v); }

/* ---- arithmetic: doubles chopped to 24 bits (fp_pc under 0x0C7F), two lanes at a time ---- */
#define CU_CHOP 0xFFFFFFFFE0000000ull
typedef double cu_v2 __attribute__((vector_size(16)));
typedef float cu_f2 __attribute__((vector_size(8)));
typedef uint64_t cu_m2 __attribute__((vector_size(16)));
typedef uint32_t cu_u4 __attribute__((vector_size(16)));
typedef uint16_t cu_h4 __attribute__((vector_size(8)));
typedef uint64_t cu_m1 __attribute__((vector_size(8)));

static inline cu_v2 chop2(cu_v2 v) { return (cu_v2)((cu_m2)v & (cu_m2){CU_CHOP, CU_CHOP}); }
static inline double chop(double v) { cu_v2 t = {v, v}; return chop2(t)[0]; }
static inline cu_v2 store2(cu_v2 v)       /* fstp dword and fld of a chopped value */
{
    return __builtin_convertvector(__builtin_convertvector(v, cu_f2), cu_v2);
}
static inline float chopf(double v) { return (float)chop(v); }
static inline cu_v2 two_floats(const uint8_t *p)
{
    cu_f2 f;
    memcpy(&f, p, 8);
    return __builtin_convertvector(f, cu_v2);
}
typedef struct { cu_v2 xy, zr; } cu_ball;                 /* a sphere: centre and radius */
static inline cu_ball ball_at(const uint8_t *p) { return (cu_ball){two_floats(p), two_floats(p + 8)}; }

typedef struct cu_clip {
    cu_v2 mz[2], m1[2], m2[2], mt[2];     /* rows (y, z) and (w, x): each x87 sum starts with z, then x (row x: y) */
    struct { cu_v2 a, b, c, d; } plane[16];               /* two planes each */
    uint32_t all;                         /* the bits of the planes in use */
} cu_clip;

typedef struct cull {
    object scene, clip, collector;
    uint32_t clip_va, flags, hidden;
    uint32_t sp;                          /* below the frame's scratch: where guest calls push */
    uint32_t calls, clip_calls;           /* guest calls so far; those the clip copy has seen */
    uint32_t edges;                       /* back edges of the original since the last hand-over check */
    uint32_t owner;                       /* this thread may take small blocks without the lock */
    uint32_t *nodes, count, capacity;     /* the visit list */
    uint32_t *masks, mask_words;          /* eight words per group */
    int nodes_heap, masks_heap;
    void_node_refresh_state refresh;      /* the nodes' lists, natively */
    void_trail *trail;                    /* what this traversal read a frame ago; NULL: off */
    int warm;                             /* for the warm-up behind a map load */
    cu_clip k;
} cull;

enum { CU_SCRATCH = 0x60, CU_NODES = 1024, CU_MASKS = 1024 };

/* ---- guest calls: arguments at c->sp, the return slot below them ---- */
/* The allocator and the containers' growth: they reach nothing the traversal keeps in host variables. */
static inline uint32_t cu_storage(void (*fn)(void), uint32_t self, uint32_t sp)
{
    st32(sp - 4u, RECOMP_RETADDR);
    g_ecx = self;
    g_esp = sp - 4u;
    fn();
    return g_eax;
}
/* A block of 0x18 or 0x40 bytes: the allocator's own fast path (alloc_native.c, fast B) with the bucket known. */
static inline uint32_t cu_new(cull *c, uint32_t bytes)
{
    const uint32_t slot = ALLOC_HEADS + (bytes == 0x18u ? 2u : 5u) * 4u, block = ld32(slot);
    if (__builtin_expect(block && c->owner && ld32(ALLOC_BASE), 1)) {
        st32(ALLOC_LAST_SIZE, bytes);
        st32(slot, ld32(block));
        st32(ALLOC_LAST_BUCKET, slot);
        return block;
    }
    st32(c->sp - 4u, bytes);
    return cu_storage(sub_008791F0, 0, c->sp - 4u);
}
static __attribute__((noinline)) void cu_insert(cull *c, void (*fn)(void), uint32_t vector, uint32_t end)     /* the value stands at c->sp */
{
    const uint32_t sp = c->sp - 16u;
    st32(sp, end); st32(sp + 4u, c->sp); st32(sp + 8u, 1u); st32(sp + 12u, 1u);
    cu_storage(fn, vector, sp);
}
/* Everything else may run objects' code. */
static inline uint32_t cu_call(cull *c, void (*fn)(void), uint32_t self, uint32_t sp)
{
    ++c->calls;
    return cu_storage(fn, self, sp);
}
static inline uint32_t cu_call0(cull *c, void (*fn)(void), uint32_t self) { return cu_call(c, fn, self, c->sp); }
static inline uint32_t cu_call1(cull *c, void (*fn)(void), uint32_t self, uint32_t a)
{
    st32(c->sp - 4u, a);
    return cu_call(c, fn, self, c->sp - 4u);
}
static inline uint32_t cu_method(cull *c, uint32_t target, uint32_t self) { return cu_call0(c, void_resolve(target), self); }
/* A slot without arguments whose answer is AL. Many are one-line getters: those are read off their code. */
static inline int cu_answer(cull *c, uint32_t self, uint32_t slot)
{
    const uint32_t target = ld32(ld32(self) + slot);
    const uint8_t *code = at(target);
    const uint32_t first = r32(code, 0);
    if ((first & 0xFFFFu) == 0x818Au && r8(code, 6) == 0xC3u) return r8(at(self + r32(code, 2)), 0) != 0;     /* mov al,[ecx+n]; ret */
    if ((first & 0xFFFFFFu) == 0xC3C032u) return 0;       /* xor al,al; ret */
    if ((first & 0xFFFFFFu) == 0xC301B0u) return 1;       /* mov al,1; ret */
    return (uint8_t)cu_method(c, target, self) != 0;
}
/* An occlusion test: thiscall (sphere, clipper), RET 8; AL */
static int cu_visible_to(cull *c, uint32_t occluder, uint32_t sphere)
{
    if (__builtin_expect(c->warm & 2, 0)) return 1;
    const uint32_t sp = c->sp - 8u;
    st32(sp, sphere); st32(sp + 4u, c->clip_va);
    return (uint8_t)cu_call(c, void_resolve(ld32(ld32(occluder) + 0x1Cu)), occluder, sp) != 0;
}
/* The original's backward branches are counted in bulk; the machine is handed over between two parts. */
static inline void cu_edges(cull *c)
{
    const uint32_t n = c->edges;
    c->edges = 0;
    if (__builtin_expect((g_backedges += n) >= RECOMP_YIELD_EVERY, 0) && recomp_yield_hook) {
        g_backedges = 0;
        g_esp = c->sp;
        recomp_yield_hook();
        ++c->calls;
    }
}

/* smart pointers: the target's count at +8 (weak) and +4 (strong, 20 bits) */
static inline void cu_weak(cull *c, object slot, uint32_t offset, uint32_t target)
{
    const uint32_t old = r32(slot, offset);
    w32(slot, offset, target);
    if (target) { const object t = at(target); w32(t, 8, r32(t, 8) + 1u); }
    if (old) {
        const object o = at(old);
        const uint32_t n = r32(o, 8) - 1u;
        w32(o, 8, n);
        if (__builtin_expect(!n, 0)) cu_call0(c, sub_008C6150, old);
    }
}
static inline void cu_strong(cull *c, object slot, uint32_t offset, uint32_t target)
{
    const uint32_t old = r32(slot, offset);
    w32(slot, offset, target);
    if (target) { const object t = at(target); w32(t, 4, r32(t, 4) + 1u); }
    if (old) {
        const object o = at(old);
        const uint32_t n = r32(o, 4) - 1u;
        w32(o, 4, n);
        if (__builtin_expect(!(n & 0xFFFFFu), 0)) cu_call1(c, sub_008C61D0, old, 0xFFFFFu);
    }
}
/* vector<dword>::push_back (0x00B6C890) */
static inline void cu_push_back(cull *c, uint32_t map, uint32_t offset, uint32_t value)
{
    const object v = at(map + offset);
    const uint32_t end = r32(v, 4);
    if (__builtin_expect(end == r32(v, 8), 0)) {
        st32(c->sp, value);
        cu_insert(c, sub_00B1C6E0, map + offset, end);
        return;
    }
    if (end) st32(end, value);
    w32(v, 4, end + 4u);
}

/* ---- the clipper ---- */
static __attribute__((noinline)) void clip_load(cull *c)
{
    cu_clip *k = &c->k;
    float f[16], p[32][4];
    int32_t n;
    if (__builtin_expect(c->warm & 2, 0)) n = void_map_warmup_ground(f, p);
    else {
        memcpy(f, c->clip + ((size_t)r32(c->clip, CL_MATRIX) << 7), sizeof f);
        n = (int32_t)r32(c->clip, CL_COUNT);
        n = n < 0 ? 0 : n > 32 ? 32 : n;  /* the bit of plane 32 is shifted out: never tested */
        memcpy(p, c->clip + CL_PLANES, (size_t)n * 16u);
    }
    k->mz[0] = (cu_v2){f[6], f[10]};  k->mz[1] = (cu_v2){f[14], f[2]};
    k->m1[0] = (cu_v2){f[4], f[8]};   k->m1[1] = (cu_v2){f[12], f[1]};
    k->m2[0] = (cu_v2){f[5], f[9]};   k->m2[1] = (cu_v2){f[13], f[0]};
    k->mt[0] = (cu_v2){f[7], f[11]};  k->mt[1] = (cu_v2){f[15], f[3]};
    k->all = n == 32 ? ~0u : (1u << n) - 1u;
    if (n & 1) memset(p[n], 0, 16);
    for (int32_t i = 0; i < n; i += 2) {
        k->plane[i >> 1].a = (cu_v2){p[i][0], p[i + 1][0]};
        k->plane[i >> 1].b = (cu_v2){p[i][1], p[i + 1][1]};
        k->plane[i >> 1].c = (cu_v2){p[i][2], p[i + 1][2]};
        k->plane[i >> 1].d = (cu_v2){p[i][3], p[i + 1][3]};
    }
    c->clip_calls = c->calls;
}
static inline const cu_clip *clip_of(cull *c)
{
    if (__builtin_expect(c->clip_calls != c->calls, 0)) clip_load(c);
    return &c->k;
}

/* A sphere against the planes of *mask: 0 when it is outside one of them, otherwise the planes it lies wholly
 * inside of leave the mask. The dot product's order differs: ((y*b + w*d) + x*a) + z*c in 0x00CF7370 and
 * 0x00CF7450, ((w*d + x*a) + z*c) + y*b in 0x00CF7F80. */
static inline __attribute__((always_inline)) int clip_sphere(const cu_clip *k, cu_ball s, uint32_t *mask, int part_order)
{
    static const uint32_t lanes[4] = {0, 0xFFFFu, 0xFFFF0000u, 0xFFFFFFFFu};
    uint32_t active = *mask & k->all;
    if (!active) return 1;
    const cu_v2 zz = __builtin_shufflevector(s.zr, s.zr, 0, 0), xx = __builtin_shufflevector(s.xy, s.xy, 0, 0);
    const cu_v2 yy = __builtin_shufflevector(s.xy, s.xy, 1, 1), yx = __builtin_shufflevector(s.xy, s.xy, 1, 0);
    /* 0x00BA2270: rows y and z, then w and x */
    const cu_v2 yz = store2(chop2(chop2(chop2(chop2(zz * k->mz[0]) + chop2(xx * k->m1[0])) + chop2(yy * k->m2[0])) + k->mt[0]));
    const cu_v2 wx = store2(chop2(chop2(chop2(chop2(zz * k->mz[1]) + chop2(s.xy * k->m1[1])) + chop2(yx * k->m2[1])) + k->mt[1]));
    const cu_v2 tx = __builtin_shufflevector(wx, wx, 1, 1), ty = __builtin_shufflevector(yz, yz, 0, 0);
    const cu_v2 tz = __builtin_shufflevector(yz, yz, 1, 1), tw = __builtin_shufflevector(wx, wx, 0, 0);
    const cu_v2 rr = __builtin_shufflevector(s.zr, s.zr, 1, 1), nr = -rr;
    uint32_t left = *mask;
    for (uint32_t i = 0; active; i += 2, active >>= 2) {
        const uint32_t two = active & 3u;
        if (!two) continue;
        const __typeof__(k->plane[0]) *p = &k->plane[i >> 1];
        const cu_v2 pa = chop2(tx * p->a), pb = chop2(ty * p->b), pc = chop2(tz * p->c), pd = chop2(tw * p->d);
        const cu_v2 dot = part_order ? chop2(chop2(chop2(pd + pa) + pc) + pb) : chop2(chop2(chop2(pb + pd) + pa) + pc);
        const cu_u4 both = __builtin_shufflevector((cu_u4)(dot < nr), (cu_u4)(dot > rr), 0, 2, 4, 6);
        const uint64_t bits = ((cu_m1)__builtin_convertvector(both, cu_h4))[0];
        if ((uint32_t)bits & lanes[two]) return 0;
        const uint32_t inside = (uint32_t)(bits >> 32) & lanes[two];
        left &= ~(((inside & 1u) | (inside >> 15 & 2u)) << i);
    }
    *mask = left;
    return 1;
}
static inline uint32_t clip_mask(const cull *c) { return r32(c->clip, CL_MASKS + r32(c->clip, CL_DEPTH) * 4u); }
static inline void clip_push(cull *c, uint32_t mask)
{
    const uint32_t depth = r32(c->clip, CL_DEPTH) + 1u;
    w32(c->clip, CL_DEPTH, depth);
    w32(c->clip, CL_MASKS + depth * 4u, mask);
}
static inline void clip_pop(cull *c) { w32(c->clip, CL_DEPTH, r32(c->clip, CL_DEPTH) - 1u); }

/* ---- 0x00A8D200: the octree ---- */
static __attribute__((noinline)) void cu_more_nodes(cull *c)
{
    const uint32_t capacity = c->capacity * 2u;
    uint32_t *more = malloc((size_t)capacity * sizeof *more);
    if (!more) void_fatal("cull: out of memory");
    memcpy(more, c->nodes, (size_t)c->count * sizeof *more);
    if (c->nodes_heap) free(c->nodes);
    c->nodes = more; c->capacity = capacity; c->nodes_heap = 1;
}
static void cu_walk(cull *c, uint32_t node)
{
    const object n = at(node);
    const cu_clip *k = clip_of(c);
    uint32_t mask = clip_mask(c);
    trail_mark(c->trail, node);
    trail_step(c->trail, node);
    c->edges += 6u;
    if (mask & k->all) {                  /* inside every plane so far: the sphere decides nothing */
        const double size = rf(n, 0x18), half = size * 0.5;
        const cu_v2 hh = {half, half};
        /* fsqrt(3) * size * 0.25 + fsqrt(3) * size * 0.5: the two products are exact halves of one */
        const cu_v2 last = {half + (double)rf(n, 0x14), chop(0x1.bb67aep0 * size) * 0.75};
        const cu_ball s = {store2(chop2(hh + two_floats(n + 0xC))), store2(chop2(last))};
        if (!clip_sphere(k, s, &mask, 0)) return;
    }
    clip_push(c, mask);
    const uint32_t frame = r32(c->scene, 0x80);
    if (__builtin_expect(r32(n, 0x7C) != frame, 0)) {
        if (c->refresh.on) {
            c->refresh.sp = c->sp;
            void_node_refresh(&c->refresh, node + 0x7Cu, frame);
            c->calls += c->refresh.calls; c->edges += c->refresh.edges;
            c->refresh.calls = c->refresh.edges = 0;
        } else {
            const uint32_t sp = c->sp - 12u;
            st32(sp, frame); st32(sp + 4u, r32(c->scene, 0x14)); st32(sp + 8u, GVA(c->scene) + 0x10u);
            cu_call(c, sub_00A39500, node + 0x7Cu, sp);
        }
    }
    if (__builtin_expect(c->count == c->capacity, 0)) cu_more_nodes(c);
    c->nodes[c->count++] = node;
    for (uint32_t i = 0; i < 32u; i += 4u) {
        const uint32_t child = r32(n, 0x1Cu + i);
        if (child) cu_walk(c, child);
    }
    clip_pop(c);
    c->edges += 8u;
    cu_edges(c);
}

/* ---- 0x00A8D440: what of a part is visible ---- */
static inline uint32_t cu_combiner(cull *c, uint32_t part)        /* 0x00A38680 */
{
    if (__builtin_expect(!r32(at(part), 0xC), 0)) cu_call0(c, sub_00A38570, part);
    return r32(at(part), 0xC);
}
static inline int cu_fresh(const uint8_t *link, uint32_t stamp)   /* 0x00578A90 with nothing to do */
{
    const uint8_t *source = at(r32(link, 0));
    return r32(source, 0xC) == stamp && r32(link, 4) == r32(source, 0x10);
}
/* The combiner's getters: an up-to-date one only gives an address in the object. */
static inline uint32_t cu_get(cull *c, uint32_t combiner, uint32_t slot, uint32_t usual, uint32_t offset)
{
    const uint8_t *o = at(combiner);
    const uint32_t target = r32(at(r32(o, 0)), slot);
    if (__builtin_expect(target == usual, 1)) {
        const uint32_t stamp = ld32(CU_STAMP);
        if (__builtin_expect(cu_fresh(o + 0x40, stamp) && (!r32(o, 0x4C) || cu_fresh(o + 0x4C, stamp)) && !r8(o, 0x5C), 1))
            return combiner + offset;
    }
    return cu_method(c, target, combiner);
}
#define cu_sphere(c, combiner) cu_get(c, combiner, 0x24u, CU_SPHERE, 0x18u)
#define cu_spheres(c, combiner) cu_get(c, combiner, 0x28u, CU_SPHERES, 0x34u)

static inline uint32_t *cu_masks(cull *c, uint32_t words)
{
    if (__builtin_expect(words > c->mask_words, 0)) {
        uint32_t *more = malloc((size_t)words * sizeof *more);
        if (!more) void_fatal("cull: out of memory");
        if (c->masks_heap) free(c->masks);
        c->masks = more; c->mask_words = words; c->masks_heap = 1;
    }
    for (uint32_t i = 0; i < words; i += 8u) memset(c->masks + i, 0, 32);     /* CU_MASKS and every request are multiples of 8 */
    return c->masks;
}
/* The near (0x800) or far (0x400) variant of a sub-part, by the distance from the camera. */
static int cu_in_range(cull *c, uint32_t sphere, uint32_t near)
{
    if (__builtin_expect(c->warm & 2, 0)) return 1;                             /* both variants */
    const uint8_t *m = c->clip + ((size_t)r32(c->clip, CL_MATRIX) << 7) + 0x40, *s = at(sphere);
    float px = rf(m, 0xC), py = rf(m, 0x1C), pz = rf(m, 0x2C);
    const float pw = rf(m, 0x3C);
    if (__builtin_fabs((double)pw) > (double)1e-12f) {
        const double inverse = chop(1.0 / (double)pw);
        px = chopf((double)px * inverse); py = chopf((double)py * inverse); pz = chopf((double)pz * inverse);
    }
    const double x = chop((double)rf(s, 0) - (double)px), y = chop((double)rf(s, 4) - (double)py), z = chop((double)rf(s, 8) - (double)pz);
    const double square = chop(chop(chop(y * y) + chop(x * x)) + chop(z * z)), limit = rf(at(CU_DISTANCE), 0), most = chop(limit * limit);
    return near ? most > square : most < square;
}
/* A part outside the view: its buffers go back (nothing happens when they already have, 0x00C68EC0). */
static __attribute__((noinline)) void cu_out_of_sight(cull *c, uint32_t part)
{
    if (!r8(at(CU_DROP_HIDDEN), 0)) return;
    const uint32_t combiner = cu_combiner(c, part), target = ld32(ld32(combiner) + 0x30u);
    if (target == CU_HIDDEN && r8(at(combiner), 0x5E)) return;
    cu_method(c, target, combiner);
}
/* What a part is asked about, for the same place of the next frame's traversal: the part, its combiner, geometry. */
static inline void cu_ahead(void_trail *trail, uint32_t part)
{
    const object p = at(part);
    trail_step(trail, part);
    trail_step(trail, part + 0x50u);
    trail_step(trail, part + 0x90u);
    const uint32_t combiner = r32(p, 0xC), geometry = r32(p, 0x24);
    if (combiner) {
        trail_step(trail, combiner);
        trail_step(trail, combiner + 0x40u);
        const uint32_t second = r32(at(combiner), 0x4C);
        trail_step(trail, r32(at(combiner), 0x40));
        if (second) trail_step(trail, second);
    }
    if (geometry) trail_step(trail, geometry);
}
/* The part's masks, eight words per group, in c->masks; the number of groups, 0 for a part that is not drawn. */
static uint32_t cu_part(cull *c, uint32_t part, uint32_t *used)
{
    const object p = at(part);
    if (c->trail) cu_ahead(c->trail, part);
    const uint32_t sphere = cu_sphere(c, cu_combiner(c, part));
    const uint32_t always = r32(p, 0x2C) & 0x200u;
    if (!always) {
        const cu_clip *k = clip_of(c);
        uint32_t mask = clip_mask(c);
        c->edges += 6u;
        if (!clip_sphere(k, ball_at(at(sphere)), &mask, 1)) { cu_out_of_sight(c, part); return 0; }
        clip_push(c, mask);
    }
    const int listed = r32(p, 0x50) == c->hidden;
    if (!listed) {
        const uint32_t occluder = r32(c->collector, 0xC);
        if (occluder && !cu_visible_to(c, occluder, sphere)) {
            clip_pop(c);                  /* also for a part that was not pushed, as the original does */
            return 0;
        }
    }
    const uint8_t *geometry = at(r32(p, 0x24));
    if (__builtin_expect(r32(geometry, 0xC) != ld32(CU_STAMP) || r32(p, 0x28) != r32(geometry, 0x10) || r8(p, 0x90), 0)) {
        cu_call0(c, sub_00A391E0, part);
        geometry = at(r32(p, 0x24));
    }
    const int32_t subs = (int32_t)(r32(geometry, 0x18) - r32(geometry, 0x14)) >> 2;
    int32_t groups = (int32_t)(r32(p, 0x84) - r32(p, 0x80)) >> 4;
    const object counters = at(CU_PARTS);
    w32(counters, 0, r32(counters, 0) + 1u);
    w32(at(CU_SUBS), 0, ld32(CU_SUBS) + (uint32_t)subs);
    if (groups < 0) groups = 0;
    const uint32_t rows = subs > 0 ? ((uint32_t)subs + 31u) >> 5 : 0;
    uint32_t *masks = cu_masks(c, (uint32_t)groups * 8u + (rows > 8u ? (rows + 7u) & ~7u : 0));   /* past 256 sub-parts the bits run into the next group */
    *used = rows > 8u ? 8u : rows;
    c->edges += (uint32_t)groups * 10u;
    if (listed) {
        const uint8_t *table = at(r32(p, 0x74));
        for (int32_t i = 0; i < subs; ++i) {
            if (r32(p, 0x54u + ((uint32_t)i >> 5) * 4u) >> (i & 31) & 1u) continue;
            const uint32_t group = r32(table, (uint32_t)i * 8u + 4u);
            if (group < (uint32_t)groups) masks[group * 8u + ((uint32_t)i >> 5)] |= 1u << (i & 31);
        }
        if (subs > 0) c->edges += (uint32_t)subs;
    } else {
        const uint32_t vector = cu_spheres(c, cu_combiner(c, part));
        const uint32_t any = r16(c->collector, 0), every = r16(c->collector, 2);
        const uint8_t *entry = at(r32(p, 0x74));
        for (int32_t i = 0; i < subs; ++i, entry += 8) {
            const uint32_t kind = r16(entry, 2), group = r32(entry, 4);
            ++c->edges;
            if (!(any & kind) || (every & kind) != every) continue;
            uint32_t mask = clip_mask(c);
            if (mask) {
                const cu_clip *k = clip_of(c);
                c->edges += 6u;
                if (!clip_sphere(k, ball_at(at(ld32(vector) + (uint32_t)i * 16u)), &mask, 0)) {
                    const int shows = cu_answer(c, r32(at(r32(p, 0x80)), group << 4), MATERIAL_SHOWS);
                    entry = at(r32(p, 0x74)) + (size_t)i * 8u;
                    if (!shows) continue;
                }
            }
            const uint32_t variant = r32(p, 0x2C) & 0xC00u;
            if (variant && !cu_in_range(c, ld32(vector) + (uint32_t)i * 16u, variant & 0x800u)) continue;
            if (group < (uint32_t)groups) masks[group * 8u + ((uint32_t)i >> 5)] |= 1u << (i & 31);
        }
    }
    if (!always) clip_pop(c);
    return (uint32_t)groups;
}

/* ---- the draw map ---- */
/* 0x004C4260 with 0x00465610 and 0x00465640: an unordered compare takes the new value */
static inline void cu_bounds(object box, const uint8_t *sphere)
{
    for (uint32_t i = 0; i < 12u; i += 4u) {
        const double centre = rf(sphere, i), extent = rf(sphere, 0x10u + i);
        const float low = chopf(centre - extent), high = chopf(extent + centre);
        const float least = rf(box, i), most = rf(box, 0xCu + i);
        wf(box, i, chopf(!((double)low >= (double)least) ? low : least));
        wf(box, 0xCu + i, chopf(!((double)most >= (double)high) ? high : most));
    }
}
/* 0x004C4DD0: a new instance; its number */
static inline uint32_t cu_instance(cull *c, uint32_t map, uint32_t part, uint32_t sphere, uint32_t unbounded)
{
    const object m = at(map), blocks = m + DM_RECORDS;
    if (__builtin_expect(r32(blocks, 4) == r32(blocks, 8), 0)) cu_storage(sub_004C5E70, map + DM_RECORDS, c->sp);
    const uint32_t record = r32(blocks, 4) + 0x20u;
    w32(blocks, 4, record);
    cu_weak(c, at(record), 0, part);
    memmove(at(record) + 4, at(sphere), 28);
    cu_push_back(c, map, DM_INSTANCES, record);
    cu_push_back(c, map, DM_PARTS, part + 0xCu);
    if (!unbounded) cu_bounds(m + DM_BOUNDS, at(sphere));
    return (uint32_t)((int32_t)(r32(m, DM_PARTS + 4u) - r32(m, DM_PARTS)) >> 2) - 1u;
}
/* 0x004C55F0 / 0x004C59A0 / 0x004C5830: the batch of a material and its parameters (scale, flag, texture) */
static inline uint32_t cu_batch(cull *c, uint32_t map, uint32_t material, const uint8_t *key)
{
    const object m = at(map), hash = m + DM_HASH;
    const uint32_t scale = r32(key, 0), flag = r8(key, 4), texture = r32(key, 8), sum = material + scale + flag + texture;
    uint32_t table = r32(hash, 4), size = (uint32_t)((int32_t)(r32(hash, 8) - table) >> 2);
    uint32_t bucket = table + (size ? sum % size : 0) * 4u;
    const float value = rf(key, 0);
    for (uint32_t next = ld32(bucket); next;) {
        const uint8_t *e = at(next);
        if (r32(e, 4) == material && rf(e, 8) == value && r32(e, 0xC) == flag && r32(e, 0x10) == texture)
            return ld32(r32(m, DM_ORDER) + r32(e, 0x14) * 4u);
        next = r32(e, 0);
    }
    const uint32_t count = r32(hash, 0x10) + 1u;
    if (__builtin_expect((int32_t)count > (int32_t)size, 0)) {
        st32(c->sp - 4u, count);
        cu_storage(sub_004C5650, map + DM_HASH, c->sp - 4u);
        table = r32(hash, 4);
        size = (uint32_t)((int32_t)(r32(hash, 8) - table) >> 2);
        bucket = table + (size ? sum % size : 0) * 4u;
    }
    const uint32_t first = ld32(bucket), entry = cu_new(c, 0x18u);
    const object e = at(entry);
    w32(e, 0, first); w32(e, 4, material); w32(e, 8, scale); w32(e, 0xC, flag); w32(e, 0x10, texture);
    st32(bucket, entry);
    w32(hash, 0x10, r32(hash, 0x10) + 1u);
    w32(e, 0x14, (uint32_t)((int32_t)(r32(m, DM_ORDER + 4u) - r32(m, DM_ORDER)) >> 2));

    const object blocks = m + DM_BATCHES;
    if (__builtin_expect(r32(blocks, 4) == r32(blocks, 8), 0)) cu_storage(sub_004C5EC0, map + DM_BATCHES, c->sp);
    const uint32_t batch = r32(blocks, 4) + 0x1Cu;
    const object b = at(batch);
    w32(blocks, 4, batch);
    cu_weak(c, b, 0xC, material);
    w32(b, 0x10, r32(key, 0));
    w8(b, 0x14, r8(key, 4));
    cu_strong(c, b, 0x18, r32(key, 8));
    cu_push_back(c, map, DM_ORDER, batch);
    if (__builtin_expect(!(r32(b, 0) | r32(b, 4) | r32(b, 8)), 1)) {          /* 0x004B26B0: room for eight masks */
        const uint32_t room = cu_new(c, 0x40u);
        w32(b, 0, room); w32(b, 4, room); w32(b, 8, room + 0x40u);
    } else if ((int32_t)(r32(b, 8) - r32(b, 0)) >> 3 < 8) {
        st32(c->sp - 4u, 8u);
        cu_storage(sub_004B26B0, batch, c->sp - 4u);
    }
    return batch;
}
/* 0x00A8D7E0 and 0x00A8D8C0 after the masks */
static void cu_draw(cull *c, uint32_t map, uint32_t part, uint32_t groups, uint32_t used)
{
    const object p = at(part);
    const uint32_t unbounded = r32(p, 0x2C) & 0x200u;
    const uint32_t sphere = cu_sphere(c, cu_combiner(c, part));
    (void)cu_combiner(c, part);
    const uint32_t number = cu_instance(c, map, part, sphere, unbounded) & 0xFFFFu;
    for (uint32_t g = 0; g < groups; ++g) {
        const uint32_t *mask = c->masks + g * 8u;
        uint32_t any = 0;
        for (uint32_t i = 0; i < used; ++i) any |= mask[i];
        if (!any) continue;
        const uint8_t *group = at(r32(p, 0x80)) + g * 16u;
        const uint32_t batch = cu_batch(c, map, r32(group, 0), group + 4);
        const object b = at(batch);
        for (uint32_t i = 0; i < used; ++i) {
            if (!mask[i]) continue;
            const uint32_t end = r32(b, 4);
            if (__builtin_expect(end == r32(b, 8), 0)) {
                st32(c->sp, number | i << 16); st32(c->sp + 4u, mask[i]);
                cu_insert(c, sub_00B597F0, batch, end);
                continue;
            }
            if (end) { const object e = at(end); w32(e, 0, number | i << 16); w32(e, 4, mask[i]); }
            w32(b, 4, end + 8u);
        }
    }
}
/* 0x00A8CA70: the sub-parts of a sorted part, each with its depth */
static void cu_sorted(cull *c, uint32_t part, uint32_t groups, uint32_t used)
{
    if (!groups) return;
    const object p = at(part);
    const uint32_t vector = cu_spheres(c, cu_combiner(c, part));
    for (uint32_t g = 0; g < groups; ++g) {
        const uint32_t group = r32(p, 0x80) + g * 16u, material = ld32(group);
        for (uint32_t i = 0; i < used * 32u; ++i) {
            if (!(c->masks[g * 8u + (i >> 5)] >> (i & 31u) & 1u)) continue;
            const uint32_t view = r32(c->collector, 4) + 0xCu;
            const uint8_t *s = at(ld32(vector) + i * 16u), *m = at(cu_method(c, ld32(ld32(view)), view));
            const double z = chop((double)rf(s, 8) * (double)rf(m, 0x38)), y = chop((double)rf(s, 4) * (double)rf(m, 0x34));
            const double x = chop((double)rf(s, 0) * (double)rf(m, 0x30));
            const uint32_t sp = c->sp - 20u;
            st32(sp, part + 0xCu); st32(sp + 4u, material); st32(sp + 8u, group + 4u); st32(sp + 12u, i);
            wf(at(sp), 16, chopf(chop(z + y) + x));
            cu_call(c, sub_0087FEC0, r32(c->collector, 4), sp);
        }
    }
}
/* The warm-up: the part is brought up to date, nothing of it is wanted */
static inline uint32_t cu_wanted(cull *c, uint32_t part, uint32_t *used)
{
    const uint32_t groups = cu_part(c, part, used);
    return __builtin_expect(c->warm & 1, 0) ? 0 : groups;
}
/* 0x00A8DA20: a node's two lists, the sorted parts and the others */
static inline uint32_t list_at(const uint8_t *list, uint32_t i, uint32_t *part)
{
    const uint32_t begin = r32(list, 0);
    if ((int32_t)i >= (int32_t)(r32(list, 4) - begin) >> 2) return 0;
    *part = ld32(begin + i * 4u);
    return 1;
}
static void cu_lists(cull *c, const uint8_t *lists)
{
    uint32_t part, used = 0;
    if (r32(c->collector, 4))
        for (uint32_t i = 0; list_at(lists, i, &part); ++i) {
            const uint32_t groups = cu_wanted(c, part, &used);
            cu_sorted(c, part, groups, used);
            cu_edges(c);
        }
    if (c->flags & 8u)
        for (uint32_t i = 0; list_at(lists, i, &part); ++i) {
            const uint32_t map = r32(c->collector, 0x10), groups = cu_wanted(c, part, &used);
            if (groups) cu_draw(c, map, part, groups, used);
            cu_edges(c);
        }
    for (uint32_t i = 0; list_at(lists + 0xC, i, &part); ++i) {
        const uint32_t map = r32(c->collector, 0x10), groups = cu_wanted(c, part, &used);
        if (groups) cu_draw(c, map, part, groups, used);
        cu_edges(c);
    }
}

/* ---- the node's particle effects ---- */
static void cu_effects(cull *c, const uint8_t *node)
{
    uint32_t link = ld32(r32(node, 0x78));
    while (link != r32(node, 0x78)) {
        const object l = at(link);
        const uint32_t effect = r32(l, 8), next = r32(l, 0);
        const uint8_t *e = at(effect);
        if (__builtin_expect(!effect || r8(e, 7) & 0x80u, 0)) {
            const uint32_t previous = r32(l, 4);
            st32(previous, next);
            st32(next + 4u, previous);
            const uint32_t gone = r32(l, 8);
            if (gone) {
                const uint32_t n = r32(at(gone), 8) - 1u;
                w32(at(gone), 8, n);
                if (!n) cu_call0(c, sub_008C6150, gone);
            }
            cu_call1(c, sub_008790B0, gone, link);
            link = next;
            continue;
        }
        link = next;
        ++c->edges;
        trail_step(c->trail, effect);
        const uint32_t kind = r16(e, 0x3E), every = r16(c->collector, 2);
        if (!(r16(c->collector, 0) & kind) || (every & kind) != every) continue;
        if (!(c->flags & (r32(e, 0x40) >> 2 & 1u ? 2u : 1u))) continue;
        uint32_t mask = clip_mask(c);
        if (mask && !clip_sphere(clip_of(c), ball_at(e + 0x44), &mask, 0)) continue;
        const uint32_t sphere = effect + 0x44u;
        if (c->hidden != ~0u) {
            const uint32_t occluder = r32(c->scene, 0x124);
            if (occluder && !cu_visible_to(c, occluder, sphere)) continue;
        }
        const uint32_t sorter = r32(c->collector, 4);
        if (!sorter) continue;
        const uint32_t map = r32(c->collector, 0x10), sp = c->sp - 16u;
        uint32_t context = 0;
        if (c->flags & 8u || r32(e, 0x40) >> 1 & 1u) {
            cu_call1(c, sub_004C4C70, map, r32(c->scene, 0x74));
            context = c->sp + 0x10u;
            st32(context, CU_CONTEXT); st32(context + 4u, map); st32(context + 8u, c->clip_va);
        }
        st32(sp, effect); st32(sp + 4u, context != 0); st32(sp + 8u, sphere); st32(sp + 12u, context);
        cu_call(c, sub_0087F120, sorter, sp);
        cu_edges(c);
    }
}

/* The trail of a traversal: the scene and which of the frame's traversals it is (shadows, reflection, view). */
static void_trail *cu_trail(uint32_t scene, uint32_t frame)
{
    static struct { uint32_t scene, turn, used; void_trail trail; } trails[6];
    static uint32_t last_scene, last_frame, turn, clock;
    if (!void_trail_on) return NULL;
    turn = scene == last_scene && frame == last_frame ? turn + 1u : 0;
    last_scene = scene; last_frame = frame;
    uint32_t which = 0;
    for (uint32_t i = 0; i < sizeof trails / sizeof *trails; ++i) {
        if (trails[i].scene == scene && trails[i].turn == turn) { which = i; break; }
        if (trails[i].used < trails[which].used) which = i;
    }
    void_trail *const t = &trails[which].trail;
    if (trails[which].scene != scene || trails[which].turn != turn) { trails[which].scene = scene; trails[which].turn = turn; t->at = t->marks = 0; }
    trails[which].used = ++clock;
    trail_begin(t);
    return t;
}

void void_cull(void)
{
    const uint32_t frame = g_esp;
    if (g_fp_round_mask != CU_CHOP || g_fp_store_mask != CU_CHOP) { sub_00A904D0(); return; }
    const uint32_t started = trail_ticks();
    uint32_t nodes[CU_NODES], masks[CU_MASKS];
    cull c;
    c.scene = at(g_ecx);
    c.clip_va = ld32(frame + 4u); c.clip = at(c.clip_va);
    c.collector = at(ld32(frame + 8u)); c.flags = ld32(frame + 12u); c.hidden = ld32(frame + 16u);
    c.sp = frame - CU_SCRATCH;
    c.owner = ld32(ld32(ld32(FS_BASE + 0x2Cu) + ld32(ALLOC_TLS_INDEX) * 4u) + ALLOC_OWNER_OFFSET);
    c.calls = c.edges = 0;
    c.warm = void_map_warmup_on;
    c.refresh = (void_node_refresh_state){.on = void_node_refresh_native(), .root = r32(c.scene, 0x14), .home = GVA(c.scene) + 0x10u};
    if (c.refresh.on) c.refresh.trail = void_node_refresh_trail(c.refresh.home, r32(c.scene, 0x80));
    c.trail = cu_trail(GVA(c.scene), r32(c.scene, 0x80));
    c.nodes = nodes; c.count = 0; c.capacity = CU_NODES; c.nodes_heap = 0;
    c.masks = masks; c.mask_words = CU_MASKS; c.masks_heap = 0;
    clip_load(&c);
    const uint32_t root = r32(c.scene, 0x14);
    if (root) cu_walk(&c, root);
    for (uint32_t i = 0; i < c.count; ++i) {
        const object node = at(c.nodes[i]);
        trail_mark(c.trail, c.nodes[i] + 1u);          /* a mark of its own: the walk has one for the node */
        trail_step(c.trail, c.nodes[i] + 0x40u);
        if (c.flags & 2u) cu_lists(&c, node + 0x5C);
        if (c.flags & 1u) cu_lists(&c, node + 0x40);
        cu_effects(&c, node);
        ++c.edges;
        cu_edges(&c);
    }
    const uint32_t sorter = r32(c.collector, 4);
    if (sorter) cu_call0(&c, sub_0087E3C0, sorter);
    if (c.nodes_heap) free(c.nodes);
    if (c.masks_heap) free(c.masks);
    void_trail_time(trail_ticks() - started, c.count);
    g_esp = frame + 0x14u;
}

/* <data>/cull-original = 1 runs the lifted body (A/B and rollback). */
void void_cull_dispatch(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    if (void_native_mode_get(&cache, "cull-original", "[cull] original=%d (cached for this process)")) sub_00A904D0();
    else void_cull();
}
