/* Native vertex relight kernel of the NGScene software lighting (all editions).
 *
 * sub_00CF8C20 adds one light's diffuse term to a mesh's int16x4 colour accumulators. The spell effects
 * (Fire Wall, Fireball, ...) bring dynamic lights, and each new light relights whole meshes on the game thread:
 * the lifted MMX loop was ~5.6% of the battle hitch samples (build/relay-gen39/m5). This is the same loop on
 * host integers, bit-exact with the original:
 *   in:  ecx -> float3 colour, edx -> vector<uint16> vertex-to-normal index, ebx -> vector<uint32> packed
 *        normal (bytes, 0x80 = 0), [esp+4] -> vector<int16x4> output accumulators, [esp+8] -> vector<int16x4>
 *        light vector per normal; thiscall-like `ret 8`.
 *   per vertex i: n = bytes*0x101 - bias, s = max(0, sat16((n.L01 + n.L23) >> 15)),
 *        out[i] = sat16(out[i] + sat16((s * colour + 0x1000) >> 13)) per lane.
 * The 4th words of the bias and of the colour are stack words the original never writes; they are read from
 * the same guest stack slots, so lane 3 matches too. Guest state at the exit (registers, flags, MMX registers,
 * the stack slots the original writes) is left as the original leaves it.
 * Userdata flags: `relight_off` keeps the lifted loop, `relight_check` runs both and logs differences. */
#include "host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>


void sub_00CF8C20_lifted(void);

#define GP(va) ((void *)ADDR(va))
#define RELIGHT_K_ADDR 0x00E951A0u   /* float 32767.0 (colour scale) */

/* Legacy binaries are admitted only with the proven kernel prologues and constants.
 * These addresses are edition-adapted before compilation; mismatch keeps the lifted body. */
#ifdef HOMM5_LEGACY_UI
static int relight_legacy_valid(uint32_t entry, const char *signature, size_t size)
{
    return void_vm_readable(entry, (uint32_t)size) &&
        !memcmp((const void *)ADDR(entry), signature, size);
}
#endif

static int relight_mode;   /* 0 not read, 1 native, 2 native + check, -1 off */
static uint64_t relight_calls, relight_mismatches;

