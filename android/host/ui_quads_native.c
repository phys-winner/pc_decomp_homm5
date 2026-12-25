/* The interface's quads, NGScene::C2DScene slot 0x20, 0x00C1C100 -> 0x00B0FDC0 -> 0x00A47580 (ToE), natively. Every
 * icon, frame and glyph of a screen goes through it, some thousand a frame: 5.1 % of the game thread in a duel for
 * the clipping and the vertices alone (test tablet, build b16).
 *
 *   thiscall (scene), four stack arguments: holder (its texture +0x14, refreshed by stamp), list (vector of 36-byte
 *   records x y w h, u0 v0 u1 v1, colour; depth at +0xC), offset (float[2]), clip (float[4]); RET 0x10. The depth
 *   chooses one of two batches (+0xC, +0x108); if the other one is open (+0x204) it is flushed. Each record is moved by
 *   the offset, clipped (0x00B0FBB0), its corners cut to whole pixels, its uv drawn in by half a texel where it is
 *   magnified (0x00A47580), and four vertices are written to the batch (0x00A47260, 0x00A47100, 0x00A466B0).
 *
 * What is native: all of that for records with everyday numbers. Left to the original, each as a list of one: a record
 * with a coordinate or uv of 2^20 or more, NaN or infinity; a rectangle thinner than 2^-40; a texture whose size block
 * is not everyday either. A batch without a texture stage ((+4 & 0xC) == 8) and any control word but 0x0C7F run the
 * original from the start.
 *
 * Why it is the same:
 *  - the arithmetic is the x87's under 0x0C7F operation by operation (24 bits, chopped). Where a float operation is used
 *    instead it is exact: whole pixels below 2^22 less a half, their differences, a float times 8.
 *  - a record the clip does not touch keeps its uv: the original adds 0 * step to it, and the step is finite here. (A
 *    uv of -0 becomes +0 there; no later sum can tell.)
 *  - the texture's block (0x00C31860: place and size in its atlas) is made for every record by the original; here once
 *    for a run of records between two guest calls. It depends on nothing the vertices change, and its side effect, the
 *    mark "used in this frame" (0x00C38BC0, 0x00CB0D60), does nothing a second time. It is read here when the mark is
 *    there and the hash table has the texture; else the original makes it.
 *  - the batch is asked for (0x00A47100: texture, room for 0x80 quads) by the same tests; when they do not hold, the
 *    original flushes and opens the next one. Its 1 / size pair (+0xF0, +0xF4) is written once for such a run.
 *  - the constants are literals, proven equal in the three images (tools/ui_quads_native_map.py --check).
 *
 * Contract: identical guest memory but the stack below the final ESP; EAX ECX EDX as the original leaves them, EBX ESI
 * EDI EBP kept, ESP; void_fpu_cmp, the x87 stack and control word. Assumed: the list, the offset and the clip do not lie in
 * the batch's vertex memory. The loop's edges are counted by the records.
 *
 * <data>/ui-quads-original = 1: the original (read once per process). Heroes V 1.6 and Hammers of Fate 2.1 have the same
 * machine code. tests/test_ui_quads_native.py. */
#include "host.h"
#include <string.h>
#include "native_mode.h"

#define UQ_QUADS     0x00C1C100u
#define UQ_TICK      0x00F482ACu   /* the frame's stamp */
#define UQ_NEEDS     0x00C68520u   /* slot 0x1C: byte +0x20 */
#define UQ_TOUCH     0x00C38BC0u   /* NGfx::CTexture (+8) slot 0: used in this frame */
#define UQ_FRAME     0x00F79A50u   /* the frame it marks */
#define UQ_TEXTURES  0x00F79A6Cu   /* hash table: atlas texture -> its object */
#define UQ_FLOAT_UV  0x0100296Fu   /* byte: float uv instead of 16-bit ones */
#define UQ_ANY_SIZE  0x01002968u   /* byte: only sizes of a power of two are scaled */
#define UQ_WHITE     0x01002B48u   /* the texture of records without one */

