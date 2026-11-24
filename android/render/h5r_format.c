/* Direct3D formats as the native backends store them.
 *
 * The table of android/host/d3d9_format.c stays the one truth about a D3D
 * format: its upload conversion (d3d_format_convert: DXT and ATI blocks
 * decoded, 16-bit layouts rotated, BGRA swapped for render targets), its
 * storage and its sampling swizzle (d3d_storage_swizzle). This file maps the
 * storage to a backend-neutral format (h5r_gpu_format) and the swizzle to
 * H5R_SW_*. Converted textures of the launcher (ETC2/ASTC blocks) are stored
 * as they are. */
#include "h5r_internal.h"
#include <sys/system_properties.h>
#include <sys/sysinfo.h>

#ifndef GL_COMPRESSED_RGBA_ASTC_4x4_KHR
#define GL_COMPRESSED_RGBA_ASTC_4x4_KHR 0x93B0
#define GL_COMPRESSED_RGBA_ASTC_5x5_KHR 0x93B2
#define GL_COMPRESSED_RGBA_ASTC_6x6_KHR 0x93B4
#endif

static uint8_t gpu_of_internal(GLenum internal)
{
    switch (internal) {
    case GL_RGBA8: case GL_RGB8: return H5R_GPU_RGBA8;      /* R8G8B8 widens to four bytes on upload */
    case GL_RG8: return H5R_GPU_RG8;
    case GL_R8: return H5R_GPU_R8;
    case GL_RG8_SNORM: return H5R_GPU_RG8_SNORM;
    case GL_RGBA8_SNORM: return H5R_GPU_RGBA8_SNORM;
    case GL_RGB565: return H5R_GPU_RGB565;
    case GL_RGBA4: return H5R_GPU_RGBA4;
    case GL_RGB5_A1: return H5R_GPU_RGB5A1;
    case GL_RGB10_A2: return H5R_GPU_RGB10A2;
    case GL_R16F: return H5R_GPU_R16F;
    case GL_RG16F: return H5R_GPU_RG16F;
    case GL_RGBA16F: return H5R_GPU_RGBA16F;
    case GL_R32F: return H5R_GPU_R32F;
    case GL_RG32F: return H5R_GPU_RG32F;
    case GL_RGBA32F: return H5R_GPU_RGBA32F;
    case GL_DEPTH_COMPONENT16: return H5R_GPU_D16;
    case GL_DEPTH24_STENCIL8: return H5R_GPU_D24S8;
    case GL_DEPTH_COMPONENT32F: return H5R_GPU_D32F;
    case GL_DEPTH_COMPONENT24: return H5R_GPU_D24X8;
    case GL_COMPRESSED_RGB8_ETC2: return H5R_GPU_ETC2_RGB;
    case GL_COMPRESSED_RGBA8_ETC2_EAC: return H5R_GPU_ETC2_RGBA;
    case GL_COMPRESSED_RGBA_ASTC_4x4_KHR: return H5R_GPU_ASTC_4x4;
    case GL_COMPRESSED_RGBA_ASTC_5x5_KHR: return H5R_GPU_ASTC_5x5;
    case GL_COMPRESSED_RGBA_ASTC_6x6_KHR: return H5R_GPU_ASTC_6x6;
    default: return H5R_GPU_NONE;
    }
}

static uint8_t sw_of(GLint gl)
{
    switch (gl) {
    case GL_RED: return H5R_SW_R;
    case GL_GREEN: return H5R_SW_G;
    case GL_BLUE: return H5R_SW_B;
    case GL_ALPHA: return H5R_SW_A;
    case GL_ZERO: return H5R_SW_ZERO;
    default: return H5R_SW_ONE;
    }
}

uint32_t h5r_mip_levels(uint32_t w, uint32_t h, uint32_t d)
{
    uint32_t n = 1;
    while (w > 1 || h > 1 || d > 1) { w = w > 1 ? w / 2 : 1; h = h > 1 ? h / 2 : 1; d = d > 1 ? d / 2 : 1; ++n; }
    return n;
}

void h5r_level_size(const h5r_image *img, uint32_t level, uint32_t *w, uint32_t *h, uint32_t *d)
{
    uint32_t lw = img->width >> level, lh = img->height >> level, ld = img->depth >> level;
    *w = lw ? lw : 1;
    *h = lh ? lh : 1;
    if (d) *d = img->kind == H5R_TEX_3D ? (ld ? ld : 1) : 1;
}

