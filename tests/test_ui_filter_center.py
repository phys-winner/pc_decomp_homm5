"""Conservative texel-centre decisions and the old EASU centre response."""
import math
import unittest

from test_static_tls import ROOT, compile_probe
from test_d3d_lifecycle import function
from test_ui_filter_sgsr import np

EPSILON = 1.0 / 2048.0


def center_decision(p, dx, dy, size, mode=3, alpha=1., premult=False):
    if mode not in (2, 3, 5) or not all(math.isfinite(x) for x in (*p,*dx,*dy,*size,alpha)):
        return False
    q = [math.floor(x+.5) for x in p]
    phase = [abs(p[i]-q[i]) for i in range(2)]
    if any(phase[i] > EPSILON or q[i] < 0 or q[i] >= size[i] for i in range(2)):
        return False
    x,y = [abs(v) for v in dx],[abs(v) for v in dy]
    footprint = max(x[0]+x[1],y[0]+y[1],x[0]+y[0],x[1]+y[1])
    if footprint > 1+EPSILON:
        return False
    return mode != 2 or premult or sum(phase) <= max(alpha,0)*EPSILON


def easu_centers_cpu(image, premult=False):
    """Float32 CPU form of fsr1_easu_glsl at pp=(0,0), including its flat early exit."""
    image = np.asarray(image,dtype=np.float32).copy()
    if not premult:
        image[...,:3] *= image[...,3:]
    h,w = image.shape[:2]
    yy,xx=np.mgrid[:h,:w]
    def tex(x,y):
        return image[np.clip(yy+y,0,h-1),np.clip(xx+x,0,w-1)]
    b,c,e,f,g,h0,i,j,k,l,n,o = (tex(x,y) for x,y in
        [(0,-1),(1,-1),(-1,0),(0,0),(1,0),(2,0),(-1,1),(0,1),(1,1),(2,1),(0,2),(1,2)])
    def luma(c):
        return c[...,2]*np.float32(.5)+(c[...,0]*np.float32(.5)+c[...,1])
    fl,gl,el,jl,bl = map(luma,[f,g,e,j,b])
    x,y = gl-el,jl-bl
    lx=np.clip(np.abs(x)/np.maximum(np.maximum(np.abs(gl-fl),np.abs(fl-el)),np.float32(1/16384)),0,1)
    ly=np.clip(np.abs(y)/np.maximum(np.maximum(np.abs(jl-fl),np.abs(fl-bl)),np.float32(1/16384)),0,1)
    length=(lx*lx+ly*ly)*np.float32(.5);length*=length
    r=x*x+y*y;zero=r<np.float32(1/32768)
    r=np.float32(1)/np.sqrt(np.where(zero,np.float32(1),r))
    x=np.where(zero,np.float32(1),x)*r;y*=r
    stretch=(x*x+y*y)/np.maximum(np.abs(x),np.abs(y))
    lenx=np.float32(1)+(stretch-np.float32(1))*length
    leny=np.float32(1)-np.float32(.5)*length
    lob=np.float32(.5)+np.float32((.25-.04)-.5)*length
    clp=np.float32(1)/lob
    accum=np.zeros((*image.shape[:2],2,4),dtype=np.float32)
    weights=np.zeros((*image.shape[:2],2),dtype=np.float32)
    pairs=[((0,1),(-1,-1),(b,c)),((-1,0),(1,1),(i,j)),
           ((0,-1),(0,0),(f,e)),((1,2),(1,1),(k,l)),
           ((2,1),(0,0),(h0,g)),((1,0),(2,2),(o,n))]
    for offx,offy,colors in pairs:
        ox,oy=np.asarray(offx,dtype=np.float32),np.asarray(offy,dtype=np.float32)
        vx=(ox*x[...,None]+oy*y[...,None])*lenx[...,None]
        vy=(ox*(-y[...,None])+oy*x[...,None])*leny[...,None]
        d=np.minimum(vx*vx+vy*vy,clp[...,None])
        wb=np.float32(2/5)*d-np.float32(1);wa=lob[...,None]*d-np.float32(1)
        wb*=wb;wa*=wa
        wb=np.float32(25/16)*wb+np.float32(-(25/16-1))
        weight=wb*wa
        accum+=np.stack(colors,axis=-2)*weight[...,None]
        weights+=weight
    nearest=np.stack([f,g,j,k],axis=-2)
    lower,upper=nearest.min(axis=-2),nearest.max(axis=-2)
    color=(accum[...,0,:]+accum[...,1,:])*(np.float32(1)/(weights[...,0]+weights[...,1]))[...,None]
    color=np.minimum(upper,np.maximum(lower,color))
    if not premult:
        color[...,:3]=np.minimum(color[...,:3],color[...,3:])
    flat=np.all(upper-lower<=np.float32(1/512),axis=-1)
    color=np.where(flat[...,None],f,color)
    if not premult:
        color[...,:3]=np.where(color[...,3:]>np.float32(.00001),
            np.clip(color[...,:3]/np.maximum(color[...,3:],np.float32(1e-20)),0,1),0)
    return color


