#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>

#define GPTR(p) (p)
#define LOGVK(...) ((void)0)
#define H5R_LOG(...) ((void)0)
#define FRAMES 2
#define H5R_VERSION_IDLE_FRAMES 300u
#define BUFFER_PAGE_SIZE 4096u
#define VK_NULL_HANDLE 0u
#define VK_SUCCESS 0
#define VK_ERROR_DEVICE_LOST (-4)
#define VK_ERROR_OUT_OF_HOST_MEMORY (-1)
#define VK_ERROR_OUT_OF_DEVICE_MEMORY (-2)
#define VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO 1
#define VK_STRUCTURE_TYPE_SUBMIT_INFO 2
#define VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT 1
#define VK_MEMORY_PROPERTY_HOST_COHERENT_BIT 2
#define VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT 4
#define VK_BUFFER_USAGE_INDEX_BUFFER_BIT 1
#define VK_BUFFER_USAGE_VERTEX_BUFFER_BIT 2
#define VK_BUFFER_USAGE_TRANSFER_DST_BIT 4
#define VK_IMAGE_LAYOUT_UNDEFINED 0u
#define VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL 1u
#define VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL 2u
#define VK_IMAGE_ASPECT_COLOR_BIT 1u
#define H5R_TEX_CUBE 1u
#define VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT 1
#define VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT 2
#define VK_INDEX_TYPE_UINT16 0u
#define VK_INDEX_TYPE_UINT32 1u
enum { H5R_WRITE_PLAIN, H5R_WRITE_DISCARD, H5R_WRITE_NOOVERWRITE, H5R_STAMP_PAGE = 4096 };
typedef unsigned VkBuffer, VkDeviceMemory, VkBufferUsageFlags, VkSemaphore, VkCommandBuffer, VkPipelineStageFlags, VkIndexType, VkFence;
typedef uint64_t VkDeviceSize;
typedef int VkResult;
typedef unsigned VkImageLayout;
typedef struct { struct { unsigned aspectMask, mipLevel, baseArrayLayer, layerCount; } imageSubresource;
    struct { int32_t x, y, z; } imageOffset; struct { uint32_t width, height, depth; } imageExtent; } VkBufferImageCopy;
typedef struct { unsigned image, compressed, depth, levels, kind, layers, layout; uint32_t used; } vk_tex;
typedef struct { void *backend; } h5r_image;
typedef struct { unsigned sType; VkDeviceSize size; unsigned usage; } VkBufferCreateInfo;
typedef struct { VkDeviceSize size; unsigned memoryTypeBits; } VkMemoryRequirements;
typedef struct { unsigned sType, waitSemaphoreCount; const unsigned *pWaitSemaphores, *pWaitDstStageMask;
    unsigned commandBufferCount; const unsigned *pCommandBuffers; unsigned signalSemaphoreCount; const unsigned *pSignalSemaphores; } VkSubmitInfo;
#include "types.h"
typedef struct { unsigned views[7], fb, image; VkBuffer buffer; vk_mem mem; uint32_t serial; } vk_deferred;
typedef struct { unsigned pre, main, fence; uint32_t serial; int submitted, scene_done, present_submitted; } vk_slot;
struct h5r_buffer;
struct h5r_device;
typedef struct { void (*buffer_write)(struct h5r_device *, struct h5r_buffer *, uint32_t, uint32_t, const void *, int); } backend;
typedef struct h5r_device { uint32_t frame; uint64_t upload_bytes, upload_pool; const backend *be; } h5r_device;
typedef struct h5r_buffer {
    void *backend; uint32_t size, index, format, usage, pool; uint8_t *shadow;
    h5r_device *dev; uint32_t dirty_lo, dirty_hi, page_count, dirty_page_count, stamp, *page_stamps;
    uint64_t *dirty_pages; int discard_pending, overwrite_pending, span_tracked;
} h5r_buffer;
static struct { uint32_t versions, buffers; uint64_t version_bytes; } h5r_mem;
static int h5r_keep_memory;
static int vk_host_versions;
static struct {
    unsigned dev, queue, cur, ts_ok, tpool; uint32_t serial, completed, scene_completed;
    vk_slot slots[FRAMES]; vk_buf *copies;
    vk_deferred *deferred; int deferred_count;
    unsigned cur_pipe, cur_set, cur_vb[17], cur_ib, cur_ib_type;
    VkDeviceSize cur_vb_off[17], cur_ib_off; int dyn_valid;
    uint32_t rb_size; unsigned rb_buf; vk_mem rb_mem;
} V;

