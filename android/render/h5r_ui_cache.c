/* The filtered interface kept between frames (port_ui_filter 2 bicubic, 3 FSR1 EASU, 4 SGSR 1).
 *
 * The interface's filters (h5r_translate.c h5r_ui_filter_glsl) run in the pixel shader of every quad: EASU
 * takes 4 texel loads where the image is flat and 12 with its arithmetic elsewhere, bicubic up to 16, for
 * every covered pixel of every layer of every frame, although most of a screen's quads have not changed. On
 * a GPU-limited phone (Mali-T830) that is 27 -> 4.5 FPS on the map. Here the filtered texels of a quad that
 * stayed the same for UC_STABLE frames are drawn once, pixel for pixel, into an atlas; from the next
 * frame on the quad reads them back with one lookup of the texel centre (H5R_UI_NEAREST).
 *
 *   - What is kept is the result of the pixel shader's one texture lookup, not the blended picture: vertex
 *     colours, fades, alpha test, fog and blending go on as before, in the same order. The interface's
 *     pixel shaders are ps_1_1 with stage 0 alone, whose only lookup is at the interpolated t0.
 *   - The change test is exact. The key holds the texture's content (h5r_texture.content, a new number at
 *     each write of any texture), the four uv edges bit for bit, the size and the phase of the quad in
 *     target pixels (h5r_ui_grid, the grid vertices are snapped to), the filter with its premultiplied bit, and
 *     for the straight-alpha bicubic filter, whose lookups go through the sampler, the sampler states.
 *   - The atlas (16 MiB, 32 MiB for a target wider than 2040 pixels) exists only while the filter has work: it is
 *     made at the end of a frame whose stable quads need filtering on a 64th of the target or more. Quads drawn
 *     texel for pixel need none, so an interface at 100 % makes no atlas. It is freed at the end of the frame in
 *     which the player chose another filter, after UC_SPARE_FRAMES frames with less work than that (the interface
 *     went back to 100 %), after UC_IDLE_FRAMES frames without a filtered interface, and with the back buffer
 *     (Reset, the end of the device). Without memory for it, or when the backend drops a draw of the cache (no
 *     program, no pipeline), every quad filters every frame again until the next Reset or change of the filter.
 *   - The atlas is filled just before the present, in one pass for all quads of the frame, by an ordinary
 *     backend draw: the interface's own vertex shader with a pixel mapping, and the engine's texture-only
 *     pixel shader with the same filter variant. So both backends share this file, and storage, swizzles
 *     and samplers are the ones the direct draw uses. Each cell has a pixel of filtered border. Such a pass loads
 *     and stores the whole atlas on a tiler: new quads wait for it until filtering them every frame has cost as much
 *     (UC_PASS_COST). While quads change too soon to pay for their fill, they have to be stable for longer (U.stable).
 *   - A quad of a font, a render target, a rotated quad, another vertex or pixel shader, or one that does
 *     not fit is drawn directly, exactly as before; so is every quad until it is stable. So is one whose
 *     pixels fall on the border between two texels to within the interpolation's rounding: the kernels of
 *     EASU and SGSR jump there, and which side a pixel takes would differ between the two pictures.
 *   - Bound: a kept value is the filter's rounded to 8 bits, at most half a step off. After the blend a
 *     picture differs from the direct one by at most 1/255 a channel, but for some two values of a million
 *     where the blend unit's own roundings meet it (2/255, 3/255 over stacked layers). A cut-out alpha test could turn that into a pixel: such draws stay direct
 *     (the interface draws ONE / INVSRCALPHA without an alpha test).
 *
 * <data>/ui-filter-original = 1: off, every quad filters every frame (read once per process). No GPU,
 * vendor or driver name is looked at. tests/test_ui_filter_cache.py. */
#include "h5r_internal.h"
#include "h5r_spec.h"
#include "../host/native_mode.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

enum {
    UC_STABLE = 3,            /* frames in a row a quad is seen before it is kept: a fill costs one direct draw */
    UC_STABLE_MOST = 48,      /* the same while the fills do not pay */
    UC_WINDOW = 60,           /* frames over which the fills are compared with their use */
    UC_WORK = 64,             /* the atlas is made for quads on a 64th of the target */
    UC_PASS_COST = 16,        /* a fill's pass costs what filtering a 16th of the atlas's pixels does */
    UC_QUADS = 256,           /* quads of one draw (the interface's batches hold 128) */
    UC_RUNS = 16,             /* runs of kept and direct quads one draw may be split into */
    UC_ENTRIES = 8192,        /* a power of two */
    UC_SHELVES = 256,
    UC_FILLS = 1024,          /* quads filled before one present */
    UC_SAMPLERS = 32,
    UC_SPARE_FRAMES = 120,    /* of an interface with less work than UC_WORK: the atlas is freed */
    UC_IDLE_FRAMES = 600,     /* without a filtered interface: the atlas is freed */
    UC_RESET_FRAMES = 60      /* between two repacks */
};
uint32_t h5r_ui_grid = 256;   /* steps of a pixel the rasterizer snaps vertices to: Vulkan states them, GLES is taken as 256 */
#define UC_VS_HASH      0xF2620252B1D9464Aull   /* position c10..c13, uv v3.xy * c16.xy, colour (0x00A46BC0) */
#define UC_PS_TEXTURE   0x8C595128655B72BEull   /* ps_1_1: the texture alone */

typedef struct {
    uint64_t content;
    uint32_t uv[4];           /* u0 v0 u1 v1 at the low and the high position, as float bits */
    int32_t size[2];          /* target pixels, 1/h5r_ui_grid */
    uint16_t phase[2];        /* of the low edge */
    uint8_t filter;           /* H5R_UI_*, premultiplied bit included */
    uint8_t sampler;          /* the straight bicubic filter's sampler states, else 0 */
    uint16_t lod;
} uc_key;                     /* no padding: compared and hashed bytewise */
_Static_assert(sizeof(uc_key) == 40, "uc_key must have no padding");

