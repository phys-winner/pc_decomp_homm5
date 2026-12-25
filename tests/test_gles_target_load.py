"""Loads and stores of the engine's texture targets (h5r_gles.c, "loads and stores of texture targets").

The real decisions run on a model of the attachments in which an invalidated plane turns into noise. Random and
engine-shaped command streams must leave every colour target exactly as the marker's path leaves it."""
import re
import unittest
from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe

HARNESS = r'''
#pragma warning(disable: 4505 4100 4189 4244 4701 4703 4127 4456 4459 4132)
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "policy.h"
enum { N = 8, COLORS = 4, DEPTHS = 4, CMDS = 40 };
typedef unsigned GLuint; typedef int GLint, GLsizei; typedef unsigned GLenum, GLbitfield;
typedef struct { GLuint name, rb; GLenum target; uint32_t width, height; GLsizei samples; int left_dead; } gl_tex;
typedef struct { int kind; uint32_t width, height; int has_stencil, is_backbuffer, discard; uint32_t samples; void *backend; } h5r_image;
typedef struct { h5r_image *img; uint32_t face, level; } h5r_target;
typedef struct { h5r_image img; int has_gpu; } h5r_surface;
typedef struct { uint32_t shadow, size, format; void *backend; } h5r_buffer;
typedef struct { uint32_t stream, usage, usage_index, type, offset; } element;
typedef struct { int count; element el[2]; } h5r_decl;
typedef struct { uint64_t hash; } h5r_lib_shader;
typedef struct { uint32_t rs[256], viewport[4], scissor[4]; float vs_f[256][4];
    void *decl, *streams[1], *indices; uint32_t stream_offset[1], stream_stride[1]; } state;
typedef struct backend { int unused; } h5r_backend;
typedef struct { state st; h5r_surface *rt[4], *ds; const h5r_backend *be; unsigned frame_passes; } h5r_device;
typedef struct { uint32_t primitive; int indexed; uint32_t start, count; int32_t base_vertex; const h5r_lib_shader *vs, *ps;
    int alpha_func; const void *up_vertices, *up_indices; const uint32_t *up_vertex_order; uint32_t up_stride, up_vertex_bytes;
    int up_index32, parts; } h5r_draw;
typedef struct { float flip[4]; } h5r_port_block;
typedef struct { int depth_test, depth_write, stencil_test, blend, scissor_test; uint32_t color_mask, cull; uint32_t viewport[4], scissor[4]; } gl_raster;
static const h5r_backend h5r_gles_backend;
static struct { GLuint cur_fbo; int fbo_count, target_load_new, discard_reused, color_fresh, raster_valid; uint32_t target_w, target_h; gl_raster raster;
    struct { GLuint color, depth_rb, fbo; uint32_t face, level; GLsizei samples; } fbos[64];
    struct { int active; h5r_gl_pass current; unsigned released_depth, replaced_depth, replaced_color; } pass; } G;
static int void_verbose;
static uint8_t guest[4096];
#define GPTR(va) (guest + (va))
#define LOGGL(...) ((void)0)
#define AUDIT_GL(op, name, amount, call) do { call; } while (0)
#define GL_FRAMEBUFFER 1
#define GL_TEXTURE_2D 2
#define GL_TRUE 1
#define GL_COLOR_BUFFER_BIT 1
#define GL_DEPTH_BUFFER_BIT 2
#define GL_STENCIL_BUFFER_BIT 4
#define GL_SCISSOR_TEST 9
#define COM_METHOD(cls, name, n) static uint32_t cls##_##name(h5r_device *self, h5r_surface *arg)
#define DEV self
#define ARG(i) (arg)
#define void_com_host(x) (x)
#define D3D_OK 0u
#define D3DRS_UNUSED 0

/* ---- the attachments ---- */
static uint32_t color[COLORS][N][N], depth[DEPTHS][2][2 * N][2 * N], noise;
static unsigned bound_color, bound_depth;       /* indices plus one */
static float clear_z; static uint32_t clear_c, clear_s; static int sc_on, sc[4];
/* Depth 3 is a D16 surface: it has no stencil plane. As GLES 3.2 (15.1.2, 15.2.3) and Direct3D 9 say, the stencil
 * test then always passes, nothing reads or writes a stencil value, and a clear of it has no effect. */
static int has_stencil(unsigned rb) { return rb && rb != 4; }
static void own_thread(void) {}
static void gl_check(const char *s) {}
static uint32_t garbage(void) { noise = noise * 1664525u + 1013904223u; return noise ^ noise >> 13; }
static void glBindFramebuffer(GLenum t, GLuint f) {
    bound_color = bound_depth = 0;
    for (int i = 0; i < G.fbo_count; ++i) if (G.fbos[i].fbo == f) { bound_color = G.fbos[i].color; bound_depth = G.fbos[i].depth_rb; }
}
static void gl_pass_discard(uint32_t mask) {
    if (mask & 1 && bound_color) for (int y = 0; y < N; ++y) for (int x = 0; x < N; ++x) color[bound_color - 1][y][x] = garbage();
    if (mask & 6 && bound_depth) for (int p = 0; p < 2; ++p) for (int y = 0; y < 2 * N; ++y) for (int x = 0; x < 2 * N; ++x)
        depth[bound_depth - 1][p][y][x] = garbage();
}
static void glColorMask(int a, int b, int c, int d) {}
static void glClearColor(float a, float b, float c, float d) { clear_c = (uint32_t)(a * 255 + .5f) * 3u + (uint32_t)(d * 255 + .5f); }
static void glDepthMask(int a) {}
static void glClearDepthf(float a) { clear_z = a; }
static void glStencilMask(unsigned a) {}
static void glClearStencil(int a) { clear_s = (uint32_t)a; }
static void glDisable(int a) { sc_on = 0; }
static void glEnable(int a) { sc_on = 1; }
static void glScissor(int x, int y, int w, int h) { sc[0] = x; sc[1] = y; sc[2] = w; sc[3] = h; }
static void glClear(unsigned bits) {
    for (int y = 0; y < (int)G.target_h; ++y) for (int x = 0; x < (int)G.target_w; ++x) {
        if (sc_on && (x < sc[0] || x >= sc[0] + sc[2] || y < sc[1] || y >= sc[1] + sc[3])) continue;
        if (bits & 1 && bound_color) color[bound_color - 1][y][x] = clear_c;
        if (bits & 2 && bound_depth) depth[bound_depth - 1][0][y][x] = (uint32_t)(clear_z * 1000);
        if (bits & 4 && has_stencil(bound_depth)) depth[bound_depth - 1][1][y][x] = clear_s;
    }
}
static GLuint target_fbo(const h5r_target *c, const h5r_target *z, uint32_t *w, uint32_t *h) {
    gl_tex *ct = (gl_tex *)c->img->backend, *zt = z && z->img ? (gl_tex *)z->img->backend : NULL;
    GLuint rb = zt ? zt->rb : 0;
    *w = ct->width; *h = ct->height;
    for (int i = 0; i < G.fbo_count; ++i) if (G.fbos[i].color == ct->name && G.fbos[i].depth_rb == rb) return G.fbos[i].fbo;
    int i = G.fbo_count++;
    G.fbos[i].color = ct->name; G.fbos[i].depth_rb = rb; G.fbos[i].fbo = 100u + (GLuint)i;
    glBindFramebuffer(0, G.fbos[i].fbo); G.cur_fbo = G.fbos[i].fbo;      /* as fbo_for: a new one is bound at once */
    return G.fbos[i].fbo;
}
static void h5r_targets(h5r_device *d, h5r_target c[4], h5r_target *z) {
    memset(c, 0, 4 * sizeof *c); memset(z, 0, sizeof *z);
    c[0].img = &d->rt[0]->img;
    if (d->ds) z->img = &d->ds->img;
}
static int half_scale;                          /* a transition target's backing: drawn smaller than the game asks */
static void h5r_scale_edges(const h5r_device *d, int32_t r[4]) { if (half_scale) for (int i = 0; i < 4; ++i) r[i] /= 2; }
static int bind_surface(h5r_surface **slot, h5r_surface *s) { *slot = s; return 1; }
#include "body.h"

/* ---- commands ---- */
enum { SET_RT, SET_DS, CLEAR, QUAD, SCENE, KINDS };
typedef struct { int kind; int a, b; uint32_t flags, seed; int32_t rect[4]; int rects, variant; } command;
static h5r_surface surfaces[COLORS], depths[DEPTHS];
static gl_tex color_tex[COLORS], depth_tex[DEPTHS];
static const h5r_lib_shader copy_vs = { 0xA55C00EF40EB67AEull }, copy_ps = { 0x47DFA9AAA7BCEC7Full }, other_vs = { 7 };
static h5r_device dev;
static uint32_t rnd_state;
static uint32_t rnd(uint32_t n) { rnd_state = rnd_state * 1103515245u + 12345u; return (rnd_state >> 11) % n; }

static void setup(int fresh) {
    memset(&G, 0, sizeof G); memset(&dev, 0, sizeof dev);
    G.target_load_new = fresh; dev.be = &h5r_gles_backend; noise = 0x1234567u; sc_on = 0;
    for (int i = 0; i < COLORS; ++i) {
        color_tex[i].name = (GLuint)i + 1; color_tex[i].width = color_tex[i].height = N;
        surfaces[i].img.backend = &color_tex[i]; surfaces[i].img.width = surfaces[i].img.height = N; surfaces[i].has_gpu = 1;
        surfaces[i].img.is_backbuffer = i == COLORS - 1;
        for (int y = 0; y < N; ++y) for (int x = 0; x < N; ++x) color[i][y][x] = 0x01010101u * (uint32_t)(i * 50 + x + y);
    }
    for (int i = 0; i < DEPTHS; ++i) {          /* 0: pooled (discard), 1: kept, 2: kept and larger, 3: kept, no stencil */
        uint32_t s = i == 2 ? 2 * N : N;
        depth_tex[i].rb = (GLuint)i + 1; depth_tex[i].width = depth_tex[i].height = s;
        depths[i].img.backend = &depth_tex[i]; depths[i].img.width = depths[i].img.height = s; depths[i].has_gpu = 1;
        depths[i].img.has_stencil = i != 3; depths[i].img.discard = i == 0;
        for (int p = 0; p < 2; ++p) for (int y = 0; y < 2 * N; ++y) for (int x = 0; x < 2 * N; ++x)
            depth[i][p][y][x] = (uint32_t)(p ? x & 3 : 300 + 40 * x + 20 * y);
    }
    dev.rt[0] = &surfaces[0]; dev.ds = &depths[1];
    dev.st.viewport[2] = dev.st.viewport[3] = N;             /* as set_default_viewport: a clear before any SetRenderTarget clears */
}

/* A pixel of a triangle: closed edges, as wide as any rasterizer's rule. */
static int inside(const double t[3][2], double x, double y) {
    double e[3];
    for (int i = 0; i < 3; ++i) { const double *a = t[i], *b = t[(i + 1) % 3]; e[i] = (b[0] - a[0]) * (y - a[1]) - (b[1] - a[1]) * (x - a[0]); }
    return (e[0] >= 0 && e[1] >= 0 && e[2] >= 0) || (e[0] <= 0 && e[1] <= 0 && e[2] <= 0);
}
static double area(const double t[3][2]) { return (t[1][0]-t[0][0])*(t[2][1]-t[0][1])-(t[1][1]-t[0][1])*(t[2][0]-t[0][0]); }
static uint32_t shade(uint32_t seed, int x, int y) { uint32_t v = seed * 2654435761u ^ (uint32_t)(x * 7919 + y * 104729); return v ^ v >> 15; }

static void draw_quad(const command *k) {
    static uint32_t order; static int backend_present;
    h5r_buffer vb = { 512, 1024, 0, &backend_present }, ib = { 64, 128, 101, &backend_present };
    h5r_decl decl = { 1, { { 0, 0, 0, 2, 4 } } };
    h5r_draw q; memset(&q, 0, sizeof q);
    float (*m)[4] = &dev.st.vs_f[10];
    float x0 = 0, y0 = 0, x1 = N, y1 = N, z = 0.f;
    uint16_t ix[6] = { 0, 1, 2, 2, 1, 3 };
    int v = k->variant, alpha = 0;
    h5r_target c[4], zt;
    own_thread();
    bind_targets(&dev, c, &zt);
    gl_raster *r = &G.raster; memset(r, 0, sizeof *r);
    r->color_mask = 15; r->cull = 1; r->viewport[2] = N; r->viewport[3] = N;
    q.vs = &copy_vs; q.ps = &copy_ps; q.primitive = 4; q.indexed = 1; q.count = 6; q.base_vertex = 2; q.start = 3;
    if (v == 1) x0 += .2f; if (v == 2) x0 += .7f; if (v == 3) y1 -= .7f; if (v == 4) x1 -= 1; if (v == 5) y0 += 1;
    if (v == 6) { ix[3] = 0; ix[4] = 1; ix[5] = 2; }                   /* the same half twice */
    if (v == 7) { ix[3] = 0; ix[4] = 1; ix[5] = 3; }                   /* halves that overlap */
    if (v == 8) { x0 = -3; x1 = N + 4; }                                /* larger */
    if (v == 9) r->blend = 1; if (v == 10) r->color_mask = 8; if (v == 11) r->scissor_test = 1;
    if (v == 12) r->depth_test = dev.ds != NULL; if (v == 13) r->cull = 2; if (v == 25) r->cull = 3; if (v == 14) alpha = 1; if (v == 15) q.vs = &other_vs;
    if (v == 16) z = 1.5f; if (v == 17) { r->viewport[2] = N / 2; } if (v == 18) q.count = 3; if (v == 19) r->stencil_test = dev.ds != NULL;
    if (v == 20) { x0 -= .4f; x1 -= .4f; }
    if (v == 21) decl.el[0].usage = 3;
    if (v == 22) { ix[0] = 3; ix[1] = 1; ix[2] = 0; ix[3] = 0; ix[4] = 2; ix[5] = 3; }   /* the other diagonal */
    q.alpha_func = alpha;
    r->scissor[0] = 1; r->scissor[1] = 1; r->scissor[2] = N - 2; r->scissor[3] = N;
    memset(m, 0, 4 * sizeof *m);
    /* the engine's pixel mapping: position 0..N to -1..1 and Y up; the port adds half a pixel and flips Y back */
    m[0][0] = 2.f / N; m[0][3] = -1.f - 1.f / N; m[1][1] = -2.f / N; m[1][3] = 1.f + 1.f / N; m[2][2] = 1; m[3][3] = v == 23 ? 2.f : 1.f;
    if (v == 23) { x0 = y0 = -3; x1 = y1 = N + 4; }              /* reaches past the edges only before the division by w */
    if (v == 24) m[0][0] = NAN;
    float corner[4][3] = { { x0, y0, z }, { x1, y0, z }, { x0, y1, z }, { x1, y1, z } };
    for (int i = 0; i < 4; ++i) memcpy(guest + 512 + 16 + (i + 2) * 20 + 4, corner[i], 12);
    memcpy(guest + 64 + 6, ix, sizeof ix);
    dev.st.decl = &decl; dev.st.streams[0] = &vb; dev.st.stream_offset[0] = 16; dev.st.stream_stride[0] = 20; dev.st.indices = &ib;
    (void)order;
    h5r_port_block port = { { -1.f, 1.f / N, 1.f / N, 0 } };
    h5r_draw *draw = &q; h5r_device *d = &dev;
#include "decide.h"
    /* the model's rasterizer, from the same six vertices */
    double clip[6][2]; int visible = 1;
    for (int i = 0; i < 6; ++i) {
        const float *p = corner[ix[i]];
        double w = m[3][3], cx = p[0] * (double)m[0][0] + m[0][3], cy = p[1] * (double)m[1][1] + m[1][3];
        if (q.vs == &other_vs) { cx *= .5; cy *= .5; }
        cx += w / N; cy = -cy + w / N;
        clip[i][0] = cx / w; clip[i][1] = cy / w;
        if (z < 0 || z > w || cx != cx) visible = 0;
    }
    if (v == 21) for (int i = 0; i < 6; ++i) clip[i][0] = clip[i][1] = 0;
    for (int y = 0; visible && y < N; ++y) for (int x = 0; x < N; ++x) {
        double px = -1 + (2. * (x - (int)r->viewport[0]) + 1) / r->viewport[2], py = -1 + (2. * y + 1) / r->viewport[3];
        int hit = 0;
        for (uint32_t t = 0; t + 3 <= q.count; t += 3) {
            const double (*tri)[2] = (const double (*)[2])&clip[t];
            if (area(tri) == 0 || (r->cull == 2 && area(tri) < 0) || (r->cull == 3 && area(tri) > 0)) continue;
            if (inside(tri, px, py)) hit = 1;
        }
        if (!hit || px > 1) continue;
        if (r->scissor_test && (x < 1 || x >= N - 1 || y < 1)) continue;
        if (r->depth_test && depth[bound_depth - 1][0][y][x] < 500) continue;
        if (r->stencil_test && has_stencil(bound_depth) && depth[bound_depth - 1][1][y][x] != 0) continue;
        uint32_t s = shade(k->seed, x, y), *o = &color[bound_color - 1][y][x];
        if (alpha && s & 1) continue;
        if (r->blend) s += *o;
        if (r->color_mask == 8) s = (*o & 0xFFFFFFu) | (s & 0xFF000000u);
        *o = s;
    }
}
/* Casters and the scene: read depth and stencil, blend with the colour there, read another target. */
static void draw_scene(const command *k) {
    h5r_target c[4], zt;
    bind_targets(&dev, c, &zt);
    G.color_fresh = 0;
    for (int y = 0; y < N; ++y) for (int x = 0; x < N; ++x) {
        uint32_t s = shade(k->seed, x, y), *o = &color[bound_color - 1][y][x];
        if ((s & 3) == 0) continue;
        if (bound_depth) {
            uint32_t *z = &depth[bound_depth - 1][0][y][x], n = s % 1000u;
            if (n >= *z) continue;
            *z = n;
            if (has_stencil(bound_depth)) s += depth[bound_depth - 1][1][y][x];
        }
        if (k->b != (int)bound_color - 1) s ^= color[k->b][y][x];
        *o = (*o >> 1) + s;
    }
}
static void run(const command *k) {
    switch (k->kind) {
    case SET_RT: dev.rt[0] = &surfaces[k->a]; dev.st.viewport[0] = dev.st.viewport[1] = 0; dev.st.viewport[2] = dev.st.viewport[3] = N; break;
    case SET_DS: dev_SetDepthStencilSurface(&dev, k->a < DEPTHS ? &depths[k->a] : NULL); break;
    case CLEAR:
        if (k->variant == 1) { dev.st.viewport[0] = 1; dev.st.viewport[2] = N - 1; }
        if (k->variant == 4) dev.st.viewport[2] = dev.st.viewport[3] = 2 * N;     /* past the target: the target's edge cuts it */
        if (k->variant == 2) { dev.st.rs[174] = 1; dev.st.scissor[0] = 0; dev.st.scissor[1] = 2; dev.st.scissor[2] = N; dev.st.scissor[3] = N; }
        half_scale = k->variant == 3;
        gl_clear(&dev, (uint32_t)k->rects, k->rect, k->flags, 0xFF000000u + (k->seed & 255), 1.0f, k->seed & 3);
        half_scale = 0; dev.st.rs[174] = 0; dev.st.viewport[0] = 0; dev.st.viewport[2] = dev.st.viewport[3] = N;
        break;
    case QUAD: draw_quad(k); break;
    default: draw_scene(k);
    }
}
static unsigned random_stream(command *k) {
    int valid = 0, ds = 1, n = 0;                 /* the pooled surface: written off when another one is set */
    while (n < CMDS - 2) {
        command *c = &k[n++]; memset(c, 0, sizeof *c);
        c->kind = (int)rnd(KINDS); c->seed = rnd(1u << 20) + 1;
        if (c->kind == SET_RT) c->a = (int)rnd(COLORS);
        else if (c->kind == SET_DS) {
            c->a = (int)rnd(DEPTHS + 1);
            if (ds == 0 && c->a != 0) valid = 0;
            ds = c->a;
        } else if (c->kind == CLEAR) {
            c->flags = rnd(3) ? 6u + rnd(2) : rnd(7) + 1u; c->variant = rnd(4) ? 0 : 1 + (int)rnd(4);
            if (!rnd(5)) { c->rects = 1; c->rect[0] = (int)rnd(2); c->rect[2] = N; c->rect[3] = N - (int)rnd(2); }
        } else { c->variant = rnd(3) ? (int)rnd(26) : 0; c->b = (int)rnd(COLORS); }
        if (ds == 0 && !valid && (c->kind == SCENE || c->kind == QUAD || c->kind == CLEAR)) {   /* the game clears first */
            command use = *c;
            memset(c, 0, sizeof *c); c->kind = CLEAR; c->flags = 6;
            k[n++] = use; valid = 1;
        }
    }
    return (unsigned)n;
}
static int same_colors(const uint32_t a[COLORS][N][N]) { return !memcmp(a, color, sizeof color); }
/* Every plane that exists of every depth surface with contents: the kept ones always, the pooled one from the game's
 * clear until another surface is set. Whoever reads them later finds what the marker's path leaves. */
static int pooled_valid(int before, const command *k) {
    if (k->kind == SET_DS && k->a != 0) return 0;
    if (dev.ds == &depths[0] && k->kind == CLEAR && (k->flags & 6) == 6 && !k->variant && !k->rects) return 1;
    return before;
}
static int same_depths(const uint32_t a[DEPTHS][2][2 * N][2 * N], int pooled) {
    for (int i = pooled ? 0 : 1; i < DEPTHS; ++i) for (int p = 0; p < 1 + has_stencil((unsigned)i + 1); ++p)
        for (uint32_t y = 0; y < depth_tex[i].height; ++y)
            if (memcmp(a[i][p][y], depth[i][p][y], depth_tex[i].width * sizeof(uint32_t))) return 0;
    return 1;
}

int main(void) {
    static command k[CMDS + 2]; static uint32_t want[CMDS + 2][COLORS][N][N], kept[CMDS + 2][DEPTHS][2][2 * N][2 * N];
    unsigned long long discards[3] = { 0, 0, 0 };
    for (unsigned seed = FIRST; seed < FIRST + STREAMS; ++seed) {
        rnd_state = seed * 2654435761u;
        unsigned n = random_stream(k);
        setup(0); for (unsigned i = 0; i < n; ++i) { run(&k[i]); memcpy(want[i], color, sizeof color); memcpy(kept[i], depth, sizeof depth); }
        int pooled = 0;
        setup(1); for (unsigned i = 0; i < n; ++i) {
            run(&k[i]);
            pooled = pooled_valid(pooled, &k[i]);
            int colors = same_colors((const uint32_t (*)[N][N])want[i]);
            if (!colors || !same_depths((const uint32_t (*)[2][2 * N][2 * N])kept[i], pooled)) {
                static const char *const names[] = { "set-target", "set-depth", "clear", "quad", "scene" };
                printf("stream %u command %u: %s differs after %s variant %d flags %u rects %d\n", seed, i, colors ? "depth" : "colour",
                       names[k[i].kind], k[i].variant, k[i].flags, k[i].rects);
                return 1;
            }
        }
        discards[0] += G.pass.released_depth; discards[1] += G.pass.replaced_depth; discards[2] += G.pass.replaced_color;
    }
    /* the engine's frame: static shadow texture, atlas, reflection on the pooled depth, then the back buffer */
    const command frame[] = { { SET_RT, 0 }, { SET_DS, 0 }, { CLEAR, 0, 0, 7, 1 }, { SCENE, 0, 0, 0, 5 }, { SET_RT, 1 }, { CLEAR, 0, 0, 6, 1 },
        { QUAD, 0, 0, 0, 9 }, { SCENE, 0, 0, 0, 11 }, { SET_RT, 2 }, { CLEAR, 0, 0, 7, 2 }, { SCENE, 0, 1, 0, 13 }, { SET_RT, 3 }, { SET_DS, 1 },
        { CLEAR, 0, 0, 7, 3 }, { SCENE, 0, 1, 0, 17 }, { SCENE, 0, 2, 0, 19 } };
    enum { FRAME = sizeof frame / sizeof frame[0] };
    for (int fresh = 0; fresh < 2; ++fresh) {
        setup(fresh);
        for (int turn = 0; turn < 3; ++turn) for (int i = 0; i < FRAME; ++i) {
            run(&frame[i]);
            if (!fresh) memcpy(want[i], color, sizeof color);
            else if (turn == 2) assert(same_colors((const uint32_t (*)[N][N])want[i]) || !"engine frame differs");
        }
        /* a framebuffer's first use is bound by its creation: the atlas colour counts from the second frame on */
        if (fresh) assert(G.pass.released_depth == 3 && G.pass.replaced_depth == 6 && G.pass.replaced_color == 2);
        else assert(!G.pass.released_depth && !G.pass.replaced_depth && !G.pass.replaced_color);
    }
    /* a depth without stencil is replaced by a clear of its only plane; one with stencil is not */
    for (int with = 0; with < 2; ++with) {
        const command two[] = { { SET_RT, 0 }, { SET_DS, with ? 1 : 3 }, { SCENE, 0, 0, 0, 5 }, { SET_RT, 1 }, { CLEAR, 0, 0, 2, 1 } };
        setup(1);
        for (int i = 0; i < 5; ++i) run(&two[i]);
        assert(G.pass.replaced_depth == (with ? 0u : 1u));
    }
    assert(discards[0] > STREAMS / 10 && discards[1] > STREAMS / 10 && discards[2] > STREAMS / 10);
    printf("PASS %d command streams, %llu depth set aside, %llu depth replaced, %llu colour replaced, targets and depth equal after every command\n",
           STREAMS, discards[0], discards[1], discards[2]);
    return 0;
}
'''

