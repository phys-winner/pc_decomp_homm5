/* The native shader library: every shader of the pinned H5_Game.exe, translated
 * on the PC at build time (tools/build_shaderlib.py) into GLSL ES text (OpenGL
 * ES) and SPIR-V (Vulkan), keyed by the FNV-1a 64 hash of its Direct3D 9
 * bytecode (and, for ps_1_x, the sampler types it was translated for); the
 * fixed-function and present shaders. It is a file of the APK, one per engine
 * (assets/shaders/h5r_shaderlib.bin, assets/shaders-<edition>/h5r_shaderlib-<edition>.bin
 * for Heroes V 1.6 and Hammers of Fate 2.1) that GameActivity copies into the app's
 * files and h5r_shaderlib.c reads; the engines do not contain it. */
#ifndef H5R_SHADERLIB_H
#define H5R_SHADERLIB_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct h5r_lib_map { uint16_t dst, reg, count; } h5r_lib_map;   /* packed element <- register */

typedef struct h5r_lib_shader {
    uint64_t hash;                /* FNV-1a 64 of the bytecode up to its end token */
    uint32_t size;
    uint32_t variant_types;       /* ps_1_x: the sampler types (2 bits per register) it was translated for */
    uint8_t pixel, major, minor, writes_fog, shadow_pcf;  /* PCF: 0 none, 1 sampler 1, 2 sampler 0 */
    uint32_t glsl;                /* offset of the GLSL body in the text pool */
    uint32_t spv, spv_words;      /* SPIR-V in the word pool */
    uint8_t attr_count;           /* vertex inputs in location order: usage, usage index */
    uint8_t attr_usage[16], attr_index[16];
    uint16_t input_mask;          /* input locations the vertex shader declares */
    uint16_t samplers;            /* bit per sampler register */
    uint32_t sampler_types;       /* 2 bits per register: 0 2D, 1 cube, 2 3D */
    uint8_t ps_colors, ps_tex, ps_fog;   /* varyings a pixel shader reads */
    uint16_t f_total, i_total, b_total;  /* std140 block: packed registers per set */
    uint16_t map_first, fmap_count, imap_count, bmap_count;
    uint8_t texbem_count, texbem_stage[8];
    uint16_t texbem_dst[8];
    const char *name;             /* where it came from ("exe 00F63A08") */
    /* Resolved when the entry is made (the library file or a run-time translation): */
    const char *text;             /* the GLSL body */
    const h5r_lib_map *maps;      /* fmap, then imap, then bmap */
    const uint32_t *spirv;        /* NULL: translated on the device (OpenGL ES only) */
    int runtime;                  /* 1: not from the library */
    uint64_t backend_module;      /* the Vulkan backend's module, made once */
    uint32_t backend_gl;          /* the OpenGL ES backend's compiled shader object(s), cached per entry */
} h5r_lib_shader;

typedef struct h5r_lib_builtin { const char *name; uint32_t gles, spv, spv_words; } h5r_lib_builtin;
enum { H5R_BUILTIN_FF_VS, H5R_BUILTIN_FF_PS, H5R_BUILTIN_PRESENT_VS, H5R_BUILTIN_PRESENT_PS, H5R_BUILTIN_ROUTE_VS,
       H5R_BUILTIN_ROUTE_PS, H5R_BUILTIN_FILTER_VS, H5R_BUILTIN_FILTER_CUBIC, H5R_BUILTIN_FILTER_EASU,
       H5R_BUILTIN_FILTER_RCAS, H5R_BUILTIN_FILTER_COPY, H5R_BUILTIN_DEPTH_COPY, H5R_BUILTIN_DEPTH_COPY_MS,
       H5R_BUILTIN_FILTER_SGSR, H5R_BUILTIN_COUNT };

typedef struct h5r_lib {
    const h5r_lib_shader *shaders; uint32_t shader_count;
    const h5r_lib_map *maps;
    const char *text;
    const uint32_t *spv;
    const h5r_lib_builtin *builtins;
} h5r_lib;

extern h5r_lib h5r_shader_library;
/* The folder GameActivity installed the library into (before the device). */
void h5r_lib_set_folder(const char *folder);
/* Loads the library once; 0 when it is missing or damaged (logged). */
int h5r_lib_load(void);

uint64_t h5r_fnv64(const void *data, uint32_t size);
/* The entry of this bytecode (and, for ps_1_x, these sampler types): the
 * library's, else - when `allow_runtime` (OpenGL ES) - a translation made on
 * the device, cached by hash and types. NULL when there is none (logged once
 * per hash and types). */
const h5r_lib_shader *h5r_lib_shader_for(int pixel, const uint8_t *code, uint32_t size, uint32_t sampler_types,
    int allow_runtime);
/* Clears the backend modules cached on every entry (the Vulkan device went away). */
void h5r_lib_forget_modules(void);

#ifdef __cplusplus
}
#endif
#endif
