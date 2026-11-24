/* The GL side of Direct3D 9: EGL, render targets, state, draws, blits, present. */
#define _GNU_SOURCE
#include "d3d9_internal.h"
#include "d3d9_thread.inc"
#include "touch.h"
#include <time.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <math.h>
#include <sys/stat.h>
#include <errno.h>
#include "perf_diag.h"
#include <stdatomic.h>

static EGLDisplay egl_display = EGL_NO_DISPLAY;
static EGLContext egl_context = EGL_NO_CONTEXT;
static EGLSurface egl_surface = EGL_NO_SURFACE;
static int window_mode;
static int egl_swap_interval = 1;
static int dump_every;
d3d_gl_limits_t d3d_gl_limits;
static uint32_t trace_frame;   /* defined with the tracing helpers */
static GLuint vao;
static GLuint upload_unit = 31;   /* texture uploads bind here, away from the sampler units */
#define FB_UNKNOWN 0xFFFFFFFFu
/* Binding caches (see bind_texture and d3d_gl_bind_targets). */
static GLuint unit_tex[32], unit_sampler[32];
static GLenum unit_target[32];
static int active_unit = -1;
static uint64_t draw_calls;   /* for the per-frame statistics */
static uint64_t vb_upload_calls, vb_upload_bytes, vb_upload_frame_bytes, vb_upload_peak_bytes, vb_sparse_calls, vb_sparse_saved;
typedef struct { GLuint buffer; GLint size; GLenum type; GLboolean norm; GLsizei stride; uintptr_t offset; GLuint divisor; } attr_state;
static attr_state attr_cache[16];
static GLuint elem_buffer = FB_UNKNOWN;
static int attr_cache_ready;
static int raster_state_valid;
static uint64_t frame_deadline_ns, frame_period_ns;       /* the game's thread: frame limiter */
/* Render thread -> game: a window surface to present into; the limiter starts over. */
static _Atomic int surface_live, pace_restart;
void d3d_rt_settle(void);
void d3d_rt_mirror_frame(uint32_t frame);
extern uint32_t d3d_constant_generation;
/* Swap chain MSAA (see the MSAA section) and the gamma ramp pass (before present). */
typedef void (*fb_texture_ms_fn)(GLenum, GLenum, GLenum, GLuint, GLint, GLsizei);
static fb_texture_ms_fn fb_texture_ms;
static PFNGLRENDERBUFFERSTORAGEMULTISAMPLEEXTPROC rb_storage_ms;
uint32_t d3d_gl_msaa_counts;               /* bit n: n samples usable (2, 4); set by gl_init */
static void gamma_release(void);
static int xt_rect(d3d_device *d, const uint32_t in[4], uint32_t out[4]);
static void xt_canvas_resolve(void);
static int render_blur;                    /* render: port_battle_blur of this draw (see the UI state) */
static void activate_unit(GLuint unit);

/* Opt-in GPU render-span measurements; availability polling never stalls the pipeline. */
#define GPU_PROFILE_QUERIES 8
static PFNGLBEGINQUERYEXTPROC gpu_begin_query;
static PFNGLENDQUERYEXTPROC gpu_end_query;
static PFNGLGETQUERYOBJECTUI64VEXTPROC gpu_query_result;
static GLuint gpu_queries[GPU_PROFILE_QUERIES];
static uint32_t gpu_frames[GPU_PROFILE_QUERIES];
static uint64_t gpu_started_ns[GPU_PROFILE_QUERIES];
static unsigned char gpu_pending[GPU_PROFILE_QUERIES], gpu_valid[GPU_PROFILE_QUERIES];
static int gpu_active = -1, gpu_attempted;

static void gpu_profile_init(const char *extensions)
{
    char path[1100];
    snprintf(path, sizeof path, "%s/gpu-profile", void_data_dir());
    FILE *flag = fopen(path, "rb");
    if (!flag) return;
    fclose(flag);
    if (!extensions || !strstr(extensions, "GL_EXT_disjoint_timer_query")) {
        void_log("[gpu] EXT_disjoint_timer_query unavailable");
        return;
    }
    gpu_begin_query = (PFNGLBEGINQUERYEXTPROC)eglGetProcAddress("glBeginQueryEXT");
    gpu_end_query = (PFNGLENDQUERYEXTPROC)eglGetProcAddress("glEndQueryEXT");
    gpu_query_result = (PFNGLGETQUERYOBJECTUI64VEXTPROC)eglGetProcAddress("glGetQueryObjectui64vEXT");
    if (!gpu_begin_query || !gpu_end_query || !gpu_query_result) { gpu_begin_query = NULL; return; }
    GLint bits = 0, disjoint = 0;
    glGetQueryiv(GL_TIME_ELAPSED_EXT, GL_QUERY_COUNTER_BITS_EXT, &bits);
    if (!bits) { gpu_begin_query = NULL; void_log("[gpu] elapsed counter has no useful bits"); return; }
    glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
    glGenQueries(GPU_PROFILE_QUERIES, gpu_queries);
    void_log("[gpu] asynchronous render spans enabled (%d counter bits); spans can include GPU starvation by CPU submission", bits);
}

static void gpu_profile_begin(uint32_t frame)
{
    if (!gpu_begin_query || gpu_attempted) return;
    gpu_attempted = 1;
    for (unsigned i = 0; i < GPU_PROFILE_QUERIES; ++i) if (!gpu_pending[i]) {
        gpu_active = (int)i;
        gpu_frames[i] = frame;
        gpu_started_ns[i] = void_perf_now_ns();
        gpu_begin_query(GL_TIME_ELAPSED_EXT, gpu_queries[i]);
        break;
    }
}

static void gpu_profile_end(uint32_t frame)
{
    if (!gpu_begin_query) return;
    if (gpu_active >= 0) {
        gpu_end_query(GL_TIME_ELAPSED_EXT);
        gpu_pending[gpu_active] = gpu_valid[gpu_active] = 1;
        gpu_active = -1;
    }
    GLint disjoint = 0;
    glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
    if (disjoint) {
        memset(gpu_valid, 0, sizeof gpu_valid);
        void_log("[gpu] disjoint at frame %u; pending timings discarded", frame);
    }
    for (unsigned i = 0; i < GPU_PROFILE_QUERIES; ++i) if (gpu_pending[i]) {
        GLuint available = 0;
        glGetQueryObjectuiv(gpu_queries[i], GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available) continue;
        if (gpu_valid[i]) {
            GLuint64 elapsed = 0;
            gpu_query_result(gpu_queries[i], GL_QUERY_RESULT, &elapsed);
            if (elapsed <= void_perf_now_ns() - gpu_started_ns[i])
                void_log("[gpu] frame %u render_ns %llu", gpu_frames[i], (unsigned long long)elapsed);
            else void_log("[gpu] frame %u invalid timer result exceeds host interval", gpu_frames[i]);
        }
        gpu_pending[i] = 0;
    }
    gpu_attempted = 0;
}

/* The Android activity provides the window; the shell build has none. */
__attribute__((weak)) void *void_android_window(void) { return NULL; }
__attribute__((weak)) void void_android_frame_presented(void) {}
__attribute__((weak)) void *void_android_window_current(uint32_t *serial, int wait) { (void)wait; *serial = 0; return NULL; }
__attribute__((weak)) void void_android_window_ack(uint32_t serial) { (void)serial; }

/* Diagnostics (perf_diag.c): EGL_ANDROID_get_frame_timestamps on the window surface gives each
 * frame's GPU completion and display time a few frames later (render thread only). */
static int ts_supported, ts_enabled, diag_identity_sent;
static PFNEGLGETFRAMETIMESTAMPSANDROIDPROC ts_get;
typedef EGLBoolean (EGLAPIENTRYP next_frame_id_fn)(EGLDisplay, EGLSurface, EGLuint64KHR *);
static next_frame_id_fn ts_next_id;
static struct { EGLuint64KHR id; uint32_t frame; uint64_t swap_ns; int live; } ts_pending[8];
static _Atomic uint64_t swap_total_ns;       /* every eglSwapBuffers' time, for the game's thread */

static void timestamps_enable(EGLSurface surface)
{
    ts_enabled = 0;
    memset(ts_pending, 0, sizeof ts_pending);
    if (!void_diag_on || !ts_supported || surface == EGL_NO_SURFACE) return;
    ts_enabled = eglSurfaceAttrib(egl_display, surface, EGL_TIMESTAMPS_ANDROID, EGL_TRUE) == EGL_TRUE;
}

static void timestamps_before_swap(uint32_t frame, uint64_t now)
{
    if (!ts_enabled) return;
    EGLuint64KHR id = 0;
    if (!ts_next_id(egl_display, egl_surface, &id)) return;
    ts_pending[frame % 8u].id = id;
    ts_pending[frame % 8u].frame = frame;
    ts_pending[frame % 8u].swap_ns = now;
    ts_pending[frame % 8u].live = 1;
}

static void timestamps_after_swap(uint32_t frame)
{
    if (!ts_enabled) return;
    static const EGLint names[2] = { EGL_RENDERING_COMPLETE_TIME_ANDROID, EGL_DISPLAY_PRESENT_TIME_ANDROID };
    for (int i = 0; i < 8; ++i) {
        if (!ts_pending[i].live || frame - ts_pending[i].frame < 3u) continue;
        EGLnsecsANDROID values[2] = { EGL_TIMESTAMP_INVALID_ANDROID, EGL_TIMESTAMP_INVALID_ANDROID };
        if (!ts_get(egl_display, egl_surface, ts_pending[i].id, 2, names, values)) { ts_pending[i].live = 0; continue; }
        if ((values[0] == EGL_TIMESTAMP_PENDING_ANDROID || values[1] == EGL_TIMESTAMP_PENDING_ANDROID) &&
            frame - ts_pending[i].frame < 7u) continue;
        int64_t gpu = values[0] > 0 && (uint64_t)values[0] > ts_pending[i].swap_ns ? values[0] - (int64_t)ts_pending[i].swap_ns : -1;
        void_diag_gpu_frame(ts_pending[i].frame, gpu, values[1] > 0 ? values[1] : -1);
        ts_pending[i].live = 0;
    }
}

static void diag_identity(int ww, int wh, int rw, int rh)
{
    if (diag_identity_sent || !void_diag_on) return;
    diag_identity_sent = 1;
    const char *egl_names = eglQueryString(egl_display, EGL_EXTENSIONS);
    void_diag_egl(eglQueryString(egl_display, EGL_VENDOR), eglQueryString(egl_display, EGL_VERSION),
                  (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION), ts_supported,
                  egl_names && strstr(egl_names, "EGL_ANDROID_presentation_time") != NULL,
                  egl_names && strstr(egl_names, "EGL_KHR_fence_sync") != NULL, egl_swap_interval, ww, wh, rw, rh);
}

/* The window surface follows the activity's (android_main.c): the context
 * stays current on a 1x1 pbuffer while there is none. */
static EGLConfig egl_config;
static EGLSurface egl_pbuffer = EGL_NO_SURFACE;
static uint32_t egl_window_serial;

/* Take up the activity's current window if it changed since the last frame.
 * Without one (the app in the background) the game waits here, letting the
 * other guest threads run, until the activity has a surface again. */
static void follow_window(void)
{
    uint32_t serial;
    void *window = void_android_window_current(&serial, 0);
    if (serial == egl_window_serial) return;
    atomic_store(&pace_restart, 1);
    raster_state_valid = 0;
    eglMakeCurrent(egl_display, egl_pbuffer, egl_pbuffer, egl_context);
    if (egl_surface != EGL_NO_SURFACE) eglDestroySurface(egl_display, egl_surface);
    egl_surface = EGL_NO_SURFACE;
    atomic_store(&surface_live, 0);
    egl_window_serial = serial;
    void_android_window_ack(serial);
    if (!window) {
        void_log("[gl] surface gone: the game waits for the activity");
        d3d_rt_wait_begin();
        window = void_android_window_current(&serial, 1);
        d3d_rt_wait_end();
        egl_window_serial = serial;
    }
    egl_surface = eglCreateWindowSurface(egl_display, egl_config, (EGLNativeWindowType)window, NULL);
    if (egl_surface == EGL_NO_SURFACE || !eglMakeCurrent(egl_display, egl_surface, egl_surface, egl_context)) {
        void_log("[gl] new window surface failed %04X", eglGetError());
        eglMakeCurrent(egl_display, egl_pbuffer, egl_pbuffer, egl_context);
        egl_surface = EGL_NO_SURFACE;
    } else {
        eglSwapInterval(egl_display, 1);
        atomic_store(&surface_live, 1);
        timestamps_enable(egl_surface);
        void_log("[gl] presenting into a new window surface");
    }
    void_android_window_ack(serial);
}

static int gl_init(void)
{
    raster_state_valid = 0;
    if (egl_context != EGL_NO_CONTEXT) {
        if (!vao) { glGenVertexArrays(1, &vao); glBindVertexArray(vao); }
        return 1;
    }
    egl_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(egl_display, NULL, NULL)) { void_log("[gl] eglInitialize failed %04X", eglGetError()); return 0; }
    void *window = void_android_window_current(&egl_window_serial, 1);   /* NULL in the shell build */
    window_mode = window != NULL;
    const EGLint attrs[] = {
        EGL_SURFACE_TYPE, window_mode ? EGL_WINDOW_BIT | EGL_PBUFFER_BIT : EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_DEPTH_SIZE, 0, EGL_STENCIL_SIZE, 0, EGL_NONE };
    EGLConfig config;
    EGLint n = 0;
    if (!eglChooseConfig(egl_display, attrs, &config, 1, &n) || !n) { void_log("[gl] no EGL config"); return 0; }
    egl_config = config;
    const EGLint ctx_attrs[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_CONTEXT_MINOR_VERSION_KHR, 2, EGL_NONE };
    egl_context = eglCreateContext(egl_display, config, EGL_NO_CONTEXT, ctx_attrs);
    if (egl_context == EGL_NO_CONTEXT) { void_log("[gl] eglCreateContext failed %04X", eglGetError()); return 0; }
    const EGLint pb[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
    if (window_mode) {
        egl_surface = eglCreateWindowSurface(egl_display, config, (EGLNativeWindowType)window, NULL);
        egl_pbuffer = eglCreatePbufferSurface(egl_display, config, pb);
    } else {
        egl_surface = eglCreatePbufferSurface(egl_display, config, pb);
    }
    if (egl_surface == EGL_NO_SURFACE || !eglMakeCurrent(egl_display, egl_surface, egl_surface, egl_context)) {
        void_log("[gl] EGL surface/current failed %04X", eglGetError());
        return 0;
    }
    if (window_mode) eglSwapInterval(egl_display, 1);
    atomic_store(&surface_live, window_mode);
    if (void_diag_on) {
        const char *egl_extensions = eglQueryString(egl_display, EGL_EXTENSIONS);
        ts_get = (PFNEGLGETFRAMETIMESTAMPSANDROIDPROC)eglGetProcAddress("eglGetFrameTimestampsANDROID");
        ts_next_id = (next_frame_id_fn)eglGetProcAddress("eglGetNextFrameIdANDROID");
        ts_supported = egl_extensions && strstr(egl_extensions, "EGL_ANDROID_get_frame_timestamps") && ts_get && ts_next_id;
        if (window_mode) timestamps_enable(egl_surface);
    }
    void_log("[gl] %s / %s / %s (%s)", glGetString(GL_VENDOR), glGetString(GL_RENDERER), glGetString(GL_VERSION),
        window_mode ? "window" : "pbuffer");
    GLint value = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &value); d3d_gl_limits.max_texture = (uint32_t)value;
    glGetIntegerv(GL_MAX_3D_TEXTURE_SIZE, &value); d3d_gl_limits.max_3d_texture = (uint32_t)value;
    glGetIntegerv(GL_MAX_DRAW_BUFFERS, &value); d3d_gl_limits.max_draw_buffers = (uint32_t)value;
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    d3d_gl_limits.astc_ldr = extensions && strstr(extensions, "GL_KHR_texture_compression_astc_ldr") != NULL;
    d3d_gl_limits.max_anisotropy = 1.0f;
    GLint extension_count = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &extension_count);
    for (GLint i = 0; i < extension_count; ++i) {
        const char *extension = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i);
        if (extension && !strcmp(extension, "GL_EXT_texture_filter_anisotropic")) {
            glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &d3d_gl_limits.max_anisotropy);
            break;
        }
    }
    gpu_profile_init(extensions);
    d3d_gl_msaa_counts = 0;
    if (extensions && strstr(extensions, "GL_EXT_multisampled_render_to_texture2") && !getenv("VOID_NO_MSAA")) {
        fb_texture_ms = (fb_texture_ms_fn)eglGetProcAddress("glFramebufferTexture2DMultisampleEXT");
        rb_storage_ms = (PFNGLRENDERBUFFERSTORAGEMULTISAMPLEEXTPROC)eglGetProcAddress("glRenderbufferStorageMultisampleEXT");
        if (!rb_storage_ms) fb_texture_ms = NULL;
        GLint max_samples = 0;
        glGetIntegerv(GL_MAX_SAMPLES_EXT, &max_samples);
        for (int s = 2; fb_texture_ms && s <= 4 && s <= max_samples; s *= 2) d3d_gl_msaa_counts |= 1u << s;
    }
    void_log("[gl] limits: texture %u, 3D texture %u, draw buffers %u, ASTC %s, MSAA%s%s", d3d_gl_limits.max_texture,
        d3d_gl_limits.max_3d_texture, d3d_gl_limits.max_draw_buffers, d3d_gl_limits.astc_ldr ? "yes" : "no",
        (d3d_gl_msaa_counts & 4u) ? " 2x" : " none", (d3d_gl_msaa_counts & 16u) ? " 4x" : "");
    const char *dump = getenv("VOID_DUMP_FRAMES");
    dump_every = dump ? atoi(dump) : 0;
    const char *trace = getenv("VOID_TRACE_FRAME");
    if (trace) trace_frame = (uint32_t)strtoul(trace, NULL, 10);
    glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &value);
    upload_unit = value > 32 ? 31u : (GLuint)(value > 21 ? value - 1 : 21);
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    return 1;
}

static void run_gl_init(void *ok) { *(int *)ok = gl_init(); }

/* The game's thread: the render thread (d3d9_thread.c) creates the context and
 * owns it from here on. */
int d3d_gl_init(void)
{
    frame_deadline_ns = 0;
    d3d_rt_start();
    int ok = 0;
    d3d_rt_sync(run_gl_init, &ok);
    if (ok) d3d_rt_settle();
    return ok;
}

static void run_present_interval(void *args)
{
    egl_swap_interval = *(const int *)args;
    if (window_mode && egl_surface != EGL_NO_SURFACE && !eglSwapInterval(egl_display, egl_swap_interval))
        void_log("[gl] swap interval %d rejected: %04X", egl_swap_interval, eglGetError());

}

static int game_swap_interval = 1;   /* the game's thread: D3DPRESENT_INTERVAL_IMMEDIATE -> 0 */

void d3d_gl_set_present_interval(uint32_t interval)
{
    int swap = interval == 0x80000000u ? 0 : 1;
    frame_deadline_ns = 0;
    game_swap_interval = swap;
    d3d_rt_call(run_present_interval, &swap, sizeof swap);
}

/* The GL error state, for checks made on the game's thread. */
GLenum d3d_gl_error(void);
static void run_gl_error(void *out) { *(GLenum *)out = glGetError(); }
GLenum d3d_gl_error(void)
{
    GLenum e = GL_NO_ERROR;
    d3d_rt_sync(run_gl_error, &e);
    return e;
}

/* ------------------------------------------------------------- targets */
static GLuint fbo, read_fbo, draw_fbo;

static void attach(GLenum fb_target, GLenum attachment, d3d_surface *s)
{
    /* Scratch FBOs must not retain smaller attachments from an earlier blit. */
    glFramebufferTexture2D(fb_target, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
    GLenum buffer = attachment == GL_COLOR_ATTACHMENT0 ? GL_COLOR_ATTACHMENT0 : GL_NONE;
    if (buffer == GL_NONE) glFramebufferTexture2D(fb_target, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    if (fb_target != GL_READ_FRAMEBUFFER) glDrawBuffers(1, &buffer);
    if (fb_target != GL_DRAW_FRAMEBUFFER) glReadBuffer(buffer);
    if (!s) { glFramebufferTexture2D(fb_target, attachment, GL_TEXTURE_2D, 0, 0); return; }
    GLenum target;
    GLint level, layer;
    GLuint tex = d3d_surface_gl_texture(s, &target, &level, &layer);
    if (target == GL_TEXTURE_3D) glFramebufferTextureLayer(fb_target, attachment, tex, level, layer);
    else glFramebufferTexture2D(fb_target, attachment, target, tex, level);
}

static GLenum depth_attachment(const d3d_surface *s)
{
    return s && s->fmt && s->fmt->stencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT;
}

/* ------------------------------------------------------------- tracing
 * VOID_TRACE_FRAME=N logs every target change, clear, draw and blit of frame
 * N and dumps each render target when the frame leaves it (and the back
 * buffer at present) to <data>/frames/trace_N_SEQ.bmp, clamped to [0, 1]. */
static uint32_t trace_frame = 0xFFFFFFFFu;
static unsigned trace_seq;
static d3d_surface *trace_rt;

static int tracing(d3d_device *d) { return d->frame == trace_frame; }
#define RDEV d3d_rt_device()   /* the render thread's device */
void d3d_shader_trace(void);

/* VOID_TRACE_DIFF: render target 0 before each traced draw, to report what
 * the draw changed. */
static uint8_t *trace_before;
static uint32_t trace_before_w, trace_before_h;

static int trace_read_rt0(d3d_device *d, uint8_t **out, uint32_t *w, uint32_t *h)
{
    d3d_surface *s = d->rt[0];
    if (!s || !s->fmt || s->fmt->is_float || s->fmt->depth) return 0;
    *w = s->width; *h = s->height;
    *out = (uint8_t *)malloc((size_t)s->width * s->height * 4);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glReadPixels(0, 0, (GLsizei)s->width, (GLsizei)s->height, GL_RGBA, GL_UNSIGNED_BYTE, *out);
    return glGetError() == GL_NO_ERROR;
}

/* Whether the current frame is being traced (for the other D3D9 files). */
int d3d_trace_active(void) { return g_d3d_device && tracing(g_d3d_device); }

/* Trace the next frame (scripted "trace"). */
void d3d_request_trace(void) { if (g_d3d_device) trace_frame = g_d3d_device->frame + 1; }

static uint32_t shader_tag(const void *shader)
{
    if (!shader) return 0;
    const d3d_shader *sh = (const d3d_shader *)shader;
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < sh->size; ++i) h = (h ^ sh->bytecode[i]) * 16777619u;
    return h;
}

static void trace_dump(d3d_device *d, d3d_surface *s, const char *why)
{
    if (!s || !s->fmt || s->fmt->depth) return;
    uint32_t w = s->width, h = s->height, rect[4] = { 0, 0, w, h };
    float *px = (float *)malloc((size_t)w * h * 16);
    if (!d3d_gl_read_rgba(s, rect, px)) {
        void_log("[trace] %s: surface %ux%u fmt %u unreadable", why, w, h, s->format);
        free(px);
        return;
    }
    float lo[4] = { 1e30f, 1e30f, 1e30f, 1e30f }, hi[4] = { -1e30f, -1e30f, -1e30f, -1e30f };
    for (size_t i = 0; i < (size_t)w * h; ++i)
        for (int k = 0; k < 4; ++k) {
            float v = px[4 * i + k];
            if (v < lo[k]) lo[k] = v;
            if (v > hi[k]) hi[k] = v;
        }
    char path[1100];
    snprintf(path, sizeof path, "%s/frames", void_data_dir());
    mkdir(path, 0775);
    snprintf(path, sizeof path, "%s/frames/trace_%u_%03u.bmp", void_data_dir(), d->frame, trace_seq++);
    FILE *f = fopen(path, "wb");
    if (f) {
        uint32_t row = w * 3, pad = (4 - row % 4) % 4, size = 54 + (row + pad) * h;
        uint8_t header[54] = { 'B', 'M' };
        memcpy(header + 2, &size, 4);
        uint32_t v = 54; memcpy(header + 10, &v, 4);
        v = 40; memcpy(header + 14, &v, 4);
        memcpy(header + 18, &w, 4); memcpy(header + 22, &h, 4);
        header[26] = 1; header[28] = 24;
        fwrite(header, 1, 54, f);
        uint8_t zero[4] = {0};
        for (uint32_t y = h; y-- > 0;) {
            for (uint32_t x = 0; x < w; ++x) {
                const float *c = px + 4 * ((size_t)y * w + x);
                uint8_t bgr[3];
                for (int k = 0; k < 3; ++k) {
                    float t = c[2 - k];
                    bgr[k] = (uint8_t)(t <= 0.0f ? 0 : t >= 1.0f ? 255 : t * 255.0f + 0.5f);
                }
                fwrite(bgr, 1, 3, f);
            }
            fwrite(zero, 1, pad, f);
        }
        fclose(f);
    }
    void_log("[trace] %s: %ux%u fmt %u -> %s  r[%g,%g] g[%g,%g] b[%g,%g] a[%g,%g]", why, w, h, s->format, path,
        lo[0], hi[0], lo[1], hi[1], lo[2], hi[2], lo[3], hi[3]);
    free(px);
}

/* What the render framebuffer object has attached. Re-attaching the very same
 * texture still ends a tiler's render pass (Mali stores and reloads every
 * tile), and the map set its depth surface ~290 times a frame: only real
 * changes reach GL. A deleted texture's name can come back, so deletion
 * forgets it (d3d_gl_forget_texture). */
typedef struct { GLuint tex; GLenum target; GLint level, layer; GLsizei samples; } fb_attachment;
static fb_attachment fb_color[4] = { { FB_UNKNOWN, 0, 0, 0, 0 }, { FB_UNKNOWN, 0, 0, 0, 0 }, { FB_UNKNOWN, 0, 0, 0, 0 },
                                     { FB_UNKNOWN, 0, 0, 0, 0 } };
static fb_attachment fb_depth = { FB_UNKNOWN, 0, 0, 0, 0 };
static GLenum fb_depth_point = FB_UNKNOWN, fb_bufs[4];
static uint32_t fb_depth_w, fb_depth_h;
static GLsizei fb_buf_count = -1;

/* ---------------------------------------------------------------- MSAA
 * Multisampling of the swap chain, the game's FSAA option (0x00A3F980:
 * D3DMULTISAMPLE_NONMASKABLE at quality min(levels, gfx_fsaa) - 1), through
 * GL_EXT_multisampled_render_to_texture2. The swap chain exposes the single-
 * sample textures the bridge reads. Color resolves as the render pass ends.
 * Depth/stencil stays in a renderbuffer across passes because a resolve
 * can invalidate a multisampled depth texture. Other targets and the
 * full-resolution UI stay single sample. */
typedef void (*fb_texture_ms_fn)(GLenum, GLenum, GLenum, GLuint, GLint, GLsizei);
static fb_texture_ms_fn fb_texture_ms;      /* glFramebufferTexture2DMultisampleEXT, from gl_init */
static GLuint msaa_color_tex, msaa_depth_tex;   /* render: the swap chain's textures */
static GLenum msaa_depth_point;
static GLsizei msaa_samples;
static GLuint msaa_depth_buffer;

static void msaa_depth_release(void)
{
    if (msaa_depth_buffer) glDeleteRenderbuffers(1, &msaa_depth_buffer);
    msaa_depth_buffer = 0;
}

static fb_attachment attachment_of(d3d_surface *s)
{
    fb_attachment a = { 0, GL_TEXTURE_2D, 0, 0, 0 };
    if (s) a.tex = d3d_surface_gl_texture(s, &a.target, &a.level, &a.layer);
    return a;
}

static int same_attachment(fb_attachment a, fb_attachment b)
{
    return a.tex == b.tex && a.target == b.target && a.level == b.level && a.layer == b.layer && a.samples == b.samples;
}

static void put_attachment(GLenum point, fb_attachment a)
{
    if (!a.tex) glFramebufferTexture2D(GL_FRAMEBUFFER, point, GL_TEXTURE_2D, 0, 0);
    else if (a.samples && a.tex == msaa_depth_tex && msaa_depth_buffer)
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, point, GL_RENDERBUFFER, msaa_depth_buffer);
    else if (a.samples && fb_texture_ms) fb_texture_ms(GL_FRAMEBUFFER, point, GL_TEXTURE_2D, a.tex, 0, a.samples);
    else if (a.target == GL_TEXTURE_3D) glFramebufferTextureLayer(GL_FRAMEBUFFER, point, a.tex, a.level, a.layer);
    else glFramebufferTexture2D(GL_FRAMEBUFFER, point, a.target, a.tex, a.level);
}

