"""Execute the production spatial shaders on GLES, including transparent UI edges."""
import ctypes as C
import json
import unittest
from test_d3d_lifecycle import function
from test_legacy_shaders import Angle
from test_static_tls import ROOT, compile_probe


class SpatialFiltersTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.out = ROOT / "build/tests/spatial_filters"
        cls.out.mkdir(parents=True, exist_ok=True)
        source = (ROOT / "android/host/d3d9_filter.c").read_text()
        harness = r'''
#include <assert.h>
#include "d3d9_filter.h"
typedef unsigned GLuint,GLenum;typedef int GLint;
#define GL_VERTEX_SHADER 1
#define GL_FRAGMENT_SHADER 2
#define GL_LINK_STATUS 3
#define void_log(...) ((void)0)
static GLuint filter_program[3];static int filter_failed[3],capture_kind;
static GLuint filter_shader(GLenum type,const char *const *parts,int count){
 char name[1024];snprintf(name,sizeof name,"%s/%d.%s",OUT,capture_kind,type==1?"vert":"frag");
 FILE *f=fopen(name,"wb");assert(f);for(int i=0;i<count;++i)fputs(parts[i],f);fclose(f);return type;
}
static GLuint glCreateProgram(void){return 10;}
static void glAttachShader(GLuint p,GLuint s){assert(p==10&&s);}
static void glLinkProgram(GLuint p){assert(p==10);}
static void glGetProgramiv(GLuint p,GLenum q,GLint *v){assert(p==10&&q==3);*v=1;}
static void glGetProgramInfoLog(GLuint p,int n,void *len,char *text){(void)p;(void)n;(void)len;*text=0;}
static void glDeleteProgram(GLuint p){assert(p==10);}
static void glDeleteShader(GLuint s){assert(s);}
/* ACTUAL_LINK */
/* NATIVE_UI */
int main(void){
 for(capture_kind=0;capture_kind<3;++capture_kind)assert(filter_link(capture_kind)&&!filter_failed[capture_kind]);
 const char *pixel="#version 310 es\nprecision highp float;uniform sampler2D image;layout(location=0)out vec4 color;void main(){color=texture(image,gl_FragCoord.xy/vec2(8.0));}";
 char *ui=d3d_ui_filter_source(pixel);assert(ui&&strstr(ui,"vpTexture(image,"));
 FILE *f=fopen(OUT "/ui.frag","wb");assert(f);fputs(ui,f);fclose(f);free(ui);
 const char *mojo="#version 310 es\n#define texture2D texture\n#define texture2DLod textureLod\n"
 "precision highp float;uniform sampler2D image;layout(location=0)out vec4 color;"
 "void main(){color=texture2D(image,gl_FragCoord.xy/vec2(8.0));}";
 ui=d3d_ui_filter_source(mojo);assert(ui&&strstr(ui,"color=vpTexture(image,"));
 assert(strstr(ui,"#define texture2DLod textureLod"));
 f=fopen(OUT "/ui-mojo.frag","wb");assert(f);fputs(ui,f);fclose(f);free(ui);
 f=fopen(OUT "/native-ui.frag","wb");assert(f);
 fputs("#version 310 es\nprecision highp float;uniform int vpUiFilter;\n"
       "#define VULKAN 1\n#define H5R_UI_FILTER vpUiFilter\n"
       "uniform highp vec4 port_ui_blur,port_ui_rect;\n",f);
 fputs(h5r_ui_filter_glsl(),f);
 fputs("uniform sampler2D image;layout(location=0)out vec4 color;"
       "void main(){color=h5r_tex(image,gl_FragCoord.xy/vec2(8.0));}",f);
 fclose(f);return 0;
}
'''.replace('/* ACTUAL_LINK */', function(source, 'static GLuint filter_link('))
        harness = harness.replace('/* NATIVE_UI */', function(
            (ROOT / "android/render/h5r_translate.c").read_text(), 'const char *h5r_ui_filter_glsl('))
        harness = '#define OUT ' + json.dumps(cls.out.as_posix()) + '\n' + harness
        compile_probe("spatial_filter_sources", harness, {name: (ROOT / "android/host" / name).read_text()
                                                          for name in ("d3d9_filter.h", "fsr1.h")})

    def render(self, angle, fragment, pixels, ui=-1, wrap=0x812F):
        gl = angle.gl
        vs = angle.compile((self.out / "0.vert").read_bytes(), 0x8B31)
        ps = angle.compile(fragment)
        program = gl.glCreateProgram()
        gl.glAttachShader(program, vs); gl.glAttachShader(program, ps); gl.glLinkProgram(program)
        status = C.c_int(); gl.glGetProgramiv(program, 0x8B82, C.byref(status))
        self.assertTrue(status.value)
        gl.glUseProgram(program)
        angle.api(gl, "glUniform2f", None, C.c_int, C.c_float, C.c_float)
        angle.api(gl, "glUniform1f", None, C.c_int, C.c_float)
        angle.api(gl, "glDeleteTextures", None, C.c_int, C.POINTER(C.c_uint))
        gl.glUniform1i(gl.glGetUniformLocation(program, b"image"), 0)
        gl.glUniform1i(gl.glGetUniformLocation(program, b"vpUiFilter"), ui)
        gl.glUniform2f(gl.glGetUniformLocation(program, b"target"), 8, 8)
        gl.glUniform1f(gl.glGetUniformLocation(program, b"sharp"), 0.5)
        tex = C.c_uint(); gl.glGenTextures(1, C.byref(tex)); gl.glActiveTexture(0x84C0); gl.glBindTexture(0x0DE1, tex)
        for parameter in (0x2800, 0x2801): gl.glTexParameteri(0x0DE1, parameter, 0x2601)
        for parameter in (0x2802, 0x2803): gl.glTexParameteri(0x0DE1, parameter, wrap)
        data = (C.c_ubyte * 16)(*pixels)
        gl.glTexImage2D(0x0DE1, 0, 0x8058, 2, 2, 0, 0x1908, 0x1401, data)
        gl.glViewport(0, 0, 8, 8); gl.glDrawArrays(5, 0, 4)
        output = (C.c_ubyte * 256)(); gl.glReadPixels(0, 0, 8, 8, 0x1908, 0x1401, output)
        self.assertEqual(gl.glGetError(), 0)
        gl.glDeleteProgram(program); gl.glDeleteShader(vs); gl.glDeleteShader(ps); gl.glDeleteTextures(1, C.byref(tex))
        return [tuple(output[i:i + 4]) for i in range(0, 256, 4)]

    def test_scene_kernels_keep_flat_color_even_when_backbuffer_alpha_is_zero(self):
        angle = Angle()
        for kind in range(3):
            with self.subTest(kind=kind):
                pixels = self.render(angle, (self.out / f"{kind}.frag").read_bytes(), [64, 128, 192, 0] * 4)
                self.assertTrue(all(all(abs(a - b) <= 1 for a, b in zip(p, (64, 128, 192, 255))) for p in pixels))

    def test_sgsr_reconstructs_edges_and_preserves_flat_color(self):
        import sys
        sys.path.insert(0, str(ROOT / "tools"))
        from build_shaderlib import filter_sources
        angle = Angle()
        prefix = b"#version 310 es\n"
        shader = prefix + filter_sources()["filter_sgsr.frag"][1].encode()
        flat = self.render(angle, shader, [64, 128, 192, 0] * 4)
        self.assertEqual(set(flat), {(64, 128, 192, 255)})
        pixels = [60, 60, 60, 0] * 3 + [192, 192, 192, 0]
        bilinear = self.render(angle, prefix + b"precision highp float; uniform highp sampler2D image;"
                               b"uniform vec2 target; out vec4 color;"
                               b"void main(){color=vec4(texture(image,gl_FragCoord.xy/target).rgb,1);}", pixels)
        enhanced = self.render(angle, shader, pixels)
        self.assertNotEqual(bilinear, enhanced)
        for base, result in zip(bilinear, enhanced):
            self.assertLessEqual(abs(base[0] - result[0]), 24)
            self.assertEqual(result, (result[0], result[0], result[0], 255))

    def test_ui_filters_preserve_alpha_without_blue_halos(self):
        angle = Angle()
        shader = (self.out / "ui.frag").read_bytes()
        for mode in (2, 3):
            with self.subTest(mode=mode):
                flat = self.render(angle, shader, [64, 128, 192, 128] * 4, mode)
                self.assertTrue(all(all(abs(a - b) <= 1 for a, b in zip(p, (64, 128, 192, 128))) for p in flat))
                edges = self.render(angle, shader, [255, 0, 0, 255, 0, 0, 255, 0] * 2, mode)
                self.assertTrue(any(0 < p[3] < 255 for p in edges))
                self.assertTrue(all(p[1] <= 1 and p[2] <= 1 for p in edges if p[3] > 5))


    def test_game_texture2d_alias_uses_each_ui_filter(self):
        angle = Angle()
        pixels = [255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255]
        fragment = (self.out / "ui-mojo.frag").read_bytes()
        images = [self.render(angle, fragment, pixels, mode) for mode in range(4)]
        for left in range(4):
            for right in range(left + 1, 4):
                self.assertNotEqual(images[left], images[right], (left, right))

    def composite_one_inv_src_alpha(self, src, dst):
        # D3DBLEND_ONE, D3DBLEND_INVSRCALPHA, D3DBLENDOP_ADD.
        coverage = src[3] / 255.0
        keep = 1.0 - coverage
        return tuple(min(255, int(round(src[i] + dst[i] * keep))) for i in range(3)) + (
            min(255, int(round(src[3] + dst[3] * keep))),)

    def render_blended(self, angle, fragment, pixels, background, ui):
        gl = angle.gl
        angle.api(gl, "glEnable", None, C.c_uint)
        angle.api(gl, "glDisable", None, C.c_uint)
        angle.api(gl, "glBlendFunc", None, C.c_uint, C.c_uint)
        angle.api(gl, "glClearColor", None, C.c_float, C.c_float, C.c_float, C.c_float)
        angle.api(gl, "glClear", None, C.c_uint)
        gl.glEnable(0x0BE2)  # GL_BLEND
        gl.glBlendFunc(1, 0x0303)  # GL_ONE, GL_ONE_MINUS_SRC_ALPHA
        try:
            gl.glClearColor(*(C.c_float(channel / 255.0) for channel in background))
            gl.glClear(0x4000)
            return self.render(angle, fragment, pixels, ui)
        finally:
            gl.glDisable(0x0BE2)
            gl.glBlendFunc(1, 0)
            gl.glClearColor(0, 0, 0, 0)

    def test_native_premultiplied_ui_keeps_emission_and_transparent_black(self):
        # ONE/INVSRCALPHA stores premultiplied colour and may also store emission (rgb with a low
        # or zero alpha). Filtering must return that RGBA. Transparent black is the non-emissive edge.
        angle = Angle()
        fragment = (self.out / "native-ui.frag").read_bytes()
        background = (16, 32, 48, 255)
        emissions = ((180, 24, 200, 0), (200, 100, 50, 0), (240, 40, 10, 32))
        for mode in range(4):
            with self.subTest(mode=mode):
                flat = self.render(angle, fragment, [32, 64, 96, 128] * 4, mode | 8)
                self.assertTrue(all(all(abs(a - b) <= 1 for a, b in zip(p, (32, 64, 96, 128))) for p in flat))
                black = self.render(angle, fragment, [0, 0, 0, 0] * 4, mode | 8)
                self.assertTrue(all(p == (0, 0, 0, 0) for p in black))
                edges = self.render(angle, fragment, [32, 64, 96, 128, 0, 0, 0, 0] * 2, mode | 8)
                # Transparent black has no emissive RGB to bleed. Cubic lobes may overshoot a little.
                self.assertTrue(all(max(p) <= 160 for p in edges), max(edges))
                self.assertTrue(all(max(p[:3]) <= p[3] + 1 for p in edges))
                self.assertTrue(any(p[3] > 100 for p in edges) and any(p[3] < 40 for p in edges))
                for rgba in emissions:
                    sampled = self.render(angle, fragment, list(rgba) * 4, mode | 8)
                    self.assertTrue(all(all(abs(a - b) <= 1 for a, b in zip(p, rgba)) for p in sampled), (mode, rgba, sampled[0]))
                    highlight = self.render_blended(angle, fragment, list(rgba) * 4, background, mode | 8)
                    expected = self.composite_one_inv_src_alpha(rgba, background)
                    self.assertNotEqual(expected[:3], background[:3])
                    self.assertTrue(all(all(abs(a - b) <= 1 for a, b in zip(p, expected)) for p in highlight),
                                    (mode, rgba, highlight[0], expected))
        # The scene and straight-alpha UI still keep RGB independent of alpha.
        flat = self.render(angle, fragment, [64, 128, 192, 0] * 4, 0)
        self.assertTrue(all(p == (64, 128, 192, 0) for p in flat))
        for mode in (2, 3):
            flat = self.render(angle, fragment, [64, 128, 192, 128] * 4, mode)
            self.assertTrue(all(all(abs(a - b) <= 1 for a, b in zip(p, (64, 128, 192, 128))) for p in flat))

    def test_native_ui_varied_emission_has_no_holes_when_sampled_or_blended(self):
        # Flat inputs take EASU's early return and miss its main kernel's RGB/alpha clamp.
        angle = Angle()
        fragment = (self.out / "native-ui.frag").read_bytes()
        colors = ((180, 24, 200), (90, 12, 100), (120, 16, 140), (40, 8, 50))
        background = (16, 32, 48, 255)
        for alpha in (0, 16):
            pixels = [channel for rgb in colors for channel in (*rgb, alpha)]
            for mode in range(4):
                with self.subTest(alpha=alpha, mode=mode):
                    sampled = self.render(angle, fragment, pixels, mode | 8)
                    self.assertTrue(all(p[0] >= 24 and p[2] >= 32 for p in sampled), sampled)
                    self.assertTrue(all(abs(p[3] - alpha) <= 1 for p in sampled))
                    blended = self.render_blended(angle, fragment, pixels, background, mode | 8)
                    self.assertTrue(all(p[0] >= background[0] + 20 and p[2] >= background[2] + 28
                                        for p in blended), blended)
                    for src, actual in zip(sampled, blended):
                        expected = self.composite_one_inv_src_alpha(src, background)
                        self.assertTrue(all(abs(a - b) <= 2 for a, b in zip(actual, expected)),
                                        (src, actual, expected))

    def test_native_ui_kernels_do_not_wrap_the_opposite_sprite_edge(self):
        angle = Angle()
        fragment = (self.out / "native-ui.frag").read_bytes()
        pixels = [255, 0, 0, 255, 0, 0, 0, 0] * 2
        for mode in (2, 3):
            with self.subTest(mode=mode):
                clamped = self.render(angle, fragment, pixels, mode | 8)
                repeated = self.render(angle, fragment, pixels, mode | 8, wrap=0x2901)
                self.assertEqual(clamped, repeated)

    def test_legacy_editions_filter_the_texture2d_alias_too(self):
        # 1.6/2.1 compile the shared header with HOMM5_LEGACY_UI (their edition.h): the alias
        # MojoShader's GLES 3 profile leaves in main must reach vpTexture there as in ToE.
        harness = r'''
#define HOMM5_LEGACY_UI 1
#include <assert.h>
#include "d3d9_filter.h"
int main(void){
 const char *mojo="#version 310 es\n#define texture2D texture\n#define texture2DLod textureLod\n"
 "precision highp float;uniform sampler2D image;layout(location=0)out vec4 color;"
 "void main(){color=texture2D(image,gl_FragCoord.xy/vec2(8.0))+texture(image,vec2(0.5));}";
 char *ui=d3d_ui_filter_source(mojo);assert(ui);
 const char *body=strstr(ui,"void main(");assert(body);
 assert(strstr(body,"color=vpTexture(image,gl_FragCoord.xy/vec2(8.0))+vpTexture(image,vec2(0.5))"));
 assert(!strstr(body,"texture2D(")&&strstr(ui,"#define texture2DLod textureLod"));
 free(ui);return 0;
}
'''
        compile_probe("spatial_filter_legacy_alias", harness, {name: (ROOT / "android/host" / name).read_text()
                                                               for name in ("d3d9_filter.h", "fsr1.h")})


if __name__ == "__main__":
    unittest.main()
