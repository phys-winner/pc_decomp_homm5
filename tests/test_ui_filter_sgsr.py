"""Filter selection ABI and CPU RGBA reference for the SGSR UI kernel."""
from pathlib import Path
import sys
import unittest

from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe

try:
    import numpy as np
except ImportError:
    np = None


def cubic_weight(x):
    x = np.abs(x)
    return np.where(x < 1, 1.5*x*x*x-2.5*x*x+1,
                    np.where(x < 2, -.5*x*x*x+2.5*x*x-4*x+2, 0))


def cubic_cpu(image, scale, premult, optimized):
    """Point-centred inputs, clamp addressing, old/new identical accumulation order."""
    h, w = image.shape[:2]
    ow, oh = int(w*scale), int(h*scale)
    yy, xx = np.mgrid[:oh, :ow].astype(np.float32)
    px, py = (xx+.5)/np.float32(scale)-.5, (yy+.5)/np.float32(scale)-.5
    fx, fy = np.floor(px), np.floor(py)
    result = np.zeros((oh, ow, 4), dtype=np.float32)
    if optimized:
        wx = [cubic_weight(px-fx-np.float32(i)) for i in range(-1, 3)]
        wy = [cubic_weight(py-fy-np.float32(i)) for i in range(-1, 3)]
    for y in range(-1, 3):
        for x in range(-1, 3):
            c = image[np.clip(fy.astype(int)+y, 0, h-1), np.clip(fx.astype(int)+x, 0, w-1)].copy()
            if not premult:
                c[..., :3] *= c[..., 3:]
            xw = wx[x+1] if optimized else cubic_weight(px-fx-np.float32(x))
            yw = wy[y+1] if optimized else cubic_weight(py-fy-np.float32(y))
            result += (c*xw[..., None])*yw[..., None]
    result = np.clip(result, 0, 1)
    if not premult:
        result[..., :3] = np.where(result[..., 3:] > .00001,
                                  np.clip(result[..., :3]/np.maximum(result[..., 3:], 1e-20), 0, 1), 0)
    return result


def sgsr_cpu(image, u, v, premult=False):
    """Scalar CPU reference of reference/sgsr/sgsr1.frag's gather footprint."""
    h, w = image.shape[:2]
    p = np.array([u*w-.5, v*h-.5], dtype=np.float64)
    q = np.floor(p).astype(int)
    p -= q
    def tex(x, y):
        c = image[np.clip(q[1]+y, 0, h-1), np.clip(q[0]+x, 0, w-1)].astype(np.float64).copy()
        if not premult:
            c[:3] *= c[3]
        return c
    f,g,j,k = tex(0,0),tex(1,0),tex(0,1),tex(1,1)
    color = (f*(1-p[0])+g*p[0])*(1-p[1])+(j*(1-p[0])+k*p[0])*p[1]
    def finish(c):
        if not premult:
            c[:3] = np.clip(c[:3]/c[3], 0, 1) if c[3] > .00001 else 0
        return c
    edge = abs(f[1]-j[1])+abs(color[1]-j[1])+abs(color[1]-f[1])
    if edge <= 8/255:
        return finish(color)
    b,c,e,h0,i,l,n,o = (tex(x,y) for x,y in [(0,-1),(1,-1),(-1,0),(2,0),(-1,1),(2,1),(0,2),(1,2)])
    alphas = [s[3] for s in [f,g,j,k,b,c,e,h0,i,l,n,o]]
    if min(alphas) != max(alphas):
        return finish(color)
    mean = (j[1]+f[1]+k[1]+g[1])*.25
    left = np.array([i[1],j[1],f[1],e[1]])-mean
    right = np.array([k[1],l[1],h0[1],g[1]])-mean
    updown = np.array([b[1],c[1],o[1],n[1]])-mean
    total = sum(np.abs(left)+np.abs(right)+np.abs(updown))
    if total <= 0:
        return finish(color)
    offsets = [(0,1),(-1,1),(-1,-2),(0,-2),(1,-1),(0,-1),(0,0),(1,0),(-1,-1),(-2,-1),(-2,0),(-1,0)]
    samples = [*updown,*left,*right]
    a = np.zeros(2)
    for (x,y), sample in zip(offsets,samples):
        dx,dy = p[0]+x,p[1]+y
        z = (dx*dx+dy*dy)*.55+np.clip(abs(sample)*2.181818/total,0,1)
        wa=z-4; wb=z*wa-wa; wa*=wa; weight=wb*wa
        a += [weight,weight*sample]
    if abs(a[0]) < .00001:
        return finish(color)
    near = [left[1],left[2],right[0],right[3]]
    final = np.clip(2*a[1]/a[0], min(near), max(near))
    delta = np.clip(final-(color[1]-mean), -23/255, 23/255)
    color[:3] = np.clip(color[:3]+delta, 0, 1 if premult else color[3])
    return finish(color)