void d3d_gl_forget_texture(GLuint tex)
{
    for (int i = 0; i < 32; ++i) if (unit_tex[i] == tex) unit_tex[i] = 0;   /* deletion unbinds it everywhere */
    for (int i = 0; i < 4; ++i) if (fb_color[i].tex == tex) fb_color[i].tex = FB_UNKNOWN;
    if (fb_depth.tex == tex) { fb_depth.tex = FB_UNKNOWN; fb_depth_point = FB_UNKNOWN; }
    if (msaa_color_tex == tex) { msaa_color_tex = 0; msaa_samples = 0; }
    if (msaa_depth_tex == tex) {
        msaa_depth_tex = 0;
        msaa_depth_release();
    }
}

/* The main framebuffer holds multisampled attachments: blits must not write through it. */
static int fbo_multisampled(void) { return fb_color[0].samples > 0 || fb_depth.samples > 0; }

typedef struct { GLuint color, depth; GLenum depth_point; GLsizei samples; } msaa_args;
static void run_set_msaa(void *args)
{
    const msaa_args *a = (const msaa_args *)args;
    msaa_color_tex = a->color; msaa_depth_tex = a->depth; msaa_depth_point = a->depth_point;
    msaa_samples = fb_texture_ms && a->color ? a->samples : 0;
    for (int i = 0; i < 4; ++i) fb_color[i].tex = FB_UNKNOWN;
    fb_depth.tex = FB_UNKNOWN; fb_depth_point = FB_UNKNOWN;
    if (RDEV) RDEV->fbo_dirty = 1;
    void_log("[gl] swap chain multisampling: %d samples", (int)msaa_samples);
}

/* The game's thread (CreateDevice, Reset): the surfaces' GL objects exist by then on the render thread. */
static void run_msaa_names(void *args)
{
    msaa_args *a = (msaa_args *)args;
    d3d_surface **s = (d3d_surface **)(a + 1);
    GLenum target; GLint level, layer;
    a->color = s[0] ? d3d_surface_gl_texture(s[0], &target, &level, &layer) : 0;
    a->depth = s[1] ? d3d_surface_gl_texture(s[1], &target, &level, &layer) : 0;
    a->depth_point = s[1] && s[1]->fmt && s[1]->fmt->stencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT;
    msaa_depth_release();
    if (fb_texture_ms && a->samples && a->depth && s[1]->fmt) {
        glGenRenderbuffers(1, &msaa_depth_buffer);
        glBindRenderbuffer(GL_RENDERBUFFER, msaa_depth_buffer);
        rb_storage_ms(GL_RENDERBUFFER, a->samples, s[1]->fmt->internal, (GLsizei)s[1]->width, (GLsizei)s[1]->height);
        GLenum e = glGetError();
        glBindRenderbuffer(GL_RENDERBUFFER, 0);
        if (!msaa_depth_buffer || e) {
            void_log("[gl] MSAA depth storage failed: %04X", e);
            msaa_depth_release();
            a->samples = 0;
        }
    }
    run_set_msaa(a);
}
void d3d_gl_set_msaa(d3d_surface *color, d3d_surface *depth, int samples)
{
    struct { msaa_args a; d3d_surface *s[2]; } args = { { 0, 0, 0, (GLsizei)samples }, { color, depth } };
    d3d_rt_call(run_msaa_names, &args, sizeof args);
}

/* D3D9 quality levels of D3DMULTISAMPLE_NONMASKABLE: 4 when 4x works (levels
 * 0..2 draw 2x, 3 draws 4x: the game's options 2 and 4 select levels 1 and 3), 2
 * with only 2x, 0 without. */
uint32_t d3d_gl_msaa_levels(void)
{
    return (d3d_gl_msaa_counts & (1u << 4)) ? 4u : (d3d_gl_msaa_counts & (1u << 2)) ? 2u : 0u;
}

/* Samples drawn for a D3DPRESENT_PARAMETERS multisample type and quality (0: single sample). */
int d3d_gl_msaa_count(uint32_t type, uint32_t quality)
{
    if (type == 1) {
        uint32_t levels = d3d_gl_msaa_levels();
        if (!levels || quality >= levels) return 0;
        return quality >= 3 && (d3d_gl_msaa_counts & (1u << 4)) ? 4 : 2;
    }
    return type >= 2 && type <= 16 && (d3d_gl_msaa_counts & (1u << type)) ? (int)type : 0;
}

/* ----------------------------------------------------- transition targets
 * port_battle_blur: the battle-entry transition (0x00CB31E0) captures the
 * adventure frame into a 256x256 render target (StretchRect, 0x00C2FF20),
 * renders the battle once into another and zooms both across the screen as
 * two draws of ten translucent quads (0x00CB2E10, 0x00CB2FB0), each quad a
 * scaled and shifted copy of the one before: at 2400x1080 that is ~9x
 * magnified point samples, a grid of blocks and ghost copies between layers. With the switch on, a
 * single-level 256x256 32-bit render-target texture that a UI quad magnifies
 * becomes a transition target (GlowTex256, the only other texture of that
 * kind, is only ever minified, into GlowTex128). It gets a backing at the back
 * buffer's resolution (at most 2048 a side) with mips and a depth of its own,
 * first filled from the 256x256 image; from then on drawing into it scales
 * viewport and scissor (the game still sees a 256x256 surface), StretchRect
 * writes it at full resolution and sampling reads it trilinearly with the
 * game's addressing. Each layer is blurred along its step to the neighbouring
 * layer and feathered at its own edges (xt_layers, UI filter 4 in
 * d3d9_filter.h), so the copies merge into one smooth zoom; being a blur, the
 * layers are drawn at half size (xt_canvas). Off: the 256x256 textures exactly
 * as the game made them. */
typedef struct { GLuint key, tex, depth; GLsizei w, h; int dirty; } xt_entry;
static xt_entry xt_table[8];
static GLuint sampler_for(const uint32_t *ss, int no_filter, uint32_t levels, uint32_t lod);

static int xt_candidate(d3d_surface *s)
{
    d3d_texture *t = s ? s->container : NULL;
    return t && t->rtype == D3DRTYPE_TEXTURE && (t->usage & D3DUSAGE_RENDERTARGET) && t->levels == 1 &&
           t->width == 256 && t->height == 256 && !s->level && t->gl && t->fmt && !t->fmt->depth &&
           !t->fmt->is_float && t->fmt->bits == 32 && t->fmt->internal;
}

static xt_entry *xt_find(GLuint key)
{
    for (int i = 0; key && i < 8; ++i) if (xt_table[i].key == key) return &xt_table[i];
    return NULL;
}

/* The backing of a transition target while the switch is on. */
static xt_entry *xt_backing(d3d_surface *s)
{
    if (!render_blur || !xt_candidate(s)) return NULL;
    return xt_find(s->container->gl);
}

/* xt_layers: a candidate a UI quad magnifies becomes a transition target, its
 * backing filled by magnifying what the game has drawn into it so far. */
static xt_entry *xt_adopt(d3d_texture *t)
{
    xt_entry *e = NULL;
    for (int i = 0; i < 8 && !e; ++i) if (!xt_table[i].key) e = &xt_table[i];
    d3d_device *d = RDEV;
    if (!e || !d || !d->backbuffer || !t->surfaces || !t->surfaces[0]) return NULL;
    GLsizei w = (GLsizei)d->backbuffer->width, h = (GLsizei)d->backbuffer->height, levels = 1;
    w = w > 2048 ? 2048 : w < 256 ? 256 : w;
    h = h > 2048 ? 2048 : h < 256 ? 256 : h;
    while (((w | h) >> levels) > 0) ++levels;
    GLint swizzle[4];
    d3d_gl_upload_unit();
    glBindTexture(GL_TEXTURE_2D, t->gl);
    for (int c = 0; c < 4; ++c) glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R + (GLenum)c, &swizzle[c]);
    memset(e, 0, sizeof *e);
    e->key = t->gl; e->w = w; e->h = h; e->dirty = 1;
    glGenTextures(1, &e->tex);
    glBindTexture(GL_TEXTURE_2D, e->tex);
    glTexStorage2D(GL_TEXTURE_2D, levels, t->fmt->internal, w, h);
    for (int c = 0; c < 4; ++c) glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R + (GLenum)c, swizzle[c]);
    unit_tex[upload_unit] = 0;
    if (!read_fbo) { glGenFramebuffers(1, &read_fbo); glGenFramebuffers(1, &draw_fbo); }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read_fbo);
    attach(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, t->surfaces[0]);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw_fbo);
    attach(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, NULL);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, e->tex, 0);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBlitFramebuffer(0, 0, (GLint)t->width, (GLint)t->height, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    d->fbo_dirty = 1;
    raster_state_valid = 0;
    void_log("[gl] transition target %u backed at %dx%d", e->key, (int)w, (int)h);
    return e;
}

/* d3d_gl_bind_targets: colour 0 and depth when rt[0] is a backed target. */
static int xt_targets(d3d_device *d, fb_attachment *color, fb_attachment *depth, GLenum *point)
{
    xt_entry *e = xt_backing(d->rt[0]);
    if (!e) return 0;
    if (d->ds && !e->depth) {
        glGenTextures(1, &e->depth);
        d3d_gl_upload_unit();
        glBindTexture(GL_TEXTURE_2D, e->depth);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_DEPTH24_STENCIL8, e->w, e->h);
        unit_tex[upload_unit] = 0;
    }
    *color = (fb_attachment){ e->tex, GL_TEXTURE_2D, 0, 0, 0 };
    *depth = (fb_attachment){ d->ds ? e->depth : 0, GL_TEXTURE_2D, 0, 0, 0 };
    *point = d->ds ? GL_DEPTH_STENCIL_ATTACHMENT : 0;
    e->dirty = 1;
    return 1;
}

/* ui_rect: viewport and scissor of a backed target, in its own pixels. */
static int xt_rect(d3d_device *d, const uint32_t in[4], uint32_t out[4])
{
    xt_entry *e = d ? xt_backing(d->rt[0]) : NULL;
    if (!e) return 0;
    double x = e->w / 256.0, y = e->h / 256.0;
    int32_t left = (int32_t)lround((int32_t)in[0] * x), top = (int32_t)lround((int32_t)in[1] * y);
    out[0] = (uint32_t)left; out[1] = (uint32_t)top;
    out[2] = (uint32_t)((int32_t)lround(((int32_t)in[2] + (double)(int32_t)in[0]) * x) - left);
    out[3] = (uint32_t)((int32_t)lround(((int32_t)in[3] + (double)(int32_t)in[1]) * y) - top);
    return 1;
}

/* gl_blit: a StretchRect into a backed target writes the backing; returns it (0: none). */
static GLuint xt_blit_target(d3d_surface *dst, const uint32_t *dr, uint32_t *out)
{
    xt_entry *e = xt_backing(dst);
    if (!e) return 0;
    for (int i = 0; i < 4; ++i) out[i] = (uint32_t)lround((double)(int32_t)dr[i] * ((i & 1 ? e->h : e->w) / 256.0));
    e->dirty = 1;
    return e->tex;
}

/* bind_texture: a transition target is sampled from its backing, trilinear with the game's addressing. */
static int xt_bind(const uint32_t *ss, d3d_texture *t, GLuint unit)
{
    xt_entry *e = render_blur && t->rtype == D3DRTYPE_TEXTURE ? xt_find(t->gl) : NULL;
    if (!e) return 0;
    if (unit_tex[unit] != e->tex || unit_target[unit] != GL_TEXTURE_2D || e->dirty) {
        activate_unit(unit);
        glBindTexture(GL_TEXTURE_2D, e->tex);
        if (e->dirty) { glGenerateMipmap(GL_TEXTURE_2D); e->dirty = 0; }
        unit_tex[unit] = e->tex;
        unit_target[unit] = GL_TEXTURE_2D;
    }
    uint32_t state[14];
    memcpy(state, ss, sizeof state);
    state[5] = state[6] = state[7] = 2;   /* D3DTEXF_LINEAR magnification, minification and mip filter */
    state[9] = 0;                         /* D3DSAMP_MAXMIPLEVEL: every level */
    GLuint sampler = sampler_for(state, 0, 2, 0);
    if (unit_sampler[unit] != sampler) { glBindSampler(unit, sampler); unit_sampler[unit] = sampler; }
    return 1;
}

static void xt_release(xt_entry *e)
{
    GLuint names[2] = { e->tex, e->depth };
    for (int n = 0; n < 2; ++n) if (names[n]) {
        for (int i = 0; i < 32; ++i) if (unit_tex[i] == names[n]) unit_tex[i] = 0;
        for (int i = 0; i < 4; ++i) if (fb_color[i].tex == names[n]) fb_color[i].tex = FB_UNKNOWN;
        if (fb_depth.tex == names[n]) { fb_depth.tex = FB_UNKNOWN; fb_depth_point = FB_UNKNOWN; }
        glDeleteTextures(1, &names[n]);
    }
    memset(e, 0, sizeof *e);
}

/* d3d9_resource.c: the game's texture is deleted (or its storage remade). */
void d3d_gl_transition_forget(GLuint key)
{
    xt_entry *e = xt_find(key);
    if (e) xt_release(e);
}

static void xt_reset(void)
{
    for (int i = 0; i < 8; ++i) if (xt_table[i].key) xt_release(&xt_table[i]);
}


/* The native quad renderer is shared by text, buttons and UI panels. */
static unsigned ui_quad_depth;             /* game: original quad call depth */
static int render_ui, render_filter[2];     /* render: this draw's snapshot */
static int render_fog = 1;                 /* render: port_fog of this draw */
static int render_blur, render_rt_smooth;  /* render: port_battle_blur; this UI draw magnifies a render target */
static float render_sharpness;
int d3d_gl_ui_drawing(void) { return render_ui; }
/* UI filter of this draw (vpTexture, d3d9_filter.h): 4 for the layers of the
 * battle-entry transition (0x00CB31E0) with port_battle_blur, each blurred
 * along its step to the neighbouring layer (xt_layers); 2 (bicubic, exact at
 * 1:1) for any other render target UI quads magnify with port_battle_blur;
 * else the player's UI filter. */
#define XT_LAYERS 32                       /* quads of one draw taken as layers */
#define XT_QUARTER_SPREAD 16.0f            /* steps (positions) from which the layers are drawn at a quarter */
static int render_xt_blur;                 /* render: quads of this UI draw that are transition layers */
static float render_xt_steps[XT_LAYERS][4]; /* render: each one's step, duv = xy * uv + zw */
static float render_xt_rects[XT_LAYERS][4]; /* render: each one's uv rectangle to feather (+-1e4: no edge) */
static float render_xt_spread;             /* render: the longest step of the draw at its quads' corners, in positions */
static uint32_t xt_spread_frame;           /* render: frame of xt_spread_now */
static float xt_spread_now, xt_spread_last; /* render: least spread of the transition draws of that frame, of the one before */
int d3d_gl_ui_filter(void) { return render_xt_blur ? 4 : render_rt_smooth ? 2 : render_filter[1]; }
/* d3d9_shader.c / d3d9_ff.c: vpUiBlur of UI filter 4 (the first layer's; gl_draw sets the others). */
const float *d3d_gl_ui_blur(void) { return render_xt_steps[0]; }
/* d3d9_ff.c / d3d9_shader.c: whether D3D9 fog is drawn at all (port_fog). */
int d3d_gl_fog_enabled(void) { return render_fog; }

void d3d_gl_filter_done(d3d_device *dev)
{
    active_unit = -1;
    unit_tex[31] = unit_sampler[31] = unit_target[31] = 0;
    raster_state_valid = 0;
    d3d_shader_forget_current();
    dev->fbo_dirty = 1;
}
static int ui_active;
static d3d_device *ui_owner;
static d3d_surface *ui_backbuffer, *ui_color, *ui_depth, *ui_depth_source;

static uint32_t ui_quad_renderer;          /* game: C2DQuadsRenderer being flushed */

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
    while (node && void_vm_readable(node, 12) && MEM32(node + 4) != locale_key)
        node = MEM32(node);
    if (!node || !void_vm_readable(node, 12)) return 0;
    uint32_t locale = MEM32(node + 8);
    if (!locale || !void_vm_readable(locale, 28) || MEM32(locale) != 0x00E6F67Cu) return 0;

    uint32_t begin = MEM32(locale + 20);
    end = MEM32(locale + 24);
    if (end <= begin || (end - begin) % 4 || !void_vm_readable(begin, end - begin)) return 0;
    for (uint32_t entry = begin; entry < end; entry += 4) {
        uint32_t font = MEM32(entry);
        if (!font || !void_vm_readable(font, 32)) continue;
        uint32_t atlas = MEM32(font + 28); /* CFontInfo::cached CFileTexture */
        if (atlas && void_vm_readable(atlas, 24) && MEM32(atlas + 20) == texture) return 1;
    }
    return 0;
}

static int ui_filter_for_draw(void)
{
    int filter = void_port_filter(1);
    /* Preserve glyph coverage with the original sampler when using cubic or EASU. */
    if (filter > 1 && ui_font_batch(ui_quad_renderer)) return -1;
    return filter;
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

/* android/render: the native renderers draw the game's UI quads over a smaller scene the same way, with
   the same UI filter for them. */
int d3d_gl_ui_quads_drawing(void);
int d3d_gl_ui_quads_drawing(void) { return ui_quad_depth != 0; }
int d3d_gl_ui_filter_for_draw(void);
int d3d_gl_ui_filter_for_draw(void) { return ui_filter_for_draw(); }

static void ui_release(d3d_surface **surface)
{
    if (*surface) d3d_gl_scratch_free(*surface);
    *surface = NULL;
}

static int ui_allocate(d3d_device *d, d3d_surface **surface, d3d_surface *source, uint32_t w, uint32_t h)
{
    if (*surface && ((*surface)->dev != d || (*surface)->width != w || (*surface)->height != h ||
                     (*surface)->format != source->format)) ui_release(surface);
    if (!*surface) {
        *surface = d3d_gl_scratch_new(d, w, h, source->format, source->usage);
        GLint allocated = 0;
        if (*surface && (*surface)->gl) glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &allocated);
        if (allocated != (GLint)w) { ui_release(surface); return 0; }
    }
    return *surface && (*surface)->gl;
}

static d3d_surface *ui_surface(d3d_device *d, d3d_surface *surface)
{
    if (!ui_active || ui_owner != d || d->backbuffer != ui_backbuffer) return surface;
    if (surface == ui_backbuffer) return ui_color;
    if (surface && surface == ui_depth_source && d->rt[0] == ui_backbuffer) return ui_depth;
    return surface;
}

static void ui_copy(d3d_surface *source, d3d_surface *target)
{
    uint32_t from[] = {0, 0, source->width, source->height};
    uint32_t to[] = {0, 0, target->width, target->height};
    int active = ui_active;
    d3d_surface *depth_source = ui_depth_source;
    ui_active = 0;
    RDEV->fbo_dirty = 1;
    d3d_gl_blit(source, from, target, to, source->fmt->depth ? 1 : 2);
    ui_active = active;
    ui_depth_source = depth_source;
    RDEV->fbo_dirty = 1;
}

static void ui_prepare_depth(d3d_device *d)
{
    if (!ui_active || ui_owner != d || d->backbuffer != ui_backbuffer || d->rt[0] != ui_backbuffer) {
        ui_depth_source = NULL;
        return;
    }
    if (d->ds == ui_depth_source) return;
    ui_depth_source = NULL;
    if (d->ds) {
        if (!ui_allocate(d, &ui_depth, d->ds, ui_color->width, ui_color->height)) {
            ui_copy(ui_color, ui_backbuffer);
            ui_active = 0;
        } else {
            ui_copy(d->ds, ui_depth);
            ui_depth_source = d->ds;
        }
    }
    d->fbo_dirty = 1;
}

