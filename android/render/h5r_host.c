/* What the rest of the host needs from a renderer, in the APK engines, which have only the native
 * renderers (Tribes of the East since 2026-11-21: "игра работает только с OpenGL ES и Vulkan"; Heroes V
 * 1.6 and Hammers of Fate 2.1 since 2026-11-22, TECHDEBT-LEGACY T20/T22). The Direct3D 9 layer on
 * OpenGL ES (d3d9_device.c, d3d9_gl.c, d3d9_resource.c, d3d9_shader.c, d3d9_ff.c, d3d9_thread.c,
 * d3d9_filter.c), the DXVK bridge (d3d9_dxvk.c) and the D3DX built on that layer (d3dx9.c) are not
 * compiled into them (tools/build_android.py OLD_RENDERER); the shell builds keep them. The three exes
 * import the same two D3DX functions and create the device with the same code (0x00A410C0); the legacy
 * engines' copies of this file name their own addresses (config/<edition>.patches.json
 * reference_addresses, tests/test_legacy_native_render.py). This file has:
 *   - d3d9.dll's Direct3DCreate9: the native renderer the launcher chose, OpenGL ES when Vulkan cannot
 *     start; no renderer: the game's own "Direct3D" error;
 *   - d3dx9_25.dll's D3DXLoadSurfaceFromMemory (the exe's only D3DX call besides the save below) and
 *     D3DXSaveTextureToFileA (unsupported, as before);
 *   - the UI-quad wrapper of 0x00A46BC0 (NATIVE_OVERRIDES): the interface's quads and their filter;
 *   - the graphics benchmark's GPU wait (0x00C308B0, NATIVE_OVERRIDES);
 *   - g_d3d_device and d3d_gl_limits (touch_render.c, main_menu.c, d3d9_format.c read them), GameActivity's
 *     nativeRenderer/nativeRendererActive, and no-ops for the layer's diagnostics and render thread. */
#include "h5r_internal.h"
#include <jni.h>

d3d_device *g_d3d_device;
d3d_gl_limits_t d3d_gl_limits;

/* ------------------------------------------------------------- d3d9.dll */
WINAPI_EXPORT("d3d9.dll", Direct3DCreate9, 1)
{
    uint32_t guest = h5r_create9(ARG(0));
    if (!guest) void_log("[d3d9] Direct3DCreate9(%u): no native renderer could start (see the [h5r] lines)", ARG(0));
    return guest;
}

WINAPI_EXPORT("d3d9.dll", D3DPERF_SetOptions, 1) { return 0; }
WINAPI_EXPORT("d3d9.dll", D3DPERF_BeginEvent, 2) { return 0; }
WINAPI_EXPORT("d3d9.dll", D3DPERF_EndEvent, 0) { return 0; }
WINAPI_EXPORT("d3d9.dll", D3DPERF_GetStatus, 0) { return 0; }

/* ---------------------------------------------------------- d3dx9_25.dll */
#define D3DX "d3dx9_25.dll"

/* Heroes calls this with A8R8G8B8, width*4 pitch, no palette or colour key and FILTER_NONE (d3dx9.c's
 * implementation, the native renderer's branch only): the source rect decoded to RGBA floats, cut or
 * scaled to the destination rect, written by the renderer (h5r_d3dx_load_surface). */