int h5r_gpu_block(uint8_t gpu, uint32_t *bw, uint32_t *bh, uint32_t *bytes)
{
    switch (gpu) {
    case H5R_GPU_ETC2_RGB: *bw = *bh = 4; *bytes = 8; return 1;
    case H5R_GPU_ETC2_RGBA: case H5R_GPU_ASTC_4x4: *bw = *bh = 4; *bytes = 16; return 1;
    case H5R_GPU_ASTC_5x5: *bw = *bh = 5; *bytes = 16; return 1;
    case H5R_GPU_ASTC_6x6: *bw = *bh = 6; *bytes = 16; return 1;
    case H5R_GPU_BC1: *bw = *bh = 4; *bytes = 8; return 1;
    case H5R_GPU_BC2: case H5R_GPU_BC3: *bw = *bh = 4; *bytes = 16; return 1;
    default: *bw = *bh = 1; *bytes = 0; return 0;
    }
}

uint32_t h5r_gpu_texel_bytes(uint8_t gpu)
{
    switch (gpu) {
    case H5R_GPU_R8: return 1;
    case H5R_GPU_RG8: case H5R_GPU_RG8_SNORM: case H5R_GPU_RGB565: case H5R_GPU_RGBA4: case H5R_GPU_RGB5A1:
    case H5R_GPU_R16F: case H5R_GPU_D16: return 2;
    case H5R_GPU_RG16F: case H5R_GPU_R32F: case H5R_GPU_RGBA8: case H5R_GPU_RGBA8_SNORM: case H5R_GPU_RGB10A2:
    case H5R_GPU_D24S8: case H5R_GPU_D32F: case H5R_GPU_D24X8: return 4;
    case H5R_GPU_RGBA16F: case H5R_GPU_RG32F: return 8;
    case H5R_GPU_RGBA32F: return 16;
    default: return 4;
    }
}

uint32_t h5r_gpu_pitch(const h5r_image *img, uint32_t w)
{
    uint32_t bw, bh, bytes;
    if (h5r_gpu_block(img->gpu, &bw, &bh, &bytes)) return (w + bw - 1) / bw * bytes;
    return w * h5r_gpu_texel_bytes(img->gpu);
}

uint32_t h5r_gpu_rows(const h5r_image *img, uint32_t h)
{
    uint32_t bw, bh, bytes;
    if (h5r_gpu_block(img->gpu, &bw, &bh, &bytes)) return (h + bh - 1) / bh;
    return h;
}

const char *h5r_gpu_name(uint8_t gpu)
{
    static const char *const names[H5R_GPU_COUNT] = { "none", "RGBA8", "RG8", "R8", "RG8_SNORM", "RGBA8_SNORM", "RGB565",
        "RGBA4", "RGB5A1", "RGB10A2", "R16F", "RG16F", "RGBA16F", "R32F", "RG32F", "RGBA32F", "D16", "D24S8", "D32F",
        "D24X8", "ETC2_RGB", "ETC2_RGBA", "ASTC4x4", "ASTC5x5", "ASTC6x6", "BC1", "BC2", "BC3" };
    return gpu < H5R_GPU_COUNT ? names[gpu] : "?";
}

