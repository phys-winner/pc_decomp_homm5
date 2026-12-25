/* Native renderers of Tribes of the East: the Direct3D 9 the engine calls,
 * implemented directly over OpenGL ES 3.2 or Vulkan 1.1 (wiki notes 22-24).
 *
 * H5_Game.exe talks to Direct3D 9 only through the IDirect3D9 it gets from
 * Direct3DCreate9 (its only d3d9.dll import) and the COM objects that hands
 * out; D3DX contributes D3DXLoadSurfaceFromMemory alone. So the renderer's
 * boundary is the Direct3D 9 API (as BioShock's Direct3D 10 in note 24), not an
 * engine device object. h5r_device.c answers IDirect3D9 / IDirect3DDevice9,
 * h5r_objects.c the resources; both keep Direct3D's state model exactly as the
 * Direct3D 9 -> GLES layer (android/host/d3d9_*.c) does, and every draw is
 * resolved here into an h5r_draw packet for a backend (h5r_gles.c,
 * h5r_vulkan.c). Shaders come from the build-time library (h5r_shaderlib.h):
 * no Direct3D 9 bytecode is translated on the device unless the library lacks
 * it (OpenGL ES only).
 *
 * Conventions shared by both backends (Painkiller's, wiki note 23):
 *   - every render target, the back buffer included, stores its rows
 *     top-down as Direct3D does: shaders negate clip-space Y (vpFlip = -1),
 *     the GL present flips once, Vulkan needs no flip at all;
 *   - D3D9's half-pixel offset is applied in the vertex stage (port_flip.yz);
 *   - textures keep Direct3D's channel order in memory and sample through a
 *     component swizzle (BGRA, XRGB, L8, A8 ...); render targets store natural
 *     RGBA (d3d_format_convert's render-target path);
 *   - Vulkan keeps Direct3D's depth range; OpenGL ES remaps z in the shader. */
#ifndef H5R_INTERNAL_H
#define H5R_INTERNAL_H

#include "../host/d3d9_internal.h"
#include "../host/perf_diag.h"
#include "../host/session_log.h"
#include "../host/touch.h"
#include "h5r_shaderlib.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define H5R_LOG(...) void_log("[h5r] " __VA_ARGS__)

enum { H5R_BACKEND_NONE = 0, H5R_BACKEND_GLES = 1, H5R_BACKEND_VULKAN = 2 };
/* The launcher's choice (GameActivity.nativeRenderer modes 3/4, h5r_host.c); 0: none made. */
int h5r_selected_backend(void);
void h5r_select(int backend, const char *shaders);
int h5r_active_backend(void);                    /* the backend this session renders with; 0 before */
const char *h5r_backend_name(int backend);
/* Direct3DCreate9 of the native renderer (h5r_host.c): the launcher's backend; when it cannot start the
   start stops (h5r_renderer_failed) and the launcher offers another renderer. */
uint32_t h5r_create9(uint32_t sdk);
/* Everything recorded so far done on the GPU (the graphics benchmark, h5r_host.c). */
void h5r_finish(void);
/* D3DXLoadSurfaceFromMemory's destination (h5r_device.c): 0 with its size and format when rgba is NULL,
   1 when the rect was written; -1 when the surface is not one of this renderer's. */
int h5r_d3dx_load_surface(uint32_t surface, const uint32_t *rect, const float *rgba, uint32_t *w, uint32_t *h,
    uint32_t *format);
uint64_t h5r_now_ns(void);

/* ------------------------------------------------------------ images */
enum { H5R_TEX_2D = 0, H5R_TEX_CUBE = 1, H5R_TEX_3D = 2 };
/* Component swizzle: what each of R,G,B,A of a shader read takes. */
enum { H5R_SW_R = 0, H5R_SW_G, H5R_SW_B, H5R_SW_A, H5R_SW_ZERO, H5R_SW_ONE };

/* What a backend stores (h5r_format.c maps a D3D format to one). */
enum h5r_gpu_format {
    H5R_GPU_NONE = 0,
    H5R_GPU_RGBA8, H5R_GPU_RG8, H5R_GPU_R8, H5R_GPU_RG8_SNORM, H5R_GPU_RGBA8_SNORM,
    H5R_GPU_RGB565, H5R_GPU_RGBA4, H5R_GPU_RGB5A1, H5R_GPU_RGB10A2,
    H5R_GPU_R16F, H5R_GPU_RG16F, H5R_GPU_RGBA16F, H5R_GPU_R32F, H5R_GPU_RG32F, H5R_GPU_RGBA32F,
    H5R_GPU_D16, H5R_GPU_D24S8, H5R_GPU_D32F, H5R_GPU_D24X8,
    H5R_GPU_ETC2_RGB, H5R_GPU_ETC2_RGBA, H5R_GPU_ASTC_4x4, H5R_GPU_ASTC_5x5, H5R_GPU_ASTC_6x6,
    H5R_GPU_BC1, H5R_GPU_BC2, H5R_GPU_BC3,   /* the game's own DXT1, DXT2/3 and DXT4/5 blocks, on drivers that sample them */
    H5R_GPU_COUNT
};

