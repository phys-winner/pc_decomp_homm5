"""android/host/ui_quads_native.c against the production bodies of the interface's quads (C2DScene slot 0x20, 0x00C1C100)
in Tribes of the East, Heroes V 1.6 and Hammers of Fate 2.1.

The machinery is tests/test_pick_native.py's: the oracle is the code tools/build_android.py compiles for each edition, the
functions behind it are stubs that record events (flush, memory, vertex blocks, a texture's object made, releases, the
holder's update, the white texture, a foreign "used" mark) and change what a run has read or is about to read. Compared:
every guest byte but the stack below the final ESP, the registers, the last x87 comparison, the x87 state, the events with
their arguments and a digest of the memory at that moment.

Lists of 0..14 records: whole and broken pixels, glyph-sized and screen-sized, magnified and not, clipped on every side,
touching the clip exactly, thin, turned inside out, NaN / infinite / denormal / huge; the 16-bit and the float vertices, both
batches, full batches, textures with and without a place in an atlas, missing in the table, already marked or not, the
white one, foreign marks, other control words. Mutants must fail."""
import re
import sys
import unittest

import test_pick_native as base
from test_static_tls import ROOT

sys.path.insert(0, str(ROOT / "tools"))
import ui_quads_native_map as quads_map  # noqa: E402

SOURCE = ROOT / "android/host/ui_quads_native.c"
EDITIONS = base.EDITIONS
BODIES = ("00C1C100 00B0FDC0 00B0FBB0 00A47580 00A47260 00A466B0 00A47100 00A47CF0 009ACFC0 009AD090 00465610 00465640 00C31860 "
          "00500190 00C38BC0 00CB0D60 00C2FE30 00C68520").split()
CASES = {"toe": 400000, "vanilla": 400000, "hof": 400000}


def folder(edition):
    return ROOT / "build/tests/ui-quads-native" / edition


_maps = {}


def address_map(edition):
    if edition != "toe" and edition not in _maps:
        _maps[edition] = quads_map.prove(edition)
    return _maps.get(edition, {})