extern void sub_00A46BC0(void);   /* a batch flushed: thiscall */
extern void sub_00A47100(void);   /* a batch asked for: thiscall (texture, size block), EAX the vertex block, RET 8 */
extern void sub_00A46F80(void);   /* the white texture made: EAX */
extern void sub_00B0FDC0(void);   /* the original's loop: ECX batch, EDX texture, (list, offset, clip, depth, flag), RET 0x14 */
extern void sub_00C31860(void);   /* a texture's object and size block: ECX texture, EDX block, EAX */
extern void sub_008C61D0(void);   /* last strong reference gone: thiscall (mask), RET 4 */

#define UQ_CHOP 0xFFFFFFFFE0000000ull
#define UQ_LIMIT 0x49800000u           /* 2^20f */

typedef double uq_d2 __attribute__((vector_size(16)));
typedef int64_t uq_i2 __attribute__((vector_size(16)));
typedef float uq_f4 __attribute__((vector_size(16)));
typedef uint32_t uq_u4 __attribute__((vector_size(16)));
typedef int32_t uq_i4 __attribute__((vector_size(16)));
typedef uint16_t uq_h4 __attribute__((vector_size(8)));
typedef float uq_f2 __attribute__((vector_size(8)));

static inline uint8_t ld8(uint32_t va) { return *(const uint8_t *)GPTR(va); }
static inline uint32_t ld32(uint32_t va) { uint32_t v; memcpy(&v, GPTR(va), 4); return v; }
static inline float ldf(uint32_t va) { float v; memcpy(&v, GPTR(va), 4); return v; }
static inline void st32(uint32_t va, uint32_t v) { memcpy(GPTR(va), &v, 4); }
static inline void stf(uint32_t va, float v) { memcpy(GPTR(va), &v, 4); }

static inline double chop(double v) { return fp_bits_and(v, UQ_CHOP); }
static inline uq_d2 chop2(uq_d2 v) { return (uq_d2)((uq_i2)v & (uq_i2){(int64_t)UQ_CHOP, (int64_t)UQ_CHOP}); }
static inline uq_d2 wide(uq_f2 v) { return __builtin_convertvector(v, uq_d2); }
static inline uq_f2 narrow(uq_d2 v) { return __builtin_convertvector(v, uq_f2); }
static inline uq_f2 low(uq_f4 v) { return __builtin_shufflevector(v, v, 0, 1); }
static inline uq_f2 high(uq_f4 v) { return __builtin_shufflevector(v, v, 2, 3); }
static inline uq_f4 join(uq_f2 a, uq_f2 b) { return __builtin_shufflevector(a, b, 0, 1, 2, 3); }
static inline int all4(uq_i4 m) { uint64_t b; const uq_h4 h = __builtin_convertvector((uq_u4)m, uq_h4); memcpy(&b, &h, 8); return b == ~0ull; }
static inline uq_f4 pick4(uq_i4 m, uq_f4 a, uq_f4 b) { return (uq_f4)(((uq_i4)a & m) | ((uq_i4)b & ~m)); }

static void_fn next_quads;

static int quads_original(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    return void_native_mode_get(&cache, "ui-quads-original", "[ui-quads] original=%d (cached for this process)");
}

typedef struct {
    uint32_t batch, texture, list, offset, clip, depth, stack;
    uint32_t calls;            /* guest calls made */
    int ready;                 /* what follows holds: no guest call since */
    int everyday;              /* the offset and the clip are */
    int marked;                /* the batch's 1 / size pair is written */
    int float_uv;
    uint32_t name;             /* the texture's object */
    uint32_t block[6];         /* place, end, size in the atlas */
    float z;
    uq_f4 move, least, most;   /* the offset twice; the clip's corners twice */
    uq_d2 place;
    double scale[2];
} quad_run;

