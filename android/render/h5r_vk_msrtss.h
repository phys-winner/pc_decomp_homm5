/* Startup-only, no result on disk (only msrtss_marker): a driver update must earn MSRTSS again.
 * h5r_vk_msrtss_spv.h is generated with glslc -O --target-env=vulkan1.0 from:
 * vertex:
 * #version 450
 * layout(push_constant) uniform Push { vec4 colour; float z; int small; } p;
 * layout(location=0) flat out vec4 colour;
 * void main() {
 *   const vec2 xy[6] = vec2[6](vec2(-.75,-.75),vec2(.75,-.75),vec2(-.75,.75),
 *                              vec2(.5,.5),vec2(.75,.5),vec2(.5,.75));
 *   gl_Position = vec4(xy[gl_VertexIndex + p.small * 3],p.z,1);
 *   colour = p.colour;
 * }
 * fragment:
 * #version 450
 * layout(location=0) flat in vec4 colour;
 * layout(location=0) out vec4 result;
 * void main() { result = colour; }
 */
#include "h5r_vk_msrtss_spv.h"

/* 4x colour + D24S8 takes 21.5 MiB of tile memory at this size, more than the 12-18 MiB of Adreno 830/840:
 * one bin would not prove the resolve, store and load between tiles. A multiple of 8 keeps the triangles'
 * corners on pixel corners (NDC -.75, .5 and .75 are 1/8, 3/4 and 7/8 of it). */
enum { MSRTSS_TEST_SIZE = 840, MSRTSS_TEST_BYTES = MSRTSS_TEST_SIZE * MSRTSS_TEST_SIZE * 4 };
/* Reached only by a stuck GPU: a correct driver must not lose MSRTSS to a cold clock or a busy start. */
#define MSRTSS_TEST_WAIT_NS UINT64_C(500000000)

static int msrtss_policy(int kind, int force)
{
    return kind != H5R_VK_DRIVER_TURNIP || force;
}

/* Pixel-centre oracle. A two-pixel boundary band permits sample-position and
 * UNORM resolve rounding differences, but never black, wrong channels or alpha.
 * Interior pixels prove the clear, draw, preserved colour and depth rejection. */
static int msrtss_pixels(const uint8_t *pixels, int continued)
{
    enum { LO = MSRTSS_TEST_SIZE / 8, SMALL = MSRTSS_TEST_SIZE * 3 / 4,
           MAIN_EDGE = MSRTSS_TEST_SIZE - 1, SMALL_EDGE = MSRTSS_TEST_SIZE * 13 / 8 - 1 };
    unsigned partial = 0;
    for (int y = 0; y < MSRTSS_TEST_SIZE; ++y) for (int x = 0; x < MSRTSS_TEST_SIZE; ++x) {
        const uint8_t *p = pixels + ((size_t)y * MSRTSS_TEST_SIZE + x) * 4;
        int main_dist = x - LO;
        if (y - LO < main_dist) main_dist = y - LO;
        if (MAIN_EDGE - x - y < main_dist) main_dist = MAIN_EDGE - x - y;
        int small_dist = x - SMALL;
        if (y - SMALL < small_dist) small_dist = y - SMALL;
        if (SMALL_EDGE - x - y < small_dist) small_dist = SMALL_EDGE - x - y;
        int small = continued && small_dist >= -2;
        int edge = small ? small_dist <= 2 : main_dist >= -2 && main_dist <= 2;
        int inside = small ? small_dist > 2 : main_dist > 2;
        int r = small && inside ? 255 : 0, g = inside ? 255 : 0, b = inside ? 0 : 255;
        if (p[3] < 253) return 0;
        if (edge) {
            if (abs((int)p[1] + p[2] - 255) > 2 || abs((int)p[0] - (small ? p[1] : 0)) > 2) return 0;
            partial += p[1] > 2 && p[1] < 253;
        } else if (abs((int)p[0] - r) > 2 || abs((int)p[1] - g) > 2 || abs((int)p[2] - b) > 2) return 0;
    }
    return partial != 0;
}

typedef struct msrtss_probe {
    PFN_vkDestroyCommandPool destroy_pool;
    PFN_vkDestroyFence destroy_fence;
    PFN_vkDestroyPipelineLayout destroy_layout;
    VkImage images[2]; VkImageView views[2]; VkDeviceMemory memory[3];
    VkBuffer buffer; VkCommandPool pool; VkCommandBuffer cb; VkFence fence;
    VkRenderPass passes[3]; VkFramebuffer fb;
    VkShaderModule shaders[2]; VkPipelineLayout layout; VkPipeline pipeline;
    uint8_t *map, *pixels;
} msrtss_probe;