/* Fills img's format facts; 0 when the format has no storage here. */
int h5r_image_describe(h5r_image *img, int kind, uint32_t w, uint32_t h, uint32_t d, uint32_t levels, uint32_t d3dfmt,
    uint32_t usage, const d3d_native_format *native)
{
    const d3d_format *f = d3d_format_find(d3dfmt);
    memset(img, 0, sizeof *img);
    if (!f || !w || !h) return 0;
    img->kind = kind;
    img->width = w; img->height = h; img->depth = kind == H5R_TEX_3D ? (d ? d : 1) : 1;
    img->levels = levels ? levels : 1;
    img->layers = kind == H5R_TEX_CUBE ? 6 : 1;
    img->d3dfmt = d3dfmt;
    img->fmt = f;
    img->native = native;
    img->depth_stencil = f->depth;
    img->has_stencil = f->stencil;
    img->render_target = (usage & D3DUSAGE_RENDERTARGET) != 0 && !f->depth;
    img->autogen = (usage & D3DUSAGE_AUTOGENMIPMAP) != 0;
    if (native) {
        img->gpu = gpu_of_internal(native->internal);
        img->swizzle[0] = H5R_SW_R; img->swizzle[1] = H5R_SW_G; img->swizzle[2] = H5R_SW_B; img->swizzle[3] = H5R_SW_A;
    } else {
        img->gpu = gpu_of_internal(f->internal);
        GLint sw[4];
        d3d_storage_swizzle(f, usage | (img->render_target ? D3DUSAGE_RENDERTARGET : 0), sw);
        for (int k = 0; k < 4; ++k) img->swizzle[k] = sw_of(sw[k]);
        /* A driver with BC1-3 takes the game's blocks as they are (2D and cube textures).
         * Without BC, the same textures are ETC2 RGBA. RGBA8 of a map is several times
         * larger and gets a low-memory device killed during the load. 3D, render targets,
         * generated mips and a base that is not a multiple of the 4x4 block stay RGBA8:
         * glTexStorage2D rejects a compressed base that is not block-aligned, and
         * glGenerateMipmap cannot fill a compressed chain. debug.homm5.h5r_bc=0 keeps RGBA. */
        if (kind != H5R_TEX_3D && !img->render_target && !img->autogen &&
            (img->width & 3) == 0 && (img->height & 3) == 0 &&
            (f->conv == CONV_DXT1 || f->conv == CONV_DXT3 || f->conv == CONV_DXT5)) {
            if (h5r_bc_direct)
                img->gpu = f->conv == CONV_DXT1 ? H5R_GPU_BC1 : f->conv == CONV_DXT3 ? H5R_GPU_BC2 : H5R_GPU_BC3;
            else if (h5r_dxt_etc2)
                img->gpu = H5R_GPU_ETC2_RGBA;
        }
    }
    if (img->gpu == H5R_GPU_NONE) return 0;
    uint64_t bytes = 0;
    for (uint32_t l = 0; l < img->levels; ++l) {
        uint32_t lw, lh, ld;
        h5r_level_size(img, l, &lw, &lh, &ld);
        bytes += (uint64_t)h5r_gpu_pitch(img, lw) * h5r_gpu_rows(img, lh) * ld * img->layers;
    }
    img->bytes = bytes;
    return 1;
}

/* d3d9_format.c's d3d_native_supported reads d3d_gl_limits.astc_ldr; the
 * native backends fill it from their own device (ETC2 is core in both APIs'
 * targets, ASTC is optional). */
void h5r_set_native_support(int etc2, int astc)
{
    (void)etc2;
    d3d_gl_limits.astc_ldr = astc;
}

int h5r_bc_direct;
int h5r_dxt_etc2;

void h5r_set_bc_support(int bc)
{
    char v[PROP_VALUE_MAX] = "";
    __system_property_get("debug.homm5.h5r_bc", v);
    /* debug.homm5.h5r_bc=0 forces the RGBA decode even when the driver has no BC. */
    h5r_bc_direct = bc && v[0] != '0';
    /* Encoding runs synchronously on the Direct3D/game thread, including uploads
     * during play. Pay that cost only on memory-constrained devices: a 4 GiB
     * device can otherwise be killed by the expanded RGBA8 texture set. Keep
     * this policy fixed for the device lifetime, including subsequent writes. */
    struct sysinfo memory;
    uint64_t ram_limit = UINT64_C(4) << 30;
#ifdef HOMM5_LEGACY_UI
    /* Legacy's smaller texture set survives on 3 GiB; encoding its loading
     * artwork there adds a measured 22 s frame (2.6 s with RGBA). Keep ETC2
     * for the 2 GiB legacy tier, where expanded textures can exhaust RAM. */
    ram_limit = UINT64_C(2) << 30;
#endif
    int small_memory = !sysinfo(&memory) && (uint64_t)memory.totalram * memory.mem_unit <= ram_limit;
    h5r_dxt_etc2 = !h5r_bc_direct && v[0] != '0' && small_memory;
    H5R_LOG("DXT textures: %s", h5r_bc_direct ? "the game's blocks go to the driver (BC1-3)"
        : h5r_dxt_etc2 ? "ETC2 RGBA on the GPU (no BC1-3 in this driver)"
        : v[0] == '0' ? "decoded on the CPU (debug.homm5.h5r_bc=0)"
        : "decoded on the CPU (RAM above edition budget or unavailable; runtime ETC2 disabled)");
}
