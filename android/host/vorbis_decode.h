/* The rest of FMOD's Vorbis decoder (libvorbis of 2003, lifted from fmod.dll, the same file in the three editions):
 * the residue with its Huffman reader, the floor curve, the channel coupling, the overlap-add and the conversion to
 * 16-bit samples. Every function works on the guest's own structures and leaves in them what the original leaves:
 * the bit reader's position, the counters, the block's local store. Integers are the same bit for bit; a sample
 * can differ in its last place, because the game's control word chops every x87 result to 24 bits and this code
 * rounds to nearest, as mdct_backward (vorbis_native.c) does. With a control word that rounds to nearest
 * at 24 bits both are equal bit for bit (tests/test_vorbis_decode.py). Included by vorbis_native.c only. */
#ifndef VORBIS_DECODE_H
#define VORBIS_DECODE_H
#ifdef __aarch64__
#include <arm_neon.h>
#endif

enum { VD_BLOCK_ALLOC = 0x11037E5E, VD_FLOOR_TABLE = 0x11051168, VD_FLOOR_TYPES = 0x11050EBC, VD_RESIDUE_TYPES = 0x11050EC4,
       VD_MDCT = 0x1103A40A, VD_ENDIAN = 0x11036A3C, VD_PCMOUT = 0x11038ACC, VD_PACKET = 0x11036429, VD_INFO = 0x110366A9,
       VD_READ = 0x11038B1C, VD_CHANNELS = 8 };

static inline float *vd_floats(uint32_t address) { return (float *)GPTR(address); }

/* ---- oggpack_buffer: +0 endbyte, +4 endbit, +8 buffer, +12 ptr, +16 storage */
typedef struct vd_bits { uint32_t at, ptr; int32_t byte, bit, storage; } vd_bits;

static vd_bits vd_open(uint32_t at)
{
    return (vd_bits){at, guest_word(at + 12), (int32_t)guest_word(at), (int32_t)guest_word(at + 4), (int32_t)guest_word(at + 16)};
}
static void vd_close(const vd_bits *b)
{
    store_word(b->at, (uint32_t)b->byte); store_word(b->at + 4, (uint32_t)b->bit); store_word(b->at + 12, b->ptr);
}
/* oggpack_look: -1 past the end; the bytes behind the last whole word one by one, as the original reads them. */
static inline int32_t vd_look(const vd_bits *b, int32_t n)
{
    const int32_t total = n + b->bit;
    const uint8_t *p = GPTR(b->ptr);
    uint64_t v;
    if (__builtin_expect(b->byte + 8 <= b->storage, 1)) memcpy(&v, p, 8);
    else {
        if (b->byte + 4 >= b->storage && total + b->byte * 8 > b->storage * 8) return -1;
        v = p[0];
        if (total > 8) v |= (uint64_t)p[1] << 8;
        if (total > 16) v |= (uint64_t)p[2] << 16;
        if (total > 24) v |= (uint64_t)p[3] << 24;
        if (total > 32) v |= (uint64_t)p[4] << 32;
    }
    return (int32_t)(uint32_t)((v >> b->bit) & (((uint64_t)1 << n) - 1u));
}
static inline void vd_skip(vd_bits *b, int32_t n)
{
    const int32_t at = n + b->bit;
    b->bit = at & 7;
    b->ptr += (uint32_t)(at / 8);
    b->byte += at / 8;
}

/* ---- codebook */
typedef struct vd_book {
    int32_t dim, used, first_bits, longest;
    const float *values; const uint32_t *codes, *first; const int8_t *lengths;
} vd_book;

