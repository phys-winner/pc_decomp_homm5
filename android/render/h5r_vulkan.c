/* Vulkan 1.0 backend of the native renderers (Painkiller's pkr_vulkan.c,
 * wiki note 23, generalised for the Direct3D 9 surface Heroes V uses).
 *
 * Programs come from the build-time library: the game's shaders and the
 * fixed-function shaders as SPIR-V, variants as specialization constants.
 * The same top-down storage (vpFlip = -1), D3D9 half-pixel offset and
 * component swizzles as the OpenGL ES backend, so both draw the same picture.
 * Vulkan's depth range and framebuffer origin already match Direct3D's:
 * shaders keep z, and the present pass needs no flip.
 *
 * Recording runs on the thread that calls Direct3D; the producer lease below
 * admits one at a time. Each frame records two command buffers:
 * `pre` (uploads and layout changes of images the frame has not touched yet;
 * it executes first) and `main` (render passes in draw order). Render passes
 * begin lazily; a full clear as the first operation becomes the pass's CLEAR
 * load, which tilers resolve without reading memory. Streaming data
 * (uniforms, staging, DrawPrimitiveUP vertices) lives in persistently mapped
 * rings whose chunks remember the submission serial that used them last. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "h5r_vk_api.h"       /* every vk* call below goes to the driver the launcher chose (h5r_vk_loader.c) */
#include "h5r_internal.h"
#include "h5r_gather.h"
#include "h5r_spec.h"
#include "h5r_geometry.h"
#include "../host/native_mode.h"
#include "replacements/vulkan_driver.h"
#include <android/native_window.h>
#include <errno.h>
#include <time.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <sys/sysinfo.h>
#include <unistd.h>

void *void_android_window_current(uint32_t *serial, int wait);
void void_android_window_ack(uint32_t serial);
void *void_android_window_acquire(uint32_t *serial);

#define LOGVK(...) void_log("[h5r-vk] " __VA_ARGS__)
#define FRAMES 2
#define MAX_IMAGES 16
#define QUERIES_PER_SLOT 1024u
#define DRAW_SETS_PER_SLOT 256u
#define PERSISTENT_SETS_PER_SLOT 1024u
enum { MSRTSS_COLOR = 1u, MSRTSS_DEPTH = 2u };

/* Guest-machine blocking helpers are valid only on a registered guest thread
 * that holds the machine; any other caller waits without them. */
extern int void_machine_is_owned(void);
static _Thread_local int vk_blocking_depth;
static void vk_blocking_begin(void)
{
    if (void_machine_is_owned()) { void_blocking_begin(); ++vk_blocking_depth; }
}
static void vk_blocking_end(void)
{
    if (vk_blocking_depth) { --vk_blocking_depth; void_blocking_end(); }
}
#define void_blocking_begin vk_blocking_begin
#define void_blocking_end vk_blocking_end

/* Keep one producer across a driver wait that releases the guest machine. Another
 * guest thread waiting for the lease must release that machine too, so the
 * current producer can reacquire it and finish its call. Nested preparation
 * (mips/UI images) uses the same lease without another lock operation. */
static pthread_mutex_t vk_producer_lock = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local unsigned vk_producer_depth;
static void vk_producer_enter(void)
{
    if (vk_producer_depth++) return;
    if (!pthread_mutex_trylock(&vk_producer_lock)) return;
    int release = void_machine_is_owned();
    if (release) void_blocking_begin();
    pthread_mutex_lock(&vk_producer_lock);
    if (release) void_blocking_end();
}
static void vk_producer_leave(unsigned *scope)
{
    (void)scope;
    if (!--vk_producer_depth) pthread_mutex_unlock(&vk_producer_lock);
}
#define VKS_PRODUCER_SCOPE unsigned vk_producer_scope __attribute__((cleanup(vk_producer_leave))) = 0; vk_producer_enter()

/* ---------------------------------------------------------------- memory */
typedef struct vk_mem { VkDeviceMemory mem; VkDeviceSize offset, size; int block; uint8_t *map; } vk_mem;

typedef struct vk_block {
    VkDeviceMemory mem;
    VkDeviceSize size;
    uint32_t type;
    int linear, dedicated, live;
    uint8_t *map;
    VkDeviceSize *free_off, *free_size;
    uint32_t free_count, free_cap;
} vk_block;

/* ---------------------------------------------------------------- objects */
typedef struct vk_tex {
    VkImage image;
    vk_mem mem;
    VkImageView view;             /* sampled: all levels/layers, with the format's swizzle */
    VkImageView att[6];           /* attachment views: level 0, one per face */
    VkFormat format;
    int kind, depth, stencil, compressed, render_target, is_bb, msrtss;
    uint32_t width, height, layers, levels, depth3d, samples;
    VkImageLayout layout;         /* of every subresource, after everything recorded so far */
    uint32_t used;                /* serial of the main command buffer that last used it */
    /* the swap chain's multisampled colour: passes draw into ms_image and resolve into `image` as they end */
    VkImage ms_image;
    vk_mem ms_mem;
    VkImageView ms_view;
    VkImageLayout ms_layout;
    int drop_logged;              /* the first drop at Present is in the log */
    int stencil_set;              /* a clear, a draw or a copy gave the stencil a value since it was undefined */
    int left_dead;                /* a Discard surface the game left: not stored */
    int ms_stale;                 /* `image` was written outside a pass: ms_image takes it back first */
    uint64_t counted;             /* bytes in h5r_mem */
} vk_tex;

typedef struct vk_buf_version {
    VkBuffer buf; vk_mem mem;
    uint32_t used;
    uint32_t write_serial;        /* interval begun with no pending readers of this allocation */
} vk_buf_version;
typedef struct vk_buf {
    vk_buf_version v[16];
    int count, cur;
    uint32_t size;
    VkBufferUsageFlags usage;
    struct vk_buf *next_copies;   /* V.copies: buffers with more than one version (buffers_trim) */
    int listed;
} vk_buf;

typedef struct vk_module {
    int pixel;
    const h5r_lib_shader *lib;
    uint32_t ff_hash;
    uint64_t variant;
    uint8_t ff[96];
    VkShaderModule module;        /* owned by the library entry or the builtin cache */
    uint32_t uid;
    uint32_t inputs;              /* vertex input locations the stage declares */
    uint32_t samplers;            /* descriptor bindings (4..23) of samplers it declares */
    uint64_t sampler_types;       /* 2 bits per binding: 0 2D, 1 cube, 2 3D */
    uint32_t spec_count;
    VkSpecializationMapEntry spec_map[112];
    int32_t spec_data[112];
    struct vk_module *next;
} vk_module;

typedef struct vk_pipe_key {
    uint32_t vs_uid, ps_uid;
    uint32_t cfmt, dfmt, samples;
    uint8_t topology, cull, ztest, zwrite, zfunc, stencil, twosided, has_color, has_depth, bias;
    uint8_t sfail, szfail, spass, sfunc, bfail, bzfail, bpass, bfunc;
    uint8_t blend, src, dst, op, asrc, adst, aop, wmask, nattr, msrtss, pad[2];
    struct { uint8_t loc, binding, format, pad; uint16_t offset, pad2; } attr[16];
    uint16_t stride[17];
    uint32_t bindings;            /* bit per used binding (the constant input takes a free one) */
} vk_pipe_key;

typedef struct vk_pipe { vk_pipe_key key; uint32_t hash; VkPipeline pipe; struct vk_pipe *next; } vk_pipe;

typedef struct vk_rp_key {
    VkFormat cfmt, dfmt;
    uint32_t samples;
    uint8_t cload, dload, resolve, msrtss;
    VkImageLayout cinit, cfinal, dinit, dfinal;
    uint32_t ddrop;              /* depth and stencil are not stored: nothing reads them after this pass */
} vk_rp_key;

typedef struct vk_query { uint32_t type, index, serial; int active, split, in_pass; } vk_query;

typedef struct vk_deferred {
    uint32_t serial;
    VkImage image; VkImageView views[7]; VkBuffer buffer; VkFramebuffer fb;
    vk_mem mem;
} vk_deferred;

/* A ring that would have to wait for the GPU (its next chunk still in flight, or used earlier in the
 * frame being recorded) can be replaced by one twice the size, up to max_size. Growth waits for the
 * old buffer and frees it before allocating its replacement. A fixed 32 MiB stream ring wrapped inside
 * the map's frame (36 MiB of streamed vertices) and drained the GPU mid-frame: CPU and GPU in turn,
 * 18 fps (Mali-G615, 2026-11-21). */
typedef struct vk_ring {
    VkBuffer buf;
    vk_mem mem;
    uint32_t size, chunk, chunks, used, cur;
    uint32_t chunk_serial[256];
    VkBufferUsageFlags usage;
    uint32_t slack, max_size, grows;
    const char *name;
} vk_ring;

typedef struct vk_texture_binding { VkImageView view; VkSampler sampler; } vk_texture_binding;
typedef struct vk_draw_set {
    VkDescriptorSet set;
    uint64_t hash;
    uint32_t serial, used;
    uint32_t image_epoch, uniform_epoch;
    vk_texture_binding bindings[20];
} vk_draw_set;

/* A frame's commands: `pre` (uploads) and `main` (the scene) in one batch with `fence`; the
 * present pass in `present`, a batch of its own with `present_fence` that alone waits for the
 * swapchain image. The game's event queries wait for the scene batch only: with one batch the
 * acquire semaphore held the whole scene back until the display released an image (68 fps with
 * 4.9 ms a frame in GetData polls on the Adreno 650 test phone, 2026-11-20). */
enum { LATE_PER_SLOT = 8 };     /* passes a frame that may choose their store late; later ones store as ever */

typedef struct vk_slot {
    VkCommandPool pool;
    VkCommandBuffer pre, main, present;
    VkCommandBuffer late[LATE_PER_SLOT];
    int late_count, late_used;
    VkFence fence, present_fence;
    VkSemaphore acquire;
    VkDescriptorPool dpools[16];
    int dpool_count, dpool_cur;
    vk_draw_set draw_sets[DRAW_SETS_PER_SLOT];
    VkDescriptorPool persistent_pool;
    vk_draw_set persistent_sets[PERSISTENT_SETS_PER_SLOT];
    uint32_t serial;
    int submitted, scene_done, present_submitted;
} vk_slot;

typedef struct vk_target {
    vk_tex *color, *depth;
    uint32_t face;
    uint32_t w, h;
    int discard;                  /* the depth surface was created with Discard = TRUE */
} vk_target;

typedef struct vk_state {
    int ready;
    VkInstance instance;
    VkPhysicalDevice phys;
    VkPhysicalDeviceProperties props;
    int prefer_pool_indices;
    VkPhysicalDeviceMemoryProperties memprops;
    PFN_vkGetPhysicalDeviceMemoryProperties2 get_memory_properties2;
    uint64_t total_ram;
    int memory_budget;
    VkDevice dev;
    VkQueue queue;
    uint32_t queue_family;
    VkFormat depth_format;
    PFN_vkCreateRenderPass2 create_render_pass2;
    PFN_vkGetPhysicalDeviceFormatProperties2 get_format_properties2;
    VkResolveModeFlags depth_resolve_modes, stencil_resolve_modes;
    uint32_t msrtss_samples;      /* only sample counts whose startup probe passed */
    uint32_t msaa_log_requested, msaa_log_used; /* owner-only promotion log, once per pair */
    int has_aniso, has_etc2, has_astc, has_bc;
    float max_aniso;
    uint32_t ubo_align;
    vk_block *blocks; int block_count, block_cap;
    uint64_t used_bytes;          /* of gpu_bytes, what live allocations take */
    /* window */
    ANativeWindow *window;
    uint32_t window_serial;
    VkSurfaceKHR surface;
    VkSwapchainKHR swapchain;
    VkFormat sc_format;
    VkExtent2D sc_extent;
    VkSurfaceTransformFlagBitsKHR sc_transform;
    uint32_t sc_count;
    VkImage sc_images[MAX_IMAGES];
    VkImageView sc_views[MAX_IMAGES];
    VkFramebuffer sc_fbs[MAX_IMAGES];
    VkSemaphore sc_done[MAX_IMAGES];
    int sc_dirty, sc_fifo;
    uint32_t win_w, win_h;
    /* frames */
    vk_slot slots[FRAMES];
    int cur;
    uint32_t serial, completed;   /* completed: whole slots (resources); scene_completed: scene batches (queries) */
    uint32_t scene_completed;
    vk_ring uniforms, staging, stream;
    /* pass state */
    int pass_active;
    vk_target pass;
    /* the open pass is recorded into a secondary command buffer; its begin is recorded by pass_end */
    VkCommandBuffer late_cb;
    vk_rp_key late_key;
    VkFramebuffer late_fb;
    VkClearValue late_values[3];
    uint32_t late_value_count;
    int depth_dead, depth_dropped;   /* pass_end may leave the depth unstored; it did */
    int discard_reused;           /* the game went on with a Discard depth it had left: from then on they are stored */
    /* caches */
    struct vk_rp { vk_rp_key key; VkRenderPass rp; } *rps;       /* grow: every pass the game's targets need */
    int rp_count, rp_cap;
    struct { VkImageView color, depth, resolve; uint32_t w, h; VkFramebuffer fb; } fbs[128];
    int fb_count;
    vk_module *modules[256];
    uint32_t next_uid;
    vk_pipe *pipes[1024];
    vk_pipe *last_pipe;
    int pipe_count, pipes_new;
    VkPipelineCache pcache;
    struct vk_sampler { uint64_t key; VkSampler s; } *samplers;
    int sampler_count, sampler_cap;
    struct vk_buf *copies;        /* buffers holding more than one version */
    VkDescriptorSetLayout dsl, present_dsl;
    VkPipelineLayout layout, present_layout;
    VkPipeline present_pipe;
    VkRenderPass present_rp;
    VkFormat present_format;
    VkSampler present_sampler;
    /* the present pass: the game's gamma table, the combat route overlay (h5r_route.c) */
    vk_tex gamma_lut;
    uint32_t gamma_serial;
    int gamma_valid;
    VkDescriptorSetLayout route_dsl;
    VkPipelineLayout route_layout;
    VkPipeline route_pipe;
    /* the scene filters of the interface over a smaller scene (bicubic, EASU, RCAS) per target format */
    VkDescriptorSetLayout filter_dsl;
    VkPipelineLayout filter_layout;
    struct { int kind; VkFormat format; VkPipeline pipe; } filters[16];
    int filter_count;
    vk_tex dummy[3];              /* black 2D, cube, 3D */
    VkBuffer default_vb; vk_mem default_vb_mem;
    VkQueryPool qpool;
    VkQueryPool tpool;            /* two timestamps a slot: the scene batch's start and end (GPU time) */
    int ts_ok;
    uint32_t ts_bits;
    double ts_ns;                 /* nanoseconds per timestamp tick */
    uint32_t qnext[FRAMES];
    /* bound state of the main command buffer */
    VkPipeline cur_pipe;
    VkDescriptorSet cur_set;
    VkBuffer cur_vb[17]; VkDeviceSize cur_vb_off[17];
    VkBuffer cur_ib; VkDeviceSize cur_ib_off; VkIndexType cur_ib_type;
    VkViewport cur_vp; VkRect2D cur_sc; uint32_t cur_ref, cur_cmask, cur_wmask, cur_blend;
    float cur_bias[2];
    int dyn_valid;
    vk_deferred *deferred; int deferred_count, deferred_cap;
    VkBuffer rb_buf; vk_mem rb_mem; uint32_t rb_size;
    char cache_dir[1024];
    uint32_t vtype_float;
    VkShaderModule builtin_modules[H5R_BUILTIN_COUNT];
    uint64_t gpu_bytes;
} vk_state;

static vk_state V;
static vk_query *open_query;
/* Restart switches: keep each optimization independently measurable. */
static int vk_uniform_reuse, vk_early_scene, vk_host_versions;
static int vk_persistent_sets;
static uint32_t vk_image_epoch, vk_uniform_epoch;
static uint64_t vk_descriptor_hits, vk_descriptor_misses, vk_descriptor_updates, vk_descriptor_binds;
static uint32_t bound_offsets[4];
/* The last block of each uniform lane and a CPU copy of its bytes: comparing with the mapped
 * (write-combined, uncached) ring cost 0.5-1.4 ms a frame. Larger blocks are written without reuse. */
enum { UBO_KEEP = 5u << 10 };
static struct { uint32_t serial, size, offset, unused; uint8_t bytes[UBO_KEEP]; } uniform_last[4];
static h5r_geometry_policy vk_geometry;
static h5r_geometry_frame vk_geometry_slots[FRAMES];
static uint64_t vk_geometry_completed_at, vk_geometry_gpu_end;
static uint32_t vk_geometry_completed_serial;
static unsigned vk_geometry_completed_generation;
static int vk_geometry_gpu_valid;
static int vk_geometry_sample, vk_geometry_gathering;
static unsigned vk_geometry_generation;
static uint64_t vk_geometry_prepare_start;
static uint64_t vk_geometry_prepare_bytes;
static int vk_geometry_frame_invalid;

static void geometry_frame_completed(h5r_geometry_frame *frame, uint32_t serial,
    int gpu_valid, uint64_t gpu_end, uint64_t now)
{
    /* GPU end-to-end timestamps measure completed throughput, including CPU idle
     * gaps between submissions. Without them use observed fence completion times. */
    if (vk_geometry_completed_serial && serial == vk_geometry_completed_serial + 1u &&
            frame->generation == vk_geometry_completed_generation) {
        if (V.ts_ok) {
            if (gpu_valid && vk_geometry_gpu_valid) {
                uint64_t mask = V.ts_bits >= 64 ? UINT64_MAX : (UINT64_C(1) << V.ts_bits) - 1u;
                frame->completed_ns = (uint64_t)((double)((gpu_end - vk_geometry_gpu_end) & mask) * V.ts_ns);
            }
        } else if (now > vk_geometry_completed_at) frame->completed_ns = now - vk_geometry_completed_at;
    }
    if (!frame->completed_ns) frame->invalid = 1; // Missing, reordered or cross-phase completion.
    if (serial > vk_geometry_completed_serial) {
        vk_geometry_completed_serial = serial;
        vk_geometry_completed_generation = frame->generation;
        vk_geometry_completed_at = now;
        vk_geometry_gpu_valid = gpu_valid;
        vk_geometry_gpu_end = gpu_end;
    }
}

static void geometry_split(void)
{
    if (vk_geometry_sample) {
        vk_geometry_slots[V.cur].invalid = 1;
        vk_geometry_frame_invalid = 1;
    }
}

int h5r_vk_prefers_pool_indices(void)
{
    VKS_PRODUCER_SCOPE;
    if (vk_geometry_sample) {
        vk_geometry_prepare_start = h5r_now_ns();
        vk_geometry_prepare_bytes = V.gpu_bytes;
    }
    return V.prefer_pool_indices;
}

/* A lost device ends this start (the launcher's renderer failure policy, h5r_journal.c): nothing drawn
   after it would reach the screen, and the launcher offers another renderer when the loss came early. */
static void device_lost(const char *what)
{
    char reason[160];
    snprintf(reason, sizeof reason, "%s: VK_ERROR_DEVICE_LOST (-4)", what);
    h5r_renderer_failed(1, reason);
}

/* A surface or swap chain the driver refuses before the first presented frame: the renderer did not start.
   A surface that went away meanwhile (Home during the start) is no failure; the next window tries again. */
static void present_refused(const char *what, VkResult r)
{
    if (r == VK_ERROR_DEVICE_LOST) device_lost(what);
    if (h5r_renderer_has_presented() || r == VK_ERROR_SURFACE_LOST_KHR || r == VK_ERROR_OUT_OF_DATE_KHR) return;
    char reason[160];
    snprintf(reason, sizeof reason, "%s: %d", what, (int)r);
    h5r_renderer_failed(0, reason);
}

static void check(VkResult r, const char *what)
{
    if (r == VK_ERROR_DEVICE_LOST) device_lost(what);
    if (r != VK_SUCCESS) {
        static int n;
        if (n++ < 60) LOGVK("%s failed: %d", what, (int)r);
    }
}

/* A failed submission cannot signal its fence. Stop before publishing the slot
 * or allowing a caller to wait for work that was never queued. */
static void queue_submit(const VkSubmitInfo *info, VkFence fence)
{
    VkResult r = vkQueueSubmit(V.queue, 1, info, fence);
    if (r == VK_SUCCESS) return;
    if (r == VK_ERROR_DEVICE_LOST) device_lost("vkQueueSubmit");
    char reason[160];
    snprintf(reason, sizeof reason, "vkQueueSubmit: %d", (int)r);
    h5r_renderer_failed(0, reason);
}

/* =============================================================== memory */
static int find_type(uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < V.memprops.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (V.memprops.memoryTypes[i].propertyFlags & want) == want) return (int)i;
    return -1;
}

/* DEVICE_LOCAL is a preference; coherent CPU writes are a requirement. */
static VkMemoryPropertyFlags dynamic_memory_flags(uint32_t bits, int host_only)
{
    VkMemoryPropertyFlags flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if (!host_only && find_type(bits, flags | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) >= 0)
        flags |= VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    return flags;
}

static void block_free_insert(vk_block *b, VkDeviceSize off, VkDeviceSize size)
{
    if (!size) return;
    uint32_t i = 0;
    while (i < b->free_count && b->free_off[i] < off) ++i;
    int merged_prev = i > 0 && b->free_off[i - 1] + b->free_size[i - 1] == off;
    int merged_next = i < b->free_count && off + size == b->free_off[i];
    if (merged_prev && merged_next) {
        b->free_size[i - 1] += size + b->free_size[i];
        memmove(b->free_off + i, b->free_off + i + 1, (b->free_count - i - 1) * sizeof *b->free_off);
        memmove(b->free_size + i, b->free_size + i + 1, (b->free_count - i - 1) * sizeof *b->free_size);
        --b->free_count;
    } else if (merged_prev) b->free_size[i - 1] += size;
    else if (merged_next) { b->free_off[i] = off; b->free_size[i] += size; }
    else {
        if (b->free_count == b->free_cap) {
            b->free_cap = b->free_cap ? b->free_cap * 2 : 16;
            b->free_off = (VkDeviceSize *)realloc(b->free_off, b->free_cap * sizeof *b->free_off);
            b->free_size = (VkDeviceSize *)realloc(b->free_size, b->free_cap * sizeof *b->free_size);
        }
        memmove(b->free_off + i + 1, b->free_off + i, (b->free_count - i) * sizeof *b->free_off);
        memmove(b->free_size + i + 1, b->free_size + i, (b->free_count - i) * sizeof *b->free_size);
        b->free_off[i] = off; b->free_size[i] = size;
        ++b->free_count;
    }
}

static int block_take(vk_block *b, VkDeviceSize size, VkDeviceSize align, VkDeviceSize *out)
{
    for (uint32_t i = 0; i < b->free_count; ++i) {
        VkDeviceSize off = b->free_off[i], fsize = b->free_size[i];
        VkDeviceSize at = (off + align - 1) / align * align;
        if (at + size > off + fsize) continue;
        VkDeviceSize tail = off + fsize - (at + size);
        if (at > off) {
            b->free_size[i] = at - off;
            if (tail) block_free_insert(b, at + size, tail);
        } else if (tail) { b->free_off[i] = at + size; b->free_size[i] = tail; }
        else {
            memmove(b->free_off + i, b->free_off + i + 1, (b->free_count - i - 1) * sizeof *b->free_off);
            memmove(b->free_size + i, b->free_size + i + 1, (b->free_count - i - 1) * sizeof *b->free_size);
            --b->free_count;
        }
        *out = at;
        return 1;
    }
    return 0;
}