# name: (text, broken text, how it must fail)
MUTANTS = {
    'kept depth set aside': ('d->ds->img.discard && ', '',
        r'depth differs after set-depth'),
    'depth of another surface': ('return G.fbos[i].depth_rb == depth_rb ? i : -1;', 'return i;',
        r'depth differs after (set-depth|clear)'),
    'Z-only clear': ('(flags & planes) != planes ||', '!(flags & 2u) ||',
        r'depth differs after clear variant 0 flags [23] rects 0'),
    'clear with rects': ('if (!G.target_load_new || count || d->st.rs[174]) return;', 'if (!G.target_load_new || d->st.rs[174]) return;',
        r'depth differs after clear variant \d flags [67] rects 1'),
    'clear with scissor': ('count || d->st.rs[174]', 'count',
        r'depth differs after clear variant 2 '),
    'clear of a part viewport': ('edges[0] || ', '',
        r'depth differs after clear variant 1 '),
    'clear of a scaled viewport': ('    h5r_scale_edges(d, edges); ', '    ',
        r'depth differs after clear variant 3 '),
    'larger depth': ('t->width >> c[0].level != z->width || t->height >> c[0].level != z->height ||\n        t->samples', 't->samples',
        r'depth differs after clear variant 4 '),
    'colour lost with the depth': ('    gl_pass_discard(6);\n    z->left_dead = 1;', '    gl_pass_discard(7);\n    z->left_dead = 1;',
        r'colour differs after set-depth'),
    'depth lost with the colour': ('gl_pass_discard(1);', 'gl_pass_discard(7);',
        r'depth differs after quad'),
    'blended quad': ('r->blend || ', '',
        r'colour differs after quad variant 9 '),
    'masked quad': ('r->color_mask != 15u || ', '',
        r'colour differs after quad variant 10 '),
    'culled quad': ('r->cull != 1 || ', '',
        r'colour differs after quad variant 25 '),
    'depth-tested quad': ('r->depth_test || ', '',
        r'colour differs after quad variant 12 '),
    'stencil-tested quad': ('r->stencil_test || ', '',
        r'colour differs after quad variant 19 '),
    'scissored quad': (' || r->scissor_test ||', ' ||',
        r'colour differs after quad variant 11 '),
    'alpha-tested quad': ('draw->alpha_func || ', '',
        r'colour differs after quad variant 14 '),
    'half the viewport': (' || r->viewport[2] != G.target_w', '',
        r'colour differs after quad variant 17 '),
    'any vertex shader': ('draw->vs->hash != COPY_VS_HASH || ', '',
        r'colour differs after quad variant 15 '),
    'one triangle': ('draw->count != 6 ||', '',
        r'colour differs after quad variant 18 '),
    'another element as position': ('if (decl->el[i].usage == 0 && decl->el[i].usage_index == 0)', 'if (1)',
        r'colour differs after quad variant 21 '),
    'base vertex ignored': ('(int64_t)index + draw->base_vertex', '(int64_t)index + 0 * draw->base_vertex',
        r'replaced_color == 2'),
    'no half pixel': ('v[i][0] += port->flip[1] * v[i][3];', 'v[i][0] += 4.0f * port->flip[1] * v[i][3];',
        r'replaced_color == 2'),
    'edge a pixel short': ('x0 <= -1.0f + 0.5f', 'x0 <= -1.0f + 2.5f',
        r'colour differs after quad variant 2 '),
    'bottom edge short': ('y1 >= 1.0f - 0.5f', 'y1 >= 1.0f - 2.5f',
        r'colour differs after quad variant [35] '),
    'depth outside the clip range': ('v[i][3] == 1.0f && v[i][2] >= 0.0f && v[i][2] <= 1.0f', 'v[i][3] == 1.0f',
        r'colour differs after quad variant 16 '),
    'clip w ignored': ('v[i][3] == 1.0f && ', '',
        r'colour differs after quad variant 23 '),
    'halves not checked': ('return (missing[0] == 1u && missing[1] == 8u)', 'return 1 || (missing[0] == 1u && missing[1] == 8u)',
        r'colour differs after quad variant [67] '),
}