PROBE = r'''
enum { ARENA = 0x20000000, ARENA_END = 0x20100000, STACK_LOW = 0x70000000, ENTRY = 0x700F0000, STACK_TOP = 0x700F1000,
       VA_NEEDS = 0x7FF00010, VA_UPDATE = 0x7FF00020, VA_MARK = 0x7FF00030, SPARE = 0x5000 };
#define P_TICK 0x00F482ACu
#define P_FRAME 0x00F79A50u
#define P_TABLE 0x00F79A6Cu
#define P_ANY 0x01002968u
#define P_FLOAT 0x0100296Fu
#define P_OPENING 0x01002B38u
#define P_WHITE 0x01002B48u
#define V_NEEDS 0x00C68520u
#define V_MARK 0x00C38BC0u
void sub_00C1C100(void); void sub_00C68520(void); void sub_00C38BC0(void);
void void_ui_quads_native_init(void);
static uint32_t arena_top, spare_top, spare_from;
static uint32_t make(uint32_t bytes) { uint32_t p = arena_top; arena_top += (bytes + 15) & ~15u; if (arena_top > ARENA_END - 0x20000) { fprintf(stderr, "arena\n"); exit(4); } memset(memory + p, 0, (bytes + 15) & ~15u); return p; }
static uint32_t spare(uint32_t bytes) { uint32_t p = spare_top; spare_top += (bytes + 15) & ~15u; if (spare_top > arena_top) { fprintf(stderr, "spare\n"); exit(4); } return p; }

static struct { uint32_t va, value; } changes[64]; static unsigned change_count; static int change_rate;
static void meddle(void)
{
    if (!change_count || made_up(7) % 100 >= (unsigned)change_rate) return;
    for (unsigned i = made_up(8) % change_count, n = 1 + made_up(9) % 3; n && i < change_count; --n, ++i) wr(changes[i].va, changes[i].value);
}
/* a texture object: the base with the counts at +0x34 */
static uint32_t v_texture_marks[2];
static void dress_texture(uint32_t t, uint32_t atlas, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t cache, uint32_t tile, uint32_t frame, uint32_t foreign)
{
    wr(t + 4, OFFSETS); wr(t + 8, v_texture_marks[foreign]); wr(t + 0x10, tile); wr(t + 0x14, cache); wr(t + 0x18, frame); wr(t + 0x1C, atlas);
    wr(t + 0x20, x); wr(t + 0x24, y); wr(t + 0x28, w); wr(t + 0x2C, h); wr(t + 0x38, 3); wr(t + 0x3C, 5);
}
void sub_00A46BC0(void) { event *e = record(1); e->arg[0] = g_ecx; wr(g_ecx + 0xE8, 0); wr(P_OPENING, 0); meddle(); clobber(); RETURN(0); }
void sub_00878FD0(void) { event *e = record(2); e->arg[0] = rd(g_esp + 4); const uint32_t p = spare(e->arg[0]); clobber(); g_eax = p; RETURN(0); }
static void block_made(uint32_t kind)
{
    event *e = record(kind); const uint32_t b = g_ecx, used = made_up(3) & 1 ? 0x80 - (made_up(4) & 7) - 1 : 0, room = used ? 8 : 16; e->arg[0] = b;
    wr(b + 4, made_up(5)); wr(b + 8, used); wr(b + 12, 1); wr(b + 0x10, spare(room * 128) - used * 128); meddle(); clobber(); g_eax = b; RETURN(0);
}
void sub_00A47F40(void) { block_made(3); }
void sub_00A47F70(void) { block_made(4); }
void sub_008C6150(void) { event *e = record(5); e->arg[0] = g_ecx; clobber(); RETURN(0); }
void sub_008C61D0(void) { event *e = record(6); e->arg[0] = g_ecx; e->arg[1] = rd(g_esp + 4); clobber(); RETURN(4); }
void sub_00A46F80(void)
{
    const uint32_t w = rd(P_WHITE); const int alive = w && !(memory[w + 0x3B] & 0x80);
    if (!alive) { record(7); wr(P_WHITE, SPARE_WHITE); meddle(); void_fpu_cmp = (int)(made_up(4) & 3) - 1; }
    g_ecx = made_up(2); g_edx = made_up(3); g_eax = rd(P_WHITE); RETURN(0);
}
void sub_00C38AA0(void) { event *e = record(8); const uint32_t t = g_ecx; e->arg[0] = t; e->arg[1] = rd(g_esp + 4); dress_texture(t, rd(g_esp + 4), 0, 0, 64, 64, 0, 0xFFFFFFFFu, 0, 0); meddle(); clobber(); g_eax = t; RETURN(12); }
void sub_00C35CE0(void) { event *e = record(9); const uint32_t key = rd(rd(g_esp + 4)), begin = rd(P_TABLE + 4), n = (rd(P_TABLE + 8) - begin) / 4, at = begin + 4 * (key % n), node = spare(16); e->arg[0] = key; wr(node, rd(at)); wr(node + 4, key); wr(at, node); clobber(); g_eax = node + 8; RETURN(4); }
void sub_00497CB0(void) { event *e = record(10); e->arg[0] = g_ecx; e->arg[1] = rd(g_esp + 4); wr(g_ecx, rd(g_esp + 4)); clobber(); RETURN(4); }
static void needs_other(void) { event *e = record(11); const uint32_t o = g_ecx; e->arg[0] = o; meddle(); clobber(); g_eax = (g_eax & ~0xFFu) | memory[o + 0x21]; RETURN(0); }
static void update(void) { event *e = record(12); const uint32_t o = g_ecx; e->arg[0] = o; e->arg[1] = rd(o + 0x10); wr(o + 0x14, rd(o + 0x28)); memory[o + 0x20] = 0; if (rd(o + 0x2C) & 1) wr(o + 4, rd(o + 4) - 1); meddle(); clobber(); RETURN(0); }
static void mark_other(void) { event *e = record(13); e->arg[0] = g_ecx; meddle(); clobber(); RETURN(0); }

/* ----------------------------------------------------------- a random case */
static uint32_t textures[8], caches[2]; static unsigned texture_count; static float clip_box[4]; static int whole, wild;
static uint32_t make_cache(uint32_t frame)
{
    const uint32_t c = make(0x40), n = 5, tiles = make(n * 44), heads = make(32); wr(c + 4, one_in(12) ? 0x80000003u : 3); wr(c + 0xC, tiles); wr(c + 0x20, frame); wr(c + 0x2C, heads);
    for (uint32_t i = 0; i < 8; ++i) wr(heads + 4 * i, rnd(n));
    for (uint32_t i = 0; i < n; ++i) { const uint32_t t = tiles + 44 * i; wr(t, rnd(2)); wr(t + 4, rnd(2)); wr(t + 0x14, (i + n - 1) % n); wr(t + 0x18, (i + 1) % n); wr(t + 0x1C, i + 1 < n && one_in(2) ? i + 1 : 0xFFFFFFFFu); wr(t + 0x24, one_in(2) ? frame : frame - 1); }
    return c;
}
static uint32_t make_texture(uint32_t frame)
{
    static const uint32_t sizes[] = {16, 32, 64, 128, 256, 512, 1024, 2048, 100, 37, 1, 0, 3000};
    const uint32_t t = make(0x50), atlas = make(0x20), w = sizes[one_in(4) ? rnd(13) : rnd(8)], h = sizes[one_in(4) ? rnd(13) : rnd(8)]; wr(atlas + 0x14, w); wr(atlas + 0x18, h);
    const int alone = one_in(3); uint32_t x = alone ? 0 : rnd(512), y = alone ? 0 : rnd(512); if (one_in(300)) x = (uint32_t)next64(); if (one_in(300)) y = 0xFFFFFF00u + rnd(512);
    dress_texture(t, atlas, x, y, alone ? w : rnd(256), alone ? h : rnd(256), one_in(3) ? 0 : caches[rnd(2)], one_in(5) ? 0xFFFFFFFFu : rnd(5), one_in(2) ? frame : frame - 1, one_in(15));
    if (!alone && !one_in(12)) { const uint32_t node = make(16), begin = rd(P_TABLE + 4), n = (rd(P_TABLE + 8) - begin) / 4, at = begin + 4 * (atlas % n), name = one_in(15) ? 0 : make(0x50); wr(node, rd(at)); wr(node + 4, atlas); wr(node + 8, name); wr(at, node); if (name) dress_texture(name, atlas, 0, 0, w, h, 0, 0xFFFFFFFFu, 0, 0); if (name && one_in(12)) wr(name + 0x38, 0x80000003u); }
    if (texture_count < 8) textures[texture_count++] = t; return t;
}
static void make_batch(uint32_t b)
{
    static const float units[] = {1.0f, 0.125f, 0.125f, 0.0f}; wr(b + 4, one_in(60) ? 8 : (rnd(3) == 2 ? 12 : rnd(2) * 4) | (one_in(2) ? 0x30 : 0)); wrf(b + 0xEC, one_in(40) ? odd_float() : units[rnd(4)]); wrf(b + 0xF0, unit()); wrf(b + 0xF4, unit());
    wr(b + 0xE4, one_in(3) ? 0 : textures[rnd(texture_count)]);
    if (!one_in(3)) { const uint32_t v = make(0x20), used = one_in(2) ? 0x80 - rnd(6) : rnd(20), left = 0x80 - used > 16 ? 16 : 0x80 - used; wr(b + 0xE8, v); wr(v + 8, used); wr(v + 0x10, one_in(400) && left ? 0u - used * 128 : make(left * 128 + 16) - used * 128); }
}
static float place_x(int axis) { float v = (unit() - 0.2f) * (axis ? 900.0f : 1200.0f); if (one_in(3)) v = clip_box[axis + 2 * rnd(2)] + (one_in(2) ? 0.0f : (float)rnd(40) - 20.0f); return whole ? floorf(v) : v; }
static void make_record(uint32_t r)
{
    float v[8]; const float across = one_in(8) ? unit() * 900.0f : 1.0f + unit() * 60.0f, down = one_in(8) ? unit() * 700.0f : 1.0f + unit() * 40.0f;
    v[0] = place_x(0); v[1] = place_x(1); v[2] = whole ? floorf(across) : across; v[3] = whole ? floorf(down) : down; v[4] = (float)rnd(200); v[5] = (float)rnd(200);
    const float grow_x = one_in(2) ? 1.0f : 0.4f + unit(), grow_y = one_in(2) ? 1.0f : 0.4f + unit(); v[6] = v[4] + (whole ? floorf(v[2] * grow_x) : v[2] * grow_x); v[7] = v[5] + (whole ? floorf(v[3] * grow_y) : v[3] * grow_y);
    if (one_in(6)) for (int i = 4; i < 8; ++i) v[i] = unit() * 300.0f;
    if (one_in(12)) { v[0] += v[2]; v[2] = -v[2]; } if (one_in(12)) { v[1] += v[3]; v[3] = -v[3]; }
    if (one_in(20)) { const int a = rnd(2); v[6 + a] = v[4 + a]; } if (one_in(20)) { const int a = rnd(2); const float s = v[4 + a]; v[4 + a] = v[6 + a]; v[6 + a] = s; }
    if (one_in(30)) v[2 + rnd(2)] = one_in(2) ? 0.0f : unit() * 1e-6f; if (one_in(20)) v[2 + rnd(2)] = 1.0f + rnd(3);
    if (one_in(25)) for (int i = 0; i < 8; ++i) v[i] = -v[i];
    if (one_in(40)) v[rnd(4) + 4] = one_in(2) ? -0.0f : 0.0f;
    if (one_in(60)) { const int a = rnd(2); v[a] = clip_box[a]; v[2 + a] = 1e-15f * unit(); v[4 + a] = unit() * 1e-4f; v[6 + a] = v[4 + a] + unit() * 1e-9f; }
    if (one_in(60)) { const int a = rnd(2); v[4 + a] *= one_in(2); v[6 + a] = v[4 + a] + (one_in(2) ? 1e-3f : 1e-39f); }
    if (wild && one_in(3)) for (int i = 1 + rnd(3); i; --i) v[rnd(8)] = one_in(3) ? (unit() - 0.5f) * 4e6f : odd_float();
    for (int i = 0; i < 8; ++i) wrf(r + 4 * i, v[i]); wr(r + 0x20, (uint32_t)next64());
}
/* recorded lists: a text's records with its texture's block, depth and place on its layout */
static uint8_t *lists; static uint32_t list_at[4096], list_count, list_next; static int all_fresh;
static void load_lists(const char *path) { FILE *f = fopen(path, "rb"); if (!f) exit(4); fseek(f, 0, SEEK_END); const long n = ftell(f); rewind(f); lists = malloc(n); fread(lists, 1, n, f); fclose(f); for (long at = 0; at < n;) { uint32_t k; memcpy(&k, lists + at + 36, 4); list_at[list_count++] = (uint32_t)at; at += 40 + 36 * k; } }
static uint32_t random_case(void)
{
    arena_top = ARENA + 0x100; texture_count = 0; const uint32_t tick = 1000 + rnd(100000), frame = 500 + rnd(1000); wr(P_TICK, tick); wr(P_FRAME, frame); memory[P_ANY] = one_in(3); memory[P_FLOAT] = one_in(3); wr(P_OPENING, rnd(9));
    wr(OFFSETS + 4, 0x30); v_texture_marks[0] = OFFSETS + 0x20; v_texture_marks[1] = OFFSETS + 0x30; wr(OFFSETS + 0x20, V_MARK); wr(OFFSETS + 0x30, VA_MARK);
    wild = one_in(6); whole = one_in(2); const uint32_t buckets = 1 + rnd(11), table = make(4 * buckets); wr(P_TABLE + 4, table); wr(P_TABLE + 8, table + 4 * buckets); caches[0] = make_cache(frame); caches[1] = make_cache(frame);
    for (unsigned n = 1 + rnd(3); n; --n) make_texture(frame);
    dress_texture(SPARE_WHITE, make(0x20), 0, 0, 4, 4, 0, 0xFFFFFFFFu, frame, 0); wr(rd(SPARE_WHITE + 0x1C) + 0x14, 4); wr(rd(SPARE_WHITE + 0x1C) + 0x18, 4); { const uint32_t w = one_in(4) ? make_texture(frame) : SPARE_WHITE; wr(P_WHITE, one_in(12) ? 0 : w); if (w != SPARE_WHITE && one_in(6)) { --texture_count; wr(w + 0x38, 0x80000003u); if (!texture_count) make_texture(frame); } }
    clip_box[0] = one_in(2) ? 0.0f : unit() * 300.0f; clip_box[1] = one_in(2) ? 0.0f : unit() * 300.0f; clip_box[2] = clip_box[0] + unit() * 1000.0f; clip_box[3] = clip_box[1] + unit() * 700.0f; if (whole) for (int i = 0; i < 4; ++i) clip_box[i] = floorf(clip_box[i]);
    if (one_in(40)) { clip_box[0] = clip_box[1] = -1e9f; clip_box[2] = clip_box[3] = 1e9f; } if (wild && one_in(5)) clip_box[rnd(4)] = odd_float();
    const uint32_t scene = make(0x210), offset = make(8), clip = make(16); make_batch(scene + 0xC); make_batch(scene + 0x108); wr(scene + 0x204, one_in(3) ? 0 : scene + (one_in(2) ? 0xC : 0x108));
    for (int i = 0; i < 4; ++i) wrf(clip + 4 * i, clip_box[i]); for (int i = 0; i < 2; ++i) wrf(offset + 4 * i, one_in(3) ? 0.0f : one_in(3) ? unit() * 100.0f : (float)rnd(400) - 50.0f); if (wild && one_in(5)) wrf(offset + 4 * rnd(2), odd_float());
    const uint32_t n = one_in(20) ? 0 : 1 + rnd(one_in(3) ? 14 : 5), records_ = make(36 * n + 36), list = make(16); for (uint32_t i = 0; i < n; ++i) make_record(records_ + 36 * i);
    wr(list, records_); wr(list + 4, one_in(300) ? records_ - 36 * rnd(3) : records_ + 36 * n + (one_in(200) ? rnd(35) : 0)); { const float depth[] = {0.0f, -0.0f, 1.0f, 0.5f, 0.25f}; wrf(list + 0xC, wild && one_in(8) ? odd_float() : depth[rnd(5)]); }
    uint32_t holder = 0;
    if (!one_in(5)) {
        holder = make(0x40); const uint32_t v = make(0x30), good = textures[rnd(texture_count)]; wr(v + 0x1C, one_in(5) ? VA_NEEDS : V_NEEDS); wr(v + 0x20, VA_UPDATE); wr(holder, v); wr(holder + 4, one_in(30) ? 0 : 1 + rnd(4)); wr(holder + 0xC, one_in(4) ? tick - 1 : tick); wr(holder + 0x10, rnd(99));
        wr(holder + 0x14, good); wr(holder + 0x28, good); memory[holder + 0x20] = one_in(2); memory[holder + 0x21] = one_in(2); wr(holder + 0x2C, one_in(30));
        if (one_in(10)) wr(holder + 0x14, 0); else if (one_in(10)) { const uint32_t dead = make(0x50); dress_texture(dead, make(0x20), 0, 0, 1, 1, 0, 0xFFFFFFFFu, 0, 0); wr(dead + 0x38, 0x80000000u); wr(holder + 0x14, dead); }
        if (one_in(3)) wr(scene + 0xF0, good), wr(scene + 0x1EC, good);
    }
    uint32_t kept = n;
    if (lists) {
        const uint8_t *l = lists + list_at[list_next++ % list_count]; uint32_t h[10]; float own[2]; memcpy(h, l, 40); memcpy(own, h + 7, 8);
        const uint32_t most = all_fresh ? 0x70 : 14, skip = h[9] > most ? rnd(h[9] - most + 1) : 0; if (h[9] > most) h[9] = most;      /* what the vertex blocks here have room for */
        const uint32_t to = make(36 * h[9] + 36), t = holder ? rd(holder + 0x28) : 0; memcpy(memory + to, l + 40 + 36 * skip, 36 * h[9]); wr(list, to); wr(list + 4, to + 36 * h[9]); wr(list + 0xC, h[0]); kept = 0;
        if (t) { memcpy(memory + t + 0x20, h + 1, 16); wr(rd(t + 0x1C) + 0x14, h[5]); wr(rd(t + 0x1C) + 0x18, h[6]); wr(holder + 0x14, t); }
        if (all_fresh || one_in(2)) { wrf(clip, 0); wrf(clip + 4, 0); wrf(clip + 8, 1200); wrf(clip + 12, 800); } wrf(offset, own[0] + rnd(700)); wrf(offset + 4, own[1] + rnd(600));
        if (all_fresh && t) {      /* the usual run: everything of this frame, the batch open with this texture */
            const uint32_t batch = scene + (rdf(list + 0xC) == 0.0f ? 0xC : 0x108), v = make(0x20), names = make(0x50), begin = rd(P_TABLE + 4), atlas = rd(t + 0x1C), node = make(16), at = begin + 4 * (atlas % ((rd(P_TABLE + 8) - begin) / 4));
            dress_texture(names, atlas, 0, 0, h[5], h[6], 0, 0xFFFFFFFFu, frame, 0); wr(node, rd(at)); wr(node + 4, atlas); wr(node + 8, names); wr(at, node); wr(t + 0x18, frame); wr(t + 0x10, 0xFFFFFFFFu); wr(t + 8, v_texture_marks[0]); wr(holder + 4, 2); wr(holder + 0xC, tick);
            wr(scene + 0x204, batch); wr(batch + 4, 0); wr(batch + 0xE4, h[1] || h[2] || h[3] != h[5] || h[4] != h[6] ? names : t); wr(batch + 0xE8, v); wr(v + 8, rnd(0x78 - h[9])); wr(v + 0x10, make(0x4010)); memory[P_ANY] = 0; memory[P_FLOAT] = 0;
        }
    }
    change_count = 0; change_rate = one_in(3) && !all_fresh ? 70 : 0;
#define CHANGE(a, v) (changes[change_count].va = (a), changes[change_count++].value = (v))
#define CHANGEF(a, v) do { const float f_ = (v); uint32_t w_; memcpy(&w_, &f_, 4); CHANGE(a, w_); } while (0)
    if (change_rate) for (int i = 0; i < 20; ++i) switch (rnd(8)) {
        case 0: CHANGEF(offset + 4 * rnd(2), (float)rnd(60)); break;
        case 1: CHANGEF(clip + 4 * rnd(4), clip_box[rnd(4)] + rnd(50)); break;
        case 2: CHANGE(P_FRAME, frame + rnd(2)); break;
        case 3: CHANGE(textures[rnd(texture_count)] + 0x20 + 4 * rnd(4), rnd(300)); break;
        case 4: CHANGE(P_FLOAT & ~3u, rnd(2) ? 0x01010101u * rnd(2) : 0); break;
        case 5: if (kept) CHANGEF(records_ + 36 * rnd(n) + 4 * rnd(8), (float)rnd(300)); break;
        case 6: CHANGE(caches[rnd(2)] + 0x20, frame + rnd(2)); break;
        case 7: CHANGE(P_ANY, rnd(2)); break;
    }
    const uint32_t args[5] = {RECOMP_RETADDR, holder, list, offset, clip}; for (int i = 0; i < 5; ++i) wr(ENTRY + 4 * i, args[i]);
    spare_from = make(SPARE); memset(memory + spare_from, 0xEE, SPARE); return scene;
}
/* -------------------------------------------------------------- one case */
static void_fn quads_entry; static unsigned long long compared, total_events, quiet; static FILE *dump_file; static unsigned dump_left;
static int run(uint64_t number, uint32_t scene)
{
    state first, after[2]; state_random(&first, ENTRY); first.r[1] = scene; const uint32_t list = rd(ENTRY + 8); (void)list;
    room(); copy_out(image_start); seen_count[0] = seen_count[1] = 0;
    side = 0; spare_top = spare_from; state_set(&first); sub_00C1C100(); state_get(&after[0]); copy_out(image_oracle);
    copy_in(image_start); side = 1; spare_top = spare_from; state_set(&first); quads_entry(); state_get(&after[1]);
    static const char *const names[] = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"};
    const char *wrong = NULL; char text[200];
    for (unsigned i = 0; i < seen_count[0] && i < seen_count[1] && !wrong; ++i) if (memcmp(&seen[0][i], &seen[1][i], sizeof(event))) { snprintf(text, sizeof text, "event %u: kind %u/%u ecx %08X/%08X digest %d", i, seen[0][i].kind, seen[1][i].kind, seen[0][i].arg[0], seen[1][i].arg[0], seen[0][i].digest == seen[1][i].digest); wrong = text; }
    if (!wrong && seen_count[0] != seen_count[1]) { snprintf(text, sizeof text, "events %u/%u", seen_count[0], seen_count[1]); wrong = text; }
    if (!wrong) { const uint32_t at = difference(STACK_LOW, after[0].r[4]); if (at) { snprintf(text, sizeof text, "memory %08X is %08X", at & ~3u, rd(at & ~3u)); wrong = text; } }
    for (int i = 0; i < 8 && !wrong; ++i) if (after[0].r[i] != after[1].r[i]) { snprintf(text, sizeof text, "%s %08X/%08X", names[i], after[0].r[i], after[1].r[i]); wrong = text; }
    if (!wrong && (after[0].cmp != after[1].cmp || after[0].top != after[1].top || after[0].cw != after[1].cw || after[0].sw != after[1].sw || memcmp(after[0].masks, after[1].masks, 16) || memcmp(after[0].mm, after[1].mm, 64) || memcmp(after[0].xmm, after[1].xmm, sizeof g_xmm))) { snprintf(text, sizeof text, "x87 cmp %d/%d top %d/%d", after[0].cmp, after[1].cmp, after[0].top, after[1].top); wrong = text; }
    if (wrong && watched != ~0u) for (unsigned i = watched > 8 ? watched - 8 : 0; i <= watched + 1; ++i) printf("  %u: %u %08X %08X | %u %08X %08X\n", i, seen[0][i].kind, seen[0][i].arg[0], seen[0][i].arg[1], seen[1][i].kind, seen[1][i].arg[0], seen[1][i].arg[1]);
    if (wrong && watched != ~0u) { size_t n = 0; int shown = 0; for (unsigned i = 0; i < region_count; ++i) { for (uint32_t k = 0; k < regions[i].end - regions[i].start; k += 4) if (regions[i].start + k < STACK_LOW && shown < 16 && memcmp(memory + regions[i].start + k, image_oracle + n + k, 4)) { uint32_t v; float f; memcpy(&v, image_oracle + n + k, 4); memcpy(&f, &v, 4); printf("  %08X is %08X (%.9g), not %08X (%.9g)\n", regions[i].start + k, rd(regions[i].start + k), rdf(regions[i].start + k), v, f); ++shown; } n += regions[i].end - regions[i].start; }
        const uint32_t l = rd(ENTRY + 8), o = rd(ENTRY + 12), c = rd(ENTRY + 16); printf("  offset %.9g %.9g clip %.9g %.9g %.9g %.9g float uv %u\n", rdf(o), rdf(o + 4), rdf(c), rdf(c + 4), rdf(c + 8), rdf(c + 12), memory[P_FLOAT]); for (uint32_t r = rd(l); r < rd(l + 4); r += 36) { printf("  "); for (int i = 0; i < 8; ++i) printf(" %.9g", rdf(r + 4 * i)); printf("\n"); } }
    if (wrong) { printf("FAIL case %llu: %s (cw %04X, records %d, events %u)\n", (unsigned long long)number, wrong, first.cw, (int)(rd(rd(ENTRY + 8) + 4) - rd(rd(ENTRY + 8))) / 36, seen_count[0]); return 1; }
    if (dump_file && dump_left && !seen_count[0] && first.cw == 0x0C7F) {
        --dump_left; const uint32_t head[2] = {RECOMP_X87_SLOTS, region_count}; fwrite(head, 4, 2, dump_file); size_t n = 0;
        for (int k = 0; k < 2; ++k) { const state *s = k ? &after[0] : &first; const uint32_t w[14] = {s->r[0], s->r[1], s->r[2], s->r[3], s->r[4], s->r[5], s->r[6], s->r[7], (uint32_t)s->cmp, (uint32_t)s->top, s->bias, s->sw, s->cw, s->backedges}; fwrite(w, 4, 14, dump_file); }
        for (unsigned i = 0; i < region_count; ++i) { const uint32_t size = regions[i].end - regions[i].start; fwrite(&regions[i], 4, 2, dump_file); fwrite(image_start + n, 1, size, dump_file); fwrite(image_oracle + n, 1, size, dump_file); n += size; }
    }
    ++compared; total_events += seen_count[0]; quiet += !seen_count[0]; return 0;
}
int main(int argc, char **argv)
{
    uint64_t cases = 1000, start = 1; int print_cover = 0; GetCurrentDirectoryA(MAX_PATH, data_folder);
    for (int i = 1; i < argc; ++i) { if (!strncmp(argv[i], "cases=", 6)) cases = strtoull(argv[i] + 6, 0, 10); if (!strncmp(argv[i], "start=", 6)) start = strtoull(argv[i] + 6, 0, 10); if (!strcmp(argv[i], "cover")) print_cover = 1; if (!strncmp(argv[i], "record=", 7)) load_lists(argv[i] + 7); if (!strcmp(argv[i], "fresh")) all_fresh = 1; if (!strncmp(argv[i], "watch=", 6)) watched = (unsigned)strtoul(argv[i] + 6, 0, 10);
        if (!strncmp(argv[i], "dump=", 5)) dump_file = fopen(argv[i] + 5, "wb"); if (!strncmp(argv[i], "dumps=", 6)) dump_left = (unsigned)strtoul(argv[i] + 6, 0, 10); }
    machine(); commit(ARENA, ARENA_END); commit(STACK_LOW, STACK_TOP); commit(0, 0x10000); load_file("../image.bin", 0x00400000);
    void_dispatch_add(0x00C1C100u, sub_00C1C100); void_ui_quads_native_init(); quads_entry = void_dispatch_find(0x00C1C100u);
    void_dispatch_add(V_NEEDS, sub_00C68520); void_dispatch_add(V_MARK, sub_00C38BC0); void_dispatch_add(VA_NEEDS, needs_other); void_dispatch_add(VA_UPDATE, update); void_dispatch_add(VA_MARK, mark_other);
    int failed = 0;
    for (uint64_t n = start; n < start + cases && failed < 5; ++n) {
        rng = n * 0x9E3779B97F4A7C15ull + 1; next64(); next64(); memset(memory + ENTRY - 0x1000, 0xA5, 0x1000); const uint32_t scene = random_case(); region_count = 0;
#define REGION(a, b) (regions[region_count].start = (a), regions[region_count++].end = (b))
        REGION(ARENA, arena_top); REGION(P_TICK & ~15u, (P_TICK & ~15u) + 0x10); REGION(P_FRAME & ~15u, (P_FRAME & ~15u) + 0x40); REGION(P_ANY & ~15u, (P_ANY & ~15u) + 0x10); REGION(P_OPENING & ~15u, (P_OPENING & ~15u) + 0x20); REGION(ENTRY - 0x1000, STACK_TOP);
        digest_from = ARENA; digest_to = arena_top; failed += run(n, scene);
    }
    if (dump_file) fclose(dump_file);
    printf("%s %llu cases, %llu events, %llu without a guest call; %s\n", failed ? "FAILED" : "PASS", compared, total_events, quiet, last_log);
    if (print_cover) for (int i = 0; i < 96; ++i) if (covered[i]) printf("cover %d %u\n", i, covered[i]);
    return failed != 0;
}
'''


