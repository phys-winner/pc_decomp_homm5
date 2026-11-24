/* DXT decoded to tight RGBA, stored as ETC2 RGBA blocks for GPUs without BC1-3.
 * etcpak wants 4x4 BGRA (byte 0 = B), the same packing texconv's encode_level uses.
 * One block row at a time: the decoded image is already resident, and a full BGRA
 * copy of a 2k map texture would sit on top of it during the load. */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include "ProcessRGB.hpp"

extern "C" int h5r_store_etc2_rgba(const uint8_t *rgba, uint32_t width, uint32_t height,
    uint32_t src_pitch, uint8_t *dst)
{
    if (!rgba || !dst || !width || !height || src_pitch < width * 4u) return 0;
    uint32_t pw = (width + 3u) & ~3u;
    uint32_t ph = (height + 3u) & ~3u;
    uint32_t *strip = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)pw * 4u);
    if (!strip) return 0;
    uint64_t *out = (uint64_t *)dst;
    for (uint32_t y0 = 0; y0 < ph; y0 += 4u) {
        for (uint32_t row = 0; row < 4u; ++row) {
            uint32_t sy = y0 + row;
            if (sy >= height) sy = height - 1u;
            const uint8_t *src = rgba + (size_t)sy * src_pitch;
            uint32_t *dst_row = strip + (size_t)row * pw;
            for (uint32_t x = 0; x < pw; ++x) {
                uint32_t sx = x < width ? x : width - 1u;
                const uint8_t *p = src + (size_t)sx * 4u;
                dst_row[x] = (uint32_t)p[2] | ((uint32_t)p[1] << 8) | ((uint32_t)p[0] << 16) |
                    ((uint32_t)p[3] << 24);
            }
        }
        CompressEtc2Rgba(strip, out, pw / 4u, pw, true);
        out += (size_t)(pw / 4u) * 2u;
    }
    free(strip);
    return 1;
}
