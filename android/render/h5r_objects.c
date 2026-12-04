/* Direct3D 9 resources of the native renderers: surfaces, textures, vertex and
 * index buffers, vertex declarations, shaders, queries, state blocks and the
 * swap chain. The semantics follow the Direct3D 9 -> GLES layer
 * (android/host/d3d9_resource.c), which the engine was verified against:
 * surfaces of a texture share its reference count, MANAGED textures keep a
 * guest copy of every level, a lock of a GPU-only surface starts from its GPU
 * contents, the engine's DDS loader may switch a DXT texture to the
 * launcher's converted blocks (texture_native.c), whole NOOVERWRITE locks of
 * a pooled buffer keep page granularity and the draws upload the pages they
 * read. Everything runs on the thread that calls Direct3D: the backends need
 * no render thread. */
#include "h5r_internal.h"
#include "h5r_upload_rect.h"
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <time.h>

/* ================================================================ helpers */
static void *host_or_null(uint32_t guest) { return guest ? void_com_host(guest) : NULL; }

void h5r_ref_set(void **slot, void *object)
{
    if (*slot == object) return;
    if (object) void_com_addref((void_com_object *)object);
    if (*slot) void_com_release((void_com_object *)*slot);
    *slot = object;
}

void h5r_state_release(d3d_state *state)
{
    for (int i = 0; i < 20; ++i) h5r_ref_set(&state->textures[i], NULL);
    for (int i = 0; i < 16; ++i) h5r_ref_set(&state->streams[i], NULL);
    h5r_ref_set(&state->indices, NULL);
    h5r_ref_set(&state->decl, NULL);
    h5r_ref_set(&state->vs, NULL);
    h5r_ref_set(&state->ps, NULL);
}

/* The guest rows of a rect of guest-layout memory in the GPU layout the backend
 * stores: d3d_format_convert (DXT decoded, 16-bit layouts rotated, render
 * targets' BGRA swapped), R8G8B8 widened to four bytes. *owned frees it. */
static const void *gpu_rows(const h5r_image *img, const uint8_t *src, uint32_t w, uint32_t h, uint32_t pitch,
    void **owned, uint32_t *out_pitch)
{
    size_t size;
    uint32_t bw, bh, bb;
    /* ETC2 storage of a DXT texture: decode, then encode. This is before the block
     * passthrough, which would upload the game's DXT bytes as if they were ETC2. */
    if (!img->native && img->gpu == H5R_GPU_ETC2_RGBA && img->fmt &&
        (img->fmt->conv == CONV_DXT1 || img->fmt->conv == CONV_DXT3 || img->fmt->conv == CONV_DXT5)) {
        void *decoded = NULL;
        size_t decoded_size = 0;
        const uint8_t *rgba = (const uint8_t *)d3d_format_convert(img->fmt, src, w, h, pitch, &decoded, &decoded_size, 0);
        bw = (w + 3) / 4;
        bh = (h + 3) / 4;
        uint8_t *out = (rgba && w && h) ? (uint8_t *)malloc((size_t)bw * bh * 16) : NULL;
        int ok = out && h5r_store_etc2_rgba(rgba, w, h, w * 4, out);
        free(decoded);
        if (!ok) { free(out); out = NULL; }
        *owned = out;
        *out_pitch = bw * 16;
        return out ? out : src;
    }
    if (!img->native && h5r_gpu_block(img->gpu, &bw, &bh, &bb)) {
        /* The game's DXT blocks as they are (H5R_GPU_BC*): the backends take tight block rows. */
        uint32_t row = (w + bw - 1) / bw * bb, rows = (h + bh - 1) / bh;
        *out_pitch = row;
        if (pitch == row || rows < 2) return src;
        uint8_t *tight = (uint8_t *)malloc((size_t)row * rows);
        for (uint32_t r = 0; tight && r < rows; ++r) memcpy(tight + (size_t)r * row, src + (size_t)r * pitch, row);
        *owned = tight;
        return tight ? tight : src;
    }
    const void *data = d3d_format_convert(img->fmt, src, w, h, pitch, owned, &size, img->render_target);
    if (img->d3dfmt == 20) {                           /* R8G8B8: three bytes B,G,R -> four */
        const uint8_t *in = (const uint8_t *)data;
        uint8_t *out = (uint8_t *)malloc((size_t)w * h * 4 + 4);
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                const uint8_t *p = in + ((size_t)y * w + x) * 3;
                uint8_t *q = out + ((size_t)y * w + x) * 4;
                q[0] = p[0]; q[1] = p[1]; q[2] = p[2]; q[3] = 255;
            }
        free(*owned);
        *owned = out;
        *out_pitch = w * 4;
        return out;
    }
    uint32_t bpp = img->fmt->gl_bits / 8;
    int conv = img->render_target && (img->d3dfmt == 21 || img->d3dfmt == 22) ? CONV_BGRA_TO_RGBA : img->fmt->conv;
    *out_pitch = conv == CONV_NONE ? d3d_format_pitch(img->fmt, w) : w * (bpp ? bpp : 4);
    return data;
}

/* ================================================================ surfaces */
static void_com_class surface_class;
static h5r_device *device_of(h5r_device *d) { return d ? d : h5r_dev; }

static void surface_destroy(void_com_object *o)
{
    h5r_surface *s = (h5r_surface *)o;
    if (s->sysmem) void_gfree(s->sysmem);
    if (s->has_gpu && h5r_dev && h5r_dev->be) h5r_dev->be->image_destroy(h5r_dev, &s->img);
    free(s);
}

h5r_surface *h5r_surface_new(h5r_device *d, uint32_t w, uint32_t h, uint32_t format, uint32_t usage, uint32_t pool,
    uint32_t multisample)
{
    h5r_surface *s = (h5r_surface *)calloc(1, sizeof *s);
    s->dev = d;
    s->width = w ? w : 1; s->height = h ? h : 1;
    s->format = format; s->usage = usage; s->pool = pool; s->multisample = multisample;
    s->fmt = d3d_format_find(format);
    s->pitch = s->fmt ? d3d_format_pitch(s->fmt, s->width) : s->width * 4;
    void_com_wrap(&s->com, &surface_class, 0);
    s->com.destroy = surface_destroy;
    if (pool == D3DPOOL_SYSTEMMEM || pool == D3DPOOL_SCRATCH) {
        s->sysmem = void_galloc(s->pitch * (s->fmt ? d3d_format_rows(s->fmt, s->height) : s->height));
    } else if (s->fmt && s->fmt->internal) {
        /* Standalone GPU surfaces are stored like render targets. */
        uint32_t as = usage | (s->fmt->depth ? 0 : D3DUSAGE_RENDERTARGET);
        if (h5r_image_describe(&s->img, H5R_TEX_2D, s->width, s->height, 1, 1, format, as, NULL)) {
            s->img.samples = multisample > 1 ? multisample : 0;
            s->has_gpu = d->be->image_create(d, &s->img);
        }
        if (!s->has_gpu) H5R_LOG("surface %ux%u format %u usage %X: no GPU storage", s->width, s->height, format, usage);
    }
    return s;
}

static void_com_object *refcount_owner(h5r_surface *s) { return s->container ? &s->container->com : &s->com; }
void_com_object *h5r_surface_owner(h5r_surface *s) { return refcount_owner(s); }

int h5r_is_surface(uint32_t guest)
{
    return guest && ((void_com_object *)void_com_host(guest))->cls == &surface_class;
}

/* The attachment a surface stands for (its texture's level and face). */
int h5r_surface_target(h5r_surface *s, h5r_target *out)
{
    memset(out, 0, sizeof *out);
    if (!s) return 0;
    if (s->container) {
        if (!s->container->has_gpu) return 0;
        out->img = &s->container->img;
        out->face = s->face;
        out->level = s->level;
        return 1;
    }
    if (!s->has_gpu) return 0;
    out->img = &s->img;
    return 1;
}

#define SURF ((h5r_surface *)void_com_host(THIS_))
COM_METHOD(surf, QueryInterface, 3)
{
    h5r_surface *s = SURF;
    if (void_guid_equal(ARG(1), IID_IDirect3DSurface9) || void_guid_equal(ARG(1), IID_IDirect3DResource9) ||
        void_guid_equal(ARG(1), IID_IUnknown)) {
        void_com_addref(refcount_owner(s));
        MEM32(ARG(2)) = THIS_;
        return 0;
    }
    MEM32(ARG(2)) = 0;
    return E_NOINTERFACE_;
}
COM_METHOD(surf, AddRef, 1) { return void_com_addref(refcount_owner(SURF)); }
COM_METHOD(surf, Release, 1) { return void_com_release(refcount_owner(SURF)); }
COM_METHOD(surf, GetDevice, 2)
{
    h5r_surface *s = SURF;
    void_com_addref(&s->dev->com);
    MEM32(ARG(1)) = s->dev->com.guest;
    return D3D_OK;
}
COM_METHOD(surf, SetPrivateData, 5) { return D3D_OK; }
COM_METHOD(surf, GetPrivateData, 4) { return D3DERR_NOTFOUND; }
COM_METHOD(surf, FreePrivateData, 2) { return D3D_OK; }
COM_METHOD(surf, SetPriority, 2) { return 0; }
COM_METHOD(surf, GetPriority, 1) { return 0; }
COM_METHOD(surf, PreLoad, 1) { return 0; }
COM_METHOD(surf, GetType, 1) { return D3DRTYPE_SURFACE; }
COM_METHOD(surf, GetContainer, 3)
{
    h5r_surface *s = SURF;
    if (s->container) {
        void_com_addref(&s->container->com);
        MEM32(ARG(2)) = s->container->com.guest;
    } else {
        void_com_addref(&s->dev->com);
        MEM32(ARG(2)) = s->dev->com.guest;
    }
    return D3D_OK;
}
COM_METHOD(surf, GetDesc, 2)
{
    h5r_surface *s = SURF;
    uint32_t d = ARG(1);
    MEM32(d) = s->format; MEM32(d + 4) = D3DRTYPE_SURFACE; MEM32(d + 8) = s->usage; MEM32(d + 12) = s->pool;
    MEM32(d + 16) = s->ms_type; MEM32(d + 20) = s->ms_quality; MEM32(d + 24) = s->width; MEM32(d + 28) = s->height;
    return D3D_OK;
}

/* Guest storage that backs a lock: persistent for SYSTEMMEM/SCRATCH and
 * MANAGED textures (D3D keeps their system copy too), temporary otherwise. */
static uint32_t surface_storage(h5r_surface *s, int *persistent)
{
    *persistent = 1;
    if (s->sysmem) return s->sysmem;
    if (s->container) {
        h5r_texture *t = s->container;
        uint32_t index = s->face * t->levels + s->level;
        if (t->sysmem) {
            if (!t->sysmem[index]) t->sysmem[index] = void_galloc(s->pitch * d3d_format_rows(s->fmt, s->height));
            return t->sysmem[index];
        }
    }
    *persistent = 0;
    return void_galloc(s->pitch * d3d_format_rows(s->fmt, s->height));
}

