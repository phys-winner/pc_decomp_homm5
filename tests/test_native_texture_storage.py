"""Exercise converted DDS metadata through SYSTEMMEM and reused GPU textures."""
import unittest

from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe


class NativeTextureStorageTests(unittest.TestCase):
    def test_partial_upload_bounds_keep_compressed_edge_blocks(self):
        source = (ROOT / 'android/render/h5r_objects.c').read_text(encoding='utf8')
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "bounds.h"
int main(void) {
    uint32_t in[4]={3,5,9,13},out[4];
    surface_upload_bounds(out,in,10,14,1);
    assert(out[0]==0 && out[1]==4 && out[2]==10 && out[3]==14);
    assert(in[0]==3 && in[1]==5 && in[2]==9 && in[3]==13);
    surface_upload_bounds(out,in,10,14,0);assert(!memcmp(in,out,sizeof in));
    uint32_t edge[4]={1,1,7,9};surface_upload_bounds(out,edge,2,3,1);
    assert(out[0]==0 && out[1]==0 && out[2]==2 && out[3]==3);
    surface_upload_bounds(out,edge,2,3,0);
    assert(out[0]==1 && out[1]==1 && out[2]==2 && out[3]==3);
    return 0;
}
'''
        compile_probe('gles_upload_bounds', harness, {'bounds.h': function(source, 'static void surface_upload_bounds(')})

    def test_runtime_etc2_is_limited_to_low_ram_without_bc(self):
        source = (ROOT / "android/render/h5r_format.c").read_text(encoding="utf-8")
        policy = function(source, "void h5r_set_bc_support(")
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#define PROP_VALUE_MAX 92
#define H5R_LOG(...) ((void)0)
struct sysinfo { uint64_t totalram; unsigned mem_unit; };
static uint64_t ram;
static unsigned unit = 1;
static int failed;
static const char *property = "";
static int h5r_bc_direct, h5r_dxt_etc2;
static int sysinfo(struct sysinfo *m) { m->totalram = ram; m->mem_unit = unit; return failed; }
static int __system_property_get(const char *name, char *value) { (void)name; strcpy(value, property); return (int)strlen(value); }
#include "policy.h"
#ifdef HOMM5_LEGACY_UI
#define LIMIT_GIB 2
#else
#define LIMIT_GIB 4
#endif
int main(void) {
    ram = UINT64_C(1) << 30; h5r_set_bc_support(0); assert(h5r_dxt_etc2 && !h5r_bc_direct);
    ram = ((uint64_t)LIMIT_GIB) << 30; h5r_set_bc_support(0); assert(h5r_dxt_etc2);
    ++ram; h5r_set_bc_support(0); assert(!h5r_dxt_etc2);
    ram = UINT64_C(6) << 30; h5r_set_bc_support(0); assert(!h5r_dxt_etc2);
    ram = UINT64_C(3) << 30; h5r_set_bc_support(1); assert(h5r_bc_direct && !h5r_dxt_etc2);
    property = "0"; h5r_set_bc_support(1); assert(!h5r_bc_direct && !h5r_dxt_etc2);
    h5r_set_bc_support(0); assert(!h5r_dxt_etc2);
    property = ""; ram = (((uint64_t)LIMIT_GIB) << 30) / 4096; unit = 4096; h5r_set_bc_support(0); assert(h5r_dxt_etc2);
    ++ram; h5r_set_bc_support(0); assert(!h5r_dxt_etc2);
    failed = -1; h5r_set_bc_support(0); assert(!h5r_dxt_etc2);
    return 0;
}
'''
        for legacy in (False, True):
            compile_probe("runtime_etc2_policy_" + str(legacy), harness, {"policy.h": policy},
                          ["/DHOMM5_LEGACY_UI=1"] if legacy else [])

    def test_update_texture_preserves_and_resets_the_source_block_format(self):
        source = (ROOT / "android/render/h5r_objects.c").read_text(encoding="utf-8")
        helpers = function(source, "static void texture_set_storage(") + "\n" + function(source, "void h5r_update_texture(")
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#define D3DRTYPE_TEXTURE 3
#define D3DRTYPE_CUBETEXTURE 5
#define H5R_LOG(...) ((void)0)
typedef struct { int id; } d3d_native_format;
typedef struct { uint32_t block_bytes; } d3d_format;
typedef struct { int kind; const d3d_native_format *native; void *backend; } h5r_image;
typedef struct h5r_device h5r_device;
typedef struct {
    void (*image_destroy)(h5r_device *, h5r_image *);
    int (*image_create)(h5r_device *, h5r_image *);
} backend;
struct h5r_device { const backend *be; };
typedef struct {
    h5r_image img; int has_gpu; uint32_t rtype, width, height, levels, format, usage;
    int native_logged, faces; uint32_t *sysmem; const d3d_format *fmt; h5r_device *dev;
    int mips_dirty;
} h5r_texture;
static unsigned char memory[128];
#define GPTR(x) (memory + (x))
static unsigned creates, destroys, uploads;
static const d3d_native_format *expected_native;
static int h5r_image_describe(h5r_image *im, int kind, uint32_t w, uint32_t h, uint32_t d,
    uint32_t levels, uint32_t fmt, uint32_t usage, const d3d_native_format *native) {
    (void)w; (void)h; (void)d; (void)levels; (void)fmt; (void)usage;
    *im = (h5r_image){ .kind = kind, .native = native }; return 1;
}
static void destroy(h5r_device *d, h5r_image *im) {
    (void)d; assert(im->backend); ++destroys; im->backend = 0;
}
static int create(h5r_device *d, h5r_image *im) {
    (void)d; ++creates; im->backend = memory; return 1;
}
static uint32_t d3d_format_pitch(const d3d_format *fmt, uint32_t w) {
    return ((w + 3u) / 4u) * fmt->block_bytes;
}
static void texture_upload_rect(h5r_texture *dst, uint32_t face, uint32_t level,
    uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t *data, uint32_t pitch) {
    assert(dst->img.native == expected_native);
    assert(!x && !y && w == (8u >> level) && h == w);
    assert(pitch == d3d_format_pitch(dst->fmt, w));
    assert(*data == 10u + face * 2u + level); ++uploads;
}
static unsigned written;
static void h5r_ui_cache_written(h5r_texture *t) {(void)t; ++written;}
#include "storage.h"
int main(void) {
    const d3d_native_format etc2 = {1}, astc = {2};
    const d3d_format dxt = {8};
    const backend be = {destroy, create}; h5r_device dev = {&be};
    uint32_t slots[] = {8,16,24,32};
    for (unsigned i = 0; i < 4; ++i) memory[slots[i]] = (uint8_t)(10 + i);
    h5r_texture src = { .rtype = D3DRTYPE_CUBETEXTURE, .width = 8, .height = 8,
        .levels = 2, .faces = 2, .sysmem = slots, .fmt = &dxt, .dev = &dev };
    h5r_texture dst = src; dst.has_gpu = 1; dst.img.backend = memory; dst.img.kind = 1;
    dst.sysmem = 0;
    texture_set_storage(&src, &etc2);
    assert(src.img.native == &etc2 && !creates && !destroys);
    expected_native = &etc2; h5r_update_texture(&src, &dst);
    assert(dst.has_gpu && dst.img.kind == 1 && dst.img.native == &etc2);
    assert(creates == 1 && destroys == 1 && uploads == 4);
    h5r_update_texture(&src, &dst);
    assert(creates == 1 && destroys == 1 && uploads == 8);
    texture_set_storage(&src, &astc);
    dst.mips_dirty = 1;
    expected_native = &astc; h5r_update_texture(&src, &dst);
    assert(creates == 2 && destroys == 2 && uploads == 12);
    assert(!dst.mips_dirty);
    /* Same storage: mip state is kept. */
    dst.mips_dirty = 1; h5r_update_texture(&src, &dst);
    assert(dst.mips_dirty && uploads == 16);
    dst.mips_dirty = 0; uploads = 12;
    /* An ordinary DDS replaces a converted entry in the engine's LRU pool. */
    texture_set_storage(&src, 0);
    expected_native = 0; h5r_update_texture(&src, &dst);
    assert(!dst.img.native && creates == 3 && destroys == 3 && uploads == 16);
    h5r_update_texture(&src, &dst);
    assert(creates == 3 && destroys == 3 && uploads == 20);
    return 0;
}
'''
        compile_probe("native_texture_storage", harness, {"storage.h": helpers})


if __name__ == "__main__":
    unittest.main()
