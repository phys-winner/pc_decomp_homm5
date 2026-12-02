/* The smooth battle-entry transition of the native renderers (port_battle_blur), the Direct3D 9 ->
 * GLES layer's transition targets (android/host/d3d9_gl.c xt_*, aa_*) over the backend interface.
 *
 * The transition (0x00CB31E0) captures the adventure frame into a 256x256 render target (StretchRect,
 * 0x00C2FF20), renders the battle once into another and zooms both across the screen as two draws of
 * ten translucent quads (0x00CB2E10, 0x00CB2FB0), each quad a scaled and shifted copy of the one
 * before: at 2400x1080 about 9x magnified point samples, blocks and ghost copies between the layers.
 * With the switch on:
 *   - the capture of the whole back buffer into a target at least 2x smaller with D3DTEXF_NONE/POINT
 *     is box filtered: a copy with a mip chain, read bilinearly from the nearest larger level;
 *   - a single-level 256x256 32-bit render-target texture an interface quad magnifies becomes a
 *     transition target: a backing at the back buffer's size (256..2048 a side) with mips and a depth
 *     of its own, first filled from the 256x256 image; drawing into it scales viewport and scissor
 *     (the game still sees 256x256), StretchRect and ColorFill write the backing, sampling reads it
 *     trilinearly with the game's addressing;
 *   - an interface draw of several quads of a transition target is layers: one quad at a time, each
 *     blurred along its step to the neighbouring layer and faded out inside its own edges
 *     (H5R_UI_ZOOM, h5r_translate.c), drawn into a canvas of half the target's size (a quarter while
 *     every layer group's steps are long) that goes back with one linear blit before anything else
 *     reads or draws the target;
 *   - any other render target an interface quad magnifies is sampled bicubically (H5R_UI_CUBIC).
 * Off: the 256x256 textures exactly as the game made them. */
#include "h5r_internal.h"
#include "h5r_spec.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define XT_LAYERS 32                     /* quads of one draw taken as layers */
#define XT_QUARTER_SPREAD 16.0f          /* steps (positions) from which the layers are drawn at a quarter */

static float xt_steps_buf[XT_LAYERS][4], xt_rects_buf[XT_LAYERS][4];

/* A texture the switch may back: single level, 256x256, a 32-bit colour render target. */
static int xt_candidate(const h5r_texture *t)
{
    return t && t->rtype == D3DRTYPE_TEXTURE && (t->usage & D3DUSAGE_RENDERTARGET) && t->levels == 1 &&
           t->width == 256 && t->height == 256 && t->has_gpu && t->fmt && !t->fmt->depth && !t->fmt->is_float &&
           t->fmt->bits == 32 && !t->img.native;
}

static int xt_on(void) { return void_port_battle_blur(); }

static h5r_texture *backed(const h5r_surface *s)
{
    h5r_texture *t = s ? s->container : NULL;
    return t && !s->level && t->xt_img.backend && xt_on() ? t : NULL;
}

h5r_image *h5r_xt_target(h5r_device *d, const h5r_surface *s)
{
    (void)d;
    h5r_texture *t = backed(s);
    return t ? &t->xt_img : NULL;
}

/* The depth a drawing into a backing uses (made on demand, D24S8 of its size). */
h5r_image *h5r_xt_depth(h5r_device *d, const h5r_surface *s)
{
    h5r_texture *t = backed(s);
    if (!t) return NULL;
    if (!t->xt_depth.backend) {
        if (!h5r_image_describe(&t->xt_depth, H5R_TEX_2D, t->xt_img.width, t->xt_img.height, 1, 1, 75, D3DUSAGE_DEPTHSTENCIL,
                NULL) || !d->be->image_create(d, &t->xt_depth)) {
            memset(&t->xt_depth, 0, sizeof t->xt_depth);
            return NULL;
        }
    }
    return &t->xt_depth;
}

void h5r_xt_drawn(h5r_device *d)
{
    h5r_texture *t = backed(d->rt[0]);
    if (t) t->xt_dirty = 1;
}