/* ------------------------------------------------------------ uploads */
/* Pending copies belong to the texture, never to a LockRect allocation.
 * Only inline Mali GLES opts in. Other backends and the submit FIFO retain
 * their immediate paths. Each texture is linked only while it has dirty levels. */
typedef struct h5r_pending_upload {
    struct h5r_pending_upload *next;
    uint32_t face, level;
    h5r_upload_rect rows;
} h5r_pending_upload;

int h5r_upload_coalescing;
static h5r_texture *upload_textures;
static size_t upload_staged_bytes;

static void
texture_upload_rect_now(h5r_texture *t, uint32_t face, uint32_t level,
    uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t *data, uint32_t pitch);

static size_t upload_size(h5r_texture *t, const h5r_pending_upload *p)
{
    if (t->img.native) return d3d_native_size(t->img.native, p->rows.rect[2], p->rows.rect[3]);
    return (size_t)p->rows.pitch * d3d_format_rows(t->fmt, p->rows.rect[3] - p->rows.rect[1]);
}

static void texture_pending_finish(h5r_texture *t, int flush)
{
    if (!t->uploads) return;
    h5r_texture **link = &upload_textures;
    while (*link && *link != t) link = &(*link)->upload_next;
    if (*link) *link = t->upload_next;
    t->upload_next = NULL;
    h5r_pending_upload *p = t->uploads;
    t->uploads = NULL; /* detach before upload, including any backend callbacks */
    while (p) {
        h5r_pending_upload *next = p->next;
        upload_staged_bytes -= upload_size(t, p);
        uint32_t *r = p->rows.rect;
        if (flush) texture_upload_rect_now(t, p->face, p->level, r[0], r[1], r[2] - r[0], r[3] - r[1],
            p->rows.data, p->rows.pitch);
        free(p->rows.data);
        free(p);
        p = next;
    }
}

void h5r_texture_flush_uploads(h5r_texture *t) { texture_pending_finish(t, 1); }

/* Called before a backend reads OR writes an image. Writes must follow older
 * CPU updates too, otherwise a later Present could overwrite a GPU copy/draw. */
void h5r_image_flush_uploads(h5r_image *img)
{
    for (h5r_texture *t = upload_textures; t; t = t->upload_next)
        if (&t->img == img) { h5r_texture_flush_uploads(t); return; }
}

void h5r_flush_uploads(void)
{
    while (upload_textures) h5r_texture_flush_uploads(upload_textures);
}

void h5r_discard_uploads(void)
{
    while (upload_textures) texture_pending_finish(upload_textures, 0);
}

static int texture_defer_upload(h5r_texture *t, uint32_t face, uint32_t level, uint32_t x, uint32_t y,
    uint32_t w, uint32_t h, const uint8_t *data, uint32_t pitch)
{
    if (!h5r_upload_coalescing || t->rtype == D3DRTYPE_VOLUMETEXTURE) return 0;
    uint32_t lw, lh;
    h5r_level_size(&t->img, level, &lw, &lh, NULL);
    uint32_t r[4] = { x, y, x + w, y + h };
    /* Converted ETC2/ASTC slots contain a whole level, not guest-layout rows. */
    uint32_t native_size = t->img.native ? d3d_native_size(t->img.native, lw, lh) : 0;
    if (t->img.native && (x || y || w != lw || h != lh ||
        native_size > d3d_format_pitch(t->fmt, lw) * d3d_format_rows(t->fmt, lh))) return 0;
    /* Bound staging during loading; huge individual levels keep the old path. */
    size_t incoming = native_size ? native_size : (size_t)d3d_format_pitch(t->fmt, w) * d3d_format_rows(t->fmt, h);
    if (incoming > (8u << 20)) { h5r_texture_flush_uploads(t); return 0; }
    if (upload_staged_bytes + incoming > (32u << 20)) h5r_flush_uploads();
    h5r_pending_upload *p;
    for (p = t->uploads; p; p = p->next) if (p->face == face && p->level == level) break;
    int fresh = !p;
    if (fresh) {
        p = (h5r_pending_upload *)calloc(1, sizeof *p);
        if (!p) { h5r_texture_flush_uploads(t); return 0; }
        p->face = face; p->level = level;
    }
    size_t old_size = fresh ? 0 : upload_size(t, p);
    int ok;
    if (t->img.native) {
        uint8_t *copy = (uint8_t *)malloc(native_size);
        ok = copy != NULL;
        if (copy) {
            memcpy(copy, data, native_size);
            free(p->rows.data); p->rows.data = copy; p->rows.pitch = pitch;
            memcpy(p->rows.rect, r, sizeof r);
        }
    } else {
        const uint8_t *full = NULL;
        uint32_t full_pitch = d3d_format_pitch(t->fmt, lw);
        uint32_t mem = t->sysmem ? t->sysmem[face * t->levels + level] : 0;
        /* Only this exact system copy can supply untouched union gaps. A
         * temporary GPU-only lock may have uninitialised bytes outside its rect. */
        size_t offset = t->fmt->block_bytes ? (size_t)(y / 4) * pitch + (x / 4) * t->fmt->block_bytes :
            (size_t)y * pitch + x * (t->fmt->bits / 8);
        if (mem && data == (const uint8_t *)GPTR(mem) + offset) full = (const uint8_t *)GPTR(mem);
        ok = h5r_upload_merge(&p->rows, r, t->fmt->block_bytes, t->fmt->bits / 8, data, pitch, full, full_pitch);
    }
    if (ok <= 0) {
        if (fresh) free(p);
        h5r_texture_flush_uploads(t);
        /* A gap in temporary partial writes is a real flush boundary. */
        if (ok < 0) return texture_defer_upload(t, face, level, x, y, w, h, data, pitch);
        return 0;
    }
    upload_staged_bytes += upload_size(t, p) - old_size;
    if (fresh) {
        if (!t->uploads) { t->upload_next = upload_textures; upload_textures = t; }
        p->next = t->uploads; t->uploads = p;
    }
    if (level == 0 && t->img.autogen) t->mips_dirty = 1;
    return 1;
}

/* The GPU storage of a texture is made again for converted blocks (`native`)
 * or for its D3D format (NULL); its levels' contents are refilled by the
 * caller (the loader locks every level). */
static void texture_set_storage(h5r_texture *t, const d3d_native_format *native)
{
    if (t->img.native == native) return;
    if (t->rtype != D3DRTYPE_TEXTURE && t->rtype != D3DRTYPE_CUBETEXTURE) return;
    texture_pending_finish(t, 0); /* old-format bytes cannot reach replacement storage */
    t->mips_dirty = 0;
    /* A SYSTEMMEM/SCRATCH texture still owns the format of its block slots.
     * UpdateTexture must carry that format to the GPU copy, as d3d9_resource.c did. */
    if (!t->has_gpu) { t->img.native = native; return; }
    h5r_device *d = t->dev;
    h5r_image next;
    if (!h5r_image_describe(&next, t->img.kind, t->width, t->height, 1, t->levels, t->format, t->usage, native)) return;
    d->be->image_destroy(d, &t->img);
    t->img = next;
    t->has_gpu = d->be->image_create(d, &t->img);
    t->native_logged = 0;
}

/* A volume's slices travel together: converted one by one into one buffer. */
static void volume_upload(h5r_texture *t, uint32_t level, const uint8_t *data, uint32_t pitch)
{
    uint32_t w, h, slices;
    h5r_level_size(&t->img, level, &w, &h, &slices);
    uint32_t slice_bytes = pitch * d3d_format_rows(t->fmt, h);
    uint8_t *joined = NULL;
    uint32_t row = 0;
    for (uint32_t z = 0; z < slices; ++z) {
        void *owned = NULL;
        const void *rows = gpu_rows(&t->img, data + (size_t)z * slice_bytes, w, h, pitch, &owned, &row);
        if (!joined) joined = (uint8_t *)malloc((size_t)row * h * slices);
        if (joined) memcpy(joined + (size_t)z * row * h, rows, (size_t)row * h);
        free(owned);
    }
    if (joined) t->dev->be->image_upload(t->dev, &t->img, 0, level, 0, 0, w, h, slices, joined, row, row * h);
    t->dev->upload_bytes += (uint64_t)row * h * slices;
    t->dev->upload_texture += (uint64_t)row * h * slices;
    free(joined);
}

static void texture_upload_rect_now(h5r_texture *t, uint32_t face, uint32_t level, uint32_t x, uint32_t y, uint32_t w,
    uint32_t h, const uint8_t *data, uint32_t pitch)
{
    if (!t->has_gpu || !w || !h) return;
    h5r_device *d = t->dev;
    if (t->rtype == D3DRTYPE_VOLUMETEXTURE) { volume_upload(t, level, data, pitch); return; }
    if (t->img.native) {
        uint32_t lw, lh;
        h5r_level_size(&t->img, level, &lw, &lh, NULL);
        uint32_t size = d3d_native_size(t->img.native, lw, lh);
        if (x || y || w != lw || h != lh || size > d3d_format_pitch(t->fmt, lw) * d3d_format_rows(t->fmt, lh)) {
            if (!t->native_logged++)
                H5R_LOG("converted %ux%u texture: write %ux%u at %u,%u of level %u ignored", t->width, t->height, w, h, x, y, level);
            return;
        }
        /* The level's slot starts with the converted blocks (texture_native.c). */
        d->be->image_upload(d, &t->img, face, level, 0, 0, lw, lh, 1, data, h5r_gpu_pitch(&t->img, lw), 0);
        d->upload_bytes += size;
        d->upload_texture += size;
        return;
    }
    void *owned = NULL;
    uint32_t row = h5r_gpu_pitch(&t->img, w);
    int queued = d->be->try_image_upload_guest &&
        d->be->try_image_upload_guest(d, &t->img, face, level, x, y, w, h, data, pitch);
    if (!queued) {
        const void *rows = gpu_rows(&t->img, data, w, h, pitch, &owned, &row);
        d->be->image_upload(d, &t->img, face, level, x, y, w, h, 1, rows, row, 0);
    }
    d->upload_bytes += (uint64_t)row * h;
    d->upload_texture += (uint64_t)row * h;
    free(owned);
    if (level == 0 && t->img.autogen) t->mips_dirty = 1;
}

static void texture_upload_rect(h5r_texture *t, uint32_t face, uint32_t level, uint32_t x, uint32_t y, uint32_t w,
    uint32_t h, const uint8_t *data, uint32_t pitch)
{
    if (!t->has_gpu || !w || !h) return;
    if (!texture_defer_upload(t, face, level, x, y, w, h, data, pitch))
        texture_upload_rect_now(t, face, level, x, y, w, h, data, pitch);
}