static inline int16_t sat16(int32_t v)
{
    return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

/* one vertex of the MMX loop: returns the new output; p32 = the pmullw/pmulhw products */
static inline uint64_t relight_vertex(uint32_t normal, uint64_t l, uint64_t m6, const uint16_t b[4],
                                      const int32_t col[4], int32_t round0, int32_t round1, int32_t p32[4])
{
    int32_t prod[4];
    for (int k = 0; k < 4; ++k) {
        uint8_t nb = (uint8_t)(normal >> (8 * k));
        int16_t n = (int16_t)(uint16_t)((uint16_t)(nb * 0x101u) - b[k]);
        prod[k] = (int32_t)n * (int32_t)(int16_t)(uint16_t)(l >> (16 * k));
    }
    int32_t d0 = (int32_t)((uint32_t)prod[0] + (uint32_t)prod[1]);
    int32_t d1 = (int32_t)((uint32_t)prod[2] + (uint32_t)prod[3]);
    int32_t s = sat16((int32_t)((uint32_t)d0 + (uint32_t)d1) >> 15);
    if (s <= 0) s = 0;   /* pcmpgtw + pand */
    for (int k = 0; k < 4; ++k) p32[k] = s * col[k];
    int16_t q[4];
    q[0] = sat16((int32_t)((uint32_t)p32[0] + (uint32_t)round0) >> 13);
    q[1] = sat16((int32_t)((uint32_t)p32[1] + (uint32_t)round1) >> 13);
    q[2] = sat16((int32_t)((uint32_t)p32[2] + (uint32_t)round0) >> 13);
    q[3] = sat16((int32_t)((uint32_t)p32[3] + (uint32_t)round1) >> 13);
    uint64_t res = 0;
    for (int k = 0; k < 4; ++k)
        res |= (uint64_t)(uint16_t)sat16((int32_t)q[k] + (int16_t)(uint16_t)(m6 >> (16 * k))) << (16 * k);
    return res;
}

/* the MMX registers mm0/mm1/mm3 as the original's last iteration leaves them */
static inline void relight_exit_state(const int32_t p32[4], int32_t round0, int32_t round1,
                                      uint64_t *m0, uint64_t *m1, uint64_t *m3)
{
    uint64_t hi = 0, lo_hi = 0;
    for (int k = 0; k < 4; ++k) {
        hi |= (uint64_t)(uint16_t)((uint32_t)p32[k] >> 16) << (16 * k);
        lo_hi |= (uint64_t)(uint16_t)p32[k] << (16 * k);
    }
    *m0 = hi;
    *m1 = lo_hi;
    *m3 = ((uint64_t)(uint32_t)((int32_t)((uint32_t)p32[3] + (uint32_t)round1) >> 13) << 32)
        | (uint32_t)((int32_t)((uint32_t)p32[2] + (uint32_t)round0) >> 13);
}

static void relight_native(void)
{
    const uint32_t esp0 = g_esp;
    const uint32_t colour = g_ecx, index_vec = g_edx, normal_vec = g_ebx;
    const uint32_t out_vec = MEM32(esp0 + 4u), light_vec = MEM32(esp0 + 8u);
    uint32_t last_float = 0, last_fist = 0;

    /* prologue stack image: bias words, rounding constants, colour words, saved registers */
    MEM16(esp0 - 8u) = 0x8000u; MEM16(esp0 - 6u) = 0x8000u; MEM16(esp0 - 4u) = 0x8000u;
    MEM32(esp0 - 0x20u) = g_ebp;
    MEM16(esp0 - 0x18u) = 0x1000u; MEM16(esp0 - 0x14u) = 0x1000u;
    MEM32(esp0 - 0x24u) = g_esi;
    MEM16(esp0 - 0x12u) = 0; MEM16(esp0 - 0x16u) = 0;
    int16_t cw[3];
    for (unsigned c = 0; c < 3; ++c) {
        double p = fp_pc((double)*(float *)ADDR(colour + 4u * c) * (double)*(float *)ADDR(RELIGHT_K_ADDR));
        float v = fp_f32(p);
        memcpy(&last_float, &v, 4);
        last_fist = (uint32_t)(int32_t)fp_round_i32((double)v, g_fpu_cw);
        cw[c] = (int16_t)(uint16_t)last_fist;
    }
    MEM32(esp0 + 8u) = last_float;
    MEM32(esp0 - 0x1Cu) = last_fist;
    MEM16(esp0 - 0x0Cu) = (uint16_t)cw[0];
    MEM16(esp0 - 0x0Eu) = (uint16_t)cw[1];
    MEM16(esp0 - 0x10u) = (uint16_t)cw[2];
    const uint64_t mm7 = MEM64(esp0 - 0x10u), mm5 = MEM64(esp0 - 0x18u);
    const int32_t col[4] = { (int16_t)(uint16_t)mm7, (int16_t)(uint16_t)(mm7 >> 16),
                             (int16_t)(uint16_t)(mm7 >> 32), (int16_t)(uint16_t)(mm7 >> 48) };
    const int32_t round0 = (int32_t)(uint32_t)mm5, round1 = (int32_t)(uint32_t)(mm5 >> 32);

    uint32_t begin = MEM32(index_vec);
    int32_t count = (int32_t)(MEM32(index_vec + 4u) - begin) >> 1;
    uint32_t i = 0;
    if ((int32_t)(MEM32(index_vec + 4u) - begin) > 1) {
        MEM32(esp0 - 0x28u) = g_edi;
        const uint64_t bias = MEM64(esp0 - 8u);
        const uint16_t b[4] = { (uint16_t)bias, (uint16_t)(bias >> 16), (uint16_t)(bias >> 32), (uint16_t)(bias >> 48) };
        const uint32_t idx = begin, normals = MEM32(normal_vec), lights = MEM32(light_vec), outs = MEM32(out_vec);
        uint64_t m0 = 0, m1 = 0, m2 = 0, m3 = 0, m6 = 0;
        uint32_t normal = 0, lp = 0, op = 0;
        const uint64_t out_end = (uint64_t)outs + 8ull * (uint32_t)count;
        if (out_end <= index_vec || (uint64_t)outs >= (uint64_t)index_vec + 8u) {
            /* fast path: the outputs cannot touch the index vector's begin/end words, so the
               count the original re-reads every iteration stays constant; host pointers, and
               the MMX exit state is rebuilt once from the last vertex */
            const uint8_t *nrm = (const uint8_t *)ADDR(normals);
            const uint8_t *ix = (const uint8_t *)ADDR(idx);
            const uint8_t *lb = (const uint8_t *)ADDR(lights);
            uint8_t *ob = (uint8_t *)ADDR(outs);
            uint64_t last_l = 0;
            for (; (int32_t)i < count; ++i) {
                uint32_t nv; uint16_t li; uint64_t l, prev;
                memcpy(&nv, nrm + 4u * i, 4);
                memcpy(&li, ix + 2u * i, 2);
                memcpy(&l, lb + 8u * (uint32_t)li, 8);
                memcpy(&prev, ob + 8u * i, 8);
                int32_t p32[4];
                const uint64_t res = relight_vertex(nv, l, prev, b, col, round0, round1, p32);
                memcpy(ob + 8u * i, &res, 8);
                normal = nv; lp = lights + 8u * (uint32_t)li; op = outs + 8u * i;
                m6 = prev; last_l = l; m2 = res;
            }
            if (i) {
                int32_t p32[4];
                (void)relight_vertex(normal, last_l, m6, b, col, round0, round1, p32);
                relight_exit_state(p32, round0, round1, &m0, &m1, &m3);
            }
        } else {
            for (; (int32_t)i < count; ++i) {
                normal = MEM32(normals + 4u * i);
                lp = lights + 8u * (uint32_t)MEM16(idx + 2u * i);
                op = outs + 8u * i;
                const uint64_t l = MEM64(lp);
                m6 = MEM64(op);
                int32_t p32[4];
                const uint64_t res = relight_vertex(normal, l, m6, b, col, round0, round1, p32);
                MEM64(op) = res;
                m2 = res;
                relight_exit_state(p32, round0, round1, &m0, &m1, &m3);
                count = (int32_t)(MEM32(index_vec + 4u) - MEM32(index_vec)) >> 1;
            }
        }
        MEM32(esp0 + 8u) = normal;
        MEM32(esp0 - 0x1Cu) = lp;
        MEM32(esp0 - 0x18u) = op;
        g_mm[0] = m0; g_mm[1] = m1; g_mm[2] = m2; g_mm[3] = m3; g_mm[6] = m6;
    }
    g_mm[5] = mm5; g_mm[7] = mm7;
    g_eax = i;
    g_ecx = MEM32(index_vec);
    g_flag_k = FK_ADD; g_flag_a = esp0 - 0x1Cu; g_flag_b = 0x1Cu;
    g_flag_cf = (uint32_t)(esp0 - 0x1Cu + 0x1Cu) < (uint32_t)(esp0 - 0x1Cu);
    g_esp = esp0 + 12u;
}

/* NATIVE_OVERRIDES (all editions, with legacy signature guards) */
void sub_00CF8C20(void)
{
    if (!relight_mode) {
#ifdef HOMM5_LEGACY_UI
        if (!relight_legacy_valid(0x00CF8C20u, "\x83\xec\x1c\xd9\x01\xb8\x00\x80\xff\xff", 10) ||
            !void_vm_readable(RELIGHT_K_ADDR, 4) || MEM32(RELIGHT_K_ADDR) != 0x46FFFE00u) {
            relight_mode = -1;
            void_log("[relight] legacy signature mismatch; lifted fallback");
        }
        if (relight_mode < 0) { sub_00CF8C20_lifted(); return; }
#endif
        char path[512];
        snprintf(path, sizeof path, "%s/relight_off", void_data_dir());
        if (!access(path, F_OK)) relight_mode = -1;
        else {
            snprintf(path, sizeof path, "%s/relight_check", void_data_dir());
            relight_mode = access(path, F_OK) ? 1 : 2;
        }
        void_log("[relight] %s", relight_mode < 0 ? "lifted (relight_off)" : relight_mode == 2 ? "native (check mode)" : "native");
    }
    if (relight_mode < 0) { sub_00CF8C20_lifted(); return; }
    if (relight_mode == 1) { relight_native(); return; }

    /* check: native into a copy, then the original; compare outputs, registers, MMX, flags, stack */
    const uint32_t esp0 = g_esp, out_vec = MEM32(esp0 + 4u);
    const uint32_t ob = MEM32(out_vec), oe = MEM32(out_vec + 4u);
    uint32_t bytes = oe > ob && oe - ob <= (1u << 24) ? oe - ob : 0;
    static uint8_t *save, *native_out;
    static uint32_t cap;
    if (bytes > cap) { free(save); free(native_out); save = malloc(bytes); native_out = malloc(bytes); cap = save && native_out ? bytes : 0; }
    if (bytes > cap) bytes = 0;
    uint8_t stack_in[0x40], stack_native[0x40];
    memcpy(stack_in, GP(esp0 - 0x30u), 0x40);
    if (bytes) memcpy(save, GP(ob), bytes);
    uint32_t in_regs[8] = { g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi };
    uint32_t in_flags[4] = { g_flag_k, g_flag_a, g_flag_b, g_flag_cf };
    uint64_t in_mm[8];
    memcpy(in_mm, g_mm, sizeof in_mm);

    relight_native();
    uint32_t n_regs[8] = { g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi };
    uint32_t n_flags[4] = { g_flag_k, g_flag_a, g_flag_b, g_flag_cf };
    uint64_t n_mm[8];
    memcpy(n_mm, g_mm, sizeof n_mm);
    memcpy(stack_native, GP(esp0 - 0x30u), 0x40);
    if (bytes) { memcpy(native_out, GP(ob), bytes); memcpy(GP(ob), save, bytes); }

    memcpy(GP(esp0 - 0x30u), stack_in, 0x40);
    g_eax = in_regs[0]; g_ecx = in_regs[1]; g_edx = in_regs[2]; g_ebx = in_regs[3];
    g_esp = in_regs[4]; g_ebp = in_regs[5]; g_esi = in_regs[6]; g_edi = in_regs[7];
    g_flag_k = in_flags[0]; g_flag_a = in_flags[1]; g_flag_b = in_flags[2]; g_flag_cf = in_flags[3];
    memcpy(g_mm, in_mm, sizeof in_mm);
    sub_00CF8C20_lifted();

    ++relight_calls;
    uint32_t o_regs[8] = { g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi };
    const char *what = NULL;
    if (bytes && memcmp(native_out, GP(ob), bytes)) what = "output";
    else if (memcmp(n_regs, o_regs, sizeof o_regs)) what = "registers";
    else if (n_flags[0] != g_flag_k || n_flags[1] != g_flag_a || n_flags[2] != g_flag_b || n_flags[3] != g_flag_cf) what = "flags";
    else if (memcmp(n_mm, g_mm, sizeof n_mm)) what = "mmx";
    else if (memcmp(stack_native, GP(esp0 - 0x30u), 0x40)) what = "stack";
    if (what && relight_mismatches++ < 32) {
        void_log("[relight] MISMATCH %s: vertices %u eax %08X/%08X caller %08X", what, bytes / 8u,
                 n_regs[0], o_regs[0], MEM32(esp0));
        if (!strcmp(what, "mmx"))
            for (int k = 0; k < 8; ++k)
                if (n_mm[k] != g_mm[k]) void_log("[relight]   mm%d %016llX/%016llX", k,
                                                 (unsigned long long)n_mm[k], (unsigned long long)g_mm[k]);
        if (!strcmp(what, "stack"))
            for (int k = 0; k < 0x40; ++k)
                if (stack_native[k] != MEM8(esp0 - 0x30u + (uint32_t)k))
                    void_log("[relight]   stack esp%+d %02X/%02X", k - 0x30, stack_native[k], MEM8(esp0 - 0x30u + (uint32_t)k));
    }
    static time_t next_report;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (now.tv_sec >= next_report) {
        next_report = now.tv_sec + 10;
        void_log("[relight] check calls %llu mismatches %llu", (unsigned long long)relight_calls,
                 (unsigned long long)relight_mismatches);
    }
}

/* ---- 0x00CF96C0: per-normal light vectors of one point light ----
 * __userpurge(st0, [esp+4] -> out vector<int16x4>, [esp+8] -> vector<float3> positions, [esp+12] -> light,
 * [esp+16] -> float), `ret 0x10`. The prologue is the original's instruction for instruction (three guest calls,
 * x87 divisions through the same precision helpers); the loop keeps the SSE lanes in host floats with the
 * lifted code's own semantics (exact 1/sqrtf and 1/x for rsqrtss/rcpss, MXCSR rounding for cvtps2pi). */
void sub_00CF96C0_lifted(void);
void sub_00CEF670(void);
void sub_00465670(void);
void sub_004735F0(void);

#define LIGHT_K64_ADDR 0x00E96A54u
#define LIGHT_K8191_ADDR 0x00E96A5Cu

static int light_mode;   /* 0 not read, 1 native, 2 native + check, -1 off */
static uint64_t light_calls, light_mismatches;

static inline float f32_at(uint32_t va) { return sse_f32(MEM32(va)); }

static float x87_div_store(uint32_t k_addr, float divisor)
{
    fp_push((double)f32_at(k_addr));
    g_st[0] /= (double)divisor;
    g_st[0] = fp_pc(g_st[0]);
    return fp_f32(fp_pop());
}

static void light_vectors_native(void)
{
    const uint32_t esp0 = g_esp;
    PUSH32(g_esp, g_ebx);
    const uint32_t B = g_esp;
    g_esp = ((B - 8u) & 0xFFFFFFF0u) + 4u;
    PUSH32(g_esp, g_ebp);
    MEM32(g_esp + 4u) = MEM32(B + 4u);
    const uint32_t E = g_esp;
    g_esp -= 0x48u;
    PUSH32(g_esp, g_esi);
    PUSH32(g_esp, g_edi);
    const uint32_t saved_ebx = MEM32(B), saved_ebp = MEM32(E), saved_esi = MEM32(E - 0x4Cu), saved_edi = MEM32(E - 0x50u);

    const uint32_t posvec = MEM32(B + 0xCu);
    int64_t r = (int64_t)(int32_t)0x2AAAAAABu * (int32_t)(MEM32(posvec + 4u) - MEM32(posvec));
    uint32_t edx = (uint32_t)((int32_t)(uint32_t)(r >> 32) >> 1);
    const int32_t count = (int32_t)((edx >> 31) + edx);
    g_eax = (uint32_t)r; g_edx = edx; g_ebx = B; g_ebp = E; g_esi = (uint32_t)count; g_edi = posvec;
    g_ecx = MEM32(B + 8u);
    PUSH32(g_esp, (uint32_t)count);
    PUSH32(g_esp, RECOMP_RETADDR);
    sub_00CEF670();
    g_eax = MEM32(B + 0x14u);
    PUSH32(g_esp, g_eax);
    PUSH32(g_esp, RECOMP_RETADDR);
    sub_00465670();
    { float v = fp_f32(fp_pop()); MEM32(E - 8u) = sse_u32(v); }
    g_ecx = MEM32(B + 0x10u);
    PUSH32(g_esp, 0);
    const float k1 = x87_div_store(LIGHT_K64_ADDR, f32_at(E - 8u));
    PUSH32(g_esp, g_ecx);
    g_ecx = E - 0x40u;
    MEM32(E - 0x28u) = sse_u32(k1);
    PUSH32(g_esp, RECOMP_RETADDR);
    sub_004735F0();
    g_edx = MEM32(E - 8u);
    MEM32(E - 0xCu) = g_edx;
    MEM32(E - 0x20u) = 0x3E800000u;
    const float k2 = x87_div_store(LIGHT_K8191_ADDR, f32_at(E - 0xCu));
    MEM32(E - 0x24u) = sse_u32(k2);
    const float L[4] = { f32_at(E - 0x40u + 8u), f32_at(E - 0x40u + 4u), f32_at(E - 0x40u), f32_at(E - 0x40u + 12u) };
    for (int k = 0; k < 4; ++k) g_xmm[7].f32[k] = L[k];
    g_eax = MEM32(B + 8u);
    g_ecx = MEM32(g_eax);
    MEM32(E - 0x14u) = g_ecx;
    if (count <= 0) {
        g_flag_k = FK_TEST; g_flag_a = (uint32_t)count; g_flag_b = (uint32_t)count; g_flag_cf = 0;
    } else {
        const float R = f32_at(E - 0xCu), quarter = f32_at(E - 0x20u);
        const unsigned rmode = (g_mxcsr >> 13) & 3u;
        uint32_t chunks = (((uint32_t)count - 1u) >> 6) + 1u, remaining = (uint32_t)count, offset = 0;
        uint32_t out = g_ecx, pos = 0, end = 0, last_out = 0;
        float x0[4] = {0}, x1[4] = {0}, w = 0, rs = 0, rc = 0;
        uint64_t m0 = 0, m1 = 0;
        uint32_t eax = 0;
        do {
            uint32_t chunk = MEM32(posvec) + offset;
            MEM32(E - 0x1Cu) = chunk;
            int32_t n = (int32_t)remaining > 0x40 ? 0x40 : (int32_t)remaining;
            uint32_t bytes = (uint32_t)n * 12u;
            /* the original's prefetch walk (loads into eax/edi) leaves nothing visible: eax is reassigned
             * below and edi is restored at the exit */
            end = bytes + chunk;
            pos = chunk;
            MEM32(E - 0x10u) = pos;
            if (pos < end) {
                for (; pos < end; pos += 12u, out += 8u) {
                    last_out = out;
                    const float px = f32_at(pos), py = f32_at(pos + 4u), pz = f32_at(pos + 8u);
                    x0[0] = L[0] - pz; x0[1] = L[1] - py; x0[2] = L[2] - px; x0[3] = L[3] - 0.0f;
                    float q[4] = { x0[0] * x0[0], x0[1] * x0[1], x0[2] * x0[2], x0[3] * x0[3] };
                    float d2 = (float)(q[0] + q[1]);
                    d2 = (float)(d2 + q[2]);
                    x1[0] = d2; x1[1] = q[1]; x1[2] = q[2]; x1[3] = q[3];
                    float a = (float)(d2 * k1);
                    float b = (float)(R - d2);
                    rs = (float)(1.0f / sqrtf(d2));
                    b = (float)(b * k2);
                    a = (float)(a + quarter);
                    b = sse_maxf(b, 0.0f);
                    rc = (float)(1.0f / a);
                    b = (float)(b * rs);
                    w = (float)(b * rc);
                    for (int k = 0; k < 4; ++k) x0[k] = (float)(x0[k] * w);
                    int32_t c[4];
                    for (int k = 0; k < 4; ++k) {
                        double v = (double)x0[k];
                        switch (rmode) {
                        case 0: v = nearbyint(v); break;
                        case 1: v = floor(v); break;
                        case 2: v = ceil(v); break;
                        default: v = trunc(v); break;
                        }
                        c[k] = (v > -2147483649.0 && v < 2147483648.0) ? (int32_t)v : (int32_t)0x80000000u;
                    }
                    m0 = (uint64_t)(uint32_t)c[1] << 32 | (uint32_t)c[0];
                    m1 = (uint64_t)(uint32_t)c[3] << 32 | (uint32_t)c[2];
                    MEM64(out) = mmx_packssdw(m0, m1);
                }
                m0 = mmx_packssdw(m0, m1);
                MEM32(E - 0x1Cu) = last_out;
                MEM32(E - 0x10u) = pos;
                MEM32(E - 0x14u) = out;
                eax = pos;
            } else {
                eax = pos;
            }
            offset += 0x300u;
            remaining -= 0x40u;
            MEM32(E - 4u) = offset;
            MEM32(E - 8u) = remaining;
            MEM32(E - 0x18u) = chunks - 1u;
        } while (--chunks);
        g_flag_k = FK_CMP; g_flag_a = 1; g_flag_b = 1; g_flag_cf = 0;
        /* the SSE/MMX registers as the original's last vertex leaves them */
        g_xmm[0].f32[0] = x0[2]; g_xmm[0].f32[1] = x0[3]; g_xmm[0].f32[2] = x0[0]; g_xmm[0].f32[3] = x0[0];
        for (int k = 0; k < 4; ++k) { g_xmm[1].f32[k] = x1[k]; g_xmm[2].f32[k] = w; g_xmm[6].u32[k] = 0; }
        g_xmm[3].f32[0] = rc;
        g_xmm[4].f32[0] = rs;
        g_mm[0] = m0; g_mm[1] = m1;
        g_eax = eax; g_ecx = out; g_edx = end;
    }
    g_edi = saved_edi; g_esi = saved_esi; g_ebp = saved_ebp; g_ebx = saved_ebx;
    g_esp = esp0 + 20u;
}

/* NATIVE_OVERRIDES (ToE) */
void sub_00CF96C0(void)
{
    if (!light_mode) {
#ifdef HOMM5_LEGACY_UI
        if (!relight_legacy_valid(0x00CF96C0u,
                "\x53\x8b\xdc\x83\xec\x08\x83\xe4\xf0\x83\xc4\x04\x55\x8b\x6b\x04", 16) ||
            !void_vm_readable(LIGHT_K64_ADDR, 4) || MEM32(LIGHT_K64_ADDR) != 0x42800000u ||
            !void_vm_readable(LIGHT_K8191_ADDR, 4) || MEM32(LIGHT_K8191_ADDR) != 0x45FFF800u) {
            light_mode = -1;
            void_log("[light-vec] legacy signature mismatch; lifted fallback");
        }
        if (light_mode < 0) { sub_00CF96C0_lifted(); return; }
#endif
        char path[512];
        snprintf(path, sizeof path, "%s/relight_off", void_data_dir());
        if (!access(path, F_OK)) light_mode = -1;
        else {
            snprintf(path, sizeof path, "%s/relight_check", void_data_dir());
            light_mode = access(path, F_OK) ? 1 : 2;
        }
    }
    if (light_mode < 0) { sub_00CF96C0_lifted(); return; }
    if (light_mode == 1) { light_vectors_native(); return; }

    /* check: native first, then the original from the same entry state; the original overwrites every
     * output element, so only its results stay. */
    enum { LO = 0x200, HI = 0x18 };
    const uint32_t esp0 = g_esp, own_low = ((esp0 - 12u) & 0xFFFFFFF0u) + 4u - 4u - 0x50u;
    static uint8_t stack_in[LO + HI], stack_native[LO + HI];
    memcpy(stack_in, GP(esp0 - LO), sizeof stack_in);
    uint32_t in_regs[8] = { g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi };
    uint32_t in_flags[4] = { g_flag_k, g_flag_a, g_flag_b, g_flag_cf };
    uint64_t in_mm[8];
    static xmm_t in_xmm[8], n_xmm[8];
    memcpy(in_mm, g_mm, sizeof in_mm);
    memcpy(in_xmm, g_xmm, sizeof in_xmm);
    double st0_in = g_st[0];
    light_vectors_native();
    uint32_t n_regs[8] = { g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi };
    uint32_t n_flags[4] = { g_flag_k, g_flag_a, g_flag_b, g_flag_cf };
    uint64_t n_mm[8];
    memcpy(n_mm, g_mm, sizeof n_mm);
    memcpy(n_xmm, g_xmm, sizeof n_xmm);
    memcpy(stack_native, GP(esp0 - LO), sizeof stack_native);
    const uint32_t out_vec = MEM32(esp0 + 4u);
    const uint32_t ob = MEM32(out_vec), oe = MEM32(out_vec + 4u);
    uint32_t bytes = oe > ob && oe - ob <= (1u << 24) ? oe - ob : 0;
    static uint8_t *native_out;
    static uint32_t cap;
    if (bytes > cap) { free(native_out); native_out = malloc(bytes); cap = native_out ? bytes : 0; }
    if (bytes > cap) bytes = 0;
    if (bytes) memcpy(native_out, GP(ob), bytes);

    memcpy(GP(esp0 - LO), stack_in, sizeof stack_in);
    g_eax = in_regs[0]; g_ecx = in_regs[1]; g_edx = in_regs[2]; g_ebx = in_regs[3];
    g_esp = in_regs[4]; g_ebp = in_regs[5]; g_esi = in_regs[6]; g_edi = in_regs[7];
    g_flag_k = in_flags[0]; g_flag_a = in_flags[1]; g_flag_b = in_flags[2]; g_flag_cf = in_flags[3];
    memcpy(g_mm, in_mm, sizeof in_mm);
    memcpy(g_xmm, in_xmm, sizeof in_xmm);
    g_st[0] = st0_in;
    sub_00CF96C0_lifted();

    ++light_calls;
    uint32_t o_regs[8] = { g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi };
    const char *what = NULL;
    if (bytes && (MEM32(out_vec) != ob || memcmp(native_out, GP(ob), bytes))) what = "output";
    else if (memcmp(n_regs, o_regs, sizeof o_regs)) what = "registers";
    else if (n_flags[0] != g_flag_k || n_flags[1] != g_flag_a || n_flags[2] != g_flag_b || n_flags[3] != g_flag_cf) what = "flags";
    else if (memcmp(n_mm, g_mm, sizeof n_mm)) what = "mmx";
    else if (memcmp(n_xmm, g_xmm, sizeof n_xmm)) what = "xmm";
    /* only the function's own frame: below its lowest own push (E - 0x50) lie the callees' frames and the
     * pushed return addresses, which the lifted calls write differently (call protocol) and nobody reads */
    else if (memcmp(stack_native + LO - (esp0 - own_low), GP(own_low), (esp0 - own_low) + HI)) what = "stack";
    if (what && light_mismatches++ < 32) {
        void_log("[light-vec] MISMATCH %s: vertices %u eax %08X/%08X ecx %08X/%08X caller %08X", what, bytes / 8u,
                 n_regs[0], o_regs[0], n_regs[1], o_regs[1], MEM32(esp0));
        if (!strcmp(what, "output"))
            for (uint32_t k = 0, shown = 0; k < bytes && shown < 4; k += 8)
                if (memcmp(native_out + k, GP(ob + k), 8)) {
                    ++shown;
                    void_log("[light-vec]   v%u %016llX/%016llX", k / 8u, *(unsigned long long *)(native_out + k),
                             (unsigned long long)MEM64(ob + k));
                }
        if (!strcmp(what, "xmm"))
            for (int k = 0; k < 8; ++k)
                if (memcmp(&n_xmm[k], &g_xmm[k], sizeof n_xmm[k]))
                    void_log("[light-vec]   xmm%d %08X %08X %08X %08X / %08X %08X %08X %08X", k,
                             n_xmm[k].u32[0], n_xmm[k].u32[1], n_xmm[k].u32[2], n_xmm[k].u32[3],
                             g_xmm[k].u32[0], g_xmm[k].u32[1], g_xmm[k].u32[2], g_xmm[k].u32[3]);
        if (!strcmp(what, "stack"))
            for (int k = LO - (int)(esp0 - own_low); k < LO + HI; ++k)
                if (stack_native[k] != MEM8(esp0 - LO + (uint32_t)k))
                    void_log("[light-vec]   stack esp%+d %02X/%02X", k - LO, stack_native[k], MEM8(esp0 - LO + (uint32_t)k));
        if (!strcmp(what, "registers") || !strcmp(what, "flags"))
            void_log("[light-vec]   edx %08X/%08X flags %u %08X %08X %u / %u %08X %08X %u", n_regs[2], o_regs[2],
                     n_flags[0], n_flags[1], n_flags[2], n_flags[3], g_flag_k, g_flag_a, g_flag_b, g_flag_cf);
    }
    static time_t next_report;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (now.tv_sec >= next_report) {
        next_report = now.tv_sec + 10;
        void_log("[light-vec] check calls %llu mismatches %llu", (unsigned long long)light_calls,
                 (unsigned long long)light_mismatches);
    }
}