class UiFilterSgsrTest(unittest.TestCase):
    def test_saved_values_defaults_and_shader_mode_are_distinct(self):
        sys.path.insert(0, str(ROOT/'tools'))
        import port_ui
        for edition in ('toe','vanilla','hof'):
            option = next(row for row in port_ui.options(edition) if row[0]=='port_ui_filter')
            self.assertEqual(option[7], (0.,1.,2.,3.,4.))
            self.assertEqual(option[8], 1)
            label = next(value for name,value in port_ui.texts(edition).items()
                         if name.endswith('Port_port_ui_filter/Item04.txt'))
            self.assertEqual(label.decode('utf-16'), 'SGSR 1')
        spec = (ROOT/'android/render/h5r_spec.h').read_text()
        draw = (ROOT/'android/render/h5r_draw.c').read_text()
        start = draw.index('int f = d3d_gl_ui_filter_for_draw();')
        mapping = draw[start:draw.index('\n    }',start)]
        settings = function((ROOT/'android/host/port_settings.c').read_text(), 'int void_port_filter(')
        harness = '''
#include <assert.h>
#include <math.h>
#include "h5r_spec.h"
static int selected;
static int d3d_gl_ui_filter_for_draw(void){return selected;}
static float value;
enum {PORT_UI_FILTER,PORT_WORLD_FILTER};
static float port_value(int which,float low,float high){(void)which;return fminf(high,fmaxf(low,value));}
/* SETTINGS */
int main(void){
 const int expected[]={H5R_UI_NEAREST,H5R_UI_OFF,H5R_UI_CUBIC,H5R_UI_EASU,H5R_UI_SGSR};
 assert(H5R_UI_ZOOM==4&&H5R_UI_SGSR==5&&H5R_UI_PREMULTIPLIED==8);
 for(selected=-1;selected<=4;++selected){struct {int ui_filter;} draw;
 /* MAPPING */
 assert(draw.ui_filter==(selected<0?H5R_UI_OFF:expected[selected]));}
 for(int i=0;i<5;++i){value=(float)i;assert(void_port_filter(1)==i);}
 value=100;assert(void_port_filter(1)==4&&void_port_filter(0)==3);
 return 0;}
'''.replace('/* SETTINGS */',settings).replace('/* MAPPING */',mapping)
        compile_probe('ui_filter_sgsr_modes', harness, {'h5r_spec.h':spec})

    @unittest.skipIf(np is None, 'numpy is required for CPU filter references')
    def test_cubic_weights_preserve_float32_output(self):
        image = np.random.default_rng(42).random((37,43,4),dtype=np.float32)
        for scale in [1.,1.25,1.5,2.]:
            for premult in [False,True]:
                self.assertTrue(np.array_equal(cubic_cpu(image,scale,premult,False),
                                               cubic_cpu(image,scale,premult,True)))

    @unittest.skipIf(np is None, 'numpy is required for CPU filter references')
    def test_transparent_edges_no_hidden_color_fringe_and_emission_survives(self):
        image = np.ones((8,8,4),dtype=np.float64)
        image[:,:4] = [1,0,1,0] # Hidden magenta must not leak into opaque white.
        for x in np.linspace(.1,.9,33):
            c = sgsr_cpu(image,x,.57)
            self.assertTrue(np.isfinite(c).all())
            if c[3] > .00001:
                self.assertTrue(np.allclose(c[:3],1))
            else:
                self.assertTrue(np.array_equal(c[:3],[0,0,0]))
        premult = image.copy();premult[:,:,:3] *= premult[:,:,3:]
        for x in np.linspace(.1,.9,33):
            straight=sgsr_cpu(image,x,.57); pre=sgsr_cpu(premult,x,.57,True)
            self.assertTrue(np.allclose(straight[:3]*straight[3],pre[:3]))
            self.assertEqual(straight[3],pre[3])
        glow = np.zeros((4,4,4));glow[:,:,:3]=[.3,.6,.2]
        self.assertTrue(np.allclose(sgsr_cpu(glow,.31,.73,True),[.3,.6,.2,0]))

    @unittest.skipIf(np is None, 'numpy is required for CPU filter references')
    def test_one_texel_clamp_and_opaque_edge_bounds(self):
        pixel=np.array([[[.2,.7,.4,.5]]])
        for u,v in [(-1.,-1.),(0.,0.),(.5,.5),(2.,2.)]:
            self.assertTrue(np.allclose(sgsr_cpu(pixel,u,v),pixel[0,0]))
        image=np.zeros((8,8,4));image[:,:,3]=1;image[:,4:,:3]=1
        for u in np.linspace(-.2,1.2,51):
            c=sgsr_cpu(image,u,.43)
            self.assertTrue(np.isfinite(c).all())
            self.assertTrue((c>=0).all() and (c<=1).all())
            self.assertEqual(c[3],1)


if __name__=='__main__':
    unittest.main()
