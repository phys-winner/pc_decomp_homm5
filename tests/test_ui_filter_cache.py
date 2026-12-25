"""The interface's kept filtered texels (android/render/h5r_ui_cache.c) against the direct filters, as pictures.

The production source runs over a small backend with the library's own GLSL in an OpenGL ES context of this PC: 26 frames of a
scripted interface (stable, moving, fading, mirrored, cut-out, premultiplied, minified and changing quads) are drawn through the
cache and directly. MUTANTS: each edit of the source must make a scenario fail."""
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import unittest
from pathlib import Path

import numpy as np

from test_static_tls import ROOT

sys.path.insert(0, str(ROOT / "tools"))
SOURCE = ROOT / "android/render/h5r_ui_cache.c"
LIBRARY = ROOT / "build/shaderlib/pass1.json"
OUT = ROOT / "build/tests/ui_filter_cache"

STUB = r'''
#ifndef H5R_INTERNAL_H
#define H5R_INTERNAL_H
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#define H5R_LOG(...) void_log("[h5r] " __VA_ARGS__)
void void_log(const char *format, ...);
extern uint8_t arena[];
#define GPTR(va) (arena + (va))
typedef struct { int refs; } void_com_object;
void void_com_release(void_com_object *o);
void *void_com_host(uint32_t guest);
extern int void_verbose;
extern struct stub_limits { uint32_t max_texture; } d3d_gl_limits;
enum { D3DRTYPE_TEXTURE = 3, D3DPOOL_DEFAULT = 0, D3DUSAGE_RENDERTARGET = 1 };
enum { H5R_STREAM_CHUNK = 2u << 20, H5R_STREAM_SLACK = 64u };
typedef struct { uint16_t stream, offset; uint8_t type, usage, usage_index, method; } d3d_vertex_element;
typedef struct {
    uint32_t rs[256], ss[20][14]; float vs_f[256][4]; uint32_t viewport[4]; float viewport_z[2]; uint32_t scissor[4];
    void *textures[20], *streams[16]; uint32_t stream_offset[16], stream_stride[16], stream_freq[16];
    void *indices, *decl; uint32_t fvf; void *vs, *ps;
} d3d_state;
typedef struct { uint32_t width, height, levels; int render_target, depth_stencil, autogen; void *backend; } h5r_image;
typedef struct h5r_device h5r_device;
typedef struct h5r_texture {
    void_com_object com; uint32_t rtype, width, height, levels, lod; h5r_image img, xt_img; int has_gpu; uint64_t content; int dead;
} h5r_texture;
typedef struct { void_com_object com; uint32_t width, height; h5r_texture *container; } h5r_surface;
typedef struct { void_com_object com; uint32_t shadow, size, format; } h5r_buffer;
typedef struct { void_com_object com; int count; d3d_vertex_element el[8]; } h5r_decl;
typedef struct {
    uint64_t hash; uint32_t variant_types; uint8_t pixel, major, minor, shadow_pcf; uint16_t samplers; uint32_t sampler_types; uint8_t texbem_count;
} h5r_lib_shader;
typedef struct { const h5r_lib_shader *shaders; uint32_t shader_count; } h5r_lib;
extern h5r_lib h5r_shader_library;
typedef struct {
    uint32_t primitive; int indexed; uint32_t start, count; int32_t base_vertex; uint32_t min_index, num_vertices; int range_valid;
    const h5r_lib_shader *vs, *ps; int alpha_func; float alpha_ref;
    const void *up_vertices, *up_indices; uint32_t up_stride, up_vertex_bytes, up_index_bytes; int up_index32; int ui_filter, parts;
} h5r_draw;
typedef struct { void (*draw)(h5r_device *d, const h5r_draw *draw); } h5r_backend;
struct h5r_device {
    h5r_surface *backbuffer, *rt[4], *ds; d3d_state st; uint64_t constant_generation[2]; uint32_t frame; const h5r_backend *be;
    h5r_image ui_img; int ui_active; uint32_t frame_draws, frame_prims, backend_draws; uint64_t upload_bytes, upload_direct_up;
};
h5r_texture *h5r_texture_new(h5r_device *d, uint32_t rtype, uint32_t w, uint32_t h, uint32_t depth, uint32_t levels, uint32_t usage,
    uint32_t format, uint32_t pool);
uint32_t h5r_texture_wrap(h5r_texture *t);
uint32_t h5r_texture_surface(h5r_texture *t, uint32_t face, uint32_t level);
uint32_t h5r_decl_create(h5r_device *d, uint32_t elements, uint32_t fvf);
void h5r_scale_rect(const h5r_device *d, const uint32_t in[4], uint32_t out[4]);
const uint32_t *h5r_stage_states(h5r_device *d, uint32_t stage, uint32_t scratch[14]);
void h5r_ui_cache_written(h5r_texture *t);
void h5r_ui_cache_forget(const h5r_texture *t);
int h5r_ui_cache_draw(h5r_device *d, const h5r_draw *draw);
void h5r_ui_cache_frame(h5r_device *d);
void h5r_ui_cache_release(h5r_device *d);
extern uint32_t h5r_ui_grid;
int void_port_filter(int ui);
#endif
'''
MODE = r'''
extern int stub_original;
typedef int void_native_mode_cache;
#define VOID_NATIVE_MODE_CACHE_INIT 0
static inline int void_native_mode_get(void_native_mode_cache *c, const char *file, const char *format)
{ (void)c; (void)format; return !strcmp(file, "ui-filter-original") && stub_original; }
'''

