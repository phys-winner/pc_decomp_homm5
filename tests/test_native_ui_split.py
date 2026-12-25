"""The native renderers' interface over a smaller scene (android/render/h5r_draw.c, the old layer's
ui_promote), their UI texture filters and smooth battle transition (h5r_blur.c, the old layer's xt_*),
the depth pass, the memory they give back and their swap-chain multisampling answers (h5r_device.c),
compiled from the sources with stubs where they can run on the PC, checked in the sources otherwise."""
import re
from pathlib import Path
import unittest

from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe

RENDER = ROOT / "android/render"

HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#define H5R_TEX_2D 0
#define D3DUSAGE_RENDERTARGET 1u
#define D3DUSAGE_DEPTHSTENCIL 2u
#define H5R_LOG(...) (printf("[h5r] " __VA_ARGS__), putchar('\n'))
typedef struct h5r_image { int kind; uint32_t width, height, d3dfmt, usage, samples; void *backend; } h5r_image;
typedef struct h5r_surface { h5r_image img; uint32_t width, height, format; int has_gpu; } h5r_surface;
typedef struct h5r_target { h5r_image *img; uint32_t face, level; } h5r_target;
typedef struct h5r_device h5r_device;
typedef struct h5r_backend {
    int (*image_create)(h5r_device *d, h5r_image *img);
    void (*image_destroy)(h5r_device *d, h5r_image *img);
    void (*clear)(h5r_device *d, uint32_t count, const int32_t *rects, uint32_t flags, uint32_t color, float z, uint32_t stencil);
    int (*blit)(h5r_device *d, const h5r_target *src, const uint32_t *sr, const h5r_target *dst, const uint32_t *dr, int linear);
    int (*filter)(h5r_device *d, h5r_image *src, h5r_image *dst, h5r_image *tmp, int mode, float con);
    int (*depth_copy)(h5r_device *d, const h5r_target *src, const uint32_t *sr, h5r_image *dst, const uint32_t *dr);
} h5r_backend;
struct h5r_device {
    const h5r_backend *be;
    h5r_surface *backbuffer, *auto_depth, *ds, *rt[4];
    struct { uint32_t viewport[4], scissor[4], rs[256]; } st;
    h5r_image ui_img, ui_depth, ui_tmp;
    h5r_surface *ui_depth_source;
    int ui_active;
    h5r_image xt_canvas;
    int xt_canvas_div, xt_canvas_draw;
};
static struct { uint32_t max_texture; } d3d_gl_limits = { 8192 };
static int images, blits, depth_blits, depth_passes, filters, clears, flushes, display_w = 2400, display_h = 1080;
static int world_filter = 2, filter_ok = 1, h5r_force_depth_pass;
static float test_sharpness = 0.25f, last_con;
static int last_mode, last_tmp, last_linear;
static uint32_t last_sr[4], last_dr[4], clear_flags;
static h5r_image *last_dst;
static int fake_display(int *w, int *h) { *w = display_w; *h = display_h; return 1; }
/* Generic backend checks still need the GLES identity and cached-size entry point. */
static const h5r_backend h5r_gles_backend = {0};
int h5r_gles_display_size(int *w, int *h) { return fake_display(w, h); }
static int (*display_size_ptr)(int *, int *) = fake_display;
#define void_android_display_size display_size_ptr
static int void_port_filter(int ui) { return ui ? 1 : world_filter; }
static float void_port_sharpness(void) { return test_sharpness; }
static int h5r_image_describe(h5r_image *img, int kind, uint32_t w, uint32_t h, uint32_t depth, uint32_t levels, uint32_t format,
    uint32_t usage, const void *native)
{
    (void)depth; (void)levels; (void)native;
    memset(img, 0, sizeof *img);
    img->kind = kind; img->width = w; img->height = h; img->d3dfmt = format; img->usage = usage;
    return 1;
}
static int h5r_surface_target(h5r_surface *s, h5r_target *t) { t->img = &s->img; t->face = t->level = 0; return s->has_gpu; }
/* the battle transition's routing (h5r_blur.c): one backed render target with its depth */
static h5r_surface *xt_backed;
static h5r_image xt_backing, xt_depth;
static h5r_image *h5r_xt_target(h5r_device *d, const h5r_surface *s) { (void)d; return s && s == xt_backed ? &xt_backing : NULL; }
static h5r_image *h5r_xt_depth(h5r_device *d, const h5r_surface *s) { (void)d; return s && s == xt_backed ? &xt_depth : NULL; }
static int h5r_xt_scale(const h5r_device *d, double *x, double *y)
{
    if (!xt_backed || d->rt[0] != xt_backed) return 0;
    *x = xt_backing.width / 256.0; *y = xt_backing.height / 256.0;
    return 1;
}
static void h5r_xt_flush(h5r_device *d) { (void)d; ++flushes; }
static void h5r_ui_cache_release(h5r_device *d) { (void)d; }
int h5r_targets(h5r_device *d, h5r_target color[4], h5r_target *depth);
int h5r_ui_redirected(const h5r_device *d);
static int fake_create(h5r_device *d, h5r_image *img) { (void)d; ++images; img->backend = img; return 1; }
static void fake_destroy(h5r_device *d, h5r_image *img) { (void)d; --images; img->backend = NULL; }
static void fake_clear(h5r_device *d, uint32_t count, const int32_t *rects, uint32_t flags, uint32_t color, float z, uint32_t stencil)
{
    (void)count; (void)rects; (void)color; (void)z; (void)stencil;
    h5r_target c[4], zt;
    h5r_targets(d, c, &zt);
    assert(zt.img == &d->ui_depth);           /* the interface's depth is the one cleared */
    ++clears; clear_flags = flags;
}
static int fake_blit(h5r_device *d, const h5r_target *src, const uint32_t *sr, const h5r_target *dst, const uint32_t *dr, int linear)
{
    (void)d; (void)src;
    ++blits; if (dst->img->usage == D3DUSAGE_DEPTHSTENCIL) ++depth_blits;
    memcpy(last_sr, sr, sizeof last_sr); memcpy(last_dr, dr, sizeof last_dr); last_linear = linear; last_dst = dst->img;
    return 1;
}
static int fake_filter(h5r_device *d, h5r_image *src, h5r_image *dst, h5r_image *tmp, int mode, float con)
{
    (void)d; (void)src; (void)dst;
    ++filters; last_mode = mode; last_tmp = tmp != NULL; last_con = con;
    return filter_ok;
}
static int fake_depth_copy(h5r_device *d, const h5r_target *src, const uint32_t *sr, h5r_image *dst, const uint32_t *dr)
{
    (void)src;
    assert(dst == &d->ui_depth && !sr[0] && !sr[1] && !dr[0] && !dr[1]);
    memcpy(last_sr, sr, sizeof last_sr); memcpy(last_dr, dr, sizeof last_dr);
    ++depth_passes;
    return 1;
}
static h5r_backend backend = { fake_create, fake_destroy, fake_clear, fake_blit, fake_filter, fake_depth_copy };
/* FIT */
/* TARGETS */
/* ACTUAL */
/* MSAA */

