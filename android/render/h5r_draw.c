/* A draw of the native renderers: the device state resolved into an h5r_draw
 * packet for the backend (Painkiller's model, wiki note 23), with the
 * semantics of the Direct3D 9 -> GLES layer the engine was verified against
 * (android/host/d3d9_gl.c, d3d9_shader.c, d3d9_ff.c): the fog model of
 * d3d_fog_state, the effective alpha test, ps_1_x sampler types taken from
 * the bound textures, the pending buffer pages a draw reads. */
#include "h5r_internal.h"
#include "h5r_spec.h"
#include "h5r_geometry.h"
#include "h5r_gather.h"
#include "../host/native_mode.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/system_properties.h>

int h5r_trace_frame;

uint32_t h5r_prim_vertices(uint32_t type, uint32_t prims)
{
    switch (type) {
    case 1: return prims;
    case 2: return prims * 2;
    case 3: return prims + 1;
    case 4: return prims * 3;
    case 5: case 6: return prims + 2;
    default: return 0;
    }
}

h5r_image *h5r_stage_image(h5r_device *d, uint32_t stage)
{
    if (stage >= 20) return NULL;
    h5r_texture *t = (h5r_texture *)d->st.textures[stage];
    if (!t || !t->has_gpu) return NULL;
    h5r_image *backing = t->xt_img.backend ? h5r_xt_sample(d, t) : NULL;
    if (backing) return backing;
    if (t->mips_dirty) h5r_texture_generate_mips(t);
    return &t->img;
}

int h5r_targets(h5r_device *d, h5r_target color[4], h5r_target *depth)
{
    int n = 0;
    for (int i = 0; i < 4; ++i) {
        memset(&color[i], 0, sizeof color[i]);
        if (d->rt[i]) h5r_surface_target(d->rt[i], &color[i]);
        if (color[i].img) n = i + 1;
    }
    memset(depth, 0, sizeof *depth);
    if (d->ds) h5r_surface_target(d->ds, depth);
    if (d->xt_canvas_draw && d->xt_canvas.backend) {
        /* a battle transition's layers: into the canvas of their target, without depth */
        color[0].img = &d->xt_canvas; color[0].face = color[0].level = 0;
        memset(depth, 0, sizeof *depth);
        return n;
    }
    h5r_image *backing = h5r_xt_target(d, d->rt[0]);
    if (backing) {
        color[0].img = backing; color[0].face = color[0].level = 0;
        if (depth->img) { depth->img = h5r_xt_depth(d, d->rt[0]); depth->face = depth->level = 0; }
        return n;
    }
    if (h5r_ui_redirected(d)) {
        color[0].img = &d->ui_img; color[0].face = color[0].level = 0;
        /* the bound depth stands for its scaled copy (h5r_ui_prepare); without one the pass has none */
        if (depth->img) {
            depth->img = d->ui_depth.backend && d->ds == d->ui_depth_source ? &d->ui_depth : NULL;
            depth->face = depth->level = 0;
        }
    }
    return n;
}

/* ------------------------------------------------- the interface over a smaller scene */
extern int void_android_display_size(int *w, int *h) __attribute__((weak));
extern int h5r_gles_display_size(int *w, int *h);

int h5r_ui_redirected(const h5r_device *d)
{
    return d->ui_active && d->ui_img.backend && d->backbuffer && d->rt[0] == d->backbuffer;
}

/* The engine's 2D-quad helper also copies shadow maps and other scene data.
 * Their alpha is data (shadow height), not coverage: alpha-aware UI kernels
 * would turn white RGB with zero height black. Only display colour passes,
 * including an adopted battle-transition target, use the UI filters. */
int h5r_ui_color_pass(h5r_device *d)
{
    return d->rt[0] && (d->rt[0] == d->backbuffer || h5r_xt_target(d, d->rt[0]) != NULL);
}

/* The scale of the target drawn now against what the game sees: a transition target's backing (h5r_blur.c)
   or the interface image over a smaller scene; 0 when it is drawn as it is. */
static int target_scale(const h5r_device *d, double *x, double *y)
{
    if (h5r_xt_scale(d, x, y)) return 1;
    if (!h5r_ui_redirected(d)) return 0;
    *x = (double)d->ui_img.width / d->backbuffer->width;
    *y = (double)d->ui_img.height / d->backbuffer->height;
    return 1;
}

void h5r_scale_rect(const h5r_device *d, const uint32_t in[4], uint32_t out[4])
{
    memcpy(out, in, 4 * sizeof *out);
    double x, y;
    if (target_scale(d, &x, &y)) {
        int32_t left = (int32_t)lround((int32_t)in[0] * x), top = (int32_t)lround((int32_t)in[1] * y);
        out[0] = (uint32_t)left; out[1] = (uint32_t)top;
        out[2] = (uint32_t)((int32_t)lround(((int32_t)in[2] + (double)(int32_t)in[0]) * x) - left);
        out[3] = (uint32_t)((int32_t)lround(((int32_t)in[3] + (double)(int32_t)in[1]) * y) - top);
    }
    if (d->xt_canvas_draw && d->xt_canvas_div > 1) {
        /* the layers' canvas holds the target reduced (the old layer's xt_canvas_begin) */
        uint32_t k = (uint32_t)d->xt_canvas_div;
        out[0] = (uint32_t)((int32_t)out[0] / (int32_t)k); out[1] = (uint32_t)((int32_t)out[1] / (int32_t)k);
        out[2] = (out[2] + k - 1) / k; out[3] = (out[3] + k - 1) / k;
    }
}

void h5r_scale_edges(const h5r_device *d, int32_t rect[4])
{
    double x, y;
    if (!target_scale(d, &x, &y)) return;
    rect[0] = (int32_t)lround(rect[0] * x); rect[2] = (int32_t)lround(rect[2] * x);
    rect[1] = (int32_t)lround(rect[1] * y); rect[3] = (int32_t)lround(rect[3] * y);
}

int h5r_present_hold;   /* set around one present: show nothing, keep the last shown frame */
h5r_image *h5r_present_image(h5r_device *d)
{
    if (h5r_present_hold) return NULL;
    if (d->ui_active && d->ui_img.backend) return &d->ui_img;
    return d->backbuffer && d->backbuffer->has_gpu ? &d->backbuffer->img : NULL;
}

static void ui_image_free(h5r_device *d, h5r_image *img)
{
    if (img->backend) d->be->image_destroy(d, img);
    memset(img, 0, sizeof *img);
}

void h5r_ui_release(h5r_device *d)
{
    ui_image_free(d, &d->ui_img);
    ui_image_free(d, &d->ui_depth);
    ui_image_free(d, &d->ui_tmp);
    d->ui_depth_source = NULL;
    d->ui_active = 0;
    h5r_ui_cache_release(d);
}

/* An interface image of w x h in `format` (re)made when it does not match; 0 when it cannot be made. */
static int ui_image(h5r_device *d, h5r_image *img, uint32_t w, uint32_t h, uint32_t format, uint32_t usage)
{
    if (img->backend && (img->width != w || img->height != h || img->d3dfmt != format)) ui_image_free(d, img);
    if (img->backend) return 1;
    if (!h5r_image_describe(img, H5R_TEX_2D, w, h, 1, 1, format, usage, NULL) || !d->be->image_create(d, img)) {
        memset(img, 0, sizeof *img);
        return 0;
    }
    return 1;
}

void h5r_ui_resolve(h5r_device *d)
{
    h5r_xt_flush(d);
    if (!d->ui_active || !d->ui_img.backend || !d->backbuffer || !d->backbuffer->has_gpu) return;
    h5r_image *bb = &d->backbuffer->img;
    h5r_target src = { &d->ui_img, 0, 0 }, dst = { bb, 0, 0 };
    uint32_t sr[4] = { 0, 0, d->ui_img.width, d->ui_img.height }, dr[4] = { 0, 0, bb->width, bb->height };
    d->be->blit(d, &src, sr, &dst, dr, 1);
}

void h5r_ui_surface(h5r_device *d, const h5r_surface *s, h5r_target *t, uint32_t rect[4])
{
    if (!d->ui_active || !d->ui_img.backend || !s || s != d->backbuffer) return;
    double x = (double)d->ui_img.width / s->width, y = (double)d->ui_img.height / s->height;
    t->img = &d->ui_img; t->face = t->level = 0;
    rect[0] = (uint32_t)lround((int32_t)rect[0] * x); rect[2] = (uint32_t)lround((int32_t)rect[2] * x);
    rect[1] = (uint32_t)lround((int32_t)rect[1] * y); rect[3] = (uint32_t)lround((int32_t)rect[3] * y);
}

/* The interface's depth cleared (depth 1, stencil 0) when the backend cannot copy depth (Vulkan
   formats without blits): the bound state is borrowed for one clear of the whole image. */
