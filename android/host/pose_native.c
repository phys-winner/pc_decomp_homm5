/* Skeleton poses are sampled when they are read, not when they are updated.
 *
 * CSkeletonAnimator's recalc 0x00893720 calls GrannySampleModelAnimations (0x50047010) for every bone of every animated
 * object whose opacity is updated (0x00B7A3E0 -> 0x00C3A900), also of objects nobody draws. The engine builds the world
 * pose on demand already (0x00891B70, byte +0x138); only the local pose is eager. Here the sample is recorded and made
 * at the pose's first read. The sampling itself stays the original code: this file has no arithmetic of its own, it only
 * decides when GrannySampleModelAnimations runs and for which bones.
 *
 * Deferred sample. The original function runs at once with bone count 0: timers, the pose's stamp (+0xC) and, for each
 * binding, the weight, the clock and the loop flags, i.e. every write a sample makes to the controls (0x50016B50 folds
 * the pending clock +0x34 into +0x38/+0x44 and clears +0x34; with nothing pending it changes nothing). So the controls
 * are the original's after every update. Only the per-bone work is left out, and it writes nothing but the bones' pose
 * entries (and granny's scratch buffers). The later sample takes the stamp back by one and runs the original function on
 * the bones: it finds the folded clock, stamps the entries with the same number and leaves the same transforms. A bone no
 * binding moves gets its rest transform; its accumulation fields (+0 weight, +4 count, +0x4C stamp) stay what an older
 * sample left, also one that was never made. Granny looks at them only when their stamp is the pose's current one.
 * A bone's entry depends on no other bone, so a part of the bones can be sampled first (below); a bone that has been
 * sampled is never sampled again (its stamp would make the accumulation add to it).
 *
 * Readers. granny2.dll's 46 functions imported by the EXE (the same set in all three editions) read a local pose in
 * GrannyBuildWorldPose (0x5004B630) and GrannyGetLocalPoseTransform (0x500497F0); the EXE hands the raw pointer to one
 * object, the pose modifier at animator +0x104, right after the sample: with a live modifier, or with bone overrides
 * (+0x114), the pose is sampled at once. <data>/pose-poison = 1 (diagnosis) fills deferred entries with NaNs, so that a
 * reader this list misses shows.
 *
 * Changes. What a sample reads (the control's weight, clock and loop state, the bindings, the animation's data) changes
 * only through the imports hooked below; each one first makes the samples that depend on it, so nothing is recorded for an
 * instance whose controls change. The recalc itself goes in a straight line from GrannySetModelClock to the next sample of
 * the same bones: there the recorded sample ends unread. (It must end before the clocks change. A sample another thread
 * made in between would fold the new clocks, under the control word of the old sample.)
 * A control bound to more than one instance, or a binding of another kind than a controlled animation, is not deferred.
 * GrannyFreeFile (the memory of skeletons and animations) makes every recorded sample first.
 *
 * Bone filter. CAddBoneFilter 0x00CFAF00 builds the world pose of the bones 0..bone (+0xC0) into its own buffer (+0xC4)
 * and reads one matrix, the bone's. World matrices depend on the parents only, so the bone's ancestors are enough: they
 * are sampled and built by the same two granny functions, run by run. The other matrices of the private buffer keep old
 * contents; nothing reads them.
 *
 * <data>/pose-original = 1: every sample at once; <data>/pose-filter-original = 1: the whole range for a filter. Both
 * are read once per process. The counters run in either mode, one "[pose-lazy]" line about every 10 min.
 * tests/test_pose_native.py compares both modes over the production bodies of the three editions.
 *
 * Threads. Guest code runs under the machine lock, so the tables need no lock of their own, but a thread hands the machine
 * over inside a sample, and granny's curve window (0x50076388) and timers are global. In the original only the thread that
 * evaluates the nodes samples. Here another one can (a file freed by the loader makes the recorded samples first), so
 * every hook waits while a different thread is inside a sample. That thread never waits for anything, so this ends. The
 * curve window belongs to the samplers alone; GrannyEvaluateCurveAtT, which the EXE calls itself, has no global state. */