void h5r_surface_upload_rect(h5r_surface *s, uint32_t mem, const uint32_t *rect)
{
    if (!s->fmt) return;
    uint32_t aligned[4];
    h5r_upload_bounds(aligned, rect, s->width, s->height, s->fmt->block_bytes != 0);
    uint32_t x0 = aligned[0], y0 = aligned[1], x1 = aligned[2], y1 = aligned[3];
    if (x1 <= x0 || y1 <= y0) return;
    uint32_t offset = s->fmt->block_bytes ? (y0 / 4) * s->pitch + (x0 / 4) * s->fmt->block_bytes
                                          : y0 * s->pitch + x0 * (s->fmt->bits / 8);
    const uint8_t *data = (const uint8_t *)GPTR(mem + offset);
    if (s->container) {
        h5r_texture *t = s->container;
        if (t->rtype == D3DRTYPE_VOLUMETEXTURE) volume_upload(t, s->level, (const uint8_t *)GPTR(mem), s->pitch);
        else texture_upload_rect(t, s->face, s->level, x0, y0, x1 - x0, y1 - y0, data, s->pitch);
    } else if (s->has_gpu && !s->fmt->depth) {
        void *owned = NULL;
        uint32_t row;
        const void *rows = gpu_rows(&s->img, data, x1 - x0, y1 - y0, s->pitch, &owned, &row);
        s->dev->be->image_upload(s->dev, &s->img, 0, 0, x0, y0, x1 - x0, y1 - y0, 1, rows, row, 0);
        free(owned);
    }
}

/* GPU contents of a surface into guest memory of `dst_format` (its own
 * format: a lock, GetRenderTargetData). RGBA8 storage is swapped to the
 * D3D byte order; other layouts are copied as they are stored. */
int h5r_read_surface(h5r_surface *src, uint32_t dst_mem, uint32_t dst_pitch, uint32_t dst_format)
{
    h5r_target t;
    if (!h5r_surface_target(src, &t) || !src->fmt || src->fmt->block_bytes || src->fmt->depth) return 0;
    h5r_device *d = src->dev;
    h5r_xt_flush(d);
    if (src == d->backbuffer) h5r_ui_resolve(d);   /* the interface drawn so far is part of it */
    h5r_image *img = t.img;
    if (img->native) return 0;
    uint32_t w = src->width, h = src->height;
    uint32_t row = h5r_gpu_pitch(img, w);
    uint8_t *px = (uint8_t *)malloc((size_t)row * h + 16);
    uint32_t rect[4] = { 0, 0, w, h };
    if (!px || !d->be->image_read(d, img, t.face, t.level, rect, px, row)) { free(px); return 0; }
    int bgra_out = dst_format == 21 || dst_format == 22;
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t *out = (uint8_t *)GPTR(dst_mem + y * dst_pitch);
        const uint8_t *in = px + (size_t)y * row;
        if (img->gpu == H5R_GPU_RGBA8 && bgra_out) {
            /* Stored RGBA (render targets) or B,G,R,A (uploaded data): what a shader read gives decides. */
            int swapped = img->swizzle[0] == H5R_SW_B;
            for (uint32_t x = 0; x < w; ++x) {
                const uint8_t *p = in + 4 * x;
                uint8_t *q = out + 4 * x;
                if (swapped) { q[0] = p[0]; q[1] = p[1]; q[2] = p[2]; }
                else { q[0] = p[2]; q[1] = p[1]; q[2] = p[0]; }
                q[3] = dst_format == 22 ? 255 : p[3];
            }
        } else {
            uint32_t n = row < dst_pitch ? row : dst_pitch;
            memcpy(out, in, n);
        }
    }
    free(px);
    return 1;
}

COM_METHOD(surf, LockRect, 4)
{
    h5r_surface *s = SURF;
    uint32_t out = ARG(1), rect = ARG(2), flags = ARG(3);
    if (s->locked || !s->fmt) return D3DERR_INVALIDCALL;
    int persistent;
    uint32_t mem = surface_storage(s, &persistent);
    s->lock_mem = mem;
    s->lock_flags = flags;
    s->locked = persistent ? 1 : 2;
    uint32_t x = 0, y = 0;
    s->lock_whole = !rect;
    if (rect) {
        x = MEM32(rect); y = MEM32(rect + 4);
        for (int i = 0; i < 4; ++i) s->lock_rect[i] = MEM32(rect + 4u * (uint32_t)i);
    } else {
        s->lock_rect[0] = s->lock_rect[1] = 0; s->lock_rect[2] = s->width; s->lock_rect[3] = s->height;
    }
    /* Reading a GPU-only surface: it starts from its GPU contents. */
    if (!persistent && !(flags & D3DLOCK_DISCARD) && !s->fmt->block_bytes && !s->fmt->depth)
        h5r_read_surface(s, mem, s->pitch, s->format);
    if (s->container && s->fmt->block_bytes && !(flags & D3DLOCK_READONLY)) {
        /* The engine's loader fills DXT textures level by level, reusing them
         * (an LRU set): each fill decides what the blocks are. */
        h5r_texture *t = s->container;
        const d3d_native_format *native = NULL;
        if (d3d_native_take(t->width, t->height, t->format, &native)) texture_set_storage(t, native);
        else if (s->level == 0 && t->img.native) texture_set_storage(t, NULL);
    }
    uint32_t offset = s->fmt->block_bytes ? (y / 4) * s->pitch + (x / 4) * s->fmt->block_bytes
                                          : y * s->pitch + x * (s->fmt->bits / 8);
    MEM32(out) = s->pitch;
    MEM32(out + 4) = mem + offset;
    return D3D_OK;
}

COM_METHOD(surf, UnlockRect, 1)
{
    h5r_surface *s = SURF;
    if (!s->locked) return D3DERR_INVALIDCALL;
    if (!(s->lock_flags & D3DLOCK_READONLY) && !s->sysmem) {
        uint32_t whole[4] = { 0, 0, s->width, s->height };
        h5r_surface_upload_rect(s, s->lock_mem, s->lock_whole ? whole : s->lock_rect);
    }
    if (s->locked == 2) void_gfree(s->lock_mem);
    s->locked = 0;
    s->lock_mem = 0;
    return D3D_OK;
}

/* Logical RGBA into a rect of a surface (D3DXLoadSurfaceFromMemory): into its
 * guest copy when it has one, and into its GPU copy when it has one. */
int h5r_surface_write_rgba(h5r_surface *s, const uint32_t *rect, const float *rgba)
{
    if (!s->fmt || s->fmt->block_bytes || s->fmt->depth) return 0;
    uint32_t w = rect[2] - rect[0], h = rect[3] - rect[1], bpp = s->fmt->bits / 8;
    uint32_t mem = s->sysmem;
    if (!mem && s->container && s->container->sysmem) {
        uint32_t index = s->face * s->container->levels + s->level;
        if (!s->container->sysmem[index])
            s->container->sysmem[index] = void_galloc(s->pitch * d3d_format_rows(s->fmt, s->height));
        mem = s->container->sysmem[index];
    }
    int temporary = !mem;
    if (temporary) mem = void_galloc(s->pitch * d3d_format_rows(s->fmt, s->height));
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t *row = (uint8_t *)GPTR(mem + (rect[1] + y) * s->pitch + rect[0] * bpp);
        if (!d3d_format_encode(s->format, rgba + (size_t)y * w * 4, w, row)) {
            if (temporary) void_gfree(mem);
            return 0;
        }
    }
    if (!s->sysmem) h5r_surface_upload_rect(s, mem, rect);
    if (temporary) void_gfree(mem);
    return 1;
}

COM_METHOD(surf, GetDC, 2) { H5R_LOG("IDirect3DSurface9::GetDC unsupported"); return D3DERR_INVALIDCALL; }
COM_METHOD(surf, ReleaseDC, 2) { return D3D_OK; }

static const void_fn surface_methods[] = {
    surf_QueryInterface, surf_AddRef, surf_Release, surf_GetDevice, surf_SetPrivateData, surf_GetPrivateData,
    surf_FreePrivateData, surf_SetPriority, surf_GetPriority, surf_PreLoad, surf_GetType, surf_GetContainer,
    surf_GetDesc, surf_LockRect, surf_UnlockRect, surf_GetDC, surf_ReleaseDC,
};
static void_com_class surface_class = { "IDirect3DSurface9", 17, surface_methods, 0 };

/* ================================================================ textures */
static void_com_class texture_class, cube_class, volume_class;

int h5r_is_texture(uint32_t guest)
{
    if (!guest) return 0;
    void_com_class *c = ((void_com_object *)void_com_host(guest))->cls;
    return c == &texture_class || c == &cube_class || c == &volume_class;
}

static void texture_destroy(void_com_object *o)
{
    h5r_texture *t = (h5r_texture *)o;
    texture_pending_finish(t, 0);
    int n = t->faces * (int)t->levels;
    for (int i = 0; i < n; ++i) {
        if (t->surfaces && t->surfaces[i]) {
            h5r_surface *s = t->surfaces[i];
            s->com.refs = 1;
            s->container = NULL;
            void_com_release(&s->com);
        }
        if (t->sysmem && t->sysmem[i]) void_gfree(t->sysmem[i]);
    }
    free(t->sysmem);
    free(t->surfaces);
    if (h5r_dev && h5r_dev->be) h5r_xt_release_texture(h5r_dev, t);
    if (t->has_gpu && h5r_dev && h5r_dev->be) h5r_dev->be->image_destroy(h5r_dev, &t->img);
    free(t);
}

h5r_texture *h5r_texture_new(h5r_device *d, uint32_t rtype, uint32_t w, uint32_t h, uint32_t depth, uint32_t levels,
    uint32_t usage, uint32_t format, uint32_t pool)
{
    const d3d_format *f = d3d_format_find(format);
    if (!f || !w || !h) return NULL;
    uint32_t full = h5r_mip_levels(w, h, rtype == D3DRTYPE_VOLUMETEXTURE ? depth : 1);
    if (usage & D3DUSAGE_AUTOGENMIPMAP) levels = (levels == 0 || levels > 1) ? full : 1;
    if (!levels || levels > full) levels = full;
    h5r_texture *t = (h5r_texture *)calloc(1, sizeof *t);
    t->dev = d;
    t->rtype = rtype;
    t->width = w; t->height = h; t->depth = depth ? depth : 1;
    t->levels = levels; t->usage = usage; t->format = format; t->pool = pool;
    t->fmt = f;
    t->faces = rtype == D3DRTYPE_CUBETEXTURE ? 6 : 1;
    t->autogen_filter = 2;
    t->surfaces = (h5r_surface **)calloc((size_t)t->faces * levels, sizeof *t->surfaces);
    if (pool == D3DPOOL_MANAGED || pool == D3DPOOL_SYSTEMMEM || pool == D3DPOOL_SCRATCH)
        t->sysmem = (uint32_t *)calloc((size_t)t->faces * levels, sizeof *t->sysmem);
    if (pool != D3DPOOL_SYSTEMMEM && pool != D3DPOOL_SCRATCH && f->internal) {
        int kind = rtype == D3DRTYPE_CUBETEXTURE ? H5R_TEX_CUBE : rtype == D3DRTYPE_VOLUMETEXTURE ? H5R_TEX_3D : H5R_TEX_2D;
        if (h5r_image_describe(&t->img, kind, w, h, t->depth, levels, format, usage, NULL))
            t->has_gpu = d->be->image_create(d, &t->img);
        if (!t->has_gpu) H5R_LOG("texture %ux%u levels %u format %u usage %X: no GPU storage", w, h, levels, format, usage);
    }
    return t;
}