static void ui_depth_clear(h5r_device *d)
{
    uint32_t vp[4], scissor = d->st.rs[174];
    memcpy(vp, d->st.viewport, sizeof vp);
    d->st.viewport[0] = d->st.viewport[1] = 0;
    d->st.viewport[2] = d->backbuffer->width; d->st.viewport[3] = d->backbuffer->height;
    d->st.rs[174] = 0;
    d->be->clear(d, 0, NULL, 6u, 0, 1.0f, 0);
    memcpy(d->st.viewport, vp, sizeof vp);
    d->st.rs[174] = scissor;
}

/* The old layer's ui_prepare_depth: while the interface is drawn, a depth surface bound with the
   back buffer is copied into the interface's depth, scaled; a draw into another target forgets the
   copy, so a return to the back buffer copies that surface again. */
void h5r_ui_prepare(h5r_device *d)
{
    if (!d->ui_active) return;
    if (d->rt[0] != d->backbuffer) { d->ui_depth_source = NULL; return; }
    h5r_surface *ds = d->ds;
    if (ds == d->ui_depth_source) return;
    d->ui_depth_source = NULL;
    if (!ds || !ds->has_gpu) return;
    uint32_t w = d->ui_img.width, h = d->ui_img.height;
    if (!ui_image(d, &d->ui_depth, w, h, ds->format, D3DUSAGE_DEPTHSTENCIL)) {
        /* as the old layer: what the interface drew goes back to the back buffer, the rest is drawn there */
        H5R_LOG("UI depth %ux%u (format %u) not made: the interface draws at the scene's size", w, h, ds->format);
        h5r_ui_resolve(d);
        d->ui_active = 0;
        return;
    }
    h5r_target src, dst = { &d->ui_depth, 0, 0 };
    uint32_t bw = d->backbuffer->width, bh = d->backbuffer->height;
    uint32_t sw = ds->width < bw ? ds->width : bw, sh = ds->height < bh ? ds->height : bh;
    uint32_t sr[4] = { 0, 0, sw, sh };
    uint32_t dr[4] = { 0, 0, (uint32_t)lround((double)sw * w / bw), (uint32_t)lround((double)sh * h / bh) };
    d->ui_depth_source = ds;
    int copied = 0, by_pass = 0;
    if (h5r_surface_target(ds, &src)) {
        if (ds->img.samples <= 1 && !h5r_force_depth_pass) copied = d->be->blit(d, &src, sr, &dst, dr, 0);
        if (!copied && d->be->depth_copy) copied = by_pass = d->be->depth_copy(d, &src, sr, &d->ui_depth, dr);
    }
    static int logged_pass, logged_clear;
    if (by_pass && !logged_pass++)
        H5R_LOG("UI depth: copied by a depth pass (%s depth %ux%u -> %ux%u, stencil cleared)",
            ds->img.samples > 1 ? "multisampled" : "unblittable", sw, sh, dr[2], dr[3]);
    if (!copied) {
        if (!logged_clear++) H5R_LOG("UI depth: the scene's depth cannot be copied, the interface's starts cleared");
        ui_depth_clear(d);
    }
}

/* At the frame's first UI quad on the back buffer, when the window is larger than the back buffer:
   the scene into a window-sized image (bilinear), later back-buffer draws there. */
void h5r_ui_promote(h5r_device *d)
{
    if (d->ui_active || !d->backbuffer || !d->backbuffer->has_gpu || d->rt[0] != d->backbuffer || d->rt[1] || d->rt[2] ||
        d->rt[3] || !void_android_display_size) return;
    int ww = 0, wh = 0;
    int sized = d->be == &h5r_gles_backend ? h5r_gles_display_size(&ww, &wh) : void_android_display_size(&ww, &wh);
    if (!sized || ww <= 0 || wh <= 0) return;
    h5r_image *bb = &d->backbuffer->img;
    int32_t x, y, w, h;
    h5r_fit(bb->width, bb->height, (uint32_t)ww, (uint32_t)wh, &x, &y, &w, &h);
    if ((uint32_t)w <= bb->width && (uint32_t)h <= bb->height) return;
    if ((d3d_gl_limits.max_texture && ((uint32_t)w > d3d_gl_limits.max_texture || (uint32_t)h > d3d_gl_limits.max_texture)))
        return;
    int fresh = !d->ui_img.backend || d->ui_img.width != (uint32_t)w || d->ui_img.height != (uint32_t)h;
    if (!ui_image(d, &d->ui_img, (uint32_t)w, (uint32_t)h, bb->d3dfmt, D3DUSAGE_RENDERTARGET)) return;
    /* The player's world filter and sharpness (port_world_filter: 0 bilinear, 1 bicubic, 2 FSR1, 3 SGSR 1;
       port_sharpness 0 leaves RCAS out), as d3d_filter_blit of the old layer. */
    int mode = void_port_filter(0);
    float sharpness = void_port_sharpness();
    int filtered = 0;
    if (mode >= 1 && mode <= 3 && d->be->filter) {
        h5r_image *tmp = NULL;
        if (mode == 2 && sharpness > 0 && ui_image(d, &d->ui_tmp, (uint32_t)w, (uint32_t)h, bb->d3dfmt, D3DUSAGE_RENDERTARGET))
            tmp = &d->ui_tmp;
        filtered = d->be->filter(d, bb, &d->ui_img, tmp, mode, exp2f(-2.0f * (1.0f - sharpness)));
    }
    if (!filtered) {
        h5r_target src = { bb, 0, 0 }, dst = { &d->ui_img, 0, 0 };
        uint32_t sr[4] = { 0, 0, bb->width, bb->height }, dr[4] = { 0, 0, (uint32_t)w, (uint32_t)h };
        if (!d->be->blit(d, &src, sr, &dst, dr, 1)) return;
    }
    if (fresh) H5R_LOG("UI %dx%d over scene %ux%u (world filter %d%s, sharpness %.2f)", w, h, bb->width, bb->height, mode,
        filtered ? "" : ": bilinear", (double)sharpness);
    d->ui_active = 1;
    d->ui_depth_source = NULL;
}