int h5r_xt_scale(const h5r_device *d, double *x, double *y)
{
    h5r_texture *t = backed(d->rt[0]);
    if (!t) return 0;
    *x = t->xt_img.width / 256.0;
    *y = t->xt_img.height / 256.0;
    return 1;
}

h5r_image *h5r_xt_sample(h5r_device *d, h5r_texture *t)
{
    if (!t->xt_img.backend || !xt_on()) return NULL;
    if (t->xt_dirty) { d->be->image_mips(d, &t->xt_img); t->xt_dirty = 0; }
    return &t->xt_img;
}

const uint32_t *h5r_stage_states(h5r_device *d, uint32_t stage, uint32_t scratch[14])
{
    const uint32_t *ss = d->st.ss[stage];
    h5r_texture *t = stage < 20 ? (h5r_texture *)d->st.textures[stage] : NULL;
    if (!t || !t->xt_img.backend || !xt_on()) return ss;
    memcpy(scratch, ss, 14 * sizeof *scratch);
    scratch[5] = scratch[6] = scratch[7] = 2;   /* D3DTEXF_LINEAR magnification, minification and mip filter */
    scratch[9] = 0;                             /* D3DSAMP_MAXMIPLEVEL: every level */
    return scratch;
}

void h5r_xt_surface(h5r_device *d, const h5r_surface *s, h5r_target *t, uint32_t rect[4])
{
    h5r_image *img = h5r_xt_target(d, s);
    if (!img) return;
    for (int i = 0; i < 4; ++i)
        rect[i] = (uint32_t)lround((double)(int32_t)rect[i] * ((i & 1 ? img->height : img->width) / 256.0));
    t->img = img; t->face = t->level = 0;
    s->container->xt_dirty = 1;
}

void h5r_xt_release_texture(h5r_device *d, h5r_texture *t)
{
    if (t->xt_img.backend && d && d->be) d->be->image_destroy(d, &t->xt_img);
    if (t->xt_depth.backend && d && d->be) d->be->image_destroy(d, &t->xt_depth);
    memset(&t->xt_img, 0, sizeof t->xt_img);
    memset(&t->xt_depth, 0, sizeof t->xt_depth);
    if (d && d->xt_canvas_target == &t->xt_img) d->xt_canvas_target = NULL;
}

/* A transition target's backing, filled by magnifying what the game drew into it so far. */
static int adopt(h5r_device *d, h5r_texture *t)
{
    if (!d->backbuffer || !t->surfaces) return 0;
    uint32_t w = d->backbuffer->width, h = d->backbuffer->height;
    w = w > 2048 ? 2048 : w < 256 ? 256 : w;
    h = h > 2048 ? 2048 : h < 256 ? 256 : h;
    h5r_image *img = &t->xt_img;
    if (!h5r_image_describe(img, H5R_TEX_2D, w, h, 1, h5r_mip_levels(w, h, 1), t->format, D3DUSAGE_RENDERTARGET, NULL) ||
        !d->be->image_create(d, img)) {
        memset(img, 0, sizeof *img);
        static int logged;
        if (!logged++) H5R_LOG("transition target backing %ux%u not made: the 256x256 image is used", w, h);
        return 0;
    }
    h5r_target src = { &t->img, 0, 0 }, dst = { img, 0, 0 };
    uint32_t sr[4] = { 0, 0, 256, 256 }, dr[4] = { 0, 0, w, h };
    d->be->blit(d, &src, sr, &dst, dr, 1);
    t->xt_dirty = 1;
    H5R_LOG("transition target %ux%u backed at %ux%u (%u levels)", t->width, t->height, w, h, img->levels);
    return 1;
}

/* ------------------------------------------------------------------ the layers */
static const d3d_vertex_element *element(const h5r_device *d, uint8_t usage, uint8_t index)
{
    const h5r_decl *decl = (const h5r_decl *)d->st.decl;
    for (int i = 0; decl && i < decl->count; ++i)
        if (decl->el[i].type < 17 && decl->el[i].usage == usage && decl->el[i].usage_index == index) return &decl->el[i];
    return NULL;
}

