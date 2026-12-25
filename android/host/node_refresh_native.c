/* The four part lists of a scene node, brought up to date once a frame (0x00A39500, called from the traversal in
 * cull_native.c), natively: 25 % of the game thread on the adventure map of 1.6, 13 % in 3.1, 10 % in 2.1 with what
 * it calls (Cortex-A53, build c1, 2026-12-24).
 *
 *   thiscall lists (frame, root, home): lists +0 the frame they were last seen in, vectors of parts at +0x10
 *   (0x00A3B780), +0x1C (0x00A3B840), +4 (0x00A3B900) and +0x28 (0x00A3B5E0). Each part is asked whether what it
 *   hangs on has changed (0x00A38EE0, 0x00A38D90, 0x00A39040, 0x00B263B0); null and dead parts leave the list.
 *
 * What a part hangs on are sources (NGScene's pointer to a computed value): slot 0x1C "are you out of date?", +0x0C
 * the frame of the last answer, +0x10 a version, slot 0x20 "compute". A link is a source and the version last seen.
 * Almost always nothing has changed: thousands of objects are read to find that out, and that is what is written
 * here. For the rare turns of a part the original of its function runs from its beginning. It may, because nothing but
 * its first question has been asked until then, and a source already asked answers from its stamp.
 * The functions behind slot 0x1C are known by their code (nr_kind); one that is not is called.
 * tests/test_node_refresh.py compares guest memory and calls with the production bodies of the three editions. */
#include "host.h"
#include <stdio.h>
#include <string.h>
#include "native_mode.h"
#include "trail.h"
#include "node_refresh_native.h"

extern void sub_00A38EE0(void);   /* a part of the list at +0x10: thiscall (root, home), RET 8; AL: it stays */
extern void sub_00A38D90(void);   /* +0x1C: the same */
extern void sub_00A39040(void);   /* +4: the same */
extern void sub_00B263B0(void);   /* +0x28: thiscall (root), RET 4; AL: it stays */
extern void sub_00A3B450(void);   /* the octree node of a sphere: thiscall root (sphere, radius), RET 8; EAX */
extern void sub_00A3B6F0(void);   /* the same for the box of a source: thiscall root (source, sphere it fills), RET 8; EAX */
extern void sub_00A38B30(void);   /* a part moves to a node: EAX node, EBX part (home, flag), RET 8 */
extern void sub_00A39EF0(void);   /* vector of references, more elements: thiscall (end, count), RET 8 */
extern void sub_008C6150(void);   /* the last weak reference is gone: ECX */

#define NR_STAMP         0x00F482ACu  /* the scene's frame counter */
#define NR_FROZEN        0x00F7A330u  /* byte: parts do not count their quiet frames */
#define NR_TURN          0x0102683Cu  /* every 128th effect looks for its node again */
#define NR_UNPLACED      0x60AD78ECu  /* a part's sphere that was never set */
#ifdef HOMM5_LEGACY_UI
#define NR_MATERIAL_SHOWS 0x64u       /* material slot: drawn although its sphere is outside */
#else
#define NR_MATERIAL_SHOWS 0x68u
#endif

/* ---- guest memory ---- */
typedef uint8_t *object;
static inline object at(uint32_t va) { return (object)GPTR(va); }
static inline uint8_t r8(const uint8_t *p, uint32_t o) { return p[o]; }
static inline uint32_t r32(const uint8_t *p, uint32_t o) { uint32_t v; memcpy(&v, p + o, 4); return v; }
static inline void w32(object p, uint32_t o, uint32_t v) { memcpy(p + o, &v, 4); }
static inline uint32_t ld32(uint32_t va) { return r32(at(va), 0); }
static inline void st32(uint32_t va, uint32_t v) { w32(at(va), 0, v); }
static inline int nr_dead(uint32_t part) { return !part || r8(at(part), 7) & 0x80u; }