/* ---------------------------------------------------------------- fog */
static float rs_float(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

static int pretransformed(h5r_device *d)
{
    const h5r_decl *decl = (const h5r_decl *)d->st.decl;
    for (int i = 0; decl && i < decl->count; ++i)
        if (decl->el[i].usage == 9 && decl->el[i].usage_index == 0 && decl->el[i].type < 17) return 1;
    return 0;
}

/* d3d9_ff.c d3d_fog_state: the pixel formula (H5R_FOG_*), the fixed-function
 * vertex half's coordinate (H5R_FOGC_*) or, for a game vertex shader, whether
 * table fog takes its clip-space z; params (end, scale, density, 0), colour. */
static int fog_state(h5r_device *d, int vs_major, int ps_major, uint32_t *coord, int *depth, float params[4], float color[4])
{
    const uint32_t *rs = d->st.rs;
    *coord = H5R_FOGC_NONE;
    *depth = 0;
    if (!void_port_fog() || !rs[28] || ps_major >= 3 || vs_major >= 3) return H5R_FOG_OFF;
    uint32_t table = rs[35], vertex = rs[140];
    int transformed = !vs_major && pretransformed(d);
    int formula, ffp = 1;
    if (table == 0) {
        if (vs_major || vertex == 0 || transformed) {
            formula = H5R_FOG_LINEAR;                       /* start 1, end 0: f = c */
            ffp = 0;
            *coord = vs_major ? H5R_FOGC_NONE : H5R_FOGC_SPECULAR;
        } else {
            formula = vertex == 1 ? H5R_FOG_EXP : vertex == 2 ? H5R_FOG_EXP2 : H5R_FOG_LINEAR;
            *coord = rs[48] ? H5R_FOGC_RANGE : H5R_FOGC_DEPTH;
        }
    } else {
        formula = table == 1 ? H5R_FOG_EXP : table == 2 ? H5R_FOG_EXP2 : H5R_FOG_LINEAR;
        const float *p = d->st.transforms[3];
        int ortho = p[3] == 0.0f && p[7] == 0.0f && p[11] == 0.0f && p[15] == 1.0f;
        if (vs_major) *depth = 1;
        else *coord = transformed ? H5R_FOGC_TRANSFORMED : ortho ? H5R_FOGC_ORTHO : H5R_FOGC_DEPTH;
    }
    float start = 1.0f, end = 0.0f;
    if (ffp) { start = rs_float(rs[36]); end = rs_float(rs[37]); }
    params[0] = ffp && start == end ? 0.0f : end;
    params[1] = ffp && start == end ? 0.0f : 1.0f / (end - start);
    params[2] = rs_float(rs[38]);
    params[3] = 0.0f;
    uint32_t c = rs[34];
    color[0] = ((c >> 16) & 255) / 255.0f; color[1] = ((c >> 8) & 255) / 255.0f; color[2] = (c & 255) / 255.0f;
    color[3] = 1.0f;
    return formula;
}

/* --------------------------------------------------------- shaders */
/* ps_1_x declares no sampler types: the bound textures decide (d3d9_shader.c legacy_sampler_types). */
static uint32_t legacy_sampler_types(h5r_device *d, const h5r_shader *ps)
{
    uint32_t types = 0;
    const h5r_lib_shader *base = ps->lib;
    uint32_t used = base ? base->samplers : 0xFFu;
    for (uint32_t slot = 0; slot < 8; ++slot) {
        if (!(used & (1u << slot))) continue;
        h5r_texture *t = (h5r_texture *)d->st.textures[slot];
        uint32_t type = t && t->rtype == D3DRTYPE_CUBETEXTURE ? 1u : t && t->rtype == D3DRTYPE_VOLUMETEXTURE ? 2u : 0u;
        types |= type << (slot * 2);
    }
    return types;
}

static const h5r_lib_shader *pixel_entry(h5r_device *d, h5r_shader *ps)
{
    if (ps->major != 1) return ps->lib;
    uint32_t types = legacy_sampler_types(d, ps);
    if (!types && ps->lib) return ps->lib;
    for (int i = 0; i < ps->variant_count; ++i) if (ps->variant_types[i] == types) return ps->variants[i];
    const h5r_lib_shader *e = h5r_lib_shader_for(1, ps->bytecode, ps->size, types, d->backend_kind == H5R_BACKEND_GLES);
    if (!e && types) {
        /* the nearest map the library has: each cube register alone */
        for (uint32_t r = 0; r < 8 && !e; ++r)
            if (((types >> (2 * r)) & 3u) == 1u) e = h5r_lib_shader_for(1, ps->bytecode, ps->size, 1u << (2 * r), 0);
    }
    if (!e) e = ps->lib;
    if (ps->variant_count < 8) {
        ps->variants[ps->variant_count] = e;
        ps->variant_types[ps->variant_count] = types;
        ++ps->variant_count;
    }
    return e;
}

/* Packed constants of a stage for this shader: float block then ints then
 * bools (std140: 16 bytes each). Returns the byte size written to `out`. */
uint32_t h5r_pack_constants(const h5r_lib_shader *x, const d3d_state *st, uint8_t *out, uint32_t cap)
{
    uint32_t total = 16u * (uint32_t)(x->f_total + x->i_total + x->b_total);
    if (!total || total > cap) return 0;
    memset(out, 0, total);
    const h5r_lib_map *map = x->maps;
    const float (*f)[4] = x->pixel ? (const float (*)[4])st->ps_f : (const float (*)[4])st->vs_f;
    uint32_t fmax = x->pixel ? 224 : 256;
    for (int k = 0; k < x->fmap_count; ++k, ++map) {
        uint32_t reg = map->reg, dst = map->dst, count = map->count;
        if (reg >= fmax || dst >= x->f_total) continue;
        if (count > fmax - reg) count = fmax - reg;
        if (count > x->f_total - dst) count = x->f_total - dst;
        memcpy(out + 16u * dst, f[reg], 16u * count);
    }
    for (int k = 0; k < x->texbem_count; ++k) {
        uint32_t stage = x->texbem_stage[k], dst = x->texbem_dst[k];
        if (stage >= 8 || dst + 1 >= x->f_total) continue;
        float *m = (float *)(out + 16 * dst);
        memcpy(&m[0], &st->tss[stage][7], 4); memcpy(&m[1], &st->tss[stage][8], 4);
        memcpy(&m[2], &st->tss[stage][9], 4); memcpy(&m[3], &st->tss[stage][10], 4);
        memcpy(&m[4], &st->tss[stage][22], 4); memcpy(&m[5], &st->tss[stage][23], 4);
    }
    uint8_t *ip = out + 16u * x->f_total;
    const int32_t (*iv)[4] = x->pixel ? st->ps_i : st->vs_i;
    for (int k = 0; k < x->imap_count; ++k, ++map)
        for (int r = 0; r < map->count; ++r) {
            uint32_t reg = (uint32_t)map->reg + (uint32_t)r, dst = (uint32_t)map->dst + (uint32_t)r;
            if (reg < 16 && dst < x->i_total) memcpy(ip + 16 * dst, iv[reg], 16);
        }
    uint8_t *bp = ip + 16u * x->i_total;
    const int32_t *bv = x->pixel ? st->ps_b : st->vs_b;
    for (int k = 0; k < x->bmap_count; ++k, ++map)
        for (int r = 0; r < map->count; ++r) {
            uint32_t reg = (uint32_t)map->reg + (uint32_t)r, dst = (uint32_t)map->dst + (uint32_t)r;
            if (reg < 16 && dst < x->b_total) { int32_t v = bv[reg] != 0; memcpy(bp + 16 * dst, &v, 4); }
        }
    return total;
}

/* How a vertex input of this element type reaches the shader: OpenGL ES
 * converts integer types itself and has no BGRA attribute; Vulkan reads the
 * integer types through UNORM/SNORM formats (USCALED/SSCALED are optional,
 * Adreno has none) and the shader scales them back. */
uint8_t h5r_decode_mode(uint8_t type, int vulkan)
{
    if (type == 4) return H5R_DECODE_BGRA;
    if (!vulkan) return H5R_DECODE_NONE;
    switch (type) {
    case 5: return H5R_DECODE_UBYTE4;
    case 6: return H5R_DECODE_SHORT2;
    case 7: return H5R_DECODE_SHORT4;
    case 13: return H5R_DECODE_UDEC3;
    default: return H5R_DECODE_NONE;
    }
}

static const d3d_vertex_element *find_input(const h5r_decl *decl, const h5r_lib_shader *vs, uint32_t loc)
{
    if (!vs) {
        for (int i = 0; i < decl->count; ++i)
            if (decl->el[i].type < 17 && h5r_ff_input_location(decl->el[i].usage, decl->el[i].usage_index) == (int)loc)
                return &decl->el[i];
        return NULL;
    }
    if (loc >= vs->attr_count) return NULL;
    uint8_t u = vs->attr_usage[loc], ui = vs->attr_index[loc];
    for (int i = 0; i < decl->count; ++i)
        if (decl->el[i].type < 17 && decl->el[i].usage == u && decl->el[i].usage_index == ui) return &decl->el[i];
    /* POSITION and POSITIONT stand in for each other, as Direct3D links them. */
    if (u == 0 || u == 9)
        for (int i = 0; i < decl->count; ++i)
            if (decl->el[i].type < 17 && (decl->el[i].usage == 0 || decl->el[i].usage == 9) && decl->el[i].usage_index == ui)
                return &decl->el[i];
    return NULL;
}

const d3d_vertex_element *h5r_input_element(h5r_device *d, const h5r_lib_shader *vs, uint32_t loc)
{
    h5r_decl *decl = (h5r_decl *)d->st.decl;
    if (!decl || loc >= 16) return NULL;
    if (!decl->input_valid || decl->input_shader != vs) {
        for (uint32_t i = 0; i < 16; ++i) {
            const d3d_vertex_element *e = find_input(decl, vs, i);
            decl->input_element[i] = e ? (uint8_t)(e - decl->el + 1) : 0;
        }
        decl->input_shader = vs;
        decl->input_valid = 1;
        decl->decode_vulkan = -1;
    }
    uint8_t index = decl->input_element[loc];
    return index ? &decl->el[index - 1] : NULL;
}

uint64_t h5r_decode_modes(h5r_device *d, const h5r_lib_shader *vs, int vulkan, uint8_t modes[16])
{
    h5r_decl *decl = (h5r_decl *)d->st.decl;
    if (decl && decl->input_valid && decl->input_shader == vs && decl->decode_vulkan == vulkan) {
        memcpy(modes, decl->decode_modes, sizeof decl->decode_modes);
        return decl->decode_key;
    }
    uint64_t key = 0;
    for (uint32_t loc = 0; loc < 16; ++loc) {
        const d3d_vertex_element *e = h5r_input_element(d, vs, loc);
        modes[loc] = e ? h5r_decode_mode(e->type, vulkan) : 0;
        key |= (uint64_t)modes[loc] << (3 * loc);
    }
    if (decl) {
        decl->decode_vulkan = vulkan;
        memcpy(decl->decode_modes, modes, sizeof decl->decode_modes);
        decl->decode_key = key;
    }
    return key;
}

char *h5r_gles_program_text(const char *body, const char *defines)
{
    size_t n = strlen(body) + strlen(defines) + 32;
    char *out = (char *)malloc(n);
    snprintf(out, n, "#version 310 es\n%s%s", defines, body);
    return out;
}

void h5r_shader_defines(char *out, size_t cap, int pixel, const uint8_t modes[16], int alpha_func, int fog, int fog_depth,
    int ui_filter)
{
    size_t n = 0;
    if (pixel) {
        snprintf(out, cap, "#define H5R_ALPHA_FUNC %d\n#define H5R_FOG %d\n#define H5R_UI_FILTER %d\n", alpha_func, fog, ui_filter);
        return;
    }
    out[0] = 0;
    for (int loc = 0; loc < 16 && n < cap; ++loc)
        n += (size_t)snprintf(out + n, cap - n, "#define H5R_IN_%d %d\n", loc, modes ? modes[loc] : 0);
    if (n < cap) snprintf(out + n, cap - n, "#define H5R_FOG_DEPTH %d\n", fog_depth);
}

void h5r_port_block_fill(h5r_device *d, const h5r_draw *draw, float target_scale, uint32_t target_h, h5r_port_block *p)
{
    memset(p, 0, sizeof *p);
    float vw = (float)(d->st.viewport[2] ? d->st.viewport[2] : 1) * target_scale;
    float vh = (float)(d->st.viewport[3] ? d->st.viewport[3] : 1) * target_scale;
    /* D3D9 pixel centres sit on integer coordinates: half a pixel right and down after the flip. */
    p->flip[0] = -1.0f; p->flip[1] = 1.0f / vw; p->flip[2] = 1.0f / vh;
    p->alpha[0] = draw->alpha_ref;
    memcpy(p->fog_color, draw->fog_color, 16);
    /* VPOS: Direct3D's pixel coordinates from the top-left of the target (rows are stored top-down). */
    p->vpos[0] = 1.0f; p->vpos[1] = 0.0f;
    (void)target_h;
    memcpy(p->fog, draw->fog_params, 16);
    h5r_port_block_part(draw, 0, p);
}

void h5r_port_block_part(const h5r_draw *draw, int part, h5r_port_block *p)
{
    if (draw->parts > 1 && part < draw->parts && draw->part_blur) {
        memcpy(p->ui_blur, draw->part_blur[part], 16);
        memcpy(p->ui_rect, draw->part_rect[part], 16);
    } else {
        memset(p->ui_blur, 0, 16);
        p->ui_rect[0] = p->ui_rect[1] = -1e4f; p->ui_rect[2] = p->ui_rect[3] = 1e4f;
    }
}

/* ------------------------------------------------------------- tracing */
extern int void_shadow_fit_span(float span[2]);

/* Device creation precedes the camera fit. At the first receiver draw of a
 * newly allocated atlas both the negotiated sampler and projection exist. */
static void log_shadow_atlas(h5r_device *d, const h5r_lib_shader *ps)
{
    unsigned stage = ps->shadow_pcf == 2 ? 0 : 1;
    h5r_texture *t = (h5r_texture *)d->st.textures[stage];
    if (!t || t->shadow_logged || !t->has_gpu || !t->img.render_target || t->format != 21 ||
        t->img.width <= 1 || t->img.height <= 1) return;
    t->shadow_logged = 1;
    float span[2];
    char texel[64] = "unavailable";
    if (void_shadow_fit_span(span))
        snprintf(texel, sizeof texel, "%.5gx%.5g", span[0] / t->img.width, span[1] / t->img.height);
    uint32_t scratch[14];
    const uint32_t *ss = h5r_stage_states(d, stage, scratch);
    H5R_LOG("shadow atlas %ux%u RGBA8 alpha-compare=bilinear-PCF2x2 rgb-mag/min=%s/%s "
            "D3D-mag/min/mip=%u/%u/%u levels=%u world-units/texel=%s ps=%s s%u",
            t->img.width, t->img.height, ss[5] == 1 ? "nearest" : "linear", ss[6] == 1 ? "nearest" : "linear",
            ss[5], ss[6], ss[7], t->img.levels, texel, ps->name, stage);
}

/* debug.homm5.trace=N (a new N each time): the draws of the next frame. */
static uint32_t trace_seen_frame = 0xFFFFFFFFu;
static char trace_last[92];

static void trace_poll(h5r_device *d)
{
    if (d->frame == trace_seen_frame) return;
    trace_seen_frame = d->frame;
    h5r_trace_frame = 0;
    if (d->frame % 30) return;
    char v[92] = "";
    __system_property_get("debug.homm5.trace", v);
    if (v[0] && strcmp(v, trace_last)) {
        strcpy(trace_last, v);
        h5r_trace_frame = 1;
        H5R_LOG("trace: frame %u", d->frame);
    }
}

static void trace_draw(h5r_device *d, const h5r_draw *dr)
{
    const d3d_state *s = &d->st;
    const h5r_decl *decl = (const h5r_decl *)s->decl;
    char text[300];
    int n = 0;
    for (int i = 0; decl && i < decl->count && n < 240; ++i)
        n += snprintf(text + n, sizeof text - (size_t)n, " %u:%u/%u/%u@%u", decl->el[i].stream, decl->el[i].usage,
            decl->el[i].usage_index, decl->el[i].type, decl->el[i].offset);
    h5r_target c[4], z;
    h5r_targets(d, c, &z);
    H5R_LOG("draw prim %u count %u idx %d base %d | vs %s ps %s fvf %X decl[%s ] | rt %ux%u fmt %u depth %s | vp %u,%u %ux%u | "
        "op0 %u/%u/%u a %u/%u/%u op1 %u | blend %u %u/%u/%u z %u/%u/%u cull %u | fog %d atest %d",
        dr->primitive, dr->count, dr->indexed, dr->base_vertex, dr->vs ? dr->vs->name : "ff", dr->ps ? dr->ps->name : "ff",
        s->fvf, text, c[0].img ? c[0].img->width : 0, c[0].img ? c[0].img->height : 0, c[0].img ? c[0].img->d3dfmt : 0,
        z.img ? "yes" : "no", s->viewport[0], s->viewport[1], s->viewport[2], s->viewport[3],
        s->tss[0][1], s->tss[0][2], s->tss[0][3], s->tss[0][4], s->tss[0][5], s->tss[0][6], s->tss[1][1],
        s->rs[27], s->rs[171], s->rs[19], s->rs[20], s->rs[7], s->rs[14], s->rs[23], s->rs[22], dr->fog, dr->alpha_func);
    H5R_LOG("  ordinal %u start %u vertices %u/%u stencil %u color %X", d->frame_draws + 1,
        dr->start, dr->min_index, dr->num_vertices, s->rs[52], s->rs[168]);
    if (dr->ps) H5R_LOG("  pixel samplers %X types %X variant %X", dr->ps->samplers,
        dr->ps->sampler_types, dr->ps->variant_types);
    for (uint32_t i = 0; i < 8; ++i) {
        h5r_texture *t = (h5r_texture *)s->textures[i];
        if (t) H5R_LOG("  sampler %u: %ux%u fmt %u (%s) levels %u kind %d rt %d", i, t->width, t->height, t->format,
            h5r_gpu_name(t->img.gpu), t->levels, t->img.kind, t->img.render_target);
    }
}

/* ---------------------------------------------------------------- draw */
/* The bytes the draw reads from `stream`, when they are known exactly: the vertices of a draw without
 * indices, or the range stream_pool_indices found in the indices themselves (the game's own min_index and
 * num_vertices are not trusted). An element may reach past its record, so the last vertex counts to the end
 * of its farthest element. 0: not known, or outside the buffer; the caller copies everything written. */
static int stream_range(const h5r_device *d, const h5r_draw *draw, const h5r_decl *decl, uint32_t stream,
                        uint32_t size, uint32_t *lo_out, uint32_t *hi_out)
{
    static const uint8_t widths[] = {4, 8, 12, 16, 4, 4, 4, 8, 4, 4, 8, 4, 8, 4, 4, 4, 8};
    uint32_t stride = d->st.stream_stride[stream], reach = stride;
    uint32_t count = draw->indexed ? draw->num_vertices : draw->count;
    if ((draw->indexed && !draw->range_valid) || !stride || !count) return 0;
    for (int i = 0; i < decl->count; ++i) {
        if (decl->el[i].stream != stream) continue;
        if (decl->el[i].type >= sizeof widths) return 0;
        uint32_t end = decl->el[i].offset + (uint32_t)widths[decl->el[i].type];
        if (end > reach) reach = end;
    }
    int64_t first = draw->indexed ? (int64_t)draw->min_index + draw->base_vertex : (int64_t)draw->start;
    int64_t lo = (int64_t)d->st.stream_offset[stream] + first * stride;
    int64_t hi = lo + (int64_t)(count - 1u) * stride + reach;
    if (lo < 0 || lo >= (int64_t)size) return 0;
    *lo_out = (uint32_t)lo;
    *hi_out = hi > (int64_t)size ? size : (uint32_t)hi;
    return 1;
}

extern int h5r_gles_pool_ranges;   /* h5r_gles.c: 0 copies every written page of the pool before each draw */

/* The buffers the draw reads, up to date on the GPU (UP or streamed data: none; indices streamed alone,
 * stream_pool_indices: the vertex buffers). */
static void flush_streams(h5r_device *d, const h5r_draw *draw)
{
    if (draw->up_vertices) return;
    const h5r_decl *decl = (const h5r_decl *)d->st.decl;
    if (!decl) return;
    uint32_t first, count;
    if (draw->indexed) {
        first = (uint32_t)((int64_t)draw->min_index + draw->base_vertex);
        count = draw->num_vertices;
        h5r_buffer *ib = (h5r_buffer *)d->st.indices;
        if (ib && !draw->up_indices && ib->dirty_lo < ib->dirty_hi) {
            uint32_t isize = ib->format == 102 ? 4u : 2u;
            h5r_buffer_flush(ib, draw->start * isize, (draw->start + draw->count) * isize);
        }
    } else {
        first = draw->start;
        count = draw->count;
    }
    uint32_t done = 0;
    for (int i = 0; i < decl->count; ++i) {
        uint32_t stream = decl->el[i].stream;
        if (stream >= 16 || (done & (1u << stream))) continue;
        done |= 1u << stream;
        h5r_buffer *b = (h5r_buffer *)d->st.streams[stream];
        if (!b || b->dirty_lo >= b->dirty_hi) continue;
        /* The user-geometry pool: only written pages are dirty, but whole allocations are marked and the
         * draws use a part of them (a few quads of the interface's 610 vertices). A draw whose range is
         * known copies the pages it reads; the others stay dirty for the draw that reads them. A pending
         * plain lock copies everything: it is over only when no page is dirty (h5r_buffer_flush). */
        if (b->span_tracked) {
            uint32_t from, to;
            if (h5r_gles_pool_ranges && d->be == &h5r_gles_backend && !b->overwrite_pending &&
                stream_range(d, draw, decl, stream, b->size, &from, &to)) h5r_buffer_flush(b, from, to);
            else h5r_buffer_flush(b, 0, b->size);
            continue;
        }
        uint32_t stride = d->st.stream_stride[stream], offset = d->st.stream_offset[stream];
        if (!stride || !count) { h5r_buffer_flush(b, 0, b->size); continue; }
        uint64_t lo = (uint64_t)offset + (uint64_t)first * stride, hi = lo + (uint64_t)count * stride;
        if (lo >= b->size) continue;
        h5r_buffer_flush(b, (uint32_t)lo, hi > b->size ? b->size : (uint32_t)hi);
    }
}

static int ui_premultiplied(const h5r_device *d)
{
    const uint32_t *rs = d->st.rs;
    const h5r_texture *t = (const h5r_texture *)d->st.textures[0];
    return d3d_gl_ui_quads_drawing() && t && !t->img.render_target &&
           rs[27] && rs[19] == 2 && rs[20] == 6 && rs[171] == 1;
}

/* A draw from a dynamic vertex buffer reads its vertices straight from the guest copy, as UP data,
 * as the Direct3D 9 layer's per-draw compact upload does: the backend copies them into its stream
 * ring. The game's text and UI lock their buffer with DISCARD for every few quads, and its pooled
 * user geometry (a 26 MiB buffer, research/buffer-lock-contract.md) is locked whole with
 * NOOVERWRITE every frame: as GPU buffers they were renamed or copied in MiBs per draw.
 *   - indexed: the indices' own minimum and maximum; a dense span is copied whole with the
 *     indices rebased to it, a sparse one (a mesh of the pool) only the vertices the indices
 *     use, in first-use order, with the indices renumbered (the old layer's sparse gather);
 *   - not indexed: the draw's vertices.
 * Only a declaration on stream 0 without instancing, and only what fits a chunk of the backends'
 * stream rings (H5R_STREAM_CHUNK: a larger copy was skipped there). A sparse gather returns 2, other
 * uploads 1, and the buffer path (flush_streams) 0. */
enum { STREAM_DENSE_BYTES = 512u << 10, STREAM_MAX_INDICES = 262144u, STREAM_MAX_SPAN = 1u << 20, STREAM_DENSE_BITS = 18u };

static int stream_fits(uint64_t vertex_bytes, uint64_t index_bytes)
{
    return vertex_bytes + index_bytes + H5R_STREAM_SLACK <= H5R_STREAM_CHUNK;
}
static uint8_t *stream_indices;
static uint32_t stream_index_cap;
static uint32_t *stream_map, *stream_order;          /* span slot -> generation | dense; dense -> slot */
static uint32_t stream_map_cap, stream_order_cap, stream_generation;

static void *grow(void *old, uint32_t *cap, uint32_t need)
{
    if (need <= *cap) return old;
    uint32_t c = *cap ? *cap : 4096u;
    while (c < need) c *= 2u;
    void *grown = realloc(old, c);
    if (grown) *cap = c;
    return grown;
}

static void stream_reject(const char *why, const h5r_buffer *vb, uint32_t detail)
{
    static const char *seen[8];
    static int count;
    for (int i = 0; i < count; ++i) if (seen[i] == why) return;
    if (count < 8) seen[count++] = why;
    H5R_LOG("dynamic draw takes the buffer path: %s (buffer %u KiB, %u)", why, vb ? vb->size >> 10 : 0, detail);
}

/* Renumbers the draw's indices by first use (sparse) into stream_indices; the used slots in stream_order. */
static int stream_sparse(const uint8_t *src, uint32_t isize, uint32_t count, uint32_t lo, uint32_t span, uint32_t *unique_out,
    int *index32)
{
    if (count > STREAM_MAX_INDICES) return 0;
    if (count >= 128u && span <= 8u * count) {
        static void_native_mode_cache ranked = VOID_NATIVE_MODE_CACHE_INIT;
        static uint8_t *marks;
        static uint16_t *ranks;
        static uint32_t marks_cap, ranks_cap;
        void *m = grow(marks, &marks_cap, span + 8u), *r = m ? (marks = (uint8_t *)m, grow(ranks, &ranks_cap, span * 2u)) : NULL;
        void *o = r ? (ranks = (uint16_t *)r, grow(stream_order, &stream_order_cap, count * 4u)) : NULL;
        if (!o) return 0;
        stream_order = (uint32_t *)o;
        if (!void_native_mode_get(&ranked, "gather-order-original", "[gather-order] original=%d (cached for this process)") &&
            (*unique_out = h5r_gather_rank(src, isize, count, lo, span, marks, ranks, stream_order, (uint16_t *)stream_indices)) != 0) {
            *index32 = 0;
            return 1;
        }
    }
    /* A far-apart 32-bit draw uses a hash table sized by index count, bounded independently of span. */
    int hashed = span > STREAM_MAX_SPAN;
    uint32_t slots = hashed ? 2u * count : span;
    if (slots > stream_map_cap) {
        uint32_t cap = 4096u;
        while (cap < slots) cap *= 2u;
        uint32_t *map = (uint32_t *)calloc(cap, sizeof *map);
        if (!map) return 0;
        free(stream_map);
        stream_map = map;
        stream_map_cap = cap;
        stream_generation = 0;
    }
    if (++stream_generation >= (1u << (32u - STREAM_DENSE_BITS))) {
        memset(stream_map, 0, (size_t)stream_map_cap * sizeof *stream_map);
        stream_generation = 1;
    }
    uint8_t *order = (uint8_t *)grow(stream_order, &stream_order_cap, count * 4u);
    if (!order) return 0;
    stream_order = (uint32_t *)order;
    uint32_t stamp = stream_generation << STREAM_DENSE_BITS, unique = 0;
    const uint32_t dense_mask = (1u << STREAM_DENSE_BITS) - 1u;
    if (isize == 2 && !hashed) {
        /* A 16-bit source has at most 65,536 distinct indices. Write the
         * final width directly and use its bounded span as a direct map. */
        const uint16_t *in = (const uint16_t *)src;
        uint16_t *out = (uint16_t *)stream_indices;
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t slot = in[i] - lo;
            uint32_t entry = stream_map[slot];
            if ((entry & ~dense_mask) != stamp) {
                stream_order[unique] = slot;
                entry = stamp | unique++;
                stream_map[slot] = entry;
            }
            out[i] = (uint16_t)entry;
        }
        *unique_out = unique;
        *index32 = 0;
        return 1;
    }
    uint32_t *out32 = (uint32_t *)stream_indices;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t raw = isize == 2 ? ((const uint16_t *)src)[i] : ((const uint32_t *)src)[i];
        uint32_t slot = raw - lo;
        uint32_t at = hashed ? (slot * 2654435761u) & (stream_map_cap - 1u) : slot;
        uint32_t entry = stream_map[at];
        uint32_t dense;
        if (hashed) {
            while ((entry & ~dense_mask) == stamp && stream_order[entry & dense_mask] != slot) {
                at = (at + 1u) & (stream_map_cap - 1u);
                entry = stream_map[at];
            }
        }
        if ((entry & ~dense_mask) == stamp) dense = entry & dense_mask;
        else {
            dense = unique++;
            stream_map[at] = stamp | dense;
            stream_order[dense] = slot;
        }
        out32[i] = dense;                             /* 32-bit first; narrowed below */
    }
    *index32 = unique > 65536u;
    if (!*index32) {
        uint16_t *out16 = (uint16_t *)stream_indices;
        for (uint32_t i = 0; i < count; ++i) out16[i] = (uint16_t)out32[i];
    }
    *unique_out = unique;
    return 1;
}

