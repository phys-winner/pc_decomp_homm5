/* OpenGL ES 3.2 backend of the native renderers (Painkiller's pkr_gles.c,
 * wiki note 23, generalised for the Direct3D 9 surface Heroes V uses).
 *
 * Renderer state runs on the Direct3D caller. An optional submission
 * worker can overlap driver calls without reading guest state. The context
 * is made at Direct3DCreate9 on the current Android window and follows window
 * changes at present. Every target, the back buffer included, is a texture
 * stored top-down (h5r_internal.h): Direct3D rects, viewports and scissors
 * are GL's own coordinates there, and the present blit flips once into the
 * window with the aspect kept. Programs are the build-time library's GLSL ES
 * text with the variant constants as #define lines; a variant the library
 * lacks is translated on the device by the same translator. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "h5r_internal.h"
#include "h5r_spec.h"
#include "h5r_gl_black_guard.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <dlfcn.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <android/native_window.h>
#include <errno.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

void *void_android_window_current(uint32_t *serial, int wait);
void void_android_window_ack(uint32_t serial);
void *void_android_window_acquire(uint32_t *serial);

#ifndef GL_MAP_PERSISTENT_BIT_EXT
#define GL_MAP_PERSISTENT_BIT_EXT 0x0040
#define GL_MAP_COHERENT_BIT_EXT 0x0080
#endif
#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT 0x84FF
#endif
typedef void (GL_APIENTRYP h5r_buffer_storage_fn)(GLenum target, GLsizeiptr size, const void *data, GLbitfield flags);

#define LOGGL(...) void_log("[h5r-gl] " __VA_ARGS__)

typedef struct gl_tex {
    struct h5q_validation *validation;
    GLuint name, rb;              /* texture, or a renderbuffer for a depth surface */
    GLenum target, internal, format, type;
    int compressed, depth;
    uint32_t width, height, levels;
    GLsizei samples;              /* the swap chain's: drawn multisampled (renderbuffer / render-to-texture) */
    uint64_t counted;             /* bytes in h5r_mem */
    uint64_t sampled_frame;       /* G.frame + 1 when a draw last sampled it; 0 never */
} gl_tex;

/* GL_EXT_multisampled_render_to_texture */
typedef void (GL_APIENTRYP h5r_fb_tex_ms_fn)(GLenum, GLenum, GLenum, GLuint, GLint, GLsizei);
typedef void (GL_APIENTRYP h5r_rb_ms_fn)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);

extern long void_cpu_max_freq(int cpu);

static int gles_online_cpus(cpu_set_t *online)
{
    FILE *f = fopen("/sys/devices/system/cpu/online", "r");
    if (!f) return 0;
    CPU_ZERO(online);
    int first, last, sep = ',';
    while (sep == ',' && fscanf(f, "%d", &first) == 1) {
        last = first;
        sep = fgetc(f);
        if (sep == '-') {
            if (fscanf(f, "%d", &last) != 1) break;
            sep = fgetc(f);
        }
        if (first < 0 || last < first || last >= CPU_SETSIZE) break;
        for (int i = first; i <= last; ++i) CPU_SET(i, online);
        if (sep == '\n' || sep == EOF) {
            fclose(f);
            return 1;
        }
    }
    fclose(f);
    return 0;
}

static void gles_pin_submit(const cpu_set_t *creator)
{
    /* Drop the inherited pin. The kernel intersects this with online CPUs
     * and our Android cpuset, including any holes between CPU IDs. */
    cpu_set_t all, available, fast, other, inherited;
    memset(&all, 0xff, sizeof all);
    if (sched_setaffinity(0, sizeof all, &all) ||
        sched_getaffinity(0, sizeof available, &available)) {
        LOGGL("h5r-submit affinity discovery failed: %s", strerror(errno));
        return;
    }
    long freq[CPU_SETSIZE], minimum = 0, highest = 0, runner_up = 0, creator_floor = 0;
    /* Android may disallow the little cluster in this cpuset. Its clocks
     * still define the frequency floor for identifying the faster clusters. */
    cpu_set_t online;
    int known = gles_online_cpus(&online);
    for (int i = 0; i < CPU_SETSIZE; ++i) {
        if (!known) break;
        if (!CPU_ISSET(i, &online)) {
            if (CPU_ISSET(i, &available)) known = 0; /* hotplug during discovery */
            continue;
        }
        freq[i] = void_cpu_max_freq(i);
        if (freq[i] <= 0) known = 0;
        if (!minimum || freq[i] < minimum) minimum = freq[i];
        if (freq[i] >= highest) {
            runner_up = highest;
            highest = freq[i];
        } else if (freq[i] > runner_up) {
            runner_up = freq[i];
        }
        if (CPU_ISSET(i, &available) && CPU_ISSET(i, creator) &&
            (!creator_floor || freq[i] < creator_floor)) creator_floor = freq[i];
    }
    CPU_ZERO(&fast);
    CPU_ZERO(&other);
    CPU_ZERO(&inherited);
    for (int i = 0; i < CPU_SETSIZE; ++i) {
        if (!CPU_ISSET(i, &available)) continue;
        if (CPU_ISSET(i, creator)) CPU_SET(i, &inherited);
        else CPU_SET(i, &other);
    }
    int pinned = CPU_COUNT(&inherited) && CPU_COUNT(&other);
    if (!pinned) {
        other = available;
        creator_floor = 0;
    } else if (creator_floor == highest && runner_up < highest) {
        /* A lone prime (SD865) can overlap with the next non-little tier. */
        creator_floor = runner_up;
    }
    for (int i = 0; i < CPU_SETSIZE; ++i)
        if (CPU_ISSET(i, &other) && known && freq[i] > minimum && freq[i] >= creator_floor)
            CPU_SET(i, &fast);
    /* Share the game's cores when all suitable cores are already occupied
       (SD730G). With unknown clocks prefer independent cores. */
    const cpu_set_t *chosen = known && pinned ? &inherited : &other;
    if (CPU_COUNT(&fast)) chosen = &fast;
    int rc = sched_setaffinity(0, sizeof *chosen, chosen);
    int err = errno;
    char list[6 * CPU_SETSIZE] = "";
    size_t used = 0;
    for (int i = 0; i < CPU_SETSIZE; ++i)
        if (CPU_ISSET(i, chosen))
            used += snprintf(list + used, sizeof list - used, "%s%d", used ? "," : "", i);
    LOGGL("h5r-submit affinity CPUs %s: %s", list, rc ? strerror(err) : "applied");
}

/* Capacity of cpuN, or -1 when the kernel does not publish one. The frequency
 * ranking in gles_pin_submit cannot tell a Helio G90T A76 (1024) from an A55
 * (435): both clusters advertise nearly the same cpuinfo_max_freq. */
static long gles_cpu_capacity(int cpu)
{
    char path[64];
    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpu_capacity", cpu);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    long value = -1;
    if (fscanf(f, "%ld", &value) != 1) value = -1;
    fclose(f);
    return value;
}

/* One top-capacity CPU for the game thread and another for the worker.
 * h5q_start calls this on the game thread; the worker applies h5r_split_worker.
 * One top CPU, or a missing capacity file, keeps gles_pin_submit. */
static int h5r_split_on;
static cpu_set_t h5r_split_game, h5r_split_worker;
static int gles_split_candidate(int cpu, const cpu_set_t *creator, const cpu_set_t *available,
                                int known_online, const cpu_set_t *online)
{
    if (!CPU_ISSET(cpu, creator) || !CPU_ISSET(cpu, available)) return 0;
    if (known_online && !CPU_ISSET(cpu, online)) return 0;
    return 1;
}
static int gles_split_submit(const cpu_set_t *creator)
{
    cpu_set_t all, available, saved = *creator, online;
    memset(&all, 0xff, sizeof all);
    if (sched_getaffinity(0, sizeof saved, &saved) ||
        sched_setaffinity(0, sizeof all, &all) ||
        sched_getaffinity(0, sizeof available, &available)) {
        if (!sched_setaffinity(0, sizeof saved, &saved))
            void_guest_affinity_changed();
        return 0;
    }
    /* Restore before reading sysfs so a failure leaves the creator's mask. */
    if (sched_setaffinity(0, sizeof saved, &saved)) return 0;
    void_guest_affinity_changed();
    int known_online = gles_online_cpus(&online);
    long top = 0;
    int seen = 0;
    for (int i = 0; i < CPU_SETSIZE; ++i) {
        if (!gles_split_candidate(i, creator, &available, known_online, &online)) continue;
        long cap = gles_cpu_capacity(i);
        if (cap <= 0) return 0;
        seen = 1;
        if (cap > top) top = cap;
    }
    if (!seen) return 0;
    int top_cpu[8];
    int top_n = 0;
    for (int i = 0; i < CPU_SETSIZE && top_n < 8; ++i) {
        if (!gles_split_candidate(i, creator, &available, known_online, &online)) continue;
        if (gles_cpu_capacity(i) == top) top_cpu[top_n++] = i;
    }
    if (top_n < 2) return 0;
    int here = sched_getcpu();
    int game = top_cpu[0];
    for (int i = 0; i < top_n; ++i)
        if (top_cpu[i] == here) { game = here; break; }
    int worker = top_cpu[0] == game ? top_cpu[1] : top_cpu[0];
    CPU_ZERO(&h5r_split_game);
    CPU_ZERO(&h5r_split_worker);
    CPU_SET(game, &h5r_split_game);
    CPU_SET(worker, &h5r_split_worker);
    if (sched_setaffinity(0, sizeof h5r_split_game, &h5r_split_game)) {
        LOGGL("h5r-submit split game=%d worker=%d not applied: %s", game, worker, strerror(errno));
        return 0;
    }
    void_guest_affinity_changed();
    h5r_split_on = 1;
    LOGGL("h5r-submit split game=%d worker=%d", game, worker);
    return 1;
}

/* Raw GL callback: one queue reply for all 16 reads, on the context owner.
 * Restore read/pack state, including a possible PBO and padded row settings. */
typedef struct gl_black_read {
    int x, y, w, h;
    int *black;
} gl_black_read;

static void gl_black_read_run(void *data)
{
    gl_black_read *p = data;
    GLint fb, pbo, pack[4], read_buffer;
    static const GLenum names[] = { GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS, GL_PACK_SKIP_PIXELS };
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &fb);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pbo);
    for (int i = 0; i < 4; ++i) glGetIntegerv(names[i], &pack[i]);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glGetIntegerv(GL_READ_BUFFER, &read_buffer);
    glReadBuffer(GL_BACK);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    for (int i = 0; i < 4; ++i) glPixelStorei(names[i], i ? 0 : 1);
    uint8_t pixels[16][4];
    memset(pixels, 255, sizeof pixels); /* Failed reads cannot look black. */
    for (int row = 0; row < 4; ++row) for (int col = 0; col < 4; ++col) {
        int x = p->x + (int)((int64_t)(p->w - 1) * (3 + 8 * col) / 30);
        int y = p->y + (int)((int64_t)(p->h - 1) * (3 + 8 * row) / 30);
        glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels[row * 4 + col]);
    }
    *p->black = glGetError() == GL_NO_ERROR && h5r_gl_pixels_black(pixels);
    for (int i = 0; i < 4; ++i) glPixelStorei(names[i], pack[i]);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pbo);
    glReadBuffer((GLenum)read_buffer);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)fb);
}

#include "h5r_dxt_parallel.h"
/* Apply only to the generated queue's private immutable DXT payload. Ordinary
 * guest-facing converters retain their existing threading/ownership contract. */
#define d3d_format_convert(f,s,w,h,p,o,z,r) h5r_dxt_convert(f,s,w,h,p,o,z,r,&h5q_creator_mask)
#include "h5r_gles_timing.h" /* Raw driver callbacks, before the GL queue macros. */
#include "h5r_gles_submit.h"
#undef d3d_format_convert
/* Include after the proxies: renderer code runs on the producer; every GL
 * operation, including binary upload/download, must reach the context owner. */
#include "h5r_gl_program_cache.h"

int h5r_gles_submit_counters(uint64_t *replies, uint64_t *reply_ns, uint64_t *present_ns, uint64_t *busy_ns)
{
    if (!h5q_active) return 0;
    *replies = h5q_stat_replies;
    *reply_ns = h5q_stat_reply_ns;
    *present_ns = h5q_stat_present_ns;
    *busy_ns = atomic_load_explicit(&h5q_stat_busy_ns, memory_order_relaxed);
    return 1;
}

enum { GL_BUF_VERSIONS = 8 };
typedef struct gl_buf_version { GLuint name; uint8_t *map; uint64_t used; } gl_buf_version;
typedef struct gl_buf {
    h5q_validation *validation;
    GLuint name;                  /* the current version's buffer */
    uint32_t size;
    int persistent, cur, count, dynamic, index;
    gl_buf_version v[GL_BUF_VERSIONS];
    struct gl_buf *next_copies;   /* G.copies: buffers with more than one version (buffers_trim) */
    int listed;
    /* Dynamic index buffer on Adreno: one mirror of `size` in G.ib per DISCARD, so draws
       read that mirror instead of copying the guest shadow into the stream ring per draw. */
    int ib_live;
    uint32_t ib_at, ib_lo, ib_hi;
    uint64_t ib_epoch;
} gl_buf;

typedef struct gl_stage {
    int pixel;
    const h5r_lib_shader *lib;    /* game shader; NULL: the fixed-function shader with `ff` */
    uint64_t variant;
    uint8_t ff[96];
    GLuint name;
    char *source;               /* final GLSL; compilation deferred until disk miss */
    int compile_failed;
    uint32_t uid;
    struct gl_stage *next;
} gl_stage;

typedef struct gl_program {
    uint32_t vs_uid, ps_uid;
    GLuint name;
    struct gl_program *next;
} gl_program;

typedef struct gl_query {
    GLuint name; GLsync fence; uint32_t type; int active, ended;
    h5q_event *event;
} gl_query;

enum { RING_CHUNKS = 16, RING_CHUNK = 1u << 20 };

typedef struct gl_ring {
    GLuint name;
    GLenum target;
    uint32_t size, used, align, chunk_size, chunk, chunks;
    uint8_t *ptr;
    GLsync fence[RING_CHUNKS];
    uint64_t fence_frame[RING_CHUNKS]; /* last draw frame when the worker leaves a chunk */
} gl_ring;

typedef struct gl_raster {
    int depth_test, depth_write, stencil_test, blend, scissor_test, bias_enabled;
    uint32_t depth_func, color_mask, cull, stencil_write, blend_color;
    uint32_t stencil_func[4], stencil_op[2][3], blend_func[4], blend_op[2];
    uint32_t viewport[4], scissor[4];
    float depth_range[2], bias[2];
} gl_raster;

typedef struct gl_state {
    EGLDisplay display;
    EGLContext context;
    EGLSurface surface, pbuffer;
    EGLConfig config;
    ANativeWindow *window;
    uint32_t window_serial;
    uint64_t display_frame;
    int display_w, display_h, display_ok;
    int gles_minor;
    int simulate_black;
    int stream_fast;             /* ToE Mali-G51 r18; userdata/gles-stream-legacy disables */
    h5r_gl_black_guard black_guard;
    int has_aniso, has_astc, has_s3tc;
    float max_aniso;
    h5r_buffer_storage_fn buffer_storage;
    int swap_applied;
    uint64_t vsync_window_start;
    uint32_t vsync_window_frames, vsync_window_serial;
    float vsync_fps;
    int vsync_unreliable;
    pid_t thread;
    /* caches */
    gl_stage *stages[256];
    gl_program *programs[256];
    uint32_t next_uid;
    struct gl_sampler { uint64_t key; GLuint name; } *samplers;   /* grows: every key the game uses */
    int sampler_count, sampler_cap;
    gl_buf *copies;               /* buffers holding more than one version */
    struct { GLuint color; GLenum ctarget; uint32_t face, level; GLuint depth_rb; GLsizei samples; GLuint fbo;
        h5q_validation *validation;
    } fbos[64];
    h5r_fb_tex_ms_fn fb_tex_ms;   /* the swap chain's multisampling (GL_EXT_multisampled_render_to_texture) */
    h5r_rb_ms_fn rb_ms;
    int fbo_count;
    gl_ring uniforms, stream, ib;
    uint64_t ib_epoch[RING_CHUNKS];
    uint8_t last_block[4][4096];
    uint32_t last_block_size[4];
    /* frame fences: serial `frame` is being recorded; `completed` is the newest finished */
    uint64_t frame, completed;
    int occlusion_needs_flush;
    GLsync frame_fence[8];
    uint64_t frame_fence_serial[8];
    /* current GL state */
    GLuint cur_program, cur_fbo, cur_ebo;
    uint32_t enabled_attribs;
    struct { GLuint buf; GLint size; GLenum type; GLboolean norm; GLsizei stride; uintptr_t offset; } attr[16];
    GLuint tex_unit[32]; GLenum tex_target[32]; GLuint sampler_unit[32];
    GLuint active_unit;           /* glActiveTexture's unit (texture uploads act on it) */
    GLuint vao;
    gl_raster raster;
    int raster_valid;
    GLuint dummy[3];
    uint32_t target_w, target_h;
    GLuint read_fbo;
    /* present: the gamma ramp's program and table, the combat route's program */
    GLuint gamma_program, gamma_lut, gamma_sampler;
    GLint gamma_image_loc, gamma_lut_loc;
    uint32_t gamma_serial;
    int gamma_failed;
    GLuint route_program;
    int route_failed;
    /* the scene filters of the interface over a smaller scene: bicubic, EASU, RCAS */
    GLuint filter_program[3], filter_sampler;
    GLint filter_loc[3][3];       /* image, target, sharp */
    int filter_failed[3];
} gl_state;

static gl_state G;
/* As d3d9_gl.c: interval 1 is the only pacer at the display rate; a second
 * timer can miss vblanks after a slow frame. Ignore a driver that overruns it. */
int h5r_gles_vsync_paced(const h5r_device *d, float fps, uint64_t now)
{
    if (fps != G.vsync_fps || G.window_serial != G.vsync_window_serial) {
        G.vsync_window_start = 0;
        G.vsync_fps = fps;
        G.vsync_window_serial = G.window_serial;
    }
    if (!h5q_active || !G.window || G.surface == EGL_NO_SURFACE || G.swap_applied != 1 ||
        d->pp[13] == 0x80000000u || G.vsync_unreliable || !void_port_vsync_paced()) {
        G.vsync_window_start = 0;
        return 0;
    }
    if (!G.vsync_window_start || now < G.vsync_window_start || now - G.vsync_window_start > 3000000000ull) {
        G.vsync_window_start = now;
        G.vsync_window_frames = 0;
    } else if (++G.vsync_window_frames >= 120 && now - G.vsync_window_start >= 1000000000ull) {
        double rate = G.vsync_window_frames * 1e9 / (double)(now - G.vsync_window_start);
        if (rate > fps * 1.15) {
            G.vsync_unreliable = 1;
            LOGGL("%.1f fps under vsync at %.1f Hz: the frame timer paces from now on", rate, (double)fps);
            return 0;
        }
        G.vsync_window_start = now;
        G.vsync_window_frames = 0;
    }
    return 1;
}
int h5r_gles_compact_pool;
int h5r_gles_adreno;
/* Set with the data-dir file direct-ib (measured apart from the flush skip). Adreno only. */
int h5r_gles_direct_ib;

extern int void_android_display_size(int *w, int *h) __attribute__((weak));

/* A native-window query can cross Binder. UI quads may retry promotion hundreds
 * of times when the scene already fills the display. Refresh once per frame;
 * the next frame also observes a resized or replaced Android surface. */
int h5r_gles_display_size(int *w, int *h)
{
    if (G.display_frame != G.frame) {
        G.display_frame = G.frame;
        G.display_w = G.display_h = 0;
        G.display_ok = void_android_display_size && void_android_display_size(&G.display_w, &G.display_h);
    }
    *w = G.display_w; *h = G.display_h;
    return G.display_ok;
}

