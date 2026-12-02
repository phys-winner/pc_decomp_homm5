/* Base-vertex helpers used by the GLES backend.
 * glDrawElementsBaseVertex is 3.2 core. A non-NULL pointer is used only after the
 * context is 3.2 or the matching EXT/OES string is advertised. Otherwise the draw
 * keeps its base: attribute bindings move when every byte offset stays in range,
 * or indices are rewritten (16-bit values widen instead of wrapping). */
#ifndef H5R_GLES_BASEVERTEX_H
#define H5R_GLES_BASEVERTEX_H

#include <stddef.h>
#include <stdint.h>

#ifndef GL_APIENTRY
#define GL_APIENTRY
#endif
#ifndef GL_APIENTRYP
#define GL_APIENTRYP GL_APIENTRY *
#endif
#ifndef H5R_DRAW_BASE_FN_DEFINED
#define H5R_DRAW_BASE_FN_DEFINED
typedef unsigned int h5r_glenum;
typedef int h5r_glint;
typedef int h5r_glsizei;
typedef void (GL_APIENTRYP h5r_draw_base_fn)(h5r_glenum mode, h5r_glsizei count, h5r_glenum type, const void *indices, h5r_glint basevertex);
#endif

/* gles_minor >= 2 is an EGL 3.2 context. Extension pointers apply only when that
 * string was listed. force_fallback drops every entry, including a live 3.2 pointer. */
static h5r_draw_base_fn h5r_pick_draw_base(int gles_minor, int ext_advertised, int oes_advertised,
    h5r_draw_base_fn core_ptr, h5r_draw_base_fn ext_ptr, h5r_draw_base_fn oes_ptr, int force_fallback)
{
    if (force_fallback) return NULL;
    if (gles_minor >= 2 && core_ptr) return core_ptr;
    if (ext_advertised && ext_ptr) return ext_ptr;
    if (oes_advertised && oes_ptr) return oes_ptr;
    return NULL;
}

/* Rejects a negative result and a product or sum that does not fit in int64. */
static int h5r_base_attrib_offset(int64_t base_offset, uint32_t stride, int32_t base, uintptr_t *out)
{
    if (!out) return 0;
    int64_t step = (int64_t)base;
    if (step > 0) {
        if ((uint64_t)stride > (uint64_t)INT64_MAX / (uint64_t)step) return 0;
    } else if (step < 0) {
        if ((uint64_t)stride > (uint64_t)INT64_MAX / (uint64_t)(-step)) return 0;
    }
    int64_t delta = (int64_t)stride * step;
    if (delta > 0) {
        if (base_offset > INT64_MAX - delta) return 0;
    } else if (delta < 0) {
        if (base_offset < 0) {
            uint64_t room = (uint64_t)base_offset - (uint64_t)INT64_MIN;
            if ((uint64_t)(-delta) > room) return 0;
        }
    }
    int64_t at = base_offset + delta;
    if (at < 0 || (uint64_t)at > (uint64_t)UINTPTR_MAX) return 0;
    *out = (uintptr_t)at;
    return 1;
}

/* Minimum byte count is checked before any index is read. 16-bit results that
 * do not fit widen to 32-bit. A negative sum fails. count*2 and count*4 use
 * 64-bit products so a huge count cannot wrap and then scan. */
static int h5r_rebase_indices(const void *src, int index32, uint32_t count, int32_t base,
    void *dst, uint32_t dst_bytes, int *out32)
{
    if (!out32) return 0;
    uint32_t width = index32 ? 4u : 2u;
    if ((uint64_t)count > UINT64_MAX / width) return 0;
    uint64_t least = (uint64_t)count * width;
    if ((uint64_t)count > UINT64_MAX / 4u) return 0;
    uint64_t most = (uint64_t)count * 4u;
    if (least > dst_bytes || most > SIZE_MAX) return 0;
    if (!count) { *out32 = index32; return 1; }
    if (!src || !dst) return 0;
    int widen = index32;
    int64_t add = (int64_t)base;
    if (!index32) {
        const uint16_t *in = (const uint16_t *)src;
        for (uint32_t i = 0; i < count; ++i) {
            int64_t v = (int64_t)in[i] + add;
            if (v < 0) return 0;
            if (v > 65535) {
                if (most > dst_bytes) return 0;
                widen = 1;
                break;
            }
        }
    }
    if (!widen) {
        const uint16_t *in = (const uint16_t *)src;
        uint16_t *out = (uint16_t *)dst;
        for (uint32_t i = 0; i < count; ++i) {
            int64_t v = (int64_t)in[i] + add;
            if (v < 0 || v > 65535) return 0;
            out[i] = (uint16_t)v;
        }
    } else {
        uint32_t *out = (uint32_t *)dst;
        for (uint32_t i = 0; i < count; ++i) {
            int64_t v = index32 ? (int64_t)((const uint32_t *)src)[i] + add
                                : (int64_t)((const uint16_t *)src)[i] + add;
            if (v < 0 || (uint64_t)v > 0xFFFFFFFFull) return 0;
            out[i] = (uint32_t)v;
        }
    }
    *out32 = widen;
    return 1;
}

#endif