static void ui_promote(d3d_device *d)
{
    if (ui_active || !window_mode || !d->backbuffer || d->rt[0] != d->backbuffer ||
        d->rt[1] || d->rt[2] || d->rt[3] || egl_surface == EGL_NO_SURFACE) return;
    EGLint w = 0, h = 0;
    if (!eglQuerySurface(egl_display, egl_surface, EGL_WIDTH, &w) ||
        !eglQuerySurface(egl_display, egl_surface, EGL_HEIGHT, &h) || w <= 0 || h <= 0) return;
    d3d_surface *bb = d->backbuffer;
    float scale = fminf((float)w / bb->width, (float)h / bb->height);
    uint32_t width = (uint32_t)lroundf(bb->width * scale), height = (uint32_t)lroundf(bb->height * scale);
    if (width <= bb->width && height <= bb->height) return;
    if (width > d3d_gl_limits.max_texture || height > d3d_gl_limits.max_texture) return;
    int changed = !ui_color || ui_color->width != width || ui_color->height != height;
    if (!ui_allocate(d, &ui_color, bb, width, height)) return;
    if (!d3d_filter_blit(bb, ui_color, render_filter[0], render_sharpness)) ui_copy(bb, ui_color);
    ui_owner = d;
    ui_backbuffer = bb;
    ui_depth_source = NULL;
    ui_active = 1;
    d->fbo_dirty = 1;
    raster_state_valid = 0;
    if (changed) void_log("[gl] UI %ux%u over scene %ux%u", width, height, bb->width, bb->height);
}

/* Scale rectangle edges together, so neighbouring clips have no cracks. */
static void ui_rect(d3d_device *d, const uint32_t in[4], uint32_t out[4])
{
    memcpy(out, in, 4 * sizeof *out);
    if (xt_rect(d, in, out)) return;
    if (!d || d->rt[0] != d->backbuffer || ui_surface(d, d->backbuffer) == d->backbuffer) return;
    double x = (double)ui_color->width / d->backbuffer->width;
    double y = (double)ui_color->height / d->backbuffer->height;
    int32_t left = (int32_t)lround((int32_t)in[0] * x), top = (int32_t)lround((int32_t)in[1] * y);
    out[0] = (uint32_t)left; out[1] = (uint32_t)top;
    out[2] = (uint32_t)((int32_t)lround(((int32_t)in[2] + (double)(int32_t)in[0]) * x) - left);
    out[3] = (uint32_t)((int32_t)lround(((int32_t)in[3] + (double)(int32_t)in[1]) * y) - top);
}

static void ui_scissor(d3d_device *d, int x, int y, int w, int h)
{
    uint32_t in[] = {(uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h}, out[4];
    ui_rect(d, in, out);
    glScissor((GLint)out[0], (GLint)out[1], (GLsizei)out[2], (GLsizei)out[3]);
}

void d3d_gl_bind_targets(d3d_device *dev)
{
    if (!render_xt_blur) xt_canvas_resolve();  /* the transition's half-size layers, before anything else */
    ui_prepare_depth(dev);
    if (!fbo) glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    if (!dev->fbo_dirty) return;
    if (tracing(dev) && trace_rt != dev->rt[0]) {
        if (trace_rt) trace_dump(dev, trace_rt, "target done");
        trace_rt = dev->rt[0];
        void_log("[trace] target rt0 %p %ux%u fmt %u%s, rt1 %p, ds %p %ux%u fmt %u", (void *)dev->rt[0],
            dev->rt[0] ? dev->rt[0]->width : 0, dev->rt[0] ? dev->rt[0]->height : 0, dev->rt[0] ? dev->rt[0]->format : 0,
            dev->rt[0] == dev->backbuffer ? " (back buffer)" : "", (void *)dev->rt[1], (void *)dev->ds,
            dev->ds ? dev->ds->width : 0, dev->ds ? dev->ds->height : 0, dev->ds ? dev->ds->format : 0);
    }
    GLenum bufs[4];
    int last = 0, changed = 0;
    fb_attachment xt_color, xt_depth;
    GLenum xt_point = 0;
    int xt = xt_targets(dev, &xt_color, &xt_depth, &xt_point);
    /* The swap chain's own colour and depth draw multisampled, with nothing else attached. */
    GLsizei samples = 0;
    {
        d3d_surface *c = ui_surface(dev, dev->rt[0]), *z = ui_surface(dev, dev->ds);
        fb_attachment ca = attachment_of(c), za = attachment_of(z);
        if (msaa_samples && c && ca.tex == msaa_color_tex && !dev->rt[1] && !dev->rt[2] && !dev->rt[3] &&
            (!z || za.tex == msaa_depth_tex))
            samples = msaa_samples;
    }
    for (int i = 0; i < 4; ++i) {
        d3d_surface *s = ui_surface(dev, dev->rt[i]);
        int usable = s && s->fmt && s->fmt->internal;
        fb_attachment a = attachment_of(usable ? s : NULL);
        if (i == 0 && a.tex) a.samples = samples;
        if (i == 0 && xt) a = xt_color;
        if (!same_attachment(a, fb_color[i])) {
            put_attachment(GL_COLOR_ATTACHMENT0 + (GLenum)i, a);
            fb_color[i] = a;
            changed = 1;
        }
        bufs[i] = usable ? GL_COLOR_ATTACHMENT0 + (GLenum)i : GL_NONE;
        if (usable) last = i + 1;
    }
    GLsizei count = last ? last : 1;
    if (count != fb_buf_count || memcmp(bufs, fb_bufs, sizeof(GLenum) * (size_t)count)) {
        glDrawBuffers(count, bufs);
        memcpy(fb_bufs, bufs, sizeof bufs);
        fb_buf_count = count;
    }
    d3d_surface *depth = ui_surface(dev, dev->ds);
    fb_attachment z = attachment_of(depth);
    if (z.tex) z.samples = samples;
    GLenum point = depth ? depth_attachment(depth) : 0;
    d3d_surface *rt0 = ui_surface(dev, dev->rt[0]);
    if (xt) {
        z = xt_depth;
        point = xt_point;
    } else if (!dev->ds && samples && msaa_depth_tex) {
        /* Without a depth surface the multisampled colour keeps the swap chain's depth: all
         * attachments must have the same samples. Depth tests check d->ds, so it is unused. */
        z = (fb_attachment){ msaa_depth_tex, GL_TEXTURE_2D, 0, 0, samples };
        point = msaa_depth_point;
    } else if (!dev->ds && fb_depth_point != FB_UNKNOWN && fb_depth_point && fb_depth.tex != FB_UNKNOWN && rt0 &&
        fb_depth.samples == samples && fb_depth_w >= rt0->width && fb_depth_h >= rt0->height) {
        /* No depth surface: keep the last one attached while it covers the
         * colour target. Depth and stencil tests and clears all check d->ds,
         * so it is neither read nor written; detaching it would end the
         * render pass at every NULL <-> surface toggle (the map toggles
         * between passes ~10 times a frame). */
        z = fb_depth;
        point = fb_depth_point;
    }
    if (point != fb_depth_point || !same_attachment(z, fb_depth)) {
        if (fb_depth_point == FB_UNKNOWN) {
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
        } else if (fb_depth_point && fb_depth_point != point) {
            glFramebufferTexture2D(GL_FRAMEBUFFER, fb_depth_point, GL_TEXTURE_2D, 0, 0);
        }
        if (point) put_attachment(point, z);
        if (tracing(dev)) void_log("[trace] depth attachment %u -> %u (ds %p)", fb_depth.tex, z.tex, (void *)dev->ds);
        fb_depth = z;
        fb_depth_point = point;
        if (depth) { fb_depth_w = depth->width; fb_depth_h = depth->height; }
        if (xt) fb_depth_w = fb_depth_h = 0;   /* never retained for another target */
        changed = 1;
    }
    GLenum status = changed ? glCheckFramebufferStatus(GL_FRAMEBUFFER) : GL_FRAMEBUFFER_COMPLETE;
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        static int warned;
        if (warned++ < 20)
            void_log("[gl] framebuffer incomplete %04X: rt0 %ux%u fmt %u, ds %ux%u fmt %u", status,
                dev->rt[0] ? dev->rt[0]->width : 0, dev->rt[0] ? dev->rt[0]->height : 0, dev->rt[0] ? dev->rt[0]->format : 0,
                dev->ds ? dev->ds->width : 0, dev->ds ? dev->ds->height : 0, dev->ds ? dev->ds->format : 0);
    }
    dev->fbo_dirty = 0;
}

/* --------------------------------------------------------------- state */
static GLenum compare(uint32_t f)
{
    static const GLenum map[] = { GL_ALWAYS, GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS };
    return f < 9 ? map[f] : GL_ALWAYS;
}

static GLenum blend_factor(uint32_t b, int alpha)
{
    switch (b) {
    case 1: return GL_ZERO;
    case 2: return GL_ONE;
    case 3: return alpha ? GL_SRC_ALPHA : GL_SRC_COLOR;
    case 4: return alpha ? GL_ONE_MINUS_SRC_ALPHA : GL_ONE_MINUS_SRC_COLOR;
    case 5: return GL_SRC_ALPHA;
    case 6: return GL_ONE_MINUS_SRC_ALPHA;
    case 7: return GL_DST_ALPHA;
    case 8: return GL_ONE_MINUS_DST_ALPHA;
    case 9: return alpha ? GL_DST_ALPHA : GL_DST_COLOR;
    case 10: return alpha ? GL_ONE_MINUS_DST_ALPHA : GL_ONE_MINUS_DST_COLOR;
    case 11: return GL_SRC_ALPHA_SATURATE;
    case 14: return alpha ? GL_CONSTANT_ALPHA : GL_CONSTANT_COLOR;
    case 15: return alpha ? GL_ONE_MINUS_CONSTANT_ALPHA : GL_ONE_MINUS_CONSTANT_COLOR;
    default: return GL_ONE;
    }
}

static GLenum blend_op(uint32_t op)
{
    switch (op) {
    case 2: return GL_FUNC_SUBTRACT;
    case 3: return GL_FUNC_REVERSE_SUBTRACT;
    case 4: return GL_MIN;
    case 5: return GL_MAX;
    default: return GL_FUNC_ADD;
    }
}

static GLenum stencil_op(uint32_t op)
{
    static const GLenum map[] = { GL_KEEP, GL_KEEP, GL_ZERO, GL_REPLACE, GL_INCR, GL_DECR, GL_INVERT, GL_INCR_WRAP, GL_DECR_WRAP };
    return op < 9 ? map[op] : GL_KEEP;
}

static float u2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

typedef struct {
    uint32_t rs[33], viewport[4], scissor[4];
    float range[2];
    uint32_t depth[3];
} raster_state_key;
static raster_state_key raster_state_held;

void d3d_gl_apply_state(d3d_device *d)
{
    const uint32_t *rs = d->st.rs;
    raster_state_key key = {
        { rs[7], rs[23], rs[14], rs[27], rs[19], rs[20], rs[171], rs[206], rs[207], rs[208], rs[209], rs[193],
          rs[22], rs[52], rs[56], rs[57], rs[58], rs[53], rs[54], rs[55], rs[185], rs[189], rs[186], rs[187],
          rs[188], rs[59], rs[168], rs[190], rs[191], rs[192], rs[174], rs[195], rs[175] },
        {0}, {0}, {0},
        { d->ds != NULL, d->ds && d->ds->fmt && d->ds->fmt->stencil,
          d->ds && d->ds->fmt && d->ds->fmt->bits == 16 }
    };
    ui_rect(d, d->st.viewport, key.viewport);
    ui_rect(d, d->st.scissor, key.scissor);
    memcpy(key.range, d->st.viewport_z, sizeof key.range);
    if (raster_state_valid && !memcmp(&key, &raster_state_held, sizeof key)) return;
    raster_state_held = key;
    raster_state_valid = 1;
    /* Depth */
    if (rs[7] && d->ds) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    glDepthFunc(compare(rs[23]));
    glDepthMask(rs[14] ? GL_TRUE : GL_FALSE);
    /* Blend */
    if (rs[27]) {
        glEnable(GL_BLEND);
        uint32_t src = rs[19], dst = rs[20];
        if (src == 12) { src = 5; dst = 6; } else if (src == 13) { src = 6; dst = 5; }
        uint32_t asrc = src, adst = dst, aop = rs[171];
        if (rs[206]) {
            asrc = rs[207]; adst = rs[208]; aop = rs[209];
            if (asrc == 12) { asrc = 5; adst = 6; } else if (asrc == 13) { asrc = 6; adst = 5; }
        }
        glBlendFuncSeparate(blend_factor(src, 0), blend_factor(dst, 0), blend_factor(asrc, 1), blend_factor(adst, 1));
        glBlendEquationSeparate(blend_op(rs[171]), blend_op(aop));
        uint32_t bf = rs[193];
        glBlendColor(((bf >> 16) & 255) / 255.0f, ((bf >> 8) & 255) / 255.0f, (bf & 255) / 255.0f, (bf >> 24) / 255.0f);
    } else {
        glDisable(GL_BLEND);
    }
    /* Cull: D3D clockwise is GL counter-clockwise in the flipped targets. */
    glFrontFace(GL_CCW);
    if (rs[22] == 1) glDisable(GL_CULL_FACE);
    else { glEnable(GL_CULL_FACE); glCullFace(rs[22] == 2 ? GL_FRONT : GL_BACK); }
    /* Stencil */
    if (rs[52] && d->ds && d->ds->fmt && d->ds->fmt->stencil) {
        glEnable(GL_STENCIL_TEST);
        glStencilFuncSeparate(GL_FRONT, compare(rs[56]), (GLint)rs[57], rs[58]);
        glStencilOpSeparate(GL_FRONT, stencil_op(rs[53]), stencil_op(rs[54]), stencil_op(rs[55]));
        if (rs[185]) {
            glStencilFuncSeparate(GL_BACK, compare(rs[189]), (GLint)rs[57], rs[58]);
            glStencilOpSeparate(GL_BACK, stencil_op(rs[186]), stencil_op(rs[187]), stencil_op(rs[188]));
        } else {
            glStencilFuncSeparate(GL_BACK, compare(rs[56]), (GLint)rs[57], rs[58]);
            glStencilOpSeparate(GL_BACK, stencil_op(rs[53]), stencil_op(rs[54]), stencil_op(rs[55]));
        }
        glStencilMask(rs[59]);
    } else {
        glDisable(GL_STENCIL_TEST);
    }
    /* Colour write masks */
    static const int mask_state[4] = { 168, 190, 191, 192 };
    for (int i = 0; i < 4; ++i) {
        uint32_t m = rs[mask_state[i]];
        glColorMaski((GLuint)i, (m & 1) != 0, (m & 2) != 0, (m & 4) != 0, (m & 8) != 0);
    }
    /* Scissor */
    if (rs[174]) {
        glEnable(GL_SCISSOR_TEST);
        ui_scissor(d, (int)d->st.scissor[0], (int)d->st.scissor[1], (int)d->st.scissor[2], (int)d->st.scissor[3]);
    } else {
        glDisable(GL_SCISSOR_TEST);
    }
    /* Depth bias */
    float bias = u2f(rs[195]), slope = u2f(rs[175]);
    if (bias != 0.0f || slope != 0.0f) {
        glEnable(GL_POLYGON_OFFSET_FILL);
        float scale = (d->ds && d->ds->fmt && d->ds->fmt->bits == 16) ? 65535.0f : 16777215.0f;
        glPolygonOffset(slope, bias * scale);
    } else {
        glDisable(GL_POLYGON_OFFSET_FILL);
    }
    /* Viewport */
    uint32_t viewport[4];
    ui_rect(d, d->st.viewport, viewport);
    glViewport((GLint)viewport[0], (GLint)viewport[1], (GLsizei)viewport[2], (GLsizei)viewport[3]);
    glDepthRangef(d->st.viewport_z[0], d->st.viewport_z[1]);
}

/* ------------------------------------------------------------- samplers */
typedef struct { uint32_t key[9]; GLuint sampler; } sampler_entry;
static sampler_entry sampler_cache[512];
static int sampler_count;
static uint32_t sampler_next;

static GLenum address(uint32_t a)
{
    switch (a) {
    case 2: return GL_MIRRORED_REPEAT;
    case 3: return GL_CLAMP_TO_EDGE;
    case 4: return GL_CLAMP_TO_BORDER_EXT;
    case 5: return GL_MIRRORED_REPEAT;          /* MIRRORONCE: closest available */
    default: return GL_REPEAT;
    }
}

static GLuint sampler_for(const uint32_t *ss, int no_filter, uint32_t levels, uint32_t lod)
{
    uint32_t key[9] = { ss[1], ss[2], ss[3], ss[4], no_filter ? 1 : ss[5], no_filter ? 1 : ss[6],
        no_filter ? (ss[7] ? 1u : 0u) : ss[7], ss[10], ss[9] > lod ? ss[9] : lod };
    (void)levels;
    for (int i = 0; i < sampler_count; ++i) if (!memcmp(sampler_cache[i].key, key, sizeof key)) return sampler_cache[i].sampler;
    GLuint s;
    glGenSamplers(1, &s);
    glSamplerParameteri(s, GL_TEXTURE_WRAP_S, (GLint)address(key[0]));
    glSamplerParameteri(s, GL_TEXTURE_WRAP_T, (GLint)address(key[1]));
    glSamplerParameteri(s, GL_TEXTURE_WRAP_R, (GLint)address(key[2]));
    uint32_t bc = key[3];
    GLfloat border[4] = { ((bc >> 16) & 255) / 255.0f, ((bc >> 8) & 255) / 255.0f, (bc & 255) / 255.0f, (bc >> 24) / 255.0f };
    glSamplerParameterfv(s, GL_TEXTURE_BORDER_COLOR_EXT, border);
    uint32_t mag = key[4], min = key[5], mip = key[6];
    glSamplerParameteri(s, GL_TEXTURE_MAG_FILTER, mag >= 2 ? GL_LINEAR : GL_NEAREST);
    GLenum minf;
    int linear = min >= 2;
    if (mip == 0) minf = linear ? GL_LINEAR : GL_NEAREST;
    else if (mip == 1) minf = linear ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_NEAREST;
    else minf = linear ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_LINEAR;
    glSamplerParameteri(s, GL_TEXTURE_MIN_FILTER, (GLint)minf);
    if (d3d_gl_limits.max_anisotropy > 1.0f) {
        float aniso = (min == 3 || mag == 3) ? (float)(key[7] ? key[7] : 1) : 1.0f;
        if (aniso > d3d_gl_limits.max_anisotropy) aniso = d3d_gl_limits.max_anisotropy;
        glSamplerParameterf(s, GL_TEXTURE_MAX_ANISOTROPY_EXT, aniso);
    }
    glSamplerParameterf(s, GL_TEXTURE_MIN_LOD, (float)key[8]);
    int entry = sampler_count;
    if (entry < 512) ++sampler_count;
    else {
        /* A sampler bound on another unit may still be needed by this draw. */
        for (;;) {
            entry = (int)(sampler_next++ % 512u);
            int bound = 0;
            for (unsigned unit = 0; unit < 32; ++unit)
                if (unit_sampler[unit] == sampler_cache[entry].sampler) { bound = 1; break; }
            if (!bound) break;
        }
        glDeleteSamplers(1, &sampler_cache[entry].sampler);
    }
    memcpy(sampler_cache[entry].key, key, sizeof key);
    sampler_cache[entry].sampler = s;
    return s;
}

/* What each texture unit and vertex attribute holds, so a draw only sends GL
 * the bindings that changed: Mali revalidates at the draw for every binding
 * call, changed or not. Texture uploads bind on a unit of their own
 * (d3d_gl_upload_unit); deleted textures and buffers are forgotten. */

static void activate_unit(GLuint unit)
{
    if ((int)unit == active_unit) return;
    glActiveTexture(GL_TEXTURE0 + unit);
    active_unit = (int)unit;
}

void d3d_gl_upload_unit(void) { activate_unit(upload_unit); }

void d3d_gl_forget_buffer(GLuint buffer)
{
    for (int i = 0; i < 16; ++i) if (attr_cache[i].buffer == buffer) attr_cache[i].buffer = FB_UNKNOWN;
    if (elem_buffer == buffer) elem_buffer = FB_UNKNOWN;
}

static void bind_texture(d3d_device *d, int slot, GLuint unit)
{
    d3d_texture *t = (d3d_texture *)d->st.textures[slot];
    if (!t || !t->gl) {
        if (unit_tex[unit]) {
            activate_unit(unit);
            glBindTexture(GL_TEXTURE_2D, 0);
            glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
            unit_tex[unit] = 0;
        }
        return;
    }
    if (xt_bind(d->st.ss[slot], t, unit)) return;
    if (t->mips_dirty) d3d_generate_mips(t);
    if (unit_tex[unit] != t->gl || unit_target[unit] != t->target) {
        activate_unit(unit);
        glBindTexture(t->target, t->gl);
        unit_tex[unit] = t->gl;
        unit_target[unit] = t->target;
    }
    int no_filter = t->fmt->depth || (t->fmt->is_float && t->fmt->gl_bits / (t->fmt->format == GL_RED ? 1 : t->fmt->format == GL_RG ? 2 : 4) >= 32);
    if (t->levels < 2) {
        /* No mip chain: D3D samples level 0 whatever MIPFILTER says. */
        uint32_t ss[14];
        memcpy(ss, d->st.ss[slot], sizeof ss);
        ss[7] = 0;
        GLuint sampler = sampler_for(ss, no_filter, t->levels, TEX_RT(t)->rt_lod);
        if (unit_sampler[unit] != sampler) { glBindSampler(unit, sampler); unit_sampler[unit] = sampler; }
    } else {
        GLuint sampler = sampler_for(d->st.ss[slot], no_filter, t->levels, TEX_RT(t)->rt_lod);
        if (unit_sampler[unit] != sampler) { glBindSampler(unit, sampler); unit_sampler[unit] = sampler; }
    }
}

/* Dedicated CPU-only capture; the general render trace performs readbacks. */
static unsigned depth_trace_requested;
static unsigned depth_trace_remaining, depth_trace_samples, depth_trace_hits;
static uint64_t depth_trace_draws, depth_trace_null, depth_trace_retained, depth_trace_aliases;

void d3d_request_depth_trace(void)
{
    __atomic_store_n(&depth_trace_requested, 1u, __ATOMIC_RELAXED);
}

static uint32_t retained_depth_sampler_mask(d3d_device *d, uint32_t ps, uint32_t vs)
{
    if (d->ds || !fb_depth_point || fb_depth_point == FB_UNKNOWN || !fb_depth.tex || fb_depth.tex == FB_UNKNOWN) return 0;
    uint32_t hits = 0;
    for (unsigned slot = 0; slot < 20; ++slot) {
        if (slot < 16 ? !(ps & (1u << slot)) : !(vs & (1u << (slot - 16)))) continue;
        d3d_texture *t = (d3d_texture *)d->st.textures[slot];
        if (t && t->gl && t->gl == fb_depth.tex) hits |= 1u << slot;
    }
    return hits;
}

static void depth_trace_draw(d3d_device *d, uint32_t ps, uint32_t vs, uint32_t vertex, uint32_t pixel)
{
    if (!depth_trace_remaining) return;
    ++depth_trace_draws;
    if (d->ds) return;
    ++depth_trace_null;
    if (!fb_depth_point || fb_depth_point == FB_UNKNOWN || !fb_depth.tex || fb_depth.tex == FB_UNKNOWN) return;
    ++depth_trace_retained;
    uint32_t hits = retained_depth_sampler_mask(d, ps, vs);
    if (hits) ++depth_trace_aliases;
    if (hits ? depth_trace_hits >= 12 : depth_trace_samples >= 4) return;
    if (hits) ++depth_trace_hits; else ++depth_trace_samples;
    char textures[1024] = {0};
    size_t used = 0;
    for (unsigned slot = 0; slot < 20; ++slot) {
        if (slot < 16 ? !(ps & (1u << slot)) : !(vs & (1u << (slot - 16)))) continue;
        d3d_texture *t = (d3d_texture *)d->st.textures[slot];
        int n = snprintf(textures + used, sizeof textures - used,
            " %c%u=%u/%X(t=%u,levels=%u,lod=%u,mip=%u)", slot < 16 ? 'p' : 'v', slot < 16 ? slot : slot - 16,
            unit_tex[slot], unit_target[slot], t ? t->gl : 0, t ? t->levels : 0, t ? TEX_RT(t)->rt_lod : 0, d->st.ss[slot][7]);
        if (n < 0 || (size_t)n >= sizeof textures - used) break;
        used += (size_t)n;
    }
    void_log("[depth-trace] %s frame=%u draw=%llu rt=%u/%ux%u depth=%u point=%X level=%d layer=%d size=%ux%u ps=%X vs=%X hit=%X shaders=%08X/%08X%s",
        hits ? "alias" : "sample", d->frame, (unsigned long long)draw_calls, fb_color[0].tex,
        d->rt[0] ? d->rt[0]->width : 0, d->rt[0] ? d->rt[0]->height : 0, fb_depth.tex, fb_depth_point,
        fb_depth.level, fb_depth.layer, fb_depth_w, fb_depth_h, ps, vs, hits, vertex, pixel, textures);
}