/* Enable with H5R_GLES_AUDIT=1 or the gles-audit file in userdata. A separate
 * gles-audit-trace file enables monotonic call spans for short syscall captures. */
#define GL_AUDIT_OPS(X) \
    X(gen_textures) X(delete_textures) X(gen_buffers) X(delete_buffers) \
    X(gen_framebuffers) X(delete_framebuffers) X(gen_renderbuffers) X(delete_renderbuffers) X(texture) X(renderbuffer) X(buffer) X(buffer_storage) X(framebuffer) X(attachment) X(invalidate) \
    X(read) X(wait) X(fence) X(draw) X(blit) X(clear) X(swap) X(upload) X(map) X(unmap) \
    X(stream_vertex) X(query_begin) X(query_end) X(query_read) X(bind_buffer) X(attrib) X(program) \
    X(mipmap) X(flush) X(finish) X(texture_upload) X(texture_orphan)
#define GL_AUDIT_ENUM(name) GL_AUDIT_##name,
enum gl_audit_op { GL_AUDIT_OPS(GL_AUDIT_ENUM) GL_AUDIT_COUNT };
#undef GL_AUDIT_ENUM

typedef struct gl_audit_span {
    uint64_t start_ns, end_ns, amount;
    const char *name;
    unsigned line;
} gl_audit_span;

static struct {
    FILE *frames, *calls;
    char trace_flag[1024];
    uint64_t frame, start_ns, counts[GL_AUDIT_COUNT], amounts[GL_AUDIT_COUNT];
    gl_audit_span spans[4096];
    unsigned used, dropped;
} gl_audit;

static uint64_t gl_audit_now(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000000u + (uint64_t)now.tv_nsec;
}

static void gl_audit_open(void)
{
    char path[1024];
    const char *dir = void_data_dir();
    int len = snprintf(path, sizeof path, "%s/gles-audit", dir);
    if (len < 0 || (size_t)len >= sizeof path) return;
    const char *env = getenv("H5R_GLES_AUDIT");
    if (!(env && !strcmp(env, "1")) && access(path, F_OK)) return;
    snprintf(path, sizeof path, "%s/gles-audit-frames.tsv", dir);
    gl_audit.frames = fopen(path, "w");
    if (!gl_audit.frames) return;
    len = snprintf(gl_audit.trace_flag, sizeof gl_audit.trace_flag, "%s/gles-audit-trace", dir);
    if (len < 0 || (size_t)len >= sizeof gl_audit.trace_flag) gl_audit.trace_flag[0] = 0;
    gl_audit.start_ns = gl_audit_now();
    fputs("frame\tstart_ns\tend_ns\tswapped\tdropped", gl_audit.frames);
#define GL_AUDIT_COLUMN(name) fputs("\t" #name "\t" #name "_amount", gl_audit.frames);
    GL_AUDIT_OPS(GL_AUDIT_COLUMN)
#undef GL_AUDIT_COLUMN
    fputc('\n', gl_audit.frames);
}

static void gl_audit_close(void)
{
    if (gl_audit.calls) fclose(gl_audit.calls);
    if (gl_audit.frames) fclose(gl_audit.frames);
    memset(&gl_audit, 0, sizeof gl_audit);
}

static gl_audit_span *gl_audit_begin(enum gl_audit_op op, const char *name, unsigned line, uint64_t amount)
{
    ++gl_audit.counts[op];
    gl_audit.amounts[op] += amount;
    if (!gl_audit.calls) return NULL;
    if (gl_audit.used == sizeof gl_audit.spans / sizeof gl_audit.spans[0]) {
        ++gl_audit.dropped;
        return NULL;
    }
    gl_audit_span *span = &gl_audit.spans[gl_audit.used++];
    *span = (gl_audit_span){ .start_ns = gl_audit_now(), .amount = amount, .name = name, .line = line };
    return span;
}

#define AUDIT_GL(op, name, amount, call) do { \
    gl_audit_span *span = gl_audit.frames ? gl_audit_begin(GL_AUDIT_##op, name, __LINE__, amount) : NULL; \
    call; \
    if (span) span->end_ns = gl_audit_now(); \
} while (0)
#define AUDIT_GL_RESULT(type, op, name, amount, call) ({ \
    gl_audit_span *span = gl_audit.frames ? gl_audit_begin(GL_AUDIT_##op, name, __LINE__, amount) : NULL; \
    type result = (call); \
    if (span) span->end_ns = gl_audit_now(); \
    result; \
})

static void gl_audit_frame(int swapped)
{
    if (!gl_audit.frames) return;
    uint64_t end = gl_audit_now();
    fprintf(gl_audit.frames, "%llu\t%llu\t%llu\t%d\t%u", (unsigned long long)++gl_audit.frame,
            (unsigned long long)gl_audit.start_ns, (unsigned long long)end, swapped, gl_audit.dropped);
    for (unsigned i = 0; i < GL_AUDIT_COUNT; ++i)
        fprintf(gl_audit.frames, "\t%llu\t%llu", (unsigned long long)gl_audit.counts[i],
                (unsigned long long)gl_audit.amounts[i]);
    fputc('\n', gl_audit.frames);
    fflush(gl_audit.frames);
    if (gl_audit.calls) {
        for (unsigned i = 0; i < gl_audit.used; ++i) {
            const gl_audit_span *span = &gl_audit.spans[i];
            fprintf(gl_audit.calls, "%llu\t%llu\t%llu\t%s\t%u\t%llu\n", (unsigned long long)gl_audit.frame,
                    (unsigned long long)span->start_ns, (unsigned long long)span->end_ns,
                    span->name, span->line, (unsigned long long)span->amount);
        }
        fflush(gl_audit.calls);
    }
    if (gl_audit.trace_flag[0] && !access(gl_audit.trace_flag, F_OK)) {
        if (!gl_audit.calls) {
            char path[1024];
            int len = snprintf(path, sizeof path, "%s/gles-audit-calls.tsv", void_data_dir());
            if (len >= 0 && (size_t)len < sizeof path) gl_audit.calls = fopen(path, "a");
        }
    } else if (gl_audit.calls) {
        fclose(gl_audit.calls);
        gl_audit.calls = NULL;
    }
    memset(gl_audit.counts, 0, sizeof gl_audit.counts);
    memset(gl_audit.amounts, 0, sizeof gl_audit.amounts);
    gl_audit.used = gl_audit.dropped = 0;
    gl_audit.start_ns = gl_audit_now();
}


static void gl_check(const char *where)
{
    if (h5q_active) { h5q_check_error(where); return; }
    GLenum e = glGetError();
    if (e) {
        static int n;
        if (n++ < 40) LOGGL("GL error %04X at %s", e, where);
    }
}

/* ------------------------------------------------------------- EGL */
static int make_surface(void)
{
    uint32_t serial = 0;
    if (G.surface != EGL_NO_SURFACE) {
        eglMakeCurrent(G.display, G.pbuffer, G.pbuffer, G.context);
        eglDestroySurface(G.display, G.surface);
        G.surface = EGL_NO_SURFACE;
    }
    if (G.window) { ANativeWindow_release(G.window); G.window = NULL; }
    ANativeWindow *window = (ANativeWindow *)void_android_window_acquire(&serial);
    G.window_serial = serial;
    if (window) {
        G.window = window;
        G.surface = eglCreateWindowSurface(G.display, G.config, (EGLNativeWindowType)window, NULL);
        if (G.surface == EGL_NO_SURFACE || !eglMakeCurrent(G.display, G.surface, G.surface, G.context)) {
            EGLint error = eglGetError();
            LOGGL("window surface failed %04X", error);
            if (G.surface != EGL_NO_SURFACE) eglDestroySurface(G.display, G.surface);
            G.surface = EGL_NO_SURFACE;
            eglMakeCurrent(G.display, G.pbuffer, G.pbuffer, G.context);
            /* The launcher's renderer failure policy (h5r_journal.c): a lost context ends the start; a window
               the driver refuses before the first frame means OpenGL ES did not start (a window that went
               away meanwhile, EGL_BAD_NATIVE_WINDOW, is no failure: the next one tries again). */
            if (error == EGL_CONTEXT_LOST) h5r_renderer_failed(1, "eglMakeCurrent: EGL_CONTEXT_LOST");
            if (!h5r_renderer_has_presented() && error != EGL_BAD_NATIVE_WINDOW) {
                char reason[96];
                snprintf(reason, sizeof reason, "eglCreateWindowSurface: EGL error %04X", (unsigned)error);
                h5r_renderer_failed(0, reason);
            }
        } else LOGGL("presenting into window %ux%u (serial %u)", ANativeWindow_getWidth(window), ANativeWindow_getHeight(window), serial);
        G.swap_applied = -1;
    } else eglMakeCurrent(G.display, G.pbuffer, G.pbuffer, G.context);
    void_android_window_ack(serial);
    G.cur_fbo = (GLuint)-1;
    h5r_pace_reset();
    return G.surface != EGL_NO_SURFACE;
}

static void follow_window(void)
{
    uint32_t serial = 0;
    void *current = void_android_window_current(&serial, 0);
    if (serial != G.window_serial || (current != NULL) != (G.window != NULL)) make_surface();
}

/* GL needs its context on this thread; the guest calls Direct3D from its main thread. */
static void own_thread(void)
{
    pid_t self = gettid();
    if (self == G.thread) return;
    static int logged;
    if (logged++ < 5) LOGGL("Direct3D called from thread %d (the context is on %d): context moved", (int)self, (int)G.thread);
    if (eglMakeCurrent(G.display, G.surface != EGL_NO_SURFACE ? G.surface : G.pbuffer,
            G.surface != EGL_NO_SURFACE ? G.surface : G.pbuffer, G.context)) G.thread = self;
}

static int has_ext(const char *name)
{
    GLint count = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    for (GLint i = 0; i < count; ++i) {
        const char *e = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i);
        if (e && !strcmp(e, name)) return 1;
    }
    return 0;
}

static int ring_create(gl_ring *r, GLenum target, uint32_t chunk_size, uint32_t chunks, uint32_t align)
{
    memset(r, 0, sizeof *r);
    if (!chunk_size || !chunks || chunks > RING_CHUNKS) return 0;
    r->target = target;
    r->chunk_size = chunk_size;
    r->chunks = chunks;
    r->size = chunks * chunk_size;
    r->align = align;
    AUDIT_GL(gen_buffers, "glGenBuffers", 1, glGenBuffers(1, &r->name));
    AUDIT_GL(bind_buffer, "glBindBuffer", 0, glBindBuffer(GL_COPY_WRITE_BUFFER, r->name));
    if (G.buffer_storage) {
        const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT_EXT | GL_MAP_COHERENT_BIT_EXT;
        AUDIT_GL(buffer_storage, "glBufferStorageEXT", r->size, h5q_buffer_storage(G.buffer_storage, GL_COPY_WRITE_BUFFER, r->size, NULL, flags));
        r->ptr = (uint8_t *)AUDIT_GL_RESULT(void *, map, "glMapBufferRange", r->size, glMapBufferRange(GL_COPY_WRITE_BUFFER, 0, r->size, flags));
        if (!r->ptr) {
            AUDIT_GL(delete_buffers, "glDeleteBuffers", 1, glDeleteBuffers(1, &r->name));
            AUDIT_GL(gen_buffers, "glGenBuffers", 1, glGenBuffers(1, &r->name));
            AUDIT_GL(bind_buffer, "glBindBuffer", 0, glBindBuffer(GL_COPY_WRITE_BUFFER, r->name));
        }
    }
    if (!r->ptr) AUDIT_GL(buffer, "glBufferData", r->size, glBufferData(GL_COPY_WRITE_BUFFER, r->size, NULL, GL_DYNAMIC_DRAW));
    return 1;
}

/* gl_draw can leave a chunk and still read it: stream vertices then indices, or
 * uniform binding 0 then binding 1, and a port block per part (h5r_xt_draw sets
 * parts to at most XT_LAYERS, 32). UP copies are at most H5R_STREAM_CHUNK (2 MiB)
 * against 4 MiB stream chunks, so one draw crosses at most
 * two stream chunks. Uniform packs are at most 256*16+64*16 bytes twice, one
 * fixed-function block and 32 port blocks of 112 bytes; after one 1 MiB uniform
 * chunk switch the rest fits. Holds are one slot per chunk of both rings. A
 * second leave of a chunk this draw still uses fails the put. Fences are queued
 * only after the last draw of gl_draw. Draws that do not switch chunks add none. */
static int hold_ring_fences;
struct held_leave { gl_ring *ring; uint32_t chunk; };
enum { HELD_LEAVES = RING_CHUNKS + 8 };
static struct held_leave held_leave[HELD_LEAVES];
static uint32_t held_leave_n;

/* 1: recorded. 0: caller fences now. -1: this draw already uses chunk or next. */
static int ring_leave_held(gl_ring *r, uint32_t chunk, uint32_t next)
{
    if (!hold_ring_fences || (r != &G.stream && r != &G.uniforms)) return 0;
    for (uint32_t i = 0; i < held_leave_n; ++i)
        if (held_leave[i].ring == r && (held_leave[i].chunk == chunk || held_leave[i].chunk == next)) return -1;
    if (held_leave_n >= HELD_LEAVES) return -1;
    held_leave[held_leave_n].ring = r;
    held_leave[held_leave_n].chunk = chunk;
    ++held_leave_n;
    return 1;
}

static void held_fence_flush(void)
{
    hold_ring_fences = 0;
    for (uint32_t i = 0; i < held_leave_n; ++i) {
        gl_ring *r = held_leave[i].ring;
        uint32_t chunk = held_leave[i].chunk;
        if (!r || chunk >= r->chunks) continue;
        if (h5q_active) { r->fence_frame[chunk] = G.frame; continue; }
        if (r->fence[chunk]) glDeleteSync(r->fence[chunk]);
        r->fence[chunk] = AUDIT_GL_RESULT(GLsync, fence, "glFenceSync", 0, glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0));
    }
    held_leave_n = 0;
}

static void ring_worker_reuse(gl_ring *r, uint32_t next)
{
    uint64_t serial = r->fence_frame[next];
    uint64_t completed = atomic_load_explicit(&h5q_completed, memory_order_acquire);
    /* A completed frame covers every draw that used this left chunk. If its
     * frame is still pending (including the current unclosed frame), finish the
     * FIFO before the CPU overwrites mapped bytes. Do not advance the global
     * watermark: later draws can still be recorded with the same G.frame. */
    if (serial > completed)
        AUDIT_GL(finish, "glFinish (ring reuse)", 0, glFinish());
    r->fence_frame[next] = 0;
}

/* Leaving a chunk records what was drawn from it; entering waits for completion.
 * Returns 0 when the chunk cannot be left safely (the caller skips the upload). */
static int ring_next_chunk(gl_ring *r)
{
    uint32_t chunk = r->chunk, next = (chunk + 1) % r->chunks;
    int deferred = ring_leave_held(r, chunk, next);
    if (deferred < 0) return 0;
    if (!deferred) {
        if (h5q_active) r->fence_frame[chunk] = G.frame;
        else
        {
            if (r->fence[chunk]) glDeleteSync(r->fence[chunk]);
            r->fence[chunk] = AUDIT_GL_RESULT(GLsync, fence, "glFenceSync", 0, glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0));
        }
    }
    if (h5q_active) ring_worker_reuse(r, next);
    else
    if (r->fence[next]) {
        GLenum res = AUDIT_GL_RESULT(GLenum, wait, "glClientWaitSync", 0, glClientWaitSync(r->fence[next], GL_SYNC_FLUSH_COMMANDS_BIT, 0));
        if (res == GL_TIMEOUT_EXPIRED) {
            void_blocking_begin();
            do res = AUDIT_GL_RESULT(GLenum, wait, "glClientWaitSync", 100000000ull, glClientWaitSync(r->fence[next], GL_SYNC_FLUSH_COMMANDS_BIT, 100000000ull));
            while (res == GL_TIMEOUT_EXPIRED);
            void_blocking_end();
        }
        glDeleteSync(r->fence[next]);
        r->fence[next] = 0;
    }
    r->chunk = next;
    r->used = next * r->chunk_size;
    if (r == &G.ib) ++G.ib_epoch[next];
    if (r == &G.uniforms) memset(G.last_block_size, 0, sizeof G.last_block_size);
    return 1;
}

/* `size` bytes into the ring; returns the offset (UINT32_MAX when larger than a chunk). */
static uint32_t ring_put_ordered(gl_ring *r, const void *data, uint32_t size, const uint32_t *order, uint32_t stride)
{
    uint32_t aligned = (size + r->align - 1) / r->align * r->align;
    if (aligned > r->chunk_size) return UINT32_MAX;
    uint32_t at = (r->used + r->align - 1) / r->align * r->align;
    if (at + aligned > (r->chunk + 1) * r->chunk_size) {
        ring_next_chunk(r);
        at = r->used;
        /* A held chunk can refuse advancement. Validate capacity again before
           writing, retaining the ring's failure/skip behavior. */
        if (at + aligned > (r->chunk + 1) * r->chunk_size) return UINT32_MAX;
    }
    uint8_t *dst = r->ptr ? r->ptr + at : NULL;
    if (!r->ptr) {
        AUDIT_GL(bind_buffer, "glBindBuffer", 0, glBindBuffer(GL_COPY_WRITE_BUFFER, r->name));
        /* No GL_MAP_INVALIDATE_RANGE_BIT: with it Qualcomm's driver garbles bytes outside the range that queued draws still read (The Sims 2, Adreno 650/735, 2026-11-22; wiki note 23). */
        dst = (uint8_t *)AUDIT_GL_RESULT(void *, map, "glMapBufferRange", (GLsizeiptr)size, glMapBufferRange(GL_COPY_WRITE_BUFFER, (GLintptr)at, (GLsizeiptr)size,
            GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT));
        if (!dst) return UINT32_MAX;
    }
    /* Sparse vertices go straight to mapped storage, avoiding a second full
     * copy from the shared draw layer's scratch array (as the old GL layer). */
    if (order) {
        for (uint32_t i = 0; i < size / stride; ++i)
            memcpy(dst + (size_t)i * stride, (const uint8_t *)data + (size_t)order[i] * stride, stride);
    } else memcpy(dst, data, size);
    if (!r->ptr) AUDIT_GL_RESULT(GLboolean, unmap, "glUnmapBuffer", 0, glUnmapBuffer(GL_COPY_WRITE_BUFFER));
    r->used = at + aligned;
    return at;
}

static uint32_t ring_put(gl_ring *r, const void *data, uint32_t size)
{
    return ring_put_ordered(r, data, size, NULL, 0);
}

static int gles_submit_enabled(int automatic, int override)
{
    return override >= 0 ? override != 0 : automatic != 0;
}

/* W65: at the sustained 1900.8 MHz game policy on Adreno 735, inline
 * submission improves both adventure and battle throughput. Keep the existing
 * automatic worker policy on other GPUs; explicit options/markers still win. */
static int gles_inline_default(const char *renderer)
{
    return renderer && !strcmp(renderer, "Adreno (TM) 735");
}

static int gles_worker_default(const char *renderer)
{
#ifndef HOMM5_LEGACY_UI
    /* ToE has pooled resource creation and worker-owned frame completion. */
    return !gles_inline_default(renderer);
#else
    return renderer && strstr(renderer, "Adreno") && !gles_inline_default(renderer);
#endif
}

