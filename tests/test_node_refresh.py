"""android/host/node_refresh_native.c (all three editions): a node's four part lists against the production bodies.

The reference is what tools/build_android.py compiles for 0x00A39500 with the four functions of the parts, and the
functions behind slot 0x1C that the native code knows by their bytes. Outside stand logged stubs: object release, the
octree's search and insertion, a part's rebuild, the computations behind slot 0x20.

A case is a random web of sources (every known kind and unknown ones), timers, and parts in four lists, some of them
null, dead or out of references. One to four frames run on it, with changes between them: first the production bodies,
then from the same memory the native code. All of the guest memory they leave, the counters of the image, the log of the
outside calls, ESP, the callee-saved registers and the x87 stack must be equal (not the place of its window, which a handed-over result moves).

    probe.exe cases=N [first=K] [verbose]
"""
import concurrent.futures
import importlib.util
from pathlib import Path
import re
import struct
import subprocess
import time
import unittest

from test_mmx_packed import command, environment
from test_static_tls import ROOT

# a second copy of the traversal's harness, with other roots and stubs
_spec = importlib.util.spec_from_file_location("node_refresh_harness", ROOT / "tests/test_cull_native.py")
base = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(base)
import cull_address_map

SOURCE = ROOT / "android/host/node_refresh_native.c"
RELATIVE = "android/host/node_refresh_native.c"
EDITIONS = ("toe", "vanilla", "hof")
STAMP = {"toe": 0x00F482AC, "vanilla": 0x00F34190, "hof": 0x00EF9080}
LISTS = {"toe": 0x00A39500, "vanilla": 0x007DB830, "hof": 0x00477C30}
# the kinds of nr_kind by their place among its forms, for the images
FORMS = ("no", "yes", "byte", "near", "far", "inline", "links", "links3", "links3-legacy", "box", "optional", "sphere")
STUBS = {"DEAD": "008C6150", "CLEAR": "00C6A470", "MOVE": "00A38B30", "PLACE": "00A3B450", "PLACE_BOX": "00A3B6F0", "JOIN": "00AA6680",
         "LEAVE": "00B26500", "MEASURE": "00BA3B50", "BOX": "00B15DC0", "GROW": "00871660"}
DATA = {"STAMP": "00F482AC", "FROZEN": "00F7A330", "TURN": "0102683C"}


def forms():
    """nr_kind's forms and the three behind its links: name -> hex digits."""
    text = SOURCE.read_text(encoding="utf-8")
    out = {m[1]: "".join(re.findall(r'"([^"]*)"', m[2])) for m in re.finditer(r'static const char (\w+)\[\] = ((?:"[^"]*"\s*)+);', text)}
    rows = ["".join(re.findall(r'"([^"]*)"', m[1])) for m in re.finditer(r'nr_code\(c, ((?:"[^"]*"\s*)+)\)', text)]
    assert len(rows) == len(FORMS), len(rows)
    out.update(zip(FORMS, rows))
    return out


def pattern(form, stamp):
    out, i = b"", 0
    while i < len(form):
        if form[i] == ".":
            out, i = out + b".", i + 2
        elif form[i] == "s":
            out, i = out + re.escape(struct.pack("<I", stamp)), i + 8
        else:
            out, i = out + re.escape(bytes([int(form[i:i + 2], 16)])), i + 2
    return re.compile(out, re.S)


_found = {}


def found(edition):
    """Where the forms stand in an image: name -> addresses."""
    if edition not in _found:
        im = cull_address_map.Image(edition)
        text = next(s for s in im.pe.sections if s.Name.startswith(b".text"))
        low, high = text.VirtualAddress, text.VirtualAddress + text.Misc_VirtualSize
        code = bytes(im.bytes[low:high])
        rows = {name: [im.base + low + m.start() for m in pattern(form, STAMP[edition]).finditer(code)] for name, form in forms().items()}
        links = set(rows["nr_link_form"]) | set(rows["nr_short_form"])

        def target(va, at):
            return (va + at + 4 + struct.unpack("<i", im.bytes[va - im.base + at:va - im.base + at + 4])[0]) & 0xFFFFFFFF
        # `add ecx, offset; jmp` leads to many functions: only those to a link count
        rows["near"] = [a for a in rows["near"] if target(a, 4) in links]
        rows["far"] = [a for a in rows["far"] if target(a, 7) in links]
        _found[edition] = rows
    return _found[edition]


_twins = {}


def twins(edition):
    if edition == "toe":
        return {}
    if edition not in _twins:
        toe, other = cull_address_map.Image("toe"), cull_address_map.Image(edition)
        mine, theirs = found("toe"), found(edition)
        todo = [(LISTS["toe"], LISTS[edition], 0)]
        todo += [(mine[n][0], theirs[n][0], 0) for n in ("inline", "links", "box", "optional", "sphere")]
        links = [set(rows["nr_link_form"] + rows["nr_short_form"]) for rows in (mine, theirs)]
        code, data = {}, {}
        while todo:
            a, b, level = todo.pop(0)
            if a in links[0] and b in links[1]:             # two bodies that do the same: an edition uses either
                continue
            if a in code:
                assert code[a] == b, "%s: %08X has two twins" % (edition, a)
                continue
            code[a] = b
            if level > 4:
                continue
            result = cull_address_map.compare(toe.body(a), other.body(b))
            if isinstance(result, str):
                continue
            for x, y in result[1].items():
                assert data.setdefault(x, y) == y, "%s: %08X has two twins" % (edition, x)
            todo += [(x, y, level + 1) for x, y in sorted(result[0].items())]
        _twins[edition] = {"%08X" % k: "%08X" % v for k, v in {**code, **data}.items()}
    return _twins[edition]


def here_address(edition, address):
    return address if edition == "toe" else twins(edition)[address]


def here(edition="toe"):
    return ROOT / ("build/tests/node-refresh" + ("" if edition == "toe" else "-" + edition))


KINDS = ("near", "far", "inline", "links", "links3", "box", "optional", "sphere")


def kinds(edition):
    """The functions behind slot 0x1C that run for real: (kind, address)."""
    rows, out = found(edition), []
    for name in KINDS:
        places = rows[name] or rows.get(name + "-legacy", [])
        out += [(name, a) for a in places[:2]]
    return out


