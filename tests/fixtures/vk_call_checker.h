/* A checker of the Vulkan calls the renderer makes through its function table (h5r_vk): the PC has no validation
 * layer. It wraps the entries after vkCreateDevice and follows
 *   - the layout of every image, in execution order (command buffers are replayed at vkQueueSubmit): the old layout
 *     of a barrier, a pass's initial layout, the layout a descriptor names;
 *   - memory and execution dependencies of colour images: a write has to be made visible to the stage and access
 *     that use it next, a transition has to wait for the reads before it (barriers and subpass dependencies);
 *   - lifetimes: images, views, framebuffers, descriptor sets and pools, command pools and memory that a submission
 *     without a signalled fence, or the commands being recorded, still use;
 *   - a draw's pipeline against the pass (formats, samples), its textures against the pass's attachments, usages.
 * Simplified: one queue, whole images (vkCmdBlitImage's levels are not followed), depth images by layout only. */
#ifndef VK_CALL_CHECKER_H
#define VK_CALL_CHECKER_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static h5r_vk_api vkr;                      /* the driver's own functions */
static int vkc_errors, vkc_checks;
static uint64_t vkc_submits, vkc_completed;    /* submissions made; known to be finished */
static uint64_t vkc_next(void) { return vkc_submits + 1u; }

typedef struct {
    VkImage h; VkDeviceMemory mem; uint32_t w, hgt, levels; VkFormat format; VkImageUsageFlags usage;
    int alive, atlas, number;
    int dropped;                            /* a pass ended without storing it: its contents are undefined */
    uint64_t use;                           /* the submission that uses it last */
    VkImageLayout layout;
    VkPipelineStageFlags write_stage, vis_stage, read_stage; VkAccessFlags write_access, vis_access;
} vkc_image;
typedef struct { VkImageView h; int image, alive; uint64_t use; } vkc_view;
typedef struct { VkFramebuffer h; int view[3], count, alive; uint64_t use; } vkc_fb;
typedef struct { VkRenderPass h; VkAttachmentDescription at[3]; uint32_t count; int color, depth, resolve; VkSubpassDependency dep[2]; uint32_t deps; } vkc_pass;
typedef struct { VkPipeline h; int pass; } vkc_pipe;
typedef struct { VkDescriptorSet h; VkDescriptorPool pool; int alive, count, view[24]; VkImageLayout layout[24]; uint64_t use; } vkc_set;
enum { VKC_BARRIER, VKC_BEGIN, VKC_END, VKC_DRAW, VKC_COPY_IN, VKC_COPY_OUT, VKC_BLIT };
typedef struct {
    int kind, image, image2, pass, fb, set, count, images[24]; VkImageLayout layouts[24], old, new_;
    VkPipelineStageFlags ss, ds; VkAccessFlags sa, da;
} vkc_op;
typedef struct { VkCommandBuffer h; vkc_op *ops; int count, cap, pass, fb, set, pipe, secondary; } vkc_cb;
static int vkc_secondaries, vkc_depth_loads, vkc_depth_stores, vkc_depth_drops;      /* secondary buffers executed; depth attachments of executed passes */

#define VKC_TABLE(T, NAME, N) static T NAME[N]; static int NAME##_count;
VKC_TABLE(vkc_image, vkc_images, 4096) VKC_TABLE(vkc_view, vkc_views, 8192) VKC_TABLE(vkc_fb, vkc_fbs, 4096)
VKC_TABLE(vkc_pass, vkc_passes, 256) VKC_TABLE(vkc_pipe, vkc_pipes, 1024) VKC_TABLE(vkc_set, vkc_sets, 65536) VKC_TABLE(vkc_cb, vkc_cbs, 128)
static struct { VkFence h; uint64_t submit; } vkc_fences[64];
static int vkc_fence_count;