/* A GPU image: a texture's storage, a standalone surface's, or the back buffer. */
typedef struct h5r_image {
    int kind;                         /* H5R_TEX_* */
    uint32_t width, height, depth, levels, layers;
    uint32_t d3dfmt;
    const d3d_format *fmt;            /* the D3D format (android/host/d3d9_format.c) */
    const d3d_native_format *native;  /* converted blocks (ASTC/ETC2) stored instead of fmt */
    uint8_t gpu;                      /* h5r_gpu_format */
    uint8_t swizzle[4];               /* H5R_SW_* of a shader read */
    int render_target, depth_stencil, has_stencil;
    uint32_t samples;
    int autogen;                      /* levels 1.. are made from level 0 */
    int is_backbuffer;
    int discard;                      /* a depth surface created with Discard = TRUE: its contents are invalid once another one is bound */
    uint64_t bytes;
    void *backend;
} h5r_image;

/* h5r_format.c */
int h5r_image_describe(h5r_image *img, int kind, uint32_t w, uint32_t h, uint32_t d, uint32_t levels, uint32_t d3dfmt,
    uint32_t usage, const d3d_native_format *native);
uint32_t h5r_mip_levels(uint32_t w, uint32_t h, uint32_t d);
void h5r_level_size(const h5r_image *img, uint32_t level, uint32_t *w, uint32_t *h, uint32_t *d);
/* Bytes per row (or block row) of `w` texels as the backend stores them, and the row count. */
uint32_t h5r_gpu_pitch(const h5r_image *img, uint32_t w);
uint32_t h5r_gpu_rows(const h5r_image *img, uint32_t h);
int h5r_gpu_block(uint8_t gpu, uint32_t *bw, uint32_t *bh, uint32_t *bytes);   /* compressed formats */
uint32_t h5r_gpu_texel_bytes(uint8_t gpu);
const char *h5r_gpu_name(uint8_t gpu);
/* Which converted formats the running backend samples (texture_native.c asks d3d_native_supported). */
void h5r_set_native_support(int etc2, int astc);
/* The running backend's driver samples and filters BC1, BC2 and BC3: DXT textures are stored as the
 * game's blocks (DXT2 and DXT4 are DXT3 and DXT5 blocks whose colours are premultiplied: the same
 * storage and the same sampling as on Direct3D 9). debug.homm5.h5r_bc=0 keeps the CPU decoding. */
void h5r_set_bc_support(int bc);
extern int h5r_bc_direct;
/* No BC1-3, low RAM (ToE <=4 GiB, legacy <=2 GiB), and no debug override: DXT -> ETC2 RGBA. */
extern int h5r_dxt_etc2;
/* Tight RGBA (R in byte 0, pitch in bytes) -> tight ETC2 RGBA blocks. 0 when the strip cannot be allocated. */
int h5r_store_etc2_rgba(const uint8_t *rgba, uint32_t width, uint32_t height, uint32_t src_pitch, uint8_t *dst);
/* h5r_journal.c: the launcher's crash journal gets its first-frame mark. */
void h5r_journal_present(void);
/* h5r_journal.c: the launcher's renderer failure policy (renderer_failure.h). A backend whose init fails
   names the cause first (h5r_start_error; the first one is kept); h5r_renderer_failed records a start failure
   (device_lost 0) or a lost GPU device (1) for the launcher and ends the game, which then offers the next
   renderer: no backend or driver replaces the chosen one. h5r_renderer_presented after each frame the
   display took; h5r_renderer_qa_start: the QA switch debug.homm5.renderer_fail asks this start to fail. */
void h5r_start_error(const char *format, ...) __attribute__((format(printf, 1, 2)));
const char *h5r_start_error_text(void);
void h5r_renderer_presented(void);
int h5r_renderer_has_presented(void);
int h5r_renderer_qa_start(void);
__attribute__((noreturn)) void h5r_renderer_failed(int device_lost, const char *reason);

/* ------------------------------------------------------- COM objects */
typedef struct h5r_device h5r_device;
typedef struct h5r_texture h5r_texture;

typedef struct h5r_surface {          /* IDirect3DSurface9 */
    void_com_object com;
    h5r_device *dev;
    uint32_t width, height, format, usage, pool, multisample;
    uint32_t ms_type, ms_quality;     /* GetDesc's MultiSampleType/Quality (the swap chain's as requested) */
    const d3d_format *fmt;
    h5r_texture *container;           /* the owning texture, or NULL (standalone) */
    uint32_t face, level;
    h5r_image img;                    /* a standalone GPU surface's storage */
    int has_gpu;
    uint32_t sysmem;                  /* SYSTEMMEM/SCRATCH standalone: guest storage */
    uint32_t pitch;
    int locked;                       /* 1 persistent storage, 2 temporary */
    uint32_t lock_mem, lock_flags, lock_rect[4];
    int lock_whole;
} h5r_surface;

struct h5r_texture {                  /* IDirect3DTexture9 / CubeTexture9 / VolumeTexture9 */
    void_com_object com;
    h5r_device *dev;
    uint32_t rtype;                   /* D3DRTYPE_* */
    uint32_t width, height, depth, levels, usage, format, pool;
    const d3d_format *fmt;
    int faces;
    h5r_image img;
    int has_gpu;
    h5r_surface **surfaces;           /* faces * levels, made on demand */
    uint32_t *sysmem;                 /* MANAGED/SYSTEMMEM/SCRATCH: guest copy per face and level */
    uint32_t lod, autogen_filter;
    int mips_dirty;
    int native_logged;
    int shadow_logged;                /* first PCF receiver after atlas creation */
    uint64_t content;                 /* a new number at each write of its texels (h5r_ui_cache.c); 0: never written */
    /* port_battle_blur (h5r_blur.c): the backing of a transition target (back-buffer size, mips) and its
       depth; xt_dirty: drawn since its mips were made */
    h5r_image xt_img, xt_depth;
    int xt_dirty;
};

