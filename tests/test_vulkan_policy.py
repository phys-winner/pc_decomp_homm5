"""Run common Vulkan placement, heap budgeting, and bounded allocation fallbacks."""
import unittest
import re

from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe


class VulkanPolicyTests(unittest.TestCase):
    def test_completed_throughput_decides_and_queue_backpressure_does_not(self):
        source = (ROOT / 'android/render/h5r_vulkan.c').read_text(encoding='utf-8')
        live = '\n'.join(function(source, name) for name in (
            'static void geometry_frame_completed(',))
        header = (ROOT / 'android/render/h5r_geometry.h').read_text(encoding='utf-8')
        harness = r'''
#include <assert.h>
#include <stdio.h>
#include "geometry.h"
static struct { unsigned cur,ts_ok,ts_bits;double ts_ns; } V;
static h5r_geometry_frame vk_geometry_slots[2];
static uint64_t clock_ns,vk_geometry_completed_at,vk_geometry_gpu_end;
static uint32_t vk_geometry_completed_serial;
static unsigned vk_geometry_completed_generation;
static int vk_geometry_gpu_valid;
#include "live.h"
static void trial(int steady_gpu) {
    h5r_geometry_policy p;h5r_geometry_init(&p,0,0);
    vk_geometry_completed_serial=vk_geometry_completed_generation=0;
    vk_geometry_completed_at=vk_geometry_gpu_end=0;vk_geometry_gpu_valid=0;
    uint64_t gpu_end=0;uint32_t serial=0;
    for(unsigned i=0;i<1000&&!p.decisions;++i) {
        clock_ns=UINT64_C(1000000000)+i*UINT64_C(40000000);
        if(!h5r_geometry_begin(&p,clock_ns,300))continue;
        h5r_geometry_frame *f=&vk_geometry_slots[0];memset(f,0,sizeof *f);
        f->generation=p.generation;f->gather=h5r_geometry_gather(&p);
        f->sparse_draws=50;f->dense_draws=250;f->workload=300;
        f->sparse_indices=12000;f->sparse_spans=120000;
        f->sparse_ns=50000;f->dense_ns=250000;
        clock_ns+=f->gather?2000000:33000000;
        gpu_end+=steady_gpu?40000000:f->gather?2000000:33000000;
        geometry_frame_completed(f,++serial,1,gpu_end,clock_ns);
        h5r_geometry_observe(&p,f,clock_ns);
    }
    assert(p.decisions);
    assert(p.selected==!steady_gpu);
}
int main(void) {
    V.ts_ok=1;V.ts_bits=64;V.ts_ns=1;
    trial(0);trial(1); // The same cheaper submission; only the completed throughput differs.
    h5r_geometry_frame f={0};f.generation=50;
    vk_geometry_completed_serial=0;V.ts_bits=8;V.ts_ns=1000000;
    geometry_frame_completed(&f,1,1,250,100000000);assert(f.invalid);
    memset(&f,0,sizeof f);f.generation=50;
    geometry_frame_completed(&f,2,1,5,101000000);assert(!f.invalid&&f.completed_ns==11000000);
    memset(&f,0,sizeof f);f.generation=51;
    geometry_frame_completed(&f,3,1,10,102000000);assert(f.invalid); // cross-phase interval
    memset(&f,0,sizeof f);f.generation=51;
    geometry_frame_completed(&f,4,0,0,103000000);assert(f.invalid); // unavailable timestamp
    V.ts_ok=0;vk_geometry_completed_serial=0;
    memset(&f,0,sizeof f);f.generation=52;
    geometry_frame_completed(&f,1,0,0,200000000);
    memset(&f,0,sizeof f);f.generation=52;
    geometry_frame_completed(&f,2,0,0,240000000);assert(!f.invalid&&f.completed_ns==40000000);
    puts("PASS real completion adapter: actual throughput required, GPU wrap, phase/missing data and fence-time fallback");
}
'''
        compile_probe('vulkan_completed_cost_review', harness, {'geometry.h': header, 'live.h': live})

    def test_original_spans_and_draw_counts_reach_the_policy(self):
        source = (ROOT / 'android/render/h5r_vulkan.c').read_text(encoding='utf-8')
        live = '\n'.join(function(source, name) for name in (
            'static unsigned geometry_draw_class(', 'static void geometry_draw_sample('))
        header = (ROOT / 'android/render/h5r_geometry.h').read_text(encoding='utf-8')
        harness = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "geometry.h"