/* ---------------------------------------------------------------- kept lists of gathered draws (h5r_gather.h) */
static h5r_gather_cache *gather_lists;
static uint32_t gather_report = 600;

/* <data>/gather-cache-original = 1: every gathered draw is renumbered and copied again, as before. */
static h5r_gather_cache *gather_cache(h5r_device *d)
{
    static void_native_mode_cache mode = VOID_NATIVE_MODE_CACHE_INIT;
    if (void_native_mode_get(&mode, "gather-cache-original", "[gather-cache] original=%d (cached for this process)")) return NULL;
    if (!gather_lists) gather_lists = (h5r_gather_cache *)calloc(1, sizeof *gather_lists);
    h5r_gather_cache *c = gather_lists;
    if (c && d->frame >= gather_report) {             /* frames 600, 1200, 2400 ...: a line now and then */
        gather_report = d->frame * 2u;
        H5R_LOG("gather cache: %u lists, %u KiB; %u draws from kept lists, %u others, %u gathered anew (no room %u), %u at another place (%u lists, %u KiB), %u kept, %u dropped; %u draws from GPU copies, %u from the vertices of an earlier pass",
                c->entries, c->bytes >> 10, c->hits, c->misses, c->anew, c->refused, c->shaped, c->shapes, c->shape_bytes >> 10, c->kept, c->dropped, d->gather_placed_draws,
                d->gather_twice_draws);
        c->hits = c->misses = c->kept = c->dropped = c->anew = c->refused = c->shaped = 0;
        d->gather_placed_draws = d->gather_twice_draws = 0;
    }
    return c;
}

