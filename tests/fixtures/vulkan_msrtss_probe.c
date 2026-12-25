/* CPU mock of the calls made by the production startup probe. Raster coverage,
 * per-sample depth, resolve and LOAD reconstruction are independent of its oracle. */
#define VK_NO_PROTOTYPES 1
#include <vulkan/vulkan_core.h>
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define H5R_VK_DRIVER_TURNIP 1
enum { MSRTSS_COLOR = 1u, MSRTSS_DEPTH = 2u, SIZE = 840 };
#include "types.h"
static struct {
    VkDevice dev; VkPhysicalDevice phys; VkQueue queue; uint32_t queue_family;
    VkPhysicalDeviceProperties props; VkPhysicalDeviceMemoryProperties memprops;
    VkFormat depth_format; PFN_vkCreateRenderPass2 create_render_pass2;
    PFN_vkGetPhysicalDeviceFormatProperties2 get_format_properties2;
    VkResolveModeFlags depth_resolve_modes, stencil_resolve_modes;
    uint32_t msrtss_samples;
} V;
static int h5r_force_depth_pass;
#define PROP_VALUE_MAX 92
static const char *property = "";
static int driver_kind;
static int h5r_vk_driver_kind(void) { return driver_kind; }
static int __system_property_get(const char *name, char *out) {
    assert(!strcmp(name, "debug.homm5.h5r_msrtss")); strcpy(out, property); return (int)strlen(out);
}
static unsigned next_id, live, call, fail_at, mode, mock_samples = 4, mock_pass, draws, copies, logs;
static int optimal = 1;
static uint32_t supported = 6;
static VkImageLayout layout;
static char last_log[512];
static uint64_t now;
static const char *void_cache_dir(void) { return "."; }
static int marker_on_disk(void) { FILE *f = fopen("./msrtss.probe", "rb"); if (f) fclose(f); return f != NULL; }
static uint64_t h5r_now_ns(void) { now += 1000000; return now; }
static void log_message(const char *fmt, ...) {
    va_list args; va_start(args, fmt); vsnprintf(last_log, sizeof last_log, fmt, args); va_end(args); ++logs;
}
#define LOGVK log_message
typedef struct { int kind; void *map; size_t bytes; unsigned bound; VkImageCreateInfo ci; } object;
static object objects[4096];
#define ID(handle) ((unsigned)(uintptr_t)(handle))
#define HANDLE(type, n) ((type)(uintptr_t)(n))
static unsigned make(int kind) { assert(next_id + 1 < 4096); unsigned n = ++next_id; objects[n].kind = kind; ++live; return n; }
static void drop(unsigned n) { assert(n && objects[n].kind); objects[n].kind = 0; --live; }
static VkResult fault(void) { return ++call == fail_at ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_SUCCESS; }
static VkResult vkCreateImage(VkDevice d, const VkImageCreateInfo *ci, const void *a, VkImage *out) {
    VkResult r = fault(); if (r) return r;
    assert(ci->extent.width == SIZE && ci->extent.height == SIZE);
    if (ci->format == VK_FORMAT_R8G8B8A8_UNORM) {
        assert(ci->samples == 1 && (ci->flags & VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT));
        assert(ci->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    } else { mock_samples = ci->samples; assert(!(ci->flags & VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT)); }
    unsigned n = make(1); objects[n].ci = *ci; *out = HANDLE(VkImage, n); return VK_SUCCESS;
}
static void vkDestroyImage(VkDevice d, VkImage i, const void *a) { drop(ID(i)); }
static void vkGetImageMemoryRequirements(VkDevice d, VkImage i, VkMemoryRequirements *r) { r->size = 4096; r->alignment = 256; r->memoryTypeBits = 1; }
static VkResult vkAllocateMemory(VkDevice d, const VkMemoryAllocateInfo *ci, const void *a, VkDeviceMemory *out) {
    VkResult r = fault(); if (r) return r;
    /* type 0 is write-combined, type 1 cached: the read-back buffer must take the cached one when there is one */
    if (ci->allocationSize > 4096) assert(ci->memoryTypeIndex == (V.memprops.memoryTypeCount == 2 ? 1u : 0u));
    unsigned n = make(2); objects[n].bytes = (size_t)ci->allocationSize;
    objects[n].map = calloc(1, objects[n].bytes); assert(objects[n].map); *out = HANDLE(VkDeviceMemory, n); return VK_SUCCESS;
}
static void vkFreeMemory(VkDevice d, VkDeviceMemory m, const void *a) { free(objects[ID(m)].map); drop(ID(m)); }
static VkResult vkBindImageMemory(VkDevice d, VkImage i, VkDeviceMemory m, VkDeviceSize offset) { assert(!offset); return fault(); }
static VkResult vkCreateImageView(VkDevice d, const VkImageViewCreateInfo *ci, const void *a, VkImageView *out) {
    VkResult r = fault(); if (r) return r; unsigned n = make(3); objects[n].bound = ID(ci->image); *out = HANDLE(VkImageView, n); return 0;
}
static void vkDestroyImageView(VkDevice d, VkImageView i, const void *a) { drop(ID(i)); }
static VkResult vkCreateBuffer(VkDevice d, const VkBufferCreateInfo *ci, const void *a, VkBuffer *out) {
    VkResult r = fault(); if (r) return r; assert(ci->size == 2u * SIZE * SIZE * 4); *out = HANDLE(VkBuffer, make(4)); return 0;
}
static void vkDestroyBuffer(VkDevice d, VkBuffer b, const void *a) { drop(ID(b)); }
static void vkGetBufferMemoryRequirements(VkDevice d, VkBuffer b, VkMemoryRequirements *r) { r->size = 2u * SIZE * SIZE * 4; r->alignment = 256; r->memoryTypeBits = 3; }
static VkResult vkBindBufferMemory(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize offset) { objects[ID(b)].bound = ID(m); return fault(); }
static VkResult vkMapMemory(VkDevice d, VkDeviceMemory m, VkDeviceSize off, VkDeviceSize size, VkMemoryMapFlags f, void **out) {
    VkResult r = fault(); if (r) return r; *out = objects[ID(m)].map; return 0;
}
static VkResult VKAPI_CALL create_pass(VkDevice d, const VkRenderPassCreateInfo2 *ci, const VkAllocationCallbacks *a, VkRenderPass *out) {
    VkResult r = fault(); if (r) return r;
    assert(ci->attachmentCount == 2 && ci->subpassCount == 1 && ci->dependencyCount == 2);
    assert(ci->pAttachments[0].samples == 1 && (unsigned)ci->pAttachments[1].samples == mock_samples);
    assert(ci->pAttachments[0].storeOp == VK_ATTACHMENT_STORE_OP_STORE && ci->pAttachments[1].storeOp == VK_ATTACHMENT_STORE_OP_STORE);
    assert(ci->pAttachments[0].loadOp == ci->pAttachments[1].loadOp);
    const VkMultisampledRenderToSingleSampledInfoEXT *ms = ci->pSubpasses->pNext;
    assert(ms && ms->sType == VK_STRUCTURE_TYPE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_INFO_EXT && (unsigned)ms->rasterizationSamples == mock_samples);
    assert(!ci->pSubpasses->pResolveAttachments && ci->pSubpasses->pDepthStencilAttachment);
    unsigned n = make(5); objects[n].bound = (unsigned)ci->pAttachments[0].loadOp;
    *out = HANDLE(VkRenderPass, n); return 0;
}
static VkResult vkCreateRenderPass(VkDevice d, const VkRenderPassCreateInfo *ci, const void *a, VkRenderPass *out) { assert(!"explicit mock_pass in probe"); return -1; }
static void vkDestroyRenderPass(VkDevice d, VkRenderPass p, const void *a) { drop(ID(p)); }
#define CREATE(name, info, handle, kind) \
static VkResult vkCreate##name(VkDevice d, const info *ci, const void *a, handle *out) { \
    VkResult r = fault(); if (r) return r; *out = HANDLE(handle, make(kind)); return 0; }