#define H5R_STREAM_CHUNK (2u<<20)
typedef struct { uint32_t pool_index_span,count,up_index_bytes;int up_index32;
    const void *up_indices;const uint32_t *up_vertex_order; } h5r_draw;
static int vk_geometry_gathering;
#include "live.h"
int main(void) {
    uint16_t indices[]={0,1000,3,1000,3,0};
    h5r_draw draw={0};draw.count=6;draw.up_indices=indices;draw.up_index_bytes=sizeof indices;
    uint32_t span=0;
    unsigned kind=geometry_draw_class(&draw,&span);assert(kind==2&&span==1001);
    h5r_geometry_frame f={0};geometry_draw_sample(&f,&draw,kind,span,100,200);
    assert(f.sparse_spans==1001&&f.sparse_draws==1&&f.sparse_indices==6);
    // Gathering must retain the original span, not the remapped dense span.
    draw.pool_index_span=2001;draw.up_vertex_order=(const uint32_t *)indices;vk_geometry_gathering=1;
    kind=geometry_draw_class(&draw,&span);assert(kind==2&&span==2001);
    geometry_draw_sample(&f,&draw,kind,span,100,200);assert(f.sparse_spans==3002);
    assert(f.workload==2&&f.prepare_ns==200&&f.sparse_ns==400&&!f.invalid);
    draw.up_vertex_order=NULL;geometry_draw_sample(&f,&draw,kind,span,100,200);assert(f.invalid); // a gathered frame with an ungathered draw
    memset(&f,0,sizeof f);geometry_draw_sample(&f,&draw,1,3,0,1000);geometry_draw_sample(&f,&draw,0,0,5,7);
    assert(f.workload==2&&f.dense_draws==1&&f.dense_ns==1000&&!f.sparse_draws&&!f.prepare_ns);
    draw.pool_index_span=0;draw.up_index_bytes=2;
    assert(!geometry_draw_class(&draw,&span)&&!span);
    puts("PASS original resident/gather spans and draw counts accumulate; a mixed gather frame is unusable");
}
'''
        compile_probe('vulkan_draw_sample_review', harness, {'geometry.h': header, 'live.h': live})

    def test_preferred_heap_failure_uses_another_coherent_type_and_releases_failed_maps(self):
        source = (ROOT / 'android/render/h5r_vulkan.c').read_text(encoding='utf-8')
        types = '\n'.join(re.search(r'typedef struct ' + name + r' \{.*?\} ' + name + ';', source, re.S)[0]
                          for name in ('vk_mem', 'vk_block'))
        live = function(source, 'static int find_type(') + '\n' + function(source, 'static int mem_alloc(')
        harness = r'''
#include <assert.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint64_t VkDeviceSize;
typedef unsigned VkDeviceMemory,VkMemoryPropertyFlags;
typedef int VkResult;
#define VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT 1u
#define VK_MEMORY_PROPERTY_HOST_COHERENT_BIT 2u
#define VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT 4u
#define VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO 1
#define VK_WHOLE_SIZE UINT64_MAX
#define VK_SUCCESS 0
#define VK_ERROR_DEVICE_LOST -4
#define LOGVK(...) ((void)0)
typedef struct { uint64_t size,alignment; unsigned memoryTypeBits; } VkMemoryRequirements;
typedef struct { unsigned sType; void *pNext; uint64_t allocationSize; unsigned memoryTypeIndex; } VkMemoryAllocateInfo;
#include "types.h"
static struct { unsigned dev; struct { unsigned memoryTypeCount;
    struct { unsigned propertyFlags,heapIndex; } memoryTypes[4]; } memprops;
    vk_block *blocks; int block_count,block_cap; uint64_t gpu_bytes,used_bytes; } V;