uint32_t h5r_texture_wrap(h5r_texture *t)
{
    void_com_class *cls = t->rtype == D3DRTYPE_CUBETEXTURE ? &cube_class : t->rtype == D3DRTYPE_VOLUMETEXTURE ? &volume_class : &texture_class;
    uint32_t guest = void_com_wrap(&t->com, cls, 0);
    t->com.destroy = texture_destroy;
    return guest;
}

uint32_t h5r_texture_surface(h5r_texture *t, uint32_t face, uint32_t level)
{
    if (level >= t->levels || face >= (uint32_t)t->faces) return 0;
    uint32_t index = face * t->levels + level;
    if (!t->surfaces[index]) {
        h5r_surface *s = (h5r_surface *)calloc(1, sizeof *s);
        s->dev = t->dev;
        uint32_t lw = t->width >> level, lh = t->height >> level;
        s->width = lw ? lw : 1; s->height = lh ? lh : 1;
        s->format = t->format; s->usage = t->usage; s->pool = t->pool;
        s->fmt = t->fmt;
        s->pitch = d3d_format_pitch(t->fmt, s->width);
        s->container = t;
        s->face = face;
        s->level = level;
        void_com_wrap(&s->com, &surface_class, 0);
        s->com.destroy = surface_destroy;
        t->surfaces[index] = s;
    }
    return t->surfaces[index]->com.guest;
}

void h5r_texture_generate_mips(h5r_texture *t)
{
    h5r_texture_flush_uploads(t);
    if (!t->has_gpu || t->levels < 2 || t->img.native) return;
    t->dev->be->image_mips(t->dev, &t->img);
    t->mips_dirty = 0;
}

#define TEX ((h5r_texture *)void_com_host(THIS_))

COM_METHOD(tex, QueryInterface, 3)
{
    h5r_texture *t = TEX;
    /* Each texture kind answers its own interface only: the engine tells 2D,
     * cube and volume textures apart with these queries. */
    const uint8_t *own = t->rtype == D3DRTYPE_CUBETEXTURE ? IID_IDirect3DCubeTexture9
                       : t->rtype == D3DRTYPE_VOLUMETEXTURE ? IID_IDirect3DVolumeTexture9 : IID_IDirect3DTexture9;
    if (void_guid_equal(ARG(1), own) ||
        void_guid_equal(ARG(1), IID_IDirect3DBaseTexture9) || void_guid_equal(ARG(1), IID_IDirect3DResource9) ||
        void_guid_equal(ARG(1), IID_IUnknown)) {
        void_com_addref(&t->com);
        MEM32(ARG(2)) = THIS_;
        return 0;
    }
    MEM32(ARG(2)) = 0;
    return E_NOINTERFACE_;
}
COM_METHOD(tex, AddRef, 1) { return void_com_addref(&TEX->com); }
COM_METHOD(tex, Release, 1) { return void_com_release(&TEX->com); }
COM_METHOD(tex, GetDevice, 2) { h5r_texture *t = TEX; void_com_addref(&t->dev->com); MEM32(ARG(1)) = t->dev->com.guest; return D3D_OK; }
COM_METHOD(tex, SetPrivateData, 5) { return D3D_OK; }
COM_METHOD(tex, GetPrivateData, 4) { return D3DERR_NOTFOUND; }
COM_METHOD(tex, FreePrivateData, 2) { return D3D_OK; }
COM_METHOD(tex, SetPriority, 2) { return 0; }
COM_METHOD(tex, GetPriority, 1) { return 0; }
COM_METHOD(tex, PreLoad, 1) { return 0; }
COM_METHOD(tex, GetType, 1) { return TEX->rtype; }
COM_METHOD(tex, SetLOD, 2)
{
    h5r_texture *t = TEX;
    uint32_t old = t->lod;
    t->lod = ARG(1) < t->levels ? ARG(1) : t->levels - 1;
    return old;
}
COM_METHOD(tex, GetLOD, 1) { return TEX->lod; }
COM_METHOD(tex, GetLevelCount, 1) { h5r_texture *t = TEX; return (t->usage & D3DUSAGE_AUTOGENMIPMAP) ? 1 : t->levels; }
COM_METHOD(tex, SetAutoGenFilterType, 2) { TEX->autogen_filter = ARG(1); return D3D_OK; }
COM_METHOD(tex, GetAutoGenFilterType, 1) { return TEX->autogen_filter; }
COM_METHOD(tex, GenerateMipSubLevels, 1) { h5r_texture_generate_mips(TEX); return 0; }

static uint32_t level_desc(h5r_texture *t, uint32_t level, uint32_t out)
{
    if (level >= t->levels) return D3DERR_INVALIDCALL;
    uint32_t w = t->width >> level, h = t->height >> level;
    MEM32(out) = t->format; MEM32(out + 4) = D3DRTYPE_SURFACE; MEM32(out + 8) = t->usage; MEM32(out + 12) = t->pool;
    MEM32(out + 16) = 0; MEM32(out + 20) = 0; MEM32(out + 24) = w ? w : 1; MEM32(out + 28) = h ? h : 1;
    return D3D_OK;
}

COM_METHOD(tex, GetLevelDesc, 3) { return level_desc(TEX, ARG(1), ARG(2)); }
COM_METHOD(tex, GetSurfaceLevel, 3)
{
    h5r_texture *t = TEX;
    uint32_t s = h5r_texture_surface(t, 0, ARG(1));
    if (!s) return D3DERR_INVALIDCALL;
    void_com_addref(&t->com);
    MEM32(ARG(2)) = s;
    return D3D_OK;
}

/* LockRect on the texture is LockRect on its level surface (through the guest
 * vtable, so the surface's own method runs as for a direct call). */
static uint32_t surface_call(uint32_t surface_guest, int method, int nargs, const uint32_t *args)
{
    uint32_t call_args[4];
    call_args[0] = surface_guest;
    for (int i = 0; i < nargs; ++i) call_args[i + 1] = args[i];
    uint32_t vt = MEM32(surface_guest);
    return void_call_guest(MEM32(vt + 4u * (uint32_t)method), nargs + 1, call_args, 1);
}

COM_METHOD(tex, LockRect, 5)
{
    uint32_t s = h5r_texture_surface(TEX, 0, ARG(1));
    if (!s) return D3DERR_INVALIDCALL;
    uint32_t args[3] = { ARG(2), ARG(3), ARG(4) };
    return surface_call(s, 13, 3, args);
}
COM_METHOD(tex, UnlockRect, 2)
{
    uint32_t s = h5r_texture_surface(TEX, 0, ARG(1));
    if (!s) return D3DERR_INVALIDCALL;
    return surface_call(s, 14, 0, NULL);
}
COM_METHOD(tex, AddDirtyRect, 2) { return D3D_OK; }

static const void_fn texture_methods[] = {
    tex_QueryInterface, tex_AddRef, tex_Release, tex_GetDevice, tex_SetPrivateData, tex_GetPrivateData,
    tex_FreePrivateData, tex_SetPriority, tex_GetPriority, tex_PreLoad, tex_GetType, tex_SetLOD, tex_GetLOD,
    tex_GetLevelCount, tex_SetAutoGenFilterType, tex_GetAutoGenFilterType, tex_GenerateMipSubLevels,
    tex_GetLevelDesc, tex_GetSurfaceLevel, tex_LockRect, tex_UnlockRect, tex_AddDirtyRect,
};
static void_com_class texture_class = { "IDirect3DTexture9", 22, texture_methods, 0 };

COM_METHOD(cube, GetCubeMapSurface, 4)
{
    h5r_texture *t = TEX;
    uint32_t s = h5r_texture_surface(t, ARG(1), ARG(2));
    if (!s) return D3DERR_INVALIDCALL;
    void_com_addref(&t->com);
    MEM32(ARG(3)) = s;
    return D3D_OK;
}
COM_METHOD(cube, LockRect, 6)
{
    uint32_t s = h5r_texture_surface(TEX, ARG(1), ARG(2));
    if (!s) return D3DERR_INVALIDCALL;
    uint32_t args[3] = { ARG(3), ARG(4), ARG(5) };
    return surface_call(s, 13, 3, args);
}
COM_METHOD(cube, UnlockRect, 3)
{
    uint32_t s = h5r_texture_surface(TEX, ARG(1), ARG(2));
    if (!s) return D3DERR_INVALIDCALL;
    return surface_call(s, 14, 0, NULL);
}
COM_METHOD(cube, AddDirtyRect, 3) { return D3D_OK; }

static const void_fn cube_methods[] = {
    tex_QueryInterface, tex_AddRef, tex_Release, tex_GetDevice, tex_SetPrivateData, tex_GetPrivateData,
    tex_FreePrivateData, tex_SetPriority, tex_GetPriority, tex_PreLoad, tex_GetType, tex_SetLOD, tex_GetLOD,
    tex_GetLevelCount, tex_SetAutoGenFilterType, tex_GetAutoGenFilterType, tex_GenerateMipSubLevels,
    tex_GetLevelDesc, cube_GetCubeMapSurface, cube_LockRect, cube_UnlockRect, cube_AddDirtyRect,
};
static void_com_class cube_class = { "IDirect3DCubeTexture9", 22, cube_methods, 0 };

COM_TODO(vol, GetVolumeLevel)
COM_TODO(vol, LockBox)
COM_TODO(vol, UnlockBox)
COM_METHOD(vol, AddDirtyBox, 2) { return D3D_OK; }
static const void_fn volume_methods[] = {
    tex_QueryInterface, tex_AddRef, tex_Release, tex_GetDevice, tex_SetPrivateData, tex_GetPrivateData,
    tex_FreePrivateData, tex_SetPriority, tex_GetPriority, tex_PreLoad, tex_GetType, tex_SetLOD, tex_GetLOD,
    tex_GetLevelCount, tex_SetAutoGenFilterType, tex_GetAutoGenFilterType, tex_GenerateMipSubLevels,
    tex_GetLevelDesc, vol_GetVolumeLevel, vol_LockBox, vol_UnlockBox, vol_AddDirtyBox,
};
static void_com_class volume_class = { "IDirect3DVolumeTexture9", 22, volume_methods, 0 };

/* UpdateSurface / UpdateTexture: system memory -> default pool. */
void h5r_update_surface(h5r_surface *src, uint32_t src_rect, h5r_surface *dst, uint32_t dst_point)
{
    if (!src->sysmem) { H5R_LOG("UpdateSurface from a non-system surface"); return; }
    if (src_rect || dst_point) H5R_LOG("UpdateSurface with rectangles: whole surface copied");
    uint32_t whole[4] = { 0, 0, dst->width, dst->height };
    h5r_surface_upload_rect(dst, src->sysmem, whole);
}