#include "host.h"
#include <stdlib.h>
#include <string.h>
#include "native_mode.h"

/* granny2.dll is the same in the three editions and loads at 0x50000000 in each */
#define PN_SAMPLE         0x50047010u   /* GrannySampleModelAnimations(instance, first bone, bones, pose), ret 0x10 */
#define PN_BUILD          0x5004B630u   /* GrannyBuildWorldPose(skeleton, first, bones, pose, offset, world), ret 0x18 */
#define PN_CONTROLLED     0x50016F40u   /* the callback of a controlled animation's binding */
/* CSkeletonAnimator */
#define PN_RECALC         0x00893720u
#define PN_AN_OFFSET      0x14u         /* 4x4 placement */
#define PN_AN_POSE        0x54u
#define PN_AN_INSTANCE    0xF8u
#define PN_AN_BONES       0x100u
#define PN_AN_MODIFIER    0x104u
#define PN_AN_OVERRIDES   0x114u        /* byte: bones have replaced rotations (+0x108) */
/* CAddBoneFilter */
#define PN_FILTER         0x00CFAF00u
#define PN_FI_ANIMATOR    0x94u
#define PN_FI_BONE        0xC0u
#define PN_FI_WORLD       0xC4u

#define PN_MASK_BONES     256u          /* a longer pose is sampled whole */
#define PN_MAX_BONES      4096u
/* A run of a filter's chain goes on over a gap of up to this many bones whose parents are in the set: a call of the
 * sampler and of the builder costs more than such a bone. */
#ifndef PN_BRIDGE
#define PN_BRIDGE 2u
#endif

static inline uint8_t ld8(uint32_t va) { return *(const uint8_t *)GPTR(va); }
static inline uint32_t ld32(uint32_t va) { uint32_t v; memcpy(&v, GPTR(va), 4); return v; }
static inline void st32(uint32_t va, uint32_t v) { memcpy(GPTR(va), &v, 4); }

/* the functions the hooks stand in front of (granny_native.c and worldpose_native.c have theirs behind them) */
static void_fn next_sample, next_build, next_recalc, next_filter;

static int pose_original(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    return void_native_mode_get(&cache, "pose-original", "[pose-lazy] original=%d (cached for this process)");
}

static int filter_original(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    return void_native_mode_get(&cache, "pose-filter-original", "[pose-filter] original=%d (cached for this process)");
}

static int pose_poison(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    return void_native_mode_get(&cache, "pose-poison", "[pose-lazy] poison=%d (cached for this process)");
}

/* -------------------------------------------------------------- records */
enum { READ_NONE, READ_FILTER, READ_WHOLE };

typedef struct {
    uint32_t pose, instance, count;     /* pose 0: a free record */
    uint32_t thread;
    int next_pose, next_instance;       /* hash chains, -1 ends one */
    uint8_t pending;                    /* recorded, not (completely) sampled */
    uint8_t open, read;                 /* the last sample's readers so far (statistics) */
    uint16_t cw;                        /* the x87 control word of the original's sample */
    uint64_t round_mask, store_mask;
    uint32_t sampled;                   /* bones in done[] */
    uint64_t done[PN_MASK_BONES / 64u];
} pose_record;

#define BUCKETS 1024u
static pose_record *records;
static int record_count, record_capacity, record_free = -1, pending_count;
static int by_pose[BUCKETS], by_instance[BUCKETS];
static int tables_ready;

static uint32_t bucket(uint32_t va) { return (va * 0x9E3779B1u) >> 22; }

static int record_find(uint32_t pose)
{
    if (!tables_ready) return -1;
    int i = by_pose[bucket(pose)];
    while (i >= 0 && records[i].pose != pose) i = records[i].next_pose;
    return i;
}

static void unlink_instance(int i)
{
    int *link = &by_instance[bucket(records[i].instance)];
    while (*link != i) link = &records[*link].next_instance;
    *link = records[i].next_instance;
}