static unsigned allocated_type,calls,freed;
static int map_fail,lose;
static uint8_t mapped_bytes[8];
static jmp_buf lost;
static void device_lost(const char *what) { (void)what;longjmp(lost,1); }
static void check(VkResult r,const char *what) { (void)what;assert(r==0 || map_fail); }
static VkResult vkAllocateMemory(unsigned dev,const VkMemoryAllocateInfo *ai,const void *p,VkDeviceMemory *mem) {
    (void)dev;(void)p;++calls;
    if(lose) return VK_ERROR_DEVICE_LOST;
    if(ai->memoryTypeIndex==1) return -2;
    allocated_type=ai->memoryTypeIndex;*mem=calls;return VK_SUCCESS;
}
static VkResult vkMapMemory(unsigned dev,VkDeviceMemory mem,uint64_t off,uint64_t size,unsigned flags,void **p) {
    (void)dev;(void)mem;(void)off;(void)size;(void)flags;
    *p=map_fail?NULL:mapped_bytes;return map_fail?-5:VK_SUCCESS;
}
static void vkFreeMemory(unsigned dev,VkDeviceMemory mem,const void *p) {(void)dev;(void)mem;(void)p;++freed;}
static int block_take(vk_block *b,uint64_t size,uint64_t align,uint64_t *at) {
    (void)b;(void)size;(void)align;*at=0;return 0;
}
static void block_free_insert(vk_block *b,uint64_t off,uint64_t size) {(void)b;(void)off;(void)size;}
#include "live.h"
int main(void) {
    V.memprops.memoryTypeCount=3;
    V.memprops.memoryTypes[0].propertyFlags=3;
    V.memprops.memoryTypes[1].propertyFlags=7;
    V.memprops.memoryTypes[2].propertyFlags=5; // never coherent
    VkMemoryRequirements req={8u<<20,16,7};vk_mem m;
    assert(mem_alloc(&req,7,1,&m));
    assert(calls==2&&allocated_type==0&&m.map==mapped_bytes&&V.used_bytes==req.size);
    assert(!mem_alloc(&(VkMemoryRequirements){8u<<20,16,4},7,1,&m));
    uint64_t before=V.gpu_bytes,used=V.used_bytes;
    map_fail=1;
    assert(!mem_alloc(&req,7,1,&m));
    assert(freed==1&&V.gpu_bytes==before&&V.used_bytes==used);
    map_fail=0;lose=1;
    if(!setjmp(lost)) {mem_alloc(&req,7,1,&m);assert(!"device loss must terminate");}
    free(V.blocks);
    puts("PASS preferred heap OOM fallback, coherency invariant, map cleanup, device-loss termination");
}
'''
        compile_probe('vulkan_memory_failure', harness, {'types.h': types, 'live.h': live})

    def test_requirements_control_dynamic_memory_placement(self):
        source = (ROOT / 'android/render/h5r_vulkan.c').read_text(encoding='utf-8')
        live = '\n'.join(function(source, x) for x in (
            'static int find_type(', 'static VkMemoryPropertyFlags dynamic_memory_flags('))
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
typedef uint32_t VkMemoryPropertyFlags;
#define VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT 1u
#define VK_MEMORY_PROPERTY_HOST_COHERENT_BIT 2u
#define VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT 4u
static struct { struct { unsigned memoryTypeCount; struct { unsigned propertyFlags; } memoryTypes[4]; } memprops; } V;
#include "live.h"
int main(void) {
    V.memprops.memoryTypeCount=4;
    V.memprops.memoryTypes[0].propertyFlags=3;  // eligible host memory
    V.memprops.memoryTypes[1].propertyFlags=7;  // eligible preferred memory
    V.memprops.memoryTypes[2].propertyFlags=5;  // noncoherent, ineligible
    V.memprops.memoryTypes[3].propertyFlags=4;  // CPU cannot map, ineligible
    assert(dynamic_memory_flags(15,0)==7 && find_type(15,7)==1);
    assert(dynamic_memory_flags(15,1)==3 && find_type(15,3)==0);
    assert(dynamic_memory_flags(1,0)==3); // requirements forbid preferred type
    assert(dynamic_memory_flags(4,0)==3 && find_type(4,3)==-1);
    assert(dynamic_memory_flags(8,0)==3 && find_type(8,3)==-1);
    assert(find_type(0,dynamic_memory_flags(0,0))==-1);
    puts("PASS memory requirements, required coherency/visibility, local preference, host A/B");
}
'''
        compile_probe('vulkan_memory_policy', harness, {'live.h': live})

    def test_heap_budget_and_ram_limits_apply_without_driver_identity(self):
        source = (ROOT / 'android/render/h5r_vulkan.c').read_text(encoding='utf-8')
        live = '\n'.join(function(source, x) for x in ('static uint32_t ring_budget_bytes(', 'static uint32_t ring_budget('))
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#define VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT 1
#define VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2 2
#define VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT 1
#define VK_MEMORY_PROPERTY_HOST_COHERENT_BIT 2
#define M (UINT64_C(1)<<20)
typedef uint32_t VkMemoryPropertyFlags;
typedef struct { int sType; void *pNext; uint64_t heapBudget[2],heapUsage[2]; } VkPhysicalDeviceMemoryBudgetPropertiesEXT;
typedef struct { int sType; void *pNext; } VkPhysicalDeviceMemoryProperties2;
static struct {
    uint64_t total_ram; int memory_budget,phys,block_count;
    void (*get_memory_properties2)(int,VkPhysicalDeviceMemoryProperties2 *);
    struct { unsigned memoryTypeCount; struct { unsigned propertyFlags,heapIndex; } memoryTypes[3];
        struct { uint64_t size; } memoryHeaps[2]; } memprops;
    struct { int live; unsigned type; uint64_t size; } blocks[3];
} V;
static uint64_t budget_limit,budget_usage;
static void query(int gpu,VkPhysicalDeviceMemoryProperties2 *props) {
    (void)gpu;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT *b=props->pNext;
    b->heapBudget[0]=budget_limit; b->heapUsage[0]=budget_usage;
}
#include "live.h"
int main(void) {
    assert(ring_budget_bytes(4*1024*M,8*1024*M)==64*M);
    assert(ring_budget_bytes(8*1024*M,8*1024*M)==256*M);
    assert(ring_budget_bytes(0,8*1024*M)==64*M);
    assert(ring_budget_bytes(8*1024*M,512*M)==64*M);
    assert(ring_budget_bytes(8*1024*M,0)==8*M); // bounded minimum, allocation decides
    V.total_ram=8*1024*M; V.memprops.memoryTypeCount=2;
    V.memprops.memoryTypes[0].propertyFlags=3; V.memprops.memoryTypes[0].heapIndex=0;
    V.memprops.memoryTypes[1].propertyFlags=1; V.memprops.memoryTypes[1].heapIndex=1;
    V.memprops.memoryHeaps[0].size=1024*M; V.memprops.memoryHeaps[1].size=32*1024*M;
    assert(ring_budget(0)==128*M); // huge noncoherent heap is ineligible
    V.block_count=1; V.blocks[0].live=1; V.blocks[0].size=512*M;
    assert(ring_budget(0)==64*M); // no extension: account for our allocations
    V.memory_budget=1; V.get_memory_properties2=query;
    budget_limit=800*M; budget_usage=288*M;
    assert(ring_budget(0)==64*M);
    assert(ring_budget(128*M)==80*M); // resizing releases old memory first
    budget_usage=900*M; assert(ring_budget(0)==8*M); // under pressure, no underflow
    budget_limit=32*1024*M; budget_usage=0;
    assert(ring_budget(0)==128*M); // reported budget cannot exceed physical heap
    puts("PASS optional real budgets, heap fallback, eligible memory, usage, RAM and hard bounds");
}
'''
        compile_probe('vulkan_ring_budget', harness, {'live.h': live}, extra_flags=('/wd4204',))

    def test_initial_ring_allocation_backs_off_and_stops_retrying_failed_sizes(self):
        source = (ROOT / 'android/render/h5r_vulkan.c').read_text(encoding='utf-8')
        live = function(source, 'static int ring_create_fallback(')
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#define LOGVK(...) ((void)0)
typedef unsigned VkBufferUsageFlags;
typedef struct { unsigned size,max_size; } vk_ring;
static unsigned limit=16u<<20,calls;
static int ring_create(vk_ring *r,const char *name,uint32_t size,uint32_t chunk,
    VkBufferUsageFlags usage,uint32_t slack,uint32_t cap) {
    (void)name; (void)usage; (void)slack; ++calls;
    assert(size>=chunk && !(size%chunk) && size<=cap && cap<=(256u<<20));
    if(size>limit) return 0;
    r->size=size; r->max_size=cap; return 1;
}
#include "live.h"
int main(void) {
    vk_ring r={0};
    assert(ring_create_fallback(&r,"stream",64u<<20,2u<<20,0,0,256u<<20));
    assert(calls==3 && r.size==(16u<<20) && r.max_size==(16u<<20));
    calls=0;limit=0;
    assert(!ring_create_fallback(&r,"staging",64u<<20,8u<<20,0,0,64u<<20));
    assert(calls==4);
    calls=0;limit=256u<<20;
    assert(ring_create_fallback(&r,"stream",64u<<20,2u<<20,0,0,8u<<20));
    assert(calls==1 && r.size==(8u<<20));
    puts("PASS initial allocation backoff, chunk floor, pressure cap and permanent failure bound");
}
'''
        compile_probe('vulkan_ring_initial_fallback', harness, {'live.h': live})

    def test_a_cpu_only_gather_win_is_rejected(self):
        header = (ROOT / 'android/render/h5r_geometry.h').read_text(encoding='utf-8')
        harness = r'''
#include <assert.h>
#include <stdio.h>
#include "geometry.h"
static void sample(h5r_geometry_policy *p,uint64_t completed_gather) {
    for (unsigned i=0;i<1000 && !p->decisions;++i) {
        uint64_t now=UINT64_C(1000000000)+i*UINT64_C(16000000);
        if(!h5r_geometry_begin(p,now,100)) continue;
        h5r_geometry_frame f={0};
        f.generation=p->generation; f.gather=h5r_geometry_gather(p);
        f.workload=100; f.sparse_draws=f.dense_draws=24; f.sparse_indices=12000;
        f.dense_ns=1000000;
        f.sparse_ns=f.gather ? 1000000 : 5000000;
        f.prepare_ns=500000;
        f.completed_ns=f.gather?completed_gather:20000000;
        h5r_geometry_observe(p,&f,now);
    }
    assert(p->decisions);
}
int main(void) {
    h5r_geometry_policy p;
    h5r_geometry_init(&p,0,0); assert(!h5r_geometry_gather(&p));
    sample(&p,21000000); assert(!p.selected); // CPU cheaper, completed frames slower
    h5r_geometry_init(&p,0,0); sample(&p,10000000); assert(p.selected);
    h5r_geometry_init(&p,1,0); assert(!h5r_geometry_gather(&p));
    h5r_geometry_init(&p,0,1); assert(h5r_geometry_gather(&p));
    puts("PASS a cheaper CPU side alone does not select gathering, faster completed frames do");
}
'''
        compile_probe('vulkan_geometry_cost', harness, {'geometry.h': header})
        source = (ROOT / 'android/render/h5r_vulkan.c').read_text(encoding='utf-8')
        self.assertIn('vks_draw,', source)
        self.assertIn('vk_draw_measured(d, draw);', function(source, 'static void vks_draw('))
        self.assertIn('vks_present,', source)
        self.assertIn('vk_present_measured(d);', function(source, 'static void vks_present('))
        self.assertIn('h5r_geometry_observe(&vk_geometry, geometry, completed_at);', source)


if __name__ == '__main__':
    unittest.main()