/* uv = map.xy * position + map.zw, per axis, through the vertices of a quad if they all lie on it (an
 * axis-aligned quad, the interface's, 0x00A47260); extent: its size in positions; rect: its corners. */
static int fit(float (*pos)[2], float (*uv)[2], uint32_t count, float map[4], float extent[2], float rect[4])
{
    for (int a = 0; a < 2; ++a) {
        uint32_t lo = 0, hi = 0;
        for (uint32_t i = 1; i < count; ++i) {
            if (pos[i][a] < pos[lo][a]) lo = i;
            if (pos[i][a] > pos[hi][a]) hi = i;
        }
        float span = pos[hi][a] - pos[lo][a], range = uv[hi][a] - uv[lo][a];
        float scale = range / span, offset = uv[lo][a] - scale * pos[lo][a];
        if (!(span > 1.0f) || !isfinite(scale) || !isfinite(offset) || scale == 0.0f) return 0;
        for (uint32_t i = 0; i < count; ++i)
            if (!(fabsf(scale * pos[i][a] + offset - uv[i][a]) <= 1e-3f * fabsf(range) + 1e-5f)) return 0;
        map[a] = scale;
        map[2 + a] = offset;
        extent[a] = span;
        rect[a] = pos[lo][a];
        rect[2 + a] = pos[hi][a];
    }
    return 1;
}

/* The quads of a draw of whole quads (a list of two triangles a quad, or a strip/fan of one), each
 * fitted into maps/extents/rects; their number, 0 when the draw is anything else. The interface's
 * texture coordinates are SHORT2 in shader mode, scaled by its vertex shader's c16 (oT0.xy = v3.xy *
 * c16.xy, 0x00A46BC0); FLOAT2..4 as given. */
static int quads(h5r_device *d, uint32_t primitive, uint32_t start, uint32_t prims, int indexed, int32_t base_vertex,
    const void *up_vertices, uint32_t up_stride, const void *up_indices, int up_index32,
    float (*maps)[4], float (*extents)[2], float (*rects)[4])
{
    const d3d_vertex_element *el[2] = { element(d, 0, 0), element(d, 5, 0) };
    uint32_t per = primitive == 4 ? 6 : 4, n = primitive == 4 ? prims / 2 : 1;
    if (!(primitive == 4 ? prims && !(prims & 1) : (primitive == 5 || primitive == 6) && prims == 2) || n > XT_LAYERS ||
        !el[0] || !el[1] || el[0]->type < 1 || el[0]->type > 3) return 0;
    int shorts = el[1]->type == 6 || el[1]->type == 7;
    if (!shorts && (el[1]->type < 1 || el[1]->type > 3)) return 0;
    float scale[2] = { 1.0f, 1.0f };
    if (shorts && d->st.vs) { scale[0] = d->st.vs_f[16][0]; scale[1] = d->st.vs_f[16][1]; }
    if (!(scale[0] > 0.0f && scale[1] > 0.0f && isfinite(scale[0]) && isfinite(scale[1]))) return 0;
    const uint8_t *vb[2];
    uint32_t stride[2];
    uint64_t limit[2];
    for (int k = 0; k < 2; ++k) {
        limit[k] = UINT64_MAX;
        if (up_vertices && el[k]->stream == 0) {
            vb[k] = (const uint8_t *)up_vertices;
            stride[k] = up_stride;
        } else {
            h5r_buffer *b = el[k]->stream < 16 ? (h5r_buffer *)d->st.streams[el[k]->stream] : NULL;
            uint32_t offset = d->st.stream_offset[el[k]->stream];
            if (!b || offset > b->size) return 0;
            vb[k] = (const uint8_t *)GPTR(b->shadow + offset);
            stride[k] = d->st.stream_stride[el[k]->stream];
            limit[k] = b->size - offset;
        }
    }
    h5r_buffer *ib = indexed && !up_indices ? (h5r_buffer *)d->st.indices : NULL;
    uint32_t isize = ib && ib->format == 102 ? 4u : 2u;
    if (indexed && !up_indices && !ib) return 0;
    for (uint32_t q = 0; q < n; ++q) {
        float values[2][6][2];
        for (uint32_t i = 0; i < per; ++i) {
            uint32_t at_n = q * per + i, v = start + at_n;
            if (indexed && up_indices) {
                v = up_index32 ? ((const uint32_t *)up_indices)[at_n] : ((const uint16_t *)up_indices)[at_n];
            } else if (indexed) {
                uint64_t at = ((uint64_t)start + at_n) * isize;
                if (at + isize > ib->size) return 0;
                const uint8_t *p = (const uint8_t *)GPTR(ib->shadow) + at;
                uint32_t raw;
                if (isize == 4) memcpy(&raw, p, 4); else { uint16_t s16; memcpy(&s16, p, 2); raw = s16; }
                v = (uint32_t)((int64_t)raw + base_vertex);
            }
            for (int k = 0; k < 2; ++k) {
                uint64_t at = (uint64_t)v * stride[k] + el[k]->offset;
                if (at + (k && shorts ? 4u : 8u) > limit[k]) return 0;
                if (k && shorts) {
                    int16_t s[2];
                    memcpy(s, vb[k] + at, sizeof s);
                    values[1][i][0] = s[0] * scale[0];
                    values[1][i][1] = s[1] * scale[1];
                } else memcpy(values[k][i], vb[k] + at, sizeof values[k][i]);
            }
        }
        if (!fit(values[0], values[1], per, maps[q], extents[q], rects[q])) return 0;
    }
    return (int)n;
}

