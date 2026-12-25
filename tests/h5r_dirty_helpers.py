"""MSVC equivalents of the production Clang bit intrinsics for C fixtures."""
BUILTINS = r'''
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
static unsigned h5r_test_ctz64(uint64_t bits) {
    unsigned long index; _BitScanForward64(&index, bits); return (unsigned)index;
}
#define __builtin_ctzll(bits) h5r_test_ctz64(bits)
#define __builtin_popcountll(bits) __popcnt64(bits)
#endif
'''
