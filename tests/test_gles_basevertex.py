"""The restored GLES backend uses the original direct base-vertex entry."""
import unittest
from test_static_tls import ROOT

class GlesBackendTest(unittest.TestCase):
    def test_original_context_floor_and_direct_draw(self):
        source = (ROOT / "android/render/h5r_gles.c").read_text()
        self.assertIn("for (int minor = 2; minor >= 1 && !G.context; --minor)", source)
        self.assertIn("no OpenGL ES 3.1 or 3.2 context", source)
        self.assertNotIn("gles-profile-300", source)
        self.assertNotIn("h5r_gles_basevertex.h", source)
        self.assertIn("glDrawElementsBaseVertex(prim, (GLsizei)per, type, at, base)", source)
        submit = (ROOT / "android/render/h5r_gles_submit.h").read_text()
        self.assertNotIn("h5q_draw_base_fn", submit)
        self.assertIn("glDrawElementsBaseVertex(p->mode", submit)