def source_addresses():
    return cull_address_map.source_addresses(SOURCE.read_text(encoding="utf-8"))


PROBE = base.PROBE[:base.PROBE.index("/* ------------------------------------------------- the calls to the outside */")] .replace('fflush(stdout);', 'if (verbose) for (uint32_t i = 12; i; --i) printf(" %08X", g_enter_trace[(g_enter_idx - i) & 1023u]); printf("\\n"); fflush(stdout);') + r'''
#include "trail.h"
#include "node_refresh_native.h"
enum { R_DEAD, R_CLEAR, R_MOVE, R_PLACE, R_PLACE_BOX, R_JOIN, R_LEAVE, R_MEASURE, R_BOX, R_ASK, R_COMPUTE, R_SHOWS, R_NEW, R_DELETE, R_COUNT };
static const char *const role_name[R_COUNT] = {"dead", "clear", "move", "place", "place_box", "join", "leave", "measure", "box", "ask", "compute", "shows", "new", "delete"};
typedef struct { uint32_t role, a, b, c, d; } event;
#define EVENTS 200000
static event events[EVENTS], kept[EVENTS];
static uint32_t event_count, seed;
static uint64_t totals[R_COUNT];
static uint32_t mix(uint32_t h) { h ^= h >> 16; h *= 0x85EBCA6Bu; h ^= h >> 13; h *= 0xC2B2AE35u; return h ^ h >> 16; }
static uint32_t happens(uint32_t role, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    if (event_count >= EVENTS) void_fatal("too many calls");
    events[event_count] = (event){role, a, b, c, d};
    ++totals[role];
    uint32_t h = seed ^ role * 0x9E3779B1u;
    h = mix(h + event_count * 0x01000193u); h = mix(h ^ a); h = mix(h + b);
    ++event_count;
    for (uint32_t i = 1; i <= 24; ++i) st32(g_esp - i * 4u, h + i);                 /* a callee's frame */
    g_ecx = mix(h ^ 1u); g_edx = mix(h ^ 2u);
    g_eax = h;
    return h;
}
static uint32_t arg(uint32_t i) { return ld32(g_esp + 4u + i * 4u); }
static uint32_t through(uint32_t p) { return p - STACK < STACK_SIZE ? ld32(p) : p; }   /* the caller's variable has no fixed place */
static void leave(uint32_t arguments) { g_esp += 4u + arguments * 4u; }

#define PARTS 48
#define SOURCES 40
#define TIMERS 6
#define THINGS 10
#define NODES 6
static uint32_t holders[SOURCES], holder_count;                                      /* sources whose +0x14 is a thing, not numbers */
static uint32_t parts[PARTS], sources[SOURCES], timers[TIMERS], things[THINGS], nodes[NODES], lists_va, root_va, home_va;

/* what an outside call may do to the web */
static void meddle(uint32_t h)
{
    if (!(h >> 5 & 31u)) st32(things[h >> 10 & 7u] + 4u, h & 0x1000u ? 0x80000000u : 0);
    if (!(h >> 13 & 31u)) st32(parts[(h >> 18) % PARTS] + 4u, h & 0x2000u ? 0x80000000u : 0);
    if (!(h >> 17 & 63u)) st8(sources[(h >> 23) % SOURCES] + 0x117u, h >> 3 & 1u);
}
void STUB_DEAD(void) { happens(R_DEAD, g_ecx, 0, 0, 0); leave(0); }
void STUB_CLEAR(void) { meddle(happens(R_CLEAR, g_ecx, arg(0), 0, 0)); leave(1); }
void STUB_MOVE(void)
{
    const uint32_t part = g_ebx, h = happens(R_MOVE, g_eax, part, arg(0), arg(1));
    if (part - ARENA >= ARENA_SIZE) void_fatal("a part at %08X moves", part);
    if (h & 0x40u) {                                                                /* it joins a list, perhaps the one being walked */
        uint32_t which = 0;
        while (parts[which] != part) ++which;                                       /* the list of its shape */
        const uint32_t vector = lists_va + (const uint32_t[]){0x10u, 0x1Cu, 4u, 0x28u}[which * 4u / PARTS], end = ld32(vector + 4u);
        if (end != ld32(vector + 8u)) { st32(end, part); st32(part + 8u, ld32(part + 8u) + 1u); st32(vector + 4u, end + 4u); }
    }
    meddle(h);
    leave(2);
}
void STUB_PLACE(void) { g_eax = nodes[happens(R_PLACE, g_ecx, arg(0), arg(1), ld32(arg(0))) % NODES]; leave(2); }
void STUB_PLACE_BOX(void) { g_eax = nodes[happens(R_PLACE_BOX, g_ecx, arg(0), arg(1), 0) % NODES]; leave(2); }
void STUB_JOIN(void) { happens(R_JOIN, g_ecx, through(arg(0)), 0, 0); leave(1); }
void STUB_LEAVE(void) { happens(R_LEAVE, g_ecx, through(arg(0)), 0, 0); leave(1); }
void STUB_MEASURE(void)
{
    const uint32_t to = arg(0), h = happens(R_MEASURE, g_ecx, to, 0, 0);
    for (uint32_t i = 0; i < 4u; ++i) st32(to + i * 4u, 0x3F800000u | (h >> i & 0x7FFFFFu));
    leave(1);
}
void STUB_BOX(void)                                                                 /* the box is another one now and then */
{
    const uint32_t self = g_ecx, h = happens(R_BOX, self, 0, 0, 0);
    if (h & 0x40u) st32(self + 0x14u + (h >> 8 & 15u) * 4u, 0x40000000u | (h & 0xFFFFu));
    leave(0);
}
void STUB_GROW(void) { void_fatal("a list grew"); }

static uint32_t callback_va;
static void ask(void)                                                               /* slot 0x1C of a kind that nobody knows */
{
    const uint32_t h = happens(R_ASK, g_ecx, 0, 0, 0);
    meddle(h);
    g_eax = (h & ~0xFFu) | ((h >> 9 & 3u) == 0 ? 1u + (h >> 20 & 0x7Fu) : 0u);
    leave(0);
}
static void compute(void)
{
    const uint32_t self = g_ecx, h = happens(R_COMPUTE, self, 0, 0, 0);
    if (h & 0x40u || !ld32(self + 0x14u)) st32(self + 0x14u, things[(h >> 8) % THINGS]);
    if ((h >> 21 & 7u) == 7u && self != sources[SOURCES - 1]) st32(self + 0x14u, 0);
    meddle(h);
    leave(0);
}
static void shows(void) { const uint32_t h = happens(R_SHOWS, g_ecx, 0, 0, 0); g_eax = (h & ~0xFFu) | (h >> 9 & 1u); leave(0); }
static void getter(void)
{
    uint32_t at;
    memcpy(&at, GPTR(callback_va + 2u), 4);
    g_eax = (g_eax & ~0xFFu) | ld8(g_ecx + at);
    leave(0);
}
static void no(void) { g_eax &= ~0xFFu; leave(0); }
static void yes(void) { g_eax = (g_eax & ~0xFFu) | 1u; leave(0); }
static const struct { uint32_t va; recomp_func_t fn; } real_need[] = { REAL_NEEDS };
recomp_func_t void_resolve(uint32_t va)
{
    static const recomp_func_t fake[] = {ask, compute, shows, getter, no, yes};
    if (va - FAKE < 0x60u) { callback_va = va; return fake[(va - FAKE) >> 4]; }
    for (size_t i = 0; i < sizeof real_need / sizeof *real_need; ++i) if (real_need[i].va == va) return real_need[i].fn;
    void_fatal("no function at %08X", va);
}

/* ------------------------------------------------------------- random webs */
static uint64_t state;
static uint32_t rnd(void) { state = state * 0x5851F42D4C957F2Dull + 0x14057B7EF767814Full; return (uint32_t)((state >> 32) ^ (state >> 13)); }
static uint32_t below(uint32_t n) { return (uint32_t)((uint64_t)rnd() * n >> 32); }
static int one_in(uint32_t n) { return !below(n); }
static void number(uint32_t va) { stf(va, (float)(int32_t)(rnd() >> 12) * (one_in(2) ? 0.0009765625f : -0.0009765625f)); }
static void object_at(uint32_t va, uint32_t bytes, uint32_t dead)                   /* +4: its counts and the dead bit */
{
    for (uint32_t i = 0; i < bytes; i += 4u) number(va + i);
    st32(va + 4u, one_in(dead) ? 0x80000001u : 1u);
    st32(va + 8u, 1u + below(3));
}
static uint32_t version_of(uint32_t source) { return one_in(6) ? rnd() : ld32(source + 0x10u); }
static void link_at(uint32_t va, int from)                                          /* to a later source: no circles */
{
    const uint32_t s = sources[from + 1 + (int)below((uint32_t)(SOURCES - 1 - from))];
    st32(va, s); st32(va + 4u, version_of(s));
}
static uint32_t vtable(uint32_t need)
{
    const uint32_t v = heap(0x70u);
    for (uint32_t i = 0; i < 0x70u; i += 4u) st32(v + i, 0xBADF00Du);
    st32(v + 0x1Cu, need); st32(v + 0x20u, FAKE + 0x10u); st32(v + 0x64u, FAKE + 0x20u); st32(v + 0x68u, FAKE + 0x20u);
    return v;
}
#define NEEDS (sizeof real_need / sizeof *real_need)
static const uint8_t need_numbers[NEEDS] = { NEED_NUMBERS };
static void make_web(void)
{
    static uint32_t vtables[NEEDS + 5u];
    memset(GPTR(FAKE), 0xCC, 0x60u);
    memcpy(GPTR(FAKE + 0x30u), "\x8A\x81\x17\x01\0\0\xC3", 7); memcpy(GPTR(FAKE + 0x40u), "\x32\xC0\xC3", 3); memcpy(GPTR(FAKE + 0x50u), "\xB0\x01\xC3", 3);
    for (uint32_t i = 0; i < NEEDS; ++i) vtables[i] = vtable(real_need[i].va);
    for (uint32_t i = 0; i < 4u; ++i) vtables[NEEDS + i] = vtable(FAKE + (const uint32_t[]){0, 0x30u, 0x40u, 0x50u}[i]);
    const uint32_t now = ld32(A_STAMP);
    for (int i = 0; i < THINGS; ++i) { things[i] = heap(0x40u); object_at(things[i], 0x40u, 8); st8(things[i] + 0xCu, one_in(3)); }
    st32(things[THINGS - 1] + 4u, 1u);
    for (int i = 0; i < SOURCES; ++i) sources[i] = heap(0x120u);
    holder_count = 0;
    for (int i = SOURCES - 1; i >= 0; --i) {
        const uint32_t s = sources[i];
        for (uint32_t k = 0; k < 0x120u; k += 4u) number(s + k);
        const uint32_t kind = i > SOURCES - 8 ? (uint32_t)NEEDS + below(4) : below((uint32_t)NEEDS + 4u);
        st32(s, vtables[kind]);
        if (kind >= NEEDS || !need_numbers[kind]) holders[holder_count++] = s;
        st32(s + 4u, one_in(12) ? 0x80000001u : 1u);                                /* for the one that looks whether its source is alive */
        st32(s + 0xCu, one_in(6) ? now : now - 1u); st32(s + 0x10u, below(4));
        st32(s + 0x14u, one_in(8) ? 0 : things[below(THINGS)]);
        st8(s + 0x117u, one_in(4)); st8(s + 0xA8u, one_in(3));
        if (kind < NEEDS)
            for (uint32_t k = 0x18u; k < 0x110u; k += 4u)                            /* every place where a kind looks for a link */
                switch (k) {
                case 0x24: case 0x2C: case 0x34: case 0x30: case 0xA0: case 0x4C: link_at(s + k, i); break;
                default: break;
                }
        if (kind < NEEDS) {                                                         /* +0x30: a link for one, numbers for others; the same for +0x34 */
            static const uint16_t places[NEEDS][2] = { NEED_PLACES };
            for (int j = 0; j < 2; ++j) if (places[kind][j]) link_at(s + places[kind][j], i);
        }
        if (one_in(30)) st32(s + 0x4Cu, kind < NEEDS && real_need[kind].va == A_OPTIONAL ? 0 : ld32(s + 0x4Cu));
    }
    for (int i = 0; i < TIMERS; ++i) { timers[i] = heap(0x20u); object_at(timers[i], 0x20u, 6); st32(timers[i] + 0xCu, below(3)); st32(timers[i] + 0x10u, below(3)); }
    for (int i = 0; i < NODES; ++i) { nodes[i] = heap(0xC0u); object_at(nodes[i], 0xC0u, 1000); }
    root_va = nodes[0]; home_va = heap(0x40u);
    const uint32_t material = heap(0x20u);
    st32(material, vtables[NEEDS]);
    for (int i = 0; i < PARTS; ++i) parts[i] = heap(0x130u);
}
/* the parts of a list have its shape: four sets of twelve */
static void make_parts(void)
{
    const uint32_t material = home_va + 0x40u;
    for (int i = 0; i < PARTS; ++i) {
        const uint32_t p = parts[i], shape = (uint32_t)i * 4u / PARTS;
        object_at(p, 0x130u, 12);
        const uint32_t last = sources[SOURCES - 1];
        st32(p + 0x1Cu, holders[below(holder_count)]); st32(p + 0x20u, below(4));
        st32(p + 0x98u, material);
        st32(p + 0x9Cu, rnd());
        st32(p + 0xC4u, below(6)); st32(p + 0xC8u, below(3));
        link_at(p + 0xCCu, -1);
        if (shape == 0) {                                                           /* a timer at +0xD4 */
            const uint32_t t = one_in(3) ? 0 : timers[below(TIMERS)];
            st32(p + 0xD4u, t); st32(p + 0xD8u, below(3)); st32(p + 0xDCu, below(3));
        } else if (shape == 1) {
            if (one_in(12)) st32(p + 0xD8u, 0x60AD78ECu);
            link_at(p + 0xE8u, -1);
        } else if (shape == 2) {                                                    /* a link that may be missing, a timer at +0xDC */
            const uint32_t t = one_in(3) ? 0 : timers[below(TIMERS)];
            if (one_in(3)) st32(p + 0xD4u, 0); else link_at(p + 0xD4u, -1);
            st32(p + 0xDCu, t); st32(p + 0xE0u, below(3)); st32(p + 0xE4u, below(3));
        } else {
            link_at(p + 0x30u, -1); st32(p + 0x28u, last); st32(p + 0x2Cu, below(4));
            st32(p + 0x38u, one_in(3) ? 0 : nodes[below(NODES)]);
        }
    }
    lists_va = heap(0x40u);
    st32(lists_va, 6u);
    static const uint32_t at[4] = {0x10u, 0x1Cu, 4u, 0x28u};
    const uint32_t scale = 1u + below(12);
    for (uint32_t k = 0; k < 4u; ++k) {
        const uint32_t n = below(scale), room = n + 40u, data = heap(room * 4u);
        st32(lists_va + at[k], data); st32(lists_va + at[k] + 4u, data + n * 4u); st32(lists_va + at[k] + 8u, data + room * 4u);
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t part = one_in(20) ? 0 : parts[k * (PARTS / 4) + below(PARTS / 4)];
            st32(data + i * 4u, part);
            if (part) st32(part + 8u, ld32(part + 8u) + !one_in(8));
        }
    }
}
static uint32_t frames;
static void next_frame(uint32_t plan, uint32_t f)
{
    const uint64_t before = state;
    state = plan * 0x9E3779B97F4A7C15ull + f;
    st32(A_STAMP, ld32(A_STAMP) + 1u);
    if (one_in(12)) st8(A_FROZEN, (uint8_t)below(2));
    if (one_in(8)) st32(A_TURN, 0x7Cu + below(6));
    for (int i = 0; i < 3; ++i) {
        const uint32_t t = timers[below(TIMERS)];
        st32(t + 0xCu, ld32(t + 0xCu) + 1u);
        if (one_in(3)) st32(t + 0x10u, ld32(t + 0x10u) + 1u);
        st8(sources[below(SOURCES)] + 0x117u, one_in(2));
        if (one_in(6)) st32(parts[below(PARTS)] + 0xC4u, 2u);
    }
    state = before;
}

void SUB_LISTS(void);
static uint32_t failures;
static struct { uint32_t esp, ebx, ebp, esi, edi; int fp_sp, fp_top; uint16_t tags; } after[2][4];
static uint64_t edges[2];
static void refresh(int native, uint32_t frame)
{
    phase = native ? "native" : "original";
    const uint32_t esp = STACK_TOP - 0x40u;
    st32(esp, 0xDEAD0000u); st32(esp + 4u, frame); st32(esp + 8u, root_va); st32(esp + 12u, home_va); st32(esp + 16u, 0x600DF00Du);
    g_esp = esp; g_ecx = lists_va;
    g_eax = 0x11111111u; g_edx = 0x22222222u; g_ebx = 0x33333333u; g_ebp = 0x44444444u; g_esi = 0x55555555u; g_edi = 0x66666666u;
    g_backedges = 0;
    if (native) {
        void_node_refresh_state n = {.sp = esp - 0x20u, .root = root_va, .home = home_va, .on = 1, .trail = void_node_refresh_trail(home_va, frame)};
        void_node_refresh(&n, lists_va, frame);
        edges[1] += n.edges;
        g_esp = esp + 16u;
    } else {
        SUB_LISTS();
        edges[0] += g_backedges;
    }
    after[native][traversal].esp = g_esp - esp; after[native][traversal].ebx = g_ebx; after[native][traversal].ebp = g_ebp;
    after[native][traversal].esi = g_esi; after[native][traversal].edi = g_edi; after[native][traversal].fp_sp = g_fp_sp;
    after[native][traversal].fp_top = g_fp_top; after[native][traversal].tags = g_fpu_tw;
    if (ld32(esp + 16u) != 0x600DF00Du) { printf("case %d: the caller's frame changed (%s)\n", case_index, phase); ++failures; }
}
static uint8_t *memory_before, *memory_after;
static int compare_logs(uint32_t first_count)
{
    for (uint32_t i = 0; i < first_count || i < event_count; ++i) {
        const event *a = kept + i, *b = events + i;
        if (i < first_count && i < event_count && !memcmp(a, b, sizeof *a)) continue;
        printf("case %d: call %u is %s(%08X %08X %08X %08X), native %s(%08X %08X %08X %08X)\n", case_index, i, i < first_count ? role_name[a->role] : "none",
               a->a, a->b, a->c, a->d, i < event_count ? role_name[b->role] : "none", b->a, b->b, b->c, b->d);
        return 1;
    }
    return 0;
}
static void random_case(int index)
{
    case_index = index; traversal = 0; phase = "setup";
    state = (uint64_t)index * 0x9E3779B97F4A7C15ull + 0x1234567u;
    for (int i = 0; i < 4; ++i) rnd();
    seed = rnd();
    heap_at = 0; event_count = 0;
    st32(A_STAMP, 100u + below(100)); st8(A_FROZEN, one_in(8)); st32(A_TURN, below(256));
    make_web();
    make_parts();
    frames = 1u + below(4);
    const uint32_t plan = rnd(), start_at = heap_at, variables[3] = {ld32(A_STAMP), ld32(A_FROZEN), ld32(A_TURN)};
    uint32_t first_count = 0, last[2][3];
    memcpy(memory_before, GPTR(ARENA), start_at);
    for (int native = 0; native < 2; ++native) {
        if (native) {
            first_count = event_count;
            memcpy(kept, events, first_count * sizeof *events);
            memcpy(memory_after, GPTR(ARENA), start_at);
            memcpy(GPTR(ARENA), memory_before, start_at);
            st32(A_STAMP, variables[0]); st32(A_FROZEN, variables[1]); st32(A_TURN, variables[2]);
            event_count = 0;
        }
        for (traversal = 0; traversal < (int)frames; ++traversal) {
            if (traversal) next_frame(plan, (uint32_t)traversal);
            refresh(native, 7u + (uint32_t)traversal);
        }
        last[native][0] = ld32(A_STAMP); last[native][1] = ld32(A_FROZEN); last[native][2] = ld32(A_TURN);
    }
    int bad = compare_logs(first_count);
    if (memcmp(GPTR(ARENA), memory_after, start_at)) {
        uint32_t i = 0;
        while (ld32(ARENA + i) == *(uint32_t *)(memory_after + i)) i += 4;
        if (!bad) {
            printf("case %d: memory at arena+%X", index, i);
            for (int k = 0; k < PARTS; ++k) if (ARENA + i - parts[k] < 0x130u) printf(" part %d+%X", k, ARENA + i - parts[k]);
            for (int k = 0; k < SOURCES; ++k) if (ARENA + i - sources[k] < 0x120u) printf(" source %d+%X", k, ARENA + i - sources[k]);
            if (ARENA + i - lists_va < 0x40u) printf(" lists+%X", ARENA + i - lists_va);
            printf(": %08X, native %08X\n", *(uint32_t *)(memory_after + i), ld32(ARENA + i));
        }
        bad = 1;
    }
    if (memcmp(last[0], last[1], sizeof last[0])) { if (!bad) printf("case %d: counters %X %X, native %X %X\n", index, last[0][1], last[0][2], last[1][1], last[1][2]); bad = 1; }
    for (uint32_t t = 0; t < frames; ++t) {
        const uint32_t saved[4] = {after[1][t].ebx, after[1][t].ebp, after[1][t].esi, after[1][t].edi}, want[4] = {0x33333333u, 0x44444444u, 0x55555555u, 0x66666666u};
        if (after[0][t].esp != after[1][t].esp || after[1][t].esp != 16u || memcmp(saved, want, 16) ||
            after[0][t].fp_top != after[1][t].fp_top || after[0][t].tags != after[1][t].tags) {
            if (!bad) printf("case %d: after frame %u: ESP %X/%X, saved %08X %08X %08X %08X, x87 %d/%d %d/%d %X/%X\n", index, t, after[0][t].esp, after[1][t].esp, saved[0], saved[1],
                             saved[2], saved[3], after[0][t].fp_sp, after[1][t].fp_sp, after[0][t].fp_top, after[1][t].fp_top, after[0][t].tags, after[1][t].tags);
            bad = 1;
        }
    }
    failures += (uint32_t)bad;
}

/* The trails' own clock: frames of a large scene in two traversals that take `with` or `without` in all, now and then
 * broken into, and a scene of two nodes drawn in the same frame, always as fast. */
static int by_stamp;            /* close a sample after each scene, as the engine's stamp 0x00F482AC advances, and not after the frame */
static uint32_t run_scene(uint32_t n, uint32_t with, uint32_t without, uint32_t nodes)
{
    static uint32_t seed = 7;
    uint32_t used = 0;
    for (; n; --n) {
        const int on = void_trail_on;
        uint32_t cost = on ? with : without;
        seed = seed * 1103515245u + 12345u;
        cost += seed >> 16 & 15u;
        if (!(seed >> 20 & 7u)) cost *= 9u;
        used += (uint32_t)on;
        void_trail_time(12u + (seed >> 24 & 3u), 2u);
        if (by_stamp) void_trail_frame();
        void_trail_time(cost / 2u, nodes / 2u); void_trail_time(cost - cost / 2u, nodes - nodes / 2u);
        void_trail_frame();
    }
    return used;
}
static uint32_t run_frames(uint32_t n, uint32_t with, uint32_t without) { return run_scene(n, with, without, 900); }
/* A menu gives way to the map at every place of a trial, and back. The menu's times say nothing about the map. */
static int scenes(void)
{
    int bad = 0;
    verbose = 1;                                    /* the verdicts themselves are read from the log */
    for (uint32_t moment = 0; moment < 200; ++moment)
        for (int pays = 0; pays < 2; ++pays) {
            void_trail_mode = 2;
            run_scene(3030u + moment, pays ? 43 : 30, pays ? 30 : 43, 5);       /* the menu asks again some 3086 frames in */
            const uint32_t with = pays ? 8000 : 12000, without = pays ? 12000 : 8000;
            run_scene(300, with, without, 900);
            uint32_t right = 0;
            for (int i = 0; i < 20; ++i) { run_scene(100, with, without, 900 + (uint32_t)i % 3u * 100u); right += void_trail_on == pays; }
            if (right < 19) { if (!bad++) printf("moment %u, trails %s: right %u of 20 times\n", moment, pays ? "pay" : "cost", right); }
        }
    printf("scenes: %d wrong\n", bad);
    return bad != 0;
}
static int policy(void)
{
    static const struct { int mode; uint32_t frames, with, without; int on; } step[] = {
        {2, 200, 1000, 2000, 1}, {2, 2000, 3000, 1000, 1},      /* the first trial; no new one yet */
        {2, 1200, 3000, 1000, 0}, {2, 2500, 1000, 3000, 0},     /* the next one turns them off; again no new one */
        {2, 500, 1000, 3000, 1}, {0, 50, 1000, 3000, 0}, {1, 50, 3000, 1000, 1}};
    int bad = 0;
    for (size_t i = 0; i < sizeof step / sizeof *step; ++i) {
        void_trail_mode = step[i].mode;
        const uint32_t used = run_frames(step[i].frames, step[i].with, step[i].without);
        printf("policy %u: %s, %u of %u frames with trails\n", (unsigned)i, void_trail_on ? "on" : "off", used, step[i].frames);
        bad |= void_trail_on != step[i].on;
    }
    return bad;
}

int main(int argc, char **argv)
{
    int cases = 0, first = 0;
    if (argc == 2 && !strcmp(argv[1], "policy")) return policy();
    if (argc == 2 && !strcmp(argv[1], "scenes")) return scenes();
    if (argc == 2 && (!strcmp(argv[1], "stamps") || !strcmp(argv[1], "frames"))) { by_stamp = argv[1][0] == 's'; verbose = 1; void_trail_mode = 2; run_scene(200, 20000, 12000, 900); return !void_trail_on ? 0 : 1; }
    for (int i = 1; i < argc; ++i) {
        if (!strncmp(argv[i], "cases=", 6)) cases = atoi(argv[i] + 6);
        else if (!strncmp(argv[i], "first=", 6)) first = atoi(argv[i] + 6);
        else if (!strcmp(argv[i], "verbose")) verbose = 1;
        else return 2;
    }
    AddVectoredExceptionHandler(1, fault);
    if (!VirtualAlloc(GPTR(0), (size_t)1 << 32, 0x2000, 4)) { printf("cannot reserve\n"); return 2; }
    commit(0, 0x10000u);
    commit(EXE_BASE, EXE_SIZE);
    commit(STACK, STACK_SIZE); commit(ARENA, ARENA_SIZE); commit(FAKE, 0x1000);
    FILE *f = fopen("exe.bin", "rb");
    if (!f || fread(GPTR(EXE_BASE), 1, EXE_SIZE, f) != EXE_SIZE) { printf("no exe.bin\n"); return 2; }
    fclose(f);
    memory_before = malloc(ARENA_SIZE); memory_after = malloc(ARENA_SIZE);
    fp_cw_masks(g_fpu_cw);
    for (int i = first; i < first + cases && failures < 5; ++i) random_case(i);
    printf("calls:");
    for (int r = 0; r < R_COUNT; ++r) printf(" %s=%llu", role_name[r], (unsigned long long)totals[r]);
    printf(" edges=%llu native_edges=%llu\n%u failing\n", (unsigned long long)edges[0], (unsigned long long)edges[1], failures);
    return failures != 0;
}
'''