/* Bytes per page bit of the buffers made from now on. The engine's allocations are larger than what is drawn of
   them (610 vertices for a few quads of the interface), and the rest of a page is memory nobody touched since
   the last lap of the ring: a page of 4 KiB read it from RAM for nothing. The GLES backend sets 256 where a copy
   is a plain memcpy (persistent mapping) and the marker gles-pool-page-fine asks for it; elsewhere every run of pages
   costs a map or a copy command, and 4096 stays. */
enum { H5R_PAGE_COARSE = 4096, H5R_PAGE_FINE = 256, H5R_PAGED_LEAST = 16384 };
extern uint32_t h5r_buffer_page;
typedef struct h5r_buffer {           /* IDirect3DVertexBuffer9 / IndexBuffer9 */
    void_com_object com;
    h5r_device *dev;
    int index;
    uint32_t size, usage, pool, format;
    uint32_t shadow;                  /* the guest copy Lock returns */
    int locks;
    /* Writes not on the GPU yet: whole NOOVERWRITE locks of a pooled buffer
     * keep page granularity, the draws upload the pages they read. */
    uint32_t dirty_lo, dirty_hi;
    uint64_t *dirty_pages;           /* page bits, then nonempty-word summary bits */
    uint32_t page_count, dirty_page_count;
    uint32_t page_size;              /* bytes a page bit stands for: h5r_buffer_page at the creation */
    int discard_pending, overwrite_pending;
    /* The engine's user-geometry pool (h5r_pool.c): its logical allocations mark what they write, the
       whole lock nothing; draws read the GPU copy. mirror: the uploads' bytes (debug.homm5.h5r_pool=2). */
    int span_tracked;
    uint8_t *mirror;
    /* h5r_gather.h: a number no other buffer had, and for the pool the number of the last write of every
       4 KiB (H5R_STAMP_PAGE): a kept copy of gathered vertices is current while no page of them has a newer one. */
    uint32_t serial, stamp, *page_stamps;
    void *backend;
} h5r_buffer;

typedef struct h5r_decl {             /* IDirect3DVertexDeclaration9 */
    void_com_object com;
    h5r_device *dev;
    int count;
    d3d_vertex_element el[64];
    uint32_t fvf;
    const h5r_lib_shader *input_shader;
    uint8_t input_element[16];       /* element index plus one, zero for an unbound location */
    int input_valid;
    int decode_vulkan;               /* -1 after the input mapping changes */
    uint8_t decode_modes[16];
    uint64_t decode_key;
} h5r_decl;

typedef struct h5r_shader {           /* IDirect3DVertexShader9 / PixelShader9 */
    void_com_object com;
    h5r_device *dev;
    int pixel;
    uint8_t *bytecode;
    uint32_t size;
    uint32_t major, minor;
    uint32_t id;
    const h5r_lib_shader *lib;        /* the entry without sampler types (all 2D) */
    const h5r_lib_shader *variants[8];   /* ps_1_x: entries by sampler-type map, found on demand */
    uint32_t variant_types[8];
    int variant_count;
} h5r_shader;

typedef struct h5r_query {            /* IDirect3DQuery9 */
    void_com_object com;
    h5r_device *dev;
    uint32_t type;
    int issued, ended;
    uint32_t polls;
    void *backend;
} h5r_query;

typedef struct h5r_stateblock {       /* IDirect3DStateBlock9 */
    void_com_object com;
    h5r_device *dev;
    d3d_state state;
    uint8_t rec_rs[256], rec_ss[20][14], rec_tss[8][33], rec_tex[20], rec_stream[16];
    uint8_t rec_vs_f[256], rec_ps_f[224], rec_vs_i[16], rec_ps_i[16], rec_vs_b[16], rec_ps_b[16];
    uint8_t rec_transform[512];
    int rec_viewport, rec_scissor, rec_indices, rec_decl, rec_fvf, rec_vs, rec_ps, rec_material;
    uint8_t rec_light[8], rec_clip[6];
} h5r_stateblock;

/* ------------------------------------------------------- draw packet */
typedef struct h5r_ff_key {           /* fixed-function program identity (h5r_ff.c), compared bytewise */
    uint8_t vs[64];
    uint8_t ps[96];
    uint32_t vs_hash, ps_hash;        /* 0 when that half is a shader */
} h5r_ff_key;

typedef struct h5r_target {           /* an attachment: an image, its face and level */
    h5r_image *img;
    uint32_t face, level;
} h5r_target;