/* ---- guest calls: arguments at sp, the return slot below them ---- */
typedef void_node_refresh_state nr;
static uint32_t nr_call(nr *n, void (*fn)(void), uint32_t self, uint32_t sp)
{
    ++n->calls;
    st32(sp - 4u, RECOMP_RETADDR);
    g_ecx = self;
    g_esp = sp - 4u;
    fn();
    return g_eax;
}
static uint32_t nr_method(nr *n, uint32_t self, uint32_t slot) { return nr_call(n, void_resolve(ld32(ld32(self) + slot)), self, n->sp); }
static void nr_release(nr *n, uint32_t part)
{
    const uint32_t count = r32(at(part), 8) - 1u;
    w32(at(part), 8, count);
    if (!count) nr_call(n, sub_008C6150, part, n->sp);
}

/* ---- slot 0x1C, "are you out of date?", by its code ---- */
enum { NR_GUEST = 1, NR_NO, NR_YES, NR_BYTE, NR_LINK, NR_LINKS, NR_LINKS3, NR_BOX, NR_OPTIONAL, NR_SPHERE };
typedef struct nr_rule { uint32_t target, kind, a, b; } nr_rule;
static nr_rule nr_rules[256];

/* Hex digits as they stand in the image, ".." for any byte, "ss" four times for the address of the frame counter. */
static int nr_code(const uint8_t *code, const char *form)
{
    for (; *form; form += 2, ++code) {
        if (form[0] == '.') continue;
        if (form[0] == 's') {
            if (r32(code, 0) != NR_STAMP) return 0;
            form += 6; code += 3;
            continue;
        }
        const int high = form[0] <= '9' ? form[0] - '0' : form[0] - 'A' + 10, low = form[1] <= '9' ? form[1] - '0' : form[1] - 'A' + 10;
        if (*code != (high << 4 | low)) return 0;
    }
    return 1;
}
#define NR_ASK(reg_vt, reg_this) reg_vt reg_this "FF521C" "84C0"
/* 0x00578A90 and 0x009DBB30 (with 0x00465A80 behind it): ask a link */
static const char nr_link_form[] = "568BF1578B3E8B470C3B05ssssssss741F8B178BCFFF521C84C0740B8B07834710018BCFFF50208B0Dssssssss894F0C"
    "8B168B4A10394E045F894E040F95C05EC3";