static int gl_init(h5r_device *d)
{
    /* Precedence, lowest to highest:
       default (ToE: worker except Adreno 735; legacy: worker on other Adreno GPUs),
       launcher option PORT_OPTION_GLES_SUBMIT_THREAD ("auto" default, "1"/"true" on, "0"/"false" off),
       environment HOMM5_GLES_SUBMIT=0/1 (developer),
       userdata/threaded-submit,
       userdata/inline-submit (developer markers win; inline-submit wins over threaded-submit). */
    int submit_override = -1;
    const char *submit_source = "default";
    const char *submit_option = getenv("PORT_OPTION_GLES_SUBMIT_THREAD");
    if (submit_option && (!strcmp(submit_option, "1") || !strcmp(submit_option, "true"))) {
        submit_override = 1;
        submit_source = "launcher option=1";
    } else if (submit_option && (!strcmp(submit_option, "0") || !strcmp(submit_option, "false"))) {
        submit_override = 0;
        submit_source = "launcher option=0";
    }
    const char *submit_env = getenv("HOMM5_GLES_SUBMIT");
    if (submit_env && !strcmp(submit_env, "0")) { submit_override = 0; submit_source = "env=0"; }
    else if (submit_env && !strcmp(submit_env, "1")) { submit_override = 1; submit_source = "env=1"; }
    char submit_path[1024];
    const char *submit_dir = void_data_dir();
    int submit_len = submit_dir ? snprintf(submit_path, sizeof submit_path, "%s/threaded-submit", submit_dir) : -1;
    if (submit_len > 0 && (size_t)submit_len < sizeof submit_path && access(submit_path, F_OK) == 0) {
        submit_override = 1;
        submit_source = "marker";
    }
    submit_len = submit_dir ? snprintf(submit_path, sizeof submit_path, "%s/inline-submit", submit_dir) : -1;
    if (submit_len > 0 && (size_t)submit_len < sizeof submit_path && access(submit_path, F_OK) == 0) {
        submit_override = 0;
        submit_source = "marker";
    }
    if (submit_override != 0) h5q_start();
    (void)d;
    memset(&G, 0, sizeof G);
    G.display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLBoolean initialized = G.display != EGL_NO_DISPLAY && eglInitialize(G.display, NULL, NULL);
    if (!initialized) {
        LOGGL("eglInitialize failed");
        h5r_start_error("eglInitialize: EGL error %04X", (unsigned)eglGetError());
        return 0;
    }
    const EGLint attrs[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR, EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_PBUFFER_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 0, EGL_DEPTH_SIZE, 0, EGL_STENCIL_SIZE, 0, EGL_NONE };
    EGLint n = 0;
    if (!eglChooseConfig(G.display, attrs, &G.config, 1, &n) || n < 1) {
        LOGGL("no EGL config");
        h5r_start_error("eglChooseConfig: no OpenGL ES 3 RGB888 window configuration");
        return 0;
    }
    if (submit_dir) {
        char simulate_path[1024];
        int len = snprintf(simulate_path, sizeof simulate_path, "%s/gles-simulate-black", submit_dir);
        G.simulate_black = len > 0 && (size_t)len < sizeof simulate_path && access(simulate_path, F_OK) == 0;
    }
    for (int minor = 2; minor >= 1 && !G.context; --minor) {
        const EGLint ctx[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, minor, EGL_NONE };
        G.context = eglCreateContext(G.display, G.config, EGL_NO_CONTEXT, ctx);
        if (G.context) G.gles_minor = minor;
    }
    if (!G.context) {
        EGLint error = eglGetError();
        LOGGL("OpenGL ES 3.1 context failed %04X", error);
        h5r_start_error("eglCreateContext: no OpenGL ES 3.1 or 3.2 context (EGL error %04X)", (unsigned)error);
        return 0;
    }
    const EGLint pb[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
    G.pbuffer = eglCreatePbufferSurface(G.display, G.config, pb);
    G.surface = EGL_NO_SURFACE;
    eglMakeCurrent(G.display, G.pbuffer, G.pbuffer, G.context);
    G.thread = gettid();
    uint32_t serial = 0;
    void_android_window_current(&serial, 1);       /* waits for the first window */
    make_surface();
    const char *vendor = (const char *)glGetString(GL_VENDOR);
    const char *renderer = (const char *)glGetString(GL_RENDERER);
    const char *version = (const char *)glGetString(GL_VERSION);
    LOGGL("%s / %s / %s", vendor, renderer, version);
    h5pc_init();
#ifndef HOMM5_LEGACY_UI
    /* Driver experiment remains ToE-only. */
    /* Opt-in only: 3x interleaved repeats on Mali-G51 r18 (relay gen36 o2) measured the
       legacy path 1.5-7.5% faster, so the compact path needs userdata/gles-stream-fast. */
    G.stream_fast = 0;
    if (vendor && renderer && version && !strcmp(vendor, "ARM") &&
        strstr(renderer, "Mali-G51") && strstr(version, "v1.r18p0")) {
        char path[1024];
        const char *dir = void_data_dir();
        int len = dir ? snprintf(path, sizeof path, "%s/gles-stream-fast", dir) : -1;
        if (len > 0 && (size_t)len < sizeof path && access(path, F_OK) == 0) G.stream_fast = 1;
    }
#endif
    LOGGL("stream path: %s", G.stream_fast ? "Mali compact pool + tight range draws + fenced uploads" : "legacy");
    /* This driver allocates large draw-time mappings for sparse indices into the guest geometry pool. */
    h5r_gles_compact_pool = vendor && renderer && version && !strcmp(vendor, "ARM") &&
        strstr(renderer, "Mali-G76") && strstr(version, "v1.r26p0");
    if (G.stream_fast) h5r_gles_compact_pool = 1;
#ifdef HOMM5_LEGACY_UI
    /* The r18 Mali-G51 driver also expands sparse pool draws at draw time.
     * Vanilla uses roughly 338 such draws/frame; copy only referenced vertices
     * as the old GLES layer did, rather than letting the driver map the span.
     * Keep the existing ToE driver policy unchanged. */
    if (vendor && renderer && version && !strcmp(vendor, "ARM") &&
        strstr(renderer, "Mali-G51") && strstr(version, "v1.r18p0"))
        h5r_gles_compact_pool = 1;
#endif
    if (h5r_gles_compact_pool) LOGGL("compacting sparse draws from the geometry pool");
    /* Auto needs a context to identify the GPU before handing it back inline. */
    h5r_gles_adreno = renderer && strstr(renderer, "Adreno") != NULL;
    /* The isolated flush-skip trial was slower; keep the GPU kick, on the worker. */
    if (h5q_active && !gles_submit_enabled(gles_worker_default(renderer), submit_override)) {
        /* Context creation was on the worker. Resume the selected inline path. */
        eglMakeCurrent(G.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        h5q_stop();
        eglMakeCurrent(G.display, G.surface != EGL_NO_SURFACE ? G.surface : G.pbuffer,
            G.surface != EGL_NO_SURFACE ? G.surface : G.pbuffer, G.context);
    }
    LOGGL("driver-submit worker %s (auto %s (gpu=%s), source %s)", h5q_active ? "on" : "off",
        gles_inline_default(renderer) ? "inline Adreno 735" :
#ifndef HOMM5_LEGACY_UI
        "ToE worker (async resources/completion)",
#else
        "Adreno-only",
#endif
        renderer ? renderer : "unknown",
        submit_source);
    /* Upload coalescing is ToE inline Mali only. Preserve the existing
     * worker FIFO/lifetimes and every other GPU's upload policy. */
    h5r_upload_coalescing = 0;
#ifndef HOMM5_LEGACY_UI
    {
        char path[1024];
        int len = submit_dir ? snprintf(path, sizeof path, "%s/gles-upload-coalesce", submit_dir) : -1;
        int coalesce = len > 0 && (size_t)len < sizeof path && access(path, F_OK) == 0;
        h5r_upload_coalescing = !h5q_active && renderer && strstr(renderer, "Mali") && coalesce;
    }
#endif
    LOGGL("texture uploads: %s", h5r_upload_coalescing ? "coalesced (inline Mali)" : "immediate");
    if (h5q_active)
        for (unsigned k = 0; k < H5Q_POOL_COUNT; ++k) h5q_pool_refill(k);
    G.has_aniso = has_ext("GL_EXT_texture_filter_anisotropic");
    G.max_aniso = 1;
    if (G.has_aniso) glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &G.max_aniso);
    G.has_astc = has_ext("GL_KHR_texture_compression_astc_ldr");
    h5r_set_native_support(1, G.has_astc);
    /* DXT1, DXT3 and DXT5 blocks straight to a driver that has all three (Adreno, PowerVR, Tegra; not Mali). */
    G.has_s3tc = has_ext("GL_EXT_texture_compression_s3tc");
    h5r_set_bc_support(G.has_s3tc);
    /* the swap chain's multisampling, as the Direct3D 9 layer draws it: the colour resolves into the
       back buffer's texture as a pass ends, depth stays in a multisampled renderbuffer */
    h5r_msaa_counts = 0;
    if (has_ext("GL_EXT_multisampled_render_to_texture")) {
        G.fb_tex_ms = (h5r_fb_tex_ms_fn)eglGetProcAddress("glFramebufferTexture2DMultisampleEXT");
        G.rb_ms = (h5r_rb_ms_fn)eglGetProcAddress("glRenderbufferStorageMultisampleEXT");
        GLint most = 0;
        glGetIntegerv(0x8D57 /* GL_MAX_SAMPLES_EXT */, &most);
        if (G.fb_tex_ms && G.rb_ms) for (GLint n = 2; n <= 8 && n <= most; n *= 2) h5r_msaa_counts |= 1u << n;
    }
    LOGGL("MSAA: %s%s%s", h5r_msaa_counts & 4u ? "2x " : "", h5r_msaa_counts & 16u ? "4x " : "",
        h5r_msaa_counts ? "(multisampled render to texture)" : "unavailable");
    GLint v = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &v); d3d_gl_limits.max_texture = (uint32_t)v;
    glGetIntegerv(GL_MAX_3D_TEXTURE_SIZE, &v); d3d_gl_limits.max_3d_texture = (uint32_t)v;
    d3d_gl_limits.max_draw_buffers = 1;
    d3d_gl_limits.max_anisotropy = G.max_aniso;
    G.buffer_storage = has_ext("GL_EXT_buffer_storage") ? (h5r_buffer_storage_fn)eglGetProcAddress("glBufferStorageEXT") : NULL;
    h5r_gles_direct_ib = 0;
    if (h5r_gles_adreno && G.buffer_storage) {
        char path[1024];
        const char *dir = void_data_dir();
        int len = dir ? snprintf(path, sizeof path, "%s/direct-ib", dir) : -1;
        if (len > 0 && (size_t)len < sizeof path && access(path, F_OK) == 0) h5r_gles_direct_ib = 1;
    }
    if (h5r_gles_adreno) LOGGL("Adreno: event-query glFlush %s, direct index ring %s",
        "on", h5r_gles_direct_ib ? "on" : "off");
    gl_audit_open();
    GLint align = 256;
    glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &align);
    ring_create(&G.uniforms, GL_UNIFORM_BUFFER, RING_CHUNK, RING_CHUNKS, align > 0 ? (uint32_t)align : 256);
    ring_create(&G.stream, GL_ARRAY_BUFFER, 2u * H5R_STREAM_CHUNK, 8u, 16);
    G.frame = 1;
    glGenVertexArrays(1, &G.vao);
    glBindVertexArray(G.vao);
    AUDIT_GL(gen_framebuffers, "glGenFramebuffers", 1, glGenFramebuffers(1, &G.read_fbo));
    static const uint8_t black[4] = {0, 0, 0, 255};
    AUDIT_GL(gen_textures, "glGenTextures", 3, glGenTextures(3, G.dummy));
    glActiveTexture(GL_TEXTURE31);
    glBindTexture(GL_TEXTURE_2D, G.dummy[0]);
    AUDIT_GL(texture, "glTexStorage2D", 4u, glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 1, 1));
    AUDIT_GL(upload, "glTexSubImage2D", 4u, glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, black));
    glBindTexture(GL_TEXTURE_CUBE_MAP, G.dummy[1]);
    AUDIT_GL(texture, "glTexStorage2D", 24u, glTexStorage2D(GL_TEXTURE_CUBE_MAP, 1, GL_RGBA8, 1, 1));
    for (int f = 0; f < 6; ++f) AUDIT_GL(upload, "glTexSubImage2D", 4u, glTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, black));
    glBindTexture(GL_TEXTURE_3D, G.dummy[2]);
    AUDIT_GL(texture, "glTexStorage3D", 4u, glTexStorage3D(GL_TEXTURE_3D, 1, GL_RGBA8, 1, 1, 1));
    AUDIT_GL(upload, "glTexSubImage3D", 4u, glTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, black));
    G.tex_unit[31] = G.dummy[2]; G.tex_target[31] = GL_TEXTURE_3D;
    G.active_unit = 31;
    G.cur_fbo = (GLuint)-1;
    G.swap_applied = -1;
    LOGGL("GLES 3.%d, ASTC %s, anisotropy %.0f, UBO align %u, rings %s, dynamic buffers %s", G.gles_minor,
        G.has_astc ? "yes" : "no", G.max_aniso, G.uniforms.align, G.uniforms.ptr ? "persistent" : "mapped per block",
        G.buffer_storage ? "persistent, versioned" : "mapped unsynchronized");
    gl_check("init");
    return 1;
}

