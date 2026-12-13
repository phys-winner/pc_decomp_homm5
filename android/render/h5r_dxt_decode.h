/* Exact DXT decoder from d3d9_format.c. Kept byte-identical by differential tests. */
static void h5r_rgb565(uint16_t c, uint8_t out[3])
{
    uint32_t r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    out[0] = (uint8_t)((r << 3) | (r >> 2));
    out[1] = (uint8_t)((g << 2) | (g >> 4));
    out[2] = (uint8_t)((b << 3) | (b >> 2));
}

static void h5r_decode_color_block(const uint8_t *block, uint8_t out[16][4], int force_four)
{
    uint16_t c0 = (uint16_t)(block[0] | (block[1] << 8)), c1 = (uint16_t)(block[2] | (block[3] << 8));
    uint32_t bits = (uint32_t)block[4] | ((uint32_t)block[5] << 8) | ((uint32_t)block[6] << 16) | ((uint32_t)block[7] << 24);
    uint8_t pal[4][4];
    h5r_rgb565(c0, pal[0]); h5r_rgb565(c1, pal[1]);
    pal[0][3] = pal[1][3] = 255;
    if (c0 > c1 || force_four) {
        for (int k = 0; k < 3; ++k) {
            pal[2][k] = (uint8_t)((2 * pal[0][k] + pal[1][k] + 1) / 3);
            pal[3][k] = (uint8_t)((pal[0][k] + 2 * pal[1][k] + 1) / 3);
        }
        pal[2][3] = pal[3][3] = 255;
    } else {
        for (int k = 0; k < 3; ++k) pal[2][k] = (uint8_t)((pal[0][k] + pal[1][k]) / 2);
        pal[2][3] = 255;
        pal[3][0] = pal[3][1] = pal[3][2] = pal[3][3] = 0;
    }
    for (int i = 0; i < 16; ++i) memcpy(out[i], pal[(bits >> (2 * i)) & 3], 4);
}

static void h5r_decode_alpha_block(const uint8_t *block, uint8_t out[16])
{
    uint8_t a0 = block[0], a1 = block[1];
    uint64_t bits = 0;
    for (int i = 0; i < 6; ++i) bits |= (uint64_t)block[2 + i] << (8 * i);
    uint8_t pal[8];
    pal[0] = a0; pal[1] = a1;
    if (a0 > a1) {
        for (int i = 1; i < 7; ++i) pal[1 + i] = (uint8_t)(((7 - i) * a0 + i * a1 + 3) / 7);
    } else {
        for (int i = 1; i < 5; ++i) pal[1 + i] = (uint8_t)(((5 - i) * a0 + i * a1 + 2) / 5);
        pal[6] = 0; pal[7] = 255;
    }
    for (int i = 0; i < 16; ++i) out[i] = pal[(bits >> (3 * i)) & 7];
}

static void dxt_decode_blocks(int conv, const uint8_t *src, uint32_t width, uint32_t height, uint32_t pitch,
    uint8_t *dst, uint32_t channels)
{
    uint32_t bw = (width + 3) / 4, bh = (height + 3) / 4;
    uint32_t block_bytes = (conv == CONV_DXT1 || conv == CONV_ATI1) ? 8 : 16;
    for (uint32_t by = 0; by < bh; ++by) {
        const uint8_t *row = src + (size_t)by * pitch;
        for (uint32_t bx = 0; bx < bw; ++bx) {
            const uint8_t *block = row + (size_t)bx * block_bytes;
            uint8_t texels[16][4];
            uint8_t alpha[16], second[16];
            switch (conv) {
            case CONV_DXT1:
                h5r_decode_color_block(block, texels, 0);
                break;
            case CONV_DXT3:
                h5r_decode_color_block(block + 8, texels, 1);
                for (int i = 0; i < 16; ++i) {
                    uint8_t nib = (uint8_t)((block[i / 2] >> (4 * (i & 1))) & 15);
                    texels[i][3] = (uint8_t)(nib * 17);
                }
                break;
            case CONV_DXT5:
                h5r_decode_color_block(block + 8, texels, 1);
                h5r_decode_alpha_block(block, alpha);
                for (int i = 0; i < 16; ++i) texels[i][3] = alpha[i];
                break;
            case CONV_ATI1:
                h5r_decode_alpha_block(block, alpha);
                for (int i = 0; i < 16; ++i) texels[i][0] = alpha[i];
                break;
            case CONV_ATI2:
                /* D3D9 ATI2: the first block holds the second (green) channel. */
                h5r_decode_alpha_block(block, second);
                h5r_decode_alpha_block(block + 8, alpha);
                for (int i = 0; i < 16; ++i) { texels[i][0] = alpha[i]; texels[i][1] = second[i]; }
                break;
            }
            for (uint32_t y = 0; y < 4; ++y) {
                uint32_t py = by * 4 + y;
                if (py >= height) break;
                for (uint32_t x = 0; x < 4; ++x) {
                    uint32_t px = bx * 4 + x;
                    if (px >= width) break;
                    uint8_t *d = dst + ((size_t)py * width + px) * channels;
                    for (uint32_t c = 0; c < channels; ++c) d[c] = texels[y * 4 + x][c];
                }
            }
        }
    }
}