WINAPI_EXPORT(D3DX, D3DXLoadSurfaceFromMemory, 10)
{
    if (!ARG(0) || !ARG(3) || !ARG(7) || !void_vm_readable(ARG(0), 8) ||
        !void_vm_readable(ARG(7), 16) || (ARG(2) && !void_vm_readable(ARG(2), 16)))
        return D3DERR_INVALIDCALL;
    uint32_t dst_w, dst_h, dst_format;
    if (h5r_d3dx_load_surface(ARG(0), NULL, NULL, &dst_w, &dst_h, &dst_format) != 0) return D3DERR_INVALIDCALL;
    const d3d_format *dst_fmt = d3d_format_find(dst_format);
    if (ARG(4) == 40 || ARG(4) == 41 || dst_format == 40 || dst_format == 41) return E_NOTIMPL_;
    const d3d_format *src = d3d_format_find(ARG(4));
    if (!src || !src->bits || src->depth || !dst_fmt || !dst_fmt->bits || dst_fmt->depth) return D3DERR_INVALIDCALL;
    if (dst_fmt->block_bytes) return E_NOTIMPL_;
    uint32_t sr[4], dr[4] = {0, 0, dst_w, dst_h};
    for (uint32_t i = 0; i < 4; ++i) {
        sr[i] = MEM32(ARG(7) + 4 * i);
        if (ARG(2)) dr[i] = MEM32(ARG(2) + 4 * i);
        if (sr[i] > INT32_MAX || dr[i] > INT32_MAX) return D3DERR_INVALIDCALL;
    }
    if (sr[2] <= sr[0] || sr[3] <= sr[1] || dr[2] <= dr[0] || dr[3] <= dr[1] || dr[2] > dst_w || dr[3] > dst_h)
        return D3DERR_INVALIDCALL;
    uint32_t sw = sr[2] - sr[0], sh = sr[3] - sr[1], dw = dr[2] - dr[0], dh = dr[3] - dr[1];
    uint32_t filter = ARG(8);
    if (filter != 1 && filter != 2 && filter != 5) return E_NOTIMPL_;     /* NONE, POINT, 2x BOX */
    if (filter == 5 && (sw != 2ull * dw || sh != 2ull * dh)) return E_NOTIMPL_;
    uint32_t bx = src->block_bytes ? sr[0] & ~3u : sr[0], by = src->block_bytes ? sr[1] & ~3u : sr[1];
    uint32_t bw = src->block_bytes ? ((sr[2] + 3) & ~3u) - bx : sw;
    uint32_t bh = src->block_bytes ? ((sr[3] + 3) & ~3u) - by : sh;
    uint64_t row_bytes = src->block_bytes ? ((uint64_t)sr[2] + 3) / 4 * src->block_bytes : (uint64_t)sr[2] * (src->bits / 8);
    uint64_t rows = src->block_bytes ? ((uint64_t)sr[3] + 3) / 4 : sr[3];
    uint64_t span = (rows - 1) * ARG(5) + row_bytes;
    if (ARG(5) < row_bytes || span > UINT32_MAX || !void_vm_readable(ARG(3), (uint32_t)span)) return D3DERR_INVALIDCALL;
    if ((uint64_t)bw * bh > SIZE_MAX / 16 || (uint64_t)bw * bh > UINT32_MAX ||
        (uint64_t)dw * dh > SIZE_MAX / 16 || (uint64_t)dw * dh > UINT32_MAX)
        return E_OUTOFMEMORY_;
    uint64_t offset = src->block_bytes ? (uint64_t)(by / 4) * ARG(5) + (bx / 4) * src->block_bytes
                                      : (uint64_t)by * ARG(5) + bx * (src->bits / 8);
    float *pixels = (float *)malloc((size_t)bw * bh * 16);
    if (!pixels) return E_OUTOFMEMORY_;
    d3d_format_decode(src, (const uint8_t *)GPTR(ARG(3)) + offset, bw, bh, ARG(5), pixels);
    if (bw != sw || bh != sh)
        for (uint32_t y = 0; y < sh; ++y)
            memmove(pixels + (size_t)y * sw * 4, pixels + ((size_t)(sr[1] - by + y) * bw + sr[0] - bx) * 4, (size_t)sw * 16);
    if (ARG(9))
        for (uint64_t i = 0; i < (uint64_t)sw * sh; ++i) {
            uint32_t color;
            d3d_format_encode(21, pixels + i * 4, 1, (uint8_t *)&color);
            if (color == ARG(9)) memset(pixels + i * 4, 0, 16);
        }
    if (sw != dw || sh != dh) {
        float *scaled = (float *)calloc((size_t)dw * dh, 16);
        if (!scaled) { free(pixels); return E_OUTOFMEMORY_; }
        if (filter == 1) {
            uint32_t w = sw < dw ? sw : dw, h = sh < dh ? sh : dh;
            for (uint32_t y = 0; y < h; ++y) memcpy(scaled + (size_t)y * dw * 4, pixels + (size_t)y * sw * 4, (size_t)w * 16);
        } else if (filter == 2) {
            for (uint32_t y = 0; y < dh; ++y) {
                uint32_t sy = (uint32_t)(((2ull * y + 1) * sh) / (2ull * dh));
                for (uint32_t x = 0; x < dw; ++x) {
                    uint32_t sx = (uint32_t)(((2ull * x + 1) * sw) / (2ull * dw));
                    memcpy(scaled + ((size_t)y * dw + x) * 4, pixels + ((size_t)sy * sw + sx) * 4, 16);
                }
            }
        } else d3d_rgba_resample(pixels, sw, sh, scaled, dw, dh);
        free(pixels);
        pixels = scaled;
    }
    int ok = h5r_d3dx_load_surface(ARG(0), dr, pixels, &dst_w, &dst_h, &dst_format) == 1;
    free(pixels);
    return ok ? D3D_OK : D3DERR_INVALIDCALL;
}