static void link_instance(int i, uint32_t instance)
{
    int *head = &by_instance[bucket(instance)];
    records[i].instance = instance;
    records[i].next_instance = *head;
    *head = i;
}

static int record_add(uint32_t pose, uint32_t instance)
{
    if (!tables_ready) {
        for (uint32_t k = 0; k < BUCKETS; ++k) by_pose[k] = by_instance[k] = -1;
        tables_ready = 1;
    }
    int i = record_free;
    if (i >= 0) {
        record_free = records[i].next_pose;
    } else {
        if (record_count == record_capacity) {
            const int capacity = record_capacity ? 2 * record_capacity : 512;
            pose_record *grown = (pose_record *)realloc(records, (size_t)capacity * sizeof *grown);
            if (!grown) return -1;
            records = grown;
            record_capacity = capacity;
        }
        i = record_count++;
    }
    memset(&records[i], 0, sizeof records[i]);
    int *head = &by_pose[bucket(pose)];
    records[i].pose = pose;
    records[i].next_pose = *head;
    *head = i;
    link_instance(i, instance);
    return i;
}

/* ----------------------------------------------------------- statistics */
static struct {
    uint64_t poses, bones, at_once, at_once_modified, whole, filter_only, never, changes;
    uint64_t bones_now, bones_read, bones_filter, bones_change, bones_never;
    uint64_t filters, built, skipped, foreign, words;
    uint64_t start_ns;
    uint32_t ticks;
} st;

static void stats_line(void)
{
    if (++st.ticks & 63u) return;
    const uint64_t now = void_perf_now_ns();
    if (!st.start_ns) st.start_ns = now;
    if (now - st.start_ns < 600000000000ull) return;
    const uint64_t tenths = (now - st.start_ns) / 100000000ull;
#define U(x) (unsigned long long)st.x
    void_log("[pose-lazy] %llu.%llu s: %llu poses, %llu bones; at once %llu (%llu modified), read whole %llu, by filters only %llu, "
             "never read %llu, sampled before a change %llu; bones sampled at once %llu, on read %llu, for filters %llu, "
             "before a change %llu, never %llu; filters %llu: bones built %llu, skipped %llu; other thread %llu, control word %llu",
             (unsigned long long)(tenths / 10u), (unsigned long long)(tenths % 10u), U(poses), U(bones), U(at_once),
             U(at_once_modified), U(whole), U(filter_only), U(never), U(changes), U(bones_now), U(bones_read), U(bones_filter),
             U(bones_change), U(bones_never), U(filters), U(built), U(skipped), U(foreign), U(words));
#undef U
    memset(&st, 0, sizeof st);
    st.start_ns = now;
}

/* the record's sample is replaced or its pose is freed: what became of it */
static void record_close(int i)
{
    pose_record *r = &records[i];
    if (r->open) {
        if (r->read == READ_NONE) st.never++;
        else if (r->read == READ_FILTER) st.filter_only++;
        else st.whole++;
        r->open = 0;
    }
    if (r->pending) {
        st.bones_never += r->count - r->sampled;
        r->pending = 0;
        --pending_count;
    }
}

static void record_drop(int i)
{
    record_close(i);
    int *link = &by_pose[bucket(records[i].pose)];
    while (*link != i) link = &records[*link].next_pose;
    *link = records[i].next_pose;
    unlink_instance(i);
    records[i].pose = 0;
    records[i].next_pose = record_free;
    record_free = i;
}

/* -------------------------------------------------------------- sampling */
static uint32_t sampler_thread;
static int sampler_depth;

/* first in every hook: no other thread is inside a sample afterwards */
static void settle(void)
{
    while (sampler_depth && sampler_thread != void_thread_id()) {
        void_blocking_begin();
        void_blocking_end();
    }
}

static void sampler_enter(void)
{
    sampler_thread = void_thread_id();
    ++sampler_depth;
}

static void sampler_leave(void) { --sampler_depth; }

