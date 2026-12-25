"""Exercise production physical sample selection, both image allocations, accounting and pipeline keys."""
import re,unittest
from test_static_tls import ROOT,compile_probe
from test_d3d_lifecycle import function

HARNESS=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
typedef struct {uint32_t pp[14];} h5r_device;
typedef struct {unsigned samples,gpu,kind,width,height,depth,levels,render_target,depth_stencil,is_backbuffer;
 uint8_t swizzle[4];uint64_t bytes;void *backend;} h5r_image;
typedef struct {unsigned samples,msrtss,depth,is_bb,width,height,format;uint64_t counted;} vk_tex;
typedef struct {vk_tex *color,*depth;} vk_target;
static struct {int ready;struct {struct {uint32_t framebufferColorSampleCounts,framebufferDepthSampleCounts,
 framebufferStencilSampleCounts;} limits;} props;uint32_t msaa_log_requested,msaa_log_used;} V;
static struct {unsigned images;uint64_t image_bytes;} h5r_mem;
static unsigned promotions,allocations,implicit;
static char last_log[128];
static void log_message(const char *fmt,...) {
 if(!strstr(fmt,"requested"))return;
 va_list a;va_start(a,fmt);vsnprintf(last_log,sizeof last_log,fmt,a);va_end(a);++promotions;
}
#define LOGVK log_message
static int h5r_gpu_block(unsigned gpu,uint32_t *bw,uint32_t *bh,uint32_t *bb){(void)gpu;*bw=*bh=*bb=1;return 0;}
static unsigned vk_format(unsigned gpu){return gpu;}
static int msrtss_depth_tested(const h5r_device *d){(void)d;return 1;}
static int tex_init(vk_tex *t,int kind,unsigned format,unsigned w,unsigned h,unsigned d3,unsigned levels,
 const uint8_t *sw,int rt,int depth,int compressed,unsigned samples,int resolve_only) {
 (void)kind;(void)format;(void)d3;(void)levels;(void)sw;(void)rt;(void)compressed;(void)resolve_only;
 assert(V.props.limits.framebufferColorSampleCounts&samples);
 assert(V.props.limits.framebufferDepthSampleCounts&samples);
 assert(V.props.limits.framebufferStencilSampleCounts&samples);
 t->samples=samples;t->depth=depth;t->msrtss=implicit&&!depth;t->width=w;t->height=h;++allocations;return 1;
}
static void tex_release(vk_tex *t){(void)t;}
#include "live.h"
static unsigned key_samples(vk_target t){struct {unsigned samples;} k={0};
/* PIPE_SAMPLES */
 return k.samples;}
static void masks(unsigned c,unsigned d,unsigned s){memset(&V,0,sizeof V);V.ready=1;
 V.props.limits.framebufferColorSampleCounts=c;V.props.limits.framebufferDepthSampleCounts=d;
 V.props.limits.framebufferStencilSampleCounts=s;}
int main(void){
 const unsigned inputs[]={0,1,2,3,4,8,16,32,64,65};
 const unsigned masks_all[]={0x1d,0x7,0x5,0x3,0x1};
 const unsigned expected[][10]={{1,1,4,4,4,8,16,0,0,0},{1,1,2,4,4,0,0,0,0,0},
  {1,1,4,4,4,0,0,0,0,0},{1,1,2,0,0,0,0,0,0,0},{1,1,0,0,0,0,0,0,0,0}};
 for(unsigned m=0;m<5;++m)for(unsigned i=0;i<10;++i){masks(masks_all[m],masks_all[m],masks_all[m]);
  assert(vk_raster_samples(inputs[i])==expected[m][i]);}
 masks(0x1d,0x3,0x1d);assert(!vk_raster_samples(2));
 masks(0x7,0x5,0x7);assert(vk_raster_samples(2)==4);
 masks(0x7,0x7,0x1);assert(!vk_raster_samples(2));
 h5r_device dev={0};dev.pp[6]=1;
 h5r_image base={0};base.samples=2;base.width=base.height=16;base.bytes=100;base.render_target=1;
 for(implicit=0;implicit<2;++implicit){
  masks(0x1d,0x1d,0x1d);memset(&h5r_mem,0,sizeof h5r_mem);promotions=allocations=0;
  h5r_image c=base,d=base;d.depth_stencil=1;
  assert(vk_image_create(&dev,&c)&&vk_image_create(&dev,&d));
  vk_tex *color=c.backend,*depth=d.backend;
  assert(color->samples==4&&depth->samples==4&&c.samples==2&&d.samples==2);
  assert(promotions==1&&strstr(last_log,"requested 2, used 4"));
  assert(h5r_mem.images==2&&color->counted==(implicit?100u:500u)&&depth->counted==400);
  assert(h5r_mem.image_bytes==(implicit?500u:900u));
  vk_target target={color,depth};assert(key_samples(target)==4);target.color=NULL;assert(key_samples(target)==4);
  free(color);free(depth);
 }
 masks(1,1,1);allocations=0;h5r_image c=base;assert(!vk_image_create(&dev,&c)&&!allocations);
 c.samples=1;assert(vk_image_create(&dev,&c)&&((vk_tex *)c.backend)->samples==1);free(c.backend);
 puts("PASS supported sample masks, colour/depth intersection, single promotion log, paired fallback, actual storage/accounting/pipeline counts");
 return 0;
}
'''
class VulkanSamplesTest(unittest.TestCase):
    def test_physical_samples_and_real_allocation_consumers(self):
        source=(ROOT/'android/render/h5r_vulkan.c').read_text(encoding='utf8')
        live='\n'.join(function(source,name) for name in ('static uint32_t vk_raster_samples(', 'static int vk_image_create('))
        keys=re.search(r'    k\.samples = t\.color \?[^\n]*\n    if \(!k\.samples\)[^\n]*',source)
        self.assertIsNotNone(keys)
        compile_probe('vulkan_physical_samples',HARNESS.replace('/* PIPE_SAMPLES */',keys[0]),{'live.h':live})
        self.assertNotIn('vk_msrtss_2to4',source)

    def test_probe_runs_inside_owner_init_and_publishes_before_return(self):
        source=(ROOT/'android/render/h5r_vulkan.c').read_text(encoding='utf8')
        init=function(source,'static int vk_init(')
        self.assertLess(init.index('msrtss_initialize('),init.index('V.ready = 1'))
        self.assertLess(init.index('msrtss_initialize('),init.index('slot_begin();'))
        self.assertLess(init.index('msrtss_initialize('),init.index('dummies_init('))
        self.assertIn('return vk_init(d);',function(source,'static int vks_init('))
        probe=(ROOT/'android/render/h5r_vk_msrtss.h').read_text(encoding='utf8')
        run=function(probe,'static void msrtss_initialize(')
        # every exit of the self-test publishes the tested counts and logs them (players' reports)
        self.assertNotIn('return',run)
        self.assertLess(run.index('V.msrtss_samples = passed;'),run.index('LOGVK("MSRTSS self-test'))
        self.assertIn('(samples %X',run)

if __name__=='__main__':unittest.main()