NET = r'''
#pragma warning(disable: 4505 4100 4127)
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
typedef struct { unsigned rb; uint32_t width, height; int left_dead; } gl_tex;
typedef struct { void *backend; } h5r_image; typedef struct { int unused; } h5r_device; typedef unsigned GLuint;
static struct { int target_load_new, discard_reused; struct { unsigned released_depth; } pass; } G;
static unsigned dropped, logged; static int open_pass;
#define LOGGL(...) (++logged)
static void own_thread(void) {}
static void gl_pass_discard(uint32_t mask) { assert(mask == 6); ++dropped; }
static void target_load_logged(int k, uint32_t w, uint32_t h) {}
static int open_pass_with_depth(GLuint rb) { return open_pass; }
#include "net.h"
int main(void) {
    gl_tex a = { 1, 8, 8, 0 }, b = { 2, 8, 8, 0 }; h5r_image ia = { &a }, ib = { &b }; h5r_device d = { 0 };
    h5r_gles_depth_released(&d, &ia); assert(!dropped && !a.left_dead);         /* the marker's path */
    G.target_load_new = 1; open_pass = -1;
    h5r_gles_depth_released(&d, &ia); assert(!dropped && !a.left_dead);         /* not attached to the open pass */
    open_pass = 0;
    for (int i = 0; i < 3; ++i) {                                             /* the engine's order: a clear first */
        h5r_gles_depth_released(&d, &ia); assert(dropped == (unsigned)i + 1 && a.left_dead);
        gl_dead_depth(&a, 1); gl_dead_depth(&a, 0); gl_dead_depth(NULL, 0);
        assert(!a.left_dead && !G.discard_reused && !logged);
    }
    h5r_gles_depth_released(&d, &ia); h5r_gles_depth_released(&d, &ib); assert(dropped == 5);
    gl_dead_depth(&a, 0); assert(G.discard_reused && logged == 1);            /* used without one */
    gl_dead_depth(&b, 0); assert(logged == 1 && !b.left_dead);
    h5r_gles_depth_released(&d, &ia); assert(dropped == 5 && !a.left_dead);     /* stored from now on */
    return 0;
}
'''


class TargetLoadTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        gles = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        device = (ROOT / 'android/render/h5r_device.c').read_text(encoding='utf8')
        cls.gles, cls.device = gles, device
        start = gles.index('static void bind_targets(h5r_device *d')
        clears = gles.index('static void clear_rects(')
        end = gles.index('/* ------------------------------------------------------------- frame fences */')
        cls.body = (gles[start:end] + function(gles, 'static void clear_rects(') + function(gles, 'static void gl_clear(h5r_device') +
                    device[device.index('extern void h5r_gles_depth_released('):device.index('COM_METHOD(dev, GetDepthStencilSurface')])
        cls.policy = (ROOT / 'android/render/h5r_gl_pass.h').read_text(encoding='utf8')
        at = gles.index('    if (G.color_fresh) {'); cls.decide = gles[at:gles.index('    /* a battle transition', at)]
        assert clears

    def probe(self, name, change=None, streams=30000, first=1):
        texts = [self.body, self.decide, self.policy]
        if change:
            self.assertEqual(sum(t.count(change[0]) for t in texts), 1, f'{name}: the text to break is gone')
            texts = [t.replace(change[0], change[1]) for t in texts]
        compile_probe(name, HARNESS.replace('STREAMS', str(streams)).replace('FIRST', f'{first}u'), {'body.h': texts[0], 'decide.h': texts[1], 'policy.h': texts[2]})

    def test_targets_equal_after_every_command(self):
        for first in (1, 30001):                                          # two halves: a probe has ten seconds
            self.probe('gles-target-load', first=first)

    def test_broken_variants_fail(self):
        for name, change in MUTANTS.items():
            with self.subTest(name):
                with self.assertRaises(AssertionError) as caught:
                    self.probe('gles-target-load-broken', change, 6000)
                self.assertRegex(str(caught.exception), change[2])

    def test_depth_used_again_without_a_clear_is_stored_from_then_on(self):
        net = function(self.gles, 'static void gl_dead_depth(') + '\n' + function(self.gles, 'void h5r_gles_depth_released(')
        compile_probe('gles-dead-depth', NET, {'net.h': net})
        for name, (old, new) in {'never noticed': ('G.discard_reused = 1;', ';'), 'a clear counts as a use': ('if (cleared || ', 'if ('),
                                 'not remembered': ('z->left_dead = 1;', ';'), 'still dropped': ('G.discard_reused || !z || ', '!z || ')}.items():
            with self.subTest(name):
                self.assertEqual(net.count(old), 1)
                with self.assertRaises(AssertionError):
                    compile_probe('gles-dead-depth-broken', NET, {'net.h': net.replace(old, new)})
        clear = function(self.gles, 'static void gl_clear(h5r_device')
        self.assertLess(clear.index('bind_targets('), clear.index('if (flags & 2 && zt.img) gl_dead_depth((gl_tex *)zt.img->backend, 1);'))
        draw = function(self.gles, 'static void gl_draw(h5r_device *d, const h5r_draw *draw)')
        self.assertLess(draw.index('apply_raster('), draw.index('if (G.raster.depth_test || G.raster.stencil_test) gl_dead_depth(zt_gl, 0);'))

    def test_wiring(self):
        """The marker, its log line, and the order: nothing between the decision and the draw can drop the draw."""
        self.assertIn('int target_load_original = gles_pool_marker("gles-target-load-original");', self.gles)
        self.assertIn('LOGGL("[target-load] original=%d', self.gles)
        draw = function(self.gles, 'static void gl_draw(h5r_device *d, const h5r_draw *draw)')
        self.assertLess(draw.index('apply_raster('), draw.index('gl_quad_replaces('))
        after = draw[draw.index('gl_quad_replaces('):]
        self.assertEqual(after.count('return;'), 1)                       # only "no index buffer on the GPU" ...
        self.assertIn('!ib->backend', self.gles)                          # ... which the decision asks for as well
        self.assertIn('if (s) s->img.discard = ARG(6) != 0;', self.device)
        # the model's "no stencil plane" is the storage's: has_stencil is set exactly for the formats that have one
        table = (ROOT / 'android/host/d3d9_format.c').read_text(encoding='utf8')
        rows = re.findall(r'^    \{[^\n]*?(GL_DEPTH\w+),[^\n]*\{R, R, R, R\}, 1, ([01]),', table, re.M)
        self.assertGreaterEqual(len(rows), 12)
        for internal, stencil in rows:
            self.assertEqual(stencil == '1', internal == 'GL_DEPTH24_STENCIL8', internal)
        clear = function(self.gles, 'static void gl_clear(h5r_device')
        self.assertLess(clear.index('gl_depth_replaced('), clear.index('bind_targets('))


if __name__ == '__main__':
    unittest.main()
