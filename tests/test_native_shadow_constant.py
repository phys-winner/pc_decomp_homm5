"""Render the production PCF helper against disabled and real shadow maps."""
import ast
import re
import unittest
from pathlib import Path
from test_legacy_shaders import Angle

ROOT = Path(__file__).resolve().parents[1]

def helper_source():
    source = (ROOT / 'android/render/h5r_translate.c').read_text()
    part = source[source.index('"float vpShadowCoverage('):]
    part = part[:part.index('";\n') + 1]
    return ''.join(ast.literal_eval(s) for s in re.findall(r'"(?:\\.|[^"\\])*"', part))


class NativeShadowConstantTest(unittest.TestCase):
    def test_gather_runs_before_the_branch(self):
        """A Vulkan driver returned garbage from a gather behind the early return (black blocks in the scene)."""
        helper = helper_source()
        self.assertEqual(helper.count('textureGather('), 1)
        self.assertLess(helper.index('textureGather('), helper.index('if ('))

    def test_constant_map_ignores_unused_nan_coordinates(self):
        helper = helper_source()
        angle = Angle()
        upload = angle.gl.glTexImage2D
        try:
            for size in [1, 2]:
                for depth, reference, expected in [(0, 0, 0), (255, 0, 255), (255, 1, 0)]:
                    for uv in ['vec2(0.25)', 'vec2(uintBitsToFloat(0x7fc00000u))']:
                        if size > 1 and 'uintBits' in uv:
                            continue
                        with self.subTest(size=size, depth=depth, reference=reference, uv=uv):
                            def texture(target, level, internal, width, height, border, fmt, typ, pixels):
                                return upload(target, level, internal, size, size, border, fmt, typ,
                                              bytes([0, 0, 0, depth]) * (size * size))
                            angle.gl.glTexImage2D = texture
                            fragment = ('#version 310 es\nprecision highp float;\nprecision highp int;\n'
                                'precision highp sampler2D;\nuniform sampler2D ps_s1;\nout vec4 color;\n' + helper +
                                f'void main() {{ color = vec4(vec3(vpShadowCoverage(ps_s1, {uv}, {float(reference)}, 0.484)), 1.0); }}\n')
                            self.assertEqual(angle.render(fragment.encode(), {}, [(1, 0)]),
                                             (expected, expected, expected, 255))
            def atlas(target, level, internal, width, height, border, fmt, typ, pixels):
                return upload(target, level, internal, 2, 2, border, fmt, typ,
                              bytes([0, 0, 0, 0, 0, 0, 0, 255]) * 2)
            angle.gl.glTexImage2D = atlas
            fragment = ('#version 310 es\nprecision highp float;\nprecision highp int;\n'
                        'precision highp sampler2D;\nuniform sampler2D ps_s1;\nout vec4 color;\n' + helper +
                        'void main() { color = vec4(vec3(vpShadowCoverage(ps_s1, vec2(0.5), 0.0, 0.484)), 1.0); }\n')
            pixel = angle.render(fragment.encode(), {}, [(1, 0)])
            self.assertTrue(all(abs(v - 128) <= 1 for v in pixel[:3]), pixel)
            self.assertEqual(pixel[3], 255)
        finally:
            angle.gl.glTexImage2D = upload

if __name__ == '__main__':
    unittest.main()
