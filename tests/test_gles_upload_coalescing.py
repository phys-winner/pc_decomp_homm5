"""Compile the production staging code; inspect its ordering at resource consumers."""
import unittest
from test_static_tls import ROOT, compile_probe


class GlesUploadCoalescingTest(unittest.TestCase):
    def test_owned_union_and_blocks(self):
        header = (ROOT / 'android/render/h5r_upload_rect.h').read_text(encoding='utf8')
        harness = r'''
#include <assert.h>
#include <stdio.h>
#include "h5r_upload_rect.h"
int main(void) {
    h5r_upload_rect p = {0};
    uint8_t level[64], a[8], b[8];
    memset(level, 7, sizeof level); memset(a, 1, sizeof a); memset(b, 2, sizeof b);
    uint32_t r0[4] = {0, 0, 2, 2}, r1[4] = {4, 0, 6, 2};
    assert(h5r_upload_merge(&p, r0, 0, 1, a, 4, NULL, 0) == 1);
    memset(a, 99, sizeof a); /* temporary lock is gone */
    assert(p.pitch == 2 && p.data[0] == 1 && p.data[2] == 1);
    assert(h5r_upload_merge(&p, r1, 0, 1, b, 4, NULL, 0) == -1);
    assert(p.rect[2] == 2 && p.data[0] == 1); /* old rect survives failed union */
    assert(h5r_upload_merge(&p, r1, 0, 1, b, 4, level, 8) == 1);
    assert(p.rect[2] == 6 && p.pitch == 6);
    for (int y = 0; y < 2; ++y) {
        assert(p.data[y*6] == 1 && p.data[y*6+1] == 1);
        assert(p.data[y*6+2] == 7 && p.data[y*6+3] == 7);
        assert(p.data[y*6+4] == 2 && p.data[y*6+5] == 2);
    }
    uint32_t overlap[4] = {1, 1, 5, 2};
    uint8_t newest[4] = {3, 4, 5, 6};
    assert(h5r_upload_merge(&p, overlap, 0, 1, newest, 4, NULL, 0) == 1);
    assert(p.data[7] == 3 && p.data[10] == 6 && p.data[11] == 2);
    free(p.data); memset(&p, 0, sizeof p);
    uint32_t adjacent[4] = {2, 0, 4, 2};
    memset(a, 1, sizeof a);
    assert(h5r_upload_merge(&p, r0, 0, 1, a, 4, NULL, 0) == 1);
    assert(h5r_upload_merge(&p, adjacent, 0, 1, b, 4, NULL, 0) == 1);
    assert(p.pitch == 4 && p.data[0] == 1 && p.data[2] == 2);
    free(p.data); memset(&p, 0, sizeof p);
    uint32_t raw[4] = {3, 2, 6, 5}, aligned[4];
    h5r_upload_bounds(aligned, raw, 6, 5, 1);
    assert(aligned[0] == 0 && aligned[1] == 0 && aligned[2] == 6 && aligned[3] == 5);
    uint8_t blocks[64]; for (int i = 0; i < 64; ++i) blocks[i] = (uint8_t)i;
    assert(h5r_upload_merge(&p, aligned, 8, 0, blocks, 32, NULL, 0) == 1);
    assert(p.pitch == 16 && p.data[15] == 15 && p.data[16] == 32);
    free(p.data); memset(&p, 0, sizeof p);
    uint32_t huge[4] = {0, 0, 65536, 65536};
    assert(h5r_upload_merge(&p, huge, 0, 4, blocks, 16, NULL, 0) == 0);
    uint32_t extreme[4] = {0, 0, UINT32_MAX, UINT32_MAX};
    h5r_upload_bounds(aligned, extreme, 6, 5, 1);
    assert(aligned[2] == 6 && aligned[3] == 5);
    puts("PASS owned upload staging: latest write, union gaps, temporary lifetime, DXT edge blocks, memory bound");
    return 0;
}
'''
        compile_probe('gles_upload_coalescing', harness, {'h5r_upload_rect.h': header})

    def test_consumer_and_lifetime_boundaries(self):
        objects = (ROOT / 'android/render/h5r_objects.c').read_text(encoding='utf8')
        gles = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        draw = (ROOT / 'android/render/h5r_draw.c').read_text(encoding='utf8')
        stage = draw[draw.index('h5r_image *h5r_stage_image'):draw.index('int h5r_targets')]
        self.assertLess(stage.index('h5r_texture_flush_uploads(t)'), stage.index('h5r_xt_sample'))
        self.assertLess(stage.index('h5r_texture_flush_uploads(t)'), stage.index('h5r_texture_generate_mips'))
        for start, end in [('static void texture_set_storage', '/* A volume'),
                           ('static void texture_destroy', 'h5r_texture *h5r_texture_new')]:
            body = objects[objects.index(start):objects.index(end, objects.index(start))]
            self.assertLess(body.index('texture_pending_finish(t, 0)'), body.index('image_destroy'))
        for name, consumer in [('gl_image_read', 'glReadPixels'), ('gl_blit', 'glBlitFramebuffer'),
                               ('gl_image_mips', 'glGenerateMipmap'), ('gl_filter', 'filter_pass')]:
            begin = gles.index('static ', gles.rfind('\n', 0, gles.index('static int ' + name) if 'static int ' + name in gles else gles.index('static void ' + name)))
            body = gles[begin:gles.index('\n}', begin)]
            self.assertIn('h5r_image_flush_uploads(', body)
            self.assertLess(body.index('h5r_image_flush_uploads('), body.index(consumer))
        present = gles[gles.index('static void gl_present'):gles.index('static void gl_present')+700]
        self.assertIn('h5r_flush_uploads();', present)
        self.assertIn('X(texture_upload)', gles)
        self.assertIn('gles-upload-coalesce', gles)
        self.assertNotIn('gles-upload-immediate', gles)
        self.assertIn('strstr(renderer, "Mali") && coalesce', gles)
        self.assertIn('!h5q_active', gles[gles.index('/* Upload coalescing'):gles.index('/* Upload coalescing')+1200])
        self.assertIn('p->face == face && p->level == level', objects)
        self.assertIn('t->img.native && (x || y || w != lw || h != lh', objects)
        self.assertIn('h5r_discard_uploads();', gles)

    def test_production_queue_flush_and_drop(self):
        objects = (ROOT / 'android/render/h5r_objects.c').read_text(encoding='utf8')
        queue = objects[objects.index('/* Pending copies belong'):objects.index("/* The GPU storage of a texture")]
        harness = r'''
#include <assert.h>
#include <stdio.h>
#include "h5r_upload_rect.h"
#define D3DRTYPE_VOLUMETEXTURE 4
typedef struct d3d_format { uint32_t bits, block_bytes; } d3d_format;
typedef struct d3d_native_format { uint32_t size; } d3d_native_format;
typedef struct h5r_image { const d3d_native_format *native; uint32_t width, height; int autogen; } h5r_image;
typedef struct h5r_texture {
    uint32_t rtype, levels, *sysmem;
    const d3d_format *fmt;
    h5r_image img;
    struct h5r_pending_upload *uploads;
    struct h5r_texture *upload_next;
    int mips_dirty;
} h5r_texture;
static uint8_t guest[1024];
#define GPTR(mem) (guest + (mem))
static uint32_t d3d_native_size(const d3d_native_format *f, uint32_t w, uint32_t h) {
    (void)w; (void)h; return f->size;
}
static uint32_t d3d_format_pitch(const d3d_format *f, uint32_t w) {
    return f->block_bytes ? (w + 3) / 4 * f->block_bytes : w * f->bits / 8;
}
static uint32_t d3d_format_rows(const d3d_format *f, uint32_t h) { return f->block_bytes ? (h + 3) / 4 : h; }
static void h5r_level_size(const h5r_image *img, uint32_t level, uint32_t *w, uint32_t *h, void *depth) {
    (void)depth; *w = img->width >> level; *h = img->height >> level;
    if (!*w) *w = 1; if (!*h) *h = 1;
}
void h5r_flush_uploads(void);
/*QUEUE*/
static unsigned calls, seen_faces, seen_levels, first_byte;
static void texture_upload_rect_now(h5r_texture *t, uint32_t face, uint32_t level,
    uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t *data, uint32_t pitch) {
    (void)t; (void)x; (void)y; (void)w; (void)h; (void)pitch;
    ++calls; seen_faces |= 1u << face; seen_levels |= 1u << level; first_byte = data[0];
}
int main(void) {
    const d3d_format plain = {8, 0}, dxt = {4, 8};
    uint32_t mem[4] = {128, 256, 384, 512};
    h5r_texture t = {0}, other = {0};
    t.rtype = 1; t.levels = 2; t.fmt = &plain; t.sysmem = mem;
    t.img.width = t.img.height = 8; t.img.autogen = 1;
    other = t; other.sysmem = NULL;
    memset(guest, 7, sizeof guest);
    assert(!texture_defer_upload(&t, 0, 0, 0, 0, 2, 2, guest + 128, 8));
    h5r_upload_coalescing = 1;
    assert(texture_defer_upload(&t, 0, 0, 0, 0, 2, 2, guest + 128, 8));
    assert(texture_defer_upload(&t, 0, 0, 4, 0, 2, 2, guest + 132, 8));
    assert(t.uploads && !t.uploads->next && t.uploads->rows.rect[2] == 6 && t.mips_dirty);
    assert(texture_defer_upload(&t, 1, 1, 0, 0, 2, 2, guest + 256, 4));
    assert(texture_defer_upload(&other, 0, 0, 0, 0, 2, 2, guest, 8));
    memset(guest, 99, sizeof guest); /* guest/lock mutation cannot change queued bytes */
    h5r_image_flush_uploads(&t.img);
    assert(calls == 2 && first_byte == 7 && seen_faces == 3 && seen_levels == 3);
    assert(!t.uploads && other.uploads);
    h5r_texture_flush_uploads(&t); assert(calls == 2);
    h5r_flush_uploads(); assert(calls == 3 && !upload_textures && !upload_staged_bytes);
    /* GPU-only disjoint writes cannot fabricate the untouched gap. */
    assert(texture_defer_upload(&other, 0, 0, 0, 0, 2, 2, guest, 8));
    assert(texture_defer_upload(&other, 0, 0, 4, 0, 2, 2, guest + 4, 8));
    assert(calls == 4 && other.uploads->rows.rect[0] == 4);
    texture_pending_finish(&other, 0); assert(calls == 4 && !upload_staged_bytes);
    const d3d_native_format native = {16};
    t.fmt = &dxt; t.img.native = &native;
    assert(texture_defer_upload(&t, 0, 0, 0, 0, 8, 8, guest, 16));
    assert(upload_staged_bytes == 16);
    assert(!texture_defer_upload(&t, 0, 0, 0, 0, 4, 4, guest, 8));
    assert(t.uploads && upload_staged_bytes == 16); /* invalid native write ignored by immediate path */
    h5r_discard_uploads(); assert(calls == 4 && !upload_textures && !upload_staged_bytes);
    t.img.native = NULL; t.fmt = &plain;
    assert(texture_defer_upload(&t, 0, 0, 0, 0, 2, 2, guest, 8));
    h5r_flush_uploads(); assert(calls == 5 && !upload_staged_bytes);
    puts("PASS production upload queue: face/level separation, read flush, Present drain, gap boundary, drop/reuse, native slots");
    return 0;
}
'''.replace('/*QUEUE*/', queue)
        compile_probe('gles_upload_queue', harness, {
            'h5r_upload_rect.h': (ROOT / 'android/render/h5r_upload_rect.h').read_text(encoding='utf8'),
        })

    def test_conservative_storage_rename(self):
        source = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        begin = source.index('static int gl_upload_can_orphan(')
        policy = source[begin:source.index('\n}', begin)+2]
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#define GL_TEXTURE_2D 2
typedef struct h5r_image {
    uint32_t levels, width, height;
    int render_target, depth_stencil;
    uint64_t bytes;
} h5r_image;
typedef struct gl_tex { unsigned target; uint64_t sampled_frame; } gl_tex;
static int h5r_upload_coalescing = 1;
static struct { uint64_t frame, completed; } G;
/*POLICY*/
int main(void) {
    h5r_image img = {1, 16, 8, 0, 0, 512};
    gl_tex t = {GL_TEXTURE_2D, 5};
    G.frame = 4;
    assert(gl_upload_can_orphan(&img, &t, 0, 0, 0, 16, 8, 1));
    assert(!gl_upload_can_orphan(&img, &t, 0, 0, 0, 8, 8, 1));
    assert(!gl_upload_can_orphan(&img, &t, 0, 1, 0, 16, 8, 1));
    assert(!gl_upload_can_orphan(&img, &t, 1, 0, 0, 16, 8, 1));
    assert(!gl_upload_can_orphan(&img, &t, 0, 0, 0, 16, 8, 2));
    img.levels = 2; assert(!gl_upload_can_orphan(&img, &t, 0, 0, 0, 16, 8, 1));
    img.levels = 1; img.render_target = 1;
    assert(!gl_upload_can_orphan(&img, &t, 0, 0, 0, 16, 8, 1));
    img.render_target = 0; img.depth_stencil = 1;
    assert(!gl_upload_can_orphan(&img, &t, 0, 0, 0, 16, 8, 1));
    img.depth_stencil = 0; img.bytes = (8u << 20) + 1u;
    assert(!gl_upload_can_orphan(&img, &t, 0, 0, 0, 16, 8, 1));
    img.bytes = 512; t.target = 3;
    assert(!gl_upload_can_orphan(&img, &t, 0, 0, 0, 16, 8, 1));
    t.target = GL_TEXTURE_2D; t.sampled_frame = 4; G.completed = 3;
    assert(!gl_upload_can_orphan(&img, &t, 0, 0, 0, 16, 8, 1));
    G.completed = 2; /* a previous frame's draw is also still in flight */
    assert(gl_upload_can_orphan(&img, &t, 0, 0, 0, 16, 8, 1));
    G.frame = 0; t.sampled_frame = 0;
    assert(!gl_upload_can_orphan(&img, &t, 0, 0, 0, 16, 8, 1));
    G.frame = 4; t.sampled_frame = 5; h5r_upload_coalescing = 0;
    assert(!gl_upload_can_orphan(&img, &t, 0, 0, 0, 16, 8, 1));
    puts("PASS storage rename: unfinished draws, complete single level, 2D only, bounded bytes, no RT/depth, immediate opt-out");
    return 0;
}
'''.replace('/*POLICY*/', policy)
        compile_probe('gles_upload_orphan', harness, {})
        begin = source.index('static void gl_image_upload(')
        body = source[begin:source.index('\n}', begin)]
        self.assertLess(body.index('if (gl_image_create(d, &next))'), body.index('gl_image_destroy(d, img)'))
        self.assertLess(body.index('img->backend = next.backend'), body.index('bind_scratch(t)'))