typedef struct {
    uc_key key;
    uint32_t last, streak;    /* the last frame it was drawn in, frames in a row */
    uint16_t x, y;            /* its first texel in the atlas (behind the border) */
    uint8_t used, kept;       /* kept: 0 not, 1 filled before this frame's present, 2 readable */
    uint8_t look;             /* what was found when it was stable: 1 its texels can be kept, 2 it stays direct */
} uc_entry;

typedef struct { uint32_t entry; h5r_texture *texture; } uc_fill;
typedef struct { uint16_t y, h, x; } uc_shelf;

typedef struct {              /* a quad in target pixels */
    double lo[2], hi[2];
    float uv[4];
    int32_t origin[2];        /* the pixel its low corner lies in */
    uint32_t cells[2];        /* pixels it touches */
    uint32_t vertex[6];       /* its triangles' vertices in the stream */
    uint8_t loose;            /* an edge lies between two steps of the vertex grid: it may be snapped to either */
} uc_quad;

static struct {
    h5r_texture *atlas;
    h5r_surface *target;
    h5r_decl *decl;
    const h5r_lib_shader *ps;
    uint32_t w, h;            /* the atlas's size, or the one it would have */
    int failed, looked;       /* failed: no memory, or the backend dropped a draw: every quad is direct */
    uint32_t target_w;        /* of the frame the interface was drawn in last */
    uint64_t target_area;
    uint64_t work, waiting;   /* pixels of this frame the atlas serves or could serve; those of them without a cell */
    int open;                 /* cells are given out in this frame and filled at its end */
    uint64_t owed;            /* pixels the waiting quads filtered since the last fill */
    uint32_t spare_frames;
    uint32_t stable, window_frame;      /* UC_STABLE, more while the fills do not pay */
    uint64_t window_filled, window_kept;
    uc_entry *entries;
    uint32_t count;           /* entries in use */
    uc_shelf shelves[UC_SHELVES];
    uint32_t shelf_count, shelf_top;
    uc_fill fills[UC_FILLS];
    uint32_t fill_count;
    int full;                 /* a stable quad did not fit since the last look at it */
    uint32_t reset_frame, sweep_frame, used_frame;
    uint64_t used_area;
    uint32_t samplers[UC_SAMPLERS][14];
    uint32_t sampler_count;
    /* statistics of the log line */
    uint64_t kept_quads, direct_quads, filled_quads, kept_pixels, direct_pixels, filled_pixels;
    uint32_t log_frame, resets;
} U;

static uint64_t content_serial;
void h5r_ui_cache_written(h5r_texture *t) { t->content = ++content_serial; }

static int original(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    return void_native_mode_get(&cache, "ui-filter-original", "[ui-filter] original=%d (cached for this process)");
}

/* ----------------------------------------------------------------- the table */
static uint32_t key_hash(const uc_key *k)
{
    uint64_t words[5], h = 0x9E3779B97F4A7C15ull;
    memcpy(words, k, sizeof words);
    for (int i = 0; i < 5; ++i) { h = (h ^ words[i]) * 0xFF51AFD7ED558CCDull; h ^= h >> 32; }
    return (uint32_t)h & (UC_ENTRIES - 1u);
}

/* The entry of a key, or the free one it would take. The table is never more than three quarters full. */
static uint32_t entry_of(const uc_key *k)
{
    uint32_t i = key_hash(k);
    while (U.entries[i].used && memcmp(&U.entries[i].key, k, sizeof *k)) i = (i + 1u) & (UC_ENTRIES - 1u);
    return i;
}

static void forget_all(uint32_t frame)
{
    if (U.entries) memset(U.entries, 0, UC_ENTRIES * sizeof *U.entries);
    U.count = U.fill_count = U.shelf_count = U.shelf_top = U.sampler_count = 0;
    U.used_area = U.work = U.waiting = 0;
    U.full = 0;
    U.spare_frames = 0;
    U.owed = 0;
    U.reset_frame = frame;
}

/* Quads that moved on leave their keys behind: the table is made again with the kept ones and those
 * drawn in this frame or the last. Only between frames (the fills name entries by index). */
static void entries_sweep(uint32_t frame)
{
    uc_entry *old = U.entries, *fresh = (uc_entry *)calloc(UC_ENTRIES, sizeof *fresh);
    if (!fresh) { forget_all(frame); return; }
    U.entries = fresh;
    U.count = 0;
    U.sweep_frame = frame;
    for (uint32_t i = 0; i < UC_ENTRIES; ++i)
        if (old[i].used && (old[i].kept || frame - old[i].last <= 1u)) { fresh[entry_of(&old[i].key)] = old[i]; ++U.count; }
    free(old);
}

/* ----------------------------------------------------------------- the atlas */
/* A cell of w x h: the shelf it fits best, else a new one. */
static int cell_take(uint32_t w, uint32_t h, uint32_t *x, uint32_t *y)
{
    if (w > U.w || h > U.h) return 0;
    uc_shelf *best = NULL;
    for (uint32_t i = 0; i < U.shelf_count; ++i) {
        uc_shelf *s = &U.shelves[i];
        if (s->h >= h && s->h <= h + h / 4u + 8u && U.w - s->x >= w && (!best || s->h < best->h)) best = s;
    }
    if (!best) {
        if (U.shelf_count == UC_SHELVES || U.h - U.shelf_top < h) return 0;
        best = &U.shelves[U.shelf_count++];
        best->y = (uint16_t)U.shelf_top; best->h = (uint16_t)h; best->x = 0;
        U.shelf_top += h;
    }
    *x = best->x; *y = best->y;
    best->x = (uint16_t)(best->x + w);
    U.used_area += (uint64_t)w * h;
    return 1;
}

static void atlas_free(void)
{
    if (U.atlas) void_com_release(&U.atlas->com);
    U.atlas = NULL;
    U.target = NULL;
}

/* The atlas for a target: 2048 x 2048 (16 MiB), 4096 x 2048 where a screen is wider than a page. */
static uint32_t atlas_width(uint32_t target_w)
{
    return target_w > 2040u && d3d_gl_limits.max_texture >= 4096u ? 4096u : 2048u;
}