typedef struct h5r_draw {
    uint32_t primitive;               /* D3DPRIMITIVETYPE */
    int indexed;
    uint32_t start;                   /* first vertex or first index */
    uint32_t count;                   /* vertices or indices */
    int32_t base_vertex;
    uint32_t min_index, num_vertices;
    int range_valid;                  /* actual index bounds checked against vertex capacity */
    unsigned geometry_class;          /* sampled eligible draw: 1 dense, 2 sparse */
    uint64_t geometry_prepare_ns;      /* sampled game-thread scan/remap cost */
    uint32_t pool_index_span;         /* original hi - lo + 1 when the tracked pool's indices were measured */
    const h5r_lib_shader *vs, *ps;    /* NULL: fixed function for that stage */
    h5r_ff_key ff;                    /* valid for the fixed-function stages */
    int alpha_func;                   /* 0 none, else D3DCMP_* applied in the pixel stage */
    float alpha_ref;
    int fog;                          /* H5R_FOG_* formula of the pixel half */
    int fog_depth;                    /* the game vertex shader writes its clip z as the fog coordinate */
    float fog_params[4], fog_color[4];
    /* DrawPrimitiveUP / DrawIndexedPrimitiveUP: host copies of the data */
    const void *up_vertices, *up_indices;
    const uint32_t *up_vertex_order;  /* sparse Vulkan upload: source vertex for each dense vertex */
    uint32_t up_stride, up_vertex_bytes, up_index_bytes;
    int up_index32;
    struct h5r_gather *gathered;      /* the kept list behind up_vertex_order and up_indices (h5r_gather.h) */
    struct h5r_shape *shape;          /* or the one that is the same at another place: its indices only */
    int up_index_placed;              /* GLES: the indices are in the stream ring already, at up_index_at */
    uint32_t up_index_at;
    /* The interface's texture filter (h5r_spec.h H5R_UI_*), and the battle transition's layers: `parts`
       draws of count / parts vertices each (one quad), part i with the step to its neighbour
       (part_blur[i]: duv = xy * uv + zw) and the uv rectangle it fades out at (part_rect[i]). */
    int ui_filter;
    int parts;
    const float (*part_blur)[4], (*part_rect)[4];
} h5r_draw;

/* ----------------------------------------------------------- backend */
enum { H5R_WRITE_PLAIN = 0, H5R_WRITE_DISCARD = 1, H5R_WRITE_NOOVERWRITE = 2 };
/* A chunk of the backends' stream rings: the most one draw's copied vertices and indices take. */
enum { H5R_STREAM_CHUNK = 2u << 20, H5R_STREAM_SLACK = 64u };

/* What the backend holds for the game (the "[h5r] mem" line every 30 s, h5r_present.c). */
typedef struct h5r_mem_stats {
    uint32_t images, buffers, versions;       /* live images; buffers and the GPU copies of them */
    uint64_t image_bytes, version_bytes;      /* their bytes (multisampled images: every sample) */
} h5r_mem_stats;
extern h5r_mem_stats h5r_mem;
/* Buffer copies (Direct3D's renaming) not read for this many frames are freed, the current one kept. */
enum { H5R_VERSION_IDLE_FRAMES = 300 };

typedef struct h5r_backend {
    const char *name;
    int (*init)(h5r_device *d);                       /* creates the context; waits for the window */
    void (*shutdown)(h5r_device *d);
    int (*image_create)(h5r_device *d, h5r_image *img);
    void (*image_destroy)(h5r_device *d, h5r_image *img);
    /* `data`: GPU-layout rows (d3d_format_convert, converted blocks) of a w x h x depth box. */
    void (*image_upload)(h5r_device *d, h5r_image *img, uint32_t face, uint32_t level, uint32_t x, uint32_t y,
        uint32_t w, uint32_t h, uint32_t depth, const void *data, uint32_t pitch, uint32_t slice);
    void (*image_mips)(h5r_device *d, h5r_image *img);
    /* A rect (x0,y0,x1,y1) of a level in the GPU layout into `out` rows of `pitch`; 0 when it cannot. */
    int (*image_read)(h5r_device *d, h5r_image *img, uint32_t face, uint32_t level, const uint32_t *rect, void *out,
        uint32_t pitch);
    void *(*buffer_create)(h5r_device *d, h5r_buffer *b);
    void (*buffer_write)(h5r_device *d, h5r_buffer *b, uint32_t offset, uint32_t size, const void *data, int mode);
    void (*buffer_destroy)(h5r_device *d, h5r_buffer *b);
    /* Clear of the bound targets: rects in render-target pixels (count 0: the viewport and scissor). */
    void (*clear)(h5r_device *d, uint32_t count, const int32_t *rects, uint32_t flags, uint32_t color, float z,
        uint32_t stencil);
    void (*draw)(h5r_device *d, const h5r_draw *draw);
    /* StretchRect: rects (x0,y0,x1,y1); `linear` D3DTEXF_LINEAR. */
    int (*blit)(h5r_device *d, const h5r_target *src, const uint32_t *sr, const h5r_target *dst, const uint32_t *dr,
        int linear);
    void (*fill)(h5r_device *d, const h5r_target *dst, const uint32_t *rect, uint32_t color);
    /* The whole of `src` into the whole of `dst` through a scene filter of the Direct3D 9 layer
       (d3d9_filter.c): 1 bicubic, 2 FSR1 EASU with optional RCAS through `tmp`, 3 single-pass SGSR 1. 0 when it cannot (the caller blits). */
    int (*filter)(h5r_device *d, h5r_image *src, h5r_image *dst, h5r_image *tmp, int mode, float con);
    void (*present)(h5r_device *d);
    void *(*query_create)(h5r_device *d, uint32_t type);
    void (*query_issue)(h5r_device *d, h5r_query *q, uint32_t flags);
    /* 1 with *value when the answer is there (occlusion: visible samples, event: 1). */
    int (*query_result)(h5r_device *d, h5r_query *q, uint32_t *value);
    void (*query_destroy)(h5r_device *d, h5r_query *q);
    void (*backbuffer)(h5r_device *d);                /* the back buffer image changed (CreateDevice, Reset) */
    /* The backend's own memory and caches for the "[h5r] mem" line. */
    void (*mem_report)(h5r_device *d, char *out, size_t cap);
    /* A depth surface's rect (x0,y0,x1,y1 from 0,0) into the whole of a single-sample depth image, scaled,
       by a pass writing the sampled depth (nearest) where blits cannot (Vulkan formats without blit
       bits, multisampled depth: sample 0); stencil is cleared. 0 when it cannot (NULL: never). */
    int (*depth_copy)(h5r_device *d, const h5r_target *src, const uint32_t *sr, h5r_image *dst, const uint32_t *dr);
    void (*finish)(h5r_device *d);                    /* waits until the GPU did everything recorded so far */
    /* Optional guest-layout upload. Success consumes input before returning (copied or finished);
     * 0 uses image_upload. Queued work must not retain image/backend/guest objects.
     * Only 2D/cube rects reach this hook; native blocks and volumes keep their existing path. */
    int (*try_image_upload_guest)(h5r_device *d, h5r_image *img, uint32_t face, uint32_t level,
        uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t *data, uint32_t pitch);
} h5r_backend;