static int mem_alloc(const VkMemoryRequirements *req, VkMemoryPropertyFlags want, int linear, vk_mem *out)
{
    memset(out, 0, sizeof *out);
    int type = find_type(req->memoryTypeBits, want);
    if (type < 0 && (want & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
        type = find_type(req->memoryTypeBits, want & ~VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type < 0) { LOGVK("no memory type for bits %X flags %X", req->memoryTypeBits, want); return 0; }
    int host = (V.memprops.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;
    /* 16 MiB blocks, anything over 4 MiB an allocation of its own: a map's textures freed on a return
       to the menu left 64 MiB blocks a few long-lived allocations kept alive (793 MiB allocated for 438
       in use on the Mali-G76 phone, 2026-11-21); smaller blocks empty more often and large images
       go back to the driver at once. */
    VkDeviceSize block_size = 16u << 20;
    int dedicated = req->size > block_size / 4;
    if (!dedicated) {
        for (int i = 0; i < V.block_count; ++i) {
            vk_block *b = &V.blocks[i];
            if (!b->live || b->dedicated || b->type != (uint32_t)type || b->linear != linear) continue;
            VkDeviceSize at;
            if (block_take(b, req->size, req->alignment ? req->alignment : 1, &at)) {
                out->mem = b->mem; out->offset = at; out->size = req->size; out->block = i;
                out->map = b->map ? b->map + at : NULL;
                V.used_bytes += req->size;
                return 1;
            }
        }
    }
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    ai.allocationSize = dedicated ? req->size : block_size;
    ai.memoryTypeIndex = (uint32_t)type;
    VkDeviceMemory mem;
    VkResult r = vkAllocateMemory(V.dev, &ai, NULL, &mem);
    if (r == VK_ERROR_DEVICE_LOST) device_lost("vkAllocateMemory");
    if (r != VK_SUCCESS && (want & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) &&
            (want & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
        /* A full preferred heap must not hide another eligible coherent host heap. */
        VkMemoryRequirements remaining = *req;
        remaining.memoryTypeBits &= ~(1u << type);
        return mem_alloc(&remaining, want & ~VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, linear, out);
    }
    if (r != VK_SUCCESS) { LOGVK("vkAllocateMemory %llu bytes type %d failed: %d", (unsigned long long)ai.allocationSize, type, (int)r); return 0; }
    if (host) {
        static uint32_t logged_types;
        if (!(logged_types & (1u << type))) {
            logged_types |= 1u << type;
            LOGVK("host-visible memory type %d heap %u flags %X (requested %X, requirements %X)", type,
                V.memprops.memoryTypes[type].heapIndex, V.memprops.memoryTypes[type].propertyFlags, want, req->memoryTypeBits);
        }
    }
    V.gpu_bytes += ai.allocationSize;
    int index = -1;
    for (int i = 0; i < V.block_count; ++i) if (!V.blocks[i].live) { index = i; break; }
    if (index < 0) {
        if (V.block_count == V.block_cap) {
            V.block_cap = V.block_cap ? V.block_cap * 2 : 64;
            V.blocks = (vk_block *)realloc(V.blocks, (size_t)V.block_cap * sizeof *V.blocks);
        }
        index = V.block_count++;
    }
    vk_block *b = &V.blocks[index];
    memset(b, 0, sizeof *b);
    b->mem = mem; b->size = ai.allocationSize; b->type = (uint32_t)type; b->linear = linear;
    b->dedicated = dedicated; b->live = 1;
    if (host) {
        void *p = NULL;
        VkResult mapped = vkMapMemory(V.dev, mem, 0, VK_WHOLE_SIZE, 0, &p);
        check(mapped, "vkMapMemory");
        if (mapped != VK_SUCCESS || !p) {
            vkFreeMemory(V.dev, mem, NULL);
            V.gpu_bytes -= b->size;
            memset(b, 0, sizeof *b);
            return 0;
        }
        b->map = (uint8_t *)p;
    }
    V.used_bytes += req->size;
    if (dedicated) {
        out->mem = mem; out->offset = 0; out->size = req->size; out->block = index; out->map = b->map;
        return 1;
    }
    block_free_insert(b, 0, b->size);
    VkDeviceSize at;
    block_take(b, req->size, req->alignment ? req->alignment : 1, &at);
    out->mem = mem; out->offset = at; out->size = req->size; out->block = index;
    out->map = b->map ? b->map + at : NULL;
    return 1;
}

static int block_empty(const vk_block *b)
{
    return b->live && !b->dedicated && b->free_count == 1 && b->free_off[0] == 0 && b->free_size[0] == b->size;
}

static void block_release(vk_block *b)
{
    vkFreeMemory(V.dev, b->mem, NULL);
    V.gpu_bytes -= b->size;
    free(b->free_off); free(b->free_size);
    memset(b, 0, sizeof *b);
}

/* A block whose last allocation went: back to the driver unless it is the only empty block of its
 * memory type and tiling (kept for the next allocations, so a texture freed and made again each frame
 * does not allocate 64 MiB each time). Without this every block a map's textures once needed stayed
 * allocated for good after a return to the menu. */
static void block_emptied(int index)
{
    if (h5r_keep_memory) return;
    vk_block *b = &V.blocks[index];
    for (int i = 0; i < V.block_count; ++i) {
        const vk_block *o = &V.blocks[i];
        if (i != index && block_empty(o) && o->type == b->type && o->linear == b->linear) { block_release(b); return; }
    }
}

static void mem_free_now(vk_mem *m)
{
    if (!m->mem) return;
    vk_block *b = &V.blocks[m->block];
    V.used_bytes -= m->size;
    if (b->dedicated) block_release(b);
    else {
        block_free_insert(b, m->offset, m->size);
        if (block_empty(b)) block_emptied(m->block);
    }
    memset(m, 0, sizeof *m);
}

/* ============================================================ deferred */
static vk_deferred *defer_new(void)
{
    if (V.deferred_count == V.deferred_cap) {
        V.deferred_cap = V.deferred_cap ? V.deferred_cap * 2 : 256;
        V.deferred = (vk_deferred *)realloc(V.deferred, (size_t)V.deferred_cap * sizeof *V.deferred);
    }
    vk_deferred *e = &V.deferred[V.deferred_count++];
    memset(e, 0, sizeof *e);
    e->serial = V.serial;
    return e;
}

static void deferred_run(int all)
{
    int w = 0;
    for (int i = 0; i < V.deferred_count; ++i) {
        vk_deferred *e = &V.deferred[i];
        if (!all && e->serial > V.completed) { V.deferred[w++] = *e; continue; }
        for (int k = 0; k < 7; ++k) if (e->views[k]) vkDestroyImageView(V.dev, e->views[k], NULL);
        if (e->fb) vkDestroyFramebuffer(V.dev, e->fb, NULL);
        if (e->image) vkDestroyImage(V.dev, e->image, NULL);
        if (e->buffer) vkDestroyBuffer(V.dev, e->buffer, NULL);
        mem_free_now(&e->mem);
    }
    V.deferred_count = w;
}

/* ============================================================== frames */
static void reset_bound_state(void)
{
    V.cur_pipe = VK_NULL_HANDLE;
    V.cur_set = VK_NULL_HANDLE;
    memset(V.cur_vb, 0, sizeof V.cur_vb);
    V.cur_ib = VK_NULL_HANDLE;
    V.dyn_valid = 0;
}

static VkCommandBuffer pre_cb(void) { return V.slots[V.cur].pre; }
/* The buffer the draws go to: the frame's, or the open pass's own one. */
static VkCommandBuffer main_cb(void) { return V.late_cb ? V.late_cb : V.slots[V.cur].main; }

static void slot_begin(void)
{
    h5r_geometry_frame *geometry = &vk_geometry_slots[V.cur];
    memset(geometry, 0, sizeof *geometry);
    geometry->generation = vk_geometry_generation;
    geometry->gather = vk_geometry_gathering;
    geometry->invalid = vk_geometry_frame_invalid;
    vk_slot *s = &V.slots[V.cur];
    check(vkResetCommandPool(V.dev, s->pool, 0), "vkResetCommandPool");
    for (int i = 0; i < s->dpool_count; ++i) vkResetDescriptorPool(V.dev, s->dpools[i], 0);
    s->dpool_cur = 0;
    s->late_used = 0;
    V.late_cb = VK_NULL_HANDLE;
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(s->pre, &bi);
    vkBeginCommandBuffer(s->main, &bi);
    /* After the initial reset, only queries recorded on the previous use of this slot need resetting. */
    if (V.qnext[V.cur])
        vkCmdResetQueryPool(s->pre, V.qpool, (uint32_t)V.cur * QUERIES_PER_SLOT, V.qnext[V.cur]);
    if (V.ts_ok) {
        vkCmdResetQueryPool(s->pre, V.tpool, (uint32_t)V.cur * 2u, 2);
        vkCmdWriteTimestamp(s->main, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, V.tpool, (uint32_t)V.cur * 2u);
    }
    V.qnext[V.cur] = 0;
    reset_bound_state();
}

/* 1 when the fence has signalled (reset then); with `block`, waits for it. */
static int fence_done(VkFence *f, int block)
{
    VkResult r = vkGetFenceStatus(V.dev, *f);
    if (r == VK_NOT_READY) {
        if (!block) return 0;
        void_blocking_begin();
        r = vkWaitForFences(V.dev, 1, f, VK_TRUE, UINT64_MAX);
        void_blocking_end();
    }
    check(r, "vkWaitForFences");
    vkResetFences(V.dev, 1, f);
    return 1;
}

/* A submitted slot's batches: the scene batch done answers queries, both done free its resources. */
static void slot_check(vk_slot *s, int block)
{
    if (!s->submitted) return;
    if (!s->scene_done) {
        if (!fence_done(&s->fence, block)) return;
        s->scene_done = 1;
        if (s->serial > V.scene_completed) V.scene_completed = s->serial;
        uint32_t slot = (uint32_t)(s - V.slots);
        h5r_geometry_frame *geometry = &vk_geometry_slots[slot];
        uint64_t gpu_end = 0;
        int gpu_valid = 0;
        if (V.ts_ok) {
            uint64_t ts[2];
            if (vkGetQueryPoolResults(V.dev, V.tpool, slot * 2u, 2, sizeof ts, ts, sizeof ts[0], VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
                uint64_t mask = V.ts_bits >= 64 ? UINT64_MAX : (UINT64_C(1) << V.ts_bits) - 1u;
                uint64_t ns = (uint64_t)((double)((ts[1] - ts[0]) & mask) * V.ts_ns);
                gpu_end = ts[1]; gpu_valid = 1;
                if (h5r_dev) h5r_dev->gpu_ns += ns;
            } else geometry->invalid = 1;
        }
        unsigned decisions = vk_geometry.decisions;
        uint64_t completed_at = h5r_now_ns();
        geometry_frame_completed(geometry, s->serial, gpu_valid, gpu_end, completed_at);
        h5r_geometry_observe(&vk_geometry, geometry, completed_at);
        if (vk_geometry.decisions != decisions) {
            char text[320];
            h5r_geometry_text(&vk_geometry, text, sizeof text);
            LOGVK("geometry decision: %s (%s)%s", vk_geometry.selected ? "gather" : "resident", h5r_geometry_reason(&vk_geometry), text);
        }
    }
    if (s->present_submitted) {
        if (!fence_done(&s->present_fence, block)) return;
        s->present_submitted = 0;
    }
    s->submitted = 0;
    if (s->serial > V.completed) V.completed = s->serial;
    deferred_run(0);
}

static void slot_wait(int slot) { slot_check(&V.slots[slot], 1); }

/* The submitted slots the GPU has finished, without waiting. */
static void poll_completed(void)
{
    for (int i = 0; i < FRAMES; ++i) slot_check(&V.slots[i], 0);
}

static void pass_end(void);

static void slot_submit(VkSemaphore wait, VkSemaphore signal)
{
    geometry_split();              /* Reject partial frames and ring-drain waits. */
    pass_end();
    vk_slot *s = &V.slots[V.cur];
    if (V.ts_ok) vkCmdWriteTimestamp(s->main, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, V.tpool, (uint32_t)V.cur * 2u + 1u);
    vkEndCommandBuffer(s->pre);
    vkEndCommandBuffer(s->main);
    VkCommandBuffer cbs[2] = { s->pre, s->main };
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.waitSemaphoreCount = wait ? 1 : 0; si.pWaitSemaphores = &wait; si.pWaitDstStageMask = &stage;
    si.commandBufferCount = 2; si.pCommandBuffers = cbs;
    si.signalSemaphoreCount = signal ? 1 : 0; si.pSignalSemaphores = &signal;
    queue_submit(&si, s->fence);
    s->serial = V.serial;
    s->submitted = 1;
    s->scene_done = 0;
    s->present_submitted = 0;
    ++V.serial;
}

/* Mid-frame: everything recorded so far reaches the GPU and completes. */
static void flush_wait(void)
{
    slot_submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
    slot_wait(V.cur);
    slot_begin();
}

static void wait_serial(uint32_t serial)
{
    if (serial <= V.completed) return;
    if (serial >= V.serial) { flush_wait(); return; }
    for (int i = 0; i < FRAMES; ++i) if (V.slots[i].submitted && V.slots[i].serial <= serial) slot_wait(i);
    for (int i = 0; i < FRAMES && serial > V.completed; ++i) if (V.slots[i].submitted) slot_wait(i);
}

/* =============================================================== rings */
static uint32_t ring_budget_bytes(uint64_t ram, uint64_t available)
{
    uint64_t cap = !ram || ram <= (UINT64_C(4) << 30) ? 64u << 20 : 256u << 20;
    if (ram && cap > ram / 32u) cap = ram / 32u;
    /* Two bulk rings together use at most a quarter of the eligible heap headroom. */
    if (cap > available / 8u) cap = available / 8u;
    cap &= ~((UINT64_C(8) << 20) - 1u);
    return (uint32_t)(cap < (8u << 20) ? 8u << 20 : cap);
}

static uint32_t ring_budget(uint32_t replacing)
{
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT };
    VkPhysicalDeviceMemoryProperties2 props = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &budget };
    if (V.memory_budget) V.get_memory_properties2(V.phys, &props);
    uint64_t available = 0;
    VkMemoryPropertyFlags required = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < V.memprops.memoryTypeCount; ++i) {
        if ((V.memprops.memoryTypes[i].propertyFlags & required) != required) continue;
        uint32_t heap = V.memprops.memoryTypes[i].heapIndex;
        uint64_t size = V.memprops.memoryHeaps[heap].size;
        uint64_t room = size;
        if (V.memory_budget) {
            uint64_t limit = budget.heapBudget[heap] < size ? budget.heapBudget[heap] : size;
            room = limit > budget.heapUsage[heap] ? limit - budget.heapUsage[heap] : 0;
        } else {
            /* Account for our allocations when the driver cannot report total heap usage. */
            uint64_t used = 0;
            for (int b = 0; b < V.block_count; ++b)
                if (V.blocks[b].live && V.memprops.memoryTypes[V.blocks[b].type].heapIndex == heap) used += V.blocks[b].size;
            room = size > used ? size - used : 0;
        }
        if (room > available) available = room;
    }
    return ring_budget_bytes(V.total_ram, available + replacing);
}

static int ring_create(vk_ring *r, const char *name, uint32_t size, uint32_t chunk, VkBufferUsageFlags usage,
    uint32_t slack, uint32_t max_size)
{
    memset(r, 0, sizeof *r);
    r->size = size; r->chunk = chunk; r->chunks = size / chunk;
    r->usage = usage; r->slack = slack; r->max_size = max_size; r->name = name;
    if (r->chunks > 256u) return 0;
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bi.size = size + slack; bi.usage = usage; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(V.dev, &bi, NULL, &r->buf) != VK_SUCCESS) { r->buf = VK_NULL_HANDLE; return 0; }
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(V.dev, r->buf, &req);
    if (!mem_alloc(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1, &r->mem) ||
        !r->mem.map) {
        if (r->mem.mem) mem_free_now(&r->mem);
        vkDestroyBuffer(V.dev, r->buf, NULL);
        r->buf = VK_NULL_HANDLE;
        return 0;
    }
    vkBindBufferMemory(V.dev, r->buf, r->mem.mem, r->mem.offset);
    return 1;
}

static int ring_create_fallback(vk_ring *r, const char *name, uint32_t size, uint32_t chunk,
    VkBufferUsageFlags usage, uint32_t slack, uint32_t cap)
{
    if (size > cap) size = cap;
    size -= size % chunk;
    for (; size >= chunk; size = (size / 2u / chunk) * chunk) {
        if (ring_create(r, name, size, chunk, usage, slack, cap)) return 1;
        /* Do not retry failed capacities on every wrap. */
        cap = (size / 2u / chunk) * chunk;
        LOGVK("%s ring allocation failed at %u MiB; trying %u MiB", name, size >> 20, cap >> 20);
    }
    return 0;
}

/* Drain the queue on growth so only one allocation for this ring is live at a time. */
static int ring_grow(vk_ring *r)
{
    if (r->size >= r->max_size) return 0;
    /* A short lack of memory (level load) limits this attempt only, not the session. */
    uint32_t cap = ring_budget(r->size);
    if (cap > r->max_size) cap = r->max_size;
    if (r->size >= cap) return 0;
    uint32_t old_size = r->size;
    uint32_t size = old_size > cap / 2u ? cap : old_size * 2u;
    flush_wait();
    vkDestroyBuffer(V.dev, r->buf, NULL);
    mem_free_now(&r->mem);
    vk_ring g;
    if (!ring_create(&g, r->name, size, r->chunk, r->usage, r->slack, r->max_size)) {
        LOGVK("%s ring: %u MiB unavailable, restoring %u MiB capacity", r->name, size >> 20, old_size >> 20);
        if (!ring_create(&g, r->name, old_size, r->chunk, r->usage, r->slack, old_size))
            h5r_renderer_failed(0, "Vulkan ring buffer could not be restored after a failed resize");
        g.grows = r->grows;
    } else {
        g.grows = r->grows + 1u;
        LOGVK("%s ring grown to %u MiB (frame serial %u)", r->name, size >> 20, V.serial);
    }
    *r = g;
    if (r == &V.uniforms) ++vk_uniform_epoch;
    return 1;
}

/* The chunk after the current one: free, or a bigger ring, or (at the cap) wait for its frame. */
static void ring_next_chunk(vk_ring *r)
{
    r->chunk_serial[r->cur] = V.serial;
    uint32_t next = (r->cur + 1) % r->chunks, serial = r->chunk_serial[next];
    if (serial > V.completed) poll_completed();
    if (serial > V.completed && ring_grow(r)) return;
    wait_serial(serial);
    r->cur = next;
    r->used = next * r->chunk;
}

/* Up to `bytes` of allocations (alignment included) that follow stay in one chunk of one buffer:
 * a draw's uniforms share one descriptor set, its vertices and indices one bound buffer. */
static void ring_reserve(vk_ring *r, uint32_t bytes)
{
    if (r->used + bytes > (r->cur + 1) * r->chunk) ring_next_chunk(r);
}

/* Space for `size` bytes aligned to `align`; returns the offset. */
static uint32_t ring_alloc(vk_ring *r, uint32_t size, uint32_t align)
{
    uint32_t at = (r->used + align - 1) / align * align;
    if (at + size > (r->cur + 1) * r->chunk) {
        ring_next_chunk(r);
        at = (r->used + align - 1) / align * align;
    }
    r->used = at + size;
    r->chunk_serial[r->cur] = V.serial;
    return at;
}

/* ============================================================= formats */
static VkFormat vk_format(uint8_t gpu)
{
    switch (gpu) {
    case H5R_GPU_RGBA8: return VK_FORMAT_R8G8B8A8_UNORM;
    case H5R_GPU_RG8: return VK_FORMAT_R8G8_UNORM;
    case H5R_GPU_R8: return VK_FORMAT_R8_UNORM;
    case H5R_GPU_RG8_SNORM: return VK_FORMAT_R8G8_SNORM;
    case H5R_GPU_RGBA8_SNORM: return VK_FORMAT_R8G8B8A8_SNORM;
    case H5R_GPU_RGB565: return VK_FORMAT_R5G6B5_UNORM_PACK16;
    case H5R_GPU_RGBA4: return VK_FORMAT_R4G4B4A4_UNORM_PACK16;
    case H5R_GPU_RGB5A1: return VK_FORMAT_R5G5B5A1_UNORM_PACK16;
    case H5R_GPU_RGB10A2: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case H5R_GPU_R16F: return VK_FORMAT_R16_SFLOAT;
    case H5R_GPU_RG16F: return VK_FORMAT_R16G16_SFLOAT;
    case H5R_GPU_RGBA16F: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case H5R_GPU_R32F: return VK_FORMAT_R32_SFLOAT;
    case H5R_GPU_RG32F: return VK_FORMAT_R32G32_SFLOAT;
    case H5R_GPU_RGBA32F: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case H5R_GPU_D16: return VK_FORMAT_D16_UNORM;
    case H5R_GPU_D24S8: case H5R_GPU_D24X8: return V.depth_format;
    case H5R_GPU_D32F: return VK_FORMAT_D32_SFLOAT;
    case H5R_GPU_ETC2_RGB: return VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK;
    case H5R_GPU_ETC2_RGBA: return VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK;
    case H5R_GPU_ASTC_4x4: return VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
    case H5R_GPU_ASTC_5x5: return VK_FORMAT_ASTC_5x5_UNORM_BLOCK;
    case H5R_GPU_ASTC_6x6: return VK_FORMAT_ASTC_6x6_UNORM_BLOCK;
    case H5R_GPU_BC1: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;     /* DXT1: a 3-colour block has a transparent texel */
    case H5R_GPU_BC2: return VK_FORMAT_BC2_UNORM_BLOCK;
    case H5R_GPU_BC3: return VK_FORMAT_BC3_UNORM_BLOCK;
    default: return VK_FORMAT_R8G8B8A8_UNORM;
    }
}

static VkComponentSwizzle vk_swizzle(uint8_t s)
{
    static const VkComponentSwizzle map[6] = { VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B,
        VK_COMPONENT_SWIZZLE_A, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ONE };
    return s < 6 ? map[s] : VK_COMPONENT_SWIZZLE_ZERO;
}

static int format_has_stencil(VkFormat f) { return f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT; }
static int format_is_depth(VkFormat f)
{
    return f == VK_FORMAT_D16_UNORM || f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT ||
           f == VK_FORMAT_D32_SFLOAT_S8_UINT || f == VK_FORMAT_X8_D24_UNORM_PACK32;
}

static VkImageAspectFlags aspect_of(const vk_tex *t)
{
    if (!t->depth) return VK_IMAGE_ASPECT_COLOR_BIT;
    return VK_IMAGE_ASPECT_DEPTH_BIT | (format_has_stencil(t->format) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
}

/* ============================================================ barriers */
static void layout_info(VkImageLayout l, VkPipelineStageFlags *stage, VkAccessFlags *access)
{
    switch (l) {
    case VK_IMAGE_LAYOUT_UNDEFINED: *stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT; *access = 0; break;
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: *stage = VK_PIPELINE_STAGE_TRANSFER_BIT; *access = VK_ACCESS_TRANSFER_WRITE_BIT; break;
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: *stage = VK_PIPELINE_STAGE_TRANSFER_BIT; *access = VK_ACCESS_TRANSFER_READ_BIT; break;
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
        *stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT; *access = VK_ACCESS_SHADER_READ_BIT; break;
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
        *stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        *access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT; break;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
        *stage = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        *access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT; break;
    default: *stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT; *access = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT; break;
    }
}

static void barrier(VkCommandBuffer cb, vk_tex *t, VkImageLayout to)
{
    VkImageLayout from = t->layout;
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    VkPipelineStageFlags ss, ds;
    layout_info(from, &ss, &b.srcAccessMask);
    layout_info(to, &ds, &b.dstAccessMask);
    b.oldLayout = from; b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = t->image;
    b.subresourceRange.aspectMask = aspect_of(t);
    b.subresourceRange.levelCount = t->levels;
    b.subresourceRange.layerCount = t->layers;
    vkCmdPipelineBarrier(cb, ss, ds, 0, 0, NULL, 0, NULL, 1, &b);
    t->layout = to;
}

static void transition(VkCommandBuffer cb, vk_tex *t, VkImageLayout to)
{
    if (t->layout == to) return;
    barrier(cb, t, to);
}

/* The command buffer for work on `t`: `pre` while the frame has not used it,
 * else `main` outside a render pass. */
static VkCommandBuffer cb_for(vk_tex *t)
{
    if (t->used != V.serial) return pre_cb();
    pass_end();
    return main_cb();
}

/* ============================================================ textures */
/* A depth image gets SAMPLED usage (and a depth view) for the depth pass where blits cannot copy it: a
   format without blit bits, or multisampled where the device samples that many depth samples. */
static int depth_sampled(VkFormat format, uint32_t samples)
{
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(V.phys, format, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) return 0;
    if (samples > 1) return (V.props.limits.sampledImageDepthSampleCounts & samples) != 0;
    return h5r_force_depth_pass || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT);
}

static int msrtss_supported(const VkImageCreateInfo *ci, uint32_t samples, int depth, int stencil)
{
    if (!V.create_render_pass2 || (depth && !(V.depth_resolve_modes & VK_RESOLVE_MODE_SAMPLE_ZERO_BIT)) ||
        (stencil && !(V.stencil_resolve_modes & VK_RESOLVE_MODE_SAMPLE_ZERO_BIT))) return 0;
    VkSubpassResolvePerformanceQueryEXT resolve = { VK_STRUCTURE_TYPE_SUBPASS_RESOLVE_PERFORMANCE_QUERY_EXT };
    VkFormatProperties2 fp = { VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, &resolve };
    V.get_format_properties2(V.phys, ci->format, &fp);
    if (!resolve.optimal) return 0;
    VkImageUsageFlags attachment = depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    VkImageFormatProperties p;
    return vkGetPhysicalDeviceImageFormatProperties(V.phys, ci->format, ci->imageType, ci->tiling,
               attachment, ci->flags, &p) == VK_SUCCESS && (p.sampleCounts & samples) &&
           vkGetPhysicalDeviceImageFormatProperties(V.phys, ci->format, ci->imageType, ci->tiling,
               ci->usage, ci->flags | VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT, &p) == VK_SUCCESS &&
           (p.sampleCounts & VK_SAMPLE_COUNT_1_BIT) && ci->extent.width <= p.maxExtent.width && ci->extent.height <= p.maxExtent.height;
}

static int ms_color_init(vk_tex *t, const VkImageCreateInfo *base, uint32_t samples)
{
    VkImageCreateInfo mi = *base;
    mi.mipLevels = 1; mi.arrayLayers = 1; mi.flags = 0;
    mi.samples = (VkSampleCountFlagBits)samples;
    /* Only the resolve image is sampled or copied. Transient sample storage may use
     * tile memory; STORE is still required when a later pass loads these samples. */
    mi.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
    VkResult created = vkCreateImage(V.dev, &mi, NULL, &t->ms_image);
    if (created != VK_SUCCESS) {
        check(created, "vkCreateImage (transient multisampled)");
        mi.usage &= ~VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
        created = vkCreateImage(V.dev, &mi, NULL, &t->ms_image);
    }
    if (created != VK_SUCCESS) {
        check(created, "vkCreateImage (multisampled)");
        t->ms_image = VK_NULL_HANDLE;
        return 0;
    }
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(V.dev, t->ms_image, &req);
    int lazy = (mi.usage & VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT) && find_type(req.memoryTypeBits,
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) >= 0;
    int allocated = lazy && mem_alloc(&req,
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT, 0, &t->ms_mem);
    if (!allocated && !mem_alloc(&req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &t->ms_mem)) goto failed;
    VkResult bound = vkBindImageMemory(V.dev, t->ms_image, t->ms_mem.mem, t->ms_mem.offset);
    check(bound, "vkBindImageMemory (multisampled)");
    if (bound != VK_SUCCESS) goto failed;
    VkImageViewCreateInfo view = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    view.image = t->ms_image; view.viewType = VK_IMAGE_VIEW_TYPE_2D; view.format = mi.format;
    view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    view.subresourceRange.levelCount = 1; view.subresourceRange.layerCount = 1;
    VkResult viewed = vkCreateImageView(V.dev, &view, NULL, &t->ms_view);
    check(viewed, "vkCreateImageView (multisampled)");
    if (viewed != VK_SUCCESS) goto failed;
    t->samples = samples;
    t->ms_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return 1;
failed:
    vkDestroyImage(V.dev, t->ms_image, NULL);
    t->ms_image = VK_NULL_HANDLE;
    mem_free_now(&t->ms_mem);
    return 0;
}

static int tex_init(vk_tex *t, int kind, VkFormat format, uint32_t w, uint32_t h, uint32_t d3, uint32_t levels,
    const uint8_t sw[4], int render_target, int depth, int compressed, uint32_t samples, int resolve_only)
{
    memset(t, 0, sizeof *t);
    t->kind = kind; t->format = format; t->width = w; t->height = h; t->levels = levels ? levels : 1;
    t->layers = kind == H5R_TEX_CUBE ? 6 : 1; t->depth3d = kind == H5R_TEX_3D ? (d3 ? d3 : 1) : 1;
    t->render_target = render_target; t->depth = depth; t->samples = 1;
    t->stencil = depth && format_has_stencil(format);
    t->compressed = compressed;
    t->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ci.imageType = kind == H5R_TEX_3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    ci.format = format;
    ci.extent.width = w; ci.extent.height = h; ci.extent.depth = t->depth3d;
    ci.mipLevels = t->levels; ci.arrayLayers = t->layers;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    if (depth) ci.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    else {
        ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        if (render_target) ci.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    }
    int sampled_depth = depth && depth_sampled(format, 1);
    if (depth && resolve_only) {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(V.phys, format, &fp);
        sampled_depth = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
    }
    if (sampled_depth) ci.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    ci.flags = kind == H5R_TEX_CUBE ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkResult r = VK_ERROR_FORMAT_NOT_SUPPORTED;
    /* Keep depth per-sample: later LOAD/depth_copy consumers require it. */
    if (!depth && format == VK_FORMAT_R8G8B8A8_UNORM && (V.msrtss_samples & samples) &&
        resolve_only && samples > 1 && kind == H5R_TEX_2D && t->levels == 1 &&
        msrtss_supported(&ci, samples, depth, t->stencil)) {
        VkImageCreateInfo single = ci;
        single.flags |= VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT;
        r = vkCreateImage(V.dev, &single, NULL, &t->image);
        check(r, "vkCreateImage (MSRTSS)");
        if (r == VK_SUCCESS) { t->msrtss = 1; t->samples = samples; }
    }
    if (!t->msrtss) {
        /* Explicit MSAA keeps the depth samples and resolves colour into the base image. */
        if (depth && samples > 1) {
            ci.samples = (VkSampleCountFlagBits)samples;
            t->samples = samples;
            sampled_depth = depth_sampled(format, samples);
            ci.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | (sampled_depth ? VK_IMAGE_USAGE_SAMPLED_BIT : 0);
            if (resolve_only && !sampled_depth) ci.usage |= VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
        }
        r = vkCreateImage(V.dev, &ci, NULL, &t->image);
        check(r, "vkCreateImage");
        if (r != VK_SUCCESS && (ci.usage & VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT)) {
            ci.usage &= ~VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
            r = vkCreateImage(V.dev, &ci, NULL, &t->image);
            check(r, "vkCreateImage (nontransient)");
        }
    }
    if (r != VK_SUCCESS) { LOGVK("vkCreateImage %ux%u format %d usage %X failed: %d", w, h, (int)format, ci.usage, (int)r); return 0; }
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(V.dev, t->image, &req);
    int lazy_depth = (ci.usage & VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT) &&
        find_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) >= 0;
    int depth_allocated = lazy_depth && mem_alloc(&req,
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT, 0, &t->mem);
    if (!depth_allocated && !mem_alloc(&req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &t->mem)) {
        vkDestroyImage(V.dev, t->image, NULL); t->image = VK_NULL_HANDLE; return 0;
    }
    r = vkBindImageMemory(V.dev, t->image, t->mem.mem, t->mem.offset);
    check(r, "vkBindImageMemory");
    if (r != VK_SUCCESS) return 0;
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vi.image = t->image;
    vi.format = format;
    vi.subresourceRange.aspectMask = depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    vi.subresourceRange.levelCount = t->levels;
    vi.subresourceRange.layerCount = t->layers;
    if (!depth) {
        vi.viewType = kind == H5R_TEX_CUBE ? VK_IMAGE_VIEW_TYPE_CUBE : kind == H5R_TEX_3D ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;
        vi.components.r = vk_swizzle(sw[0]); vi.components.g = vk_swizzle(sw[1]);
        vi.components.b = vk_swizzle(sw[2]); vi.components.a = vk_swizzle(sw[3]);
        r = vkCreateImageView(V.dev, &vi, NULL, &t->view);
        check(r, "vkCreateImageView");
        if (r != VK_SUCCESS) return 0;
    } else if (sampled_depth) {
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;       /* the depth aspect alone, for the depth pass */
        r = vkCreateImageView(V.dev, &vi, NULL, &t->view);
        check(r, "vkCreateImageView (depth)");
        if (r != VK_SUCCESS) return 0;
    }
    if (render_target || depth) {
        VkImageViewCreateInfo ai = vi;
        ai.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ai.components = (VkComponentMapping){ 0 };
        ai.subresourceRange.aspectMask = aspect_of(t);
        ai.subresourceRange.levelCount = 1;
        ai.subresourceRange.layerCount = 1;
        for (uint32_t f = 0; f < t->layers && f < 6; ++f) {
            ai.subresourceRange.baseArrayLayer = f;
            r = vkCreateImageView(V.dev, &ai, NULL, &t->att[f]);
            check(r, "vkCreateImageView (attachment)");
            if (r != VK_SUCCESS) return 0;
        }
    }
    if (render_target && !depth && samples > 1 && kind == H5R_TEX_2D && !t->msrtss) {
        if (!ms_color_init(t, &ci, samples)) {
            LOGVK("multisampled color %ux%u (%u samples) unavailable: refusing mismatched attachments", w, h, samples);
            return 0;
        }
    }
    return 1;
}

