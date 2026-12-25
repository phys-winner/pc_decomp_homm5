/* Exact NGScene stream assembly. Canonical guest bodies and PGO CFGs stay
 * intact; late routes select this host region. The three editions have
 * identical normalized instruction streams and call contracts. */
#define RECOMP_GENERATED_CODE
#define RECOMP_LOCAL_REGS
#include "host.h"
#include <string.h>
#include "native_mode.h"
#ifndef H5_STREAM_EDITION
#define H5_STREAM_EDITION 0
#endif
#if H5_STREAM_EDITION == 0
#define STREAM_ENTRY 0x00CF9BE0u
#define STREAM_LIGHT sub_00CFA830
#define STREAM_ORIGINAL sub_00CF9BE0
#elif H5_STREAM_EDITION == 1
#define STREAM_ENTRY 0x00BE4DB0u
#define STREAM_LIGHT sub_00BE5A00
#define STREAM_ORIGINAL sub_00BE4DB0
#elif H5_STREAM_EDITION == 2
#define STREAM_ENTRY 0x008FEBF0u
#define STREAM_LIGHT sub_008FF9D0
#define STREAM_ORIGINAL sub_008FEBF0
#else
#error Unsupported H5_STREAM_EDITION
#endif
extern void STREAM_LIGHT(void);
extern void STREAM_ORIGINAL(void);
static inline uint32_t stream_load32(uint32_t address)
{ uint32_t value; memcpy(&value, GPTR(address), 4); return value; }
static inline uint16_t stream_load16(uint32_t address)
{ uint16_t value; memcpy(&value, GPTR(address), 2); return value; }
static inline void stream_store32(uint32_t address, uint32_t value)
{ memcpy(GPTR(address), &value, 4); }
static inline int stream_apart(uint64_t a, uint64_t an, uint64_t b, uint64_t bn)
{ return a + an <= b || b + bn <= a; }
static inline int stream_fits(uint64_t at, uint64_t size)
{ return at + size <= 0x100000000ull; }

/* Vertices between a prefetch and its use. The file stream-prefetch-original with 1: none. */
static uint32_t stream_ahead(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    return void_native_mode_get(&cache, "stream-prefetch-original", "[stream-prefetch] original=%d (cached for this process)")
        ? UINT32_MAX / 2u : 16u;
}

typedef uint32_t stream_w4 __attribute__((vector_size(16)));

typedef struct { uint8_t *out; const uint8_t *record, *list, *xyz, *light, *a0, *a1, *c0, *c1; } stream_mesh;

/* The vertices of one mesh, 32 bytes each: position and light in the first half, texture coordinates and the two
 * colours with their alphas in the second. mode: the colours are grey (0), of the record (1) or from two lists (2);
 * level: one alpha for all vertices; wide: four bytes behind each position may be read. */
static inline __attribute__((always_inline)) void stream_vertices(const stream_mesh *m, size_t from, size_t to,
    const size_t ahead, const unsigned mode, const int level, const int wide)
{
    uint8_t *restrict out = m->out + 32u * from;
    const uint8_t *restrict record = m->record + 20u * from, *restrict list = m->list + 2u * from, *restrict light = m->light + 4u * from;
    const uint8_t *restrict xyz = m->xyz, *restrict a0 = m->a0, *restrict a1 = m->a1, *restrict c0 = m->c0 + 4u * from, *restrict c1 = m->c1 + 4u * from;
    const uint64_t flat = (0x00404040u | (uint32_t)a0[0] << 24) | (uint64_t)(0x00404040u | (uint32_t)a1[0] << 24) << 32;
    for (size_t left = to - from; left; --left) {
        uint16_t index, later;
        uint32_t normal, colour[2] = {0x00404040u, 0x00404040u};
        uint64_t uv, both = flat;
        stream_w4 half;
        memcpy(&index, list, 2);
        if (ahead) { memcpy(&later, list + 2u * ahead, 2); __builtin_prefetch(xyz + 12u * later); }
        list += 2;
        if (wide) memcpy(&half, xyz + 12u * index, 16);
        else { half = (stream_w4){0}; memcpy(&half, xyz + 12u * index, 12); }
        memcpy(&normal, light, 4); light += 4;
        half[3] = normal;
        memcpy(&uv, record, 8);
        if (mode == 1) memcpy(colour, record + 12, 8);
        else if (mode == 2) { memcpy(&colour[0], c0, 4); c0 += 4; memcpy(&colour[1], c1, 4); c1 += 4; }
        record += 20;
        if (mode || !level) {
            const uint32_t at = level ? 0 : index;
            colour[0] = (colour[0] & 0x00FFFFFFu) | (uint32_t)a0[at] << 24;
            colour[1] = (colour[1] & 0x00FFFFFFu) | (uint32_t)a1[at] << 24;
            both = colour[0] | (uint64_t)colour[1] << 32;
        }
        memcpy(out, &half, 16); memcpy(out + 16, &uv, 8); memcpy(out + 24, &both, 8);
        out += 32;
    }
}
/* Each kind is a function of its own: together they have more values than registers. n counts the vertices. */
#define STREAM_KIND(name, mode, level) \
static __attribute__((noinline)) void name(const stream_mesh *m, size_t n) \
{ \
    const size_t middle = n > 16u ? n - 16u : 0; \
    stream_vertices(m, 0, middle, 16u, mode, level, 1); \
    stream_vertices(m, middle, n, 0, mode, level, 1); \
}
STREAM_KIND(stream_grey, 0, 0)
STREAM_KIND(stream_grey_level, 0, 1)
STREAM_KIND(stream_record, 1, 0)
STREAM_KIND(stream_record_level, 1, 1)
STREAM_KIND(stream_lists, 2, 0)
STREAM_KIND(stream_lists_level, 2, 1)
#undef STREAM_KIND
static __attribute__((noinline)) void stream_narrow(const stream_mesh *m, size_t n, unsigned mode, int level)
{
    stream_vertices(m, 0, n, 0, mode, level, 0);
}