def quads_probe(edition):
    defines = "#define OFFSETS 0x20000000u\n#define SPARE_WHITE 0x20000080u\n"
    return base.Probe(edition, quads_map, SOURCE, BODIES, address_map(edition), folder(edition), "00C1C100", PROBE, defines)


def record_lists(edition, path):
    """The rectangle lists the battle's texts keep (CMLTextObject +0x60, +0x70), from the edition's memory dump; None without one."""
    analysis = ROOT / "build/relay-gen129/an"
    dumps = sorted((base.DUMPS / f"{edition}-battle").glob("attempt-*/battle.mem"), key=lambda p: p.stat().st_mtime)
    if not dumps or not (analysis / "census.py").is_file():
        return None
    if path.is_file() and path.stat().st_mtime > dumps[-1].stat().st_mtime:
        return path
    sys.path.insert(0, str(analysis))
    import census
    import numpy as np
    m, im = census.Memory(dumps[-1]), base.image(edition)
    u = m.u32
    table = [v for v in base.pick_map.vtables(im, ".?AVCMLTextObject@@") if im.u32(im.u32(v - 4) + 4) == 0][0]
    out, total = [], 0
    for va, data in m.parts:
        words = np.frombuffer(data[:len(data) & ~3].tobytes(), "<u4")
        for i in np.nonzero(words == table)[0]:
            o = va + 4 * int(i)
            if im.in_image(o):
                continue
            try:
                texture = u(u(o + 0x80) + 0x14)
                atlas = u(texture + 0x1C)
                block = m.read(texture + 0x20, 16) + m.read(atlas + 0x14, 8)
                for l in (0x60, 0x70):
                    begin, end = u(o + l), u(o + l + 4)
                    if begin and 0 < end - begin < 36 * 400 and (end - begin) % 36 == 0:
                        out.append(m.read(o + l + 0xC, 4) + block + m.read(o + 0x54, 8) + ((end - begin) // 36).to_bytes(4, "little") + m.read(begin, end - begin))
                        total += (end - begin) // 36
            except (KeyError, IndexError, ValueError, TypeError):
                continue
    if total < 300:
        return None
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(b"".join(out))
    return path


BRANCHES = (
    ("an odd record", "< limit))) {\n", "< limit))) {\n        cover(1);\n"),
    ("a thin one", "{ original_quad(q, record); return; }\n        if (last) {", "{ cover(2); original_quad(q, record); return; }\n        if (last) {"),
    ("clipped away", "        if (last) {\n            const double w", "        cover(3);\n        if (last) {\n            const double w"),
    ("clipped in part", "        const uq_d2 p0 = wide(low(p))", "        cover(4);\n        const uq_d2 p0 = wide(low(p))"),
    ("no texture", "        a = (uq_d2){1.0, 1.0};", "        cover(5);\n        a = (uq_d2){1.0, 1.0};"),
    ("magnified", "        const uq_d2 k = chop2(", "        cover(6);\n        const uq_d2 k = chop2("),
    ("a run the original has to make", "if (!run_ready(q)) {", "if (!run_ready(q)) { cover(8);"),
    ("the white texture made", "            guest_call(q, sub_00A46F80);", "            cover(9);\n            guest_call(q, sub_00A46F80);"),
    ("another mark", "!= UQ_TOUCH) return 0;", "!= UQ_TOUCH) { cover(10); return 0; }"),
    ("a place far away", ">= 1u << 20) return 0;", ">= 1u << 20) { cover(11); return 0; }"),
    ("the texture asked for", "        guest_call(q, sub_00C31860);", "        cover(12);\n        guest_call(q, sub_00C31860);"),
    ("a whole texture", "== block[5]) return texture;", "== block[5]) { cover(13); return texture; }"),
    ("not in the table", "    if (!node) return 0;", "    if (!node) { cover(14); return 0; }"),
    ("its object gone", "    return gone(name) ? 0 : name;", "    if (gone(name)) cover(15);\n    return gone(name) ? 0 : name;"),
    ("marked in the cache", "    return ld32(ld32(cache + 0xC)", "    cover(16);\n    return ld32(ld32(cache + 0xC)"),
    ("a new batch", "        guest_call(q, sub_00A47100);", "        cover(17);\n        guest_call(q, sub_00A47100);"),
    ("the unit alone", "        } else {\n            memcpy(GPTR(batch + 0xF0)", "        } else {\n            cover(18);\n            memcpy(GPTR(batch + 0xF0)"),
    ("16-bit uv", "    if (!float_uv) {\n", "    if (!float_uv) {\n        cover(19);\n"),
    ("float uv", "        const uq_d2 scale = {", "        cover(20);\n        const uq_d2 scale = {"),
    ("no vertex memory", "    if (!at) return;", "    if (!at) { cover(21); return; }"),
    ("the original from the start", "== 8u) { next_quads(); return; }", "== 8u) { cover(22); next_quads(); return; }"),
    ("the other batch flushed", "        guest_call(&q, sub_00A46BC0);", "        cover(23);\n        guest_call(&q, sub_00A46BC0);"),
    ("another question", "                guest_call(&q, void_resolve(needs));", "                cover(24);\n                guest_call(&q, void_resolve(needs));"),
    ("the holder brought up to date", "st32(holder + 0x10, ld32(holder + 0x10) + 1);", "st32(holder + 0x10, ld32(holder + 0x10) + 1); cover(25);"),
    ("the holder's texture gone", "    if (gone(ld32(holder + 0x14))) {", "    if (gone(ld32(holder + 0x14))) { cover(26);"),
    ("an empty list", "    if (count <= 0) eax", "    if (count <= 0) cover(27);\n    if (count <= 0) eax"),
    ("the holder released", "            guest_call(&q, sub_008C61D0);", "            cover(28);\n            guest_call(&q, sub_008C61D0);"),
)
MUTANTS = {
    # the control word 0x0C7F is 24 bits, chopped: neither double precision nor rounding to nearest will do, in any lane
    "double precision": ("return fp_bits_and(v, UQ_CHOP);", "return v;"),
    "nearest": ("return fp_bits_and(v, UQ_CHOP);", "return (double)(float)v;"),
    "double precision lanes": ("return (uq_d2)((uq_i2)v & (uq_i2){(int64_t)UQ_CHOP, (int64_t)UQ_CHOP});", "return v;"),
    "nearest lanes": ("return (uq_d2)((uq_i2)v & (uq_i2){(int64_t)UQ_CHOP, (int64_t)UQ_CHOP});", "return __builtin_convertvector(__builtin_convertvector(v, uq_f2), uq_d2);"),
    "one lane": ("return (uq_d2)((uq_i2)v & (uq_i2){(int64_t)UQ_CHOP, (int64_t)UQ_CHOP});", "return (uq_d2)((uq_i2)v & (uq_i2){(int64_t)UQ_CHOP, -1});"),
    "sum not chopped": ("narrow(chop2(wide(low(r)) + wide(high(r))))", "narrow(wide(low(r)) + wide(high(r)))"),
    "move in float": ("narrow(chop2(wide(low(corners)) + move))", "(low(corners) + low(q->move))"),
    "corners": ("(back, forth, 0, 1, 6, 7)", "(back, forth, 0, 1, 2, 3)"),
    "clip side": ("pick4(q->most < p, q->most, p)", "p"),
    "clip order": ("const uq_f4 d = pick4(q->least < c, c, q->least);", "const uq_f4 d = pick4(p < q->least, q->least, c);"),
    "thin": ("if (size[0] > 0.0f && size[1] > 0.0f) {", "if (0) {"),
    "height cmp": ("w > 0.0 ? FPU_CMP(chop((double)d[3] - d[1]), 0.0) : FPU_CMP(w, 0.0)", "FPU_CMP(w, 0.0)"),
    "uv kept": ("if (!all4(d == p)) {", "if (0) {"),
    "v step not a float": ("step = (uq_d2){step[0], (double)(float)step[1]};", "step[1] = chop(step[1] * (1.0 + 0x1p-23));"),
    "step not chopped": ("chop2(chop2(b - a) / chop2(p1 - p0))", "(chop2(b - a) / chop2(p1 - p0))"),
    "rounded pixels": ("__builtin_convertvector(__builtin_convertvector(d, uq_i4), uq_f4)", "__builtin_convertvector(__builtin_convertvector(d + 0.5f, uq_i4), uq_f4)"),
    "no white": ("    if (!q->texture) {  ", "    if (0) {  "),
    "one texel": ("(w > texels) & (texels > 0.0) & (w > 1.0)", "(w > texels) & (texels > 0.0)"),
    "no texel": ("(w > texels) & (texels > 0.0) & (w > 1.0)", "(w > texels) & (w > 1.0)"),
    "shrunk too": ("(w > texels) & (texels > 0.0) & (w > 1.0)", "(w != texels) & (texels > 0.0) & (w > 1.0)"),
    "k order": ("chop2(chop2(chop2(chop2(texels - 1.0) / texels) * w) / chop2(w - 1.0))", "chop2(chop2(chop2(chop2(texels - 1.0) * w) / texels) / chop2(w - 1.0))"),
    "k fused": ("chop2(chop2(chop2(b - middle) * k) + middle)", "chop2((chop2(b - middle) * k) + middle)"),
    "lane of k": ("(uq_d2)(((uq_i2)b1 & grown) | ((uq_i2)b & ~grown))", "b1"),
    "place": ("const uq_d2 u = chop2(place + a)", "const uq_d2 u = chop2(a)"),
    "stale place": ("    ++q->calls;\n    q->ready = 0;", "    ++q->calls;"),
    "stale clip": ("                run_look(&q);\n            }", "            }"),
    "full batch": ("|| ld32(vertices + 8) == 0x80u) {", "|| ld32(vertices + 8) >= 0x81u) {"),
    "cmp of h": (": FPU_CMP(h, 1.0);", ": FPU_CMP(v, 1.0);"),
    "mark": ("    if (!touched(texture)) return 0;", ""),
    "size zero": ("(double)(w < 1 ? 1 : w)", "(double)w"),
    "power of two": ("power_of_two(q->block[4]) && power_of_two(q->block[5])", "power_of_two(q->block[4])"),
    "vertex order": ("v1 = __builtin_shufflevector(xy, zz, 0, 3, 4, 5),\n                    v2 = __builtin_shufflevector(xy, zz, 2, 3, 4, 5), v3 = __builtin_shufflevector(xy, zz, 2, 1, 4, 5);\n        const uint64_t",
                     "v1 = __builtin_shufflevector(xy, zz, 2, 1, 4, 5),\n                    v2 = __builtin_shufflevector(xy, zz, 2, 3, 4, 5), v3 = __builtin_shufflevector(xy, zz, 0, 3, 4, 5);\n        const uint64_t"),
    "depth": ("chop(chop((double)depth * 998.0) + 1.0)", "chop((double)depth * 998.0 + 1.0)"),
    "colour late": ("const uint32_t colour = ld32(record + 0x20);", "const uint32_t colour = ld32(record + 0x1C);"),
    "last record": ("} while (++i < count);", "} while (++i < count - 1);"),
}
QUADS_ARM = {"source": SOURCE, "tool": quads_map, "hook": "00C1C100", "init": "void_ui_quads_native_init", "resolve": ("00C68520", "00C38BC0"),
             "own": {"00A46F80": """void CAST(void) { const uint32_t w = MEM32(0x01002B48u); if (!w || (MEM8(w + 0x3B) & 0x80)) __builtin_trap(); g_eax = w; g_esp += 4; }\n"""}}


class UiQuadsNative(unittest.TestCase):
    probes = {}

    def probe(self, edition):
        if edition not in self.probes:
            self.probes[edition] = quads_probe(edition)
        return self.probes[edition]

    def source(self, old=None, new=None):
        text = SOURCE.read_text(encoding="utf-8").replace("\r\n", "\n")
        if old is not None:
            self.assertEqual(text.count(old), 1, old)
            text = text.replace(old, new)
        return text

    def exact(self, edition):
        probe = self.probe(edition)
        done = probe.run(probe.build("exact"), "cases=%d" % CASES[edition])
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertIn("PASS %d cases" % CASES[edition], done.stdout)
        self.assertIn("[ui-quads] original=0", done.stdout)
        print(edition + ":", done.stdout.strip())
        lists = record_lists(edition, folder(edition) / "recorded.bin")
        if lists:
            done = probe.run(probe.build("exact"), "cases=60000", "start=7000000", "record=" + str(lists))
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
            print(edition + " recorded lists:", done.stdout.strip())

    def test_toe(self):
        self.exact("toe")

    def test_vanilla(self):
        self.exact("vanilla")

    def test_hof(self):
        self.exact("hof")

    def test_every_branch(self):
        text = self.source()
        for _, old, new in BRANCHES:
            self.assertEqual(text.count(old), 1, old)
            text = text.replace(old, new)
        text = text.replace("static void_fn next_quads;", "extern void cover(unsigned);\nstatic void_fn next_quads;")
        for edition in EDITIONS:
            probe = self.probe(edition)
            done = probe.run(probe.build("covered", text), "cases=60000", "cover")
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
            counts = {int(a) for a, _ in re.findall(r"cover (\d+) (\d+)", done.stdout)}
            missing = [name for name, _, new in BRANCHES if int(re.search(r"cover\((\d+)\)", new)[1]) not in counts]
            self.assertFalse(missing, missing)

    def test_mutants(self):
        probe = self.probe("toe")
        survived = [name for name, (old, new) in MUTANTS.items()
                    if probe.run(probe.build("mutant-" + name.replace(" ", "-"), self.source(old, new)), "cases=100000").returncode == 0]
        self.assertFalse(survived)
        print("mutants rejected:", ", ".join(MUTANTS))

    def test_marker(self):
        probe = self.probe("toe")
        out = probe.build("marker")
        for content, original in ((b"1", 1), (b"0", 0), (b"", 0)):
            (out / "ui-quads-original").write_bytes(content)
            done = probe.run(out, "cases=200")
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
            self.assertIn(f"[ui-quads] original={original} ", done.stdout)
        (out / "ui-quads-original").unlink()

    def test_proof(self):
        for edition in ("vanilla", "hof"):
            entries = quads_map.entries(edition)
            self.assertEqual(len(entries["reference_addresses"]), 15)
            code = re.sub(r"/\*.*?\*/", "", base.kernel_text(edition, quads_map, SOURCE), flags=re.S)
            left = {m[2].upper() for m in base.ADDRESS.finditer(code)}
            self.assertFalse(left & (set(entries["addresses"]) - set(entries["addresses"].values())))

    def test_arm64_run(self):
        try:
            import elftools, unicorn  # noqa: F401
        except ImportError:
            self.skipTest("unicorn / pyelftools missing")
        for edition in EDITIONS:
            probe = self.probe(edition)
            out = probe.build("exact")
            home = folder(edition) / "arm64-run"
            arm = base.Arm(probe, home, spec=QUADS_ARM, mapping=address_map(edition))
            total = 0
            lists = record_lists(edition, folder(edition) / "recorded.bin")
            for name, extra in (("random", []), ("recorded", ["record=" + str(lists), "fresh"])):
                if extra and lists is None:
                    continue
                path = home / (name + ".cases")
                done = probe.run(out, "cases=9000", "start=9000000", *extra, "dump=" + str(path), "dumps=1500")
                self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
                for i, (before, after, regions) in enumerate(base.arm_cases(path)):
                    self.assertIsNone(base.arm_wrong(arm, before, after, regions, "arm_new", nan=True), (edition, name, i))
                    self.assertIsNone(base.arm_other(arm, before, regions), (edition, name, i))
                    total += 1
                path.unlink()
            print(edition, "ARM64 run:", total, "cases")
            self.assertGreater(total, 2000)

    def test_builds_for_the_phone(self):
        base.phone_build(self, "ui_quads_native.c", quads_map, SOURCE, folder("toe") / "arm64")


if __name__ == "__main__":
    unittest.main()
