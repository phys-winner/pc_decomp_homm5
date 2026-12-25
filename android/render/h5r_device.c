#include "../host/port_adpf.h"
/* IDirect3D9 and IDirect3DDevice9 of the native renderers.
 *
 * The launcher's renderer, "gles" or "vulkan" (GameActivity.nativeRenderer,
 * modes 3 and 4, every edition) selects a backend before the engine starts;
 * Direct3DCreate9 (h5r_host.c) then hands the game this IDirect3D9.
 * The device keeps Direct3D's state exactly as the Direct3D 9 -> GLES layer
 * does (d3d9_device.c) and draws through the selected backend. Around a frame
 * it does what the host expects of a device that is not the GLES layer's
 * (as d3d9_dxvk.c): the creating thread's x87 precision, a shadow d3d_device
 * for touch_render.c and main_menu.c, the touch frame pump at the engine's
 * BeginScene, the frame limit (port_fps_limit), the frame monitor, a frame
 * statistics line. */
#include "h5r_internal.h"
#include "../host/audio_native.h"
#include <sys/system_properties.h>
#include "../host/input.h"
#include "../host/touch.h"
#include "../host/perf_diag.h"
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <time.h>

h5r_device *h5r_dev;
static int selected;                 /* H5R_BACKEND_*: the launcher's choice */
static int backend_ready;            /* the backend's context exists (kept for the process) */
static int backend_failed;
extern int void_android_display_size(int *w, int *h) __attribute__((weak));
extern void void_android_display_refresh(void) __attribute__((weak));
void void_android_window_ack(uint32_t serial);
void *void_android_window_current(uint32_t *serial, int wait);

uint64_t h5r_now_ns(void) { return void_perf_now_ns(); }

/* GameActivity -> d3d9_dxvk.c's JNI: 1 OpenGL ES, 2 Vulkan; the folder of the shader library. */
void h5r_select(int backend, const char *shaders)
{
    if (backend != H5R_BACKEND_GLES && backend != H5R_BACKEND_VULKAN) return;
    selected = backend;
    h5r_lib_set_folder(shaders);
}

int h5r_selected_backend(void) { return backend_failed ? 0 : selected; }
const char *h5r_backend_name(int backend)
{
    return backend == H5R_BACKEND_VULKAN ? "native Vulkan" : backend == H5R_BACKEND_GLES ? "native OpenGL ES" : "none";
}

/* ================================================================ caps */
/* What Direct3D 9 answered on the Windows PC (NVIDIA GeForce RTX 4060), as
 * d3d9_device.c gives the GLES layer; limits follow the backend's device. */
static const char pc_caps_hex[] =
    "010000000000000000000200000002E0A00300000F00008001000000F0BE1B00F2CE2F0091217307FF000000FF3F0000FF3F0000FF000000"
    "08420800C5EC01000007030300030303000303033F0000003F0000001F000000004000000040000000080000002000000040000010000000"
    "F902155020BCBECC20BCBECC20BCBE4C20BCBE4C00000000FF01000008001800FFFFFE0308000000080000003B0100000800000008000000"
    "040000000000000000000046FFFFFF00FFFFFF0010000000FF0000000003FEFF000100000003FFFF00E07F47510000000000000000000000"
    "0000000000000000020000000F0300000400000000030003010000001800000020000000040000001F000000180000002000000004000000"
    "0002000000070303FFFF0000FFFF00000010000000100000";

static int hex_digit(char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; }

static void fill_caps(uint32_t out)
{
    size_t n = strlen(pc_caps_hex) / 2;
    for (size_t i = 0; i < n && i < 304; ++i)
        MEM8(out + (uint32_t)i) = (uint8_t)(hex_digit(pc_caps_hex[2 * i]) * 16 + hex_digit(pc_caps_hex[2 * i + 1]));
    uint32_t tex = d3d_gl_limits.max_texture ? d3d_gl_limits.max_texture : 8192;
    uint32_t vol = d3d_gl_limits.max_3d_texture ? d3d_gl_limits.max_3d_texture : 2048;
    uint32_t aniso = d3d_gl_limits.max_anisotropy > 0.0f ? (uint32_t)d3d_gl_limits.max_anisotropy : 16;
    if (MEM32(out + 88) > tex) MEM32(out + 88) = tex;
    if (MEM32(out + 92) > tex) MEM32(out + 92) = tex;
    if (MEM32(out + 96) > vol) MEM32(out + 96) = vol;
    if (MEM32(out + 104) > tex) MEM32(out + 104) = tex;
    if (MEM32(out + 108) > aniso) MEM32(out + 108) = aniso;
    if (MEM32(out + 260) > 1) MEM32(out + 260) = 1;        /* NumSimultaneousRTs: one colour target */
}

static const uint32_t modes[][2] = {
    {640, 480}, {800, 600}, {1024, 768}, {1152, 864}, {1280, 720}, {1280, 768}, {1280, 800}, {1280, 960},
    {1280, 1024}, {1360, 768}, {1366, 768}, {1440, 900}, {1560, 720}, {1600, 900}, {1600, 1200}, {1680, 1050},
    {1920, 1080}, {2340, 1080},
};
#define MODE_COUNT (sizeof modes / sizeof modes[0])

static int adapter_display_size(uint32_t size[2])
{
    int w = 0, h = 0;
    if (!void_android_display_size || !void_android_display_size(&w, &h)) void_input_screen_size(&w, &h);
    uint32_t limit = d3d_gl_limits.max_texture ? d3d_gl_limits.max_texture : 8192;
    if (w <= 0 || h <= 0 || (uint32_t)w > limit || (uint32_t)h > limit) return 0;
    size[0] = (uint32_t)w; size[1] = (uint32_t)h;
    return 1;
}

static int extra_display_mode(uint32_t size[2])
{
    if (!adapter_display_size(size)) return 0;
    for (unsigned i = 0; i < MODE_COUNT; ++i) if (modes[i][0] == size[0] && modes[i][1] == size[1]) return 0;
    return 1;
}

static int mode_format_ok(uint32_t format) { return format == 22 || format == 23; }

/* The PC's CheckDeviceFormat answers, restricted to what the backends store. */
static int format_supported(uint32_t usage, uint32_t rtype, uint32_t format)
{
    const d3d_format *f = d3d_format_find(format);
    if (!f) return 0;
    uint32_t base = usage & 0xFFFFu;
    if (rtype == D3DRTYPE_VERTEXBUFFER || rtype == D3DRTYPE_INDEXBUFFER) return 0;
    if (base & D3DUSAGE_DEPTHSTENCIL) {
        if (!f->depth) return 0;
        if (rtype == D3DRTYPE_SURFACE) return 1;
        return 0;                                    /* no depth textures: the game draws its shadows in colour */
    }
    if (f->depth) return 0;
    if (base & D3DUSAGE_RENDERTARGET) {
        if (!f->render_target || format == FOURCC('N','U','L','L')) return 0;
        return 1;
    }
    if (rtype == D3DRTYPE_VOLUMETEXTURE && f->block_bytes) return 1;
    if (usage & 0x00100000u) return 0;                                /* QUERY_VERTEXTEXTURE */
    if (usage & 0x00080000u) return !f->depth;                        /* POSTPIXELSHADER_BLENDING */
    if (usage & 0x00020000u)                                          /* QUERY_FILTER */
        return !(format == 114 || format == 115 || format == 116 || format == 34 || format == 36 || format == 81);
    if (usage & 0x00040000u) return 0;                                /* QUERY_SRGBREAD */
    if (usage & 0x00010000u) return 0;                                /* QUERY_SRGBWRITE */
    return format != FOURCC('N','U','L','L');
}

/* ============================================================ IDirect3D9 */
typedef struct { void_com_object com; } d3d9_t;