/* ------------------------------------------------------------- guest calls */
/* The caller has set void_fpu_cmp and the registers and pushed the arguments. */
static void guest_call(quad_run *q, void_fn fn)
{
    g_esp -= 4;
    st32(g_esp, RECOMP_RETADDR);
    fn();
    ++q->calls;
    q->ready = 0;
}

static inline void push(uint32_t v) { g_esp -= 4; st32(g_esp, v); }

/* An object's base with its counts (0x00C2FE30), and whether it is gone. */
static inline uint32_t base_of(uint32_t p) { return p + ld32(ld32(p + 4) + 4) + 4; }
static inline int gone(uint32_t p) { return !p || (ld8(base_of(p) + 7) & 0x80); }

/* The original for one record. */
static void original_quad(quad_run *q, uint32_t record)
{
    const uint32_t vector = q->stack - 0x10;
    st32(vector, record); st32(vector + 4, record + 36);
    g_esp = vector;
    push(0); push(q->depth); push(q->clip); push(q->offset); push(vector);
    g_ecx = q->batch; g_edx = q->texture;
    guest_call(q, sub_00B0FDC0);
    g_esp = q->stack;
}

/* ------------------------------------------------------------- the texture */
/* Would its mark "used in this frame" change nothing? */
static inline int touched(uint32_t texture)
{
    if (ld32(texture + 0x18) != ld32(UQ_FRAME)) return 0;
    const uint32_t cache = ld32(texture + 0x14), tile = ld32(texture + 0x10);
    if (!cache || (ld8(cache + 7) & 0x80) || tile == 0xFFFFFFFFu) return 1;
    return ld32(ld32(cache + 0xC) + tile * 44u + 0x24) == ld32(cache + 0x20);
}

/* 0x00C31860 where it only reads: the texture's object, or 0 where it has to run. */
static uint32_t texture_read(uint32_t texture, uint32_t block[6])
{
    if (!touched(texture)) return 0;
    const uint32_t atlas = ld32(texture + 0x1C);
    memcpy(block, GPTR(texture + 0x20), 16);
    block[4] = ld32(atlas + 0x14);
    block[5] = ld32(atlas + 0x18);
    if (!block[0] && !block[1] && block[2] == block[4] && block[3] == block[5]) return texture;
    const uint32_t begin = ld32(UQ_TEXTURES + 4), buckets = (uint32_t)((int32_t)(ld32(UQ_TEXTURES + 8) - begin) >> 2);
    if (!buckets) return 0;
    uint32_t node = ld32(begin + 4u * (atlas % buckets));
    while (node && ld32(node + 4) != atlas) node = ld32(node);
    if (!node) return 0;
    const uint32_t name = ld32(node + 8);
    return gone(name) ? 0 : name;
}

/* 0x00A47CF0 */
static int power_of_two(uint32_t v) { uint32_t m = v - 1u; m |= m >> 16; m |= m >> 8; m |= m >> 4; m |= m >> 2; m |= m >> 1; return m + 1u == v; }

/* Everything a run of records shares. 0: this record has to go to the original, which nothing done here disturbs. */
static int run_ready(quad_run *q)
{
    uint32_t texture = q->texture;
    if (!texture) {
        texture = ld32(UQ_WHITE);
        if (gone(texture)) {
            guest_call(q, sub_00A46F80);
            texture = g_eax;
        }
    }
    if (gone(texture)) return 0;                           /* the original reads a block nobody wrote */
    if (ld32(ld32(texture + 8)) != UQ_TOUCH) return 0;     /* another mark, which may count its calls */
    if (ld32(texture + 0x20) >= 1u << 20 || ld32(texture + 0x24) >= 1u << 20) return 0;
    uint32_t name = texture_read(texture, q->block);
    if (!name) {
        const uint32_t block = q->stack - 0x20;
        g_esp = block;
        g_ecx = texture; g_edx = block;
        guest_call(q, sub_00C31860);
        g_esp = q->stack;
        name = g_eax;
        memcpy(q->block, GPTR(block), 24);
    }
    if (!name) return 0;
    q->name = name;
    q->place = (uq_d2){(double)q->block[0], (double)q->block[1]};
    q->float_uv = ld8(UQ_FLOAT_UV);
    float depth;
    memcpy(&depth, &q->depth, 4);
    q->z = (float)chop(chop((double)depth * 998.0) + 1.0);
    q->marked = 0;
    q->ready = 1;
    return 1;
}