def places(edition, kind, address):
    """The two link offsets a known kind reads."""
    im = cull_address_map.Image(edition)
    code = bytes(im.bytes[address - im.base:address - im.base + 40])
    return {"near": (code[2], 0), "far": (struct.unpack("<I", code[2:6])[0], 0), "inline": (0x30, 0),
            "links": (struct.unpack("<I", code[6:10])[0], struct.unpack("<I", code[17:21])[0]) if kind == "links" else None,
            "links3": (0x24, 0x34), "box": (0xA0, 0), "optional": (0x4C, 0), "sphere": (0x4C, 0)}[kind]


def address_header(edition):
    lines = ["#pragma once", '#include "recomp_types.h"']
    lines += ["#define A_%s 0x%su" % (k, here_address(edition, v)) for k, v in DATA.items()]
    lines += ["#define STUB_%s sub_%s" % (k, here_address(edition, v)) for k, v in STUBS.items()]
    lines.append("#define SUB_LISTS sub_%08X" % LISTS[edition])
    needs = kinds(edition)
    lines += ["void sub_%08X(void);" % a for _, a in needs]
    lines.append("#define REAL_NEEDS " + ", ".join("{0x%08Xu, sub_%08X}" % (a, a) for _, a in needs))
    lines.append("#define NEED_PLACES " + ", ".join("{0x%X, 0x%X}" % places(edition, k, a) for k, a in needs))
    lines.append("#define NEED_NUMBERS " + ", ".join(str(int(k in ("box", "optional", "sphere"))) for k, _ in needs))
    lines.append("#define A_OPTIONAL 0x%08Xu" % found(edition)["optional"][0])
    pe = base.image(edition)
    lines.append("#define EXE_BASE 0x%08Xu" % pe.OPTIONAL_HEADER.ImageBase)
    lines.append("#define EXE_SIZE 0x%08Xu" % ((pe.OPTIONAL_HEADER.SizeOfImage + 0xFFFF) & ~0xFFFF))
    return "\n".join(lines) + "\n"