static vd_book vd_codebook(uint32_t at)
{
    return (vd_book){(int32_t)guest_word(at), (int32_t)guest_word(at + 8), (int32_t)guest_word(at + 0x20), (int32_t)guest_word(at + 0x24),
        vd_floats(guest_word(at + 0xC)), (const uint32_t *)GPTR(guest_word(at + 0x10)), (const uint32_t *)GPTR(guest_word(at + 0x1C)),
        (const int8_t *)GPTR(guest_word(at + 0x18))};
}
static inline uint32_t vd_reverse(uint32_t x)
{
#ifdef __aarch64__
    return __builtin_bitreverse32(x);
#else
    x = x >> 16 | x << 16;
    x = (x >> 8 & 0x00FF00FFu) | (x << 8 & 0xFF00FF00u);
    x = (x >> 4 & 0x0F0F0F0Fu) | (x << 4 & 0xF0F0F0F0u);
    x = (x >> 2 & 0x33333333u) | (x << 2 & 0xCCCCCCCCu);
    return (x >> 1 & 0x55555555u) | (x << 1 & 0xAAAAAAAAu);
#endif
}
/* decode_packed_entry_number: the entry, or -1 */
static inline int32_t vd_entry(const vd_book *k, vd_bits *b)
{
    int32_t lo = 0, hi = k->used, read = k->longest, seen = vd_look(b, k->first_bits);
    if (seen >= 0) {
        const uint32_t entry = k->first[seen];
        if (__builtin_expect(!(entry & 0x80000000u), 1)) {
            vd_skip(b, k->lengths[entry - 1u]);
            return (int32_t)(entry - 1u);
        }
        lo = (int32_t)(entry >> 15 & 0x7FFFu);
        hi -= (int32_t)(entry & 0x7FFFu);
    }
    seen = vd_look(b, read);
    while (seen < 0 && read > 1) seen = vd_look(b, --read);
    if (seen < 0) return -1;
    const uint32_t word = vd_reverse((uint32_t)seen);
    while (hi - lo > 1) {
        const int32_t p = (hi - lo) >> 1;
        if (k->codes[lo + p] > word) hi -= p; else lo += p;
    }
    if (k->lengths[lo] <= read) { vd_skip(b, k->lengths[lo]); return lo; }
    vd_skip(b, read);
    return -1;
}

/* vorbis_book_decodevv_add: 0, or -1 at the end of the packet */
static int vd_add_vectors(const vd_book *k, vd_bits *bits, float *const *a, int32_t offset, int32_t ch, int32_t n)
{
    int32_t i = offset / ch, channel = 0;
    const int32_t end = (offset + n) / ch, dim = k->dim;
    vd_bits b = *bits;                    /* in registers: a sample's store cannot change it */
    int bad = 0;
    while (i < end) {
        const int32_t entry = vd_entry(k, &b);
        if (entry < 0) { bad = -1; break; }
        const float *t = k->values + (ptrdiff_t)(int32_t)((uint32_t)entry * (uint32_t)dim);
        if (ch == 2 && !(dim & 1)) {
            float *l = a[0] + i, *r = a[1] + i;
            for (int32_t j = 0; j < dim; j += 2) { *l++ += t[j]; *r++ += t[j + 1]; }
            i += dim / 2;
        } else if (ch == 1) {
            float *l = a[0] + i;
            for (int32_t j = 0; j < dim; ++j) l[j] += t[j];
            i += dim > 0 ? dim : 0;
        } else for (int32_t j = 0; j < dim; ++j) {
            a[channel][i] += t[j];
            if (++channel == ch) { channel = 0; ++i; }
        }
    }
    *bits = b;
    return bad;
}

/* res2_inverse(vb, look, in, nonzero, ch). 0: not done, nothing changed. */
static int vd_residue(uint32_t sp)
{
    const uint32_t vb = guest_word(sp + 4), look = guest_word(sp + 8), in = guest_word(sp + 12), nonzero = guest_word(sp + 16);
    const int32_t ch = (int32_t)guest_word(sp + 20);
    const uint32_t info = guest_word(look), phrases = guest_word(look + 0x10);
    const int32_t each = (int32_t)guest_word(info + 8), words_of = (int32_t)guest_word(phrases);
    if (ch < 1 || ch > VD_CHANNELS || each < 1 || words_of < 1) return 0;
    const int32_t begin = (int32_t)guest_word(info), parts = ((int32_t)guest_word(info + 4) - begin) / each;
    const uint32_t args[2] = {vb, (uint32_t)((parts + words_of - 1) / words_of) * 4u};
    const uint32_t words = void_call_guest(VD_BLOCK_ALLOC, 2, args, 0);
    int32_t used = 0;
    while (used < ch && !guest_word(nonzero + 4u * (uint32_t)used)) ++used;
    if (used == ch) return 1;
    const int32_t stages = (int32_t)guest_word(look + 8);
    const uint32_t books = guest_word(look + 0x14), map = guest_word(look + 0x1C);
    float *a[VD_CHANNELS];
    for (int32_t c = 0; c < ch; ++c) a[c] = vd_floats(guest_word(in + 4u * (uint32_t)c));
    const vd_book phrase = vd_codebook(phrases);
    const int16_t *index = (const int16_t *)GPTR(guest_word(phrases + 0x14));
    vd_bits bits = vd_open(vb + 4);
    for (int32_t s = 0; s < stages; ++s) {
        uint32_t word = words;
        for (int32_t i = 0; i < parts; word += 4) {
            if (!s) {
                const int32_t entry = vd_entry(&phrase, &bits), value = entry < 0 ? entry : index[entry];
                if (value == -1) goto done;
                const uint32_t list = guest_word(map + 4u * (uint32_t)value);
                store_word(word, list);
                if (!list) goto done;
            }
            const uint32_t *classes = (const uint32_t *)GPTR(guest_word(word));
            for (int32_t k = 0; k < words_of && i < parts; ++k, ++i) {
                const uint32_t class = classes[k];
                if (!(guest_word(info + 0x14 + 4u * class) & 1u << (s & 31))) continue;
                const uint32_t book = guest_word(guest_word(books + 4u * class) + 4u * (uint32_t)s);
                if (!book) continue;
                const vd_book stage = vd_codebook(book);
                if (vd_add_vectors(&stage, &bits, a, i * each + begin, ch, each)) goto done;
            }
        }
    }
done:
    vd_close(&bits);
    return 1;
}