static const char nr_short_form[] = "568BF18B0E8B410C3B05ssssssss7405E8........8B0E8B4910394E04894E040F95C05EC3";
static const char nr_ask_form[] = "568BF18B06FF501C84C074158B16834610018BCEFF5220A1ssssssss89460C5EC38B0Dssssssss894E0C5EC3";
static int nr_asks_link(uint32_t target)
{
    const uint8_t *code = at(target);
    return nr_code(code, nr_link_form) || (nr_code(code, nr_short_form) && nr_code(at(target + 21u + r32(code, 17)), nr_ask_form));
}
static __attribute__((noinline)) void nr_kind(nr_rule *rule, uint32_t target)
{
    const uint8_t *c = at(target);
    nr_rule r = {target, NR_GUEST, 0, 0};
    if (nr_code(c, "32C0C3")) r.kind = NR_NO;
    else if (nr_code(c, "B001C3")) r.kind = NR_YES;
    else if (nr_code(c, "8A81........C3")) { r.kind = NR_BYTE; r.a = r32(c, 2); }
    else if (nr_code(c, "83C1..E9") && c[2] < 0x80u && nr_asks_link(target + 8u + r32(c, 4))) { r.kind = NR_LINK; r.a = c[2]; }
    else if (nr_code(c, "81C1........E9") && nr_asks_link(target + 11u + r32(c, 7))) { r.kind = NR_LINK; r.a = r32(c, 2); }
    /* 0x00BD0350: the link at +0x30, in line */
    else if (nr_code(c, "568BF1578B7E308B470C3B05ssssssss741F8B178BCFFF521C84C0740B8B07834710018BCFFF50208B0Dssssssss894F0C"
        "8B56308B4A10394E345F894E340F95C05EC3")) { r.kind = NR_LINK; r.a = 0x30; }
    /* 0x00B79D80: two links */
    else if (nr_code(c, "53568BF18D8E........E8........8D8E........8AD8E8........5E0BD88AC35BC3") &&
        nr_asks_link(target + 15u + r32(c, 11)) && nr_asks_link(target + 28u + r32(c, 24))) { r.kind = NR_LINKS; r.a = r32(c, 6); r.b = r32(c, 17); }
    /* 0x00B106C0: +0x34 in line, +0x2C, +0x24. In 1.6 and 2.1 the first two are in line, from +0x24 up. */
    else if (nr_code(c, "5153568BF1578B7E348B470C3B05ssssssss741F8B178BCFFF521C84C0740B8B07834710018BCFFF50208B0Dssssssss894F0C"
        "8B56348B42103946388D4E2C0F95C3894638E8........8D4E248944240CE8........8B4C240C5F5E0BC80BCB8AC15B59C3") &&
        nr_asks_link(target + 0x4Au + r32(c, 0x46)) && nr_asks_link(target + 0x56u + r32(c, 0x52))) { r.kind = NR_LINKS3; r.a = 0x34; r.b = 0x24; }
    else if (nr_code(c, "5153568BF1578B7E248B470C3B05ssssssssBB01000000741E8B178BCFFF521C84C0740A8B07015F108BCFFF50208B0Dssssssss894F0C"
        "8B56248B42103946288946288B7E2C8B470C0F9544240F3B05ssssssss741E8B178BCFFF521C84C0740A8B07015F108BCFFF50208B0Dssssssss894F0C"
        "8B562C8B42103946308D4E340F95C3894630E8........5F5E0BC30B4424075B59C3") && nr_asks_link(target + 0x8Bu + r32(c, 0x87))) {
        r.kind = NR_LINKS3; r.a = 0x24; r.b = 0x34;
    }
    /* 0x00B16200: a box computed from the source at +0xA0 unless the byte at +0xA8 says that it is fixed */
    else if (nr_code(c, "83EC40538BD980BBA800000000740732C05B83C440C3568BB3A00000008B460C3B05ssssssss741F8B168BCEFF521C84C0740B8B0683461001"
        "8BCEFF50208B0Dssssssss894E0C8B93A00000008B42103983A40000008983A40000000F95C184C975085E32C05B83C440C3")) r.kind = NR_BOX;
    /* 0x00A44CB0: a sphere from the source at +0x4C, which may be missing; 0x009DBED0: always there */
    else if (nr_code(c, "558BEC83E4F881ECA4000000538BD98B434C85C056570F84........F64007800F85........8BF08B460C3B05ssssssss741F8B168BCEFF521C"
        "84C0740B8B06834610018BCEFF50208B0Dssssssss894E0C8B534C8B42103943508943500F95C184C90F84........")) r.kind = NR_OPTIONAL;
    else if (nr_code(c, "83EC60538BD9568B734C8B460C3B05ssssssss741F8B168BCEFF521C84C0740B8B06834610018BCEFF50208B0Dssssssss894E0C"
        "8B534C8B42103943508943500F95C184C9745F")) r.kind = NR_SPHERE;
    *rule = r;
}

static int nr_link(nr *n, uint32_t link);
static void nr_source(nr *n, uint32_t source);
/* The part of a computed value in front of its arithmetic: the source has not changed, "no"; it has, the original
 * asks it again (it answers from its stamp) and goes on. */