/* The file stream-vertices-original with 1: the loop that takes a vertex field by field. */
static int stream_by_field(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    return void_native_mode_get(&cache, "stream-vertices-original", "[stream-vertices] original=%d (cached for this process)");
}

/* No callback or yield lies within this region. A final literal iteration
 * reconstructs every live register and flag; only the prefix is batched. */
static int stream_prefix(uint32_t *destination, uint32_t *source, uint32_t *counter,
        uint32_t frame, uint32_t index_vector, uint32_t live_head, unsigned mode)
{
    const uint32_t dst = *destination, src = *source;
    if (*counter || frame > 0xFFFFFF80u || !stream_fits(index_vector, 8)) return 0;
    const uint32_t end = stream_load32(frame + 0x34u);
    if (end <= src || (end - src) % 20u) return 0;
    const uint32_t n = (end - src) / 20u;
    if (n < 8 || n > (1u << 24) || !stream_fits(dst, 32ull * n)) return 0;
    if (recomp_yield_hook && (uint64_t)g_backedges + n >= RECOMP_YIELD_EVERY) return 0;
    if (stream_load32(frame + 0x10u) != live_head || !stream_fits(live_head, 4)) return 0;
    const uint32_t indices = stream_load32(index_vector), positions = stream_load32(live_head);
    const uint32_t light_vector = stream_load32(frame + 0x38u);
    const uint32_t mask = stream_load32(frame + 0x14u);
    const uint32_t alpha0 = stream_load32(frame + 0x20u), alpha1 = stream_load32(frame + 0x1Cu);
    if (!stream_fits(light_vector, 4)) return 0;
    const uint32_t light = stream_load32(light_vector);
    uint32_t colour0_vector = 0, colour1_vector = 0, colour0 = 0, colour1 = 0;
    if (mode == 2) {
        colour0_vector = stream_load32(frame + 0x28u);
        colour1_vector = stream_load32(frame + 0x24u);
        if (!stream_fits(colour0_vector, 4) || !stream_fits(colour1_vector, 4)) return 0;
        colour0 = stream_load32(colour0_vector); colour1 = stream_load32(colour1_vector);
    }
    if (!stream_fits(indices, 2ull * n)) return 0;
    /* The highest index bounds the positions and, with the mask, both alpha
     * tables: index & mask <= min(index, mask). The light callee publishes
     * mask ~0 (a byte per vertex) or mask 0, then also with both pointers at
     * the record's own constant byte, frame + 0x18. */
    const uint8_t *list = GPTR(indices);
    uint16_t top = 0;
    for (uint32_t i = 0; i < n; ++i) {
        uint16_t index; memcpy(&index, list + 2u * i, 2);
        if (index > top) top = index;
    }
    const uint64_t alphas = (uint64_t)(top < mask ? top : mask) + 1;
    const uint64_t reads[][2] = {
        {index_vector, 8}, {indices, 2ull * n}, {live_head, 4}, {positions, 12ull * (top + 1u)},
        {light_vector, 4}, {light, 4ull * n}, {src, 20ull * n},
        {alpha0, alphas}, {alpha1, alphas},
        {colour0_vector, mode == 2 ? 4u : 0u}, {colour1_vector, mode == 2 ? 4u : 0u},
        {colour0, mode == 2 ? 4ull * n : 0u}, {colour1, mode == 2 ? 4ull * n : 0u}
    };
    /* The output stays off the whole frame; in the frame the loop itself only
     * rewrites the cursor at + 0x44. */
    if (!stream_apart(dst, 32ull * n, frame, 0x80u)) return 0;
    for (unsigned r = 0; r < sizeof reads / sizeof reads[0]; ++r) {
        if (!reads[r][1]) continue;
        if (!stream_fits(reads[r][0], reads[r][1]) ||
            !stream_apart(dst, 32ull * n, reads[r][0], reads[r][1]) ||
            !stream_apart(frame + 0x44u, 4, reads[r][0], reads[r][1])) return 0;
    }
    const uint32_t prefix = n - 1;
    uint8_t *out = GPTR(dst);
    const uint8_t *input = GPTR(src), *xyz = GPTR(positions), *normal = GPTR(light);
    const uint8_t *a0 = GPTR(alpha0), *a1 = GPTR(alpha1);
    /* The positions were written a frame's culling ago and are read in the order of the vertices' indices:
     * the only stream here that no hardware prefetcher follows. The list is asked for its later entries. */
    const uint32_t ahead = stream_ahead();
    /* The light callee's mask lets the index through (~0) or makes it 0. */
    const int whole = mask == UINT32_MAX || top <= (mask & (mask ^ (mask + 1u)));
    if ((whole || !mask) && ahead == 16u && !stream_by_field()) {
        const uint64_t end = positions + 12ull * (top + 1u);
        const int wide = (end - 1u) >> 12 == (end + 3u) >> 12 && stream_fits(end, 4);
        const stream_mesh mesh = {out, input, GPTR(indices), xyz, normal, a0, a1, GPTR(colour0), GPTR(colour1)};
        static void (*const kinds[3][2])(const stream_mesh *, size_t) = {
            {stream_grey_level, stream_grey}, {stream_record_level, stream_record}, {stream_lists_level, stream_lists}};
        if (wide) kinds[mode][mask != 0](&mesh, prefix);
        else stream_narrow(&mesh, prefix, mode, !mask);
    } else for (uint32_t i = 0; i < prefix; ++i) {
        if (i + ahead < prefix) __builtin_prefetch(xyz + 12u * stream_load16(indices + 2u * (i + ahead)));
        const uint32_t index = stream_load16(indices + 2u * i), selected = index & mask;
        memcpy(out, xyz + 12u * index, 12);
        memcpy(out + 12, normal + 4u * i, 4);
        memcpy(out + 16, input, 8);
        uint32_t c0 = 0x00404040u, c1 = 0x00404040u;
        if (mode == 1) {
            memcpy(&c0, input + 12, 4); memcpy(&c1, input + 16, 4);
        } else if (mode == 2) {
            c0 = stream_load32(colour0 + 4u * i); c1 = stream_load32(colour1 + 4u * i);
        }
        c0 = (c0 & 0x00FFFFFFu) | ((uint32_t)a0[selected] << 24);
        c1 = (c1 & 0x00FFFFFFu) | ((uint32_t)a1[selected] << 24);
        memcpy(out + 24, &c0, 4); memcpy(out + 28, &c1, 4);
        out += 32; input += 20;
    }
    *destination += 32u * prefix; *source += 20u * prefix;
    *counter = (mode == 2 ? 4u : 2u) * prefix;
    stream_store32(frame + 0x44u, (mode == 1 ? 4u : 2u) * prefix);
    /* Mode 0's stack cursor follows the normal stream rather than indices. */
    if (mode == 0) stream_store32(frame + 0x44u, 4u * prefix);
    g_backedges += prefix;
    return 1;
}