/* The table that finds the stable quads; the atlas is made when there is work for it. */
static int table_ready(h5r_device *d, uint32_t target_w, uint32_t target_h)
{
    if (!U.entries) {
        U.entries = (uc_entry *)calloc(UC_ENTRIES, sizeof *U.entries);
        if (!U.entries) { U.failed = 1; return 0; }
        U.stable = UC_STABLE;
        forget_all(d->frame);
    }
    if (!U.atlas) { U.w = atlas_width(target_w); U.h = 2048u; }
    U.used_frame = d->frame;
    U.target_w = target_w;
    U.target_area = (uint64_t)target_w * target_h;
    return 1;
}

/* Between frames. The table stays: its stable quads get their cells in the next frame. */
static int atlas_make(h5r_device *d)
{
    if (!d3d_gl_limits.max_texture || d3d_gl_limits.max_texture >= U.h) {
        U.atlas = h5r_texture_new(d, D3DRTYPE_TEXTURE, U.w, U.h, 1, 1, D3DUSAGE_RENDERTARGET, 21, D3DPOOL_DEFAULT);
        if (U.atlas) {
            h5r_texture_wrap(U.atlas);
            uint32_t surface = U.atlas->has_gpu ? h5r_texture_surface(U.atlas, 0, 0) : 0;
            U.target = surface ? (h5r_surface *)void_com_host(surface) : NULL;
            if (!U.target) atlas_free();
        }
    }
    if (U.atlas && !U.decl) {
        uint32_t decl = h5r_decl_create(d, 0, 0x102u);       /* XYZ, one FLOAT2 texture coordinate */
        U.decl = decl ? (h5r_decl *)void_com_host(decl) : NULL;
        if (!U.decl) atlas_free();
    }
    if (!U.atlas) { U.failed = 1; H5R_LOG("ui filter: no %ux%u atlas, every quad filters every frame", U.w, U.h); return 0; }
    H5R_LOG("ui filter: stable quads keep their filtered texels in a %ux%u atlas (%u MiB)", U.w, U.h, U.w * U.h >> 18);
    return 1;
}

/* The atlas goes, and with it what is known about its cells. Draws of this frame that read it are recorded: the
 * backends keep the image until the GPU is through with them. */
static void atlas_drop(h5r_device *d, const char *why)
{
    H5R_LOG("ui filter: atlas freed: %s", why);
    atlas_free();
    forget_all(d->frame);
}

void h5r_ui_cache_release(h5r_device *d)
{
    atlas_free();
    if (U.decl) void_com_release(&U.decl->com);
    U.decl = NULL;
    U.ps = NULL;
    U.failed = U.looked = 0;
    forget_all(d ? d->frame : 0);
    free(U.entries);
    U.entries = NULL;
}

/* A texture goes away with quads waiting for their fill (the engine freed it in this frame). */
void h5r_ui_cache_forget(const h5r_texture *t)
{
    for (uint32_t i = 0; i < U.fill_count; ++i) if (U.fills[i].texture == t) U.fills[i].texture = NULL;
}

/* ------------------------------------------------------------------ the draw */
/* A filtered draw of the interface that is not kept: each reason is logged once. */
static int direct(const char *why)
{
    static const char *seen[16];
    static int count;
    for (int i = 0; i < count; ++i) if (seen[i] == why) return 0;
    if (count < 16) { seen[count++] = why; H5R_LOG("ui filter: a draw filters every frame: %s", why); }
    return 0;
}

/* The texture-only pixel shader of the engine, from the library. */
static const h5r_lib_shader *fill_shader(void)
{
    if (!U.looked) {
        U.looked = 1;
        for (uint32_t i = 0; i < h5r_shader_library.shader_count && !U.ps; ++i) {
            const h5r_lib_shader *s = &h5r_shader_library.shaders[i];
            if (s->pixel && s->hash == UC_PS_TEXTURE && !s->variant_types) U.ps = s;
        }
        if (!U.ps) H5R_LOG("ui filter: the library lacks the texture-only pixel shader, every quad filters every frame");
    }
    return U.ps;
}

static const d3d_vertex_element *element(const h5r_decl *decl, uint8_t usage)
{
    for (int i = 0; i < decl->count; ++i)
        if (decl->el[i].stream == 0 && decl->el[i].usage == usage && decl->el[i].usage_index == 0) return &decl->el[i];
    return NULL;
}

/* The mapping of the interface's vertex shader on this target: pixel = m * position + b. 0 when it is not a
 * plain one. */
static int pixel_mapping(h5r_device *d, double m[2], double b[2])
{
    const float (*c)[4] = (const float (*)[4])&d->st.vs_f[10];
    if (c[0][1] != 0.0f || c[0][2] != 0.0f || c[1][0] != 0.0f || c[1][2] != 0.0f ||
        c[3][0] != 0.0f || c[3][1] != 0.0f || c[3][2] != 0.0f || c[3][3] != 1.0f) return 0;
    const uint32_t *vp = d->st.viewport;
    if (!vp[2] || !vp[3]) return 0;
    uint32_t to[4];
    h5r_scale_rect(d, vp, to);
    /* clip space with y flipped and Direct3D's half pixel (h5r_port_block_fill), then the viewport */
    m[0] = 0.5 * c[0][0] * to[2];
    b[0] = 0.5 * ((double)c[0][3] + 1.0 / vp[2] + 1.0) * to[2] + (int32_t)to[0];
    m[1] = -0.5 * c[1][1] * to[3];
    b[1] = 0.5 * (-(double)c[1][3] + 1.0 / vp[3] + 1.0) * to[3] + (int32_t)to[1];
    return isfinite(m[0]) && isfinite(m[1]) && isfinite(b[0]) && isfinite(b[1]) && m[0] != 0.0 && m[1] != 0.0;
}

typedef struct {
    const uint8_t *vertices;
    uint64_t vertex_count;
    uint32_t stride;
    const d3d_vertex_element *position, *uv;
    int shorts;
    double m[2], b[2];
} uc_stream;