# (name, text of the source, its replacement, scenarios of which one must fail)
MUTANTS = [
    ("texture content not in the key", [".content = t->content,", "t->content != e->key.content"], [".content = 1,", "0"], (3,)),
    ("size not in the key", "key.size[a] = (int32_t)((k->hi[a] - k->lo[a]) * h5r_ui_grid);", "key.size[a] = 64 * h5r_ui_grid;", (3,)),
    ("uv not in the key", "memcpy(key.uv, k->uv, sizeof key.uv);", "key.uv[0] = 0;", (3,)),
    ("phase dropped", "key.phase[a] = (uint16_t)((k->lo[a] - k->origin[a]) * h5r_ui_grid);", "key.phase[a] = 0;", (13,)),
    ("half pixel dropped in the fill", "p[a][0] = (float)(at[a] + lo - 0.5);", "p[a][0] = (float)(at[a] + lo);", (3,)),
    ("no border", "double lo = -1.0, hi = ceil(phase + size) + 1.0;", "double lo = 1.0, hi = ceil(phase + size) - 1.0;", (3,)),
    ("premultiplied bit lost", "draw.ui_filter = first.filter;", "draw.ui_filter = first.filter & 7;", (3,)),
    ("wrong cell column", "- k->origin[0] + e->x);", "- k->origin[0] + e->x + 1);", (3,)),
    ("read before it is filled", "e->kept = 1;", "e->kept = 2;", (3,)),
    ("direct runs lost", "run_draw(d, draw, &s, quads, entries, from, to, kept);", "!kept || run_draw(d, draw, &s, quads, entries, from, to, kept);", (3,)),
    ("uv scale not restored", "        d->st.vs_f[16][0] = scale[0];\n", "", (3,)),
    ("state not restored", "    memcpy(&d->st, &saved, sizeof saved);\n", "", (3,)),
    ("runs without a limit", "least && hits && runs > UC_RUNS; least", "0; least", (13,)),
    ("cut-outs kept", "if (draw->alpha_func && draw->alpha_ref > 1.0f) return direct(\"a cut-out\");", "", (3, 13)),
    ("sampler states ignored", "if (straight_cubic && !(sampler = sampler_index(h5r_stage_states(d, 0, scratch)))) return 0;", "", (2,)),
    ("texel borders ignored", "if (fabs(at - floor(at + 0.5)) <= near) return 0;", ";", (13,)),
    ("mip levels ignored", "t->levels > 1 && fabs(step) > 1.0", "0", (12, 2)),
    ("mirrored quad unturned", "q->uv[a] = edge[a][turned]; q->uv[2 + a] = edge[a][!turned];",
     "q->uv[a] = edge[a][0] < edge[a][1] ? edge[a][0] : edge[a][1]; q->uv[2 + a] = edge[a][0] < edge[a][1] ? edge[a][1] : edge[a][0];", (3,)),
]