extern const h5r_backend h5r_gles_backend;
extern const h5r_backend h5r_vulkan_backend;
int h5r_vk_prefers_pool_indices(void);
/* The programs (GLES) or pipelines (Vulkan) a later start will find: their folder, a mark of the driver they belong to, and
 * how much there is now (files, bytes). NULL: nothing is kept, or not all of what this session has built.
 * h5r_host.c asks the active backend; for android/host/map_warmup_native.c. */
const char *h5r_programs_kept(uint64_t *driver, uint64_t *amount);
const char *h5r_gl_programs_kept(uint64_t *driver, uint64_t *amount);
const char *h5r_vk_programs_kept(uint64_t *driver, uint64_t *amount);

/* ------------------------------------------------------------ device */
struct h5r_device {
    void_com_object com;
    uint32_t d3d9;                    /* parent IDirect3D9 guest object */
    uint32_t window, behavior;
    uint32_t pp[14];                  /* D3DPRESENT_PARAMETERS */
    h5r_surface *backbuffer, *auto_depth;
    h5r_surface *rt[4];
    h5r_surface *ds;
    d3d_state st;
    uint64_t constant_generation[2];  /* native constant setters/state blocks; VS, PS */
    int constants_tracked;           /* GLES installed the native setter dispatch hooks */
    h5r_stateblock *recording;
    int in_scene;
    uint32_t frame;
    uint32_t swapchain;               /* guest IDirect3DSwapChain9 */
    const h5r_backend *be;
    int backend_kind;
    d3d_device shadow;                /* what touch_render.c / main_menu.c read as g_d3d_device */
    uint16_t gamma[768];
    int gamma_set;
    uint8_t gamma_lut[1024];          /* the ramp as the present's 256x1 RGBA8 table */
    int gamma_identity;               /* the table changes nothing: the present skips it */
    uint32_t gamma_serial;            /* counts changes of the table (the backends upload it) */
    /* The interface over a smaller scene (render scale below 100 %, the old layer's ui_promote): at
       the frame's first UI quad on the back buffer the scene is scaled into a window-sized image and
       every later back-buffer draw renders there, rects scaled; the present shows it. */
    h5r_image ui_img, ui_depth, ui_tmp;  /* ui_tmp: EASU's output before RCAS */
    h5r_surface *ui_depth_source;        /* the depth surface ui_depth holds, scaled (NULL: none yet) */
    int ui_active;
    /* The battle transition's layers (h5r_blur.c): their canvas while it holds layers its target lacks,
       the region in use (target / divisor), whether the current draw renders into it; the box-filtered
       capture's mip chain; the least step spread of this frame's layer draws and of the one before. */
    h5r_image xt_canvas, xt_aa;
    h5r_image *xt_canvas_target;
    uint32_t xt_canvas_w, xt_canvas_h;
    int xt_canvas_div, xt_canvas_draw;
    uint32_t xt_spread_frame;
    float xt_spread_now, xt_spread_last;
    /* frame statistics */
    uint32_t frame_draws, frame_prims, frame_streamed;
    uint32_t frame_passes, frame_loads;    /* backend render passes begun, attachments they loaded */
    uint32_t frame_depth_drops;            /* passes whose depth was not written to memory (Vulkan) */
    uint32_t backend_draws;                /* draws the backend recorded: not those it drops (no program, no space) */
    uint64_t query_wait_ns;                /* the game's thread asleep in GetData polls */
    uint64_t query_event_polls, query_occlusion_polls;
    uint64_t query_poll_flushes, query_event_flushes;
    uint64_t gpu_ns;                       /* GPU time of the scene the backend measured (Vulkan timestamps) */
    uint64_t upload_bytes;            /* all of them; and of those: */
    uint64_t upload_texture, upload_stream;   /* texture levels, draws' streamed vertices and indices */
    uint64_t upload_pool_indices, upload_sparse_vertices, upload_sparse_indices, upload_direct_up;
    uint64_t upload_pool;                     /* the user-geometry pool's dirty pages (h5r_pool.c) */
    uint32_t pool_spans, pool_discards, pool_mismatch;
    /* Indexed pool draws measured during this frame-report window. */
    uint32_t pool_range_draws, pool_compact_draws;
    uint32_t gather_kept_draws, gather_placed_draws;   /* of the gathered draws: a kept list, vertices on the GPU too */
    uint32_t gather_twice_draws;                       /* and those that read the vertices of an earlier pass */
    uint64_t pool_input_vertices, pool_output_vertices;
};