static int stream_open(h5r_device *d, const h5r_draw *draw, uc_stream *s)
{
    const h5r_decl *decl = (const h5r_decl *)d->st.decl;
    if (!decl) return 0;
    for (int i = 0; i < decl->count; ++i) if (decl->el[i].stream != 0) return 0;
    s->position = element(decl, 0);
    s->uv = element(decl, 5);
    if (!s->position || s->position->type != 2 || !s->uv || (s->uv->type != 1 && s->uv->type != 6)) return 0;
    s->shorts = s->uv->type == 6;
    uint32_t freq = d->st.stream_freq[0];
    if ((freq & 0xC0000000u) || (freq & 0x3FFFFFFFu) > 1u) return 0;
    if (draw->up_vertices) {
        s->vertices = (const uint8_t *)draw->up_vertices;
        s->stride = draw->up_stride;
        s->vertex_count = draw->up_stride ? draw->up_vertex_bytes / draw->up_stride : 0;
    } else {
        const h5r_buffer *vb = (const h5r_buffer *)d->st.streams[0];
        uint32_t offset = d->st.stream_offset[0];
        if (!vb || !vb->shadow || offset > vb->size) return 0;
        s->stride = d->st.stream_stride[0];
        s->vertices = (const uint8_t *)GPTR(vb->shadow) + offset;
        s->vertex_count = s->stride ? (vb->size - offset) / s->stride : 0;
    }
    if (s->stride < s->position->offset + 12u || s->stride < s->uv->offset + (s->shorts ? 4u : 8u)) return 0;
    return pixel_mapping(d, s->m, s->b);
}

/* The vertices of a triangle list's quad `q`. */
static int quad_vertices(h5r_device *d, const h5r_draw *draw, const uc_stream *s, uint32_t q, uint32_t out[6])
{
    const h5r_buffer *ib = draw->indexed && !draw->up_indices ? (const h5r_buffer *)d->st.indices : NULL;
    int wide = draw->up_indices ? draw->up_index32 : ib && ib->format == 102;
    const uint8_t *from = NULL;
    if (draw->indexed) {
        uint64_t at = ((uint64_t)draw->start + q * 6u) * (wide ? 4u : 2u);
        if (draw->up_indices) from = (const uint8_t *)draw->up_indices + (uint64_t)q * 6u * (wide ? 4u : 2u);
        else {
            if (!ib || !ib->shadow || at + (wide ? 24u : 12u) > ib->size) return 0;
            from = (const uint8_t *)GPTR(ib->shadow) + at;
        }
    }
    for (uint32_t i = 0; i < 6; ++i) {
        int64_t v;
        if (!from) v = (int64_t)draw->start + q * 6u + i;
        else if (wide) { uint32_t raw; memcpy(&raw, from + 4u * i, 4); v = (int64_t)raw + draw->base_vertex; }
        else { uint16_t raw; memcpy(&raw, from + 2u * i, 2); v = (int64_t)raw + draw->base_vertex; }
        if (v < 0 || (uint64_t)v >= s->vertex_count) return 0;
        out[i] = (uint32_t)v;
    }
    return 1;
}

/* An axis-aligned quad: every vertex is one of the four corners, its uv belongs to the corner's edges, and
 * the two triangles share a diagonal. 0: drawn directly. */
static int quad_read(h5r_device *d, const h5r_draw *draw, const uc_stream *s, uint32_t n, uc_quad *q)
{
    if (!quad_vertices(d, draw, s, n, q->vertex)) return 0;
    float p[6][2], uv[6][2], lo[2], hi[2];
    q->loose = 0;
    for (int i = 0; i < 6; ++i) {
        const uint8_t *v = s->vertices + (size_t)q->vertex[i] * s->stride;
        memcpy(p[i], v + s->position->offset, sizeof p[i]);
        if (s->shorts) {
            int16_t raw[2];
            memcpy(raw, v + s->uv->offset, sizeof raw);
            uv[i][0] = (float)raw[0] * d->st.vs_f[16][0];
            uv[i][1] = (float)raw[1] * d->st.vs_f[16][1];
        } else {
            float raw[2];
            memcpy(raw, v + s->uv->offset, sizeof raw);
            uv[i][0] = raw[0] * d->st.vs_f[16][0];
            uv[i][1] = raw[1] * d->st.vs_f[16][1];
        }
    }
    unsigned corners[2] = { 0, 0 };
    for (int a = 0; a < 2; ++a) {
        lo[a] = hi[a] = p[0][a];
        for (int i = 1; i < 6; ++i) { if (p[i][a] < lo[a]) lo[a] = p[i][a]; if (p[i][a] > hi[a]) hi[a] = p[i][a]; }
        if (!(hi[a] > lo[a]) || !isfinite(lo[a]) || !isfinite(hi[a])) return 0;
    }
    float edge[2][2] = { { 0, 0 }, { 0, 0 } };
    unsigned known[2] = { 0, 0 };
    for (int i = 0; i < 6; ++i) {
        unsigned corner = 0;
        for (int a = 0; a < 2; ++a) {
            unsigned side = p[i][a] == hi[a];
            if (!side && p[i][a] != lo[a]) return 0;
            if (!isfinite(uv[i][a])) return 0;
            if (!(known[a] >> side & 1u)) { edge[a][side] = uv[i][a]; known[a] |= 1u << side; }
            else if (edge[a][side] != uv[i][a]) return 0;
            corner |= side << a;
        }
        corners[i / 3] |= 1u << corner;
    }
    /* each triangle leaves one corner out, and not neighbouring ones: together they cover the rectangle */
    unsigned out0 = ~corners[0] & 15u, out1 = ~corners[1] & 15u;
    if (!((out0 == 1u && out1 == 8u) || (out0 == 8u && out1 == 1u) || (out0 == 2u && out1 == 4u) || (out0 == 4u && out1 == 2u)))
        return 0;
    for (int a = 0; a < 2; ++a) {
        double x0 = s->m[a] * lo[a] + s->b[a], x1 = s->m[a] * hi[a] + s->b[a];
        int turned = x1 < x0;
        if (turned) { double x = x0; x0 = x1; x1 = x; }
        if (!(fabs(x0) < 32768.0 && fabs(x1) < 32768.0)) return 0;
        /* floor: whatever the thread's rounding mode. The GPU's own sum is good to some 1e-4 pixels. */
        double s0 = x0 * h5r_ui_grid + 0.5, s1 = x1 * h5r_ui_grid + 0.5;
        if (fabs(s0 - floor(s0 + 0.5)) < 0.04 || fabs(s1 - floor(s1 + 0.5)) < 0.04) q->loose = 1;
        x0 = floor(s0) / h5r_ui_grid;
        x1 = floor(s1) / h5r_ui_grid;
        q->lo[a] = x0; q->hi[a] = x1;
        q->uv[a] = edge[a][turned]; q->uv[2 + a] = edge[a][!turned];
        q->origin[a] = (int32_t)floor(x0);
        int32_t cells = (int32_t)ceil(x1) - q->origin[a];
        if (cells < 1) return 0;
        q->cells[a] = (uint32_t)cells;
    }
    return 1;
}