void h5r_update_texture(h5r_texture *src, h5r_texture *dst)
{
    if (!src->sysmem) { H5R_LOG("UpdateTexture from a non-system texture"); return; }
    /* The engine reuses default-pool textures for both converted and ordinary DDS data.
     * A NULL source format restores ordinary DXT storage instead of reading DXT as ETC2/ASTC. */
    if (src->fmt->block_bytes && dst->fmt == src->fmt) texture_set_storage(dst, src->img.native);
    for (int f = 0; f < src->faces; ++f) {
        for (uint32_t l = 0; l < src->levels && l < dst->levels; ++l) {
            uint32_t mem = src->sysmem[f * (int)src->levels + (int)l];
            if (!mem) continue;
            uint32_t w = src->width >> l, h = src->height >> l;
            if (!w) w = 1;
            if (!h) h = 1;
            texture_upload_rect(dst, (uint32_t)f, l, 0, 0, w, h, (const uint8_t *)GPTR(mem), d3d_format_pitch(src->fmt, w));
        }
    }
}

/* ================================================================= buffers */
static void_com_class vbuffer_class, ibuffer_class;

static void buffer_destroy(void_com_object *o)
{
    h5r_buffer *b = (h5r_buffer *)o;
    if (h5r_dev && h5r_dev->be && b->backend) h5r_dev->be->buffer_destroy(h5r_dev, b);
    if (b->shadow) void_gfree(b->shadow);
    free(b->dirty_pages);
    free(b->mirror);
    free(b);
}

uint32_t h5r_buffer_create(h5r_device *d, int index, uint32_t length, uint32_t usage, uint32_t format, uint32_t pool)
{
    if (!length) return 0;
    h5r_buffer *b = (h5r_buffer *)calloc(1, sizeof *b);
    b->dev = d; b->index = index; b->size = length; b->usage = usage; b->format = format; b->pool = pool;
    b->shadow = void_galloc(length);
    if (!b->shadow) { free(b); return 0; }
    b->dirty_lo = 0xFFFFFFFFu;
    b->backend = d->be->buffer_create(d, b);
    if (!b->backend) { void_gfree(b->shadow); free(b); return 0; }
    uint32_t guest = void_com_wrap(&b->com, index ? &ibuffer_class : &vbuffer_class, 0);
    b->com.destroy = buffer_destroy;
    return guest;
}

#define BUFFER_PAGE_SIZE 4096u
static void buffer_dirty_pages(h5r_buffer *b, uint32_t lo, uint32_t hi)
{
    if (!b->dirty_pages || lo >= hi) return;
    if (!lo && hi == b->size) { memset(b->dirty_pages, 1, b->page_count); b->dirty_page_count = b->page_count; return; }
    uint32_t first = lo / BUFFER_PAGE_SIZE, last = (hi - 1u) / BUFFER_PAGE_SIZE;
    for (uint32_t page = first; page <= last; ++page)
        if (!b->dirty_pages[page]) { b->dirty_pages[page] = 1; ++b->dirty_page_count; }
}

/* Every pending byte (no paging) to the GPU, with the lock's renaming rule. */
static void buffer_flush_all(h5r_buffer *b)
{
    if (b->dirty_lo >= b->dirty_hi) return;
    int mode = b->discard_pending ? H5R_WRITE_DISCARD : !b->overwrite_pending ? H5R_WRITE_NOOVERWRITE : H5R_WRITE_PLAIN;
    if (b->dirty_hi - b->dirty_lo >= (256u << 10)) {
        static int logged;
        if (logged++ < 24)
            H5R_LOG("%s buffer %u KiB (usage %X pool %u) uploads %u KiB at %u, mode %d (frame %u)", b->index ? "index" : "vertex",
                b->size >> 10, b->usage, b->pool, (b->dirty_hi - b->dirty_lo) >> 10, b->dirty_lo, mode, b->dev->frame);
    }
    b->dev->be->buffer_write(b->dev, b, b->dirty_lo, b->dirty_hi - b->dirty_lo,
        (const uint8_t *)GPTR(b->shadow) + b->dirty_lo, mode);
    b->dev->upload_bytes += b->dirty_hi - b->dirty_lo;
    if (b->span_tracked) {
        b->dev->upload_pool += b->dirty_hi - b->dirty_lo;
        h5r_pool_uploaded(b, b->dirty_lo, b->dirty_hi - b->dirty_lo);
    }
    b->dirty_lo = 0xFFFFFFFFu;
    b->dirty_hi = 0;
    b->discard_pending = 0;
    b->overwrite_pending = 0;
}

void h5r_buffer_flush(h5r_buffer *b, uint32_t lo, uint32_t hi)
{
    if (!b->dirty_pages) { buffer_flush_all(b); return; }
    if (hi > b->size) hi = b->size;
    if (lo >= hi || !b->dirty_page_count) return;
    if (b->discard_pending) {
        /* The DISCARD renames the buffer once; the pages follow from the copy. */
        b->dev->be->buffer_write(b->dev, b, 0, 0, NULL, H5R_WRITE_DISCARD);
        b->discard_pending = 0;
    }
    uint32_t page = lo / BUFFER_PAGE_SIZE, end = (hi - 1u) / BUFFER_PAGE_SIZE + 1u;
    while (page < end) {
        if (!b->dirty_pages[page]) { ++page; continue; }
        uint32_t first = page;
        do { b->dirty_pages[page++] = 0; --b->dirty_page_count; }
        while (page < end && b->dirty_pages[page]);
        uint32_t start = first * BUFFER_PAGE_SIZE;
        uint32_t stop = page == b->page_count ? b->size : page * BUFFER_PAGE_SIZE;
        /* A page's unchanged bytes are the GPU's own values: writing them in place is harmless. */
        b->dev->be->buffer_write(b->dev, b, start, stop - start, (const uint8_t *)GPTR(b->shadow) + start,
            b->overwrite_pending ? H5R_WRITE_PLAIN : H5R_WRITE_NOOVERWRITE);
        b->dev->upload_bytes += stop - start;
        if (b->span_tracked) {
            b->dev->upload_pool += stop - start;
            h5r_pool_uploaded(b, start, stop - start);
        }
        if (stop - start >= (256u << 10)) {
            static int logged;
            if (logged++ < 24)
                H5R_LOG("%s buffer %u KiB (usage %X pool %u, pages) uploads %u KiB at %u for a draw reading %u..%u (frame %u)",
                    b->index ? "index" : "vertex", b->size >> 10, b->usage, b->pool, (stop - start) >> 10, start, lo, hi,
                    b->dev->frame);
        }
    }
    if (!b->dirty_page_count) { b->dirty_lo = 0xFFFFFFFFu; b->dirty_hi = 0; b->overwrite_pending = 0; }
}

static void buffer_pages_start(h5r_buffer *b)
{
    if (b->dirty_pages) return;
    uint32_t pages = b->size / BUFFER_PAGE_SIZE + (b->size % BUFFER_PAGE_SIZE != 0);
    b->dirty_pages = (uint8_t *)calloc(pages, 1);
    if (!b->dirty_pages) return;
    b->page_count = pages;
    buffer_dirty_pages(b, b->dirty_lo, b->dirty_hi);
}

void h5r_buffer_mark(h5r_buffer *b, uint32_t lo, uint32_t hi)
{
    if (hi > b->size) hi = b->size;
    if (lo >= hi) return;
    buffer_dirty_pages(b, lo, hi);
    if (lo < b->dirty_lo) b->dirty_lo = lo;
    if (hi > b->dirty_hi) b->dirty_hi = hi;
}

h5r_buffer *h5r_buffer_of(uint32_t guest)
{
    if (!guest || !void_vm_readable(guest, 8)) return NULL;
    void_com_object *o = (void_com_object *)void_com_host(guest);
    return o && (o->cls == &vbuffer_class || o->cls == &ibuffer_class) ? (h5r_buffer *)o : NULL;
}

#define BUF ((h5r_buffer *)void_com_host(THIS_))
COM_METHOD(buf, QueryInterface, 3)
{
    h5r_buffer *b = BUF;
    if (void_guid_equal(ARG(1), b->index ? IID_IDirect3DIndexBuffer9 : IID_IDirect3DVertexBuffer9) ||
        void_guid_equal(ARG(1), IID_IDirect3DResource9) || void_guid_equal(ARG(1), IID_IUnknown)) {
        void_com_addref(&b->com); MEM32(ARG(2)) = THIS_; return 0;
    }
    MEM32(ARG(2)) = 0;
    return E_NOINTERFACE_;
}
COM_METHOD(buf, AddRef, 1) { return void_com_addref(&BUF->com); }
COM_METHOD(buf, Release, 1) { return void_com_release(&BUF->com); }
COM_METHOD(buf, GetDevice, 2) { h5r_buffer *b = BUF; void_com_addref(&b->dev->com); MEM32(ARG(1)) = b->dev->com.guest; return D3D_OK; }
COM_METHOD(buf, SetPrivateData, 5) { return D3D_OK; }
COM_METHOD(buf, GetPrivateData, 4) { return D3DERR_NOTFOUND; }
COM_METHOD(buf, FreePrivateData, 2) { return D3D_OK; }
COM_METHOD(buf, SetPriority, 2) { return 0; }
COM_METHOD(buf, GetPriority, 1) { return 0; }
COM_METHOD(buf, PreLoad, 1) { return 0; }
COM_METHOD(buf, GetType, 1) { return BUF->index ? D3DRTYPE_INDEXBUFFER : D3DRTYPE_VERTEXBUFFER; }

COM_METHOD(buf, Lock, 5)
{
    h5r_buffer *b = BUF;
    uint32_t offset = ARG(1), size = ARG(2), out = ARG(3), flags = ARG(4);
    if (offset > b->size) return D3DERR_INVALIDCALL;
    if (!size || size > b->size - offset) size = b->size - offset;
    if (!(flags & D3DLOCK_READONLY) && h5r_pool_locking && h5r_pool_mode > 0 && !b->index && !offset &&
        size == b->size && (flags & (D3DLOCK_NOOVERWRITE | D3DLOCK_DISCARD)) && b->size >= 4 * BUFFER_PAGE_SIZE) {
        /* The user-geometry pool mapped by its logical allocation lock (h5r_pool.c): the allocations mark
           their own spans; a DISCARD renames the GPU copy and the whole buffer follows from the guest copy. */
        buffer_pages_start(b);
        if (b->dirty_pages) {
            if (!b->span_tracked) H5R_LOG("user-geometry pool: vertex buffer %u KiB follows its allocations", b->size >> 10);
            b->span_tracked = 1;
            if (flags & D3DLOCK_DISCARD) {
                b->discard_pending = 1;
                h5r_buffer_mark(b, 0, b->size);
                ++b->dev->pool_discards;
            }
            ++b->locks;
            MEM32(out) = b->shadow;
            return D3D_OK;
        }
    }
    if (!(flags & D3DLOCK_READONLY)) {
        /* A pooled allocator locks the whole buffer with NOOVERWRITE and writes a
         * few suballocations: keep the unconsumed pages dirty (research/buffer-lock-contract.md). */
        if (!b->dirty_pages && !offset && size == b->size && (flags & D3DLOCK_NOOVERWRITE) && b->size >= 4 * BUFFER_PAGE_SIZE) {
            uint32_t pages = b->size / BUFFER_PAGE_SIZE + (b->size % BUFFER_PAGE_SIZE != 0);
            b->dirty_pages = (uint8_t *)calloc(pages, 1);
            if (b->dirty_pages) {
                b->page_count = pages;
                buffer_dirty_pages(b, b->dirty_lo, b->dirty_hi);
            }
        }
        if (offset < b->dirty_lo) b->dirty_lo = offset;
        if (offset + size > b->dirty_hi) b->dirty_hi = offset + size;
        if (flags & D3DLOCK_DISCARD) {
            b->discard_pending = 1;
            buffer_dirty_pages(b, 0, b->size);
        } else if (!(flags & D3DLOCK_NOOVERWRITE)) b->overwrite_pending = 1;
        buffer_dirty_pages(b, offset, offset + size);
    }
    ++b->locks;
    MEM32(out) = b->shadow + offset;
    return D3D_OK;
}