static void gl_shutdown(h5r_device *d)
{
    (void)d;
    h5r_discard_uploads();
    h5r_upload_coalescing = 0;
    if (G.display == EGL_NO_DISPLAY) return;
    h5q_async_cleanup();
    for (int i = 0; i < G.fbo_count; ++i) h5q_validation_release(G.fbos[i].validation);
    eglMakeCurrent(G.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (G.surface != EGL_NO_SURFACE) eglDestroySurface(G.display, G.surface);
    if (G.pbuffer != EGL_NO_SURFACE) eglDestroySurface(G.display, G.pbuffer);
    if (G.context != EGL_NO_CONTEXT) eglDestroyContext(G.display, G.context);
    if (G.window) ANativeWindow_release(G.window);
    h5q_stop();
    h5pc_report();
    if (void_verbose) h5gl_timing_summary();
    for (unsigned b = 0; b < 256; ++b) {
        gl_stage *s = G.stages[b];
        while (s) {
            gl_stage *next = s->next;
            free(s->source);
            free(s);
            s = next;
        }
    }
    free(G.samplers);
    h5r_gles_compact_pool = 0;
    h5r_gles_adreno = 0;
    h5r_gles_direct_ib = 0;
    gl_audit_close();
    memset(&G, 0, sizeof G);
}

/* ------------------------------------------------------------- formats */
#ifndef GL_COMPRESSED_RGBA_ASTC_4x4_KHR
#define GL_COMPRESSED_RGBA_ASTC_4x4_KHR 0x93B0
#define GL_COMPRESSED_RGBA_ASTC_5x5_KHR 0x93B2
#define GL_COMPRESSED_RGBA_ASTC_6x6_KHR 0x93B4
#endif
static void gl_format(uint8_t gpu, GLenum *internal, GLenum *format, GLenum *type, int *compressed)
{
    *compressed = 0;
    *format = GL_RGBA; *type = GL_UNSIGNED_BYTE;
    switch (gpu) {
    case H5R_GPU_RGBA8: *internal = GL_RGBA8; break;
    case H5R_GPU_RG8: *internal = GL_RG8; *format = GL_RG; break;
    case H5R_GPU_R8: *internal = GL_R8; *format = GL_RED; break;
    case H5R_GPU_RG8_SNORM: *internal = GL_RG8_SNORM; *format = GL_RG; *type = GL_BYTE; break;
    case H5R_GPU_RGBA8_SNORM: *internal = GL_RGBA8_SNORM; *type = GL_BYTE; break;
    case H5R_GPU_RGB565: *internal = GL_RGB565; *format = GL_RGB; *type = GL_UNSIGNED_SHORT_5_6_5; break;
    case H5R_GPU_RGBA4: *internal = GL_RGBA4; *type = GL_UNSIGNED_SHORT_4_4_4_4; break;
    case H5R_GPU_RGB5A1: *internal = GL_RGB5_A1; *type = GL_UNSIGNED_SHORT_5_5_5_1; break;
    case H5R_GPU_RGB10A2: *internal = GL_RGB10_A2; *type = GL_UNSIGNED_INT_2_10_10_10_REV; break;
    case H5R_GPU_R16F: *internal = GL_R16F; *format = GL_RED; *type = GL_HALF_FLOAT; break;
    case H5R_GPU_RG16F: *internal = GL_RG16F; *format = GL_RG; *type = GL_HALF_FLOAT; break;
    case H5R_GPU_RGBA16F: *internal = GL_RGBA16F; *type = GL_HALF_FLOAT; break;
    case H5R_GPU_R32F: *internal = GL_R32F; *format = GL_RED; *type = GL_FLOAT; break;
    case H5R_GPU_RG32F: *internal = GL_RG32F; *format = GL_RG; *type = GL_FLOAT; break;
    case H5R_GPU_RGBA32F: *internal = GL_RGBA32F; *type = GL_FLOAT; break;
    case H5R_GPU_D16: *internal = GL_DEPTH_COMPONENT16; *format = GL_DEPTH_COMPONENT; *type = GL_UNSIGNED_SHORT; break;
    case H5R_GPU_D24S8: *internal = GL_DEPTH24_STENCIL8; *format = GL_DEPTH_STENCIL; *type = GL_UNSIGNED_INT_24_8; break;
    case H5R_GPU_D24X8: *internal = GL_DEPTH_COMPONENT24; *format = GL_DEPTH_COMPONENT; *type = GL_UNSIGNED_INT; break;
    case H5R_GPU_D32F: *internal = GL_DEPTH_COMPONENT32F; *format = GL_DEPTH_COMPONENT; *type = GL_FLOAT; break;
    case H5R_GPU_ETC2_RGB: *internal = GL_COMPRESSED_RGB8_ETC2; *compressed = 1; break;
    case H5R_GPU_ETC2_RGBA: *internal = GL_COMPRESSED_RGBA8_ETC2_EAC; *compressed = 1; break;
    case H5R_GPU_ASTC_4x4: *internal = GL_COMPRESSED_RGBA_ASTC_4x4_KHR; *compressed = 1; break;
    case H5R_GPU_ASTC_5x5: *internal = GL_COMPRESSED_RGBA_ASTC_5x5_KHR; *compressed = 1; break;
    case H5R_GPU_ASTC_6x6: *internal = GL_COMPRESSED_RGBA_ASTC_6x6_KHR; *compressed = 1; break;
    /* GL_EXT_texture_compression_s3tc: the game's DXT blocks (DXT1 with its transparent texel) */
    case H5R_GPU_BC1: *internal = 0x83F1 /* GL_COMPRESSED_RGBA_S3TC_DXT1_EXT */; *compressed = 1; break;
    case H5R_GPU_BC2: *internal = 0x83F2 /* GL_COMPRESSED_RGBA_S3TC_DXT3_EXT */; *compressed = 1; break;
    case H5R_GPU_BC3: *internal = 0x83F3 /* GL_COMPRESSED_RGBA_S3TC_DXT5_EXT */; *compressed = 1; break;
    default: *internal = GL_RGBA8; break;
    }
}

static GLint gl_swizzle(uint8_t s)
{
    static const GLint map[6] = { GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA, GL_ZERO, GL_ONE };
    return s < 6 ? map[s] : GL_ZERO;
}

static void set_active_unit(GLuint unit)
{
    if (G.active_unit == unit) return;
    glActiveTexture(GL_TEXTURE0 + unit);
    G.active_unit = unit;
}

static void bind_unit_texture(GLuint unit, GLenum target, GLuint name)
{
    if (G.tex_unit[unit] == name && G.tex_target[unit] == target) return;
    set_active_unit(unit);
    if (G.tex_target[unit] && G.tex_target[unit] != target && G.tex_unit[unit]) glBindTexture(G.tex_target[unit], 0);
    glBindTexture(target, name);
    G.tex_unit[unit] = name;
    G.tex_target[unit] = target;
}

/* Uploads and mip generation act on the active unit's binding: the scratch unit 31 must be the
   active one even when the texture was bound there already. */
static void bind_scratch(const gl_tex *t)
{
    bind_unit_texture(31, t->target, t->name);
    set_active_unit(31);
}

static int gl_image_create(h5r_device *d, h5r_image *img)
{
    (void)d;
    own_thread();
    gl_tex *t = (gl_tex *)calloc(1, sizeof *t);
    if (!t) return 0;
    /* Target creation controls scene/UI fallback: report storage errors before success. */
    if (h5q_active && !img->render_target && !img->depth_stencil) t->validation = h5q_validation_new();
    gl_format(img->gpu, &t->internal, &t->format, &t->type, &t->compressed);
    t->width = img->width; t->height = img->height; t->levels = img->levels;
    t->depth = img->depth_stencil;
    t->samples = img->samples > 1 && G.fb_tex_ms && G.rb_ms ? (GLsizei)img->samples : 0;
    if (img->depth_stencil) {
        AUDIT_GL(gen_renderbuffers, "glGenRenderbuffers", 1, glGenRenderbuffers(1, &t->rb));
        glBindRenderbuffer(GL_RENDERBUFFER, t->rb);
        if (t->samples) AUDIT_GL(renderbuffer, "glRenderbufferStorageMultisampleEXT", img->bytes * (uint64_t)t->samples, h5q_rb_ms(G.rb_ms, GL_RENDERBUFFER, t->samples, t->internal, (GLsizei)img->width, (GLsizei)img->height));
        else AUDIT_GL(renderbuffer, "glRenderbufferStorage", img->bytes, glRenderbufferStorage(GL_RENDERBUFFER, t->internal, (GLsizei)img->width, (GLsizei)img->height));
        GLenum e = glGetError();
        if (e) {
            LOGGL("depth surface %ux%u: GL error %04X", img->width, img->height, e);
            AUDIT_GL(delete_renderbuffers, "glDeleteRenderbuffers", 1, glDeleteRenderbuffers(1, &t->rb));
            free(t);
            return 0;
        }
        img->backend = t;
        t->counted = img->bytes * (t->samples ? (uint64_t)t->samples : 1u);
        ++h5r_mem.images; h5r_mem.image_bytes += t->counted;
        return 1;
    }
    t->target = img->kind == H5R_TEX_CUBE ? GL_TEXTURE_CUBE_MAP : img->kind == H5R_TEX_3D ? GL_TEXTURE_3D : GL_TEXTURE_2D;
    AUDIT_GL(gen_textures, "glGenTextures", 1, glGenTextures(1, &t->name));
    bind_scratch(t);
    GLsizei levels = (GLsizei)(img->levels ? img->levels : 1);
    if (t->target == GL_TEXTURE_3D)
        AUDIT_GL(texture, "glTexStorage3D", img->bytes, glTexStorage3D(t->target, levels, t->internal, (GLsizei)img->width, (GLsizei)img->height, (GLsizei)img->depth));
    else AUDIT_GL(texture, "glTexStorage2D", img->bytes, glTexStorage2D(t->target, levels, t->internal, (GLsizei)img->width, (GLsizei)img->height));
    glTexParameteri(t->target, GL_TEXTURE_SWIZZLE_R, gl_swizzle(img->swizzle[0]));
    glTexParameteri(t->target, GL_TEXTURE_SWIZZLE_G, gl_swizzle(img->swizzle[1]));
    glTexParameteri(t->target, GL_TEXTURE_SWIZZLE_B, gl_swizzle(img->swizzle[2]));
    glTexParameteri(t->target, GL_TEXTURE_SWIZZLE_A, gl_swizzle(img->swizzle[3]));
    glTexParameteri(t->target, GL_TEXTURE_MAX_LEVEL, levels - 1);
    GLenum e;
    if (t->validation) {
        char label[96];
        snprintf(label, sizeof label, "texture %ux%u levels %u %s", img->width, img->height, img->levels, h5r_gpu_name(img->gpu));
        h5q_validate(t->validation, 0, label);
        e = GL_NO_ERROR;
    } else
    e = glGetError();
    if (e) {
        LOGGL("texture %ux%u levels %u %s: GL error %04X", img->width, img->height, img->levels, h5r_gpu_name(img->gpu), e);
        bind_unit_texture(31, t->target, 0);
        AUDIT_GL(delete_textures, "glDeleteTextures", 1, glDeleteTextures(1, &t->name));
        h5q_validation_release(t->validation);
        free(t);
        return 0;
    }
    img->backend = t;
    t->counted = img->bytes * (t->samples ? (uint64_t)t->samples + 1u : 1u);
    ++h5r_mem.images; h5r_mem.image_bytes += t->counted;
    return 1;
}

static void forget_texture(GLuint name, GLuint rb)
{
    for (int i = 0; i < G.fbo_count; ++i) {
        if ((name && G.fbos[i].color == name) || (rb && G.fbos[i].depth_rb == rb)) {
            if (G.cur_fbo == G.fbos[i].fbo) { AUDIT_GL(framebuffer, "glBindFramebuffer", 0, glBindFramebuffer(GL_FRAMEBUFFER, 0)); G.cur_fbo = (GLuint)-1; }
            AUDIT_GL(delete_framebuffers, "glDeleteFramebuffers", 1, glDeleteFramebuffers(1, &G.fbos[i].fbo));
            h5q_validation_release(G.fbos[i].validation);
            G.fbos[i] = G.fbos[--G.fbo_count];
            --i;
        }
    }
    for (int u = 0; u < 32; ++u) if (name && G.tex_unit[u] == name) G.tex_unit[u] = 0;
}

static void gl_image_destroy(h5r_device *d, h5r_image *img)
{
    (void)d;
    gl_tex *t = (gl_tex *)img->backend;
    if (!t) return;
    own_thread();
    forget_texture(t->name, t->rb);
    if (t->name) AUDIT_GL(delete_textures, "glDeleteTextures", 1, glDeleteTextures(1, &t->name));
    if (t->rb) AUDIT_GL(delete_renderbuffers, "glDeleteRenderbuffers", 1, glDeleteRenderbuffers(1, &t->rb));
    --h5r_mem.images; h5r_mem.image_bytes -= t->counted;
    h5q_validation_release(t->validation);
    free(t);
    img->backend = NULL;
}

/* Renaming only a fully replaced, single-level 2D image needs no content
 * preservation. GL retains the old storage for submitted draws after deletion. */
static int gl_upload_can_orphan(const h5r_image *img, const gl_tex *t, uint32_t level,
    uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t depth)
{
    return h5r_upload_coalescing && t->sampled_frame && t->sampled_frame - 1u > G.completed &&
        t->target == GL_TEXTURE_2D && img->levels == 1 && !img->render_target && !img->depth_stencil &&
        img->bytes <= (8u << 20) && !level && !x && !y && w == img->width && h == img->height && depth == 1;
}

static void gl_image_upload(h5r_device *d, h5r_image *img, uint32_t face, uint32_t level, uint32_t x, uint32_t y,
    uint32_t w, uint32_t h, uint32_t depth, const void *data, uint32_t pitch, uint32_t slice)
{
    (void)d; (void)slice;
    gl_tex *t = (gl_tex *)img->backend;
    if (!t || !t->name) return;
    if (h5q_validation_failed(t->validation)) return;
    own_thread();
    if (gl_upload_can_orphan(img, t, level, x, y, w, h, depth)) {
        h5r_image next = *img;
        next.backend = NULL;
        /* Allocate first: failure leaves the old image usable. Deleting its
         * GL name retires storage after submitted draws, without a CPU wait. */
        if (gl_image_create(d, &next)) {
            gl_image_destroy(d, img);
            img->backend = next.backend;
            t = (gl_tex *)img->backend;
            if (gl_audit.frames) {
                ++gl_audit.counts[GL_AUDIT_texture_orphan];
                gl_audit.amounts[GL_AUDIT_texture_orphan] += img->bytes;
            }
        }
    }
    bind_scratch(t);
    GLenum target = t->target == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + face : t->target;
    if (gl_audit.frames) {
        ++gl_audit.counts[GL_AUDIT_texture_upload];
        gl_audit.amounts[GL_AUDIT_texture_upload] += (uint64_t)h5r_gpu_pitch(img, w) *
            h5r_gpu_rows(img, h) * (depth ? depth : 1);
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    int large = (uint64_t)h5r_gpu_pitch(img, w) * h5r_gpu_rows(img, h) * (depth ? depth : 1) >= (1u << 20);
    if (large) void_blocking_begin();
    int queued = 0;
    if (t->compressed) {
        uint32_t size = h5r_gpu_pitch(img, w) * h5r_gpu_rows(img, h);
        queued = h5q_upload(target,(GLint)level,(GLint)x,(GLint)y,(GLsizei)w,(GLsizei)h,1,t->internal,0,1,size,data);
        if (!queued) AUDIT_GL(upload, "glCompressedTexSubImage2D", (GLsizei)size, glCompressedTexSubImage2D(target, (GLint)level, (GLint)x, (GLint)y, (GLsizei)w, (GLsizei)h, t->internal, (GLsizei)size, data));
    } else {
        uint32_t bpp = h5r_gpu_texel_bytes(img->gpu);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, pitch && pitch != w * bpp ? (GLint)(pitch / bpp) : 0);
        uint64_t rows = (uint64_t)h * (depth ? depth : 1);
        uint64_t bytes = rows ? (rows - 1) * (pitch ? pitch : (uint64_t)w * bpp) + (uint64_t)w * bpp : 0;
        queued = h5q_upload(target,(GLint)level,(GLint)x,(GLint)y,(GLsizei)w,(GLsizei)h,(GLsizei)(depth ? depth : 1),t->format,t->type,0,bytes,data);
        if (!queued && t->target == GL_TEXTURE_3D)
            AUDIT_GL(upload, "glTexSubImage3D", (uint64_t)w * h * bpp * (depth ? depth : 1), glTexSubImage3D(target, (GLint)level, (GLint)x, (GLint)y, 0, (GLsizei)w, (GLsizei)h, (GLsizei)(depth ? depth : 1), t->format, t->type, data));
        else if (!queued) AUDIT_GL(upload, "glTexSubImage2D", (uint64_t)w * h * bpp, glTexSubImage2D(target, (GLint)level, (GLint)x, (GLint)y, (GLsizei)w, (GLsizei)h, t->format, t->type, data));
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    }
    if (large) void_blocking_end();
    if (queued) return;
    GLenum e = glGetError();
    if (e) {
        static int logged;
        if (logged++ < 24)
            LOGGL("GL error %04X uploading %s level %u face %u at %u,%u %ux%u (image %ux%u, %u levels, d3d format %u%s), pitch %u",
                e, h5r_gpu_name(img->gpu), level, face, x, y, w, h, img->width, img->height, img->levels, img->d3dfmt,
                img->native ? ", converted" : "", pitch);
    }
}

/* Copy DXT blocks before Unlock releases guest storage. Bind/pixel-store commands,
 * decode/upload, later mip generation and deletion all use the same FIFO. */
static int gl_try_image_upload_guest(h5r_device *d, h5r_image *img, uint32_t face, uint32_t level,
    uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t *data, uint32_t pitch)
{
    (void)d;
    gl_tex *t = (gl_tex *)img->backend;
    if (!h5q_active || !t || !t->name || img->native || !img->fmt || !data || !w || !h ||
        img->kind == H5R_TEX_3D || (img->gpu != H5R_GPU_RGBA8 && img->gpu != H5R_GPU_ETC2_RGBA)) return 0;
    int conv = img->fmt->conv;
    if (conv != CONV_DXT1 && conv != CONV_DXT3 && conv != CONV_DXT5) return 0;
    uint64_t row = ((uint64_t)w + 3u) / 4u * (conv == CONV_DXT1 ? 8u : 16u);
    if (pitch < row || (uint64_t)w * h > INT32_MAX / 4u) return 0;
    own_thread();
    bind_scratch(t);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    GLenum target = t->target == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + face : t->target;
    return h5q_upload_dxt(target, (GLint)level, (GLint)x, (GLint)y, w, h, conv,
        img->gpu == H5R_GPU_ETC2_RGBA, t->internal, data, pitch);
}

static void gl_image_mips(h5r_device *d, h5r_image *img)
{
    (void)d;
    h5r_image_flush_uploads(img);
    gl_tex *t = (gl_tex *)img->backend;
    if (!t || !t->name || t->compressed) return;
    own_thread();
    bind_scratch(t);
    AUDIT_GL(mipmap, "glGenerateMipmap", 0, glGenerateMipmap(t->target));
    gl_check("mipmap");
}

/* ------------------------------------------------------------- targets */
/* `samples`: the colour drawn multisampled (the swap chain's; reads and blits attach it plainly). */
static GLuint fbo_for(GLuint color, GLenum ctarget, uint32_t face, uint32_t level, GLuint depth_rb, GLsizei samples)
{
    for (int i = 0; i < G.fbo_count; ++i)
        if (G.fbos[i].color == color && G.fbos[i].face == face && G.fbos[i].level == level && G.fbos[i].depth_rb == depth_rb &&
            G.fbos[i].samples == samples)
            return G.fbos[i].fbo;
    if (G.fbo_count == 64) {
        if (G.cur_fbo == G.fbos[0].fbo) { AUDIT_GL(framebuffer, "glBindFramebuffer", 0, glBindFramebuffer(GL_FRAMEBUFFER, 0)); G.cur_fbo = (GLuint)-1; }
        AUDIT_GL(delete_framebuffers, "glDeleteFramebuffers", 1, glDeleteFramebuffers(1, &G.fbos[0].fbo));
        h5q_validation_release(G.fbos[0].validation);
        G.fbos[0] = G.fbos[--G.fbo_count];
    }
    GLuint fbo;
    AUDIT_GL(gen_framebuffers, "glGenFramebuffers", 1, glGenFramebuffers(1, &fbo));
    AUDIT_GL(framebuffer, "glBindFramebuffer", fbo, glBindFramebuffer(GL_FRAMEBUFFER, fbo));
    if (color) {
        GLenum target = ctarget == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + face : GL_TEXTURE_2D;
        if (samples && G.fb_tex_ms) {
            gl_audit_span *span = gl_audit.frames ?
                gl_audit_begin(GL_AUDIT_attachment, "glFramebufferTexture2DMultisampleEXT", __LINE__, color) : NULL;
            h5q_fb_tex_ms(G.fb_tex_ms, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, target, color, 0, samples);
            if (span) span->end_ns = gl_audit_now();
        } else {
            AUDIT_GL(attachment, "glFramebufferTexture2D", color,
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, target, color, (GLint)level));
        }
    }
    if (depth_rb) AUDIT_GL(attachment, "glFramebufferRenderbuffer", depth_rb, glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth_rb));
    GLenum draw = color ? GL_COLOR_ATTACHMENT0 : GL_NONE;
    glDrawBuffers(1, &draw);
    GLenum status;
    G.fbos[G.fbo_count].validation = h5q_active ? h5q_validation_new() : NULL;
    if (G.fbos[G.fbo_count].validation) {
        h5q_validate(G.fbos[G.fbo_count].validation, 1, "framebuffer create");
        status = GL_FRAMEBUFFER_COMPLETE;
    } else
    status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) LOGGL("framebuffer incomplete %04X (color %u face %u depth %u)", status, color, face, depth_rb);
    G.fbos[G.fbo_count].color = color; G.fbos[G.fbo_count].ctarget = ctarget; G.fbos[G.fbo_count].face = face;
    G.fbos[G.fbo_count].level = level; G.fbos[G.fbo_count].depth_rb = depth_rb; G.fbos[G.fbo_count].samples = samples;
    G.fbos[G.fbo_count].fbo = fbo;
    ++G.fbo_count;
    G.cur_fbo = fbo;
    return fbo;
}

/* The framebuffer of a colour target and an optional depth surface; the target's size. */
static GLuint target_fbo(const h5r_target *c, const h5r_target *z, uint32_t *w, uint32_t *h)
{
    if (c && c->img) h5r_image_flush_uploads(c->img);
    if (z && z->img) h5r_image_flush_uploads(z->img);
    gl_tex *ct = c && c->img ? (gl_tex *)c->img->backend : NULL;
    gl_tex *zt = z && z->img ? (gl_tex *)z->img->backend : NULL;
    GLuint color = ct ? ct->name : 0, depth = zt ? zt->rb : 0;
    uint32_t tw = 1, th = 1;
    if (ct) { tw = ct->width >> c->level; th = ct->height >> c->level; if (!tw) tw = 1; if (!th) th = 1; }
    else if (zt) { tw = zt->width; th = zt->height; }
    if (ct && zt && (zt->width < tw || zt->height < th)) {
        static int logged;
        if (!logged++) LOGGL("depth %ux%u smaller than colour %ux%u: depth dropped for those draws", zt->width, zt->height, tw, th);
        depth = 0;
    }
    *w = tw; *h = th;
    /* the swap chain's colour and depth draw multisampled together; a colour alone keeps its samples */
    GLsizei samples = ct ? ct->samples : 0;
    if (ct && depth && zt->samples != samples) {
        static int logged;
        if (!logged++) LOGGL("depth samples %d differ from colour samples %d: depth dropped for those draws", zt->samples, samples);
        depth = 0;
    }
    return fbo_for(color, ct ? ct->target : GL_TEXTURE_2D, c ? c->face : 0, c ? c->level : 0, depth, samples);
}

/* A colour target attached as a plain texture (reads, blits: the resolved image). */
static GLuint plain_fbo(const h5r_target *c, uint32_t *w, uint32_t *h)
{
    gl_tex *ct = c && c->img ? (gl_tex *)c->img->backend : NULL;
    *w = ct ? ct->width >> c->level : 1; *h = ct ? ct->height >> c->level : 1;
    if (!*w) *w = 1;
    if (!*h) *h = 1;
    return fbo_for(ct ? ct->name : 0, ct ? ct->target : GL_TEXTURE_2D, c ? c->face : 0, c ? c->level : 0, 0, 0);
}

static void bind_targets(h5r_device *d, h5r_target c[4], h5r_target *z)
{
    h5r_targets(d, c, z);
    uint32_t w, h;
    GLuint fbo = target_fbo(&c[0], z, &w, &h);
    if (G.cur_fbo != fbo) {
        AUDIT_GL(framebuffer, "glBindFramebuffer", fbo, glBindFramebuffer(GL_FRAMEBUFFER, fbo));
        G.cur_fbo = fbo;
        ++d->frame_passes;
    }
    G.target_w = w; G.target_h = h;
}

/* ------------------------------------------------------------- frame fences */
static void frames_poll(void)
{
    if (h5q_active) {
        uint64_t completed = atomic_load_explicit(&h5q_completed, memory_order_acquire);
        if (completed > G.completed) G.completed = completed;
        return;
    }
    for (int i = 0; i < 8; ++i) {
        if (!G.frame_fence[i]) continue;
        GLenum r = AUDIT_GL_RESULT(GLenum, wait, "glClientWaitSync", 0, glClientWaitSync(G.frame_fence[i], 0, 0));
        if (r == GL_ALREADY_SIGNALED || r == GL_CONDITION_SATISFIED) {
            if (G.frame_fence_serial[i] > G.completed) G.completed = G.frame_fence_serial[i];
            glDeleteSync(G.frame_fence[i]);
            G.frame_fence[i] = 0;
        }
    }
}

static void frames_wait(uint64_t serial)
{
    frames_poll();
    if (serial <= G.completed) return;
    if (h5q_active) {
        /* Fence all queued work, including a current, not-yet-closed frame.
         * CPU writes to persistent storage must still wait for GPU completion. */
        h5q_frame_close(G.frame, 1);
        G.completed = G.frame++;
        return;
    }
    if (serial >= G.frame) {
        GLsync s = AUDIT_GL_RESULT(GLsync, fence, "glFenceSync", 0, glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0));
        void_blocking_begin();
        while (AUDIT_GL_RESULT(GLenum, wait, "glClientWaitSync", 100000000ull, glClientWaitSync(s, GL_SYNC_FLUSH_COMMANDS_BIT, 100000000ull)) == GL_TIMEOUT_EXPIRED) {}
        void_blocking_end();
        glDeleteSync(s);
        for (int i = 0; i < 8; ++i) if (G.frame_fence[i]) { glDeleteSync(G.frame_fence[i]); G.frame_fence[i] = 0; }
        G.completed = G.frame++;
        return;
    }
    for (int i = 0; i < 8; ++i) {
        if (!G.frame_fence[i] || G.frame_fence_serial[i] < serial) continue;
        void_blocking_begin();
        while (AUDIT_GL_RESULT(GLenum, wait, "glClientWaitSync", 100000000ull, glClientWaitSync(G.frame_fence[i], GL_SYNC_FLUSH_COMMANDS_BIT, 100000000ull)) == GL_TIMEOUT_EXPIRED) {}
        void_blocking_end();
        break;
    }
    frames_poll();
    if (G.completed < serial) G.completed = serial;
}

