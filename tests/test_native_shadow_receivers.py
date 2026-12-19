"""Render the embedded single-compare shadow receivers through the native translator."""
import re
import sys
import unittest
from unittest.mock import patch

import pefile

from test_legacy_shaders import Angle
from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe

sys.path.insert(0, str(ROOT / "tools"))
import build_shaderlib as shaderlib


class ShadowReceiversTest(unittest.TestCase):
    def test_atlas_log_uses_first_real_binding_and_camera_fit(self):
        body = function((ROOT / "android/render/h5r_draw.c").read_text(), "static void log_shadow_atlas(")
        compile_probe("shadow_atlas_log", r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef struct { int shadow_pcf; const char *name; } h5r_lib_shader;
typedef struct { int has_gpu, shadow_logged, format; struct { unsigned render_target, width, height, levels; } img; } h5r_texture;
typedef struct { struct { h5r_texture *textures[2]; } st; } h5r_device;
static uint32_t states[2][14];
static char line[256];
static int lines, fit = 1;
#define H5R_LOG(...) do { ++lines; snprintf(line, sizeof line, __VA_ARGS__); } while (0)
static int void_shadow_fit_span(float span[2]) { span[0] = 64; span[1] = 32; return fit; }
static const uint32_t *h5r_stage_states(h5r_device *d, unsigned stage, uint32_t scratch[14]) {
    (void)d; (void)scratch; return states[stage];
}
#include "log.h"
int main(void) {
    h5r_texture atlas = {1, 0, 21, {1, 2048, 2048, 1}}, fallback = {1, 0, 21, {1, 1, 1, 1}};
    h5r_device d = {0};
    h5r_lib_shader ps = {1, "terrain"};
    d.st.textures[1] = &fallback;
    log_shadow_atlas(&d, &ps); assert(!lines);
    d.st.textures[1] = &atlas;
    states[1][5] = states[1][6] = 2; states[1][7] = 1;
    log_shadow_atlas(&d, &ps); log_shadow_atlas(&d, &ps);
    assert(lines == 1 && strstr(line, "2048x2048 RGBA8 alpha-compare=bilinear-PCF2x2 rgb-mag/min=linear/linear"));
    assert(strstr(line, "2/2/1 levels=1 world-units/texel=0.03125x0.015625 ps=terrain s1"));
    h5r_texture next = {1, 0, 21, {1, 1024, 1024, 1}};
    d.st.textures[0] = &next; ps.shadow_pcf = 2; ps.name = "object"; fit = 0;
    states[0][5] = states[0][6] = 1;
    log_shadow_atlas(&d, &ps);
    assert(lines == 2 && strstr(line, "nearest/nearest") && strstr(line, "unavailable ps=object s0"));
    return 0;
}
""", {"log.h": body})

    def test_real_receivers_filter_height_comparisons_in_each_edition(self):
        addresses = {
            "toe": (0xF5F080, 0xF60C70, 0xF706C0, 0xF70870, 0xF70A00, 0xF70C10),
            "vanilla": (0xF486E8, 0xF4A2D8, 0xF59D30, 0xF59EE0, 0xF5A070, 0xF5A280),
            "hof": (0xF102C0, 0xF11EB0, 0xF21900, 0xF21AB0, 0xF21C40, 0xF21E50),
        }
        work = ROOT / "build/tests/shadow_receivers"
        work.mkdir(parents=True, exist_ok=True)
        originals = []
        for edition, locations in addresses.items():
            path = shaderlib.generated_root(edition, ROOT) / "input/H5_Game.exe"
            with pefile.PE(str(path), fast_load=True) as pe:
                data = path.read_bytes()
                for i, va in enumerate(locations):
                    offset = pe.get_offset_from_rva(va - pe.OPTIONAL_HEADER.ImageBase)
                    size = shaderlib.bytecode_size(data, offset)
                    self.assertGreater(size, 0)
                    code = data[offset:offset + size]
                    if edition == "toe":
                        originals.append(code)
                        (work / f"{i}.pso").write_bytes(code)
                    else:
                        self.assertEqual(code, originals[i], (edition, hex(va)))

        with patch.object(shaderlib, "WORK", work):
            jobs = [(True, 0, work / f"{i}.pso") for i in range(len(originals))]
            # Real reflection draw has a cube at s3. A cube in the *atlas* slot
            # belongs to another permutation and cannot be passed to sampler2D.
            variants = [(True, 0x40, work / "0.pso"), (True, 4, work / "0.pso"),
                        (True, 1, work / "3.pso")]
            results = shaderlib.translate(shaderlib.build_tool(), jobs + variants, "receivers")
            records = results[:len(jobs)]
            self.assertEqual([r["shadow_pcf"] for r in results[len(jobs):]], [1, 0, 0])
        for i, record in enumerate(records):
            with self.subTest(shader=hex(addresses["toe"][i])):
                atlas = 0 if i == 3 else 1  # the PS 1.4 DiffuseTex/Shadow registers are reversed
                self.assertEqual(record["shadow_pcf"], 2 if atlas == 0 else 1)
                self.check_pixels(record, atlas, higher_is_white=i < 2)

    def check_pixels(self, record, atlas, higher_is_white):
        angle = Angle()
        # Supply constant-register values directly. The full translated main, texture
        # reads, colour combines, comparisons, bias and output alpha run on GLES.
        constants = {0: 1, 4: .5, 5: 1, 6: .5}
        body = re.sub(r"(?m)^#define ps_c(\d+) [^\n]+",
                      lambda m: f"#define ps_c{m[1]} vec4(0,0,0,{constants.get(int(m[1]), 0)})",
                      record["glsl"])
        # Angle.render supplies its synthetic vertex outputs by name.
        body = re.sub(r"layout\(location = \d+\) (?=in highp vec4 io_)", "", body)
        source = ("#version 310 es\n#define H5R_FOG 0\n#define H5R_ALPHA_FUNC 0\n"
                  "#define H5R_UI_FILTER 0\n" + body).encode()
        stages = record["samplers"]
        upload = angle.gl.glTexImage2D
        # Two adjacent columns of the 2048-wide atlas straddle the comparison.
        depths = bytes((255, 255, 255, 51)) * 1024 + bytes((255, 255, 255, 204)) * 1024
        for frac in (0, .25, .5, .75, 1):
            pending = iter(stages)

            def texture(target, level, internal, w, h, border, fmt, typ, pixels):
                stage, _ = next(pending)
                angle.gl.glTexParameteri(target, 0x2800, 0x2601)
                angle.gl.glTexParameteri(target, 0x2801, 0x2601)
                if stage == atlas:
                    return upload(target, level, internal, 2048, 1, border, fmt, typ, depths)
                rgba = (255, 255, 255, 128) if stage in (0, 1) else (0, 0, 0, 0)
                return upload(target, level, internal, 1, 1, border, fmt, typ, bytes(rgba))

            angle.gl.glTexImage2D = texture
            coords = {"io_5_1": ((1023.5 + frac) / 2048, .5, 0, 1),
                      "io_5_2": (0, 0, .99, .5), "io_10_0": (.25, .25, .25, 1),
                      "io_10_1": (0, 0, 0, .5)}
            pixel = angle.render(source, coords, stages)
            expected = 255 * (frac if higher_is_white else 1 - frac)
            self.assertTrue(all(abs(v - expected) <= 1 for v in pixel[:3]), (frac, pixel, expected))
            self.assertEqual(pixel[3], 128)