base.here, base.here_address, base.address_header = here, here_address, address_header
base.STUBS, base.WRAPPED, base.PROBE = STUBS, {}, PROBE


def production(edition):
    base.ROOTS = ("%08X" % LISTS[edition],) + tuple("%08X" % a for _, a in kinds(edition))
    before, base.here_address = base.here_address, lambda e, a: a if a in base.ROOTS else here_address(e, a)
    try:
        return _production(edition)
    finally:
        base.here_address = before


_production, base.production = base.production, production


def contract_rows(edition):
    rows = base.contract(edition)
    return {a: rows["addresses"].get(a) for a in source_addresses()}, rows["reference_addresses"].get(RELATIVE, [])


def kernel_source(edition, change=None):
    """The file, or `change` of its text, as the edition's build compiles it (tools/port_patches.py:adapt_host_source)."""
    text = SOURCE.read_bytes().replace(b"\r\n", b"\n").decode("utf-8")
    text = change(text) if change else text
    if edition == "toe":
        return text
    addresses, listed = contract_rows(edition)
    return re.sub(r"(0x|sub_)([0-9A-Fa-f]{8})(?![0-9A-Fa-f])",
                  lambda m: m[1] + addresses[m[2].upper()] if m[2].upper() in listed else m[0], text)


def build_probe(label, edition="toe", source=None):
    env, linker = environment("x64")
    common, flags, jobs = base.common_objects(edition, env)
    for name in ("trail.h", "node_refresh_native.h"):
        base.write_if_changed(common / name, (ROOT / "android/host" / name).read_text(encoding="utf-8"))
    out = here(edition) / label
    out.mkdir(parents=True, exist_ok=True)
    text = kernel_source(edition) if source is None else source
    base.write_if_changed(out / "node_refresh_native.c", text)
    objects = [job[1] for job in jobs]
    jobs.append((out / "node_refresh_native.c", out / "node_refresh_native.obj", flags, out,
                 base.digest_text(text, *((common / n).read_text(encoding="utf-8") for n in ("recomp_types.h", "host.h", "trail.h", "node_refresh_native.h")), *flags)))
    base.compile_all(jobs, env)
    exe = out / "probe.exe"
    stamp = base.digest_text(*(p.read_bytes() for p in [*objects, out / "node_refresh_native.obj"]))
    if not exe.is_file() or not (out / "probe.link").is_file() or (out / "probe.link").read_text() != stamp:
        command([linker, "/nologo", *map(str, objects), str(out / "node_refresh_native.obj"), "/OUT:" + str(exe), "/STACK:8388608", "/DYNAMICBASE:NO"], out, env)
        (out / "probe.link").write_text(stamp)
    return exe