/* The step of each layer to its neighbour (the layer drawn before it; the first layer's is to the
 * second) as a function of its own uv: duv = step.xy * uv + step.zw (positions cancel). */
static void steps_of(float (*maps)[4], int n, float (*steps)[4])
{
    for (int q = 0; q < n; ++q) {
        const float *a = maps[q], *b = maps[q ? q - 1 : 1];
        for (int axis = 0; axis < 2; ++axis) {
            float k = n > 1 ? 1.0f - b[axis] / a[axis] : 0.0f;
            steps[q][axis] = k;
            steps[q][2 + axis] = n > 1 ? a[2 + axis] - b[2 + axis] - k * a[2 + axis] : 0.0f;
        }
    }
}

/* ------------------------------------------------------------------ the canvas */
static void image_free(h5r_device *d, h5r_image *img)
{
    if (img->backend) d->be->image_destroy(d, img);
    memset(img, 0, sizeof *img);
}

void h5r_xt_flush(h5r_device *d)
{
    h5r_image *target = d->xt_canvas_target;
    if (!target) return;
    d->xt_canvas_target = NULL;
    if (!d->xt_canvas.backend || !target->backend) return;
    h5r_target src = { &d->xt_canvas, 0, 0 }, dst = { target, 0, 0 };
    uint32_t sr[4] = { 0, 0, d->xt_canvas_w, d->xt_canvas_h }, dr[4] = { 0, 0, target->width, target->height };
    d->be->blit(d, &src, sr, &dst, dr, 1);
}

/* The canvas of this frame's layers: a quarter of the target while every transition draw of the
 * frame has long steps (this one, and all of the previous frame), else half; the first frame of a
 * transition is half. */
static int canvas_divisor(h5r_device *d, float spread)
{
    float least = spread < d->xt_spread_last ? spread : d->xt_spread_last;
    return least >= XT_QUARTER_SPREAD ? 4 : 2;
}

/* A layer draw renders into the canvas (1) or into the target itself (0: several or multisampled
 * targets, float formats). */