class UiFilterCenterTest(unittest.TestCase):
    def test_exact_1_to_1_and_magnification_admit_all_kernels(self):
        for mode in (2,3,5):
            for dx,dy in [((1,0),(0,1)),((.5,0),(0,.75)),((-1,0),(0,-1)),((0,1),(-1,0))]:
                self.assertTrue(center_decision((11,19),dx,dy,(2944,1840),mode))
        self.assertTrue(center_decision((2943+EPSILON/2,1839-EPSILON/2),(1,0),(0,1),(2944,1840)))

    def test_fractional_phase_minification_shear_bounds_and_nonfinite_reject(self):
        for p,dx,dy in [((1.25,2),(1,0),(0,1)),((1,2),(1.01,0),(0,1)),
                        ((1,2),(.8,.6),(.6,.8)),((1,2),(1,1),(0,0)),
                        ((-1,2),(1,0),(0,1)),((2944,2),(1,0),(0,1)),
                        ((math.nan,2),(1,0),(0,1)),((1,2),(math.inf,0),(0,1))]:
            self.assertFalse(center_decision(p,dx,dy,(2944,1840)))
        for mode in (0,1,4):
            self.assertFalse(center_decision((1,2),(1,0),(0,1),(2944,1840),mode))

    def test_straight_cubic_low_alpha_requires_tighter_phase(self):
        p=(1+EPSILON/4,2)
        self.assertTrue(center_decision(p,(1,0),(0,1),(8,8),2,1,False))
        self.assertFalse(center_decision(p,(1,0),(0,1),(8,8),2,.01,False))
        self.assertFalse(center_decision(p,(1,0),(0,1),(8,8),2,0,False))
        self.assertTrue(center_decision((1,2),(1,0),(0,1),(8,8),2,0,False))
        self.assertTrue(center_decision(p,(1,0),(0,1),(8,8),2,0,True))

    def test_native_size_skips_every_world_filter_and_both_backends(self):
        import test_native_ui_split as old
        text=(ROOT/'android/render/h5r_draw.c').read_text(encoding='utf-8')
        ui=old.section(text,'/* ------------------------------------------------- the interface over a smaller scene */',
                       '/* ---------------------------------------------------------------- fog */')
        ui=ui.replace('extern int void_android_display_size(int *w, int *h) __attribute__((weak));\n','')
        # Reuse the production helper stubs, replacing only the scenario main.
        harness=old.HARNESS[:old.HARNESS.index('int main(void)')]+r'''
int main(void){
 h5r_device d={0};h5r_surface bb={0};h5r_backend be={0};
 bb.has_gpu=1;bb.width=bb.img.width=2944;bb.height=bb.img.height=1840;
 bb.img.backend=(void*)1;d.backbuffer=d.rt[0]=&bb;
 display_w=2944;display_h=1840;
 for(int kind=0;kind<2;++kind){d.be=kind?&h5r_gles_backend:&be;
  for(world_filter=0;world_filter<=3;++world_filter){
   h5r_ui_promote(&d);assert(!d.ui_active&&!filters&&!blits&&!images);
  }
 }
 return 0;
}
'''
        fit=function((ROOT/'android/render/h5r_present.c').read_text(),'void h5r_fit(')
        harness=harness.replace('/* FIT */',fit).replace('/* TARGETS */',function(text,'int h5r_targets('))
        harness=harness.replace('/* ACTUAL */',ui).replace('/* MSAA */','')
        compile_probe('ui_filter_native_world_skip',harness,{})

    @unittest.skipIf(np is None,'numpy is required for CPU shader reference')
    def test_easu_center_is_not_always_the_input_texel(self):
        image=np.random.default_rng(42).random((12,13,4),dtype=np.float32);image[...,3]=1
        old=easu_centers_cpu(image,True)
        self.assertGreater(float(np.abs(old-image).max()),1/255)
        self.assertTrue(np.isfinite(old).all())
        flat=np.ones((3,4,4),dtype=np.float32)*.5
        self.assertTrue(np.array_equal(easu_centers_cpu(flat,True),flat))


if __name__=='__main__':
    unittest.main()
