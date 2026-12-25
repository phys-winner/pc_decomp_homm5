"""Exercise the owning backbuffer transaction with colour/depth failures."""
import unittest
from test_static_tls import ROOT, compile_probe
from test_d3d_lifecycle import function


class MsaaRetryTest(unittest.TestCase):
    def test_vulkan_base_attachment_failures_reach_transaction(self):
        vk = (ROOT / 'android/render/h5r_vulkan.c').read_text(encoding='utf8')
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <setjmp.h>
typedef unsigned VkFormat,VkSampleCountFlagBits;
typedef int VkResult;
enum {VK_SUCCESS=0,VK_ERROR_FORMAT_NOT_SUPPORTED=-11,VK_ERROR_DEVICE_LOST=-4,VK_NULL_HANDLE=0};
enum {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO=1,VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO=2,VK_IMAGE_LAYOUT_UNDEFINED=0,
 H5R_TEX_2D=0,H5R_TEX_CUBE=1,H5R_TEX_3D=2,VK_IMAGE_TYPE_2D=0,VK_IMAGE_TYPE_3D=1,
 VK_SAMPLE_COUNT_1_BIT=1,VK_IMAGE_TILING_OPTIMAL=1,VK_IMAGE_VIEW_TYPE_2D=0,VK_IMAGE_VIEW_TYPE_CUBE=1,VK_IMAGE_VIEW_TYPE_3D=2,
 VK_IMAGE_ASPECT_COLOR_BIT=1,VK_IMAGE_ASPECT_DEPTH_BIT=2,VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT=1,
 VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT=2,VK_SHARING_MODE_EXCLUSIVE=0,
 VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT=1,VK_IMAGE_USAGE_TRANSFER_SRC_BIT=2,VK_IMAGE_USAGE_TRANSFER_DST_BIT=4,
 VK_IMAGE_USAGE_SAMPLED_BIT=8,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT=16,VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT=32,
 VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT=1,VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT=2,VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT=1};
typedef struct {unsigned r,g,b,a;} VkComponentMapping;
typedef struct {unsigned sType;void *pNext;unsigned flags,imageType,format;
 struct {unsigned width,height,depth;} extent;unsigned mipLevels,arrayLayers,samples,tiling,usage,sharingMode,initialLayout;} VkImageCreateInfo;
typedef struct {unsigned sType;void *pNext;unsigned flags,image,viewType,format;VkComponentMapping components;
 struct {unsigned aspectMask,baseMipLevel,levelCount,baseArrayLayer,layerCount;} subresourceRange;} VkImageViewCreateInfo;
typedef struct {unsigned optimalTilingFeatures;} VkFormatProperties;
typedef struct {unsigned memoryTypeBits;} VkMemoryRequirements;
typedef struct {unsigned mem,offset;} vk_mem;
typedef struct {unsigned kind,format,width,height,levels,layers,depth3d,render_target,depth,samples,stencil,compressed,
 layout,msrtss,image,view,att[6];vk_mem mem;} vk_tex;