static int nr_computed(nr *n, uint32_t self, uint32_t link)
{
    nr_source(n, ld32(link));
    if (r32(at(link), 4) == r32(at(ld32(link)), 0x10)) return 0;
    return (uint8_t)nr_method(n, self, 0x1Cu) != 0;
}
static int nr_outdated(nr *n, uint32_t self)
{
    const uint32_t target = ld32(ld32(self) + 0x1Cu);
    nr_rule *const rule = &nr_rules[(target >> 4 ^ target >> 12) & 255u];
    if (__builtin_expect(rule->target != target, 0)) nr_kind(rule, target);
    const uint32_t a = rule->a, b = rule->b;
    switch (rule->kind) {
    case NR_NO: return 0;
    case NR_YES: return 1;
    case NR_BYTE: trail_step(n->trail, self + a); return r8(at(self + a), 0) != 0;
    case NR_LINK: trail_step(n->trail, self + a); return nr_link(n, self + a);
    case NR_LINKS: {
        trail_step(n->trail, self + b);
        const int first = nr_link(n, self + a);
        return nr_link(n, self + b) | first;
    }
    case NR_LINKS3: {
        trail_step(n->trail, self + 0x24u);
        const int first = nr_link(n, self + a), second = nr_link(n, self + 0x2Cu);
        return nr_link(n, self + b) | second | first;
    }
    case NR_BOX:
        trail_step(n->trail, self + 0xA0u);
        return r8(at(self), 0xA8) ? 0 : nr_computed(n, self, self + 0xA0u);
    case NR_OPTIONAL:
        trail_step(n->trail, self + 0x4Cu);
        return nr_dead(r32(at(self), 0x4C)) ? 0 : nr_computed(n, self, self + 0x4Cu);
    case NR_SPHERE:
        trail_step(n->trail, self + 0x4Cu);
        return nr_computed(n, self, self + 0x4Cu);
    default: return (uint8_t)nr_method(n, self, 0x1Cu) != 0;
    }
}
/* A source answers once a frame. */
static void nr_source(nr *n, uint32_t source)
{
    const object s = at(source);
    trail_step(n->trail, source);
    if (r32(s, 0xC) == ld32(NR_STAMP)) return;
    if (nr_outdated(n, source)) {
        w32(s, 0x10, r32(s, 0x10) + 1u);
        nr_method(n, source, 0x20u);
    }
    w32(s, 0xC, ld32(NR_STAMP));
}
/* 0x00578A90 */
static int nr_link(nr *n, uint32_t link)
{
    const object l = at(link);
    nr_source(n, r32(l, 0));
    const uint32_t version = r32(at(r32(l, 0)), 0x10);
    const int changed = r32(l, 4) != version;
    if (changed) w32(l, 4, version);
    return changed;
}

/* ---- the parts ---- */
/* 0x00479300 for a part whose thing (+0x1C) is there; 0: the original has to look */
static int nr_has_thing(nr *n, uint32_t part)
{
    const object p = at(part);
    nr_source(n, r32(p, 0x1C));
    const uint8_t *source = at(r32(p, 0x1C));
    const uint32_t thing = r32(source, 0x14);
    if (!thing) return 0;
    trail_step(n->trail, thing);
    if (r8(at(thing), 7) & 0x80u) return 0;
    w32(p, 0x20, r32(source, 0x10));
    return 1;
}
static int nr_whole(nr *n, void (*fn)(void), uint32_t part)
{
    const uint32_t sp = n->sp - 8u;
    st32(sp, n->root); st32(sp + 4u, n->home);
    return (uint8_t)nr_call(n, fn, part, sp) != 0;
}
/* A timer that may be missing (+link), its time and version seen last at +time and +version:
 * 0 stands still, 1 runs, 2 runs and was changed. */