static int sampler_index(const uint32_t states[14])
{
    for (uint32_t i = 0; i < U.sampler_count; ++i) if (!memcmp(U.samplers[i], states, sizeof U.samplers[i])) return (int)i + 1;
    if (U.sampler_count == UC_SAMPLERS) return 0;
    memcpy(U.samplers[U.sampler_count], states, sizeof U.samplers[0]);
    return (int)++U.sampler_count;
}

/* Whether a stable quad's texels are the same wherever it is drawn, and need the filter at all. */
static int repeatable(const uc_quad *q, const h5r_texture *t, int filter)
{
    int mode = filter & 7, plain = 0;
    const uint32_t texels[2] = { t->width, t->height };
    for (int a = 0; a < 2; ++a) {
        double from = (double)q->uv[a] * texels[a], step = ((double)q->uv[2 + a] - q->uv[a]) * texels[a] / (q->hi[a] - q->lo[a]);
        /* bicubic is continuous; its straight variant chooses a mip level by 2x2 blocks where a quad is made smaller */
        if (mode == H5R_UI_CUBIC) {
            if (filter == H5R_UI_CUBIC && t->levels > 1 && fabs(step) > 1.0) return 0;
            /* texel for pixel, centre on centre: the shader returns the texel after one load (H5R_UI_CENTER) */
            double first = from + (q->origin[a] + 0.5 - q->lo[a]) * step - 0.5;
            plain += fabs(fabs(step) - 1.0) * q->cells[a] < 1.0 / 2048.0 && fabs(first - floor(first + 0.5)) < 1.0 / 2048.0;
            continue;
        }
        if (step == 0.0) continue;
        double near = texels[a] * 4.8e-7 + (q->loose ? fabs(step) / h5r_ui_grid : 0.0);
        for (uint32_t i = 0; i < q->cells[a]; ++i) {
            double at = from + (q->origin[a] + (double)i + 0.5 - q->lo[a]) * step - 0.5;
            if (fabs(at - floor(at + 0.5)) <= near) return 0;
        }
    }
    return plain < 2;
}

/* Whether this draw's quads can be kept at all. */
static int eligible(h5r_device *d, const h5r_draw *draw, const h5r_texture *t)
{
    int mode = draw->ui_filter & 7;
    if (mode != H5R_UI_CUBIC && mode != H5R_UI_EASU && mode != H5R_UI_SGSR) return 0;
    if (!d->backbuffer || d->rt[0] != d->backbuffer || d->rt[1] || d->rt[2] || d->rt[3]) return direct("another target");
    if (draw->primitive != 4 || !draw->count || draw->count % 6u || draw->count > 6u * UC_QUADS || draw->parts > 1)
        return direct("no list of quads");
    if (draw->alpha_func && draw->alpha_ref > 1.0f) return direct("a cut-out");   /* a cut-out: one step of alpha decides a pixel */
    const h5r_lib_shader *vs = draw->vs, *ps = draw->ps;
    if (!vs || vs->hash != UC_VS_HASH) return direct("another vertex shader");
    if (!ps || ps->major != 1 || ps->minor > 3 || ps->samplers != 1 || ps->sampler_types || ps->variant_types ||
        ps->texbem_count || ps->shadow_pcf) return direct("another pixel shader");
    if (!t || !t->content || t->rtype != D3DRTYPE_TEXTURE || !t->has_gpu || t->img.render_target || t->img.depth_stencil ||
        t->img.autogen || t->xt_img.backend || t->lod > 65535u) return direct("another kind of texture");
    return 1;
}

static uint32_t draw_scratch_cap;
static uint8_t *draw_scratch;