/* A fence timeout does not cancel a submission. Retain everything it references
 * until shutdown's existing idle/device-lost boundary; never wait-idle here. */
static msrtss_probe *msrtss_pending;
static int msrtss_stuck;         /* a case hung or lost the device */

static void msrtss_probe_free(msrtss_probe *p)
{
    if (!p) return;
    if (p->pool) p->destroy_pool(V.dev, p->pool, NULL);
    if (p->fence) p->destroy_fence(V.dev, p->fence, NULL);
    if (p->pipeline) vkDestroyPipeline(V.dev, p->pipeline, NULL);
    if (p->layout) p->destroy_layout(V.dev, p->layout, NULL);
    for (int i = 0; i < 2; ++i) if (p->shaders[i]) vkDestroyShaderModule(V.dev, p->shaders[i], NULL);
    if (p->fb) vkDestroyFramebuffer(V.dev, p->fb, NULL);
    for (int i = 0; i < 3; ++i) if (p->passes[i]) vkDestroyRenderPass(V.dev, p->passes[i], NULL);
    for (int i = 0; i < 2; ++i) {
        if (p->views[i]) vkDestroyImageView(V.dev, p->views[i], NULL);
        if (p->images[i]) vkDestroyImage(V.dev, p->images[i], NULL);
    }
    if (p->buffer) vkDestroyBuffer(V.dev, p->buffer, NULL);
    /* FreeMemory also implicitly unmaps this dedicated allocation. */
    for (int i = 0; i < 3; ++i) if (p->memory[i]) vkFreeMemory(V.dev, p->memory[i], NULL);
    free(p->pixels);
    free(p);
}

static void msrtss_probe_retire(void)
{
    msrtss_probe_free(msrtss_pending);
    msrtss_pending = NULL;
}

static VkResult msrtss_probe_memory(const VkMemoryRequirements *req, VkMemoryPropertyFlags flags, VkDeviceMemory *memory)
{
    int type = find_type(req->memoryTypeBits, flags);
    if (type < 0) return VK_ERROR_FEATURE_NOT_PRESENT;
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    ai.allocationSize = req->size; ai.memoryTypeIndex = (uint32_t)type;
    return vkAllocateMemory(V.dev, &ai, NULL, memory);
}

static void msrtss_probe_draw(msrtss_probe *p, float r, float g, float b, float z, int small)
{
    struct { float colour[4], z; int32_t small; } push = { { r, g, b, 1 }, z, small };
    vkCmdPushConstants(p->cb, p->layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof push, &push);
    vkCmdDraw(p->cb, 3, 1, 0, 0);
}

/* One format/count case, sharing the game's render_pass_create descriptions and
 * dependencies, including its compatible LOAD pass. No production error callbacks. */
