"""Static checks for MSRTSS eligibility and its explicit-MSAA fallback."""
from pathlib import Path
import unittest
from test_d3d_lifecycle import function
from test_static_tls import compile_probe


ROOT = Path(__file__).resolve().parents[1]


class VulkanMsrtssGateTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.vk = (ROOT / "android/render/h5r_vulkan.c").read_text(encoding="utf-8")
        cls.init = cls.vk[cls.vk.index("static int vk_init("):]
        cls.gate = cls.init[cls.init.index("char msrtss_property["):
                             cls.init.index("    r = vkCreateDevice(")]

    def test_automatic_probe_and_bundled_turnip_exclusion(self):
        self.assertIn("if (!disable_msrtss && msrtss_policy(h5r_vk_driver_kind(), force_msrtss) &&", self.gate)
        self.assertNotIn("deviceName", self.gate)
        self.assertNotIn("VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES", self.gate)
        probe = (ROOT / 'android/render/h5r_vk_msrtss.h').read_text(encoding='utf8')
        self.assertIn("return kind != H5R_VK_DRIVER_TURNIP || force;", probe)
        self.assertLess(self.init.index("msrtss_initialize(msrtss_reason, force_msrtss);"), self.init.index("dummies_init()"))
        allocation = function(self.vk, 'static int tex_init(')
        self.assertIn("if (!depth && format == VK_FORMAT_R8G8B8A8_UNORM && (V.msrtss_samples & samples)", allocation)

    def test_property_values_and_capability_checks(self):
        self.assertIn("#include <sys/system_properties.h>", self.vk)
        self.assertIn('char msrtss_property[PROP_VALUE_MAX] = "";', self.gate)
        self.assertIn('__system_property_get("debug.homm5.h5r_msrtss", msrtss_property);', self.gate)
        self.assertIn('int disable_msrtss = !strcmp(msrtss_property, "0");', self.gate)
        self.assertIn('int force_msrtss = !strcmp(msrtss_property, "1");', self.gate)
        # The override bypasses only policy, never hardware/extension support.
        self.assertIn("instance_api >= VK_API_VERSION_1_1 && V.props.apiVersion >= VK_API_VERSION_1_1 && msrtss_extensions(core12)", self.gate)
        self.assertIn("if (get_features2 && get_properties2 && V.get_format_properties2)", self.gate)
        self.assertIn("if (msrtss.multisampledRenderToSingleSampled)", self.gate)
        self.assertIn("di.pNext = &msrtss;", self.gate)

    def test_policy_logs_once_at_initialization(self):
        probe = (ROOT / 'android/render/h5r_vk_msrtss.h').read_text(encoding='utf8')
        self.assertEqual(probe.count('LOGVK('), 1)
        self.assertIn('MSRTSS self-test %.2f ms:', probe)
        self.assertIn('"property 0"', self.gate)
        self.assertIn('"bundled Turnip exclusion"', self.gate)

    def test_explicit_msaa_allocation_logging_is_preserved(self):
        self.assertIn('LOGVK("MSAA %s %ux%u format %d: %ux raster, %s storage",', self.vk)
        self.assertIn('t->msrtss ? "single-sample (MSRTSS)" : "explicit"', self.vk)
        self.assertIn('if (di.pNext) V.create_render_pass2 =', self.init)

    def test_explicit_resolve_is_in_subpass_with_transient_sample_storage(self):
        self.assertIn('sp.pResolveAttachments = resolve ? &rref : NULL;', self.vk)
        self.assertIn('VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT', self.vk)
        self.assertIn('VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT', self.vk)
        self.assertIn('mi.usage &= ~VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;', self.vk)
        self.assertIn('ci.usage &= ~VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;', self.vk)
        self.assertNotIn('vkCmdResolveImage(', self.vk)
        # Per-sample depth and colour that another pass loads must survive it.
        self.assertIn('STORE is still required when a later pass loads these samples', self.vk)

    def test_explicit_color_allocation_failure_never_accepts_single_sample_storage(self):
        live = function(self.vk, 'static int ms_color_init(')
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef unsigned VkSampleCountFlagBits;
typedef int VkResult;
#define VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO 1
#define VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT 1u
#define VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT 2u
#define VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT 1u
#define VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT 2u
#define VK_IMAGE_VIEW_TYPE_2D 1
#define VK_IMAGE_ASPECT_COLOR_BIT 1
#define VK_IMAGE_LAYOUT_UNDEFINED 0
#define VK_SUCCESS 0
#define VK_NULL_HANDLE 0
typedef struct { unsigned mem,offset; } vk_mem;
typedef struct { unsigned ms_image,ms_view,samples,ms_layout; vk_mem ms_mem; } vk_tex;
typedef struct { unsigned mipLevels,arrayLayers,flags,samples,usage,format; } VkImageCreateInfo;
typedef struct { unsigned memoryTypeBits; } VkMemoryRequirements;
typedef struct { unsigned sType,image,viewType,format;
    struct { unsigned aspectMask,levelCount,layerCount; } subresourceRange; } VkImageViewCreateInfo;
