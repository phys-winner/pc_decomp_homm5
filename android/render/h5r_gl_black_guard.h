/* Bounded startup guard, independent of GL so its policy can be tested offline. */
#ifndef H5R_GL_BLACK_GUARD_H
#define H5R_GL_BLACK_GUARD_H
#include <stdint.h>

typedef struct h5r_gl_black_guard {
    unsigned frames;
    int started, done, black_samples;
} h5r_gl_black_guard;

static int h5r_gl_pixels_black(const uint8_t rgba[16][4])
{
    for (unsigned i = 0; i < 16; ++i)
        if (rgba[i][0] > 3 || rgba[i][1] > 3 || rgba[i][2] > 3) return 0;
    return 1;
}

static int h5r_gl_black_due(const h5r_gl_black_guard *g, unsigned draws)
{
    return !g->done && (g->started || draws) && g->frames % 15 == 0;
}

/* Call only for a successful/accepted present, using the pre-swap sample. */
static int h5r_gl_black_present(h5r_gl_black_guard *g, unsigned draws, int black)
{
    if (g->done || (!g->started && !draws)) return 0;
    int fire = 0;
    if (h5r_gl_black_due(g, draws)) {
        g->black_samples = draws && black ? g->black_samples + 1 : 0;
        fire = g->black_samples >= 8;
    }
    g->started = 1;
    if (++g->frames >= 600 || fire) g->done = 1;
    return fire;
}
#endif
