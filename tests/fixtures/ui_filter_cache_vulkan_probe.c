/* The kept interface texels on Vulkan: the production h5r_ui_cache.c, h5r_draw.c, h5r_objects.c and h5r_vulkan.c with the
 * shipped shader library, offscreen on a Vulkan driver of this PC (no window, no surface: the backend then completes its
 * frames without a swap chain). vk_call_checker.h follows every call.
 * argv: driver.dll library-folder data-folder out.bin filter [fail=image|memory|fill|read] [slow]
 * The marker ui-filter-original in data-folder decides whether the cache works. out.bin: the pictures of the checked frames.
 * Exit 77: no such driver here. Built by test_ui_filter_cache_vulkan.py. */
#include "h5r_vk_api.h"
#include "h5r_internal.h"
#include <math.h>
#include <sys/sysinfo.h>

/* <windows.h> and the engine's headers name the same things differently. */
__declspec(dllimport) void *__stdcall LoadLibraryExA(const char *, void *, unsigned long);
__declspec(dllimport) void *__stdcall GetProcAddress(void *, const char *);
__declspec(dllimport) void *__stdcall VirtualAlloc(void *, size_t, unsigned long, unsigned long);
__declspec(dllimport) unsigned long long __stdcall GetTickCount64(void);
enum { MEM_COMMIT_ = 0x1000, MEM_RESERVE_ = 0x2000, READWRITE_ = 4, OWN_FOLDER = 8 };

static int vkc_fail_image, vkc_fail_memory, vkc_fail_fill, vkc_fail_read, vkc_failed, vkc_slow;
#include "vk_call_checker.h"

/* ------------------------------------------------------------------ what the host gives the renderer */
h5r_vk_api h5r_vk;
h5r_device *h5r_dev;
h5r_mem_stats h5r_mem;
d3d_gl_limits_t d3d_gl_limits;
int void_verbose = 0, h5r_keep_memory, h5r_force_depth_pass, h5r_pool_mode, h5r_pool_locking, h5r_gles_pool_ranges, h5r_gles_compact_pool, h5r_gles_geometry_sample;
uint32_t h5r_msaa_counts;
const h5r_backend h5r_gles_backend;
uint32_t g_eax, g_esp, g_cur_func;
static void *driver;
static const char *data_folder;
static int filter_option = 3, window_w = 960, window_h = 540;
static char logged[1 << 16];