/* ---- floor1_inverse2(vb, look, memo, out). Returns its result. */
static uint32_t vd_floor(uint32_t sp)
{
    const uint32_t vb = guest_word(sp + 4), look = guest_word(sp + 8), memo = guest_word(sp + 12), info = guest_word(look + 0x510);
    float *restrict out = vd_floats(guest_word(sp + 16));
    const uint32_t setup = guest_word(guest_word(guest_word(vb + 0x40) + 4) + 0x1C);
    const int32_t n = (int32_t)guest_word(setup + 4u * guest_word(vb + 0x1C)) / 2;
    if (!memo) { memset(out, 0, (size_t)(uint32_t)n * 4u); return 0; }
    const int32_t scale = (int32_t)guest_word(info + 0x340), posts = (int32_t)guest_word(look + 0x504);
    const float *restrict table = vd_floats(VD_FLOOR_TABLE);
    int32_t x = 0, y = (int32_t)guest_word(memo) * scale;
    for (int32_t j = 1; j < posts; ++j) {
        const uint32_t post = guest_word(look + 0x104 + 4u * (uint32_t)j), value = guest_word(memo + 4u * post);
        if (value & ~0x7FFFu) continue;
        const int32_t y1 = (int32_t)value * scale, x1 = (int32_t)guest_word(info + 0x344 + 4u * post);
        const int32_t dy = y1 - y, width = x1 - x;
        const int32_t base = width ? dy / width : 0;
        int32_t rest = base * width, error = 0, at = y;
        const int32_t step = dy < 0 ? base - 1 : base + 1;
        rest = (dy < 0 ? -dy : dy) - (rest < 0 ? -rest : rest);
        out[x] *= table[at];
        for (int32_t i = x + 1; i < x1; ++i) {
            const int32_t left = error + rest, over = left >= width;
            at += over ? step : base;
            error = over ? left - width : left;
            out[i] *= table[at];
        }
        x = x1; y = y1;
    }
    const float level = table[y];
    for (int32_t i = x; i < n; ++i) out[i] *= level;
    return 1;
}

/* ---- the channel coupling of mapping0_inverse */
static void vd_uncouple(float *restrict m, float *restrict a, int32_t n)
{
    int32_t j = 0;
#ifdef __aarch64__
    const uint32x4_t sign = vdupq_n_u32(0x80000000u);
    for (; j + 4 <= n; j += 4) {
        const float32x4_t mag = vld1q_f32(m + j), ang = vld1q_f32(a + j);
        const uint32x4_t first = vcgtzq_f32(ang);
        /* mag > 0: ang, else -ang; the sum goes to the magnitude for ang <= 0, the difference to the angle for ang > 0 */
        const float32x4_t d = vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(ang), vbicq_u32(sign, vcgtzq_f32(mag))));
        vst1q_f32(m + j, vbslq_f32(first, mag, vaddq_f32(mag, d)));
        vst1q_f32(a + j, vbslq_f32(first, vsubq_f32(mag, d), mag));
    }
