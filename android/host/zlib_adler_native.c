#include "zlib_adler_native.h"
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

uint32_t h5z_adler32(uint32_t seed, const uint8_t *buffer, uint32_t length)
{
    uint32_t a = seed & 65535u, b = seed >> 16;
    /* The guest tests len == 1 BEFORE testing NULL. The adapter sends that
     * exceptional NULL request to the original, preserving its memory access. */
    if (length < 16) return h5z_adler_tiny(seed, buffer, length);
    if (!buffer) return 1;
    while (length) {
        uint32_t n = length < 5552u ? length : 5552u;
        length -= n;
#if defined(__aarch64__)
        const uint8_t weights[16] = {16,15,14,13,12,11,10,9,8,7,6,5,4,3,2,1};
        const uint8x16_t w = vld1q_u8(weights);
        /* Accumulate eight independent 16-byte sums before the horizontal
         * reductions. This removes the serial ADDV dependency per vector.
         * 128*a plus the weighted sums deliberately wraps exactly like the
         * original NMAX block, including non-canonical initial seeds. */
        while (n >= 128) {
            uint32x4_t sums = vdupq_n_u32(0), weighted = vdupq_n_u32(0);
            uint32x4_t prefixes = vdupq_n_u32(0);
            for (unsigned i = 0; i < 8; ++i) {
                uint8x16_t v = vld1q_u8(buffer + 16u * i);
                prefixes = vaddq_u32(prefixes, sums);
                sums = vpadalq_u16(sums, vpaddlq_u8(v));
                uint16x8_t lo = vmull_u8(vget_low_u8(v), vget_low_u8(w));
                uint16x8_t hi = vmull_u8(vget_high_u8(v), vget_high_u8(w));
                weighted = vpadalq_u16(weighted, vaddq_u16(lo, hi));
            }
            b += 128u * a + 16u * vaddvq_u32(prefixes) + vaddvq_u32(weighted);
            a += vaddvq_u32(sums);
            buffer += 128; n -= 128;
        }
        while (n >= 16) {
            uint8x16_t v = vld1q_u8(buffer);
            uint16x8_t lo = vmull_u8(vget_low_u8(v), vget_low_u8(w));
            uint16x8_t hi = vmull_u8(vget_high_u8(v), vget_high_u8(w));
            b += 16u * a + vaddlvq_u16(vaddq_u16(lo, hi));
            a += vaddlvq_u8(v);
            buffer += 16; n -= 16;
        }
#endif
        /* Unsigned 32-bit accumulation deliberately matches the DLL even if
         * an unusual seed overflows the first NMAX block. */
        while (n--) { a += *buffer++; b += a; }
        a %= 65521u; b %= 65521u;
    }
    return (b << 16) | a;
}