enum { VK_FORMAT_R8G8B8A8_UNORM=1 };
static struct {unsigned dev,phys,msrtss_samples;} V;
static unsigned failure,creates,binds,views,ms_supported,reported,flags;
static jmp_buf stopped;
#define LOGVK(...) ((void)0)
static int format_has_stencil(unsigned f) {(void)f;return 0;}
static int depth_sampled(unsigned f,unsigned samples) {(void)f;(void)samples;return 1;}
static int msrtss_supported(const VkImageCreateInfo *ci,unsigned samples,int depth,int stencil) {
 (void)ci;(void)samples;(void)depth;(void)stencil;return (int)ms_supported;
}
static void check(VkResult r,const char *what) {(void)what;if(r==VK_ERROR_DEVICE_LOST){++reported;longjmp(stopped,1);}}
static VkResult vkCreateImage(unsigned dev,const VkImageCreateInfo *ci,const void *a,unsigned *image) {
 (void)dev;(void)a;++creates;flags=ci->flags;if(failure==6)return VK_ERROR_DEVICE_LOST;if(failure==1)return -2;*image=42;return 0;
}
static void vkGetPhysicalDeviceFormatProperties(unsigned phys,unsigned f,VkFormatProperties *p) {(void)phys;(void)f;p->optimalTilingFeatures=1;}
static void vkGetImageMemoryRequirements(unsigned dev,unsigned image,VkMemoryRequirements *r) {(void)dev;assert(image==42);r->memoryTypeBits=1;}
static int find_type(unsigned bits,unsigned want) {(void)bits;(void)want;return 0;}
static int mem_alloc(const VkMemoryRequirements *r,unsigned want,int linear,vk_mem *m) {
 (void)r;(void)want;(void)linear;if(failure==2)return 0;m->mem=99;return 1;
}
static void vkDestroyImage(unsigned dev,unsigned image,const void *a) {(void)dev;(void)a;assert(image==42);}
static int vkBindImageMemory(unsigned dev,unsigned image,unsigned mem,unsigned off) {
 (void)dev;(void)image;(void)mem;(void)off;++binds;return failure==3?-2:0;
}
static int vkCreateImageView(unsigned dev,const VkImageViewCreateInfo *ci,const void *a,unsigned *view) {
 (void)dev;(void)ci;(void)a;++views;if((failure==4&&views==1)||(failure==5&&views==2))return -2;*view=123;return 0;
}
static unsigned vk_swizzle(uint8_t v) {return v;}
static unsigned aspect_of(const vk_tex *t) {return t->depth?2u:1u;}
static int ms_color_init(vk_tex *t,const VkImageCreateInfo *ci,unsigned samples) {(void)ci;t->samples=samples;return 1;}
#include "init.h"
int main(void) {
 const uint8_t sw[4]={0};
 for(unsigned depth=0;depth<2;++depth)for(failure=1;failure<=5;++failure) {
  vk_tex t;creates=binds=views=0;
  assert(!tex_init(&t,H5R_TEX_2D,1,320,200,1,1,sw,!depth,(int)depth,0,4,0));
  if(failure==1||failure==2)assert(!binds&&!views);
  if(failure==3)assert(binds==1&&!views);
  if(failure==4)assert(views==1);
  if(failure==5)assert(views==2);
 }
 failure=0;vk_tex t;assert(tex_init(&t,H5R_TEX_2D,1,320,200,1,1,sw,1,0,0,4,0)&&t.samples==4);
 /* The advertised capability alone must not enable MSRTSS: only a count whose startup probe passed. */
 ms_supported=1;
 for(unsigned passed=0;passed<=6;passed+=2) {
  V.msrtss_samples=passed;flags=0;memset(&t,0,sizeof t);
  assert(tex_init(&t,H5R_TEX_2D,1,320,200,1,1,sw,1,0,0,4,1)&&t.samples==4);
  assert(!t.msrtss==!(passed&4u)&&!flags==!(passed&4u));
 }
 V.msrtss_samples=6;
 assert(tex_init(&t,H5R_TEX_2D,2,320,200,1,1,sw,1,0,0,4,1)&&!t.msrtss);        /* a colour format no probe drew */
 assert(tex_init(&t,H5R_TEX_2D,1,320,200,1,1,sw,0,1,0,4,1)&&!t.msrtss);        /* depth stays per sample */
 for(ms_supported=0;ms_supported<2;++ms_supported) {
  V.msrtss_samples=ms_supported?4u:0u;
  creates=reported=0;failure=6;
  if(!setjmp(stopped)){tex_init(&t,H5R_TEX_2D,1,320,200,1,1,sw,1,0,0,4,1);assert(!"device loss returned to retry");}
  assert(reported==1&&creates==1);
 }
 puts("PASS actual Vulkan base colour/depth: create, memory, bind, sampled/attachment view failures return failure; device loss stops before explicit/MSRTSS retry");
}
'''
        compile_probe('native_msaa_vk_base_failures', harness, {'init.h': function(vk, 'static int tex_init(')})

    def test_paired_retry_and_reference_lifetime(self):
        device = (ROOT / 'android/render/h5r_device.c').read_text(encoding='utf8')
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <setjmp.h>
typedef struct {unsigned refs;} void_com_object;
typedef struct {void_com_object com;unsigned has_gpu,width,height,ms_type,ms_quality,samples;struct {int is_backbuffer;} img;} h5r_surface;
typedef struct h5r_device h5r_device;
typedef struct {void (*backbuffer)(h5r_device *);} backend;
struct h5r_device {uint32_t pp[14],window;h5r_surface *backbuffer,*auto_depth,*rt[4],*ds;backend *be;};
enum {D3DUSAGE_RENDERTARGET=1,D3DUSAGE_DEPTHSTENCIL=2,D3DPOOL_DEFAULT=0};
static unsigned calls,alive,logs,binds,fail_color,fail_depth,fail_single,lost,reported;
static jmp_buf stopped;
static void void_com_release(void_com_object *o) {assert(o->refs);if(!--o->refs){--alive;free(o);}}
static void bind_surface(h5r_surface **to,h5r_surface *s) {
    if(s)++s->com.refs;if(*to)void_com_release(&(*to)->com);*to=s;
}
static void h5r_renderer_failed(int loss,const char *reason) {(void)reason;reported=loss?2:1;longjmp(stopped,1);}
static h5r_surface *h5r_surface_new(h5r_device *d,unsigned w,unsigned h,unsigned fmt,unsigned usage,unsigned pool,unsigned samples) {
    (void)fmt;(void)pool;assert(d->rt[0]==d->backbuffer);++calls;
    if(lost)h5r_renderer_failed(1,"device lost");
    h5r_surface *s=calloc(1,sizeof *s);assert(s);++alive;s->com.refs=1;s->width=w;s->height=h;s->samples=samples;
    s->has_gpu=!(samples?(usage==1?fail_color:fail_depth):fail_single);return s;
}
static unsigned h5r_msaa_count(unsigned type,unsigned quality) {(void)quality;return type==4?4:0;}
static void h5r_ui_release(h5r_device *d) {(void)d;}
static void h5r_xt_release(h5r_device *d) {(void)d;}
static void void_window_client_size(unsigned window,int *w,int *h) {(void)window;*w=320;*h=200;}
static void void_input_set_screen_size(int w,int h) {assert(w==320&&h==200);}
#define H5R_LOG(...) (++logs)
static void published(h5r_device *d) {
    ++binds;assert(d->backbuffer==d->rt[0]&&d->auto_depth==d->ds);
    assert(d->backbuffer->has_gpu);
    if(d->auto_depth)assert(d->auto_depth->has_gpu&&d->auto_depth->samples==d->backbuffer->samples);
}
#include "make.h"
int main(void) {
    backend be={published};
    for(unsigned scenario=0;scenario<7;++scenario) {
        h5r_device d={0};d.be=&be;d.pp[0]=320;d.pp[1]=200;d.pp[4]=4;d.pp[5]=7;d.pp[9]=scenario!=3;d.pp[10]=75;
        calls=alive=logs=binds=reported=0;fail_color=fail_depth=fail_single=lost=0;
        d.backbuffer=h5r_surface_new(&d,320,200,22,1,0,0);
        bind_surface(&d.rt[0],d.backbuffer);
        d.auto_depth=h5r_surface_new(&d,320,200,75,2,0,0);
        bind_surface(&d.ds,d.auto_depth);calls=0;
        h5r_surface *old_color=d.backbuffer,*old_depth=d.auto_depth;
        fail_color=scenario==1||scenario==4||scenario==5;fail_depth=scenario==2;fail_single=scenario==4||scenario==6;
        if(scenario==5)lost=1;
        if(scenario==6)d.pp[4]=d.pp[5]=0;
        if(!setjmp(stopped)) {
            make_backbuffer(&d);assert(scenario<4);
            assert(alive==(d.pp[9]?2u:1u)&&binds==1);
            if(scenario==1||scenario==2) {
                assert(calls==4&&logs==2&&!d.pp[4]&&!d.pp[5]);
                assert(!d.backbuffer->samples&&!d.backbuffer->ms_type&&!d.auto_depth->ms_type);
            } else assert(calls==(d.pp[9]?2u:1u)&&d.pp[4]==4&&d.backbuffer->ms_type==4);
        } else {
            assert(scenario>=4&&reported==(scenario==5?2u:1u));
            assert(!binds&&alive==2&&d.backbuffer==old_color&&d.auto_depth==old_depth);
            assert(d.rt[0]==old_color&&d.ds==old_depth);
            assert(calls==(scenario==4?4u:scenario==5?1u:2u));
        }
        bind_surface(&d.rt[0],NULL);bind_surface(&d.ds,NULL);
        void_com_release(&d.backbuffer->com);if(d.auto_depth)void_com_release(&d.auto_depth->com);
        assert(!alive);
    }
    puts("PASS MSAA paired colour/depth retry, no-depth, one-sample failure, immediate loss and old binding reference lifetimes");
}
'''
        compile_probe('native_msaa_retry', harness, {'make.h': function(device, 'static void make_backbuffer(')})


if __name__ == '__main__':
    unittest.main()