static void surface(h5r_surface *s, uint32_t w, uint32_t h, uint32_t format, uint32_t usage, uint32_t samples)
{
    memset(s, 0, sizeof *s);
    s->width = w; s->height = h; s->format = format; s->has_gpu = 1;
    h5r_image_describe(&s->img, H5R_TEX_2D, w, h, 1, 1, format, usage, NULL);
    s->img.samples = samples; s->img.backend = s;
}

int main(void)
{
    h5r_surface bb, depth, off, msdepth;
    surface(&bb, 1920, 864, 22, D3DUSAGE_RENDERTARGET, 0);
    surface(&depth, 1920, 864, 75, D3DUSAGE_DEPTHSTENCIL, 0);
    surface(&off, 256, 256, 21, D3DUSAGE_RENDERTARGET, 0);
    surface(&msdepth, 1920, 864, 75, D3DUSAGE_DEPTHSTENCIL, 4);
    h5r_device d;
    memset(&d, 0, sizeof d);
    d.be = &backend; d.backbuffer = d.rt[0] = &bb; d.auto_depth = d.ds = &depth;
    d.st.viewport[2] = 1920; d.st.viewport[3] = 864;

    /* promotion: the window (2400x1080) is larger than the scene; FSR1 with RCAS through ui_tmp */
    h5r_ui_promote(&d);
    assert(d.ui_active && d.ui_img.width == 2400 && d.ui_img.height == 1080 && d.ui_img.d3dfmt == 22);
    assert(filters == 1 && last_mode == 2 && last_tmp && d.ui_tmp.width == 2400 && blits == 0);
    assert(fabsf(last_con - exp2f(-1.5f)) < 1e-6f);
    assert(h5r_present_image(&d) == &d.ui_img);

    /* the bound depth stands for its scaled copy, made once per binding */
    h5r_target c[4], z;
    h5r_targets(&d, c, &z);
    assert(c[0].img == &d.ui_img && z.img == NULL);
    h5r_ui_prepare(&d);
    assert(depth_blits == 1 && d.ui_depth_source == &depth && d.ui_depth.width == 2400 && d.ui_depth.d3dfmt == 75);
    assert(last_sr[2] == 1920 && last_sr[3] == 864 && last_dr[2] == 2400 && last_dr[3] == 1080 && !last_linear);
    h5r_targets(&d, c, &z);
    assert(z.img == &d.ui_depth);
    h5r_ui_prepare(&d);
    assert(depth_blits == 1);
    d.rt[0] = &off; h5r_ui_prepare(&d);
    assert(!d.ui_depth_source && !h5r_ui_redirected(&d));
    h5r_targets(&d, c, &z);
    assert(c[0].img == &off.img && z.img == &depth.img);
    d.rt[0] = &bb; h5r_ui_prepare(&d);
    assert(depth_blits == 2);

    /* rects scale edge by edge, as the old layer's ui_rect: neighbours keep no cracks */
    uint32_t in[4] = { 7, 3, 101, 50 }, out[4], next[4] = { 108, 3, 33, 50 }, out2[4];
    h5r_scale_rect(&d, in, out);
    h5r_scale_rect(&d, next, out2);
    assert(out[0] == 9 && out[1] == 4 && out[0] + out[2] == out2[0]);
    int32_t edges[4] = { 0, 0, 1920, 864 };
    h5r_scale_edges(&d, edges);
    assert(edges[2] == 2400 && edges[3] == 1080);

    /* StretchRect / ColorFill on the back buffer reach the interface image */
    h5r_target t = { &bb.img, 0, 0 };
    uint32_t r[4] = { 0, 0, 1920, 864 };
    h5r_ui_surface(&d, &bb, &t, r);
    assert(t.img == &d.ui_img && r[2] == 2400 && r[3] == 1080);
    h5r_target o = { &off.img, 0, 0 };
    uint32_t ro[4] = { 0, 0, 256, 256 };
    h5r_ui_surface(&d, &off, &o, ro);
    assert(o.img == &off.img && ro[2] == 256);

    /* reading the back buffer first puts the transition's canvas back, then resolves the interface into it */
    int flushed = flushes;
    h5r_ui_resolve(&d);
    assert(flushes == flushed + 1 && last_dst == &bb.img && last_linear && last_sr[2] == 2400 && last_dr[2] == 1920);

    /* a multisampled depth cannot be blitted: the backend's depth pass copies sample 0 */
    d.ds = &msdepth; h5r_ui_prepare(&d);
    assert(depth_blits == 2 && depth_passes == 1 && clears == 0 && d.ui_depth_source == &msdepth);
    assert(last_sr[2] == 1920 && last_dr[2] == 2400 && last_dr[3] == 1080);
    /* without a depth pass it starts cleared */
    backend.depth_copy = NULL;
    d.ui_depth_source = NULL; h5r_ui_prepare(&d);
    assert(depth_blits == 2 && clears == 1 && clear_flags == 6u && d.ui_depth_source == &msdepth);
    assert(d.st.viewport[2] == 1920 && d.st.viewport[3] == 864);   /* the borrowed state is put back */
    backend.depth_copy = fake_depth_copy;
    /* debug.homm5.h5r_depthpass: single-sample depth by the pass too */
    h5r_force_depth_pass = 1; d.ds = &depth; d.ui_depth_source = NULL; h5r_ui_prepare(&d);
    assert(depth_blits == 2 && depth_passes == 2);
    h5r_force_depth_pass = 0;

    /* the battle transition's layers draw into their canvas: no depth, rects scaled, then reduced */
    surface(&off, 1200, 540, 22, D3DUSAGE_RENDERTARGET, 0);
    d.xt_canvas = off.img; d.xt_canvas_draw = 1; d.xt_canvas_div = 2;
    h5r_targets(&d, c, &z);
    assert(c[0].img == &d.xt_canvas && z.img == NULL);
    uint32_t vp[4] = { 0, 0, 1920, 864 }, vq[4];
    h5r_scale_rect(&d, vp, vq);
    assert(vq[0] == 0 && vq[2] == 1200 && vq[3] == 540);
    d.xt_canvas_div = 4; h5r_scale_rect(&d, vp, vq);
    assert(vq[2] == 600 && vq[3] == 270);
    d.xt_canvas_draw = 0;
    /* a transition target draws into its backing with its own depth, its 256x256 rects scaled */
    h5r_surface target;
    surface(&target, 256, 256, 21, D3DUSAGE_RENDERTARGET, 0);
    xt_backed = &target;
    h5r_image_describe(&xt_backing, H5R_TEX_2D, 1920, 864, 1, 12, 21, D3DUSAGE_RENDERTARGET, NULL);
    d.rt[0] = &target;
    h5r_targets(&d, c, &z);
    assert(c[0].img == &xt_backing && z.img == &xt_depth);
    uint32_t tv[4] = { 0, 0, 256, 256 }, tq[4];
    h5r_scale_rect(&d, tv, tq);
    assert(tq[2] == 1920 && tq[3] == 864);
    int32_t te[4] = { 0, 0, 128, 128 };
    h5r_scale_edges(&d, te);
    assert(te[2] == 960 && te[3] == 432);
    d.rt[0] = &bb; xt_backed = NULL;

    /* the next frame: bilinear without a filter, no RCAS at sharpness 0, reuse of the images */
    d.ui_active = 0; d.ui_depth_source = NULL; d.ds = &depth;
    int made = images;
    world_filter = 0; h5r_ui_promote(&d);
    assert(d.ui_active && filters == 1 && last_linear && last_dst == &d.ui_img && images == made);
    d.ui_active = 0; world_filter = 1; test_sharpness = 0.0f; h5r_ui_promote(&d);
    assert(filters == 2 && last_mode == 1 && !last_tmp);
    d.ui_active = 0; world_filter = 2; filter_ok = 0; int before = blits; h5r_ui_promote(&d);
    assert(filters == 3 && blits == before + 1 && d.ui_active);   /* a filter that cannot run: bilinear */

    d.ui_active = 0; world_filter = 3; filter_ok = 1; test_sharpness = 1.0f; h5r_ui_promote(&d);
    assert(filters == 4 && last_mode == 3 && !last_tmp && d.ui_active);

    /* the scene as large as the window (render scale 100 %): no promotion */
    d.ui_active = 0; display_w = 1920; display_h = 864; h5r_ui_promote(&d);
    assert(!d.ui_active && h5r_present_image(&d) == &bb.img);

    h5r_ui_release(&d);
    assert(!d.ui_img.backend && !d.ui_depth.backend && !d.ui_tmp.backend && images == 0);

    /* the swap chain's multisampling answers (the Direct3D 9 layer's levels) */
    h5r_msaa_counts = (1u << 2) | (1u << 4);
    assert(msaa_levels() == 4 && h5r_msaa_count(1, 0) == 2 && h5r_msaa_count(1, 2) == 2 && h5r_msaa_count(1, 3) == 4);
    assert(h5r_msaa_count(1, 4) == 0 && h5r_msaa_count(4, 0) == 4 && h5r_msaa_count(8, 0) == 0 && h5r_msaa_count(0, 0) == 0);
    h5r_msaa_counts = 1u << 2;
    assert(msaa_levels() == 2 && h5r_msaa_count(1, 1) == 2 && h5r_msaa_count(1, 2) == 0 && h5r_msaa_count(4, 0) == 0);
    h5r_msaa_counts = 0;
    assert(msaa_levels() == 0 && h5r_msaa_count(1, 0) == 0);
    puts("PASS native UI split: promotion and filters, scaled rects, depth copies and pass, canvas and backings, MSAA levels");
    return 0;
}
'''

# The transition layers' math of h5r_blur.c against the old layer's (d3d9_gl.c) on the same input.
BLUR_HARNESS = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int GLint;
/* OLD */
/* NEW */
int main(void)
{
    /* ten layers of a zoom: each quad a scaled, shifted copy of the one before (0x00CB2E10) */
    float pos[6][2], uv[6][2];
    float maps_old[10][4], maps_new[10][4], ext_old[10][2], ext_new[10][2], rect_old[10][4], rect_new[10][4];
    for (int q = 0; q < 10; ++q) {
        float s = 1.0f + 0.35f * (float)q, cx = 1200.0f + 7.0f * (float)q, cy = 540.0f - 3.0f * (float)q;
        static const float corner[6][2] = { {0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1} };
        for (int i = 0; i < 6; ++i) {
            pos[i][0] = cx + (corner[i][0] - 0.5f) * 2400.0f * s;
            pos[i][1] = cy + (corner[i][1] - 0.5f) * 1080.0f * s;
            uv[i][0] = corner[i][0]; uv[i][1] = corner[i][1];
        }
        int a = xt_fit(pos, uv, 6, maps_old[q], ext_old[q], rect_old[q]);
        int b = fit(pos, uv, 6, maps_new[q], ext_new[q], rect_new[q]);
        assert(a == 1 && b == 1);
        assert(!memcmp(maps_old[q], maps_new[q], sizeof maps_old[q]) && !memcmp(ext_old[q], ext_new[q], sizeof ext_old[q]));
        assert(!memcmp(rect_old[q], rect_new[q], sizeof rect_old[q]));
    }
    /* a quad that is not axis-aligned is no layer */
    pos[2][0] += 40.0f;
    float m[4], e[2], r[4];
    assert(!xt_fit(pos, uv, 6, m, e, r) && !fit(pos, uv, 6, m, e, r));
    float steps_old[10][4], steps_new[10][4];
    for (int n = 1; n <= 10; ++n) {
        xt_steps(maps_old, n, steps_old);
        steps_of(maps_new, n, steps_new);
        assert(!memcmp(steps_old, steps_new, sizeof(float) * 4 * (size_t)n));
    }
    /* the capture's mip level: the nearest one still as large as the target */
    static const uint32_t sizes[][4] = { {2400, 1080, 256, 256}, {1920, 864, 256, 256}, {2400, 1080, 1200, 540},
        {2400, 1080, 1201, 540}, {512, 512, 256, 256}, {300, 300, 256, 256}, {4096, 2048, 64, 64} };
    for (unsigned i = 0; i < sizeof sizes / sizeof sizes[0]; ++i) {
        GLint a = aa_level_for(sizes[i][0], sizes[i][1], sizes[i][2], sizes[i][3]);
        uint32_t b = level_for(sizes[i][0], sizes[i][1], sizes[i][2], sizes[i][3]);
        assert((uint32_t)a == b);
    }
    assert(level_for(2400, 1080, 256, 256) == 2 && level_for(2400, 1080, 1201, 540) == 0);
    puts("PASS transition layers: fit, steps and capture level as the Direct3D 9 layer");
    return 0;
}
'''