static uint32_t nr_timer(nr *n, uint32_t part, uint32_t link, uint32_t version, uint32_t time)
{
    const object p = at(part);
    const uint32_t timer = r32(p, link);
    if (!timer) return 0;
    trail_step(n->trail, timer);
    const uint8_t *t = at(timer);
    if (r8(t, 7) & 0x80u) return 0;
    const uint32_t now = r32(t, 0xC), count = r32(t, 0x10), state = r32(p, time) != now ? 1u + (count != r32(p, version)) : 0;
    w32(p, version, count);
    w32(p, time, now);
    return state;
}
/* 0x00A38B30: into a node's lists, among the moving parts (1) or the resting ones */
static void nr_move(nr *n, uint32_t part, uint32_t node, uint32_t moving)
{
    const uint32_t sp = n->sp - 8u, saved = g_ebx;
    st32(sp, n->home); st32(sp + 4u, moving);
    g_eax = node;
    g_ebx = part;
    nr_call(n, sub_00A38B30, n->root, sp);
    g_ebx = saved;
}
/* The end of 0x00A38EE0 and 0x00A39040: the part is among the moving (1) or the resting ones and changes sides. */
static int nr_sides(nr *n, uint32_t part, uint32_t state)
{
    const object p = at(part);
    uint32_t wanted = 1;
    if (!state) wanted = r32(p, 0xC8) != 0;
    else if (state == 1u) {
        if (!r8(at(NR_FROZEN), 0)) w32(p, 0xC4, r32(p, 0xC4) + 1u);
        if ((int32_t)r32(p, 0xC4) > 3) wanted = r8(p, 0x9C) & 1u;
    } else w32(p, 0xC4, 0);
    if (nr_link(n, part + 0xCCu)) w32(p, 0xC8, 2u);
    if (r32(p, 0xC8) == wanted) return 1;
    const uint32_t sphere = r32(p, 0xCC) + 0x14u, sp = n->sp - 8u;
    w32(p, 0xC8, wanted);
    st32(sp, sphere); st32(sp + 4u, ld32(sphere + 0xCu));
    const uint32_t node = nr_call(n, sub_00A3B450, n->root, sp);
    nr_move(n, part, node, r32(p, 0xC8) == 1u);
    return 1;
}
static int nr_first(nr *n, uint32_t part)           /* 0x00A38EE0 */
{
    if (!nr_has_thing(n, part)) return nr_whole(n, sub_00A38EE0, part);
    return nr_sides(n, part, nr_timer(n, part, 0xD4u, 0xD8u, 0xDCu));
}
static int nr_second(nr *n, uint32_t part)          /* 0x00A38D90 */
{
    const object p = at(part);
    if (!nr_has_thing(n, part) || r32(p, 0xD8) == NR_UNPLACED) return nr_whole(n, sub_00A38D90, part);
    trail_step(n->trail, part + 0xE8u);
    uint32_t moving = 1;
    if (nr_link(n, part + 0xE8u)) w32(p, 0xC4, 0);
    else {
        const uint32_t quiet = r32(p, 0xC4) + !r8(at(NR_FROZEN), 0);
        w32(p, 0xC4, quiet);
        if (quiet != 3u || r8(p, 0x9C) & 1u) return 1;
        moving = 0;
    }
    const uint32_t sp = n->sp - 8u;
    st32(sp, r32(p, 0xE8)); st32(sp + 4u, part + 0xCCu);
    uint32_t node = nr_call(n, sub_00A3B6F0, n->root, sp);
    if ((uint8_t)nr_method(n, r32(p, 0x98), NR_MATERIAL_SHOWS)) node = n->root;
    nr_move(n, part, node, moving);
    return 1;
}
static int nr_third(nr *n, uint32_t part)           /* 0x00A39040 */
{
    uint32_t state = nr_timer(n, part, 0xDCu, 0xE0u, 0xE4u);
    if (r32(at(part), 0xD4) && nr_link(n, part + 0xD4u)) state = 2u;
    return nr_sides(n, part, state);
}
static int nr_fourth(nr *n, uint32_t part)          /* 0x00B263B0 */
{
    const object p = at(part);
    nr_source(n, r32(p, 0x30));
    const uint32_t turn = ld32(NR_TURN) + 1u;
    if (r32(p, 0x34) != r32(at(r32(p, 0x30)), 0x10) || !(turn & 0x7Fu)) {
        const uint32_t sp = n->sp - 4u;
        st32(sp, n->root);
        return (uint8_t)nr_call(n, sub_00B263B0, part, sp) != 0;
    }
    st32(NR_TURN, turn);
    nr_source(n, r32(p, 0x28));
    const uint32_t source = r32(p, 0x28), thing = r32(at(source), 0x14);
    w32(p, 0x2C, r32(at(source), 0x10));
    if (nr_dead(thing)) nr_method(n, source, 0x20u);
    return r8(at(r32(at(source), 0x14)), 0xC) == 0;
}