COM_METHOD(d3d9, QueryInterface, 3)
{
    d3d9_t *d = (d3d9_t *)void_com_host(THIS_);
    if (void_guid_equal(ARG(1), IID_IDirect3D9) || void_guid_equal(ARG(1), IID_IUnknown)) {
        void_com_addref(&d->com);
        MEM32(ARG(2)) = THIS_;
        return 0;
    }
    MEM32(ARG(2)) = 0;
    return E_NOINTERFACE_;
}
COM_METHOD(d3d9, AddRef, 1) { return void_com_addref((void_com_object *)void_com_host(THIS_)); }
COM_METHOD(d3d9, Release, 1) { return void_com_release((void_com_object *)void_com_host(THIS_)); }
COM_METHOD(d3d9, RegisterSoftwareDevice, 2) { return D3DERR_INVALIDCALL; }
COM_METHOD(d3d9, GetAdapterCount, 1) { return 1; }
COM_METHOD(d3d9, GetAdapterIdentifier, 4)
{
    if (ARG(1)) return D3DERR_INVALIDCALL;
    uint32_t out = ARG(3);
    memset(GPTR(out), 0, 1100);
    void_utf8_to_ga("nvldumd.dll", out, 512);
    void_utf8_to_ga("NVIDIA GeForce RTX 4060", out + 512, 512);
    void_utf8_to_ga("\\\\.\\DISPLAY1", out + 1024, 32);
    MEM32(out + 1056) = 0x0010069Cu; MEM32(out + 1060) = 0x00200000u;
    MEM32(out + 1064) = 0x10DE; MEM32(out + 1068) = 0x2882; MEM32(out + 1072) = 0x51611462u; MEM32(out + 1076) = 161;
    return D3D_OK;
}
COM_METHOD(d3d9, GetAdapterModeCount, 3)
{
    uint32_t native[2];
    return !ARG(1) && mode_format_ok(ARG(2)) ? (uint32_t)MODE_COUNT + (uint32_t)extra_display_mode(native) : 0;
}
COM_METHOD(d3d9, EnumAdapterModes, 5)
{
    uint32_t format = ARG(2), index = ARG(3), out = ARG(4);
    if (ARG(1) || !mode_format_ok(format) || index > MODE_COUNT) return D3DERR_INVALIDCALL;
    uint32_t native[2];
    const uint32_t *size = index < MODE_COUNT ? modes[index] : extra_display_mode(native) ? native : NULL;
    if (!size) return D3DERR_INVALIDCALL;
    MEM32(out) = size[0]; MEM32(out + 4) = size[1]; MEM32(out + 8) = 60; MEM32(out + 12) = format;
    return D3D_OK;
}
COM_METHOD(d3d9, GetAdapterDisplayMode, 3)
{
    uint32_t size[2];
    if (ARG(1) || !adapter_display_size(size)) return D3DERR_INVALIDCALL;
    uint32_t out = ARG(2);
    MEM32(out) = size[0]; MEM32(out + 4) = size[1]; MEM32(out + 8) = 60; MEM32(out + 12) = 22;
    return D3D_OK;
}
COM_METHOD(d3d9, CheckDeviceType, 6)
{
    uint32_t adapter_format = ARG(3), back = ARG(4);
    return (adapter_format == 22 || adapter_format == 23) && (back == 21 || back == 22 || back == 23 || back == 0)
        ? D3D_OK : D3DERR_NOTAVAILABLE;
}
COM_METHOD(d3d9, CheckDeviceFormat, 7)
{
    uint32_t usage = ARG(4), rtype = ARG(5), format = ARG(6);
    int ok = format_supported(usage, rtype, format);
    VLOG("[h5r] CheckDeviceFormat(usage %08X, rtype %u, format %u) = %s", usage, rtype, format, ok ? "OK" : "NOTAVAILABLE");
    if (ok && (usage & D3DUSAGE_AUTOGENMIPMAP)) {
        const d3d_format *f = d3d_format_find(format);
        if (f && (f->block_bytes || f->conv != CONV_NONE)) return D3DOK_NOAUTOGEN;
    }
    return ok ? D3D_OK : D3DERR_NOTAVAILABLE;
}
/* The swap chain's multisampling, answered as the Direct3D 9 layer does (d3d9_device.c,
   d3d_gl_msaa_levels/count): the game's FSAA option (0x00A3F980) asks for
   D3DMULTISAMPLE_NONMASKABLE at quality min(levels, gfx_fsaa) - 1, and there are 4 levels when 4x
   works (levels 0..2 draw 2x, 3 draws 4x), 2 with only 2x. */
uint32_t h5r_msaa_counts;

static uint32_t msaa_levels(void)
{
    return (h5r_msaa_counts & (1u << 4)) ? 4u : (h5r_msaa_counts & (1u << 2)) ? 2u : 0u;
}

uint32_t h5r_msaa_count(uint32_t type, uint32_t quality)
{
    if (type == 1) {
        uint32_t levels = msaa_levels();
        if (!levels || quality >= levels) return 0;
        return quality >= 3 && (h5r_msaa_counts & (1u << 4)) ? 4u : 2u;
    }
    return type >= 2 && type <= 16 && (h5r_msaa_counts & (1u << type)) ? type : 0u;
}

COM_METHOD(d3d9, CheckDeviceMultiSampleType, 7)
{
    uint32_t format = ARG(3), type = ARG(5), quality = ARG(6);
    if (type == 0) { if (quality) MEM32(quality) = 1; return D3D_OK; }
    /* Only the swap chain multisamples: 8-bit colour and depth-stencil formats. */
    const d3d_format *f = d3d_format_find(format);
    int drawable = f && !f->is_float && !f->block_bytes && (f->depth || (f->render_target && f->bits == 32));
    uint32_t levels = type == 1 ? msaa_levels() : h5r_msaa_count(type, 0) ? 1u : 0u;
    if (quality) MEM32(quality) = drawable ? levels : 0;
    return drawable && levels ? D3D_OK : D3DERR_NOTAVAILABLE;
}
COM_METHOD(d3d9, CheckDepthStencilMatch, 6) { return D3D_OK; }
COM_METHOD(d3d9, CheckDeviceFormatConversion, 5) { return D3D_OK; }
COM_METHOD(d3d9, GetDeviceCaps, 4) { fill_caps(ARG(3)); return D3D_OK; }
COM_METHOD(d3d9, GetAdapterMonitor, 2) { return 0x00070001u; }

static uint32_t device_create(uint32_t d3d9, uint32_t window, uint32_t behavior, uint32_t pp, uint32_t *out);
COM_METHOD(d3d9, CreateDevice, 7)
{
    uint32_t out = 0;
    uint32_t hr = device_create(THIS_, ARG(3), ARG(4), ARG(5), &out);
    MEM32(ARG(6)) = out;
    return hr;
}

static const void_fn d3d9_methods[] = {
    d3d9_QueryInterface, d3d9_AddRef, d3d9_Release, d3d9_RegisterSoftwareDevice, d3d9_GetAdapterCount,
    d3d9_GetAdapterIdentifier, d3d9_GetAdapterModeCount, d3d9_EnumAdapterModes, d3d9_GetAdapterDisplayMode,
    d3d9_CheckDeviceType, d3d9_CheckDeviceFormat, d3d9_CheckDeviceMultiSampleType, d3d9_CheckDepthStencilMatch,
    d3d9_CheckDeviceFormatConversion, d3d9_GetDeviceCaps, d3d9_GetAdapterMonitor, d3d9_CreateDevice,
};
static void_com_class d3d9_class = { "IDirect3D9 (native)", 17, d3d9_methods, 0 };

/* The backend's context, made once for the process (the game creates its
 * device twice at start and Resets it for the render scale). It starts with
 * Direct3DCreate9 (h5r_host.c): the launcher's Vulkan or OpenGL ES, the only renderers of this
 * engine. One that cannot start stops this start (the launcher's renderer failure policy,
 * h5r_journal.c): the other backend never takes its place. */
static const h5r_backend *chosen_backend(void)
{
    return selected == H5R_BACKEND_VULKAN ? &h5r_vulkan_backend : &h5r_gles_backend;
}

int h5r_keep_memory, h5r_force_depth_pass;

static int debug_flag(const char *name)
{
    char v[92] = "";
    __system_property_get(name, v);
    return v[0] == '1';
}

static int backend_start(void)
{
    if (backend_ready) return 1;
    if (backend_failed) return 0;
    h5r_keep_memory = debug_flag("debug.homm5.h5r_keep");
    h5r_force_depth_pass = debug_flag("debug.homm5.h5r_depthpass");
    if (h5r_keep_memory || h5r_force_depth_pass)
        H5R_LOG("debug: keep memory %d, depth pass %d", h5r_keep_memory, h5r_force_depth_pass);
    if (selected != H5R_BACKEND_VULKAN) selected = H5R_BACKEND_GLES;
    const h5r_backend *be = chosen_backend();
    uint64_t start = h5r_now_ns();
    if (h5r_renderer_qa_start()) h5r_start_error("QA debug.homm5.renderer_fail: %s did not start", be->name);
    else if (!h5r_lib_load() && selected == H5R_BACKEND_VULKAN) h5r_start_error("%s needs the shader library", be->name);
    else if (be->init(NULL)) {
        backend_ready = 1;
        H5R_LOG("%s backend ready in %.0f ms", be->name, (double)(h5r_now_ns() - start) / 1e6);
        return 1;
    } else h5r_start_error("%s could not start", be->name);
    backend_failed = 1;
    H5R_LOG("%s: %s", be->name, h5r_start_error_text());
    h5r_renderer_failed(0, h5r_start_error_text());
}

void h5r_finish(void)
{
    if (h5r_dev && backend_ready && h5r_dev->be->finish) h5r_dev->be->finish(h5r_dev);
}

uint32_t h5r_create9(uint32_t sdk)
{
    if (!backend_start()) return 0;
    h5r_pool_install();
    d3d9_t *d = (d3d9_t *)calloc(1, sizeof *d);
    uint32_t guest = void_com_wrap(&d->com, &d3d9_class, 0);
    void_log("[d3d9] renderer=%s Direct3DCreate9(%u) = %08X", h5r_backend_name(selected), sdk, guest);
    return guest;
}

/* The mode a session renders with: 1 native OpenGL ES, 2 native Vulkan, 0 none (the launcher's JNI asks). */
int h5r_active_backend(void) { return backend_ready ? selected : 0; }

/* ===================================================== device: defaults */
static uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