static void frames_close(void)
{
    if (h5q_active) { frames_poll(); h5q_frame_close(G.frame++, 0); return; }
    frames_poll();
    int slot = -1;
    uint64_t oldest = UINT64_MAX;
    for (int i = 0; i < 8; ++i) {
        if (!G.frame_fence[i]) { slot = i; break; }
        if (G.frame_fence_serial[i] < oldest) { oldest = G.frame_fence_serial[i]; slot = i; }
    }
    if (G.frame_fence[slot]) {
        void_blocking_begin();
        while (AUDIT_GL_RESULT(GLenum, wait, "glClientWaitSync", 100000000ull, glClientWaitSync(G.frame_fence[slot], GL_SYNC_FLUSH_COMMANDS_BIT, 100000000ull)) == GL_TIMEOUT_EXPIRED) {}
        void_blocking_end();
        if (G.frame_fence_serial[slot] > G.completed) G.completed = G.frame_fence_serial[slot];
        glDeleteSync(G.frame_fence[slot]);
    }
    G.frame_fence[slot] = AUDIT_GL_RESULT(GLsync, fence, "glFenceSync", 0, glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0));
    G.frame_fence_serial[slot] = G.frame;
    ++G.frame;
}

/* ------------------------------------------------------------- buffers */
static int buf_version_new(gl_buf *g)
{
    if (g->count == GL_BUF_VERSIONS) return -1;
    gl_buf_version *v = &g->v[g->count];
    const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT_EXT | GL_MAP_COHERENT_BIT_EXT;
    AUDIT_GL(gen_buffers, "glGenBuffers", 1, glGenBuffers(1, &v->name));
    AUDIT_GL(bind_buffer, "glBindBuffer", 0, glBindBuffer(GL_COPY_WRITE_BUFFER, v->name));
    AUDIT_GL(buffer_storage, "glBufferStorageEXT", g->size, h5q_buffer_storage(G.buffer_storage, GL_COPY_WRITE_BUFFER, g->size, NULL, flags));
    v->map = (uint8_t *)AUDIT_GL_RESULT(void *, map, "glMapBufferRange", g->size, glMapBufferRange(GL_COPY_WRITE_BUFFER, 0, g->size, flags));
    if (!v->map) { AUDIT_GL(delete_buffers, "glDeleteBuffers", 1, glDeleteBuffers(1, &v->name)); v->name = 0; return -1; }
    v->used = 0;
    ++h5r_mem.versions; h5r_mem.version_bytes += g->size;
    if (g->count == 1 && !g->listed) { g->next_copies = G.copies; G.copies = g; g->listed = 1; }
    return g->count++;
}

static void buf_forget_name(GLuint name)
{
    for (int i = 0; i < 16; ++i) if (G.attr[i].buf == name) G.attr[i].buf = (GLuint)-1;
    if (G.cur_ebo == name) G.cur_ebo = (GLuint)-1;
}

static void buf_version_free(gl_buf *g, int i)
{
    gl_buf_version *v = &g->v[i];
    buf_forget_name(v->name);
    AUDIT_GL(bind_buffer, "glBindBuffer", 0, glBindBuffer(GL_COPY_WRITE_BUFFER, v->name));
    AUDIT_GL_RESULT(GLboolean, unmap, "glUnmapBuffer", 0, glUnmapBuffer(GL_COPY_WRITE_BUFFER));
    AUDIT_GL(delete_buffers, "glDeleteBuffers", 1, glDeleteBuffers(1, &v->name));
    --h5r_mem.versions; h5r_mem.version_bytes -= g->size;
    int last = --g->count;
    if (i != last) { g->v[i] = g->v[last]; if (g->cur == last) g->cur = i; }
    memset(&g->v[last], 0, sizeof g->v[last]);
    g->name = g->v[g->cur].name;
}

/* Direct3D's renaming made extra copies of a buffer while the GPU still read the current one; those
 * no frame has read for H5R_VERSION_IDLE_FRAMES go back (each copy is the whole buffer: a pooled
 * buffer of tens of MiB renamed a few times would otherwise keep all of them for good). */
static void buffers_trim(void)
{
    if (h5r_keep_memory) return;
    for (gl_buf **link = &G.copies; *link;) {
        gl_buf *g = *link;
        for (int i = g->count - 1; i >= 0; --i)
            if (i != g->cur && g->v[i].used <= G.completed && g->v[i].used + H5R_VERSION_IDLE_FRAMES <= G.frame)
                buf_version_free(g, i);
        if (g->count > 1) { link = &g->next_copies; continue; }
        *link = g->next_copies;
        g->next_copies = NULL;
        g->listed = 0;
    }
}

/* Reserve `size` bytes in the index ring (a mirror of one dynamic index buffer). */
static uint32_t ib_reserve(uint32_t size)
{
    gl_ring *r = &G.ib;
    if (!r->name && !ring_create(r, GL_ELEMENT_ARRAY_BUFFER, 2u << 20, 16u, 4u)) return UINT32_MAX;
    if (!r->ptr || size > r->chunk_size) return UINT32_MAX;
    uint32_t aligned = (size + r->align - 1u) / r->align * r->align;
    uint32_t at = (r->used + r->align - 1u) / r->align * r->align;
    if (at + aligned > (r->chunk + 1u) * r->chunk_size) { if (!ring_next_chunk(r)) return UINT32_MAX; at = r->used; }
    r->used = at + aligned;
    return at;
}

static int ib_ring_live(const gl_buf *g)
{
    if (!g->ib_live || !G.ib.chunk_size) return 0;
    uint32_t chunk = g->ib_at / G.ib.chunk_size;
    /* Epoch match only means this slot has not been recycled. A draw can still
     * read the mirror after the chunk was left, and that leave fence does not
     * cover the later draw. The shadow or the buffer's own name is the fallback. */
    return chunk == G.ib.chunk && g->ib_epoch == G.ib_epoch[chunk];
}

static int ib_ring_write(gl_buf *g, uint32_t offset, uint32_t size, const void *data, int mode)
{
    if (!h5r_gles_direct_ib || !g->index || !g->dynamic) return 0;
    if (mode == H5R_WRITE_PLAIN) { g->ib_live = 0; return 0; }
    if (mode == H5R_WRITE_DISCARD || !ib_ring_live(g)) {
        uint32_t at = ib_reserve(g->size);
        if (at == UINT32_MAX) { g->ib_live = 0; return 0; }
        g->ib_live = 1;
        g->ib_at = at;
        g->ib_epoch = G.ib_epoch[at / G.ib.chunk_size];
        g->ib_lo = 0;
        g->ib_hi = 0;
    }
    if (!data || !size || offset >= g->size) return 1;
    if (size > g->size - offset) size = g->size - offset;
    if (size >= (1u << 20)) void_blocking_begin();
    memcpy(G.ib.ptr + g->ib_at + offset, data, size);
    if (size >= (1u << 20)) void_blocking_end();
    if (!g->ib_hi && !g->ib_lo) { g->ib_lo = offset; g->ib_hi = offset + size; }
    else if (offset > g->ib_hi || offset + size < g->ib_lo) {
        /* Track only contiguous coverage; gaps must use the canonical shadow. */
        g->ib_lo = offset; g->ib_hi = offset + size;
    } else {
        if (offset < g->ib_lo) g->ib_lo = offset;
        if (offset + size > g->ib_hi) g->ib_hi = offset + size;
    }
    return 1;
}

static void *gl_buffer_create(h5r_device *d, h5r_buffer *b)
{
    (void)d;
    own_thread();
    gl_buf *g = (gl_buf *)calloc(1, sizeof *g);
    g->size = b->size;
    g->index = b->index;
    g->dynamic = (b->usage & D3DUSAGE_DYNAMIC) != 0;
    ++h5r_mem.buffers;
    if (G.buffer_storage && buf_version_new(g) == 0) {
        g->persistent = 1;
        g->name = g->v[0].name;
        return g;
    }
    AUDIT_GL(gen_buffers, "glGenBuffers", 1, glGenBuffers(1, &g->name));
    AUDIT_GL(bind_buffer, "glBindBuffer", 0, glBindBuffer(GL_COPY_WRITE_BUFFER, g->name));
    AUDIT_GL(buffer, "glBufferData", b->size, glBufferData(GL_COPY_WRITE_BUFFER, b->size, NULL, g->dynamic ? GL_DYNAMIC_DRAW : GL_STATIC_DRAW));
    if (h5q_active) g->validation = h5q_validation_new();
    if (g->validation) h5q_validate(g->validation, 0, "buffer create");
    else
    gl_check("buffer create");
    ++h5r_mem.versions; h5r_mem.version_bytes += g->size;
    return g;
}

static void buf_mark_used(gl_buf *g) { if (g && g->persistent) g->v[g->cur].used = G.frame; }

static int buf_free_version(gl_buf *g)
{
    for (int i = 0; i < g->count; ++i) if (i != g->cur && g->v[i].used <= G.completed) return i;
    frames_poll();
    for (int i = 0; i < g->count; ++i) if (i != g->cur && g->v[i].used <= G.completed) return i;
    int pick = buf_version_new(g);
    if (pick >= 0) return pick;
    uint64_t oldest = UINT64_MAX;
    for (int i = 0; i < g->count; ++i) if (i != g->cur && g->v[i].used < oldest) { oldest = g->v[i].used; pick = i; }
    frames_wait(oldest);
    return pick;
}

static void gl_buffer_write(h5r_device *d, h5r_buffer *b, uint32_t offset, uint32_t size, const void *data, int mode)
{
    (void)d;
    gl_buf *g = (gl_buf *)b->backend;
    if (g && h5q_validation_failed(g->validation)) return;
    if (!g) return;
    own_thread();
    if (ib_ring_write(g, offset, size, data, mode)) return;
    if (g->persistent) {
        gl_buf_version *c = &g->v[g->cur];
        if (mode == H5R_WRITE_DISCARD) {
            if (c->used > G.completed) frames_poll();
            if (c->used > G.completed) { g->cur = buf_free_version(g); g->name = g->v[g->cur].name; c = &g->v[g->cur]; }
        } else if (mode == H5R_WRITE_PLAIN && c->used > G.completed) {
            frames_poll();
            if (c->used > G.completed) {
                g->cur = buf_free_version(g);
                g->name = g->v[g->cur].name;
                c = &g->v[g->cur];
                int large = g->size >= (1u << 20);
                if (large) void_blocking_begin();
                memcpy(c->map, GPTR(b->shadow), g->size);
                if (large) void_blocking_end();
                return;
            }
        }
        if (!data || offset >= g->size) return;
        if (size > g->size - offset) size = g->size - offset;
        if (size >= (1u << 20)) void_blocking_begin();
        memcpy(c->map + offset, data, size);
        if (size >= (1u << 20)) void_blocking_end();
        return;
    }
    AUDIT_GL(bind_buffer, "glBindBuffer", 0, glBindBuffer(GL_COPY_WRITE_BUFFER, g->name));
    if (mode == H5R_WRITE_DISCARD) AUDIT_GL(buffer, "glBufferData", g->size, glBufferData(GL_COPY_WRITE_BUFFER, g->size, NULL, g->dynamic ? GL_DYNAMIC_DRAW : GL_STATIC_DRAW));
    if (!data || offset >= g->size) return;
    if (size > g->size - offset) size = g->size - offset;
    if (mode == H5R_WRITE_NOOVERWRITE) {
        /* No GL_MAP_INVALIDATE_RANGE_BIT: with it Qualcomm's driver garbles bytes outside the range that queued draws still read (The Sims 2, Adreno 650/735, 2026-11-22; wiki note 23). */
        void *dst = AUDIT_GL_RESULT(void *, map, "glMapBufferRange", size, glMapBufferRange(GL_COPY_WRITE_BUFFER, offset, size,
            GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT));
        if (dst) {
            if (size >= (1u << 20)) void_blocking_begin();
            memcpy(dst, data, size);
            AUDIT_GL_RESULT(GLboolean, unmap, "glUnmapBuffer", 0, glUnmapBuffer(GL_COPY_WRITE_BUFFER));
            if (size >= (1u << 20)) void_blocking_end();
            return;
        }
    }
    if (size >= (1u << 20)) void_blocking_begin();
    AUDIT_GL(upload, "glBufferSubData", size, glBufferSubData(GL_COPY_WRITE_BUFFER, offset, size, data));
    if (size >= (1u << 20)) void_blocking_end();
}

static void gl_buffer_destroy(h5r_device *d, h5r_buffer *b)
{
    (void)d;
    gl_buf *g = (gl_buf *)b->backend;
    if (!g) return;
    own_thread();
    int n = g->persistent ? g->count : 1;
    for (int k = 0; k < n; ++k) {
        GLuint name = g->persistent ? g->v[k].name : g->name;
        buf_forget_name(name);
        if (g->persistent) { AUDIT_GL(bind_buffer, "glBindBuffer", 0, glBindBuffer(GL_COPY_WRITE_BUFFER, name)); AUDIT_GL_RESULT(GLboolean, unmap, "glUnmapBuffer", 0, glUnmapBuffer(GL_COPY_WRITE_BUFFER)); }
        AUDIT_GL(delete_buffers, "glDeleteBuffers", 1, glDeleteBuffers(1, &name));
    }
    if (g->listed)
        for (gl_buf **link = &G.copies; *link; link = &(*link)->next_copies)
            if (*link == g) { *link = g->next_copies; break; }
    --h5r_mem.buffers; h5r_mem.versions -= (uint32_t)n; h5r_mem.version_bytes -= (uint64_t)n * g->size;
    h5q_validation_release(g->validation);
    free(g);
    b->backend = NULL;
}

/* ------------------------------------------------------------- programs */
static const char *program_source(GLenum type, const char *src)
{
    /* Uniform-free opaque black fragments exercise the startup detector. */
    if (type == GL_FRAGMENT_SHADER && G.simulate_black &&
        src && !strncmp(src, "#version 310 es", 15))
        src = "#version 310 es\nprecision highp float;layout(location=0) out vec4 h5r_black;"
              "void main(){h5r_black=vec4(0.0,0.0,0.0,1.0);}";
    return src;
}

/* Only the verbose path queues this payload. The key/frame travel with the call;
 * the worker clocks the raw driver call, excluding ring backlog and reply waits. */
static void h5gl_timing_dispatch(GLuint object, GLenum stage, int link)
{
    h5gl_timing_args args = {object, stage, link, h5gl_timing_key};
    if (!h5q_active) { h5gl_timing_run(&args); return; }
    h5gl_timing_args *queued = h5q_begin(h5gl_timing_run, sizeof *queued);
    *queued = args;
    h5q_end(queued, 1);
}