/* A run of quads [from, to) of the draw as its own draw, from the atlas or directly. 0: the backend dropped it. */
static int run_draw(h5r_device *d, const h5r_draw *draw, const uc_stream *s, const uc_quad *quads, const uint32_t *entries,
    uint32_t from, uint32_t to, int kept)
{
    uint8_t *at = draw_scratch;
    for (uint32_t q = from; q < to; ++q)
        for (int i = 0; i < 6; ++i, at += s->stride) memcpy(at, s->vertices + (size_t)quads[q].vertex[i] * s->stride, s->stride);
    h5r_draw run = *draw;
    run.indexed = 0;
    run.start = 0;
    run.base_vertex = 0;
    run.count = run.num_vertices = 6u * (to - from);
    run.min_index = 0;
    run.range_valid = 0;
    run.up_vertices = draw_scratch;
    run.up_stride = s->stride;
    run.up_vertex_bytes = run.count * s->stride;
    run.up_indices = NULL;
    run.up_index_bytes = 0;
    void *texture = d->st.textures[0];
    float scale[2] = { d->st.vs_f[16][0], d->st.vs_f[16][1] };
    if (kept) {
        at = draw_scratch;
        for (uint32_t q = from; q < to; ++q) {
            const uc_entry *e = &U.entries[entries[q]];
            const uc_quad *k = &quads[q];
            for (int i = 0; i < 6; ++i, at += s->stride) {
                float p[2], uv[2];
                memcpy(p, at + s->position->offset, sizeof p);
                uv[0] = (float)(s->m[0] * p[0] + s->b[0] - k->origin[0] + e->x);
                uv[1] = (float)(s->m[1] * p[1] + s->b[1] - k->origin[1] + e->y);
                if (s->shorts) {
                    int16_t raw[2] = { (int16_t)floorf(uv[0] * 8.0f + 0.5f), (int16_t)floorf(uv[1] * 8.0f + 0.5f) };
                    memcpy(at + s->uv->offset, raw, sizeof raw);
                } else memcpy(at + s->uv->offset, uv, sizeof uv);
            }
        }
        run.ui_filter = H5R_UI_NEAREST;
        d->st.textures[0] = U.atlas;
        d->st.vs_f[16][0] = 1.0f / (float)(s->shorts ? 8u * U.w : U.w);
        d->st.vs_f[16][1] = 1.0f / (float)(s->shorts ? 8u * U.h : U.h);
        ++d->constant_generation[0];
    }
    d->upload_bytes += run.up_vertex_bytes;
    d->upload_direct_up += run.up_vertex_bytes;
    uint32_t drawn = d->backend_draws;
    d->be->draw(d, &run);
    if (kept) {
        d->st.textures[0] = texture;
        d->st.vs_f[16][0] = scale[0];
        d->st.vs_f[16][1] = scale[1];
        ++d->constant_generation[0];
    }
    return d->backend_draws != drawn;
}

int h5r_ui_cache_draw(h5r_device *d, const h5r_draw *draw)
{
    h5r_texture *t = (h5r_texture *)d->st.textures[0];
    if (!(draw->ui_filter & 7) || U.failed || !eligible(d, draw, t) || original()) return 0;
    uc_stream s;
    if (!stream_open(d, draw, &s)) return direct("another vertex layout or mapping");
    if (!fill_shader()) return 0;
    int canvas = d->ui_active && d->ui_img.backend;
    if (!table_ready(d, canvas ? d->ui_img.width : d->backbuffer->width, canvas ? d->ui_img.height : d->backbuffer->height)) return 0;
    uint32_t n = draw->count / 6u;
    int straight_cubic = draw->ui_filter == H5R_UI_CUBIC, sampler = 0;
    uint32_t scratch[14];
    if (straight_cubic && !(sampler = sampler_index(h5r_stage_states(d, 0, scratch)))) return 0;

    static uc_quad quads[UC_QUADS];
    static uint32_t entries[UC_QUADS];
    uint32_t hits = 0, runs = 0;
    uint64_t pixels = 0, covered = 0;                        /* those that filter, all of them */
    int before = -1;
    for (uint32_t q = 0; q < n; ++q) {
        uc_quad *k = &quads[q];
        entries[q] = UINT32_MAX;
        int whole = quad_read(d, draw, &s, q, k), kept = 0;
        if (!whole && !quad_vertices(d, draw, &s, q, k->vertex)) return 0;   /* outside the buffer: as it was */
        if (whole) {
            uint32_t area = k->cells[0] * k->cells[1];
            pixels += area;
            covered += area;
            if (k->cells[0] + 2u <= U.w && k->cells[1] + 2u <= U.h) {
                uc_key key = { .content = t->content, .filter = (uint8_t)draw->ui_filter, .sampler = (uint8_t)sampler,
                               .lod = (uint16_t)t->lod };
                memcpy(key.uv, k->uv, sizeof key.uv);
                for (int a = 0; a < 2; ++a) {
                    key.size[a] = (int32_t)((k->hi[a] - k->lo[a]) * h5r_ui_grid);
                    key.phase[a] = (uint16_t)((k->lo[a] - k->origin[a]) * h5r_ui_grid);
                }
                uint32_t i = entry_of(&key);
                uc_entry *e = &U.entries[i];
                if (!e->used) {
                    if (U.count >= UC_ENTRIES / 4u * 3u) e = NULL;
                    else {
                        *e = (uc_entry){ .key = key, .last = d->frame, .streak = 1, .used = 1 };
                        ++U.count;
                    }
                } else if (e->last != d->frame) {
                    e->streak = d->frame - e->last == 1u ? e->streak + 1u : 1u;
                    e->last = d->frame;
                }
                if (e && !e->look && e->streak >= UC_STABLE) e->look = repeatable(k, t, draw->ui_filter) ? 1 : 2;
                if (e && (e->kept || (e->look == 1 && e->streak >= UC_STABLE))) U.work += area;
                if (e && !e->kept && e->look == 1 && e->streak >= U.stable) {
                    uint32_t x, y;
                    if (!U.atlas || !U.open || U.fill_count == UC_FILLS) U.waiting += area;
                    else if (cell_take(k->cells[0] + 2u, k->cells[1] + 2u, &x, &y)) {
                        e->x = (uint16_t)(x + 1u);
                        e->y = (uint16_t)(y + 1u);
                        e->kept = 1;
                        U.fills[U.fill_count++] = (uc_fill){ i, t };
                    } else U.full = 1;
                }
                if (e && e->kept == 2) { kept = 1; entries[q] = i; ++hits; U.kept_pixels += area; pixels -= area; }
            }
        }
        if (kept != before) { ++runs; before = kept; }
    }
    /* Every run is a draw: while there are too many, the smallest kept ones filter again. */
    for (uint32_t least = 1024u; least && hits && runs > UC_RUNS; least *= 2u) {
        runs = 0;
        before = -1;
        for (uint32_t from = 0, to; from < n; from = to) {
            int kept = entries[from] != UINT32_MAX;
            uint32_t area = 0;
            for (to = from; to < n && (entries[to] != UINT32_MAX) == kept; ++to)
                if (kept) area += quads[to].cells[0] * quads[to].cells[1];
            if (kept && area < least) {
                for (uint32_t q = from; q < to; ++q) entries[q] = UINT32_MAX;
                hits -= to - from;
                U.kept_pixels -= area; pixels += area;
                kept = 0;
            }
            if (kept != before) { ++runs; before = kept; }
        }
    }
    uint32_t bytes = n * 6u * s.stride;
    if (hits && bytes > draw_scratch_cap) {
        uint8_t *grown = (uint8_t *)realloc(draw_scratch, bytes);
        if (grown) { draw_scratch = grown; draw_scratch_cap = bytes; }
    }
    if (!hits || bytes > draw_scratch_cap || bytes + H5R_STREAM_SLACK > H5R_STREAM_CHUNK) {
        U.direct_quads += n;
        U.direct_pixels += pixels;
        return 0;
    }
    U.kept_quads += hits;
    U.window_kept += covered - pixels;
    U.direct_quads += n - hits;
    U.direct_pixels += pixels;
    for (uint32_t from = 0; from < n;) {
        int kept = entries[from] != UINT32_MAX;
        uint32_t to = from + 1u;
        while (to < n && (entries[to] != UINT32_MAX) == kept) ++to;
        int drawn = run_draw(d, draw, &s, quads, entries, from, to, kept);
        if (kept && !drawn) {
            H5R_LOG("ui filter: a draw from the atlas was dropped, every quad filters every frame");
            U.failed = 1;
            for (uint32_t q = from; q < n; ++q) entries[q] = UINT32_MAX;     /* this run and the rest directly */
            continue;
        }
        from = to;
    }
    return 1;
}