static void default_state(h5r_device *dev, d3d_state *s)
{
    memset(s, 0, sizeof *s);
    uint32_t *rs = s->rs;
    rs[7] = dev->pp[9] ? 1 : 0;   /* ZENABLE follows EnableAutoDepthStencil */
    rs[8] = 3; rs[9] = 2; rs[14] = 1; rs[16] = 1; rs[19] = 2; rs[20] = 1; rs[22] = 3; rs[23] = 4;
    rs[25] = 8; rs[37] = f2u(1.0f); rs[38] = f2u(1.0f);
    rs[53] = rs[54] = rs[55] = 1; rs[56] = 8; rs[58] = rs[59] = 0xFFFFFFFFu; rs[60] = 0xFFFFFFFFu;
    rs[136] = 1; rs[137] = 1; rs[141] = 1; rs[142] = 1; rs[145] = 1; rs[146] = 2;
    rs[154] = f2u(1.0f); rs[155] = f2u(1.0f); rs[158] = f2u(1.0f); rs[161] = 1; rs[162] = 0xFFFFFFFFu;
    rs[165] = 0xBAADCAFEu; rs[166] = f2u(64.0f); rs[168] = 0xF; rs[171] = 1; rs[172] = 3; rs[173] = 1;
    rs[178] = f2u(1.0f); rs[179] = f2u(1.0f); rs[182] = f2u(1.0f);
    rs[186] = rs[187] = rs[188] = 1; rs[189] = 8; rs[190] = rs[191] = rs[192] = 0xF; rs[193] = 0xFFFFFFFFu;
    rs[207] = 2; rs[208] = 1; rs[209] = 1;
    for (int i = 0; i < 20; ++i) {
        s->ss[i][1] = s->ss[i][2] = s->ss[i][3] = 1;
        s->ss[i][5] = s->ss[i][6] = 1;
        s->ss[i][10] = 1;
    }
    for (int i = 0; i < 8; ++i) {
        s->tss[i][1] = i ? 1 : 4;
        s->tss[i][2] = 2; s->tss[i][3] = 1;
        s->tss[i][4] = i ? 1 : 2;
        s->tss[i][5] = 2; s->tss[i][6] = 1;
        s->tss[i][11] = (uint32_t)i;
        s->tss[i][26] = s->tss[i][27] = s->tss[i][28] = 1;
    }
    for (int t = 0; t < 512; ++t) for (int k = 0; k < 4; ++k) s->transforms[t][k * 5] = 1.0f;
    for (int i = 0; i < 16; ++i) s->stream_freq[i] = 1;
}

static void set_default_viewport(h5r_device *dev, h5r_surface *rt)
{
    dev->st.viewport[0] = dev->st.viewport[1] = 0;
    dev->st.viewport[2] = rt ? rt->width : 1;
    dev->st.viewport[3] = rt ? rt->height : 1;
    dev->st.viewport_z[0] = 0.0f;
    dev->st.viewport_z[1] = 1.0f;
    dev->st.scissor[0] = dev->st.scissor[1] = 0;
    dev->st.scissor[2] = rt ? rt->width : 1;
    dev->st.scissor[3] = rt ? rt->height : 1;
}

/* Render target and depth slots hold a reference on the surface's owner. */
static int bind_surface(h5r_surface **slot, h5r_surface *s)
{
    if (*slot == s) return 0;
    if (s) void_com_addref(h5r_surface_owner(s));
    if (*slot) void_com_release(h5r_surface_owner(*slot));
    *slot = s;
    return 1;
}

static void shadow_sync(h5r_device *dev)
{
    d3d_device *s = &dev->shadow;
    s->com.guest = dev->com.guest;
    s->window = dev->window;
    memcpy(s->pp, dev->pp, sizeof s->pp);
    s->in_scene = dev->in_scene;
    s->recording = dev->recording ? (d3d_stateblock *)(void *)dev->recording : NULL;
    s->frame = dev->frame;
}

static void make_backbuffer(h5r_device *dev)
{
    uint32_t w = dev->pp[0], h = dev->pp[1];
    if (!w || !h) {
        int ww, hh;
        void_window_client_size(dev->window, &ww, &hh);
        w = ww > 0 ? (uint32_t)ww : 1280;
        h = hh > 0 ? (uint32_t)hh : 720;
        dev->pp[0] = w; dev->pp[1] = h;
    }
    uint32_t format = dev->pp[2] ? dev->pp[2] : 22;
    h5r_ui_release(dev);
    h5r_xt_release(dev);
    /* D3DPRESENT_PARAMETERS MultiSampleType/Quality: the swap chain's colour and depth draw multisampled
       and the back buffer holds their resolved colour; every other target stays single sample. */
    uint32_t samples = h5r_msaa_count(dev->pp[4], dev->pp[5]);
    if (dev->pp[4]) H5R_LOG("multisample type %u quality %u: %u samples", dev->pp[4], dev->pp[5], samples ? samples : 1u);
    h5r_surface *color, *depth;
    for (;;) {
        color = h5r_surface_new(dev, w, h, format, D3DUSAGE_RENDERTARGET, D3DPOOL_DEFAULT, samples);
        depth = dev->pp[9] ? h5r_surface_new(dev, w, h, dev->pp[10], D3DUSAGE_DEPTHSTENCIL, D3DPOOL_DEFAULT, samples) : NULL;
        if (color && color->has_gpu && (!dev->pp[9] || (depth && depth->has_gpu))) break;
        if (color) void_com_release(&color->com);
        if (depth) void_com_release(&depth->com);
        if (!samples) h5r_renderer_failed(0, "Backbuffer colour/depth allocation failed at one sample");
        H5R_LOG("multisampled colour/depth allocation failed; retrying both at one sample");
        samples = 0;
        dev->pp[4] = dev->pp[5] = 0;
    }
    color->img.is_backbuffer = 1;
    if (samples) {
        color->ms_type = dev->pp[4]; color->ms_quality = dev->pp[5];
        if (depth) { depth->ms_type = dev->pp[4]; depth->ms_quality = dev->pp[5]; }
    }
    /* Publish only a complete matching pair; unbind before dropping the old
     * owning references (the bindings themselves hold additional references). */
    for (int i = 0; i < 4; ++i) bind_surface(&dev->rt[i], NULL);
    bind_surface(&dev->ds, NULL);
    if (dev->backbuffer) void_com_release(&dev->backbuffer->com);
    if (dev->auto_depth) void_com_release(&dev->auto_depth->com);
    dev->backbuffer = color;
    dev->auto_depth = depth;
    bind_surface(&dev->rt[0], dev->backbuffer);
    if (dev->auto_depth) bind_surface(&dev->ds, dev->auto_depth);
    dev->be->backbuffer(dev);
    /* Touch coordinates must use the same size as the image being presented. */
    void_input_set_screen_size((int)dev->backbuffer->width, (int)dev->backbuffer->height);
}

/* ======================================================= device methods */
#define DEV ((h5r_device *)void_com_host(THIS_))

COM_METHOD(dev, QueryInterface, 3)
{
    h5r_device *d = DEV;
    if (void_guid_equal(ARG(1), IID_IDirect3DDevice9) || void_guid_equal(ARG(1), IID_IUnknown)) {
        void_com_addref(&d->com);
        MEM32(ARG(2)) = THIS_;
        return 0;
    }
    MEM32(ARG(2)) = 0;
    return E_NOINTERFACE_;
}
COM_METHOD(dev, AddRef, 1) { return void_com_addref(&DEV->com); }
COM_METHOD(dev, Release, 1) { return void_com_release(&DEV->com); }
COM_METHOD(dev, TestCooperativeLevel, 1) { return D3D_OK; }
COM_METHOD(dev, GetAvailableTextureMem, 1) { return 1024u << 20; }
COM_METHOD(dev, EvictManagedResources, 1) { return D3D_OK; }
COM_METHOD(dev, GetDirect3D, 2)
{
    h5r_device *d = DEV;
    void_com_addref((void_com_object *)void_com_host(d->d3d9));
    MEM32(ARG(1)) = d->d3d9;
    return D3D_OK;
}
COM_METHOD(dev, GetDeviceCaps, 2) { fill_caps(ARG(1)); return D3D_OK; }
COM_METHOD(dev, GetDisplayMode, 3)
{
    int w, h;
    void_input_screen_size(&w, &h);
    uint32_t out = ARG(2);
    MEM32(out) = (uint32_t)w; MEM32(out + 4) = (uint32_t)h; MEM32(out + 8) = 60; MEM32(out + 12) = 22;
    return D3D_OK;
}
COM_METHOD(dev, GetCreationParameters, 2)
{
    h5r_device *d = DEV;
    uint32_t out = ARG(1);
    MEM32(out) = 0; MEM32(out + 4) = 1; MEM32(out + 8) = d->window; MEM32(out + 12) = d->behavior;
    return D3D_OK;
}
COM_METHOD(dev, SetCursorProperties, 4) { return D3D_OK; }
COM_METHOD(dev, SetCursorPosition, 4) { return 0; }
COM_METHOD(dev, ShowCursor, 2) { return 0; }
COM_METHOD(dev, CreateAdditionalSwapChain, 3) { H5R_LOG("CreateAdditionalSwapChain unsupported"); return D3DERR_INVALIDCALL; }
COM_METHOD(dev, GetSwapChain, 3)
{
    h5r_device *d = DEV;
    if (ARG(1)) return D3DERR_INVALIDCALL;
    void_com_addref((void_com_object *)void_com_host(d->swapchain));
    MEM32(ARG(2)) = d->swapchain;
    return D3D_OK;
}
COM_METHOD(dev, GetNumberOfSwapChains, 1) { return 1; }

COM_METHOD(dev, Reset, 2)
{
    h5r_device *d = DEV;
    uint32_t pp = ARG(1);
    for (int i = 0; i < 14; ++i) d->pp[i] = MEM32(pp + 4u * (uint32_t)i);
    if (!d->pp[2]) d->pp[2] = 22;
    make_backbuffer(d);
    for (int i = 0; i < 14; ++i) MEM32(pp + 4u * (uint32_t)i) = d->pp[i];
    h5r_state_release(&d->st);
    default_state(d, &d->st);
    set_default_viewport(d, d->backbuffer);
    /* Initialize the whole target before the game restores its viewport and scissor. */
    d->be->clear(d, 0, NULL, 1u, 0xff000000u, 1.0f, 0);
    shadow_sync(d);
    void_log("[h5r] Reset %ux%u format %u depth %u/%u", d->pp[0], d->pp[1], d->pp[2], d->pp[9], d->pp[10]);
    return D3D_OK;
}