/* The kept list this one is a shifted copy of; *lo: its smallest index. *key is 0 when it is not to be looked for.
 * <data>/gather-shape-original = 1: such a list is renumbered anew. */
static h5r_shape *gather_shape(h5r_device *d, h5r_gather_cache *c, const uint8_t *raw, uint32_t count, uint32_t isize, uint32_t *key, uint32_t *lo)
{
    static void_native_mode_cache mode = VOID_NATIVE_MODE_CACHE_INIT;
    *key = 0;
    if (count < H5R_SHAPE_LEAST || void_native_mode_get(&mode, "gather-shape-original", "[gather-shape] original=%d (cached for this process)")) return NULL;
    *key = h5r_shape_key(raw, count, isize) | 1u;
    return h5r_shape_find(c, *key, raw, count, isize, d->frame, lo);
}
static void gather_shape_keep(h5r_device *d, h5r_gather_cache *c, uint32_t key, const uint8_t *raw, uint32_t count, uint32_t isize,
    uint32_t lo, uint32_t span, uint32_t unique, int index32)
{
    ++c->anew;
    if (key && h5r_gather_again(c->shape_key, c->shape_frame, key, d->frame))
        (void)h5r_shape_keep(c, key, raw, count, isize, d->frame, lo, span, unique, index32, stream_indices, stream_order);
}