static GLuint compile(GLenum type, const char *src)
{
    src = program_source(type, src);
    if (!src) return 0;
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, NULL);
    void_blocking_begin();
    if (void_verbose) h5gl_timing_dispatch(sh, type, 0);
    else glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    void_blocking_end();
    if (!ok) {
        char log[2048];
        glGetShaderInfoLog(sh, sizeof log, NULL, log);
        LOGGL("GLSL compile failed: %s", log);
        LOGGL("source:\n%s", src);
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

static gl_stage *stage_get(int pixel, const h5r_lib_shader *lib, uint64_t variant, const uint8_t *ff, size_t ff_size,
    const h5r_draw *draw, const uint8_t modes[16])
{
    unsigned bucket = ((uint32_t)(uintptr_t)lib * 2654435761u ^ (uint32_t)variant ^ (uint32_t)(variant >> 32) ^
                       (lib ? 0 : (pixel ? draw->ff.ps_hash : draw->ff.vs_hash)) ^ (uint32_t)pixel) & 255u;
    for (gl_stage *s = G.stages[bucket]; s; s = s->next) {
        if (s->pixel != pixel || s->lib != lib || s->variant != variant) continue;
        if (!lib && memcmp(s->ff, ff, ff_size)) continue;
        return s->compile_failed ? NULL : s;
    }
    static char defines[8192];
    const char *body;
    if (lib) {
        body = lib->text;
        h5r_shader_defines(defines, sizeof defines, pixel, modes, draw->alpha_func, draw->fog, draw->fog_depth, draw->ui_filter);
    } else {
        if (!h5r_ff_valid(&draw->ff, pixel)) return NULL;
        const h5r_lib_builtin *b = &h5r_shader_library.builtins[pixel ? H5R_BUILTIN_FF_PS : H5R_BUILTIN_FF_VS];
        body = h5r_shader_library.text + b->gles;
        h5r_ff_defines(&draw->ff, pixel, defines, sizeof defines);
        if (!pixel) {
            size_t n = strlen(defines);
            h5r_shader_defines(defines + n, sizeof defines - n, 0, modes, 0, 0, 0, 0);
        }
    }
    char *src = h5r_gles_program_text(body, defines);
    if (!src) return NULL;
    const char *final = program_source(pixel ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER, src);
    if (final != src) { free(src); src = strdup(final); }
    if (!src) return NULL;
    if (h5r_trace_frame) LOGGL("%s %s source:\n%s", lib ? lib->name : "fixed-function", pixel ? "pixel" : "vertex", src);
    gl_stage *s = (gl_stage *)calloc(1, sizeof *s);
    if (!s) { free(src); return NULL; }
    s->source = src;
    s->pixel = pixel; s->lib = lib; s->variant = variant;
    if (!lib) memcpy(s->ff, ff, ff_size);
    s->uid = ++G.next_uid;
    s->next = G.stages[bucket];
    G.stages[bucket] = s;
    return s;
}

static gl_program *program_get(h5r_device *d, const h5r_draw *draw)
{
    uint8_t modes[16];
    uint64_t decode = h5r_decode_modes(d, draw->vs, 0, modes) | (uint64_t)draw->fog_depth << 48;
    gl_stage *vs = draw->vs ? stage_get(0, draw->vs, decode, NULL, 0, draw, modes)
                            : stage_get(0, NULL, decode, draw->ff.vs, sizeof draw->ff.vs, draw, modes);
    uint64_t ps_variant = draw->ps ? (uint64_t)draw->alpha_func | ((uint64_t)draw->fog << 4) | ((uint64_t)draw->ui_filter << 8) : 0;
    gl_stage *ps = draw->ps ? stage_get(1, draw->ps, ps_variant, NULL, 0, draw, NULL)
                            : stage_get(1, NULL, 0, draw->ff.ps, sizeof draw->ff.ps, draw, NULL);
    if (!vs || !ps) return NULL;
    unsigned slot = (vs->uid * 31u + ps->uid) & 255u;
    for (gl_program *p = G.programs[slot]; p; p = p->next)
        if (p->vs_uid == vs->uid && p->ps_uid == ps->uid) return p->name ? p : NULL;
    gl_program *p = (gl_program *)calloc(1, sizeof *p);
    if (!p) return NULL;
    p->vs_uid = vs->uid; p->ps_uid = ps->uid;
    GLuint prog;
    h5pc_hash key = h5pc_key(vs->source, ps->source);
    if (void_verbose) h5gl_timing_context(key.a, key.b, G.frame);
    prog = h5pc_load(key);
    if (!prog) {
        if (!vs->name) vs->name = compile(GL_VERTEX_SHADER, vs->source);
        if (!ps->name) ps->name = compile(GL_FRAGMENT_SHADER, ps->source);
        vs->compile_failed = !vs->name; ps->compile_failed = !ps->name;
        if (!vs->name || !ps->name) { free(p); return NULL; }
    prog = glCreateProgram();
    if (h5pc.enabled) glProgramParameteri(prog, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
    glAttachShader(prog, vs->name);
    glAttachShader(prog, ps->name);
    void_blocking_begin();
    if (void_verbose) h5gl_timing_dispatch(prog, 0, 1);
    else glLinkProgram(prog);
    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    void_blocking_end();
    if (!ok) {
        char log[2048];
        glGetProgramInfoLog(prog, sizeof log, NULL, log);
        LOGGL("link failed (vs %s ps %s): %s", draw->vs ? draw->vs->name : "ff", draw->ps ? draw->ps->name : "ff", log);
        glDeleteProgram(prog);
        prog = 0;
    }
    if (prog) h5pc_store(key, prog);
    }
    p->name = prog;
    p->next = G.programs[slot];
    G.programs[slot] = p;
    return prog ? p : NULL;
}

/* ------------------------------------------------------------- uniforms */
static void upload_block(int binding, const void *data, uint32_t size)
{
    if (!size) return;
    if (size <= sizeof G.last_block[0] && size == G.last_block_size[binding] && !memcmp(G.last_block[binding], data, size)) return;
    uint32_t at = ring_put(&G.uniforms, data, size);
    if (at == UINT32_MAX) return;
    AUDIT_GL(bind_buffer, "glBindBufferRange", 0, glBindBufferRange(GL_UNIFORM_BUFFER, (GLuint)binding, G.uniforms.name, (GLintptr)at, size));
    if (size <= sizeof G.last_block[0]) { memcpy(G.last_block[binding], data, size); G.last_block_size[binding] = size; }
    else G.last_block_size[binding] = 0;
}

/* ------------------------------------------------------------- vertex input */
static int gl_vertex_format(uint8_t type, GLint *size, GLenum *gltype, GLboolean *norm)
{
    switch (type) {
    case 0: *size = 1; *gltype = GL_FLOAT; *norm = GL_FALSE; return 1;
    case 1: *size = 2; *gltype = GL_FLOAT; *norm = GL_FALSE; return 1;
    case 2: *size = 3; *gltype = GL_FLOAT; *norm = GL_FALSE; return 1;
    case 3: *size = 4; *gltype = GL_FLOAT; *norm = GL_FALSE; return 1;
    case 4: *size = 4; *gltype = GL_UNSIGNED_BYTE; *norm = GL_TRUE; return 1;
    case 5: *size = 4; *gltype = GL_UNSIGNED_BYTE; *norm = GL_FALSE; return 1;
    case 6: *size = 2; *gltype = GL_SHORT; *norm = GL_FALSE; return 1;
    case 7: *size = 4; *gltype = GL_SHORT; *norm = GL_FALSE; return 1;
    case 8: *size = 4; *gltype = GL_UNSIGNED_BYTE; *norm = GL_TRUE; return 1;
    case 9: *size = 2; *gltype = GL_SHORT; *norm = GL_TRUE; return 1;
    case 10: *size = 4; *gltype = GL_SHORT; *norm = GL_TRUE; return 1;
    case 11: *size = 2; *gltype = GL_UNSIGNED_SHORT; *norm = GL_TRUE; return 1;
    case 12: *size = 4; *gltype = GL_UNSIGNED_SHORT; *norm = GL_TRUE; return 1;
    case 13: *size = 4; *gltype = GL_UNSIGNED_INT_2_10_10_10_REV; *norm = GL_FALSE; return 1;
    case 14: *size = 4; *gltype = GL_INT_2_10_10_10_REV; *norm = GL_TRUE; return 1;
    case 15: *size = 2; *gltype = GL_HALF_FLOAT; *norm = GL_FALSE; return 1;
    case 16: *size = 4; *gltype = GL_HALF_FLOAT; *norm = GL_FALSE; return 1;
    default: return 0;
    }
}

/* Every input location of the vertex half from its declaration element; `up` the UP data's ring offset. */
static void setup_vertices(h5r_device *d, const h5r_draw *draw, int32_t base_shift, uint32_t up)
{
    uint32_t wanted = 0;
    uint32_t inputs = draw->vs ? draw->vs->input_mask : H5R_FF_INPUTS;
    for (uint32_t loc = 0; loc < 16; ++loc) {
        if (!(inputs & (1u << loc))) continue;
        const d3d_vertex_element *e = h5r_input_element(d, draw->vs, loc);
        if (!e) continue;
        GLint size; GLenum type; GLboolean norm;
        if (!gl_vertex_format(e->type, &size, &type, &norm)) continue;
        GLuint buffer;
        uint32_t stride;
        uintptr_t offset;
        if (draw->up_vertices) {
            if (e->stream) continue;
            buffer = G.stream.name;
            stride = draw->up_stride;
            offset = up + e->offset;
        } else {
            h5r_buffer *b = e->stream < 16 ? (h5r_buffer *)d->st.streams[e->stream] : NULL;
            gl_buf *g = b ? (gl_buf *)b->backend : NULL;
            if (!g) continue;
            buf_mark_used(g);
            buffer = g->name;
            stride = d->st.stream_stride[e->stream];
            offset = d->st.stream_offset[e->stream] + e->offset + (uintptr_t)((int64_t)base_shift * stride);
        }
        wanted |= 1u << loc;
        if (G.attr[loc].buf != buffer || G.attr[loc].size != size || G.attr[loc].type != type ||
            G.attr[loc].norm != norm || G.attr[loc].stride != (GLsizei)stride || G.attr[loc].offset != offset) {
            AUDIT_GL(bind_buffer, "glBindBuffer", 0, glBindBuffer(GL_ARRAY_BUFFER, buffer));
            AUDIT_GL(attrib, "glVertexAttribPointer", 0, glVertexAttribPointer(loc, size, type, norm, (GLsizei)stride, (const void *)offset));
            G.attr[loc].buf = buffer; G.attr[loc].size = size; G.attr[loc].type = type;
            G.attr[loc].norm = norm; G.attr[loc].stride = (GLsizei)stride; G.attr[loc].offset = offset;
        }
    }
    uint32_t change = wanted ^ G.enabled_attribs;
    for (uint32_t loc = 0; loc < 16; ++loc) {
        if (!(change & (1u << loc))) continue;
        if (wanted & (1u << loc)) glEnableVertexAttribArray(loc);
        else { glDisableVertexAttribArray(loc); glVertexAttrib4f(loc, 0, 0, 0, 1); }
    }
    G.enabled_attribs = wanted;
}

/* ------------------------------------------------------------- samplers */
static GLenum gl_cmp(uint32_t f) { return f >= 1 && f <= 8 ? GL_NEVER + f - 1 : GL_ALWAYS; }

static GLuint sampler_for(const uint32_t *ss, uint32_t levels)
{
    uint32_t mag = ss[5], min = ss[6], mip = levels > 1 ? ss[7] : 0;
    uint32_t au = ss[1], av = ss[2], aw = ss[3];
    uint32_t aniso = (min == 3 || mag == 3) ? (ss[10] ? ss[10] : 1) : 1;
    uint32_t max_level = levels > 1 && ss[9] < levels ? ss[9] : 0;
    float bias;
    memcpy(&bias, &ss[8], 4);
    if (!(bias > -16.0f && bias < 16.0f)) bias = 0.0f;
    int32_t bias_q = (int32_t)(bias * 64.0f);
    uint64_t key = (uint64_t)mag | (uint64_t)min << 4 | (uint64_t)mip << 8 | (uint64_t)au << 12 | (uint64_t)av << 16 |
                   (uint64_t)aw << 20 | (uint64_t)(aniso & 31) << 24 | (uint64_t)(max_level & 15) << 29 | (uint64_t)(uint16_t)bias_q << 33;
    for (int i = 0; i < G.sampler_count; ++i) if (G.samplers[i].key == key) return G.samplers[i].name;
    GLuint s;
    glGenSamplers(1, &s);
    glSamplerParameteri(s, GL_TEXTURE_MAG_FILTER, mag == 1 ? GL_NEAREST : GL_LINEAR);
    GLenum minf;
    int lin = min != 1;
    if (mip == 0) minf = lin ? GL_LINEAR : GL_NEAREST;
    else if (mip == 1) minf = lin ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_NEAREST;
    else minf = lin ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_LINEAR;
    glSamplerParameteri(s, GL_TEXTURE_MIN_FILTER, (GLint)minf);
    static const GLint wraps[6] = { GL_REPEAT, GL_REPEAT, GL_MIRRORED_REPEAT, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE, GL_MIRRORED_REPEAT };
    glSamplerParameteri(s, GL_TEXTURE_WRAP_S, wraps[au < 6 ? au : 1]);
    glSamplerParameteri(s, GL_TEXTURE_WRAP_T, wraps[av < 6 ? av : 1]);
    glSamplerParameteri(s, GL_TEXTURE_WRAP_R, wraps[aw < 6 ? aw : 1]);
    glSamplerParameterf(s, GL_TEXTURE_MIN_LOD, (float)max_level);
    if (bias != 0.0f) {
        static int logged;
        if (!logged++) LOGGL("mip LOD bias %.2f is not applied (no GL ES sampler parameter)", bias);
    }
    if (G.has_aniso && aniso > 1) glSamplerParameterf(s, GL_TEXTURE_MAX_ANISOTROPY_EXT, (float)aniso < G.max_aniso ? (float)aniso : G.max_aniso);
    if (G.sampler_count == G.sampler_cap) {
        int cap = G.sampler_cap ? G.sampler_cap * 2 : 64;
        struct gl_sampler *grown = (struct gl_sampler *)realloc(G.samplers, (size_t)cap * sizeof *grown);
        if (!grown) return s;                              /* kept by the unit binding; made again next time */
        G.samplers = grown;
        G.sampler_cap = cap;
    }
    G.samplers[G.sampler_count].key = key; G.samplers[G.sampler_count].name = s; ++G.sampler_count;
    return s;
}

/* Units 4..19 pixel samplers, 20..23 vertex samplers (the library's bindings). */
static void bind_textures(h5r_device *d, const h5r_draw *draw, const h5r_target *color)
{
    uint32_t ps_mask = draw->ps ? draw->ps->samplers : 0xFFu;
    uint32_t vs_mask = draw->vs ? draw->vs->samplers & 15u : 0;
    for (uint32_t i = 0; i < 20; ++i) {
        uint32_t stage = i < 16 ? i : 16 + (i - 16);
        int pixel = i < 16;
        if (pixel ? !(ps_mask & (1u << i)) : !(vs_mask & (1u << (i - 16)))) continue;
        GLuint unit = 4 + i;
        h5r_image *img = h5r_stage_image(d, stage);
        gl_tex *g = img ? (gl_tex *)img->backend : NULL;
        if (g && h5q_validation_failed(g->validation)) g = NULL;
        uint32_t want_kind;
        if (pixel && draw->ps) want_kind = (draw->ps->sampler_types >> (2 * i)) & 3u;
        else if (!pixel && draw->vs) want_kind = (draw->vs->sampler_types >> (2 * (i - 16))) & 3u;
        else want_kind = img ? (uint32_t)img->kind : 0u;
        GLenum want = want_kind == 1 ? GL_TEXTURE_CUBE_MAP : want_kind == 2 ? GL_TEXTURE_3D : GL_TEXTURE_2D;
        if (!g || !g->name || g->target != want || (color && color->img == img)) {
            bind_unit_texture(unit, want, G.dummy[want_kind > 2 ? 0 : want_kind]);
            continue;
        }
        if (h5r_upload_coalescing) g->sampled_frame = (uint64_t)G.frame + 1u;
        bind_unit_texture(unit, g->target, g->name);
        uint32_t states[14];
        GLuint sampler = sampler_for(h5r_stage_states(d, stage, states), img->levels);
        if (G.sampler_unit[unit] != sampler) { glBindSampler(unit, sampler); G.sampler_unit[unit] = sampler; }
    }
}

/* ------------------------------------------------------------- raster state */
static GLenum gl_blend(uint32_t b)
{
    switch (b) {
    case 1: return GL_ZERO; case 2: return GL_ONE; case 3: return GL_SRC_COLOR; case 4: return GL_ONE_MINUS_SRC_COLOR;
    case 5: return GL_SRC_ALPHA; case 6: return GL_ONE_MINUS_SRC_ALPHA; case 7: return GL_DST_ALPHA;
    case 8: return GL_ONE_MINUS_DST_ALPHA; case 9: return GL_DST_COLOR; case 10: return GL_ONE_MINUS_DST_COLOR;
    case 11: return GL_SRC_ALPHA_SATURATE; case 14: return GL_CONSTANT_COLOR; case 15: return GL_ONE_MINUS_CONSTANT_COLOR;
    default: return GL_ONE;
    }
}

static GLenum gl_stencil_op(uint32_t op)
{
    static const GLenum ops[9] = { GL_KEEP, GL_KEEP, GL_ZERO, GL_REPLACE, GL_INCR, GL_DECR, GL_INVERT, GL_INCR_WRAP, GL_DECR_WRAP };
    return op < 9 ? ops[op] : GL_KEEP;
}

static GLenum gl_blend_op(uint32_t op)
{
    static const GLenum ops[6] = { GL_FUNC_ADD, GL_FUNC_ADD, GL_FUNC_SUBTRACT, GL_FUNC_REVERSE_SUBTRACT, GL_MIN, GL_MAX };
    return ops[op < 6 ? op : 1];
}

static float gl_depth_bias_scale(GLenum internal)
{
    return internal == GL_DEPTH_COMPONENT16 ? 65535.0f : 16777215.0f;
}

static void apply_raster(h5r_device *d, const gl_tex *depth)
{
    int has_depth = depth != NULL;
    const uint32_t *rs = d->st.rs;
    const gl_raster *old = &G.raster;
    int reset = !G.raster_valid;
    gl_raster next = {
        .depth_test = has_depth && rs[7], .depth_write = has_depth && rs[14],
        .depth_func = rs[23], .stencil_test = has_depth && rs[52],
        .stencil_func = { rs[56], rs[185] ? rs[189] : rs[56], rs[57] & 255u, rs[58] },
        .stencil_op = { { rs[53], rs[54], rs[55] },
                         { rs[185] ? rs[186] : rs[53], rs[185] ? rs[187] : rs[54], rs[185] ? rs[188] : rs[55] } },
        .stencil_write = rs[59],
        .blend = rs[27] != 0, .blend_func = { rs[19], rs[20], rs[206] ? rs[207] : rs[19], rs[206] ? rs[208] : rs[20] },
        .blend_op = { rs[171], rs[206] ? rs[209] : rs[171] }, .blend_color = rs[193],
        .color_mask = rs[168] & 15u, .cull = rs[22], .scissor_test = rs[174] != 0,
        .depth_range = { d->st.viewport_z[0], d->st.viewport_z[1] },
    };
    float raw_bias, slope;
    memcpy(&raw_bias, &rs[195], 4);
    memcpy(&slope, &rs[175], 4);
    /* Scaled units sit in the cached bias, so a new depth format reissues glPolygonOffset. */
    next.bias[0] = raw_bias * gl_depth_bias_scale(depth ? depth->internal : 0);
    next.bias[1] = slope;
    next.bias_enabled = has_depth && (raw_bias != 0.0f || slope != 0.0f);
    h5r_scale_rect(d, d->st.viewport, next.viewport);
    if (next.scissor_test) h5r_scale_rect(d, d->st.scissor, next.scissor);

    if (reset || old->depth_test != next.depth_test) {
        if (next.depth_test) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    }
    if (reset || old->depth_func != next.depth_func) glDepthFunc(gl_cmp(next.depth_func));
    if (reset || old->depth_write != next.depth_write) glDepthMask(next.depth_write != 0);

    if (reset || old->stencil_test != next.stencil_test) {
        if (next.stencil_test) glEnable(GL_STENCIL_TEST); else glDisable(GL_STENCIL_TEST);
    }
    if (next.stencil_test) {
        int stencil_reset = reset || !old->stencil_test;
        for (int side = 0; side < 2; ++side) {
            GLenum face = side ? GL_BACK : GL_FRONT;
            if (stencil_reset || old->stencil_func[side] != next.stencil_func[side] ||
                old->stencil_func[2] != next.stencil_func[2] || old->stencil_func[3] != next.stencil_func[3])
                glStencilFuncSeparate(face, gl_cmp(next.stencil_func[side]), (GLint)next.stencil_func[2], next.stencil_func[3]);
            const uint32_t *op = next.stencil_op[side];
            if (stencil_reset || memcmp(old->stencil_op[side], op, sizeof next.stencil_op[0]))
                glStencilOpSeparate(face, gl_stencil_op(op[0]), gl_stencil_op(op[1]), gl_stencil_op(op[2]));
        }
        if (stencil_reset || old->stencil_write != next.stencil_write) glStencilMask(next.stencil_write);
    }

    if (reset || old->blend != next.blend) {
        if (next.blend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    }
    if (next.blend) {
        int blend_reset = reset || !old->blend;
        const uint32_t *f = next.blend_func;
        if (blend_reset || memcmp(old->blend_func, f, sizeof next.blend_func))
            glBlendFuncSeparate(gl_blend(f[0]), gl_blend(f[1]), gl_blend(f[2]), gl_blend(f[3]));
        if (blend_reset || memcmp(old->blend_op, next.blend_op, sizeof next.blend_op))
            glBlendEquationSeparate(gl_blend_op(next.blend_op[0]), gl_blend_op(next.blend_op[1]));
        if (blend_reset || old->blend_color != next.blend_color) {
            uint32_t bf = next.blend_color;
            glBlendColor((float)((bf >> 16) & 255) / 255.0f, (float)((bf >> 8) & 255) / 255.0f, (float)(bf & 255) / 255.0f,
                (float)(bf >> 24) / 255.0f);
        }
    }
    if (reset || old->color_mask != next.color_mask) {
        uint32_t cw = next.color_mask;
        glColorMask((cw & 1) != 0, (cw & 2) != 0, (cw & 4) != 0, (cw & 8) != 0);
    }
    if (reset || old->cull != next.cull) {
        /* The Y-flipped image used by GLES keeps D3D's clockwise front at GL_CCW. */
        if (next.cull == 1) glDisable(GL_CULL_FACE);
        else { glEnable(GL_CULL_FACE); glCullFace(next.cull == 2 ? GL_FRONT : GL_BACK); }
    }
    if (reset || old->bias_enabled != next.bias_enabled) {
        if (next.bias_enabled) glEnable(GL_POLYGON_OFFSET_FILL); else glDisable(GL_POLYGON_OFFSET_FILL);
    }
    if (next.bias_enabled && (reset || !old->bias_enabled || memcmp(old->bias, next.bias, sizeof next.bias)))
        glPolygonOffset(next.bias[1], next.bias[0]);
    if (reset || memcmp(old->viewport, next.viewport, sizeof next.viewport)) {
        const uint32_t *vp = next.viewport;
        glViewport((GLint)vp[0], (GLint)vp[1], (GLsizei)vp[2], (GLsizei)vp[3]);
    }
    if (reset || memcmp(old->depth_range, next.depth_range, sizeof next.depth_range))
        glDepthRangef(next.depth_range[0], next.depth_range[1]);
    if (reset || old->scissor_test != next.scissor_test) {
        if (next.scissor_test) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
    }
    if (next.scissor_test && (reset || !old->scissor_test || memcmp(old->scissor, next.scissor, sizeof next.scissor))) {
        const uint32_t *sc = next.scissor;
        glScissor((GLint)sc[0], (GLint)sc[1], (GLsizei)sc[2], (GLsizei)sc[3]);
    }
    G.raster = next;
    G.raster_valid = 1;
}

/* ------------------------------------------------------------- clear, draw */
static void clear_rects(uint32_t flags, const int32_t *rects, uint32_t count, uint32_t color, float z, uint32_t stencil,
    int has_color, int has_depth)
{
    if (!has_color) flags &= ~1u;
    if (!has_depth) flags &= ~6u;
    if (!flags) return;
    G.raster_valid = 0;
    GLbitfield bits = 0;
    if (flags & 1) {
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glClearColor((float)((color >> 16) & 255) / 255.0f, (float)((color >> 8) & 255) / 255.0f,
            (float)(color & 255) / 255.0f, (float)(color >> 24) / 255.0f);
        bits |= GL_COLOR_BUFFER_BIT;
    }
    if (flags & 2) { glDepthMask(GL_TRUE); glClearDepthf(z); bits |= GL_DEPTH_BUFFER_BIT; }
    if (flags & 4) { glStencilMask(0xFF); glClearStencil((GLint)stencil); bits |= GL_STENCIL_BUFFER_BIT; }
    for (uint32_t i = 0; i < count; ++i) {
        int32_t x0 = rects[4 * i], y0 = rects[4 * i + 1], x1 = rects[4 * i + 2], y1 = rects[4 * i + 3];
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > (int32_t)G.target_w) x1 = (int32_t)G.target_w;
        if (y1 > (int32_t)G.target_h) y1 = (int32_t)G.target_h;
        if (x1 <= x0 || y1 <= y0) continue;
        if (x0 == 0 && y0 == 0 && x1 == (int32_t)G.target_w && y1 == (int32_t)G.target_h) glDisable(GL_SCISSOR_TEST);
        else { glEnable(GL_SCISSOR_TEST); glScissor(x0, y0, x1 - x0, y1 - y0); }
        AUDIT_GL(clear, "glClear", 0, glClear(bits));
    }
    gl_check("clear");
}

static void gl_clear(h5r_device *d, uint32_t count, const int32_t *rects, uint32_t flags, uint32_t color, float z,
    uint32_t stencil)
{
    own_thread();
    h5r_target c[4], zt;
    bind_targets(d, c, &zt);
    int32_t x0 = (int32_t)d->st.viewport[0], y0 = (int32_t)d->st.viewport[1];
    int32_t x1 = x0 + (int32_t)d->st.viewport[2], y1 = y0 + (int32_t)d->st.viewport[3];
    if (d->st.rs[174]) {
        int32_t sl = (int32_t)d->st.scissor[0], st = (int32_t)d->st.scissor[1];
        int32_t sr = sl + (int32_t)d->st.scissor[2], sb = st + (int32_t)d->st.scissor[3];
        if (sl > x0) x0 = sl;
        if (st > y0) y0 = st;
        if (sr < x1) x1 = sr;
        if (sb < y1) y1 = sb;
    }
    int32_t clipped[64 * 4];
    uint32_t n = 0;
    if (!count) { clipped[0] = x0; clipped[1] = y0; clipped[2] = x1; clipped[3] = y1; n = 1; }
    else for (uint32_t i = 0; i < count && i < 64; ++i) {
        int32_t a = rects[4 * i] > x0 ? rects[4 * i] : x0, b = rects[4 * i + 1] > y0 ? rects[4 * i + 1] : y0;
        int32_t c = rects[4 * i + 2] < x1 ? rects[4 * i + 2] : x1, e = rects[4 * i + 3] < y1 ? rects[4 * i + 3] : y1;
        if (c <= a || e <= b) continue;
        clipped[4 * n] = a; clipped[4 * n + 1] = b; clipped[4 * n + 2] = c; clipped[4 * n + 3] = e;
        ++n;
    }
    for (uint32_t i = 0; i < n; ++i) h5r_scale_edges(d, &clipped[4 * i]);
    clear_rects(flags, clipped, n, color, z, stencil, c[0].img != NULL, zt.img != NULL);
}

static void gl_fill(h5r_device *d, const h5r_target *dst, const uint32_t *rect, uint32_t color)
{
    (void)d;
    own_thread();
    uint32_t w, h;
    GLuint fbo = target_fbo(dst, NULL, &w, &h);
    if (G.cur_fbo != fbo) { AUDIT_GL(framebuffer, "glBindFramebuffer", fbo, glBindFramebuffer(GL_FRAMEBUFFER, fbo)); G.cur_fbo = fbo; }
    G.target_w = w; G.target_h = h;
    int32_t r[4] = { (int32_t)rect[0], (int32_t)rect[1], (int32_t)rect[2], (int32_t)rect[3] };
    clear_rects(1, r, 1, color, 1.0f, 0, 1, 0);
}

static GLenum gl_prim(uint32_t type)
{
    switch (type) {
    case 1: return GL_POINTS; case 2: return GL_LINES; case 3: return GL_LINE_STRIP;
    case 5: return GL_TRIANGLE_STRIP; case 6: return GL_TRIANGLE_FAN; default: return GL_TRIANGLES;
    }
}

static void gl_draw(h5r_device *d, const h5r_draw *draw)
{
    own_thread();
    h5r_target c[4], zt;
    bind_targets(d, c, &zt);
    gl_program *p = program_get(d, draw);
    if (!p) return;
    hold_ring_fences = 1;
    if (G.cur_program != p->name) { AUDIT_GL(program, "glUseProgram", 0, glUseProgram(p->name)); G.cur_program = p->name; }
    uint32_t up = 0, up_index = 0;
    if (draw->up_vertices || draw->up_indices) {
        if (draw->up_vertices) up = ring_put_ordered(&G.stream, draw->up_vertices, draw->up_vertex_bytes,
            draw->up_vertex_order, draw->up_stride);
        if (up != UINT32_MAX && draw->up_indices) up_index = ring_put(&G.stream, draw->up_indices, draw->up_index_bytes);
        if (up == UINT32_MAX || up_index == UINT32_MAX) {
            static int logged;
            if (logged++ < 8) LOGGL("draw of %u vertex and %u index bytes is larger than a stream chunk: skipped",
                draw->up_vertex_bytes, draw->up_index_bytes);
            held_fence_flush();
            return;
        }
    }
    if (gl_audit.frames && draw->up_vertices) {
        ++gl_audit.counts[GL_AUDIT_stream_vertex];
        gl_audit.amounts[GL_AUDIT_stream_vertex] += draw->up_vertex_bytes;
    }
    setup_vertices(d, draw, 0, up);
    static uint8_t constants[256 * 16 + 64 * 16];
    if (draw->vs) upload_block(0, constants, h5r_pack_constants(draw->vs, &d->st, constants, sizeof constants));
    if (draw->ps) upload_block(1, constants, h5r_pack_constants(draw->ps, &d->st, constants, sizeof constants));
    if (!draw->vs || !draw->ps) {
        static h5r_ff_uniforms ff;
        h5r_ff_uniforms_fill(d, draw, &ff);
        upload_block(2, &ff, sizeof ff);
    }
    h5r_port_block port;
    h5r_port_block_fill(d, draw, 1.0f, G.target_h, &port);
    upload_block(3, &port, sizeof port);
    bind_textures(d, draw, &c[0]);
    gl_tex *zt_gl = zt.img ? (gl_tex *)zt.img->backend : NULL;
    apply_raster(d, zt_gl);
    GLenum prim = gl_prim(draw->primitive);
    /* a battle transition's layers: one quad a part, each with its own blur step and edges */
    int parts = draw->parts > 1 ? draw->parts : 1;
    uint32_t per = draw->count / (uint32_t)parts;
    if (draw->indexed) {
        GLuint ebo;
        GLenum type;
        uintptr_t offset;
        int32_t base = draw->base_vertex;
        uint32_t isize;
        if (draw->up_indices) {
            ebo = G.stream.name;
            type = draw->up_index32 ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT;
            isize = draw->up_index32 ? 4u : 2u;
            offset = up_index;
            base = draw->base_vertex;          /* 0 for UP data; the pool's streamed indices keep theirs */
        } else if (h5r_gles_direct_ib && d->st.indices &&
                   (((h5r_buffer *)d->st.indices)->usage & D3DUSAGE_DYNAMIC)) {
            h5r_buffer *ib = (h5r_buffer *)d->st.indices;
            gl_buf *g = ib ? (gl_buf *)ib->backend : NULL;
            if (!g) { held_fence_flush(); return; }
            isize = ib->format == 102 ? 4u : 2u;
            if ((uint64_t)per > UINT64_MAX / isize || (uint64_t)per * isize > UINT64_MAX / (uint32_t)parts
                || (uint64_t)draw->start > UINT64_MAX / isize) { held_fence_flush(); return; }
            uint64_t span = (uint64_t)per * isize * (uint32_t)parts;
            uint64_t from = (uint64_t)draw->start * isize;
            if (span > UINT32_MAX || from > UINT32_MAX) { held_fence_flush(); return; }
            uint32_t bytes = (uint32_t)span;
            int covered = ib_ring_live(g) && from >= g->ib_lo && from + span <= g->ib_hi;
            if (covered) {
                ebo = G.ib.name;
                type = isize == 4u ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT;
                offset = g->ib_at + from;
                base = draw->base_vertex;
            } else if (ib->shadow && (uint64_t)from + bytes <= ib->size) {
                /* The mirror missed this draw. Copy just these indices, leaving the mirror's
                   base alone so a later lock still owns its slot. */
                uint32_t at = ring_put(&G.stream, (const uint8_t *)GPTR(ib->shadow) + from, bytes);
                if (at == UINT32_MAX) { held_fence_flush(); return; }
                ebo = G.stream.name;
                type = isize == 4u ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT;
                offset = at;
                base = draw->base_vertex;
            } else {
                buf_mark_used(g);
                ebo = g->name;
                type = isize == 4u ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT;
                offset = (uintptr_t)draw->start * isize;
            }
        } else {
            h5r_buffer *ib = (h5r_buffer *)d->st.indices;
            gl_buf *g = ib ? (gl_buf *)ib->backend : NULL;
            if (!g) { held_fence_flush(); return; }
            buf_mark_used(g);
            ebo = g->name;
            type = ib->format == 102 ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT;
            isize = ib->format == 102 ? 4u : 2u;
            offset = (uintptr_t)draw->start * isize;
        }
        if (G.cur_ebo != ebo) { AUDIT_GL(bind_buffer, "glBindBuffer", 0, glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo)); G.cur_ebo = ebo; }
        for (int part = 0; part < parts; ++part) {
            if (part) { h5r_port_block_part(draw, part, &port); upload_block(3, &port, sizeof port); }
            const void *at = (const void *)(offset + (uintptr_t)part * per * isize);
            /* Range is in index space, before base_vertex. Compact uploads reset
             * min_index and num_vertices in stream_dynamic; pool indices retain
             * the original D3D9 range. Unknown/overflowing ranges keep the old call. */
            uint64_t end = (uint64_t)draw->min_index + draw->num_vertices;
            if (G.stream_fast && draw->up_vertices && draw->num_vertices && end <= (uint64_t)UINT32_MAX + 1u) {
                if (base) AUDIT_GL(draw, "glDrawRangeElementsBaseVertex", (GLsizei)per,
                    glDrawRangeElementsBaseVertex(prim, draw->min_index, (GLuint)(end - 1u), (GLsizei)per, type, at, base));
                else AUDIT_GL(draw, "glDrawRangeElements", (GLsizei)per,
                    glDrawRangeElements(prim, draw->min_index, (GLuint)(end - 1u), (GLsizei)per, type, at));
            }
            else if (base) AUDIT_GL(draw, "glDrawElementsBaseVertex", (GLsizei)per, glDrawElementsBaseVertex(prim, (GLsizei)per, type, at, base));
            else AUDIT_GL(draw, "glDrawElements", (GLsizei)per, glDrawElements(prim, (GLsizei)per, type, at));
        }
    } else {
        GLint first = draw->up_vertices ? 0 : (GLint)draw->start;
        for (int part = 0; part < parts; ++part) {
            if (part) { h5r_port_block_part(draw, part, &port); upload_block(3, &port, sizeof port); }
            AUDIT_GL(draw, "glDrawArrays", (GLsizei)per, glDrawArrays(prim, first + (GLint)(part * per), (GLsizei)per));
        }
    }
    held_fence_flush();
    if (h5r_trace_frame) gl_check("draw");
}

/* ------------------------------------------------------------- copies */
static int gl_blit(h5r_device *d, const h5r_target *src, const uint32_t *sr, const h5r_target *dst, const uint32_t *dr, int linear)
{
    (void)d;
    own_thread();
    h5r_image_flush_uploads(src->img);
    h5r_image_flush_uploads(dst->img);
    gl_tex *s = (gl_tex *)src->img->backend, *t = (gl_tex *)dst->img->backend;
    if (!s || !t || s->compressed || t->compressed || s->depth != t->depth) return 0;
    if (s->depth && (s->samples || t->samples)) return 0;   /* multisampled depth: no scaled blits */
    uint32_t w, h;
    GLuint sf = s->depth ? fbo_for(0, GL_TEXTURE_2D, 0, 0, s->rb, 0) : plain_fbo(src, &w, &h);
    GLuint tf = t->depth ? fbo_for(0, GL_TEXTURE_2D, 0, 0, t->rb, 0) : plain_fbo(dst, &w, &h);
    AUDIT_GL(framebuffer, "glBindFramebuffer", sf, glBindFramebuffer(GL_READ_FRAMEBUFFER, sf));
    AUDIT_GL(framebuffer, "glBindFramebuffer", tf, glBindFramebuffer(GL_DRAW_FRAMEBUFFER, tf));
    glDisable(GL_SCISSOR_TEST);
    int same = sr[2] - sr[0] == dr[2] - dr[0] && sr[3] - sr[1] == dr[3] - dr[1];
    AUDIT_GL(blit, "glBlitFramebuffer", 0, glBlitFramebuffer((GLint)sr[0], (GLint)sr[1], (GLint)sr[2], (GLint)sr[3], (GLint)dr[0], (GLint)dr[1], (GLint)dr[2], (GLint)dr[3],
        s->depth ? GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT : GL_COLOR_BUFFER_BIT,
        s->depth || same || !linear ? GL_NEAREST : GL_LINEAR));
    AUDIT_GL(framebuffer, "glBindFramebuffer", 0, glBindFramebuffer(GL_FRAMEBUFFER, 0));
    G.cur_fbo = (GLuint)-1;
    G.raster_valid = 0;
    gl_check("StretchRect");
    return 1;
}

static int gl_image_read(h5r_device *d, h5r_image *img, uint32_t face, uint32_t level, const uint32_t *rect, void *out, uint32_t pitch)
{
    (void)d;
    h5r_image_flush_uploads(img);
    gl_tex *t = (gl_tex *)img->backend;
    if (!t || !t->name || t->compressed || t->depth) return 0;
    own_thread();
    GLenum target = t->target == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + face : GL_TEXTURE_2D;
    if (t->target == GL_TEXTURE_3D) return 0;
    AUDIT_GL(framebuffer, "glBindFramebuffer", G.read_fbo, glBindFramebuffer(GL_FRAMEBUFFER, G.read_fbo));
    AUDIT_GL(attachment, "glFramebufferTexture2D", t->name, glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, target, t->name, (GLint)level));
    int ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (ok) {
        uint32_t bpp = h5r_gpu_texel_bytes(img->gpu);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glPixelStorei(GL_PACK_ROW_LENGTH, (GLint)(pitch / bpp));
        AUDIT_GL(read, "glReadPixels", (uint64_t)((GLsizei)(rect[2] - rect[0])) * ((GLsizei)(rect[3] - rect[1])), glReadPixels((GLint)rect[0], (GLint)rect[1], (GLsizei)(rect[2] - rect[0]), (GLsizei)(rect[3] - rect[1]), t->format, t->type, out));
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    }
    AUDIT_GL(framebuffer, "glBindFramebuffer", 0, glBindFramebuffer(GL_FRAMEBUFFER, 0));
    G.cur_fbo = (GLuint)-1;
    gl_check("read");
    return ok;
}