COM_METHOD(buf, Unlock, 1)
{
    h5r_buffer *b = BUF;
    if (!b->locks) return D3DERR_INVALIDCALL;
    /* A dynamic buffer waits for its draws: those on stream 0 read the guest copy directly
       (h5r_draw.c stream_dynamic), the others flush what they read (flush_streams). */
    if (--b->locks == 0 && !b->dirty_pages && !(b->usage & D3DUSAGE_DYNAMIC)) buffer_flush_all(b);
    return D3D_OK;
}

COM_METHOD(buf, GetDesc, 2)
{
    h5r_buffer *b = BUF;
    uint32_t d = ARG(1);
    MEM32(d) = b->index ? b->format : 100u;          /* D3DFMT_VERTEXDATA */
    MEM32(d + 4) = b->index ? D3DRTYPE_INDEXBUFFER : D3DRTYPE_VERTEXBUFFER;
    MEM32(d + 8) = b->usage; MEM32(d + 12) = b->pool; MEM32(d + 16) = b->size;
    if (!b->index) MEM32(d + 20) = b->format;          /* FVF */
    return D3D_OK;
}

static const void_fn buffer_methods[] = {
    buf_QueryInterface, buf_AddRef, buf_Release, buf_GetDevice, buf_SetPrivateData, buf_GetPrivateData,
    buf_FreePrivateData, buf_SetPriority, buf_GetPriority, buf_PreLoad, buf_GetType, buf_Lock, buf_Unlock, buf_GetDesc,
};
static void_com_class vbuffer_class = { "IDirect3DVertexBuffer9", 14, buffer_methods, 0 };
static void_com_class ibuffer_class = { "IDirect3DIndexBuffer9", 14, buffer_methods, 0 };

/* ===================================================== vertex declarations */
static void_com_class decl_class;

static void decl_destroy(void_com_object *o) { free(o); }

static void decl_add(h5r_decl *d, uint16_t stream, uint16_t offset, uint8_t type, uint8_t usage, uint8_t index)
{
    if (d->count >= 64) return;
    d3d_vertex_element *e = &d->el[d->count++];
    e->stream = stream; e->offset = offset; e->type = type; e->method = 0; e->usage = usage; e->usage_index = index;
}

uint32_t h5r_decl_create(h5r_device *dev, uint32_t elements, uint32_t fvf)
{
    h5r_decl *d = (h5r_decl *)calloc(1, sizeof *d);
    d->dev = dev;
    d->fvf = fvf;
    if (elements) {
        for (uint32_t e = elements; MEM16(e) != 0xFF && d->count < 64; e += 8)
            decl_add(d, MEM16(e), MEM16(e + 2), MEM8(e + 4), MEM8(e + 6), MEM8(e + 7));
    } else {
        uint16_t off = 0;
        uint32_t pos = fvf & 0x400E;
        if (pos == 0x002) { decl_add(d, 0, off, 2, 0, 0); off += 12; }
        else if (pos == 0x004) { decl_add(d, 0, off, 3, 9, 0); off += 16; }
        else if (pos == 0x4002) { decl_add(d, 0, off, 3, 0, 0); off += 16; }
        else if (pos >= 0x006 && pos <= 0x00E) {
            int betas = (int)((pos - 0x004) / 2);    /* XYZB1 = 0x006 ... XYZB5 = 0x00E */
            decl_add(d, 0, off, 2, 0, 0); off += 12;
            int indexed = (fvf & 0x1000u) || (fvf & 0x8000u);
            int weights = betas - (indexed ? 1 : 0);
            if (weights > 0) { decl_add(d, 0, off, (uint8_t)(weights - 1), 1, 0); off += (uint16_t)(4 * weights); }
            if (indexed) { decl_add(d, 0, off, (fvf & 0x8000u) ? 4 : 5, 2, 0); off += 4; }
        }
        if (fvf & 0x010) { decl_add(d, 0, off, 2, 3, 0); off += 12; }
        if (fvf & 0x020) { decl_add(d, 0, off, 0, 4, 0); off += 4; }
        if (fvf & 0x040) { decl_add(d, 0, off, 4, 10, 0); off += 4; }
        if (fvf & 0x080) { decl_add(d, 0, off, 4, 10, 1); off += 4; }
        uint32_t texcount = (fvf >> 8) & 15;
        for (uint32_t i = 0; i < texcount; ++i) {
            uint32_t fmt = (fvf >> (16 + 2 * i)) & 3;
            static const uint8_t types[4] = {1, 2, 3, 0};
            static const uint8_t sizes[4] = {8, 12, 16, 4};
            decl_add(d, 0, off, types[fmt], 5, (uint8_t)i);
            off += sizes[fmt];
        }
    }
    uint32_t guest = void_com_wrap(&d->com, &decl_class, 0);
    d->com.destroy = decl_destroy;
    return guest;
}

#define DECL ((h5r_decl *)void_com_host(THIS_))
COM_METHOD(decl, QueryInterface, 3)
{
    if (void_guid_equal(ARG(1), IID_IDirect3DVertexDeclaration9) || void_guid_equal(ARG(1), IID_IUnknown)) {
        void_com_addref(&DECL->com); MEM32(ARG(2)) = THIS_; return 0;
    }
    MEM32(ARG(2)) = 0;
    return E_NOINTERFACE_;
}
COM_METHOD(decl, AddRef, 1) { return void_com_addref(&DECL->com); }
COM_METHOD(decl, Release, 1) { return void_com_release(&DECL->com); }
COM_METHOD(decl, GetDevice, 2) { h5r_decl *d = DECL; void_com_addref(&d->dev->com); MEM32(ARG(1)) = d->dev->com.guest; return D3D_OK; }
COM_METHOD(decl, GetDeclaration, 3)
{
    h5r_decl *d = DECL;
    uint32_t out = ARG(1), count = ARG(2);
    if (out) {
        for (int i = 0; i < d->count; ++i) {
            uint32_t e = out + 8u * (uint32_t)i;
            MEM16(e) = d->el[i].stream; MEM16(e + 2) = d->el[i].offset;
            MEM8(e + 4) = d->el[i].type; MEM8(e + 5) = d->el[i].method;
            MEM8(e + 6) = d->el[i].usage; MEM8(e + 7) = d->el[i].usage_index;
        }
        uint32_t end = out + 8u * (uint32_t)d->count;
        MEM16(end) = 0xFF; MEM16(end + 2) = 0; MEM8(end + 4) = 17; MEM8(end + 5) = 0; MEM8(end + 6) = 0; MEM8(end + 7) = 0;
    }
    MEM32(count) = (uint32_t)d->count + 1;
    return D3D_OK;
}
static const void_fn decl_methods[] = { decl_QueryInterface, decl_AddRef, decl_Release, decl_GetDevice, decl_GetDeclaration };
static void_com_class decl_class = { "IDirect3DVertexDeclaration9", 5, decl_methods, 0 };

/* ================================================================= shaders */
/* Operand counts from MojoShader's instruction table; SM1 has no length field.
 * The same walk as d3d9_shader.c and tools/build_shaderlib.py: the library is
 * keyed by the hash of these bytes. */
static const int8_t sm1_operands[] = {
     0,  2,  3,  3,  4,  3,  2,  2,  3,  3,  3,  3,  3,  3,  2,  2, /* 0..15 */
     2,  3,  4,  2,  3,  3,  3,  3,  3,  1,  2,  2,  0,  0,  1,  2, /* 16..31 */
     3,  3,  4,  2,  2,  4,  1,  0,  1,  2,  0,  0,  0,  2,  2,  2, /* 32..47 */
     5, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, /* 48..63 */
     1,  1,  1,  2,  2,  2,  2,  2,  2,  2,  2, -1,  3,  2,  2,  2, /* 64..79 */
     4,  5,  2,  2,  2,  2,  2,  1,  4,  3,  4,  2,  2,  5,  3,  3, /* 80..95 */
     1,
};

uint32_t h5r_bytecode_size(uint32_t va)
{
    if (!va || (va & 3) || !void_vm_readable(va, 4)) return 0;
    uint32_t version = MEM32(va), type = version >> 16;
    uint32_t major = (version >> 8) & 255, minor = version & 255;
    if ((type != 0xFFFF && type != 0xFFFE) || major < 1 || major > 3 || (major == 1 && minor > 4)) return 0;
    const uint32_t limit = 1u << 20;
    for (uint32_t offset = 1; offset < limit;) {
        uint64_t address = (uint64_t)va + 4ull * offset;
        if (address + 4 > 0x100000000ull || !void_vm_readable((uint32_t)address, 4)) return 0;
        uint32_t token = MEM32((uint32_t)address);
        if (token == 0x0000FFFFu) return 4 * (offset + 1);
        if (token & 0x80000000u) return 0;
        uint32_t opcode = token & 0xFFFF;
        uint32_t operands;
        if (opcode == 0xFFFE) operands = (token >> 16) & 0x7FFF;
        else if (token == 0x0000FFFDu) {
            if (type != 0xFFFF || major != 1 || minor != 4) return 0;
            operands = 0;
        } else {
            if (opcode >= sizeof sm1_operands / sizeof sm1_operands[0] || sm1_operands[opcode] < 0) return 0;
            uint32_t minimum = (uint32_t)sm1_operands[opcode];
            if (major == 1) {
                if (token & 0x1F000000u) return 0;
                operands = ((opcode == 64 || opcode == 66) && type == 0xFFFF && minor == 4) ? 2 : minimum;
            } else {
                if (opcode == 64) minimum = 2;
                if (opcode == 66) minimum = 3;
                if (opcode == 37 && major >= 3) minimum = 2;
                if (token & 0x10000000u) { if (major < 3) return 0; ++minimum; }
                operands = (token >> 24) & 15;
                if (operands < minimum) return 0;
            }
        }
        uint32_t words = 1 + operands;
        if (words > limit - offset || address + 4ull * words > 0x100000000ull ||
            !void_vm_readable((uint32_t)address, 4 * words)) return 0;
        offset += words;
    }
    return 0;
}