static int canvas_begin(h5r_device *d, float spread)
{
    h5r_target c[4], z;
    d->xt_canvas_draw = 0;
    if (h5r_targets(d, c, &z) != 1 || !c[0].img || c[0].level || c[0].face || c[0].img->samples > 1 ||
        c[0].img->depth_stencil || (c[0].img->fmt && c[0].img->fmt->is_float) || c[0].img->kind != H5R_TEX_2D) {
        h5r_xt_flush(d);
        return 0;
    }
    h5r_image *target = c[0].img;
    if (d->xt_canvas_target && d->xt_canvas_target != target) h5r_xt_flush(d);
    if (!d->xt_canvas_target) {
        uint32_t w = (target->width + 1) / 2, h = (target->height + 1) / 2;
        h5r_image *cv = &d->xt_canvas;
        if (cv->backend && (cv->width != w || cv->height != h || cv->d3dfmt != target->d3dfmt)) image_free(d, cv);
        if (!cv->backend) {
            if (!h5r_image_describe(cv, H5R_TEX_2D, w, h, 1, 1, target->d3dfmt, D3DUSAGE_RENDERTARGET, NULL) ||
                !d->be->image_create(d, cv)) {
                memset(cv, 0, sizeof *cv);
                return 0;
            }
            H5R_LOG("transition layers drawn at up to %ux%u for %ux%u", w, h, target->width, target->height);
        }
        /* the target so far, reduced */
        d->xt_canvas_div = canvas_divisor(d, spread);
        uint32_t k = (uint32_t)d->xt_canvas_div;
        d->xt_canvas_w = (target->width + k - 1) / k;
        d->xt_canvas_h = (target->height + k - 1) / k;
        h5r_target src = { target, 0, 0 }, dst = { cv, 0, 0 };
        uint32_t sr[4] = { 0, 0, target->width, target->height }, dr[4] = { 0, 0, d->xt_canvas_w, d->xt_canvas_h };
        if (!d->be->blit(d, &src, sr, &dst, dr, 1)) return 0;
        d->xt_canvas_target = target;
    }
    d->xt_canvas_draw = 1;
    return 1;
}

/* ------------------------------------------------------------------ a draw */
void h5r_xt_draw(h5r_device *d, h5r_draw *draw, uint32_t primitive, uint32_t start, uint32_t prims, int indexed,
    int32_t base_vertex, const void *up_vertices, uint32_t up_stride, const void *up_indices, int up_index32)
{
    d->xt_canvas_draw = 0;
    if (!xt_on() || !d3d_gl_ui_quads_drawing() || !h5r_ui_color_pass(d)) { h5r_xt_flush(d); return; }
    h5r_texture *t0 = (h5r_texture *)d->st.textures[0];
    int layered = 0;
    if (xt_candidate(t0)) {
        static float maps[XT_LAYERS][4], extents[XT_LAYERS][2], rects[XT_LAYERS][4];
        int n = quads(d, primitive, start, prims, indexed, base_vertex, up_vertices, up_stride, up_indices, up_index32,
                      maps, extents, rects);
        for (int q = 0; q < n && !t0->xt_img.backend; ++q)
            if (extents[q][0] > (float)t0->width && extents[q][1] > (float)t0->height) adopt(d, t0);
        if (t0->xt_img.backend && n >= 2) {
            steps_of(maps, n, xt_steps_buf);
            const float view[4] = { (float)d->st.viewport[0], (float)d->st.viewport[1],
                                    (float)d->st.viewport[0] + (float)d->st.viewport[2],
                                    (float)d->st.viewport[1] + (float)d->st.viewport[3] };
            /* each layer's uv rectangle of its edges inside the viewport (those on its border stay sharp) */
            for (int q = 0; q < n; ++q)
                for (int a = 0; a < 2; ++a) {
                    float u0 = maps[q][a] * rects[q][a] + maps[q][2 + a], u1 = maps[q][a] * rects[q][2 + a] + maps[q][2 + a];
                    int inside0 = rects[q][a] > view[a] + 1.0f, inside1 = rects[q][2 + a] < view[2 + a] - 1.0f;
                    if (u0 > u1) {
                        float u = u0; u0 = u1; u1 = u;
                        int i = inside0; inside0 = inside1; inside1 = i;
                    }
                    xt_rects_buf[q][a] = inside0 ? u0 : -1e4f;
                    xt_rects_buf[q][2 + a] = inside1 ? u1 : 1e4f;
                }
            /* the longest step of the draw at its quads' corners, in positions (duv / map.xy) */
            float spread = 0.0f;
            for (int q = 0; q < n; ++q)
                for (int c = 0; c < 4; ++c) {
                    float s2 = 0.0f;
                    for (int a = 0; a < 2; ++a) {
                        float p = rects[q][(c >> a & 1) ? 2 + a : a], uv = maps[q][a] * p + maps[q][2 + a];
                        float step = (xt_steps_buf[q][a] * uv + xt_steps_buf[q][2 + a]) / maps[q][a];
                        s2 += step * step;
                    }
                    if (s2 > spread * spread) spread = sqrtf(s2);
                }
            if (d->frame != d->xt_spread_frame) {
                d->xt_spread_last = d->xt_spread_frame + 1 == d->frame ? d->xt_spread_now : 0.0f;
                d->xt_spread_frame = d->frame;
                d->xt_spread_now = spread;
            } else if (spread < d->xt_spread_now) d->xt_spread_now = spread;
            draw->ui_filter = H5R_UI_ZOOM;
            draw->parts = n;
            draw->part_blur = (const float (*)[4])xt_steps_buf;
            draw->part_rect = (const float (*)[4])xt_rects_buf;
            layered = 1;
            canvas_begin(d, spread);
        }
    }
    if (!layered) {
        h5r_xt_flush(d);
        /* another render target an interface quad magnifies: bicubic (exact at 1:1) */
        if (t0 && t0->rtype == D3DRTYPE_TEXTURE && (t0->usage & D3DUSAGE_RENDERTARGET) && t0->fmt && !t0->fmt->depth &&
            !t0->xt_img.backend)
            draw->ui_filter = H5R_UI_CUBIC;
    }
}