void void_log(const char *format, ...)
{
    char line[1200];
    va_list a; va_start(a, format); vsnprintf(line, sizeof line, format, a); va_end(a);
    fprintf(stderr, "%s\n", line);
    if (strstr(line, "ui filter") || strstr(line, "ui-filter")) {
        snprintf(logged + strlen(logged), sizeof logged - strlen(logged), "frame %u: %s\n", h5r_dev ? h5r_dev->frame : 0, line);
    }
}
_Noreturn void void_fatal(const char *format, ...) { va_list a; va_start(a, format); vfprintf(stderr, format, a); va_end(a); exit(8); }
void void_lift_trap(uint32_t address, const char *text) { fprintf(stderr, "trap %08X: %s\n", address, text); exit(8); }
void h5r_renderer_failed(int lost, const char *reason) { fprintf(stderr, "renderer failed (%d): %s\n", lost, reason); exit(8); }
void h5r_start_error(const char *format, ...) { va_list a; va_start(a, format); vfprintf(stderr, format, a); va_end(a); fputc('\n', stderr); }
void h5r_renderer_presented(void) {}
int h5r_renderer_has_presented(void) { return 1; }
const char *void_data_dir(void) { return data_folder; }
const char *void_cache_dir(void) { return NULL; }
uint64_t h5r_now_ns(void) { return GetTickCount64() * 1000000ull; }
uint64_t void_perf_now_ns(void) { return h5r_now_ns(); }
uint64_t h5r_gles_geometry_cpu_ns(void) { return 0; }
void void_perf_add(int kind, uint64_t ns, uint64_t bytes) { (void)kind; (void)ns; (void)bytes; }
void void_session_renderer(const char *api, const char *driver) { (void)api; (void)driver; }
void void_blocking_begin(void) {}
void void_blocking_end(void) {}
int void_machine_is_owned(void) { return 1; }
void void_native_worker_affinity_begin(void) {}
void void_native_worker_affinity_end(void) {}
void *void_android_window_current(uint32_t *serial, int wait) { (void)wait; *serial = 1; return NULL; }
void void_android_window_ack(uint32_t serial) { (void)serial; }
void *void_android_window_acquire(uint32_t *serial) { *serial = 1; return NULL; }
int void_android_display_size(int *w, int *h) { *w = window_w; *h = window_h; return 1; }
int h5r_gles_display_size(int *w, int *h) { (void)w; (void)h; return 0; }
struct ANativeWindow;
int ANativeWindow_getWidth(struct ANativeWindow *w) { (void)w; return 0; }
int ANativeWindow_getHeight(struct ANativeWindow *w) { (void)w; return 0; }
void ANativeWindow_release(struct ANativeWindow *w) { (void)w; }
int d3d_gl_ui_quads_drawing(void) { return 1; }
int d3d_gl_ui_filter_for_draw(void) { return filter_option; }
int void_port_filter(int ui) { return ui ? filter_option : 0; }
int void_port_battle_blur(void) { return 0; }
int void_port_fog(void) { return 0; }
float void_port_sharpness(void) { return 0.0f; }
int void_port_vsync_paced(void) { return 0; }
int void_shadow_fit_span(float span[2]) { (void)span; return 0; }
void h5r_fit(uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh, int32_t *x, int32_t *y, int32_t *w, int32_t *h)
{ (void)sw; (void)sh; *x = *y = 0; *w = (int32_t)dw; *h = (int32_t)dh; }
unsigned h5r_route_blocks(float w, float h, h5r_route_block *b, unsigned cap) { (void)w; (void)h; (void)b; (void)cap; return 0; }
void h5r_route_drawn(void) {}
void h5r_pool_check(h5r_device *d, const h5r_draw *draw) { (void)d; (void)draw; }
void h5r_pool_uploaded(h5r_buffer *b, uint32_t a, uint32_t c) { (void)b; (void)a; (void)c; }
int h5r_gles_query_wait_prepare(h5r_query *q, h5r_query_wait *w) { (void)q; (void)w; return 0; }
void h5r_gles_query_wait(h5r_query_wait *w) { (void)w; }
uint32_t h5r_device_present(h5r_device *d) { (void)d; return 0; }
uint32_t void_call_guest(uint32_t va, int n, const uint32_t *a, int pops) { (void)va; (void)n; (void)a; (void)pops; exit(8); }
int d3d_native_take(uint32_t w, uint32_t h, uint32_t format, const d3d_native_format **out) { (void)w; (void)h; (void)format; (void)out; return 0; }
int h5r_store_etc2_rgba(const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t pitch, uint8_t *dst)
{ (void)rgba; (void)w; (void)h; (void)pitch; (void)dst; return 0; }

/* Guest memory: a bump allocator inside the reserved window. */
static uint32_t guest_top = 0x100000;
uint32_t void_galloc(uint32_t size)
{
    uint32_t at = guest_top;
    guest_top = (guest_top + size + 63u) & ~63u;
    if (!VirtualAlloc((void *)ADDR(at & ~4095u), ((at & 4095u) + size + 4095u) & ~4095u, MEM_COMMIT_, READWRITE_)) void_fatal("guest memory");
    return at;
}
void void_gfree(uint32_t va) { (void)va; }
int void_vm_readable(uint32_t va, uint32_t size) { (void)size; return va != 0; }
uint32_t void_thunk(void_fn f, const char *name) { (void)f; (void)name; return 0x7FF00000u; }

/* POSIX for one thread. */
int pthread_mutex_lock(pthread_mutex_t *m) { (void)m; return 0; }
int pthread_mutex_trylock(pthread_mutex_t *m) { (void)m; return 0; }
int pthread_mutex_unlock(pthread_mutex_t *m) { (void)m; return 0; }
int pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*f)(void *), void *p) { (void)t; (void)a; (void)f; (void)p; return 1; }
int pthread_attr_init(pthread_attr_t *a) { (void)a; return 0; }
int pthread_attr_destroy(pthread_attr_t *a) { (void)a; return 0; }
int pthread_attr_setdetachstate(pthread_attr_t *a, int s) { (void)a; (void)s; return 0; }
int pthread_once(pthread_once_t *o, void (*f)(void)) { if (!o->p) { o->p = o; f(); } return 0; }
int nanosleep(const struct timespec *a, struct timespec *b) { (void)a; (void)b; return 0; }
int usleep(unsigned us) { (void)us; return 0; }
int mkdir(const char *path, int mode) { (void)path; (void)mode; return -1; }
int sysinfo(struct sysinfo *s) { s->totalram = 4096; s->freeram = 2048; s->mem_unit = 1u << 20; return 0; }
int __system_property_get(const char *name, char *value) { strcpy(value, strcmp(name, "debug.homm5.h5r_msrtss") ? "" : "0"); return (int)strlen(value); }

