"""Depth-bias contract for the production GLES and Vulkan raster paths.

Extracts apply_raster and vk_set_depth_bias from the renderer and drives them
across depth formats. The negative control only rewrites the D16 factors inside
those two functions. D24, slope, and no-depth behavior stay on the real bodies.
"""
import unittest

from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe

HARNESS = r'''
#include <stdio.h>
#include <string.h>
#include <stdint.h>
typedef unsigned GLenum, GLuint, GLbitfield;
typedef int GLint, GLsizei;
typedef unsigned char GLboolean;
typedef float GLfloat;
enum {
    GL_NEVER = 0x200, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS,
    GL_ZERO = 0, GL_ONE = 1, GL_SRC_COLOR = 0x300, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
    GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR, GL_SRC_ALPHA_SATURATE,
    GL_CONSTANT_COLOR = 0x8001, GL_ONE_MINUS_CONSTANT_COLOR,
    GL_FUNC_ADD = 0x8006, GL_MIN, GL_MAX, GL_FUNC_SUBTRACT = 0x800A, GL_FUNC_REVERSE_SUBTRACT,
    GL_FRONT = 0x404, GL_BACK = 0x405,
    GL_KEEP = 0x1E00, GL_REPLACE, GL_INCR, GL_DECR, GL_INVERT = 0x150A, GL_INCR_WRAP = 0x8507, GL_DECR_WRAP,
    GL_DEPTH_TEST = 0x0B71, GL_STENCIL_TEST = 0x0B90, GL_BLEND = 0x0BE2, GL_CULL_FACE = 0x0B44,
    GL_SCISSOR_TEST = 0x0C11, GL_POLYGON_OFFSET_FILL = 0x8037,
    GL_DEPTH_COMPONENT16 = 0x81A5, GL_DEPTH_COMPONENT24 = 0x81A6, GL_DEPTH_COMPONENT32F = 0x8CAC,
    GL_DEPTH24_STENCIL8 = 0x88F0
};
enum {
    VK_FORMAT_UNDEFINED = 0,
    VK_FORMAT_D16_UNORM = 124,
    VK_FORMAT_X8_D24_UNORM_PACK32 = 125,
    VK_FORMAT_D32_SFLOAT = 126,
    VK_FORMAT_D16_UNORM_S8_UINT = 128,
    VK_FORMAT_D24_UNORM_S8_UINT = 129,
    VK_FORMAT_D32_SFLOAT_S8_UINT = 130
};
typedef unsigned VkFormat;
typedef unsigned VkCommandBuffer;
typedef struct { uint32_t rs[256]; uint32_t viewport[4]; uint32_t scissor[4]; float viewport_z[2]; } d3d_state;
typedef struct h5r_device { d3d_state st; } h5r_device;
typedef struct gl_tex { unsigned internal; } gl_tex;
#include "raster_types.h"
static struct { gl_raster raster; int raster_valid; } G;
static struct { int dyn_valid; float cur_bias[2]; } V;
static int po_calls, po_enable, vk_calls, fails, checks;
static float po_factor, po_units, vk_constant, vk_slope;
static void check(int cond, const char *name) {
    ++checks;
    if (!cond) { fprintf(stderr, "FAIL %s\n", name); ++fails; }
}
static void glEnable(GLenum cap) { if (cap == GL_POLYGON_OFFSET_FILL) po_enable = 1; }
static void glDisable(GLenum cap) { if (cap == GL_POLYGON_OFFSET_FILL) po_enable = 0; }
static void glDepthFunc(GLenum v) { (void)v; }
static void glDepthMask(GLboolean v) { (void)v; }
static void glStencilFuncSeparate(GLenum a, GLenum b, GLint c, GLuint d) { (void)a;(void)b;(void)c;(void)d; }
static void glStencilOpSeparate(GLenum a, GLenum b, GLenum c, GLenum d) { (void)a;(void)b;(void)c;(void)d; }
static void glStencilMask(GLuint v) { (void)v; }
static void glBlendFuncSeparate(GLenum a, GLenum b, GLenum c, GLenum d) { (void)a;(void)b;(void)c;(void)d; }
static void glBlendEquationSeparate(GLenum a, GLenum b) { (void)a;(void)b; }
static void glBlendColor(float a, float b, float c, float d) { (void)a;(void)b;(void)c;(void)d; }
static void glColorMask(GLboolean a, GLboolean b, GLboolean c, GLboolean d) { (void)a;(void)b;(void)c;(void)d; }
static void glCullFace(GLenum v) { (void)v; }
static void glPolygonOffset(float factor, float units) { ++po_calls; po_factor = factor; po_units = units; }
static void glViewport(GLint a, GLint b, GLsizei c, GLsizei d) { (void)a;(void)b;(void)c;(void)d; }
static void glDepthRangef(float a, float b) { (void)a;(void)b; }
static void glScissor(GLint a, GLint b, GLsizei c, GLsizei d) { (void)a;(void)b;(void)c;(void)d; }
static void h5r_scale_rect(const h5r_device *d, const uint32_t in[4], uint32_t out[4]) { (void)d; memcpy(out, in, 16); }
static void vkCmdSetDepthBias(VkCommandBuffer cb, float constant, float clamp, float slope) {
    (void)cb; (void)clamp; ++vk_calls; vk_constant = constant; vk_slope = slope;
}
#include "raster_body.h"
#include "vk_bias.h"
static h5r_device dev;
static void set_bias(float bias, float slope) {
    memcpy(&dev.st.rs[195], &bias, 4);
    memcpy(&dev.st.rs[175], &slope, 4);
}
static void wipe(void) { memset(&G, 0, sizeof G); memset(&V, 0, sizeof V); po_enable = 0; }
static void gles_draw(int present, unsigned internal) {
    po_calls = 0;
    gl_tex depth; memset(&depth, 0, sizeof depth); depth.internal = internal;
    apply_raster(&dev, present ? &depth : NULL);
}
static void vk_draw_bias(unsigned fmt) {
    float bias, slope;
    memcpy(&bias, &dev.st.rs[195], 4);
    memcpy(&slope, &dev.st.rs[175], 4);
    vk_calls = 0;
    vk_set_depth_bias(1, fmt, bias, slope);
    /* vk_draw sets this after the bias command, for every draw. */
    V.dyn_valid = 1;
}
static int offset_is(float factor, float units) { return po_calls == 1 && po_factor == factor && po_units == units && po_enable == 1; }
static int vk_is(float constant, float slope) { return vk_calls == 1 && vk_constant == constant && vk_slope == slope; }
int main(void) {
    const float d16 = 65535.0f, d24 = 16777215.0f;
    wipe(); set_bias(1.0f, 2.0f);
    gles_draw(1, GL_DEPTH_COMPONENT24);
    check(offset_is(2.0f, d24), "D24 scale");
    gles_draw(1, GL_DEPTH_COMPONENT24);
    check(po_calls == 0, "D24 repeat quiet");
    gles_draw(1, GL_DEPTH24_STENCIL8);
    check(po_calls == 0 && po_enable == 1, "D24S8 same scale");
    gles_draw(1, GL_DEPTH_COMPONENT32F);
    check(po_calls == 0 && po_enable == 1, "D32F same approximation");
    set_bias(1.0f, 5.0f);
    gles_draw(1, GL_DEPTH_COMPONENT24);
    check(offset_is(5.0f, d24), "slope cache");
    gles_draw(1, GL_DEPTH_COMPONENT24);
    check(po_calls == 0, "slope repeat quiet");
    set_bias(2.0f, 5.0f);
    gles_draw(1, GL_DEPTH_COMPONENT24);
    check(offset_is(5.0f, d24 * 2.0f), "constant cache");
    set_bias(0.0f, 3.0f);
    gles_draw(1, GL_DEPTH_COMPONENT16);
    check(offset_is(3.0f, 0.0f), "slope only");
    gles_draw(1, GL_DEPTH_COMPONENT24);
    check(po_calls == 0, "slope only format quiet");
    set_bias(0.0f, 0.0f);
    gles_draw(1, GL_DEPTH_COMPONENT16);
    check(po_calls == 0 && po_enable == 0, "zero bias");
    wipe(); set_bias(1.0f, 2.0f);
    gles_draw(0, 0);
    check(po_calls == 0 && po_enable == 0, "no-depth");
    gles_draw(1, GL_DEPTH_COMPONENT24);
    check(offset_is(2.0f, d24), "depth after none");
    gles_draw(0, 0);
    check(po_calls == 0 && po_enable == 0, "no-depth after D24");
    set_bias(1.0f, 9.0f);
    gles_draw(0, 0);
    check(po_calls == 0 && po_enable == 0, "no-depth slope change");
    wipe(); set_bias(1.0f, 4.0f);
    gles_draw(1, GL_DEPTH_COMPONENT16);
    check(offset_is(4.0f, d16), "D16 scale");
    gles_draw(1, GL_DEPTH_COMPONENT16);
    check(po_calls == 0, "D16 repeat quiet");
    wipe(); set_bias(1.0f, 2.0f);
    gles_draw(1, GL_DEPTH_COMPONENT24);
    gles_draw(1, GL_DEPTH_COMPONENT16);
    check(offset_is(2.0f, d16), "D16/D24 switch");
    gles_draw(1, GL_DEPTH_COMPONENT24);
    check(offset_is(2.0f, d24), "D24/D16 switch");

    wipe(); set_bias(1.0f, 2.0f);
    vk_draw_bias(VK_FORMAT_UNDEFINED);
    check(vk_is(d24, 2.0f), "VK no-depth");
    vk_draw_bias(VK_FORMAT_D24_UNORM_S8_UINT);
    check(vk_calls == 0, "VK D24 after none");
    vk_draw_bias(VK_FORMAT_X8_D24_UNORM_PACK32);
    check(vk_calls == 0, "VK X8D24 same scale");
    vk_draw_bias(VK_FORMAT_D32_SFLOAT);
    check(vk_calls == 0, "VK D32 same approximation");
    vk_draw_bias(VK_FORMAT_D32_SFLOAT_S8_UINT);
    check(vk_calls == 0, "VK D32S8 same approximation");
    set_bias(1.0f, 5.0f);
    vk_draw_bias(VK_FORMAT_D24_UNORM_S8_UINT);
    check(vk_is(d24, 5.0f), "VK slope cache");
    vk_draw_bias(VK_FORMAT_D24_UNORM_S8_UINT);
    check(vk_calls == 0, "VK slope repeat quiet");
    set_bias(2.0f, 5.0f);
    vk_draw_bias(VK_FORMAT_D24_UNORM_S8_UINT);
    check(vk_is(d24 * 2.0f, 5.0f), "VK constant cache");
    vk_draw_bias(VK_FORMAT_UNDEFINED);
    check(vk_calls == 0, "VK no-depth after D24");
    set_bias(2.0f, 8.0f);
    vk_draw_bias(VK_FORMAT_UNDEFINED);
    check(vk_is(d24 * 2.0f, 8.0f), "VK no-depth slope change");
    wipe(); set_bias(1.0f, 4.0f);
    vk_draw_bias(VK_FORMAT_D16_UNORM);
    check(vk_is(d16, 4.0f), "VK D16 scale");
    vk_draw_bias(VK_FORMAT_D16_UNORM);
    check(vk_calls == 0, "VK D16 repeat quiet");
    vk_draw_bias(VK_FORMAT_D16_UNORM_S8_UINT);
    check(vk_calls == 0, "VK D16S8 same scale");
    wipe(); set_bias(1.0f, 4.0f);
    vk_draw_bias(VK_FORMAT_D16_UNORM_S8_UINT);
    check(vk_is(d16, 4.0f), "VK D16S8 scale");
    wipe(); set_bias(1.0f, 2.0f);
    vk_draw_bias(VK_FORMAT_D24_UNORM_S8_UINT);
    vk_draw_bias(VK_FORMAT_D16_UNORM);
    check(vk_is(d16, 2.0f), "VK D16/D24 switch");
    vk_draw_bias(VK_FORMAT_D24_UNORM_S8_UINT);
    check(vk_is(d24, 2.0f), "VK D24/D16 switch");
    if (fails) return 1;
    printf("PASS depth bias: %d checks, D16=65535 D24=16777215 cache follows format\n", checks);
    return 0;
}
'''