#endif
    for (; j < n; ++j) {
        const float mag = m[j], ang = a[j];
        if (mag > 0) {
            if (ang > 0) a[j] = mag - ang;
            else { a[j] = mag; m[j] = mag + ang; }
        } else if (ang > 0) a[j] = mag + ang;
        else { a[j] = mag; m[j] = mag - ang; }
    }
}

/* mapping0_inverse(vb, info). 0: not done, nothing changed. */
static int vd_mapping(uint32_t sp)
{
    const uint32_t vb = guest_word(sp + 4), info = guest_word(sp + 8), vd = guest_word(vb + 0x40), vi = guest_word(vd + 4),
        state = guest_word(vd + 0x68), setup = guest_word(vi + 0x1C), window = guest_word(vb + 0x1C), pcm = guest_word(vb);
    const int32_t channels = (int32_t)guest_word(vi + 4), n = (int32_t)guest_word(setup + 4u * window);
    if (channels < 1 || channels > VD_CHANNELS || n < 0) return 0;
    /* the original's four arrays, where the callees find them: below the frame, in guest memory */
    const uint32_t frame = g_esp, bundle = frame - 0x40u - 4u * 4u * VD_CHANNELS, zero = bundle + 4u * VD_CHANNELS;
    uint32_t memo[VD_CHANNELS], nonzero[VD_CHANNELS];
    g_esp = bundle;
    store_word(vb + 0x24, (uint32_t)n);
    for (int32_t i = 0; i < channels; ++i) {
        const uint32_t floor = guest_word(info + 0x404 + 4u * guest_word(info + 4 + 4u * (uint32_t)i));
        const uint32_t kind = guest_word(VD_FLOOR_TYPES + 4u * guest_word(setup + 0x320 + 4u * floor));
        const uint32_t args[2] = {vb, guest_word(guest_word(state + 0x30) + 4u * floor)};
        memo[i] = void_call_guest(guest_word(kind + 0x14), 2, args, 0);
        nonzero[i] = memo[i] != 0;
        memset(GPTR(guest_word(pcm + 4u * (uint32_t)i)), 0, (size_t)(uint32_t)n * 4u >> 1);
    }
    const int32_t steps = (int32_t)guest_word(info + 0x484);
    for (int32_t i = 0; i < steps; ++i) {
        const uint32_t m = guest_word(info + 0x488 + 4u * (uint32_t)i), a = guest_word(info + 0x888 + 4u * (uint32_t)i);
        if (nonzero[m] || nonzero[a]) nonzero[m] = nonzero[a] = 1;
    }
    const int32_t maps = (int32_t)guest_word(info);
    for (int32_t i = 0; i < maps; ++i) {
        uint32_t count = 0;
        for (int32_t j = 0; j < channels; ++j) if (guest_word(info + 4 + 4u * (uint32_t)j) == (uint32_t)i) {
            store_word(zero + 4u * count, nonzero[j]);
            store_word(bundle + 4u * count++, guest_word(pcm + 4u * (uint32_t)j));
        }
        const uint32_t residue = guest_word(info + 0x444 + 4u * (uint32_t)i);
        const uint32_t kind = guest_word(VD_RESIDUE_TYPES + 4u * guest_word(setup + 0x520 + 4u * residue));
        const uint32_t args[5] = {vb, guest_word(guest_word(state + 0x34) + 4u * residue), bundle, zero, count};
        void_call_guest(guest_word(kind + 0x1C), 5, args, 0);
    }
    for (int32_t i = steps - 1; i >= 0; --i)
        vd_uncouple(vd_floats(guest_word(pcm + 4u * guest_word(info + 0x488 + 4u * (uint32_t)i))),
                    vd_floats(guest_word(pcm + 4u * guest_word(info + 0x888 + 4u * (uint32_t)i))), n / 2);
    for (int32_t i = 0; i < channels; ++i) {
        const uint32_t floor = guest_word(info + 0x404 + 4u * guest_word(info + 4 + 4u * (uint32_t)i));
        const uint32_t kind = guest_word(VD_FLOOR_TYPES + 4u * guest_word(setup + 0x320 + 4u * floor));
        const uint32_t args[4] = {vb, guest_word(guest_word(state + 0x30) + 4u * floor), memo[i], guest_word(pcm + 4u * (uint32_t)i)};
        void_call_guest(guest_word(kind + 0x18), 4, args, 0);
    }
    for (int32_t i = 0; i < channels; ++i) {
        const uint32_t samples = guest_word(pcm + 4u * (uint32_t)i);
        const uint32_t args[3] = {guest_word(guest_word(state + 0xC + 4u * window)), samples, samples};
        void_call_guest(VD_MDCT, 3, args, 0);
    }
    g_esp = frame;
    return 1;
}