run_probe, counters = base.run_probe, base.counters

# one mistake each: (old text, new text)
MUTANTS = {
    "source-asked-every-time": ("    if (r32(s, 0xC) == ld32(NR_STAMP)) return;\n", ""),
    "version-kept": ("        w32(s, 0x10, r32(s, 0x10) + 1u);\n", ""),
    "stamp-kept": ("    w32(s, 0xC, ld32(NR_STAMP));\n", ""),
    "second-link-skipped": ("return nr_link(n, self + b) | first;", "return first || nr_link(n, self + b);"),
    "third-link-skipped": ("return nr_link(n, self + b) | second | first;", "return first || second || nr_link(n, self + b);"),
    "fixed-box-computed": ("return r8(at(self), 0xA8) ? 0 : nr_computed(", "return nr_computed("),
    "dead-source-asked": ("return nr_dead(r32(at(self), 0x4C)) ? 0 : nr_computed(", "return nr_computed("),
    "computed-always-the-same": ("    return (uint8_t)nr_method(n, self, 0x1Cu) != 0;\n}\nstatic int nr_outdated", "    return 0;\n}\nstatic int nr_outdated"),
    "dead-thing-taken": ("    if (r8(at(thing), 7) & 0x80u) return 0;\n", ""),
    "thing's-version-forgotten": ("    w32(p, 0x20, r32(source, 0x10));\n", ""),
    "timer's-change-not-seen": ("1u + (count != r32(p, version))", "1u"),
    "timer's-time-kept": ("    w32(p, time, now);\n", ""),
    "quiet-count-off-by-one": ("if ((int32_t)r32(p, 0xC4) > 3)", "if ((int32_t)r32(p, 0xC4) >= 3)"),
    "count-while-frozen": ("        if (!r8(at(NR_FROZEN), 0)) w32(", "        w32("),
    "count-not-reset": ("} else w32(p, 0xC4, 0);", "}"),
    "a-change-does-not-move": ("w32(p, 0xC8, 2u);", ";"),
    "flag-of-the-other-side": ("r32(p, 0xC8) == 1u);", "r32(p, 0xC8) != 1u);"),
    "unplaced-sphere-taken": (" || r32(p, 0xD8) == NR_UNPLACED", ""),
    "second-list-counts-while-frozen": ("r32(p, 0xC4) + !r8(at(NR_FROZEN), 0)", "r32(p, 0xC4) + 1u"),
    "second-list-never-rests": ("if (quiet != 3u || r8(p, 0x9C) & 1u) return 1;", "return 1;"),
    "second-list-in-the-material's-node": ("if ((uint8_t)nr_method(n, r32(p, 0x98), NR_MATERIAL_SHOWS)) node = n->root;", "nr_method(n, r32(p, 0x98), NR_MATERIAL_SHOWS);"),
    "resting-part-moves": ("        moving = 0;\n", ""),
    "link-of-the-third-list": ("if (r32(at(part), 0xD4) && nr_link(n, part + 0xD4u)) state = 2u;", "if (r32(at(part), 0xD4)) nr_link(n, part + 0xD4u);"),
    "effects-never-look-again": (" || !(turn & 0x7Fu)", ""),
    "effects'-turn-kept": ("    st32(NR_TURN, turn);\n", ""),
    "effect-stays": ("0xC) == 0;\n}\n\n/* 0x00A3B780", "0xC) != 0;\n}\n\n/* 0x00A3B780"),
    "gone-part-keeps-its-reference": ("        if (gone) nr_release(n, gone);\n        --count;", "        --count;"),
    "last-part-without-a-reference": ("        if (last) w32(at(last), 8, r32(at(last), 8) + 1u);\n", ""),
    "end-of-the-list-kept": ("    w32(v, 4, first);\n", ""),
    "lists-in-another-order": ("    nr_list(n, lists + 0x10u, nr_first, 0xCCu);\n    nr_list(n, lists + 0x1Cu, nr_second, 0xC4u);\n",
                               "    nr_list(n, lists + 0x1Cu, nr_second, 0xC4u);\n    nr_list(n, lists + 0x10u, nr_first, 0xCCu);\n"),
    "ebx-lost": ("    g_ebx = saved;\n", ""),
}
LEGACY_MUTANTS = ["third-link-skipped", "second-link-skipped", "timer's-change-not-seen", "effects-never-look-again", "unplaced-sphere-taken", "dead-source-asked"]
COVERED = ("dead", "clear", "move", "place", "place_box", "join", "leave", "measure", "box", "ask", "compute", "shows")