/* ------------------------------------------------------------------ the fill */
typedef struct { float x, y, z, u, v; } uc_vertex;

/* The quad of a cell: its pixels and one more on every side, with the uv the quad has there. */
static void cell_vertices(const uc_entry *e, uc_vertex out[6])
{
    static const uint8_t order[6] = { 0, 1, 2, 2, 1, 3 };
    float p[2][2], uv[2][2], from[4];
    memcpy(from, e->key.uv, sizeof from);
    const uint16_t at[2] = { e->x, e->y };
    for (int a = 0; a < 2; ++a) {
        double size = (double)e->key.size[a] / h5r_ui_grid, phase = (double)e->key.phase[a] / h5r_ui_grid;
        double step = ((double)from[2 + a] - from[a]) / size;
        double lo = -1.0, hi = ceil(phase + size) + 1.0;
        /* Direct3D's pixel centres lie on whole coordinates */
        p[a][0] = (float)(at[a] + lo - 0.5); p[a][1] = (float)(at[a] + hi - 0.5);
        uv[a][0] = (float)(from[a] + (lo - phase) * step); uv[a][1] = (float)(from[a] + (hi - phase) * step);
    }
    for (int i = 0; i < 6; ++i) {
        int c = order[i];
        out[i] = (uc_vertex){ p[0][c & 1], p[1][c >> 1], 0.5f, uv[0][c & 1], uv[1][c >> 1] };
    }
}

static void fill(h5r_device *d)
{
    static d3d_state saved;
    static uc_vertex vertices[6 * UC_QUADS];
    const h5r_lib_shader *vs = NULL;
    for (uint32_t i = 0; i < h5r_shader_library.shader_count && !vs; ++i)
        if (!h5r_shader_library.shaders[i].pixel && h5r_shader_library.shaders[i].hash == UC_VS_HASH) vs = &h5r_shader_library.shaders[i];
    if (!vs || !U.ps || !U.decl) {
        /* the library without them would not have let a draw in */
        U.fill_count = 0;
        U.failed = 1;
        return;
    }
    memcpy(&saved, &d->st, sizeof saved);
    h5r_surface *rt[4], *ds = d->ds;
    memcpy(rt, d->rt, sizeof rt);
    d->rt[0] = U.target;
    d->rt[1] = d->rt[2] = d->rt[3] = NULL;
    d->ds = NULL;
    uint32_t *rs = d->st.rs;
    rs[7] = rs[14] = 0;                                      /* depth test and write */
    rs[8] = 3; rs[22] = 1;                                   /* solid, no culling */
    rs[15] = rs[27] = rs[28] = rs[52] = 0;                   /* alpha test, blending, fog, stencil */
    rs[152] = rs[174] = rs[185] = rs[206] = 0;               /* clip planes, scissor, two-sided stencil, separate alpha */
    rs[168] = 15;                                            /* every channel */
    rs[175] = rs[195] = 0;                                   /* depth bias */
    d->st.viewport[0] = d->st.viewport[1] = 0;
    d->st.viewport[2] = U.w; d->st.viewport[3] = U.h;
    d->st.viewport_z[0] = 0.0f; d->st.viewport_z[1] = 1.0f;
    d->st.decl = U.decl;
    d->st.stream_freq[0] = 1;
    for (int i = 1; i < 20; ++i) d->st.textures[i] = NULL;
    memset(d->st.vs_f[10], 0, 4 * sizeof d->st.vs_f[0]);
    d->st.vs_f[10][0] = 2.0f / (float)U.w; d->st.vs_f[10][3] = -1.0f;
    d->st.vs_f[11][1] = -2.0f / (float)U.h; d->st.vs_f[11][3] = 1.0f;
    d->st.vs_f[12][2] = 1.0f;
    d->st.vs_f[13][3] = 1.0f;
    d->st.vs_f[16][0] = d->st.vs_f[16][1] = 1.0f;
    ++d->constant_generation[0]; ++d->constant_generation[1];
    for (uint32_t i = 0; i < U.fill_count;) {
        /* neighbours in the queue with one texture and filter are one draw */
        h5r_texture *t = U.fills[i].texture;
        const uc_key first = U.entries[U.fills[i].entry].key;
        uint32_t n = 0;
        for (; i < U.fill_count && n < UC_QUADS && U.fills[i].texture == t; ++i) {
            uc_entry *e = &U.entries[U.fills[i].entry];
            if (e->key.filter != first.filter || e->key.sampler != first.sampler || e->key.content != first.content) break;
            if (!t || t->content != e->key.content || (uint16_t)t->lod != e->key.lod) { e->kept = 0; e->streak = 0; continue; }
            cell_vertices(e, &vertices[6 * n++]);
            e->kept = 2;
            uint64_t cell = (uint64_t)(e->key.size[0] / h5r_ui_grid + 3) * (uint64_t)(e->key.size[1] / h5r_ui_grid + 3);
            U.filled_pixels += cell;
            U.window_filled += cell;
            ++U.filled_quads;
        }
        if (!n) continue;
        d->st.textures[0] = t;
        if (first.sampler) memcpy(d->st.ss[0], U.samplers[first.sampler - 1], sizeof d->st.ss[0]);
        else memcpy(d->st.ss[0], saved.ss[0], sizeof d->st.ss[0]);
        h5r_draw draw;
        memset(&draw, 0, sizeof draw);
        draw.primitive = 4;
        draw.count = draw.num_vertices = 6u * n;
        draw.vs = vs;
        draw.ps = U.ps;
        draw.ui_filter = first.filter;
        draw.up_vertices = vertices;
        draw.up_stride = sizeof vertices[0];
        draw.up_vertex_bytes = draw.count * draw.up_stride;
        d->upload_bytes += draw.up_vertex_bytes;
        d->upload_direct_up += draw.up_vertex_bytes;
        uint32_t drawn = d->backend_draws;
        d->be->draw(d, &draw);
        if (d->backend_draws == drawn && !U.failed) {
            /* its cells hold whatever the memory held: nothing is read from the atlas any more */
            H5R_LOG("ui filter: a fill of the atlas was dropped, every quad filters every frame");
            U.failed = 1;
        }
        ++d->frame_draws;
        d->frame_prims += 2u * n;
    }
    U.fill_count = 0;
    U.owed = 0;
    memcpy(&d->st, &saved, sizeof saved);
    memcpy(d->rt, rt, sizeof rt);
    d->ds = ds;
    ++d->constant_generation[0]; ++d->constant_generation[1];
}