/* ---- vorbis_synthesis_blockin(v, vb): the overlap-add; the lifted body then does everything else with a stream
 * of 0 channels. The guest machine is held and that way through it has no loop, so nobody sees the 0. */
static void vd_overlap(float *restrict pcm, const float *restrict p, const float *restrict w, int32_t n)
{
    int32_t i = 0;
#ifdef __aarch64__
    for (; i + 4 <= n; i += 4) {
        float32x4_t falling = vrev64q_f32(vld1q_f32(w + n - 4 - i));
        falling = vextq_f32(falling, falling, 2);
        vst1q_f32(pcm + i, vaddq_f32(vmulq_f32(vld1q_f32(p + i), vld1q_f32(w + i)), vmulq_f32(vld1q_f32(pcm + i), falling)));
    }
#endif
    for (; i < n; ++i) pcm[i] = p[i] * w[i] + pcm[i] * w[n - 1 - i];
}
/* 0: not done, nothing changed */
static int vd_blockin(uint32_t sp, void (*original)(void))
{
    const uint32_t v = guest_word(sp + 4), vb = guest_word(sp + 8);
    const int32_t returned = (int32_t)guest_word(v + 0x18);
    if (!vb || ((int32_t)guest_word(v + 0x14) > returned && returned != -1) || !guest_word(vb)) return 0;
    const uint32_t vi = guest_word(v + 4), setup = guest_word(vi + 0x1C), state = guest_word(v + 0x68);
    const int32_t before = (int32_t)guest_word(v + 0x28), now = (int32_t)guest_word(vb + 0x1C), channels = (int32_t)guest_word(vi + 4);
    const int32_t n0 = (int32_t)guest_word(setup) / 2, n1 = (int32_t)guest_word(setup + 4) / 2, n = (int32_t)guest_word(setup + 4u * (uint32_t)now) / 2;
    if (channels < 1 || n0 < 0 || n1 < n0 || n < 0) return 0;
    const int32_t centre = guest_word(v + 0x30) ? n1 : 0, previous = centre ? 0 : n1, side = n1 / 2 - n0 / 2;
    const float *small = vd_floats(guest_word(state + 4)), *large = vd_floats(guest_word(state + 8));
    for (int32_t j = 0; j < channels; ++j) {
        float *out = vd_floats(guest_word(guest_word(v + 8) + 4u * (uint32_t)j)), *pcm = out + previous;
        const float *p = vd_floats(guest_word(guest_word(vb) + 4u * (uint32_t)j));
        if (before && now) vd_overlap(pcm, p, large, n1);
        else if (before) vd_overlap(pcm + side, p, small, n0);
        else if (now) {
            vd_overlap(pcm, p + side, small, n0);
            if (n1 / 2 + n0 / 2 > n0) memmove(pcm + n0, p + side + n0, (size_t)(n1 / 2 + n0 / 2 - n0) * 4u);
        } else vd_overlap(pcm, p, small, n0);
        memmove(out + centre, p + n, (size_t)n * 4u);
    }
    store_word(vi + 4, 0);
    original();
    store_word(vi + 4, (uint32_t)channels);
    return 1;
}

/* ---- ov_read(vf, buffer, length, bigendian, word, signed, bitstream) for signed 16-bit samples of this byte order */
static inline int16_t vd_sample(float x, int chop)
{
    x *= 32768.0f;
    const int32_t v = !(x < 2147483648.0f && x >= -2147483648.0f) ? INT32_MIN : chop ? (int32_t)x : (int32_t)lrintf(x);
    return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}