def extracted(gles, vk, regress):
    scale = function(gles, "static float gl_depth_bias_scale(")
    bias = function(vk, "static void vk_set_depth_bias(")
    if regress:
        scale = scale.replace("65535.0f", "16777215.0f", 1)
        bias = bias.replace("65535.0f", "16777215.0f", 1)
        if "65535.0f" in scale or "65535.0f" in bias:
            raise AssertionError("D16 factor was not rewritten")
    body = [function(gles, name) for name in (
        "static GLenum gl_blend(",
        "static GLenum gl_stencil_op(",
        "static GLenum gl_blend_op(",
        "static GLenum gl_cmp(",
    )]
    body.append(scale)
    body.append(function(gles, "static void apply_raster("))
    types = gles[gles.index("typedef struct gl_raster {"):gles.index("} gl_raster;") + len("} gl_raster;")]
    return types + "\n", "".join(body), bias


def run_contract(gles, vk, name, regress=False):
    types, body, bias = extracted(gles, vk, regress)
    compile_probe(name, HARNESS, {"raster_types.h": types, "raster_body.h": body, "vk_bias.h": bias})


class DepthBiasTest(unittest.TestCase):
    def test_production_d16_and_regressed_factors(self):
        gles = (ROOT / "android/render/h5r_gles.c").read_text(encoding="utf-8")
        vk = (ROOT / "android/render/h5r_vulkan.c").read_text(encoding="utf-8")
        self.assertIn("apply_raster(h5r_device *d, const gl_tex *depth)", gles)
        run_contract(gles, vk, "depth_bias")
        with self.assertRaises(AssertionError) as caught:
            run_contract(gles, vk, "depth_bias_regressed", regress=True)
        message = str(caught.exception)
        for label in (
            "FAIL D16 scale", "FAIL D16/D24 switch", "FAIL D24/D16 switch",
            "FAIL VK D16 scale", "FAIL VK D16S8 scale", "FAIL VK D16/D24 switch", "FAIL VK D24/D16 switch",
        ):
            self.assertIn(label, message)
        for label in ("FAIL D24 scale", "FAIL slope cache", "FAIL no-depth", "FAIL VK no-depth", "FAIL VK slope cache"):
            self.assertNotIn(label, message)


if __name__ == "__main__":
    unittest.main()