/* Handles are used again after their object is destroyed: the newest entry counts. */
#define VKC_FIND(NAME, H) ({ int i_ = NAME##_count - 1; while (i_ >= 0 && NAME[i_].h != (H)) --i_; i_; })
#define VKC_NEW(NAME) ({ if (NAME##_count == (int)(sizeof NAME / sizeof *NAME)) { fprintf(stderr, "checker table " #NAME " full\n"); exit(9); } \
    memset(&NAME[NAME##_count], 0, sizeof *NAME); NAME##_count++; })

/* What the atlas goes through: distinct transitions with their masks, counted. */
static struct { char text[260]; int count; } vkc_trace[64];
static int vkc_trace_count, vkc_atlas_draws, vkc_atlas_reads, vkc_atlases;
static void vkc_note(const char *text)
{
    for (int i = 0; i < vkc_trace_count; ++i) if (!strcmp(vkc_trace[i].text, text)) { ++vkc_trace[i].count; return; }
    if (vkc_trace_count < 64) { snprintf(vkc_trace[vkc_trace_count].text, sizeof vkc_trace[0].text, "%s", text); vkc_trace[vkc_trace_count++].count = 1; }
}
#define VKC_ERROR(...) do { if (vkc_errors++ < 12) { printf("VK ERROR (submission %llu): ", (unsigned long long)vkc_next()); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define VKC_CHECK(ok, ...) do { ++vkc_checks; if (!(ok)) VKC_ERROR(__VA_ARGS__); } while (0)
static const char *vkc_layout(VkImageLayout l)
{
    return l == 0 ? "UNDEFINED" : l == 2 ? "COLOR_ATTACHMENT" : l == 3 ? "DEPTH_ATTACHMENT" : l == 5 ? "SHADER_READ" : l == 6 ? "TRANSFER_SRC" :
        l == 7 ? "TRANSFER_DST" : "OTHER";
}
static const char *vkc_name(int i)
{
    static char text[4][64]; static int at; char *t = text[at++ & 3];
    snprintf(t, 64, "%s %d (%ux%u)", vkc_images[i].atlas ? "atlas" : "image", vkc_images[i].number, vkc_images[i].w, vkc_images[i].hgt);
    return t;
}

/* --------------------------------------------------------------- execution */
enum { VKC_DEPTH_USAGE = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT };
static VkPipelineStageFlags vkc_stages(VkPipelineStageFlags s) { return s & (VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT) ? ~0u : s; }

static void vkc_sync(int index, VkPipelineStageFlags ss, VkAccessFlags sa, VkPipelineStageFlags ds, VkAccessFlags da, int transition, const char *what)
{
    vkc_image *m = &vkc_images[index];
    if (m->usage & VKC_DEPTH_USAGE) return;
    ss = vkc_stages(ss); ds = vkc_stages(ds);
    int ready = !m->write_stage || ((m->write_stage & ss) && !(m->write_access & ~sa)) || (m->vis_stage & ss && !m->write_access);
    if (transition) {
        VKC_CHECK(ready, "%s: %s does not wait for the last write (stage %X access %X, waits for %X %X)", vkc_name(index), what, m->write_stage,
            m->write_access, ss, sa);
        VKC_CHECK(!(m->read_stage & ~ss), "%s: %s does not wait for reads in stages %X (waits for %X)", vkc_name(index), what, m->read_stage, ss);
        m->read_stage = 0;
        m->write_stage = ds; m->write_access = 0;       /* the transition's own write is available */
        m->vis_stage = ds; m->vis_access = da;
    } else if (ready) { m->vis_stage |= ds; m->vis_access |= da; if (!(m->read_stage & ~ss)) m->read_stage = 0; }
}
static void vkc_use(int index, VkPipelineStageFlags stage, VkAccessFlags access, int write, const char *what)
{
    vkc_image *m = &vkc_images[index];
    if (m->usage & VKC_DEPTH_USAGE) return;
    VKC_CHECK(!m->write_stage || ((m->vis_stage & stage) && (m->vis_access & access) == access),
        "%s: %s (stage %X access %X) without a barrier after the last write (visible to %X %X)", vkc_name(index), what, stage, access, m->vis_stage, m->vis_access);
    if (write) {
        VKC_CHECK(!m->read_stage, "%s: %s over reads in stages %X that nothing waits for", vkc_name(index), what, m->read_stage);
        m->write_stage = stage; m->write_access = access & (VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
        m->vis_stage = 0; m->vis_access = 0;
    } else m->read_stage |= stage;
}
static void vkc_attachment(const vkc_op *o, int a, int begin)
{
    const vkc_pass *p = &vkc_passes[o->pass];
    if (a < 0) return;
    int image = vkc_views[vkc_fbs[o->fb].view[a]].image, depth = a == p->depth;
    vkc_image *m = &vkc_images[image];
    VkImageLayout inside = depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    char text[260];
    if (begin) {
        VKC_CHECK(m->alive, "pass begins with destroyed %s", vkc_name(image));
        VkImageLayout from = p->at[a].initialLayout;
        VKC_CHECK(from == VK_IMAGE_LAYOUT_UNDEFINED || from == m->layout, "%s is in layout %s, the pass expects %s", vkc_name(image), vkc_layout(m->layout), vkc_layout(from));
        VKC_CHECK(from != VK_IMAGE_LAYOUT_UNDEFINED || p->at[a].loadOp != VK_ATTACHMENT_LOAD_OP_LOAD, "%s: LOAD from UNDEFINED", vkc_name(image));
        if (m->atlas) {
            snprintf(text, sizeof text, "pass begin: %s -> %s, load %s, waits for stages %X access %X, before %X %X", vkc_layout(from), vkc_layout(inside),
                p->at[a].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD ? "LOAD" : p->at[a].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "CLEAR" : "DONT_CARE",
                p->dep[0].srcStageMask, p->dep[0].srcAccessMask, p->dep[0].dstStageMask, p->dep[0].dstAccessMask);
            vkc_note(text);
        }
        vkc_sync(image, p->dep[0].srcStageMask, p->dep[0].srcAccessMask, p->dep[0].dstStageMask, p->dep[0].dstAccessMask, from != inside, "the pass's first transition");
        if (depth) {
            VKC_CHECK(!m->dropped || p->at[a].loadOp != VK_ATTACHMENT_LOAD_OP_LOAD, "%s: a pass loads a depth that was dropped", vkc_name(image));
            VKC_CHECK(!m->dropped || p->at[a].loadOp != VK_ATTACHMENT_LOAD_OP_DONT_CARE, "%s: a pass goes on with a depth that was dropped", vkc_name(image));
            vkc_depth_loads += p->at[a].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD;
        }
        m->layout = inside;
        vkc_use(image, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
            (p->at[a].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD ? VK_ACCESS_COLOR_ATTACHMENT_READ_BIT : 0), 1, "drawing into it");
    } else {
        VkImageLayout to = p->at[a].finalLayout;
        m->dropped = p->at[a].storeOp != VK_ATTACHMENT_STORE_OP_STORE;
        if (depth) { vkc_depth_stores += !m->dropped; vkc_depth_drops += m->dropped; }
        else VKC_CHECK(!m->dropped, "%s: a colour that is not stored", vkc_name(image));
        if (m->atlas) {
            snprintf(text, sizeof text, "pass end: %s -> %s, store %s, waits for stages %X access %X, before %X %X", vkc_layout(inside), vkc_layout(to),
                p->at[a].storeOp == VK_ATTACHMENT_STORE_OP_STORE ? "STORE" : "DONT_CARE", p->dep[1].srcStageMask, p->dep[1].srcAccessMask,
                p->dep[1].dstStageMask, p->dep[1].dstAccessMask);
            vkc_note(text);
        }
        if (p->deps > 1) vkc_sync(image, p->dep[1].srcStageMask, p->dep[1].srcAccessMask, p->dep[1].dstStageMask, p->dep[1].dstAccessMask, to != inside, "the pass's last transition");
        else vkc_sync(image, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, ~0u, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, to != inside, "the pass's last transition");
        m->layout = to;
    }
}
static void vkc_run(vkc_cb *cb)
{
    for (int i = 0; i < cb->count; ++i) {
        const vkc_op *o = &cb->ops[i];
        switch (o->kind) {
        case VKC_BARRIER: {
            vkc_image *m = &vkc_images[o->image];
            VKC_CHECK(m->alive, "barrier on destroyed %s", vkc_name(o->image));
            VKC_CHECK(o->old == VK_IMAGE_LAYOUT_UNDEFINED || o->old == m->layout || o->count, "%s is in layout %s, the barrier says %s", vkc_name(o->image),
                vkc_layout(m->layout), vkc_layout(o->old));
            if (m->atlas) {
                char text[260];
                snprintf(text, sizeof text, "barrier: %s -> %s, waits for stages %X access %X, before %X %X", vkc_layout(o->old), vkc_layout(o->new_), o->ss, o->sa, o->ds, o->da);
                vkc_note(text);
            }
            vkc_sync(o->image, o->ss, o->sa, o->ds, o->da, o->old != o->new_, "a transition");
            m->layout = o->new_;
            break; }
        case VKC_BEGIN: {
            const vkc_pass *p = &vkc_passes[o->pass];
            vkc_attachment(o, p->color, 1); vkc_attachment(o, p->depth, 1); vkc_attachment(o, p->resolve, 1);
            break; }
        case VKC_END: {
            const vkc_pass *p = &vkc_passes[o->pass];
            vkc_attachment(o, p->color, 0); vkc_attachment(o, p->depth, 0); vkc_attachment(o, p->resolve, 0);
            break; }
        case VKC_DRAW:
            for (int k = 0; k < o->count; ++k) {
                vkc_image *m = &vkc_images[o->images[k]];
                VKC_CHECK(m->alive, "a draw samples destroyed %s", vkc_name(o->images[k]));
                VKC_CHECK(!m->dropped, "a draw samples the dropped %s", vkc_name(o->images[k]));
                VKC_CHECK(m->layout == o->layouts[k], "a draw samples %s in layout %s, the descriptor says %s", vkc_name(o->images[k]), vkc_layout(m->layout), vkc_layout(o->layouts[k]));
                vkc_use(o->images[k], VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT, 0, "sampling it");
                if (m->atlas) ++vkc_atlas_reads;
            }
            if (vkc_images[vkc_views[vkc_fbs[o->fb].view[0]].image].atlas) ++vkc_atlas_draws;
            break;
        case VKC_COPY_IN: vkc_use(o->image, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, 0, "a copy into it");
            vkc_images[o->image].write_stage = VK_PIPELINE_STAGE_TRANSFER_BIT; vkc_images[o->image].write_access = VK_ACCESS_TRANSFER_WRITE_BIT;
            VKC_CHECK(vkc_images[o->image].layout == o->old, "copy into %s in layout %s", vkc_name(o->image), vkc_layout(vkc_images[o->image].layout));
            break;
        case VKC_COPY_OUT: VKC_CHECK(!vkc_images[o->image].dropped, "a copy out of the dropped %s", vkc_name(o->image));
            vkc_use(o->image, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT, 0, "a copy out of it");
            VKC_CHECK(vkc_images[o->image].layout == o->old, "copy from %s in layout %s", vkc_name(o->image), vkc_layout(vkc_images[o->image].layout));
            break;
        default: break;
        }
    }
    cb->count = 0;
}

/* --------------------------------------------------------------- recording */
static vkc_op *vkc_record(VkCommandBuffer h, vkc_cb **out)
{
    int i = VKC_FIND(vkc_cbs, h);
    if (i < 0) { i = VKC_NEW(vkc_cbs); vkc_cbs[i].h = h; vkc_cbs[i].pass = vkc_cbs[i].set = vkc_cbs[i].pipe = -1; }
    vkc_cb *cb = &vkc_cbs[i];
    if (cb->count == cb->cap) { cb->cap = cb->cap ? cb->cap * 2 : 256; cb->ops = (vkc_op *)realloc(cb->ops, (size_t)cb->cap * sizeof *cb->ops); }
    vkc_op *o = &cb->ops[cb->count];
    memset(o, 0, sizeof *o);
    *out = cb;
    return o;
}
static void vkc_touch(int image) { if (image >= 0) vkc_images[image].use = vkc_next(); }

static VkResult w_CreateImage(VkDevice dev, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *out)
{
    int atlas = ci->extent.height == 2048 && ci->extent.width >= 2048 && (ci->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    if (atlas && vkc_fail_image) { ++vkc_failed; return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
    VkResult r = vkr.CreateImage(dev, ci, a, out);
    if (r != VK_SUCCESS) return r;
    int i = VKC_NEW(vkc_images);
    vkc_image *m = &vkc_images[i];
    m->h = *out; m->w = ci->extent.width; m->hgt = ci->extent.height; m->levels = ci->mipLevels; m->format = ci->format; m->usage = ci->usage;
    m->alive = 1; m->layout = ci->initialLayout; m->number = i; m->atlas = atlas;
    vkc_atlases += atlas;
    return r;
}
static VkResult w_BindImageMemory(VkDevice dev, VkImage h, VkDeviceMemory mem, VkDeviceSize off)
{
    int i = VKC_FIND(vkc_images, h);
    if (i >= 0) vkc_images[i].mem = mem;
    return vkr.BindImageMemory(dev, h, mem, off);
}
static VkResult w_AllocateMemory(VkDevice dev, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *a, VkDeviceMemory *out)
{
    if (vkc_fail_memory && ai->allocationSize >= 2048u * 2048u * 4u && vkc_images_count && vkc_images[vkc_images_count - 1].atlas &&
        !vkc_images[vkc_images_count - 1].mem) { ++vkc_failed; return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
    return vkr.AllocateMemory(dev, ai, a, out);
}
static void w_FreeMemory(VkDevice dev, VkDeviceMemory mem, const VkAllocationCallbacks *a)
{
    for (int i = 0; i < vkc_images_count; ++i)
        VKC_CHECK(!(vkc_images[i].alive && vkc_images[i].mem == mem), "memory of the live %s is freed", vkc_name(i));
    vkr.FreeMemory(dev, mem, a);
}
static void w_DestroyImage(VkDevice dev, VkImage h, const VkAllocationCallbacks *a)
{
    int i = VKC_FIND(vkc_images, h);
    if (i >= 0) {
        VKC_CHECK(vkc_images[i].use <= vkc_completed, "%s is destroyed, submission %llu still uses it (%llu are finished)", vkc_name(i),
            (unsigned long long)vkc_images[i].use, (unsigned long long)vkc_completed);
        vkc_images[i].alive = 0; vkc_images[i].h = VK_NULL_HANDLE;
    }
    vkr.DestroyImage(dev, h, a);
}
static VkResult w_CreateImageView(VkDevice dev, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *a, VkImageView *out)
{
    VkResult r = vkr.CreateImageView(dev, ci, a, out);
    if (r == VK_SUCCESS) { int i = VKC_NEW(vkc_views); vkc_views[i].h = *out; vkc_views[i].image = VKC_FIND(vkc_images, ci->image); vkc_views[i].alive = 1; }
    return r;
}
static void w_DestroyImageView(VkDevice dev, VkImageView h, const VkAllocationCallbacks *a)
{
    int i = VKC_FIND(vkc_views, h);
    if (i >= 0) { VKC_CHECK(vkc_views[i].use <= vkc_completed, "a view of %s is destroyed while in use", vkc_name(vkc_views[i].image)); vkc_views[i].alive = 0; vkc_views[i].h = VK_NULL_HANDLE; }
    vkr.DestroyImageView(dev, h, a);
}
static VkResult w_CreateFramebuffer(VkDevice dev, const VkFramebufferCreateInfo *ci, const VkAllocationCallbacks *a, VkFramebuffer *out)
{
    VkResult r = vkr.CreateFramebuffer(dev, ci, a, out);
    if (r != VK_SUCCESS) return r;
    int i = VKC_NEW(vkc_fbs);
    vkc_fbs[i].h = *out; vkc_fbs[i].count = (int)ci->attachmentCount; vkc_fbs[i].alive = 1;
    for (uint32_t k = 0; k < ci->attachmentCount; ++k) {
        int v = vkc_fbs[i].view[k] = VKC_FIND(vkc_views, ci->pAttachments[k]);
        VKC_CHECK(v >= 0 && vkc_images[vkc_views[v].image].usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VKC_DEPTH_USAGE), "a framebuffer of an image without the usage");
        VKC_CHECK(v >= 0 && ci->width <= vkc_images[vkc_views[v].image].w && ci->height <= vkc_images[vkc_views[v].image].hgt, "a framebuffer larger than its image");
    }
    return r;
}
static void w_DestroyFramebuffer(VkDevice dev, VkFramebuffer h, const VkAllocationCallbacks *a)
{
    int i = VKC_FIND(vkc_fbs, h);
    if (i >= 0) { VKC_CHECK(vkc_fbs[i].use <= vkc_completed, "a framebuffer is destroyed while in use"); vkc_fbs[i].h = VK_NULL_HANDLE; }
    vkr.DestroyFramebuffer(dev, h, a);
}
static VkResult w_CreateRenderPass(VkDevice dev, const VkRenderPassCreateInfo *ci, const VkAllocationCallbacks *a, VkRenderPass *out)
{
    VkResult r = vkr.CreateRenderPass(dev, ci, a, out);
    if (r != VK_SUCCESS) return r;
    int i = VKC_NEW(vkc_passes);
    vkc_pass *p = &vkc_passes[i];
    const VkSubpassDescription *s = ci->pSubpasses;
    p->h = *out; p->count = ci->attachmentCount; p->color = p->depth = p->resolve = -1;
    memcpy(p->at, ci->pAttachments, ci->attachmentCount * sizeof *p->at);
    if (s->colorAttachmentCount) p->color = (int)s->pColorAttachments->attachment;
    if (s->pDepthStencilAttachment) p->depth = (int)s->pDepthStencilAttachment->attachment;
    if (s->pResolveAttachments) p->resolve = (int)s->pResolveAttachments->attachment;
    p->deps = ci->dependencyCount;
    for (uint32_t k = 0; k < ci->dependencyCount && k < 2; ++k) p->dep[ci->pDependencies[k].srcSubpass == VK_SUBPASS_EXTERNAL ? 0 : 1] = ci->pDependencies[k];
    return r;
}
static uint32_t vkc_bindings = 32;           /* the device's maxVertexInputBindings */
static int vkc_moved;                        /* pipelines that asked for a binding above 15 */
static void w_CmdBindVertexBuffers(VkCommandBuffer h, uint32_t first, uint32_t n, const VkBuffer *b, const VkDeviceSize *o)
{
    vkr.CmdBindVertexBuffers(h, first, n, b, o);
}
static VkResult w_CreateGraphicsPipelines(VkDevice dev, VkPipelineCache cache, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *out)
{
    int pass = VKC_FIND(vkc_passes, ci->renderPass);
    const VkSpecializationInfo *spec = ci->pStages[1].pSpecializationInfo;
    int filter = -1;
    for (uint32_t k = 0; spec && k < spec->mapEntryCount; ++k)
        if (spec->pMapEntries[k].constantID == 22) memcpy(&filter, (const char *)spec->pData + spec->pMapEntries[k].offset, 4);
    if ((vkc_fail_fill && filter > 1 && pass >= 0 && vkc_passes[pass].depth < 0) || (vkc_fail_read && (filter & 7) == 1)) {
        ++vkc_failed; *out = VK_NULL_HANDLE; return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
    /* Vulkan promises only bindings 0..15 (maxVertexInputBindings); SwiftShader has no more and indexes past its table. */
    for (uint32_t k = 0; k < ci->pVertexInputState->vertexBindingDescriptionCount; ++k)
        if (ci->pVertexInputState->pVertexBindingDescriptions[k].binding > 15) { ++vkc_moved; VKC_ERROR("pipeline: vertex binding %u, Vulkan guarantees 0..15", ci->pVertexInputState->pVertexBindingDescriptions[k].binding); }
    VkResult r = vkr.CreateGraphicsPipelines(dev, cache, n, ci, a, out);
    if (r == VK_SUCCESS) { int i = VKC_NEW(vkc_pipes); vkc_pipes[i].h = *out; vkc_pipes[i].pass = pass; }
    return r;
}
static VkResult w_AllocateDescriptorSets(VkDevice dev, const VkDescriptorSetAllocateInfo *ai, VkDescriptorSet *out)
{
    VkResult r = vkr.AllocateDescriptorSets(dev, ai, out);
    if (r == VK_SUCCESS) { int i = VKC_NEW(vkc_sets); vkc_sets[i].h = *out; vkc_sets[i].pool = ai->descriptorPool; vkc_sets[i].alive = 1; }
    return r;
}
static VkResult w_ResetDescriptorPool(VkDevice dev, VkDescriptorPool pool, VkDescriptorPoolResetFlags f)
{
    for (int i = 0; i < vkc_sets_count; ++i) if (vkc_sets[i].alive && vkc_sets[i].pool == pool) {
        VKC_CHECK(vkc_sets[i].use <= vkc_completed, "a descriptor pool is reset, submission %llu still uses a set", (unsigned long long)vkc_sets[i].use);
        vkc_sets[i].alive = 0; vkc_sets[i].h = VK_NULL_HANDLE;
    }
    return vkr.ResetDescriptorPool(dev, pool, f);
}
static void w_UpdateDescriptorSets(VkDevice dev, uint32_t n, const VkWriteDescriptorSet *w, uint32_t c, const VkCopyDescriptorSet *cp)
{
    int i = n ? VKC_FIND(vkc_sets, w[0].dstSet) : -1;
    if (i >= 0) {
        VKC_CHECK(vkc_sets[i].use <= vkc_completed, "a descriptor set is rewritten, submission %llu still uses it", (unsigned long long)vkc_sets[i].use);
        vkc_sets[i].count = 0;
        for (uint32_t k = 0; k < n; ++k) if (w[k].pImageInfo) {
            int v = VKC_FIND(vkc_views, w[k].pImageInfo->imageView);
            VKC_CHECK(v >= 0 && vkc_views[v].alive, "a descriptor names a destroyed view");
            VKC_CHECK(v < 0 || vkc_images[vkc_views[v].image].usage & VK_IMAGE_USAGE_SAMPLED_BIT, "a sampled image without the usage");
            vkc_sets[i].view[vkc_sets[i].count] = v; vkc_sets[i].layout[vkc_sets[i].count++] = w[k].pImageInfo->imageLayout;
        }
    }
    vkr.UpdateDescriptorSets(dev, n, w, c, cp);
}
static void w_CmdPipelineBarrier(VkCommandBuffer h, VkPipelineStageFlags ss, VkPipelineStageFlags ds, VkDependencyFlags f, uint32_t mn, const VkMemoryBarrier *m,
    uint32_t bn, const VkBufferMemoryBarrier *b, uint32_t in, const VkImageMemoryBarrier *im)
{
    for (uint32_t k = 0; k < in; ++k) {
        vkc_cb *cb; vkc_op *o = vkc_record(h, &cb);
        VKC_CHECK(cb->pass < 0, "a barrier inside a render pass");
        o->kind = VKC_BARRIER; o->image = VKC_FIND(vkc_images, im[k].image); o->old = im[k].oldLayout; o->new_ = im[k].newLayout;
        o->ss = ss; o->ds = ds; o->sa = im[k].srcAccessMask; o->da = im[k].dstAccessMask;
        if (o->image < 0) { VKC_ERROR("a barrier on an unknown image"); continue; }
        o->count = im[k].subresourceRange.levelCount != vkc_images[o->image].levels;      /* one level of several: its layout is not followed */
        vkc_touch(o->image);
        ++cb->count;
    }
    vkr.CmdPipelineBarrier(h, ss, ds, f, mn, m, bn, b, in, im);
}
static VkPipeline vkc_bound;
static void w_CmdBeginRenderPass(VkCommandBuffer h, const VkRenderPassBeginInfo *bi, VkSubpassContents c)
{
    vkc_cb *cb; vkc_op *o = vkc_record(h, &cb);
    o->kind = VKC_BEGIN; o->pass = cb->pass = VKC_FIND(vkc_passes, bi->renderPass); o->fb = cb->fb = VKC_FIND(vkc_fbs, bi->framebuffer);
    if (o->pass < 0 || o->fb < 0) { printf("a pass without a render pass or framebuffer\n"); exit(9); }
    VKC_CHECK(vkc_fbs[o->fb].count == (int)vkc_passes[o->pass].count, "a framebuffer of %d attachments in a pass of %u", vkc_fbs[o->fb].count, vkc_passes[o->pass].count);
    vkc_fbs[o->fb].use = vkc_next();
    for (int k = 0; k < vkc_fbs[o->fb].count; ++k) {
        int v = vkc_fbs[o->fb].view[k];
        VKC_CHECK(vkc_images[vkc_views[v].image].format == vkc_passes[o->pass].at[k].format, "an attachment of another format than the pass");
        VKC_CHECK(bi->renderArea.extent.width <= vkc_images[vkc_views[v].image].w && bi->renderArea.extent.height <= vkc_images[vkc_views[v].image].hgt, "a render area larger than the image");
        vkc_views[v].use = vkc_next(); vkc_touch(vkc_views[v].image);
    }
    cb->pipe = -1; ++cb->count;
    vkr.CmdBeginRenderPass(h, bi, c);
}
/* A secondary buffer of a render pass: its draws are checked against the pass it inherits and run where it is executed. */
static VkResult w_BeginCommandBuffer(VkCommandBuffer h, const VkCommandBufferBeginInfo *bi)
{
    if (bi->pInheritanceInfo && bi->flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT) {
        vkc_cb *cb; vkc_record(h, &cb);
        VKC_CHECK(!cb->count, "a secondary buffer begins again before it was executed");
        cb->secondary = 1; cb->count = 0; cb->set = cb->pipe = -1; vkc_bound = VK_NULL_HANDLE;
        cb->pass = VKC_FIND(vkc_passes, bi->pInheritanceInfo->renderPass); cb->fb = VKC_FIND(vkc_fbs, bi->pInheritanceInfo->framebuffer);
    }
    return vkr.BeginCommandBuffer(h, bi);
}
static void w_CmdExecuteCommands(VkCommandBuffer h, uint32_t n, const VkCommandBuffer *b)
{
    for (uint32_t i = 0; i < n; ++i) {
        int from = VKC_FIND(vkc_cbs, b[i]);
        vkc_cb *cb; vkc_record(h, &cb);
        if (from < 0 || !vkc_cbs[from].secondary) { printf("an executed buffer that is not a secondary one\n"); exit(9); }
        VKC_CHECK(cb->pass >= 0 && cb->fb == vkc_cbs[from].fb, "a secondary buffer is executed in another pass than it was recorded for");
        for (int k = 0; k < vkc_cbs[from].count; ++k) {
            vkc_cb *to; vkc_op *o = vkc_record(h, &to);
            VKC_CHECK(vkc_cbs[from].ops[k].kind == VKC_DRAW, "a secondary buffer of a pass holds something else than draws");
            *o = vkc_cbs[from].ops[k]; ++to->count;
        }
        vkc_cbs[from].count = 0; ++vkc_secondaries;
        cb = &vkc_cbs[VKC_FIND(vkc_cbs, h)];
        cb->set = cb->pipe = -1; vkc_bound = VK_NULL_HANDLE;           /* the state of the executing buffer is undefined now */
    }
    vkr.CmdExecuteCommands(h, n, b);
}
static void w_CmdEndRenderPass(VkCommandBuffer h)
{
    vkc_cb *cb; vkc_op *o = vkc_record(h, &cb);
    VKC_CHECK(cb->pass >= 0, "the end of no pass");
    o->kind = VKC_END; o->pass = cb->pass; o->fb = cb->fb; cb->pass = -1; ++cb->count;
    vkr.CmdEndRenderPass(h);
}
static void w_CmdBindDescriptorSets(VkCommandBuffer h, VkPipelineBindPoint p, VkPipelineLayout l, uint32_t first, uint32_t n, const VkDescriptorSet *s, uint32_t dn, const uint32_t *d)
{
    vkc_cb *cb; vkc_record(h, &cb);
    cb->set = VKC_FIND(vkc_sets, s[0]);
    if (cb->set >= 0) vkc_sets[cb->set].use = vkc_next();
    vkr.CmdBindDescriptorSets(h, p, l, first, n, s, dn, d);
}
static void w_CmdBindPipeline(VkCommandBuffer h, VkPipelineBindPoint p, VkPipeline pipe)
{
    vkc_cb *cb; vkc_record(h, &cb);
    cb->pipe = VKC_FIND(vkc_pipes, pipe); vkc_bound = pipe;
    vkr.CmdBindPipeline(h, p, pipe);
}
static void vkc_draw(VkCommandBuffer h)
{
    vkc_cb *cb; vkc_op *o = vkc_record(h, &cb);
    VKC_CHECK(cb->pass >= 0 && cb->set >= 0, "a draw outside a pass or without descriptors");
    if (cb->pass < 0 || cb->set < 0) return;
    if (cb->pipe < 0) cb->pipe = VKC_FIND(vkc_pipes, vkc_bound);      /* bound before this pass began: still bound */
    const vkc_pass *p = &vkc_passes[cb->pass];
    const vkc_pass *q = cb->pipe >= 0 && vkc_pipes[cb->pipe].pass >= 0 ? &vkc_passes[vkc_pipes[cb->pipe].pass] : NULL;
    VKC_CHECK(q && q->count == p->count && (q->color < 0) == (p->color < 0) && (q->depth < 0) == (p->depth < 0), "a pipeline for other attachments than the pass has");
    for (uint32_t k = 0; q && k < p->count && k < q->count; ++k)
        VKC_CHECK(q->at[k].format == p->at[k].format && q->at[k].samples == p->at[k].samples, "a pipeline for another format or sample count");
    const vkc_set *s = &vkc_sets[cb->set];
    o->kind = VKC_DRAW; o->fb = cb->fb; o->count = s->count;
    for (int k = 0; k < s->count; ++k) {
        VKC_CHECK(vkc_views[s->view[k]].alive, "a draw with a destroyed view of %s", vkc_name(vkc_views[s->view[k]].image));
        o->images[k] = vkc_views[s->view[k]].image; o->layouts[k] = s->layout[k];
        vkc_views[s->view[k]].use = vkc_next(); vkc_touch(o->images[k]);
        for (int a = 0; a < vkc_fbs[cb->fb].count; ++a)
            VKC_CHECK(vkc_views[vkc_fbs[cb->fb].view[a]].image != o->images[k], "a draw samples the image it draws into");
    }
    ++cb->count;
}
static void w_CmdDraw(VkCommandBuffer h, uint32_t a, uint32_t b, uint32_t c, uint32_t d) { vkc_draw(h); vkr.CmdDraw(h, a, b, c, d); }
static void w_CmdDrawIndexed(VkCommandBuffer h, uint32_t a, uint32_t b, uint32_t c, int32_t d, uint32_t e) { vkc_draw(h); vkr.CmdDrawIndexed(h, a, b, c, d, e); }
static void w_CmdCopyBufferToImage(VkCommandBuffer h, VkBuffer b, VkImage i, VkImageLayout l, uint32_t n, const VkBufferImageCopy *r)
{
    vkc_cb *cb; vkc_op *o = vkc_record(h, &cb);
    o->kind = VKC_COPY_IN; o->image = VKC_FIND(vkc_images, i); o->old = l; vkc_touch(o->image); ++cb->count;
    vkr.CmdCopyBufferToImage(h, b, i, l, n, r);
}
static void w_CmdCopyImageToBuffer(VkCommandBuffer h, VkImage i, VkImageLayout l, VkBuffer b, uint32_t n, const VkBufferImageCopy *r)
{
    vkc_cb *cb; vkc_op *o = vkc_record(h, &cb);
    o->kind = VKC_COPY_OUT; o->image = VKC_FIND(vkc_images, i); o->old = l; vkc_touch(o->image); ++cb->count;
    vkr.CmdCopyImageToBuffer(h, i, l, b, n, r);
}
static void w_CmdBlitImage(VkCommandBuffer h, VkImage s, VkImageLayout sl, VkImage t, VkImageLayout tl, uint32_t n, const VkImageBlit *r, VkFilter f)
{
    vkc_cb *cb; vkc_record(h, &cb);
    vkc_touch(VKC_FIND(vkc_images, s)); int i = VKC_FIND(vkc_images, t); vkc_touch(i);
    if (s != t) {
        vkc_op *o = &cb->ops[cb->count++]; o->kind = VKC_COPY_OUT; o->image = VKC_FIND(vkc_images, s); o->old = sl;
        o = vkc_record(h, &cb); o->kind = VKC_COPY_IN; o->image = i; o->old = tl; ++cb->count;
    }
    vkr.CmdBlitImage(h, s, sl, t, tl, n, r, f);
}
static VkResult w_ResetCommandPool(VkDevice dev, VkCommandPool p, VkCommandPoolResetFlags f) { return vkr.ResetCommandPool(dev, p, f); }

static VkResult w_QueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence fence)
{
    VkResult r = vkr.QueueSubmit(q, n, si, fence);
    if (r != VK_SUCCESS) return r;
    for (uint32_t s = 0; s < n; ++s)
        for (uint32_t k = 0; k < si[s].commandBufferCount; ++k) { int i = VKC_FIND(vkc_cbs, si[s].pCommandBuffers[k]); if (i >= 0) vkc_run(&vkc_cbs[i]); }
    ++vkc_submits;
    int i = 0;
    while (i < vkc_fence_count && vkc_fences[i].h != fence) ++i;
    if (i == vkc_fence_count) vkc_fences[vkc_fence_count++].h = fence;
    vkc_fences[i].submit = vkc_submits;
    return r;
}
static void vkc_signalled(VkFence f)
{
    for (int i = 0; i < vkc_fence_count; ++i) if (vkc_fences[i].h == f && vkc_fences[i].submit > vkc_completed) vkc_completed = vkc_fences[i].submit;
}
static VkResult w_GetFenceStatus(VkDevice dev, VkFence f)
{
    /* the slowest GPU the rules allow: a fence that nobody waits for is not signalled */
    if (vkc_slow) return VK_NOT_READY;
    VkResult r = vkr.GetFenceStatus(dev, f);
    if (r == VK_SUCCESS) vkc_signalled(f);
    return r;
}
static VkResult w_WaitForFences(VkDevice dev, uint32_t n, const VkFence *f, VkBool32 all, uint64_t t)
{
    VkResult r = vkr.WaitForFences(dev, n, f, all, t);
    if (r == VK_SUCCESS) for (uint32_t i = 0; i < n; ++i) vkc_signalled(f[i]);
    return r;
}
static VkResult w_DeviceWaitIdle(VkDevice dev)
{
    VkResult r = vkr.DeviceWaitIdle(dev);
    if (r == VK_SUCCESS) vkc_completed = vkc_submits;
    return r;
}
static void vkc_install(void)
{
    vkr = h5r_vk;
#define W(name) h5r_vk.name = w_##name;
    W(CreateImage) W(BindImageMemory) W(AllocateMemory) W(FreeMemory) W(DestroyImage) W(CreateImageView) W(DestroyImageView) W(CreateFramebuffer)
    W(DestroyFramebuffer) W(CreateRenderPass) W(CreateGraphicsPipelines) W(AllocateDescriptorSets) W(ResetDescriptorPool) W(UpdateDescriptorSets)
    W(CmdPipelineBarrier) W(CmdBeginRenderPass) W(CmdEndRenderPass) W(CmdBindDescriptorSets) W(CmdBindPipeline) W(CmdDraw) W(CmdDrawIndexed)
    W(CmdCopyBufferToImage) W(CmdCopyImageToBuffer) W(CmdBlitImage) W(ResetCommandPool) W(QueueSubmit) W(GetFenceStatus) W(WaitForFences) W(DeviceWaitIdle) W(CmdBindVertexBuffers)
    W(BeginCommandBuffer) W(CmdExecuteCommands)
#undef W
}
#endif