void h5r_xt_draw_done(h5r_device *d) { d->xt_canvas_draw = 0; }

/* ------------------------------------------------------------------ the capture */
/* The smallest mip level of a w x h image still at least dw x dh (0: not a 2x downscale). */
static uint32_t level_for(uint32_t w, uint32_t h, uint32_t dw, uint32_t dh)
{
    if (!dw || !dh || w < 2 * dw || h < 2 * dh) return 0;
    uint32_t level = 0;
    while (level < 15 && (w >> (level + 1)) >= dw && (h >> (level + 1)) >= dh) ++level;
    return level;
}

int h5r_xt_capture(h5r_device *d, const h5r_surface *src_surface, const h5r_target *src, const uint32_t sr[4],
    const h5r_target *dst, const uint32_t dr[4], uint32_t filter)
{
    if (!xt_on() || filter >= 2 || src_surface != d->backbuffer || !src->img || !dst->img || src->img->depth_stencil ||
        dst->img->depth_stencil || (src->img->fmt && src->img->fmt->is_float) || src->img->native ||
        sr[0] || sr[1] || sr[2] != src->img->width || sr[3] != src->img->height ||
        dr[0] || dr[1] || dr[2] != dst->img->width || dr[3] != dst->img->height) return 0;
    uint32_t level = level_for(src->img->width, src->img->height, dst->img->width, dst->img->height);
    if (!level) return 0;
    h5r_image *aa = &d->xt_aa;
    uint32_t w = src->img->width, h = src->img->height;
    if (aa->backend && (aa->width != w || aa->height != h || aa->d3dfmt != src->img->d3dfmt)) image_free(d, aa);
    if (!aa->backend) {
        if (!h5r_image_describe(aa, H5R_TEX_2D, w, h, 1, h5r_mip_levels(w, h, 1), src->img->d3dfmt, D3DUSAGE_RENDERTARGET, NULL) ||
            !d->be->image_create(d, aa)) {
            memset(aa, 0, sizeof *aa);
            return 0;
        }
    }
    h5r_target whole = { aa, 0, 0 };
    uint32_t all[4] = { 0, 0, w, h };
    if (!d->be->blit(d, src, all, &whole, all, 0)) return 0;
    d->be->image_mips(d, aa);
    h5r_target from = { aa, 0, level };
    uint32_t lr[4] = { 0, 0, w >> level ? w >> level : 1, h >> level ? h >> level : 1 };
    return d->be->blit(d, &from, lr, dst, dr, 1);
}

void h5r_xt_release(h5r_device *d)
{
    d->xt_canvas_target = NULL;
    d->xt_canvas_draw = 0;
    image_free(d, &d->xt_canvas);
    image_free(d, &d->xt_aa);
}