/* 0x00A3B780, 0x00A3B840, 0x00A3B900, 0x00A3B5E0 */
static inline __attribute__((always_inline)) void nr_list(nr *n, uint32_t vector, int (*update)(nr *, uint32_t), uint32_t line)
{
    const object v = at(vector);
    int32_t count = (int32_t)(r32(v, 4) - r32(v, 0)) >> 2;
    for (int32_t i = 0; i < count;) {
        const uint32_t slot = r32(v, 0) + (uint32_t)i * 4u, part = ld32(slot);
        int stays = 0;
        ++n->edges;
        if (part) {
            trail_step(n->trail, part);
            if (!(r8(at(part), 7) & 0x80u)) {
                if (line) trail_step(n->trail, part + line);
                stays = update(n, part);
            }
        }
        if (stays) { ++i; continue; }
        const uint32_t begin = r32(v, 0), last = ld32(begin + (uint32_t)count * 4u - 4u), gone = ld32(begin + (uint32_t)i * 4u);
        st32(begin + (uint32_t)i * 4u, last);
        if (last) w32(at(last), 8, r32(at(last), 8) + 1u);
        if (gone) nr_release(n, gone);
        --count;
    }
    const uint32_t end = r32(v, 4), size = (uint32_t)((int32_t)(end - r32(v, 0)) >> 2);
    if ((uint32_t)count == size) return;
    if (count > (int32_t)size) {
        const uint32_t sp = n->sp - 8u;
        st32(sp, end); st32(sp + 4u, (uint32_t)count - size);
        nr_call(n, sub_00A39EF0, vector, sp);
        return;
    }
    const uint32_t first = r32(v, 0) + (uint32_t)count * 4u;
    for (uint32_t slot = first; slot != end; slot += 4u) {
        const uint32_t gone = ld32(slot);
        if (gone) nr_release(n, gone);
    }
    w32(v, 4, first);
}

void void_node_refresh(void_node_refresh_state *n, uint32_t lists, uint32_t frame)
{
    if (ld32(lists) == frame) return;
    st32(lists, frame);
    trail_mark(n->trail, lists);
    trail_step(n->trail, lists);
    nr_list(n, lists + 0x10u, nr_first, 0xCCu);
    nr_list(n, lists + 0x1Cu, nr_second, 0xC4u);
    nr_list(n, lists + 4u, nr_third, 0xCCu);
    nr_list(n, lists + 0x28u, nr_fourth, 0);
}

/* <data>/node-refresh-original = 1 runs the lifted bodies (A/B and rollback). */
int void_node_refresh_on = -1;
int void_node_refresh_native(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    if (void_node_refresh_on < 0) void_node_refresh_on = !void_native_mode_get(&cache, "node-refresh-original", "[node-refresh] original=%d (cached for this process)");
    return void_node_refresh_on;
}

/* The order of the last frame, for each of the scenes that take turns (the world, a window's). */
struct void_trail *void_node_refresh_trail(uint32_t home, uint32_t frame)
{
    static struct { uint32_t home, frame, used; void_trail trail; } trails[3];
    static uint32_t clock;
    if (!void_trail_on) return NULL;
    uint32_t oldest = 0;
    for (uint32_t i = 0; i < 3u; ++i) {
        if (trails[i].home == home) { oldest = i; break; }
        if (trails[i].used < trails[oldest].used) oldest = i;
    }
    void_trail *const t = &trails[oldest].trail;
    if (trails[oldest].home != home) { trails[oldest].home = home; t->at = t->marks = 0; trails[oldest].frame = ~frame; }
    if (trails[oldest].frame != frame) { trails[oldest].frame = frame; trail_begin(t); }
    trails[oldest].used = ++clock;
    return t;
}