static void forget_framebuffers(const vk_tex *t);

static void tex_release(vk_tex *t)
{
    if (!t->image) return;
    if (V.pass_active && (V.pass.color == t || V.pass.depth == t)) pass_end();
    forget_framebuffers(t);
    if (t->ms_image) {
        vk_deferred *m = defer_new();
        m->image = t->ms_image; m->views[0] = t->ms_view; m->mem = t->ms_mem;
    }
    vk_deferred *e = defer_new();
    e->image = t->image;
    e->views[0] = t->view;
    for (int f = 0; f < 6; ++f) e->views[1 + f] = t->att[f];
    e->mem = t->mem;
    memset(t, 0, sizeof *t);
}

/* Both attachments and every pipeline use the same supported physical count. A missing
 * higher count returns failure to the existing paired one-sample retry. */
static uint32_t vk_raster_samples(uint32_t requested)
{
    if (requested <= 1) return 1;
    uint32_t mask = V.props.limits.framebufferColorSampleCounts & V.props.limits.framebufferDepthSampleCounts &
        V.props.limits.framebufferStencilSampleCounts;
    for (uint32_t count = 2; count <= 64; count *= 2) {
        if (count < requested || !(mask & count)) continue;
        if (count != requested && (V.msaa_log_requested != requested || V.msaa_log_used != count)) {
            LOGVK("MSAA requested %u, used %u", requested, count);
            V.msaa_log_requested = requested;
            V.msaa_log_used = count;
        }
        return count;
    }
    return 0;
}

/* The startup probe paired the colour image with V.depth_format only. The games' CreateDevice asks for an
 * automatic D24S8 (autodepth=1/75); any other pairing is untested and keeps explicit storage. */
static int msrtss_depth_tested(const h5r_device *d)
{
    const d3d_format *f = d->pp[9] ? d3d_format_find(d->pp[10]) : NULL;
    return f && f->depth && f->stencil;
}

static int vk_image_create(h5r_device *d, h5r_image *img)
{
    if (!V.ready) return 0;
    uint32_t samples = vk_raster_samples(img->samples);
    if (!samples) return 0;
    vk_tex *t = (vk_tex *)calloc(1, sizeof *t);
    uint32_t bw, bh, bb;
    int compressed = h5r_gpu_block(img->gpu, &bw, &bh, &bb);
    /* Only the implicit swapchain surfaces request MSAA. The DISCARD back buffer is consumed as a
     * resolved image like GLES render-to-texture. Keep per-sample depth unless D3D marks it discardable. */
    int resolve_only = img->samples > 1 && (img->depth_stencil ? (d->pp[12] & 2u) != 0 : d->pp[6] == 1 && msrtss_depth_tested(d));
    if (!tex_init(t, img->kind, vk_format(img->gpu), img->width, img->height, img->depth, img->levels, img->swizzle,
            img->render_target, img->depth_stencil, compressed, samples, resolve_only)) {
        tex_release(t);
        free(t);
        return 0;
    }
    t->is_bb = img->is_backbuffer;
    img->backend = t;
    t->counted = img->bytes * (t->msrtss || t->samples <= 1 ? 1u : (uint64_t)t->samples + (t->depth ? 0u : 1u));
    if (img->samples > 1) LOGVK("MSAA %s %ux%u format %d: %ux raster, %s storage", t->depth ? "depth" : "color",
        t->width, t->height, (int)t->format, t->samples, t->msrtss ? "single-sample (MSRTSS)" : "explicit");
    ++h5r_mem.images; h5r_mem.image_bytes += t->counted;
    return 1;
}

static void vk_image_destroy(h5r_device *d, h5r_image *img)
{
    (void)d;
    vk_tex *t = (vk_tex *)img->backend;
    if (!t) return;
    /* A driver may recycle the view handle. Old descriptors must then be rewritten. */
    ++vk_image_epoch;
    --h5r_mem.images; h5r_mem.image_bytes -= t->counted;
    tex_release(t);
    free(t);
    img->backend = NULL;
}