/* The original sample of the bones [first, first + count) of a recorded pose, between two guest instructions: the machine
 * is as before afterwards, but for the back-edge count. The stamp goes back first and the sample brings it forward again. */
static void sample_run(const pose_record *r, uint32_t first, uint32_t count)
{
    void_regs saved;
    void_regs_save(&saved);
    if (g_fpu_cw != r->cw) {
        g_fpu_cw = r->cw;
        g_fp_round_mask = r->round_mask;
        g_fp_store_mask = r->store_mask;
        st.words++;
    }
    st32(r->pose + 0xCu, ld32(r->pose + 0xCu) - 1u);
    const uint32_t frame[5] = {RECOMP_RETADDR, r->instance, first, count, r->pose};
    g_esp -= sizeof frame;
    memcpy(GPTR(g_esp), frame, sizeof frame);
    sampler_enter();
    next_sample();
    sampler_leave();
    const uint32_t edges = g_backedges;
    void_regs_load(&saved);
    g_backedges = edges;
}

static inline int bone_done(const pose_record *r, uint32_t k) { return (int)((r->done[k / 64u] >> (k % 64u)) & 1u); }

/* The bones of [first, end) not sampled yet. The guest may hand the machine over in a sample: the record is brought up to
 * date before, and the work goes on with a copy; the hooks of another thread wait for the end of the sample. */
static uint32_t sample_missing(int i, uint32_t first, uint32_t end)
{
    const pose_record copy = records[i];
    if (void_thread_id() != copy.thread) st.foreign++;
    if (copy.count > PN_MASK_BONES) {                       /* always whole */
        records[i].pending = 0;
        --pending_count;
        sample_run(&copy, 0, copy.count);
        return copy.count;
    }
    uint32_t added = 0;
    for (uint32_t k = first; k < end; ++k)
        if (!bone_done(&copy, k)) {
            records[i].done[k / 64u] |= 1ull << (k % 64u);
            ++added;
        }
    if (!added) return 0;
    records[i].sampled += added;
    if (records[i].sampled == copy.count) {
        records[i].pending = 0;
        --pending_count;
    }
    sampler_enter();                                        /* the runs together */
    for (uint32_t k = first; k < end;) {
        if (bone_done(&copy, k)) { ++k; continue; }
        uint32_t n = 1;
        while (k + n < end && !bone_done(&copy, k + n)) ++n;
        sample_run(&copy, k, n);
        k += n;
    }
    sampler_leave();
    return added;
}

/* a reader of the whole pose */
static void pose_read(uint32_t pose)
{
    settle();
    const int i = record_find(pose);
    if (i < 0) return;
    records[i].read = READ_WHOLE;
    if (records[i].pending) st.bones_read += sample_missing(i, 0, records[i].count);
}

static void change_record(int i)
{
    st.changes++;
    st.bones_change += sample_missing(i, 0, records[i].count);
}

static void instance_changes(uint32_t instance)
{
again:
    settle();
    if (!pending_count) return;
    for (int i = by_instance[bucket(instance)]; i >= 0; i = records[i].next_instance)
        if (records[i].instance == instance && records[i].pending) {
            change_record(i);
            goto again;                                     /* the chain may have changed at a hand-over */
        }
}

/* a control's bindings: a ring through [control + 8] and [binding + 8], the instance at binding +0xC */
static void control_changes(uint32_t control)
{
    settle();
    if (!control || !pending_count) return;
    uint32_t guard = 0;
    for (uint32_t b = ld32(control + 8u); b && b != control && guard < 4096u; b = ld32(b + 8u), ++guard)
        instance_changes(ld32(b + 0xCu));
}

static void everything_changes(void)
{
    settle();
    for (int i = 0; pending_count && i < record_count; ++i) {
        if (records[i].pose && records[i].pending) change_record(i);
        settle();
    }
}

/* ------------------------------------------------- the recalc's context */
/* The engine evaluates its nodes on one thread. The contexts belong to the thread that opened the outermost one; what
 * another thread does meanwhile (after a hand-over) finds none and gets the original behaviour. */
