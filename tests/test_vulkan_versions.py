"""Run production Vulkan buffer lifetime/upload functions against deferred GPU reads."""
import re
import unittest

from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe


class VulkanVersionTests(unittest.TestCase):
    def test_deferred_reads_generations_and_failure_fallback(self):
        vk = (ROOT / "android/render/h5r_vulkan.c").read_text(encoding="utf-8")
        objects = (ROOT / "android/render/h5r_objects.c").read_text(encoding="utf-8")
        structs = "\n".join(re.search(r"typedef struct " + name + r" \{.*?\} " + name + ";", vk, re.S)[0]
                            for name in ("vk_mem", "vk_buf_version", "vk_buf"))
        frames = "\n".join(function(vk, sig) for sig in (
            "static void device_lost(", "static void check(", "static void queue_submit(", "static void deferred_run(",
            "static void reset_bound_state(", "static void slot_submit(",
            "static void flush_wait(", "static void wait_serial("))
        # Measurement does not change submission/fence or memory-version semantics.
        frames = ('static void geometry_split(void) {}\n'
                  'static uint64_t geometry_submit_begin(void) { return 0; }\n'
                  'static void geometry_submit_end(uint64_t start) { (void)start; }\n') + frames
        buffers = vk[vk.index("static int buf_version_new("):vk.index("/* ======================================================== render passes")]
        from h5r_dirty_helpers import BUILTINS
        uploads = BUILTINS + "\n".join(function(objects, sig) for sig in (
            "static uint32_t buffer_page_words(", "static uint64_t buffer_page_mask(",
            "static void buffer_dirty_pages(", "static uint32_t buffer_next_page(",
            "static uint32_t buffer_consume_run(", "static void buffer_flush_all(", "void h5r_buffer_flush("))
        readback = function(vk, "static int vk_image_read(")
        draw = function(vk, "static void vk_draw(")
        bindings = draw[draw.index("    for (uint32_t b = 0; b < 17; ++b) {"):draw.index("    /* ---- dynamic state */")]
        stamp = re.search(r"            vb->v\[vb->cur\].used = V.serial;.*?vb_offsets\[e->stream\] = st->stream_offset\[e->stream\];", draw, re.S)[0]
        index_stamp = re.search(r"            b->v\[b->cur\].used = V.serial;.*?ib_type = hb->format == 102 \? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;", draw, re.S)[0]
        harness = (ROOT / "tests/fixtures/vulkan_versions_probe.c").read_text(encoding="utf-8")
        # Placement eligibility is exercised independently with real requirements/properties.
        buffers = ('typedef uint32_t VkMemoryPropertyFlags;\n'
                   'static unsigned dynamic_memory_flags(unsigned bits, int host) {\n'
                   '    (void)bits; return VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT\n'
                   '        | (host ? 0 : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);\n}\n') + buffers
        headers = {"types.h": structs, "frames.h": frames, "buffers.h": buffers,
                   "uploads.h": uploads, "bindings.h": bindings, "stamp.h": stamp,
                   "index_stamp.h": index_stamp, "readback.h": readback}
        flags = ("/wd4100", "/wd4189", "/wd4505")
        compile_probe("vulkan_versions", harness, headers, extra_flags=flags)
        self.assertIn("mode == H5R_WRITE_PLAIN && c->used > V.completed", buffers)
        self.assertNotIn("H5R_WRITE_NOOVERWRITE && c->write_serial", buffers)
        checked = function(vk, "static void queue_submit(")
        # All submissions (including both Present batches) must use the checked helper.
        self.assertEqual(vk.count("vkQueueSubmit("), 1)
        self.assertEqual(vk.count("queue_submit(&"), 3)
        unchecked = '''static void queue_submit(const VkSubmitInfo *info, VkFence fence) {
    check(vkQueueSubmit(V.queue, 1, info, fence), "vkQueueSubmit");
}'''
        self.assertEqual(frames.count(checked), 1)
        headers["frames.h"] = frames.replace(checked, unchecked, 1)
        compile_probe("vulkan_versions_failed_submit", harness, headers,
                      extra_flags=flags + ("/DUNSAFE_SUBMIT", "/DSUBMIT_FAULTS_ONLY"))


if __name__ == "__main__":
    unittest.main()