static void depth_trace_present(d3d_device *d)
{
    if (depth_trace_remaining && !--depth_trace_remaining) {
        void_log("[depth-trace] end frame=%u draws=%llu nullDS=%llu retainedDS=%llu aliasDraws=%llu records=%u",
            d->frame, (unsigned long long)depth_trace_draws, (unsigned long long)depth_trace_null,
            (unsigned long long)depth_trace_retained, (unsigned long long)depth_trace_aliases,
            depth_trace_samples + depth_trace_hits);
    }
    if (!__atomic_exchange_n(&depth_trace_requested, 0u, __ATOMIC_RELAXED)) return;
    depth_trace_remaining = 120;
    depth_trace_samples = depth_trace_hits = 0;
    depth_trace_draws = depth_trace_null = depth_trace_retained = depth_trace_aliases = 0;
    void_log("[depth-trace] begin after frame=%u frames=120 maxRecords=16", d->frame);
}


/* ------------------------------------------------------------ attributes */
typedef struct { GLint size; GLenum type; GLboolean norm; } attr_format;
static const attr_format attr_formats[] = {
    {1, GL_FLOAT, GL_FALSE}, {2, GL_FLOAT, GL_FALSE}, {3, GL_FLOAT, GL_FALSE}, {4, GL_FLOAT, GL_FALSE},
    {4, GL_UNSIGNED_BYTE, GL_TRUE}, {4, GL_UNSIGNED_BYTE, GL_FALSE}, {2, GL_SHORT, GL_FALSE}, {4, GL_SHORT, GL_FALSE},
    {4, GL_UNSIGNED_BYTE, GL_TRUE}, {2, GL_SHORT, GL_TRUE}, {4, GL_SHORT, GL_TRUE}, {2, GL_UNSIGNED_SHORT, GL_TRUE},
    {4, GL_UNSIGNED_SHORT, GL_TRUE}, {4, GL_UNSIGNED_INT_2_10_10_10_REV, GL_FALSE}, {4, GL_INT_2_10_10_10_REV, GL_TRUE},
    {2, GL_HALF_FLOAT, GL_FALSE}, {4, GL_HALF_FLOAT, GL_FALSE},
};
static const uint8_t attr_bytes[] = {4, 8, 12, 16, 4, 4, 4, 8, 4, 4, 8, 4, 8, 4, 4, 4, 8};

static const d3d_vertex_element *find_element(d3d_device *d, int usage, int index)
{
    d3d_decl *decl = (d3d_decl *)d->st.decl;
    if (!decl) return NULL;
    for (int i = 0; i < decl->count; ++i)
        if (decl->elements[i].usage == usage && decl->elements[i].usage_index == index && decl->elements[i].type < 17)
            return &decl->elements[i];
    /* POSITIONT feeds a POSITION input, as for pre-transformed vertices. */
    if (usage == 0) for (int i = 0; i < decl->count; ++i)
        if (decl->elements[i].usage == 9 && decl->elements[i].usage_index == index) return &decl->elements[i];
    return NULL;
}

static int bgra_of(d3d_device *d, int usage, int index)
{
    const d3d_vertex_element *e = find_element(d, usage, index);
    return e && e->type == 4;
}

void d3d_buffer_flush(d3d_buffer *b);
void d3d_buffer_flush_range(d3d_buffer *b, uint32_t lo, uint32_t hi);

/* Bound the bytes the GPU actually fetches, not the pooled allocator's whole
 * Lock(0, 0). Reuse a scanned index range until its next writable lock. */
static int draw_vertex_bounds(d3d_buffer *ib, const void *up_indices, int up_i32,
    uint32_t start, uint32_t count, int indexed, uint32_t base, uint32_t start_index,
    uint32_t *first, uint32_t *last)
{
    if (!count) return 0;
    if (!indexed) {
        uint64_t end = (uint64_t)start + count - 1u;
        if (end > UINT32_MAX) return 0;
        *first = start; *last = (uint32_t)end; return 1;
    }
    int i32 = up_indices ? up_i32 : ib && ib->format == 102;
    const uint8_t *indices = (const uint8_t *)up_indices;
    uint32_t lo = UINT32_MAX, hi = 0;
    int cached = 0;
    if (!indices) {
        uint64_t offset = (uint64_t)start_index * (i32 ? 4u : 2u);
        uint64_t end = offset + (uint64_t)count * (i32 ? 4u : 2u);
        if (!ib || end > ib->size) return 0;
        cached = !BUF_RT(ib)->rt_locks && ib->bounds_count == count && ib->bounds_start == start_index && ib->bounds_format == ib->format;
        if (cached) { lo = ib->bounds_lo; hi = ib->bounds_hi; }
        else indices = (const uint8_t *)GPTR(BUF_RT(ib)->rt_shadow) + offset;
    }
    if (!cached && i32) {
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t v; memcpy(&v, indices + (size_t)i * 4u, 4);
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
    } else if (!cached) {
        for (uint32_t i = 0; i < count; ++i) {
            uint16_t v; memcpy(&v, indices + (size_t)i * 2u, 2);
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
    }
    if (!up_indices && !BUF_RT(ib)->rt_locks && !cached) {
        ib->bounds_start = start_index; ib->bounds_count = count; ib->bounds_format = ib->format;
        ib->bounds_lo = lo; ib->bounds_hi = hi;
    }
    int64_t low = (int64_t)lo + (int32_t)base, high = (int64_t)hi + (int32_t)base;
    if (low < 0 || high > UINT32_MAX) return 0;
    *first = (uint32_t)low; *last = (uint32_t)high; return 1;
}

static void buffer_flush_vertices(d3d_buffer *b, uint64_t offset, uint32_t stride,
    uint32_t bytes, uint32_t first, uint32_t last, int bounded)
{
    if (!bounded || offset >= b->size) { d3d_buffer_flush(b); return; }
    /* GL interprets zero stride as tightly packed attributes. */
    if (!stride) stride = bytes;
    uint64_t lo = offset + (uint64_t)first * stride;
    uint64_t hi = offset + (uint64_t)last * stride + bytes;
    if (hi > b->size || lo >= hi) d3d_buffer_flush(b);
    else d3d_buffer_flush_range(b, (uint32_t)lo, (uint32_t)hi);
}

static int draw_stream_range(uint32_t buffer_size, uint32_t stream_offset, uint32_t stride,
    uint32_t attr_end, uint32_t first, uint32_t last, uint32_t *out_lo, uint32_t *out_bytes)
{
    if (!stride || !attr_end || first > last) return 0;
    uint64_t lo = (uint64_t)stream_offset + (uint64_t)first * stride;
    uint64_t hi = (uint64_t)stream_offset + (uint64_t)last * stride + attr_end;
    if (hi > buffer_size || lo >= hi) return 0;
    *out_lo = (uint32_t)lo; *out_bytes = (uint32_t)(hi - lo); return 1;
}

static int draw_rebase(uint32_t base, uint32_t first, int indexed, int32_t *out_base)
{
    int64_t value = indexed ? (int64_t)(int32_t)base - first : 0;
    if (value < INT32_MIN || value > INT32_MAX) return 0;
    *out_base = (int32_t)value; return 1;
}
int d3d_shader_bind2(d3d_device *dev, d3d_shader *vs, d3d_shader *ps, int (*bgra)(d3d_device *, int, int),
    int *attr_count, const int **attr_usage, const int **attr_index, uint32_t *ps_samplers, uint32_t *vs_samplers,
    const int **ps_types, const int **vs_types);
void d3d_shader_upload(d3d_device *dev, float half_x, float half_y, int alpha_func, float alpha_ref);

static GLuint up_vbo, up_ibo;
static GLuint stream_vbos[16];

/* Per-draw uploads go to one persistently mapped buffer (GL_EXT_buffer_storage):
 * RING_SEGMENTS segments, one per frame in flight, each reused only after the
 * fence of the frame that last wrote it. A fresh glBufferData store per draw
 * cost an allocation and the driver's own copy ~430 times a frame. A frame
 * that outgrows its segment uploads the rest the old way; after RING_GROW_FRAMES
 * such frames in a row the ring grows to fit what they asked (up to
 * RING_SEGMENT_MAX): a dense Vanilla map view asks ~29 MB every frame, and its
 * per-draw stores kept the render thread in the kernel 76% of its time and the
 * view at 7.6 FPS (Adreno 650, 2026-11-15). A single large frame (one at every
 * start) does not grow it. */
#define RING_SEGMENTS 3u
#define RING_SEGMENT_MIN (16u << 20)
#define RING_SEGMENT_MAX (64u << 20)
static uint32_t ring_segment_bytes = RING_SEGMENT_MIN;
#define RING_SEGMENT_BYTES ring_segment_bytes
#define RING_GROW_FRAMES 3u
static uint64_t ring_demand;             /* bytes asked of the ring this frame */
static uint64_t ring_demand_peak;        /* the most a frame of the current overflow run asked */
static int ring_overflow;                /* a request of this frame did not fit */
static unsigned ring_overflow_run;       /* frames in a row that did not fit */
static GLuint ring_buffer;
static uint8_t *ring_map;
static uint32_t ring_segment, ring_used;
static GLsync ring_fence[RING_SEGMENTS];
static int ring_state;                   /* 0 untried, 1 mapped, -1 unavailable */
static uint32_t stream_ring[16];         /* this draw's ring offset per stream, or UINT32_MAX */
static uint32_t sparse_ring_at;          /* ring offset of this draw's sparse gather, or UINT32_MAX */

static int ring_ready(void)
{
    if (ring_state) return ring_state > 0;
    ring_state = -1;
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    if (!extensions || !strstr(extensions, "GL_EXT_buffer_storage") || getenv("VOID_NO_RING")) return 0;
    PFNGLBUFFERSTORAGEEXTPROC storage = (PFNGLBUFFERSTORAGEEXTPROC)eglGetProcAddress("glBufferStorageEXT");
    if (!storage) return 0;
    GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT_EXT | GL_MAP_COHERENT_BIT_EXT;
    for (;;) {
        GLsizeiptr bytes = (GLsizeiptr)RING_SEGMENTS * RING_SEGMENT_BYTES;
        glGenBuffers(1, &ring_buffer);
        glBindBuffer(GL_COPY_WRITE_BUFFER, ring_buffer);
        storage(GL_COPY_WRITE_BUFFER, bytes, NULL, flags);
        ring_map = (uint8_t *)glMapBufferRange(GL_COPY_WRITE_BUFFER, 0, bytes, flags);
        if (ring_map) break;
        void_log("[gl] streaming ring of %u MiB unavailable (%04X)", (unsigned)(bytes >> 20), glGetError());
        glDeleteBuffers(1, &ring_buffer);
        ring_buffer = 0;
        if (RING_SEGMENT_BYTES <= RING_SEGMENT_MIN) return 0;
        ring_segment_bytes = RING_SEGMENT_MIN;   /* a grown ring that does not fit: the first size again */
    }
    ring_segment = ring_used = 0;
    ring_state = 1;
    void_log("[gl] streaming ring: %u x %u MiB", RING_SEGMENTS, RING_SEGMENT_BYTES >> 20);
    return 1;
}

/* Room for `bytes` in this frame's segment, 16-byte aligned, or NULL. */
static uint8_t *ring_alloc(uint32_t bytes, uint32_t *offset)
{
    if (!bytes || !ring_ready()) return NULL;
    ring_demand += (uint64_t)bytes + 15u;
    uint32_t at = (ring_used + 15u) & ~15u;
    if ((uint64_t)at + bytes > RING_SEGMENT_BYTES) { ring_overflow = 1; return NULL; }
    ring_used = at + bytes;
    *offset = ring_segment * RING_SEGMENT_BYTES + at;
    return ring_map + *offset;
}

/* After a frame's last draw: fence its segment, move to the next one and wait
 * for the GPU to finish the frame that used it RING_SEGMENTS frames ago. */
static void ring_release(void);
static void ring_frame_end(void)
{
    if (ring_state <= 0) return;
    ring_overflow_run = ring_overflow ? ring_overflow_run + 1u : 0u;
    if (ring_overflow && ring_demand > ring_demand_peak) ring_demand_peak = ring_demand;
    if (!ring_overflow_run) ring_demand_peak = 0;
    if (ring_overflow_run >= RING_GROW_FRAMES && RING_SEGMENT_BYTES < RING_SEGMENT_MAX) {
        /* The next request maps a new ring; the GPU keeps the old one until its draws are done.
           The peak demand + 25%, in 4 MiB steps (Vanilla's dense view: 29 MB -> 36 MiB, 108 MiB in all). */
        const uint64_t want = (ring_demand_peak + ring_demand_peak / 4u + (4u << 20) - 1u) & ~(uint64_t)((4u << 20) - 1u);
        const uint32_t size = want > RING_SEGMENT_MAX ? RING_SEGMENT_MAX : want > RING_SEGMENT_BYTES ? (uint32_t)want :
                              RING_SEGMENT_BYTES + (4u << 20);
        void_log("[gl] streaming ring: %u frames in a row asked up to %llu KiB, segments grow to %u MiB",
                 ring_overflow_run, (unsigned long long)(ring_demand_peak >> 10), size >> 20);
        ring_release();
        ring_segment_bytes = size;
        ring_overflow = 0;
        ring_overflow_run = 0;
        ring_demand = ring_demand_peak = 0;
        return;
    }
    ring_overflow = 0;
    ring_demand = 0;
    if (ring_fence[ring_segment]) glDeleteSync(ring_fence[ring_segment]);
    ring_fence[ring_segment] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    ring_segment = (ring_segment + 1u) % RING_SEGMENTS;
    ring_used = 0;
    GLsync fence = ring_fence[ring_segment];
    if (!fence) return;
    for (int waits = 0;; ++waits) {
        GLenum result = glClientWaitSync(fence, GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull);
        if (result == GL_ALREADY_SIGNALED || result == GL_CONDITION_SATISFIED) break;
        if (result == GL_WAIT_FAILED) { void_log("[gl] streaming ring fence wait failed %04X", glGetError()); break; }
        if (waits < 3) void_log("[gl] streaming ring: GPU still on segment %u after %d s", ring_segment, waits + 1);
    }
    glDeleteSync(fence);
    ring_fence[ring_segment] = 0;
}

static void ring_release(void)
{
    for (unsigned i = 0; i < RING_SEGMENTS; ++i)
        if (ring_fence[i]) { glDeleteSync(ring_fence[i]); ring_fence[i] = 0; }
    if (ring_buffer) {
        glBindBuffer(GL_COPY_WRITE_BUFFER, ring_buffer);
        glUnmapBuffer(GL_COPY_WRITE_BUFFER);
        glDeleteBuffers(1, &ring_buffer);
    }
    ring_buffer = 0;
    ring_map = NULL;
    ring_state = 0;
    ring_segment = ring_used = 0;
}

/* One draw's stream data: into the ring when it has room, else a fresh store. */
static void draw_stream_upload(unsigned stream, uint32_t size, const void *data)
{
    uint32_t at;
    uint8_t *dst = ring_alloc(size, &at);
    if (dst) {
        memcpy(dst, data, size);
        stream_ring[stream] = at;
    } else {
        stream_ring[stream] = UINT32_MAX;
        if (!stream_vbos[stream]) glGenBuffers(1, &stream_vbos[stream]);
        glBindBuffer(GL_COPY_WRITE_BUFFER, stream_vbos[stream]);
        glBufferData(GL_COPY_WRITE_BUFFER, size, data, GL_STREAM_DRAW);
    }
}
static uint32_t enabled_attribs;

/* Sparse pooled meshes need only their referenced vertices. Scratch is bounded
 * independently of the source envelope; every unsupported case keeps the old path. */
#define SPARSE_MAX_INDICES 262144u
#define SPARSE_MAX_BYTES (8u * 1024u * 1024u)
typedef struct { uint32_t raw, dense_plus_one; } sparse_index_entry;
static uint32_t *sparse_indices, *sparse_vertices;
static sparse_index_entry *sparse_hash;
static uint8_t *sparse_data;
static uint32_t sparse_capacity, sparse_hash_capacity, sparse_data_capacity;
/* Spans up to this many vertices use a direct map instead of the hash. */
#define SPARSE_MAX_SPAN (1u << 20)
#define SPARSE_DENSE_BITS 18u
#define SPARSE_DENSE_MASK ((1u << SPARSE_DENSE_BITS) - 1u)
#define SPARSE_GENERATION_MAX (UINT32_MAX >> SPARSE_DENSE_BITS)
_Static_assert(SPARSE_MAX_INDICES <= SPARSE_DENSE_MASK + 1u, "sparse dense index must fit its packed entry");
typedef uint32_t sparse_map_entry;
static sparse_map_entry *sparse_map;
static uint32_t sparse_map_capacity, sparse_map_generation;
/* How many entries ahead the scattered map and vertex reads are requested. */
#define SPARSE_AHEAD 8u
#if defined(__GNUC__) || defined(__clang__)
#define SPARSE_PREFETCH(p) __builtin_prefetch((p))
#else
#define SPARSE_PREFETCH(p) ((void)(p))
#endif

/* One entry per vertex of the draw's referenced span, valid when stamped with
 * this draw's generation: nothing is cleared per draw, and neighbouring
 * indices stay neighbours in memory (hashing scattered every lookup into a
 * cache miss). Packing the dense index and stamp halves this hot map's cache
 * footprint. Dense numbers follow first use, exactly as with the hash. */
static int draw_sparse_map(const uint8_t *source, uint32_t unit, uint32_t count, uint32_t base,
    uint32_t first, uint32_t last, uint32_t *unique_count)
{
    uint32_t span = last - first + 1u;
    if (sparse_map_capacity < span) {
        uint32_t capacity = 4096;
        while (capacity < span) capacity *= 2;
        sparse_map_entry *map = calloc(capacity, sizeof *map);
        if (!map) return 0;
        free(sparse_map);
        sparse_map = map; sparse_map_capacity = capacity; sparse_map_generation = 0;
    }
    if (++sparse_map_generation > SPARSE_GENERATION_MAX) {
        memset(sparse_map, 0, (size_t)sparse_map_capacity * sizeof *sparse_map);
        sparse_map_generation = 1;
    }
    uint32_t generation = sparse_map_generation << SPARSE_DENSE_BITS, unique = 0;
    /* The far adventure view remaps hundreds of thousands of indices a frame. Locals the
       stores cannot alias keep the loop in registers (the globals were spilled and reloaded
       every index), and the index width is chosen once instead of per index. */
    sparse_map_entry *map = sparse_map;
    uint32_t *indices = sparse_indices, *vertices = sparse_vertices;
    int64_t low = (int64_t)first - (int32_t)base, high = (int64_t)last - (int32_t)base;
    uint32_t shift = (uint32_t)((int32_t)base - (int64_t)first);   /* raw + shift = vertex - first */
#define SPARSE_REMAP(type)                                                              \
    for (uint32_t i = 0; i < count; ++i) {                                              \
        type value;                                                                     \
        if (i + SPARSE_AHEAD < count) {                                                 \
            memcpy(&value, source + (size_t)(i + SPARSE_AHEAD) * sizeof value, sizeof value); \
            uint32_t ahead = (uint32_t)value + shift;                                   \
            if (ahead <= span - 1u) SPARSE_PREFETCH(map + ahead);                       \
        }                                                                               \
        memcpy(&value, source + (size_t)i * sizeof value, sizeof value);                \
        uint32_t raw = value;                                                           \
        if ((int64_t)raw < low || (int64_t)raw > high) return 0;                        \
        uint32_t slot = raw + shift, dense = map[slot] - generation;                    \
        if (dense > SPARSE_DENSE_MASK) {                                                \
            dense = unique;                                                             \
            map[slot] = generation | unique;                                            \
            vertices[unique++] = slot + first;                                          \
        }                                                                               \
        indices[i] = dense;                                                             \
    }
    if (unit == 4) { SPARSE_REMAP(uint32_t) } else { SPARSE_REMAP(uint16_t) }
#undef SPARSE_REMAP
    *unique_count = unique;
    return 1;
}

static int draw_sparse_indices(d3d_buffer *ib, uint32_t start_index, uint32_t count,
    uint32_t base, uint32_t first, uint32_t last, uint32_t *unique_count)
{
    if (!ib || !count || count > SPARSE_MAX_INDICES || first > last) return 0;
    uint32_t unit = ib->format == 102 ? 4u : 2u;
    uint64_t begin = (uint64_t)start_index * unit, end = begin + (uint64_t)count * unit;
    if (end > ib->size) return 0;
    uint32_t capacity = 256;
    while (capacity < count) capacity *= 2;
    if (sparse_capacity < capacity) {
        uint32_t *work = realloc(sparse_indices, (size_t)capacity * 2u * sizeof *work);
        if (!work) return 0;
        sparse_indices = work; sparse_capacity = capacity; sparse_vertices = work + capacity;
    }
    if ((uint64_t)last - first < SPARSE_MAX_SPAN)
        return draw_sparse_map((const uint8_t *)GPTR(BUF_RT(ib)->rt_shadow) + begin, unit, count, base, first, last, unique_count);
    uint32_t slots = capacity * 2u;
    if (sparse_hash_capacity < slots) {
        sparse_index_entry *hash = realloc(sparse_hash, (size_t)slots * sizeof *hash);
        if (!hash) return 0;
        sparse_hash = hash; sparse_hash_capacity = slots;
    }
    memset(sparse_hash, 0, (size_t)slots * sizeof *sparse_hash);
    const uint8_t *source = (const uint8_t *)GPTR(BUF_RT(ib)->rt_shadow) + begin;
    uint32_t unique = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t raw;
        if (unit == 4) memcpy(&raw, source + (size_t)i * 4u, 4);
        else { uint16_t value; memcpy(&value, source + (size_t)i * 2u, 2); raw = value; }
        int64_t vertex = (int64_t)raw + (int32_t)base;
        if (vertex < first || vertex > last) return 0;
        uint32_t hash = raw ^ (raw >> 16);
        hash *= 0x7FEB352Du; hash ^= hash >> 15; hash *= 0x846CA68Bu; hash ^= hash >> 16;
        uint32_t at = hash & (slots - 1u), probes = 0;
        while (sparse_hash[at].dense_plus_one && sparse_hash[at].raw != raw) {
            if (++probes > 64) return 0;
            at = (at + 1u) & (slots - 1u);
        }
        if (!sparse_hash[at].dense_plus_one) {
            sparse_hash[at] = (sparse_index_entry){raw, unique + 1u};
            sparse_vertices[unique++] = (uint32_t)vertex;
        }
        sparse_indices[i] = sparse_hash[at].dense_plus_one - 1u;
    }
    *unique_count = unique;
    return 1;
}

static int draw_sparse_gather(d3d_buffer *b, uint32_t offset, uint32_t stride, uint32_t attr_end,
    uint32_t unique, uint8_t *out, uint32_t out_bytes)
{
    if (!b || !out || !unique || !sparse_vertices || unique > sparse_capacity || !stride || !attr_end || attr_end > stride ||
        (uint64_t)(unique - 1u) * stride + attr_end != out_bytes) return 0;
    const uint8_t *shadow = (const uint8_t *)GPTR(BUF_RT(b)->rt_shadow);
    /* Fixed-size pieces inline; a memcpy call per small vertex dominated. */
    uint32_t wide = attr_end & ~15u, words = attr_end & 12u, tail = attr_end & 3u;
    /* One range check for the whole draw (its highest vertex), then copies only; the scattered
       source vertices are fetched ahead, which an in-order core cannot do for itself. */
    const uint32_t *vertices = sparse_vertices;
    uint32_t highest = 0;
    for (uint32_t i = 0; i < unique; ++i) if (vertices[i] > highest) highest = vertices[i];
    if ((uint64_t)offset + (uint64_t)highest * stride + attr_end > b->size) return 0;
    const uint8_t *base = shadow + offset;
    for (uint32_t i = 0; i < unique; ++i) {
        if (i + SPARSE_AHEAD < unique) SPARSE_PREFETCH(base + (size_t)vertices[i + SPARSE_AHEAD] * stride);
        const uint8_t *from = base + (size_t)vertices[i] * stride;
        uint8_t *to = out + (size_t)i * stride;
        uint32_t k = 0;
        for (; k < wide; k += 16) memcpy(to + k, from + k, 16);
        for (uint32_t w = 0; w < words; w += 4, k += 4) memcpy(to + k, from + k, 4);
        for (uint32_t t = 0; t < tail; ++t, ++k) to[k] = from[k];
    }
    return 1;
}