static uint32_t context_thread, current_animator, current_filter;

static int owns_context(void) { return void_thread_id() == context_thread; }

static int enter_context(void)
{
    if (!current_animator && !current_filter) context_thread = void_thread_id();
    return owns_context();
}

/* CSkeletonAnimator's recalc (virtual, ECX = this): the callee-saved registers do not reach the import's call */
static void recalc_hook(void)
{
    if (!enter_context()) { next_recalc(); return; }
    const uint32_t outer = current_animator;
    current_animator = g_ecx;
    next_recalc();
    current_animator = outer;
}

static void filter_hook(void)
{
    if (!enter_context()) { next_filter(); return; }
    const uint32_t outer = current_filter;
    current_filter = g_ecx;
    next_filter();
    current_filter = outer;
}

/* every binding is a controlled animation whose control is bound to this instance only */
static int bindings_plain(uint32_t instance)
{
    const uint32_t list = instance + 4u;
    uint32_t guard = 0;
    for (uint32_t b = ld32(list + 0x14u); b != list; b = ld32(b + 0x14u)) {
        if (!b || ++guard > 256u) return 0;
        const uint32_t control = ld32(b);
        if (!control || ld32(b + 0xCu) != instance || ld32(control + 8u) != b || ld32(b + 8u) != control) return 0;
        if (ld32(ld32(b + 0x18u) + 0xCu) != PN_CONTROLLED) return 0;
    }
    return 1;
}

enum { DEFER, NOW, NOW_MODIFIED };
static int sample_choice(uint32_t instance, uint32_t first, uint32_t count, uint32_t pose)
{
    const uint32_t animator = current_animator;
    if (!animator || !owns_context() || ld32(animator + PN_AN_INSTANCE) != instance || ld32(animator + PN_AN_POSE) != pose)
        return NOW;
    if (first || !count || count > PN_MAX_BONES || count > ld32(pose)) return NOW;
    const uint32_t modifier = ld32(animator + PN_AN_MODIFIER);
    if ((modifier && !(ld8(modifier + 7u) & 0x80u)) || ld8(animator + PN_AN_OVERRIDES)) return NOW_MODIFIED;
    return bindings_plain(instance) ? DEFER : NOW;
}

/* ----------------------------------------------------------------- hooks */
static void sample_hook(void)
{
    const uint32_t E = g_esp;
    const uint32_t instance = ld32(E + 4u), first = ld32(E + 8u), count = ld32(E + 12u), pose = ld32(E + 16u);
    if (!pose) { next_sample(); return; }
    settle();
    stats_line();
    st.poses++;
    st.bones += count;
    const int choice = pose_original() ? NOW : sample_choice(instance, first, count, pose);
    int i = record_find(pose);
    if (i < 0) i = record_add(pose, instance);
    if (i >= 0) {
        if (records[i].pending && (first || count < records[i].count)) change_record(i);
        record_close(i);                                    /* this sample replaces every bone of the last one */
        if (records[i].instance != instance) {
            unlink_instance(i);
            link_instance(i, instance);
        }
        records[i].open = 1;
        records[i].read = READ_NONE;
    }
    if (choice != DEFER || i < 0) {
        st.at_once++;
        st.at_once_modified += choice == NOW_MODIFIED;
        st.bones_now += count;
        sampler_enter();
        next_sample();
        sampler_leave();
        return;
    }
    st32(E + 12u, 0);                                       /* the callee's own argument slot */
    sampler_enter();
    next_sample();
    sampler_leave();
    i = record_find(pose);
    if (i < 0) return;                                      /* freed at a hand-over */
    pose_record *r = &records[i];
    r->count = count;
    r->thread = void_thread_id();
    r->cw = g_fpu_cw;
    r->round_mask = g_fp_round_mask;
    r->store_mask = g_fp_store_mask;
    r->sampled = 0;
    memset(r->done, 0, sizeof r->done);
    r->pending = 1;
    ++pending_count;
    if (pose_poison()) {
        const uint32_t entries = ld32(pose + 4u);
        for (uint32_t k = 0; k < count; ++k)
            for (uint32_t w = 8u; w < 0x4Cu; w += 4u) st32(entries + 0x50u * k + w, w == 8u ? 7u : 0x7FC0DEADu);
    }
}