/* ------------------------------------------------------------- present */
static GLuint link_program(const char *vs_src, const char *fs_src)
{
    vs_src = program_source(GL_VERTEX_SHADER, vs_src);
    fs_src = program_source(GL_FRAGMENT_SHADER, fs_src);
    h5pc_hash key = h5pc_key(vs_src, fs_src);
    if (void_verbose) h5gl_timing_context(key.a, key.b, G.frame);
    GLuint cached = h5pc_load(key);
    if (cached) return cached;
    GLuint vs = compile(GL_VERTEX_SHADER, vs_src), fs = compile(GL_FRAGMENT_SHADER, fs_src);
    GLuint prog = vs && fs ? glCreateProgram() : 0;
    if (prog) {
        if (h5pc.enabled) glProgramParameteri(prog, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
        glAttachShader(prog, vs);
        glAttachShader(prog, fs);
        if (void_verbose) h5gl_timing_dispatch(prog, 0, 1);
        else glLinkProgram(prog);
        GLint ok = 0;
        glGetProgramiv(prog, GL_LINK_STATUS, &ok);
        if (!ok) {
            char log[1024];
            glGetProgramInfoLog(prog, sizeof log, NULL, log);
            LOGGL("present program link failed: %s", log);
            glDeleteProgram(prog);
            prog = 0;
        }
    }
    if (vs) glDeleteShader(vs);
    if (fs) glDeleteShader(fs);
    if (prog) h5pc_store(key, prog);
    return prog;
}

/* The game's gamma ramp (SetGammaRamp) at present, as the Direct3D 9 layer's
 * gamma_present: the back buffer through the 256x1 table into the fitted rect.
 * 0 when the ramp is the identity (the blit presents). */
static int gamma_present(h5r_device *d, gl_tex *bb, int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (d->gamma_identity || G.gamma_failed) return 0;
    if (!G.gamma_program) {
        static const char *vs_src = "#version 310 es\nout highp vec2 uv;\n"
            "void main(){vec2 p=vec2(gl_VertexID&1,gl_VertexID>>1)*2.0;uv=vec2(p.x,1.0-p.y);gl_Position=vec4(p*2.0-1.0,0.0,1.0);}";
        static const char *fs_src = "#version 310 es\nprecision highp float;\nin highp vec2 uv;\n"
            "uniform highp sampler2D image;uniform highp sampler2D lut;layout(location=0)out vec4 color;\n"
            "float ramp(float v,int c){float x=clamp(v,0.0,1.0)*255.0;float i=floor(x);\n"
            " float a=texelFetch(lut,ivec2(int(i),0),0)[c],b=texelFetch(lut,ivec2(min(int(i)+1,255),0),0)[c];return mix(a,b,x-i);}\n"
            "void main(){vec4 c=texture(image,uv);color=vec4(ramp(c.r,0),ramp(c.g,1),ramp(c.b,2),1.0);}";
        GLuint prog = link_program(vs_src, fs_src);
        if (!prog) { G.gamma_failed = 1; LOGGL("gamma program failed: the ramp is not applied"); return 0; }
        G.gamma_program = prog;
        G.gamma_image_loc = glGetUniformLocation(prog, "image");
        G.gamma_lut_loc = glGetUniformLocation(prog, "lut");
        AUDIT_GL(gen_textures, "glGenTextures", 1, glGenTextures(1, &G.gamma_lut));
        bind_unit_texture(30, GL_TEXTURE_2D, G.gamma_lut);
        set_active_unit(30);
        AUDIT_GL(texture, "glTexStorage2D", 1024u, glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 256, 1));
        glGenSamplers(1, &G.gamma_sampler);
        glSamplerParameteri(G.gamma_sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glSamplerParameteri(G.gamma_sampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glSamplerParameteri(G.gamma_sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glSamplerParameteri(G.gamma_sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        G.gamma_serial = d->gamma_serial - 1;
    }
    bind_unit_texture(30, GL_TEXTURE_2D, G.gamma_lut);
    set_active_unit(30);
    if (G.sampler_unit[30]) { glBindSampler(30, 0); G.sampler_unit[30] = 0; }
    if (G.gamma_serial != d->gamma_serial) {
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        AUDIT_GL(upload, "glTexSubImage2D", 1024u, glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 1, GL_RGBA, GL_UNSIGNED_BYTE, d->gamma_lut));
        G.gamma_serial = d->gamma_serial;
    }
    bind_unit_texture(31, GL_TEXTURE_2D, bb->name);
    glBindSampler(31, G.gamma_sampler);
    G.sampler_unit[31] = G.gamma_sampler;
    AUDIT_GL(framebuffer, "glBindFramebuffer", 0, glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0));
    glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_POLYGON_OFFSET_FILL);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glViewport(x, y, w, h);
    AUDIT_GL(program, "glUseProgram", 0, glUseProgram(G.gamma_program));
    G.cur_program = G.gamma_program;
    glUniform1i(G.gamma_image_loc, 31);
    glUniform1i(G.gamma_lut_loc, 30);
    AUDIT_GL(draw, "glDrawArrays", 3, glDrawArrays(GL_TRIANGLES, 0, 3));
    glBindSampler(31, 0);
    G.sampler_unit[31] = 0;
    G.raster_valid = 0;
    gl_check("gamma");
    return 1;
}

/* The combat route overlay (h5r_route.c) over the fitted rect of the window. */
static void route_present(int32_t x, int32_t y, int32_t w, int32_t h, EGLint sw, EGLint sh)
{
    static h5r_route_block blocks[H5R_ROUTE_BLOCKS];
    unsigned n = h5r_route_blocks((float)w, (float)h, blocks, H5R_ROUTE_BLOCKS);
    if (!n || G.route_failed || sw <= 0 || sh <= 0) return;
    if (!G.route_program) {
        const h5r_lib_builtin *bv = &h5r_shader_library.builtins[H5R_BUILTIN_ROUTE_VS];
        const h5r_lib_builtin *bf = &h5r_shader_library.builtins[H5R_BUILTIN_ROUTE_PS];
        char *vt = h5r_gles_program_text(h5r_shader_library.text + bv->gles, "");
        char *ft = h5r_gles_program_text(h5r_shader_library.text + bf->gles, "");
        GLuint prog = link_program(vt, ft);
        free(vt);
        free(ft);
        if (!prog) { G.route_failed = 1; LOGGL("combat route program failed: no route overlay"); return; }
        G.route_program = prog;
    }
    /* fitted-image pixels (rows top-down) -> the window's clip space (rows up) */
    float fx = 2.0f / (float)sw, fy = 2.0f / (float)sh;
    AUDIT_GL(framebuffer, "glBindFramebuffer", 0, glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0));
    glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE); glDisable(GL_POLYGON_OFFSET_FILL); glEnable(GL_BLEND);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glViewport(0, 0, sw, sh);
    AUDIT_GL(program, "glUseProgram", 0, glUseProgram(G.route_program));
    G.cur_program = G.route_program;
    for (unsigned i = 0; i < n; ++i) {
        h5r_route_block *b = &blocks[i];
        b->xform[0][0] = fx; b->xform[0][1] = 0; b->xform[0][2] = fx * (float)x - 1.0f;
        b->xform[1][0] = 0; b->xform[1][1] = -fy; b->xform[1][2] = fy * (float)(y + h) - 1.0f;
        upload_block(0, b, sizeof *b);
        AUDIT_GL(draw, "glDrawArrays", (GLsizei)(6u * (unsigned)b->target[3]), glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(6u * (unsigned)b->target[3])));
    }
    G.raster_valid = 0;
    gl_check("combat route");
}