#define DESTROY(name, handle) static void VKAPI_CALL vkDestroy##name(VkDevice d, handle h, const VkAllocationCallbacks *a) { drop(ID(h)); }
CREATE(Framebuffer, VkFramebufferCreateInfo, VkFramebuffer, 6)
CREATE(ShaderModule, VkShaderModuleCreateInfo, VkShaderModule, 7)
CREATE(PipelineLayout, VkPipelineLayoutCreateInfo, VkPipelineLayout, 8)
CREATE(CommandPool, VkCommandPoolCreateInfo, VkCommandPool, 9)
CREATE(Fence, VkFenceCreateInfo, VkFence, 10)
DESTROY(Framebuffer, VkFramebuffer)
DESTROY(ShaderModule, VkShaderModule)
DESTROY(PipelineLayout, VkPipelineLayout)
DESTROY(CommandPool, VkCommandPool)
DESTROY(Fence, VkFence)
DESTROY(Pipeline, VkPipeline)
static PFN_vkVoidFunction vkGetDeviceProcAddr(VkDevice d, const char *name) {
    if (mode == 7) return NULL;
    if (!strcmp(name, "vkDestroyCommandPool")) return (PFN_vkVoidFunction)vkDestroyCommandPool;
    if (!strcmp(name, "vkDestroyFence")) return (PFN_vkVoidFunction)vkDestroyFence;
    if (!strcmp(name, "vkDestroyPipelineLayout")) return (PFN_vkVoidFunction)vkDestroyPipelineLayout;
    return NULL;
}
static VkResult vkCreateGraphicsPipelines(VkDevice d, VkPipelineCache cache, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const void *a, VkPipeline *out) {
    VkResult r = fault(); if (r) return r;
    assert(n == 1 && (unsigned)ci->pMultisampleState->rasterizationSamples == mock_samples);
    assert(ci->pDepthStencilState->depthTestEnable && ci->pDepthStencilState->depthWriteEnable);
    assert(ci->pDepthStencilState->depthCompareOp == VK_COMPARE_OP_LESS);
    *out = HANDLE(VkPipeline, make(11)); return 0;
}
static VkResult vkAllocateCommandBuffers(VkDevice d, const VkCommandBufferAllocateInfo *ci, VkCommandBuffer *out) {
    VkResult r = fault(); if (r) return r; *out = HANDLE(VkCommandBuffer, 1); return 0;
}
static VkResult vkBeginCommandBuffer(VkCommandBuffer c, const VkCommandBufferBeginInfo *ci) { mock_pass = draws = copies = 0; layout = VK_IMAGE_LAYOUT_UNDEFINED; return fault(); }
static VkResult vkEndCommandBuffer(VkCommandBuffer c) { return fault(); }
static VkResult vkQueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo *ci, VkFence f) { assert(n == 1 && copies == 2 && draws == 4);
    assert(marker_on_disk());             /* a crash from here on must be remembered */
    if (mode == 8) return VK_ERROR_DEVICE_LOST;
    return fault(); }