static void run_look(quad_run *q)
{
    uq_f4 clip;
    float offset[2];
    memcpy(offset, GPTR(q->offset), 8);
    memcpy(&clip, GPTR(q->clip), 16);
    q->move = (uq_f4){offset[0], offset[1], offset[0], offset[1]};
    q->least = __builtin_shufflevector(clip, clip, 0, 1, 0, 1);
    q->most = __builtin_shufflevector(clip, clip, 2, 3, 2, 3);
    q->everyday = all4(((uq_u4)q->move & 0x7FFFFFFFu) < (uq_u4){UQ_LIMIT, UQ_LIMIT, UQ_LIMIT, UQ_LIMIT}) &&
                  all4(((uq_u4)clip & 0x7FFFFFFFu) < (uq_u4){0x71800000u, 0x71800000u, 0x71800000u, 0x71800000u});   /* 2^100 */
}

/* The batch's vertex block with room for a quad; `block` for the original. */
static uint32_t batch_ask(quad_run *q)
{
    const uint32_t batch = q->batch;
    uint32_t vertices = ld32(batch + 0xE8);
    if (ld32(batch + 0xE4) != q->name || !vertices || ld32(vertices + 8) == 0x80u) {
        const uint32_t block = q->stack - 0x20;
        memcpy(GPTR(block), q->block, 24);
        g_esp = block;
        push(block); push(q->name);
        g_ecx = batch;
        guest_call(q, sub_00A47100);
        g_esp = q->stack;
        q->scale[0] = ldf(batch + 0xF0);
        q->scale[1] = ldf(batch + 0xF4);
        return g_eax;
    }
    if (!q->marked) {
        const float unit = ldf(batch + 0xEC);
        float x = unit, y = unit;
        if (!ld8(UQ_ANY_SIZE) || (power_of_two(q->block[4]) && power_of_two(q->block[5]))) {
            const int32_t w = (int32_t)q->block[4], h = (int32_t)q->block[5];
            x = (float)chop(unit / (double)(w < 1 ? 1 : w));
            y = (float)chop(unit / (double)(h < 1 ? 1 : h));
            stf(batch + 0xF0, x);
            stf(batch + 0xF4, y);
        } else {
            memcpy(GPTR(batch + 0xF0), GPTR(batch + 0xEC), 4);
            memcpy(GPTR(batch + 0xF4), GPTR(batch + 0xEC), 4);
        }
        q->scale[0] = x;
        q->scale[1] = y;
        q->marked = 1;
    }
    return vertices;
}

