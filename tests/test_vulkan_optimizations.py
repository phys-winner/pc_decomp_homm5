"""Exercise production uniform reuse/bind logic and Turnip generation policy."""
import unittest
import re
from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe


class VulkanOptimizationTests(unittest.TestCase):
    def test_device_defaults_and_explicit_restart_kill_switches(self):
        vk = (ROOT / 'android/render/h5r_vulkan.c').read_text(encoding='utf-8')
        live = function(vk, 'static int restart_option(')
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define PROP_VALUE_MAX 92
static const char *property = "";
static int __system_property_get(const char *name, char *out) { strcpy(out, property); return (int)strlen(out); }
#include "live.h"
int main(void) {
    assert(restart_option("test", 0) == 0 && restart_option("test", 1) == 1);
    property = "0"; assert(restart_option("test", 1) == 0);
    property = "1"; assert(restart_option("test", 0) == 1);
    property = "unexpected"; assert(restart_option("test", 1) == 1);
    puts("PASS common defaults and explicit restart overrides"); return 0;
}
'''
        compile_probe('vulkan_restart_defaults', harness, {'live.h': live}, extra_flags=('/wd4100',))

    def test_pool_indices_override_preserves_default_and_has_kill_switch(self):
        vk = (ROOT / 'android/render/h5r_vulkan.c').read_text(encoding='utf-8')
        live = function(vk, 'static int pool_indices_policy(')
        harness = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "live.h"
int main(void) {
    assert(pool_indices_policy(0, "1") == 1);
    assert(pool_indices_policy(1, "0") == 0);
    assert(pool_indices_policy(0, "") == 0);
    assert(pool_indices_policy(1, "") == 1);
    assert(pool_indices_policy(0, "unexpected") == 0);
    assert(pool_indices_policy(1, "unexpected") == 1);
    puts("PASS resident pool route override, default preservation and kill switch"); return 0;
}
'''
        compile_probe('vulkan_pool_policy', harness, {'live.h': live})

    def test_uniform_lifetime_lanes_and_descriptor_invalidation(self):
        vk = (ROOT / 'android/render/h5r_vulkan.c').read_text(encoding='utf-8')
        live = '\n'.join(function(vk, x) for x in (
            'static uint32_t ubo_put(', 'static uint32_t ubo_cached(', 'static void draw_bind_set('))
        kept = re.search(r'enum \{ UBO_KEEP = [^}]*\};\nstatic struct \{[^}]*\} uniform_last\[4\];', vk)
        self.assertIsNotNone(kept, 'uniform_last keeps a bounded CPU copy of each lane')
        live = kept[0] + '\n' + live
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef unsigned VkCommandBuffer, VkDescriptorSet;
#define VK_PIPELINE_BIND_POINT_GRAPHICS 0
static uint32_t bound_offsets[4];
static int vk_uniform_reuse = 1;
static uint8_t bytes[65536];
static struct { uint32_t serial, ubo_align, cur_set, layout;
    struct { struct { uint8_t *map; } mem; uint32_t used; } uniforms; } V;