/* port_fps_limit as d3d_gl_frame_pace applies it: after the present, without a catch-up burst. */
static uint64_t frame_deadline_ns, frame_period_ns;
void h5r_pace_reset(void) { frame_deadline_ns = 0; }
void h5r_pace_frame(void)
{
    float fps = void_port_effective_fps();
    if (fps <= 0.0f) { frame_deadline_ns = 0; return; }
    uint64_t now = void_perf_now_ns();
    if (h5r_dev && h5r_dev->be == &h5r_gles_backend && h5r_gles_vsync_paced(h5r_dev, fps, now)) {
        frame_deadline_ns = 0;
        return;
    }
    uint64_t period = (uint64_t)(1000000000.0 / (double)fps);
    if (period != frame_period_ns || !frame_deadline_ns || now >= frame_deadline_ns + period) {
        frame_deadline_ns = now;
        frame_period_ns = period;
    }
    if (now < frame_deadline_ns) {
        struct timespec deadline = { (time_t)(frame_deadline_ns / 1000000000ull), (long)(frame_deadline_ns % 1000000000ull) };
        void_blocking_begin();
        int error;
        do { error = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline, NULL); } while (error == EINTR);
        void_blocking_end();
        if (error) { frame_deadline_ns = 0; return; }
        now = void_perf_now_ns();
    }
    frame_deadline_ns = now >= frame_deadline_ns + period ? now + period : frame_deadline_ns + period;
}

/* Without a surface (Home) the game waits here, letting the other guest threads run. */
static void wait_window(const char *what)
{
    uint32_t serial;
    if (void_android_window_current(&serial, 0)) return;
    void_android_window_ack(serial);
    H5R_LOG("%s: no surface, the game waits for the activity", what);
    void_session_suspend();
    void_blocking_begin();
    void_android_window_current(&serial, 1);
    void_blocking_end();
    frame_deadline_ns = 0;
}

static uint64_t present_ns, pace_ns;
int void_loading_hold(void);            /* undo_snapshot_loading.c: the loading picture until the first commit is done */
uint32_t h5r_device_present(h5r_device *d)
{
    port_adpf_end();
    wait_window("present");
    uint64_t begin = void_perf_now_ns();
    h5r_xt_flush(d);
    h5r_ui_cache_frame(d);
    h5r_present_hold = void_touch_present_hold() | void_loading_hold();
    /* The next frame's window size: OpenGL ES measures the window in its present anyway. */
    if (d->be == &h5r_vulkan_backend && void_android_display_refresh) void_android_display_refresh();
    d->be->present(d);
    h5r_present_hold = 0;
    h5r_journal_present();
    d->ui_active = 0;                 /* the next frame's UI promotes its scene again */
    d->ui_depth_source = NULL;
    uint64_t presented = void_perf_now_ns();
    present_ns += presented - begin;
    ++d->frame;
    d->shadow.frame = d->frame;
    void_audio_frame_presented();
    void_touch_frame_presented();
    if (h5r_slots_frame()) h5r_pace_reset();
    else { h5r_pace_frame(); h5r_slots_timer_started(); }
    pace_ns += void_perf_now_ns() - presented;
    if (void_frame_monitor_on) {
        void_frame_in in = { .frame = d->frame - 1u, .surface_live = 1, .pace_ns = pace_ns, .swap_ns = present_ns,
                             .cap = void_port_fps_limit(), .eff_cap = void_port_effective_fps() };
        void_frame_monitor(&in);
    }
    h5r_frame_presented(d, d->be->name, present_ns, pace_ns);
    if (recomp_yield_hook) recomp_yield_hook();
    port_adpf_begin(void_port_fps_limit());
    return D3D_OK;
}

COM_METHOD(dev, Present, 5) { return h5r_device_present(DEV); }

COM_METHOD(dev, GetBackBuffer, 5)
{
    h5r_device *d = DEV;
    if (ARG(1) || ARG(2)) return D3DERR_INVALIDCALL;
    void_com_addref(&d->backbuffer->com);
    MEM32(ARG(4)) = d->backbuffer->com.guest;
    return D3D_OK;
}
COM_METHOD(dev, GetRasterStatus, 3) { MEM32(ARG(2)) = 0; MEM32(ARG(2) + 4) = 0; return D3D_OK; }
COM_METHOD(dev, SetDialogBoxMode, 2) { return D3D_OK; }
COM_METHOD(dev, SetGammaRamp, 4)
{
    h5r_device *d = DEV;
    uint32_t ramp = ARG(3);
    if (ARG(1) || !ramp) return 0;
    for (uint32_t i = 0; i < 768; ++i) d->gamma[i] = MEM16(ramp + 2 * i);
    d->gamma_set = 1;
    /* applied by the backend's present, as the Direct3D 9 layer's gamma_present does */
    h5r_gamma_table(d);
    return 0;
}
COM_METHOD(dev, GetGammaRamp, 3)
{
    h5r_device *d = DEV;
    uint32_t ramp = ARG(2);
    for (uint32_t i = 0; i < 768; ++i) MEM16(ramp + 2 * i) = d->gamma_set ? d->gamma[i] : (uint16_t)((i & 255) * 257);
    return 0;
}

COM_METHOD(dev, CreateTexture, 9)
{
    h5r_device *d = DEV;
    uint32_t w = ARG(1), h = ARG(2), levels = ARG(3), usage = ARG(4), format = ARG(5), pool = ARG(6);
    if (!d3d_format_find(format)) { H5R_LOG("CreateTexture: unsupported format %u", format); return D3DERR_INVALIDCALL; }
    h5r_texture *t = h5r_texture_new(d, D3DRTYPE_TEXTURE, w, h, 1, levels, usage, format, pool);
    if (!t) return D3DERR_INVALIDCALL;
    MEM32(ARG(7)) = h5r_texture_wrap(t);
    VLOG("[h5r] CreateTexture %ux%u levels %u usage %X format %u pool %u = %08X", w, h, t->levels, usage, format, pool, MEM32(ARG(7)));
    return D3D_OK;
}
COM_METHOD(dev, CreateVolumeTexture, 10)
{
    h5r_device *d = DEV;
    if (!d3d_format_find(ARG(6))) return D3DERR_INVALIDCALL;
    h5r_texture *t = h5r_texture_new(d, D3DRTYPE_VOLUMETEXTURE, ARG(1), ARG(2), ARG(3), ARG(4), ARG(5), ARG(6), ARG(7));
    if (!t) return D3DERR_INVALIDCALL;
    MEM32(ARG(8)) = h5r_texture_wrap(t);
    return D3D_OK;
}
COM_METHOD(dev, CreateCubeTexture, 8)
{
    h5r_device *d = DEV;
    if (!d3d_format_find(ARG(4))) { H5R_LOG("CreateCubeTexture: unsupported format %u", ARG(4)); return D3DERR_INVALIDCALL; }
    h5r_texture *t = h5r_texture_new(d, D3DRTYPE_CUBETEXTURE, ARG(1), ARG(1), 1, ARG(2), ARG(3), ARG(4), ARG(5));
    if (!t) return D3DERR_INVALIDCALL;
    MEM32(ARG(6)) = h5r_texture_wrap(t);
    return D3D_OK;
}
COM_METHOD(dev, CreateVertexBuffer, 7)
{
    uint32_t b = h5r_buffer_create(DEV, 0, ARG(1), ARG(2), ARG(3), ARG(4));
    MEM32(ARG(5)) = b;
    return b ? D3D_OK : D3DERR_OUTOFVIDEOMEMORY;
}
COM_METHOD(dev, CreateIndexBuffer, 7)
{
    uint32_t b = h5r_buffer_create(DEV, 1, ARG(1), ARG(2), ARG(3), ARG(4));
    MEM32(ARG(5)) = b;
    return b ? D3D_OK : D3DERR_OUTOFVIDEOMEMORY;
}
COM_METHOD(dev, CreateRenderTarget, 9)
{
    h5r_device *d = DEV;
    if (!d3d_format_find(ARG(3))) return D3DERR_INVALIDCALL;
    h5r_surface *s = h5r_surface_new(d, ARG(1), ARG(2), ARG(3), D3DUSAGE_RENDERTARGET, D3DPOOL_DEFAULT, 0);
    MEM32(ARG(7)) = s->com.guest;
    return D3D_OK;
}
COM_METHOD(dev, CreateDepthStencilSurface, 9)
{
    h5r_device *d = DEV;
    if (!d3d_format_find(ARG(3))) return D3DERR_INVALIDCALL;
    h5r_surface *s = h5r_surface_new(d, ARG(1), ARG(2), ARG(3), D3DUSAGE_DEPTHSTENCIL, D3DPOOL_DEFAULT, 0);
    if (s) s->img.discard = ARG(6) != 0;
    MEM32(ARG(7)) = s->com.guest;
    return D3D_OK;
}
COM_METHOD(dev, UpdateSurface, 5)
{
    h5r_update_surface((h5r_surface *)void_com_host(ARG(1)), ARG(2), (h5r_surface *)void_com_host(ARG(3)), ARG(4));
    return D3D_OK;
}
COM_METHOD(dev, UpdateTexture, 3)
{
    h5r_update_texture((h5r_texture *)void_com_host(ARG(1)), (h5r_texture *)void_com_host(ARG(2)));
    return D3D_OK;
}
COM_METHOD(dev, GetRenderTargetData, 3)
{
    h5r_surface *src = (h5r_surface *)void_com_host(ARG(1)), *dst = (h5r_surface *)void_com_host(ARG(2));
    if (!dst->sysmem || src->width != dst->width || src->height != dst->height) return D3DERR_INVALIDCALL;
    return h5r_read_surface(src, dst->sysmem, dst->pitch, dst->format) ? D3D_OK : D3DERR_INVALIDCALL;
}
COM_METHOD(dev, GetFrontBufferData, 3)
{
    h5r_device *d = DEV;
    h5r_surface *dst = (h5r_surface *)void_com_host(ARG(2));
    if (!dst->sysmem) return D3DERR_INVALIDCALL;
    return h5r_read_surface(d->backbuffer, dst->sysmem, dst->pitch, dst->format) ? D3D_OK : D3DERR_INVALIDCALL;
}