static uint32_t draw_sparse_prepare(d3d_device *d, uint32_t start_index, uint32_t count, uint32_t base,
    uint32_t first, uint32_t last, uint32_t instances, const uint32_t ends[16], const uint32_t ranges[16],
    uint32_t bytes[16], uint32_t offsets[16])
{
    if (!count || count > SPARSE_MAX_INDICES || (uint64_t)last - first + 1u <= (uint64_t)count * 2u) return 0;
    uint64_t old_bytes = 0, estimate = (uint64_t)count * 4u;
    for (unsigned stream = 0; stream < 16; ++stream) if (ends[stream]) {
        if (instances && (d->st.stream_freq[stream] & 0x80000000u)) continue;
        d3d_buffer *b = (d3d_buffer *)d->st.streams[stream];
        uint32_t stride = d->st.stream_stride[stream];
        if (!b || !stride || stride > INT32_MAX || ends[stream] > stride) return 0;
        estimate += (uint64_t)(count - 1u) * stride + ends[stream];
        if (b->dirty_pages) old_bytes += ranges[stream];
    }
    if (old_bytes <= estimate * 2u || estimate > SPARSE_MAX_BYTES) return 0;
    uint32_t unique;
    if (!draw_sparse_indices((d3d_buffer *)d->st.indices, start_index, count, base, first, last, &unique)) return 0;
    uint64_t total = 0;
    for (unsigned stream = 0; stream < 16; ++stream) if (ends[stream]) {
        if (instances && (d->st.stream_freq[stream] & 0x80000000u)) continue;
        uint64_t length = (uint64_t)(unique - 1u) * d->st.stream_stride[stream] + ends[stream];
        total = (total + 15u) & ~(uint64_t)15u;      /* each stream's attributes stay aligned in the ring */
        if (total + length > SPARSE_MAX_BYTES) return 0;
        offsets[stream] = (uint32_t)total; bytes[stream] = (uint32_t)length; total += length;
    }
    if (!total) return 0;
    /* Gather straight into this frame's ring segment when it has room; a
     * failed gather only leaves unused ring bytes behind. */
    uint32_t ring_at;
    uint8_t *dest = ring_alloc((uint32_t)total, &ring_at);
    sparse_ring_at = dest ? ring_at : UINT32_MAX;
    if (!dest) {
        if (sparse_data_capacity < total) {
            uint32_t capacity = 256;
            while (capacity < total) capacity *= 2;
            uint8_t *data = realloc(sparse_data, capacity);
            if (!data) return 0;
            sparse_data = data; sparse_data_capacity = capacity;
        }
        dest = sparse_data;
    }
    /* Finish every gather before GL changes, so allocation/range failure is a clean fallback. */
    for (unsigned stream = 0; stream < 16; ++stream) if (bytes[stream])
        if (!draw_sparse_gather((d3d_buffer *)d->st.streams[stream], d->st.stream_offset[stream],
                d->st.stream_stride[stream], ends[stream], unique, dest + offsets[stream], bytes[stream])) return 0;
    ++vb_sparse_calls; vb_sparse_saved += old_bytes - total;
    return unique;
}

/* A compact immutable data store per draw avoids both full pooled-buffer
 * copies and writes into storage still consumed by queued draws. Each stream
 * has its own object, so orphaning one cannot erase another in the same draw. */
static void draw_buffer_upload(GLuint *buffer, uint32_t size, const void *data)
{
    if (!*buffer) glGenBuffers(1, buffer);
    glBindBuffer(GL_COPY_WRITE_BUFFER, *buffer);
    glBufferData(GL_COPY_WRITE_BUFFER, size, data, GL_STREAM_DRAW);
}

static GLenum gl_mode(uint32_t p)
{
    switch (p) {
    case 1: return GL_POINTS;
    case 2: return GL_LINES;
    case 3: return GL_LINE_STRIP;
    case 5: return GL_TRIANGLE_STRIP;
    case 6: return GL_TRIANGLE_FAN;
    default: return GL_TRIANGLES;
    }
}

static uint64_t swap_ns;      /* time in eglSwapBuffers: vsync and the GPU catching up */

/* port_battle_blur: uv = map.xy * position + map.zw, per axis, through the
 * vertices of a quad if they all lie on it (an axis-aligned quad, the UI's,
 * 0x00A47260); extent: the quad's size in positions; rect: its corners. */
static int xt_fit(float (*pos)[2], float (*uv)[2], uint32_t count, float map[4], float extent[2], float rect[4])
{
    for (int a = 0; a < 2; ++a) {
        uint32_t lo = 0, hi = 0;
        for (uint32_t i = 1; i < count; ++i) {
            if (pos[i][a] < pos[lo][a]) lo = i;
            if (pos[i][a] > pos[hi][a]) hi = i;
        }
        float span = pos[hi][a] - pos[lo][a], range = uv[hi][a] - uv[lo][a];
        float scale = range / span, offset = uv[lo][a] - scale * pos[lo][a];
        if (!(span > 1.0f) || !isfinite(scale) || !isfinite(offset) || scale == 0.0f) return 0;
        for (uint32_t i = 0; i < count; ++i)
            if (!(fabsf(scale * pos[i][a] + offset - uv[i][a]) <= 1e-3f * fabsf(range) + 1e-5f)) return 0;
        map[a] = scale;
        map[2 + a] = offset;
        extent[a] = span;
        rect[a] = pos[lo][a];
        rect[2 + a] = pos[hi][a];
    }
    return 1;
}

/* The quads of a draw of whole quads (a list of two triangles per quad, or a
 * strip/fan of one), each fitted (xt_fit) into maps[q]/extents[q]; returns
 * their number, 0 when the draw is anything else. Texture coordinates of the
 * game's UI vertices are SHORT2 in shader mode and its UI vertex shader
 * scales them by c16 (oT0.xy = v3.xy * c16.xy, 0x00A46BC0); FLOAT2..4 as given. */
static int xt_quads(d3d_device *d, uint32_t primitive, uint32_t start_vertex, uint32_t prim_count, int indexed,
    uint32_t base_vertex, uint32_t start_index, const void *up_vertices, uint32_t up_stride, const void *up_indices,
    int up_index32, float (*maps)[4], float (*extents)[2], float (*rects)[4])
{
    const d3d_vertex_element *el[2] = { find_element(d, 0, 0), find_element(d, 5, 0) };
    uint32_t per = primitive == 4 ? 6 : 4, quads = primitive == 4 ? prim_count / 2 : 1;
    if (!(primitive == 4 ? prim_count && !(prim_count & 1) : (primitive == 5 || primitive == 6) && prim_count == 2) ||
        quads > XT_LAYERS || !el[0] || !el[1] || el[0]->type < 1 || el[0]->type > 3) return 0;
    int shorts = el[1]->type == 6 || el[1]->type == 7;           /* SHORT2 / SHORT4 */
    if (!shorts && (el[1]->type < 1 || el[1]->type > 3)) return 0;
    float scale[2] = { 1.0f, 1.0f };
    if (shorts && d->st.vs) { scale[0] = d->st.vs_f[16][0]; scale[1] = d->st.vs_f[16][1]; }
    if (!(scale[0] > 0.0f && scale[1] > 0.0f && isfinite(scale[0]) && isfinite(scale[1]))) return 0;
    const uint8_t *vb[2];
    uint32_t stride[2];
    uint64_t limit[2];
    for (int k = 0; k < 2; ++k) {
        limit[k] = UINT64_MAX;
        if (up_vertices && el[k]->stream == 0) {
            vb[k] = (const uint8_t *)up_vertices;
            stride[k] = up_stride;
        } else {
            d3d_buffer *b = (d3d_buffer *)d->st.streams[el[k]->stream];
            uint32_t offset = d->st.stream_offset[el[k]->stream];
            if (!b || offset > b->size) return 0;
            vb[k] = (const uint8_t *)GPTR(BUF_RT(b)->rt_shadow + offset);
            stride[k] = d->st.stream_stride[el[k]->stream];
            limit[k] = b->size - offset;
        }
    }
    d3d_buffer *ib = indexed && !up_indices ? (d3d_buffer *)d->st.indices : NULL;
    uint32_t isize = ib && ib->format == 102 ? 4u : 2u;
    if (indexed && !up_indices && !ib) return 0;
    for (uint32_t q = 0; q < quads; ++q) {
        float values[2][6][2];
        for (uint32_t i = 0; i < per; ++i) {
            uint32_t n = q * per + i, v = start_vertex + n;
            if (indexed && up_indices) {
                v = up_index32 ? ((const uint32_t *)up_indices)[n] : ((const uint16_t *)up_indices)[n];
            } else if (indexed) {
                uint32_t at = (start_index + n) * isize;
                if (at + isize > ib->size) return 0;
                v = (isize == 4 ? MEM32(BUF_RT(ib)->rt_shadow + at) : MEM16(BUF_RT(ib)->rt_shadow + at)) + base_vertex;
            }
            for (int k = 0; k < 2; ++k) {
                uint64_t at = (uint64_t)v * stride[k] + el[k]->offset;
                if (at + (k && shorts ? 4u : 8u) > limit[k]) return 0;
                if (k && shorts) {
                    int16_t s[2];
                    memcpy(s, vb[k] + at, sizeof s);
                    values[1][i][0] = s[0] * scale[0];
                    values[1][i][1] = s[1] * scale[1];
                } else {
                    memcpy(values[k][i], vb[k] + at, sizeof values[k][i]);
                }
            }
        }
        if (!xt_fit(values[0], values[1], per, maps[q], extents[q], rects[q])) return 0;
    }
    return (int)quads;
}

/* The step of each layer to its neighbour (the layer drawn before it; the
 * first layer's is to the second), as a function of its own uv:
 * duv = step.xy * uv + step.zw, from uv = map.xy * position + map.zw of both
 * (positions cancel). One layer alone has none. */
static void xt_steps(float (*maps)[4], int n, float (*steps)[4])
{
    for (int q = 0; q < n; ++q) {
        const float *a = maps[q], *b = maps[q ? q - 1 : 1];
        for (int axis = 0; axis < 2; ++axis) {
            float k = n > 1 ? 1.0f - b[axis] / a[axis] : 0.0f;
            steps[q][axis] = k;
            steps[q][2 + axis] = n > 1 ? a[2 + axis] - b[2 + axis] - k * a[2 + axis] : 0.0f;
        }
    }
}

/* The quads of a UI draw of a candidate: a magnified one makes it a
 * transition target (xt_adopt); a target's draw of several quads is layers,
 * each with its step and the uv rectangle of its edges inside the viewport
 * (the shrinking layers' edges; edges on the viewport border stay sharp). */
static void xt_layers(d3d_device *d, d3d_texture *t, float (*maps)[4], float (*extents)[2], float (*rects)[4], int n)
{
    xt_entry *e = xt_find(t->gl);
    for (int q = 0; q < n && !e; ++q)
        if (extents[q][0] > (float)t->width && extents[q][1] > (float)t->height) e = xt_adopt(t);
    if (!e || n < 2) return;
    xt_steps(maps, n, render_xt_steps);
    const float view[4] = { (float)d->st.viewport[0], (float)d->st.viewport[1],
                            (float)d->st.viewport[0] + (float)d->st.viewport[2], (float)d->st.viewport[1] + (float)d->st.viewport[3] };
    for (int q = 0; q < n; ++q)
        for (int a = 0; a < 2; ++a) {
            float u0 = maps[q][a] * rects[q][a] + maps[q][2 + a], u1 = maps[q][a] * rects[q][2 + a] + maps[q][2 + a];
            int inside0 = rects[q][a] > view[a] + 1.0f, inside1 = rects[q][2 + a] < view[2 + a] - 1.0f;
            if (u0 > u1) {
                float u = u0; u0 = u1; u1 = u;
                int i = inside0; inside0 = inside1; inside1 = i;
            }
            render_xt_rects[q][a] = inside0 ? u0 : -1e4f;
            render_xt_rects[q][2 + a] = inside1 ? u1 : 1e4f;
        }
    /* The step in positions at each corner: duv / map.xy. */
    render_xt_spread = 0.0f;
    for (int q = 0; q < n; ++q)
        for (int c = 0; c < 4; ++c) {
            float s2 = 0.0f;
            for (int a = 0; a < 2; ++a) {
                float p = rects[q][(c >> a & 1) ? 2 + a : a], uv = maps[q][a] * p + maps[q][2 + a];
                float step = (render_xt_steps[q][a] * uv + render_xt_steps[q][2 + a]) / maps[q][a];
                s2 += step * step;
            }
            if (s2 > render_xt_spread * render_xt_spread) render_xt_spread = sqrtf(s2);
        }
    if (d->frame != xt_spread_frame) {
        xt_spread_last = xt_spread_frame + 1 == d->frame ? xt_spread_now : 0.0f;
        xt_spread_frame = d->frame;
        xt_spread_now = render_xt_spread;
    } else if (render_xt_spread < xt_spread_now) {
        xt_spread_now = render_xt_spread;
    }
    render_xt_blur = n;
}

/* The canvas of this frame's layers: a quarter of the target while every
 * transition draw of the frame has long steps (this one, and all of the
 * previous frame: group 1 comes before group 2), else half; the first frame
 * of a transition is half. */
static int xt_canvas_divisor(void)
{
    float least = render_xt_spread < xt_spread_last ? render_xt_spread : xt_spread_last;
    return least >= XT_QUARTER_SPREAD ? 4 : 2;
}

/* gl_draw: a transition draw goes to GL one layer at a time with its own step and rectangle. */
static GLint xt_step_at = -1, xt_rect_at = -1;

static void xt_uniforms_begin(void)
{
    GLint program = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    xt_step_at = program ? glGetUniformLocation((GLuint)program, "vpUiBlur") : -1;
    xt_rect_at = program ? glGetUniformLocation((GLuint)program, "vpUiBlurRect") : -1;
}

static void xt_uniforms(int part)
{
    if (xt_step_at >= 0) glUniform4fv(xt_step_at, 1, render_xt_steps[part]);
    if (xt_rect_at >= 0) glUniform4fv(xt_rect_at, 1, render_xt_rects[part]);
}

/* The layers are a blur: they are drawn into a canvas of half their target's
 * size (a quarter of the fragments), or a quarter of it (a sixteenth) while
 * every layer group's steps are long (xt_canvas_divisor), started from the target so far, and
 * put back with one linear blit before anything else reads or draws the
 * target (d3d_gl_bind_targets, gl_blit_ex, gl_fill, gl_read_rgba,
 * gl_present). Not for multisampled or several targets. */
static GLuint xt_canvas_tex, xt_canvas_fbo;
static GLsizei xt_canvas_w, xt_canvas_h, xt_canvas_tw, xt_canvas_th;
static GLsizei xt_canvas_rw, xt_canvas_rh;     /* the region in use: the target / xt_canvas_div */
static int xt_canvas_div = 2;
static GLenum xt_canvas_internal;
static int xt_canvas_live;                 /* holds layers its target does not have yet */

static void xt_canvas_release(void)
{
    if (xt_canvas_tex) { d3d_gl_forget_texture(xt_canvas_tex); glDeleteTextures(1, &xt_canvas_tex); }
    if (xt_canvas_fbo) glDeleteFramebuffers(1, &xt_canvas_fbo);
    xt_canvas_tex = xt_canvas_fbo = 0;
    xt_canvas_w = xt_canvas_h = 0;
    xt_canvas_live = 0;
}

static void xt_canvas_resolve(void)
{
    if (!xt_canvas_live) return;
    xt_canvas_live = 0;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, xt_canvas_fbo);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    GLenum color0 = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &color0);
    fb_buf_count = -1;
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBlitFramebuffer(0, 0, xt_canvas_rw, xt_canvas_rh, 0, 0, xt_canvas_tw, xt_canvas_th, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    raster_state_valid = 0;
    d3d_device *dev = RDEV;
    if (dev) dev->fbo_dirty = 1;               /* draw buffers again */
}

/* After d3d_gl_bind_targets and the draw's state: draw into the canvas (0: into the target). */
static int xt_canvas_begin(d3d_device *d)
{
    d3d_surface *t = ui_surface(d, d->rt[0]);
    if (!t || !t->fmt || !t->fmt->internal || t->fmt->depth || t->fmt->is_float || d->rt[1] || d->rt[2] || d->rt[3] ||
        !fb_color[0].tex || fb_color[0].tex == FB_UNKNOWN || fb_color[0].samples) return 0;
    GLsizei w = (GLsizei)((t->width + 1) / 2), h = (GLsizei)((t->height + 1) / 2);
    if (!xt_canvas_live) {
        if (!xt_canvas_tex || w != xt_canvas_w || h != xt_canvas_h || t->fmt->internal != xt_canvas_internal) {
            xt_canvas_release();
            glGenTextures(1, &xt_canvas_tex);
            d3d_gl_upload_unit();
            glBindTexture(GL_TEXTURE_2D, xt_canvas_tex);
            glTexStorage2D(GL_TEXTURE_2D, 1, t->fmt->internal, w, h);
            unit_tex[upload_unit] = 0;
            glGenFramebuffers(1, &xt_canvas_fbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, xt_canvas_fbo);
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, xt_canvas_tex, 0);
            int complete = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            if (!complete) { xt_canvas_release(); return 0; }
            xt_canvas_w = w; xt_canvas_h = h; xt_canvas_internal = t->fmt->internal;
            void_log("[gl] transition layers drawn at up to %dx%d for %ux%u", (int)w, (int)h, t->width, t->height);
        }
        /* The target so far, reduced. */
        xt_canvas_div = xt_canvas_divisor();
        xt_canvas_rw = (GLsizei)((t->width + (uint32_t)xt_canvas_div - 1) / (uint32_t)xt_canvas_div);
        xt_canvas_rh = (GLsizei)((t->height + (uint32_t)xt_canvas_div - 1) / (uint32_t)xt_canvas_div);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, xt_canvas_fbo);
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glBlitFramebuffer(0, 0, (GLint)t->width, (GLint)t->height, 0, 0, xt_canvas_rw, xt_canvas_rh, GL_COLOR_BUFFER_BIT,
            GL_LINEAR);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        xt_canvas_tw = (GLsizei)t->width;
        xt_canvas_th = (GLsizei)t->height;
        xt_canvas_live = 1;
        raster_state_valid = 0;
        d3d_gl_apply_state(d);                 /* the draw's scissor and masks again */
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, xt_canvas_fbo);
    GLint v[4], s[4], k = xt_canvas_div;
    glGetIntegerv(GL_VIEWPORT, v);
    glViewport(v[0] / k, v[1] / k, (v[2] + k - 1) / k, (v[3] + k - 1) / k);
    if (glIsEnabled(GL_SCISSOR_TEST)) {
        glGetIntegerv(GL_SCISSOR_BOX, s);
        glScissor(s[0] / k, s[1] / k, (s[2] + k - 1) / k, (s[3] + k - 1) / k);
    }
    return 1;
}

static void xt_canvas_end(void)
{
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    raster_state_valid = 0;                    /* the next state sets the full viewport again */
}