/* the filter's request in this call: 1, with the bones its matrix depends on marked in need[0..bone]; else 0 */
static int filter_chain(uint32_t E, uint8_t need[PN_MASK_BONES])
{
    const uint32_t filter = current_filter;
    if (!filter || !owns_context()) return 0;
    const uint32_t skeleton = ld32(E + 4u), count = ld32(E + 12u), pose = ld32(E + 16u), world = ld32(E + 24u);
    const uint32_t animator = ld32(filter + PN_FI_ANIMATOR), bone = ld32(filter + PN_FI_BONE);
    if (ld32(E + 8u) || count != bone + 1u || !count || count > PN_MASK_BONES || world != ld32(filter + PN_FI_WORLD) ||
        !animator || pose != ld32(animator + PN_AN_POSE) || ld32(E + 20u) != animator + PN_AN_OFFSET)
        return 0;
    if (!skeleton || !pose || !world || ld32(skeleton + 4u) < count || ld32(pose) < count || ld32(world) < count) return 0;
    const uint32_t bones = ld32(skeleton + 8u);
    memset(need, 0, count);
    for (uint32_t k = bone;;) {
        need[k] = 1;
        const uint32_t parent = ld32(bones + 0x9Cu * k + 4u);
        if (parent == 0xFFFFFFFFu) break;
        if (parent >= k) return 0;                          /* not parents first: the whole range */
        k = parent;
    }
    /* short gaps: a call costs more than the bones, if their parents are there */
    for (uint32_t k = 0; k < count;) {
        if (need[k]) { ++k; continue; }
        uint32_t end = k;
        while (!need[end]) ++end;                           /* need[bone] is set */
        if (k && end - k <= PN_BRIDGE) {
            uint32_t g = k;
            while (g < end) {
                const uint32_t parent = ld32(bones + 0x9Cu * g + 4u);
                if (parent >= g || !need[parent]) break;
                need[g++] = 1;
            }
            if (g < end) while (g > k) need[--g] = 0;
        }
        k = end;
    }
    return 1;
}

static void build_hook(void)
{
    const uint32_t E = g_esp, pose = ld32(E + 16u);
    uint8_t need[PN_MASK_BONES];
    if (!current_filter || !filter_chain(E, need)) {
        pose_read(pose);
        next_build();
        return;
    }
    settle();
    const uint32_t count = ld32(E + 12u);
    const int whole = filter_original();
    int i = record_find(pose);
    if (i >= 0 && records[i].read == READ_NONE) records[i].read = READ_FILTER;
    st.filters++;
    if (whole) {
        if (i >= 0 && records[i].pending) st.bones_filter += sample_missing(i, 0, records[i].count);
        st.built += count;
        next_build();
        return;
    }
    uint32_t arguments[7];                                  /* the return slot and the six arguments */
    memcpy(arguments, GPTR(E), sizeof arguments);
    for (int build = 0; build < 2; ++build)                 /* first all samples, then the matrices */
        for (uint32_t k = 0; k < count;) {
            if (!need[k]) { ++k; continue; }
            uint32_t n = 1;
            while (k + n < count && need[k + n]) ++n;
            if (!build) {
                settle();
                i = record_find(pose);
                if (i >= 0 && records[i].pending) st.bones_filter += sample_missing(i, k, k + n);
            } else {
                arguments[2] = k;
                arguments[3] = n;
                g_esp = E - sizeof arguments;
                memcpy(GPTR(g_esp), arguments, sizeof arguments);
                next_build();
                st.built += n;
                st.skipped -= n;
            }
            k += n;
        }
    st.skipped += count;
    g_esp = E + 0x1Cu;                                      /* ret 0x18 */
}