static void read_rect(uint32_t va, uint32_t w, uint32_t h, uint32_t r[4])
{
    if (!va) { r[0] = r[1] = 0; r[2] = w; r[3] = h; return; }
    for (int i = 0; i < 4; ++i) r[i] = MEM32(va + 4u * (uint32_t)i);
}

COM_METHOD(dev, StretchRect, 6)
{
    h5r_device *d = DEV;
    h5r_surface *src = (h5r_surface *)void_com_host(ARG(1)), *dst = (h5r_surface *)void_com_host(ARG(3));
    uint32_t sr[4], dr[4];
    read_rect(ARG(2), src->width, src->height, sr);
    read_rect(ARG(4), dst->width, dst->height, dr);
    h5r_target s, t;
    if (!h5r_surface_target(src, &s) || !h5r_surface_target(dst, &t)) return D3DERR_INVALIDCALL;
    h5r_xt_flush(d);
    h5r_ui_surface(d, src, &s, sr);
    h5r_ui_surface(d, dst, &t, dr);
    int backed = h5r_xt_target(d, dst) != NULL;
    h5r_xt_surface(d, src, &s, sr);
    h5r_xt_surface(d, dst, &t, dr);
    /* port_battle_blur: the transition's capture of the frame, box filtered; into a backing, linear */
    if (!backed && h5r_xt_capture(d, src, &s, sr, &t, dr, ARG(5))) return D3D_OK;
    return d->be->blit(d, &s, sr, &t, dr, ARG(5) == 2 || backed) ? D3D_OK : D3DERR_INVALIDCALL;
}

COM_METHOD(dev, ColorFill, 4)
{
    h5r_device *d = DEV;
    h5r_surface *s = (h5r_surface *)void_com_host(ARG(1));
    uint32_t r[4];
    read_rect(ARG(2), s->width, s->height, r);
    h5r_target t;
    if (!h5r_surface_target(s, &t)) return D3DERR_INVALIDCALL;
    h5r_xt_flush(d);
    h5r_ui_surface(d, s, &t, r);
    h5r_xt_surface(d, s, &t, r);
    d->be->fill(d, &t, r, ARG(3));
    return D3D_OK;
}

COM_METHOD(dev, CreateOffscreenPlainSurface, 7)
{
    h5r_device *d = DEV;
    if (!d3d_format_find(ARG(3))) return D3DERR_INVALIDCALL;
    h5r_surface *s = h5r_surface_new(d, ARG(1), ARG(2), ARG(3), 0, ARG(4), 0);
    MEM32(ARG(5)) = s->com.guest;
    return D3D_OK;
}

COM_METHOD(dev, SetRenderTarget, 3)
{
    h5r_device *d = DEV;
    uint32_t index = ARG(1);
    if (index > 3 || (index == 0 && !ARG(2))) return D3DERR_INVALIDCALL;
    h5r_surface *s = ARG(2) ? (h5r_surface *)void_com_host(ARG(2)) : NULL;
    bind_surface(&d->rt[index], s);
    if (index == 0) set_default_viewport(d, s);
    return D3D_OK;
}
COM_METHOD(dev, GetRenderTarget, 3)
{
    h5r_device *d = DEV;
    uint32_t index = ARG(1);
    if (index > 3) return D3DERR_INVALIDCALL;
    if (!d->rt[index]) { MEM32(ARG(2)) = 0; return D3DERR_NOTFOUND; }
    void_com_addref(h5r_surface_owner(d->rt[index]));
    MEM32(ARG(2)) = d->rt[index]->com.guest;
    return D3D_OK;
}
extern void h5r_gles_depth_released(h5r_device *d, h5r_image *img);
COM_METHOD(dev, SetDepthStencilSurface, 2)
{
    h5r_device *d = DEV;
    h5r_surface *s = ARG(1) ? (h5r_surface *)void_com_host(ARG(1)) : NULL;
    /* A surface made with Discard = TRUE has no contents after another one is set (Direct3D 9). The engine makes
       the depth of all its texture targets so (0x009AF96D; the shadow textures, the reflection). */
    if (d->ds && d->ds != s && d->ds->img.discard && d->ds->has_gpu && d->be == &h5r_gles_backend)
        h5r_gles_depth_released(d, &d->ds->img);
    bind_surface(&d->ds, s);
    return D3D_OK;
}
COM_METHOD(dev, GetDepthStencilSurface, 2)
{
    h5r_device *d = DEV;
    if (!d->ds) { MEM32(ARG(1)) = 0; return D3DERR_NOTFOUND; }
    void_com_addref(h5r_surface_owner(d->ds));
    MEM32(ARG(1)) = d->ds->com.guest;
    return D3D_OK;
}

COM_METHOD(dev, BeginScene, 1)
{
    h5r_device *d = DEV;
    /* H5's normal frame has presented and released its old batches at this call. The builder marks
       this one call site (tools/build_android.py mark_frame_begin_scene; the legacy contracts' generated
       patches mark 1.6's 0x007D7F30 and 2.1's 0x00448B80, to which they map this address). */
    if (g_cur_func == 0x00A3FB70u && !d->in_scene && !d->recording) void_touch_render_frame_pump();
    if (h5r_dev != d) return D3DERR_INVALIDCALL;
    d->in_scene = 1;
    d->shadow.in_scene = 1;
    return D3D_OK;
}
COM_METHOD(dev, EndScene, 1) { h5r_device *d = DEV; d->in_scene = 0; d->shadow.in_scene = 0; return D3D_OK; }

COM_METHOD(dev, Clear, 7)
{
    h5r_device *d = DEV;
    float z;
    uint32_t zbits = ARG(5), count = ARG(1), rects = ARG(2);
    memcpy(&z, &zbits, 4);
    int32_t local[64 * 4];
    if (count > 64) count = 64;
    if (rects && count) for (uint32_t i = 0; i < count * 4; ++i) local[i] = (int32_t)MEM32(rects + 4 * i);
    h5r_xt_flush(d);
    h5r_ui_prepare(d);
    d->be->clear(d, rects ? count : 0, rects && count ? local : NULL, ARG(3), ARG(4), z, ARG(6));
    h5r_xt_drawn(d);
    return D3D_OK;
}

/* ---------------------------------------------------------- recording */
static d3d_state *target_state(h5r_device *d) { return d->recording ? &d->recording->state : &d->st; }

static uint32_t transform_slot(uint32_t state)
{
    if (state < 256) return state & 511;
    return 256u + ((state - 256u) & 255u);
}

COM_METHOD(dev, SetTransform, 3)
{
    h5r_device *d = DEV;
    uint32_t slot = transform_slot(ARG(1));
    memcpy(target_state(d)->transforms[slot], GPTR(ARG(2)), 64);
    if (d->recording) d->recording->rec_transform[slot] = 1;
    return D3D_OK;
}
COM_METHOD(dev, GetTransform, 3) { memcpy(GPTR(ARG(2)), DEV->st.transforms[transform_slot(ARG(1))], 64); return D3D_OK; }
COM_METHOD(dev, MultiplyTransform, 3)
{
    h5r_device *d = DEV;
    uint32_t slot = transform_slot(ARG(1));
    float a[16], b[16], r[16];
    memcpy(a, d->st.transforms[slot], 64);
    memcpy(b, GPTR(ARG(2)), 64);
    for (int i = 0; i < 4; ++i) for (int j = 0; j < 4; ++j) {
        float s = 0;
        for (int k = 0; k < 4; ++k) s += a[i * 4 + k] * b[k * 4 + j];
        r[i * 4 + j] = s;
    }
    memcpy(target_state(d)->transforms[slot], r, 64);
    return D3D_OK;
}
COM_METHOD(dev, SetViewport, 2)
{
    h5r_device *d = DEV;
    d3d_state *s = target_state(d);
    uint32_t vp = ARG(1);
    for (int i = 0; i < 4; ++i) s->viewport[i] = MEM32(vp + 4u * (uint32_t)i);
    memcpy(s->viewport_z, GPTR(vp + 16), 8);
    if (d->recording) d->recording->rec_viewport = 1;
    return D3D_OK;
}
COM_METHOD(dev, GetViewport, 2)
{
    h5r_device *d = DEV;
    uint32_t vp = ARG(1);
    for (int i = 0; i < 4; ++i) MEM32(vp + 4u * (uint32_t)i) = d->st.viewport[i];
    memcpy(GPTR(vp + 16), d->st.viewport_z, 8);
    return D3D_OK;
}
COM_METHOD(dev, SetMaterial, 2)
{
    h5r_device *d = DEV;
    memcpy(target_state(d)->material, GPTR(ARG(1)), 68);
    if (d->recording) d->recording->rec_material = 1;
    return D3D_OK;
}
COM_METHOD(dev, GetMaterial, 2) { memcpy(GPTR(ARG(1)), DEV->st.material, 68); return D3D_OK; }
COM_METHOD(dev, SetLight, 3)
{
    h5r_device *d = DEV;
    if (ARG(1) >= 8) return D3D_OK;
    memcpy(target_state(d)->lights[ARG(1)], GPTR(ARG(2)), 104);
    if (d->recording) d->recording->rec_light[ARG(1)] = 1;
    return D3D_OK;
}
COM_METHOD(dev, GetLight, 3)
{
    if (ARG(1) >= 8) return D3DERR_INVALIDCALL;
    memcpy(GPTR(ARG(2)), DEV->st.lights[ARG(1)], 104);
    return D3D_OK;
}
COM_METHOD(dev, LightEnable, 3)
{
    h5r_device *d = DEV;
    if (ARG(1) >= 8) return D3D_OK;
    target_state(d)->light_enable[ARG(1)] = ARG(2) != 0;
    if (d->recording) d->recording->rec_light[ARG(1)] = 1;
    return D3D_OK;
}
COM_METHOD(dev, GetLightEnable, 3)
{
    if (ARG(1) >= 8) return D3DERR_INVALIDCALL;
    MEM32(ARG(2)) = DEV->st.light_enable[ARG(1)] ? 128u : 0u;
    return D3D_OK;
}
COM_METHOD(dev, SetClipPlane, 3)
{
    h5r_device *d = DEV;
    if (ARG(1) >= 6) return D3DERR_INVALIDCALL;
    memcpy(target_state(d)->clip_planes[ARG(1)], GPTR(ARG(2)), 16);
    if (d->recording) d->recording->rec_clip[ARG(1)] = 1;
    return D3D_OK;
}
COM_METHOD(dev, GetClipPlane, 3)
{
    if (ARG(1) >= 6) return D3DERR_INVALIDCALL;
    memcpy(GPTR(ARG(2)), DEV->st.clip_planes[ARG(1)], 16);
    return D3D_OK;
}
COM_METHOD(dev, SetRenderState, 3)
{
    h5r_device *d = DEV;
    uint32_t state = ARG(1);
    if (state >= 256) return D3D_OK;
    target_state(d)->rs[state] = ARG(2);
    if (d->recording) d->recording->rec_rs[state] = 1;
    return D3D_OK;
}
COM_METHOD(dev, GetRenderState, 3)
{
    uint32_t state = ARG(1);
    MEM32(ARG(2)) = state < 256 ? DEV->st.rs[state] : 0;
    return D3D_OK;
}

