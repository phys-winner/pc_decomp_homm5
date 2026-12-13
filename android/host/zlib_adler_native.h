/* zlib1.dll 1.2.3 Adler semantics, including non-canonical seeds. */
#ifndef H5_ZLIB_ADLER_NATIVE_H
#define H5_ZLIB_ADLER_NATIVE_H
#include <stdint.h>
#include <stddef.h>
#if defined(__clang__) || defined(__GNUC__)
#define H5Z_INLINE static inline __attribute__((always_inline))
#else
#define H5Z_INLINE static __forceinline
#endif
/* len < 16 only. Preserve 1.2.3's special len-one/non-canonical-seed
 * behavior; for the other short paths 2^16 == 15 (mod 65521) eliminates
 * division. The bound is below 2^21, so one fold and subtraction suffice. */
H5Z_INLINE uint32_t h5z_adler_tiny(uint32_t seed, const uint8_t *p, uint32_t len)
{
    uint32_t a = seed & 65535u, b = seed >> 16;
    if (len == 1) {
        a += *p;
        if (a >= 65521u) a -= 65521u;
        b += a;
        if (b >= 65521u) b -= 65521u;
        return (b << 16) | a;
    }
    if (!p) return 1;
    while (len--) { a += *p++; b += a; }
    if (a >= 65521u) a -= 65521u;
    b = (b & 65535u) + 15u * (b >> 16);
    if (b >= 65521u) b -= 65521u;
    return (b << 16) | a;
}
#undef H5Z_INLINE
uint32_t h5z_adler32(uint32_t seed, const uint8_t *buffer, uint32_t length);
#endif