/* -------------------------------------------------------------- one record */
static void quad(quad_run *q, uint32_t record, int last)
{
    uq_f4 r, t;
    memcpy(&r, GPTR(record), 16);
    memcpy(&t, GPTR(record + 16), 16);
    const uq_u4 limit = {UQ_LIMIT, UQ_LIMIT, UQ_LIMIT, UQ_LIMIT};
    if (!q->everyday || !all4((((uq_u4)r & 0x7FFFFFFFu) < limit) & (((uq_u4)t & 0x7FFFFFFFu) < limit))) {
        original_quad(q, record);
        return;
    }
    /* 0x00B0FBB0: the corners in order, moved, clipped */
    const uq_f4 from = __builtin_shufflevector(r, r, 0, 1, 0, 1);
    const uq_f2 sum = narrow(chop2(wide(low(r)) + wide(high(r))));
    const uq_f4 to = join(sum, sum);
    const uq_i4 back = to < from, forth = from < to;
    const uq_f4 corners = pick4(__builtin_shufflevector(back, forth, 0, 1, 6, 7), to, from);
    const uq_d2 move = wide(low(q->move));
    const uq_f4 p = join(narrow(chop2(wide(low(corners)) + move)), narrow(chop2(wide(high(corners)) + move)));
    const uq_f4 c = pick4(q->most < p, q->most, p);
    const uq_f4 d = pick4(q->least < c, c, q->least);
    const uq_f2 size = high(d) - low(d);
    if (!(size[0] > 0x1p-40f && size[1] > 0x1p-40f)) {
        if (size[0] > 0.0f && size[1] > 0.0f) { original_quad(q, record); return; }
        if (last) {
            const double w = chop((double)d[2] - d[0]);
            void_fpu_cmp = w > 0.0 ? FPU_CMP(chop((double)d[3] - d[1]), 0.0) : FPU_CMP(w, 0.0);
        }
        return;
    }
    uq_d2 a = wide(low(t)), b = wide(high(t));             /* u v of the two corners */
    if (!all4(d == p)) {
        const uq_d2 p0 = wide(low(p)), p1 = wide(high(p));
        uq_d2 step = chop2(chop2(b - a) / chop2(p1 - p0));
        step = (uq_d2){step[0], (double)(float)step[1]};
        a = wide(narrow(chop2(chop2(chop2(wide(low(d)) - p0) * step) + a)));
        b = wide(narrow(chop2(chop2(chop2(wide(high(d)) - p1) * step) + b)));
    }
    if (!q->texture) {                                     /* the middle of the white texture */
        a = (uq_d2){1.0, 1.0};
        b = (uq_d2){2.0, 2.0};
    }
    /* 0x00A47580: whole pixels; the uv drawn in where there are more pixels than texels */
    const uq_f4 pixel = __builtin_convertvector(__builtin_convertvector(d, uq_i4), uq_f4);
    const uq_f2 side = high(pixel) - low(pixel);           /* >= 0: the corners are in order */
    const uq_d2 w = wide(side);
    const uq_d2 texels = wide(narrow((uq_d2)((uq_i2)chop2(b - a) & (uq_i2){INT64_MAX, INT64_MAX})));
    const uq_i2 grown = (w > texels) & (texels > 0.0) & (w > 1.0);
    if (grown[0] | grown[1]) {                             /* w >= 2: the uv stay below 2^23 */
        const uq_d2 k = chop2(chop2(chop2(chop2(texels - 1.0) / texels) * w) / chop2(w - 1.0));
        const uq_d2 middle = wide(narrow(chop2(chop2(a + b) * 0.5)));
        const uq_d2 a1 = wide(narrow(chop2(chop2(chop2(a - middle) * k) + middle)));
        const uq_d2 b1 = wide(narrow(chop2(chop2(chop2(b - middle) * k) + middle)));
        a = (uq_d2)(((uq_i2)a1 & grown) | ((uq_i2)a & ~grown));
        b = (uq_d2)(((uq_i2)b1 & grown) | ((uq_i2)b & ~grown));
    }
    const uint32_t colour = ld32(record + 0x20);
    if (!q->ready) {
        void_fpu_cmp = FPU_CMP(chop((double)d[3] - d[1]), 0.0);
        if (!run_ready(q)) { original_quad(q, record); return; }
    }
    const uint32_t name = ld32(q->batch + 0xE4), open = ld32(q->batch + 0xE8);
    if (last || name != q->name || !open || ld32(open + 8) == 0x80u) {      /* the comparison before what comes */
        const double h = w[1], v = texels[1];
        void_fpu_cmp = !(h > v) ? FPU_CMP(h, v) : !(v > 0.0) ? FPU_CMP(v, 0.0) : FPU_CMP(h, 1.0);
    }
    const uq_d2 place = q->place;
    const int float_uv = q->float_uv;
    const float z = q->z;
    const uint32_t vertices = batch_ask(q);
    /* 0x00A47260 */
    const uint32_t used = ld32(vertices + 8), at = used * 128u + ld32(vertices + 0x10);
    st32(vertices + 8, used + 1u);
    if (!at) return;
    uint8_t *out = GPTR(at);
    const uq_f4 xy = pixel - 0.5f;
    uint32_t bits;
    memcpy(&bits, &z, 4);
    const uq_d2 u = chop2(place + a), v = chop2(place + b);
    if (!float_uv) {
        const uq_f4 zz = (uq_f4)(uq_u4){bits, 0, 0, 0};
        const uq_i4 fixed = __builtin_convertvector(join(narrow(u), narrow(v)) * 8.0f, uq_i4);
        const uq_h4 cut = __builtin_convertvector((uq_u4)fixed, uq_h4);
        uint64_t both;
        memcpy(&both, &cut, 8);
        const uint32_t uv0 = (uint32_t)both, uv2 = (uint32_t)(both >> 32);
        const uq_f4 v0 = __builtin_shufflevector(xy, zz, 0, 1, 4, 5), v1 = __builtin_shufflevector(xy, zz, 0, 3, 4, 5),
                    v2 = __builtin_shufflevector(xy, zz, 2, 3, 4, 5), v3 = __builtin_shufflevector(xy, zz, 2, 1, 4, 5);
        const uint64_t s0 = uv0, s1 = (uv0 & 0xFFFFu) | (uv2 & 0xFFFF0000u), s2 = uv2, s3 = (uv2 & 0xFFFFu) | (uv0 & 0xFFFF0000u), tint = colour;
        memcpy(out, &v0, 16); memcpy(out + 16, &s0, 8); memcpy(out + 24, &tint, 8);
        memcpy(out + 32, &v1, 16); memcpy(out + 48, &s1, 8); memcpy(out + 56, &tint, 8);
        memcpy(out + 64, &v2, 16); memcpy(out + 80, &s2, 8); memcpy(out + 88, &tint, 8);
        memcpy(out + 96, &v3, 16); memcpy(out + 112, &s3, 8); memcpy(out + 120, &tint, 8);
    } else {
        const uq_f4 zz = (uq_f4)(uq_u4){bits, colour, 0, 0};
        const uq_d2 scale = {q->scale[0], q->scale[1]};
        const uq_d2 u1 = {u[0], (double)(float)u[1]}, v1_ = {v[0], (double)(float)v[1]};
        const uq_f4 uv = join(narrow(chop2(u1 * scale)), narrow(chop2(v1_ * scale)));
        const uq_f4 v0 = __builtin_shufflevector(xy, zz, 0, 1, 4, 5), v1 = __builtin_shufflevector(xy, zz, 0, 3, 4, 5),
                    v2 = __builtin_shufflevector(xy, zz, 2, 3, 4, 5), v3 = __builtin_shufflevector(xy, zz, 2, 1, 4, 5);
        const uq_f4 s0 = __builtin_shufflevector(uv, zz, 0, 1, 6, 7), s1 = __builtin_shufflevector(uv, zz, 0, 3, 6, 7),
                    s2 = __builtin_shufflevector(uv, zz, 2, 3, 6, 7), s3 = __builtin_shufflevector(uv, zz, 2, 1, 6, 7);
        memcpy(out, &v0, 16); memcpy(out + 16, &s0, 16); memcpy(out + 32, &v1, 16); memcpy(out + 48, &s1, 16);
        memcpy(out + 64, &v2, 16); memcpy(out + 80, &s2, 16); memcpy(out + 96, &v3, 16); memcpy(out + 112, &s3, 16);
    }
}

