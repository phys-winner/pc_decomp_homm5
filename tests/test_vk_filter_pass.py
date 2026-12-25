"""The Vulkan scene-filter pass clears its target on load and then covers every pixel of it."""
import math
import re
import unittest
from pathlib import Path

from test_d3d_lifecycle import function
from test_static_tls import ROOT


class VulkanFilterPassTest(unittest.TestCase):
    def test_pass_and_pipeline_enforce_complete_overwrite(self):
        vk = (ROOT / 'android/render/h5r_vulkan.c').read_text(encoding='utf8')
        begin = function(vk, 'static void pass_begin(')
        self.assertIn('k.cload = (clear & 1) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;', begin)
        self.assertIn('k.cinit = t->color->layout;', begin)  # retain ordering/layout transitions
        clear = function(vk, 'static void clear_target(')
        self.assertIn('pass_begin(t, flags, &cc, &dc)', clear)
        # guest clear flags may carry unknown bits: only colour, depth and stencil select a load action
        self.assertEqual(set(re.findall(r'clear & (\w+)', begin)), {'1', '2', '4', '6'})
        filt = function(vk, 'static int filter_pass(')
        self.assertIn('target_of(&ht, NULL, &vt)', filt)
        self.assertIn('pass_begin(&vt, 1, &black, NULL);', filt)
        self.assertIn('VkViewport vp = { 0, 0, (float)vt.w, (float)vt.h, 0, 1 }', filt)
        self.assertIn('VkRect2D sc = { { 0, 0 }, { vt.w, vt.h } }', filt)
        self.assertIn('vkCmdDraw(cb, 4, 1, 0, 0)', filt)
        pipeline = function(vk, 'static VkPipeline present_pipeline(')
        self.assertIn('rs.cullMode = VK_CULL_MODE_NONE', pipeline)
        self.assertIn('cba.colorWriteMask = 15', pipeline)
        self.assertNotIn('pDepthStencilState', pipeline)
        self.assertIn('if (blend)', pipeline)
        pipe = function(vk, 'static VkPipeline filter_pipeline(')
        self.assertIn('VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, 0,', pipe)  # no blend
        # These are the actual common GLSL strings used for both GLES and Vulkan.
        import sys
        sys.path.insert(0, str(ROOT / 'tools'))
        import build_shaderlib
        sources = build_shaderlib.filter_sources()
        vert = sources['filter.vert'][1]
        self.assertIn('H5R_VERTEX&1', vert)
        self.assertIn('H5R_VERTEX>>1', vert)
        self.assertIn('p*2.0-1.0', vert)
        for name in ('filter_cubic.frag', 'filter_easu.frag', 'filter_rcas.frag', 'filter_sgsr.frag'):
            shader = re.sub(r'/\*.*?\*/|//[^\n]*', '', sources[name][1], flags=re.S)
            self.assertNotRegex(shader, r'\bdiscard\b')
            self.assertNotRegex(shader, r'\bgl_FragDepth\b')
            main = shader[shader.index('void main()'):]
            self.assertRegex(main, r'\bcolor\s*=')
            if 'return' in main:
                self.assertLess(main.index('color'), main.index('return'))

    def test_bilinear_cubic_rewrite_has_two_level_counterexample(self):
        # Opaque binary texels; nearest 1/256 subtexel weights.  Even the
        # ideal nine-tap regrouping can exceed the requested one-byte bound.
        phase = 183 / 1024
        def cubic(x):
            x = abs(x)
            return (1.5*x**3-2.5*x**2+1 if x < 1 else
                    -.5*x**3+2.5*x**2-4*x+2 if x < 2 else 0.)
        w = [cubic(phase-i) for i in (-1, 0, 1, 2)]
        middle = w[1]+w[2]
        q = round(256*w[2]/middle)/256
        wq = [w[0], middle*(1-q), middle*q, w[3]]
        texels = [0,0,1,0, 0,1,0,0, 1,0,0,1, 0,0,1,0]
        def pixel(a):
            x = sum(a[i]*a[j]*texels[j*4+i] for j in range(4) for i in range(4))
            return max(0, min(255, math.floor(x*255+.5)))
        self.assertEqual((pixel(w), pixel(wq)), (215, 213))


if __name__ == '__main__':
    unittest.main()