COM_METHOD(dev, CreateStateBlock, 3)
{
    uint32_t sb = h5r_stateblock_create(DEV, ARG(1));
    MEM32(ARG(2)) = sb;
    return sb ? D3D_OK : D3DERR_INVALIDCALL;
}
COM_METHOD(dev, BeginStateBlock, 1)
{
    h5r_device *d = DEV;
    if (d->recording) return D3DERR_INVALIDCALL;
    uint32_t guest = h5r_stateblock_create(d, 0);
    d->recording = (h5r_stateblock *)void_com_host(guest);
    /* Values start from the device's; object slots start empty. */
    d->recording->state = d->st;
    d3d_state *s = &d->recording->state;
    memset(s->textures, 0, sizeof s->textures);
    memset(s->streams, 0, sizeof s->streams);
    s->indices = s->decl = s->vs = s->ps = NULL;
    d->shadow.recording = (d3d_stateblock *)(void *)d->recording;
    return D3D_OK;
}
COM_METHOD(dev, EndStateBlock, 2)
{
    h5r_device *d = DEV;
    if (!d->recording) return D3DERR_INVALIDCALL;
    MEM32(ARG(1)) = d->recording->com.guest;
    d->recording = NULL;
    d->shadow.recording = NULL;
    return D3D_OK;
}
COM_METHOD(dev, SetClipStatus, 2) { return D3D_OK; }
COM_METHOD(dev, GetClipStatus, 2) { MEM32(ARG(1)) = 0; MEM32(ARG(1) + 4) = 0; return D3D_OK; }

static int sampler_slot(uint32_t sampler)
{
    if (sampler < 16) return (int)sampler;
    if (sampler >= 256 && sampler <= 260) return 16 + (int)(sampler - 257 < 4 ? sampler - 257 : 0);
    return -1;
}

COM_METHOD(dev, GetTexture, 3)
{
    h5r_device *d = DEV;
    int slot = sampler_slot(ARG(1));
    void_com_object *t = slot >= 0 ? (void_com_object *)d->st.textures[slot] : NULL;
    if (t) void_com_addref(t);
    MEM32(ARG(2)) = t ? t->guest : 0;
    return D3D_OK;
}
COM_METHOD(dev, SetTexture, 3)
{
    h5r_device *d = DEV;
    int slot = sampler_slot(ARG(1));
    if (slot < 0) return D3DERR_INVALIDCALL;
    void *t = ARG(2) && h5r_is_texture(ARG(2)) ? void_com_host(ARG(2)) : NULL;
    if (d->recording) {
        h5r_ref_set(&d->recording->state.textures[slot], t);
        d->recording->rec_tex[slot] = 1;
        return D3D_OK;
    }
    h5r_ref_set(&d->st.textures[slot], t);
    return D3D_OK;
}
COM_METHOD(dev, GetTextureStageState, 4)
{
    MEM32(ARG(3)) = (ARG(1) < 8 && ARG(2) < 33) ? DEV->st.tss[ARG(1)][ARG(2)] : 0;
    return D3D_OK;
}
COM_METHOD(dev, SetTextureStageState, 4)
{
    h5r_device *d = DEV;
    if (ARG(1) >= 8 || ARG(2) >= 33) return D3D_OK;
    target_state(d)->tss[ARG(1)][ARG(2)] = ARG(3);
    if (d->recording) d->recording->rec_tss[ARG(1)][ARG(2)] = 1;
    return D3D_OK;
}
COM_METHOD(dev, GetSamplerState, 4)
{
    int slot = sampler_slot(ARG(1));
    MEM32(ARG(3)) = (slot >= 0 && ARG(2) < 14) ? DEV->st.ss[slot][ARG(2)] : 0;
    return D3D_OK;
}
COM_METHOD(dev, SetSamplerState, 4)
{
    h5r_device *d = DEV;
    int slot = sampler_slot(ARG(1));
    if (slot < 0 || ARG(2) >= 14) return D3D_OK;
    target_state(d)->ss[slot][ARG(2)] = ARG(3);
    if (d->recording) d->recording->rec_ss[slot][ARG(2)] = 1;
    return D3D_OK;
}
COM_METHOD(dev, ValidateDevice, 2) { if (ARG(1)) MEM32(ARG(1)) = 1; return D3D_OK; }
COM_METHOD(dev, SetPaletteEntries, 3) { return D3D_OK; }
COM_METHOD(dev, GetPaletteEntries, 3) { return D3DERR_INVALIDCALL; }
COM_METHOD(dev, SetCurrentTexturePalette, 2) { return D3D_OK; }
COM_METHOD(dev, GetCurrentTexturePalette, 2) { MEM32(ARG(1)) = 0; return D3D_OK; }
COM_METHOD(dev, SetScissorRect, 2)
{
    h5r_device *d = DEV;
    uint32_t r = ARG(1);
    d3d_state *s = target_state(d);
    /* D3D RECT (l, t, r, b) is kept as (x, y, w, h) like the GLES layer. */
    s->scissor[0] = MEM32(r); s->scissor[1] = MEM32(r + 4);
    s->scissor[2] = MEM32(r + 8) - MEM32(r); s->scissor[3] = MEM32(r + 12) - MEM32(r + 4);
    if (d->recording) d->recording->rec_scissor = 1;
    return D3D_OK;
}
COM_METHOD(dev, GetScissorRect, 2)
{
    h5r_device *d = DEV;
    uint32_t r = ARG(1);
    MEM32(r) = d->st.scissor[0]; MEM32(r + 4) = d->st.scissor[1];
    MEM32(r + 8) = d->st.scissor[0] + d->st.scissor[2]; MEM32(r + 12) = d->st.scissor[1] + d->st.scissor[3];
    return D3D_OK;
}
COM_METHOD(dev, SetSoftwareVertexProcessing, 2) { return D3D_OK; }
COM_METHOD(dev, GetSoftwareVertexProcessing, 1) { return 0; }
COM_METHOD(dev, SetNPatchMode, 2) { return D3D_OK; }
static void dev_GetNPatchMode(void) { g_st[0] = 0.0; fp_push_impl(g_st, &g_fp_top, 0.0); g_esp += 8; }

/* ----------------------------------------------------------------- draws */
COM_METHOD(dev, DrawPrimitive, 4)
{
    h5r_device *d = DEV;
    uint32_t primitive = ARG(1), start = ARG(2), count = ARG(3);
    if (!count) return D3D_OK;
    h5r_draw_primitive(d, primitive, start, count, 0, 0, 0, 0, NULL, 0, NULL, 0);
    return D3D_OK;
}
COM_METHOD(dev, DrawIndexedPrimitive, 7)
{
    h5r_device *d = DEV;
    uint32_t primitive = ARG(1), base = ARG(2), min_index = ARG(3), vertices = ARG(4), start_index = ARG(5), count = ARG(6);
    if (!count) return D3D_OK;
    h5r_draw_primitive(d, primitive, start_index, count, 1, (int32_t)base, min_index, vertices, NULL, 0, NULL, 0);
    return D3D_OK;
}
COM_METHOD(dev, DrawPrimitiveUP, 5)
{
    h5r_device *d = DEV;
    uint32_t primitive = ARG(1), count = ARG(2), data = ARG(3), stride = ARG(4);
    if (!count) return D3D_OK;
    h5r_draw_primitive(d, primitive, 0, count, 0, 0, 0, h5r_prim_vertices(primitive, count), GPTR(data), stride, NULL, 0);
    /* D3D unbinds stream 0 and the index buffer after a UP draw. */
    h5r_ref_set(&d->st.streams[0], NULL);
    d->st.stream_offset[0] = d->st.stream_stride[0] = 0;
    return D3D_OK;
}
COM_METHOD(dev, DrawIndexedPrimitiveUP, 9)
{
    h5r_device *d = DEV;
    uint32_t primitive = ARG(1), min_index = ARG(2), vertices = ARG(3), count = ARG(4), indices = ARG(5);
    uint32_t index_format = ARG(6), data = ARG(7), stride = ARG(8);
    if (!count) return D3D_OK;
    h5r_draw_primitive(d, primitive, 0, count, 1, 0, min_index, vertices, GPTR(data), stride, GPTR(indices), index_format == 102);
    h5r_ref_set(&d->st.streams[0], NULL);
    h5r_ref_set(&d->st.indices, NULL);
    d->st.stream_offset[0] = d->st.stream_stride[0] = 0;
    return D3D_OK;
}
COM_METHOD(dev, ProcessVertices, 7) { H5R_LOG("ProcessVertices unsupported"); return D3DERR_INVALIDCALL; }