extern h5r_device *h5r_dev;

/* h5r_objects.c */
h5r_surface *h5r_surface_new(h5r_device *d, uint32_t w, uint32_t h, uint32_t format, uint32_t usage, uint32_t pool,
    uint32_t multisample);
h5r_texture *h5r_texture_new(h5r_device *d, uint32_t rtype, uint32_t w, uint32_t h, uint32_t depth, uint32_t levels,
    uint32_t usage, uint32_t format, uint32_t pool);
uint32_t h5r_texture_wrap(h5r_texture *t);
uint32_t h5r_texture_surface(h5r_texture *t, uint32_t face, uint32_t level);
void_com_object *h5r_surface_owner(h5r_surface *s);
int h5r_surface_target(h5r_surface *s, h5r_target *out);
/* Upload a rect (x0,y0,x1,y1) of guest-layout data laid out like the whole surface. */
void h5r_surface_upload_rect(h5r_surface *s, uint32_t mem, const uint32_t *rect);
int h5r_surface_write_rgba(h5r_surface *s, const uint32_t *rect, const float *rgba);
void h5r_texture_generate_mips(h5r_texture *t);
void h5r_update_surface(h5r_surface *src, uint32_t src_rect, h5r_surface *dst, uint32_t dst_point);
void h5r_update_texture(h5r_texture *src, h5r_texture *dst);
int h5r_read_surface(h5r_surface *src, uint32_t dst_mem, uint32_t dst_pitch, uint32_t dst_format);
uint32_t h5r_buffer_create(h5r_device *d, int index, uint32_t length, uint32_t usage, uint32_t format, uint32_t pool);
/* Uploads the pending writes of the bytes [lo, hi) of a buffer a draw reads. */
void h5r_buffer_flush(h5r_buffer *b, uint32_t lo, uint32_t hi);
/* The host buffer behind a guest IDirect3DVertexBuffer9/IndexBuffer9 of this renderer (NULL otherwise). */
h5r_buffer *h5r_buffer_of(uint32_t guest);
/* Bytes [lo, hi) of the guest copy changed: their pages go to the GPU before the next draw reading them. */
void h5r_buffer_mark(h5r_buffer *b, uint32_t lo, uint32_t hi);

/* h5r_pool.c: the user-geometry pool's allocation spans (0 the per-draw gather, 2 checked draws) */
extern int h5r_pool_mode, h5r_pool_locking;
void h5r_pool_install(void);
void h5r_pool_uploaded(h5r_buffer *b, uint32_t offset, uint32_t size);
void h5r_pool_check(h5r_device *d, const h5r_draw *draw);
uint32_t h5r_decl_create(h5r_device *d, uint32_t elements, uint32_t fvf);
uint32_t h5r_shader_create(h5r_device *d, int pixel, uint32_t bytecode);
uint32_t h5r_query_create(h5r_device *d, uint32_t type);
uint32_t h5r_stateblock_create(h5r_device *d, uint32_t type);
void h5r_stateblock_capture(h5r_stateblock *sb);
uint32_t h5r_swapchain_create(h5r_device *d);
void h5r_ref_set(void **slot, void *object);
void h5r_state_release(d3d_state *state);
uint32_t h5r_bytecode_size(uint32_t va);
int h5r_is_surface(uint32_t guest);
int h5r_is_texture(uint32_t guest);

/* The swap chain's multisampling: bit n set when the backend draws n samples (its init sets it),
   and the samples of a D3DPRESENT_PARAMETERS MultiSampleType/Quality (0: single sample). */
extern uint32_t h5r_msaa_counts;
uint32_t h5r_msaa_count(uint32_t type, uint32_t quality);

/* The game's UI quads are drawing (android/host/d3d9_gl.c, its sub_00A46BC0 wrapper), and the player's
   UI filter for them (port_ui_filter: 0 nearest, 1 bilinear, 2 bicubic, 3 FSR1, 4 SGSR1; -1 for a font's glyph
   atlas with bicubic or FSR1, whose coverage keeps the original sampler). */
int d3d_gl_ui_quads_drawing(void);
int d3d_gl_ui_filter_for_draw(void);
/* h5r_draw.c: the interface over a smaller scene */
void h5r_ui_promote(h5r_device *d);
void h5r_ui_release(h5r_device *d);
int h5r_ui_redirected(const h5r_device *d);
int h5r_ui_color_pass(h5r_device *d);
/* Before a draw or clear: the bound depth surface into the interface's depth (the old layer's ui_prepare_depth). */
void h5r_ui_prepare(h5r_device *d);
/* The interface drawn so far into the back buffer (scaled down), before the back buffer is read. */
void h5r_ui_resolve(h5r_device *d);
/* StretchRect/ColorFill: the back buffer stands for the interface image, its rect (x0,y0,x1,y1) scaled. */
void h5r_ui_surface(h5r_device *d, const h5r_surface *s, h5r_target *t, uint32_t rect[4]);
/* A Direct3D rect (x, y, w, h) of the back buffer in the pixels of the target drawn now (edges scaled
   together, so neighbouring rects keep no cracks); an x0,y0,x1,y1 rect likewise. */
