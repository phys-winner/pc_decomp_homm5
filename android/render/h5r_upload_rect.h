/* Owned guest-layout dirty rectangles. No GL or guest-memory dependencies. */
#ifndef H5R_UPLOAD_RECT_H
#define H5R_UPLOAD_RECT_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct h5r_upload_rect {
    uint32_t rect[4], pitch;
    uint8_t *data;
} h5r_upload_rect;

static inline void h5r_upload_bounds(uint32_t out[4], const uint32_t in[4], uint32_t w, uint32_t h, int block)
{
    memcpy(out, in, 4 * sizeof *out);
    if (block) {
        out[0] &= ~3u; out[1] &= ~3u;
        out[2] = out[2] > w ? w : (out[2] + 3u) & ~3u;
        out[3] = out[3] > h ? h : (out[3] + 3u) & ~3u;
    }
    if (out[2] > w) out[2] = w;
    if (out[3] > h) out[3] = h;
}

/* Return -1 if a union would expose holes without a full system copy (flush
 * the old rect first), 0 on allocation failure, 1 on success. Rect coordinates
 * are texels; DXT edges have already been aligned and clamped to the level.
 * full is the current entire guest level, when available. It supplies holes;
 * old staged writes and then the newest write take precedence over it. */
static inline int h5r_upload_merge(h5r_upload_rect *p, const uint32_t r[4], uint32_t block_bytes,
    uint32_t bpp, const uint8_t *src, uint32_t src_pitch, const uint8_t *full, uint32_t full_pitch)
{
    uint32_t u[4];
    memcpy(u, r, sizeof u);
    if (p->data) {
        for (int i = 0; i < 2; ++i) {
            if (p->rect[i] < u[i]) u[i] = p->rect[i];
            if (p->rect[i + 2] > u[i + 2]) u[i + 2] = p->rect[i + 2];
        }
        uint32_t ix0 = r[0] > p->rect[0] ? r[0] : p->rect[0];
        uint32_t iy0 = r[1] > p->rect[1] ? r[1] : p->rect[1];
        uint32_t ix1 = r[2] < p->rect[2] ? r[2] : p->rect[2];
        uint32_t iy1 = r[3] < p->rect[3] ? r[3] : p->rect[3];
        uint64_t overlap = ix1 > ix0 && iy1 > iy0 ? (uint64_t)(ix1 - ix0) * (iy1 - iy0) : 0;
        uint64_t covered = (uint64_t)(r[2] - r[0]) * (r[3] - r[1]) +
            (uint64_t)(p->rect[2] - p->rect[0]) * (p->rect[3] - p->rect[1]) - overlap;
        if (!full && covered != (uint64_t)(u[2] - u[0]) * (u[3] - u[1])) return -1;
    }
    uint32_t unit = block_bytes ? 4u : 1u, bytes = block_bytes ? block_bytes : bpp;
    uint32_t cols = (u[2] - u[0] + unit - 1) / unit, rows = (u[3] - u[1] + unit - 1) / unit;
    uint64_t pitch64 = (uint64_t)cols * bytes, size64 = pitch64 * rows;
    if (!bytes || pitch64 > UINT32_MAX || size64 > SIZE_MAX || size64 > (8u << 20)) return 0;
    uint32_t pitch = (uint32_t)pitch64;
    if (p->data && !memcmp(u, p->rect, sizeof u)) {
        uint32_t write_rows = (r[3] - r[1] + unit - 1) / unit;
        uint32_t write_pitch = (r[2] - r[0] + unit - 1) / unit * bytes;
        uint8_t *at = p->data + (size_t)((r[1] - u[1]) / unit) * p->pitch + (size_t)((r[0] - u[0]) / unit) * bytes;
        for (uint32_t y = 0; y < write_rows; ++y) memcpy(at + (size_t)y * p->pitch, src + (size_t)y * src_pitch, write_pitch);
        return 1;
    }
    uint8_t *next = (uint8_t *)malloc((size_t)size64);
    if (!next) return 0;
    if (full) {
        const uint8_t *at = full + (size_t)(u[1] / unit) * full_pitch + (size_t)(u[0] / unit) * bytes;
        for (uint32_t y = 0; y < rows; ++y) memcpy(next + (size_t)y * pitch, at + (size_t)y * full_pitch, pitch);
    }
    if (p->data) {
        uint32_t old_rows = (p->rect[3] - p->rect[1] + unit - 1) / unit;
        uint8_t *at = next + (size_t)((p->rect[1] - u[1]) / unit) * pitch + (size_t)((p->rect[0] - u[0]) / unit) * bytes;
        for (uint32_t y = 0; y < old_rows; ++y) memcpy(at + (size_t)y * pitch, p->data + (size_t)y * p->pitch, p->pitch);
    }
    uint32_t write_rows = (r[3] - r[1] + unit - 1) / unit;
    uint32_t write_pitch = (r[2] - r[0] + unit - 1) / unit * bytes;
    uint8_t *at = next + (size_t)((r[1] - u[1]) / unit) * pitch + (size_t)((r[0] - u[0]) / unit) * bytes;
    for (uint32_t y = 0; y < write_rows; ++y) memcpy(at + (size_t)y * pitch, src + (size_t)y * src_pitch, write_pitch);
    free(p->data);
    p->data = next; p->pitch = pitch;
    memcpy(p->rect, u, sizeof u);
    return 1;
}
#endif