static int gl_draw(d3d_device *d, uint32_t primitive, uint32_t start_vertex, uint32_t vertex_count,
    uint32_t prim_count, int indexed, uint32_t base_vertex, uint32_t start_index, uint32_t min_index,
    const void *up_vertices, uint32_t up_stride, const void *up_indices, int up_index32)
{
    (void)min_index;
    ++draw_calls;
    d3d_shader *vs = (d3d_shader *)d->st.vs, *ps = (d3d_shader *)d->st.ps;
    /* POSITIONT vertices are already transformed: D3D9 runs no vertex shader
     * for them (Wine: use_vs() is false for a position_transformed
     * declaration), only the fixed-function pass-through. */
    if (vs) {
        d3d_decl *decl = (d3d_decl *)d->st.decl;
        for (int i = 0; decl && i < decl->count; ++i)
            if (decl->elements[i].usage == 9 && decl->elements[i].usage_index == 0 && decl->elements[i].type < 17) {
                vs = NULL;
                break;
            }
    }
    render_xt_blur = 0;
    if (render_ui && render_blur) {
        /* Before any binding: adopting a transition target blits. */
        d3d_texture *t0 = (d3d_texture *)d->st.textures[0];
        static float maps[XT_LAYERS][4], extents[XT_LAYERS][2], rects[XT_LAYERS][4];
        int quads = t0 && t0->rtype == D3DRTYPE_TEXTURE && t0->surfaces && xt_candidate(t0->surfaces[0]) ?
            xt_quads(d, primitive, start_vertex, prim_count, indexed, base_vertex, start_index, up_vertices, up_stride,
                     up_indices, up_index32, maps, extents, rects) : 0;
        if (quads) xt_layers(d, t0, maps, extents, rects, quads);
    }
    if (render_ui) ui_promote(d);
    d3d_gl_bind_targets(d);
    d3d_gl_apply_state(d);
    {
        d3d_texture *t0 = (d3d_texture *)d->st.textures[0];
        render_rt_smooth = render_ui && render_blur && t0 && t0->rtype == D3DRTYPE_TEXTURE &&
                           (t0->usage & D3DUSAGE_RENDERTARGET) && !t0->fmt->depth && !xt_find(t0->gl);
    }
    int attr_count;
    const int *attr_usage, *attr_index, *ps_types, *vs_types;
    uint32_t ps_samplers, vs_samplers;
    /* No shaders: the generated fixed-function pipeline. One shader: the
     * other half is generated inside d3d_shader_bind2. */
    if (!vs && !ps) {
        static int ff_usage[16], ff_index[16];
        if (!d3d_ff_bind(d, &attr_count, ff_usage, ff_index, &ps_samplers)) return 0;
        attr_usage = ff_usage;
        attr_index = ff_index;
        vs_samplers = 0;
    } else {
        if (!d3d_shader_bind2(d, vs, ps, bgra_of, &attr_count, &attr_usage, &attr_index, &ps_samplers, &vs_samplers,
                              &ps_types, &vs_types))
            return 0;
        float hx = d->st.viewport[2] ? 1.0f / (float)d->st.viewport[2] : 0.0f;
        float hy = d->st.viewport[3] ? 1.0f / (float)d->st.viewport[3] : 0.0f;
        int alpha_func = d->st.rs[15] ? (int)d->st.rs[25] : 8;
        d3d_shader_upload(d, hx, hy, alpha_func, (float)(d->st.rs[24] & 0xFF));
    }
    for (int s = 0; s < 16; ++s) if (ps_samplers & (1u << s)) bind_texture(d, s, (GLuint)s);
    for (int s = 0; s < 4; ++s) if (vs_samplers & (1u << s)) bind_texture(d, 16 + s, (GLuint)(16 + s));
    if (depth_trace_remaining) depth_trace_draw(d, ps_samplers, vs_samplers, shader_tag(vs), shader_tag(ps));
    /* UP data */
    uint32_t up_bytes = 0, up_ring_at = 0;
    GLuint up_buffer = 0;
    if (up_vertices) {
        uint32_t vertices = vertex_count;
        if (indexed && up_indices) {
            uint32_t max = 0;
            for (uint32_t i = 0; i < vertex_count; ++i) {
                uint32_t v = up_index32 ? ((const uint32_t *)up_indices)[i] : ((const uint16_t *)up_indices)[i];
                if (v > max) max = v;
            }
            vertices = max + 1;
        }
        up_bytes = vertices * up_stride;
        /* UP data through the streaming ring: a glBufferData per draw made the Adreno driver
         * allocate (and later free) GPU memory with an ioctl each, a third of the frame's CPU
         * time in kernel calls on sprite- and particle-heavy scenes (UT3, 2026-11-04). */
        uint8_t *dst = ring_alloc(up_bytes, &up_ring_at);
        if (dst) {
            memcpy(dst, up_vertices, up_bytes);
            up_buffer = ring_buffer;
        } else {
            up_ring_at = 0;
            if (!up_vbo) glGenBuffers(1, &up_vbo);
            glBindBuffer(GL_ARRAY_BUFFER, up_vbo);
            glBufferData(GL_ARRAY_BUFFER, up_bytes, up_vertices, GL_STREAM_DRAW);
            up_buffer = up_vbo;
        }
    }
    uint32_t instances = (d->st.stream_freq[0] & 0x40000000u) ? (d->st.stream_freq[0] & 0x3FFFFFFFu) : 0;
    uint32_t first_vertex = 0, last_vertex = 0;
    int vertex_bounds = draw_vertex_bounds((d3d_buffer *)d->st.indices, up_indices, up_index32,
        start_vertex, vertex_count, indexed, base_vertex, start_index, &first_vertex, &last_vertex);
    uint32_t stream_end[16] = {0}, stream_lo[16] = {0}, stream_bytes[16] = {0};
    int local_streams = 0;
    for (int i = 0; i < attr_count; ++i) {
        const d3d_vertex_element *e = find_element(d, attr_usage[i], attr_index[i]);
        if (!e || e->stream >= 16) continue;
        d3d_buffer *b = (d3d_buffer *)d->st.streams[e->stream];
        if (!b) continue;
        uint32_t end = e->offset + attr_bytes[e->type];
        if (end > stream_end[e->stream]) stream_end[e->stream] = end;
        if (b->dirty_pages) local_streams = 1;
    }
    int32_t draw_base = (int32_t)base_vertex;
    local_streams = local_streams && !up_vertices && !up_indices && vertex_bounds &&
        draw_rebase(base_vertex, first_vertex, indexed, &draw_base);
    if (local_streams) for (unsigned stream = 0; stream < 16; ++stream) if (stream_end[stream]) {
        d3d_buffer *b = (d3d_buffer *)d->st.streams[stream];
        int instanced = instances && (d->st.stream_freq[stream] & 0x80000000u);
        if (!draw_stream_range(b->size, d->st.stream_offset[stream], d->st.stream_stride[stream], stream_end[stream],
            instanced ? 0 : first_vertex, instanced ? instances - 1u : last_vertex,
            &stream_lo[stream], &stream_bytes[stream])) { local_streams = 0; break; }
    }
    uint32_t sparse_bytes[16] = {0}, sparse_offsets[16] = {0};
    uint32_t sparse_count = local_streams && indexed ?
        draw_sparse_prepare(d, start_index, vertex_count, base_vertex, first_vertex, last_vertex,
                            instances, stream_end, stream_bytes, sparse_bytes, sparse_offsets) : 0;
    if (sparse_count) draw_base = 0;
    if (local_streams) memset(stream_ring, 0xFF, sizeof stream_ring);
    if (!local_streams) draw_base = (int32_t)base_vertex;
    else for (unsigned stream = 0; stream < 16; ++stream) if (stream_end[stream]) {
        d3d_buffer *b = (d3d_buffer *)d->st.streams[stream];
        if (sparse_count && sparse_bytes[stream]) {
            if (sparse_ring_at != UINT32_MAX) stream_ring[stream] = sparse_ring_at + sparse_offsets[stream];
            else draw_stream_upload(stream, sparse_bytes[stream], sparse_data + sparse_offsets[stream]);
            ++vb_upload_calls;
            vb_upload_bytes += sparse_bytes[stream];
            vb_upload_frame_bytes += sparse_bytes[stream];
        } else if (b->dirty_pages) {
            draw_stream_upload(stream, stream_bytes[stream], (const uint8_t *)GPTR(BUF_RT(b)->rt_shadow) + stream_lo[stream]);
            ++vb_upload_calls;
            vb_upload_bytes += stream_bytes[stream];
            vb_upload_frame_bytes += stream_bytes[stream];

        }
    }
    uint32_t want = 0;
    if (!attr_cache_ready) {
        for (int i = 0; i < 16; ++i) attr_cache[i].buffer = FB_UNKNOWN;
        attr_cache_ready = 1;
    }
    for (int i = 0; i < attr_count; ++i) {
        const d3d_vertex_element *e = find_element(d, attr_usage[i], attr_index[i]);
        if (!e) {
            if (attr_usage[i] == 10) glVertexAttrib4f((GLuint)i, 1, 1, 1, 1);
            else glVertexAttrib4f((GLuint)i, 0, 0, 0, 1);
            continue;
        }
        const attr_format *f = &attr_formats[e->type];
        uintptr_t offset;
        GLsizei stride;
        GLuint buffer;
        if (up_vertices && e->stream == 0) {
            buffer = up_buffer;
            offset = (uintptr_t)up_ring_at + e->offset;
            stride = (GLsizei)up_stride;
        } else {
            d3d_buffer *b = (d3d_buffer *)d->st.streams[e->stream];
            if (!b) { glVertexAttrib4f((GLuint)i, 0, 0, 0, 1); continue; }
            int instanced = instances && (d->st.stream_freq[e->stream] & 0x80000000u);
            if (local_streams && (b->dirty_pages || (sparse_count && !instanced))) {
                if (stream_ring[e->stream] != UINT32_MAX) {
                    buffer = ring_buffer; offset = (uintptr_t)stream_ring[e->stream] + e->offset;
                } else {
                    buffer = stream_vbos[e->stream]; offset = e->offset;
                }
            } else {
                buffer_flush_vertices(b, (uint64_t)d->st.stream_offset[e->stream] + e->offset,
                    d->st.stream_stride[e->stream], attr_bytes[e->type],
                    instanced ? 0 : first_vertex, instanced ? instances - 1u : last_vertex,
                    instanced || vertex_bounds);
                buffer = b->gl;
                offset = (uintptr_t)d->st.stream_offset[e->stream] + e->offset;
                if (local_streams && !instanced) offset += (uintptr_t)first_vertex * d->st.stream_stride[e->stream];
            }
            stride = (GLsizei)d->st.stream_stride[e->stream];
        }
        attr_state *c = &attr_cache[i];
        if (c->buffer != buffer || c->size != f->size || c->type != f->type || c->norm != f->norm || c->stride != stride ||
            c->offset != offset) {
            glBindBuffer(GL_ARRAY_BUFFER, buffer);
            glVertexAttribPointer((GLuint)i, f->size, f->type, f->norm, stride, (const void *)offset);
            c->buffer = buffer; c->size = f->size; c->type = f->type; c->norm = f->norm; c->stride = stride; c->offset = offset;
        }
        GLuint divisor = (instances && (d->st.stream_freq[e->stream] & 0x80000000u)) ? 1u : 0u;
        if (c->divisor != divisor) { glVertexAttribDivisor((GLuint)i, divisor); c->divisor = divisor; }
        want |= 1u << i;
    }
    for (int i = 0; i < 16; ++i) {
        uint32_t bit = 1u << i;
        if ((want & bit) && !(enabled_attribs & bit)) glEnableVertexAttribArray((GLuint)i);
        if (!(want & bit) && (enabled_attribs & bit)) glDisableVertexAttribArray((GLuint)i);
    }
    enabled_attribs = want;
    GLuint trace_query = 0;
    if (tracing(d)) {
        /* The first vertex as the draw reads it, and the transform constants. */
        const d3d_vertex_element *pe = find_element(d, 0, 0);
        uint32_t index = start_vertex;
        if (indexed && !up_indices && d->st.indices) {
            d3d_buffer *ib = (d3d_buffer *)d->st.indices;
            index = ib->format == 102 ? MEM32(BUF_RT(ib)->rt_shadow + start_index * 4u) : MEM16(BUF_RT(ib)->rt_shadow + start_index * 2u);
            index += base_vertex;
        }
        float pos[4] = { 0, 0, 0, 0 };
        if (pe && pe->type <= 3) {
            const uint8_t *vb = NULL;
            uint32_t stride = 0;
            if (up_vertices && pe->stream == 0) { vb = (const uint8_t *)up_vertices; stride = up_stride; }
            else if (d->st.streams[pe->stream]) {
                d3d_buffer *b = (d3d_buffer *)d->st.streams[pe->stream];
                vb = (const uint8_t *)GPTR(BUF_RT(b)->rt_shadow + d->st.stream_offset[pe->stream]);
                stride = d->st.stream_stride[pe->stream];
            }
            if (vb) memcpy(pos, vb + (size_t)index * stride + pe->offset, 4u * (pe->type + 1u));
        }
        const float *c = &d->st.vs_f[0][0];
        void_log("[trace]   v%u pos (%g %g %g %g) usage %u type %d; c0 (%g %g %g %g) c1 (%g %g %g %g) c2 (%g %g %g %g) c3 (%g %g %g %g)",
            index, pos[0], pos[1], pos[2], pos[3], pe ? pe->usage : 99, pe ? pe->type : -1, c[0], c[1], c[2], c[3], c[4], c[5],
            c[6], c[7], c[8], c[9], c[10], c[11], c[12], c[13], c[14], c[15]);
        char tex[256];
        size_t tn = 0;
        tex[0] = 0;
        for (int s2 = 0; s2 < 8; ++s2) {
            d3d_texture *t = (d3d_texture *)d->st.textures[s2];
            if (t && (ps_samplers & (1u << s2)))
                tn += (size_t)snprintf(tex + tn, sizeof tex - tn, " s%d=%ux%u/%u", s2, t->width, t->height, t->format);
        }
        uint32_t ck = (g_icall_trace_idx - 1) & (ICALL_TRACE_SIZE - 1);
        {
            d3d_decl *dd = (d3d_decl *)d->st.decl;
            char dl[256];
            size_t dn = 0;
            dl[0] = 0;
            for (int i = 0; dd && i < dd->count && dn < sizeof dl - 24; ++i)
                dn += (size_t)snprintf(dl + dn, sizeof dl - dn, " %u.%u:t%u@%u", dd->elements[i].usage, dd->elements[i].usage_index,
                    dd->elements[i].type, dd->elements[i].offset);
            void_log("[trace]   decl%s (fvf %X, set vs %08X)", dl, d->st.fvf, shader_tag(d->st.vs));
            float fs, fe, fd;
            memcpy(&fs, &d->st.rs[36], 4); memcpy(&fe, &d->st.rs[37], 4); memcpy(&fd, &d->st.rs[38], 4);
            void_log("[trace]   fog enable %u color %08X table %u vertex %u range %u start %g end %g density %g (port %d)",
                d->st.rs[28], d->st.rs[34], d->st.rs[35], d->st.rs[140], d->st.rs[48], fs, fe, fd, render_fog);
            if (render_xt_blur)
                void_log("[trace]   transition layers %d, longest step %g positions", render_xt_blur, render_xt_spread);
            for (int q = 0; q < render_xt_blur; ++q)
                void_log("[trace]   transition layer %d step (%g %g %g %g) rect (%g %g %g %g)", q, render_xt_steps[q][0],
                    render_xt_steps[q][1], render_xt_steps[q][2], render_xt_steps[q][3], render_xt_rects[q][0],
                    render_xt_rects[q][1], render_xt_rects[q][2], render_xt_rects[q][3]);
        }
        void_log("[trace] draw from %08X prim %u count %u%s vs %08X ps %08X%s blend %u(%u,%u) z %u/%u/%u cull %u cw %X vp %u,%u %ux%u%s",
            g_icall_from[ck], primitive, vertex_count, indexed ? " indexed" : "", shader_tag(vs), shader_tag(ps), (!vs && !ps) ? " (ff)" : "",
            d->st.rs[27], d->st.rs[19], d->st.rs[20], d->st.rs[7], d->st.rs[14], d->st.rs[23], d->st.rs[22], d->st.rs[168],
            d->st.viewport[0], d->st.viewport[1], d->st.viewport[2], d->st.viewport[3], tex);
    }
    if (tracing(d)) {
        static int textures_traced;
        if (getenv("VOID_TRACE_TEXTURES") && textures_traced < 24) {
            d3d_texture *tt = (d3d_texture *)d->st.textures[0];
            if (tt && tt->rtype == D3DRTYPE_TEXTURE) {
                ++textures_traced;
                if (tt->surfaces && tt->surfaces[0]) trace_dump(d, tt->surfaces[0], "stage 0 texture");
            }
        }
        if (vs || ps) d3d_shader_trace();
        if (!vs && !ps) {
            /* Fixed function: the declaration, stage 0 and the first vertices. */
            d3d_decl *decl = (d3d_decl *)d->st.decl;
            char line[512];
            size_t n = 0;
            for (int i = 0; decl && i < decl->count && n < sizeof line - 40; ++i)
                n += (size_t)snprintf(line + n, sizeof line - n, " [s%u+%u t%u u%u.%u]", decl->elements[i].stream,
                    decl->elements[i].offset, decl->elements[i].type, decl->elements[i].usage, decl->elements[i].usage_index);
            const uint32_t *t0 = d->st.tss[0], *t1 = d->st.tss[1];
            void_log("[trace]   ff decl%s fvf %X; ts0 op %u(%X,%X) a %u(%X,%X) tci %X ttf %X; ts1 op %u; lighting %u tf %08X",
                line, d->st.fvf, t0[1], t0[2], t0[3], t0[4], t0[5], t0[6], t0[11], t0[24], t1[1], d->st.rs[137], d->st.rs[60]);
            const uint8_t *vb = NULL;
            uint32_t stride = 0;
            if (up_vertices) { vb = (const uint8_t *)up_vertices; stride = up_stride; }
            else if (d->st.streams[0]) {
                d3d_buffer *b = (d3d_buffer *)d->st.streams[0];
                vb = (const uint8_t *)GPTR(BUF_RT(b)->rt_shadow + d->st.stream_offset[0]);
                stride = d->st.stream_stride[0];
            }
            static int textures_dumped;
            d3d_texture *t0tex = (d3d_texture *)d->st.textures[0];
            if (t0tex && textures_dumped++ < 2 && t0tex->rtype == D3DRTYPE_TEXTURE)
                if (t0tex->surfaces && t0tex->surfaces[0]) trace_dump(d, t0tex->surfaces[0], "ff stage 0 texture");
            for (uint32_t v = 0; vb && v < 4 && v < vertex_count; ++v) {
                const uint32_t *w = (const uint32_t *)(vb + (size_t)(start_vertex + v) * stride);
                float f[8];
                memcpy(f, w, sizeof f);
                void_log("[trace]   v%u: %g %g %g %g | %08X %08X | %g %g", v, f[0], f[1], f[2], f[3], w[4], w[5], f[6], f[7]);
            }
        }
        GLint view[4], scissor[4], fb = 0, status = 0;
        GLfloat range[2];
        glGetIntegerv(GL_VIEWPORT, view);
        glGetIntegerv(GL_SCISSOR_BOX, scissor);
        glGetFloatv(GL_DEPTH_RANGE, range);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fb);
        status = (GLint)glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
        void_log("[trace]   gl viewport %d,%d %dx%d depth %g..%g scissor %s %d,%d %dx%d cull %d depth %d stencil %d blend %d fb %d status %04X",
            view[0], view[1], view[2], view[3], range[0], range[1], glIsEnabled(GL_SCISSOR_TEST) ? "on" : "off", scissor[0],
            scissor[1], scissor[2], scissor[3], glIsEnabled(GL_CULL_FACE), glIsEnabled(GL_DEPTH_TEST), glIsEnabled(GL_STENCIL_TEST),
            glIsEnabled(GL_BLEND), fb, status);
        GLint program = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        GLint af = glGetUniformLocation((GLuint)program, "vpAlphaFunc"), ar = glGetUniformLocation((GLuint)program, "vpAlphaRef");
        GLint afv = -1;
        GLfloat arv = -1;
        if (af >= 0) glGetUniformiv((GLuint)program, af, &afv);
        if (ar >= 0) glGetUniformfv((GLuint)program, ar, &arv);
        void_log("[trace]   alpha test rs %u func %u ref %u; program vpAlphaFunc %d vpAlphaRef %g", d->st.rs[15], d->st.rs[25],
            d->st.rs[24], afv, arv);
        if (getenv("VOID_DEBUG_NOALPHA") && af >= 0) glUniform1i(af, 8);
        raster_state_valid = 0;   /* Tracing can override the D3D raster state. */
        if (getenv("VOID_DEBUG_NODEPTH")) glDisable(GL_DEPTH_TEST);
        if (getenv("VOID_DEBUG_NOCULL")) glDisable(GL_CULL_FACE);
        if (getenv("VOID_TRACE_DIFF")) {
            free(trace_before);
            trace_before = NULL;
            if (!trace_read_rt0(d, &trace_before, &trace_before_w, &trace_before_h)) { free(trace_before); trace_before = NULL; }
        }
        glGenQueries(1, &trace_query);
        glBeginQuery(GL_ANY_SAMPLES_PASSED, trace_query);
    }
    gpu_profile_begin(d->frame);
    GLenum mode = gl_mode(primitive);
    /* Transition layers (xt_layers) go to GL one quad at a time, each with its
     * step and rectangle, into the half-size canvas when the target allows. */
    int parts = render_xt_blur > 1 ? render_xt_blur : 1;
    GLsizei part_count = parts > 1 ? (GLsizei)(vertex_count / (uint32_t)parts) : (GLsizei)vertex_count;
    if (parts > 1) xt_uniforms_begin();
    int canvas = parts > 1 && xt_canvas_begin(d);
    if (indexed) {
        if (up_indices) {
            uint32_t index_bytes = vertex_count * (up_index32 ? 4u : 2u), index_at = 0;
            uint8_t *dst = ring_alloc(index_bytes, &index_at);
            GLuint element = ring_buffer;
            if (dst) memcpy(dst, up_indices, index_bytes);
            else {
                index_at = 0;
                if (!up_ibo) glGenBuffers(1, &up_ibo);
                element = up_ibo;
            }
            if (elem_buffer != element) { glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, element); elem_buffer = element; }
            if (!dst) glBufferData(GL_ELEMENT_ARRAY_BUFFER, index_bytes, up_indices, GL_STREAM_DRAW);
            for (int part = 0; part < parts; ++part) {
                if (parts > 1) xt_uniforms(part);
                glDrawElements(mode, part_count, up_index32 ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT,
                               (const void *)(uintptr_t)(index_at + (uint32_t)part * (uint32_t)part_count * (up_index32 ? 4u : 2u)));
            }
        } else {
            d3d_buffer *ib = (d3d_buffer *)d->st.indices;
            if (!ib) { void_log("[gl] indexed draw without an index buffer"); return 0; }
            uint64_t index_lo = (uint64_t)start_index * (ib->format == 102 ? 4u : 2u);
            uint64_t index_hi = index_lo + (uint64_t)vertex_count * (ib->format == 102 ? 4u : 2u);
            GLuint element = ib->gl;
            int compact = sparse_count || (ib->dirty_pages && index_hi <= ib->size);
            uint32_t compact_at = 0;
            if (compact) {
                const void *data = sparse_count ? (const void *)sparse_indices : (const uint8_t *)GPTR(BUF_RT(ib)->rt_shadow) + index_lo;
                uint32_t size = sparse_count ? vertex_count * 4u : (uint32_t)(index_hi - index_lo);
                uint8_t *dst = ring_alloc(size, &compact_at);
                if (dst) {
                    memcpy(dst, data, size);
                    element = ring_buffer;
                } else {
                    compact_at = 0;
                    draw_buffer_upload(&up_ibo, size, data);
                    element = up_ibo;
                }
            } else if (index_hi <= ib->size) d3d_buffer_flush_range(ib, (uint32_t)index_lo, (uint32_t)index_hi);
            else d3d_buffer_flush(ib);
            if (elem_buffer != element) { glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, element); elem_buffer = element; }
            int i32 = sparse_count || ib->format == 102;
            const void *ptr = (const void *)(uintptr_t)(compact ? compact_at : start_index * (i32 ? 4u : 2u));
            if (instances)
                glDrawElementsInstancedBaseVertex(mode, (GLsizei)vertex_count, i32 ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT, ptr,
                    (GLsizei)instances, draw_base);
            else for (int part = 0; part < parts; ++part) {
                const void *at = (const uint8_t *)ptr + (size_t)part * (size_t)part_count * (i32 ? 4u : 2u);
                if (parts > 1) xt_uniforms(part);
                if (vertex_bounds) {
                    /* GL ranges describe raw indices, before base-vertex rebasing. */
                    GLuint lo = sparse_count ? 0 : first_vertex - base_vertex;
                    GLuint hi = sparse_count ? sparse_count - 1u : last_vertex - base_vertex;
                    glDrawRangeElementsBaseVertex(mode, lo, hi, part_count, i32 ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT, at,
                        draw_base);
                } else {
                    glDrawElementsBaseVertex(mode, part_count, i32 ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT, at, draw_base);
                }
            }
        }
    } else {
        GLint draw_start = local_streams ? 0 : (GLint)start_vertex;
        if (instances) glDrawArraysInstanced(mode, draw_start, (GLsizei)vertex_count, (GLsizei)instances);
        else for (int part = 0; part < parts; ++part) {
            if (parts > 1) xt_uniforms(part);
            glDrawArrays(mode, draw_start + part * part_count, part_count);
        }
    }
    if (canvas) xt_canvas_end();
    render_xt_blur = 0;                        /* a clear or blit after this is no transition draw */
    /* GL errors stay set until read: present checks once per frame, a traced
     * draw at once (a per-draw glGetError is a driver entry ~430 times a frame). */
    GLenum e = trace_query ? glGetError() : GL_NO_ERROR;
    if (e) {
        static int warned;
        if (warned++ < 20) void_log("[gl] draw error %04X (prim %u count %u indexed %d)", e, primitive, vertex_count, indexed);
    }
    if (trace_query) {
        glEndQuery(GL_ANY_SAMPLES_PASSED);
        GLuint passed = 0;
        glGetQueryObjectuiv(trace_query, GL_QUERY_RESULT, &passed);
        glDeleteQueries(1, &trace_query);
        GLint program = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        void_log("[trace]   samples passed: %s (program %d, error %04X)", passed ? "yes" : "NONE", program, e);
        uint8_t *after = NULL;
        uint32_t w = 0, h = 0;
        if (trace_before && trace_read_rt0(d, &after, &w, &h) && w == trace_before_w && h == trace_before_h) {
            uint32_t changed = 0, x0 = w, y0 = h, x1 = 0, y1 = 0;
            double sum_before = 0, sum_after = 0;
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x) {
                    const uint8_t *a = trace_before + 4 * ((size_t)y * w + x), *b = after + 4 * ((size_t)y * w + x);
                    if (a[0] != b[0] || a[1] != b[1] || a[2] != b[2]) {
                        ++changed;
                        sum_before += a[0] + a[1] + a[2];
                        sum_after += b[0] + b[1] + b[2];
                        if (x < x0) x0 = x;
                        if (y < y0) y0 = y;
                        if (x > x1) x1 = x;
                        if (y > y1) y1 = y;
                    }
                }
            if (changed)
                void_log("[trace]   changed %u px in (%u,%u)-(%u,%u), mean rgb %.1f -> %.1f", changed, x0, y0, x1, y1,
                    sum_before / (3.0 * changed), sum_after / (3.0 * changed));
            else
                void_log("[trace]   changed nothing");
        }
        free(after);
    }
    return 1;
}

typedef struct {
    uint32_t primitive, start_vertex, vertex_count, prim_count, base_vertex, start_index, min_index;
    int indexed, up_index32, up_vertices, up_indices;
    uint32_t up_stride, up_vertex_bytes;
    int ui, world_filter, ui_filter, fog, blur;
    float sharpness;
} draw_args;

static void run_draw(void *args)
{
    const draw_args *a = (const draw_args *)args;
    render_ui = a->ui;
    render_filter[0] = a->world_filter; render_filter[1] = a->ui_filter;
    render_fog = a->fog;
    render_blur = a->blur;
    render_sharpness = a->sharpness;
    const uint8_t *data = (const uint8_t *)(a + 1);
    gl_draw(RDEV, a->primitive, a->start_vertex, a->vertex_count, a->prim_count, a->indexed, a->base_vertex,
        a->start_index, a->min_index, a->up_vertices ? data : NULL, a->up_stride,
        a->up_indices ? data + ((a->up_vertex_bytes + 15u) & ~15u) : NULL, a->up_index32);
}

/* The game's thread: the state the draw reads, then the draw with a copy of
 * its UP data; the buffers it reads are marked (d3d9_resource.c). */