def picture():
    """A synthetic screen: gradients, flat fields, one-texel lines, lettering-like noise."""
    path = os.environ.get("HOMM5_UI_PICTURE")
    if path:
        from PIL import Image
        return np.asarray(Image.open(path).convert("RGBA"))
    rng = np.random.default_rng(7)
    h, w = 512, 1024
    y, x = np.mgrid[:h, :w]
    p = np.stack([x * 255 // w, y * 255 // h, (x + y) % 256, np.full((h, w), 255)], -1).astype(np.uint8)
    p[(x // 32 + y // 32) % 3 == 0] = (70, 40, 20, 255)
    p[(x % 23 == 0) | (y % 31 == 0)] = (240, 220, 130, 255)
    noise = (x // 128 + y // 128) % 4 == 1
    p[noise] = rng.integers(0, 256, (int(noise.sum()), 4), np.uint8)
    letters = rng.random((h // 2, w // 2)).repeat(2, 0).repeat(2, 1) < .3
    p[letters & (y % 100 < 14)] = (255, 255, 255, 255)
    return p


def counting_text(text):
    """The pixel shader writing how many texels it loaded instead of its colour."""
    head = ("int h5c_n=0;\nvec4 h5c_fetch(highp sampler2D s,ivec2 p,int l){++h5c_n;return texelFetch(s,p,l);}\n"
            "vec4 h5c_grad(highp sampler2D s,highp vec2 p,highp vec2 a,highp vec2 b){++h5c_n;return textureGrad(s,p,a,b);}\n"
            "vec4 h5c_tex(highp sampler2D s,highp vec2 p){++h5c_n;return texture(s,p);}\n")
    at = text.index("void h5r_epilogue()")
    body = text[at:].replace("texelFetch(image", "h5c_fetch(image").replace("textureGrad(image", "h5c_grad(image")
    body = body.replace("if(mode==1)return texture(image", "if(mode==1)return h5c_tex(image")
    body, n = re.subn(r"h5r_epilogue\(\);\s*}", "ps_oC0 = vec4(float(h5c_n) / 255.0);\n}", body)
    assert n == 1
    return text[:at] + head + body


def shaders(out):
    entries = {Path(s["path"].replace("\\", "/")).stem: s["glsl"] for s in json.loads(LIBRARY.read_text(encoding="utf8")) if "glsl" in s}
    (out / "vertex.glsl").write_text(entries["00F4BBC0"], encoding="utf8", newline="\n")
    for name, key in (("color", "00F61EE0"), ("texture", "00F61940")):
        (out / f"{name}.glsl").write_text(entries[key], encoding="utf8", newline="\n")
        (out / f"{name}-count.glsl").write_text(counting_text(entries[key]), encoding="utf8", newline="\n")
    p = picture()
    (out / "picture.rgba").write_bytes(struct.pack("<2I", p.shape[1], p.shape[0]) + p.tobytes())


def windows_paths():
    """INCLUDE and LIB of the newest Visual Studio and Windows SDK (as test_static_tls.compile_probe)."""
    vswhere = r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe"
    install = subprocess.check_output([vswhere, "-latest", "-products", "*", "-property", "installationPath"], text=True,
                                      creationflags=subprocess.CREATE_NO_WINDOW).strip()
    msvc = sorted((Path(install) / "VC/Tools/MSVC").iterdir())[-1]
    sdk = Path(r"C:\Program Files (x86)\Windows Kits\10")
    version = sorted((sdk / "Lib").iterdir())[-1].name
    kits = [sdk / f"Include/{version}/{part}" for part in ("ucrt", "shared", "um")]
    libs = [msvc / "lib/x64", sdk / f"Lib/{version}/ucrt/x64", sdk / f"Lib/{version}/um/x64"]
    linker = msvc / "bin/Hostx64/x64/link.exe"
    return linker, dict(os.environ, INCLUDE=";".join(map(str, [msvc / "include", *kits])), LIB=";".join(map(str, libs)))


def build(out, source):
    import build_android
    clang = Path(build_android.CLANG)
    out.mkdir(parents=True, exist_ok=True)
    gl = out / "gl"
    for name in ("GLES3/gl31.h", "GLES3/gl3platform.h", "KHR/khrplatform.h"):
        (gl / name).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(clang.parents[1] / "sysroot/usr/include" / name, gl / name)
    (out / "h5r_internal.h").write_text(STUB, encoding="utf8")
    (out / "native_mode.h").write_text(MODE, encoding="utf8")
    shutil.copyfile(ROOT / "android/render/h5r_spec.h", out / "h5r_spec.h")
    (out / "h5r_ui_cache.c").write_text(source.replace('"../host/native_mode.h"', '"native_mode.h"'), encoding="utf8")
    shutil.copyfile(ROOT / "tests/fixtures/ui_filter_cache_probe.c", out / "probe.c")
    exe = out / "probe.exe"
    linker, env = windows_paths()
    objects = [out / "probe.obj", out / "h5r_ui_cache.obj"]
    commands = [[str(clang), "--target=x86_64-pc-windows-msvc", "-std=gnu11", "-O1", "-Wall", "-Wno-unused-function",
                 "-Wno-deprecated-declarations", "-D_CRT_SECURE_NO_WARNINGS", "-I" + str(out), "-I" + str(gl), "-c",
                 str(o.with_suffix(".c")), "-o", str(o)] for o in objects]
    commands.append([str(linker), "/nologo", "/OUT:" + str(exe), *map(str, objects), "opengl32.lib", "gdi32.lib", "user32.lib",
                     "libcmt.lib", "oldnames.lib"])
    for command in commands:
        done = subprocess.run(command, capture_output=True, text=True, env=env, creationflags=subprocess.CREATE_NO_WINDOW)
        assert done.returncode == 0, (done.stdout + done.stderr)[-4000:]
    return exe


def run(exe, data, scenario, counting=False, image=None):
    suffix = "-count" if counting else ""
    command = [str(exe), str(data / "vertex.glsl"), str(data / f"color{suffix}.glsl"), str(data / f"texture{suffix}.glsl"),
               str(data / "picture.rgba"), str(scenario), str(int(counting))] + ([str(image)] if image else [])
    done = subprocess.run(command, capture_output=True, text=True, timeout=120, creationflags=subprocess.CREATE_NO_WINDOW)
    if done.returncode == 77:
        raise unittest.SkipTest("no OpenGL ES context on this PC")
    if done.returncode:
        return {"failed": done.returncode, "text": done.stdout + done.stderr[-1500:]}
    return json.loads(done.stdout.strip().splitlines()[-1])


def good(result):
    """At most 1/255 a channel, but for a few values of a million where the blend unit rounds once more: 2/255, 3/255 where
    quads lie over each other. A batch is split into at most 16 draws."""
    return ("failed" not in result and result["worst"] <= (2 if result["apart"] else 3) and
            result["over_one"] <= result["compared"] // 300000 and not result["dead"] and result["max_runs"] <= 16)


@unittest.skipUnless(os.name == "nt" and LIBRARY.is_file(), "needs the shader library's build and Windows")
class UiFilterCacheTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        OUT.mkdir(parents=True, exist_ok=True)
        shaders(OUT)
        cls.source = SOURCE.read_text(encoding="utf8").replace("\r\n", "\n")
        cls.exe = build(OUT / "production", cls.source)

    def test_pictures(self):
        for scenario in (2, 3, 5, 12, 13, 15, 22, 23, 25, 32, 33, 35):
            with self.subTest(scenario=scenario):
                result = run(self.exe, OUT, scenario)
                print(scenario, result)
                self.assertTrue(good(result), result)
                self.assertGreater(result["fill_frames"], 2)
                self.assertTrue(1 < result["max_runs"] <= 16, result)

    def test_marker_keeps_every_draw_direct(self):
        result = run(self.exe, OUT, 103)
        self.assertEqual((result["worst"], result["differing"], result["atlas_draws"], result["fill_frames"]), (0, 0, 0, 0), result)

    def test_loads(self):
        for scenario in (2, 3, 5, 23):
            result = run(self.exe, OUT, scenario, counting=True)
            print(scenario, {k: v for k, v in result.items() if "fetches" in k or "steady" in k})
            self.assertLess(result["steady_kept"], result["steady_direct"] * 0.45, result)

    def test_mutants(self):
        from concurrent.futures import ThreadPoolExecutor

        def one(item):
            number, (name, old, new, scenarios) = item
            source = self.source
            for a, b in zip([old], [new]) if isinstance(old, str) else zip(old, new):
                self.assertEqual(source.count(a), 1, name)
                source = source.replace(a, b)
            exe = build(OUT / f"mutant-{number}", source)
            results = [run(exe, OUT, s) for s in scenarios]
            return name, scenarios, [good(r) for r in results], results

        survivors = []
        with ThreadPoolExecutor(3) as pool:
            for name, scenarios, passed, results in pool.map(one, enumerate(MUTANTS)):
                killed = not all(passed)
                print("mutant", name, "killed" if killed else "SURVIVED", [(r.get("worst"), r.get("over_one")) for r in results])
                if not killed:
                    survivors.append(name)
        self.assertEqual(survivors, [])


if __name__ == "__main__":
    unittest.main()