/* ---- trail.h ---- */
int void_trail_on = 1, void_trail_mode = -1;

/* The trial: legs with and without the trails by turns. The first frames of a leg do not count: the notes are old,
 * the caches the other leg's. The middle of each side's times decides; a frame another thread broke into does not.
 * A sample is a displayed frame with all its traversals: the engine draws several scenes a frame, a large one and one
 * of a few nodes by turns, and its stamp (0x00F482AC) advances with each of them.
 * Only frames of one scene are compared: a menu that gives way to the map in the middle of a trial would show the
 * map's time against the menu's. Another scene is a third more or fewer nodes; a trial it cuts short decides nothing. */
enum { TRIAL_LEGS = 8, TRIAL_LEG = 7, TRIAL_SKIP = 2, TRIAL_SIDE = TRIAL_LEGS / 2 * (TRIAL_LEG - TRIAL_SKIP), TRIAL_LEAST = TRIAL_SIDE * 3 / 5,
       TRIAL_AGAIN = 3000, TRIAL_SOON = 60, TRIAL_MOVED = 30 };
static int trail_other_scene(uint32_t a, uint32_t b) { return a > b + b / 2u + 8u || b > a + a / 2u + 8u; }
static uint32_t trail_middle(uint32_t *v, uint32_t n)
{
    for (uint32_t i = 1; i < n; ++i) {
        const uint32_t x = v[i];
        uint32_t k = i;
        for (; k && v[k - 1] > x; --k) v[k] = v[k - 1];
        v[k] = x;
    }
    return v[n / 2];
}
static uint32_t trail_sum, trail_found;
void void_trail_time(uint32_t ticks, uint32_t nodes) { trail_sum += ticks; trail_found += nodes; }
void void_trail_frame(void)
{
    static uint32_t at, times[2][TRIAL_SIDE], count[2], wait = TRIAL_SOON, scene, moved;
    static int verdict = 1, told = -1;
    if (void_trail_mode < 0) {
        static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
        void_trail_mode = void_native_mode_get(&cache, "trail-original", "[trail] original=%d (cached for this process)") ? 0 : 2;
    }
    if (void_trail_mode < 2) { void_trail_on = void_trail_mode; return; }
    const uint32_t took = trail_sum, seen = trail_found;
    trail_sum = trail_found = 0;
    if (!took) return;                              /* no scene in this frame */
    if (wait) {
        moved = trail_other_scene(seen, scene) ? moved + 1u : 0;
        wait = moved < TRIAL_MOVED ? wait - 1u : 0;
        void_trail_on = verdict;
        return;
    }
    if (!at) { scene = seen; moved = 0; }
    const uint32_t leg = at / TRIAL_LEG, on = !(leg & 1u);
    if (at % TRIAL_LEG >= TRIAL_SKIP && !trail_other_scene(seen, scene)) times[on][count[on]++] = took;
    if (++at < TRIAL_LEGS * TRIAL_LEG) { void_trail_on = !(at / TRIAL_LEG & 1u); return; }
    if (count[0] >= TRIAL_LEAST && count[1] >= TRIAL_LEAST) {
        const uint32_t with = trail_middle(times[1], count[1]), without = trail_middle(times[0], count[0]);
        verdict = with < without;
        if (told != verdict) void_log("[trail] %s: a traversal takes %u with, %u without (ticks a frame, %u nodes)", verdict ? "on" : "off", with, without, scene);
        told = verdict;
        wait = TRIAL_AGAIN;
    } else wait = TRIAL_SOON;
    void_trail_on = verdict;
    at = count[0] = count[1] = 0;
}