class NodeRefreshStaticTest(unittest.TestCase):
    def test_every_address_has_its_twin(self):
        for edition in EDITIONS[1:]:
            addresses, listed = contract_rows(edition)
            for a in source_addresses():
                self.assertIn(a, listed, edition)
                self.assertEqual(addresses[a], here_address(edition, a), "%s %s" % (edition, a))

    def test_the_known_kinds_are_in_the_images(self):
        """Every form is one function of an image (its twin has the same bytes); the third-link one differs in 1.6 and 2.1."""
        for edition in EDITIONS:
            rows = found(edition)
            for name in ("nr_link_form", "nr_short_form", "nr_ask_form", "inline", "links", "box", "optional", "sphere"):
                self.assertEqual(len(rows[name]), 1, "%s %s" % (edition, name))
            self.assertEqual((len(rows["links3"]), len(rows["links3-legacy"])), (1, 0) if edition == "toe" else (0, 1), edition)
            for name in ("no", "yes", "byte", "near", "far"):
                self.assertGreater(len(rows[name]), 1, "%s %s" % (edition, name))

    def test_markers(self):
        text = SOURCE.read_text(encoding="utf-8")
        for name in ("node-refresh-original", "trail-original"):
            self.assertIn('"%s"' % name, text)


class NodeRefreshProbeTest(unittest.TestCase):
    def equal(self, edition, first, cases):
        started = time.time()
        exe = build_probe("exact", edition)
        shares = [(first + i * cases // 4, cases // 4) for i in range(4)]
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
            results = list(pool.map(lambda s: run_probe(exe, "first=%d" % s[0], "cases=%d" % s[1], edition=edition), shares))
        for result in results:
            self.assertEqual(result.returncode, 0, result.stdout[-3000:] + result.stderr[-1000:])
            seen = counters(result.stdout)
            for name in COVERED:
                self.assertGreater(seen[name], cases // 1000, name)
        print("%s: %s [%.0f s]" % (edition, results[0].stdout.strip()[-420:], time.time() - started))

    def test_toe(self):
        self.equal("toe", 0, 200000)

    def test_vanilla(self):
        self.equal("vanilla", 1000000, 200000)

    def test_hof(self):
        self.equal("hof", 2000000, 200000)


class TrailPolicyTest(unittest.TestCase):
    def test_the_faster_side_wins(self):
        """Trails go off where they cost, on where they pay, are asked again after a while, and obey a fixed mode."""
        result = run_probe(build_probe("exact"), "policy", edition="toe")
        self.assertEqual(result.returncode, 0, result.stdout)
        text = kernel_source("toe", lambda t: t.replace("verdict = with < without;", "verdict = with > without;"))
        self.assertNotEqual(run_probe(build_probe("policy-mutant", source=text), "policy", edition="toe").returncode, 0)

    def test_a_change_of_scene_decides_nothing(self):
        """A trial that spans a menu and the map is not a verdict, the verdict of a menu does not hold on the map, and
        the small scene of a frame is not taken for a frame of its own."""
        def right(probe, how="scenes"):
            result = run_probe(probe, how, edition="toe")
            pairs = re.findall(r"takes (\d+) with, (\d+) without", result.stdout)
            told = [sorted(map(int, m)) for m in pairs]
            if how != "scenes":
                return result.returncode == 0, pairs
            self.assertGreater(len(told), 100)
            return result.returncode == 0 and all(high < low * 2 for low, high in told), result.stdout[-2000:]
        good, text = right(build_probe("exact"))
        self.assertTrue(good, text)
        for name, old, new in (("mixed", "&& !trail_other_scene(seen, scene)) times", ") times"), ("deaf", "moved < TRIAL_MOVED", "1"),
                               ("each-traversal", "trail_found += nodes; }", "trail_found += nodes; void_trail_frame(); }")):
            with self.subTest(name):
                self.assertFalse(right(build_probe("scenes-" + name, source=kernel_source("toe", lambda t: t.replace(old, new))))[0])
        # A sample for each advance of the stamp, as the first version took them: small and large scenes alternate, seven
        # samples a leg, so "with" meets the small ones and "without" the large ones: on, though the trails cost here
        # (on a phone: 43 with, 12418 without). A sample for each frame gives the right answer from the same scenes.
        source = kernel_source("toe", lambda t: t.replace("&& !trail_other_scene(seen, scene)) times", ") times"))
        fine, pairs = right(build_probe("scenes-stamp", source=source), "stamps")
        self.assertFalse(fine)
        self.assertTrue(pairs and int(pairs[0][0]) < 50 and int(pairs[0][1]) > 5000, pairs)
        self.assertFalse(right(build_probe("exact"), "stamps")[0])
        fine, pairs = right(build_probe("exact"), "frames")
        self.assertTrue(fine and int(pairs[0][0]) > int(pairs[0][1]) > 5000, pairs)


class NodeRefreshMutantTest(unittest.TestCase):
    """Each mistake must show within the cases the exact file passes."""

    def reject(self, edition, labels, cases=40000):
        def mistake(label, text):
            old, new = MUTANTS[label]
            self.assertEqual(text.count(old), 1, label)
            return text.replace(old, new)
        sources = {label: kernel_source(edition, lambda text: mistake(label, text)) for label in labels}
        build_probe("exact", edition)                       # the shared objects first, once

        def one(label):
            try:
                return run_probe(build_probe("mutant-" + re.sub(r"[^a-z0-9-]", "", label), edition, sources[label]), "cases=%d" % cases, edition=edition, timeout=120)
            except subprocess.TimeoutExpired as e:
                return subprocess.CompletedProcess(e.cmd, -1, "hangs", "")
        with concurrent.futures.ThreadPoolExecutor(max_workers=3) as pool:
            for label, result in zip(labels, pool.map(one, labels)):
                with self.subTest(mutant=label, edition=edition):
                    self.assertNotEqual(result.returncode, 0, "not noticed: " + result.stdout[-600:])
                    first = next((l for l in result.stdout.splitlines() if l.strip()), "crash 0x%X" % (result.returncode & 0xFFFFFFFF))
                    print("%s %s: %s" % (edition, label, first.strip()[:130]))

    def test_mutants_toe(self):
        self.reject("toe", sorted(MUTANTS))

    def test_mutants_vanilla(self):
        self.reject("vanilla", LEGACY_MUTANTS)

    def test_mutants_hof(self):
        self.reject("hof", LEGACY_MUTANTS)


if __name__ == "__main__":
    unittest.main()