/* The options' screenshot of a saved game's thumbnail went through it on the PC; d3dx9.c never had it. */
WINAPI_EXPORT(D3DX, D3DXSaveTextureToFileA, 4)
{
    void_log("[d3dx] D3DXSaveTextureToFileA is not available (caller %08X)", g_cur_func);
    return E_NOTIMPL_;
}

/* ------------------------------------------------------------ UI quads */
/* The game's C2DQuadsRenderer flush (0x00A46BC0) draws the interface's quads: the native renderers draw
 * them over the scaled scene at the window's resolution, with the player's interface filter, except a
 * font's glyph atlas under bicubic or FSR1 (d3d9_gl.c's code, unchanged). */
static int ui_quad_depth;
static uint32_t ui_quad_renderer;

/* CTextLocaleInfo owns the active fonts and their cached glyph atlases. */
static int ui_font_batch(uint32_t renderer)
{
    if (!renderer || !void_vm_readable(renderer, 0xE8)) return 0;
    uint32_t texture = MEM32(renderer + 0xE4);
    const uint32_t registry = 0x01022BB8u;
    if (!texture || !void_vm_readable(registry, 8)) return 0;
    const uint32_t locale_key = 0x2016EB40u;
    uint32_t buckets = MEM32(registry), end = MEM32(registry + 4);
    if (end <= buckets || (end - buckets) % 4) return 0;
    uint32_t slot = buckets + 4 * (locale_key % ((end - buckets) / 4));
    if (!void_vm_readable(slot, 4)) return 0;
    uint32_t node = MEM32(slot);
    while (node && void_vm_readable(node, 12) && MEM32(node + 4) != locale_key) node = MEM32(node);
    if (!node || !void_vm_readable(node, 12)) return 0;
    uint32_t locale = MEM32(node + 8);
    if (!locale || !void_vm_readable(locale, 28) || MEM32(locale) != 0x00E6F67Cu) return 0;
    uint32_t begin = MEM32(locale + 20);
    end = MEM32(locale + 24);
    if (end <= begin || (end - begin) % 4 || !void_vm_readable(begin, end - begin)) return 0;
    for (uint32_t entry = begin; entry < end; entry += 4) {
        uint32_t font = MEM32(entry);
        if (!font || !void_vm_readable(font, 32)) continue;
        uint32_t atlas = MEM32(font + 28);              /* CFontInfo::cached CFileTexture */
        if (atlas && void_vm_readable(atlas, 24) && MEM32(atlas + 20) == texture) return 1;
    }
    return 0;
}

void sub_00A46BC0_lifted(void);
void sub_00A46BC0(void)
{
    uint32_t previous_renderer = ui_quad_renderer;
    ui_quad_renderer = g_ecx;
    ++ui_quad_depth;
    sub_00A46BC0_lifted();
    --ui_quad_depth;
    ui_quad_renderer = previous_renderer;
}