#ifdef __aarch64__
static inline int16x4_t vd_samples4(const float *x, int chop)
{
    const float32x4_t v = vmulq_n_f32(vld1q_f32(x), 32768.0f);
    /* fistp gives 0x80000000 for what does not fit and for a NaN; so does this */
    return vqmovn_s32(vbslq_s32(vcltq_f32(v, vdupq_n_f32(2147483648.0f)), chop ? vcvtq_s32_f32(v) : vcvtnq_s32_f32(v), vdupq_n_s32(INT32_MIN)));
}
#endif
static void vd_convert(uint32_t to, const float *const *in, int32_t channels, int32_t n, int chop)
{
    uint8_t *out = GPTR(to);
    int32_t i = 0;
#ifdef __aarch64__
    if (channels == 2) for (; i + 8 <= n; i += 8) {
        const int16x8x2_t v = {{vcombine_s16(vd_samples4(in[0] + i, chop), vd_samples4(in[0] + i + 4, chop)),
                                vcombine_s16(vd_samples4(in[1] + i, chop), vd_samples4(in[1] + i + 4, chop))}};
        vst2q_s16((int16_t *)(out + 4 * (size_t)i), v);
    }
    else if (channels == 1) for (; i + 8 <= n; i += 8)
        vst1q_s16((int16_t *)(out + 2 * (size_t)i), vcombine_s16(vd_samples4(in[0] + i, chop), vd_samples4(in[0] + i + 4, chop)));
#endif
    for (; i < n; ++i) for (int32_t c = 0; c < channels; ++c) {
        const int16_t v = vd_sample(in[c][i], chop);
        memcpy(out + 2 * ((size_t)i * (size_t)channels + (size_t)c), &v, 2);
    }
}
/* 0: not done, nothing changed; else *result is set */
static int vd_read(uint32_t sp, uint32_t *result)
{
    const uint32_t vf = guest_word(sp + 4), rounding = g_fpu_cw & 0x0C00u;
    if (guest_word(sp + 0x14) != 2 || guest_word(sp + 0x10) || !guest_word(sp + 0x18) || (rounding && rounding != 0x0C00u) ||
        (int32_t)guest_word(vf + 0x58) < 2) return 0;
    if (void_call_guest(VD_ENDIAN, 0, NULL, 0)) return 0;
    const uint32_t frame = g_esp, slot = frame - 0x20u, dsp = vf + 0x1D8u;
    int32_t samples;
    g_esp = slot - 0x20u;
    for (;;) {
        if (guest_word(vf + 0x58) == 4) {
            const uint32_t args[2] = {dsp, slot};
            samples = (int32_t)void_call_guest(VD_PCMOUT, 2, args, 0);
            if (samples) break;
        }
        const uint32_t args[4] = {vf, 0, 1, 1};
        const int32_t packet = (int32_t)void_call_guest(VD_PACKET, 4, args, 0);
        if (packet > 0) continue;
        *result = packet == -2 ? 0 : (uint32_t)packet;
        g_esp = frame;
        return 1;
    }
    *result = (uint32_t)samples;
    if (samples > 0) {
        const uint32_t which[2] = {vf, 0xFFFFFFFFu}, pcm = guest_word(slot);
        const int32_t channels = (int32_t)guest_word(void_call_guest(VD_INFO, 2, which, 0) + 4), size = 2 * channels;
        const int32_t room = size ? (int32_t)guest_word(sp + 0xC) / size : 0;
        if (samples > room) samples = room;
        *result = 0xFFFFFF7Du;                                    /* OV_EINVAL */
        if (samples > 0) {
            const uint32_t to = guest_word(sp + 8);
            if (channels <= VD_CHANNELS) {
                const float *in[VD_CHANNELS];
                for (int32_t c = 0; c < channels; ++c) in[c] = vd_floats(guest_word(pcm + 4u * (uint32_t)c));
                vd_convert(to, in, channels, samples, rounding != 0);
            } else for (int32_t c = 0; c < channels; ++c) {
                const float *in = vd_floats(guest_word(pcm + 4u * (uint32_t)c));
                for (int32_t i = 0; i < samples; ++i) {
                    const int16_t v = vd_sample(in[i], rounding != 0);
                    memcpy(GPTR(to + 2u * ((uint32_t)i * (uint32_t)channels + (uint32_t)c)), &v, 2);
                }
            }
            const uint32_t args[2] = {dsp, (uint32_t)samples};
            void_call_guest(VD_READ, 2, args, 0);
            uint64_t position = guest_word(vf + 0x50) | (uint64_t)guest_word(vf + 0x54) << 32;
            position += (uint64_t)(int64_t)samples;
            store_word(vf + 0x50, (uint32_t)position); store_word(vf + 0x54, (uint32_t)(position >> 32));
            const uint32_t stream = guest_word(sp + 0x1C);
            if (stream) store_word(stream, guest_word(vf + 0x60));
            *result = (uint32_t)(size * samples);
        }
    }
    g_esp = frame;
    return 1;
}
#endif