/* the index copy of h5r_gles.c, which h5r_draw.c asks for */
int h5r_gles_index_copy, h5r_gles_geometry_sample;
uint32_t h5r_gles_place_indices(const void *src, uint32_t isize, uint32_t count, uint32_t *lo, uint32_t *hi)
{ (void)src; (void)isize; (void)count; (void)lo; (void)hi; return UINT32_MAX; }

/* ------------------------------------------------------------------ the driver */
int h5r_vk_driver_kind(void) { return H5R_VK_DRIVER_SYSTEM; }
const char *h5r_vk_driver_name(void) { return "PC"; }
int h5r_vk_driver_active(VkInstance i, VkPhysicalDevice g, const VkPhysicalDeviceProperties *p, uint32_t api)
{
    (void)i; (void)g; (void)api;
    vkc_bindings = p->limits.maxVertexInputBindings;
    printf("device: %s, subpixel bits %u, vertex bindings %u\n", p->deviceName, p->limits.subPixelPrecisionBits, vkc_bindings);
    return 1;
}
static PFN_vkCreateInstance real_instance;
static VkResult VKAPI_CALL create_instance(const VkInstanceCreateInfo *ci, const VkAllocationCallbacks *a, VkInstance *out)
{
    VkInstanceCreateInfo without = *ci;
    without.enabledExtensionCount = 1;                      /* VK_KHR_surface without Android's */
    return real_instance(&without, a, out);
}
int h5r_vk_open(char *error, size_t size)
{
    h5r_vk.GetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)GetProcAddress(driver, "vkGetInstanceProcAddr");
    if (!h5r_vk.GetInstanceProcAddr) h5r_vk.GetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)GetProcAddress(driver, "vk_icdGetInstanceProcAddr");
    if (!h5r_vk.GetInstanceProcAddr) { snprintf(error, size, "no entry point"); return 0; }
    real_instance = (PFN_vkCreateInstance)h5r_vk.GetInstanceProcAddr(NULL, "vkCreateInstance");
    h5r_vk.CreateInstance = create_instance;
    return real_instance != NULL;
}
int h5r_vk_load_instance(VkInstance instance, char *error, size_t size)
{
#define LOAD(name) if (!(h5r_vk.name = (PFN_vk##name)h5r_vk.GetInstanceProcAddr(instance, "vk" #name)) && !strstr(#name, "KHR")) { \
        snprintf(error, size, "no vk" #name); return 0; }
    H5R_VK_INSTANCE_FUNCTIONS(LOAD)
#undef LOAD
    return 1;
}
int h5r_vk_load_device(VkDevice device, char *error, size_t size)
{
#define LOAD(name) if (!(h5r_vk.name = (PFN_vk##name)h5r_vk.GetDeviceProcAddr(device, "vk" #name)) && !strstr(#name, "KHR")) { \
        snprintf(error, size, "no vk" #name); return 0; }
    H5R_VK_DEVICE_FUNCTIONS(LOAD)
#undef LOAD
    vkc_install();
    return 1;
}

/* ------------------------------------------------------------------ the interface */
typedef struct { float x, y, z; int16_t u, v; uint32_t color; float pad; } vertex;
static h5r_device *D;
static h5r_shader vs_ui, ps_color, ps_texture;
static h5r_decl decl;
static uint32_t rng = 12345;
static uint32_t next(void) { rng = rng * 1664525u + 1013904223u; return rng >> 8; }

static void upload(h5r_texture *t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, int seed, int alpha)
{
    static uint32_t staging;
    if (!staging) staging = void_galloc(512 * 512 * 4);
    uint32_t *p = (uint32_t *)GPTR(staging);
    for (uint32_t j = y; j < y + h; ++j)
        for (uint32_t i = x; i < x + w; ++i) {
            uint32_t r = (i * 5u + (uint32_t)seed * 40u) & 255u, g = (j * 7u) & 255u, b = ((i / 8u + j / 8u) & 1u) * 180u, a = 255;
            if ((i * 13u + j * 29u + (uint32_t)seed) % 23u == 0) { r = 255; g = 240; b = 190; }
            float dx = (float)(i % 64) - 31.5f, dy = (float)(j % 64) - 31.5f, rim = 30.0f - sqrtf(dx * dx + dy * dy);
            if (alpha) a = (uint32_t)(rim <= 0 ? 0 : rim >= 3 ? 255 : rim * 85.0f);
            if (alpha == 2) { r = r * a / 255u; g = g * a / 255u; b = b * a / 255u; }
            p[j * t->width + i] = a << 24 | r << 16 | g << 8 | b;
        }
    uint32_t rect[4] = { x, y, x + w, y + h };
    h5r_surface_upload_rect((h5r_surface *)void_com_host(h5r_texture_surface(t, 0, 0)), staging, rect);
}
static h5r_texture *image(uint32_t w, uint32_t h, int seed, int alpha)
{
    h5r_texture *t = h5r_texture_new(D, D3DRTYPE_TEXTURE, w, h, 1, 1, 0, 21, D3DPOOL_DEFAULT);
    h5r_texture_wrap(t);
    upload(t, 0, 0, w, h, seed, alpha);
    return t;
}

static vertex vertices[4 * 256];
static uint16_t indices[6 * 256];
static int quads;
static float inset;                         /* half a texel where the interface is magnified, as the game does */
static void quad(float x, float y, float w, float h, float u0, float v0, float u1, float v1, uint32_t color)
{
    vertex *v = &vertices[4 * quads++];
    const float xs[2] = { x, x + w }, ys[2] = { y, y + h }, us[2] = { u0 + inset, u1 - inset }, vs[2] = { v0 + inset, v1 - inset };
    for (int i = 0; i < 4; ++i) v[i] = (vertex){ xs[i & 1], ys[i >> 1], 0.25f, (int16_t)(us[i & 1] * 8.0f), (int16_t)(vs[i >> 1] * 8.0f), color, 0 };
}
static void batch(h5r_texture *t, int texture_only)
{
    if (!quads) return;
    D->st.textures[0] = t;
    D->st.ps = texture_only ? &ps_texture : &ps_color;
    D->st.vs_f[16][0] = 1.0f / (8.0f * (float)t->width);
    D->st.vs_f[16][1] = 1.0f / (8.0f * (float)t->height);
    ++D->constant_generation[0];
    h5r_draw_primitive(D, 4, 0, 2u * (uint32_t)quads, 1, 0, 0, 4u * (uint32_t)quads, vertices, sizeof(vertex), indices, 0);
    quads = 0;
}

static const h5r_lib_shader *entry(int pixel, uint64_t hash)
{
    for (uint32_t i = 0; i < h5r_shader_library.shader_count; ++i)
        if (h5r_shader_library.shaders[i].pixel == pixel && h5r_shader_library.shaders[i].hash == hash) return &h5r_shader_library.shaders[i];
    printf("the library lacks a shader\n");
    exit(7);
}

/* CreateDevice and Reset, as h5r_device.c make_backbuffer orders them. */
static h5r_surface *depth;
static void backbuffer(uint32_t w, uint32_t h)
{
    h5r_ui_release(D);
    h5r_surface *old = D->backbuffer, *old_depth = depth;
    D->pp[0] = w; D->pp[1] = h;
    D->backbuffer = D->rt[0] = h5r_surface_new(D, w, h, 22, D3DUSAGE_RENDERTARGET, D3DPOOL_DEFAULT, 0);
    D->backbuffer->img.is_backbuffer = 1;
    depth = D->ds = h5r_surface_new(D, w, h, 75, D3DUSAGE_DEPTHSTENCIL, D3DPOOL_DEFAULT, 0);
    if (!D->backbuffer->has_gpu || !depth->has_gpu) { printf("no back buffer\n"); exit(7); }
    if (old) void_com_release(&old->com);
    if (old_depth) void_com_release(&old_depth->com);
    D->be->backbuffer(D);
    D->st.viewport[2] = w; D->st.viewport[3] = h; D->st.scissor[2] = w; D->st.scissor[3] = h;
    D->st.vs_f[10][0] = 2.0f / (float)w; D->st.vs_f[11][1] = -2.0f / (float)h;
    ++D->constant_generation[0];
}

enum { FRAMES = 300 };
int main(int argc, char **argv)
{
    if (argc < 6) return 2;
    driver = LoadLibraryExA(argv[1], NULL, strpbrk(argv[1], "/\\") ? OWN_FOLDER : 0);
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!driver) { printf("no driver %s\n", argv[1]); return 77; }
    data_folder = argv[3];
    int game_filter = atoi(argv[5]);
    for (int i = 6; i < argc; ++i) {
        vkc_fail_image |= !strcmp(argv[i], "fail=image"); vkc_fail_memory |= !strcmp(argv[i], "fail=memory");
        vkc_fail_fill |= !strcmp(argv[i], "fail=fill"); vkc_fail_read |= !strcmp(argv[i], "fail=read"); vkc_slow |= !strcmp(argv[i], "slow");
    }
    FILE *out = fopen(argv[4], "wb");
    if (!out) return 2;
    if (!VirtualAlloc((void *)VOID_GUEST_BASE, 1ull << 32, MEM_RESERVE_, READWRITE_)) return 75;       /* taken by this start: run() starts again */
    h5r_lib_set_folder(argv[2]);
    if (!h5r_lib_load()) return 2;
    D = (h5r_device *)calloc(1, sizeof *D);
    D->be = &h5r_vulkan_backend; D->backend_kind = H5R_BACKEND_VULKAN;
    if (!D->be->init(NULL)) return 77;
    h5r_dev = D;
    D->pp[6] = 1; D->pp[9] = 1; D->pp[10] = 75; D->pp[13] = 0x80000000u;
    vs_ui.lib = entry(0, 0xF2620252B1D9464Aull); vs_ui.major = 1; vs_ui.minor = 1;
    ps_color.lib = entry(1, 0xE694C69233DF84C3ull); ps_texture.lib = entry(1, 0x8C595128655B72BEull);
    ps_color.pixel = ps_texture.pixel = 1; ps_color.major = ps_texture.major = 1; ps_color.minor = ps_texture.minor = 1;
    decl.count = 3; decl.decode_vulkan = -1; decl.dev = D;
    decl.el[0] = (d3d_vertex_element){ 0, 0, 2, 0, 0, 0 };
    decl.el[1] = (d3d_vertex_element){ 0, 12, 6, 0, 5, 0 };
    decl.el[2] = (d3d_vertex_element){ 0, 16, 4, 0, 6, 0 };           /* the shader takes its colour from TANGENT */
    D->st.decl = &decl; D->st.vs = &vs_ui;
    uint32_t *rs = D->st.rs;
    rs[8] = 3; rs[22] = 1; rs[23] = 4; rs[168] = 15; rs[171] = 1; rs[25] = 8; rs[19] = 5; rs[20] = 6; rs[193] = 0xFFFFFFFFu; rs[58] = rs[59] = 0xFFFFFFFFu;
    D->st.viewport_z[1] = 1.0f;
    for (int i = 0; i < 16; ++i) D->st.stream_freq[i] = 1;
    D->st.vs_f[10][3] = -1.0f; D->st.vs_f[11][3] = 1.0f; D->st.vs_f[12][2] = 1.0f; D->st.vs_f[13][3] = 1.0f;
    for (int s = 0; s < 20; ++s) { D->st.ss[s][1] = D->st.ss[s][2] = 3; D->st.ss[s][5] = D->st.ss[s][6] = 2; D->st.ss[s][9] = 1; }
    for (int q = 0; q < 256; ++q) for (int i = 0; i < 6; ++i) indices[6 * q + i] = (uint16_t)(4 * q + "\0\1\2\2\1\3"[i]);
    backbuffer(640, 360);
    h5r_texture *panel = image(256, 256, 1, 0), *icons = image(256, 256, 2, 1), *glow = image(256, 64, 3, 2);
    float zoom = 2.0f;
    uint32_t shots = 0, held = 0, held_frames = 0;
    static uint8_t pixels[1600 * 900 * 4];
    filter_option = game_filter;
    for (int f = 0; f < FRAMES; ++f) {
        /* what happens to a running game */
        if (f == 14) upload(icons, 10, 10, 100, 100, 9, 1);                     /* new texels in a used texture, under kept quads */
        if (f == 24) { void_com_release(&glow->com); glow = image(256, 64, 5, 2); }   /* freed and made again: often the same address */
        if (f == 34) filter_option = game_filter == 4 ? 3 : 4;                  /* another filter */
        if (f == 54) filter_option = game_filter;
        if (f == 74) { window_w = 1100; window_h = 620; }                       /* the window's size: a new canvas */
        if (f == 94) backbuffer(800, 450);                                      /* Reset */
        if (f == 114) { zoom = 1.0f; window_w = 800; window_h = 450; }          /* the interface at 100 %, texel for pixel */
        if (f == 262) { zoom = 2.0f; }
        uint32_t color = 0xFF304060u;
        D->be->clear(D, 0, NULL, 3u, color, 1.0f, 0);
        rs[27] = 0;
        float off = -0.5f;
        inset = zoom == 1.0f ? 0.0f : 0.5f;
        for (int i = 0; i < 3; ++i) quad(off + (float)(i * 190), off + 230, 90 * zoom, 60 * zoom, 0.0f, 60.0f * (float)i, 90.0f, 60.0f * (float)i + 60.0f, 0xFFFFFFFFu);
        batch(panel, f & 1);
        rs[27] = 1; rs[19] = 5; rs[20] = 6;
        for (int i = 0; i < 8; ++i)
            quad(off + (float)(i % 4 * 140 + 10) + (i == 5 ? (float)f : 0.0f), off + (float)(i / 4 * 110 + 4), 48 * zoom, 48 * zoom, (float)(i % 4 * 64) + 8, (float)(i / 4 * 64) + 8,
                (float)(i % 4 * 64) + 56, (float)(i / 4 * 64) + 56, i == 2 ? (uint32_t)(20 + f % 200) << 24 | 0xFFFFFFu : 0xFFFFFFFFu);
        batch(icons, 0);
        /* a frame counter: a picture that is new every fourth frame */
        quad(off + 560, off + 10, 30 * zoom, 30 * zoom, (float)(f / 4 % 20 * 4) + 8, 130, (float)(f / 4 % 20 * 4) + 38, 160, 0xFFFFFFFFu);
        batch(icons, 0);
        rs[19] = 2;
        for (int i = 0; i < 3; ++i) quad(off + (float)(i * 150 + 40), off + 200, 56 * zoom, 40 * zoom, (float)(i * 64) + 4, 8, (float)(i * 64) + 60, 48, 0xFFC0C0C0u);
        batch(glow, 0);
        h5r_xt_flush(D);
        if (f == 48) filter_option = 1;                                         /* bilinear, after this frame read the atlas: it goes */
        h5r_ui_cache_frame(D);
        int live = 0;
        for (int i = 0; i < vkc_images_count; ++i) live |= vkc_images[i].alive && vkc_images[i].atlas;
        held_frames += (uint32_t)live;
        if (f == 53 || f == 250) held |= live ? 1u << (f == 250) : 0;           /* after the option and after 100 % */
        if (f % 9 == 5 || (f > 260 && f % 4 == 0) || f == 15 || f == 25 || f == 35 || f == 95) {
            h5r_image *shown = h5r_present_image(D);
            uint32_t rect[4] = { 0, 0, shown->width, shown->height }, head[3] = { (uint32_t)f, shown->width, shown->height };
            if (!D->be->image_read(D, shown, 0, 0, rect, pixels, shown->width * 4)) { printf("no picture\n"); return 6; }
            fwrite(head, 4, 3, out);
            fwrite(pixels, 4, (size_t)shown->width * shown->height, out);
            ++shots;
        }
        D->be->present(D);
        D->ui_active = 0;
        D->ui_depth_source = NULL;
        ++D->frame;
    }
    fclose(out);
    h5r_ui_release(D);
    void_com_release(&panel->com); void_com_release(&icons->com); void_com_release(&glow->com);
    D->be->finish(D);
    int left = 0;
    for (int i = 0; i < vkc_images_count; ++i) left += vkc_images[i].alive && vkc_images[i].atlas;
    for (int i = 0; i < vkc_trace_count; ++i) printf("ATLAS %5d x %s\n", vkc_trace[i].count, vkc_trace[i].text);
    char *line = strtok(logged, "\n");
    for (; line; line = strtok(NULL, "\n")) printf("LOG %s\n", line);
    printf("RESULT {\"shots\": %u, \"errors\": %d, \"checks\": %d, \"submits\": %llu, \"atlases\": %d, \"atlas_draws\": %d, \"atlas_reads\": %d, \"held_after_off\": %u, "
        "\"held_after_100\": %u, \"atlas_frames\": %u, \"left\": %d, \"failed\": %d, \"moved\": %d}\n", shots, vkc_errors, vkc_checks, (unsigned long long)vkc_submits, vkc_atlases,
        vkc_atlas_draws, vkc_atlas_reads, held & 1u, held >> 1 & 1u, held_frames, left, vkc_failed, vkc_moved);
    return vkc_errors ? 5 : 0;
}