static unsigned allocations, binds, wrap;
static uint64_t vk_descriptor_binds;
static uint32_t ring_alloc(void *unused, uint32_t size, uint32_t align) {
    if (wrap) { ++V.serial; V.uniforms.used = 0; wrap = 0; }
    uint32_t at = (V.uniforms.used + align - 1) / align * align;
    V.uniforms.used = at + size; ++allocations; return at;
}
static void vkCmdBindDescriptorSets(unsigned cb, unsigned point, unsigned layout,
    unsigned first, unsigned count, const unsigned *set, unsigned n, const uint32_t *offs) {
    assert(count == 1 && n == 4); ++binds;
}
#include "live.h"
int main(void) {
    V.serial = 1; V.ubo_align = 256; V.uniforms.mem.map = bytes;
    uint32_t a[4] = {1,2,3,4}, b[4] = {5,6,7,8};
    uint32_t x = ubo_cached(a, sizeof a, 0);
    assert(ubo_cached(a, sizeof a, 0) == x && allocations == 1);
    uint32_t y = ubo_cached(b, sizeof b, 1);
    assert(y != x && ubo_cached(a, sizeof a, 0) == x && allocations == 2);
    a[3] = 9; uint32_t z = ubo_cached(a, sizeof a, 0);
    assert(z != x && !memcmp(bytes + x, (uint32_t[]){1,2,3,4}, sizeof a));
    assert(ubo_cached(a, 4, 0) != z); /* equal prefix, different block size */
    ++V.serial; unsigned n = allocations;
    assert(ubo_cached(b, sizeof b, 1) != y && allocations == n + 1);
    wrap = 1; a[0] = 11; ubo_cached(a, sizeof a, 0);
    n = allocations; ubo_cached(b, sizeof b, 1);
    assert(allocations == n + 1); /* old serial offset was recycled */
    n = allocations; vk_uniform_reuse = 0;
    ubo_cached(b, sizeof b, 1); ubo_cached(b, sizeof b, 1);
    assert(allocations == n + 2);
    /* Reuse compares with the lane's CPU copy, never with the mapped (uncached) ring. */
    vk_uniform_reuse = 1; ++V.serial; a[0] = 21;
    uint32_t w = ubo_cached(a, sizeof a, 0);
    memset(bytes + w, 0xEE, sizeof a); n = allocations;
    assert(ubo_cached(a, sizeof a, 0) == w && allocations == n);
    memcpy(bytes + w, a, sizeof a); a[1] = 22;
    assert(ubo_cached(a, sizeof a, 0) != w && allocations == n + 1);
    /* A block larger than the copy is written every time and drops the lane's last block. */
    static uint32_t big[UBO_KEEP / 4 + 4];
    n = allocations; uint32_t g = ubo_cached(big, sizeof big, 2);
    assert(ubo_cached(big, sizeof big, 2) != g && allocations == n + 2);
    n = allocations; ubo_cached(a, sizeof a, 2); ubo_cached(a, sizeof a, 2); assert(allocations == n + 1);
    ubo_cached(big, sizeof big, 2); n = allocations; ubo_cached(a, sizeof a, 2); assert(allocations == n + 1);
    uint32_t offs[4] = {0,256,512,768};
    draw_bind_set(1, 3, offs); draw_bind_set(1, 3, offs); assert(binds == 1);
    offs[3] += 256; draw_bind_set(1, 3, offs); assert(binds == 2);
    draw_bind_set(1, 4, offs); assert(binds == 3);
    V.cur_set = 0; /* reset_bound_state after filters, or new command buffer */
    draw_bind_set(1, 4, offs); assert(binds == 4);
    vk_uniform_reuse = 0; draw_bind_set(1, 4, offs); assert(binds == 5);
    puts("PASS Vulkan uniform serial/lane/size reuse and descriptor invalidation");
    return 0;
}
'''
        compile_probe('vulkan_uniform_reuse', harness, {'live.h': live},
                      extra_flags=('/wd4100',))
        init = function(vk, 'static int vk_init(')
        self.assertIn('memset(uniform_last, 0, sizeof uniform_last);', init)

    def test_persistent_sets_collision_lifetime_and_resource_epochs(self):
        vk = (ROOT / 'android/render/h5r_vulkan.c').read_text(encoding='utf-8')
        structs = '\n'.join(re.search(r'typedef struct '+name+r' \{.*?\} '+name+r';', vk, re.S)[0]
                            for name in ['vk_texture_binding', 'vk_draw_set'])
        live = function(vk, 'static vk_draw_set *draw_set_cache(')
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef unsigned VkImageView, VkSampler, VkDescriptorSet;
#define PERSISTENT_SETS_PER_SLOT 1024u
#define DRAW_SETS_PER_SLOT 256u
#include "types.h"
typedef struct { vk_draw_set persistent_sets[1024], draw_sets[256]; } vk_slot;
static struct { uint32_t serial, completed; } V;
static int vk_persistent_sets = 1;
static uint32_t vk_image_epoch = 1, vk_uniform_epoch = 1;
#include "live.h"
static void record(vk_draw_set *e, unsigned set, uint64_t hash, unsigned used, vk_texture_binding b) {
    assert(e); e->set = set; e->hash = hash; e->used = used; e->bindings[0] = b;
    e->serial = V.serial; e->image_epoch = vk_image_epoch; e->uniform_epoch = vk_uniform_epoch;
}
int main(void) {
    static vk_slot slot;
    vk_texture_binding b = {4,5}, other = {6,7}; int hit;
    V.serial = 10; V.completed = 8;
    vk_draw_set *first = draw_set_cache(&slot, 3, 1, &b, 1, &hit);
    assert(!hit); record(first, 77, 3, 1, b);
    assert(draw_set_cache(&slot, 3, 1, &b, 1, &hit) == first && hit);
    /* Different view/sampler signature in the same bucket must get a fresh set. */
    vk_draw_set *second = draw_set_cache(&slot, 3, 1, &other, 1, &hit);
    assert(!hit && second != first); record(second, 78, 3, 1, other);
    /* A submitted set may be reused unchanged, but never updated for a mismatch. */
    V.serial = 11;
    assert(draw_set_cache(&slot, 3, 1, &b, 1, &hit) == first && hit && first->serial == 11);
    ++vk_image_epoch; /* image handle recycled: equal numeric handle is not enough */
    vk_draw_set *third = draw_set_cache(&slot, 3, 1, &b, 1, &hit);
    assert(!hit && third != first && third != second); record(third, 79, 3, 1, b);
    ++vk_uniform_epoch;
    vk_draw_set *fourth = draw_set_cache(&slot, 3, 1, &b, 1, &hit);
    assert(!hit && fourth != third); record(fourth, 80, 3, 1, b);
    /* Bounded collision range: all current/in-flight entries force transient fallback. */
    for (unsigned i = 3; i < 19; ++i) record(&slot.persistent_sets[i], 100+i, 999, 1, other);
    assert(!draw_set_cache(&slot, 3, 1, &b, 1, &hit) && !hit);
    V.completed = 11; V.serial = 12;
    assert(draw_set_cache(&slot, 3, 1, &b, 1, &hit) && !hit); /* safe to rewrite after fence */
    /* Kill switch retains the old per-recording pool cache. */
    vk_persistent_sets = 0;
    vk_draw_set *transient = draw_set_cache(&slot, 3, 1, &b, 1, &hit);
    assert(!hit); record(transient, 91, 3, 1, b);
    assert(draw_set_cache(&slot, 3, 1, &b, 1, &hit) == transient && hit);
    ++V.serial; assert(draw_set_cache(&slot, 3, 1, &b, 1, &hit) == transient && !hit);
    puts("PASS persistent descriptors: collisions, in-flight immutability, fence retirement, image/ring epochs, kill switch");
    return 0;
}
'''
        compile_probe('vulkan_persistent_sets', harness, {'types.h': structs, 'live.h': live})
        begin = function(vk, 'static void slot_begin(')
        self.assertNotIn('persistent_pool', begin)

    def test_turnip_only_6xx_requires_sysmem(self):
        loader = (ROOT / 'android/render/h5r_vk_loader.c').read_text(encoding='utf-8')
        live = function(loader, 'static int turnip_needs_sysmem(') + '\n' + function(loader, 'static int turnip_sysmem_policy(')
        harness = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "live.h"