/* Keeps a renumbered list, when the same one was drawn a moment ago. */
static h5r_gather *gather_keep(h5r_device *d, h5r_gather_cache *c, uint32_t key, const h5r_buffer *vb, const uint8_t *raw,
    const h5r_draw *draw, uint32_t isize, int32_t base, uint32_t stride, uint32_t offset, uint32_t lo, uint32_t span,
    uint32_t unique, int index32, const uint8_t *out, const uint32_t *order)
{
    static uint32_t *runs, runs_cap;
    static uint64_t *bits;
    static uint32_t bits_cap;
    if (!h5r_gather_again(c->seen_key, c->seen_frame, key, d->frame)) return NULL;
    uint32_t n = 0;
    if (vb->page_stamps) {
        uint32_t pages = (vb->size - 1u) / H5R_STAMP_PAGE + 1u, had = bits_cap;
        void *r = grow(runs, &runs_cap, unique * 2u * 8u);     /* at most two pages, so two runs, a vertex */
        if (!r) return NULL;
        runs = (uint32_t *)r;
        r = grow(bits, &bits_cap, (pages + 63u) / 64u * 8u);
        if (!r) return NULL;
        bits = (uint64_t *)r;
        if (bits_cap != had) memset(bits, 0, bits_cap);
        n = h5r_gather_runs(order, unique, (uint64_t)offset + (uint64_t)((int64_t)base + lo) * stride, stride, pages, bits, runs);
    }
    h5r_gather *e = h5r_gather_keep(c, key, raw, draw->count, isize, base, stride, offset, vb->serial, d->frame, lo, span, unique, index32,
                                    out, order, runs, n);
    c->refused += !e;
    return e;
}

/* The draw reads the kept list `e` (its backend copy of the vertices, when it has a current one: gl_draw). */
static void gather_apply(h5r_draw *draw, const h5r_buffer *vb, h5r_gather *e, int pool)
{
    draw->up_vertices = (const uint8_t *)GPTR(vb->shadow) + e->offset + (uint64_t)((int64_t)e->base + e->lo) * e->stride;
    draw->up_vertex_order = e->order;
    draw->up_vertex_bytes = e->unique * e->stride;
    draw->up_stride = e->stride;
    draw->up_indices = e->out;
    draw->up_index32 = e->index32;
    draw->up_index_bytes = e->count * (e->index32 ? 4u : 2u);
    if (vb->span_tracked) draw->pool_index_span = e->span;
    if (pool) draw->geometry_class = 2;
    draw->num_vertices = e->unique;
    draw->start = 0;
    draw->base_vertex = 0;
    draw->min_index = 0;
    draw->range_valid = 1;
    draw->gathered = e;
}

/* debug.homm5.h5r_pool = 2: the kept list against one made now. */
static void gather_check(h5r_device *d, const uint8_t *src, uint32_t isize, uint32_t count, uint32_t lo, uint32_t span,
    uint32_t had, int had32, const uint8_t *out, const uint32_t *order)
{
    uint32_t unique;
    int index32;
    uint8_t *grown = (uint8_t *)grow(stream_indices, &stream_index_cap, count * 4u);
    if (!grown) return;
    stream_indices = grown;
    int same = stream_sparse(src, isize, count, lo, span, &unique, &index32) && unique == had &&
        index32 == had32 && !memcmp(stream_indices, out, (size_t)count * (index32 ? 4u : 2u)) &&
        !memcmp(stream_order, order, (size_t)unique * 4u);
    if (same) return;
    ++d->pool_mismatch;
    H5R_LOG("pool mismatch: a kept list of %u indices differs from the one made now (frame %u)", count, d->frame);
}

/* The smallest and largest of `count` raw indices. */
static void index_bounds(const uint8_t *src, uint32_t isize, uint32_t count, uint32_t *lo_out, uint32_t *hi_out)
{
    uint32_t lo = UINT32_MAX, hi = 0;
    if (isize == 2) {
        const uint16_t *in = (const uint16_t *)src;
        uint16_t low = UINT16_MAX, high = 0;          /* 16-bit lanes: eight indices a step */
        for (uint32_t i = 0; i < count; ++i) { low = in[i] < low ? in[i] : low; high = in[i] > high ? in[i] : high; }
        if (count) { lo = low; hi = high; }
    } else {
        const uint32_t *in = (const uint32_t *)src;
        for (uint32_t i = 0; i < count; ++i) { lo = in[i] < lo ? in[i] : lo; hi = in[i] > hi ? in[i] : hi; }
    }
    *lo_out = lo;
    *hi_out = hi;
}

/* A draw from the user-geometry pool (h5r_pool.c): its vertices are on the GPU already; its indices,
 * from the engine's 128 KiB index ring (refilled with DISCARD every 32 K indices, ~80 times a frame on
 * the map: as GPU copies they were renamed until the frame had to wait), go into the stream ring as they
 * are. The draw keeps its base vertex.
 *
 * GLES gets the exact index range as well. Without it Mali's driver looks for the range itself, in the
 * ring's coherent mapping, which the CPU does not cache: on Mali-T830 r28 that scan took 74 % of the submit
 * thread, 24 ms of a 53 ms map frame (2026-12-22). Here the same indices are read from cached memory. */
