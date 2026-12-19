"""Execute the Mali pool policy, sparse gather and Vulkan descriptor writes."""
import re
import unittest

from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe


class NativeVulkanTests(unittest.TestCase):
    def test_resident_pool_policy_is_limited_to_verified_system_devices(self):
        vk = (ROOT / "android/render/h5r_vulkan.c").read_text(encoding="utf-8")
        policy = re.search(r'    V.prefer_pool_indices = .*?;', vk, re.S)[0]
        adreno_735 = function(vk, "static int adreno_735(")
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#define H5R_VK_DRIVER_SYSTEM 0
static int driver;
static int h5r_vk_driver_kind(void) { return driver; }
static struct { struct { uint32_t vendorID; const char *deviceName; } props; int prefer_pool_indices; } V;
/* ADRENO_735 */
static int policy(uint32_t vendor, const char *name, int kind) {
    V.props.vendorID = vendor; V.props.deviceName = name; driver = kind;
    int gpu735 = adreno_735(V.props.vendorID, V.props.deviceName);
    /* POLICY */
    return V.prefer_pool_indices;
}
int main(void) {
    assert(policy(0x13B5, "Mali-G715", 0));
    assert(!policy(0x13B5, "Mali-G715", 1));
    assert(!policy(0x13B5, "Mali-G76", 0));
    assert(!policy(0x13B5, "Mali-G615", 0));
    assert(!policy(0x5143, "Mali-G715", 0));
    assert(!policy(0x13B5, "Mali-G715 other", 0));
    assert(policy(0x1010, "PowerVR D-Series DXT-48-1536 MC1", 0));
    assert(!policy(0x1010, "PowerVR D-Series DXT-48-1536 MC1", 1));
    assert(policy(0x5143, "Adreno (TM) 650", 0));
    assert(policy(0x5143, "Adreno (TM) 618", 0));
    assert(!policy(0x5143, "Adreno (TM) 650", 1));
    /* Adreno 735 streams pool indices on every driver (system or Turnip). */
    assert(policy(0x5143, "Adreno (TM) 735", 0));
    assert(policy(0x5143, "Adreno (TM) 735", 1));
    assert(policy(0x5143, "Turnip Adreno (TM) 735", 1));
    assert(!policy(0x5143, "Adreno (TM) 740", 0));
    assert(!policy(0x13B5, "Adreno (TM) 735", 0));
    return 0;
}
'''.replace("/* POLICY */", policy).replace("/* ADRENO_735 */", adreno_735)
        compile_probe("native_vulkan_pool_policy", harness, {})

    def test_mali_g76_uses_the_existing_compact_geometry_path(self):
        vk = (ROOT / "android/render/h5r_vulkan.c").read_text(encoding="utf-8")
        policy = re.search(r'    if \(V\.props\.vendorID.*?h5r_pool_mode = 0;', vk, re.S)[0]
        draw = (ROOT / "android/render/h5r_draw.c").read_text(encoding="utf-8")
        helpers = draw[draw.index("enum { STREAM_DENSE_BYTES"):draw.index("/* A draw from the user-geometry pool")]
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#define H5R_STREAM_SLACK 32u
#define H5R_STREAM_CHUNK (4u << 20)
typedef struct { uint32_t size; } h5r_buffer;
#define H5R_LOG(...) ((void)0)
static struct { struct { uint32_t vendorID; const char *deviceName; } props; } V;
static int h5r_pool_mode;
static int policy(uint32_t vendor, const char *name) {
    V.props.vendorID = vendor; V.props.deviceName = name; h5r_pool_mode = 1;
    /* POLICY */
    return h5r_pool_mode;
}
#include "gather.h"
int main(void) {
    assert(!policy(0x13B5, "Mali-G76"));
    assert(!policy(0x13B5, "Mali-G76 MC4"));
    assert(!policy(0x13B5, "Mali-G76 MP10"));
    assert(policy(0x13B5, "Mali-G615") == 1);
    assert(policy(0x13B5, "Mali-G760") == 1);
    assert(policy(0x5143, "Adreno (TM) 650") == 1);
    assert(policy(0x5143, "Mali-G76") == 1);
    uint32_t sparse[] = {250000, 3, 17, 250000, 17, 3};
    uint32_t unique; int index32;
    stream_indices = malloc(STREAM_MAX_INDICES * 4u); assert(stream_indices);
    assert(stream_sparse((const uint8_t *)sparse, 4, 6, 3, 249998, &unique, &index32));
    assert(unique == 3 && !index32);
    const uint16_t expected[] = {0, 1, 2, 0, 2, 1};
    assert(!memcmp(stream_indices, expected, sizeof expected));
    for (unsigned i = 0; i < 6; ++i)
        assert(stream_order[((uint16_t *)stream_indices)[i]] + 3u == sparse[i]);
    uint16_t small[] = {9, 2, 9};
    assert(stream_sparse((const uint8_t *)small, 2, 3, 2, 8, &unique, &index32));
    assert(unique == 2 && !index32 && stream_order[0] == 7 && stream_order[1] == 0);
    uint32_t *wide = malloc(65537u * 4u); assert(wide);
    for (unsigned i = 0; i < 65537; ++i) wide[i] = i;
    assert(stream_sparse((const uint8_t *)wide, 4, 65537, 0, 65537, &unique, &index32));
    assert(unique == 65537 && index32);
    assert(!memcmp(stream_indices, wide, 65537u * 4u));
    assert(!stream_sparse((const uint8_t *)wide, 4, STREAM_MAX_INDICES + 1, 0, 1, &unique, &index32));
    const uint32_t far[] = {1u << 30, 0, 1u << 22, 1u << 30, 1u << 22, 0};
    for (int i = 0; i < 20000; ++i) {
        assert(stream_sparse((const uint8_t *)far, 4, 6, 0, (1u << 30) + 1u, &unique, &index32));
        assert(unique == 3 && !index32 && !memcmp(stream_indices, expected, sizeof expected));
        for (unsigned k = 0; k < 6; ++k)
            assert(stream_order[((uint16_t *)stream_indices)[k]] == far[k]);
    }
    free(wide); free(stream_indices); free(stream_map); free(stream_order);
    puts("PASS Mali policy and exact sparse index compaction, 16/32-bit indices and limits");
    return 0;
}
'''.replace("/* POLICY */", policy)
        compile_probe("native_vulkan_gather", harness, {"gather.h": helpers}, extra_flags=("/wd4100", "/wd4189", "/wd4505"))

    def test_sparse_draw_keeps_source_vertices_and_primitive_order(self):
        draw = (ROOT / "android/render/h5r_draw.c").read_text(encoding="utf-8")
        helpers = draw[draw.index("enum { STREAM_DENSE_BYTES"):draw.index("void h5r_draw_primitive(")]
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#define H5R_STREAM_SLACK 64u
#define H5R_STREAM_CHUNK (2u << 20)
#define D3DUSAGE_DYNAMIC 0x200u
#define H5R_LOG(...) ((void)0)
#define GPTR(ptr) (ptr)
typedef struct { uint32_t size, usage, format, locks; int span_tracked; const void *shadow; } h5r_buffer;
typedef struct { int count; struct { uint32_t stream, offset, type; } el[2]; } h5r_decl;
typedef struct {
    const int *be;
    struct { h5r_decl *decl; h5r_buffer *streams[16], *indices;
        uint32_t stream_stride[16], stream_offset[16], stream_freq[16]; } st;
} h5r_device;
typedef struct {
    int indexed; uint32_t start, count, min_index, num_vertices, pool_index_span; int32_t base_vertex;
    const void *up_vertices, *up_indices;
    const uint32_t *up_vertex_order;
    uint32_t up_stride, up_vertex_bytes, up_index_bytes;
    int up_index32;
} h5r_draw;
static const int h5r_vulkan_backend = 1;
int h5r_gles_compact_pool;
int h5r_gles_direct_ib;
#include "gather_draw.h"