int main(void) {
    assert(turnip_needs_sysmem("Adreno650"));
    assert(turnip_needs_sysmem("Adreno (TM) 618"));
    assert(!turnip_needs_sysmem("Adreno735"));
    assert(!turnip_needs_sysmem("Adreno (TM) 830"));
    assert(!turnip_needs_sysmem("Mali-G715"));
    assert(!turnip_needs_sysmem(""));
    assert(!turnip_needs_sysmem("Adreno version 650"));
    assert(!turnip_needs_sysmem("NotAdreno650"));
    assert(!turnip_needs_sysmem("Adreno6500"));
    assert(turnip_needs_sysmem("Adreno650v2"));
    assert(turnip_needs_sysmem("Adreno618v1\n"));
    assert(turnip_needs_sysmem("Adreno642Lv1"));
    assert(!turnip_needs_sysmem("Adreno750v1"));
    assert(!turnip_needs_sysmem("Adreno 99999999999999999999999"));
    assert(turnip_needs_sysmem("Adreno (TM) 650 v2\n"));
    assert(!turnip_sysmem_policy("Adreno650", "0"));
    assert(turnip_sysmem_policy("Adreno735", "1"));
    assert(turnip_sysmem_policy("Adreno650", ""));
    assert(turnip_sysmem_policy("Adreno650", "unknown"));
    assert(!turnip_sysmem_policy("", ""));
    puts("PASS Turnip sysmem confined to Adreno 6xx"); return 0;
}
'''
        compile_probe('vulkan_turnip_generation', harness, {'live.h': live})
        self.assertIn('if (sysmem) setenv("TU_DEBUG", "sysmem", 0);', loader)
        self.assertIn('existing TU_DEBUG wins', loader)

    def test_early_scene_keeps_acquire_on_present_and_retires_failed_acquire(self):
        vk = (ROOT / 'android/render/h5r_vulkan.c').read_text(encoding='utf-8')
        present = function(vk, 'static void vk_present(')
        scene = present[present.index('VkSubmitInfo ssi'):present.index('VkCommandBuffer cb = s->present;')]
        self.assertLess(scene.index('queue_submit(&ssi'), scene.index('r = acquire_image(s, &image);'))
        self.assertNotIn('waitSemaphoreCount', scene)
        self.assertIn('++V.serial;\n            slot_next();', scene)
        self.assertLess(present.index('gamma_upload(d);'), present.index('queue_submit(&ssi'))
        self.assertLess(present.index('route_prepare('), present.index('queue_submit(&ssi'))
        self.assertIn('psi.pWaitSemaphores = &s->acquire;', present)
        self.assertIn('if (!vk_early_scene && V.swapchain && show)', present)


if __name__ == '__main__':
    unittest.main()