static void_com_class shader_class_vs, shader_class_ps;
static uint32_t shader_ids;

static void shader_destroy(void_com_object *o)
{
    h5r_shader *s = (h5r_shader *)o;
    free(s->bytecode);
    free(s);
}

uint32_t h5r_shader_create(h5r_device *d, int pixel, uint32_t bytecode)
{
    uint32_t size = h5r_bytecode_size(bytecode);
    if (!size) { H5R_LOG("shader bytecode at %08X without end token", bytecode); return 0; }
    h5r_shader *s = (h5r_shader *)calloc(1, sizeof *s);
    s->dev = d;
    s->pixel = pixel;
    s->size = size;
    s->bytecode = (uint8_t *)malloc(size);
    memcpy(s->bytecode, GPTR(bytecode), size);
    uint32_t version = MEM32(bytecode);
    s->major = (version >> 8) & 255; s->minor = version & 255;
    s->id = ++shader_ids;
    /* ps_1_x: the entry for all-2D samplers, if the library has one; the draws pick the variant of the
       bound textures (h5r_draw.c pixel_entry) and translate a missing one on the device there. */
    int sm1_pixel = pixel && s->major == 1;
    s->lib = h5r_lib_shader_for(pixel, s->bytecode, size, 0, d->backend_kind == H5R_BACKEND_GLES && !sm1_pixel);
    if (!s->lib && !sm1_pixel)
        H5R_LOG("%s shader at %08X (%u.%u, %u bytes) has no program: its draws are skipped", pixel ? "pixel" : "vertex",
            bytecode, s->major, s->minor, size);
    uint32_t guest = void_com_wrap(&s->com, pixel ? &shader_class_ps : &shader_class_vs, 0);
    s->com.destroy = shader_destroy;
    return guest;
}

#define SHD ((h5r_shader *)void_com_host(THIS_))
COM_METHOD(shd, QueryInterface, 3)
{
    h5r_shader *s = SHD;
    if (void_guid_equal(ARG(1), s->pixel ? IID_IDirect3DPixelShader9 : IID_IDirect3DVertexShader9) ||
        void_guid_equal(ARG(1), IID_IUnknown)) {
        void_com_addref(&s->com); MEM32(ARG(2)) = THIS_; return 0;
    }
    MEM32(ARG(2)) = 0;
    return E_NOINTERFACE_;
}
COM_METHOD(shd, AddRef, 1) { return void_com_addref(&SHD->com); }
COM_METHOD(shd, Release, 1) { return void_com_release(&SHD->com); }
COM_METHOD(shd, GetDevice, 2) { h5r_shader *s = SHD; void_com_addref(&s->dev->com); MEM32(ARG(1)) = s->dev->com.guest; return D3D_OK; }
COM_METHOD(shd, GetFunction, 3)
{
    h5r_shader *s = SHD;
    if (ARG(1)) memcpy(GPTR(ARG(1)), s->bytecode, s->size);
    MEM32(ARG(2)) = s->size;
    return D3D_OK;
}
static const void_fn shader_methods[] = { shd_QueryInterface, shd_AddRef, shd_Release, shd_GetDevice, shd_GetFunction };
static void_com_class shader_class_vs = { "IDirect3DVertexShader9", 5, shader_methods, 0 };
static void_com_class shader_class_ps = { "IDirect3DPixelShader9", 5, shader_methods, 0 };

/* ================================================================= queries */
static void_com_class query_class;
#define QRY ((h5r_query *)void_com_host(THIS_))

static void query_destroy(void_com_object *o)
{
    h5r_query *q = (h5r_query *)o;
    if (h5r_dev && h5r_dev->be && q->backend) h5r_dev->be->query_destroy(h5r_dev, q);
    free(q);
}

uint32_t h5r_query_create(h5r_device *d, uint32_t type)
{
    h5r_query *q = (h5r_query *)calloc(1, sizeof *q);
    q->dev = d;
    q->type = type;
    if (type == 8 || type == 9) q->backend = d->be->query_create(d, type);
    uint32_t guest = void_com_wrap(&q->com, &query_class, 0);
    q->com.destroy = query_destroy;
    return guest;
}

COM_METHOD(qry, QueryInterface, 3)
{
    if (void_guid_equal(ARG(1), IID_IDirect3DQuery9) || void_guid_equal(ARG(1), IID_IUnknown)) {
        void_com_addref(&QRY->com); MEM32(ARG(2)) = THIS_; return 0;
    }
    MEM32(ARG(2)) = 0;
    return E_NOINTERFACE_;
}
COM_METHOD(qry, AddRef, 1) { return void_com_addref(&QRY->com); }
COM_METHOD(qry, Release, 1) { return void_com_release(&QRY->com); }
COM_METHOD(qry, GetDevice, 2) { h5r_query *q = QRY; void_com_addref(&q->dev->com); MEM32(ARG(1)) = q->dev->com.guest; return D3D_OK; }
COM_METHOD(qry, GetType, 1) { return QRY->type; }
COM_METHOD(qry, GetDataSize, 1) { h5r_query *q = QRY; return q->type == 4 ? 16u : 4u; }

COM_METHOD(qry, Issue, 2)
{
    h5r_query *q = QRY;
    uint32_t flags = ARG(1);
    if (q->type == 9) {
        if (flags & 2u) q->issued = 1;
        if ((flags & 1u) && q->issued) { q->issued = 0; q->ended = 1; q->polls = 0; }
        else if (!(flags & 2u)) return D3D_OK;
    } else if (q->type == 8 && (flags & 1u)) {
        q->ended = 1;
        q->polls = 0;
    } else {
        return D3D_OK;
    }
    if (q->backend) q->dev->be->query_issue(q->dev, q, flags);
    return D3D_OK;
}

/* A pending poll with D3DGETDATA_FLUSH: after 8 of them the game's thread
 * sleeps 50 us with the machine released (d3d9_resource.c: query_pending_result). */
static uint32_t pending(h5r_query *q, uint32_t flags)
{
    if (!(flags & 1u)) return S_FALSE_D3D;
    if (q->polls++ < 8) return S_FALSE_D3D;
    struct timespec delay = { 0, 50000 };
    uint64_t t0 = void_perf_now_ns();
    void_blocking_begin();
    while (nanosleep(&delay, &delay) && errno == EINTR) {}
    void_blocking_end();
    q->dev->query_wait_ns += void_perf_now_ns() - t0;
    return S_FALSE_D3D;
}

COM_METHOD(qry, GetData, 4)
{
    h5r_query *q = QRY;
    uint32_t out = ARG(1), size = ARG(2), flags = ARG(3);
    if (q->type == 4) {
        if (out && size >= 16) { MEM32(out) = FOURCC('C','A','C','H'); MEM32(out + 4) = 1; MEM32(out + 8) = 16; MEM32(out + 12) = 7; }
        return D3D_OK;
    }
    if (!q->ended) {
        if (out && size >= 4) MEM32(out) = q->type == 8 ? 1u : 0u;
        return D3D_OK;
    }
    uint32_t value = 0;
    if (q->backend) {
        if (q->type == 8) ++q->dev->query_event_polls;
        else ++q->dev->query_occlusion_polls;
        if (!q->dev->be->query_result(q->dev, q, &value)) return pending(q, flags);
    } else {
        value = q->type == 8 ? 1u : q->dev->st.viewport[2] * q->dev->st.viewport[3];
    }
    q->polls = 0;
    if (out && size >= 4) MEM32(out) = value;
    return D3D_OK;
}

static const void_fn query_methods[] = { qry_QueryInterface, qry_AddRef, qry_Release, qry_GetDevice, qry_GetType,
    qry_GetDataSize, qry_Issue, qry_GetData };
static void_com_class query_class = { "IDirect3DQuery9", 8, query_methods, 0 };

/* ============================================================= state blocks */
static void_com_class stateblock_class;
#define SB ((h5r_stateblock *)void_com_host(THIS_))

/* Pixel and vertex state membership, from the D3D9 documentation. */
static const uint8_t pixel_rs[] = {7,9,14,15,16,19,20,23,24,25,26,27,34,35,36,37,38,48,52,53,54,55,56,57,58,59,60,
    128,129,130,131,132,133,134,135,168,170,171,174,175,176,185,186,187,188,189,190,191,192,193,194,195,198,199,200,201,
    202,203,204,205,206,207,208,209};
static const uint8_t vertex_rs[] = {9,28,29,35,36,37,38,48,136,137,139,140,141,142,143,145,146,147,148,151,152,154,155,
    156,157,158,159,160,161,162,163,166,167,170,172,173,178,179,180,181,182,183,184,185,186,187,188,189};

static void stateblock_destroy(void_com_object *o)
{
    h5r_stateblock *sb = (h5r_stateblock *)o;
    h5r_state_release(&sb->state);
    free(sb);
}

uint32_t h5r_stateblock_create(h5r_device *d, uint32_t type)
{
    h5r_stateblock *sb = (h5r_stateblock *)calloc(1, sizeof *sb);
    sb->dev = d;
    if (type == 1 || type == 2) {                  /* ALL, PIXELSTATE */
        if (type == 1) memset(sb->rec_rs, 1, sizeof sb->rec_rs);
        else for (size_t i = 0; i < sizeof pixel_rs; ++i) sb->rec_rs[pixel_rs[i]] = 1;
        for (int i = 0; i < 20; ++i) for (int k = 0; k < 14; ++k) sb->rec_ss[i][k] = 1;
        for (int i = 0; i < 8; ++i) for (int k = 0; k < 33; ++k) sb->rec_tss[i][k] = 1;
        memset(sb->rec_ps_f, 1, sizeof sb->rec_ps_f);
        memset(sb->rec_ps_i, 1, sizeof sb->rec_ps_i);
        memset(sb->rec_ps_b, 1, sizeof sb->rec_ps_b);
        sb->rec_ps = 1;
    }
    if (type == 1 || type == 3) {                  /* ALL, VERTEXSTATE */
        if (type == 3) for (size_t i = 0; i < sizeof vertex_rs; ++i) sb->rec_rs[vertex_rs[i]] = 1;
        memset(sb->rec_vs_f, 1, sizeof sb->rec_vs_f);
        memset(sb->rec_vs_i, 1, sizeof sb->rec_vs_i);
        memset(sb->rec_vs_b, 1, sizeof sb->rec_vs_b);
        memset(sb->rec_light, 1, sizeof sb->rec_light);
        sb->rec_vs = 1; sb->rec_decl = 1; sb->rec_fvf = 1;
        for (int i = 16; i < 20; ++i) for (int k = 0; k < 14; ++k) sb->rec_ss[i][k] = 1;
    }
    if (type == 1) {
        memset(sb->rec_tex, 1, sizeof sb->rec_tex);
        memset(sb->rec_stream, 1, sizeof sb->rec_stream);
        memset(sb->rec_transform, 1, sizeof sb->rec_transform);
        memset(sb->rec_clip, 1, sizeof sb->rec_clip);
        sb->rec_viewport = sb->rec_scissor = sb->rec_indices = sb->rec_material = 1;
    }
    uint32_t guest = void_com_wrap(&sb->com, &stateblock_class, 0);
    sb->com.destroy = stateblock_destroy;
    if (type) h5r_stateblock_capture(sb);
    return guest;
}