/* GrannyGetLocalPoseTransform(pose, bone) */
static void_fn next_transform;
static void transform_hook(void)
{
    pose_read(ld32(g_esp + 4u));
    next_transform();
}

/* GrannyFreeLocalPose(pose) */
static void_fn next_free_pose;
static void free_pose_hook(void)
{
    settle();
    const int i = record_find(ld32(g_esp + 4u));
    if (i >= 0) record_drop(i);
    next_free_pose();
}

/* GrannyFreeModelInstance(instance): the pose outlives it */
static void_fn next_free_instance;
static void free_instance_hook(void)
{
    instance_changes(ld32(g_esp + 4u));
    next_free_instance();
}

/* GrannyFreeFile(file): skeletons, animations */
static void_fn next_free_file;
static void free_file_hook(void)
{
    everything_changes();
    next_free_file();
}

/* GrannySetTrackGroupTarget(builder, track group, instance): a binding follows at GrannyEndControlledAnimation */
static void_fn next_target;
static void target_hook(void)
{
    instance_changes(ld32(g_esp + 12u));
    next_target();
}

/* GrannySetModelClock(instance, clock) */
static void_fn next_clock;
static void clock_hook(void)
{
    const uint32_t instance = ld32(g_esp + 4u), animator = current_animator;
    settle();
    if (animator && owns_context() && ld32(animator + PN_AN_INSTANCE) == instance) {
        const int i = record_find(ld32(animator + PN_AN_POSE));
        if (i >= 0 && records[i].instance == instance && records[i].count <= ld32(animator + PN_AN_BONES))
            record_close(i);                                /* 0x00893868 samples all its bones next */
    }
    instance_changes(instance);
    next_clock();
}

/* the functions that write a control, all with the control as the first argument */
#define CONTROL_HOOKS(X) \
    X(0x500482A0u, SetControlEaseIn) X(0x500482C0u, SetControlEaseInCurve) X(0x500482F0u, SetControlEaseOut) \
    X(0x50048310u, SetControlEaseOutCurve) X(0x50048370u, EaseControlIn) X(0x50048390u, EaseControlOut) \
    X(0x500481F0u, SetControlSpeed) X(0x50048350u, SetControlRawLocalClock) X(0x50048170u, SetControlLoopCount) \
    X(0x50048240u, SetControlActive) X(0x50048400u, SetControlForceClampedLooping) X(0x50048060u, CompleteControlAt) \
    X(0x50048050u, FreeControlOnceUnused) X(0x50048040u, FreeControl)
#define X(va, name) \
    static void_fn next_##name; \
    static void name##_hook(void) { control_changes(ld32(g_esp + 4u)); next_##name(); }
CONTROL_HOOKS(X)
#undef X

/* after the inits of granny_native.c and worldpose_native.c, whose hooks these call on */
void void_pose_native_init(void)
{
    static const struct { uint32_t va; void_fn *next, fn; } hooks[] = {
        {PN_SAMPLE, &next_sample, sample_hook},
        {PN_BUILD, &next_build, build_hook},
        {PN_RECALC, &next_recalc, recalc_hook},
        {PN_FILTER, &next_filter, filter_hook},
        {0x500497F0u, &next_transform, transform_hook},
        {0x500497B0u, &next_free_pose, free_pose_hook},
        {0x50046EB0u, &next_free_instance, free_instance_hook},
        {0x50048F30u, &next_free_file, free_file_hook},
        {0x50048500u, &next_target, target_hook},
        {0x50046EE0u, &next_clock, clock_hook},
#define X(va, name) {va, &next_##name, name##_hook},
        CONTROL_HOOKS(X)
#undef X
    };
    const int n = (int)(sizeof hooks / sizeof *hooks);
    for (int k = 0; k < n; ++k)
        if (!(*hooks[k].next = void_dispatch_find(hooks[k].va))) {
            void_log("[pose-lazy] off: no function at %08X", hooks[k].va);
            return;
        }
    for (int k = 0; k < n; ++k) void_dispatch_add(hooks[k].va, hooks[k].fn);
}