int d3d_gl_draw(d3d_device *d, uint32_t primitive, uint32_t start_vertex, uint32_t vertex_count,
    uint32_t prim_count, int indexed, uint32_t base_vertex, uint32_t start_index, uint32_t min_index,
    const void *up_vertices, uint32_t up_stride, const void *up_indices, int up_index32)
{
    if (d3d_rt_executing())
        return gl_draw(d, primitive, start_vertex, vertex_count, prim_count, indexed, base_vertex, start_index,
                       min_index, up_vertices, up_stride, up_indices, up_index32);
    uint32_t vertex_bytes = 0, index_bytes = 0;
    if (up_vertices) {
        uint32_t vertices = vertex_count;
        if (indexed && up_indices) {
            uint32_t max = 0;
            for (uint32_t i = 0; i < vertex_count; ++i) {
                uint32_t v = up_index32 ? ((const uint32_t *)up_indices)[i] : ((const uint16_t *)up_indices)[i];
                if (v > max) max = v;
            }
            vertices = max + 1;
            index_bytes = vertex_count * (up_index32 ? 4u : 2u);
        }
        vertex_bytes = vertices * up_stride;
    }
    d3d_rt_sync_state(d);
    draw_args *a = (draw_args *)d3d_rt_begin(run_draw, (uint32_t)sizeof *a + ((vertex_bytes + 15u) & ~15u) + index_bytes);
    *a = (draw_args){ primitive, start_vertex, vertex_count, prim_count, base_vertex, start_index, min_index,
                      indexed, up_index32, up_vertices != NULL, up_indices != NULL && index_bytes, up_stride, vertex_bytes };
    uint8_t *data = (uint8_t *)(a + 1);
    if (vertex_bytes) memcpy(data, up_vertices, vertex_bytes);
    if (index_bytes) memcpy(data + ((vertex_bytes + 15u) & ~15u), up_indices, index_bytes);
    a->ui = ui_quad_depth != 0;
    a->world_filter = void_port_filter(0);
    a->ui_filter = ui_filter_for_draw();
    a->fog = void_port_fog();
    a->blur = void_port_battle_blur();
    a->sharpness = void_port_sharpness();
    d3d_rt_commit();
    uint64_t at = d3d_rt_position();
    if (at) {
        for (int i = 0; i < 16; ++i) if (d->st.streams[i]) d3d_buffer_read_by((d3d_buffer *)d->st.streams[i], at);
        if (d->st.indices) d3d_buffer_read_by((d3d_buffer *)d->st.indices, at);
    }
    return 1;
}

/* ---------------------------------------------------------------- clear */
void d3d_gl_clear_rects(d3d_device *d, uint32_t count, const int32_t *rects, uint32_t flags, uint32_t color, float z,
    uint32_t stencil)
{
    raster_state_valid = 0;
    d3d_gl_bind_targets(d);
    if (tracing(d)) void_log("[trace] clear flags %X color %08X z %g stencil %u rects %u", flags, color, z, stencil, count);
    GLbitfield mask = 0;
    if ((flags & 1u) && d->rt[0]) {
        mask |= GL_COLOR_BUFFER_BIT;
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        for (int i = 1; i < 4; ++i) glColorMaski((GLuint)i, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glClearColor(((color >> 16) & 255) / 255.0f, ((color >> 8) & 255) / 255.0f, (color & 255) / 255.0f, (color >> 24) / 255.0f);
    }
    if ((flags & 2u) && d->ds) { mask |= GL_DEPTH_BUFFER_BIT; glDepthMask(GL_TRUE); glClearDepthf(z); }
    if ((flags & 4u) && d->ds && d->ds->fmt && d->ds->fmt->stencil) { mask |= GL_STENCIL_BUFFER_BIT; glStencilMask(0xFF); glClearStencil((GLint)stencil); }
    if (!mask) return;
    /* The cleared area is the viewport, narrowed by the scissor and rects. */
    int vx = (int)d->st.viewport[0], vy = (int)d->st.viewport[1];
    int vx2 = vx + (int)d->st.viewport[2], vy2 = vy + (int)d->st.viewport[3];
    if (d->st.rs[174]) {
        int sx = (int)d->st.scissor[0], sy = (int)d->st.scissor[1];
        int sx2 = sx + (int)d->st.scissor[2], sy2 = sy + (int)d->st.scissor[3];
        if (sx > vx) vx = sx;
        if (sy > vy) vy = sy;
        if (sx2 < vx2) vx2 = sx2;
        if (sy2 < vy2) vy2 = sy2;
    }
    glEnable(GL_SCISSOR_TEST);
    if (!count || !rects) {
        if (vx2 > vx && vy2 > vy) {
            ui_scissor(d, vx, vy, vx2 - vx, vy2 - vy);
            glClear(mask);
        }
    } else {
        for (uint32_t i = 0; i < count; ++i) {
            int x1 = rects[4 * i], y1 = rects[4 * i + 1];
            int x2 = rects[4 * i + 2], y2 = rects[4 * i + 3];
            if (x1 < vx) x1 = vx;
            if (y1 < vy) y1 = vy;
            if (x2 > vx2) x2 = vx2;
            if (y2 > vy2) y2 = vy2;
            if (x2 <= x1 || y2 <= y1) continue;
            ui_scissor(d, x1, y1, x2 - x1, y2 - y1);
            glClear(mask);
        }
    }
    glDisable(GL_SCISSOR_TEST);
}

typedef struct { uint32_t count, flags, color, stencil; float z; } clear_args;

static void run_clear(void *args)
{
    const clear_args *a = (const clear_args *)args;
    d3d_gl_clear_rects(RDEV, a->count, a->count ? (const int32_t *)(a + 1) : NULL, a->flags, a->color, a->z, a->stencil);
}

/* The game's thread: rects are guest {x1, y1, x2, y2} quadruples, copied. */
void d3d_gl_clear(d3d_device *d, uint32_t count, uint32_t rects, uint32_t flags, uint32_t color, float z, uint32_t stencil)
{
    uint32_t n = rects ? count : 0;
    d3d_rt_sync_state(d);
    clear_args *a = (clear_args *)d3d_rt_begin(run_clear, (uint32_t)sizeof *a + 16u * n);
    *a = (clear_args){ n, flags, color, stencil, z };
    int32_t *r = (int32_t *)(a + 1);
    for (uint32_t i = 0; i < 4 * n; ++i) r[i] = (int32_t)MEM32(rects + 4 * i);
    d3d_rt_commit();
}

/* -------------------------------------------------------- blits and reads */
/* port_battle_blur: the transition's capture of the frame (0x00C2FF20,
 * StretchRect of the back buffer into a 256x256 target with D3DTEXF_NONE)
 * point-decimates 2400x1080 about 9:1; a whole-surface colour downscale of 2x
 * or more instead box-filters through a mip chain of a copy and samples the
 * nearest larger level bilinearly. Returns the mip level to read (0: none). */
static GLuint aa_tex;
static uint32_t aa_w, aa_h;
static GLenum aa_internal;

/* The smallest mip level of a w x h image still at least dw x dh (0: not a 2x downscale). */
static GLint aa_level_for(uint32_t w, uint32_t h, uint32_t dw, uint32_t dh)
{
    if (!dw || !dh || w < 2 * dw || h < 2 * dh) return 0;
    GLint level = 0;
    while (level < 15 && (w >> (level + 1)) >= dw && (h >> (level + 1)) >= dh) ++level;
    return level;
}

static GLint aa_downsample(d3d_surface *src, const uint32_t *sr, d3d_surface *dst, const uint32_t *dr, uint32_t filter)
{
    if (filter >= 2 || !src->fmt || !dst->fmt || src->fmt->depth || dst->fmt->depth || src->fmt->is_float ||
        !src->fmt->internal || sr[0] || sr[1] || sr[2] != src->width || sr[3] != src->height ||
        dr[0] || dr[1] || dr[2] != dst->width || dr[3] != dst->height) return 0;
    GLint level = aa_level_for(src->width, src->height, dst->width, dst->height);
    if (!level) return 0;
    if (!aa_tex || aa_w != src->width || aa_h != src->height || aa_internal != src->fmt->internal) {
        if (aa_tex) { d3d_gl_forget_texture(aa_tex); glDeleteTextures(1, &aa_tex); }
        GLsizei levels = 1;
        while (((src->width | src->height) >> levels) > 0) ++levels;
        glGenTextures(1, &aa_tex);
        d3d_gl_upload_unit();
        glBindTexture(GL_TEXTURE_2D, aa_tex);
        glTexStorage2D(GL_TEXTURE_2D, levels, src->fmt->internal, (GLsizei)src->width, (GLsizei)src->height);
        aa_w = src->width; aa_h = src->height; aa_internal = src->fmt->internal;
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read_fbo);
    attach(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, src);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw_fbo);
    attach(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, NULL);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, aa_tex, 0);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBlitFramebuffer(0, 0, (GLint)src->width, (GLint)src->height, 0, 0, (GLint)src->width, (GLint)src->height,
        GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    d3d_gl_upload_unit();
    glBindTexture(GL_TEXTURE_2D, aa_tex);
    glGenerateMipmap(GL_TEXTURE_2D);
    unit_tex[upload_unit] = 0;
    return level;
}

static void aa_release(void)
{
    if (aa_tex) { d3d_gl_forget_texture(aa_tex); glDeleteTextures(1, &aa_tex); }
    aa_tex = 0; aa_w = aa_h = 0; aa_internal = 0;
}

static void msaa_resolve_depth(d3d_surface *src)
{
    if (!msaa_depth_buffer || src->gl != msaa_depth_tex) return;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read_fbo);
    attach(GL_READ_FRAMEBUFFER, msaa_depth_point, NULL);
    glFramebufferRenderbuffer(GL_READ_FRAMEBUFFER, msaa_depth_point, GL_RENDERBUFFER, msaa_depth_buffer);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw_fbo);
    attach(GL_DRAW_FRAMEBUFFER, msaa_depth_point, src);
    glDisable(GL_SCISSOR_TEST);
    glDepthMask(GL_TRUE);
    glStencilMask(0xFF);
    GLbitfield mask = GL_DEPTH_BUFFER_BIT | (src->fmt->stencil ? GL_STENCIL_BUFFER_BIT : 0);
    glBlitFramebuffer(0, 0, (GLint)src->width, (GLint)src->height, 0, 0, (GLint)src->width, (GLint)src->height,
                      mask, GL_NEAREST);
    GLenum e = glGetError();
    if (e) void_log("[gl] MSAA depth resolve failed: %04X", e);
}

static void gl_blit_ex(d3d_surface *src, const uint32_t *sr, d3d_surface *dst, const uint32_t *dr, uint32_t filter,
    int smooth)
{
    xt_canvas_resolve();
    raster_state_valid = 0;
    if (RDEV && tracing(RDEV)) {
        GLboolean cm[4];
        glGetBooleanv(GL_COLOR_WRITEMASK, cm);
        void_log("[trace] blit %ux%u fmt %u (%u,%u,%u,%u) -> %ux%u fmt %u (%u,%u,%u,%u) colour mask was %d%d%d%d", src->width,
            src->height, src->format, sr[0], sr[1], sr[2], sr[3], dst->width, dst->height, dst->format, dr[0], dr[1], dr[2], dr[3],
            cm[0], cm[1], cm[2], cm[3]);
        trace_dump(RDEV, src, "blit source");
    }
    if (!read_fbo) { glGenFramebuffers(1, &read_fbo); glGenFramebuffers(1, &draw_fbo); }
    int depth = src->fmt && src->fmt->depth;
    GLenum attachment = depth ? depth_attachment(src) : GL_COLOR_ATTACHMENT0;
    /* A destination the main framebuffer holds is written through it: Mali
     * keeps a clear of that framebuffer pending as the load operation of
     * its render pass and resolves it when the pass ends, after - and over -
     * writes made through other framebuffers (Mali-G76 r26p0). */
    d3d_device *dev = RDEV;
    int slot = -1;
    if (dev) {
        if (depth) slot = dev->ds == dst ? 4 : -1;
        else for (int i = 0; i < 4; ++i) if (dev->rt[i] == dst) slot = i;
    }
    uint32_t source_rect[4], target_rect[4];
    d3d_surface *source = dev ? ui_surface(dev, src) : src, *target = dev ? ui_surface(dev, dst) : dst;
    if (source != src) {
        for (int i = 0; i < 4; ++i) source_rect[i] = (uint32_t)lround((double)(int32_t)sr[i] *
            (i & 1 ? (double)source->height / src->height : (double)source->width / src->width));
        sr = source_rect;
    }
    if (target != dst) {
        for (int i = 0; i < 4; ++i) target_rect[i] = (uint32_t)lround((double)(int32_t)dr[i] *
            (i & 1 ? (double)target->height / dst->height : (double)target->width / dst->width));
        dr = target_rect;
    }
    src = source; dst = target;
    if (depth) msaa_resolve_depth(src);
    uint32_t xt_rect_out[4];
    GLuint xt_target = depth ? 0 : xt_blit_target(dst, dr, xt_rect_out);
    if (xt_target) { dr = xt_rect_out; slot = -1; filter = 2; }
    GLint aa_level = smooth && !depth && !xt_target ? aa_downsample(src, sr, dst, dr, filter) : 0;
    if (slot >= 0) d3d_gl_bind_targets(dev);
    if (slot >= 0 && fbo_multisampled()) slot = -1;   /* a blit cannot write a multisampled framebuffer */
    if (slot >= 0) {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
        if (slot < 4) {
            GLenum bufs[4] = { GL_NONE, GL_NONE, GL_NONE, GL_NONE };
            bufs[slot] = GL_COLOR_ATTACHMENT0 + (GLenum)slot;
            glDrawBuffers(slot + 1, bufs);
            fb_buf_count = -1;
        }
    } else {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw_fbo);
        attach(GL_DRAW_FRAMEBUFFER, depth ? depth_attachment(dst) : GL_COLOR_ATTACHMENT0, xt_target ? NULL : dst);
        if (xt_target) glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, xt_target, 0);
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read_fbo);
    uint32_t aa_rect[4];
    if (aa_level) {
        /* The box-filtered level, read bilinearly. */
        attach(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, NULL);
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, aa_tex, aa_level);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        aa_rect[0] = aa_rect[1] = 0;
        aa_rect[2] = aa_w >> aa_level ? aa_w >> aa_level : 1;
        aa_rect[3] = aa_h >> aa_level ? aa_h >> aa_level : 1;
        sr = aa_rect;
        filter = 2;
    } else {
        attach(GL_READ_FRAMEBUFFER, attachment, src);
    }
    glDisable(GL_SCISSOR_TEST);
    /* StretchRect ignores the write masks; some GL drivers apply them to
     * blits. The next draw re-applies the D3D masks. */
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glStencilMask(0xFF);
    GLbitfield mask = depth ? (GL_DEPTH_BUFFER_BIT | (src->fmt->stencil ? GL_STENCIL_BUFFER_BIT : 0)) : GL_COLOR_BUFFER_BIT;
    glBlitFramebuffer((GLint)sr[0], (GLint)sr[1], (GLint)sr[2], (GLint)sr[3], (GLint)dr[0], (GLint)dr[1], (GLint)dr[2], (GLint)dr[3],
        mask, (!depth && filter >= 2) ? GL_LINEAR : GL_NEAREST);
    GLenum e = glGetError();
    if (e) void_log("[gl] StretchRect %ux%u fmt %u -> %ux%u fmt %u error %04X", src->width, src->height, src->format,
        dst->width, dst->height, dst->format, e);
    if (RDEV && tracing(RDEV)) {
        GLenum rs = glCheckFramebufferStatus(GL_READ_FRAMEBUFFER), ds = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
        GLint rb = 0, db = 0;
        glGetIntegerv(GL_READ_BUFFER, &rb);
        glGetIntegerv(GL_DRAW_BUFFER0, &db);
        void_log("[trace]   blit read fb %04X buffer %04X, draw fb %04X buffer %04X", rs, rb, ds, db);
        trace_dump(RDEV, dst, "blit result");
    }
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    if (RDEV) RDEV->fbo_dirty = 1;
}

static void gl_blit(d3d_surface *src, const uint32_t *sr, d3d_surface *dst, const uint32_t *dr, uint32_t filter)
{
    gl_blit_ex(src, sr, dst, dr, filter, 0);
}

/* Logical RGBA of rect (x0, y0, x1, y1) of a GPU surface: storage rows are
 * D3D rows, so the rect reads unchanged. Returns 0 if GL cannot read it. */
static int gl_read_rgba(d3d_surface *s, const uint32_t *r, float *out)
{
    xt_canvas_resolve();
    if (!s->fmt || s->fmt->depth || !s->fmt->internal) return 0;
    d3d_surface *shown = ui_surface(RDEV, s);
    if (shown != s) ui_copy(shown, s);
    if (!read_fbo) { glGenFramebuffers(1, &read_fbo); glGenFramebuffers(1, &draw_fbo); }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read_fbo);
    attach(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, s);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    GLsizei w = (GLsizei)(r[2] - r[0]), h = (GLsizei)(r[3] - r[1]);
    int ok = glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (ok) {
        while (glGetError()) {}
        if (s->fmt->is_float) {
            glReadPixels((GLint)r[0], (GLint)r[1], w, h, GL_RGBA, GL_FLOAT, out);
        } else {
            uint8_t *tmp = (uint8_t *)malloc((size_t)w * (size_t)h * 4);
            glReadPixels((GLint)r[0], (GLint)r[1], w, h, GL_RGBA, GL_UNSIGNED_BYTE, tmp);
            d3d_gl_layout_to_rgba(GL_RGBA, GL_UNSIGNED_BYTE, tmp, (uint32_t)(w * h), out);
            free(tmp);
        }
        ok = glGetError() == GL_NO_ERROR;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    if (RDEV) RDEV->fbo_dirty = 1;
    if (!ok) return 0;
    /* Standalone GPU surfaces are stored like render targets (d3d_surface_new). */
    uint32_t usage = s->container ? s->container->usage : (s->usage | D3DUSAGE_RENDERTARGET);
    GLint sw[4];
    d3d_storage_swizzle(s->fmt, usage, sw);
    d3d_swizzle_rgba(sw, out, (uint32_t)(w * h));
    return 1;
}

typedef struct { d3d_surface *src, *dst; uint32_t sr[4], dr[4], filter; int smooth, blur; } blit_args;
static void run_blit(void *args)
{
    const blit_args *a = (const blit_args *)args;
    render_blur = a->blur;
    gl_blit_ex(a->src, a->sr, a->dst, a->dr, a->filter, a->smooth);
}

/* The game's thread: StretchRect, D3DXLoadSurfaceFromSurface. */
void d3d_gl_blit(d3d_surface *src, const uint32_t *sr, d3d_surface *dst, const uint32_t *dr, uint32_t filter)
{
    if (d3d_rt_executing()) { gl_blit(src, sr, dst, dr, filter); return; }
    if (g_d3d_device) d3d_rt_sync_state(g_d3d_device);
    /* Only the game's own StretchRect of the swap chain's image is smoothed (the transition's capture). */
    int smooth = g_d3d_device && src == g_d3d_device->backbuffer && void_port_battle_blur();
    blit_args a = { src, dst, { sr[0], sr[1], sr[2], sr[3] }, { dr[0], dr[1], dr[2], dr[3] }, filter, smooth,
                    void_port_battle_blur() };
    d3d_rt_call(run_blit, &a, sizeof a);
}

typedef struct { d3d_surface *s; const uint32_t *r; float *out; int ok; } read_args;
static void run_read_rgba(void *args) { read_args *a = (read_args *)args; a->ok = gl_read_rgba(a->s, a->r, a->out); }

/* Any thread of the bridge: the game's waits for the render thread to read. */
int d3d_gl_read_rgba(d3d_surface *s, const uint32_t *r, float *out)
{
    if (d3d_rt_executing()) return gl_read_rgba(s, r, out);
    read_args a = { s, r, out, 0 };
    d3d_rt_sync(run_read_rgba, &a);
    return a.ok;
}

/* A whole GPU surface into guest memory in its own format (LockRect,
 * GetRenderTargetData): the game's thread waits meanwhile, so the render
 * thread writes its memory. */
static void gl_read_surface(d3d_surface *src, uint32_t dst_mem, uint32_t dst_pitch)
{
    uint32_t w = src->width, h = src->height, rect[4] = { 0, 0, w, h };
    float *px = (float *)malloc((size_t)w * h * 16);
    if (!d3d_gl_read_rgba(src, rect, px)) {
        void_log("[gl] surface %ux%u format %u cannot be read back", w, h, src->format);
        for (uint32_t y = 0; y < h; ++y) memset(GPTR(dst_mem + y * dst_pitch), 0, dst_pitch);
    } else {
        for (uint32_t y = 0; y < h; ++y)
            if (!d3d_format_encode(src->format, px + (size_t)y * w * 4, w, (uint8_t *)GPTR(dst_mem + y * dst_pitch))) {
                void_log("[gl] read back of format %u unsupported", src->format);
                break;
            }
    }
    free(px);
}

typedef struct { d3d_surface *src; uint32_t mem, pitch; } read_surface_args;
static void run_read_surface(void *args)
{
    const read_surface_args *a = (const read_surface_args *)args;
    gl_read_surface(a->src, a->mem, a->pitch);
}

void d3d_gl_read_surface(d3d_surface *src, uint32_t dst_mem, uint32_t dst_pitch)
{
    if (d3d_rt_executing()) { gl_read_surface(src, dst_mem, dst_pitch); return; }
    if (g_d3d_device) d3d_rt_sync_state(g_d3d_device);
    read_surface_args a = { src, dst_mem, dst_pitch };
    d3d_rt_sync(run_read_surface, &a);
}