static VkResult vkWaitForFences(VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t timeout) {
    assert(timeout >= 100000000 && timeout <= 1000000000); VkResult r = fault(); if (r) return r;
    return mode == 4 ? VK_TIMEOUT : mode == 5 ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}
static void VKAPI_CALL get_format(VkPhysicalDevice d, VkFormat f, VkFormatProperties2 *p) {
    VkSubpassResolvePerformanceQueryEXT *resolve = p->pNext; resolve->optimal = (VkBool32)optimal;
}
static VkResult vkGetPhysicalDeviceImageFormatProperties(VkPhysicalDevice d, VkFormat f, VkImageType t, VkImageTiling tiling,
    VkImageUsageFlags use, VkImageCreateFlags flags, VkImageFormatProperties *p) {
    memset(p, 0, sizeof *p); p->sampleCounts = flags ? 1u : supported; p->maxExtent = (VkExtent3D){4096,4096,1}; return 0;
}
static void vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice d, VkFormat f, VkFormatProperties *p) {
    memset(p, 0, sizeof *p); p->optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
}
static float depth_samples[SIZE * SIZE * 8];
static uint8_t colour_samples[SIZE * SIZE * 8][4], resolved[SIZE * SIZE * 4];
static float push_colour[4], push_z; static int push_small;
static void vkCmdBeginRenderPass(VkCommandBuffer c, const VkRenderPassBeginInfo *bi, VkSubpassContents contents) {
    assert(bi->renderArea.extent.width == SIZE && bi->renderArea.extent.height == SIZE);
    assert(objects[ID(bi->renderPass)].bound == (unsigned)(mock_pass ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR));
    if (!mock_pass) for (unsigned i = 0; i < SIZE * SIZE * mock_samples; ++i) {
        depth_samples[i] = bi->pClearValues[1].depthStencil.depth;
        for (unsigned j = 0; j < 4; ++j) colour_samples[i][j] = (uint8_t)(bi->pClearValues[0].color.float32[j] * 255);
    } else {
        assert(layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        for (unsigned i = 0; i < SIZE * SIZE; ++i) for (unsigned s = 0; s < mock_samples; ++s) {
            memcpy(colour_samples[i * mock_samples + s], resolved + i * 4, 4);
            if (mode == 3) depth_samples[i * mock_samples + s] = 1; /* broken depth LOAD */
        }
    }
    layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
}
static void vkCmdBindPipeline(VkCommandBuffer c, VkPipelineBindPoint point, VkPipeline p) {}
static void vkCmdPushConstants(VkCommandBuffer c, VkPipelineLayout p, VkShaderStageFlags stage, uint32_t off, uint32_t size, const void *data) {
    assert(!off && size == 24); memcpy(push_colour, data, 16); memcpy(&push_z, (const uint8_t *)data + 16, 4); memcpy(&push_small, (const uint8_t *)data + 20, 4);
}
static void vkCmdDraw(VkCommandBuffer c, uint32_t n, uint32_t instances, uint32_t first, uint32_t base) {
    assert(n == 3 && instances == 1 && !first && !base); ++draws;
    const float xy4[4][2] = {{.375f,.125f},{.875f,.375f},{.125f,.625f},{.625f,.875f}};
    const float xy2[2][2] = {{.75f,.75f},{.25f,.25f}};
    const float xy8[8][2] = {{.5625f,.3125f},{.4375f,.6875f},{.8125f,.5625f},{.3125f,.1875f},
                             {.1875f,.8125f},{.0625f,.4375f},{.6875f,.9375f},{.9375f,.0625f}};
    float low = push_small ? 630.f : 105.f, high = push_small ? 1365.f : (float)SIZE;
    for (unsigned y = 0; y < SIZE; ++y) for (unsigned x = 0; x < SIZE; ++x) for (unsigned s = 0; s < mock_samples; ++s) {
        const float *xy = mock_samples == 2 ? xy2[s] : mock_samples == 4 ? xy4[s] : xy8[s];
        float px = (float)x + xy[0], py = (float)y + xy[1];
        unsigned i = (y * SIZE + x) * mock_samples + s;
        if (px < low || py < low || px + py >= high || push_z >= depth_samples[i]) continue;
        depth_samples[i] = push_z;
        for (unsigned j = 0; j < 4; ++j) colour_samples[i][j] = (uint8_t)(push_colour[j] * 255);
    }
}
static void vkCmdEndRenderPass(VkCommandBuffer c) {
    for (unsigned i = 0; i < SIZE * SIZE; ++i) for (unsigned j = 0; j < 4; ++j) {
        unsigned sum = 0; for (unsigned s = 0; s < mock_samples; ++s) sum += colour_samples[i * mock_samples + s][j];
        resolved[i * 4 + j] = (uint8_t)((sum + mock_samples / 2) / mock_samples);
    }
    ++mock_pass;
}
static void vkCmdPipelineBarrier(VkCommandBuffer c, VkPipelineStageFlags src, VkPipelineStageFlags dst, VkDependencyFlags flags,
    uint32_t nm, const VkMemoryBarrier *m, uint32_t nb, const VkBufferMemoryBarrier *b, uint32_t ni, const VkImageMemoryBarrier *i) {
    if (ni) { assert(i->oldLayout == layout); layout = i->newLayout; }
}
static void vkCmdCopyImageToBuffer(VkCommandBuffer c, VkImage i, VkImageLayout l, VkBuffer b, uint32_t n, const VkBufferImageCopy *copy) {
    assert(layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL && l == layout && n == 1); ++copies;
    uint8_t *dest = (uint8_t *)objects[objects[ID(b)].bound].map + copy->bufferOffset;
    memcpy(dest, resolved, sizeof resolved);
    if (mode == 1) memset(dest, 0, sizeof resolved); /* advertised but black */
    if (mode == 2) dest[(100 * SIZE + 100) * 4] = 255; /* wrong interior colour */
    if (mode == 6 && mock_pass == 2) memset(dest, 0, sizeof resolved); /* colour LOAD lost */
}
#include "live.h"
#include "h5r_vk_msrtss.h"
#include "property.h"
static void reset(void) {
    assert(!live && !msrtss_pending); remove("./msrtss.probe"); next_id = call = fail_at = logs = mode = 0; supported = 6; optimal = 1;
    memset(&V, 0, sizeof V); V.create_render_pass2 = create_pass; V.get_format_properties2 = get_format;
    V.depth_format = VK_FORMAT_D24_UNORM_S8_UINT;
    V.props.limits.framebufferColorSampleCounts = V.props.limits.framebufferDepthSampleCounts = V.props.limits.framebufferStencilSampleCounts = 6;
    V.props.limits.sampledImageDepthSampleCounts = 6;
    V.memprops.memoryTypeCount = 2; V.memprops.memoryTypes[0].propertyFlags = 7; V.memprops.memoryTypes[1].propertyFlags = 15;
}
int main(void) {
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    const char *reason;
    driver_kind = 0; property = ""; assert(property_policy(&reason));
    driver_kind = 1; assert(!property_policy(&reason) && strstr(reason,"Turnip"));
    property = "1"; assert(property_policy(&reason));
    property = "0"; assert(!property_policy(&reason) && !strcmp(reason,"property 0"));
    driver_kind = 0; assert(!property_policy(&reason));
    property = "unexpected"; assert(property_policy(&reason));
    driver_kind = 1; assert(!property_policy(&reason));
    property = ""; driver_kind = 0;
    reset(); assert(!msrtss_policy(1,0) && msrtss_policy(1,1) && msrtss_policy(0,0) && msrtss_policy(2,0));
    msrtss_initialize("unused", 0); assert(V.msrtss_samples == 6 && !live && logs == 1);
    unsigned success_calls = call / 2; assert(success_calls > 20); /* 2x and 4x beside the D24S8 mapping */
    reset(); V.memprops.memoryTypeCount = 1; msrtss_initialize("unused", 0); assert(V.msrtss_samples == 6 && !live);
    reset(); V.depth_format = VK_FORMAT_D32_SFLOAT_S8_UINT; msrtss_initialize("unused", 0); assert(V.msrtss_samples == 6 && !live);
    reset(); V.depth_format = VK_FORMAT_UNDEFINED; msrtss_initialize("unused", 0); assert(!V.msrtss_samples && !call);
    for (unsigned bad = 1; bad <= 7; ++bad) {
        reset(); mode = bad; msrtss_initialize("unused", 0);
        assert(!V.msrtss_samples && logs == 1);
        assert(strstr(last_log,"ms:") && strstr(last_log,"explicit MSAA"));
        if (bad == 4) assert(strstr(last_log,"fence timeout"));
        if (bad == 5) assert(strstr(last_log,"(-4)"));
        if (bad == 3 || bad == 6) assert(strstr(last_log,"LOAD colour/depth"));
        if (bad == 4 || bad == 5) { assert(msrtss_pending && live); msrtss_probe_retire(); }
        assert(!live);
    }
    /* A hang, a lost device or a crash keeps the marker: the same driver starts with explicit storage. */
    for (unsigned bad = 4; bad <= 8; bad += bad == 5 ? 3 : 1) {
        reset(); V.props.driverVersion = 7; mode = bad; msrtss_initialize("unused", 0);
        assert(!V.msrtss_samples && marker_on_disk()); msrtss_probe_retire(); assert(!live);
        mode = call = 0; msrtss_initialize("unused", 0);
        assert(!call && !V.msrtss_samples && marker_on_disk() && strstr(last_log, "did not finish"));
        V.props.driverVersion = 8; msrtss_initialize("unused", 0);      /* another driver probes */
        assert(call && V.msrtss_samples == 6 && !marker_on_disk());
    }
    reset(); mode = 4; msrtss_initialize("unused", 0); msrtss_probe_retire(); assert(marker_on_disk());
    mode = 0; msrtss_initialize("unused", 1); assert(V.msrtss_samples == 6 && !marker_on_disk());      /* property 1 */
    reset(); mode = 1; msrtss_initialize("unused", 0); assert(!V.msrtss_samples && !marker_on_disk()); /* wrong pixels: probe again */
    /* Fault every fallible Vulkan call, including Submit and Wait. */
    for (unsigned at = 1; at <= success_calls; ++at) {
        reset(); fail_at = at; msrtss_initialize("unused", 0); assert(!V.msrtss_samples && logs == 1);
        assert(strstr(last_log,"(-2)") && strstr(last_log,"explicit MSAA"));
        if (msrtss_pending) msrtss_probe_retire(); assert(!live);
    }
    reset(); supported = 4; msrtss_initialize("unused", 0); assert(V.msrtss_samples == 4);
    reset(); supported = 8;
    V.props.limits.framebufferColorSampleCounts = V.props.limits.framebufferDepthSampleCounts = V.props.limits.framebufferStencilSampleCounts = 8;
    V.props.limits.sampledImageDepthSampleCounts = 8;
    msrtss_initialize("unused", 0); assert(!V.msrtss_samples && !call);      /* the games never ask for 8x */
    reset(); V.create_render_pass2 = NULL; msrtss_initialize("property 0", 0);
    assert(!call && !V.msrtss_samples && strstr(last_log,"property 0") && logs == 1);
    reset(); optimal = 0; msrtss_initialize("unused", 0); assert(!call && !V.msrtss_samples);
    puts("PASS real probe: 2x/4x, cached and uncached read-back; black/colour/depth-LOAD/colour-LOAD; all API faults; timeout quarantine; crash marker; Turnip/property policy; promotion/default");
    return 0;
}
