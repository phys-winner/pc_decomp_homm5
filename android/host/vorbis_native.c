/* FMOD's cdecl mdct_backward. All callers hold the guest machine. */
#include "host.h"
#include <math.h>
#include <stdio.h>
#include <unistd.h>
#pragma STDC FP_CONTRACT OFF
#include "../../reference/vorbis/mdct_inverse.h"

extern void sub_1103A40A(void), sub_1103B97F(void), sub_1103C18C(void), sub_1103AFC7(void), sub_11038572(void), sub_11036705(void);

static enum { UNSET, NATIVE, LIFTED, CHECK } mode;
static unsigned long long blocks, mismatched;
static unsigned lines;
static double maxabs;

static int flag_present(const char *flag)
{
    char path[1024];
    int len = snprintf(path, sizeof path, "%s/%s", void_data_dir(), flag);
    return len >= 0 && (size_t)len < sizeof path && access(path, F_OK) == 0;
}

static uint32_t guest_word(uint32_t address)
{
    uint32_t word;
    memcpy(&word, GPTR(address), sizeof word);
    return word;
}

static void store_word(uint32_t address, uint32_t word)
{
    memcpy(GPTR(address), &word, sizeof word);
}

static void check_mdct(mdct_lookup *table, DATA_TYPE *input, DATA_TYPE *out)
{
    /* The lifted path may hand off the guest machine at a backedge. */
    float scratch[8192];
    int n = table->n;
    /* Finish the replay before lifted overwrites the (possibly aliased) input. */
    mdct_backward(table, input, scratch);
    sub_1103A40A();
    int bad = 0;
    for (int i = 0; i < n; ++i) {
        double diff = fabs((double)scratch[i] - out[i]);
        maxabs = fmax(maxabs, isfinite(diff) ? diff : INFINITY);
        if (!(diff <= 2e-6 + 2e-5 * fabs(out[i]))) {
            bad = 1;
            if (lines < 20) {
                ++lines;
                void_log("[vorbis] mdct mismatch n=%d i=%d ref=%.9g got=%.9g", n, i, out[i], scratch[i]);
            }
        }
    }
    mismatched += bad;
    if (++blocks % 512 == 0)
        void_log("[vorbis] mdct check blocks=%llu mismatched=%llu maxabs=%.9g", blocks, mismatched, maxabs);
}

void vorbis_mdct_route(void)
{
    uint32_t sp = g_esp;
    uint32_t lookup = guest_word(sp + 4);
    int n = guest_word(lookup);
    if (mode == UNSET) {
        mode = flag_present("vorbis_native_off") ? LIFTED :
               flag_present("vorbis_native_check") ? CHECK : NATIVE;
        void_log("[vorbis] mdct %s n=%d cw=0x%04x",
                 mode == NATIVE ? "native" : mode == CHECK ? "check" : "lifted", n, g_fpu_cw);
    }
    int log2n = guest_word(lookup + 4);
    if (mode == LIFTED || log2n < 6 || log2n > 13 || n != (1 << log2n) ||
        g_fp_top != 0
#ifndef RECOMP_X87_LEAN
        || g_fpu_tw != 0xffff
#endif
        ) {
        sub_1103A40A();
        return;
    }
    mdct_lookup table = {n, log2n, GPTR(guest_word(lookup + 8)), GPTR(guest_word(lookup + 12))};
    uint32_t input = guest_word(sp + 8), output = guest_word(sp + 12);
    DATA_TYPE *out = GPTR(output);
    if (mode == CHECK) {
        check_mdct(&table, GPTR(input), out);
        return;
    }
    mdct_backward(&table, GPTR(input), out);
    /* 1103A502, 1103A55F, 1103A42D: argument slots reused as loop cursors. */
    store_word(sp + 4, output + 2u*n);
    store_word(sp + 8, output + 4u*n);
    store_word(sp + 12, output + 3u*n);
    g_eax = output + 2u*n;
    g_ecx = output + 4u*n;
    g_edx = guest_word(g_eax + 12);
    /* The transformed return does not publish the dead local flags. */
    lift32_clear_c1();
    g_esp = sp + 4;
}

/* ---- the rest of the decoder (vorbis_decode.h). <data>/vorbis_decode_off: the lifted bodies, as before. */
#include "vorbis_decode.h"

static int decode_native(void)
{
    static int state;            /* 0 not asked, 1 native, 2 lifted */
    if (!state) {
        state = flag_present("vorbis_decode_off") || flag_present("vorbis_native_off") ? 2 : 1;
        void_log("[vorbis] decoder %s cw=0x%04x", state == 1 ? "native" : "lifted", g_fpu_cw);
    }
    return state == 1 && g_fp_top == 0
#ifndef RECOMP_X87_LEAN
        && g_fpu_tw == 0xffff
#endif
        ;
}

static void decode_return(uint32_t sp, uint32_t result)
{
    g_eax = result;
    lift32_clear_c1();
    g_esp = sp + 4;
}

void vorbis_residue_route(void)
{
    const uint32_t sp = g_esp;
    if (decode_native() && vd_residue(sp)) decode_return(sp, 0); else sub_1103B97F();
}
void vorbis_floor_route(void)
{
    const uint32_t sp = g_esp;
    if (decode_native()) decode_return(sp, vd_floor(sp)); else sub_1103C18C();
}
void vorbis_mapping_route(void)
{
    const uint32_t sp = g_esp;
    if (decode_native() && vd_mapping(sp)) decode_return(sp, 0); else sub_1103AFC7();
}
void vorbis_blockin_route(void)
{
    if (!decode_native() || !vd_blockin(g_esp, sub_11038572)) sub_11038572();
}
void vorbis_read_route(void)
{
    const uint32_t sp = g_esp;
    uint32_t result;
    if (decode_native() && vd_read(sp, &result)) decode_return(sp, result); else sub_11036705();
}