void void_vertex_stream(void) {
    uint32_t _cf = 0;
    int _df = 1;
    uint32_t _flag_k = FK_NONE;
    uint32_t _flag_a = 0, _flag_b = 0;
    uint32_t _itail_tgt = 0;
    RECOMP_REGS_LOCALS
    RECOMP_ENTER(STREAM_ENTRY);

    _flag_a = (uint32_t)(esp); _flag_b = (uint32_t)(0x1Cu);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    esp = esp - 0x1Cu; /* 0x00CF9BE0: sub esp, 0x1c */
    _flag_k = FK_CMP;
    PUSH32(esp, ebx); /* 0x00CF9BE3: push ebx */
    PUSH32(esp, ebp); /* 0x00CF9BE4: push ebp */
    ebp = MEM32(esp + 0x2C); /* 0x00CF9BE5: mov ebp, dword ptr [esp + 0x2c] */
    eax = MEM32(ebp); /* 0x00CF9BE9: mov eax, dword ptr [ebp] */
    /* cmp eax, MEM32(ebp + 0x4) */ /* 0x00CF9BEC: cmp eax, dword ptr [ebp + 4] */
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(MEM32(ebp + 0x4));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    ebx = edx; /* 0x00CF9BEF: mov ebx, edx */
    PUSH32(esp, esi); /* 0x00CF9BF1: push esi */
    MEM32(esp + 0xC) = ebx; /* 0x00CF9BF2: mov dword ptr [esp + 0xc], ebx */
    esi = ecx; /* 0x00CF9BF6: mov esi, ecx */
    if (CMP_EQ(_flag_a, _flag_b)) goto L_00CF9EA3; /* 0x00CF9BF8: je 0xcf9ea3 */
    ecx = MEM32(esp + 0x48); /* 0x00CF9BFE: mov ecx, dword ptr [esp + 0x48] */
    edx = MEM32(esp + 0x44); /* 0x00CF9C02: mov edx, dword ptr [esp + 0x44] */
    PUSH32(esp, edi); /* 0x00CF9C06: push edi */
    edi = MEM32(esp + 0x30); /* 0x00CF9C07: mov edi, dword ptr [esp + 0x30] */
    PUSH32(esp, ecx); /* 0x00CF9C0B: push ecx */
    ecx = MEM32(esp + 0x44); /* 0x00CF9C0C: mov ecx, dword ptr [esp + 0x44] */
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    eax = 0; /* 0x00CF9C10: xor eax, eax */
    _cf = 0;
    _flag_k = FK_TEST;
    PUSH32(esp, edx); /* 0x00CF9C12: push edx */
    edx = MEM32(esp + 0x44); /* 0x00CF9C13: mov edx, dword ptr [esp + 0x44] */
    MEM32(esp + 0x24) = eax; /* 0x00CF9C17: mov dword ptr [esp + 0x24], eax */
    MEM32(esp + 0x28) = eax; /* 0x00CF9C1B: mov dword ptr [esp + 0x28], eax */
    MEM32(esp + 0x2C) = eax; /* 0x00CF9C1F: mov dword ptr [esp + 0x2c], eax */
    MEM32(esp + 0x30) = eax; /* 0x00CF9C23: mov dword ptr [esp + 0x30], eax */
    eax = MEM32(esp + 0x4C); /* 0x00CF9C27: mov eax, dword ptr [esp + 0x4c] */
    PUSH32(esp, eax); /* 0x00CF9C2B: push eax */
    eax = MEM32(esp + 0x44); /* 0x00CF9C2C: mov eax, dword ptr [esp + 0x44] */
    PUSH32(esp, ecx); /* 0x00CF9C30: push ecx */
    PUSH32(esp, edx); /* 0x00CF9C31: push edx */
    PUSH32(esp, eax); /* 0x00CF9C32: push eax */
    PUSH32(esp, ebp); /* 0x00CF9C33: push ebp */
    PUSH32(esp, edi); /* 0x00CF9C34: push edi */
    PUSH32(esp, ebx); /* 0x00CF9C35: push ebx */
    ecx = esp + 0x38; /* 0x00CF9C36: lea ecx, [esp + 0x38] */
    RECOMP_CALL_P(STREAM_LIGHT, 0x17u, 0x17u, 0, (STREAM_ENTRY + 0x5Au)); /* 0x00CF9C3A: call 0xcfa830 */
    RECOMP_FLAGS_IN();
    eax = MEM32(esp + 0x44); /* 0x00CF9C3F: mov eax, dword ptr [esp + 0x44] */
    /* cmp MEM8(eax + 0x2), 0 */ /* 0x00CF9C43: cmp byte ptr [eax + 2], 0 */
    _flag_a = (uint32_t)(MEM8(eax + 0x2)) << 24; _flag_b = (uint32_t)(0) << 24;
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_NARROW(FK_CMP, 24);
    if (CMP_EQ(_flag_a, _flag_b)) goto L_00CF9DD2; /* 0x00CF9C47: je 0xcf9dd2 */
    /* cmp MEM8(eax + 0x3), 0 */ /* 0x00CF9C4D: cmp byte ptr [eax + 3], 0 */
    _flag_a = (uint32_t)(MEM8(eax + 0x3)) << 24; _flag_b = (uint32_t)(0) << 24;
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_NARROW(FK_CMP, 24);
    eax = MEM32(ebp + 0x4); /* 0x00CF9C51: mov eax, dword ptr [ebp + 4] */
    if (CMP_EQ(_flag_a, _flag_b)) goto L_00CF9D13; /* 0x00CF9C54: je 0xcf9d13 */
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(MEM32(ebp));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    eax = eax - MEM32(ebp); /* 0x00CF9C5A: sub eax, dword ptr [ebp] */
    _flag_k = FK_CMP;
    if (1u) _cf = (((eax) >> 0) & 1u); /* 0x00CF9C5D: sar eax, 1 */
    if (1u) { _flag_a = recomp_flags_pack(((uint32_t)((int32_t)eax >> 1u)), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    eax = (uint32_t)((int32_t)eax >> 1u);
    ecx = eax + eax * 4; /* 0x00CF9C5F: lea ecx, [eax + eax*4] */
    eax = edi + ecx * 4; /* 0x00CF9C62: lea eax, [edi + ecx*4] */
    /* cmp edi, eax */ /* 0x00CF9C65: cmp edi, eax */
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(eax);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    MEM32(esp + 0x34) = eax; /* 0x00CF9C67: mov dword ptr [esp + 0x34], eax */
    if (CMP_AE(_flag_a, _flag_b)) goto L_00CF9EA2; /* 0x00CF9C6B: jae 0xcf9ea2 */
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    ecx = 0; /* 0x00CF9C71: xor ecx, ecx */
    _cf = 0;
    _flag_k = FK_TEST;
    MEM32(esp + 0x44) = ecx; /* 0x00CF9C73: mov dword ptr [esp + 0x44], ecx */
    (void)stream_prefix(&esi, &edi, &ecx, esp, ebp, ebx, 0);
    goto L_00CF9C80; /* 0x00CF9C77: jmp 0xcf9c80 */
L_00CF9C79:
    ebx = MEM32(esp + 0x10); /* 0x00CF9C79: mov ebx, dword ptr [esp + 0x10] */
    ecx = ecx; /* 0x00CF9C7D: lea ecx, [ecx] */
L_00CF9C80:
    edx = MEM32(ebp); /* 0x00CF9C80: mov edx, dword ptr [ebp] */
    eax = (uint32_t)MEM16(edx + ecx); /* 0x00CF9C83: movzx eax, word ptr [edx + ecx] */
    edx = MEM32(ebx); /* 0x00CF9C87: mov edx, dword ptr [ebx] */
    eax = eax + eax * 2; /* 0x00CF9C89: lea eax, [eax + eax*2] */
    ebx = MEM32(edx + eax * 4); /* 0x00CF9C8C: mov ebx, dword ptr [edx + eax*4] */
    eax = edx + eax * 4; /* 0x00CF9C8F: lea eax, [edx + eax*4] */
    edx = esi; /* 0x00CF9C92: mov edx, esi */
    MEM32(edx) = ebx; /* 0x00CF9C94: mov dword ptr [edx], ebx */
    ebx = MEM32(eax + 0x4); /* 0x00CF9C96: mov ebx, dword ptr [eax + 4] */
    MEM32(edx + 0x4) = ebx; /* 0x00CF9C99: mov dword ptr [edx + 4], ebx */
    eax = MEM32(eax + 0x8); /* 0x00CF9C9C: mov eax, dword ptr [eax + 8] */
    MEM32(edx + 0x8) = eax; /* 0x00CF9C9F: mov dword ptr [edx + 8], eax */
    edx = MEM32(esp + 0x38); /* 0x00CF9CA2: mov edx, dword ptr [esp + 0x38] */
    eax = MEM32(edx); /* 0x00CF9CA6: mov eax, dword ptr [edx] */
    edx = MEM32(esp + 0x44); /* 0x00CF9CA8: mov edx, dword ptr [esp + 0x44] */
    eax = MEM32(edx + eax); /* 0x00CF9CAC: mov eax, dword ptr [edx + eax] */
    ebx = MEM32(esp + 0x20); /* 0x00CF9CAF: mov ebx, dword ptr [esp + 0x20] */
    MEM32(esi + 0xC) = eax; /* 0x00CF9CB3: mov dword ptr [esi + 0xc], eax */
    eax = MEM32(edi); /* 0x00CF9CB6: mov eax, dword ptr [edi] */
    MEM32(esi + 0x10) = eax; /* 0x00CF9CB8: mov dword ptr [esi + 0x10], eax */
    eax = MEM32(edi + 0x4); /* 0x00CF9CBB: mov eax, dword ptr [edi + 4] */
    MEM32(esi + 0x14) = eax; /* 0x00CF9CBE: mov dword ptr [esi + 0x14], eax */
    eax = MEM32(ebp); /* 0x00CF9CC1: mov eax, dword ptr [ebp] */
    eax = (uint32_t)MEM16(eax + ecx); /* 0x00CF9CC4: movzx eax, word ptr [eax + ecx] */
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(MEM32(esp + 0x14));
    eax = eax & MEM32(esp + 0x14); /* 0x00CF9CC8: and eax, dword ptr [esp + 0x14] */
    _cf = 0;
    _flag_k = FK_TEST;
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(0x14u);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    edi = edi + 0x14u; /* 0x00CF9CCC: add edi, 0x14 */
    _flag_k = FK_ADD;
    ebx = (uint32_t)MEM8(ebx + eax); /* 0x00CF9CCF: movzx ebx, byte ptr [ebx + eax] */
    if (24u) _cf = (((ebx) >> 8) & 1u); /* 0x00CF9CD3: shl ebx, 0x18 */
    if (24u) { _flag_a = recomp_flags_pack((ebx << 24u), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    ebx = ebx << 24u; /* 0x00CF9CD3: shl ebx, 0x18 */
    _flag_a = (uint32_t)((ebx | 0x00404040u)); _flag_b = (uint32_t)((ebx | 0x00404040u));
    ebx = ebx | 0x00404040u; /* 0x00CF9CD6: or ebx, 0x404040 */
    _cf = 0;
    _flag_k = FK_TEST;
    MEM32(esi + 0x18) = ebx; /* 0x00CF9CDC: mov dword ptr [esi + 0x18], ebx */
    ebx = MEM32(esp + 0x1C); /* 0x00CF9CDF: mov ebx, dword ptr [esp + 0x1c] */
    eax = (uint32_t)MEM8(ebx + eax); /* 0x00CF9CE3: movzx eax, byte ptr [ebx + eax] */
    if (24u) _cf = (((eax) >> 8) & 1u); /* 0x00CF9CE7: shl eax, 0x18 */
    if (24u) { _flag_a = recomp_flags_pack((eax << 24u), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    eax = eax << 24u; /* 0x00CF9CE7: shl eax, 0x18 */
    _flag_a = (uint32_t)((eax | 0x00404040u)); _flag_b = (uint32_t)((eax | 0x00404040u));
    eax = eax | 0x00404040u; /* 0x00CF9CEA: or eax, 0x404040 */
    _cf = 0;
    _flag_k = FK_TEST;
    MEM32(esi + 0x1C) = eax; /* 0x00CF9CEF: mov dword ptr [esi + 0x1c], eax */
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(4);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    edx = edx + 4; /* 0x00CF9CF2: add edx, 4 */
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(esi); _flag_b = (uint32_t)(0x20u);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    esi = esi + 0x20u; /* 0x00CF9CF5: add esi, 0x20 */
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(2);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    ecx = ecx + 2; /* 0x00CF9CF8: add ecx, 2 */
    _flag_k = FK_ADD;
    /* cmp edi, MEM32(esp + 0x34) */ /* 0x00CF9CFB: cmp edi, dword ptr [esp + 0x34] */
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(MEM32(esp + 0x34));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    MEM32(esp + 0x44) = edx; /* 0x00CF9CFF: mov dword ptr [esp + 0x44], edx */
    RECOMP_BACKEDGE();
    if (CMP_B(_flag_a, _flag_b)) goto L_00CF9C79; /* 0x00CF9D03: jb 0xcf9c79 */
    edi = POP32_VAL(esp); /* 0x00CF9D09: pop edi */
    esi = POP32_VAL(esp); /* 0x00CF9D0A: pop esi */
    ebp = POP32_VAL(esp); /* 0x00CF9D0B: pop ebp */
    ebx = POP32_VAL(esp); /* 0x00CF9D0C: pop ebx */
    _flag_a = (uint32_t)(esp); _flag_b = (uint32_t)(0x1Cu);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    esp = esp + 0x1Cu; /* 0x00CF9D0D: add esp, 0x1c */
    _flag_k = FK_ADD;
    esp += 36; { RECOMP_EXIT_P(0xFFu); return; } /* 0x00CF9D10: ret 0x20 */
L_00CF9D13:
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(MEM32(ebp));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    eax = eax - MEM32(ebp); /* 0x00CF9D13: sub eax, dword ptr [ebp] */
    _flag_k = FK_CMP;
    if (1u) _cf = (((eax) >> 0) & 1u); /* 0x00CF9D16: sar eax, 1 */
    if (1u) { _flag_a = recomp_flags_pack(((uint32_t)((int32_t)eax >> 1u)), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    eax = (uint32_t)((int32_t)eax >> 1u);
    ecx = eax + eax * 4; /* 0x00CF9D18: lea ecx, [eax + eax*4] */
    eax = edi + ecx * 4; /* 0x00CF9D1B: lea eax, [edi + ecx*4] */
    /* cmp edi, eax */ /* 0x00CF9D1E: cmp edi, eax */
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(eax);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    MEM32(esp + 0x34) = eax; /* 0x00CF9D20: mov dword ptr [esp + 0x34], eax */
    if (CMP_AE(_flag_a, _flag_b)) goto L_00CF9EA2; /* 0x00CF9D24: jae 0xcf9ea2 */
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    ecx = 0; /* 0x00CF9D2A: xor ecx, ecx */
    _cf = 0;
    _flag_k = FK_TEST;
    MEM32(esp + 0x44) = ecx; /* 0x00CF9D2C: mov dword ptr [esp + 0x44], ecx */
    (void)stream_prefix(&esi, &edi, &ecx, esp, ebp, ebx, 1);
    goto L_00CF9D36; /* 0x00CF9D30: jmp 0xcf9d36 */
L_00CF9D32:
    ebx = MEM32(esp + 0x10); /* 0x00CF9D32: mov ebx, dword ptr [esp + 0x10] */
L_00CF9D36:
    edx = MEM32(ebp); /* 0x00CF9D36: mov edx, dword ptr [ebp] */
    eax = (uint32_t)MEM16(edx + ecx); /* 0x00CF9D39: movzx eax, word ptr [edx + ecx] */
    edx = MEM32(ebx); /* 0x00CF9D3D: mov edx, dword ptr [ebx] */
    eax = eax + eax * 2; /* 0x00CF9D3F: lea eax, [eax + eax*2] */
    ebx = MEM32(edx + eax * 4); /* 0x00CF9D42: mov ebx, dword ptr [edx + eax*4] */
    eax = edx + eax * 4; /* 0x00CF9D45: lea eax, [edx + eax*4] */
    edx = esi; /* 0x00CF9D48: mov edx, esi */
    MEM32(edx) = ebx; /* 0x00CF9D4A: mov dword ptr [edx], ebx */
    ebx = MEM32(eax + 0x4); /* 0x00CF9D4C: mov ebx, dword ptr [eax + 4] */
    MEM32(edx + 0x4) = ebx; /* 0x00CF9D4F: mov dword ptr [edx + 4], ebx */
    eax = MEM32(eax + 0x8); /* 0x00CF9D52: mov eax, dword ptr [eax + 8] */
    MEM32(edx + 0x8) = eax; /* 0x00CF9D55: mov dword ptr [edx + 8], eax */
    edx = MEM32(esp + 0x38); /* 0x00CF9D58: mov edx, dword ptr [esp + 0x38] */
    eax = MEM32(edx); /* 0x00CF9D5C: mov eax, dword ptr [edx] */
    edx = MEM32(esp + 0x44); /* 0x00CF9D5E: mov edx, dword ptr [esp + 0x44] */
    eax = MEM32(edx + eax); /* 0x00CF9D62: mov eax, dword ptr [edx + eax] */
    MEM32(esi + 0xC) = eax; /* 0x00CF9D65: mov dword ptr [esi + 0xc], eax */
    edx = MEM32(edi); /* 0x00CF9D68: mov edx, dword ptr [edi] */
    MEM32(esi + 0x10) = edx; /* 0x00CF9D6A: mov dword ptr [esi + 0x10], edx */
    eax = MEM32(edi + 0x4); /* 0x00CF9D6D: mov eax, dword ptr [edi + 4] */
    MEM32(esi + 0x14) = eax; /* 0x00CF9D70: mov dword ptr [esi + 0x14], eax */
    edx = MEM32(ebp); /* 0x00CF9D73: mov edx, dword ptr [ebp] */
    eax = (uint32_t)MEM16(edx + ecx); /* 0x00CF9D76: movzx eax, word ptr [edx + ecx] */
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(MEM32(esp + 0x14));
    eax = eax & MEM32(esp + 0x14); /* 0x00CF9D7A: and eax, dword ptr [esp + 0x14] */
    _cf = 0;
    _flag_k = FK_TEST;
    edx = MEM32(esp + 0x20); /* 0x00CF9D7E: mov edx, dword ptr [esp + 0x20] */
    edx = (uint32_t)MEM8(eax + edx); /* 0x00CF9D82: movzx edx, byte ptr [eax + edx] */
    ebx = MEM32(edi + 0xC); /* 0x00CF9D86: mov ebx, dword ptr [edi + 0xc] */
    _flag_a = (uint32_t)(MEM32(esp + 0x44)); _flag_b = (uint32_t)(4);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    MEM32(esp + 0x44) = MEM32(esp + 0x44) + 4; /* 0x00CF9D89: add dword ptr [esp + 0x44], 4 */
    _flag_k = FK_ADD;
    if (24u) _cf = (((edx) >> 8) & 1u); /* 0x00CF9D8E: shl edx, 0x18 */
    if (24u) { _flag_a = recomp_flags_pack((edx << 24u), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    edx = edx << 24u; /* 0x00CF9D8E: shl edx, 0x18 */
    _flag_a = (uint32_t)(ebx); _flag_b = (uint32_t)(0x00FFFFFFu);
    ebx = ebx & 0x00FFFFFFu; /* 0x00CF9D91: and ebx, 0xffffff */
    _cf = 0;
    _flag_k = FK_TEST;
    _flag_a = (uint32_t)((edx | ebx)); _flag_b = (uint32_t)((edx | ebx));
    edx = edx | ebx; /* 0x00CF9D97: or edx, ebx */
    _cf = 0;
    _flag_k = FK_TEST;
    MEM32(esi + 0x18) = edx; /* 0x00CF9D99: mov dword ptr [esi + 0x18], edx */
    edx = MEM32(esp + 0x1C); /* 0x00CF9D9C: mov edx, dword ptr [esp + 0x1c] */
    eax = (uint32_t)MEM8(eax + edx); /* 0x00CF9DA0: movzx eax, byte ptr [eax + edx] */
    edx = MEM32(edi + 0x10); /* 0x00CF9DA4: mov edx, dword ptr [edi + 0x10] */
    if (24u) _cf = (((eax) >> 8) & 1u); /* 0x00CF9DA7: shl eax, 0x18 */
    if (24u) { _flag_a = recomp_flags_pack((eax << 24u), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    eax = eax << 24u; /* 0x00CF9DA7: shl eax, 0x18 */
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(0x00FFFFFFu);
    edx = edx & 0x00FFFFFFu; /* 0x00CF9DAA: and edx, 0xffffff */
    _cf = 0;
    _flag_k = FK_TEST;
    _flag_a = (uint32_t)((eax | edx)); _flag_b = (uint32_t)((eax | edx));
    eax = eax | edx; /* 0x00CF9DB0: or eax, edx */
    _cf = 0;
    _flag_k = FK_TEST;
    MEM32(esi + 0x1C) = eax; /* 0x00CF9DB2: mov dword ptr [esi + 0x1c], eax */
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(0x14u);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    edi = edi + 0x14u; /* 0x00CF9DB5: add edi, 0x14 */
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(esi); _flag_b = (uint32_t)(0x20u);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    esi = esi + 0x20u; /* 0x00CF9DB8: add esi, 0x20 */
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(2);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    ecx = ecx + 2; /* 0x00CF9DBB: add ecx, 2 */
    _flag_k = FK_ADD;
    /* cmp edi, MEM32(esp + 0x34) */ /* 0x00CF9DBE: cmp edi, dword ptr [esp + 0x34] */
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(MEM32(esp + 0x34));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    RECOMP_BACKEDGE();
    if (CMP_B(_flag_a, _flag_b)) goto L_00CF9D32; /* 0x00CF9DC2: jb 0xcf9d32 */
    edi = POP32_VAL(esp); /* 0x00CF9DC8: pop edi */
    esi = POP32_VAL(esp); /* 0x00CF9DC9: pop esi */
    ebp = POP32_VAL(esp); /* 0x00CF9DCA: pop ebp */
    ebx = POP32_VAL(esp); /* 0x00CF9DCB: pop ebx */
    _flag_a = (uint32_t)(esp); _flag_b = (uint32_t)(0x1Cu);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    esp = esp + 0x1Cu; /* 0x00CF9DCC: add esp, 0x1c */
    _flag_k = FK_ADD;
    esp += 36; { RECOMP_EXIT_P(0xFFu); return; } /* 0x00CF9DCF: ret 0x20 */
L_00CF9DD2:
    eax = MEM32(ebp + 0x4); /* 0x00CF9DD2: mov eax, dword ptr [ebp + 4] */
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(MEM32(ebp));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    eax = eax - MEM32(ebp); /* 0x00CF9DD5: sub eax, dword ptr [ebp] */
    _flag_k = FK_CMP;
    if (1u) _cf = (((eax) >> 0) & 1u); /* 0x00CF9DD8: sar eax, 1 */
    if (1u) { _flag_a = recomp_flags_pack(((uint32_t)((int32_t)eax >> 1u)), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    eax = (uint32_t)((int32_t)eax >> 1u);
    eax = eax + eax * 4; /* 0x00CF9DDA: lea eax, [eax + eax*4] */
    eax = edi + eax * 4; /* 0x00CF9DDD: lea eax, [edi + eax*4] */
    /* cmp edi, eax */ /* 0x00CF9DE0: cmp edi, eax */
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(eax);
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    MEM32(esp + 0x34) = eax; /* 0x00CF9DE2: mov dword ptr [esp + 0x34], eax */
    if (CMP_AE(_flag_a, _flag_b)) goto L_00CF9EA2; /* 0x00CF9DE6: jae 0xcf9ea2 */
    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);
    ecx = 0; /* 0x00CF9DEC: xor ecx, ecx */
    _cf = 0;
    _flag_k = FK_TEST;
    MEM32(esp + 0x44) = ecx; /* 0x00CF9DEE: mov dword ptr [esp + 0x44], ecx */
    (void)stream_prefix(&esi, &edi, &ecx, esp, ebp, ebx, 2);
    goto L_00CF9E00; /* 0x00CF9DF2: jmp 0xcf9e00 */
L_00CF9DF4:
    ebx = MEM32(esp + 0x10); /* 0x00CF9DF4: mov ebx, dword ptr [esp + 0x10] */
    goto L_00CF9E00; /* 0x00CF9DF8: jmp 0xcf9e00 */
L_00CF9E00:
    edx = MEM32(ebp); /* 0x00CF9E00: mov edx, dword ptr [ebp] */
    eax = MEM32(esp + 0x44); /* 0x00CF9E03: mov eax, dword ptr [esp + 0x44] */
    eax = (uint32_t)MEM16(edx + eax); /* 0x00CF9E07: movzx eax, word ptr [edx + eax] */
    edx = eax + eax * 2; /* 0x00CF9E0B: lea edx, [eax + eax*2] */
    eax = MEM32(ebx); /* 0x00CF9E0E: mov eax, dword ptr [ebx] */
    ebx = MEM32(eax + edx * 4); /* 0x00CF9E10: mov ebx, dword ptr [eax + edx*4] */
    eax = eax + edx * 4; /* 0x00CF9E13: lea eax, [eax + edx*4] */
    edx = esi; /* 0x00CF9E16: mov edx, esi */
    MEM32(edx) = ebx; /* 0x00CF9E18: mov dword ptr [edx], ebx */
    ebx = MEM32(eax + 0x4); /* 0x00CF9E1A: mov ebx, dword ptr [eax + 4] */
    MEM32(edx + 0x4) = ebx; /* 0x00CF9E1D: mov dword ptr [edx + 4], ebx */
    eax = MEM32(eax + 0x8); /* 0x00CF9E20: mov eax, dword ptr [eax + 8] */
    MEM32(edx + 0x8) = eax; /* 0x00CF9E23: mov dword ptr [edx + 8], eax */
    edx = MEM32(esp + 0x38); /* 0x00CF9E26: mov edx, dword ptr [esp + 0x38] */
    eax = MEM32(edx); /* 0x00CF9E2A: mov eax, dword ptr [edx] */
    edx = MEM32(ecx + eax); /* 0x00CF9E2C: mov edx, dword ptr [ecx + eax] */
    ebx = MEM32(esp + 0x28); /* 0x00CF9E2F: mov ebx, dword ptr [esp + 0x28] */
    MEM32(esi + 0xC) = edx; /* 0x00CF9E33: mov dword ptr [esi + 0xc], edx */
    eax = MEM32(edi); /* 0x00CF9E36: mov eax, dword ptr [edi] */
    MEM32(esi + 0x10) = eax; /* 0x00CF9E38: mov dword ptr [esi + 0x10], eax */
    edx = MEM32(edi + 0x4); /* 0x00CF9E3B: mov edx, dword ptr [edi + 4] */
    MEM32(esi + 0x14) = edx; /* 0x00CF9E3E: mov dword ptr [esi + 0x14], edx */
    eax = MEM32(ebp); /* 0x00CF9E41: mov eax, dword ptr [ebp] */
    edx = MEM32(esp + 0x44); /* 0x00CF9E44: mov edx, dword ptr [esp + 0x44] */
    eax = (uint32_t)MEM16(eax + edx); /* 0x00CF9E48: movzx eax, word ptr [eax + edx] */
    _flag_a = (uint32_t)(eax); _flag_b = (uint32_t)(MEM32(esp + 0x14));
    eax = eax & MEM32(esp + 0x14); /* 0x00CF9E4C: and eax, dword ptr [esp + 0x14] */
    _cf = 0;
    _flag_k = FK_TEST;
    ebx = MEM32(ebx); /* 0x00CF9E50: mov ebx, dword ptr [ebx] */
    edx = MEM32(esp + 0x20); /* 0x00CF9E52: mov edx, dword ptr [esp + 0x20] */
    edx = (uint32_t)MEM8(eax + edx); /* 0x00CF9E56: movzx edx, byte ptr [eax + edx] */
    ebx = MEM32(ecx + ebx); /* 0x00CF9E5A: mov ebx, dword ptr [ecx + ebx] */
    _flag_a = (uint32_t)(MEM32(esp + 0x44)); _flag_b = (uint32_t)(2);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    MEM32(esp + 0x44) = MEM32(esp + 0x44) + 2; /* 0x00CF9E5D: add dword ptr [esp + 0x44], 2 */
    _flag_k = FK_ADD;
    if (24u) _cf = (((edx) >> 8) & 1u); /* 0x00CF9E62: shl edx, 0x18 */
    if (24u) { _flag_a = recomp_flags_pack((edx << 24u), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    edx = edx << 24u; /* 0x00CF9E62: shl edx, 0x18 */
    _flag_a = (uint32_t)(ebx); _flag_b = (uint32_t)(0x00FFFFFFu);
    ebx = ebx & 0x00FFFFFFu; /* 0x00CF9E65: and ebx, 0xffffff */
    _cf = 0;
    _flag_k = FK_TEST;
    _flag_a = (uint32_t)((edx | ebx)); _flag_b = (uint32_t)((edx | ebx));
    edx = edx | ebx; /* 0x00CF9E6B: or edx, ebx */
    _cf = 0;
    _flag_k = FK_TEST;
    MEM32(esi + 0x18) = edx; /* 0x00CF9E6D: mov dword ptr [esi + 0x18], edx */
    edx = MEM32(esp + 0x1C); /* 0x00CF9E70: mov edx, dword ptr [esp + 0x1c] */
    eax = (uint32_t)MEM8(eax + edx); /* 0x00CF9E74: movzx eax, byte ptr [eax + edx] */
    edx = MEM32(esp + 0x24); /* 0x00CF9E78: mov edx, dword ptr [esp + 0x24] */
    edx = MEM32(edx); /* 0x00CF9E7C: mov edx, dword ptr [edx] */
    edx = MEM32(ecx + edx); /* 0x00CF9E7E: mov edx, dword ptr [ecx + edx] */
    if (24u) _cf = (((eax) >> 8) & 1u); /* 0x00CF9E81: shl eax, 0x18 */
    if (24u) { _flag_a = recomp_flags_pack((eax << 24u), _cf, 0, 0); _flag_b = 0; _flag_k = FK_EFLAGS; }
    eax = eax << 24u; /* 0x00CF9E81: shl eax, 0x18 */
    _flag_a = (uint32_t)(edx); _flag_b = (uint32_t)(0x00FFFFFFu);
    edx = edx & 0x00FFFFFFu; /* 0x00CF9E84: and edx, 0xffffff */
    _cf = 0;
    _flag_k = FK_TEST;
    _flag_a = (uint32_t)((eax | edx)); _flag_b = (uint32_t)((eax | edx));
    eax = eax | edx; /* 0x00CF9E8A: or eax, edx */
    _cf = 0;
    _flag_k = FK_TEST;
    MEM32(esi + 0x1C) = eax; /* 0x00CF9E8C: mov dword ptr [esi + 0x1c], eax */
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(0x14u);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    edi = edi + 0x14u; /* 0x00CF9E8F: add edi, 0x14 */
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(esi); _flag_b = (uint32_t)(0x20u);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    esi = esi + 0x20u; /* 0x00CF9E92: add esi, 0x20 */
    _flag_k = FK_ADD;
    _flag_a = (uint32_t)(ecx); _flag_b = (uint32_t)(4);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    ecx = ecx + 4; /* 0x00CF9E95: add ecx, 4 */
    _flag_k = FK_ADD;
    /* cmp edi, MEM32(esp + 0x34) */ /* 0x00CF9E98: cmp edi, dword ptr [esp + 0x34] */
    _flag_a = (uint32_t)(edi); _flag_b = (uint32_t)(MEM32(esp + 0x34));
    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);
    _flag_k = FK_CMP;
    RECOMP_BACKEDGE();
    if (CMP_B(_flag_a, _flag_b)) goto L_00CF9DF4; /* 0x00CF9E9C: jb 0xcf9df4 */
L_00CF9EA2:
    edi = POP32_VAL(esp); /* 0x00CF9EA2: pop edi */
L_00CF9EA3:
    esi = POP32_VAL(esp); /* 0x00CF9EA3: pop esi */
    ebp = POP32_VAL(esp); /* 0x00CF9EA4: pop ebp */
    ebx = POP32_VAL(esp); /* 0x00CF9EA5: pop ebx */
    _flag_a = (uint32_t)(esp); _flag_b = (uint32_t)(0x1Cu);
    _cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a);
    esp = esp + 0x1Cu; /* 0x00CF9EA6: add esp, 0x1c */
    _flag_k = FK_ADD;
    esp += 36; { RECOMP_EXIT_P(0xFFu); return; } /* 0x00CF9EA9: ret 0x20 */
    RECOMP_EXIT_P(0xFFu);
}


/* <data>/hot2-stream-original = 1 runs the lifted body (A/B and rollback). */
void void_vertex_stream_dispatch(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    if (void_native_mode_get(&cache, "hot2-stream-original", "[hot2-stream] original=%d (cached for this process)")) STREAM_ORIGINAL();
    else void_vertex_stream();
}