void h5r_scale_rect(const h5r_device *d, const uint32_t in[4], uint32_t out[4]);
void h5r_scale_edges(const h5r_device *d, int32_t rect[4]);
/* The image the present shows: the interface image while it is active, else the back buffer. */
h5r_image *h5r_present_image(h5r_device *d);
extern int h5r_present_hold;

/* h5r_blur.c: the smooth battle-entry transition (port_battle_blur) */
h5r_image *h5r_xt_target(h5r_device *d, const h5r_surface *s);    /* the backing a render target draws into */
h5r_image *h5r_xt_depth(h5r_device *d, const h5r_surface *s);     /* its depth (made on demand) */
int h5r_xt_scale(const h5r_device *d, double *x, double *y);      /* rt[0] is a backing: its scale */
void h5r_xt_drawn(h5r_device *d);                                 /* rt[0] drawn: its mips are stale */
h5r_image *h5r_xt_sample(h5r_device *d, h5r_texture *t);          /* a backed texture's image to sample */
/* The sampler states of a stage (a backing reads trilinearly with the game's addressing). */
const uint32_t *h5r_stage_states(h5r_device *d, uint32_t stage, uint32_t scratch[14]);
void h5r_xt_surface(h5r_device *d, const h5r_surface *s, h5r_target *t, uint32_t rect[4]);
void h5r_xt_draw(h5r_device *d, h5r_draw *draw, uint32_t primitive, uint32_t start, uint32_t prims, int indexed,
    int32_t base_vertex, const void *up_vertices, uint32_t up_stride, const void *up_indices, int up_index32);
void h5r_xt_draw_done(h5r_device *d);
void h5r_xt_flush(h5r_device *d);                                 /* the layers' canvas back into its target */
int h5r_xt_capture(h5r_device *d, const h5r_surface *src_surface, const h5r_target *src, const uint32_t sr[4],
    const h5r_target *dst, const uint32_t dr[4], uint32_t filter);
void h5r_xt_release_texture(h5r_device *d, h5r_texture *t);
void h5r_xt_release(h5r_device *d);

/* h5r_ui_cache.c: the filtered texels of the interface's quads that did not change (marker ui-filter-original) */
void h5r_ui_cache_written(h5r_texture *t);                        /* its texels change */
void h5r_ui_cache_forget(const h5r_texture *t);                   /* it goes away */
int h5r_ui_cache_draw(h5r_device *d, const h5r_draw *draw);       /* 1: drawn; 0: the caller draws it */
extern uint32_t h5r_ui_grid;                                 /* the vertex grid of the device, steps of a pixel */
void h5r_ui_cache_frame(h5r_device *d);                           /* before the present */
void h5r_ui_cache_release(h5r_device *d);

/* debug.homm5.h5r_keep=1: the backends keep empty memory blocks and idle buffer copies (the A/B of the
   memory return); debug.homm5.h5r_depthpass=1: the interface's depth by the depth pass even where blits work. */
extern int h5r_keep_memory, h5r_force_depth_pass;

/* h5r_draw.c: the draw packet from the device state */
void h5r_draw_primitive(h5r_device *d, uint32_t type, uint32_t start, uint32_t prims, int indexed, int32_t base_vertex,
    uint32_t min_index, uint32_t num_vertices, const void *up_vertices, uint32_t up_stride, const void *up_indices,
    int up_index32);
uint32_t h5r_prim_vertices(uint32_t type, uint32_t prims);
/* The image bound to a sampler stage (NULL: none) and its texture kind. */
h5r_image *h5r_stage_image(h5r_device *d, uint32_t stage);
/* The bound colour targets (rt[0..3], NULL entries skipped) and depth. */
int h5r_targets(h5r_device *d, h5r_target color[4], h5r_target *depth);
/* Constants of a game shader packed for its block (std140 vec4s); returns bytes. */
uint32_t h5r_pack_constants(const h5r_lib_shader *s, const d3d_state *st, uint8_t *out, uint32_t cap);
/* Vertex input decoding (h5r_spec.h H5R_DECODE_*) of an element type. */
uint8_t h5r_decode_mode(uint8_t type, int vulkan);
/* The declaration element a vertex input location reads (game shader or FF half); NULL: none. */
const d3d_vertex_element *h5r_input_element(h5r_device *d, const h5r_lib_shader *vs, uint32_t loc);
uint64_t h5r_decode_modes(h5r_device *d, const h5r_lib_shader *vs, int vulkan, uint8_t modes[16]);
/* The vertex-shader input locations of the fixed-function half (ff.vert): 0, 3, 4, 5, 6..13 */
#define H5R_FF_INPUTS 0x3FF9u
int h5r_ff_input_location(uint8_t usage, uint8_t usage_index);
/* GLSL for OpenGL ES: version, the variant #defines, the body. malloc'ed. */
char *h5r_gles_program_text(const char *body, const char *defines);
void h5r_shader_defines(char *out, size_t cap, int pixel, const uint8_t modes[16], int alpha_func, int fog, int fog_depth,
    int ui_filter);
extern int h5r_trace_frame;