static int msrtss_probe_case(uint32_t samples, VkFormat depth, char *reason, size_t cap)
{
    msrtss_probe *p = calloc(1, sizeof *p);
    if (!p) { snprintf(reason, cap, "probe allocation failed"); return 0; }
    VkResult result = VK_SUCCESS;
    const char *step = "allocation";
    int submitted = 0, complete = 0, valid = 0;
#define MSRTSS_TRY(call) do { step = #call; result = (call); if (result != VK_SUCCESS) goto done; } while (0)
    p->destroy_pool = (PFN_vkDestroyCommandPool)vkGetDeviceProcAddr(V.dev, "vkDestroyCommandPool");
    p->destroy_fence = (PFN_vkDestroyFence)vkGetDeviceProcAddr(V.dev, "vkDestroyFence");
    p->destroy_layout = (PFN_vkDestroyPipelineLayout)vkGetDeviceProcAddr(V.dev, "vkDestroyPipelineLayout");
    if (!p->destroy_pool || !p->destroy_fence || !p->destroy_layout) {
        step = "probe cleanup entry points unavailable"; result = VK_ERROR_EXTENSION_NOT_PRESENT; goto done;
    }
    VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ci.imageType = VK_IMAGE_TYPE_2D; ci.extent = (VkExtent3D){ MSRTSS_TEST_SIZE, MSRTSS_TEST_SIZE, 1 };
    ci.mipLevels = ci.arrayLayers = 1; ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    for (int i = 0; i < 2; ++i) {
        ci.format = i ? depth : VK_FORMAT_R8G8B8A8_UNORM;
        ci.flags = i ? 0 : VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT;
        ci.samples = i ? (VkSampleCountFlagBits)samples : VK_SAMPLE_COUNT_1_BIT;
        ci.usage = i ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (i && depth_sampled(depth, samples)) ci.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
        MSRTSS_TRY(vkCreateImage(V.dev, &ci, NULL, &p->images[i]));
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(V.dev, p->images[i], &req);
        MSRTSS_TRY(msrtss_probe_memory(&req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &p->memory[i]));
        MSRTSS_TRY(vkBindImageMemory(V.dev, p->images[i], p->memory[i], 0));
        VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        vi.image = p->images[i]; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = ci.format;
        vi.subresourceRange.aspectMask = i ? VK_IMAGE_ASPECT_DEPTH_BIT |
            (format_has_stencil(depth) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0) : VK_IMAGE_ASPECT_COLOR_BIT;
        vi.subresourceRange.levelCount = vi.subresourceRange.layerCount = 1;
        MSRTSS_TRY(vkCreateImageView(V.dev, &vi, NULL, &p->views[i]));
    }
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.size = 2u * MSRTSS_TEST_BYTES; bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    MSRTSS_TRY(vkCreateBuffer(V.dev, &bci, NULL, &p->buffer));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(V.dev, p->buffer, &req);
    /* The first coherent type is uncached on Mali and Adreno. The oracle reads every byte: take cached
     * memory where it is coherent too, and compare a copy made with wide loads in any case. */
    VkMemoryPropertyFlags host_flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if (find_type(req.memoryTypeBits, host_flags | VK_MEMORY_PROPERTY_HOST_CACHED_BIT) >= 0)
        host_flags |= VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    MSRTSS_TRY(msrtss_probe_memory(&req, host_flags, &p->memory[2]));
    MSRTSS_TRY(vkBindBufferMemory(V.dev, p->buffer, p->memory[2], 0));
    MSRTSS_TRY(vkMapMemory(V.dev, p->memory[2], 0, VK_WHOLE_SIZE, 0, (void **)&p->map));
    memset(p->map, 0x5a, 2u * MSRTSS_TEST_BYTES);
    p->pixels = malloc(2u * MSRTSS_TEST_BYTES);
    if (!p->pixels) { step = "probe allocation failed"; result = VK_ERROR_OUT_OF_HOST_MEMORY; goto done; }

    vk_rp_key k = { 0 };
    k.cfmt = VK_FORMAT_R8G8B8A8_UNORM; k.dfmt = depth; k.samples = samples; k.msrtss = MSRTSS_COLOR;
    k.cload = k.dload = VK_ATTACHMENT_LOAD_OP_CLEAR;
    k.cfinal = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; k.dfinal = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    MSRTSS_TRY(render_pass_create(&k, &p->passes[0]));
    k.cload = k.dload = VK_ATTACHMENT_LOAD_OP_LOAD; k.cinit = k.cfinal; k.dinit = k.dfinal;
    MSRTSS_TRY(render_pass_create(&k, &p->passes[1]));
    /* Same compatibility key used by compat_pass and game pipeline creation. */
    MSRTSS_TRY(render_pass_create(&k, &p->passes[2]));
    VkFramebufferCreateInfo fci = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
    fci.renderPass = p->passes[2]; fci.attachmentCount = 2; fci.pAttachments = p->views;
    fci.width = fci.height = MSRTSS_TEST_SIZE; fci.layers = 1;
    MSRTSS_TRY(vkCreateFramebuffer(V.dev, &fci, NULL, &p->fb));
    for (int i = 0; i < 2; ++i) {
        VkShaderModuleCreateInfo sci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        sci.codeSize = i ? sizeof msrtss_frag : sizeof msrtss_vert; sci.pCode = i ? msrtss_frag : msrtss_vert;
        MSRTSS_TRY(vkCreateShaderModule(V.dev, &sci, NULL, &p->shaders[i]));
    }
    VkPushConstantRange push = { VK_SHADER_STAGE_VERTEX_BIT, 0, 24 };
    VkPipelineLayoutCreateInfo lci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    lci.pushConstantRangeCount = 1; lci.pPushConstantRanges = &push;
    MSRTSS_TRY(vkCreatePipelineLayout(V.dev, &lci, NULL, &p->layout));
    VkPipelineShaderStageCreateInfo stages[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, p->shaders[0], "main", NULL },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, p->shaders[1], "main", NULL }
    };
    VkPipelineVertexInputStateCreateInfo vertex = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo assembly = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport vp = { 0, 0, MSRTSS_TEST_SIZE, MSRTSS_TEST_SIZE, 0, 1 };
    VkRect2D rect = { { 0, 0 }, { MSRTSS_TEST_SIZE, MSRTSS_TEST_SIZE } };
    VkPipelineViewportStateCreateInfo viewport = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    viewport.viewportCount = viewport.scissorCount = 1; viewport.pViewports = &vp; viewport.pScissors = &rect;
    VkPipelineRasterizationStateCreateInfo raster = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    raster.polygonMode = VK_POLYGON_MODE_FILL; raster.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo multi = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    multi.rasterizationSamples = (VkSampleCountFlagBits)samples;
    VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    ds.depthTestEnable = ds.depthWriteEnable = VK_TRUE; ds.depthCompareOp = VK_COMPARE_OP_LESS;
    VkPipelineColorBlendAttachmentState blend = { 0 }; blend.colorWriteMask = 15;
    VkPipelineColorBlendStateCreateInfo colour = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    colour.attachmentCount = 1; colour.pAttachments = &blend;
    VkGraphicsPipelineCreateInfo pci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    pci.stageCount = 2; pci.pStages = stages; pci.pVertexInputState = &vertex; pci.pInputAssemblyState = &assembly;
    pci.pViewportState = &viewport; pci.pRasterizationState = &raster; pci.pMultisampleState = &multi;
    pci.pDepthStencilState = &ds; pci.pColorBlendState = &colour; pci.layout = p->layout; pci.renderPass = p->passes[2];
    MSRTSS_TRY(vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &pci, NULL, &p->pipeline));
    VkCommandPoolCreateInfo pool = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT; pool.queueFamilyIndex = V.queue_family;
    MSRTSS_TRY(vkCreateCommandPool(V.dev, &pool, NULL, &p->pool));
    VkCommandBufferAllocateInfo ai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    ai.commandPool = p->pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1;
    MSRTSS_TRY(vkAllocateCommandBuffers(V.dev, &ai, &p->cb));
    VkFenceCreateInfo fi = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    MSRTSS_TRY(vkCreateFence(V.dev, &fi, NULL, &p->fence));
    VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    MSRTSS_TRY(vkBeginCommandBuffer(p->cb, &begin));
    for (int pass = 0; pass < 2; ++pass) {
        VkClearValue clears[2] = { { .color = { .float32 = { 0, 0, 1, 1 } } }, { .depthStencil = { 1, 0 } } };
        VkRenderPassBeginInfo bi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
        bi.renderPass = p->passes[pass]; bi.framebuffer = p->fb; bi.renderArea = rect;
        bi.clearValueCount = 2; bi.pClearValues = clears;
        vkCmdBeginRenderPass(p->cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(p->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p->pipeline);
        if (!pass) msrtss_probe_draw(p, 0, 1, 0, .25f, 0);
        /* Rejected both in the original pass and against depth loaded after it. */
        msrtss_probe_draw(p, 1, 0, 0, .75f, 0);
        if (pass) msrtss_probe_draw(p, 1, 1, 0, .5f, 1);
        vkCmdEndRenderPass(p->cb);
        VkImageMemoryBarrier barrier = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT; barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = p->images[0]; barrier.subresourceRange = (VkImageSubresourceRange){ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        vkCmdPipelineBarrier(p->cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, NULL, 0, NULL, 1, &barrier);
        VkBufferImageCopy copy = { 0 };
        copy.bufferOffset = (VkDeviceSize)pass * MSRTSS_TEST_BYTES;
        copy.imageSubresource = (VkImageSubresourceLayers){ VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        copy.imageExtent = (VkExtent3D){ MSRTSS_TEST_SIZE, MSRTSS_TEST_SIZE, 1 };
        vkCmdCopyImageToBuffer(p->cb, p->images[0], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, p->buffer, 1, &copy);
        if (!pass) {
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            vkCmdPipelineBarrier(p->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                0, 0, NULL, 0, NULL, 1, &barrier);
        }
    }
    VkMemoryBarrier host = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT };
    vkCmdPipelineBarrier(p->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, NULL, 0, NULL);
    MSRTSS_TRY(vkEndCommandBuffer(p->cb));
    VkSubmitInfo submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    submit.commandBufferCount = 1; submit.pCommandBuffers = &p->cb;
    MSRTSS_TRY(vkQueueSubmit(V.queue, 1, &submit, p->fence));
    submitted = 1;
    MSRTSS_TRY(vkWaitForFences(V.dev, 1, &p->fence, VK_TRUE, MSRTSS_TEST_WAIT_NS));
    complete = 1;
    memcpy(p->pixels, p->map, 2u * MSRTSS_TEST_BYTES);
    step = "clear/draw/depth readback";
    if (!msrtss_pixels(p->pixels, 0)) goto done;
    step = "LOAD colour/depth readback";
    if (!msrtss_pixels(p->pixels + MSRTSS_TEST_BYTES, 1)) goto done;
    valid = 1;
done:
    if (!valid) snprintf(reason, cap, "%ux depth %d: %s (%d)", samples, (int)depth,
        result == VK_TIMEOUT ? "fence timeout" : step, (int)result);
    if (result == VK_ERROR_DEVICE_LOST || (submitted && !complete)) msrtss_stuck = 1;
    if (submitted && !complete) msrtss_pending = p;
    else msrtss_probe_free(p);
#undef MSRTSS_TRY
    return valid;
}

/* A driver that crashes, hangs or loses the device in the probe would fail every start, although explicit
 * MSAA works with it. The marker is on disk only while a probe runs, so a start that finds the one of its own
 * driver keeps explicit storage. A driver update, a cleared cache folder or property 1 probes again. */
typedef struct msrtss_driver { uint32_t vendor, device, version; uint8_t uuid[VK_UUID_SIZE]; } msrtss_driver;

static int msrtss_marker(char *path, size_t cap, msrtss_driver *id)
{
    memset(id, 0, sizeof *id);
    id->vendor = V.props.vendorID; id->device = V.props.deviceID; id->version = V.props.driverVersion;
    memcpy(id->uuid, V.props.pipelineCacheUUID, sizeof id->uuid);
    const char *dir = void_cache_dir();
    if (!dir || (size_t)snprintf(path, cap, "%s/msrtss.probe", dir) >= cap) { path[0] = 0; return 0; }
    msrtss_driver old;
    FILE *f = fopen(path, "rb");
    int same = f && fread(&old, sizeof old, 1, f) == 1 && !memcmp(&old, id, sizeof old);
    if (f) fclose(f);
    return same;
}

static void msrtss_initialize(const char *unavailable, int force)
{
    char marker[1200] = "";
    msrtss_driver id;
    msrtss_stuck = 0;
    uint64_t start = h5r_now_ns();
    char reason[224]; snprintf(reason, sizeof reason, "%s", unavailable);
    uint32_t passed = 0;
    if (V.create_render_pass2) {
        VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        ci.format = VK_FORMAT_R8G8B8A8_UNORM; ci.imageType = VK_IMAGE_TYPE_2D; ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.extent = (VkExtent3D){ MSRTSS_TEST_SIZE, MSRTSS_TEST_SIZE, 1 };
        ci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (msrtss_marker(marker, sizeof marker, &id) && !force) {
            snprintf(reason, sizeof reason, "an earlier self-test did not finish with this driver");
            marker[0] = 0;
            goto done;
        }
        snprintf(reason, sizeof reason, "no eligible 2x/4x format/count");
        FILE *f = marker[0] ? fopen(marker, "wb") : NULL;
        if (f) { fwrite(&id, sizeof id, 1, f); fclose(f); }
        /* h5r_msaa_count answers the games' FSAA option with 2 or 4 samples and their depth buffer is D24S8
         * (msrtss_depth_tested); everything else keeps explicit storage and costs no start-up time. */
        for (uint32_t samples = 2; samples <= 4; samples *= 2) {
            if (!V.depth_format || !msrtss_supported(&ci, samples, 0, 0)) continue;
            if (!(V.props.limits.framebufferColorSampleCounts & V.props.limits.framebufferDepthSampleCounts &
                    V.props.limits.framebufferStencilSampleCounts & samples)) continue;
            VkImageFormatProperties props;
            if (vkGetPhysicalDeviceImageFormatProperties(V.phys, V.depth_format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, 0, &props) != VK_SUCCESS || !(props.sampleCounts & samples)) continue;
            if (!msrtss_probe_case(samples, V.depth_format, reason, sizeof reason)) { passed = 0; goto done; }
            passed |= samples;
        }
    }
done:
    if (marker[0] && !msrtss_stuck) remove(marker);
    V.msrtss_samples = passed;
    LOGVK("MSRTSS self-test %.2f ms: %s (samples %X%s%s)", (double)(h5r_now_ns() - start) / 1e6,
        passed ? "pass" : reason, passed, passed ? "" : "; explicit MSAA", msrtss_pending ? "; probe retained in flight" : "");
}