extern int h5r_gles_index_copy, h5r_gles_geometry_sample;
extern uint32_t h5r_gles_place_indices(const void *src, uint32_t isize, uint32_t count, uint32_t *lo, uint32_t *hi);
static int stream_pool_indices(h5r_device *d, h5r_draw *draw)
{
    h5r_buffer *ib = (h5r_buffer *)d->st.indices;
    if (!draw->indexed || !ib || !(ib->usage & D3DUSAGE_DYNAMIC) || ib->locks) return 0;
    uint32_t isize = ib->format == 102 ? 4u : 2u;
    uint64_t from = (uint64_t)draw->start * isize, bytes = (uint64_t)draw->count * isize;
    if (from + bytes > ib->size || !stream_fits(0, bytes)) return 0;
    draw->up_indices = (const uint8_t *)GPTR(ib->shadow) + from;
    draw->up_index32 = isize == 4;
    draw->up_index_bytes = (uint32_t)bytes;
    draw->start = 0;
    if (d->be != &h5r_vulkan_backend && !draw->range_valid && draw->count) {
        uint32_t lo = 0, hi = UINT32_MAX;
        /* The copy into the ring reads every index once more: the range is found there. The measured windows
         * of the gather choice time the copy in gl_draw and keep the two passes. */
        if (d->be == &h5r_gles_backend && h5r_gles_index_copy && !h5r_gles_geometry_sample) {
            draw->up_index_at = h5r_gles_place_indices(draw->up_indices, isize, draw->count, &lo, &hi);
            draw->up_index_placed = draw->up_index_at != UINT32_MAX;
        }
        if (!draw->up_index_placed) index_bounds(draw->up_indices, isize, draw->count, &lo, &hi);
        if (hi != UINT32_MAX) {                       /* a span of 2^32 has no count */
            draw->min_index = lo;
            draw->num_vertices = hi - lo + 1u;
            draw->range_valid = 1;
        }
    }
    return 1;
}

static int sparse_span(uint32_t span, uint32_t count)
{
    return h5r_geometry_sparse(span, count);
}

extern int h5r_gles_compact_pool;
extern int h5r_gles_geometry_sample;
extern uint64_t h5r_gles_geometry_cpu_ns(void);

static int stream_dynamic(h5r_device *d, h5r_draw *draw)
{
    const h5r_decl *decl = (const h5r_decl *)d->st.decl;
    h5r_buffer *vb = (h5r_buffer *)d->st.streams[0];
    int vulkan = d->be == &h5r_vulkan_backend;
    int sparse_only = draw->up_vertices || (vb && (vb->span_tracked || !(vb->usage & D3DUSAGE_DYNAMIC)));
    /* Scan resident pool indices only during bounded measurement windows. */
    int compact_pool = !vulkan && vb && vb->span_tracked && !draw->up_vertices &&
        (h5r_gles_compact_pool || h5r_gles_geometry_sample);
    if (sparse_only && (!draw->indexed ||
        (!compact_pool && (!vulkan || !sparse_span(draw->num_vertices, draw->count))))) return 0;
    if (!decl || !draw->count || (!vb && !draw->up_vertices)) return 0;
    if (draw->up_vertices) vb = NULL;
    if (vb && vb->locks) { stream_reject("the vertex buffer is locked", vb, vb->locks); return 0; }
    uint32_t stride = vb ? d->st.stream_stride[0] : draw->up_stride;
    for (int i = 0; i < decl->count; ++i) {
        if (decl->el[i].stream != 0) { stream_reject("a second stream", vb, decl->el[i].stream); return 0; }
        if (compact_pool) {
            /* Gathering copies one stride per vertex. A declaration crossing that
             * record boundary must continue to fetch from the resident buffer. */
            static const uint8_t widths[] = {4, 8, 12, 16, 4, 4, 4, 8, 4, 4, 8, 4, 8, 4, 4, 4, 8};
            uint32_t type = decl->el[i].type;
            if (type >= sizeof widths || decl->el[i].offset + (uint32_t)widths[type] > stride) return 0;
        }
    }
    uint32_t freq = d->st.stream_freq[0];
    if ((freq & 0xC0000000u) || (freq & 0x3FFFFFFFu) > 1u) { stream_reject("instancing", vb, freq); return 0; }
    uint32_t offset = vb ? d->st.stream_offset[0] : 0;
    if (!stride) return 0;
    if (!draw->indexed) {
        uint64_t at = (uint64_t)offset + (uint64_t)draw->start * stride, bytes = (uint64_t)draw->count * stride;
        if (at + bytes > vb->size || !stream_fits(bytes, 0)) { stream_reject("vertices out of range or too many", vb, draw->count); return 0; }
        draw->up_vertices = (const uint8_t *)GPTR(vb->shadow) + at;
        draw->up_stride = stride;
        draw->up_vertex_bytes = (uint32_t)bytes;
        draw->start = 0;
        return 1;
    }
    h5r_buffer *ib = draw->up_indices ? NULL : (h5r_buffer *)d->st.indices;
    if (!ib && !draw->up_indices) return 0;
    if (ib && ib->locks) { stream_reject("the index buffer is locked", vb, ib->locks); return 0; }
    uint32_t isize = (ib ? ib->format == 102 : draw->up_index32) ? 4u : 2u;
    uint64_t from = (uint64_t)draw->start * isize, ibytes = (uint64_t)draw->count * isize;
    if ((ib && from + ibytes > ib->size) || draw->count > STREAM_MAX_INDICES) {
        stream_reject("indices out of range or too many", vb, draw->count);
        return 0;
    }
    const uint8_t *src = ib ? (const uint8_t *)GPTR(ib->shadow) + from : draw->up_indices;
    /* A list of the last frames, index for index: its range was checked when it was kept. */
    h5r_gather_cache *kept = vb && ibytes >= H5R_GATHER_LEAST && (vulkan || (compact_pool && h5r_gles_compact_pool)) ? gather_cache(d) : NULL;
    uint32_t key = 0;
    if (kept) {
        key = h5r_gather_key(src, (uint32_t)ibytes, isize, draw->base_vertex, stride, offset, vb->serial);
        h5r_gather *e = h5r_gather_find(kept, key, src, draw->count, isize, draw->base_vertex, stride, offset, vb->serial, d->frame);
        if (e) {
            if (h5r_pool_mode >= 2) gather_check(d, src, isize, e->count, e->lo, e->span, e->unique, e->index32, e->out, e->order);
            gather_apply(draw, vb, e, compact_pool);
            return 2;
        }
    }
    uint32_t lo = 0, hi, shape_key = 0;
    h5r_shape *shape = kept ? gather_shape(d, kept, src, draw->count, isize, &shape_key, &lo) : NULL;
    if (shape) hi = lo + (shape->span - 1u);
    else index_bounds(src, isize, draw->count, &lo, &hi);
    int64_t first = (int64_t)draw->base_vertex + lo, last = (int64_t)draw->base_vertex + hi;
    uint64_t capacity = vb ? (offset < vb->size ? (vb->size - offset) / stride : 0)
                           : (uint64_t)draw->min_index + draw->num_vertices;
    if (first < 0 || (uint64_t)last >= capacity) {
        stream_reject("indices outside the buffer", vb, hi);
        return 0;
    }
    uint32_t span = hi - lo + 1u;
    if (vb && vb->span_tracked) draw->pool_index_span = span;
    if (compact_pool) {
        /* Valid even if scratch/ring capacity later forces a resident draw.
         * The sparse path replaces the submitted range after renumbering. */
        draw->min_index = lo;
        draw->num_vertices = span;
    }
    int sparse = sparse_span(span, draw->count);
    if (compact_pool) {
        draw->geometry_class = sparse ? 2 : 1;
        /* Time the ordinary resident dispatch that is used between samples.
         * Its diagnostic scan must not introduce a range-call A/B of its own. */
        if (!h5r_gles_compact_pool) return 0;
    }
    draw->range_valid = compact_pool;
    if (sparse_only && !sparse) return 0;
    uint8_t *grown = (uint8_t *)grow(stream_indices, &stream_index_cap, draw->count * 4u);
    if (!grown) return 0;
    stream_indices = grown;
    const uint8_t *indices = stream_indices;
    const uint8_t *base = vb ? (const uint8_t *)GPTR(vb->shadow) + offset : draw->up_vertices;
    base += (uint64_t)first * stride;
    uint64_t dense_bytes = (uint64_t)span * stride;
    int compact = sparse && (vulkan || compact_pool || dense_bytes > STREAM_DENSE_BYTES);
    if (!compact) {
        if (!stream_fits(dense_bytes, (uint64_t)draw->count * isize)) { stream_reject("a dense span too large", vb, span); return 0; }
        if (isize == 2) {
            const uint16_t *in = (const uint16_t *)src;
            uint16_t *out = (uint16_t *)stream_indices;
            for (uint32_t i = 0; i < draw->count; ++i) out[i] = (uint16_t)(in[i] - lo);
        } else {
            const uint32_t *in = (const uint32_t *)src;
            uint32_t *out = (uint32_t *)stream_indices;
            for (uint32_t i = 0; i < draw->count; ++i) out[i] = in[i] - lo;
        }
        draw->up_vertices = base;
        draw->up_vertex_bytes = (uint32_t)dense_bytes;
        draw->up_index32 = isize == 4;
        draw->num_vertices = span;
    } else {
        uint32_t unique;
        int index32;
        const uint32_t *order;
        if (shape) {
            if (h5r_pool_mode >= 2) gather_check(d, src, isize, draw->count, lo, span, shape->unique, shape->index32, shape->out, shape->order);
            unique = shape->unique; index32 = shape->index32; indices = shape->out; order = shape->order;
            draw->shape = shape;
        } else if (stream_sparse(src, isize, draw->count, lo, span, &unique, &index32)) {
            order = stream_order;
        } else {
            stream_reject("a sparse span too large", vb, span);
            return 0;
        }
        uint64_t bytes = (uint64_t)unique * stride;
        if (!stream_fits(bytes, (uint64_t)draw->count * (index32 ? 4u : 2u))) { stream_reject("too many sparse vertices", vb, unique); return 0; }
        if (kept && !shape) gather_shape_keep(d, kept, shape_key, src, draw->count, isize, lo, span, unique, index32);
        if (kept) gather_keep(d, kept, key, vb, src, draw, isize, draw->base_vertex, stride, offset, lo, span, unique, index32, indices, order);
        draw->up_vertices = base;                     /* gathered by the backend, on its way to the GPU */
        draw->up_vertex_order = order;
        draw->up_vertex_bytes = (uint32_t)bytes;
        draw->up_index32 = index32;
        draw->num_vertices = unique;
    }
    draw->up_stride = stride;
    draw->up_indices = indices;
    draw->up_index_bytes = draw->count * (draw->up_index32 ? 4u : 2u);
    /* the copies start at the draw's first vertex and index */
    draw->start = 0;
    draw->base_vertex = 0;
    draw->min_index = 0;
    draw->range_valid = 1;
    return compact ? 2 : 1;
}