/* ---------------------------------------------------------------- the call */
static inline int32_t records(uint32_t bytes, uint32_t *edx, uint32_t *eax)
{
    const int64_t product = (int64_t)(int32_t)0x38E38E39 * (int32_t)bytes;      /* bytes / 36 as the compiler divides */
    const int32_t high_ = (int32_t)(product >> 32) >> 3;
    *edx = (uint32_t)high_;
    *eax = (uint32_t)product;
    return high_ + (int32_t)((uint32_t)high_ >> 31);
}

static void quads_native(void)
{
    const uint32_t entry = g_esp, scene = g_ecx;
    const uint32_t holder = ld32(entry + 4), list = ld32(entry + 8);
    const float depth = ldf(list + 0xC);
    const uint32_t batch = scene + (depth == 0.0f ? 0xCu : 0x108u);
    if (g_fp_round_mask != UQ_CHOP || g_fp_store_mask != UQ_CHOP || (ld32(batch + 4) & 0xCu) == 8u) { next_quads(); return; }
    const uint32_t ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp;
    quad_run q;
    q.batch = batch; q.texture = 0; q.list = list; q.offset = ld32(entry + 12); q.clip = ld32(entry + 16);
    q.depth = ld32(list + 0xC); q.stack = entry - 0x20; q.calls = 0; q.ready = 0;
    g_esp = q.stack;
    void_fpu_cmp = FPU_CMP((double)depth, 0.0);
    const uint32_t open = ld32(scene + 0x204);
    if (open != batch && open) {
        g_ecx = open;
        guest_call(&q, sub_00A46BC0);
    }
    st32(scene + 0x204, batch);
    if (holder) {
        st32(holder + 4, ld32(holder + 4) + 1);
        if (ld32(holder + 0xC) != ld32(UQ_TICK)) {
            const uint32_t needs = ld32(ld32(holder) + 0x1C);
            int stale;
            if (needs == UQ_NEEDS) stale = ld8(holder + 0x20) != 0;
            else {
                g_ecx = holder; g_edx = ld32(holder);
                guest_call(&q, void_resolve(needs));
                stale = (g_eax & 0xFF) != 0;
            }
            if (stale) {
                const uint32_t table = ld32(holder);
                st32(holder + 0x10, ld32(holder + 0x10) + 1);
                g_ecx = holder; g_eax = table;
                guest_call(&q, void_resolve(ld32(table + 0x20)));
            }
            st32(holder + 0xC, ld32(UQ_TICK));
        }
        if (gone(ld32(holder + 0x14))) {
            g_ecx = holder; g_edx = ld32(holder);
            guest_call(&q, void_resolve(ld32(ld32(holder) + 0x20)));
        }
        q.texture = ld32(holder + 0x14);
    }
    uint32_t begin = ld32(list), bytes = ld32(list + 4) - begin, edx, eax, ecx = bytes;
    int32_t count = records(bytes, &edx, &eax);
    if (count <= 0) eax = (uint32_t)count;
    else {
        int32_t i = 0;
        uint32_t calls = q.calls;
        run_look(&q);
        do {
            quad(&q, begin + 36u * (uint32_t)i, i + 1 >= count);
            if (q.calls != calls) {
                calls = q.calls;
                run_look(&q);
            }
            begin = ld32(list);
            count = records(ld32(list + 4) - begin, &edx, &eax);
        } while (++i < count);
        ecx = (uint32_t)count;
        const uint32_t edges = g_backedges + (uint32_t)i;
        g_backedges = edges < RECOMP_YIELD_EVERY ? edges : g_backedges < RECOMP_YIELD_EVERY ? RECOMP_YIELD_EVERY - 1u : g_backedges;
    }
    g_eax = eax; g_ecx = ecx; g_edx = edx;
    if (holder) {
        const uint32_t left = ld32(holder + 4) - 1;
        st32(holder + 4, left);
        g_eax = left;
        if (!(left & 0xFFFFFu)) {
            g_esp = q.stack;
            push(0xFFFFFu);
            g_ecx = holder;
            guest_call(&q, sub_008C61D0);
        }
    }
    g_ebx = ebx; g_esi = esi; g_edi = edi; g_ebp = ebp;
    g_esp = entry + 0x14;
}

static void quads_hook(void)
{
    if (quads_original()) next_quads(); else quads_native();
}

void void_ui_quads_native_init(void)
{
    next_quads = void_dispatch_find(UQ_QUADS);
    if (next_quads) void_dispatch_add(UQ_QUADS, quads_hook);
}