static struct allocation { uint8_t *bytes; uint32_t size; int alive, mapped; } allocations[512];
static struct read { unsigned handle; uint32_t serial, off, len; uint8_t bytes[32]; int live; } reads[1024];
static unsigned next_handle, read_count, full_copies, copies, submits, waits, begins, vb_binds, ib_binds, failures;
static uint64_t copied_bytes;
static int fail_create, fail_memory, lose_submit, blocking;
static VkResult submit_error;
static uint32_t failed_submit_serial;
static unsigned failed_wait_attempts, submit_fault_cases;
static unsigned pending_image_buffer; static uint32_t pending_image_serial;
static jmp_buf loss;
static int corrupt(void) {
    for (unsigned i = 0; i < read_count; ++i) if (reads[i].live) {
        struct read *r = &reads[i];
        if (!allocations[r->handle].alive || memcmp(allocations[r->handle].bytes + r->off, r->bytes, r->len)) return 1;
    }
    return 0;
}
static void guard(void) {
#ifndef UNSAFE_NOOVERWRITE
    assert(!corrupt());
#endif
}
static void *copy_bytes(void *dst, const void *src, size_t n) {
    for (unsigned i = 1; i <= next_handle; ++i)
        if (dst == allocations[i].bytes && n == allocations[i].size) ++full_copies;
    ++copies; copied_bytes += n;
    void *result = memcpy(dst, src, n); guard(); return result;
}
static void void_blocking_begin(void) { ++blocking; }
static void void_blocking_end(void) { assert(blocking > 0); --blocking; }
static void h5r_renderer_failed(int lost, const char *why) {
    if (lost) assert(strstr(why, "VK_ERROR_DEVICE_LOST (-4)"));
    else {
        char expected[64]; snprintf(expected, sizeof expected, "vkQueueSubmit: %d", (int)submit_error);
        assert(submit_error && !strcmp(why, expected));
    }
    ++failures; longjmp(loss, 1);
}
static void pass_end(void) {}
static void vkCmdWriteTimestamp(unsigned cb, unsigned stage, unsigned pool, unsigned idx) {}
static int vkEndCommandBuffer(unsigned cb) { return 0; }
static int vkQueueSubmit(unsigned queue, unsigned n, const VkSubmitInfo *si, unsigned fence) {
    assert(n == 1 && si->commandBufferCount == 2 && !si->waitSemaphoreCount && !si->signalSemaphoreCount);
    guard(); ++submits;
    VkResult result = lose_submit ? VK_ERROR_DEVICE_LOST : submit_error;
    if (result != VK_SUCCESS) failed_submit_serial = V.serial;
    return result;
}
static void slot_wait(int slot) {
    vk_slot *s = &V.slots[slot];
    /* A wait on current, unsubmitted work is a harness failure. */
    assert(s->submitted && s->serial < V.serial); guard(); ++waits;
    if (failed_submit_serial && s->serial == failed_submit_serial) {
        /* Bound the old bug: the real unsignaled-fence wait would never finish. */
        ++failed_wait_attempts; longjmp(loss, 2);
    }
    if (pending_image_buffer && pending_image_serial <= s->serial) {
        memset(allocations[pending_image_buffer].bytes, 0xAB, allocations[pending_image_buffer].size);
        pending_image_buffer = 0;
    }
    if (s->serial > V.completed) V.completed = s->serial;
    V.scene_completed = V.completed; s->submitted = 0;
    for (unsigned i = 0; i < read_count; ++i) if (reads[i].serial <= V.completed) reads[i].live = 0;
}
static void slot_begin(void);
static void poll_completed(void) {} /* Fences stay pending until an explicit wait in this probe. */
static void mem_free_now(vk_mem *mem) {
    if (!mem->mem) return;
    for (unsigned i = 0; i < read_count; ++i) assert(!reads[i].live || reads[i].handle != mem->mem);
    assert(allocations[mem->mem].mapped); allocations[mem->mem].mapped = 0;
    free(allocations[mem->mem].bytes); allocations[mem->mem].bytes = NULL;
}
static void vkDestroyBuffer(unsigned dev, unsigned handle, const void *p) {
    assert(allocations[handle].alive); guard(); allocations[handle].alive = 0;
}
static void vkDestroyImageView(unsigned dev, unsigned handle, const void *p) { assert(0); }
static void vkDestroyFramebuffer(unsigned dev, unsigned handle, const void *p) { assert(0); }
static void vkDestroyImage(unsigned dev, unsigned handle, const void *p) { assert(0); }
static int vkCreateBuffer(unsigned dev, const VkBufferCreateInfo *bi, const void *p, VkBuffer *out) {
    if (fail_create) return -1;
    assert(++next_handle < 512); *out = next_handle;
    allocations[*out].size = (uint32_t)bi->size; allocations[*out].alive = 1; return 0;
}
static void vkGetBufferMemoryRequirements(unsigned dev, unsigned buf, VkMemoryRequirements *req) {
    req->size = allocations[buf].size; req->memoryTypeBits = buf;
}
static int mem_alloc(const VkMemoryRequirements *req, unsigned flags, int linear, vk_mem *out) {
    if (fail_memory) return 0;
    unsigned handle = req->memoryTypeBits;
    out->mem = handle; out->size = req->size; out->map = malloc((size_t)req->size); assert(out->map);
    allocations[handle].bytes = out->map; allocations[handle].mapped = 1;
    memset(out->map, 0xCD, (size_t)req->size); return 1;
}
static int vkBindBufferMemory(unsigned dev, unsigned buf, unsigned mem, uint64_t off) { assert(buf == mem); return 0; }
static vk_deferred *defer_new(void) {
    assert(V.deferred_count < 512);
    vk_deferred *e = &V.deferred[V.deferred_count++]; memset(e, 0, sizeof *e); e->serial = V.serial; return e;
}
#include "frames.h"
static void slot_begin(void) { ++begins; reset_bound_state(); }
static unsigned main_cb(void) { return V.slots[V.cur].main; }
static uint32_t h5r_gpu_pitch(h5r_image *img, uint32_t w) { return w * 4u; }
static void transition(unsigned cb, vk_tex *t, unsigned layout) { t->layout = layout; }
static void vkCmdCopyImageToBuffer(unsigned cb, unsigned img, unsigned layout, unsigned buf, unsigned n, const VkBufferImageCopy *c) {
    assert(n == 1 && c->imageExtent.width == 2 && c->imageExtent.height == 2);
    pending_image_buffer = buf; pending_image_serial = V.serial;
}
#include "readback.h"
#define memcpy copy_bytes
#include "buffers.h"
#undef memcpy
static void h5r_pool_uploaded(h5r_buffer *b, uint32_t start, uint32_t size) {}
#include "uploads.h"
static void vkCmdBindVertexBuffers(unsigned cb, unsigned slot, unsigned n, const unsigned *buf, const uint64_t *off) {
    assert(n == 1 && allocations[*buf].alive); ++vb_binds;
}
static void vkCmdBindIndexBuffer(unsigned cb, unsigned buf, uint64_t off, unsigned type) {
    assert(allocations[buf].alive); ++ib_binds;
}
static void record(h5r_buffer *hb, uint32_t off, uint32_t len) {
    vk_buf *vb = hb->backend;
    unsigned vbs[17] = {0}, ib = 0, ib_type = 0, cb = 1;
    VkDeviceSize vb_offsets[17] = {0}, ib_off = 0;
    struct { unsigned stream; } element = {0}, *e = &element;
    struct { uint32_t stream_offset[16]; } state = {0}, *st = &state;
    struct { unsigned bindings; } k = { hb->index ? 0u : 1u };
    struct { int indexed; } packet = { (int)hb->index }, *draw = &packet;
    if (hb->index) {
        vk_buf *b = vb;
#include "index_stamp.h"
    } else {
#include "stamp.h"
    }
#include "bindings.h"
    assert(read_count < 1024 && len <= 32);
    struct read *r = &reads[read_count++];
    r->handle = vb->v[vb->cur].buf; r->serial = V.serial; r->off = off; r->len = len; r->live = 1;
    memcpy(r->bytes, allocations[r->handle].bytes + off, len); guard();
}
static h5r_device device;
static vk_deferred deferred[512];
static h5r_buffer make_buffer(uint32_t size, unsigned index) {
    h5r_buffer hb = {0}; hb.size = size; hb.index = index; hb.dev = &device; hb.dirty_lo = UINT32_MAX;
    hb.shadow = malloc(size); assert(hb.shadow); memset(hb.shadow, 0x11, size);
    hb.backend = vk_buffer_create(&device, &hb); assert(hb.backend);
    vk_buffer_write(&device, &hb, 0, size, hb.shadow, H5R_WRITE_PLAIN); return hb;
}
static void finish(void) { flush_wait(); deferred_run(0); }
static void release(h5r_buffer *hb) {
    vk_buffer_destroy(&device, hb); assert(!hb->backend); free(hb->shadow); free(hb->dirty_pages);
}
static void upload(h5r_buffer *hb, uint32_t offset, uint32_t size, uint8_t byte, int mode) {
    memset(hb->shadow + offset, byte, size);
    vk_buffer_write(&device, hb, offset, size, hb->shadow + offset, mode);
}
static void submit_only(void) {
    slot_submit(0, 0); V.cur = (V.cur + 1u) % FRAMES;
    if (V.slots[V.cur].submitted) slot_wait((int)V.cur);
    slot_begin();
}
static void test_generation(unsigned index) {
    h5r_buffer hb = make_buffer(4096, index); vk_buf *b = hb.backend;
    unsigned original = b->v[b->cur].buf;
    record(&hb, 0, 4); submit_only();
    /* New draw hides the older pending use in maxLastUse before the first write. */
    record(&hb, 0, 4); assert(b->v[b->cur].used == V.serial);
    unsigned before = full_copies, before_submits = submits;
    /* In flight, NOOVERWRITE stays on this allocation. The live read is bytes 0..4. */
    upload(&hb, 16, 4, 0x22, H5R_WRITE_NOOVERWRITE);
    assert(b->count == 1 && b->v[b->cur].buf == original && full_copies == before);
    assert(allocations[original].bytes[0] == 0x11 && allocations[original].bytes[16] == 0x22);
    record(&hb, 16, 4);
    unsigned fresh_binds = vb_binds + ib_binds;
    for (unsigned i = 1; i <= 500; ++i) {
        upload(&hb, 16u + 4u * i, 4, (uint8_t)i, H5R_WRITE_NOOVERWRITE); record(&hb, 16u + 4u * i, 4);
        assert(b->v[b->cur].buf == original && b->count == 1);
    }
    assert(full_copies == before && submits == before_submits && vb_binds + ib_binds == fresh_binds);
    /* A mid-frame submit does not give NOOVERWRITE a new version. */
    slot_wait((int)((V.cur + 1u) % FRAMES)); submit_only();
    record(&hb, 0, 4); upload(&hb, 8, 4, 0x33, H5R_WRITE_NOOVERWRITE);
    assert(b->v[b->cur].buf == original && b->count == 1 && full_copies == before);
    /* PLAIN in flight still renames and copies the guest shadow. */
    unsigned plain_before = full_copies;
    upload(&hb, 4, 4, 0x44, H5R_WRITE_PLAIN);
    assert(b->count == 2 && b->v[b->cur].buf != original && full_copies == plain_before + 1);
    assert(b->v[b->cur].mem.map[16] == 0x22 && b->v[b->cur].mem.map[8] == 0x33);
    assert(allocations[original].bytes[4] == 0x11);
    record(&hb, 4, 4); guard();
    unsigned deferred_before = (unsigned)V.deferred_count;
    release(&hb); assert((unsigned)V.deferred_count == deferred_before + 2);
    deferred_run(0); assert(allocations[original].alive);
    finish(); assert(!allocations[original].alive);
    V.copies = NULL;
}
static void test_modes_and_reuse(void) {
    h5r_buffer hb = make_buffer(64, 0); vk_buf *b = hb.backend;
    unsigned handle = b->v[b->cur].buf, before = full_copies;
    upload(&hb, 3, 5, 0x42, H5R_WRITE_NOOVERWRITE);
    assert(b->count == 1 && b->v[b->cur].buf == handle && full_copies == before);
    record(&hb, 3, 5); upload(&hb, 3, 5, 0x43, H5R_WRITE_PLAIN);
    assert(b->count == 2 && b->v[b->cur].buf != handle); record(&hb, 3, 5);
    /* PLAIN continues to prefer the full canonical shadow over a separate data argument. */
    uint8_t unrelated = 0x77; hb.shadow[20] = 0x55;
    vk_buffer_write(&device, &hb, 20, 1, &unrelated, H5R_WRITE_PLAIN);
    assert(b->v[b->cur].mem.map[20] == 0x55); record(&hb, 20, 1);
    unsigned previous = b->v[b->cur].buf;
    vk_buffer_write(&device, &hb, 0, 0, NULL, H5R_WRITE_DISCARD);
    assert(b->v[b->cur].buf != previous && b->v[b->cur].write_serial == V.serial);
    upload(&hb, 7, 3, 0x66, H5R_WRITE_NOOVERWRITE); record(&hb, 7, 3);
    finish();
    /* Once retired, in-place writes establish a new safe interval. */
    previous = b->v[b->cur].buf; upload(&hb, 2, 1, 0x88, H5R_WRITE_PLAIN);
    assert(b->v[b->cur].buf == previous && b->v[b->cur].write_serial == V.serial);
    record(&hb, 2, 1); upload(&hb, 40, 1, 0x99, H5R_WRITE_NOOVERWRITE);
    assert(b->v[b->cur].buf == previous);
    /* Bounds: NULL, empty and out-of-range do not dereference the input; large size clamps. */
    vk_buffer_write(&device, &hb, 999, 4, NULL, H5R_WRITE_NOOVERWRITE);
    vk_buffer_write(&device, &hb, 64, 4, &unrelated, H5R_WRITE_NOOVERWRITE);
    vk_buffer_write(&device, &hb, 63, UINT32_MAX, &unrelated, H5R_WRITE_NOOVERWRITE);
    assert(b->v[b->cur].mem.map[63] == 0x77);
    finish(); V.serial += H5R_VERSION_IDLE_FRAMES;
    buffers_trim(); assert(b->count == 1 && !V.copies);
    release(&hb); finish();
    h5r_buffer absent = {0}; vk_buffer_write(&device, &absent, 0, 1, NULL, H5R_WRITE_NOOVERWRITE);
    vk_buffer_destroy(&device, &absent);
}
static void test_failure(int memory, int mode) {
    h5r_buffer hb = make_buffer(64, 0); vk_buf *b = hb.backend;
    record(&hb, 0, 4); submit_only(); record(&hb, 0, 4);
    if (memory) fail_memory = 1; else fail_create = 1;
    unsigned s = submits, w = waits, resets = begins;
    hb.shadow[0] = 0x51; hb.dirty_lo = 0; hb.dirty_hi = 1;
    hb.overwrite_pending = mode == H5R_WRITE_PLAIN; hb.discard_pending = mode == H5R_WRITE_DISCARD;
    if (mode == H5R_WRITE_NOOVERWRITE) { hb.dirty_lo = 8; hb.dirty_hi = 9; hb.shadow[8] = 0x51; }
    buffer_flush_all(&hb);
    assert(hb.dirty_lo == UINT32_MAX && !hb.dirty_hi && !hb.discard_pending && !hb.overwrite_pending);
    if (mode == H5R_WRITE_NOOVERWRITE) {
        assert(b->count == 1 && b->v[b->cur].mem.map[8] == 0x51 && b->v[b->cur].mem.map[0] == 0x11);
        assert(submits == s && waits == w && begins == resets);
    } else {
        assert(b->count == 1 && b->v[b->cur].mem.map[0] == 0x51);
        assert(submits == s + 1 && waits == w + 1 && begins == resets + 1);
        assert(!V.cur_ib && !V.cur_vb[0] && !V.dyn_valid);
        assert(b->v[b->cur].write_serial == V.serial && b->v[b->cur].used <= V.completed);
    }
    fail_create = fail_memory = 0; release(&hb); finish();
}
static void test_retired_reuse(void) {
    h5r_buffer hb = make_buffer(64, 0); vk_buf *b = hb.backend;
    unsigned old = b->v[b->cur].buf; record(&hb, 0, 4); submit_only();
    upload(&hb, 8, 4, 0x23, H5R_WRITE_NOOVERWRITE); record(&hb, 8, 4);
    assert(b->v[b->cur].buf == old && b->count == 1);
    slot_wait((int)((V.cur + 1u) % FRAMES));
    unsigned allocations_before = next_handle, copies_before = full_copies;
    upload(&hb, 0, 4, 0x24, H5R_WRITE_PLAIN);
    assert(next_handle == allocations_before + 1 && b->v[b->cur].buf != old);
    assert(b->v[b->cur].write_serial == V.serial && full_copies == copies_before + 1);
    unsigned renamed = b->v[b->cur].buf;
    record(&hb, 0, 4); upload(&hb, 5, 1, 0x25, H5R_WRITE_NOOVERWRITE);
    assert(b->v[b->cur].buf == renamed && full_copies == copies_before + 1); guard();
    /* Resetting command bindings alone never certifies pending allocations as safe. */
    reset_bound_state(); record(&hb, 0, 4); upload(&hb, 7, 1, 0x26, H5R_WRITE_NOOVERWRITE);
    assert(b->v[b->cur].buf == renamed); release(&hb); finish();
}
static void test_shadow_then_range(void) {
    h5r_buffer hb = make_buffer(64, 1); vk_buf *b = hb.backend;
    record(&hb, 0, 4); submit_only();
    unsigned original = b->v[b->cur].buf; hb.shadow[20] = 0x55;
    uint8_t range = 0x66;
    vk_buffer_write(&device, &hb, 5, 1, &range, H5R_WRITE_NOOVERWRITE);
    assert(b->v[b->cur].buf == original && b->count == 1 && b->v[b->cur].mem.map[5] == 0x66);
    assert(b->v[b->cur].mem.map[20] == 0x11 && hb.shadow[5] == 0x11 && hb.shadow[20] == 0x55);
    record(&hb, 5, 1);
    release(&hb); finish();
}
static void test_readback_and_create_failure(void) {
    h5r_buffer hb = {0}; hb.size = 64;
    fail_create = 1; assert(!vk_buffer_create(&device, &hb)); fail_create = 0;
    fail_memory = 1; assert(!vk_buffer_create(&device, &hb)); fail_memory = 0;
    hb = make_buffer(64, 0); record(&hb, 0, 4);
    uint8_t out[24]; memset(out, 0xEE, sizeof out);
    vk_tex tex = { .image = 7, .levels = 1 }; h5r_image img = { &tex };
    const uint32_t rect[] = {0, 0, 2, 2}; unsigned s = submits, w = waits;
    uint32_t serial = V.serial;
    assert(vk_image_read(&device, &img, 0, 0, rect, out, 12));
    assert(tex.used == serial && V.completed >= serial && submits == s + 1 && waits == w + 1);
    for (unsigned i = 0; i < sizeof out; ++i) assert(out[i] == ((i % 12) < 8 ? 0xAB : 0xEE));
    assert(!V.cur_vb[0] && !V.cur_ib && !pending_image_buffer);
    release(&hb); finish();
    vkDestroyBuffer(V.dev, V.rb_buf, NULL); mem_free_now(&V.rb_mem); V.rb_buf = 0;
}
static void test_all_pending(void) {
    h5r_buffer hb = make_buffer(64, 1); vk_buf *b = hb.backend;
    for (unsigned i = 0; i < 16; ++i) {
        upload(&hb, 0, 1, (uint8_t)i, H5R_WRITE_DISCARD); record(&hb, 0, 1);
    }
    assert(b->count == 16); unsigned s = submits, w = waits;
    upload(&hb, 0, 1, 0xFA, H5R_WRITE_DISCARD);
    assert(b->count == 16 && submits == s + 1 && waits == w + 1);
    assert(b->v[b->cur].mem.map[0] == 0xFA); record(&hb, 0, 1); guard();
    release(&hb); finish();
}
static void test_pages(void) {
    h5r_buffer hb = make_buffer(4 * BUFFER_PAGE_SIZE + 17, 0); vk_buf *b = hb.backend;
    record(&hb, 0, 16); submit_only(); record(&hb, 0, 16);
    hb.page_count = 5; hb.dirty_pages = calloc(2, sizeof(uint64_t)); assert(hb.dirty_pages);
    buffer_dirty_pages(&hb, 4096, 3*4096); buffer_dirty_pages(&hb, 4*4096, hb.size); hb.dirty_page_count = 3;
    memset(hb.shadow + BUFFER_PAGE_SIZE + 3, 0x72, BUFFER_PAGE_SIZE + 9);
    hb.shadow[4 * BUFFER_PAGE_SIZE + 16] = 0x73;
    unsigned before = full_copies; uint64_t bytes = device.upload_bytes;
    h5r_buffer_flush(&hb, BUFFER_PAGE_SIZE + 3, hb.size);
    assert(full_copies == before && !hb.dirty_page_count && hb.dirty_lo == UINT32_MAX);
    assert(device.upload_bytes - bytes == 2 * BUFFER_PAGE_SIZE + 17);
    assert(!memcmp(b->v[b->cur].mem.map, hb.shadow, hb.size));
    assert(b->v[b->cur].mem.map[3 * BUFFER_PAGE_SIZE + 50] == 0x11);
    record(&hb, BUFFER_PAGE_SIZE + 3, 8);
    /* Paged DISCARD's NULL upload still establishes ownership before the pages. */
    hb.discard_pending = 1; buffer_dirty_pages(&hb, 0, 1); hb.dirty_page_count = 1; hb.shadow[10] = 0x74;
    before = (unsigned)b->cur; h5r_buffer_flush(&hb, 1, 11);
    assert((unsigned)b->cur != before && !hb.discard_pending && b->v[b->cur].mem.map[10] == 0x74);
    release(&hb); finish();
}
static void test_loss(void) {
    h5r_buffer hb = make_buffer(64, 0); vk_buf *b = hb.backend;
    record(&hb, 0, 4); submit_only(); record(&hb, 0, 4);
    fail_create = lose_submit = 1;
    if (!setjmp(loss)) {
        upload(&hb, 0, 1, 0xFE, H5R_WRITE_PLAIN); assert(0);
    }
    assert(failures == 1 && b->v[b->cur].mem.map[0] == 0x11); guard();
    lose_submit = fail_create = 0; failed_submit_serial = 0;
    /* The real renderer exits on loss; the harness drains just to verify cleanup. */
    finish(); release(&hb); finish();
}
static void test_failed_submit(int fallback, int memory, int mode, VkResult error) {
    h5r_buffer hb = make_buffer(64, 0); vk_buf *b = hb.backend;
    record(&hb, 0, 4);
    if (fallback) { submit_only(); record(&hb, 0, 4); }
    hb.shadow[0] = 0xFE; hb.dirty_lo = 0; hb.dirty_hi = 1;
    hb.overwrite_pending = mode == H5R_WRITE_PLAIN; hb.discard_pending = mode == H5R_WRITE_DISCARD;
    if (fallback && mode == H5R_WRITE_NOOVERWRITE) {
        hb.dirty_lo = 8; hb.dirty_hi = 9; hb.shadow[8] = 0xFE;
        unsigned s = submits;
        buffer_flush_all(&hb);
        assert(submits == s && b->count == 1 && b->v[b->cur].mem.map[8] == 0xFE && b->v[b->cur].mem.map[0] == 0x11);
        assert(hb.dirty_lo == UINT32_MAX && !hb.dirty_hi);
        fail_memory = fail_create = 0; finish(); release(&hb); finish();
        return;
    }
    if (fallback) { fail_memory = memory; fail_create = !memory; }
    unsigned s = submits, w = waits, resets = begins, f = failures, bad_waits = failed_wait_attempts, copied = copies;
    uint32_t serial = V.serial, completed = V.completed, scene_completed = V.scene_completed;
    vk_slot slot_before = V.slots[V.cur];
    submit_error = error;
    int outcome = setjmp(loss);
    if (!outcome) {
        if (fallback) buffer_flush_all(&hb);
        else { slot_submit(0, 0); slot_wait((int)V.cur); }
        assert(0);
    }
#ifdef UNSAFE_SUBMIT
    assert(outcome == 2 && failures == f && failed_wait_attempts == bad_waits + 1);
    assert(waits == w + 1 && V.serial == serial + 1 && V.slots[V.cur].submitted);
    /* Restore only the harness model after observing the prohibited fence wait. */
    V.serial = serial; V.slots[V.cur] = slot_before;
#else
    assert(outcome == 1 && failures == f + 1 && failed_wait_attempts == bad_waits && waits == w);
    assert(V.serial == serial && !memcmp(&V.slots[V.cur], &slot_before, sizeof slot_before));
#endif
    assert(submits == s + 1 && begins == resets && copies == copied);
    assert(V.completed == completed && V.scene_completed == scene_completed);
    assert(b->v[b->cur].mem.map[0] == 0x11 && hb.shadow[0] == 0xFE && b->count == 1);
    /* The flush takes its pending state before the upload (production exits after the failure). */
    if (fallback) assert(hb.dirty_lo == UINT32_MAX && !hb.dirty_hi && !hb.overwrite_pending && !hb.discard_pending);
    else assert(hb.dirty_lo == 0 && hb.dirty_hi == 1 && hb.overwrite_pending == (mode == H5R_WRITE_PLAIN) &&
                hb.discard_pending == (mode == H5R_WRITE_DISCARD));
    guard();
    ++submit_fault_cases;
    submit_error = VK_SUCCESS; fail_memory = fail_create = 0; failed_submit_serial = 0;
    /* Production exits on failure; a successful fake drain is cleanup only. */
    finish(); release(&hb); finish();
}
static void test_submit_faults(void) {
    const VkResult errors[] = {VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY};
    for (unsigned i = 0; i < sizeof errors / sizeof errors[0]; ++i) {
        test_failed_submit(0, 0, H5R_WRITE_NOOVERWRITE, errors[i]);
        for (int memory = 0; memory < 2; ++memory) for (int mode = 0; mode < 3; ++mode)
            test_failed_submit(1, memory, mode, errors[i]);
    }
#ifdef UNSAFE_SUBMIT
    printf("PASS negative control: %u failed submits reached an unsignaled fence wait (plain and allocation fallbacks)\n", submit_fault_cases);
#else
    printf("PASS %u submit failures: clean exit before serial publication/wait, unchanged dirty data and mappings\n", submit_fault_cases);
#endif
}
int main(void) {
    const backend be = { vk_buffer_write }; device.be = &be;
    V.serial = 1; V.deferred = deferred;
#ifdef UNSAFE_NOOVERWRITE
    test_generation(0);
    return 0;
#else
#ifndef SUBMIT_FAULTS_ONLY
    test_generation(0);
    read_count = 0; test_generation(1); read_count = 0;
    test_modes_and_reuse();
    for (int memory = 0; memory < 2; ++memory) for (int mode = 0; mode < 3; ++mode) test_failure(memory, mode);
    test_retired_reuse(); test_shadow_then_range(); test_all_pending(); test_pages(); test_readback_and_create_failure(); test_loss();
#endif
    test_submit_faults();
    assert(!blocking && !h5r_mem.buffers && !h5r_mem.versions && !h5r_mem.version_bytes && !V.deferred_count);
    for (unsigned i = 1; i <= next_handle; ++i) assert(!allocations[i].alive && !allocations[i].mapped);
#ifdef SUBMIT_FAULTS_ONLY
    puts("PASS failed-submit negative-control model cleanup");
#else
    printf("PASS Vulkan generations, 500 appends each for VB/IB, reuse, pages, modes, OOM, cap16, Release, reset, readback and device loss; copies=%u bytes=%llu full=%u submits=%u waits=%u\n",
        copies, (unsigned long long)copied_bytes, full_copies, submits, waits);
#endif
    return 0;
#endif
}