int d3d_gl_ui_quads_drawing(void) { return ui_quad_depth != 0; }

int d3d_gl_ui_filter_for_draw(void)
{
    int filter = void_port_filter(1);
    /* Preserve glyph coverage with the original sampler when using cubic or EASU. */
    if (filter > 1 && ui_font_batch(ui_quad_renderer)) return -1;
    return filter;
}

/* ------------------------------------------------------------ benchmark */
/* The hardware benchmark's vertex-buffer Lock/Unlock trick waits for the GPU on Direct3D 9; here it
 * waits for everything recorded so far (the renderer's finish). */
void sub_00C308B0(void)
{
    h5r_finish();
    g_eax = D3D_OK;
    g_esp += 4;
}

/* ------------------------------------------------- the layer's other services */
/* The combat route reaches the native renderers through h5r_combat_route (android_main.c calls both). */
void d3d_gl_combat_route(const float *route, unsigned count) { (void)route; (void)count; }
/* main_menu.c fills the old layer's back buffer only when the device has one; the native shadow has none. */
void d3d_gl_fill(d3d_surface *dst, const uint32_t *r, uint32_t color) { (void)dst; (void)r; (void)color; }
/* script.c's "trace": the next frame's draws in homm5.log (as debug.homm5.trace). */
void d3d_request_trace(void) { h5r_trace_frame = 1; }
void d3d_request_frame_dump(void) { void_log("[h5r] frame dump: not available on the native renderers"); }
void d3d_request_depth_trace(void) { void_log("[h5r] depth trace: not available on the native renderers"); }
/* perf_diag.c's render-thread line: there is no render thread. */
void d3d_rt_affinity(int *rc, int *err, const char **policy, int *early, int *tid)
{
    *rc = 0; *err = 0; *policy = "none"; *early = 0; *tid = 0;
}
void d3d_rt_thread_cleanup(void) {}
/* main.c's command-line self-test of the GLES device's lifecycle (the shell build's). */
void d3d_device_lifecycle_selftest(void) {}

/* ------------------------------------------------------------------ JNI */
/* GameActivity's modes (nativeRenderer): 3 native OpenGL ES, 4 native Vulkan; DXVK's 1 and 2 and the
 * old layer's 0 render with native OpenGL ES here. */
JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeRenderer(JNIEnv *env, jclass type, jint mode,
    jstring library_dir, jstring cache)
{
    (void)type; (void)cache;
    const char *f = library_dir ? (*env)->GetStringUTFChars(env, library_dir, NULL) : NULL;
    h5r_select(mode == 4 ? H5R_BACKEND_VULKAN : H5R_BACKEND_GLES, f);
    if (f) (*env)->ReleaseStringUTFChars(env, library_dir, f);
}

/* GameActivity's Vulkan driver of this start (VulkanDrivers.kind): 0 the system's, 1 Turnip, 2 PanVK,
 * and the folder with adrenotools, its hooks and the port's drivers (h5r_vk_loader.c). */
void h5r_vk_select_driver(int kind, const char *directory);
JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeVulkanDriver(JNIEnv *env, jclass type, jint kind,
    jstring directory)
{
    (void)type;
    const char *f = directory ? (*env)->GetStringUTFChars(env, directory, NULL) : NULL;
    h5r_vk_select_driver(kind, f);
    if (f) (*env)->ReleaseStringUTFChars(env, directory, f);
}

const char *h5r_programs_kept(uint64_t *driver, uint64_t *amount)
{
    const int backend = h5r_active_backend();
    return backend == H5R_BACKEND_VULKAN ? h5r_vk_programs_kept(driver, amount) : backend == H5R_BACKEND_GLES ? h5r_gl_programs_kept(driver, amount) : NULL;
}

JNIEXPORT jint JNICALL Java_org_homm5_port_GameActivity_nativeRendererActive(JNIEnv *env, jclass type)
{
    (void)env; (void)type;
    int backend = h5r_active_backend();
    return backend == H5R_BACKEND_VULKAN ? 4 : backend == H5R_BACKEND_GLES ? 3 : -1;
}