COM_METHOD(dev, CreateVertexDeclaration, 3)
{
    uint32_t decl = h5r_decl_create(DEV, ARG(1), 0);
    MEM32(ARG(2)) = decl;
    return decl ? D3D_OK : D3DERR_INVALIDCALL;
}
COM_METHOD(dev, SetVertexDeclaration, 2)
{
    h5r_device *d = DEV;
    void *decl = ARG(1) ? void_com_host(ARG(1)) : NULL;
    if (d->recording) { h5r_ref_set(&d->recording->state.decl, decl); d->recording->rec_decl = 1; return D3D_OK; }
    h5r_ref_set(&d->st.decl, decl);
    d->st.fvf = 0;
    return D3D_OK;
}
COM_METHOD(dev, GetVertexDeclaration, 2)
{
    void_com_object *o = (void_com_object *)DEV->st.decl;
    if (o) void_com_addref(o);
    MEM32(ARG(1)) = o ? o->guest : 0;
    return D3D_OK;
}

/* SetFVF selects an implicit declaration built from the FVF code (cached; the cache owns them). */
static struct { uint32_t fvf; uint32_t guest; } fvf_decls[64];
static int fvf_decl_count;

static void *fvf_declaration(h5r_device *d, uint32_t fvf)
{
    uint32_t guest = 0;
    for (int i = 0; i < fvf_decl_count; ++i) if (fvf_decls[i].fvf == fvf) guest = fvf_decls[i].guest;
    if (!guest) {
        guest = h5r_decl_create(d, 0, fvf);
        int slot = fvf_decl_count < 64 ? fvf_decl_count++ : 0;
        if (fvf_decls[slot].guest) void_com_release((void_com_object *)void_com_host(fvf_decls[slot].guest));
        fvf_decls[slot].fvf = fvf;
        fvf_decls[slot].guest = guest;
    }
    return void_com_host(guest);
}

COM_METHOD(dev, SetFVF, 2)
{
    h5r_device *d = DEV;
    uint32_t fvf = ARG(1);
    if (d->recording) {
        d->recording->state.fvf = fvf;
        d->recording->rec_fvf = 1;
        if (fvf) { h5r_ref_set(&d->recording->state.decl, fvf_declaration(d, fvf)); d->recording->rec_decl = 1; }
        return D3D_OK;
    }
    d->st.fvf = fvf;
    if (!fvf) return D3D_OK;
    h5r_ref_set(&d->st.decl, fvf_declaration(d, fvf));
    return D3D_OK;
}
COM_METHOD(dev, GetFVF, 2) { MEM32(ARG(1)) = DEV->st.fvf; return D3D_OK; }

COM_METHOD(dev, CreateVertexShader, 3)
{
    uint32_t s = h5r_shader_create(DEV, 0, ARG(1));
    MEM32(ARG(2)) = s;
    return s ? D3D_OK : D3DERR_INVALIDCALL;
}
COM_METHOD(dev, SetVertexShader, 2)
{
    h5r_device *d = DEV;
    void *s = ARG(1) ? void_com_host(ARG(1)) : NULL;
    if (d->recording) { h5r_ref_set(&d->recording->state.vs, s); d->recording->rec_vs = 1; return D3D_OK; }
    h5r_ref_set(&d->st.vs, s);
    return D3D_OK;
}
COM_METHOD(dev, GetVertexShader, 2)
{
    void_com_object *o = (void_com_object *)DEV->st.vs;
    if (o) void_com_addref(o);
    MEM32(ARG(1)) = o ? o->guest : 0;
    return D3D_OK;
}

#define CONST_SET(field, rec, limit, width) do { \
    h5r_device *d = DEV; d3d_state *s = target_state(d); \
    uint32_t start = ARG(1), data = ARG(2), count = ARG(3); \
    if (start + count > (limit)) return D3DERR_INVALIDCALL; \
    memcpy(&s->field[start], GPTR(data), (size_t)count * (width)); \
    if (d->recording) for (uint32_t i = 0; i < count; ++i) d->recording->rec[start + i] = 1; \
    return D3D_OK; } while (0)
#define CONST_GET(field, limit, width) do { \
    h5r_device *d = DEV; uint32_t start = ARG(1), data = ARG(2), count = ARG(3); \
    if (start + count > (limit)) return D3DERR_INVALIDCALL; \
    memcpy(GPTR(data), &d->st.field[start], (size_t)count * (width)); return D3D_OK; } while (0)

COM_METHOD(dev, SetVertexShaderConstantF, 4) { CONST_SET(vs_f, rec_vs_f, 256, 16); }
COM_METHOD(dev, GetVertexShaderConstantF, 4) { CONST_GET(vs_f, 256, 16); }
COM_METHOD(dev, SetVertexShaderConstantI, 4) { CONST_SET(vs_i, rec_vs_i, 16, 16); }
COM_METHOD(dev, GetVertexShaderConstantI, 4) { CONST_GET(vs_i, 16, 16); }
COM_METHOD(dev, SetVertexShaderConstantB, 4) { CONST_SET(vs_b, rec_vs_b, 16, 4); }
COM_METHOD(dev, GetVertexShaderConstantB, 4) { CONST_GET(vs_b, 16, 4); }

COM_METHOD(dev, SetStreamSource, 5)
{
    h5r_device *d = DEV;
    uint32_t n = ARG(1);
    if (n >= 16) return D3DERR_INVALIDCALL;
    void *b = ARG(2) ? void_com_host(ARG(2)) : NULL;
    if (d->recording) {
        h5r_ref_set(&d->recording->state.streams[n], b);
        d->recording->state.stream_offset[n] = ARG(3);
        d->recording->state.stream_stride[n] = ARG(4);
        d->recording->rec_stream[n] = 1;
        return D3D_OK;
    }
    h5r_ref_set(&d->st.streams[n], b);
    d->st.stream_offset[n] = ARG(3);
    d->st.stream_stride[n] = ARG(4);
    return D3D_OK;
}
COM_METHOD(dev, GetStreamSource, 5)
{
    h5r_device *d = DEV;
    uint32_t n = ARG(1);
    if (n >= 16) return D3DERR_INVALIDCALL;
    void_com_object *o = (void_com_object *)d->st.streams[n];
    if (o) void_com_addref(o);
    MEM32(ARG(2)) = o ? o->guest : 0;
    MEM32(ARG(3)) = d->st.stream_offset[n];
    MEM32(ARG(4)) = d->st.stream_stride[n];
    return D3D_OK;
}
COM_METHOD(dev, SetStreamSourceFreq, 3)
{
    h5r_device *d = DEV;
    if (ARG(1) >= 16) return D3DERR_INVALIDCALL;
    target_state(d)->stream_freq[ARG(1)] = ARG(2);
    return D3D_OK;
}
COM_METHOD(dev, GetStreamSourceFreq, 3) { MEM32(ARG(2)) = ARG(1) < 16 ? DEV->st.stream_freq[ARG(1)] : 1; return D3D_OK; }
COM_METHOD(dev, SetIndices, 2)
{
    h5r_device *d = DEV;
    void *b = ARG(1) ? void_com_host(ARG(1)) : NULL;
    if (d->recording) { h5r_ref_set(&d->recording->state.indices, b); d->recording->rec_indices = 1; return D3D_OK; }
    h5r_ref_set(&d->st.indices, b);
    return D3D_OK;
}
COM_METHOD(dev, GetIndices, 2)
{
    void_com_object *o = (void_com_object *)DEV->st.indices;
    if (o) void_com_addref(o);
    MEM32(ARG(1)) = o ? o->guest : 0;
    return D3D_OK;
}
COM_METHOD(dev, CreatePixelShader, 3)
{
    uint32_t s = h5r_shader_create(DEV, 1, ARG(1));
    MEM32(ARG(2)) = s;
    return s ? D3D_OK : D3DERR_INVALIDCALL;
}
COM_METHOD(dev, SetPixelShader, 2)
{
    h5r_device *d = DEV;
    void *s = ARG(1) ? void_com_host(ARG(1)) : NULL;
    if (d->recording) { h5r_ref_set(&d->recording->state.ps, s); d->recording->rec_ps = 1; return D3D_OK; }
    h5r_ref_set(&d->st.ps, s);
    return D3D_OK;
}
COM_METHOD(dev, GetPixelShader, 2)
{
    void_com_object *o = (void_com_object *)DEV->st.ps;
    if (o) void_com_addref(o);
    MEM32(ARG(1)) = o ? o->guest : 0;
    return D3D_OK;
}
COM_METHOD(dev, SetPixelShaderConstantF, 4) { CONST_SET(ps_f, rec_ps_f, 224, 16); }
COM_METHOD(dev, GetPixelShaderConstantF, 4) { CONST_GET(ps_f, 224, 16); }
COM_METHOD(dev, SetPixelShaderConstantI, 4) { CONST_SET(ps_i, rec_ps_i, 16, 16); }
COM_METHOD(dev, GetPixelShaderConstantI, 4) { CONST_GET(ps_i, 16, 16); }
COM_METHOD(dev, SetPixelShaderConstantB, 4) { CONST_SET(ps_b, rec_ps_b, 16, 4); }
COM_METHOD(dev, GetPixelShaderConstantB, 4) { CONST_GET(ps_b, 16, 4); }
COM_METHOD(dev, DrawRectPatch, 4) { return D3DERR_INVALIDCALL; }
COM_METHOD(dev, DrawTriPatch, 4) { return D3DERR_INVALIDCALL; }
COM_METHOD(dev, DeletePatch, 2) { return D3D_OK; }
COM_METHOD(dev, CreateQuery, 3)
{
    uint32_t type = ARG(1);
    if (type != 8 && type != 9 && type != 4) {           /* EVENT, OCCLUSION, VCACHE */
        VLOG("[h5r] CreateQuery(%u): unsupported", type);
        return D3DERR_NOTAVAILABLE;
    }
    if (!ARG(2)) return D3D_OK;
    static int logged[16];
    if (!logged[type & 15]++) H5R_LOG("first query of type %u", type);
    MEM32(ARG(2)) = h5r_query_create(DEV, type);
    return D3D_OK;
}