static void gl_fill(d3d_surface *dst, const uint32_t *r, uint32_t color)
{
    xt_canvas_resolve();
    raster_state_valid = 0;
    uint32_t scaled[4];
    d3d_surface *target = RDEV ? ui_surface(RDEV, dst) : dst;
    if (target != dst) {
        for (int i = 0; i < 4; ++i) scaled[i] = (uint32_t)lround((double)(int32_t)r[i] *
            (i & 1 ? (double)target->height / dst->height : (double)target->width / dst->width));
        r = scaled; dst = target;
    }
    if (!read_fbo) { glGenFramebuffers(1, &read_fbo); glGenFramebuffers(1, &draw_fbo); }
    glBindFramebuffer(GL_FRAMEBUFFER, draw_fbo);
    attach(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, dst);
    glEnable(GL_SCISSOR_TEST);
    glScissor((GLint)r[0], (GLint)r[1], (GLsizei)(r[2] - r[0]), (GLsizei)(r[3] - r[1]));
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(((color >> 16) & 255) / 255.0f, ((color >> 8) & 255) / 255.0f, (color & 255) / 255.0f, (color >> 24) / 255.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    if (RDEV) RDEV->fbo_dirty = 1;
}

typedef struct { d3d_surface *dst; uint32_t r[4], color; } fill_args;
static void run_fill(void *args) { const fill_args *a = (const fill_args *)args; gl_fill(a->dst, a->r, a->color); }

void d3d_gl_fill(d3d_surface *dst, const uint32_t *r, uint32_t color)
{
    fill_args a = { dst, { r[0], r[1], r[2], r[3] }, color };
    d3d_rt_call(run_fill, &a, sizeof a);
}

/* --------------------------------------------------------------- present */
void d3d_gl_dump_frame(d3d_device *dev, const char *path)
{
    d3d_surface *bb = dev->backbuffer;
    uint32_t w = bb->width, h = bb->height;
    uint8_t *px = (uint8_t *)malloc((size_t)w * h * 4);
    if (!read_fbo) { glGenFramebuffers(1, &read_fbo); glGenFramebuffers(1, &draw_fbo); }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read_fbo);
    attach(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, bb);
    glReadPixels(0, 0, (GLsizei)w, (GLsizei)h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    dev->fbo_dirty = 1;
    FILE *f = fopen(path, "wb");
    if (f) {
        uint32_t row = w * 3, pad = (4 - row % 4) % 4, size = 54 + (row + pad) * h;
        uint8_t header[54] = { 'B', 'M' };
        memcpy(header + 2, &size, 4);
        uint32_t v = 54; memcpy(header + 10, &v, 4);
        v = 40; memcpy(header + 14, &v, 4);
        memcpy(header + 18, &w, 4); memcpy(header + 22, &h, 4);
        header[26] = 1; header[28] = 24;
        fwrite(header, 1, 54, f);
        uint8_t zero[4] = {0};
        /* BMP rows run bottom-up; the backbuffer's row 0 is the top. */
        for (uint32_t y = h; y-- > 0;) {
            for (uint32_t x = 0; x < w; ++x) {
                uint8_t *p = px + ((size_t)y * w + x) * 4;
                uint8_t bgr[3] = { p[2], p[1], p[0] };
                fwrite(bgr, 1, 3, f);
            }
            fwrite(zero, 1, pad, f);
        }
        fclose(f);
        void_log("[gl] frame %u written to %s", dev->frame, path);
    }
    free(px);
}

static volatile int dump_requested;

/* Dump the next presented frame (scripted "shot"). */
void d3d_request_frame_dump(void) { dump_requested = 1; }

#include "d3d9_combat_route.inc"

/* The EGL context/window belongs to the activity; device-owned GL state does not. */
static void gl_device_destroy(void)
{
    raster_state_valid = 0;
    ui_active = 0;
    ui_owner = NULL; ui_backbuffer = ui_depth_source = NULL;
    ui_release(&ui_color); ui_release(&ui_depth);
    d3d_filter_reset();
    gamma_release();
    aa_release();
    xt_reset();
    xt_canvas_release();
    combat_route_reset();
    glUseProgram(0);
    d3d_shader_reset();
    d3d_ff_reset();
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (fbo) glDeleteFramebuffers(1, &fbo);
    if (read_fbo) glDeleteFramebuffers(1, &read_fbo);
    if (draw_fbo) glDeleteFramebuffers(1, &draw_fbo);
    fbo = read_fbo = draw_fbo = 0;
    for (int i = 0; i < 4; ++i) fb_color[i] = (fb_attachment){FB_UNKNOWN, 0, 0, 0, 0};
    fb_depth = (fb_attachment){FB_UNKNOWN, 0, 0, 0, 0};
    fb_depth_point = FB_UNKNOWN;
    msaa_color_tex = msaa_depth_tex = 0;
    msaa_samples = 0;
    msaa_depth_release();
    fb_depth_w = fb_depth_h = 0;
    memset(fb_bufs, 0, sizeof fb_bufs);
    fb_buf_count = -1;
    for (GLuint i = 0; i < 32; ++i) {
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, 0);
        glBindTexture(GL_TEXTURE_3D, 0);
        glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
        glBindSampler(i, 0);
    }
    for (int i = 0; i < sampler_count; ++i) glDeleteSamplers(1, &sampler_cache[i].sampler);
    memset(sampler_cache, 0, sizeof sampler_cache);
    sampler_next = 0;
    sampler_count = 0;
    memset(unit_tex, 0, sizeof unit_tex);
    memset(unit_sampler, 0, sizeof unit_sampler);
    memset(unit_target, 0, sizeof unit_target);
    active_unit = -1;
    if (vao) glDeleteVertexArrays(1, &vao);
    if (up_vbo) glDeleteBuffers(1, &up_vbo);
    if (up_ibo) glDeleteBuffers(1, &up_ibo);
    for (unsigned stream = 0; stream < 16; ++stream)
        if (stream_vbos[stream]) glDeleteBuffers(1, &stream_vbos[stream]);
    memset(stream_vbos, 0, sizeof stream_vbos);
    ring_release();
    free(sparse_indices); free(sparse_hash); free(sparse_data); free(sparse_map);
    sparse_indices = sparse_vertices = NULL; sparse_hash = NULL; sparse_data = NULL;
    sparse_capacity = sparse_hash_capacity = sparse_data_capacity = 0;
    sparse_map = NULL; sparse_map_capacity = sparse_map_generation = 0;
    vao = up_vbo = up_ibo = 0;
    memset(attr_cache, 0, sizeof attr_cache);
    attr_cache_ready = 0;
    enabled_attribs = 0;
    elem_buffer = FB_UNKNOWN;
    trace_rt = NULL;
    free(trace_before);
    trace_before = NULL;
    trace_before_w = trace_before_h = trace_seq = 0;
    dump_requested = 0;
    draw_calls = swap_ns = 0;
    vb_upload_calls = vb_upload_bytes = vb_upload_frame_bytes = vb_upload_peak_bytes = vb_sparse_calls = vb_sparse_saved = 0;
    depth_trace_remaining = 0;
    __atomic_store_n(&depth_trace_requested, 0u, __ATOMIC_RELAXED);
}

static void run_device_destroy(void *unused) { (void)unused; gl_device_destroy(); }

static void run_benchmark_sync(void *unused)
{
    (void)unused;
    d3d_rt_wait_begin();
    glFinish();
    d3d_rt_wait_end();
}

/* The hardware benchmark's VB Lock/Unlock trick cannot wait on our CPU copies. */
void sub_00C308B0(void)
{
    if (g_d3d_device) d3d_rt_sync(run_benchmark_sync, NULL);
    g_eax = D3D_OK;
    g_esp += 4;
}

void d3d_gl_device_destroy(void)
{
    frame_deadline_ns = 0;
    d3d_gl_combat_route(NULL, 0);
    d3d_rt_sync(run_device_destroy, NULL);
}

/* Present commits its GL/frame state first; audio and other guest threads may
 * run during the deadline wait without changing the simulation clock. */
static void frame_limit(float fps)
{
    if (atomic_exchange(&pace_restart, 0)) frame_deadline_ns = 0;
    if (!atomic_load(&surface_live) || fps <= 0.0f) {
        frame_deadline_ns = 0;
        return;
    }
    uint64_t period = (uint64_t)(1000000000.0 / (double)fps);
    uint64_t now = void_perf_now_ns();
    if (period != frame_period_ns || !frame_deadline_ns || now >= frame_deadline_ns + period) {
        frame_deadline_ns = now;
        frame_period_ns = period;
    }
    if (now < frame_deadline_ns) {
        struct timespec deadline = { (time_t)(frame_deadline_ns / 1000000000ull),
                                     (long)(frame_deadline_ns % 1000000000ull) };
        void_blocking_begin();
        int error;
        do { error = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline, NULL); } while (error == EINTR);
        void_blocking_end();
        if (error) {
            void_log("[gl] frame deadline wait failed %d", error);
            frame_deadline_ns = 0;
            return;
        }
        now = void_perf_now_ns();
    }
    /* A slow frame or background/resume never creates a catch-up burst. */
    frame_deadline_ns = now >= frame_deadline_ns + period ? now + period : frame_deadline_ns + period;
}

/* The game's thread: the limiter's sleep without the machine-lock wait after it (perf_diag.c). */
static uint64_t pace_total_ns;
static uint64_t vsync_window_start;
static uint32_t vsync_window_frames;
static int vsync_unreliable;

/* One pacer (C6): when the effective cap equals the panel's refresh (port_settings.c), the swap
 * with interval 1 already holds the game to it, and a timer on top of the vsync only adds a
 * phase that misses vsyncs. The timer stays below the refresh (cadences), for an immediate
 * present interval, and for the session once the frames run faster than the refresh (a driver
 * that ignores the interval). Only with the render thread: the game then waits for the swap
 * with the machine released (d3d_rt_frame_wait), while inline GL swaps holding it, and the
 * timer's sleep is the other guest threads' (FMOD's) time. The pace-timer flag file keeps the
 * timer always. */
static int pace_by_vsync(float fps, uint64_t now)
{
    if (!window_mode || game_swap_interval != 1 || vsync_unreliable || !d3d_rt_threaded() || !void_port_vsync_paced()) {
        vsync_window_start = 0;
        return 0;
    }
    if (!vsync_window_start || now - vsync_window_start > 3000000000ull) { vsync_window_start = now; vsync_window_frames = 0; }
    else if (++vsync_window_frames >= 120 && now - vsync_window_start >= 1000000000ull) {
        double rate = vsync_window_frames * 1e9 / (double)(now - vsync_window_start);
        if (rate > fps * 1.15) {
            vsync_unreliable = 1;
            void_log("[gl] %.1f fps under vsync at a %.1f Hz panel: the frame timer paces from now on", rate, fps);
            return 0;
        }
        vsync_window_start = now;
        vsync_window_frames = 0;
    }
    return 1;
}

void d3d_gl_frame_pace(void)
{
    uint64_t start = void_perf_now_ns(), lock_before = void_lock_wait_ns();
    float fps = void_port_effective_fps();
    uint64_t extra = void_diag_inject_pace();
    if (extra) {
        struct timespec nap = { 0, (long)extra };
        void_blocking_begin();
        while (nanosleep(&nap, &nap) && errno == EINTR) {}
        void_blocking_end();
    }
    if (pace_by_vsync(fps, start)) {
        atomic_exchange(&pace_restart, 0);
        frame_deadline_ns = 0;
    } else {
        frame_limit(fps);
    }
    uint64_t spent = void_perf_now_ns() - start, locked = void_lock_wait_ns() - lock_before;
    pace_total_ns += spent > locked ? spent - locked : 0;
    if (!void_frame_monitor_on) return;
    d3d_rt_stats_t rt;
    d3d_rt_stats(&rt);
    void_frame_in in = { .frame = g_d3d_device ? g_d3d_device->frame - 1u : 0, .threaded = d3d_rt_threaded(),
        .surface_live = atomic_load(&surface_live), .pace_ns = pace_total_ns,
        .swap_ns = atomic_load_explicit(&swap_total_ns, memory_order_relaxed),
        .frame_wait_ns = rt.frame_wait_ns, .sync_ns = rt.sync_ns, .ring_wait_ns = rt.ring_wait_ns,
        .render_busy_ns = rt.render_busy_ns, .cap = void_port_fps_limit(), .eff_cap = fps };
    void_frame_monitor(&in);
}

/* -------------------------------------------------------------- gamma
 * IDirect3DDevice9::SetGammaRamp: the hardware ramp D3D9 applies to the whole
 * presented image, the game's own brightness option. An identity ramp (within
 * one 8-bit step, as the game's gamma 1.0 ramp x * 65535/256 is) keeps the
 * plain present blit; any other draws the frame through a 256-entry LUT,
 * interpolated between entries as the scaled image falls between pixels. */
static uint8_t gamma_lut_data[256 * 4];
static int gamma_identity = 1, gamma_dirty, gamma_failed;
static GLuint gamma_program, gamma_lut, gamma_sampler;
static GLint gamma_image_loc, gamma_lut_loc;

static void run_set_gamma(void *args)
{
    const uint16_t *ramp = (const uint16_t *)args;
    int identity = 1;
    for (int i = 0; i < 256; ++i) {
        for (int c = 0; c < 3; ++c) {
            unsigned v = ((unsigned)ramp[c * 256 + i] + 128u) / 257u;
            gamma_lut_data[4 * i + c] = (uint8_t)(v > 255u ? 255u : v);
            if ((int)v - i > 1 || i - (int)v > 1) identity = 0;
        }
        gamma_lut_data[4 * i + 3] = 255;
    }
    if (identity != gamma_identity) void_log("[gl] gamma ramp %s", identity ? "identity" : "applied at present");
    gamma_identity = identity;
    gamma_dirty = 1;
}

/* The game's thread (SetGammaRamp). */
void d3d_gl_set_gamma(const uint16_t *ramp)
{
    d3d_rt_call(run_set_gamma, ramp, 768u * 2u);
}

static int gamma_ready(void)
{
    if (gamma_program || gamma_failed) return gamma_program != 0;
    const char *vertex = "#version 310 es\nout highp vec2 uv;\n"
        "void main(){vec2 p=vec2(gl_VertexID&1,gl_VertexID>>1)*2.0;uv=vec2(p.x,1.0-p.y);gl_Position=vec4(p*2.0-1.0,0.0,1.0);}";
    const char *fragment = "#version 310 es\nprecision highp float;\nin highp vec2 uv;\n"
        "uniform highp sampler2D image;uniform highp sampler2D lut;layout(location=0)out vec4 color;\n"
        "float ramp(float v,int c){float x=clamp(v,0.0,1.0)*255.0;float i=floor(x);\n"
        " float a=texelFetch(lut,ivec2(int(i),0),0)[c],b=texelFetch(lut,ivec2(min(int(i)+1,255),0),0)[c];return mix(a,b,x-i);}\n"
        "void main(){vec4 c=texture(image,uv);color=vec4(ramp(c.r,0),ramp(c.g,1),ramp(c.b,2),1.0);}";
    GLuint shaders[2] = { glCreateShader(GL_VERTEX_SHADER), glCreateShader(GL_FRAGMENT_SHADER) };
    const char *sources[2] = { vertex, fragment };
    GLuint program = glCreateProgram();
    for (int i = 0; i < 2; ++i) {
        glShaderSource(shaders[i], 1, &sources[i], NULL);
        glCompileShader(shaders[i]);
        glAttachShader(program, shaders[i]);
    }
    glLinkProgram(program);
    GLint ok = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    for (int i = 0; i < 2; ++i) glDeleteShader(shaders[i]);
    if (!ok) {
        char log[1024];
        glGetProgramInfoLog(program, sizeof log, NULL, log);
        void_log("[gl] gamma program failed: %s", log);
        glDeleteProgram(program);
        gamma_failed = 1;
        return 0;
    }
    gamma_program = program;
    gamma_image_loc = glGetUniformLocation(program, "image");
    gamma_lut_loc = glGetUniformLocation(program, "lut");
    glGenTextures(1, &gamma_lut);
    glGenSamplers(1, &gamma_sampler);
    glSamplerParameteri(gamma_sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glSamplerParameteri(gamma_sampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glSamplerParameteri(gamma_sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glSamplerParameteri(gamma_sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gamma_dirty = 1;
    return 1;
}

/* Draws `bb` into the window rectangle through the ramp; 0: blit instead. */
static int gamma_present(d3d_device *dev, d3d_surface *bb, int dx, int dy, int dw, int dh)
{
    if (gamma_identity || !bb->gl || !gamma_ready()) return 0;
    glActiveTexture(GL_TEXTURE30);
    glBindTexture(GL_TEXTURE_2D, gamma_lut);
    glBindSampler(30, 0);
    if (gamma_dirty) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 256, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, gamma_lut_data);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        gamma_dirty = 0;
    }
    glActiveTexture(GL_TEXTURE31);
    glBindTexture(GL_TEXTURE_2D, bb->gl);
    glBindSampler(31, gamma_sampler);
    glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_POLYGON_OFFSET_FILL);
    glViewport(dx, dy, dw, dh);
    glUseProgram(gamma_program);
    glUniform1i(gamma_image_loc, 31);
    glUniform1i(gamma_lut_loc, 30);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    /* The units, program and raster state the draw path caches. */
    for (int unit = 30; unit < 32; ++unit) unit_tex[unit] = unit_sampler[unit] = unit_target[unit] = 0;
    d3d_gl_filter_done(dev);
    return 1;
}

static void gamma_release(void)
{
    if (gamma_program) glDeleteProgram(gamma_program);
    if (gamma_lut) glDeleteTextures(1, &gamma_lut);
    if (gamma_sampler) glDeleteSamplers(1, &gamma_sampler);
    gamma_program = gamma_lut = gamma_sampler = 0;
    gamma_failed = 0;
    gamma_dirty = 1;
}

/* What the game's thread did meanwhile, as of its present (frame statistics). */
static uint64_t present_game_cpu_ns, present_game_wait_ns;
static d3d_rt_stats_t present_game_stats;

static void gl_present(d3d_device *dev, const combat_route_snapshot *route)
{
    xt_canvas_resolve();
    gpu_profile_end(dev->frame);
    ring_frame_end();
    GLenum error = glGetError();
    if (error) {
        static int warned;
        if (warned++ < 20) void_log("[gl] error %04X during frame %u", error, dev->frame);
    }
    depth_trace_present(dev);
    raster_state_valid = 0;
    if (vb_upload_frame_bytes > vb_upload_peak_bytes) vb_upload_peak_bytes = vb_upload_frame_bytes;
    vb_upload_frame_bytes = 0;
    static struct timespec fps_start, cpu_start;
    static uint64_t wait_start, draws_start, swap_start_ns, game_cpu_start;
    static d3d_rt_stats_t rt_start;
    static uint32_t fps_frame;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    /* Every 600 frames, or every 5 s when frames are slow. */
    if (dev->frame - fps_frame >= 600 || !fps_start.tv_sec || now.tv_sec - fps_start.tv_sec >= 5) {
        struct timespec cpu;
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu);
        uint64_t wait = d3d_rt_threaded() ? present_game_wait_ns : void_lock_wait_ns();
        double dt = (double)(now.tv_sec - fps_start.tv_sec) + (double)(now.tv_nsec - fps_start.tv_nsec) / 1e9;
        double dcpu = (double)(cpu.tv_sec - cpu_start.tv_sec) + (double)(cpu.tv_nsec - cpu_start.tv_nsec) / 1e9;
        uint32_t frames = dev->frame - fps_frame;
        /* cpu: the game's thread; the render thread's own time follows when it runs apart. */
        double game_cpu = d3d_rt_threaded() ? (double)(present_game_cpu_ns - game_cpu_start) / 1e9 : dcpu;
        const d3d_rt_stats_t *rt = &present_game_stats;
        if (fps_start.tv_sec && frames && d3d_rt_threaded())
            void_log("[rt] frame %u: render thread %.1f ms busy, %.1f ms cpu per frame; game waits per frame %.2f ms "
                "for frames, %.2f ms for answers (%.1f), %.2f ms for ring/buffers (%.1f); %.0f records, %.0f KiB",
                dev->frame, (double)(rt->render_busy_ns - rt_start.render_busy_ns) / 1e6 / frames, 1000.0 * dcpu / frames,
                (double)(rt->frame_wait_ns - rt_start.frame_wait_ns) / 1e6 / frames,
                (double)(rt->sync_ns - rt_start.sync_ns) / 1e6 / frames, (double)(rt->syncs - rt_start.syncs) / frames,
                (double)(rt->ring_wait_ns - rt_start.ring_wait_ns) / 1e6 / frames,
                (double)(rt->ring_waits - rt_start.ring_waits) / frames,
                (double)(rt->records - rt_start.records) / frames, (double)(rt->bytes - rt_start.bytes) / 1024.0 / frames);
        if (fps_start.tv_sec && frames)
            void_log("[gl] frame %u: %.1f fps; per frame %.1f ms wall, %.1f ms cpu, %.1f ms machine wait, %.0f draws, "
                "%.1f ms swap; compact VB %.1f KiB/frame, %.1f calls/frame, %.1f KiB peak; sparse %llu draws %.1f MiB/frame saved",
                dev->frame, frames / dt, 1000.0 * dt / frames, 1000.0 * game_cpu / frames,
                (double)(wait - wait_start) / 1e6 / frames, (double)(draw_calls - draws_start) / frames,
                (double)(swap_ns - swap_start_ns) / 1e6 / frames,
                (double)vb_upload_bytes / 1024.0 / frames, (double)vb_upload_calls / frames,
                (double)vb_upload_peak_bytes / 1024.0,
                (unsigned long long)vb_sparse_calls, (double)vb_sparse_saved / (1024.0 * 1024.0) / frames);
        if (fps_start.tv_sec && frames) void_thunk_stats(frames);
        vb_upload_calls = vb_upload_bytes = vb_upload_peak_bytes = vb_sparse_calls = vb_sparse_saved = 0;
        draws_start = draw_calls;
        swap_start_ns = swap_ns;
        fps_start = now;
        cpu_start = cpu;
        game_cpu_start = present_game_cpu_ns;
        rt_start = present_game_stats;
        wait_start = wait;
        fps_frame = dev->frame;
    }
    if (tracing(dev)) {
        if (trace_rt && trace_rt != dev->backbuffer) trace_dump(dev, trace_rt, "target done");
        trace_dump(dev, dev->backbuffer, "present");
        trace_rt = NULL;
        void_log("[trace] frame %u presented", dev->frame);
    }
    if (dump_requested) {
        dump_requested = 0;
        char path[1100];
        snprintf(path, sizeof path, "%s/frames", void_data_dir());
        mkdir(path, 0775);
        snprintf(path, sizeof path, "%s/frames/shot_%05u.bmp", void_data_dir(), dev->frame);
        d3d_gl_dump_frame(dev, path);
    }
    if (dump_every && dev->frame % (uint32_t)dump_every == 0) {
        char path[1100];
        snprintf(path, sizeof path, "%s/frames", void_data_dir());
        mkdir(path, 0775);
        snprintf(path, sizeof path, "%s/frames/frame_%05u.bmp", void_data_dir(), dev->frame);
        d3d_gl_dump_frame(dev, path);
    }
    if (window_mode) follow_window();
    if (window_mode && egl_surface != EGL_NO_SURFACE) {
        EGLint sw = 0, sh = 0;
        eglQuerySurface(egl_display, egl_surface, EGL_WIDTH, &sw);
        eglQuerySurface(egl_display, egl_surface, EGL_HEIGHT, &sh);
        d3d_surface *bb = ui_surface(dev, dev->backbuffer);
        if (!read_fbo) { glGenFramebuffers(1, &read_fbo); glGenFramebuffers(1, &draw_fbo); }
        glBindFramebuffer(GL_READ_FRAMEBUFFER, read_fbo);
        attach(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, bb);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        /* Fit with the original aspect ratio; flip rows to the window's. */
        float scale = fminf((float)sw / (float)bb->width, (float)sh / (float)bb->height);
        int dw = (int)((float)bb->width * scale), dh = (int)((float)bb->height * scale);
        int dx = (sw - dw) / 2, dy = (sh - dh) / 2;
        if (!gamma_present(dev, bb, dx, dy, dw, dh))
            glBlitFramebuffer(0, 0, (GLint)bb->width, (GLint)bb->height, dx, dy + dh, dx + dw, dy, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        combat_route_draw(dev, route, dx, dy, dw, dh);
        /* Present hands off after the swap and frame state are committed. */
        struct timespec swap_start, swap_end;
        clock_gettime(CLOCK_MONOTONIC, &swap_start);
        diag_identity(sw, sh, (int)bb->width, (int)bb->height);
        timestamps_before_swap(dev->frame, (uint64_t)swap_start.tv_sec * 1000000000ull + (uint64_t)swap_start.tv_nsec);
        eglSwapBuffers(egl_display, egl_surface);
        clock_gettime(CLOCK_MONOTONIC, &swap_end);
        swap_ns += (uint64_t)(swap_end.tv_sec - swap_start.tv_sec) * 1000000000ull + (uint64_t)swap_end.tv_nsec -
                   (uint64_t)swap_start.tv_nsec;
        atomic_fetch_add_explicit(&swap_total_ns, (uint64_t)(swap_end.tv_sec - swap_start.tv_sec) * 1000000000ull +
                                  (uint64_t)swap_end.tv_nsec - (uint64_t)swap_start.tv_nsec, memory_order_relaxed);
        timestamps_after_swap(dev->frame);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        dev->fbo_dirty = 1;
    } else {
        glFlush();
    }
    ui_active = 0;
    ui_depth_source = NULL;
    dev->fbo_dirty = 1;
    raster_state_valid = 0;
    void_android_frame_presented();
    void_perf_frame_end(dev->frame);
}

typedef struct {
    uint32_t frame;
    uint64_t game_cpu_ns, game_wait_ns;
    d3d_rt_stats_t stats;
    combat_route_snapshot route;
} present_args;

static void run_present(void *args)
{
    const present_args *a = (const present_args *)args;
    d3d_rt_mirror_frame(a->frame);
    present_game_cpu_ns = a->game_cpu_ns;
    present_game_wait_ns = a->game_wait_ns;
    present_game_stats = a->stats;
    gl_present(RDEV, &a->route);
    d3d_rt_mirror_frame(a->frame + 1);    /* the game counts on to the next frame */
    d3d_rt_frame_done();
}

/* The game's thread: the frame goes to the render thread, which starts on it
 * at once; the game records the next while that one is drawn, never more. */
void d3d_query_log(uint32_t frames);
void d3d_gl_present(d3d_device *dev)
{
    static uint32_t logged_frame;
    if (dev->frame - logged_frame >= 300) { d3d_query_log(dev->frame - logged_frame); logged_frame = dev->frame; }
    struct timespec cpu;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu);
    present_args a = { .frame = dev->frame, .game_cpu_ns = (uint64_t)cpu.tv_sec * 1000000000ull + (uint64_t)cpu.tv_nsec,
        .game_wait_ns = void_lock_wait_ns(), .route = combat_route_game };
    d3d_rt_stats(&a.stats);
    d3d_rt_sync_state(dev);
    d3d_rt_frame_queued();
    d3d_rt_call(run_present, &a, sizeof a);
    d3d_rt_flush();
    d3d_rt_frame_wait(1);
}