int main(void) {
    uint16_t indices[] = {0, 400, 20, 10, 400, 10, 20};
    uint32_t vertices[500];
    for (unsigned k = 0; k < 500; ++k) vertices[k] = k * 7;
    h5r_decl decl = { .count = 1 };
    h5r_buffer vb = { .size = sizeof vertices, .usage = D3DUSAGE_DYNAMIC, .span_tracked = 1, .shadow = vertices };
    h5r_buffer ib = { .size = sizeof indices, .usage = D3DUSAGE_DYNAMIC, .shadow = indices };
    h5r_device d = { .be = &h5r_vulkan_backend, .st = { .decl = &decl, .streams = {&vb}, .indices = &ib,
        .stream_stride = {4}, .stream_offset = {4} } };
    const h5r_draw original = { .indexed = 1, .start = 1, .count = 6, .min_index = 10, .num_vertices = 391, .base_vertex = -6 };
    h5r_draw draw = original;
    assert(stream_dynamic(&d, &draw));
    assert(draw.pool_index_span == 391);
    assert(draw.num_vertices == 3 && draw.up_vertex_bytes == 12 && draw.up_index_bytes == 12);
    assert(!draw.start && !draw.base_vertex && !draw.min_index && !draw.up_index32);
    const uint32_t *source = draw.up_vertices;
    const uint16_t *remapped = draw.up_indices;
    const uint16_t expected[] = {0, 1, 2, 0, 2, 1};
    assert(!memcmp(remapped, expected, sizeof expected));
    for (unsigned k = 0; k < 6; ++k)
        assert(source[draw.up_vertex_order[remapped[k]]] == vertices[indices[1 + k] - 5]);

    draw = original; d.be = NULL;
    assert(!stream_dynamic(&d, &draw));
    assert(stream_pool_indices(&d, &draw) && draw.up_indices == indices + 1 && draw.base_vertex == -6);
    assert(!draw.pool_index_span);
    /* A guest-declared range can cover the entire VB. Measure the indices. */
    h5r_gles_compact_pool = 1;
    draw = original;
    draw.min_index = 0; draw.num_vertices = 500;
    assert(stream_dynamic(&d, &draw) == 2);
    assert(draw.pool_index_span == 391 && !draw.min_index && !draw.start && !draw.base_vertex);
    assert(draw.num_vertices == 3 && draw.up_vertex_bytes == 12 && draw.up_index_bytes == 12);
    assert(!memcmp(draw.up_indices, expected, sizeof expected));
    source = draw.up_vertices; remapped = draw.up_indices;
    for (unsigned k = 0; k < 6; ++k)
        assert(source[draw.up_vertex_order[remapped[k]]] == vertices[indices[1 + k] - 5]);

    uint32_t dense[] = {UINT32_MAX, 400, 402, 401, 400, 402, 401};
    ib.shadow = dense; ib.format = 102; ib.size = sizeof dense;
    draw = original; draw.min_index = 0; draw.num_vertices = 500;
    assert(!stream_dynamic(&d, &draw));
    assert(!draw.up_vertices && draw.pool_index_span == 3 && draw.min_index == 400 && draw.num_vertices == 3);
    assert(draw.start == 1 && draw.base_vertex == -6);
    assert(stream_pool_indices(&d, &draw));
    assert(draw.up_indices == dense + 1 && draw.up_index32 && draw.up_index_bytes == 24 && !draw.start);
    assert(draw.min_index == 400 && draw.num_vertices == 3 && draw.base_vertex == -6);

    /* A negative base can put a high unsigned raw index inside this small VB. */
    uint32_t high[7] = {0};
    for (unsigned k = 1; k < 7; ++k) high[k] = 0x80000010u + k % 3;
    ib.shadow = high;
    draw = original; draw.base_vertex = INT32_MIN;
    assert(!stream_dynamic(&d, &draw) && draw.pool_index_span == 3);
    assert(draw.min_index == 0x80000010u && draw.num_vertices == 3 && draw.base_vertex == INT32_MIN);
    assert(!sparse_span(76, 6) && sparse_span(77, 6));

    /* Same 32-bit ring region after a rewrite: measure again. */
    ib.shadow = dense; dense[2] = 15;
    draw = original;
    assert(stream_dynamic(&d, &draw) == 2 && draw.pool_index_span == 388 && draw.num_vertices == 4);
    assert(!draw.up_index32);
    source = draw.up_vertices; remapped = draw.up_indices;
    for (unsigned k = 0; k < draw.count; ++k)
        assert(source[draw.up_vertex_order[remapped[k]]] == vertices[dense[1 + k] - 5]);
    dense[2] = 5000; draw = original;
    assert(!stream_dynamic(&d, &draw) && !draw.pool_index_span && draw.min_index == original.min_index);
    dense[2] = 402; ib.locks = 1;
    assert(!stream_dynamic(&d, &draw) && !draw.pool_index_span);
    ib.locks = 0; vb.locks = 1;
    assert(!stream_dynamic(&d, &draw) && !draw.pool_index_span);
    vb.locks = 0; d.st.stream_freq[0] = 0x40000002u;
    assert(!stream_dynamic(&d, &draw) && !draw.pool_index_span);
    d.st.stream_freq[0] = 0; decl.el[0].offset = 1;
    assert(!stream_dynamic(&d, &draw) && !draw.pool_index_span);
    decl.el[0].offset = 0; ib.size -= 1;
    assert(!stream_dynamic(&d, &draw) && !draw.pool_index_span);
    ib.shadow = indices; ib.format = 0; ib.size = sizeof indices;
    h5r_gles_compact_pool = 0;
    draw = original; d.be = &h5r_vulkan_backend;
    /* Wide guest range, dense real indices on Vulkan: retain the resident
     * route and the guest packet, while counting the measured span. */
    ib.shadow = dense; ib.format = 102; ib.size = sizeof dense;
    assert(!stream_dynamic(&d, &draw) && draw.pool_index_span == 3);
    assert(draw.min_index == original.min_index && draw.num_vertices == original.num_vertices);
    ib.shadow = indices; ib.format = 0; ib.size = sizeof indices;
    draw = original; decl.count = 2; decl.el[1].stream = 1;
    assert(!stream_dynamic(&d, &draw));
    decl.count = 1;
    draw.base_vertex = -11;
    assert(!stream_dynamic(&d, &draw));
    draw = original; draw.base_vertex = 0; draw.start = 0;
    draw.up_vertices = vertices; draw.up_stride = 4; draw.up_indices = indices + 1;
    assert(stream_dynamic(&d, &draw));
    assert(draw.up_vertices == vertices + 10 && draw.up_vertex_order[0] == 390);
    puts("PASS sparse Vulkan draw: pool, UP, signed base, offset, order and fallback");
    return 0;
}
'''
        compile_probe("native_vulkan_sparse_draw", harness, {"gather_draw.h": helpers}, extra_flags=("/wd4100", "/wd4189"))

    def test_uniform_writes_do_not_cross_shader_stage_bindings(self):
        vk = (ROOT / "android/render/h5r_vulkan.c").read_text(encoding="utf-8")
        draw = function(vk, "static void vk_draw(")
        # The set is bound in draw_bind_set since the uniform-reuse work; the writes end at the update call.
        writes = draw[draw.index("VkDescriptorBufferInfo bufs[4]"):draw.index("++vk_descriptor_updates;")]
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#define VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET 1
#define VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC 2
#define VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER 3
#define VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL 4
enum { UBO_CONST = 5120, UBO_FF = 1024, UBO_PORT = 256 };
typedef unsigned VkSampler;
typedef struct { unsigned buffer, offset, range; } VkDescriptorBufferInfo;
typedef struct { unsigned sampler, imageView, imageLayout; } VkDescriptorImageInfo;
typedef struct { unsigned sType, dstSet, dstBinding, descriptorCount, descriptorType;
    const VkDescriptorBufferInfo *pBufferInfo; const VkDescriptorImageInfo *pImageInfo; } VkWriteDescriptorSet;
static struct { unsigned dev; struct { unsigned buf; } uniforms; } V = {7, {8}};
static void vkUpdateDescriptorSets(unsigned dev, unsigned n, const VkWriteDescriptorSet *w, unsigned copies, const void *p) {
    assert(dev == 7 && n == 5 && !copies && !p);
    for (unsigned b = 0; b < 4; ++b) {
        assert(w[b].dstSet == 9 && w[b].dstBinding == b && w[b].descriptorCount == 1);
        assert(w[b].descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC);
        assert(w[b].pBufferInfo->buffer == 8 && !w[b].pBufferInfo->offset);
    }
    assert(w[0].pBufferInfo->range == UBO_CONST && w[1].pBufferInfo->range == UBO_CONST);
    assert(w[2].pBufferInfo->range == UBO_FF && w[3].pBufferInfo->range == UBO_PORT);
    assert(w[4].dstBinding == 23 && w[4].descriptorCount == 1);
    assert(w[4].pImageInfo->sampler == 11 && w[4].pImageInfo->imageView == 10);
}
int main(void) {
    unsigned set = 9;
    struct texture { unsigned view; } tex = {10}, *views[24] = {0};
    VkSampler samplers[24] = {0}; views[23] = &tex; samplers[23] = 11;
    /* WRITES */
    puts("PASS uniform descriptors written independently of stage masks");
    return 0;
}
'''.replace("/* WRITES */", writes)
        compile_probe("native_vulkan_descriptors", harness, {})


if __name__ == "__main__":
    unittest.main()