void h5r_draw_primitive(h5r_device *d, uint32_t type, uint32_t start, uint32_t prims, int indexed, int32_t base_vertex,
    uint32_t min_index, uint32_t num_vertices, const void *up_vertices, uint32_t up_stride, const void *up_indices,
    int up_index32)
{
    if (!prims || !d->st.decl) return;
    trace_poll(d);
    if (!d->ui_active && d->rt[0] == d->backbuffer && d3d_gl_ui_quads_drawing()) h5r_ui_promote(d);
    h5r_ui_prepare(d);
    h5r_draw draw;
    memset(&draw, 0, sizeof draw);
    draw.primitive = type;
    draw.indexed = indexed;
    draw.start = start;
    draw.count = h5r_prim_vertices(type, prims);
    draw.base_vertex = base_vertex;
    draw.min_index = min_index;
    draw.num_vertices = num_vertices;
    if (indexed && !up_indices && !d->st.indices) return;
    h5r_shader *vs = (h5r_shader *)d->st.vs, *ps = (h5r_shader *)d->st.ps;
    draw.vs = vs ? vs->lib : NULL;
    draw.ps = ps ? pixel_entry(d, ps) : NULL;
    if ((vs && !draw.vs) || (ps && !draw.ps)) return;     /* a shader without a program: logged at creation */
    if (d3d_gl_ui_quads_drawing() && h5r_ui_color_pass(d)) {
        /* the player's UI filter for the interface's quads (d3d9_gl.c ui_filter_for_draw) */
        int f = d3d_gl_ui_filter_for_draw();
        draw.ui_filter = f == 0 ? H5R_UI_NEAREST : f == 2 ? H5R_UI_CUBIC : f == 3 ? H5R_UI_EASU : H5R_UI_OFF;
        if (f == 4) draw.ui_filter = H5R_UI_SGSR; /* UIFILTER1_SGSR: append, keep zoom mode 4 */
    }
    /* port_battle_blur (h5r_blur.c): transition targets, their layers (parts, zoom filter), smoothed
       render targets; before the fixed-function key, which takes the filter */
    h5r_xt_draw(d, &draw, type, start, prims, indexed, base_vertex, up_vertices, up_stride, up_indices, up_index32);
    if (draw.ui_filter != H5R_UI_ZOOM && ui_premultiplied(d)) draw.ui_filter |= H5R_UI_PREMULTIPLIED;
    const uint32_t *rs = d->st.rs;
    uint32_t func = rs[25], ref = rs[24] & 255u;
    /* Clamped 8-bit alpha makes GEQUAL 0 and LEQUAL 255 pass for every output. */
    if (rs[15] && func != 8 && !(func == 7 && ref == 0) && !(func == 4 && ref == 255) && func >= 1 && func <= 7) {
        draw.alpha_func = (int)func;
        draw.alpha_ref = (float)ref;
    }
    uint32_t fog_coord;
    draw.fog = fog_state(d, vs ? (int)vs->major : 0, ps ? (int)ps->major : 0, &fog_coord, &draw.fog_depth,
                         draw.fog_params, draw.fog_color);
    if (!draw.vs || !draw.ps) {
        h5r_ff_key_build(d, &draw, &draw.ff, !draw.vs, !draw.ps, fog_coord);
        if ((!draw.vs && !h5r_ff_valid(&draw.ff, 0)) || (!draw.ps && !h5r_ff_valid(&draw.ff, 1))) return;
    }
    if (up_vertices) {
        draw.up_vertices = up_vertices;
        draw.up_stride = up_stride;
        uint32_t vertices = indexed ? min_index + num_vertices : draw.count;
        draw.up_vertex_bytes = vertices * up_stride;
        if (indexed) {
            draw.up_indices = up_indices;
            draw.up_index32 = up_index32;
            draw.up_index_bytes = draw.count * (up_index32 ? 4u : 2u);
        }
    }
    /* filtered quads that did not change read their kept texels (h5r_ui_cache.c) */
    if (draw.ui_filter && h5r_ui_cache_draw(d, &draw)) goto drawn;
    const h5r_buffer *vb = (const h5r_buffer *)d->st.streams[0];
    int pooled = !up_vertices && vb && vb->span_tracked;
    int pool_first = pooled && d->be == &h5r_vulkan_backend && h5r_vk_prefers_pool_indices();
    int pool_indices = pool_first && vb->backend && !vb->locks && stream_pool_indices(d, &draw);
    int measure = pooled && d->be == &h5r_gles_backend && h5r_gles_geometry_sample;
    uint64_t geometry_start = measure ? h5r_gles_geometry_cpu_ns() : 0;
    int streamed = pool_indices ? 1 : stream_dynamic(d, &draw);
    if (measure) draw.geometry_prepare_ns = h5r_gles_geometry_cpu_ns() - geometry_start;
    if (!streamed && pooled && !pool_first) pool_indices = streamed = stream_pool_indices(d, &draw);
    if (draw.pool_index_span) {
        ++d->pool_range_draws;
        d->pool_compact_draws += streamed == 2;
        d->pool_input_vertices += draw.pool_index_span;
        d->pool_output_vertices += streamed == 2 ? draw.num_vertices : draw.pool_index_span;
    }
    if (streamed) {
        ++d->frame_streamed;
        d->upload_bytes += draw.up_vertex_bytes + draw.up_index_bytes;
        d->upload_stream += draw.up_vertex_bytes + draw.up_index_bytes;
        if (pool_indices) d->upload_pool_indices += draw.up_index_bytes;
        if (streamed == 2) {
            d->upload_sparse_vertices += draw.up_vertex_bytes;
            d->upload_sparse_indices += draw.up_index_bytes;
        }
    } else if (draw.up_vertices) {
        /* UP that took the original direct upload path bypasses upload_stream. */
        d->upload_direct_up += (uint64_t)draw.up_vertex_bytes + draw.up_index_bytes;
    }
    flush_streams(d, &draw);
    if (h5r_pool_mode >= 2) {
        h5r_draw check = draw;
        if (pool_indices) check.start = start;
        h5r_pool_check(d, &check);
    }
    if (h5r_trace_frame) trace_draw(d, &draw);
    if (draw.ps && draw.ps->shadow_pcf) log_shadow_atlas(d, draw.ps);
    d->be->draw(d, &draw);
drawn:
    h5r_xt_drawn(d);
    h5r_xt_draw_done(d);
    ++d->frame_draws;
    d->frame_prims += prims;
}
