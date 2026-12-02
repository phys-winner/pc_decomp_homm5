"""Compile the Vulkan EVENT answer and NOOVERWRITE write from h5r_vulkan.c.

A delayed scene fence is the GPU. The guest issues an event after a draw, polls
while only the previous serial is done, then on a true completion overwrites the
region with NOOVERWRITE. The old scene_completed+1 answer is compiled beside the
live function and must corrupt that pending read.
"""
import unittest

from test_static_tls import ROOT, compile_probe


class VulkanEventTests(unittest.TestCase):
    def test_event_stays_pending_until_its_scene_fence(self):
        vk = (ROOT / "android/render/h5r_vulkan.c").read_text(encoding="utf-8")
        objects = (ROOT / "android/render/h5r_objects.c").read_text(encoding="utf-8")
        gles = (ROOT / "android/render/h5r_gles.c").read_text(encoding="utf-8")
        self.assertIn("if (q->polls++ < 8) return S_FALSE_D3D;", objects)
        self.assertIn("glClientWaitSync(q->fence, 0, 0)", gles)
        self.assertNotIn("scene_completed + 1", vk)
        start = vk.index("static int vk_query_result(")
        end = vk.index("static void vk_query_destroy(", start)
        live = vk[start:end]
        early = live.replace("vk_query_result", "vk_query_result_early", 1)
        needle = "if (q->serial > V.scene_completed) poll_completed();\n        if (q->serial > V.scene_completed) return 0;"
        bug = "if (q->serial > V.scene_completed + 1u) poll_completed();\n        if (q->serial > V.scene_completed + 1u) return 0;"
        self.assertEqual(early.count(needle), 1)
        early = early.replace(needle, bug, 1)
        write = vk[vk.index("static void vk_buffer_write("):vk.index("static void vk_buffer_destroy(")]
        # Keep the original +1 corruption regression executable: safe physical
        # versioning now masks that corruption, but cannot make an early EVENT truthful.
        unsafe_write = write.replace("vk_buffer_write", "vk_buffer_write_unsafe", 1).replace(
            "(mode == H5R_WRITE_NOOVERWRITE && c->write_serial != V.serial)", "0", 1)
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define LOGVK(...) ((void)0)
#define GPTR(p) (p)
#define VK_NULL_HANDLE ((void *)0)
#define VK_SUCCESS 0
#define VK_NOT_READY 2
typedef int VkResult;
enum { H5R_WRITE_PLAIN = 0, H5R_WRITE_DISCARD = 1, H5R_WRITE_NOOVERWRITE = 2 };
typedef struct { uint32_t frame; struct { uint32_t viewport[4]; } st; } h5r_device;
typedef struct { uint32_t type, serial, index, active, split; } vk_query;
typedef struct { void *backend; } h5r_query;
typedef struct { uint8_t *map; } vk_mem;
typedef struct { uint32_t used, write_serial; vk_mem mem; } vk_buf_version;
typedef struct { uint32_t size; int cur; vk_buf_version v[2]; } vk_buf;
typedef struct { void *backend; uint32_t size; void *shadow; } h5r_buffer;
static struct { uint32_t serial, completed, scene_completed; int dev; int qpool; } V;
static uint32_t fence_done_through;
static int submits, occ_result, occ_count;
static void void_blocking_begin(void) {}
static void void_blocking_end(void) {}
static void poll_completed(void) {
    if (fence_done_through > V.scene_completed) V.scene_completed = fence_done_through;
    if (fence_done_through > V.completed) V.completed = fence_done_through;
}
static void pass_end(void) {}
static void slot_next(void) {}
static void slot_submit(void *wait, void *signal) {
    (void)wait; (void)signal;
    ++submits;
    ++V.serial;
}
static int buf_free_version(vk_buf *b) {
    assert(b->cur == 0 && b->v[0].used > V.completed);
    b->v[1].write_serial = V.serial;
    return 1;
}
static int vkGetQueryPoolResults(int dev, int pool, uint32_t index, uint32_t n,
    size_t bytes, void *data, size_t stride, int flags) {
    (void)dev; (void)pool; (void)index; (void)n; (void)bytes; (void)stride; (void)flags;
    if (occ_result != VK_SUCCESS) return occ_result;
    *(uint32_t *)data = (uint32_t)occ_count;
    return VK_SUCCESS;
}
#include "live.h"
static uint8_t backing[32], gpu[32];
static uint32_t read_serial, read_off, read_len;
static int read_live;
static void gpu_read(uint32_t serial, uint32_t off, uint32_t len) {
    memcpy(gpu + off, backing + off, len);
    read_serial = serial; read_off = off; read_len = len; read_live = 1;
}
static void retire(void) {
    if (read_live && read_serial <= V.scene_completed) read_live = 0;
}
static int pending_corrupt(void) {
    return read_live && memcmp(backing + read_off, gpu + read_off, read_len) != 0;
}
static int guest_recycle(int (*result)(h5r_device *, h5r_query *, uint32_t *), h5r_device *d, h5r_query *q, vk_buf *b, int unsafe) {
    uint32_t value = 0;
    int ready = result(d, q, &value);
    if (!ready) return 0;
    assert(value == 1);
    retire();
    uint8_t neu[4] = {0x22, 0x22, 0x22, 0x22};
    h5r_buffer hb = { b, 32, backing };
    (unsafe ? vk_buffer_write_unsafe : vk_buffer_write)(d, &hb, 0, 4, neu, H5R_WRITE_NOOVERWRITE);
    return pending_corrupt();
}
int main(void) {
    h5r_device d = { .frame = 3, .st.viewport = {0, 0, 8, 4} };
    vk_query q = { .type = 8 };
    h5r_query hq = { &q };
    uint32_t value = 0;
    assert(vk_query_result(&d, &hq, &value) == 1 && value == 1); /* serial 0: not issued */
    memset(backing, 0x11, sizeof backing);
    vk_buf b = { .size = 32, .v = {{ .mem.map = backing }} };
    V.serial = 4; V.completed = 2; V.scene_completed = 2; fence_done_through = 2;
    b.v[0].used = 4;
    gpu_read(4, 0, 4);
    q.serial = 4; /* issued after the draw, still the open frame */
    assert(vk_query_result(&d, &hq, &value) == 0 && submits == 1 && V.serial == 5);
    for (int i = 0; i < 3; ++i) assert(vk_query_result(&d, &hq, &value) == 0);
    assert(!pending_corrupt() && read_live);
    assert(!guest_recycle(vk_query_result, &d, &hq, &b, 0));
    assert(backing[0] == 0x11 && b.v[0].used == 4);
    fence_done_through = 4;
    assert(!guest_recycle(vk_query_result, &d, &hq, &b, 0));
    assert(!read_live && backing[0] == 0x22 && submits == 1);
    /* The +1 answer reports ready while serial 4 is still being read. */
    V.serial = 5; V.completed = V.scene_completed = 3; fence_done_through = 3;
    memset(backing, 0x11, 4); b.v[0].used = 4; q.serial = 4;
    gpu_read(4, 0, 4);
    assert(guest_recycle(vk_query_result_early, &d, &hq, &b, 1) == 1);
    assert(read_live && V.scene_completed == 3);
    /* Occlusion still waits for its own serial and the pool result. */
    vk_query occ = { .type = 9, .serial = 7, .index = 3 };
    h5r_query ho = { &occ };
    V.serial = 8; V.scene_completed = 6; fence_done_through = 6; occ_result = VK_NOT_READY;
    assert(vk_query_result(&d, &ho, &value) == 0);
    V.scene_completed = 7; occ_result = VK_SUCCESS; occ_count = 9;
    assert(vk_query_result(&d, &ho, &value) == 1 && value == 9);
    /* PLAIN and an older-generation NOOVERWRITE both preserve in-flight bytes. */
    memset(backing, 0x11, sizeof backing);
    b.v[0].used = 9; V.serial = 10; V.completed = 8; b.cur = 0;
    uint8_t other[32]; memset(other, 0x33, sizeof other);
    b.v[1].mem.map = other; b.v[1].used = 0;
    uint8_t byte = 0x44;
    h5r_buffer hb = { &b, 32, backing };
    vk_buffer_write(&d, &hb, 0, 1, &byte, H5R_WRITE_PLAIN);
    assert(b.cur == 1 && other[0] == 0x11);
    b.cur = 0; b.v[0].used = 9;
    vk_buffer_write(&d, &hb, 1, 1, &byte, H5R_WRITE_NOOVERWRITE);
    assert(b.cur == 1 && backing[1] == 0x11 && other[1] == 0x44);
    puts("PASS vulkan event waits for its scene serial; +1 corrupts the pending read");
    return 0;
}
'''
        compile_probe("vulkan_event", harness, {"live.h": live + "\n" + early + "\n" + write + "\n" + unsafe_write},
                      extra_flags=("/wd4100", "/wd4189"))


if __name__ == "__main__":
    unittest.main()