static const void_fn device_methods[119] = {
    dev_QueryInterface, dev_AddRef, dev_Release, dev_TestCooperativeLevel, dev_GetAvailableTextureMem,
    dev_EvictManagedResources, dev_GetDirect3D, dev_GetDeviceCaps, dev_GetDisplayMode, dev_GetCreationParameters,
    dev_SetCursorProperties, dev_SetCursorPosition, dev_ShowCursor, dev_CreateAdditionalSwapChain, dev_GetSwapChain,
    dev_GetNumberOfSwapChains, dev_Reset, dev_Present, dev_GetBackBuffer, dev_GetRasterStatus, dev_SetDialogBoxMode,
    dev_SetGammaRamp, dev_GetGammaRamp, dev_CreateTexture, dev_CreateVolumeTexture, dev_CreateCubeTexture,
    dev_CreateVertexBuffer, dev_CreateIndexBuffer, dev_CreateRenderTarget, dev_CreateDepthStencilSurface,
    dev_UpdateSurface, dev_UpdateTexture, dev_GetRenderTargetData, dev_GetFrontBufferData, dev_StretchRect,
    dev_ColorFill, dev_CreateOffscreenPlainSurface, dev_SetRenderTarget, dev_GetRenderTarget,
    dev_SetDepthStencilSurface, dev_GetDepthStencilSurface, dev_BeginScene, dev_EndScene, dev_Clear,
    dev_SetTransform, dev_GetTransform, dev_MultiplyTransform, dev_SetViewport, dev_GetViewport, dev_SetMaterial,
    dev_GetMaterial, dev_SetLight, dev_GetLight, dev_LightEnable, dev_GetLightEnable, dev_SetClipPlane,
    dev_GetClipPlane, dev_SetRenderState, dev_GetRenderState, dev_CreateStateBlock, dev_BeginStateBlock,
    dev_EndStateBlock, dev_SetClipStatus, dev_GetClipStatus, dev_GetTexture, dev_SetTexture,
    dev_GetTextureStageState, dev_SetTextureStageState, dev_GetSamplerState, dev_SetSamplerState,
    dev_ValidateDevice, dev_SetPaletteEntries, dev_GetPaletteEntries, dev_SetCurrentTexturePalette,
    dev_GetCurrentTexturePalette, dev_SetScissorRect, dev_GetScissorRect, dev_SetSoftwareVertexProcessing,
    dev_GetSoftwareVertexProcessing, dev_SetNPatchMode, dev_GetNPatchMode, dev_DrawPrimitive,
    dev_DrawIndexedPrimitive, dev_DrawPrimitiveUP, dev_DrawIndexedPrimitiveUP, dev_ProcessVertices,
    dev_CreateVertexDeclaration, dev_SetVertexDeclaration, dev_GetVertexDeclaration, dev_SetFVF, dev_GetFVF,
    dev_CreateVertexShader, dev_SetVertexShader, dev_GetVertexShader, dev_SetVertexShaderConstantF,
    dev_GetVertexShaderConstantF, dev_SetVertexShaderConstantI, dev_GetVertexShaderConstantI,
    dev_SetVertexShaderConstantB, dev_GetVertexShaderConstantB, dev_SetStreamSource, dev_GetStreamSource,
    dev_SetStreamSourceFreq, dev_GetStreamSourceFreq, dev_SetIndices, dev_GetIndices, dev_CreatePixelShader,
    dev_SetPixelShader, dev_GetPixelShader, dev_SetPixelShaderConstantF, dev_GetPixelShaderConstantF,
    dev_SetPixelShaderConstantI, dev_GetPixelShaderConstantI, dev_SetPixelShaderConstantB,
    dev_GetPixelShaderConstantB, dev_DrawRectPatch, dev_DrawTriPatch, dev_DeletePatch, dev_CreateQuery,
};
static void_com_class device_class = { "IDirect3DDevice9 (native)", 119, device_methods, 0 };

static void device_destroy(void_com_object *o)
{
    h5r_device *d = (h5r_device *)o;
    if (d->recording) void_com_release(&d->recording->com);
    h5r_state_release(&d->st);
    for (int i = 0; i < 4; ++i) bind_surface(&d->rt[i], NULL);
    bind_surface(&d->ds, NULL);
    h5r_ui_release(d);
    h5r_xt_release(d);
    if (d->backbuffer) void_com_release(&d->backbuffer->com);
    if (d->auto_depth) void_com_release(&d->auto_depth->com);
    if (d->swapchain) void_com_release((void_com_object *)void_com_host(d->swapchain));
    for (int i = 0; i < fvf_decl_count; ++i) void_com_release((void_com_object *)void_com_host(fvf_decls[i].guest));
    memset(fvf_decls, 0, sizeof fvf_decls);
    fvf_decl_count = 0;
    void_com_release((void_com_object *)void_com_host(d->d3d9));
    if (g_d3d_device == &d->shadow) g_d3d_device = NULL;
    if (h5r_dev == d) h5r_dev = NULL;
    free(d);
    void_log("[h5r] device released");
}

static uint32_t device_create(uint32_t d3d9, uint32_t window, uint32_t behavior, uint32_t pp, uint32_t *out)
{
    *out = 0;
    if (h5r_dev) { H5R_LOG("a second device is not supported"); return D3DERR_NOTAVAILABLE; }
    wait_window("CreateDevice");
    h5r_device *dev = (h5r_device *)calloc(1, sizeof *dev);
    if (!dev) return D3DERR_OUTOFVIDEOMEMORY;
    if (!backend_start()) { free(dev); return D3DERR_NOTAVAILABLE; }
    dev->be = chosen_backend();
    dev->backend_kind = selected;
    dev->d3d9 = d3d9;
    dev->window = window;
    dev->behavior = behavior;
    for (uint32_t i = 0; i < 768; ++i) dev->gamma[i] = (uint16_t)((i & 255) * 257);
    dev->gamma_identity = 1;
    h5r_gamma_table(dev);
    for (int i = 0; i < 14; ++i) dev->pp[i] = MEM32(pp + 4u * (uint32_t)i);
    if (!dev->pp[2]) dev->pp[2] = 22;
    if (!dev->pp[7]) dev->pp[7] = window;
    void_log("[h5r] CreateDevice (%s) window=%08X behavior=%08X backbuffer=%ux%u format=%u count=%u ms=%u swap=%u "
        "windowed=%u autodepth=%u/%u flags=%08X refresh=%u interval=%08X", dev->be->name,
        window, behavior, dev->pp[0], dev->pp[1], dev->pp[2], dev->pp[3], dev->pp[4], dev->pp[6], dev->pp[8],
        dev->pp[9], dev->pp[10], dev->pp[11], dev->pp[12], dev->pp[13]);
    /* Without D3DCREATE_FPU_PRESERVE, Direct3D puts the creating thread's x87
       in single precision, round to nearest; LAN checksums depend on it. */
    if (!(behavior & 2u)) { g_fpu_cw &= (uint16_t)~0x0F00u; fp_cw_masks(g_fpu_cw); }
    h5r_dev = dev;
    *out = void_com_wrap(&dev->com, &device_class, 0);
    dev->com.destroy = device_destroy;
    void_com_addref((void_com_object *)void_com_host(d3d9));
    if (dev->be == &h5r_gles_backend) h5r_gles_device_created(dev);
    make_backbuffer(dev);
    for (int i = 0; i < 14; ++i) MEM32(pp + 4u * (uint32_t)i) = dev->pp[i];
    default_state(dev, &dev->st);
    set_default_viewport(dev, dev->backbuffer);
    dev->swapchain = h5r_swapchain_create(dev);
    shadow_sync(dev);
    g_d3d_device = &dev->shadow;
    frame_deadline_ns = 0;
    return D3D_OK;
}

/* D3DXLoadSurfaceFromMemory (d3dx9.c) on a surface of the native device. */
int h5r_d3dx_load_surface(uint32_t surface, const uint32_t *rect, const float *rgba, uint32_t *w, uint32_t *h, uint32_t *format)
{
    if (!h5r_dev || !h5r_is_surface(surface)) return -1;
    h5r_surface *s = (h5r_surface *)void_com_host(surface);
    if (!rect) { *w = s->width; *h = s->height; *format = s->format; return 0; }
    return h5r_surface_write_rgba(s, rect, rgba) ? 1 : 0;
}
