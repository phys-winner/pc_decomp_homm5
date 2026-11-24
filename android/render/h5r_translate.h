/* Direct3D 9 shader bytecode -> GLSL with the native renderer's conventions.
 *
 * One translator for two callers: tools/shaderlib/h5_shaderc.c runs it on the
 * PC over every shader of the pinned H5_Game.exe (the library in the APK), and
 * the OpenGL ES backend runs it on the device for a shader or a sampler
 * variant the library lacks. Both get the same text and facts. Plain C over
 * MojoShader; no renderer state. */
#ifndef H5R_TRANSLATE_H
#define H5R_TRANSLATE_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct h5r_translation {
    int pixel, major, minor, synthetic_ctab;
    int f_total, i_total, b_total;            /* packed registers per set */
    int map[3][64][3];                        /* fmap/imap/bmap: dst, register, count */
    int map_count[3];
    int texbem[8][2], texbem_count;           /* stage, destination register */
    int attributes[16][2], attribute_count;   /* usage, usage index in location order */
    int samplers[16][2], sampler_count;       /* register, type (0 2D, 1 cube, 2 3D) */
    unsigned ps_colors, ps_tex, ps_fog;       /* varyings a pixel half reads */
    int writes_fog;
    int shadow_pcf;                           /* the terrain shadow receiver got its PCF lookup */
    unsigned input_mask;                      /* vertex input locations */
    char *glsl;                               /* the body, without #version */
} h5r_translation;

/* `sampler_types`: 2 bits per sampler register (0 2D, 1 cube, 2 3D) for a
 * ps_1_x shader, whose bytecode does not declare them (the bound texture
 * decides); ignored for other shaders. 1 on success; on failure 0 with a
 * reason in `error`. */
int h5r_translate(int pixel, const uint8_t *code, uint32_t size, uint32_t sampler_types, h5r_translation *out,
    char *error, size_t error_cap);
void h5r_translation_free(h5r_translation *t);
/* The interface's texture filters as GLSL (h5r_tex() for the lookups; H5R_UI_FILTER chooses, h5r_spec.h
   H5R_UI_*): what pixel shaders get in front of main(); shaders/ff.frag gets it at "#pragma h5r_ui_filter". */
const char *h5r_ui_filter_glsl(void);

#ifdef __cplusplus
}
#endif
#endif