static void vk_image_upload(h5r_device *d, h5r_image *img, uint32_t face, uint32_t level, uint32_t x, uint32_t y,
    uint32_t w, uint32_t h, uint32_t depth, const void *data, uint32_t pitch, uint32_t slice)
{
    (void)d;
    vk_tex *t = (vk_tex *)img->backend;
    if (!t || !t->image || t->depth || level >= t->levels) return;
    if (t->samples > 1 && t->ms_image) t->ms_stale = 1;
    uint32_t row = h5r_gpu_pitch(img, w), rows = h5r_gpu_rows(img, h);
    uint32_t slices = t->kind == H5R_TEX_3D ? (depth ? depth : 1) : 1;
    uint32_t total = row * rows * slices;
    if (!pitch) pitch = row;
    if (!slice) slice = pitch * rows;
    VkBuffer src_buf;
    uint32_t src_off;
    uint8_t *dst;
    if (total <= V.staging.chunk) {
        src_off = ring_alloc(&V.staging, total, 16);
        src_buf = V.staging.buf;
        dst = V.staging.mem.map + src_off;
    } else {
        /* larger than a staging chunk: a buffer of its own, destroyed when the frame completes */
        VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bi.size = total; bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        vk_deferred *temp = defer_new();
        if (vkCreateBuffer(V.dev, &bi, NULL, &temp->buffer) != VK_SUCCESS) return;
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(V.dev, temp->buffer, &req);
        if (!mem_alloc(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1, &temp->mem)) return;
        vkBindBufferMemory(V.dev, temp->buffer, temp->mem.mem, temp->mem.offset);
        src_buf = temp->buffer; src_off = 0; dst = temp->mem.map;
    }
    const uint8_t *src = (const uint8_t *)data;
    int large = total >= (1u << 20);
    if (large) void_blocking_begin();
    for (uint32_t s = 0; s < slices; ++s)
        for (uint32_t r = 0; r < rows; ++r)
            memcpy(dst + ((size_t)s * rows + r) * row, src + (size_t)s * slice + (size_t)r * pitch, row);
    if (large) void_blocking_end();
    VkCommandBuffer cb = cb_for(t);
    transition(cb, t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy c = { 0 };
    c.bufferOffset = src_off;
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    c.imageSubresource.mipLevel = level;
    c.imageSubresource.baseArrayLayer = t->kind == H5R_TEX_CUBE ? face : 0;
    c.imageSubresource.layerCount = 1;
    c.imageOffset.x = (int32_t)x; c.imageOffset.y = (int32_t)y;
    uint32_t lw = t->width >> level, lh = t->height >> level;
    if (!lw) lw = 1;
    if (!lh) lh = 1;
    c.imageExtent.width = x + w > lw ? lw - x : w;
    c.imageExtent.height = y + h > lh ? lh - y : h;
    c.imageExtent.depth = slices;
    vkCmdCopyBufferToImage(cb, src_buf, t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    transition(cb, t, t->render_target ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

static void vk_image_mips(h5r_device *d, h5r_image *img)
{
    (void)d;
    vk_tex *t = (vk_tex *)img->backend;
    if (!t || !t->image || t->compressed || t->depth || t->levels < 2 || t->kind == H5R_TEX_3D) return;
    VkCommandBuffer cb = cb_for(t);
    transition(cb, t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    for (uint32_t l = 1; l < t->levels; ++l) {
        VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = t->image;
        b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        b.subresourceRange.baseMipLevel = l - 1; b.subresourceRange.levelCount = 1;
        b.subresourceRange.layerCount = t->layers;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        VkImageBlit blit = { 0 };
        blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.srcSubresource.mipLevel = l - 1; blit.dstSubresource.mipLevel = l;
        blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = t->layers;
        uint32_t sw = t->width >> (l - 1), sh = t->height >> (l - 1), dw = t->width >> l, dh = t->height >> l;
        blit.srcOffsets[1].x = (int32_t)(sw ? sw : 1); blit.srcOffsets[1].y = (int32_t)(sh ? sh : 1); blit.srcOffsets[1].z = 1;
        blit.dstOffsets[1].x = (int32_t)(dw ? dw : 1); blit.dstOffsets[1].y = (int32_t)(dh ? dh : 1); blit.dstOffsets[1].z = 1;
        vkCmdBlitImage(cb, t->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1, &blit, VK_FILTER_LINEAR);
    }
    VkImageMemoryBarrier b[2] = { { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER }, { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER } };
    for (int i = 0; i < 2; ++i) {
        b[i].srcQueueFamilyIndex = b[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b[i].image = t->image;
        b[i].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        b[i].subresourceRange.layerCount = t->layers;
        b[i].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    }
    b[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; b[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    b[0].subresourceRange.baseMipLevel = 0; b[0].subresourceRange.levelCount = t->levels - 1;
    b[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b[1].subresourceRange.baseMipLevel = t->levels - 1; b[1].subresourceRange.levelCount = 1;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
        0, 0, NULL, 0, NULL, 2, b);
    t->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

/* A rect of a level into a host-visible buffer, waited for. */
static int vk_image_read(h5r_device *d, h5r_image *img, uint32_t face, uint32_t level, const uint32_t *rect, void *out,
    uint32_t pitch)
{
    (void)d;
    vk_tex *t = (vk_tex *)img->backend;
    if (!t || !t->image || t->compressed || t->depth || level >= t->levels) return 0;
    uint32_t w = rect[2] - rect[0], h = rect[3] - rect[1];
    uint32_t row = h5r_gpu_pitch(img, w);
    uint32_t size = row * h;
    if (V.rb_size < size) {
        if (V.rb_buf) { vkDestroyBuffer(V.dev, V.rb_buf, NULL); mem_free_now(&V.rb_mem); V.rb_buf = VK_NULL_HANDLE; }
        VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bi.size = size; bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (vkCreateBuffer(V.dev, &bi, NULL, &V.rb_buf) != VK_SUCCESS) return 0;
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(V.dev, V.rb_buf, &req);
        if (!mem_alloc(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1, &V.rb_mem)) return 0;
        vkBindBufferMemory(V.dev, V.rb_buf, V.rb_mem.mem, V.rb_mem.offset);
        V.rb_size = size;
    }
    pass_end();
    VkCommandBuffer cb = main_cb();
    VkImageLayout back = t->layout;
    transition(cb, t, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy c = { 0 };
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    c.imageSubresource.mipLevel = level;
    c.imageSubresource.baseArrayLayer = t->kind == H5R_TEX_CUBE ? face : 0;
    c.imageSubresource.layerCount = 1;
    c.imageOffset.x = (int32_t)rect[0]; c.imageOffset.y = (int32_t)rect[1];
    c.imageExtent.width = w; c.imageExtent.height = h; c.imageExtent.depth = 1;
    vkCmdCopyImageToBuffer(cb, t->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, V.rb_buf, 1, &c);
    transition(cb, t, back == VK_IMAGE_LAYOUT_UNDEFINED ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : back);
    t->used = V.serial;
    flush_wait();
    for (uint32_t r = 0; r < h; ++r) memcpy((uint8_t *)out + (size_t)r * pitch, V.rb_mem.map + (size_t)r * row, row);
    return 1;
}

/* ============================================================= buffers */
static int buf_version_new(vk_buf *b)
{
    if (b->count == 16) return -1;
    vk_buf_version *v = &b->v[b->count];
    memset(v, 0, sizeof *v);
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bi.size = b->size ? b->size : 4; bi.usage = b->usage;
    if (vkCreateBuffer(V.dev, &bi, NULL, &v->buf) != VK_SUCCESS) return -1;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(V.dev, v->buf, &req);
    VkMemoryPropertyFlags flags = dynamic_memory_flags(req.memoryTypeBits, vk_host_versions);
    if (!mem_alloc(&req, flags, 1, &v->mem)) {
        vkDestroyBuffer(V.dev, v->buf, NULL);
        return -1;
    }
    vkBindBufferMemory(V.dev, v->buf, v->mem.mem, v->mem.offset);
    v->used = 0;
    v->write_serial = V.serial;
    ++h5r_mem.versions; h5r_mem.version_bytes += b->size;
    if (b->count == 1 && !b->listed) { b->next_copies = V.copies; V.copies = b; b->listed = 1; }
    return b->count++;
}

static void buf_version_drop(vk_buf *b, int i)
{
    vk_buf_version *v = &b->v[i];
    vk_deferred *e = defer_new();
    e->buffer = v->buf;
    e->mem = v->mem;
    for (int k = 0; k < 17; ++k) if (V.cur_vb[k] == v->buf) V.cur_vb[k] = VK_NULL_HANDLE;
    if (V.cur_ib == v->buf) V.cur_ib = VK_NULL_HANDLE;
    --h5r_mem.versions; h5r_mem.version_bytes -= b->size;
    int last = --b->count;
    if (i != last) { b->v[i] = b->v[last]; if (b->cur == last) b->cur = i; }
    memset(&b->v[last], 0, sizeof b->v[last]);
}

/* Copies made by Direct3D's renaming while the GPU read the current version: those no submitted
 * batch has read for H5R_VERSION_IDLE_FRAMES go back, the current one stays (h5r_gles.c alike). */
static void buffers_trim(void)
{
    if (h5r_keep_memory) return;
    for (vk_buf **link = &V.copies; *link;) {
        vk_buf *b = *link;
        for (int i = b->count - 1; i >= 0; --i)
            if (i != b->cur && b->v[i].used <= V.completed && b->v[i].used + H5R_VERSION_IDLE_FRAMES <= V.serial)
                buf_version_drop(b, i);
        if (b->count > 1) { link = &b->next_copies; continue; }
        *link = b->next_copies;
        b->next_copies = NULL;
        b->listed = 0;
    }
}

static void *vk_buffer_create(h5r_device *d, h5r_buffer *hb)
{
    (void)d;
    vk_buf *b = (vk_buf *)calloc(1, sizeof *b);
    if (!b) return NULL;
    b->size = hb->size;
    b->usage = hb->index ? VK_BUFFER_USAGE_INDEX_BUFFER_BIT : VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    if (buf_version_new(b) < 0) { free(b); return NULL; }
    ++h5r_mem.buffers;
    return b;
}

/* A version the GPU no longer reads (new, or the oldest waited for). */
static int buf_free_version(vk_buf *b)
{
    int pick = -1;
    for (int i = 0; i < b->count; ++i) if (i != b->cur && b->v[i].used <= V.completed) { pick = i; break; }
    if (pick >= 0) goto ready;
    poll_completed();
    for (int i = 0; i < b->count; ++i) if (i != b->cur && b->v[i].used <= V.completed) { pick = i; break; }
    if (pick >= 0) goto ready;
    pick = buf_version_new(b);
    if (pick >= 0) return pick;
    uint32_t oldest = UINT32_MAX;
    for (int i = 0; i < b->count; ++i) if (i != b->cur && b->v[i].used < oldest) { oldest = b->v[i].used; pick = i; }
    /* OOM with only the current allocation must still upload the dirty bytes.
     * wait_serial submits first if this reader is the open command interval. */
    if (pick < 0) pick = b->cur;
    wait_serial(b->v[pick].used);
ready:
    b->v[pick].write_serial = V.serial;
    return pick;
}

static void vk_buffer_write(h5r_device *d, h5r_buffer *hb, uint32_t offset, uint32_t size, const void *data, int mode)
{
    (void)d;
    vk_buf *b = (vk_buf *)hb->backend;
    if (!b) return;
    vk_buf_version *c = &b->v[b->cur];
    if (mode == H5R_WRITE_DISCARD) {
        /* Direct3D's renaming: draws already recorded keep the old version. */
        if (c->used > V.completed) { b->cur = buf_free_version(b); c = &b->v[b->cur]; }
    } else if (mode == H5R_WRITE_PLAIN && c->used > V.completed) {
        /* A plain lock of a buffer in flight: a free version with the whole guest copy. */
        b->cur = buf_free_version(b);
        c = &b->v[b->cur];
        int large = b->size >= (1u << 20);
        if (large) void_blocking_begin();
        memcpy(c->mem.map, GPTR(hb->shadow), b->size);
        if (large) void_blocking_end();
        return;
    }
    if (c->used <= V.completed) c->write_serial = V.serial;
    if (!data || offset >= b->size) return;
    if (size > b->size - offset) size = b->size - offset;
    if (size >= (1u << 20)) void_blocking_begin();
    memcpy(c->mem.map + offset, data, size);
    if (size >= (1u << 20)) void_blocking_end();
}

static void vk_buffer_destroy(h5r_device *d, h5r_buffer *hb)
{
    (void)d;
    vk_buf *b = (vk_buf *)hb->backend;
    if (!b) return;
    for (int i = 0; i < b->count; ++i) {
        vk_deferred *e = defer_new();
        e->buffer = b->v[i].buf;
        e->mem = b->v[i].mem;
        for (int k = 0; k < 17; ++k) if (V.cur_vb[k] == b->v[i].buf) V.cur_vb[k] = VK_NULL_HANDLE;
        if (V.cur_ib == b->v[i].buf) V.cur_ib = VK_NULL_HANDLE;
    }
    if (b->listed)
        for (vk_buf **link = &V.copies; *link; link = &(*link)->next_copies)
            if (*link == b) { *link = b->next_copies; break; }
    --h5r_mem.buffers; h5r_mem.versions -= (uint32_t)b->count; h5r_mem.version_bytes -= (uint64_t)b->count * b->size;
    free(b);
    hb->backend = NULL;
}

/* ======================================================== render passes */
static VkResult render_pass_msrtss(const VkRenderPassCreateInfo *base, const vk_rp_key *k, VkRenderPass *rp)
{
    VkAttachmentDescription2 attachments[3];
    for (uint32_t i = 0; i < base->attachmentCount; ++i) {
        const VkAttachmentDescription *a = &base->pAttachments[i];
        attachments[i] = (VkAttachmentDescription2){
            VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2, NULL, a->flags, a->format, a->samples,
            a->loadOp, a->storeOp, a->stencilLoadOp, a->stencilStoreOp, a->initialLayout, a->finalLayout
        };
    }
    const VkSubpassDescription *sub = base->pSubpasses;
    VkAttachmentReference2 color = { VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, NULL,
        0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT };
    VkAttachmentReference2 resolve = color;
    if (sub->pResolveAttachments) resolve.attachment = sub->pResolveAttachments->attachment;
    VkAttachmentReference2 depth = { VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, NULL,
        k->cfmt ? 1u : 0u, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_DEPTH_BIT };
    int stencil = format_has_stencil(k->dfmt);
    if (stencil) depth.aspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;
    VkMultisampledRenderToSingleSampledInfoEXT ms = {
        VK_STRUCTURE_TYPE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_INFO_EXT, NULL, VK_TRUE, (VkSampleCountFlagBits)k->samples
    };
    VkSubpassDescriptionDepthStencilResolve ds = {
        VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE, &ms,
        VK_RESOLVE_MODE_SAMPLE_ZERO_BIT, stencil ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT : VK_RESOLVE_MODE_NONE, NULL
    };
    VkSubpassDescription2 sp = { VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2 };
    sp.pNext = k->msrtss & MSRTSS_DEPTH ? (const void *)&ds : (const void *)&ms;
    sp.pipelineBindPoint = sub->pipelineBindPoint;
    sp.colorAttachmentCount = sub->colorAttachmentCount;
    sp.pColorAttachments = sub->pColorAttachments ? &color : NULL;
    sp.pDepthStencilAttachment = sub->pDepthStencilAttachment ? &depth : NULL;
    sp.pResolveAttachments = sub->pResolveAttachments ? &resolve : NULL;
    VkSubpassDependency2 deps[2];
    for (uint32_t i = 0; i < base->dependencyCount; ++i) {
        const VkSubpassDependency *d = &base->pDependencies[i];
        deps[i] = (VkSubpassDependency2){ VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2, NULL, d->srcSubpass, d->dstSubpass,
            d->srcStageMask, d->dstStageMask, d->srcAccessMask, d->dstAccessMask, d->dependencyFlags, 0 };
    }
    VkRenderPassCreateInfo2 ci = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2 };
    ci.attachmentCount = base->attachmentCount; ci.pAttachments = attachments;
    ci.subpassCount = 1; ci.pSubpasses = &sp;
    ci.dependencyCount = base->dependencyCount; ci.pDependencies = deps;
    return V.create_render_pass2(V.dev, &ci, NULL, rp);
}

static VkResult render_pass_create(const vk_rp_key *k, VkRenderPass *rp)
{
    VkAttachmentDescription at[3];
    VkAttachmentReference cref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkAttachmentReference dref = { 0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    VkAttachmentReference rref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSampleCountFlagBits samples = k->samples > 1 ? (VkSampleCountFlagBits)k->samples : VK_SAMPLE_COUNT_1_BIT;
    int resolve = k->cfmt && k->resolve;
    uint32_t n = 0;
    memset(at, 0, sizeof at);
    if (k->cfmt) {
        at[n].format = k->cfmt; at[n].samples = k->msrtss & MSRTSS_COLOR ? VK_SAMPLE_COUNT_1_BIT : samples;
        at[n].loadOp = (VkAttachmentLoadOp)k->cload; at[n].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        at[n].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; at[n].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        at[n].initialLayout = k->cinit; at[n].finalLayout = resolve ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : k->cfinal;
        cref.attachment = n++;
    }
    if (k->dfmt) {
        at[n].format = k->dfmt; at[n].samples = k->msrtss & MSRTSS_DEPTH ? VK_SAMPLE_COUNT_1_BIT : samples;
        at[n].loadOp = (VkAttachmentLoadOp)k->dload; at[n].storeOp = k->ddrop ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
        at[n].stencilLoadOp = format_has_stencil(k->dfmt) ? (VkAttachmentLoadOp)k->dload : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        at[n].stencilStoreOp = format_has_stencil(k->dfmt) && !k->ddrop ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        at[n].initialLayout = k->dinit; at[n].finalLayout = k->dfinal;
        dref.attachment = n++;
    }
    if (resolve) {
        /* the back buffer's image: every pixel of the render area is the resolve's, so nothing loads */
        at[n].format = k->cfmt; at[n].samples = VK_SAMPLE_COUNT_1_BIT;
        at[n].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; at[n].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        at[n].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; at[n].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        at[n].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED; at[n].finalLayout = k->cfinal;
        rref.attachment = n++;
    }
    VkSubpassDescription sp = { 0 };
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = k->cfmt ? 1 : 0;
    sp.pColorAttachments = k->cfmt ? &cref : NULL;
    sp.pResolveAttachments = resolve ? &rref : NULL;
    sp.pDepthStencilAttachment = k->dfmt ? &dref : NULL;
    VkSubpassDependency dep[2];
    memset(dep, 0, sizeof dep);
    dep[0].srcSubpass = VK_SUBPASS_EXTERNAL; dep[0].dstSubpass = 0;
    dep[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
        VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
        VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dep[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    dep[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
        VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
    dep[1].srcSubpass = 0; dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
        VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dep[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
        VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dep[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
        VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo ci = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
    ci.attachmentCount = n; ci.pAttachments = at;
    ci.subpassCount = 1; ci.pSubpasses = &sp;
    ci.dependencyCount = 2; ci.pDependencies = dep;
    return k->msrtss ? render_pass_msrtss(&ci, k, rp) : vkCreateRenderPass(V.dev, &ci, NULL, rp);
}

static VkRenderPass render_pass(const vk_rp_key *k)
{
    for (int i = 0; i < V.rp_count; ++i) if (!memcmp(&V.rps[i].key, k, sizeof *k)) return V.rps[i].rp;
    VkRenderPass rp = VK_NULL_HANDLE;
    check(render_pass_create(k, &rp), k->msrtss ? "vkCreateRenderPass2 (MSRTSS)" : "vkCreateRenderPass");
    if (V.rp_count == V.rp_cap) {
        int cap = V.rp_cap ? V.rp_cap * 2 : 32;
        struct vk_rp *grown = (struct vk_rp *)realloc(V.rps, (size_t)cap * sizeof *grown);
        if (!grown) return rp;
        V.rps = grown;
        V.rp_cap = cap;
    }
    V.rps[V.rp_count].key = *k; V.rps[V.rp_count].rp = rp; ++V.rp_count;
    return rp;
}

/* The render pass every pipeline of these attachments is compatible with. */
static VkRenderPass compat_pass(VkFormat cfmt, VkFormat dfmt, uint32_t samples, uint8_t msrtss)
{
    vk_rp_key k;
    memset(&k, 0, sizeof k);
    k.cfmt = cfmt; k.dfmt = dfmt; k.samples = samples > 1 ? samples : 1;
    k.msrtss = msrtss;
    k.resolve = samples > 1 && cfmt && !(msrtss & MSRTSS_COLOR);
    k.cload = VK_ATTACHMENT_LOAD_OP_LOAD; k.dload = VK_ATTACHMENT_LOAD_OP_LOAD;
    k.cinit = k.cfinal = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    k.dinit = k.dfinal = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    return render_pass(&k);
}

static VkFramebuffer framebuffer(VkImageView color, VkImageView depth, VkImageView resolve, uint32_t w, uint32_t h,
    VkRenderPass rp)
{
    for (int i = 0; i < V.fb_count; ++i)
        if (V.fbs[i].color == color && V.fbs[i].depth == depth && V.fbs[i].resolve == resolve && V.fbs[i].w == w &&
            V.fbs[i].h == h)
            return V.fbs[i].fb;
    if (V.fb_count == 128) {
        vk_deferred *e = defer_new();
        e->fb = V.fbs[0].fb;
        V.fbs[0] = V.fbs[--V.fb_count];
    }
    VkImageView views[3];
    uint32_t n = 0;
    if (color) views[n++] = color;
    if (depth) views[n++] = depth;
    if (resolve) views[n++] = resolve;
    VkFramebufferCreateInfo ci = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
    ci.renderPass = rp; ci.attachmentCount = n; ci.pAttachments = views;
    ci.width = w; ci.height = h; ci.layers = 1;
    VkFramebuffer fb = VK_NULL_HANDLE;
    check(vkCreateFramebuffer(V.dev, &ci, NULL, &fb), "vkCreateFramebuffer");
    V.fbs[V.fb_count].color = color; V.fbs[V.fb_count].depth = depth; V.fbs[V.fb_count].resolve = resolve;
    V.fbs[V.fb_count].w = w; V.fbs[V.fb_count].h = h; V.fbs[V.fb_count].fb = fb;
    ++V.fb_count;
    return fb;
}

static void forget_framebuffers(const vk_tex *t)
{
    for (int i = 0; i < V.fb_count; ++i) {
        int hit = 0;
        for (int f = 0; f < 6; ++f)
            if (t->att[f] && (V.fbs[i].color == t->att[f] || V.fbs[i].depth == t->att[f] || V.fbs[i].resolve == t->att[f])) hit = 1;
        if (t->ms_view && V.fbs[i].color == t->ms_view) hit = 1;
        if (!hit) continue;
        vk_deferred *e = defer_new();
        e->fb = V.fbs[i].fb;
        V.fbs[i] = V.fbs[--V.fb_count];
        --i;
    }
}

/* The attachments of an explicit target, or of the device's bound ones. */
static void target_of(const h5r_target *color, const h5r_target *depth, vk_target *t)
{
    memset(t, 0, sizeof *t);
    if (color && color->img) {
        vk_tex *c = (vk_tex *)color->img->backend;
        if (c && c->att[0] && !color->level) { t->color = c; t->face = color->face < c->layers ? color->face : 0; }
    }
    if (depth && depth->img) {
        vk_tex *z = (vk_tex *)depth->img->backend;
        if (z && z->att[0]) { t->depth = z; t->discard = depth->img->discard; }
    }
    uint32_t w = UINT32_MAX, h = UINT32_MAX;
    if (t->color) { w = t->color->width; h = t->color->height; }
    if (t->depth && t->color && t->depth->samples != t->color->samples) {
        static int logged;
        if (!logged++) LOGVK("depth samples %u differ from colour samples %u: depth dropped for those passes",
            t->depth->samples, t->color->samples);
        t->depth = NULL;
    }
    if (t->depth) {
        if (t->color) {
            /* A depth surface of another size than the colour target: Direct3D draws where both exist. */
            if (t->depth->width < w) w = t->depth->width;
            if (t->depth->height < h) h = t->depth->height;
            if (t->depth->width < t->color->width || t->depth->height < t->color->height) {
                static int logged;
                if (!logged++) LOGVK("depth %ux%u smaller than colour %ux%u: depth dropped for those passes",
                    t->depth->width, t->depth->height, t->color->width, t->color->height);
                t->depth = NULL;
                w = t->color->width; h = t->color->height;
            }
        } else { w = t->depth->width; h = t->depth->height; }
    }
    t->w = w; t->h = h;
}

static void wanted_target(h5r_device *d, vk_target *t)
{
    h5r_target c[4], z;
    h5r_targets(d, c, &z);
    target_of(&c[0], &z, t);
}

static int same_target(const vk_target *a, const vk_target *b)
{
    return a->color == b->color && a->depth == b->depth && a->face == b->face && a->w == b->w && a->h == b->h;
}

static uint8_t target_msrtss(const vk_target *t)
{
    return (t->color && t->color->msrtss ? MSRTSS_COLOR : 0) |
           (t->depth && t->depth->msrtss ? MSRTSS_DEPTH : 0);
}

/* ------------------------------------------- the automatic depth at Present
 * After Present nothing reads the automatic depth: the engine clears it before the next frame's first
 * depth test (the OpenGL ES backend invalidates it there too, gles_present). A tile GPU otherwise writes
 * the whole image to memory at the end of the frame's last pass and reads it back at the next one's
 * start: 22 MB each way at 2944x1840, 87 MB with 4 samples.
 *   - Read: Present makes the image's contents undefined, so the next pass clears it or does not care.
 *   - Write: a pass names its store operation when it begins, before anybody knows that it is the last
 *     one. A pass on the back buffer and the automatic depth is therefore recorded into a secondary
 *     command buffer and pass_end records its begin: Present drops the depth, every other end stores it.
 *   - The shadow map's depth surface is created with Discard = TRUE: Direct3D calls its contents invalid as
 *     soon as another depth surface is bound. The pass that such a change ends drops it the same way.
 * <data>/vk-depth-store-original = 1: store and load as before (read once per process). No GPU, vendor or
 * driver name is looked at. tests/test_vk_depth_store.py. */
static int depth_original(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    return void_native_mode_get(&cache, "vk-depth-store-original", "[vk-depth-store] original=%d (cached for this process)");
}

static void depth_undefined(vk_tex *z) { z->layout = VK_IMAGE_LAYOUT_UNDEFINED; z->stencil_set = 0; }

static vk_tex *automatic_depth(void)
{
    h5r_surface *z = h5r_dev ? h5r_dev->auto_depth : NULL;
    return z && z->has_gpu ? (vk_tex *)z->img.backend : NULL;
}

/* A secondary command buffer for a pass of `t`, or none: the pass is then recorded as before. */
static VkCommandBuffer late_buffer(const vk_target *t)
{
    vk_slot *s = &V.slots[V.cur];
    if (!t->color || !t->depth || !(t->discard || (t->color->is_bb && t->depth == automatic_depth())) || depth_original() ||
        s->late_used == LATE_PER_SLOT) return VK_NULL_HANDLE;
    if (s->late_used == s->late_count) {
        VkCommandBufferAllocateInfo ai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        ai.commandPool = s->pool; ai.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY; ai.commandBufferCount = 1;
        VkResult r = vkAllocateCommandBuffers(V.dev, &ai, &s->late[s->late_count]);
        check(r, "vkAllocateCommandBuffers (secondary)");
        if (r != VK_SUCCESS) return VK_NULL_HANDLE;
        ++s->late_count;
    }
    return s->late[s->late_used];
}

static int late_begin(const vk_target *t, const vk_rp_key *k, VkRenderPass compat, VkFramebuffer fb, const VkClearValue *values, uint32_t n)
{
    VkCommandBuffer cb = late_buffer(t);
    if (!cb) return 0;
    VkCommandBufferInheritanceInfo in = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO };
    in.renderPass = compat; in.framebuffer = fb;
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT | VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;
    bi.pInheritanceInfo = &in;
    VkResult r = vkBeginCommandBuffer(cb, &bi);
    check(r, "vkBeginCommandBuffer (secondary)");
    if (r != VK_SUCCESS) return 0;
    ++V.slots[V.cur].late_used;
    V.late_key = *k; V.late_fb = fb; V.late_value_count = n;
    memcpy(V.late_values, values, n * sizeof *values);
    V.late_cb = cb;
    reset_bound_state();          /* a secondary command buffer inherits no pipeline, set, buffer or dynamic state */
    return 1;
}

static void late_end(void)
{
    VkCommandBuffer cb = V.late_cb, frame;
    check(vkEndCommandBuffer(cb), "vkEndCommandBuffer (secondary)");
    V.late_cb = VK_NULL_HANDLE;
    frame = main_cb();
    V.late_key.ddrop = V.depth_dead;
    VkRenderPassBeginInfo bi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    bi.renderPass = render_pass(&V.late_key); bi.framebuffer = V.late_fb;
    bi.renderArea.extent.width = V.pass.w; bi.renderArea.extent.height = V.pass.h;
    bi.clearValueCount = V.late_value_count; bi.pClearValues = V.late_values;
    vkCmdBeginRenderPass(frame, &bi, VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
    vkCmdExecuteCommands(frame, 1, &cb);
    if (V.late_key.ddrop && h5r_dev) ++h5r_dev->frame_depth_drops;
    V.depth_dropped = V.late_key.ddrop;
    reset_bound_state();          /* undefined in the frame's buffer after vkCmdExecuteCommands */
}

static void pass_end(void)
{
    if (!V.pass_active) return;
    if (open_query) {
        vkCmdEndQuery(main_cb(), V.qpool, open_query->index);
        open_query->active = 0;
        open_query->split = 1;
        open_query = NULL;
    }
    V.depth_dropped = 0;
    if (V.late_cb) late_end();
    vkCmdEndRenderPass(main_cb());
    if (V.pass.color) {
        V.pass.color->layout = V.pass.color->is_bb ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        if (V.pass.color->ms_image) V.pass.color->ms_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }
    if (V.pass.depth) V.pass.depth->layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    if (V.depth_dropped) { depth_undefined(V.pass.depth); V.pass.depth->left_dead = V.pass.discard; }
    V.pass_active = 0;
    V.dyn_valid = 0;
}

/* The game went on to another target: a Discard surface that is no longer bound is not stored. */
static void pass_leave(void)
{
    if (!V.pass_active) return;
    h5r_surface *z = h5r_dev ? h5r_dev->ds : NULL;
    V.depth_dead = V.pass.discard && !depth_original() && !V.discard_reused && !(z && z->has_gpu && z->img.backend == V.pass.depth);
    pass_end();
    V.depth_dead = 0;
}

/* Begins the pass of `t`; `clear` (1 colour, 2 depth, 4 stencil) loads those
 * attachments cleared to the values given. */
static void ms_refresh(vk_tex *c);

static void pass_begin(const vk_target *t, uint32_t clear, const VkClearValue *cc, const VkClearValue *dc)
{
    vk_rp_key k;
    memset(&k, 0, sizeof k);
    uint32_t samples = t->color ? t->color->samples : t->depth ? t->depth->samples : 1;
    if (samples < 1) samples = 1;
    k.samples = samples;
    k.msrtss = target_msrtss(t);
    if (t->color && t->color->ms_image && t->color->ms_stale && !(clear & 1)) ms_refresh(t->color);
    if (t->color) {
        k.cfmt = t->color->format;
        k.cload = (clear & 1) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        if (t->color->ms_image) {
            /* Preserve samples on the explicit path and resolve into the back buffer in the subpass. */
            k.resolve = 1;
            k.cinit = t->color->ms_layout;
            t->color->ms_stale = 0;
        } else {
            k.cinit = t->color->layout;
            if (k.cinit != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL && k.cinit != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
                k.cinit != VK_IMAGE_LAYOUT_UNDEFINED) {
                transition(main_cb(), t->color, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
                k.cinit = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            }
        }
        if (k.cinit == VK_IMAGE_LAYOUT_UNDEFINED && !(clear & 1)) k.cload = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        k.cfinal = t->color->is_bb ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    if (t->depth) {
        k.dfmt = t->depth->format;
        /* Direct3D leaves such contents undefined, but a PC driver keeps them: one frame shows it, the next ones store. */
        if (t->depth->left_dead && !(clear & 2) && !V.discard_reused) {
            V.discard_reused = 1;
            LOGVK("a Discard depth %ux%u is used again without a clear: these surfaces are stored from now on", t->w, t->h);
        }
        t->depth->left_dead = 0;
        /* A stencil that never got a value has nothing to keep: the clear of the depth alone is the whole image's then
           (Direct3D's Clear without D3DCLEAR_STENCIL, the shadow map's and the scene's, otherwise reads the image back). */
        int whole = (clear & 6) == 6 || ((clear & 2) && (!format_has_stencil(k.dfmt) || (!t->depth->stencil_set && !depth_original())));
        k.dload = whole ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        if (clear & 4) t->depth->stencil_set = 1;
        k.dinit = t->depth->layout;
        if (k.dinit != VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL && k.dinit != VK_IMAGE_LAYOUT_UNDEFINED) {
            transition(main_cb(), t->depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
            k.dinit = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        }
        if (k.dinit == VK_IMAGE_LAYOUT_UNDEFINED && k.dload == VK_ATTACHMENT_LOAD_OP_LOAD) k.dload = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        k.dfinal = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    }
    VkRenderPass rp = render_pass(&k);
    VkRenderPass compat = compat_pass(k.cfmt, k.dfmt, samples, k.msrtss);
    int ms = k.resolve;
    VkFramebuffer fb = framebuffer(t->color ? (ms ? t->color->ms_view : t->color->att[t->face]) : VK_NULL_HANDLE,
        t->depth ? t->depth->att[0] : VK_NULL_HANDLE, ms ? t->color->att[0] : VK_NULL_HANDLE, t->w, t->h, compat);
    VkClearValue values[3];
    uint32_t n = 0;
    if (t->color) values[n++] = cc ? *cc : (VkClearValue){ 0 };
    if (t->depth) values[n++] = dc ? *dc : (VkClearValue){ 0 };
    if (ms) values[n++] = (VkClearValue){ 0 };
    VkRenderPassBeginInfo bi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    bi.renderPass = rp; bi.framebuffer = fb;
    bi.renderArea.extent.width = t->w; bi.renderArea.extent.height = t->h;
    bi.clearValueCount = n; bi.pClearValues = values;
    if (!late_begin(t, &k, compat, fb, values, n)) vkCmdBeginRenderPass(main_cb(), &bi, VK_SUBPASS_CONTENTS_INLINE);
    if (h5r_dev) {
        ++h5r_dev->frame_passes;
        h5r_dev->frame_loads += (t->color && k.cload == VK_ATTACHMENT_LOAD_OP_LOAD) + (t->depth && k.dload == VK_ATTACHMENT_LOAD_OP_LOAD);
    }
    V.pass = *t;
    V.pass_active = 1;
    if (t->color) t->color->used = V.serial;
    if (t->depth) t->depth->used = V.serial;
    V.dyn_valid = 0;
    /* a clear of only depth or only stencil of a combined format runs inside the pass */
    if (t->depth && (clear & 6) && k.dload != VK_ATTACHMENT_LOAD_OP_CLEAR) {
        VkClearAttachment ca = { 0 };
        ca.aspectMask = ((clear & 2) ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | ((clear & 4) && format_has_stencil(k.dfmt) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        ca.clearValue = *dc;
        VkClearRect r = { { { 0, 0 }, { t->w, t->h } }, 0, 1 };
        if (ca.aspectMask) vkCmdClearAttachments(main_cb(), 1, &ca, 1, &r);
    }
}

static void target_select(h5r_device *d, vk_target *t)
{
    wanted_target(d, t);
    if (V.pass_active && !same_target(t, &V.pass)) pass_leave();
}

static void clear_values(uint32_t color, float z, uint32_t stencil, VkClearValue *cc, VkClearValue *dc)
{
    cc->color.float32[0] = (float)((color >> 16) & 255) / 255.0f;
    cc->color.float32[1] = (float)((color >> 8) & 255) / 255.0f;
    cc->color.float32[2] = (float)(color & 255) / 255.0f;
    cc->color.float32[3] = (float)(color >> 24) / 255.0f;
    dc->depthStencil.depth = z;
    dc->depthStencil.stencil = stencil;
}

/* Clears rects (x0,y0,x1,y1) of target `t`; a full one as the first operation becomes the pass's load. */
static void clear_target(const vk_target *t, uint32_t flags, const int32_t *rects, uint32_t count, uint32_t color,
    float z, uint32_t stencil)
{
    if (!t->color) flags &= ~1u;
    if (!t->depth) flags &= ~6u;
    if (!flags) return;
    VkClearValue cc, dc;
    clear_values(color, z, stencil, &cc, &dc);
    VkClearRect cr[64];
    uint32_t n = 0;
    int full = 0;
    for (uint32_t i = 0; i < count && n < 64; ++i) {
        int32_t x0 = rects[4 * i], y0 = rects[4 * i + 1], x1 = rects[4 * i + 2], y1 = rects[4 * i + 3];
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > (int32_t)t->w) x1 = (int32_t)t->w;
        if (y1 > (int32_t)t->h) y1 = (int32_t)t->h;
        if (x1 <= x0 || y1 <= y0) continue;
        if (x0 == 0 && y0 == 0 && x1 == (int32_t)t->w && y1 == (int32_t)t->h) full = 1;
        cr[n].rect.offset.x = x0; cr[n].rect.offset.y = y0;
        cr[n].rect.extent.width = (uint32_t)(x1 - x0); cr[n].rect.extent.height = (uint32_t)(y1 - y0);
        cr[n].baseArrayLayer = 0; cr[n].layerCount = 1;
        ++n;
    }
    if (!n) return;
    if (V.pass_active && !same_target(t, &V.pass)) pass_end();
    if (!V.pass_active && full) { pass_begin(t, flags, &cc, &dc); return; }
    if (!V.pass_active) pass_begin(t, 0, NULL, NULL);
    VkClearAttachment ca[2];
    uint32_t m = 0;
    if (flags & 1) { ca[m].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; ca[m].colorAttachment = 0; ca[m].clearValue = cc; ++m; }
    if (flags & 6) {
        if (flags & 4) t->depth->stencil_set = 1;
        VkImageAspectFlags a = ((flags & 2) ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) |
            ((flags & 4) && format_has_stencil(t->depth->format) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        if (a) { ca[m].aspectMask = a; ca[m].colorAttachment = 0; ca[m].clearValue = dc; ++m; }
    }
    if (m) vkCmdClearAttachments(main_cb(), m, ca, n, cr);
}

static void vk_clear(h5r_device *d, uint32_t count, const int32_t *rects, uint32_t flags, uint32_t color, float z,
    uint32_t stencil)
{
    if (!V.ready) return;
    vk_target t;
    target_select(d, &t);
    /* The viewport, and the scissor when it is on; explicit rects are clipped to the viewport. */
    int32_t x0 = (int32_t)d->st.viewport[0], y0 = (int32_t)d->st.viewport[1];
    int32_t x1 = x0 + (int32_t)d->st.viewport[2], y1 = y0 + (int32_t)d->st.viewport[3];
    if (d->st.rs[174]) {
        int32_t sl = (int32_t)d->st.scissor[0], st = (int32_t)d->st.scissor[1];
        int32_t sr = sl + (int32_t)d->st.scissor[2], sb = st + (int32_t)d->st.scissor[3];
        if (sl > x0) x0 = sl;
        if (st > y0) y0 = st;
        if (sr < x1) x1 = sr;
        if (sb < y1) y1 = sb;
    }
    int32_t clipped[64 * 4];
    uint32_t n = 0;
    if (!count) {
        clipped[0] = x0; clipped[1] = y0; clipped[2] = x1; clipped[3] = y1;
        n = 1;
    } else {
        for (uint32_t i = 0; i < count && i < 64; ++i) {
            int32_t a = rects[4 * i] > x0 ? rects[4 * i] : x0, b = rects[4 * i + 1] > y0 ? rects[4 * i + 1] : y0;
            int32_t c = rects[4 * i + 2] < x1 ? rects[4 * i + 2] : x1, e = rects[4 * i + 3] < y1 ? rects[4 * i + 3] : y1;
            if (c <= a || e <= b) continue;
            clipped[4 * n] = a; clipped[4 * n + 1] = b; clipped[4 * n + 2] = c; clipped[4 * n + 3] = e;
            ++n;
        }
    }
    for (uint32_t i = 0; i < n; ++i) h5r_scale_edges(d, &clipped[4 * i]);
    clear_target(&t, flags, clipped, n, color, z, stencil);
}

static void vk_fill(h5r_device *d, const h5r_target *dst, const uint32_t *rect, uint32_t color)
{
    (void)d;
    if (!V.ready) return;
    vk_target t;
    target_of(dst, NULL, &t);
    if (!t.color) return;
    int32_t r[4] = { (int32_t)rect[0], (int32_t)rect[1], (int32_t)rect[2], (int32_t)rect[3] };
    clear_target(&t, 1, r, 1, color, 1.0f, 0);
}

/* ============================================================== modules */
static uint64_t fnv64(const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

static VkShaderModule words_module(const uint32_t *words, uint32_t count)
{
    VkShaderModuleCreateInfo ci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    ci.codeSize = (size_t)count * 4; ci.pCode = words;
    VkShaderModule module = VK_NULL_HANDLE;
    check(vkCreateShaderModule(V.dev, &ci, NULL, &module), "vkCreateShaderModule");
    return module;
}

static VkShaderModule library_module(const h5r_lib_shader *lib)
{
    h5r_lib_shader *entry = (h5r_lib_shader *)lib;
    if (!entry->backend_module && lib->spirv) entry->backend_module = (uint64_t)(uintptr_t)words_module(lib->spirv, lib->spv_words);
    return (VkShaderModule)(uintptr_t)entry->backend_module;
}

static VkShaderModule builtin_module(int which)
{
    if (!V.builtin_modules[which]) {
        const h5r_lib_builtin *b = &h5r_shader_library.builtins[which];
        V.builtin_modules[which] = words_module(h5r_shader_library.spv + b->spv, b->spv_words);
    }
    return V.builtin_modules[which];
}

static void spec_add(vk_module *m, uint32_t id, int32_t value)
{
    if (m->spec_count >= sizeof m->spec_data / sizeof m->spec_data[0]) return;
    uint32_t n = m->spec_count++;
    m->spec_map[n].constantID = id;
    m->spec_map[n].offset = 4 * n;
    m->spec_map[n].size = 4;
    m->spec_data[n] = value;
}

static void sampler_binding(vk_module *m, uint32_t binding, uint32_t type)
{
    if (binding < 4 || binding > 23) return;
    m->samplers |= 1u << binding;
    m->sampler_types |= (uint64_t)type << (2 * binding);
}

/* The variant of a stage for this draw: the program and its constants. */
static vk_module *module_get(int pixel, const h5r_draw *draw, uint64_t variant, const uint8_t modes[16])
{
    const h5r_lib_shader *lib = pixel ? draw->ps : draw->vs;
    const uint8_t *ff = pixel ? draw->ff.ps : draw->ff.vs;
    size_t ff_size = pixel ? sizeof draw->ff.ps : sizeof draw->ff.vs;
    uint32_t ff_hash = lib ? 0 : (pixel ? draw->ff.ps_hash : draw->ff.vs_hash);
    unsigned bucket = ((uint32_t)(uintptr_t)lib * 2654435761u ^ (uint32_t)variant * 40503u ^ (uint32_t)(variant >> 32) ^ ff_hash ^
                       (uint32_t)pixel) & 255u;
    for (vk_module *m = V.modules[bucket]; m; m = m->next) {
        if (m->pixel != pixel || m->lib != lib || m->variant != variant || m->ff_hash != ff_hash) continue;
        if (!lib && memcmp(m->ff, ff, ff_size)) continue;
        return m->module ? m : NULL;
    }
    vk_module *m = (vk_module *)calloc(1, sizeof *m);
    m->pixel = pixel; m->lib = lib; m->variant = variant; m->ff_hash = ff_hash;
    if (!lib) memcpy(m->ff, ff, ff_size);
    m->uid = ++V.next_uid;
    if (lib) {
        m->module = library_module(lib);
        for (uint32_t reg = 0; reg < 16; ++reg)
            if (lib->samplers & (1u << reg)) sampler_binding(m, (pixel ? 4u : 20u) + reg, (lib->sampler_types >> (2 * reg)) & 3u);
        if (pixel) {
            spec_add(m, 20, draw->alpha_func);
            spec_add(m, 21, draw->fog);
            spec_add(m, 22, draw->ui_filter);
        } else {
            m->inputs = lib->input_mask;
            for (uint32_t loc = 0; loc < 16; ++loc)
                if (lib->input_mask & (1u << loc)) spec_add(m, loc, modes[loc]);
            spec_add(m, 16, draw->fog_depth);
        }
    } else if (h5r_ff_valid(&draw->ff, pixel)) {
        m->module = builtin_module(pixel ? H5R_BUILTIN_FF_PS : H5R_BUILTIN_FF_VS);
        uint32_t ids[128];
        int32_t values[128];
        int n = h5r_ff_spec(&draw->ff, pixel, ids, values, 128);
        for (int i = 0; i < n; ++i) spec_add(m, ids[i], values[i]);
        if (pixel) {
            int32_t kind[8] = { 0 }, has[8] = { 0 };
            for (int i = 0; i < n; ++i) {
                if (ids[i] < 40 || ids[i] >= 120) continue;
                uint32_t s = (ids[i] - 40) / 10, k = (ids[i] - 40) % 10;
                if (k == 6) kind[s] = values[i];
                if (k == 8) has[s] = values[i];
            }
            for (uint32_t s = 0; s < 8; ++s) if (has[s]) sampler_binding(m, 4 + s, (uint32_t)kind[s]);
        } else {
            m->inputs = H5R_FF_INPUTS;
            for (uint32_t loc = 0; loc < 16; ++loc)
                if (H5R_FF_INPUTS & (1u << loc)) spec_add(m, loc, modes[loc]);
        }
    }
    m->next = V.modules[bucket];
    V.modules[bucket] = m;
    return m->module ? m : NULL;
}

/* ============================================================ pipelines */
static VkFormat vertex_format(uint8_t type)
{
    switch (type) {
    case 0: return VK_FORMAT_R32_SFLOAT;
    case 1: return VK_FORMAT_R32G32_SFLOAT;
    case 2: return VK_FORMAT_R32G32B32_SFLOAT;
    case 3: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case 4: return VK_FORMAT_R8G8B8A8_UNORM;          /* D3DCOLOR: shaders swizzle from BGRA */
    case 5: return VK_FORMAT_R8G8B8A8_UNORM;          /* integer types through normalized formats, scaled back */
    case 6: return VK_FORMAT_R16G16_SNORM;
    case 7: return VK_FORMAT_R16G16B16A16_SNORM;
    case 8: return VK_FORMAT_R8G8B8A8_UNORM;
    case 9: return VK_FORMAT_R16G16_SNORM;
    case 10: return VK_FORMAT_R16G16B16A16_SNORM;
    case 11: return VK_FORMAT_R16G16_UNORM;
    case 12: return VK_FORMAT_R16G16B16A16_UNORM;
    case 13: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case 14: return VK_FORMAT_A2B10G10R10_SNORM_PACK32;
    case 15: return VK_FORMAT_R16G16_SFLOAT;
    case 16: return VK_FORMAT_R16G16B16A16_SFLOAT;
    default: return VK_FORMAT_UNDEFINED;
    }
}

static VkBlendFactor blend_factor(uint32_t b)
{
    switch (b) {
    case 1: return VK_BLEND_FACTOR_ZERO; case 2: return VK_BLEND_FACTOR_ONE;
    case 3: return VK_BLEND_FACTOR_SRC_COLOR; case 4: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 5: return VK_BLEND_FACTOR_SRC_ALPHA; case 6: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case 7: return VK_BLEND_FACTOR_DST_ALPHA; case 8: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case 9: return VK_BLEND_FACTOR_DST_COLOR; case 10: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case 11: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case 14: return VK_BLEND_FACTOR_CONSTANT_COLOR; case 15: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    default: return VK_BLEND_FACTOR_ONE;
    }
}

static VkBlendOp blend_op(uint32_t op)
{
    static const VkBlendOp ops[6] = { VK_BLEND_OP_ADD, VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT,
        VK_BLEND_OP_MIN, VK_BLEND_OP_MAX };
    return ops[op < 6 ? op : 1];
}

static uint8_t stencil_op(uint32_t op) { return (uint8_t)(op >= 1 && op <= 8 ? op - 1 : 0); }
static uint8_t compare_op(uint32_t f, uint8_t fallback) { return (uint8_t)(f >= 1 && f <= 8 ? f - 1 : fallback); }

static VkPrimitiveTopology topology(uint32_t type)
{
    switch (type) {
    case 1: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case 2: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case 3: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case 5: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case 6: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

static VkPipeline pipeline_get(const vk_pipe_key *k, const vk_module *vs, const vk_module *ps)
{
    /* The full key includes shader variants, target compatibility, render state and vertex layout. */
    if (V.last_pipe && !memcmp(&V.last_pipe->key, k, sizeof *k))
        return V.last_pipe->pipe;
    uint32_t h = (uint32_t)fnv64(k, sizeof *k);
    unsigned slot = h & 1023u;
    for (vk_pipe *p = V.pipes[slot]; p; p = p->next)
        if (p->hash == h && !memcmp(&p->key, k, sizeof *k)) {
            V.last_pipe = p;
            return p->pipe;
        }
    VkPipelineShaderStageCreateInfo stages[2] = { { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
                                                  { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO } };
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT; stages[0].module = vs->module; stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; stages[1].module = ps->module; stages[1].pName = "main";
    VkSpecializationInfo spec[2] = {
        { vs->spec_count, vs->spec_map, 4u * vs->spec_count, vs->spec_data },
        { ps->spec_count, ps->spec_map, 4u * ps->spec_count, ps->spec_data } };
    if (vs->spec_count) stages[0].pSpecializationInfo = &spec[0];
    if (ps->spec_count) stages[1].pSpecializationInfo = &spec[1];
    VkVertexInputBindingDescription binds[17];
    VkVertexInputAttributeDescription attrs[16];
    uint32_t nb = 0;
    for (uint32_t b = 0; b < 17; ++b) {
        if (!(k->bindings & (1u << b))) continue;
        binds[nb].binding = b; binds[nb].stride = k->stride[b]; binds[nb].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
        ++nb;
    }
    for (uint32_t i = 0; i < k->nattr; ++i) {
        attrs[i].location = k->attr[i].loc; attrs[i].binding = k->attr[i].binding;
        uint8_t f = k->attr[i].format;
        attrs[i].format = f == 255 ? VK_FORMAT_R32G32B32A32_SFLOAT : vertex_format(f);
        attrs[i].offset = k->attr[i].offset;
    }
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    vi.vertexBindingDescriptionCount = nb; vi.pVertexBindingDescriptions = binds;
    vi.vertexAttributeDescriptionCount = k->nattr; vi.pVertexAttributeDescriptions = attrs;
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    ia.topology = (VkPrimitiveTopology)k->topology;
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vp.viewportCount = 1; vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    /* Direct3D's clockwise front stays clockwise in Vulkan's y-down framebuffer. */
    rs.cullMode = k->cull == 2 ? VK_CULL_MODE_FRONT_BIT : k->cull == 3 ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rs.depthBiasEnable = k->bias;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = k->samples > 1 ? (VkSampleCountFlagBits)k->samples : VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    ds.depthTestEnable = k->ztest; ds.depthWriteEnable = k->zwrite;
    ds.depthCompareOp = (VkCompareOp)k->zfunc;
    ds.stencilTestEnable = k->stencil;
    ds.front.failOp = (VkStencilOp)k->sfail; ds.front.depthFailOp = (VkStencilOp)k->szfail; ds.front.passOp = (VkStencilOp)k->spass;
    ds.front.compareOp = (VkCompareOp)k->sfunc;
    ds.back = ds.front;
    if (k->twosided) {
        ds.back.failOp = (VkStencilOp)k->bfail; ds.back.depthFailOp = (VkStencilOp)k->bzfail;
        ds.back.passOp = (VkStencilOp)k->bpass; ds.back.compareOp = (VkCompareOp)k->bfunc;
    }
    VkPipelineColorBlendAttachmentState cb = { 0 };
    cb.blendEnable = k->blend;
    cb.srcColorBlendFactor = (VkBlendFactor)k->src; cb.dstColorBlendFactor = (VkBlendFactor)k->dst;
    cb.colorBlendOp = (VkBlendOp)k->op;
    cb.srcAlphaBlendFactor = (VkBlendFactor)k->asrc; cb.dstAlphaBlendFactor = (VkBlendFactor)k->adst;
    cb.alphaBlendOp = (VkBlendOp)k->aop;
    cb.colorWriteMask = k->wmask;
    VkPipelineColorBlendStateCreateInfo bs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    bs.attachmentCount = k->has_color ? 1 : 0; bs.pAttachments = &cb;
    VkDynamicState dyn[7] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
        VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE,
        VK_DYNAMIC_STATE_DEPTH_BIAS };
    VkPipelineDynamicStateCreateInfo dy = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dy.dynamicStateCount = 7; dy.pDynamicStates = dyn;
    VkGraphicsPipelineCreateInfo ci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    ci.stageCount = 2; ci.pStages = stages;
    ci.pVertexInputState = &vi; ci.pInputAssemblyState = &ia; ci.pViewportState = &vp;
    ci.pRasterizationState = &rs; ci.pMultisampleState = &ms; ci.pDepthStencilState = &ds;
    ci.pColorBlendState = &bs; ci.pDynamicState = &dy;
    ci.layout = V.layout;
    ci.renderPass = compat_pass((VkFormat)k->cfmt, (VkFormat)k->dfmt, k->samples, k->msrtss);
    VkPipeline pipe = VK_NULL_HANDLE;
    uint64_t build_start = void_perf_now_ns();
    void_blocking_begin();
    VkResult r = vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &ci, NULL, &pipe);
    void_blocking_end();
    void_perf_add(VOID_PERF_PROGRAM_LINK, void_perf_now_ns() - build_start, 0);
    if (r != VK_SUCCESS) LOGVK("vkCreateGraphicsPipelines failed: %d (vs %s ps %s)", (int)r,
        vs->lib ? vs->lib->name : "ff", ps->lib ? ps->lib->name : "ff");
    vk_pipe *p = (vk_pipe *)calloc(1, sizeof *p);
    p->key = *k; p->hash = h; p->pipe = pipe;
    p->next = V.pipes[slot];
    V.pipes[slot] = p;
    V.last_pipe = p;
    ++V.pipe_count; ++V.pipes_new;
    return pipe;
}

/* The blob is taken on the render thread (VkPipelineCache is internally synchronized);
 * the file is written by a detached thread so a periodic save never stalls a frame.
 * A kill during the write leaves the previous file: tmp + rename. */
typedef struct { char path[1200]; size_t size; unsigned char data[]; } pcache_job;
static atomic_int pcache_writing;

static void pcache_write(const pcache_job *job)
{
    char tmp[1210];
    snprintf(tmp, sizeof tmp, "%s.tmp", job->path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    int ok = fwrite(job->data, 1, job->size, f) == job->size;
    if (fclose(f) == 0 && ok) rename(tmp, job->path); else unlink(tmp);
}

static void *pcache_thread(void *arg)
{
    pcache_job *job = arg;
    pcache_write(job);
    free(job);
    atomic_store(&pcache_writing, 0);
    return NULL;
}

static void pipeline_cache_save_mode(int background)
{
    if (!V.pcache || !V.cache_dir[0] || !V.pipes_new) return;
    if (atomic_load(&pcache_writing)) {
        if (background) return;        /* retried at the next period: pipes_new stays */
        while (atomic_load(&pcache_writing)) usleep(1000);
    }
    size_t size = 0;
    if (vkGetPipelineCacheData(V.dev, V.pcache, &size, NULL) != VK_SUCCESS || !size) return;
    pcache_job *job = malloc(sizeof *job + size);
    if (!job) return;
    job->size = size;
    if (vkGetPipelineCacheData(V.dev, V.pcache, &job->size, job->data) != VK_SUCCESS) { free(job); return; }
    snprintf(job->path, sizeof job->path, "%s/pipelines.bin", V.cache_dir);
    V.pipes_new = 0;
    if (background) {
        pthread_attr_t attr;
        pthread_t thread;
        atomic_store(&pcache_writing, 1);
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        void_native_worker_affinity_begin();
        int rc = pthread_create(&thread, &attr, pcache_thread, job);
        void_native_worker_affinity_end();
        pthread_attr_destroy(&attr);
        if (rc == 0) return;
        atomic_store(&pcache_writing, 0);
    }
    pcache_write(job);
    free(job);
}

static void pipeline_cache_save(void) { pipeline_cache_save_mode(0); }

const char *h5r_vk_programs_kept(uint64_t *driver, uint64_t *amount)
{
    size_t size = 0;
    uint64_t mark[2];
    if (!V.pcache || !V.cache_dir[0] || vkGetPipelineCacheData(V.dev, V.pcache, &size, NULL) != VK_SUCCESS) return NULL;
    /* No room for this session's pipelines: a driver that hands out a header only, whatever it keeps elsewhere. */
    if (size < 32u + 64u * (size_t)V.pipe_count) return NULL;
    memcpy(mark, V.props.pipelineCacheUUID, sizeof mark);
    *driver = mark[0] ^ mark[1] ^ (uint64_t)V.props.driverVersion << 32 ^ V.props.deviceID;
    *amount = size;
    return V.cache_dir;
}

/* ============================================================= samplers */
static VkSampler sampler_for(const uint32_t *ss, uint32_t levels, int compare_ok)
{
    (void)compare_ok;
    uint32_t mag = ss[5], min = ss[6], mip = levels > 1 ? ss[7] : 0;
    uint32_t au = ss[1], av = ss[2], aw = ss[3];
    uint32_t aniso = (min == 3 || mag == 3) ? (ss[10] ? ss[10] : 1) : 1;
    uint32_t max_level = levels > 1 && ss[9] < levels ? ss[9] : 0;
    float bias;
    memcpy(&bias, &ss[8], 4);
    if (!(bias > -16.0f && bias < 16.0f)) bias = 0.0f;
    int32_t bias_q = (int32_t)(bias * 64.0f);
    uint64_t key = (uint64_t)mag | (uint64_t)min << 4 | (uint64_t)mip << 8 | (uint64_t)au << 12 | (uint64_t)av << 16 |
                   (uint64_t)aw << 20 | (uint64_t)(aniso & 31) << 24 | (uint64_t)(max_level & 15) << 29 |
                   (uint64_t)(uint16_t)bias_q << 33 | (uint64_t)(levels > 1) << 49;
    for (int i = 0; i < V.sampler_count; ++i) if (V.samplers[i].key == key) return V.samplers[i].s;
    /* border and mirror-once fall back to clamp and mirror, as the GLES layer does */
    static const VkSamplerAddressMode wraps[6] = { VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT,
        VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT };
    VkSamplerCreateInfo ci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    ci.magFilter = mag == 1 ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    ci.minFilter = min == 1 ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    ci.mipmapMode = mip == 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    ci.addressModeU = wraps[au < 6 ? au : 1];
    ci.addressModeV = wraps[av < 6 ? av : 1];
    ci.addressModeW = wraps[aw < 6 ? aw : 1];
    ci.mipLodBias = bias;
    ci.minLod = (float)max_level;
    ci.maxLod = mip ? 1000.0f : (float)max_level;
    if (V.has_aniso && aniso > 1) {
        ci.anisotropyEnable = VK_TRUE;
        ci.maxAnisotropy = (float)aniso < V.max_aniso ? (float)aniso : V.max_aniso;
    }
    VkSampler s = VK_NULL_HANDLE;
    check(vkCreateSampler(V.dev, &ci, NULL, &s), "vkCreateSampler");
    if (V.sampler_count == V.sampler_cap) {
        int cap = V.sampler_cap ? V.sampler_cap * 2 : 64;
        struct vk_sampler *grown = (struct vk_sampler *)realloc(V.samplers, (size_t)cap * sizeof *grown);
        if (!grown) return s;
        V.samplers = grown;
        V.sampler_cap = cap;
    }
    V.samplers[V.sampler_count].key = key; V.samplers[V.sampler_count].s = s; ++V.sampler_count;
    return s;
}

/* ========================================================== descriptors */
static VkDescriptorSet descriptor_alloc(VkDescriptorSetLayout layout)
{
    vk_slot *s = &V.slots[V.cur];
    for (;;) {
        if (s->dpool_cur == s->dpool_count) {
            if (s->dpool_count == 16) return VK_NULL_HANDLE;
            VkDescriptorPoolSize sizes[2] = { { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 4 * 1024 },
                                              { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8 * 1024 } };
            VkDescriptorPoolCreateInfo ci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
            ci.maxSets = 1024; ci.poolSizeCount = 2; ci.pPoolSizes = sizes;
            if (vkCreateDescriptorPool(V.dev, &ci, NULL, &s->dpools[s->dpool_count]) != VK_SUCCESS) return VK_NULL_HANDLE;
            ++s->dpool_count;
        }
        VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        ai.descriptorPool = s->dpools[s->dpool_cur]; ai.descriptorSetCount = 1; ai.pSetLayouts = &layout;
        VkDescriptorSet set;
        VkResult r = vkAllocateDescriptorSets(V.dev, &ai, &set);
        if (r == VK_SUCCESS) return set;
        ++s->dpool_cur;
    }
}

enum { UBO_CONST = 256 * 16 + 64 * 16, UBO_FF = sizeof(h5r_ff_uniforms), UBO_PORT = sizeof(h5r_port_block) };
_Static_assert(UBO_KEEP >= UBO_CONST && UBO_KEEP >= UBO_FF && UBO_KEEP >= UBO_PORT, "every uniform block can be reused");

/* Pools belong to individual fence-protected frame slots and are never reset.
 * A hit is immutable while recorded/submitted commands reference it. On a miss,
 * only an entry whose last readers completed may be rewritten. Sixteen probes
 * bound CPU cost; if they are all busy, use the ordinary transient frame pool. */
static vk_draw_set *draw_set_cache(vk_slot *slot, uint64_t hash, uint32_t used,
    const vk_texture_binding *bindings, uint32_t count, int *hit)
{
    uint32_t start = (uint32_t)(hash ^ (hash >> 32));
    vk_draw_set *candidate = NULL;
    unsigned probes = vk_persistent_sets ? 16u : 1u;
    unsigned mask = vk_persistent_sets ? PERSISTENT_SETS_PER_SLOT - 1u : DRAW_SETS_PER_SLOT - 1u;
    for (unsigned i = 0; i < probes; ++i) {
        vk_draw_set *entry = vk_persistent_sets ? &slot->persistent_sets[(start + i) & mask] :
                                                &slot->draw_sets[start & mask];
        if (entry->set && (vk_persistent_sets || entry->serial == V.serial) &&
            entry->image_epoch == vk_image_epoch && entry->uniform_epoch == vk_uniform_epoch &&
            entry->hash == hash && entry->used == used && !memcmp(entry->bindings, bindings, count * sizeof *bindings)) {
            entry->serial = V.serial;
            *hit = 1;
            return entry;
        }
        if (!entry->set) { *hit = 0; return entry; }
        if ((!vk_persistent_sets || entry->serial <= V.completed) &&
            (!candidate || entry->serial < candidate->serial)) candidate = entry;
    }
    *hit = 0;
    return candidate;
}

static VkDescriptorSet persistent_descriptor_alloc(vk_slot *slot)
{
    if (!slot->persistent_pool) {
        VkDescriptorPoolSize sizes[2] = {
            { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 4u * PERSISTENT_SETS_PER_SLOT },
            { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 20u * PERSISTENT_SETS_PER_SLOT } };
        VkDescriptorPoolCreateInfo ci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
        ci.maxSets = PERSISTENT_SETS_PER_SLOT; ci.poolSizeCount = 2; ci.pPoolSizes = sizes;
        if (vkCreateDescriptorPool(V.dev, &ci, NULL, &slot->persistent_pool) != VK_SUCCESS) return VK_NULL_HANDLE;
    }
    VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    ai.descriptorPool = slot->persistent_pool; ai.descriptorSetCount = 1; ai.pSetLayouts = &V.dsl;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(V.dev, &ai, &set) != VK_SUCCESS) return VK_NULL_HANDLE;
    return set;
}

static uint32_t ubo_put(const void *data, uint32_t size)
{
    uint32_t at = ring_alloc(&V.uniforms, size ? size : 16, V.ubo_align);
    if (size) memcpy(V.uniforms.mem.map + at, data, size);
    return at;
}

/* Only reuse within the same recording serial. A ring wrap/growth can drain the
 * command buffers and recycle bytes; that advances V.serial before another hit.
 * Separate lanes prevent VS/PS/FF/port blocks from evicting each other. */
static uint32_t ubo_cached(const void *data, uint32_t size, unsigned lane)
{
    if (vk_uniform_reuse && uniform_last[lane].serial == V.serial && uniform_last[lane].size == size &&
        !memcmp(uniform_last[lane].bytes, data, size))
        return uniform_last[lane].offset;
    uint32_t at = ubo_put(data, size);
    if (size > sizeof uniform_last[lane].bytes) {
        uniform_last[lane].serial = 0;          /* never a serial: the next block of this lane is written */
        return at;
    }
    memcpy(uniform_last[lane].bytes, data, size);
    uniform_last[lane].serial = V.serial;
    uniform_last[lane].size = size;
    uniform_last[lane].offset = at;
    return at;
}

static void draw_bind_set(VkCommandBuffer cb, VkDescriptorSet set, const uint32_t offsets[4])
{
    if (!vk_uniform_reuse || V.cur_set != set || memcmp(bound_offsets, offsets, sizeof bound_offsets)) {
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, V.layout, 0, 1, &set, 4, offsets);
        ++vk_descriptor_binds;
        memcpy(bound_offsets, offsets, sizeof bound_offsets);
        V.cur_set = set;
    }
}

/* Cache the converted constant so changing between D16 and D24 updates dynamic state.
 * Floating depth retains the previous approximation; exact normalized bias needs depth_bias_control. */
static void vk_set_depth_bias(VkCommandBuffer cb, VkFormat depth_fmt, float bias, float slope)
{
    int d16 = depth_fmt == VK_FORMAT_D16_UNORM || depth_fmt == VK_FORMAT_D16_UNORM_S8_UINT;
    float constant = bias * (d16 ? 65535.0f : 16777215.0f);
    if (!V.dyn_valid || constant != V.cur_bias[0] || slope != V.cur_bias[1]) {
        vkCmdSetDepthBias(cb, constant, 0.0f, slope);
        V.cur_bias[0] = constant;
        V.cur_bias[1] = slope;
    }
}

/* ================================================================ draw */
static void vk_draw(h5r_device *d, const h5r_draw *draw)
{
    if (!V.ready) return;
    vk_target t;
    target_select(d, &t);
    if (!t.color && !t.depth) return;
    uint8_t modes[16];
    uint64_t decode = h5r_decode_modes(d, draw->vs, 1, modes);
    vk_module *vs = module_get(0, draw, decode | (uint64_t)draw->fog_depth << 48, modes);
    vk_module *ps = module_get(1, draw, draw->ps ? (uint64_t)draw->alpha_func | ((uint64_t)draw->fog << 4) |
        ((uint64_t)draw->ui_filter << 8) : 0, NULL);
    if (!vs || !ps) return;
    const uint32_t *rs = d->st.rs;
    const d3d_state *st = &d->st;
    /* Reserve both rings before writing either one. A wrap can submit earlier commands and
     * advance the serial, so these allocations must be marked after both reservations. */
    if (draw->up_vertices || draw->up_indices) {
        if (draw->up_vertex_bytes + draw->up_index_bytes + H5R_STREAM_SLACK > V.stream.chunk) {
            static int logged;
            if (logged++ < 8) LOGVK("draw of %u vertex and %u index bytes is larger than a stream chunk: skipped",
                draw->up_vertex_bytes, draw->up_index_bytes);
            return;
        }
        ring_reserve(&V.stream, draw->up_vertex_bytes + draw->up_index_bytes + 32u);
    }
    static uint8_t constants[UBO_CONST];
    uint32_t offs[4] = { 0, 0, 0, 0 };
    int parts = draw->parts > 1 && draw->parts <= 32 ? draw->parts : 1;
    ring_reserve(&V.uniforms, 2u * UBO_CONST + UBO_FF + (uint32_t)parts * UBO_PORT + (4u + (uint32_t)parts) * V.ubo_align);
    if (draw->vs) offs[0] = ubo_cached(constants, h5r_pack_constants(draw->vs, st, constants, sizeof constants), 0);
    if (draw->ps) offs[1] = ubo_cached(constants, h5r_pack_constants(draw->ps, st, constants, sizeof constants), 1);
    if (!draw->vs || !draw->ps) {
        static h5r_ff_uniforms ffu;
        h5r_ff_uniforms_fill(d, draw, &ffu);
        offs[2] = ubo_cached(&ffu, sizeof ffu, 2);
    }
    h5r_port_block port;
    h5r_port_block_fill(d, draw, 1.0f, t.h, &port);
    offs[3] = ubo_cached(&port, sizeof port, 3);
    /* a battle transition's layers: the port blocks of the other quads now, before the pass begins */
    uint32_t part_offs[32];
    part_offs[0] = offs[3];
    for (int part = 1; part < parts; ++part) {
        h5r_port_block_part(draw, part, &port);
        part_offs[part] = ubo_cached(&port, sizeof port, 3);
    }
    uint32_t up_vb = 0, up_ib = 0;
    if (draw->up_vertices) {
        up_vb = ring_alloc(&V.stream, draw->up_vertex_bytes, 16);
        uint8_t *dst = V.stream.mem.map + up_vb;
        int large = draw->up_vertex_bytes >= (1u << 20);
        if (large) void_blocking_begin();
        if (draw->up_vertex_order)
            h5r_gather_copy(dst, draw->up_vertices, draw->up_vertex_order, draw->num_vertices, draw->up_stride);
        else memcpy(dst, draw->up_vertices, draw->up_vertex_bytes);
        if (large) void_blocking_end();
    }
    if (draw->up_indices) {
        up_ib = ring_alloc(&V.stream, draw->up_index_bytes, 4);
        int large = draw->up_index_bytes >= (1u << 20);
        if (large) void_blocking_begin();
        memcpy(V.stream.mem.map + up_ib, draw->up_indices, draw->up_index_bytes);
        if (large) void_blocking_end();
    }
    /* ---- pipeline key */
    vk_pipe_key k;
    memset(&k, 0, sizeof k);
    k.vs_uid = vs->uid; k.ps_uid = ps->uid;
    k.has_color = t.color != NULL; k.has_depth = t.depth != NULL;
    k.cfmt = t.color ? (uint32_t)t.color->format : 0;
    k.dfmt = t.depth ? (uint32_t)t.depth->format : 0;
    k.samples = t.color ? t.color->samples : t.depth ? t.depth->samples : 1;
    if (!k.samples) k.samples = 1;
    k.msrtss = target_msrtss(&t);
    k.topology = (uint8_t)topology(draw->primitive);
    k.cull = rs[22] == 2 ? 2 : rs[22] == 3 ? 3 : 1;
    int depth_ok = t.depth != NULL;
    k.ztest = depth_ok && rs[7] != 0;
    k.zwrite = k.ztest && rs[14] != 0;
    k.zfunc = compare_op(rs[23], 7);
    if (depth_ok && rs[52] && t.depth->stencil) {
        t.depth->stencil_set = 1;
        k.stencil = 1;
        k.sfail = stencil_op(rs[53]); k.szfail = stencil_op(rs[54]); k.spass = stencil_op(rs[55]); k.sfunc = compare_op(rs[56], 7);
        if (rs[185]) {
            /* two-sided: D3D's CCW ops for the faces Direct3D calls counter-clockwise (Vulkan's back) */
            k.twosided = 1;
            k.bfail = stencil_op(rs[186]); k.bzfail = stencil_op(rs[187]); k.bpass = stencil_op(rs[188]); k.bfunc = compare_op(rs[189], 7);
        }
    }
    if (rs[27]) {
        k.blend = 1;
        k.src = (uint8_t)blend_factor(rs[19]);
        k.dst = (uint8_t)blend_factor(rs[20]);
        k.op = (uint8_t)blend_op(rs[171]);
        if (rs[206]) {
            k.asrc = (uint8_t)blend_factor(rs[207]); k.adst = (uint8_t)blend_factor(rs[208]); k.aop = (uint8_t)blend_op(rs[209]);
        } else { k.asrc = k.src; k.adst = k.dst; k.aop = k.op; }
    }
    k.wmask = (uint8_t)(rs[168] & 15u);
    float bias, slope;
    memcpy(&bias, &rs[195], 4);
    memcpy(&slope, &rs[175], 4);
    k.bias = depth_ok && (bias != 0.0f || slope != 0.0f);
    /* ---- vertex input: each declared input from its element, or a constant (0,0,0,1) */
    VkBuffer vbs[17] = { 0 };
    VkDeviceSize vb_offsets[17] = { 0 };
    uint32_t missing = 0;                                    /* attributes that read the constant */
    for (uint32_t loc = 0; loc < 16; ++loc) {
        if (!(vs->inputs & (1u << loc))) continue;
        const d3d_vertex_element *e = h5r_input_element(d, draw->vs, loc);
        uint32_t i = k.nattr++;
        k.attr[i].loc = (uint8_t)loc;
        uint32_t tbit = e && e->type < 32 ? 1u << e->type : 0;
        h5r_buffer *b = e && e->stream < 16 && !draw->up_vertices ? (h5r_buffer *)st->streams[e->stream] : NULL;
        vk_buf *vb = b ? (vk_buf *)b->backend : NULL;
        int from_up = e && draw->up_vertices && e->stream == 0;
        if ((!vb && !from_up) || !(tbit & V.vtype_float)) {
            k.attr[i].format = 255; k.attr[i].offset = 0;
            missing |= 1u << i;
            continue;
        }
        k.attr[i].binding = (uint8_t)e->stream; k.attr[i].offset = e->offset;
        k.attr[i].format = e->type;
        k.bindings |= 1u << e->stream;
        if (from_up) {
            k.stride[0] = (uint16_t)draw->up_stride;
            vbs[0] = V.stream.buf;
            vb_offsets[0] = up_vb;
        } else {
            k.stride[e->stream] = (uint16_t)st->stream_stride[e->stream];
            vb->v[vb->cur].used = V.serial;
            vbs[e->stream] = vb->v[vb->cur].buf;
            vb_offsets[e->stream] = st->stream_offset[e->stream];
        }
    }
    if (missing) {                                           /* Vulkan guarantees 16 bindings only (0-15): with an input missing at most 15 streams are bound */
        uint32_t slot = 15;
        while (k.bindings & (1u << slot)) --slot;
        for (uint32_t i = 0; i < k.nattr; ++i)
            if (missing & (1u << i)) k.attr[i].binding = (uint8_t)slot;
        k.bindings |= 1u << slot; k.stride[slot] = 0;
        vbs[slot] = V.default_vb; vb_offsets[slot] = 0;
    }
    VkPipeline pipe = pipeline_get(&k, vs, ps);
    if (!pipe) return;
    /* ---- index buffer */
    VkBuffer ib = VK_NULL_HANDLE;
    VkDeviceSize ib_off = 0;
    VkIndexType ib_type = VK_INDEX_TYPE_UINT16;
    if (draw->indexed) {
        if (draw->up_indices) {
            ib = V.stream.buf; ib_off = up_ib;
            ib_type = draw->up_index32 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
        } else {
            h5r_buffer *hb = (h5r_buffer *)st->indices;
            vk_buf *b = hb ? (vk_buf *)hb->backend : NULL;
            if (!b) return;
            b->v[b->cur].used = V.serial;
            ib = b->v[b->cur].buf;
            ib_type = hb->format == 102 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
        }
    }
    /* ---- textures: shader-readable before the pass begins */
    vk_tex *views[24] = { 0 };
    VkSampler samplers[24] = { 0 };
    uint32_t used = vs->samplers | ps->samplers;
    uint64_t types = vs->sampler_types | ps->sampler_types;
    uint64_t sig = used;
    vk_texture_binding bindings[20];
    unsigned nbindings = 0;
    for (uint32_t pending = used; pending; pending &= pending - 1u) {
        uint32_t b = (uint32_t)__builtin_ctz(pending);
        uint32_t want = (uint32_t)((types >> (2 * b)) & 3u);
        uint32_t stage = b < 20 ? b - 4 : 16 + (b - 20);
        h5r_image *img = h5r_stage_image(d, stage);
        vk_tex *tx = img ? (vk_tex *)img->backend : NULL;
        if (!tx || !tx->view || (uint32_t)tx->kind != want || tx == t.color || tx == t.depth) {
            views[b] = &V.dummy[want < 3 ? want : 0];
            samplers[b] = sampler_for(st->ss[stage], 1, 0);
        } else {
            if (tx->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
                VkCommandBuffer cb = cb_for(tx);
                transition(cb, tx, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            }
            tx->used = V.serial;
            views[b] = tx;
            uint32_t states[14];
            samplers[b] = sampler_for(h5r_stage_states(d, stage, states), tx->levels, 0);
        }
        bindings[nbindings++] = (vk_texture_binding){ views[b]->view, samplers[b] };
        sig = (sig ^ (uint64_t)(uintptr_t)views[b]->view) * UINT64_C(0x9e3779b185ebca87);
        sig = (sig ^ (uint64_t)(uintptr_t)samplers[b]) * UINT64_C(0x9e3779b185ebca87);
    }
    /* the pass (an image read above may have ended it) */
    if (V.pass_active && !same_target(&t, &V.pass)) pass_leave();
    if (!V.pass_active) pass_begin(&t, 0, NULL, NULL);
    VkCommandBuffer cb = main_cb();
    if (V.cur_pipe != pipe) { vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe); V.cur_pipe = pipe; }
    /* Sets retain the slot's uniform buffer and texture views until the slot's pool resets.
       Dynamic offsets vary per draw and are supplied at bind time. */
    int cache_hit;
    vk_draw_set *cached = draw_set_cache(&V.slots[V.cur], sig, used, bindings, nbindings, &cache_hit);
    VkDescriptorSet draw_set;
    size_t binding_bytes = nbindings * sizeof *bindings;
    if (cache_hit) {
        ++vk_descriptor_hits;
        draw_set = cached->set;
    } else {
        ++vk_descriptor_misses;
        VkDescriptorSet set = vk_persistent_sets && cached ? cached->set : VK_NULL_HANDLE;
        if (!set && vk_persistent_sets && cached) {
            set = persistent_descriptor_alloc(&V.slots[V.cur]);
            if (!set) cached = NULL; /* never retain a transient pool's set across resets */
        }
        if (!set) set = descriptor_alloc(V.dsl);
        if (!set) return;
        VkDescriptorBufferInfo bufs[4] = {
            { V.uniforms.buf, 0, UBO_CONST }, { V.uniforms.buf, 0, UBO_CONST }, { V.uniforms.buf, 0, UBO_FF }, { V.uniforms.buf, 0, UBO_PORT } };
        VkDescriptorImageInfo imgs[24];
        VkWriteDescriptorSet w[24];
        uint32_t n = 0;
        /* The uniform bindings have different shader stage masks. */
        for (uint32_t b = 0; b < 4; ++b) {
            w[n] = (VkWriteDescriptorSet){ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
            w[n].dstSet = set; w[n].dstBinding = b; w[n].descriptorCount = 1;
            w[n].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; w[n].pBufferInfo = &bufs[b];
            ++n;
        }
        for (uint32_t b = 4; b < 24; ++b) {
            if (!views[b]) continue;
            imgs[b].sampler = samplers[b]; imgs[b].imageView = views[b]->view;
            imgs[b].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            w[n] = (VkWriteDescriptorSet){ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
            w[n].dstSet = set; w[n].dstBinding = b; w[n].descriptorCount = 1;
            w[n].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[n].pImageInfo = &imgs[b];
            ++n;
        }
        vkUpdateDescriptorSets(V.dev, n, w, 0, NULL);
        ++vk_descriptor_updates;
        draw_set = set;
        if (cached) {
            cached->set = set;
            cached->serial = V.serial;
            cached->hash = sig;
            cached->used = used;
            cached->image_epoch = vk_image_epoch;
            cached->uniform_epoch = vk_uniform_epoch;
            memcpy(cached->bindings, bindings, binding_bytes);
        }
    }
    draw_bind_set(cb, draw_set, offs);
    for (uint32_t b = 0; b < 17; ++b) {
        if (!(k.bindings & (1u << b))) continue;
        if (V.cur_vb[b] != vbs[b] || V.cur_vb_off[b] != vb_offsets[b]) {
            vkCmdBindVertexBuffers(cb, b, 1, &vbs[b], &vb_offsets[b]);
            V.cur_vb[b] = vbs[b]; V.cur_vb_off[b] = vb_offsets[b];
        }
    }
    if (draw->indexed && (V.cur_ib != ib || V.cur_ib_off != ib_off || V.cur_ib_type != ib_type)) {
        vkCmdBindIndexBuffer(cb, ib, ib_off, ib_type);
        V.cur_ib = ib; V.cur_ib_off = ib_off; V.cur_ib_type = ib_type;
    }
    /* ---- dynamic state */
    uint32_t viewport[4], scissor[4];
    h5r_scale_rect(d, st->viewport, viewport);
    h5r_scale_rect(d, st->scissor, scissor);
    VkViewport vp = { (float)viewport[0], (float)viewport[1], (float)viewport[2], (float)viewport[3],
        st->viewport_z[0], st->viewport_z[1] };
    if (vp.width <= 0) vp.width = 1;
    if (vp.height <= 0) vp.height = 1;
    if (vp.minDepth < 0) vp.minDepth = 0;
    if (vp.maxDepth > 1) vp.maxDepth = 1;
    VkRect2D sc = { { 0, 0 }, { t.w, t.h } };
    if (rs[174]) {
        int32_t l = (int32_t)scissor[0], tp = (int32_t)scissor[1];
        int32_t r = l + (int32_t)scissor[2], bt = tp + (int32_t)scissor[3];
        if (l < 0) l = 0;
        if (tp < 0) tp = 0;
        if (r > (int32_t)t.w) r = (int32_t)t.w;
        if (bt > (int32_t)t.h) bt = (int32_t)t.h;
        if (r < l) r = l;
        if (bt < tp) bt = tp;
        sc.offset.x = l; sc.offset.y = tp; sc.extent.width = (uint32_t)(r - l); sc.extent.height = (uint32_t)(bt - tp);
    }
    if (!V.dyn_valid || memcmp(&vp, &V.cur_vp, sizeof vp)) { vkCmdSetViewport(cb, 0, 1, &vp); V.cur_vp = vp; }
    if (!V.dyn_valid || memcmp(&sc, &V.cur_sc, sizeof sc)) { vkCmdSetScissor(cb, 0, 1, &sc); V.cur_sc = sc; }
    uint32_t bf = rs[193];
    if (!V.dyn_valid || bf != V.cur_blend) {
        float c[4] = { (float)((bf >> 16) & 255) / 255.0f, (float)((bf >> 8) & 255) / 255.0f, (float)(bf & 255) / 255.0f, (float)(bf >> 24) / 255.0f };
        vkCmdSetBlendConstants(cb, c);
        V.cur_blend = bf;
    }
    uint32_t ref = rs[57] & 0xFFu, cmask = rs[58] & 0xFFu, wmask = rs[59] & 0xFFu;
    if (!V.dyn_valid || ref != V.cur_ref) { vkCmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_AND_BACK, ref); V.cur_ref = ref; }
    if (!V.dyn_valid || cmask != V.cur_cmask) { vkCmdSetStencilCompareMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, cmask); V.cur_cmask = cmask; }
    if (!V.dyn_valid || wmask != V.cur_wmask) { vkCmdSetStencilWriteMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, wmask); V.cur_wmask = wmask; }
    vk_set_depth_bias(cb, t.depth ? t.depth->format : VK_FORMAT_UNDEFINED, bias, slope);
    V.dyn_valid = 1;
    uint32_t per = draw->count / (uint32_t)parts;
    for (int part = 0; part < parts; ++part) {
        if (part) {
            offs[3] = part_offs[part];
            draw_bind_set(cb, draw_set, offs);
        }
        if (draw->indexed) {
            int32_t base = draw->base_vertex;      /* 0 for UP data; the pool's streamed indices keep theirs */
            vkCmdDrawIndexed(cb, per, 1, draw->start + (uint32_t)part * per, base, 0);
        } else vkCmdDraw(cb, per, 1, (draw->up_vertices ? 0 : draw->start) + (uint32_t)part * per, 0);
    }
    ++d->backend_draws;
}

/* A bounded trial scans the actual resident indices; normal resident frames do
 * not scan them. Gathered draws already carry the validated original span. */
static unsigned geometry_draw_class(const h5r_draw *draw, uint32_t *original_span)
{
    *original_span = 0;
    uint32_t span = draw->pool_index_span;
    if (!span) {
        uint32_t width = draw->up_index32 ? 4u : 2u;
        if (!draw->up_indices || !draw->count || draw->count > H5R_STREAM_CHUNK / width ||
                (uint64_t)draw->count * width > draw->up_index_bytes) return 0;
        uint32_t lo = UINT32_MAX, hi = 0;
        for (uint32_t i = 0; i < draw->count; ++i) {
            uint32_t index = width == 4 ? ((const uint32_t *)draw->up_indices)[i] : ((const uint16_t *)draw->up_indices)[i];
            if (index < lo) lo = index;
            if (index > hi) hi = index;
        }
        if (hi - lo == UINT32_MAX) return 0;
        span = hi - lo + 1u;
    }
    *original_span = span;
    return h5r_geometry_sparse(span, draw->count) ? 2u : 1u;
}

static void geometry_draw_sample(h5r_geometry_frame *frame, const h5r_draw *draw, unsigned kind,
    uint32_t span, uint64_t prepared_ns, uint64_t record_ns)
{
    ++frame->workload;
    if (!kind) return;
    frame->prepare_ns += prepared_ns;
    if (kind == 2) {
        ++frame->sparse_draws;
        frame->sparse_indices += draw->count;
        frame->sparse_spans += span;
        frame->sparse_ns += record_ns;
        if (vk_geometry_gathering && !draw->up_vertex_order) frame->invalid = 1;
    } else {
        ++frame->dense_draws;
        frame->dense_ns += record_ns;
    }
}

static void vk_draw_measured(h5r_device *d, const h5r_draw *draw)
{
    uint64_t prepare = vk_geometry_prepare_start;
    vk_geometry_prepare_start = 0;
    if (!vk_geometry_sample) { vk_draw(d, draw); return; }
    uint64_t prepared_ns = prepare ? h5r_now_ns() - prepare : 0;
    h5r_buffer *vb = (h5r_buffer *)d->st.streams[0];
    uint64_t classify_start = h5r_now_ns();
    uint32_t span = 0;
    unsigned kind = vb && vb->span_tracked && draw->indexed ? geometry_draw_class(draw, &span) : 0;
    int slot = V.cur, pipelines = V.pipe_count;
    uint64_t bytes = V.gpu_bytes;
    uint32_t serial = V.serial;
    uint64_t start = h5r_now_ns();
    uint64_t classify_ns = start - classify_start;
    vk_draw(d, draw);
    uint64_t ns = h5r_now_ns() - start;
    h5r_geometry_frame *f = &vk_geometry_slots[V.cur];
    if (slot != V.cur || serial != V.serial || pipelines != V.pipe_count || bytes != V.gpu_bytes ||
            (prepare && vk_geometry_prepare_bytes != bytes)) {
        f->invalid = 1;
        return;
    }
    geometry_draw_sample(f, draw, kind, span, prepared_ns, ns);
    if (kind && !vk_geometry_gathering) f->sample_ns += classify_ns;
}

/* ============================================================== copies */
static int vk_blit(h5r_device *d, const h5r_target *src, const uint32_t *sr, const h5r_target *dst, const uint32_t *dr, int linear)
{
    (void)d;
    if (!V.ready) return 0;
    vk_tex *s = (vk_tex *)src->img->backend, *t = (vk_tex *)dst->img->backend;
    if (!s || !t || !s->image || !t->image || s->compressed || t->compressed) return 0;
    if (s->depth != t->depth) return 0;
    if (s->depth && ((s->samples > 1 && !s->msrtss) || t->samples > 1)) return 0;
    if (s->depth) {
        t->stencil_set = 1;
        /* depth blits need the format's BLIT bits (the interface's depth copy falls back to a clear) */
        VkFormatProperties fs, ft;
        vkGetPhysicalDeviceFormatProperties(V.phys, s->format, &fs);
        vkGetPhysicalDeviceFormatProperties(V.phys, t->format, &ft);
        if (!(fs.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) || !(ft.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT)) {
            static int logged;
            if (!logged++) LOGVK("depth format %d has no blits: depth StretchRect skipped", (int)s->format);
            return 0;
        }
    }
    pass_end();
    VkCommandBuffer cb = main_cb();
    VkImageLayout sback = s->layout, tback = t->layout;
    if (s == t) {
        LOGVK("StretchRect within one image is not supported");
        return 0;
    }
    transition(cb, s, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    transition(cb, t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit blit = { 0 };
    blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = aspect_of(s);
    blit.srcSubresource.mipLevel = src->level; blit.dstSubresource.mipLevel = dst->level;
    blit.srcSubresource.baseArrayLayer = s->kind == H5R_TEX_CUBE ? src->face : 0;
    blit.dstSubresource.baseArrayLayer = t->kind == H5R_TEX_CUBE ? dst->face : 0;
    blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = 1;
    blit.srcOffsets[0].x = (int32_t)sr[0]; blit.srcOffsets[0].y = (int32_t)sr[1];
    blit.srcOffsets[1].x = (int32_t)sr[2]; blit.srcOffsets[1].y = (int32_t)sr[3]; blit.srcOffsets[1].z = 1;
    blit.dstOffsets[0].x = (int32_t)dr[0]; blit.dstOffsets[0].y = (int32_t)dr[1];
    blit.dstOffsets[1].x = (int32_t)dr[2]; blit.dstOffsets[1].y = (int32_t)dr[3]; blit.dstOffsets[1].z = 1;
    int same = sr[2] - sr[0] == dr[2] - dr[0] && sr[3] - sr[1] == dr[3] - dr[1];
    vkCmdBlitImage(cb, s->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
        s->depth || same || !linear ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
    transition(cb, s, sback == VK_IMAGE_LAYOUT_UNDEFINED ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : sback);
    VkImageLayout rest = t->depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL :
        t->is_bb ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    transition(cb, t, tback == VK_IMAGE_LAYOUT_UNDEFINED ? rest : tback == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL ? rest : tback);
    s->used = t->used = V.serial;
    if (t->samples > 1 && t->ms_image) t->ms_stale = 1;
    return 1;
}

/* ============================================================ swapchain */
static void swapchain_destroy(void)
{
    for (uint32_t i = 0; i < V.sc_count; ++i) {
        if (V.sc_fbs[i]) vkDestroyFramebuffer(V.dev, V.sc_fbs[i], NULL);
        if (V.sc_views[i]) vkDestroyImageView(V.dev, V.sc_views[i], NULL);
        if (V.sc_done[i]) vkDestroySemaphore(V.dev, V.sc_done[i], NULL);
        V.sc_fbs[i] = VK_NULL_HANDLE; V.sc_views[i] = VK_NULL_HANDLE; V.sc_done[i] = VK_NULL_HANDLE;
    }
    V.sc_count = 0;
}

static int present_init(VkFormat format);

static VkSurfaceTransformFlagBitsKHR surface_transform(const VkSurfaceCapabilitiesKHR *caps)
{
    VkSurfaceTransformFlagsKHR supported = caps->supportedTransforms;
    if (supported & caps->currentTransform) return caps->currentTransform;
    if (supported & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) return VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    return (VkSurfaceTransformFlagBitsKHR)(supported & (0u - supported));
}

static int transform_swaps_axes(VkSurfaceTransformFlagBitsKHR transform)
{
    return (transform & (VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR |
        VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_270_BIT_KHR)) != 0;
}

static int swapchain_create(void)
{
    if (!V.surface) return 0;
    V.sc_dirty = 1;
    VkSurfaceCapabilitiesKHR caps;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(V.phys, V.surface, &caps) != VK_SUCCESS) return 0;
    uint32_t n = 0;
    if (vkGetPhysicalDeviceSurfaceFormatsKHR(V.phys, V.surface, &n, NULL) != VK_SUCCESS || !n) return 0;
    VkSurfaceFormatKHR formats[32];
    if (n > 32) n = 32;
    VkResult r = vkGetPhysicalDeviceSurfaceFormatsKHR(V.phys, V.surface, &n, formats);
    if ((r != VK_SUCCESS && r != VK_INCOMPLETE) || !n) return 0;
    VkSurfaceFormatKHR fmt = formats[0];
    if (fmt.format == VK_FORMAT_UNDEFINED) fmt.format = VK_FORMAT_R8G8B8A8_UNORM;
    for (uint32_t i = 0; i < n; ++i)
        if (formats[i].format == VK_FORMAT_R8G8B8A8_UNORM || formats[i].format == VK_FORMAT_B8G8R8A8_UNORM) { fmt = formats[i]; break; }
    /* Pre-rotation: the swapchain keeps the display's own orientation and the
     * present pass rotates the picture, so the compositor need not. */
    VkSurfaceTransformFlagBitsKHR transform = surface_transform(&caps);
    if (!transform) return 0;
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == UINT32_MAX) {
        int w = ANativeWindow_getWidth(V.window), h = ANativeWindow_getHeight(V.window);
        if (w <= 0 || h <= 0) return 0;
        extent.width = (uint32_t)w; extent.height = (uint32_t)h;
    }
    if (!extent.width || !extent.height) return 0;
    V.win_w = extent.width; V.win_h = extent.height;
    if (transform_swaps_axes(transform)) {
        uint32_t w = extent.width; extent.width = extent.height; extent.height = w;
    }
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    if (!V.sc_fifo) {
        VkPresentModeKHR modes[16];
        uint32_t pm_count = sizeof modes / sizeof modes[0];
        r = vkGetPhysicalDeviceSurfacePresentModesKHR(V.phys, V.surface, &pm_count, modes);
        if (r != VK_SUCCESS && r != VK_INCOMPLETE) pm_count = 0;
        for (uint32_t i = 0; i < pm_count; ++i) if (modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) mode = modes[i];
    }
    uint32_t count = caps.minImageCount + 1;
    if (caps.maxImageCount && count > caps.maxImageCount) count = caps.maxImageCount;
    if (count > MAX_IMAGES) count = MAX_IMAGES;
    VkCompositeAlphaFlagBitsKHR alpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ?
        VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    VkSwapchainCreateInfoKHR ci = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
    ci.surface = V.surface;
    ci.minImageCount = count;
    ci.imageFormat = fmt.format; ci.imageColorSpace = fmt.colorSpace;
    ci.imageExtent = extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = transform;
    ci.compositeAlpha = alpha;
    ci.presentMode = mode;
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = V.swapchain;
    VkSwapchainKHR sc;
    r = vkCreateSwapchainKHR(V.dev, &ci, NULL, &sc);
    if (V.swapchain) { swapchain_destroy(); vkDestroySwapchainKHR(V.dev, V.swapchain, NULL); V.swapchain = VK_NULL_HANDLE; }
    if (r != VK_SUCCESS && r != VK_ERROR_DEVICE_LOST && r != VK_ERROR_SURFACE_LOST_KHR && mode == VK_PRESENT_MODE_MAILBOX_KHR) {
        LOGVK("MAILBOX swapchain failed: %d, trying FIFO", (int)r);
        mode = ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        ci.oldSwapchain = VK_NULL_HANDLE;
        r = vkCreateSwapchainKHR(V.dev, &ci, NULL, &sc);
    }
    if (r != VK_SUCCESS) { LOGVK("vkCreateSwapchainKHR failed: %d", (int)r); present_refused("vkCreateSwapchainKHR", r); return 0; }
    V.swapchain = sc;
    V.sc_format = fmt.format; V.sc_extent = extent; V.sc_transform = transform;
    if (!V.present_pipe || V.present_format != fmt.format) {
        if (!present_init(fmt.format)) {
            LOGVK("present pass failed");
            present_refused("the present pass (render pass, pipeline)", VK_ERROR_INITIALIZATION_FAILED);
            return 0;
        }
    }
    /* A driver may make more images than asked (the Mali-G615 MediaTek tablet: more than 8 for 4):
       every one of them can come back from vkAcquireNextImageKHR, so all are taken, and only a
       count beyond the tables is refused. */
    uint32_t images = 0;
    r = vkGetSwapchainImagesKHR(V.dev, sc, &images, NULL);
    if (r == VK_SUCCESS && images && images <= MAX_IMAGES) r = vkGetSwapchainImagesKHR(V.dev, sc, &images, V.sc_images);
    else if (r == VK_SUCCESS) r = VK_INCOMPLETE;
    if (r != VK_SUCCESS || !images) {
        LOGVK("swapchain images: result %d, got %u (limit %u)", (int)r, images, MAX_IMAGES);
        vkDestroySwapchainKHR(V.dev, sc, NULL); V.swapchain = VK_NULL_HANDLE;
        present_refused("vkGetSwapchainImagesKHR", r != VK_SUCCESS ? r : VK_INCOMPLETE);
        return 0;
    }
    V.sc_count = images;
    for (uint32_t i = 0; i < V.sc_count; ++i) {
        VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        vi.image = V.sc_images[i]; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = fmt.format;
        vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; vi.subresourceRange.levelCount = 1; vi.subresourceRange.layerCount = 1;
        check(vkCreateImageView(V.dev, &vi, NULL, &V.sc_views[i]), "vkCreateImageView (swapchain)");
        VkFramebufferCreateInfo fi = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
        fi.renderPass = V.present_rp; fi.attachmentCount = 1; fi.pAttachments = &V.sc_views[i];
        fi.width = extent.width; fi.height = extent.height; fi.layers = 1;
        check(vkCreateFramebuffer(V.dev, &fi, NULL, &V.sc_fbs[i]), "vkCreateFramebuffer (swapchain)");
        VkSemaphoreCreateInfo si = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        vkCreateSemaphore(V.dev, &si, NULL, &V.sc_done[i]);
    }
    V.sc_dirty = 0;
    LOGVK("swapchain %ux%u format %d, %u images, transform %X, %s", extent.width, extent.height, (int)fmt.format, V.sc_count,
        (unsigned)transform, mode == VK_PRESENT_MODE_FIFO_KHR ? "FIFO" : "MAILBOX");
    return 1;
}

/* The window the activity shows now; a new one replaces surface and swapchain.
 * The serial is acknowledged once the old surface is gone (android_main.c). */
static void follow_window(void)
{
    uint32_t serial = 0;
    void *current = void_android_window_current(&serial, 0);
    if (serial == V.window_serial && V.window_serial && (current != NULL) == (V.window != NULL)) return;
    vkDeviceWaitIdle(V.dev);
    if (V.swapchain) { swapchain_destroy(); vkDestroySwapchainKHR(V.dev, V.swapchain, NULL); V.swapchain = VK_NULL_HANDLE; }
    if (V.surface) { vkDestroySurfaceKHR(V.instance, V.surface, NULL); V.surface = VK_NULL_HANDLE; }
    if (V.window) { ANativeWindow_release(V.window); V.window = NULL; }
    ANativeWindow *window = (ANativeWindow *)void_android_window_acquire(&serial);
    V.window_serial = serial;
    if (window) {
        V.window = window;
        V.win_w = (uint32_t)ANativeWindow_getWidth(window);
        V.win_h = (uint32_t)ANativeWindow_getHeight(window);
        VkAndroidSurfaceCreateInfoKHR si = { VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR };
        si.window = window;
        VkResult sr = vkCreateAndroidSurfaceKHR(V.instance, &si, NULL, &V.surface);
        if (sr == VK_SUCCESS) swapchain_create();
        else { LOGVK("vkCreateAndroidSurfaceKHR failed: %d", (int)sr); V.surface = VK_NULL_HANDLE; present_refused("vkCreateAndroidSurfaceKHR", sr); }
        LOGVK("presenting into window %ux%u (serial %u)", V.win_w, V.win_h, serial);
    }
    void_android_window_ack(serial);
}

/* =============================================================== present */
/* Pixels of the fitted rect (x, y, w, h of the window, rows down) -> the swapchain's clip space,
 * with the pre-rotation present_corners applies: rows of a 2x3 matrix. */
static void present_xform(int32_t x, int32_t y, float xform[2][4])
{
    float l0[3] = { 2.0f / (float)V.win_w, 0.0f, 2.0f * (float)x / (float)V.win_w - 1.0f };
    float l1[3] = { 0.0f, 2.0f / (float)V.win_h, 2.0f * (float)y / (float)V.win_h - 1.0f };
    for (int i = 0; i < 3; ++i) {
        float a = l0[i], b = l1[i], ox = a, oy = b;
        switch (V.sc_transform) {
        case VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR: ox = -b; oy = a; break;
        case VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR: ox = -a; oy = -b; break;
        case VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR: ox = b; oy = -a; break;
        case VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_BIT_KHR: ox = -a; break;
        case VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_90_BIT_KHR: ox = -b; oy = -a; break;
        case VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_180_BIT_KHR: oy = -b; break;
        case VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_270_BIT_KHR: ox = b; oy = a; break;
        default: break;
        }
        xform[0][i] = ox; xform[1][i] = oy;
    }
    xform[0][3] = xform[1][3] = 0.0f;
}

/* The game's gamma table into its image, in the frame's pre-transfer commands, when it changed. */
static void gamma_upload(h5r_device *d)
{
    if (V.gamma_valid && V.gamma_serial == d->gamma_serial) return;
    uint32_t at = ring_alloc(&V.staging, sizeof d->gamma_lut, 16);
    memcpy(V.staging.mem.map + at, d->gamma_lut, sizeof d->gamma_lut);
    transition(pre_cb(), &V.gamma_lut, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy c = { 0 };
    c.bufferOffset = at;
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    c.imageSubresource.layerCount = 1;
    c.imageExtent.width = 256; c.imageExtent.height = 1; c.imageExtent.depth = 1;
    vkCmdCopyBufferToImage(pre_cb(), V.staging.buf, V.gamma_lut.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    transition(pre_cb(), &V.gamma_lut, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    V.gamma_serial = d->gamma_serial;
    V.gamma_valid = 1;
    LOGVK("gamma table uploaded (%s; entry 128 = %u,%u,%u)", d->gamma_identity ? "identity" : "applied",
        d->gamma_lut[512], d->gamma_lut[513], d->gamma_lut[514]);
}

/* The combat route overlay (h5r_route.c) in the present pass, over the back buffer's quad. */
static unsigned route_prepare(uint32_t sw, uint32_t sh, h5r_route_block blocks[H5R_ROUTE_BLOCKS])
{
    int32_t x, y, w, h;
    h5r_fit(sw, sh, V.win_w, V.win_h, &x, &y, &w, &h);
    unsigned n = h5r_route_blocks((float)w, (float)h, blocks, H5R_ROUTE_BLOCKS);
    if (!n) return 0;
    if (!V.route_pipe) {
        static int logged;
        if (!logged++) LOGVK("combat route pipeline missing: no route overlay");
        return 0;
    }
    ring_reserve(&V.uniforms, n * ((uint32_t)sizeof(h5r_route_block) + V.ubo_align));
    float xform[2][4];
    present_xform(x, y, xform);
    for (unsigned i = 0; i < n; ++i) memcpy(blocks[i].xform, xform, sizeof xform);
    return n;
}

static void route_present(VkCommandBuffer cb, const h5r_route_block *blocks, unsigned n)
{
    if (!n) return;
    VkDescriptorSet set = descriptor_alloc(V.route_dsl);
    if (!set) return;
    VkDescriptorBufferInfo bi = { V.uniforms.buf, 0, sizeof(h5r_route_block) };
    VkWriteDescriptorSet wr = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
    wr.dstSet = set; wr.dstBinding = 0; wr.descriptorCount = 1;
    wr.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; wr.pBufferInfo = &bi;
    vkUpdateDescriptorSets(V.dev, 1, &wr, 0, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, V.route_pipe);
    for (unsigned i = 0; i < n; ++i) {
        uint32_t at = ubo_put(&blocks[i], sizeof blocks[i]);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, V.route_layout, 0, 1, &set, 1, &at);
        vkCmdDraw(cb, 6u * (uint32_t)blocks[i].target[3], 1, 0, 0);
    }
    if (void_verbose) h5r_route_drawn();
}

static int present_corners(uint32_t sw, uint32_t sh, float pos[8])
{
    int32_t x, y, w, h;
    h5r_fit(sw, sh, V.win_w, V.win_h, &x, &y, &w, &h);
    float xf[2][4];
    present_xform(x, y, xf);
    for (int i = 0; i < 4; ++i) {
        float px = i & 1 ? (float)w : 0.0f, py = i & 2 ? (float)h : 0.0f;
        pos[2 * i] = xf[0][0] * px + xf[0][1] * py + xf[0][2];
        pos[2 * i + 1] = xf[1][0] * px + xf[1][1] * py + xf[1][2];
    }
    return abs(w - (int32_t)sw) <= 1 && abs(h - (int32_t)sh) <= 1;
}

static void slot_next(void)
{
    V.cur = (V.cur + 1) % FRAMES;
    slot_wait(V.cur);
    slot_begin();
}

static VkResult acquire_image(vk_slot *s, uint32_t *image)
{
    void_blocking_begin();
    VkResult r = vkAcquireNextImageKHR(V.dev, V.swapchain, UINT64_MAX, s->acquire, VK_NULL_HANDLE, image);
    void_blocking_end();
    if (r == VK_ERROR_DEVICE_LOST) device_lost("vkAcquireNextImageKHR");
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) V.sc_dirty = 1;
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) *image = UINT32_MAX;
    return r;
}

static void vk_present(h5r_device *d)
{
    if (!V.ready) return;
    /* D3DPRESENT_INTERVAL_IMMEDIATE means VSync off. DEFAULT uses the port's pacing policy. */
    uint32_t interval = d->pp[13];
    int fifo = interval ? interval != 0x80000000u : void_port_vsync_paced() != 0;
    if (fifo != V.sc_fifo) { V.sc_fifo = fifo; V.sc_dirty = 1; }
    follow_window();
    h5r_image *shown = h5r_present_image(d);
    vk_tex *show = shown ? (vk_tex *)shown->backend : NULL;
    /* as in OpenGL ES: the automatic depth when the back buffer itself is shown (at a render scale below 1 the interface copies it) */
    vk_tex *dead = shown && d->backbuffer && shown == &d->backbuffer->img && !depth_original() ? automatic_depth() : NULL;
    V.depth_dead = V.pass_active && V.pass.depth && (V.pass.depth == dead || (V.pass.discard && !depth_original() && !V.discard_reused));
    pass_end();
    V.depth_dead = 0;
    if (dead) {
        depth_undefined(dead);
        if (!dead->drop_logged) LOGVK("automatic depth %ux%u, %u samples: dropped at Present", dead->width, dead->height, dead->samples ? dead->samples : 1u);
        dead->drop_logged = 1;
    }
    if (V.surface && V.sc_dirty) { if (V.swapchain) vkDeviceWaitIdle(V.dev); swapchain_create(); }
    vk_slot *s = &V.slots[V.cur];
    uint32_t image = UINT32_MAX;
    VkResult r = VK_ERROR_OUT_OF_DATE_KHR;
    if (!vk_early_scene && V.swapchain && show) r = acquire_image(s, &image);
    if (!V.swapchain || !show || (!vk_early_scene && image == UINT32_MAX)) {
        /* no window: the frame still completes, paced like a display */
        slot_submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
        slot_next();
        pipeline_cache_save();
        void_blocking_begin();
        usleep(16000);
        void_blocking_end();
        return;
    }
    if (r == VK_SUBOPTIMAL_KHR) V.sc_dirty = 1;
    gamma_upload(d);
    /* Ring reservation can submit and reset this slot. Do it before recording the present pass. */
    static h5r_route_block route_blocks[H5R_ROUTE_BLOCKS];
    unsigned route_count = route_prepare(show->width, show->height, route_blocks);
    transition(main_cb(), show, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    show->used = V.serial;
    V.gamma_lut.used = V.serial;
    /* The scene's batch goes now, without the swapchain's semaphore; the present pass follows in
       a batch of its own that waits for the image (the slot stays current until slot_next). */
    pass_end();
    {
        vk_slot *cur = &V.slots[V.cur];
        if (V.ts_ok) vkCmdWriteTimestamp(cur->main, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, V.tpool, (uint32_t)V.cur * 2u + 1u);
        vkEndCommandBuffer(cur->pre);
        vkEndCommandBuffer(cur->main);
        VkCommandBuffer scene[2] = { cur->pre, cur->main };
        VkSubmitInfo ssi = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
        ssi.commandBufferCount = 2; ssi.pCommandBuffers = scene;
        queue_submit(&ssi, cur->fence);
        cur->serial = V.serial;
        cur->submitted = 1;
        cur->scene_done = 0;
        cur->present_submitted = 0;
    }
    if (vk_early_scene) {
        /* Uploads and all ring reservations are finished. The scene may now run
         * while Android releases a window image; only present waits on acquire. */
        r = acquire_image(s, &image);
        if (image == UINT32_MAX) {
            /* The scene is already submitted: retire its serial exactly once. */
            ++V.serial;
            slot_next();
            pipeline_cache_save();
            void_blocking_begin();
            usleep(16000);
            void_blocking_end();
            return;
        }
    }
    VkCommandBuffer cb = s->present;
    VkCommandBufferBeginInfo cbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cb, &cbi);
    VkClearValue black = { 0 };
    black.color.float32[3] = 1.0f;
    VkRenderPassBeginInfo bi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    bi.renderPass = V.present_rp; bi.framebuffer = V.sc_fbs[image];
    bi.renderArea.extent = V.sc_extent;
    bi.clearValueCount = 1; bi.pClearValues = &black;
    vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
    VkDescriptorSet set = descriptor_alloc(V.present_dsl);
    if (set) {
        VkDescriptorImageInfo ii[2] = { { V.present_sampler, show->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
                                        { V.present_sampler, V.gamma_lut.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL } };
        /* one write a binding: a single write spanning both left the table unwritten on the
           Adreno 650 driver (1.1.128), and the gamma pass presented black */
        VkWriteDescriptorSet w[2] = { { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET }, { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET } };
        for (uint32_t k = 0; k < 2; ++k) {
            w[k].dstSet = set; w[k].dstBinding = k; w[k].descriptorCount = 1;
            w[k].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[k].pImageInfo = &ii[k];
        }
        vkUpdateDescriptorSets(V.dev, 2, w, 0, NULL);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, V.present_pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, V.present_layout, 0, 1, &set, 0, NULL);
        VkViewport vp = { 0, 0, (float)V.sc_extent.width, (float)V.sc_extent.height, 0, 1 };
        VkRect2D sc = { { 0, 0 }, V.sc_extent };
        vkCmdSetViewport(cb, 0, 1, &vp);
        vkCmdSetScissor(cb, 0, 1, &sc);
        float push[12] = { 0 };
        push[9] = (float)present_corners(show->width, show->height, push);
        push[8] = d->gamma_identity ? 0.0f : 1.0f;
        vkCmdPushConstants(cb, V.present_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, push);
        vkCmdDraw(cb, 4, 1, 0, 0);
        route_present(cb, route_blocks, route_count);
    }
    vkCmdEndRenderPass(cb);
    if (show->is_bb) transition(cb, show, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    vkEndCommandBuffer(cb);
    V.cur_pipe = VK_NULL_HANDLE;
    V.cur_set = VK_NULL_HANDLE;
    {
        VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo psi = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
        psi.waitSemaphoreCount = 1; psi.pWaitSemaphores = &s->acquire; psi.pWaitDstStageMask = &stage;
        psi.commandBufferCount = 1; psi.pCommandBuffers = &cb;
        psi.signalSemaphoreCount = 1; psi.pSignalSemaphores = &V.sc_done[image];
        queue_submit(&psi, s->present_fence);
        s->present_submitted = 1;
        ++V.serial;
    }
    VkPresentInfoKHR pi = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    pi.waitSemaphoreCount = 1; pi.pWaitSemaphores = &V.sc_done[image];
    pi.swapchainCount = 1; pi.pSwapchains = &V.swapchain; pi.pImageIndices = &image;
    void_blocking_begin();
    r = vkQueuePresentKHR(V.queue, &pi);
    void_blocking_end();
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) V.sc_dirty = 1;
    else check(r, "vkQueuePresentKHR");
    if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) h5r_renderer_presented();
    slot_next();
    if (!(d->frame & 63)) buffers_trim();
    if (V.pipes_new && (d->frame % 600) == 0) pipeline_cache_save_mode(1);
}

static void vk_present_measured(h5r_device *d)
{
    vk_present(d);
    if (!V.ready) return;
    vk_geometry_sample = h5r_geometry_begin(&vk_geometry, h5r_now_ns(), d->frame_draws);
    vk_geometry_gathering = h5r_geometry_gather(&vk_geometry);
    vk_geometry_generation = vk_geometry.generation;
    vk_geometry_prepare_start = 0;
    vk_geometry_frame_invalid = 0;
    V.prefer_pool_indices = !vk_geometry_gathering;
    /* vk_present has begun an empty slot. Freeze this frame's policy even when
     * retiring a fence changes the next measurement phase during recording. */
    h5r_geometry_frame *f = &vk_geometry_slots[V.cur];
    memset(f, 0, sizeof *f);
    f->generation = vk_geometry_generation;
    f->gather = vk_geometry_gathering;
}

/* ============================================================== queries */
static void *vk_query_create(h5r_device *d, uint32_t type)
{
    (void)d;
    vk_query *q = (vk_query *)calloc(1, sizeof(vk_query));
    q->type = type;
    return q;
}

static void vk_query_issue(h5r_device *d, h5r_query *hq, uint32_t flags)
{
    vk_query *q = (vk_query *)hq->backend;
    if (!V.ready || !q) return;
    if (q->type == 8) {                                /* EVENT: done when the work recorded so far is */
        if (flags & 1u) { q->serial = V.serial; q->active = 0; }
        return;
    }
    if ((flags & 2u)) {                                /* occlusion BEGIN */
        if (V.qnext[V.cur] >= QUERIES_PER_SLOT) { q->serial = 0; return; }
        vk_target t;
        target_select(d, &t);
        if (!V.pass_active) pass_begin(&t, 0, NULL, NULL);
        if (open_query) { vkCmdEndQuery(main_cb(), V.qpool, open_query->index); open_query->active = 0; open_query->split = 1; }
        q->index = (uint32_t)V.cur * QUERIES_PER_SLOT + V.qnext[V.cur]++;
        q->serial = V.serial;
        q->active = 1; q->split = 0;
        vkCmdBeginQuery(main_cb(), V.qpool, q->index, 0);
        open_query = q;
    }
    if ((flags & 1u) && q->active) {
        if (open_query == q && V.pass_active) vkCmdEndQuery(main_cb(), V.qpool, q->index);
        if (open_query == q) open_query = NULL;
        q->active = 0;
    }
}

static int vk_query_result(h5r_device *d, h5r_query *hq, uint32_t *value)
{
    vk_query *q = (vk_query *)hq->backend;
    if (!q || !q->serial) { *value = q && q->type == 8 ? 1u : d->st.viewport[2] * d->st.viewport[3]; return 1; }
    if (q->serial >= V.serial) {
        /* Recorded in the frame not submitted yet: Direct3D's GetData(FLUSH) hands the GPU the
           work so far, which this answer can then wait for (GL's glFlush after the fence). */
        static int logged;
        if (logged++ < 4) LOGVK("query of the open frame polled: work submitted mid-frame (frame %u)", d->frame);
        pass_end();
        slot_submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
        slot_next();
        return 0;
    }
    if (q->type == 8) {
        /* EVENT of a submitted frame: reached once the frame before it is complete. The game waits at
           the start of a frame for the event it issued at the end of the previous one; Vulkan gets a
           frame's commands only at its present, so waiting for that frame itself ran the CPU and the
           GPU strictly in turn (9.2 ms + 4.4 ms of GPU a frame on the test phone, 73 fps). The GL
           driver's own flushes give the same frame in flight; the backend's buffer versions, staging
           copies and barriers keep every resource safe without the game's wait. */
        if (q->serial > V.scene_completed + 1u) poll_completed();
        if (q->serial > V.scene_completed + 1u) return 0;
        *value = 1;
        return 1;
    }
    if (q->serial > V.scene_completed) { poll_completed(); if (q->serial > V.scene_completed) return 0; }
    uint32_t count = 0;
    VkResult r = vkGetQueryPoolResults(V.dev, V.qpool, q->index, 1, sizeof count, &count, sizeof count, 0);
    if (r == VK_NOT_READY) return 0;
    *value = r != VK_SUCCESS || q->split ? d->st.viewport[2] * d->st.viewport[3] : count;
    return 1;
}

static void vk_query_destroy(h5r_device *d, h5r_query *hq)
{
    (void)d;
    if (open_query == hq->backend) {
        if (V.pass_active) vkCmdEndQuery(main_cb(), V.qpool, open_query->index);
        open_query = NULL;
    }
    free(hq->backend);
    hq->backend = NULL;
}

/* ======================================================== back buffer */
static void vk_backbuffer(h5r_device *d)
{
    pass_end();
    vk_tex *color = d->backbuffer->img.backend;
    if (color) color->is_bb = 1;
}

/* ================================================================ init */
static VkShaderModule raw_module(int which)
{
    const h5r_lib_builtin *b = &h5r_shader_library.builtins[which];
    return words_module(h5r_shader_library.spv + b->spv, b->spv_words);
}

static VkPipeline present_pipeline(int which_vs, int which_ps, VkPipelineLayout layout, VkPrimitiveTopology topology,
    int blend, VkRenderPass rp, uint32_t samples)
{
    VkShaderModule vs = raw_module(which_vs), fs = raw_module(which_ps);
    if (!vs || !fs) {
        if (vs) vkDestroyShaderModule(V.dev, vs, NULL);
        if (fs) vkDestroyShaderModule(V.dev, fs, NULL);
        return VK_NULL_HANDLE;
    }
    VkPipelineShaderStageCreateInfo st[2] = { { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
                                              { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO } };
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = vs; st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = fs; st[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    ia.topology = topology;
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vp.viewportCount = 1; vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.cullMode = VK_CULL_MODE_NONE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = samples > 1 ? (VkSampleCountFlagBits)samples : VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba = { 0 };
    cba.colorWriteMask = 15;
    if (blend) {
        /* the Direct3D 9 layer's route blend: SRC_ALPHA, ONE_MINUS_SRC_ALPHA; alpha ONE, ONE_MINUS_SRC_ALPHA */
        cba.blendEnable = VK_TRUE;
        cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA; cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        cba.colorBlendOp = VK_BLEND_OP_ADD;
        cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE; cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        cba.alphaBlendOp = VK_BLEND_OP_ADD;
    }
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    cb.attachmentCount = 1; cb.pAttachments = &cba;
    VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dy = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dy.dynamicStateCount = 2; dy.pDynamicStates = dyn;
    VkGraphicsPipelineCreateInfo ci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    ci.stageCount = 2; ci.pStages = st; ci.pVertexInputState = &vi; ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vp; ci.pRasterizationState = &rs; ci.pMultisampleState = &ms; ci.pColorBlendState = &cb;
    ci.pDynamicState = &dy; ci.layout = layout; ci.renderPass = rp;
    VkPipeline pipe = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &ci, NULL, &pipe) != VK_SUCCESS) pipe = VK_NULL_HANDLE;
    vkDestroyShaderModule(V.dev, vs, NULL);
    vkDestroyShaderModule(V.dev, fs, NULL);
    return pipe;
}

static int present_init(VkFormat format)
{
    if (V.present_pipe) { vkDestroyPipeline(V.dev, V.present_pipe, NULL); V.present_pipe = VK_NULL_HANDLE; }
    if (V.route_pipe) { vkDestroyPipeline(V.dev, V.route_pipe, NULL); V.route_pipe = VK_NULL_HANDLE; }
    if (V.present_rp) { vkDestroyRenderPass(V.dev, V.present_rp, NULL); V.present_rp = VK_NULL_HANDLE; }
    V.present_format = format;
    VkAttachmentDescription at = { 0 };
    at.format = format;
    at.samples = VK_SAMPLE_COUNT_1_BIT;
    at.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; at.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    at.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; at.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    at.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED; at.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp = { 0 };
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS; sp.colorAttachmentCount = 1; sp.pColorAttachments = &ref;
    VkSubpassDependency dep = { 0 };
    dep.srcSubpass = VK_SUBPASS_EXTERNAL; dep.dstSubpass = 0;
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT; dep.srcAccessMask = 0;
    dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT; dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo rci = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
    rci.attachmentCount = 1; rci.pAttachments = &at; rci.subpassCount = 1; rci.pSubpasses = &sp;
    rci.dependencyCount = 1; rci.pDependencies = &dep;
    if (vkCreateRenderPass(V.dev, &rci, NULL, &V.present_rp) != VK_SUCCESS) return 0;
    /* binding 0 the back buffer, 1 the gamma table (shaders/present.frag) */
    VkDescriptorSetLayoutBinding b[2] = { { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
                                          { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL } };
    VkDescriptorSetLayoutCreateInfo dci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    dci.bindingCount = 2; dci.pBindings = b;
    if (!V.present_dsl) vkCreateDescriptorSetLayout(V.dev, &dci, NULL, &V.present_dsl);
    VkPushConstantRange pr = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 48 };
    VkPipelineLayoutCreateInfo lci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    lci.setLayoutCount = 1; lci.pSetLayouts = &V.present_dsl; lci.pushConstantRangeCount = 1; lci.pPushConstantRanges = &pr;
    if (!V.present_layout) vkCreatePipelineLayout(V.dev, &lci, NULL, &V.present_layout);
    /* the combat route: its H5R_ROUTE block at a dynamic offset of the uniform ring */
    VkDescriptorSetLayoutBinding rb = { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1,
                                        VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo rdci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    rdci.bindingCount = 1; rdci.pBindings = &rb;
    if (!V.route_dsl) vkCreateDescriptorSetLayout(V.dev, &rdci, NULL, &V.route_dsl);
    VkPipelineLayoutCreateInfo rlci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    rlci.setLayoutCount = 1; rlci.pSetLayouts = &V.route_dsl;
    if (!V.route_layout) vkCreatePipelineLayout(V.dev, &rlci, NULL, &V.route_layout);
    if (!V.gamma_lut.image) {
        static const uint8_t identity[4] = { H5R_SW_R, H5R_SW_G, H5R_SW_B, H5R_SW_A };
        if (!tex_init(&V.gamma_lut, H5R_TEX_2D, VK_FORMAT_R8G8B8A8_UNORM, 256, 1, 1, 1, identity, 0, 0, 0, 1, 0)) {
            tex_release(&V.gamma_lut); return 0;
        }
        V.gamma_valid = 0;
    }
    VkSamplerCreateInfo sci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (!V.present_sampler) vkCreateSampler(V.dev, &sci, NULL, &V.present_sampler);
    V.present_pipe = present_pipeline(H5R_BUILTIN_PRESENT_VS, H5R_BUILTIN_PRESENT_PS, V.present_layout,
        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, 0, V.present_rp, 1);
    /* without the route pipeline the frame still presents (no overlay, logged once at the draw) */
    V.route_pipe = present_pipeline(H5R_BUILTIN_ROUTE_VS, H5R_BUILTIN_ROUTE_PS, V.route_layout,
        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, 1, V.present_rp, 1);
    return V.present_pipe != VK_NULL_HANDLE;
}

/* ======================================================== scene filters */
/* The scene filters' layout: one sampled image, a push block (target size, RCAS constant). */
static int filter_layout_init(void)
{
    if (V.filter_layout) return 1;
    VkDescriptorSetLayoutBinding b = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo dci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    dci.bindingCount = 1; dci.pBindings = &b;
    if (!V.filter_dsl && vkCreateDescriptorSetLayout(V.dev, &dci, NULL, &V.filter_dsl) != VK_SUCCESS) return 0;
    VkPushConstantRange pr = { VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16 };
    VkPipelineLayoutCreateInfo lci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    lci.setLayoutCount = 1; lci.pSetLayouts = &V.filter_dsl; lci.pushConstantRangeCount = 1; lci.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(V.dev, &lci, NULL, &V.filter_layout) != VK_SUCCESS) { V.filter_layout = VK_NULL_HANDLE; return 0; }
    return 1;
}

/* The Direct3D 9 layer's filters (d3d9_filter.c) as pipelines of the shader library's builtins:
   one sampled image, a push block (target size, RCAS constant), a strip of 4 vertices. */
static VkPipeline filter_pipeline(int kind, VkFormat format)
{
    for (int i = 0; i < V.filter_count; ++i)
        if (V.filters[i].kind == kind && V.filters[i].format == format) return V.filters[i].pipe;
    if (!filter_layout_init()) return VK_NULL_HANDLE;
    static const int ps[] = { H5R_BUILTIN_FILTER_CUBIC, H5R_BUILTIN_FILTER_EASU, H5R_BUILTIN_FILTER_RCAS, H5R_BUILTIN_FILTER_SGSR };
    VkPipeline pipe = present_pipeline(H5R_BUILTIN_FILTER_VS, ps[kind], V.filter_layout, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, 0,
        compat_pass(format, VK_FORMAT_UNDEFINED, 1, 0), 1);
    if (!pipe) LOGVK("scene filter pipeline %d (format %d) failed: the scene is scaled bilinearly", kind, (int)format);
    if (V.filter_count < 16) {
        V.filters[V.filter_count].kind = kind; V.filters[V.filter_count].format = format; V.filters[V.filter_count].pipe = pipe;
        ++V.filter_count;
    }
    return pipe;
}

/* The render pass of a multisampled attachment alone (no resolve), as ms_refresh draws it. */
static VkRenderPass ms_alone_pass(VkFormat format, uint32_t samples, int compat)
{
    vk_rp_key k;
    memset(&k, 0, sizeof k);
    k.cfmt = format; k.samples = samples;
    k.cload = compat ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    k.cinit = compat ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
    k.cfinal = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    return render_pass(&k);
}

/* After `image` was written outside a pass (StretchRect, an upload), the multisampled attachment
   takes it back, each pixel's colour in every sample, before a pass loads the attachment. */
static void ms_refresh(vk_tex *c)
{
    c->ms_stale = 0;
    int kind = 16 + (int)c->samples;
    VkPipeline pipe = VK_NULL_HANDLE;
    for (int i = 0; i < V.filter_count; ++i)
        if (V.filters[i].kind == kind && V.filters[i].format == c->format) pipe = V.filters[i].pipe;
    if (!pipe && filter_layout_init()) {
        pipe = present_pipeline(H5R_BUILTIN_FILTER_VS, H5R_BUILTIN_FILTER_COPY, V.filter_layout,
            VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, 0, ms_alone_pass(c->format, c->samples, 1), c->samples);
        if (V.filter_count < 16) {
            V.filters[V.filter_count].kind = kind; V.filters[V.filter_count].format = c->format; V.filters[V.filter_count].pipe = pipe;
            ++V.filter_count;
        }
    }
    VkDescriptorSet set = pipe && V.present_sampler ? descriptor_alloc(V.filter_dsl) : VK_NULL_HANDLE;
    if (!set) {
        static int logged;
        if (!logged++) LOGVK("multisampled back buffer not refreshed after a write outside a pass");
        return;
    }
    VkCommandBuffer cb = main_cb();
    transition(cb, c, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    VkRenderPassBeginInfo bi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    bi.renderPass = ms_alone_pass(c->format, c->samples, 0);
    bi.framebuffer = framebuffer(c->ms_view, VK_NULL_HANDLE, VK_NULL_HANDLE, c->width, c->height, ms_alone_pass(c->format, c->samples, 1));
    bi.renderArea.extent.width = c->width; bi.renderArea.extent.height = c->height;
    vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
    VkDescriptorImageInfo ii = { V.present_sampler, c->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet w = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
    w.dstSet = set; w.dstBinding = 0; w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w.pImageInfo = &ii;
    vkUpdateDescriptorSets(V.dev, 1, &w, 0, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, V.filter_layout, 0, 1, &set, 0, NULL);
    VkViewport vp = { 0, 0, (float)c->width, (float)c->height, 0, 1 };
    VkRect2D sc = { { 0, 0 }, { c->width, c->height } };
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
    float push[4] = { (float)c->width, (float)c->height, 0.0f, 0.0f };
    vkCmdPushConstants(cb, V.filter_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, push);
    vkCmdDraw(cb, 4, 1, 0, 0);
    vkCmdEndRenderPass(cb);
    c->ms_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    c->used = V.serial;
    reset_bound_state();
    if (h5r_dev) ++h5r_dev->frame_passes;
}

static int filter_pass(vk_tex *src, h5r_image *dst, int kind, float con)
{
    vk_tex *t = (vk_tex *)dst->backend;
    if (!t || !V.present_sampler) return 0;
    VkPipeline pipe = filter_pipeline(kind, t->format);
    VkDescriptorSet set = pipe ? descriptor_alloc(V.filter_dsl) : VK_NULL_HANDLE;
    if (!set) return 0;
    h5r_target ht = { dst, 0, 0 };
    vk_target vt;
    target_of(&ht, NULL, &vt);
    if (!vt.color) return 0;
    pass_end();
    transition(main_cb(), src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    VkClearValue black = { 0 };
    pass_begin(&vt, 1, &black, NULL);       /* every pixel is written: a clear instead of a load */
    VkDescriptorImageInfo ii = { V.present_sampler, src->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet w = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
    w.dstSet = set; w.dstBinding = 0; w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w.pImageInfo = &ii;
    vkUpdateDescriptorSets(V.dev, 1, &w, 0, NULL);
    VkCommandBuffer cb = main_cb();
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, V.filter_layout, 0, 1, &set, 0, NULL);
    VkViewport vp = { 0, 0, (float)vt.w, (float)vt.h, 0, 1 };
    VkRect2D sc = { { 0, 0 }, { vt.w, vt.h } };
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
    float push[4] = { (float)vt.w, (float)vt.h, con, 0.0f };
    vkCmdPushConstants(cb, V.filter_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, push);
    vkCmdDraw(cb, 4, 1, 0, 0);
    pass_end();
    reset_bound_state();
    src->used = t->used = V.serial;
    return 1;
}

/* The depth pass's pipeline: a builtin writing the sampled depth (gl_FragDepth), no colour, the depth test
   always passing with writes (kind 32 single sample, 33 multisampled source). */
static VkPipeline depth_pipeline(int ms, VkFormat dfmt)
{
    int kind = 32 + ms;
    for (int i = 0; i < V.filter_count; ++i)
        if (V.filters[i].kind == kind && V.filters[i].format == dfmt) return V.filters[i].pipe;
    if (!filter_layout_init()) return VK_NULL_HANDLE;
    VkShaderModule vs = raw_module(H5R_BUILTIN_FILTER_VS), fs = raw_module(ms ? H5R_BUILTIN_DEPTH_COPY_MS : H5R_BUILTIN_DEPTH_COPY);
    VkPipeline pipe = VK_NULL_HANDLE;
    if (vs && fs) {
        VkPipelineShaderStageCreateInfo st[2] = { { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
                                                  { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO } };
        st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = vs; st[0].pName = "main";
        st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = fs; st[1].pName = "main";
        VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
        VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
        vp.viewportCount = 1; vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
        rs.cullMode = VK_CULL_MODE_NONE; rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo msi = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
        msi.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo dsi = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
        dsi.depthTestEnable = VK_TRUE; dsi.depthWriteEnable = VK_TRUE; dsi.depthCompareOp = VK_COMPARE_OP_ALWAYS;
        VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
        VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
        VkPipelineDynamicStateCreateInfo dy = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
        dy.dynamicStateCount = 2; dy.pDynamicStates = dyn;
        VkGraphicsPipelineCreateInfo ci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
        ci.stageCount = 2; ci.pStages = st; ci.pVertexInputState = &vi; ci.pInputAssemblyState = &ia;
        ci.pViewportState = &vp; ci.pRasterizationState = &rs; ci.pMultisampleState = &msi; ci.pDepthStencilState = &dsi;
        ci.pColorBlendState = &cb; ci.pDynamicState = &dy; ci.layout = V.filter_layout;
        ci.renderPass = compat_pass(VK_FORMAT_UNDEFINED, dfmt, 1, 0);
        if (vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &ci, NULL, &pipe) != VK_SUCCESS) pipe = VK_NULL_HANDLE;
    }
    if (vs) vkDestroyShaderModule(V.dev, vs, NULL);
    if (fs) vkDestroyShaderModule(V.dev, fs, NULL);
    if (!pipe) LOGVK("depth pass pipeline (%s, format %d) failed", ms ? "multisampled" : "single sample", (int)dfmt);
    if (V.filter_count < 16) {
        V.filters[V.filter_count].kind = kind; V.filters[V.filter_count].format = dfmt; V.filters[V.filter_count].pipe = pipe;
        ++V.filter_count;
    }
    return pipe;
}

/* The interface's depth where blits cannot copy the scene's (h5r_ui_prepare): a pass over `dst` (depth and
   stencil cleared) writing the nearest sampled depth of `src` (sample 0 of a multisampled one). */
static int vk_depth_copy(h5r_device *d, const h5r_target *src, const uint32_t *sr, h5r_image *dst, const uint32_t *dr)
{
    (void)d;
    vk_tex *s = src && src->img ? (vk_tex *)src->img->backend : NULL, *t = dst ? (vk_tex *)dst->backend : NULL;
    if (!V.ready || !s || !t || !s->depth || !t->depth || !s->view || t->samples > 1 || !V.present_sampler) return 0;
    if (sr[0] || sr[1] || dr[0] || dr[1] || !sr[2] || !sr[3] || !dr[2] || !dr[3] || dr[2] > t->width || dr[3] > t->height) return 0;
    VkPipeline pipe = depth_pipeline(s->samples > 1 && !s->msrtss, t->format);
    VkDescriptorSet set = pipe ? descriptor_alloc(V.filter_dsl) : VK_NULL_HANDLE;
    if (!set) return 0;
    pass_end();
    transition(main_cb(), s, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vk_target vt;
    memset(&vt, 0, sizeof vt);
    vt.depth = t; vt.w = t->width; vt.h = t->height;
    VkClearValue dc;
    memset(&dc, 0, sizeof dc);
    dc.depthStencil.depth = 1.0f;
    pass_begin(&vt, 6, NULL, &dc);
    VkDescriptorImageInfo ii = { V.present_sampler, s->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet w = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
    w.dstSet = set; w.dstBinding = 0; w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w.pImageInfo = &ii;
    vkUpdateDescriptorSets(V.dev, 1, &w, 0, NULL);
    VkCommandBuffer cb = main_cb();
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, V.filter_layout, 0, 1, &set, 0, NULL);
    VkViewport vp = { 0, 0, (float)dr[2], (float)dr[3], 0, 1 };
    VkRect2D sc = { { 0, 0 }, { dr[2], dr[3] } };
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
    float push[4] = { (float)sr[2] / (float)dr[2], (float)sr[3] / (float)dr[3], 0.0f, 0.0f };
    vkCmdPushConstants(cb, V.filter_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, push);
    vkCmdDraw(cb, 4, 1, 0, 0);
    pass_end();
    reset_bound_state();
    s->used = t->used = V.serial;
    return 1;
}

static int vk_filter(h5r_device *d, h5r_image *src, h5r_image *dst, h5r_image *tmp, int mode, float con)
{
    (void)d;
    if (!V.ready || mode < 1 || mode > 3) return 0;
    vk_tex *s = (vk_tex *)src->backend, *m = tmp ? (vk_tex *)tmp->backend : NULL;
    if (!s || !s->image || s->depth || s->compressed) return 0;
    int kind = mode == 3 ? 3 : mode - 1;
    if (kind == 1 && m && !filter_pipeline(2, m->format)) m = NULL;
    if (!filter_pass(s, m ? tmp : dst, kind, con)) return 0;
    if (m && !filter_pass(m, dst, 2, con)) return 0;
    return 1;
}

static int dummies_init(void)
{
    static const uint8_t identity[4] = { H5R_SW_R, H5R_SW_G, H5R_SW_B, H5R_SW_A };
    static const uint8_t black[4 * 6] = { 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255 };
    for (int k = 0; k < 3; ++k) {
        if (!tex_init(&V.dummy[k], k, VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, 1, identity, 0, 0, 0, 1, 0)) {
            tex_release(&V.dummy[k]); return 0;
        }
        uint32_t at = ring_alloc(&V.staging, sizeof black, 16);
        memcpy(V.staging.mem.map + at, black, sizeof black);
        transition(pre_cb(), &V.dummy[k], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy c = { 0 };
        c.bufferOffset = at;
        c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        c.imageSubresource.layerCount = V.dummy[k].layers;
        c.imageExtent.width = 1; c.imageExtent.height = 1; c.imageExtent.depth = 1;
        vkCmdCopyBufferToImage(pre_cb(), V.staging.buf, V.dummy[k].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
        transition(pre_cb(), &V.dummy[k], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bi.size = 16; bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    if (vkCreateBuffer(V.dev, &bi, NULL, &V.default_vb) != VK_SUCCESS) return 0;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(V.dev, V.default_vb, &req);
    if (!mem_alloc(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1, &V.default_vb_mem)) return 0;
    vkBindBufferMemory(V.dev, V.default_vb, V.default_vb_mem.mem, V.default_vb_mem.offset);
    static const float one[4] = { 0, 0, 0, 1 };
    memcpy(V.default_vb_mem.map, one, sizeof one);
    return 1;
}

/* Sampled with linear filtering from an optimal-tiling image: what a texture of the game needs, and
 * what the launcher's probe asks of a format (port_vulkan_samples). */
static int format_samples(VkFormat f)
{
    VkFormatProperties fp;
    memset(&fp, 0, sizeof fp);
    vkGetPhysicalDeviceFormatProperties(V.phys, f, &fp);
    return port_vulkan_samples(fp);
}

static int msrtss_extensions(int core12)
{
    uint32_t count = 0;
    if (vkEnumerateDeviceExtensionProperties(V.phys, NULL, &count, NULL) != VK_SUCCESS || !count) return 0;
    VkExtensionProperties *exts = malloc(count * sizeof *exts);
    if (!exts) return 0;
    unsigned found = core12 ? 6u : 0u;
    if (vkEnumerateDeviceExtensionProperties(V.phys, NULL, &count, exts) == VK_SUCCESS)
        for (uint32_t i = 0; i < count; ++i) {
            const char *name = exts[i].extensionName;
            if (!strcmp(name, VK_EXT_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_EXTENSION_NAME)) found |= 1u;
            else if (!strcmp(name, VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME)) found |= 2u;
            else if (!strcmp(name, VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME)) found |= 4u;
        }
    free(exts);
    return found == 7u;
}

static int memory_budget_extension(void)
{
    uint32_t count = 0;
    if (vkEnumerateDeviceExtensionProperties(V.phys, NULL, &count, NULL) != VK_SUCCESS || !count) return 0;
    VkExtensionProperties *exts = malloc(count * sizeof *exts);
    if (!exts) return 0;
    int found = 0;
    if (vkEnumerateDeviceExtensionProperties(V.phys, NULL, &count, exts) == VK_SUCCESS)
        for (uint32_t i = 0; i < count; ++i)
            if (!strcmp(exts[i].extensionName, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME)) { found = 1; break; }
    free(exts);
    return found;
}

/* A/B the common resident-first geometry policy. Unknown values preserve auto. */
static int pool_indices_policy(int current, const char *policy)
{
    if (!strcmp(policy, "1")) return 1;
    if (!strcmp(policy, "0")) return 0;
    return current;
}

static int restart_option(const char *name, int fallback)
{
    char value[PROP_VALUE_MAX] = "";
    __system_property_get(name, value);
    if (!strcmp(value, "0")) return 0;
    if (!strcmp(value, "1")) return 1;
    return fallback;
}

#include "h5r_vk_msrtss.h"

static int vk_init(h5r_device *d)
{
    (void)d;
    memset(&V, 0, sizeof V);
    h5r_geometry_init(&vk_geometry, 0, 0);
    memset(vk_geometry_slots, 0, sizeof vk_geometry_slots);
    vk_geometry_completed_at = vk_geometry_gpu_end = 0;
    vk_geometry_completed_serial = vk_geometry_completed_generation = 0;
    vk_geometry_gpu_valid = 0;
    vk_geometry_sample = vk_geometry_gathering = vk_geometry_frame_invalid = 0;
    vk_geometry_generation = 0;
    vk_geometry_prepare_start = 0;
    memset(uniform_last, 0, sizeof uniform_last);
    vk_image_epoch = vk_uniform_epoch = 1;
    vk_descriptor_hits = vk_descriptor_misses = vk_descriptor_updates = vk_descriptor_binds = 0;
    V.serial = 1;
    char error[512] = "";
    if (!h5r_vk_open(error, sizeof error)) { LOGVK("%s driver: %s", h5r_vk_driver_name(), error); h5r_start_error("%s driver: %s", h5r_vk_driver_name(), error); return 0; }
    /* Keep the Vulkan 1.0 path for older loaders. Vulkan 1.2 supplies the optional render-pass-2 commands. */
    uint32_t instance_api = VK_API_VERSION_1_0;
    PFN_vkEnumerateInstanceVersion instance_version =
        (PFN_vkEnumerateInstanceVersion)h5r_vk.GetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion");
    if (instance_version && instance_version(&instance_api) != VK_SUCCESS) instance_api = VK_API_VERSION_1_0;
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.pApplicationName = "Heroes of Might and Magic V"; app.pEngineName = "Heroes V native renderer";
    app.apiVersion = instance_api >= VK_API_VERSION_1_2 ? VK_API_VERSION_1_2 :
                     instance_api >= VK_API_VERSION_1_1 ? VK_API_VERSION_1_1 : VK_API_VERSION_1_0;
    instance_api = app.apiVersion;
    const char *iext[2] = { VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME };
    VkInstanceCreateInfo ii = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    ii.pApplicationInfo = &app; ii.enabledExtensionCount = 2; ii.ppEnabledExtensionNames = iext;
    void_native_worker_affinity_begin();
    VkResult r = vkCreateInstance(&ii, NULL, &V.instance);
    void_native_worker_affinity_end();
    if (r != VK_SUCCESS) { LOGVK("vkCreateInstance failed: %d", (int)r); h5r_start_error("vkCreateInstance: %d", (int)r); return 0; }
    if (!h5r_vk_load_instance(V.instance, error, sizeof error)) { LOGVK("%s", error); h5r_start_error("%s", error); return 0; }
    V.phys = port_vulkan_physical_device(V.instance, vkEnumeratePhysicalDevices, vkGetPhysicalDeviceProperties, &V.props);
    if (!V.phys) { LOGVK("no Vulkan device"); h5r_start_error("vkEnumeratePhysicalDevices: no Vulkan device"); return 0; }
    if (h5r_vk_driver_kind() == H5R_VK_DRIVER_SYSTEM && V.props.apiVersion < VK_API_VERSION_1_1) {
        h5r_start_error("system Vulkan 1.1 or newer is required");
        return 0;
    }
    vkGetPhysicalDeviceMemoryProperties(V.phys, &V.memprops);
    /* Turnip or PanVK that is not the device the launcher checked fails this start: no silent system driver. */
    if (!h5r_vk_driver_active(V.instance, V.phys, &V.props, instance_api)) {
        h5r_start_error("the %s driver is not active (device %s)", h5r_vk_driver_name(), V.props.deviceName);
        return 0;
    }
    /* Portable recording optimizations and coherent host-visible memory selection. */
    vk_uniform_reuse = restart_option("debug.homm5.vk_ubo", 1);
    vk_early_scene = restart_option("debug.homm5.vk_early", 1);
    vk_host_versions = restart_option("debug.homm5.vk_host", 0);
    vk_persistent_sets = restart_option("debug.homm5.vk_sets", 1);
    LOGVK("optimizations ubo=%d early=%d host=%d sets=%d", vk_uniform_reuse, vk_early_scene, vk_host_versions, vk_persistent_sets);
    depth_original();
    VkPhysicalDeviceFeatures have;
    vkGetPhysicalDeviceFeatures(V.phys, &have);
    uint32_t qn = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(V.phys, &qn, NULL);
    VkQueueFamilyProperties qf[16];
    if (qn > 16) qn = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(V.phys, &qn, qf);
    V.queue_family = UINT32_MAX;
    for (uint32_t i = 0; i < qn; ++i) if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { V.queue_family = i; break; }
    if (V.queue_family == UINT32_MAX) { LOGVK("no graphics queue"); h5r_start_error("no graphics queue"); return 0; }
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    qi.queueFamilyIndex = V.queue_family; qi.queueCount = 1; qi.pQueuePriorities = &prio;
    VkPhysicalDeviceFeatures want = { 0 };
    want.samplerAnisotropy = have.samplerAnisotropy;
    want.textureCompressionETC2 = have.textureCompressionETC2;
    want.textureCompressionASTC_LDR = have.textureCompressionASTC_LDR;
    want.textureCompressionBC = have.textureCompressionBC;
    const char *dext[5] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_EXT_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_EXTENSION_NAME,
        VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME, VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME };
    VkDeviceCreateInfo di = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    di.queueCreateInfoCount = 1; di.pQueueCreateInfos = &qi;
    di.enabledExtensionCount = 1; di.ppEnabledExtensionNames = dext;
    di.pEnabledFeatures = &want;
    int core12 = instance_api >= VK_API_VERSION_1_2 && V.props.apiVersion >= VK_API_VERSION_1_2;
    VkPhysicalDeviceMultisampledRenderToSingleSampledFeaturesEXT msrtss = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_FEATURES_EXT
    };
    char msrtss_property[PROP_VALUE_MAX] = "";
    __system_property_get("debug.homm5.h5r_msrtss", msrtss_property);
    int disable_msrtss = !strcmp(msrtss_property, "0");
    int force_msrtss = !strcmp(msrtss_property, "1");
    /* Bundled Turnip remains excluded by driver kind: HoF 4x was black.
     * The retained evidence does not isolate colour, depth, LOAD or tile mode.
     * Override 1 opts this driver into the same mandatory correctness probe. */
    const char *msrtss_reason = disable_msrtss ? "property 0" :
        !msrtss_policy(h5r_vk_driver_kind(), force_msrtss) ? "bundled Turnip exclusion" : "feature unavailable";
    if (!disable_msrtss && msrtss_policy(h5r_vk_driver_kind(), force_msrtss) &&
        instance_api >= VK_API_VERSION_1_1 && V.props.apiVersion >= VK_API_VERSION_1_1 && msrtss_extensions(core12)) {
        PFN_vkGetInstanceProcAddr get = h5r_vk.GetInstanceProcAddr;
        PFN_vkGetPhysicalDeviceFeatures2 get_features2 =
            (PFN_vkGetPhysicalDeviceFeatures2)get(V.instance, "vkGetPhysicalDeviceFeatures2");
        PFN_vkGetPhysicalDeviceProperties2 get_properties2 =
            (PFN_vkGetPhysicalDeviceProperties2)get(V.instance, "vkGetPhysicalDeviceProperties2");
        V.get_format_properties2 = (PFN_vkGetPhysicalDeviceFormatProperties2)get(V.instance, "vkGetPhysicalDeviceFormatProperties2");
        if (get_features2 && get_properties2 && V.get_format_properties2) {
            VkPhysicalDeviceFeatures2 features = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &msrtss };
            get_features2(V.phys, &features);
            if (msrtss.multisampledRenderToSingleSampled) {
                VkPhysicalDeviceDepthStencilResolveProperties resolve = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES };
                VkPhysicalDeviceProperties2 properties = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &resolve };
                get_properties2(V.phys, &properties);
                V.depth_resolve_modes = resolve.supportedDepthResolveModes;
                V.stencil_resolve_modes = resolve.supportedStencilResolveModes;
                di.pNext = &msrtss;
                di.enabledExtensionCount = core12 ? 2 : 4;
            }
        }
    }
    if (instance_api >= VK_API_VERSION_1_1) {
        V.get_memory_properties2 = (PFN_vkGetPhysicalDeviceMemoryProperties2)
            h5r_vk.GetInstanceProcAddr(V.instance, "vkGetPhysicalDeviceMemoryProperties2");
        V.memory_budget = V.get_memory_properties2 && memory_budget_extension();
    }
    if (V.memory_budget) dext[di.enabledExtensionCount++] = VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;
    void_native_worker_affinity_begin();
    r = vkCreateDevice(V.phys, &di, NULL, &V.dev);
    void_native_worker_affinity_end();
    if (r != VK_SUCCESS && di.pNext) {
        msrtss_reason = "MSRTSS device creation failed";
        di.pNext = NULL; di.enabledExtensionCount = 1;
        if (V.memory_budget) dext[di.enabledExtensionCount++] = VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;
        void_native_worker_affinity_begin();
        r = vkCreateDevice(V.phys, &di, NULL, &V.dev);
        void_native_worker_affinity_end();
    }
    if (r != VK_SUCCESS) { LOGVK("vkCreateDevice failed: %d", (int)r); h5r_start_error("vkCreateDevice: %d", (int)r); return 0; }
    if (!h5r_vk_load_device(V.dev, error, sizeof error)) { LOGVK("%s", error); h5r_start_error("%s", error); return 0; }
    if (di.pNext) V.create_render_pass2 = (PFN_vkCreateRenderPass2)vkGetDeviceProcAddr(V.dev,
        core12 ? "vkCreateRenderPass2" : "vkCreateRenderPass2KHR");
    vkGetDeviceQueue(V.dev, V.queue_family, 0, &V.queue);
    V.has_aniso = have.samplerAnisotropy;
    V.max_aniso = V.has_aniso ? V.props.limits.maxSamplerAnisotropy : 1.0f;
    V.has_etc2 = have.textureCompressionETC2 && format_samples(VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK);
    V.has_astc = have.textureCompressionASTC_LDR && format_samples(VK_FORMAT_ASTC_4x4_UNORM_BLOCK);
    h5r_set_native_support(V.has_etc2, V.has_astc);
    /* The game's DXT1, DXT2/3 and DXT4/5 blocks as they are, when this very driver samples and filters all three. */
    V.has_bc = have.textureCompressionBC && format_samples(VK_FORMAT_BC1_RGBA_UNORM_BLOCK) &&
        format_samples(VK_FORMAT_BC2_UNORM_BLOCK) && format_samples(VK_FORMAT_BC3_UNORM_BLOCK);
    h5r_set_bc_support(V.has_bc);
    d3d_gl_limits.max_texture = V.props.limits.maxImageDimension2D;
    uint32_t grid_bits = V.props.limits.subPixelPrecisionBits;      /* Vulkan promises 4 */
    h5r_ui_grid = 1u << (grid_bits < 4 ? 4 : grid_bits > 8 ? 8 : grid_bits);
    /* the swap chain's multisampling: counts every attachment of it can draw (colour, depth, stencil) */
    {
        VkSampleCountFlags ms = V.props.limits.framebufferColorSampleCounts & V.props.limits.framebufferDepthSampleCounts &
            V.props.limits.framebufferStencilSampleCounts;
        h5r_msaa_counts = 0;
        for (uint32_t n = 2; n <= 8; n *= 2) if (ms & n) h5r_msaa_counts |= 1u << n;
        LOGVK("MSAA sample mask %X, MSRTSS %s", h5r_msaa_counts, V.create_render_pass2 ? "available" : "unavailable");
    }
    d3d_gl_limits.max_3d_texture = V.props.limits.maxImageDimension3D;
    d3d_gl_limits.max_draw_buffers = 1;
    d3d_gl_limits.max_anisotropy = V.max_aniso;
    V.ubo_align = (uint32_t)V.props.limits.minUniformBufferOffsetAlignment;
    if (V.ubo_align < 16) V.ubo_align = 16;
    static const VkFormat depths[3] = { VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D16_UNORM };
    for (int i = 0; i < 3; ++i) {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(V.phys, depths[i], &fp);
        if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) { V.depth_format = depths[i]; break; }
    }
    /* Backend startup precedes Direct3D device/Reset, hence probe both sample counts the games can
     * request here, before any game MSRTSS allocation. */
    msrtss_initialize(msrtss_reason, force_msrtss);
    for (uint8_t type = 0; type <= 16; ++type) {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(V.phys, vertex_format(type), &fp);
        if (fp.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) { V.vtype_float |= 1u << type; continue; }
        LOGVK("D3DDECLTYPE %u has no vertex format on this device", type);
    }
    for (int i = 0; i < FRAMES; ++i) {
        vk_slot *s = &V.slots[i];
        VkCommandPoolCreateInfo pci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        pci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT; pci.queueFamilyIndex = V.queue_family;
        vkCreateCommandPool(V.dev, &pci, NULL, &s->pool);
        VkCommandBufferAllocateInfo ai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        ai.commandPool = s->pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 3;
        VkCommandBuffer cbs[3];
        vkAllocateCommandBuffers(V.dev, &ai, cbs);
        s->pre = cbs[0]; s->main = cbs[1]; s->present = cbs[2];
        VkFenceCreateInfo fi = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        vkCreateFence(V.dev, &fi, NULL, &s->fence);
        vkCreateFence(V.dev, &fi, NULL, &s->present_fence);
        VkSemaphoreCreateInfo si = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        vkCreateSemaphore(V.dev, &si, NULL, &s->acquire);
    }
    VkQueryPoolCreateInfo qpi = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
    qpi.queryType = VK_QUERY_TYPE_OCCLUSION; qpi.queryCount = QUERIES_PER_SLOT * FRAMES;
    vkCreateQueryPool(V.dev, &qpi, NULL, &V.qpool);
    for (int i = 0; i < FRAMES; ++i) V.qnext[i] = QUERIES_PER_SLOT;
    V.ts_ns = V.props.limits.timestampPeriod;
    V.ts_bits = qf[V.queue_family].timestampValidBits;
    /* TOP/BOTTOM timestamps need this queue's timestamp support, not support
     * for timestamps at every graphics/compute pipeline stage. */
    if (V.ts_bits && V.ts_ns > 0) {
        VkQueryPoolCreateInfo tpi = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
        tpi.queryType = VK_QUERY_TYPE_TIMESTAMP; tpi.queryCount = 2u * FRAMES;
        V.ts_ok = vkCreateQueryPool(V.dev, &tpi, NULL, &V.tpool) == VK_SUCCESS;
    }
    struct sysinfo memory;
    V.total_ram = !sysinfo(&memory) ? (uint64_t)memory.totalram * memory.mem_unit : 0;
    uint32_t ring_cap = ring_budget(0);
    uint32_t uniform_cap = ring_cap < (64u << 20) ? ring_cap : 64u << 20;
    LOGVK("ring budget %u MiB (memory budget extension %s)", ring_cap >> 20, V.memory_budget ? "on" : "off");
    if (!ring_create_fallback(&V.uniforms, "uniform", 16u << 20, 1u << 20, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, 64u << 10, uniform_cap) ||
        !ring_create_fallback(&V.staging, "staging", 64u << 20, 8u << 20, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0, ring_cap) ||
        !ring_create_fallback(&V.stream, "stream", 16u * H5R_STREAM_CHUNK, H5R_STREAM_CHUNK,
                     VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT, 0, ring_cap)) {
        LOGVK("ring buffers failed");
        h5r_start_error("Vulkan ring buffers could not be allocated");
        return 0;
    }
    VkDescriptorSetLayoutBinding binds[24];
    for (uint32_t b = 0; b < 24; ++b) {
        binds[b].binding = b;
        binds[b].descriptorCount = 1;
        binds[b].pImmutableSamplers = NULL;
        if (b < 4) {
            binds[b].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            binds[b].stageFlags = b == 0 ? VK_SHADER_STAGE_VERTEX_BIT : b == 1 ? VK_SHADER_STAGE_FRAGMENT_BIT :
                VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        } else {
            binds[b].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            binds[b].stageFlags = b < 20 ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
        }
    }
    VkDescriptorSetLayoutCreateInfo dci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    dci.bindingCount = 24; dci.pBindings = binds;
    vkCreateDescriptorSetLayout(V.dev, &dci, NULL, &V.dsl);
    VkPipelineLayoutCreateInfo lci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    lci.setLayoutCount = 1; lci.pSetLayouts = &V.dsl;
    vkCreatePipelineLayout(V.dev, &lci, NULL, &V.layout);
    const char *cache = void_cache_dir();
    if (cache) {
        snprintf(V.cache_dir, sizeof V.cache_dir, "%s/vulkan", cache);
        if (mkdir(V.cache_dir, 0775) != 0 && errno != EEXIST) V.cache_dir[0] = 0;
    }
    void *pdata = NULL;
    size_t psize = 0;
    if (V.cache_dir[0]) {
        char path[1200];
        snprintf(path, sizeof path, "%s/pipelines.bin", V.cache_dir);
        FILE *f = fopen(path, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long size = ftell(f);
            fseek(f, 0, SEEK_SET);
            if (size > 0) { pdata = malloc((size_t)size); psize = fread(pdata, 1, (size_t)size, f); }
            fclose(f);
        }
    }
    VkPipelineCacheCreateInfo pci = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
    pci.initialDataSize = psize; pci.pInitialData = pdata;
    if (vkCreatePipelineCache(V.dev, &pci, NULL, &V.pcache) != VK_SUCCESS) {
        pci.initialDataSize = 0; pci.pInitialData = NULL;
        vkCreatePipelineCache(V.dev, &pci, NULL, &V.pcache);
    }
    free(pdata);
    V.cur = 0;
    slot_begin();
    if (!dummies_init()) { LOGVK("dummy resources failed"); h5r_start_error("Vulkan default resources could not be created"); return 0; }
    uint32_t serial = 0;
    void_android_window_current(&serial, 1);
    V.window_serial = 0;
    follow_window();
    /* Tracking remains available on every GPU; h5r_pool_install owns its override. */
    V.prefer_pool_indices = 1;
    char pool_policy[PROP_VALUE_MAX] = "";
    __system_property_get("debug.homm5.vk_pool_indices", pool_policy);
    V.prefer_pool_indices = pool_indices_policy(V.prefer_pool_indices, pool_policy);
    h5r_geometry_init(&vk_geometry, !strcmp(pool_policy, "1"), !strcmp(pool_policy, "0"));
    vk_geometry_gathering = h5r_geometry_gather(&vk_geometry);
    LOGVK("resident pool indices: %s (policy %s)", V.prefer_pool_indices ? "on" : "off",
        pool_policy[0] ? pool_policy : "resident default");
    V.ready = 1;
    LOGVK("%s, Vulkan %u.%u.%u, driver %08X; BC1-3 %s, ETC2 %s, ASTC %s, anisotropy %.0f, depth format %d, UBO align %u, pipeline cache %zu bytes",
        V.props.deviceName, VK_API_VERSION_MAJOR(V.props.apiVersion), VK_API_VERSION_MINOR(V.props.apiVersion),
        VK_API_VERSION_PATCH(V.props.apiVersion), V.props.driverVersion, V.has_bc ? "yes" : "no", V.has_etc2 ? "yes" : "no",
        V.has_astc ? "yes" : "no",
        V.max_aniso, (int)V.depth_format, V.ubo_align, psize);
    char identity[200];
    snprintf(identity, sizeof identity, "%s, Vulkan %u.%u.%u, driver %08X", V.props.deviceName, VK_API_VERSION_MAJOR(V.props.apiVersion),
        VK_API_VERSION_MINOR(V.props.apiVersion), VK_API_VERSION_PATCH(V.props.apiVersion), V.props.driverVersion);
    void_session_renderer("vulkan", identity);
    return 1;
}

static void vk_shutdown(h5r_device *d)
{
    (void)d;
    if (!V.dev) return;
    VkResult idle = vkDeviceWaitIdle(V.dev);
    if (idle == VK_SUCCESS || idle == VK_ERROR_DEVICE_LOST) msrtss_probe_retire();
    h5r_lib_forget_modules();
    pipeline_cache_save();
    V.ready = 0;
}

static void vk_mem_report(h5r_device *d, char *out, size_t cap)
{
    (void)d;
    int blocks = 0, dedicated = 0, empty = 0;
    for (int i = 0; i < V.block_count; ++i) {
        if (!V.blocks[i].live) continue;
        if (V.blocks[i].dedicated) ++dedicated; else ++blocks;
        empty += block_empty(&V.blocks[i]);
    }
    unsigned copies = 0;
    for (vk_buf *b = V.copies; b; b = b->next_copies) ++copies;
    snprintf(out, cap, "VK: %.1f MiB allocated, %.1f MiB in use (%d blocks, %d empty, %d dedicated); %d pipelines, "
        "%d render passes, %d framebuffers, %d samplers, %d deferred, %u buffers with copies; draw sets hit %llu miss %llu update %llu bind %llu",
        (double)V.gpu_bytes / 1048576.0, (double)V.used_bytes / 1048576.0, blocks, empty, dedicated, V.pipe_count,
        V.rp_count, V.fb_count, V.sampler_count, V.deferred_count, copies,
        (unsigned long long)vk_descriptor_hits, (unsigned long long)vk_descriptor_misses,
        (unsigned long long)vk_descriptor_updates, (unsigned long long)vk_descriptor_binds);
}

static void vk_finish(h5r_device *d)
{
    (void)d;
    if (!V.ready) return;
    pass_end();
    flush_wait();
}

/* ========================================================== entry points
 * Each operation takes the producer lease for its whole length: a driver wait
 * inside it may release the guest machine to another thread that also draws. */
static int vks_init(h5r_device *d) { VKS_PRODUCER_SCOPE; return vk_init(d); }
static void vks_shutdown(h5r_device *d) { VKS_PRODUCER_SCOPE; vk_shutdown(d); }
static int vks_image_create(h5r_device *d, h5r_image *img) { VKS_PRODUCER_SCOPE; return vk_image_create(d, img); }
static void vks_image_destroy(h5r_device *d, h5r_image *img) { VKS_PRODUCER_SCOPE; vk_image_destroy(d, img); }
static void vks_image_upload(h5r_device *d, h5r_image *img, uint32_t face, uint32_t level, uint32_t x, uint32_t y,
    uint32_t w, uint32_t h, uint32_t depth, const void *data, uint32_t pitch, uint32_t slice)
{
    VKS_PRODUCER_SCOPE;
    vk_image_upload(d, img, face, level, x, y, w, h, depth, data, pitch, slice);
}
static void vks_image_mips(h5r_device *d, h5r_image *img) { VKS_PRODUCER_SCOPE; vk_image_mips(d, img); }
static int vks_image_read(h5r_device *d, h5r_image *img, uint32_t face, uint32_t level, const uint32_t *rect, void *out, uint32_t pitch)
{
    VKS_PRODUCER_SCOPE;
    return vk_image_read(d, img, face, level, rect, out, pitch);
}
static void *vks_buffer_create(h5r_device *d, h5r_buffer *hb) { VKS_PRODUCER_SCOPE; return vk_buffer_create(d, hb); }
static void vks_buffer_write(h5r_device *d, h5r_buffer *hb, uint32_t offset, uint32_t size, const void *data, int mode)
{
    VKS_PRODUCER_SCOPE;
    vk_buffer_write(d, hb, offset, size, data, mode);
}
static void vks_buffer_destroy(h5r_device *d, h5r_buffer *hb) { VKS_PRODUCER_SCOPE; vk_buffer_destroy(d, hb); }
static void vks_clear(h5r_device *d, uint32_t count, const int32_t *rects, uint32_t flags, uint32_t color, float z, uint32_t stencil)
{
    VKS_PRODUCER_SCOPE;
    vk_clear(d, count, rects, flags, color, z, stencil);
}
static void vks_draw(h5r_device *d, const h5r_draw *draw) { VKS_PRODUCER_SCOPE; vk_draw_measured(d, draw); }
static int vks_blit(h5r_device *d, const h5r_target *src, const uint32_t *sr, const h5r_target *dst, const uint32_t *dr, int linear)
{
    VKS_PRODUCER_SCOPE;
    return vk_blit(d, src, sr, dst, dr, linear);
}
static void vks_fill(h5r_device *d, const h5r_target *dst, const uint32_t *rect, uint32_t color)
{
    VKS_PRODUCER_SCOPE;
    vk_fill(d, dst, rect, color);
}
static int vks_filter(h5r_device *d, h5r_image *src, h5r_image *dst, h5r_image *tmp, int mode, float con)
{
    VKS_PRODUCER_SCOPE;
    return vk_filter(d, src, dst, tmp, mode, con);
}
static void vks_present(h5r_device *d) { VKS_PRODUCER_SCOPE; vk_present_measured(d); }
static void *vks_query_create(h5r_device *d, uint32_t type) { VKS_PRODUCER_SCOPE; return vk_query_create(d, type); }
static void vks_query_issue(h5r_device *d, h5r_query *hq, uint32_t flags) { VKS_PRODUCER_SCOPE; vk_query_issue(d, hq, flags); }
static int vks_query_result(h5r_device *d, h5r_query *hq, uint32_t *value) { VKS_PRODUCER_SCOPE; return vk_query_result(d, hq, value); }
static void vks_query_destroy(h5r_device *d, h5r_query *hq) { VKS_PRODUCER_SCOPE; vk_query_destroy(d, hq); }
static void vks_backbuffer(h5r_device *d) { VKS_PRODUCER_SCOPE; vk_backbuffer(d); }
static void vks_mem_report(h5r_device *d, char *out, size_t cap) { VKS_PRODUCER_SCOPE; vk_mem_report(d, out, cap); }
static int vks_depth_copy(h5r_device *d, const h5r_target *src, const uint32_t *sr, h5r_image *dst, const uint32_t *dr)
{
    VKS_PRODUCER_SCOPE;
    return vk_depth_copy(d, src, sr, dst, dr);
}
static void vks_finish(h5r_device *d) { VKS_PRODUCER_SCOPE; vk_finish(d); }

const h5r_backend h5r_vulkan_backend = {
    "Vulkan", vks_init, vks_shutdown, vks_image_create, vks_image_destroy, vks_image_upload, vks_image_mips, vks_image_read,
    vks_buffer_create, vks_buffer_write, vks_buffer_destroy, vks_clear, vks_draw, vks_blit, vks_fill, vks_filter, vks_present,
    vks_query_create, vks_query_issue, vks_query_result, vks_query_destroy, vks_backbuffer, vks_mem_report, vks_depth_copy,
    vks_finish,
    NULL,                         /* no submit worker: retain guest conversion / direct BC uploads */
};