/* The cells are given out again, without those of quads that are not drawn any more. The live quads are known to
 * be stable: they get their new cells in the next frame. */
static void repack(uint32_t frame)
{
    for (uint32_t i = 0; i < UC_ENTRIES; ++i) U.entries[i].kept = 0;
    U.shelf_count = U.shelf_top = 0;
    U.used_area = 0;
    U.full = 0;
    U.reset_frame = frame;
    U.open = 1;
    ++U.resets;
    entries_sweep(frame);
}

/* A fill costs what it saves when its quad changes soon after. Every filled pixel has to be read twice within
 * UC_WINDOW frames; else a quad has to be stable for twice as long, until the kept ones pay again. */
static void payback(uint32_t frame)
{
    if (frame - U.window_frame < UC_WINDOW) return;
    if (U.window_kept < 2u * U.window_filled) { if (U.stable < UC_STABLE_MOST) U.stable *= 2u; }
    else if (U.window_kept && U.stable > UC_STABLE) U.stable /= 2u;
    U.window_filled = U.window_kept = 0;
    U.window_frame = frame;
}

/* Before the present: the quads that got a cell in this frame, then whether there is work for an atlas, and the
 * table's housekeeping. Every draw of the frame that reads the atlas was recorded before, so neither a repack
 * nor a release takes texels from under it. */
void h5r_ui_cache_frame(h5r_device *d)
{
    if (!U.entries) return;
    if (void_port_filter(1) < 2) {
        if (U.atlas) H5R_LOG("ui filter: atlas freed: another filter was chosen");
        h5r_ui_cache_release(d);
        return;
    }
    if (U.fill_count && !U.failed) fill(d);
    if (U.failed) { atlas_free(); U.fill_count = 0; return; }
    uint64_t work = U.work, waiting = U.waiting;
    U.work = U.waiting = 0;
    int enough = work && work * UC_WORK >= U.target_area;
    if (enough) U.spare_frames = 0;
    else if (U.used_frame == d->frame) ++U.spare_frames;
    int made = 0;
    if (!U.atlas) { if (enough && !(made = atlas_make(d))) return; }
    else if (d->frame - U.used_frame > UC_IDLE_FRAMES) atlas_drop(d, "no filtered interface");
    else if (U.spare_frames > UC_SPARE_FRAMES) atlas_drop(d, "little to filter");
    else if (atlas_width(U.target_w) > U.w) atlas_drop(d, "a wider target");
    U.owed += waiting;
    U.open = made || U.owed * UC_PASS_COST >= (uint64_t)U.w * U.h;      /* the first pass loads nothing */
    payback(d->frame);
    if (U.full && d->frame - U.reset_frame >= UC_RESET_FRAMES) {
        /* repacked only when that makes room: a quarter of what is taken was not drawn lately */
        uint64_t live = 0;
        for (uint32_t i = 0; i < UC_ENTRIES; ++i) {
            const uc_entry *e = &U.entries[i];
            if (e->used && e->kept && d->frame - e->last <= 1u)
                live += (uint64_t)(e->key.size[0] / h5r_ui_grid + 3) * (uint64_t)(e->key.size[1] / h5r_ui_grid + 3);
        }
        if (live * 4u < U.used_area * 3u) repack(d->frame);
        else { U.reset_frame = d->frame; U.full = 0; }
    }
    if (U.count >= UC_ENTRIES / 2u && d->frame - U.sweep_frame >= UC_RESET_FRAMES) entries_sweep(d->frame);
    if (void_verbose && d->frame - U.log_frame >= 600u) {
        H5R_LOG("ui filter: quads kept %llu direct %llu filled %llu, kilopixels kept %llu direct %llu filled %llu, repacks %u",
            (unsigned long long)U.kept_quads, (unsigned long long)U.direct_quads, (unsigned long long)U.filled_quads,
            (unsigned long long)(U.kept_pixels / 1000u), (unsigned long long)(U.direct_pixels / 1000u),
            (unsigned long long)(U.filled_pixels / 1000u), U.resets);
        U.kept_quads = U.direct_quads = U.filled_quads = U.kept_pixels = U.direct_pixels = U.filled_pixels = 0;
        U.log_frame = d->frame;
    }
}