/* Probe the system driver without changing this start's renderer or loading Mesa. */
static int black_guard_vulkan_available(void)
{
    void *lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return 0;
    PFN_vkGetInstanceProcAddr get = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    PFN_vkCreateInstance create = get ? (PFN_vkCreateInstance)get(VK_NULL_HANDLE, "vkCreateInstance") : NULL;
    VkInstance instance = VK_NULL_HANDLE;
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    int available = 0;
    if (create && create(&info, NULL, &instance) == VK_SUCCESS) {
        PFN_vkEnumeratePhysicalDevices enumerate = (PFN_vkEnumeratePhysicalDevices)get(instance, "vkEnumeratePhysicalDevices");
        PFN_vkDestroyInstance destroy = (PFN_vkDestroyInstance)get(instance, "vkDestroyInstance");
        uint32_t count = 0;
        available = enumerate && enumerate(instance, &count, NULL) == VK_SUCCESS && count > 0;
        if (destroy) destroy(instance, NULL);
    }
    dlclose(lib);
    return available;
}

static void black_guard_switch(h5r_device *d)
{
    (void)d;
    G.black_guard.done = 1;
    LOGGL("black-frame guard: %d black samples with draws (frame %u)",
        G.black_guard.black_samples, d->frame);
    if (!black_guard_vulkan_available()) {
        LOGGL("black-frame guard: system Vulkan unavailable; keeping GLES");
        return;
    }
    /* Launcher choices are Java Properties under a cross-process Java file lock,
     * not SharedPreferences. The native host cannot safely update that store.
     * Persist the allowed edition-local marker for the next-start renderer decision. */
    const char *dir = void_data_dir();
    char path[1024];
    int n = dir ? snprintf(path, sizeof path, "%s/gles-black", dir) : -1;
    FILE *f = n > 0 && (size_t)n < sizeof path ? fopen(path, "w") : NULL;
    if (f) {
        int written = fputs("black-frame guard: Vulkan available; select Vulkan for this edition on next start\n", f) >= 0;
        int closed = fclose(f) == 0;
        if (written && closed)
            LOGGL("black-frame guard: Vulkan available; persisted %s (edition-local next-start request)", path);
        else LOGGL("black-frame guard: could not persist gles-black flag");
    } else LOGGL("black-frame guard: could not create gles-black flag: %s", strerror(errno));
}

static void gl_present(h5r_device *d)
{
    own_thread();
    h5r_flush_uploads();
    /* Cache bookkeeping stays on the renderer producer; GL calls use h5q. */
    static time_t cache_report_at;
    time_t cache_now = time(NULL);
    if (cache_now - cache_report_at >= 5) { h5pc_report(); cache_report_at = cache_now; }
    /* Present N waits for swap N-1 before this frame's fence replies, so the
     * swap stall is not buried in those replies and swap N stays in flight. */
    if (h5q_active) h5q_retire_open_swap();
    follow_window();
    h5r_image *shown = h5r_present_image(d);
    if (G.surface == EGL_NO_SURFACE || !shown || !shown->backend) {
        frames_close();
        AUDIT_GL(flush, "glFlush", 0, glFlush());
        void_blocking_begin();
        usleep(16000);
        void_blocking_end();
        gl_audit_frame(0);
        return;
    }
    EGLint sw = ANativeWindow_getWidth(G.window), sh = ANativeWindow_getHeight(G.window);
    gl_tex *bb = (gl_tex *)shown->backend;
    GLuint src = fbo_for(bb->name, GL_TEXTURE_2D, 0, 0, 0, 0);
    /* depth is not needed after the frame: tilers skip writing it back */
    if (d->auto_depth && d->auto_depth->has_gpu && shown == &d->backbuffer->img) {
        gl_tex *z = (gl_tex *)d->auto_depth->img.backend;
        GLuint with_depth = fbo_for(bb->name, GL_TEXTURE_2D, 0, 0, z->rb, z->samples == bb->samples ? bb->samples : 0);
        AUDIT_GL(framebuffer, "glBindFramebuffer", with_depth, glBindFramebuffer(GL_FRAMEBUFFER, with_depth));
        const GLenum discard = GL_DEPTH_STENCIL_ATTACHMENT;
        AUDIT_GL(invalidate, "glInvalidateFramebuffer", 0, glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &discard));
    }
    int32_t x, y, w, h;
    h5r_fit(bb->width, bb->height, (uint32_t)sw, (uint32_t)sh, &x, &y, &w, &h);
    AUDIT_GL(framebuffer, "glBindFramebuffer", src, glBindFramebuffer(GL_READ_FRAMEBUFFER, src));
    AUDIT_GL(framebuffer, "glBindFramebuffer", 0, glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0));
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    if (w != sw || h != sh) { glClearColor(0, 0, 0, 1); AUDIT_GL(clear, "glClear", 0, glClear(GL_COLOR_BUFFER_BIT)); }
    /* the image is stored top-down; the window's rows go up: flip once */
    if (!gamma_present(d, bb, x, y, w, h))
        AUDIT_GL(blit, "glBlitFramebuffer", 0, glBlitFramebuffer(0, 0, (GLint)bb->width, (GLint)bb->height, x, y + h, x + w, y, GL_COLOR_BUFFER_BIT,
            abs(w - (int32_t)bb->width) <= 1 && abs(h - (int32_t)bb->height) <= 1 ? GL_NEAREST : GL_LINEAR));
    route_present(x, y, w, h, sw, sh);
    int black = 0;
    if (h5r_gl_black_due(&G.black_guard, d->frame_draws) && d->frame_draws && w > 0 && h > 0) {
        gl_black_read args = { x, y, w, h, &black };
        if (h5q_active) {
            gl_black_read *p = h5q_begin(gl_black_read_run, sizeof *p);
            *p = args;
            h5q_end(p, 1);
        } else gl_black_read_run(&args);
    }
    int swap = d->pp[13] != 0x80000000u && void_port_vsync_paced();
    if (swap != G.swap_applied && eglSwapInterval(G.display, swap)) G.swap_applied = swap;
    frames_close();
    if (!(G.frame & 63)) buffers_trim();
    if (h5q_active) {
        /* Queues swap N and returns. Its EGL error is applied at present N+1. */
        AUDIT_GL_RESULT(EGLBoolean, swap, "eglSwapBuffers", 0, eglSwapBuffers(G.display, G.surface));
        gl_audit_frame(1);
        if (h5r_gl_black_present(&G.black_guard, d->frame_draws, black)) black_guard_switch(d);
    } else
    {
        void_blocking_begin();
        EGLBoolean swapped = AUDIT_GL_RESULT(EGLBoolean, swap, "eglSwapBuffers", 0, eglSwapBuffers(G.display, G.surface));
        void_blocking_end();
        if (swapped) {
            h5r_renderer_presented();
            if (h5r_gl_black_present(&G.black_guard, d->frame_draws, black)) black_guard_switch(d);
        }
        else if (eglGetError() == EGL_CONTEXT_LOST) h5r_renderer_failed(1, "eglSwapBuffers: EGL_CONTEXT_LOST");
        gl_audit_frame(swapped);
    }
    G.cur_fbo = (GLuint)-1;
    G.raster_valid = 0;
    gl_check("present");
}

/* ------------------------------------------------------------- queries */
static void *gl_query_create(h5r_device *d, uint32_t type)
{
    (void)d;
    own_thread();
    gl_query *q = (gl_query *)calloc(1, sizeof *q);
    q->type = type;
    if (h5q_active && type == 8) q->event = h5q_event_new();
    if (type == 9) glGenQueries(1, &q->name);
    return q;
}

static void gl_query_issue(h5r_device *d, h5r_query *hq, uint32_t flags)
{
    gl_query *q = (gl_query *)hq->backend;
    if (!q) return;
    own_thread();
    if (q->type == 8) {
        if (flags & 1u) {
            if (q->event) {
                h5q_event_issue(q->event);
                ++d->query_event_flushes;
                G.occlusion_needs_flush = 0;
                q->ended = 1;
                return;
            }
            if (q->fence) glDeleteSync(q->fence);
            q->fence = AUDIT_GL_RESULT(GLsync, fence, "glFenceSync", 0, glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0));
            AUDIT_GL(flush, "glFlush", 0, glFlush());
            ++d->query_event_flushes;
            G.occlusion_needs_flush = 0;
            q->ended = 1;
        }
        return;
    }
    if (flags & 2u) {
        if (q->active) AUDIT_GL(query_end, "glEndQuery", 0, glEndQuery(GL_ANY_SAMPLES_PASSED_CONSERVATIVE));
        AUDIT_GL(query_begin, "glBeginQuery", 0, glBeginQuery(GL_ANY_SAMPLES_PASSED_CONSERVATIVE, q->name));
        q->active = 1;
        q->ended = 0;
    }
    if ((flags & 1u) && q->active) {
        AUDIT_GL(query_end, "glEndQuery", 0, glEndQuery(GL_ANY_SAMPLES_PASSED_CONSERVATIVE));
        G.occlusion_needs_flush = 1;
        q->active = 0;
        q->ended = 1;
    }
}

static int gl_query_result(h5r_device *d, h5r_query *hq, uint32_t *value)
{
    gl_query *q = (gl_query *)hq->backend;
    if (!q || !q->ended) { *value = q && q->type == 8 ? 1u : d->st.viewport[2] * d->st.viewport[3]; return 1; }
    own_thread();
    if (q->type == 8) {
        if (q->event) {
            if (!h5q_event_ready(q->event)) return 0;
            *value = 1;
            return 1;
        }
        if (q->fence) {
            /* The fence was submitted at Issue(END). */
            GLenum r = AUDIT_GL_RESULT(GLenum, wait, "glClientWaitSync", 0, glClientWaitSync(q->fence, 0, 0));
            if (r == GL_TIMEOUT_EXPIRED) return 0;
        }
        *value = 1;
        return 1;
    }
    GLuint ready = 0, any = 0;
    AUDIT_GL(query_read, "glGetQueryObjectuiv", 0, glGetQueryObjectuiv(q->name, GL_QUERY_RESULT_AVAILABLE, &ready));
    if (!ready) {
        /* Submit all newly ended queries once. A later END can need another
         * submit even in the same frame if the game waits before Present. */
        if (G.occlusion_needs_flush) {
            AUDIT_GL(flush, "glFlush", 0, glFlush());
            G.occlusion_needs_flush = 0;
            ++d->query_poll_flushes;
        }
        return 0;
    }
    AUDIT_GL(query_read, "glGetQueryObjectuiv", 0, glGetQueryObjectuiv(q->name, GL_QUERY_RESULT, &any));
    /* GLES reports only "any samples": the viewport's pixel count stands for visible */
    *value = any ? d->st.viewport[2] * d->st.viewport[3] : 0;
    return 1;
}

static void gl_query_destroy(h5r_device *d, h5r_query *hq)
{
    (void)d;
    gl_query *q = (gl_query *)hq->backend;
    if (!q) return;
    own_thread();
    if (q->active) AUDIT_GL(query_end, "glEndQuery", 0, glEndQuery(GL_ANY_SAMPLES_PASSED_CONSERVATIVE));
    if (q->name) glDeleteQueries(1, &q->name);
    if (q->fence) glDeleteSync(q->fence);
    h5q_event_destroy(q->event);
    free(q);
    hq->backend = NULL;
}

static void gl_backbuffer(h5r_device *d)
{
    (void)d;
    G.cur_fbo = (GLuint)-1;
    G.raster_valid = 0;
}

/* ------------------------------------------------------------- scene filters */
/* The Direct3D 9 layer's filter programs (d3d9_filter.c) from the shader library's builtins. */
static GLuint filter_program(int kind)
{
    if (G.filter_program[kind] || G.filter_failed[kind]) return G.filter_program[kind];
    static const int ps[3] = { H5R_BUILTIN_FILTER_CUBIC, H5R_BUILTIN_FILTER_EASU, H5R_BUILTIN_FILTER_RCAS };
    const h5r_lib_builtin *bv = h5r_shader_library.builtins ? &h5r_shader_library.builtins[H5R_BUILTIN_FILTER_VS] : NULL;
    const h5r_lib_builtin *bf = h5r_shader_library.builtins ? &h5r_shader_library.builtins[ps[kind]] : NULL;
    GLuint prog = 0;
    if (bv && bf && bv->gles != 0xFFFFFFFFu && bf->gles != 0xFFFFFFFFu) {
        char *vt = h5r_gles_program_text(h5r_shader_library.text + bv->gles, "");
        char *ft = h5r_gles_program_text(h5r_shader_library.text + bf->gles, "");
        prog = link_program(vt, ft);
        free(vt);
        free(ft);
    }
    if (!prog) { G.filter_failed[kind] = 1; LOGGL("scene filter program %d failed: the scene is scaled bilinearly", kind); return 0; }
    G.filter_loc[kind][0] = glGetUniformLocation(prog, "image");
    G.filter_loc[kind][1] = glGetUniformLocation(prog, "target");
    G.filter_loc[kind][2] = glGetUniformLocation(prog, "sharp");
    return G.filter_program[kind] = prog;
}

static int filter_pass(h5r_device *d, gl_tex *src, h5r_image *dst, int kind, float con)
{
    h5r_target t = { dst, 0, 0 };
    uint32_t w, h;
    GLuint fbo = target_fbo(&t, NULL, &w, &h);
    if (G.cur_fbo != fbo) { AUDIT_GL(framebuffer, "glBindFramebuffer", fbo, glBindFramebuffer(GL_FRAMEBUFFER, fbo)); G.cur_fbo = fbo; ++d->frame_passes; }
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return 0;
    if (!G.filter_sampler) {
        glGenSamplers(1, &G.filter_sampler);
        glSamplerParameteri(G.filter_sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glSamplerParameteri(G.filter_sampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glSamplerParameteri(G.filter_sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glSamplerParameteri(G.filter_sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    bind_unit_texture(31, GL_TEXTURE_2D, src->name);
    glBindSampler(31, G.filter_sampler);
    G.sampler_unit[31] = G.filter_sampler;
    glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_POLYGON_OFFSET_FILL);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glViewport(0, 0, (GLsizei)w, (GLsizei)h);
    AUDIT_GL(program, "glUseProgram", 0, glUseProgram(G.filter_program[kind]));
    G.cur_program = G.filter_program[kind];
    glUniform1i(G.filter_loc[kind][0], 31);
    glUniform2f(G.filter_loc[kind][1], (float)w, (float)h);
    glUniform1f(G.filter_loc[kind][2], con);
    AUDIT_GL(draw, "glDrawArrays", 4, glDrawArrays(GL_TRIANGLE_STRIP, 0, 4));
    glBindSampler(31, 0);
    G.sampler_unit[31] = 0;
    return 1;
}

static int gl_filter(h5r_device *d, h5r_image *src, h5r_image *dst, h5r_image *tmp, int mode, float con)
{
    own_thread();
    h5r_image_flush_uploads(src);
    h5r_image_flush_uploads(dst);
    if (tmp) h5r_image_flush_uploads(tmp);
    gl_tex *s = (gl_tex *)src->backend, *t = (gl_tex *)dst->backend, *m = tmp ? (gl_tex *)tmp->backend : NULL;
    if (!s || !t || s->depth || t->depth || s->compressed || (mode != 1 && mode != 2)) return 0;
    int kind = mode == 1 ? 0 : 1;
    if (!filter_program(kind)) return 0;
    int rcas = kind == 1 && m && filter_program(2);
    int ok = filter_pass(d, s, rcas ? tmp : dst, kind, con);
    if (ok && rcas) ok = filter_pass(d, m, dst, 2, con);
    G.raster_valid = 0;
    gl_check("scene filter");
    return ok;
}

static void gl_mem_report(h5r_device *d, char *out, size_t cap)
{
    (void)d;
    unsigned stages = 0, programs = 0, copies = 0;
    for (int b = 0; b < 256; ++b) {
        for (gl_stage *s = G.stages[b]; s; s = s->next) ++stages;
        for (gl_program *p = G.programs[b]; p; p = p->next) ++programs;
    }
    for (gl_buf *g = G.copies; g; g = g->next_copies) ++copies;
    snprintf(out, cap, "GL: %u programs of %u stages, %d samplers, %d framebuffers, %u buffers with copies, rings %u MiB",
        programs, stages, G.sampler_count, G.fbo_count, copies, (G.uniforms.size + G.stream.size + G.ib.size) >> 20);
}

static void gl_finish(h5r_device *d)
{
    (void)d;
    own_thread();
    h5r_flush_uploads();
    AUDIT_GL(finish, "glFinish", 0, glFinish());
}

const h5r_backend h5r_gles_backend = {
    "OpenGL ES", gl_init, gl_shutdown, gl_image_create, gl_image_destroy, gl_image_upload, gl_image_mips, gl_image_read,
    gl_buffer_create, gl_buffer_write, gl_buffer_destroy, gl_clear, gl_draw, gl_blit, gl_fill, gl_filter, gl_present,
    gl_query_create, gl_query_issue, gl_query_result, gl_query_destroy, gl_backbuffer, gl_mem_report,
    NULL,                         /* depth_copy: blits copy single-sample depth; a multisampled one cannot be read */
    gl_finish,
    gl_try_image_upload_guest,
};
