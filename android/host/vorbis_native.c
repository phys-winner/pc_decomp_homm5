/* FMOD's cdecl mdct_backward. All callers hold the guest machine. */
#include "host.h"
#include <math.h>
#include <stdio.h>
#include <unistd.h>
#pragma STDC FP_CONTRACT OFF
#include "../../reference/vorbis/mdct_inverse.h"

extern void sub_1103A40A(void);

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
        g_fp_top != 0 || g_fpu_tw != 0xffff) {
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