void h5r_stateblock_capture(h5r_stateblock *sb)
{
    /* The block holds references on the objects it names, as D3D9 state
     * blocks do: a texture released after capture stays valid for Apply. */
    d3d_state *src = &sb->dev->st, *s = &sb->state;
    for (int i = 0; i < 256; ++i) if (sb->rec_rs[i]) s->rs[i] = src->rs[i];
    for (int i = 0; i < 20; ++i) for (int k = 0; k < 14; ++k) if (sb->rec_ss[i][k]) s->ss[i][k] = src->ss[i][k];
    for (int i = 0; i < 8; ++i) for (int k = 0; k < 33; ++k) if (sb->rec_tss[i][k]) s->tss[i][k] = src->tss[i][k];
    for (int i = 0; i < 20; ++i) if (sb->rec_tex[i]) h5r_ref_set(&s->textures[i], src->textures[i]);
    for (int i = 0; i < 16; ++i) if (sb->rec_stream[i]) {
        h5r_ref_set(&s->streams[i], src->streams[i]); s->stream_offset[i] = src->stream_offset[i];
        s->stream_stride[i] = src->stream_stride[i]; s->stream_freq[i] = src->stream_freq[i];
    }
    for (int i = 0; i < 256; ++i) if (sb->rec_vs_f[i]) memcpy(s->vs_f[i], src->vs_f[i], 16);
    for (int i = 0; i < 224; ++i) if (sb->rec_ps_f[i]) memcpy(s->ps_f[i], src->ps_f[i], 16);
    for (int i = 0; i < 16; ++i) {
        if (sb->rec_vs_i[i]) memcpy(s->vs_i[i], src->vs_i[i], 16);
        if (sb->rec_ps_i[i]) memcpy(s->ps_i[i], src->ps_i[i], 16);
        if (sb->rec_vs_b[i]) s->vs_b[i] = src->vs_b[i];
        if (sb->rec_ps_b[i]) s->ps_b[i] = src->ps_b[i];
    }
    for (int i = 0; i < 512; ++i) if (sb->rec_transform[i]) memcpy(s->transforms[i], src->transforms[i], 64);
    if (sb->rec_viewport) { memcpy(s->viewport, src->viewport, 16); memcpy(s->viewport_z, src->viewport_z, 8); }
    if (sb->rec_scissor) memcpy(s->scissor, src->scissor, 16);
    if (sb->rec_indices) h5r_ref_set(&s->indices, src->indices);
    if (sb->rec_decl) h5r_ref_set(&s->decl, src->decl);
    if (sb->rec_fvf) s->fvf = src->fvf;
    if (sb->rec_vs) h5r_ref_set(&s->vs, src->vs);
    if (sb->rec_ps) h5r_ref_set(&s->ps, src->ps);
    if (sb->rec_material) memcpy(s->material, src->material, 68);
    for (int i = 0; i < 8; ++i) if (sb->rec_light[i]) { memcpy(s->lights[i], src->lights[i], 104); s->light_enable[i] = src->light_enable[i]; }
    for (int i = 0; i < 6; ++i) if (sb->rec_clip[i]) memcpy(s->clip_planes[i], src->clip_planes[i], 16);
}

/* Index of the next set flag at or after i (n if none), eight flags a step. */
static inline int next_flag(const uint8_t *f, int i, int n)
{
    for (; i < n && (i & 7); ++i) if (f[i]) return i;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, f + i, 8);
        if (w) return i + (__builtin_ctzll(w) >> 3);
    }
    for (; i < n; ++i) if (f[i]) return i;
    return n;
}
#define FOR_FLAGS(i, flags, n) for (int i = next_flag((flags), 0, (n)); i < (n); i = next_flag((flags), i + 1, (n)))

static void stateblock_apply(h5r_stateblock *sb)
{
    h5r_device *d = sb->dev;
    d3d_state *s = &sb->state;
    FOR_FLAGS(i, sb->rec_rs, 256) d->st.rs[i] = s->rs[i];
    FOR_FLAGS(i, &sb->rec_ss[0][0], 20 * 14) d->st.ss[i / 14][i % 14] = s->ss[i / 14][i % 14];
    FOR_FLAGS(i, &sb->rec_tss[0][0], 8 * 33) d->st.tss[i / 33][i % 33] = s->tss[i / 33][i % 33];
    FOR_FLAGS(i, sb->rec_tex, 20) h5r_ref_set(&d->st.textures[i], s->textures[i]);
    FOR_FLAGS(i, sb->rec_stream, 16) {
        h5r_ref_set(&d->st.streams[i], s->streams[i]);
        d->st.stream_offset[i] = s->stream_offset[i];
        d->st.stream_stride[i] = s->stream_stride[i];
        d->st.stream_freq[i] = s->stream_freq[i];
    }
    FOR_FLAGS(i, sb->rec_vs_f, 256) memcpy(d->st.vs_f[i], s->vs_f[i], 16);
    FOR_FLAGS(i, sb->rec_ps_f, 224) memcpy(d->st.ps_f[i], s->ps_f[i], 16);
    for (int i = 0; i < 16; ++i) {
        if (sb->rec_vs_i[i]) memcpy(d->st.vs_i[i], s->vs_i[i], 16);
        if (sb->rec_ps_i[i]) memcpy(d->st.ps_i[i], s->ps_i[i], 16);
        if (sb->rec_vs_b[i]) d->st.vs_b[i] = s->vs_b[i];
        if (sb->rec_ps_b[i]) d->st.ps_b[i] = s->ps_b[i];
    }
    FOR_FLAGS(i, sb->rec_transform, 512) memcpy(d->st.transforms[i], s->transforms[i], 64);
    if (sb->rec_viewport) { memcpy(d->st.viewport, s->viewport, 16); memcpy(d->st.viewport_z, s->viewport_z, 8); }
    if (sb->rec_scissor) memcpy(d->st.scissor, s->scissor, 16);
    if (sb->rec_indices) h5r_ref_set(&d->st.indices, s->indices);
    if (sb->rec_decl) h5r_ref_set(&d->st.decl, s->decl);
    if (sb->rec_fvf) d->st.fvf = s->fvf;
    if (sb->rec_vs) h5r_ref_set(&d->st.vs, s->vs);
    if (sb->rec_ps) h5r_ref_set(&d->st.ps, s->ps);
    if (sb->rec_material) memcpy(d->st.material, s->material, 68);
    for (int i = 0; i < 8; ++i) if (sb->rec_light[i]) {
        memcpy(d->st.lights[i], s->lights[i], 104); d->st.light_enable[i] = s->light_enable[i];
    }
    for (int i = 0; i < 6; ++i) if (sb->rec_clip[i]) memcpy(d->st.clip_planes[i], s->clip_planes[i], 16);
}

COM_METHOD(sb, QueryInterface, 3)
{
    if (void_guid_equal(ARG(1), IID_IDirect3DStateBlock9) || void_guid_equal(ARG(1), IID_IUnknown)) {
        void_com_addref(&SB->com); MEM32(ARG(2)) = THIS_; return 0;
    }
    MEM32(ARG(2)) = 0;
    return E_NOINTERFACE_;
}
COM_METHOD(sb, AddRef, 1) { return void_com_addref(&SB->com); }
COM_METHOD(sb, Release, 1) { return void_com_release(&SB->com); }
COM_METHOD(sb, GetDevice, 2) { h5r_stateblock *s = SB; void_com_addref(&s->dev->com); MEM32(ARG(1)) = s->dev->com.guest; return D3D_OK; }
COM_METHOD(sb, Capture, 1) { h5r_stateblock_capture(SB); return D3D_OK; }
COM_METHOD(sb, Apply, 1) { stateblock_apply(SB); return D3D_OK; }
static const void_fn stateblock_methods[] = { sb_QueryInterface, sb_AddRef, sb_Release, sb_GetDevice, sb_Capture, sb_Apply };
static void_com_class stateblock_class = { "IDirect3DStateBlock9", 6, stateblock_methods, 0 };

/* ============================================================== swap chain */
typedef struct { void_com_object com; h5r_device *dev; } swapchain_t;
#define SC ((swapchain_t *)void_com_host(THIS_))
uint32_t h5r_device_present(h5r_device *d);         /* h5r_device.c */
COM_METHOD(sc, QueryInterface, 3)
{
    if (void_guid_equal(ARG(1), IID_IDirect3DSwapChain9) || void_guid_equal(ARG(1), IID_IUnknown)) {
        void_com_addref(&SC->com); MEM32(ARG(2)) = THIS_; return 0;
    }
    MEM32(ARG(2)) = 0;
    return E_NOINTERFACE_;
}
COM_METHOD(sc, AddRef, 1) { return void_com_addref(&SC->com); }
COM_METHOD(sc, Release, 1) { return void_com_release(&SC->com); }
COM_METHOD(sc, Present, 6) { return h5r_device_present(SC->dev); }
COM_METHOD(sc, GetFrontBufferData, 2) { return D3DERR_INVALIDCALL; }
COM_METHOD(sc, GetBackBuffer, 4)
{
    swapchain_t *s = SC;
    void_com_addref(&s->dev->backbuffer->com);
    MEM32(ARG(3)) = s->dev->backbuffer->com.guest;
    return D3D_OK;
}
COM_METHOD(sc, GetRasterStatus, 2) { MEM32(ARG(1)) = 0; MEM32(ARG(1) + 4) = 0; return D3D_OK; }
COM_METHOD(sc, GetDisplayMode, 2)
{
    swapchain_t *s = SC;
    uint32_t out = ARG(1);
    MEM32(out) = s->dev->pp[0]; MEM32(out + 4) = s->dev->pp[1]; MEM32(out + 8) = 60; MEM32(out + 12) = 22;
    return D3D_OK;
}
COM_METHOD(sc, GetDevice, 2) { swapchain_t *s = SC; void_com_addref(&s->dev->com); MEM32(ARG(1)) = s->dev->com.guest; return D3D_OK; }
COM_METHOD(sc, GetPresentParameters, 2)
{
    swapchain_t *s = SC;
    for (int i = 0; i < 14; ++i) MEM32(ARG(1) + 4u * (uint32_t)i) = s->dev->pp[i];
    return D3D_OK;
}
static const void_fn swapchain_methods[] = { sc_QueryInterface, sc_AddRef, sc_Release, sc_Present, sc_GetFrontBufferData,
    sc_GetBackBuffer, sc_GetRasterStatus, sc_GetDisplayMode, sc_GetDevice, sc_GetPresentParameters };
static void_com_class swapchain_class = { "IDirect3DSwapChain9", 10, swapchain_methods, 0 };

uint32_t h5r_swapchain_create(h5r_device *d)
{
    swapchain_t *s = (swapchain_t *)calloc(1, sizeof *s);
    s->dev = d;
    return void_com_wrap(&s->com, &swapchain_class, 0);
}
