/* Logical GL attachment intervals, not hardware tile/bandwidth measurements. */
#ifndef H5R_GL_PASS_H
#define H5R_GL_PASS_H
#include <stdint.h>
#include <string.h>

enum { H5R_PASS_COLOR = 1, H5R_PASS_DEPTH = 2, H5R_PASS_STENCIL = 4 };
typedef struct h5r_gl_pass {
    uint32_t fbo, used, killed_at_start, invalid, clears, draws, invalidates;
    const char *reason;
} h5r_gl_pass;

static inline void h5r_gl_pass_begin(h5r_gl_pass *p, uint32_t fbo, const char *reason)
{
    memset(p, 0, sizeof *p);
    p->fbo = fbo;
    p->reason = reason;
}

static inline void h5r_gl_pass_invalidate(h5r_gl_pass *p, uint32_t mask)
{
    p->killed_at_start |= mask & ~p->used;
    p->invalid |= mask;
    ++p->invalidates;
}

static inline void h5r_gl_pass_use(h5r_gl_pass *p, uint32_t mask)
{
    p->used |= mask;
    p->invalid &= ~mask;
}

static inline void h5r_gl_pass_clear(h5r_gl_pass *p, uint32_t mask, uint32_t full_mask)
{
    p->killed_at_start |= full_mask & ~p->used;
    h5r_gl_pass_use(p, mask);
    ++p->clears;
}

static inline uint32_t h5r_gl_pass_loads(const h5r_gl_pass *p, uint32_t attachments)
{
    return attachments & ~p->killed_at_start;
}

static inline uint32_t h5r_gl_pass_stores(const h5r_gl_pass *p, uint32_t attachments)
{
    return attachments & ~p->invalid;
}

/* Fully replaced planes for logical load accounting; no attachment invalidation.
 * Packed depth/stencil is counted together; colour remains independent. */
static inline uint32_t h5r_gl_full_clear(uint32_t flags, int has_color, int has_depth,
    int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t w, uint32_t h)
{
    if (x0 != 0 || y0 != 0 || x1 != (int32_t)w || y1 != (int32_t)h) return 0;
    return (flags & (has_color ? 1u : 0u)) |
        (has_depth && (flags & 6u) == 6u ? 6u : 0u);
}

/* Do two triangles (clip positions v[0..2], v[3..5] in D3D's 0..w depth) write every pixel of a w x h target?
 * They must be the two halves of one upright rectangle that ends no further than a quarter of a pixel inside the
 * target's edges: the outermost pixel centres are half a pixel inside them. NaN fails every test. */
static inline int h5r_gl_quad_covers(const float v[6][4], uint32_t w, uint32_t h)
{
    float x0 = v[0][0], x1 = x0, y0 = v[0][1], y1 = y0;
    unsigned seen[2] = { 0, 0 };
    if (!w || !h) return 0;
    for (int i = 0; i < 6; ++i) {
        if (!(v[i][3] == 1.0f && v[i][2] >= 0.0f && v[i][2] <= 1.0f)) return 0;
        if (v[i][0] < x0) x0 = v[i][0];
        if (v[i][0] > x1) x1 = v[i][0];
        if (v[i][1] < y0) y0 = v[i][1];
        if (v[i][1] > y1) y1 = v[i][1];
    }
    if (!(x0 <= -1.0f + 0.5f / (float)w && x1 >= 1.0f - 0.5f / (float)w &&
          y0 <= -1.0f + 0.5f / (float)h && y1 >= 1.0f - 0.5f / (float)h)) return 0;
    for (int i = 0; i < 6; ++i) {
        if (!(v[i][0] == x0 || v[i][0] == x1) || !(v[i][1] == y0 || v[i][1] == y1)) return 0;
        seen[i / 3] |= 1u << ((v[i][0] == x1 ? 1u : 0u) | (v[i][1] == y1 ? 2u : 0u));
    }
    /* three corners each, and the two missing ones on a diagonal */
    unsigned missing[2] = { 15u & ~seen[0], 15u & ~seen[1] };
    return (missing[0] == 1u && missing[1] == 8u) || (missing[0] == 8u && missing[1] == 1u) ||
           (missing[0] == 2u && missing[1] == 4u) || (missing[0] == 4u && missing[1] == 2u);
}

/* Never reopen a stale FBO merely to discard already-stored depth. */
static inline int h5r_gl_final_depth(uint32_t current, uint32_t fbo, uint32_t color,
    uint32_t shown, uint32_t depth, uint32_t automatic, uint32_t face, uint32_t level)
{
    return current == fbo && color == shown && depth && depth == automatic && !face && !level;
}
#endif