static struct { unsigned dev; } V;
static unsigned failure,images,memories,creates,lazy_fail;
static int find_type(unsigned bits,unsigned want) {(void)bits;(void)want;return 0;}
static void check(int result,const char *what) {(void)result;(void)what;}
static int vkCreateImage(unsigned dev,const VkImageCreateInfo *ci,const void *p,unsigned *image) {
    (void)dev;(void)p;++creates;assert(ci->samples==4);
    if(failure==1 || ((ci->usage & VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT) && failure==5))return -2;
    *image=123;++images;return 0;
}
static void vkGetImageMemoryRequirements(unsigned dev,unsigned image,VkMemoryRequirements *req) {
    (void)dev;assert(image==123);req->memoryTypeBits=1;
}
static int mem_alloc(const VkMemoryRequirements *req,unsigned want,int linear,vk_mem *mem) {
    (void)req;(void)linear;
    if(failure==2 || (lazy_fail && (want & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT)))return 0;
    mem->mem=42;++memories;return 1;
}
static int vkBindImageMemory(unsigned dev,unsigned image,unsigned mem,unsigned off) {
    (void)dev;(void)image;(void)mem;(void)off;return failure==3?-2:0;
}
static int vkCreateImageView(unsigned dev,const VkImageViewCreateInfo *ci,const void *p,unsigned *view) {
    (void)dev;(void)p;assert(ci->image==123);if(failure==4)return -2;*view=7;return 0;
}
static void vkDestroyImage(unsigned dev,unsigned image,const void *p) {(void)dev;(void)p;assert(image==123);--images;}
static void mem_free_now(vk_mem *mem) {if(mem->mem)--memories;memset(mem,0,sizeof *mem);}
#include "live.h"
int main(void) {
    VkImageCreateInfo ci={0};
    for(failure=1;failure<=4;++failure) {
        vk_tex t={0};t.samples=1;
        assert(!ms_color_init(&t,&ci,4));
        assert(t.samples==1&&!t.ms_image&&!images&&!memories);
    }
    for(failure=0;failure<=5;failure+=5) {
        vk_tex t={0};t.samples=1;lazy_fail=1;
        assert(ms_color_init(&t,&ci,4)&&t.samples==4&&t.ms_view==7);
        vkDestroyImage(0,t.ms_image,NULL);mem_free_now(&t.ms_mem);
        assert(!images&&!memories);
    }
    puts("PASS explicit MSAA create/OOM/bind/view failures fail atomically; transient/lazy fallback retains 4x");
}
'''
        compile_probe('vulkan_msaa_failure', harness, {'live.h': live})
        create = function(self.vk, 'static int vk_image_create(')
        self.assertIn('tex_release(t);', create)
        self.assertNotIn('h5r_renderer_failed(', create)
        self.assertNotIn('failed: single sample', self.vk)
        create_probe = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <setjmp.h>
#include <string.h>
#define H5R_TEX_2D 1
#define LOGVK(...) ((void)0)
typedef struct { uint32_t pp[14]; } h5r_device;
typedef struct { unsigned samples,gpu,kind,width,height,depth,levels,render_target,depth_stencil,is_backbuffer;
    uint8_t swizzle[4];uint64_t bytes;void *backend; } h5r_image;
typedef struct { unsigned samples,msrtss,depth,is_bb;uint64_t counted; } vk_tex;
static struct { int ready; } V={1};
static struct { unsigned images;uint64_t image_bytes; } h5r_mem;
static unsigned released,success;
static int resolved;
static int h5r_gpu_block(unsigned gpu,uint32_t *bw,uint32_t *bh,uint32_t *bb) {
    (void)gpu;*bw=*bh=*bb=1;return 0;
}
static unsigned vk_format(unsigned gpu) {return gpu;}
static unsigned vk_raster_samples(unsigned n) {return n;}
static int msrtss_depth_tested(const h5r_device *d) {return d->pp[9]&&d->pp[10]==75;}
static int tex_init(vk_tex *t,int kind,unsigned format,unsigned w,unsigned h,unsigned d3,unsigned levels,
    const uint8_t *sw,int rt,int depth,int compressed,unsigned samples,int resolve_only) {
    (void)kind;(void)format;(void)w;(void)h;(void)d3;(void)levels;(void)sw;(void)rt;(void)compressed;resolved=resolve_only;
    t->samples=samples;t->depth=depth;return (int)success;
}
static void tex_release(vk_tex *t) {(void)t;++released;}
#include "create.h"
int main(void) {
    h5r_device d={0};h5r_image image={0};image.samples=4;image.width=image.height=64;
    /* The owning colour/depth transaction decides whether to retry both. */
    assert(!vk_image_create(&d,&image));
    assert(released==1&&!image.backend&&!h5r_mem.images);
    image.samples=1;assert(!vk_image_create(&d,&image)&&released==2);
    success=1;image.samples=4;assert(vk_image_create(&d,&image));
    assert(((vk_tex *)image.backend)->samples==4&&h5r_mem.images==1);
    free(image.backend);
    /* MSRTSS colour is allowed only beside the depth mapping the startup probe used. */
    d.pp[6]=1;d.pp[9]=1;d.pp[10]=75;assert(vk_image_create(&d,&image)&&resolved);free(image.backend);
    d.pp[10]=80;assert(vk_image_create(&d,&image)&&!resolved);free(image.backend);
    d.pp[9]=0;d.pp[10]=75;assert(vk_image_create(&d,&image)&&!resolved);free(image.backend);
    puts("PASS image-create failure releases storage and returns to the paired backbuffer transaction");
}
'''
        compile_probe('vulkan_msaa_create_failure', create_probe, {'create.h': create})


if __name__ == "__main__":
    unittest.main()
