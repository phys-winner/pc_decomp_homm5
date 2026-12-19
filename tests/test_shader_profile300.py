"""Regression checks for the restored literal GLSL 310 backend."""
import unittest
from test_static_tls import ROOT, compile_probe
from test_d3d_lifecycle import function

class Shader310Test(unittest.TestCase):
    def test_program_text_keeps_literal_bindings(self):
        production = function((ROOT / "android/render/h5r_draw.c").read_text(), "char *h5r_gles_program_text(")
        compile_probe("shader310-text", r'''
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "text.h"
int main(void) {
 const char *body="layout(std140, binding = 0) uniform Block {vec4 v;};";
 char *text=h5r_gles_program_text(body,"#define TEST 1\n");
 assert(text && !strncmp(text,"#version 310 es\n#define TEST 1\n",31));
 assert(strstr(text,body)); free(text); return 0;
}
''', {"text.h": production})

    def test_translator_retains_gather_and_literal_qualifiers(self):
        source=(ROOT / "android/render/h5r_translate.c").read_text()
        self.assertIn("vpShadowCoverage(highp sampler2D atlas, vec2 uv",source)
        self.assertIn("textureGather(atlas, uv, 3).wzxy",source)
        self.assertIn("vpShadowCoverage(ps_s1,",source)
        self.assertIn("vpShadowCoverage(ps_s0,",source)
        self.assertNotIn("h5r_profile_glsl",source)
        self.assertNotIn("vpShadowAddress",source)
        backend=(ROOT / "android/render/h5r_gles.c").read_text()
        self.assertNotIn("bind_program_300",backend)
        self.assertNotIn("glUniformBlockBinding",backend)