/* h5r_ff.c: fixed function as the constants of shaders/ff.vert and ff.frag */
void h5r_ff_key_build(h5r_device *d, const h5r_draw *draw, h5r_ff_key *key, int need_vs, int need_ps, uint32_t fog_coord);
int h5r_ff_spec(const h5r_ff_key *key, int pixel, uint32_t *ids, int32_t *values, int cap);
int h5r_ff_valid(const h5r_ff_key *key, int pixel);
void h5r_ff_defines(const h5r_ff_key *key, int pixel, char *out, size_t cap);
typedef struct h5r_ff_uniforms {
    float world_view[16];             /* column-major for GLSL: world * view, then projection */
    float proj[16];
    float normal[12];                 /* inverse transpose of world*view (3 vec4 rows) */
    float view[16];
    float texm[8][16];
    float viewport[4];                /* x, y, w, h of the D3D viewport (for XYZRHW) */
    float material_diffuse[4], material_ambient[4], material_specular[4], material_emissive[4];
    float material_power[4];
    float global_ambient[4];
    float light_diffuse[8][4], light_specular[8][4], light_ambient[8][4];
    float light_position[8][4], light_direction[8][4];
    float light_atten[8][4];          /* att0, att1, att2, range */
    float light_spot[8][4];           /* cos(theta/2), cos(phi/2), falloff, type */
    float fog[4];
    float fog_color[4];
    float tfactor[4];
    float bumpenv[8][4];
    float alpha_ref[4];
} h5r_ff_uniforms;
void h5r_ff_uniforms_fill(h5r_device *d, const h5r_draw *draw, h5r_ff_uniforms *u);

/* The port uniform block of every program (binding 3): flip and half pixel,
 * alpha reference, fog colour, VPOS fix, fog parameters, the zoom blur of a
 * battle-transition layer (H5R_UI_ZOOM: step and faded edges). */
typedef struct h5r_port_block { float flip[4], alpha[4], fog_color[4], vpos[4], fog[4], ui_blur[4], ui_rect[4]; } h5r_port_block;
void h5r_port_block_fill(h5r_device *d, const h5r_draw *draw, float target_scale, uint32_t target_h, h5r_port_block *p);
/* The port block of part `part` of a layered draw (its zoom blur step and edges). */
void h5r_port_block_part(const h5r_draw *draw, int part, h5r_port_block *p);

/* h5r_route.c: the combat route overlay (android/host/d3d9_combat_route.inc's) over the presented
 * frame, as batches of shaders/route.vert's H5R_ROUTE block; the backend fills xform. */
typedef struct h5r_route_block {
    float corners[128][4];            /* xy: 4 corners an item, in pixels of the fitted image */
    float metrics[32][4];
    float target[4];                  /* fitted width, height, fade opacity, item count */
    float style[4], tint[4];
    float xform[2][4];                /* fitted-image pixels -> the window's clip space */
} h5r_route_block;
/* Two overlapping routes: four footprint quads, eight batches per direction and one arrow batch each. */
enum { H5R_ROUTE_BATCH = 32, H5R_ROUTE_BLOCKS = 2 * (4 + 2 * 8 + 1) };
/* The game thread's overlay packet (android_main.c void_android_combat_overlay); count 0: none. */
void h5r_combat_route(const float *route, unsigned count);
/* The route's batches for a fitted image of w x h window pixels; 0 when there is nothing to draw. */
unsigned h5r_route_blocks(float w, float h, h5r_route_block *blocks, unsigned cap);
void h5r_route_drawn(void);
/* The gamma ramp as the present's table (h5r_device.c SetGammaRamp). */
void h5r_gamma_table(h5r_device *d);

/* h5r_present.c: pacing and statistics shared by the backends */
/* Nanoseconds since the start in the backend's present and in the limiter's sleep. */
void h5r_frame_presented(h5r_device *d, const char *backend, uint64_t present_ns, uint64_t pace_ns);
/* GLES submit worker counters (cumulative). 0 when the worker is off, and on the legacy editions. */
int h5r_gles_submit_counters(uint64_t *replies, uint64_t *reply_ns, uint64_t *present_ns, uint64_t *busy_ns);
int h5r_gles_vsync_paced(const h5r_device *d, float fps, uint64_t now);
void h5r_gles_device_created(h5r_device *d);
/* Prepare while the guest machine is owned; wait consumes its retained status.
 * The caller pins the query/device across blocking_begin/end. */
typedef struct h5r_query_wait { void *event; uint64_t generation; } h5r_query_wait;
int h5r_gles_query_wait_prepare(h5r_query *q, h5r_query_wait *wait);
void h5r_gles_query_wait(h5r_query_wait *wait);
void h5r_pace_reset(void);
void h5r_pace_frame(void);
/* h5r_slots.c: a limit below the refresh rate gives every frame a refresh of its own. slot 0: none;
 * wanted 0: the limit has no slots, the backend asks and tells the compositor nothing. */
typedef struct h5r_frame_slot { int64_t slot, start, interval; int wanted; } h5r_frame_slot;
int h5r_slots_frame(void);
void h5r_slots_timer_started(void);
h5r_frame_slot h5r_slots_current(void);
void h5r_slots_reset(void);
int h5r_slots_queue(void);             /* 1: images may wait for their slot, so none may replace another */
void h5r_slots_grid(int64_t anchor, int64_t interval, int64_t latency);
void h5r_slots_done(int64_t start, int64_t slot, int64_t ready, int64_t shown);
void h5r_slots_live(int on);
#ifdef H5R_SLOTS_TRACE
typedef struct h5r_slot_trace { int64_t start, slot, queued, ready, shown, grid; } h5r_slot_trace;
void h5r_slots_trace(const h5r_slot_trace *t);
void h5r_slots_trace_write(void);
#endif
void h5r_fit(uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh, int32_t *x, int32_t *y, int32_t *w, int32_t *h);

#ifdef __cplusplus
}
#endif
#endif