# The Vulkan block allocator gives an empty block back unless it is the only empty one of its kind.
BLOCK_HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint64_t VkDeviceSize;
typedef void *VkDeviceMemory;
typedef void *VkDevice;
/* TYPES */
static struct { VkDevice dev; vk_block *blocks; int block_count, block_cap; uint64_t gpu_bytes, used_bytes; } V;
static int h5r_keep_memory, freed;
static void vkFreeMemory(VkDevice d, VkDeviceMemory m, const void *a) { (void)d; (void)m; (void)a; ++freed; }
/* FUNCTIONS */
static vk_mem take(int index, VkDeviceSize size)
{
    vk_mem m;
    memset(&m, 0, sizeof m);
    VkDeviceSize at;
    assert(block_take(&V.blocks[index], size, 256, &at));
    m.mem = V.blocks[index].mem; m.offset = at; m.size = size; m.block = index;
    V.used_bytes += size;
    return m;
}
static void block(int index, uint32_t type, int linear)
{
    vk_block *b = &V.blocks[index];
    memset(b, 0, sizeof *b);
    b->mem = (VkDeviceMemory)(uintptr_t)(index + 1); b->size = 64u << 20; b->type = type; b->linear = linear; b->live = 1;
    block_free_insert(b, 0, b->size);
    V.gpu_bytes += b->size;
}
int main(void)
{
    V.blocks = (vk_block *)calloc(8, sizeof *V.blocks); V.block_cap = 8; V.block_count = 3;
    block(0, 1, 0); block(1, 1, 0); block(2, 2, 0);
    vk_mem a = take(0, 3u << 20), b = take(0, 5u << 20), c = take(1, 1u << 20), e = take(2, 1u << 20);
    mem_free_now(&b);
    assert(!block_empty(&V.blocks[0]) && freed == 0);
    mem_free_now(&a);
    assert(block_empty(&V.blocks[0]) && freed == 0);        /* the only empty block of its kind: kept */
    mem_free_now(&c);
    assert(freed == 1 && !V.blocks[1].live && V.blocks[0].live);   /* a second empty one goes back */
    mem_free_now(&e);
    assert(freed == 1 && V.blocks[2].live);                 /* another memory type keeps its own spare */
    assert(V.used_bytes == 0 && V.gpu_bytes == 2ull * (64u << 20));
    /* debug.homm5.h5r_keep: nothing goes back */
    h5r_keep_memory = 1;
    V.block_count = 4; block(3, 1, 0);
    vk_mem f = take(3, 1u << 20);
    mem_free_now(&f);
    assert(freed == 1 && V.blocks[3].live);
    puts("PASS Vulkan memory blocks: emptied blocks go back to the driver, one spare a kind");
    return 0;
}
'''


def section(text, start, end):
    return text[text.index(start):text.index(end)]


def port_block(text):
    m = re.search(r"layout\(std140, binding = 3\) uniform H5R_PORT \{([^}]*)\};", text)
    return re.sub(r"\s+", " ", m.group(1)).strip()


class NativeUiSplitTest(unittest.TestCase):
    def test_promotion_depth_and_msaa(self):
        draw = (RENDER / "h5r_draw.c").read_text(encoding="utf-8")
        ui = section(draw, "/* ------------------------------------------------- the interface over a smaller scene */",
                     "/* ---------------------------------------------------------------- fog */")
        ui = ui.replace("extern int void_android_display_size(int *w, int *h) __attribute__((weak));\n", "")
        device = (RENDER / "h5r_device.c").read_text(encoding="utf-8")
        msaa = section(device, "uint32_t h5r_msaa_counts;", "COM_METHOD(d3d9, CheckDeviceMultiSampleType")
        fit = function((RENDER / "h5r_present.c").read_text(encoding="utf-8"), "void h5r_fit(")
        harness = (HARNESS.replace("/* FIT */", fit).replace("/* TARGETS */", function(draw, "int h5r_targets("))
                   .replace("/* ACTUAL */", ui).replace("/* MSAA */", msaa))
        compile_probe("native_ui_split", harness, {})

    def test_transition_math_matches_the_old_layer(self):
        gl = (ROOT / "android/host/d3d9_gl.c").read_text(encoding="utf-8")
        blur = (RENDER / "h5r_blur.c").read_text(encoding="utf-8")
        old = function(gl, "static int xt_fit(") + function(gl, "static void xt_steps(") + function(gl, "static GLint aa_level_for(")
        new = function(blur, "static int fit(") + function(blur, "static void steps_of(") + function(blur, "static uint32_t level_for(")
        compile_probe("native_transition_math", BLUR_HARNESS.replace("/* OLD */", old).replace("/* NEW */", new), {})

    def test_vulkan_blocks_go_back(self):
        vk = (RENDER / "h5r_vulkan.c").read_text(encoding="utf-8")
        types = section(vk, "typedef struct vk_mem {", "/* ---------------------------------------------------------------- objects */")
        functions = "".join(function(vk, name) for name in (
            "static void block_free_insert(", "static int block_take(", "static int block_empty(", "static void block_release(",
            "static void block_emptied(", "static void mem_free_now("))
        compile_probe("native_vk_blocks", BLOCK_HARNESS.replace("/* TYPES */", types).replace("/* FUNCTIONS */", functions), {})

    def test_routing(self):
        draw = (RENDER / "h5r_draw.c").read_text(encoding="utf-8")
        device = (RENDER / "h5r_device.c").read_text(encoding="utf-8")
        objects = (RENDER / "h5r_objects.c").read_text(encoding="utf-8")
        # UI quads promote the scene, then every draw and clear prepares the interface's depth
        self.assertRegex(draw, r"d3d_gl_ui_quads_drawing\(\)\) h5r_ui_promote\(d\);\n    h5r_ui_prepare\(d\);")
        clear = function(device, "COM_METHOD(dev, Clear,")
        self.assertIn("h5r_xt_flush(d);\n    h5r_ui_prepare(d);\n    d->be->clear(", clear)
        present = function(device, "uint32_t h5r_device_present(")
        self.assertLess(present.index("h5r_xt_flush(d);"), present.index("d->be->present(d);"))
        self.assertLess(present.index("d->be->present(d);"), present.index("d->ui_active = 0;"))
        self.assertIn("d->ui_depth_source = NULL;", present)
        stretch = function(device, "COM_METHOD(dev, StretchRect,")
        for call in ("h5r_xt_flush(d);", "h5r_ui_surface(d, src, &s, sr);", "h5r_xt_surface(d, dst, &t, dr);",
                     "h5r_xt_capture(d, src, &s, sr, &t, dr, ARG(5))"):
            self.assertIn(call, stretch)
        fill = function(device, "COM_METHOD(dev, ColorFill,")
        self.assertIn("h5r_ui_surface(d, s, &t, r);", fill)
        self.assertIn("h5r_xt_surface(d, s, &t, r);", fill)
        read = function(objects, "int h5r_read_surface(")
        self.assertLess(read.index("h5r_xt_flush(d);"), read.index("if (src == d->backbuffer) h5r_ui_resolve(d);"))
        self.assertIn("h5r_xt_release_texture(h5r_dev, t);", function(objects, "static void texture_destroy("))
        self.assertIn("h5r_xt_release(dev);", function(device, "static void make_backbuffer("))
        self.assertIn("h5r_xt_release(d);", function(device, "static void device_destroy("))
        # the transition before the fixed-function key (it sets the filter), the drawn backing after the draw
        prim = function(draw, "void h5r_draw_primitive(")
        self.assertLess(prim.index("h5r_xt_draw(d, &draw,"), prim.index("h5r_ff_key_build("))
        self.assertLess(prim.index("d->be->draw(d, &draw);"), prim.index("h5r_xt_drawn(d);"))
        for name in ("h5r_gles.c", "h5r_vulkan.c"):
            text = (RENDER / name).read_text(encoding="utf-8")
            prefix = "gl" if name == "h5r_gles.c" else "vk"
            registered = "vks" if prefix == "vk" else prefix
            self.assertRegex(text, rf"{registered}_fill, {registered}_filter, {registered}_present(?:_measured)?,")
            if prefix == "vk":
                for operation, result_type in (("fill", "void"), ("filter", "int"), ("present", "void")):
                    entry = function(text, f"static {result_type} vks_{operation}(")
                    self.assertRegex(entry, rf"VKS_PRODUCER_SCOPE;\s+(?:return )?vk_{operation}(?:_measured)?\(")
            present_fn = function(text, f"static void {prefix}_present(")
            self.assertIn("h5r_present_image(d)", present_fn)
            # a transition target's backing samples trilinearly with the game's addressing
            self.assertIn("sampler_for(h5r_stage_states(d, stage, states)", text)
            self.assertNotIn("sampler_count < 256", text)
        # the host's flag of the game's UI quads and the player's UI filter for them
        gl = (ROOT / "android/host/d3d9_gl.c").read_text(encoding="utf-8")
        self.assertIn("int d3d_gl_ui_quads_drawing(void) { return ui_quad_depth != 0; }", gl)
        self.assertIn("int d3d_gl_ui_filter_for_draw(void) { return ui_filter_for_draw(); }", gl)

    def test_ui_filter_variant(self):
        translate = (RENDER / "h5r_translate.c").read_text(encoding="utf-8")
        frag = (RENDER / "shaders/ff.frag").read_text(encoding="utf-8")
        vert = (RENDER / "shaders/ff.vert").read_text(encoding="utf-8")
        # OpenGL ES links a program only when both halves declare the port block alike
        block = re.search(r'#define H5R_PORT_BLOCK \\\n    "([^"]*)" \\\n    "([^"]*)\\n"', translate)
        joined = block.group(1) + block.group(2)
        self.assertEqual(port_block(joined), port_block(frag))
        self.assertEqual(port_block(frag), port_block(vert))
        members = re.findall(r"vec4 (\w+);", port_block(frag))
        header = (RENDER / "h5r_internal.h").read_text(encoding="utf-8")
        struct = re.search(r"typedef struct h5r_port_block \{ float ([^;]*); \} h5r_port_block;", header).group(1)
        self.assertEqual(len(members), len(struct.split(",")))
        self.assertEqual(members[-2:], ["port_ui_blur", "port_ui_rect"])
        # the variant constant: 22 for the game's pixel shaders, FF_UI_FILTER (36) for fixed function
        spec = (RENDER / "h5r_spec.h").read_text(encoding="utf-8")
        self.assertIn("X(22, H5R_UI_FILTER)", spec)
        self.assertIn("X(36, FF_UI_FILTER)", spec)
        self.assertIn("layout(constant_id = 22) const int H5R_UI_FILTER = 0;", translate)
        self.assertIn("v[36] = k->ui_filter;", (RENDER / "h5r_ff.c").read_text(encoding="utf-8"))
        # stage 0's 2D lookups only, in shaders with at most four of them; OpenGL ES with 0 keeps texture()
        self.assertIn("UI_FILTER_MAX_LOOKUPS = 4", translate)
        self.assertIn('"#if !defined(VULKAN) && H5R_UI_FILTER == 0\\n#define h5r_tex texture\\n#else\\n"', translate)
        self.assertEqual(frag.count("h5r_tex(ff_2d0, tc.xy)"), 2)
        self.assertNotRegex(frag, r"h5r_tex\(ff_2d[1-7]")
        self.assertIn("#define H5R_UI_FILTER FF_UI_FILTER\n#pragma h5r_ui_filter\n", frag)
        tool = (ROOT / "tools/build_shaderlib.py").read_text(encoding="utf-8")
        self.assertIn('.replace("#pragma h5r_ui_filter\\n", ui_filter)', tool)
        # the draw: the filter's mapping and the layers' per-quad port blocks in both backends
        draw = (RENDER / "h5r_draw.c").read_text(encoding="utf-8")
        self.assertIn("f == 0 ? H5R_UI_NEAREST : f == 2 ? H5R_UI_CUBIC : f == 3 ? H5R_UI_EASU : H5R_UI_OFF", draw)
        self.assertIn("h5r_port_block_part(draw, part, &port); upload_block(3, &port, sizeof port);",
                      (RENDER / "h5r_gles.c").read_text(encoding="utf-8"))
        vk = (RENDER / "h5r_vulkan.c").read_text(encoding="utf-8")
        self.assertIn("spec_add(m, 22, draw->ui_filter);", vk)
        self.assertIn("offs[3] = part_offs[part];", vk)

    def test_premultiplied_filter_only_for_ui_sprites_with_matching_blend(self):
        draw = (RENDER / "h5r_draw.c").read_text(encoding="utf-8")
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef struct { struct { int render_target; } img; } h5r_texture;
typedef struct { struct { uint32_t rs[256]; void *textures[16]; } st; } h5r_device;
static int ui;
static int d3d_gl_ui_quads_drawing(void) { return ui; }
/* ACTUAL */
int main(void) {
    h5r_device d; h5r_texture texture = {0}; memset(&d, 0, sizeof d);
    ui = 1; d.st.textures[0] = &texture;
    d.st.rs[27] = 1; d.st.rs[19] = 2; d.st.rs[20] = 6; d.st.rs[171] = 1;
    assert(ui_premultiplied(&d));
    ui = 0; assert(!ui_premultiplied(&d)); ui = 1;
    texture.img.render_target = 1; assert(!ui_premultiplied(&d)); texture.img.render_target = 0;
    d.st.textures[0] = 0; assert(!ui_premultiplied(&d)); d.st.textures[0] = &texture;
    static const uint32_t indices[] = {27, 19, 20, 171}, wrong[] = {0, 5, 2, 2};
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t saved = d.st.rs[indices[i]]; d.st.rs[indices[i]] = wrong[i];
        assert(!ui_premultiplied(&d)); d.st.rs[indices[i]] = saved;
    }
    return 0;
}
'''.replace('/* ACTUAL */', function(draw, 'static int ui_premultiplied('))
        compile_probe("native_ui_premultiplied", harness, {})
        body = function(draw, "void h5r_draw_primitive(")
        self.assertLess(body.index("h5r_xt_draw("), body.index("ui_premultiplied(d)"))
        self.assertLess(body.index("ui_premultiplied(d)"), body.index("h5r_ff_key_build("))
        self.assertIn("draw.ui_filter != H5R_UI_ZOOM", body)

    def test_memory_accounting(self):
        for name in ("h5r_gles.c", "h5r_vulkan.c"):
            text = (RENDER / name).read_text(encoding="utf-8")
            self.assertEqual(text.count("++h5r_mem.images"), 2 if name == "h5r_gles.c" else 1)
            self.assertIn("--h5r_mem.images", text)
            self.assertIn("++h5r_mem.buffers", text)
            self.assertIn("--h5r_mem.buffers", text)
            self.assertIn("static void buffers_trim(void)", text)
            self.assertIn("if (h5r_keep_memory) return;", function(text, "static void buffers_trim("))
            self.assertIn("buffers_trim();", text)
        # draws streamed through the rings fit a chunk (a larger one went the buffer path, not lost)
        draw = (RENDER / "h5r_draw.c").read_text(encoding="utf-8")
        self.assertIn("return vertex_bytes + index_bytes + H5R_STREAM_SLACK <= H5R_STREAM_CHUNK;", draw)
        self.assertNotIn("STREAM_MAX_BYTES", draw)

    def test_surface_lifecycle_is_android_14(self):
        java = (ROOT / "android/app/src/org/homm5/port/GameActivity.java").read_text(encoding="utf-8")
        self.assertIn("if (dxvkSurface() && Build.VERSION.SDK_INT >= 34)\n            surface.setSurfaceLifecycle(", java)

    def test_msaa_paths(self):
        gles = (RENDER / "h5r_gles.c").read_text(encoding="utf-8")
        self.assertIn("h5q_fb_tex_ms(G.fb_tex_ms, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, target, color, 0, samples);", gles)
        self.assertIn("h5q_rb_ms(G.rb_ms, GL_RENDERBUFFER, t->samples,", gles)
        # reads and blits use the resolved texture, attached plainly
        blit = function(gles, "static int gl_blit(")
        self.assertIn("plain_fbo(src, &w, &h)", blit)
        self.assertIn("if (s->depth && (s->samples || t->samples)) return 0;", blit)
        vk = (RENDER / "h5r_vulkan.c").read_text(encoding="utf-8")
        self.assertIn("sp.pResolveAttachments = resolve ? &rref : NULL;", function(vk, "static VkResult render_pass_create("))
        begin = function(vk, "static void pass_begin(")
        self.assertIn("k.cinit = t->color->ms_layout;", begin)
        self.assertIn("ms ? t->color->att[0] : VK_NULL_HANDLE", begin)
        self.assertIn("ms.rasterizationSamples = k->samples > 1", function(vk, "static VkPipeline pipeline_get("))
        self.assertIn("if (t->samples > 1 && t->ms_image) t->ms_stale = 1;", function(vk, "static int vk_blit("))
        # the depth pass: sampled depth where blits cannot copy it, sample 0 of a multisampled one
        self.assertIn("ci.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;", function(vk, "static int tex_init("))
        self.assertIn("vks_depth_copy,", vk)
        self.assertIn("return vk_depth_copy(d, src, sr, dst, dr);", function(vk, "static int vks_depth_copy("))
        device = (RENDER / "h5r_device.c").read_text(encoding="utf-8")
        make = function(device, "static void make_backbuffer(")
        self.assertEqual(make.count("D3DPOOL_DEFAULT, samples)"), 2)

    def test_builtin_order(self):
        tool = (ROOT / "tools/build_shaderlib.py").read_text(encoding="utf-8")
        names = re.findall(r'"(\w+)"', tool[tool.index("BUILTINS = ("):tool.index(")", tool.index("BUILTINS = ("))])
        header = (RENDER / "h5r_shaderlib.h").read_text(encoding="utf-8")
        enum = header[header.index("enum { H5R_BUILTIN_FF_VS"):header.index("H5R_BUILTIN_COUNT")]
        members = re.findall(r"H5R_BUILTIN_(\w+)", enum)
        expected = [n.upper().replace("_VERT", "_VS").replace("_FRAG", "_PS") for n in names]
        self.assertEqual(members, expected)
        self.assertIn('"filter_copy.frag"', tool)
        self.assertIn('"depth_copy_ms.frag"', tool)
        self.assertIn("FsrEasuH", tool)


if __name__ == "__main__":
    unittest.main()
