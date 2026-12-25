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
#include "h5r_gather.h"
#include "h5r_spec.h"
#include "h5r_gl_black_guard.h"
#include "h5r_gl_pass.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <dlfcn.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <android/native_window.h>
#include <errno.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

void *void_android_window_current(uint32_t *serial, int wait);
void void_android_window_ack(uint32_t serial);
void *void_android_window_acquire(uint32_t *serial);
extern void void_android_display_presented(uint32_t serial, int w, int h) __attribute__((weak));
extern int void_android_window_size_due(uint32_t serial) __attribute__((weak));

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
    int left_dead;                /* a Discard depth whose contents were dropped when another one was set */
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

/* Both backends use the same CPU discovery/split policy. The chosen backend
 * alone owns its submit thread; these helpers do not change HyperOS policy. */
void h5r_submit_pin(const cpu_set_t *creator) { gles_pin_submit(creator); }
int h5r_submit_split(const cpu_set_t *creator, cpu_set_t *game, cpu_set_t *worker)
{
    int split = gles_split_submit(creator);
    if (split) { *game = h5r_split_game; *worker = h5r_split_worker; }
    h5r_split_on = 0;
    return split;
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

/* The same 16 points without a wait: they are copied to a picture of 4 x 4 pixels, and that is read at a later present,
 * when its fence is done. On a tiler a read of the window drains the whole queue (Mali-T830: 80 ms, every 15th
 * frame). One sample is under way at most. Runs on the context owner; the answer is taken at a later present:
 * 0 or 1, black; -1, none yet; -2, this driver does not copy the window, so the frame has to wait as before. */
typedef struct gl_black_probe { int x, y, w, h, start, stop; } gl_black_probe;
static _Atomic int gl_black_late = -1;
static void gl_black_probe_run(void *data)
{
    static struct { GLuint fb, color; GLsync fence; int failed; } probe;
    const gl_black_probe *p = data;
    GLint draw, read, color, pbo, pack[4];
    static const GLenum names[] = { GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS, GL_PACK_SKIP_PIXELS };
    if (probe.failed) return;
    if (probe.fence) {
        GLenum state = p->stop ? GL_WAIT_FAILED : glClientWaitSync(probe.fence, 0, 0);
        if (state == GL_TIMEOUT_EXPIRED) return;
        glDeleteSync(probe.fence);
        probe.fence = NULL;
        if (state != GL_WAIT_FAILED) {
            uint8_t pixels[16][4];
            memset(pixels, 255, sizeof pixels); /* Failed reads cannot look black. */
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
            glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pbo);
            for (int i = 0; i < 4; ++i) glGetIntegerv(names[i], &pack[i]);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, probe.fb);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            for (int i = 0; i < 4; ++i) glPixelStorei(names[i], i ? 0 : 1);
            glReadPixels(0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
            atomic_store(&gl_black_late, glGetError() == GL_NO_ERROR && h5r_gl_pixels_black(pixels));
            for (int i = 0; i < 4; ++i) glPixelStorei(names[i], pack[i]);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pbo);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read);
        }
    }
    if (p->stop) {
        if (probe.fb) glDeleteFramebuffers(1, &probe.fb);
        if (probe.color) glDeleteRenderbuffers(1, &probe.color);
        probe.fb = probe.color = 0;
        return;
    }
    if (!p->start) return;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    if (!probe.fb) {
        glGetIntegerv(GL_RENDERBUFFER_BINDING, &color);
        glGenFramebuffers(1, &probe.fb);
        glGenRenderbuffers(1, &probe.color);
        glBindRenderbuffer(GL_RENDERBUFFER, probe.color);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 4, 4);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, probe.fb);
        glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, probe.color);
        glBindRenderbuffer(GL_RENDERBUFFER, (GLuint)color);
        probe.failed = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE;
    }
    if (!probe.failed) {
        GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
        GLint read_buffer;
        for (int i = 0; i < 8 && glGetError() != GL_NO_ERROR; ++i) {} /* not ours */
        if (scissor) glDisable(GL_SCISSOR_TEST);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, probe.fb);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        glGetIntegerv(GL_READ_BUFFER, &read_buffer);
        glReadBuffer(GL_BACK);
        for (int row = 0; row < 4; ++row) for (int col = 0; col < 4; ++col) {
            int x = p->x + (int)((int64_t)(p->w - 1) * (3 + 8 * col) / 30);
            int y = p->y + (int)((int64_t)(p->h - 1) * (3 + 8 * row) / 30);
            glBlitFramebuffer(x, y, x + 1, y + 1, col, row, col + 1, row + 1, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
        glReadBuffer((GLenum)read_buffer);
        if (scissor) glEnable(GL_SCISSOR_TEST);
        probe.failed = glGetError() != GL_NO_ERROR;
        if (!probe.failed) probe.fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    }
    if (probe.failed) atomic_store(&gl_black_late, -2);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read);
}

#include "h5r_dxt_parallel.h"
/* Apply only to the generated queue's private immutable DXT payload. Ordinary
 * guest-facing converters retain their existing threading/ownership contract. */
#define d3d_format_convert(f,s,w,h,p,o,z,r) h5r_dxt_convert(f,s,w,h,p,o,z,r,&h5q_creator_mask)
#include "h5r_gles_timing.h" /* Raw driver callbacks, before the GL queue macros. */
/* Run on the context owner, before the submission header aliases GL calls.
 * One packet per new FBO in verbose mode; no synchronous producer reply. */
typedef struct gl_pass_samples { GLuint fbo, color, depth; GLsizei requested; } gl_pass_samples;
static void gl_pass_samples_run(void *data)
{
    const gl_pass_samples *p = data;
    GLint color = 0, depth = 0, raster = 0, previous = 0;
    if (p->color && p->requested)
        glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
            GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_SAMPLES_EXT, &color);
    if (p->depth) {
        glGetIntegerv(GL_RENDERBUFFER_BINDING, &previous);
        glBindRenderbuffer(GL_RENDERBUFFER, p->depth);
        glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_SAMPLES, &depth);
        glBindRenderbuffer(GL_RENDERBUFFER, (GLuint)previous);
    }
    glGetIntegerv(GL_SAMPLES, &raster);
    LOGGL("attachment-samples fbo=%u color=%u depth=%u requested=%d actual-color=%d actual-depth=%d raster=%d (0 means single-sample)",
        p->fbo, p->color, p->depth, p->requested, color, depth, raster);
}

#include "h5r_gles_slots.h" /* Raw EGL calls of the context owner, before the GL queue macros. */
#include "h5r_gles_submit.h"
#undef d3d_format_convert
/* Include after the proxies: renderer code runs on the producer; every GL
 * operation, including binary upload/download, must reach the context owner. */
#include "h5r_gl_program_cache.h"
#include "h5r_pool_verdict.h"
const char *void_build_id(void); /* android/host/perf_diag.c */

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
    struct { uint64_t generation, epoch; uint32_t offset, size; } constants[2];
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
    uint32_t turn[RING_CHUNKS];        /* a new number whenever the ring enters the chunk; 0 before the first time */
    uint8_t *ptr;
    GLsync fence[RING_CHUNKS];
    uint64_t fence_frame[RING_CHUNKS]; /* last draw frame when the worker leaves a chunk */
    uint64_t leave_frame;              /* the frame that left a chunk last, and how many it has left (ring_left) */
    uint32_t leaves, fenced;           /* fenced: a bit for each left chunk that has a fence behind it */
    uint8_t cover[RING_CHUNKS];        /* the chunk whose fence covers the last draw that read a left chunk */
} gl_ring;

/* Vertices and indices of kept gathered draws (h5r_gather.h) that stay on the GPU from frame to frame. A chunk is
 * filled once; it is emptied as a whole when no pending frame reads it, and its number changes with that. */
enum { KEPT_CHUNKS = 4, KEPT_CHUNK = 2u << 20 };
typedef struct gl_kept {
    gl_ring ring;
    uint32_t serial[KEPT_CHUNKS];
    uint64_t used[KEPT_CHUNKS];   /* last draw frame that reads the chunk */
    int enabled, evict;           /* evict: the chunk to empty next, no longer read; -1 none */
} gl_kept;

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
        int filter_ok;
    } fbos[64];
    h5r_fb_tex_ms_fn fb_tex_ms;   /* the swap chain's multisampling (GL_EXT_multisampled_render_to_texture) */
    h5r_rb_ms_fn rb_ms;
    int fbo_count;
    gl_ring uniforms, stream;
    gl_kept kept;
    int twice;                    /* a list drawn in two passes of a frame: one copy of its vertices (ring_vertices) */
    int base_vertex;              /* streamed vertices start at a multiple of their stride and are drawn with a base vertex */
    uint8_t last_block[4][4096];
    uint32_t last_block_size[4];
    uint64_t uniform_epoch;
    gl_program *constant_bound[2];
    int constant_cache;
    int early_depth_discard;
    int target_load_new;          /* texture targets: no store of dead depth, no load of colour a quad replaces */
    int discard_reused;           /* such a depth was used again without a clear: keep them all */
    int color_fresh;              /* no colour written since bind_targets bound the framebuffer */
    int filter_fbo_check_every_pass;
    struct {
        h5r_gl_pass rows[128], current;
        GLuint read;
        unsigned count, dropped, binds, read_switches, blits, reads, flushes;
        unsigned early_discards, skipped_reopens;
        unsigned released_depth, replaced_depth, replaced_color;
        int active;
    } pass;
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
    GLuint filter_program[4], filter_sampler;
    GLint filter_loc[4][3];       /* image, target, sharp */
    int filter_failed[4];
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
int h5r_gles_geometry_sample;
static h5r_geometry_policy gles_geometry;
static h5r_geometry_frame gles_geometry_producer;
static unsigned gles_geometry_write, gles_geometry_read;
static uint64_t gles_geometry_serial;
static uint64_t gles_geometry_process_at; /* CPU time of the process when the measured frame began */
static unsigned gles_geometry_restart;   /* the next measured frame has no measured predecessor */
static int gles_loading_gather;          /* 0: the marker loading-gather-original, the choice as before */
static int gles_verdict_kept;            /* what pool-verdict.txt says: -1 not read yet */
static struct { uint32_t sparse, first, first_sparse, first_draws; } gles_loading; /* sparse draws of this frame; the first frame with any since the last loading picture */

uint64_t h5r_gles_geometry_cpu_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

static uint64_t gles_geometry_process_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

static void gles_geometry_log(const char *reason)
{
    const h5r_geometry_policy *p = &gles_geometry;
    char text[400] = "";
    if (p->mode[0].frames) h5r_geometry_text(p, text, sizeof text);
    LOGGL("indexed pool policy: %s (%s)%s", p->selected ? "gather" : "resident", reason, text);
}

static int gles_pool_marker(const char *name)
{
    char path[1024];
    const char *dir = void_data_dir();
    int len = dir ? snprintf(path, sizeof path, "%s/%s", dir, name) : -1;
    return len > 0 && (size_t)len < sizeof path && access(path, F_OK) == 0;
}

/* 1: a draw from the user-geometry pool copies the written pages it reads (h5r_draw.c flush_streams); 0: every
 * written page before each draw. Only with persistently mapped buffers, where a copy is a memcpy: without them
 * every copied run maps and unmaps the buffer. Marker gles-pool-upload-original: as before. */
int h5r_gles_pool_ranges;

static void gles_geometry_init(void)
{
    unsigned loading = gles_geometry.loading, held = gles_geometry.held; /* a device made anew while a map loads */
    int map = gles_geometry.map;
    h5r_geometry_init(&gles_geometry, gles_pool_marker("gles-pool-resident"), gles_pool_marker("gles-pool-gather"));
    gles_geometry.loading = loading;
    gles_geometry.held = held ? H5R_GEOMETRY_HOLD : 0;
    gles_geometry.map = map;
    gles_geometry.verdicts = !gles_pool_marker("gles-pool-verdict-original"); /* the marker: a map begins with the menu's choice, as before */
    if (!map) gles_verdict_kept = -1;
    gles_geometry.cpu_votes = !gles_pool_marker("gles-pool-time-only"); /* the marker: votes by frame time alone, as before */
    gles_geometry.quick = !gles_pool_marker("gles-pool-trial-original"); /* the marker: a hitch ends a trial, four pairs decide */
    memset(&gles_geometry_producer, 0, sizeof gles_geometry_producer);
    h5gl_geometry_dirty = 0;
    h5q_geometry_draw_kind = h5q_geometry_draw_span = 0;
    gles_geometry_write = gles_geometry_read = 0;
    gles_geometry_serial = 0;
    gles_geometry_restart = 1;
    if (h5q_active) {
        void *p = h5q_begin(h5q_geometry_reset_worker, 0);
        /* Device creation is rare. Drain old mailboxes before their slot and
         * generation numbers are reused by the new producer policy. */
        h5q_end(p, 1);
    } else h5q_geometry_reset_worker(NULL);
    h5r_gles_geometry_sample = 0;
    h5r_gles_compact_pool = h5r_geometry_gather(&gles_geometry);
    if (gles_geometry.override_mode >= 0) gles_geometry_log("marker override; unmeasured");
}

static void gles_constant_cache_reset(void)
{
    ++G.uniform_epoch;
    memset(G.constant_bound, 0, sizeof G.constant_bound);
    memset(G.last_block_size, 0, sizeof G.last_block_size);
}

void h5r_gles_device_created(h5r_device *d)
{
    /* The context and its immutable programs/samplers survive D3D devices.
     * Device generations and gamma serials do not. Keep ring/fence lifetimes
     * and the real VAO enable mask, but force device-dependent bindings. */
    gles_constant_cache_reset();
    G.gamma_serial = d->gamma_serial - 1;
    G.cur_program = G.cur_fbo = G.cur_ebo = (GLuint)-1;
    G.raster_valid = 0;
    G.occlusion_needs_flush = 0;
    G.vsync_window_start = 0; G.vsync_unreliable = 0;
    for (unsigned i = 0; i < 16; ++i) G.attr[i].buf = (GLuint)-1;
    for (unsigned i = 0; i < 32; ++i) G.tex_unit[i] = G.sampler_unit[i] = (GLuint)-1;
    if (h5q_active) {
        void *p = h5q_begin(h5q_device_reset_worker, 0);
        h5q_end(p, 0);
    } else h5q_device_reset_worker(NULL);
    gles_geometry_init();
}

/* Producer thread: the verdict of a trial on a map outlives the process (h5r_pool_verdict.h). The folder and the driver's
 * mark do not change after the context was made. */
static void gles_verdict_load(void)
{
    if (!gles_geometry.verdicts || gles_verdict_kept >= 0 || !h5pc.enabled) return;
    gles_verdict_kept = h5r_pool_verdict_read(h5pc.dir, void_build_id(), h5pc.driver.a ^ h5pc.driver.b);
    if (!gles_geometry.map) gles_geometry.map = gles_verdict_kept;
}

static void gles_verdict_store(void)
{
    if (!gles_geometry.map || gles_geometry.map == gles_verdict_kept || !h5pc.enabled) return;
    if (h5r_pool_verdict_write(h5pc.dir, void_build_id(), h5pc.driver.a ^ h5pc.driver.b, gles_geometry.map)) gles_verdict_kept = gles_geometry.map;
}

/* Producer thread, at each present: a loading screen and the first frames after it are gathered. */
static void gles_loading_frame(const h5r_device *d)
{
    if (gles_loading_gather) {
        unsigned count = void_session_loading_count();
        if (count != gles_geometry.loading) gles_loading.first_sparse = 0;
        else if (gles_loading.sparse && !gles_loading.first_sparse) {
            gles_loading.first = d->frame;
            gles_loading.first_sparse = gles_loading.sparse;
            gles_loading.first_draws = d->frame_draws;
        }
        gles_geometry.on_map = void_session_on_map();
        if (gles_geometry.held) gles_verdict_load();
        if (h5r_geometry_hold(&gles_geometry, h5r_now_ns(), count, void_session_between_screens(), gles_loading.sparse))
            LOGGL("loading: gather held; first frame drawn after the loading picture: %u, %u sparse draws of %u; let go after frame %u; on a map %d, its last verdict %s, now %s",
                gles_loading.first, gles_loading.first_sparse, gles_loading.first_draws, d->frame, gles_geometry.on_map,
                gles_geometry.map == 2 ? "gather" : gles_geometry.map ? "resident" : "none", gles_geometry.selected ? "gather" : "resident");
    }
    gles_loading.sparse = 0;
}

static void gles_geometry_frame(uint32_t workload)
{
    uint64_t now = h5r_now_ns();
    /* Only the producer advances slots. The worker publishes the payload with
     * release; acquire below is its sole reader. Never wait for measurements. */
    while (gles_geometry_read != gles_geometry_write) {
        h5q_geometry_slot *slot = &h5q_geometry_slots[gles_geometry_read % 8];
        if (!atomic_load_explicit(&slot->ready, memory_order_acquire)) break;
        unsigned decisions = gles_geometry.decisions;
        h5r_geometry_observe(&gles_geometry, &slot->frame, now);
        atomic_store_explicit(&slot->ready, 0, memory_order_release);
        ++gles_geometry_read;
        if (gles_geometry.decisions != decisions) { gles_geometry_log(h5r_geometry_reason(&gles_geometry)); gles_verdict_store(); }
    }
    if (h5r_gles_geometry_sample) {
        h5q_geometry_end args = {0};
        if (gles_geometry_write - gles_geometry_read < 8)
            args.slot = &h5q_geometry_slots[gles_geometry_write++ % 8];
        args.producer = gles_geometry_producer;
        args.producer.invalid |= h5gl_geometry_dirty;
        args.producer.workload = workload;
        args.producer.process_ns = gles_geometry_process_ns() - gles_geometry_process_at;
        args.serial = ++gles_geometry_serial;
        args.restart = gles_geometry_restart;
        if (h5q_active) {
            h5q_geometry_end *p = h5q_begin(h5q_geometry_run_end, sizeof *p);
            *p = args;
            h5q_end(p, 0);
            h5q_publish();
        } else h5q_geometry_run_end(&args);
    }
    gles_geometry_restart = !h5r_gles_geometry_sample;
    h5r_gles_geometry_sample = h5r_geometry_begin(&gles_geometry, now, workload);
    h5r_gles_compact_pool = h5r_geometry_gather(&gles_geometry);
    memset(&gles_geometry_producer, 0, sizeof gles_geometry_producer);
    h5gl_geometry_dirty = 0;
    if (h5r_gles_geometry_sample) gles_geometry_process_at = gles_geometry_process_ns();
    gles_geometry_producer.generation = gles_geometry.generation;
    gles_geometry_producer.gather = h5r_gles_compact_pool;
}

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
    X(mipmap) X(flush) X(finish) X(texture_upload)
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

static void gl_pass_barrier(enum gl_audit_op op);

#define AUDIT_GL(op, name, amount, call) do { \
    gl_audit_span *span = gl_audit.frames ? gl_audit_begin(GL_AUDIT_##op, name, __LINE__, amount) : NULL; \
    if (void_verbose && (GL_AUDIT_##op == GL_AUDIT_flush || GL_AUDIT_##op == GL_AUDIT_finish)) gl_pass_barrier(GL_AUDIT_##op); \
    call; \
    if (span) span->end_ns = gl_audit_now(); \
} while (0)
#define AUDIT_GL_RESULT(type, op, name, amount, call) ({ \
    gl_audit_span *span = gl_audit.frames ? gl_audit_begin(GL_AUDIT_##op, name, __LINE__, amount) : NULL; \
    type result = (call); \
    if (span) span->end_ns = gl_audit_now(); \
    result; \
})

static void gl_pass_end(void)
{
    if (!G.pass.active) return;
    if (G.pass.count < 128) G.pass.rows[G.pass.count++] = G.pass.current;
    else ++G.pass.dropped;
    G.pass.active = 0;
}

static void gl_pass_begin(GLuint fbo, const char *reason)
{
    if (!void_verbose) return;
    if (G.pass.active && G.pass.current.fbo == fbo) return;
    gl_pass_end();
    h5r_gl_pass_begin(&G.pass.current, fbo, reason);
    G.pass.active = 1;
}

static void gl_pass_barrier(enum gl_audit_op op)
{
    ++G.pass.flushes;
    if (!G.pass.active) return;
    GLuint fbo = G.pass.current.fbo;
    gl_pass_end();
    gl_pass_begin(fbo, op == GL_AUDIT_flush ? "after-flush" : "after-finish");
}

static void gl_pass_bind(GLenum target, GLuint fbo)
{
    if (void_verbose) {
        ++G.pass.binds;
        if (target != GL_DRAW_FRAMEBUFFER && G.pass.read != fbo) {
            ++G.pass.read_switches;
            G.pass.read = fbo;
        }
        if (target != GL_READ_FRAMEBUFFER) gl_pass_begin(fbo, "bind");
    }
    glBindFramebuffer(target, fbo);
}
#undef glBindFramebuffer
#define glBindFramebuffer gl_pass_bind

static void gl_pass_discard(uint32_t mask)
{
    GLenum attachments[3];
    GLsizei count = 0;
    if (mask & 1) attachments[count++] = GL_COLOR_ATTACHMENT0;
    if (mask & 2) attachments[count++] = GL_DEPTH_ATTACHMENT;
    if (mask & 4) attachments[count++] = GL_STENCIL_ATTACHMENT;
    if (!count) return;
    AUDIT_GL(invalidate, "glInvalidateFramebuffer", 0, glInvalidateFramebuffer(GL_FRAMEBUFFER, count, attachments));
    if (void_verbose && G.pass.active) h5r_gl_pass_invalidate(&G.pass.current, mask);
}

static void gl_pass_report(void)
{
    if (!void_verbose) return;
    gl_pass_end();
    if (G.frame < 8 || !(G.frame % 120)) {
        LOGGL("attachment-frame %llu passes=%u dropped=%u binds=%u read-switches=%u blits=%u reads=%u flushes=%u early-discard=%u skipped-reopen=%u released-depth=%u replaced-depth=%u replaced-colour=%u; masks C=1 D=2 S=4; loads/stores/implicit-resolves are conservative opportunities, not hardware counts",
            (unsigned long long)G.frame, G.pass.count + G.pass.dropped, G.pass.dropped,
            G.pass.binds, G.pass.read_switches, G.pass.blits, G.pass.reads, G.pass.flushes,
            G.pass.early_discards, G.pass.skipped_reopens,
            G.pass.released_depth, G.pass.replaced_depth, G.pass.replaced_color);
        for (unsigned n = 0; n < G.pass.count; ++n) {
            const h5r_gl_pass *p = &G.pass.rows[n];
            uint32_t mask = !p->fbo || p->fbo == G.read_fbo ? 1u : 0u;
            GLuint color = 0, depth = 0;
            GLsizei samples = 0;
            for (int i = 0; i < G.fbo_count; ++i) if (G.fbos[i].fbo == p->fbo) {
                color = G.fbos[i].color; depth = G.fbos[i].depth_rb; samples = G.fbos[i].samples;
                mask = (color ? 1u : 0u) | (depth ? 6u : 0u);
                break;
            }
            LOGGL("attachment-pass %llu/%u fbo=%u color=%u depth=%u requested=%d load-possible=%u store-possible=%u implicit-resolve-possible=%u invalid-end=%u full-replaced=%u draws=%u clears=%u invalidates=%u reason=%s",
                (unsigned long long)G.frame, n, p->fbo, color, depth, samples,
                h5r_gl_pass_loads(p, mask), h5r_gl_pass_stores(p, mask),
                samples > 0 && color && !(p->invalid & 1), p->invalid, p->killed_at_start,
                p->draws, p->clears, p->invalidates, p->reason);
        }
    }
    GLuint read = G.pass.read;
    memset(&G.pass, 0, sizeof G.pass);
    G.pass.read = read;
}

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
        atomic_store(&gl_slots_new_surface, 1);
    } else eglMakeCurrent(G.display, G.pbuffer, G.pbuffer, G.context);
    void_android_window_ack(serial);
    G.cur_fbo = (GLuint)-1;
    h5r_pace_reset();
    h5r_slots_reset();
    return G.surface != EGL_NO_SURFACE;
}

static void follow_window(void)
{
    uint32_t serial = 0;
    void *current = void_android_window_current(&serial, 0);
    if (serial != G.window_serial || (current != NULL) != (G.window != NULL)) make_surface();
}

/* Keep context migration's spills and reply path off the ordinary draw. */
static void __attribute__((noinline, cold)) move_context(pid_t self)
{
    static int logged;
    if (logged++ < 5) LOGGL("Direct3D called from thread %d (the context is on %d): context moved", (int)self, (int)G.thread);
    if (eglMakeCurrent(G.display, G.surface != EGL_NO_SURFACE ? G.surface : G.pbuffer,
            G.surface != EGL_NO_SURFACE ? G.surface : G.pbuffer, G.context)) G.thread = self;
}

/* GL needs its context on this thread; the guest calls Direct3D from its main thread. */
static void own_thread(void)
{
    pid_t self = gettid();
    if (self != G.thread) move_context(self);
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

static uint32_t ring_turns;        /* of all rings, also of those made again */

static int ring_create(gl_ring *r, GLenum target, uint32_t chunk_size, uint32_t chunks, uint32_t align)
{
    memset(r, 0, sizeof *r);
    r->turn[0] = ++ring_turns;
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

/* With the worker a left chunk is free when its frame is done. One frame can need more than the whole ring: while a
 * map loads the game draws it 100 times without a present. glFinish for every chunk then left the GPU without work
 * each time. So from the RING_FENCE_FROM-th chunk a frame leaves, each gets a fence, and the reuse waits for the
 * first fence behind the chunk's last reader while the later work stays queued. A draw may read a chunk that is left
 * already (ring_vertices); `cover` then names the chunk that was open at that draw. Ordinary frames leave fewer
 * chunks and get no fence. */
enum { RING_FENCE_FROM = 3 };
static int ring_fences;                 /* 0: the marker gles-ring-finish-original */
static struct { uint64_t frame, ns; unsigned waits, finishes, frames; } ring_waits;

static uint32_t ring_number(const gl_ring *r) { return r == &G.stream ? 0u : r == &G.uniforms ? 1u : UINT32_MAX; }

static void ring_waited(uint64_t ns, int finish)
{
    ring_waits.frame = G.frame;
    ring_waits.ns += ns;
    ++ring_waits.waits;
    ring_waits.finishes += finish != 0;
}

static void ring_left(gl_ring *r, uint32_t chunk)
{
    const uint32_t ring = ring_number(r);
    if (ring_waits.waits && ring_waits.frame != G.frame) {
        const unsigned n = ++ring_waits.frames;
        if (n <= 8 || !(n & (n - 1)))
            LOGGL("stream ring: a frame used it more than once: %u waits, %u of them glFinish, %.0f ms (%u such frames)",
                  ring_waits.waits, ring_waits.finishes, (double)ring_waits.ns / 1e6, n);
        ring_waits.ns = ring_waits.waits = ring_waits.finishes = 0;
    }
    r->fence_frame[chunk] = G.frame;
    r->cover[chunk] = (uint8_t)chunk;
    if (!ring_fences || ring == UINT32_MAX) return;
    if (r->leave_frame != G.frame) { r->leave_frame = G.frame; r->leaves = 0; }
    if (++r->leaves < RING_FENCE_FROM) return;
    h5q_ring_fence(ring, chunk);
    r->fenced |= 1u << chunk;
}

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
        if (h5q_active) { ring_left(r, chunk); continue; }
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
    if (serial > completed) {
        const uint64_t start = h5q_now_ns();
        uint32_t last = r->cover[next];
        while (last != r->chunk && !(r->fenced >> last & 1u)) last = (last + 1u) % r->chunks;
        const int fence = (int)(r->fenced >> last & 1u);
        if (fence) {
            const uint32_t n = r->chunks, reach = (last + n - next) % n;
            h5q_ring_wait(ring_number(r), last);
            for (uint32_t i = 0; i <= reach; ++i) {     /* all the chunks up to it whose readers it covers are free */
                const uint32_t c = (next + i) % n;
                if ((r->cover[c] + n - next) % n <= reach) r->fence_frame[c] = 0;
            }
        } else
            AUDIT_GL(finish, "glFinish (ring reuse)", 0, glFinish());
        ring_waited(h5q_now_ns() - start, !fence);
    }
    r->fence_frame[next] = 0;
    r->fenced &= ~(1u << next);
}

/* Leaving a chunk records what was drawn from it; entering waits for completion.
 * Returns 0 when the chunk cannot be left safely (the caller skips the upload). */
static int ring_next_chunk(gl_ring *r)
{
    uint32_t chunk = r->chunk, next = (chunk + 1) % r->chunks;
    int deferred = ring_leave_held(r, chunk, next);
    if (deferred < 0) return 0;
    if (!deferred) {
        if (h5q_active) ring_left(r, chunk);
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
    r->turn[next] = ++ring_turns;
    r->used = next * r->chunk_size;
    if (r == &G.uniforms) {
        memset(G.last_block_size, 0, sizeof G.last_block_size);
        memset(G.constant_bound, 0, sizeof G.constant_bound);
        ++G.uniform_epoch;
    }
    return 1;
}

/* The next `size` bytes of the ring; returns the offset (UINT32_MAX when larger than a chunk). */
static uint32_t ring_take(gl_ring *r, uint32_t size)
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
    r->used = at + aligned;
    return at;
}

/* `size` bytes into the ring; returns the offset (UINT32_MAX when larger than a chunk), a multiple of `unit` when not 0. */
static uint32_t ring_put_ordered(gl_ring *r, const void *data, uint32_t size, const uint32_t *order, uint32_t stride, uint32_t unit)
{
    uint32_t at = ring_take(r, size + unit);
    if (at == UINT32_MAX) return UINT32_MAX;
    if (unit) at = (at + unit - 1u) / unit * unit;
    uint8_t *dst = r->ptr ? r->ptr + at : NULL;
    if (!r->ptr) {
        AUDIT_GL(bind_buffer, "glBindBuffer", 0, glBindBuffer(GL_COPY_WRITE_BUFFER, r->name));
        /* No GL_MAP_INVALIDATE_RANGE_BIT: with it Qualcomm's driver garbles bytes outside the range that queued draws still read (The Sims 2, Adreno 650/735, 2026-11-22; wiki note 23). */
        dst = (uint8_t *)AUDIT_GL_RESULT(void *, map, "glMapBufferRange", (GLsizeiptr)size, glMapBufferRange(GL_COPY_WRITE_BUFFER, (GLintptr)at, (GLsizeiptr)size,
            GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT));
        if (!dst) { r->used = at; return UINT32_MAX; }
    }
    /* Sparse vertices go straight to mapped storage, avoiding a second full
     * copy from the shared draw layer's scratch array (as the old GL layer). */
    if (order) h5r_gather_copy(dst, (const uint8_t *)data, order, size / stride, stride);
    else memcpy(dst, data, size);
    if (!r->ptr) AUDIT_GL_RESULT(GLboolean, unmap, "glUnmapBuffer", 0, glUnmapBuffer(GL_COPY_WRITE_BUFFER));
    return at;
}

static uint32_t ring_put(gl_ring *r, const void *data, uint32_t size)
{
    return ring_put_ordered(r, data, size, NULL, 0, 0);
}

/* `count` indices to write-only memory, with the smallest and the largest of them: the source is read once.
 * no_builtin: clang turns the stores into a memcpy before a loop that reads everything again. */
#ifdef __clang__
__attribute__((no_builtin("memcpy", "memmove")))
#endif
static void index_copy(uint8_t *restrict dst, const uint8_t *restrict src, uint32_t isize, uint32_t count,
                       uint32_t *lo_out, uint32_t *hi_out)
{
    uint32_t lo = UINT32_MAX, hi = 0;
    if (isize == 2) {
        const uint16_t *restrict in = (const uint16_t *)src;
        uint16_t *restrict out = (uint16_t *)dst;
        uint16_t low = UINT16_MAX, high = 0;          /* 16-bit lanes: eight indices a step */
#ifdef __clang__
#pragma clang loop vectorize(enable) interleave_count(4)
#endif
        for (uint32_t i = 0; i < count; ++i) {
            const uint16_t v = in[i];
            out[i] = v; low = v < low ? v : low; high = v > high ? v : high;
        }
        if (count) { lo = low; hi = high; }
    } else {
        const uint32_t *restrict in = (const uint32_t *)src;
        uint32_t *restrict out = (uint32_t *)dst;
#ifdef __clang__
#pragma clang loop vectorize(enable) interleave_count(4)
#endif
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t v = in[i];
            out[i] = v; lo = v < lo ? v : lo; hi = v > hi ? v : hi;
        }
    }
    *lo_out = lo;
    *hi_out = hi;
}

/* 1: the indices of a draw from the user-geometry pool go into the stream ring where their range is looked for
 * (h5r_draw.c stream_pool_indices), not in a second pass in gl_draw. Only with a persistently mapped ring.
 * Marker gles-index-copy-original: two passes, as before. */
int h5r_gles_index_copy;

/* The ring offset of the copy, or UINT32_MAX (nothing written; the caller scans and gl_draw copies). Until its
 * draw is recorded nothing else enters the stream ring: such a draw streams no vertices. */
uint32_t h5r_gles_place_indices(const void *src, uint32_t isize, uint32_t count, uint32_t *lo, uint32_t *hi)
{
    if (!G.stream.ptr) return UINT32_MAX;
    own_thread();
    uint32_t at = ring_take(&G.stream, count * isize);
    if (at != UINT32_MAX) index_copy(G.stream.ptr + at, (const uint8_t *)src, isize, count, lo, hi);
    return at;
}

static int gles_submit_enabled(int automatic, int override)
{
    return override >= 0 ? override != 0 : automatic != 0;
}

static int gl_init(h5r_device *d)
{
    h5q_event_watch_enabled = !gles_pool_marker("gles-no-event-watch");
    h5q_event_watch_legacy = gles_pool_marker("gles-old-event-watch");
    h5q_event_block_enabled = h5q_event_watch_enabled && !h5q_event_watch_legacy &&
        !gles_pool_marker("gles-no-event-block");
    h5q_event_verbose = void_verbose;
    h5q_batch = !gles_pool_marker("submit-wake-original");
    LOGGL("submit wake original=%d", !h5q_batch);
    memset(&h5q_event_timing, 0, sizeof h5q_event_timing);
    /* Precedence, lowest to highest:
       default (pooled worker in every edition),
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
    G.constant_cache = !gles_pool_marker("gles-no-constant-cache");
    int clock_each = gles_pool_marker("gles-submit-clock-original");
    atomic_store_explicit(&h5q_clock_each, clock_each, memory_order_relaxed);
    LOGGL("submit clock original=%d: read after %s", clock_each, clock_each ? "every command" : "32 commands and before a wait");
    G.early_depth_discard = !gles_pool_marker("gles-no-early-depth-discard");
    G.filter_fbo_check_every_pass = gles_pool_marker("gles-filter-fbo-check");
    LOGGL("attachment policy: early-depth-discard %s", G.early_depth_discard ? "on" : "off");
    int target_load_original = gles_pool_marker("gles-target-load-original");
    G.target_load_new = !target_load_original;
    LOGGL("[target-load] original=%d: texture targets %s", target_load_original, target_load_original ?
        "store their depth and load their colour" : "drop dead depth and the colour a quad replaces");
    LOGGL("filter-fbo-check %s", G.filter_fbo_check_every_pass ? "every-pass" : "first-use");
    LOGGL("producer features: event-watch %s, constant-cache %s, event-watch-mode %s, event-block %s",
        h5q_event_watch_enabled ? "on" : "off", G.constant_cache ? "on" : "off",
        h5q_event_watch_enabled ? (h5q_event_watch_legacy ? "old" : "demand") : "off",
        h5q_event_block_enabled && h5q_active ? "on" : "off");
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
    char identity[200];
    snprintf(identity, sizeof identity, "%s / %s / %s", vendor, renderer, version);
    void_session_renderer("opengl-es", identity);
    h5pc_init();
    LOGGL("driver-submit worker %s (auto pooled worker, source %s)", h5q_active ? "on" : "off", submit_source);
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
    int pool_upload_original = gles_pool_marker("gles-pool-upload-original");
    h5r_gles_pool_ranges = G.buffer_storage && !pool_upload_original;
    LOGGL("pool upload original=%d: %s", !h5r_gles_pool_ranges, h5r_gles_pool_ranges ? "the pages a draw reads" :
        pool_upload_original ? "every written page (marker)" : "every written page (no persistent buffers)");
    gles_loading_gather = !gles_pool_marker("loading-gather-original");
    LOGGL("loading gather original=%d", !gles_loading_gather);
    int page_fine = gles_pool_marker("gles-pool-page-fine");
    h5r_buffer_page = h5r_gles_pool_ranges && page_fine ? H5R_PAGE_FINE : H5R_PAGE_COARSE;
    LOGGL("pool page fine=%d: %u bytes", page_fine, h5r_buffer_page);
    h5r_gles_index_copy = G.stream.ptr && !gles_pool_marker("gles-index-copy-original");
    LOGGL("index copy original=%d: %s", !h5r_gles_index_copy, h5r_gles_index_copy ? "the range is found while copying" :
        "a scan, then the copy");
    ring_fences = !gles_pool_marker("gles-ring-finish-original");
    LOGGL("stream ring: glFinish original=%d", !ring_fences);
    G.kept.evict = -1;
    G.kept.enabled = G.buffer_storage && !gles_pool_marker("gather-place-original");
    G.base_vertex = G.gles_minor >= 2 && !gles_pool_marker("gles-base-vertex-original");
    G.twice = !gles_pool_marker("gather-twice-original");
    LOGGL("gathered draws: vertices %s; streamed vertices: %s", G.kept.enabled ? "stay on the GPU while nobody writes them" :
        "copied for every draw", G.base_vertex ? "a base vertex" : "an attribute offset a draw");
    gl_check("init");
    return 1;
}

static void gl_shutdown(h5r_device *d)
{
    (void)d;
    if (G.display == EGL_NO_DISPLAY) return;
    h5r_buffer_page = H5R_PAGE_COARSE;               /* the next backend chooses for its own buffers */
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
        gl_program *p = G.programs[b];
        while (p) { gl_program *next = p->next; free(p); p = next; }
    }
    free(G.samplers);
    h5r_gles_compact_pool = h5r_gles_geometry_sample = 0;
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
            if (e == GL_CONTEXT_LOST) h5r_renderer_failed(1, "OpenGL ES depth allocation: context lost");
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
        if (e == GL_CONTEXT_LOST) h5r_renderer_failed(1, "OpenGL ES texture allocation: context lost");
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

static void gl_image_upload(h5r_device *d, h5r_image *img, uint32_t face, uint32_t level, uint32_t x, uint32_t y,
    uint32_t w, uint32_t h, uint32_t depth, const void *data, uint32_t pitch, uint32_t slice)
{
    (void)d; (void)slice;
    gl_tex *t = (gl_tex *)img->backend;
    if (!t || !t->name) return;
    if (h5q_validation_failed(t->validation)) return;
    own_thread();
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
    G.fbos[G.fbo_count].filter_ok = 0;
    ++G.fbo_count;
    if (void_verbose) {
        gl_pass_samples args = { fbo, color, depth_rb, samples };
        if (h5q_active) {
            gl_pass_samples *p = h5q_begin(gl_pass_samples_run, sizeof *p);
            *p = args;
            h5q_end(p, 0);
        } else gl_pass_samples_run(&args);
    }
    G.cur_fbo = fbo;
    return fbo;
}

/* The framebuffer of a colour target and an optional depth surface; the target's size. */
static GLuint target_fbo(const h5r_target *c, const h5r_target *z, uint32_t *w, uint32_t *h)
{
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
        G.color_fresh = 1;
    }
    G.target_w = w; G.target_h = h;
}

/* ------------------------------------------- loads and stores of texture targets */
/* A tiler writes every attachment of a pass back to memory at its end and reads it again at the start of the next
 * one unless told otherwise. The engine's texture targets (the shadow textures, the reflection) share one depth
 * surface per size that no pass reads from an earlier one, and the shadow atlas starts each frame as a copy of the
 * static shadow texture over all of its pixels. Three facts, each known before the GPU is told, none of them a guess:
 *   1. the game sets another depth surface, and this one was made with Discard = TRUE: its contents are over;
 *   2. a clear replaces every plane of a depth surface that the pass still open (another colour target) has attached;
 *   3. a draw is about to write every channel of every pixel of a target nothing was drawn into since it was bound.
 * Marker gles-target-load-original: as before. */
static void target_load_logged(int kind, uint32_t w, uint32_t h)
{
    static const char *const text[3] = { "depth set aside", "depth replaced by a clear", "colour replaced by a quad" };
    static unsigned logged;
    if (logged & 1u << kind) return;
    logged |= 1u << kind;
    LOGGL("[target-load] first %s: %ux%u", text[kind], w, h);
}

/* The entry of the bound framebuffer when it draws into another colour target with this depth surface. */
static int open_pass_with_depth(GLuint depth_rb)
{
    for (int i = 0; depth_rb && i < G.fbo_count; ++i)
        if (G.fbos[i].fbo == G.cur_fbo) return G.fbos[i].depth_rb == depth_rb ? i : -1;
    return -1;
}

/* Direct3D leaves such contents undefined, but a PC driver keeps them: one frame shows it, the next ones store. */
static void gl_dead_depth(gl_tex *z, int cleared)
{
    if (!z || !z->left_dead) return;
    z->left_dead = 0;
    if (cleared || G.discard_reused) return;
    G.discard_reused = 1;
    LOGGL("[target-load] a Discard depth %ux%u is used again without a clear: these surfaces are stored from now on", z->width, z->height);
}

void h5r_gles_depth_released(h5r_device *d, h5r_image *img)
{
    (void)d;
    gl_tex *z = (gl_tex *)img->backend;
    if (!G.target_load_new || G.discard_reused || !z || open_pass_with_depth(z->rb) < 0) return;
    own_thread();
    gl_pass_discard(6);
    z->left_dead = 1;
    ++G.pass.released_depth;
    target_load_logged(0, z->width, z->height);
}

static void gl_depth_replaced(h5r_device *d, uint32_t count, uint32_t flags)
{
    const uint32_t *vp = d->st.viewport;
    if (!G.target_load_new || count || d->st.rs[174]) return;
    h5r_target c[4], zt;
    h5r_targets(d, c, &zt);
    gl_tex *z = zt.img ? (gl_tex *)zt.img->backend : NULL, *t = c[0].img ? (gl_tex *)c[0].img->backend : NULL;
    uint32_t planes = zt.img && !zt.img->has_stencil ? 2u : 6u;
    if (!z || !t || (flags & planes) != planes || t->width >> c[0].level != z->width || t->height >> c[0].level != z->height ||
        t->samples != z->samples) return;
    int32_t edges[4] = { (int32_t)vp[0], (int32_t)vp[1], (int32_t)(vp[0] + vp[2]), (int32_t)(vp[1] + vp[3]) };
    h5r_scale_edges(d, edges);                         /* what gl_clear is about to do with the same viewport */
    if (edges[0] || edges[1] || edges[2] != (int32_t)z->width || edges[3] != (int32_t)z->height) return;
    int i = open_pass_with_depth(z->rb);
    if (i < 0 || (G.fbos[i].color == t->name && G.fbos[i].face == c[0].face && G.fbos[i].level == c[0].level)) return;
    gl_pass_discard(6);
    ++G.pass.replaced_depth;
    target_load_logged(1, z->width, z->height);
}

#define COPY_VS_HASH 0xA55C00EF40EB67AEull   /* position dp4 c10..c13, two uv sets (ToE 0x00F4BD88) */
#define COPY_PS_HASH 0x47DFA9AAA7BCEC7Full   /* texture 0 times texture 1, alpha of texture 0 (ToE 0x00F62B68) */
/* The engine's copy quad over the whole of a texture target, after apply_raster: no blending, no test, no mask. */
static int gl_quad_replaces(h5r_device *d, const h5r_draw *draw, const h5r_target *c, const h5r_port_block *port)
{
    const gl_raster *r = &G.raster;
    if (!draw->vs || !draw->ps || draw->vs->hash != COPY_VS_HASH || draw->ps->hash != COPY_PS_HASH) return 0;
    if (!c->img || c->img->is_backbuffer || c->img->samples || draw->primitive != 4 || draw->count != 6 ||
        !draw->indexed || draw->parts > 1 || draw->alpha_func || draw->up_vertex_order) return 0;
    if (r->blend || r->color_mask != 15u || r->cull != 1 || r->depth_test || r->stencil_test || r->scissor_test ||
        r->viewport[0] || r->viewport[1] || r->viewport[2] != G.target_w || r->viewport[3] != G.target_h) return 0;
    const h5r_decl *decl = (const h5r_decl *)d->st.decl;
    const h5r_buffer *vb = (const h5r_buffer *)d->st.streams[0], *ib = (const h5r_buffer *)d->st.indices;
    const uint8_t *vertices = (const uint8_t *)draw->up_vertices, *indices = (const uint8_t *)draw->up_indices;
    uint64_t bytes = draw->up_vertex_bytes;
    uint32_t stride = draw->up_stride, at = 0;
    int wide = draw->up_index32;
    if (!vertices) {
        if (!vb || !vb->shadow || d->st.stream_offset[0] > vb->size) return 0;
        vertices = (const uint8_t *)GPTR(vb->shadow) + d->st.stream_offset[0];
        bytes = vb->size - d->st.stream_offset[0];
        stride = d->st.stream_stride[0];
    }
    if (!indices) {
        wide = ib && ib->format == 102;
        if (!ib || !ib->backend || !ib->shadow || ((uint64_t)draw->start + 6u) * (wide ? 4u : 2u) > ib->size) return 0;
        indices = (const uint8_t *)GPTR(ib->shadow) + (size_t)draw->start * (wide ? 4u : 2u);
    }
    int found = 0;
    for (int i = 0; decl && i < decl->count; ++i)
        if (decl->el[i].usage == 0 && decl->el[i].usage_index == 0) {
            found = decl->el[i].stream == 0 && decl->el[i].type == 2;   /* FLOAT3 */
            at = decl->el[i].offset;
        }
    if (!found) return 0;
    float v[6][4];
    for (int i = 0; i < 6; ++i) {
        uint32_t index;
        if (wide) memcpy(&index, indices + 4 * i, 4);
        else { uint16_t s; memcpy(&s, indices + 2 * i, 2); index = s; }
        int64_t vertex = (int64_t)index + draw->base_vertex;
        if (vertex < 0 || (uint64_t)vertex * stride + at + 12u > bytes) return 0;
        float p[3];
        memcpy(p, vertices + (uint64_t)vertex * stride + at, sizeof p);
        for (int k = 0; k < 4; ++k) {
            const float *m = d->st.vs_f[10 + k];
            v[i][k] = p[0] * m[0] + p[1] * m[1] + p[2] * m[2] + m[3];
        }
        v[i][0] += port->flip[1] * v[i][3];
        v[i][1] = v[i][1] * port->flip[0] + port->flip[2] * v[i][3];
    }
    return h5r_gl_quad_covers((const float (*)[4])v, G.target_w, G.target_h);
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
    if (!g->count) gles_geometry_producer.invalid = 1;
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

static void *gl_buffer_create(h5r_device *d, h5r_buffer *b)
{
    gles_geometry_producer.invalid = 1;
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
    h5gl_geometry_dirty = 1;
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

const char *h5r_gl_programs_kept(uint64_t *driver, uint64_t *amount)
{
    if (!h5pc.enabled || h5pc.failures || h5pc.stores != h5pc.misses) return NULL;
    DIR *const dir = opendir(h5pc.dir);
    if (!dir) return NULL;
    *driver = h5pc.driver.a ^ h5pc.driver.b;
    *amount = 0;
    for (struct dirent *entry; (entry = readdir(dir));) {
        const size_t length = strlen(entry->d_name);
        *amount += !strncmp(entry->d_name, "h5r-", 4) && length > 4 && !strcmp(entry->d_name + length - 4, ".bin");
    }
    closedir(dir);
    return h5pc.dir;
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
    uint64_t build_start = void_perf_now_ns();
    GLuint prog;
    h5gl_geometry_dirty = 1;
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
    void_perf_add(VOID_PERF_PROGRAM_LINK, void_perf_now_ns() - build_start, 0);
    p->name = prog;
    p->next = G.programs[slot];
    G.programs[slot] = p;
    return prog ? p : NULL;
}

/* ------------------------------------------------------------- uniforms */
static void upload_block(int binding, const void *data, uint32_t size)
{
    if (binding < 2) G.constant_bound[binding] = NULL;
    if (!size) return;
    if (size <= sizeof G.last_block[0] && size == G.last_block_size[binding] && !memcmp(G.last_block[binding], data, size)) return;
    uint32_t at = ring_put(&G.uniforms, data, size);
    if (at == UINT32_MAX) return;
    AUDIT_GL(bind_buffer, "glBindBufferRange", 0, glBindBufferRange(GL_UNIFORM_BUFFER, (GLuint)binding, G.uniforms.name, (GLintptr)at, size));
    if (size <= sizeof G.last_block[0]) { memcpy(G.last_block[binding], data, size); G.last_block_size[binding] = size; }
    else G.last_block_size[binding] = 0;
}

/* Native COM method thunks have stable D3D9 slots in all editions. Hook their
 * dispatch entries, keeping the original host method and its stdcall epilogue.
 * This also covers callers that cached a method VA before the first draw. */
#define CONSTANT_HOOK(name, slot, mask) \
static void name(void) { \
    h5r_device *d = (h5r_device *)void_com_host(THIS_); \
    if (d->constants_tracked && (!d->recording || (slot) == 16)) { \
        if ((mask) & 1) ++d->constant_generation[0]; \
        if ((mask) & 2) ++d->constant_generation[1]; \
    } \
    d->com.cls->methods[slot](); \
}
CONSTANT_HOOK(gles_constants_vs_f, 94, 1)
CONSTANT_HOOK(gles_constants_vs_i, 96, 1)
CONSTANT_HOOK(gles_constants_vs_b, 98, 1)
CONSTANT_HOOK(gles_constants_ps_f, 109, 2)
CONSTANT_HOOK(gles_constants_ps_i, 111, 2)
CONSTANT_HOOK(gles_constants_ps_b, 113, 2)
static void gles_constants_tss(void)
{
    h5r_device *d = (h5r_device *)void_com_host(THIS_);
    uint32_t state = ARG(2);
    if (d->constants_tracked && !d->recording && ((state >= 7 && state <= 10) || state == 22 || state == 23)) {
        ++d->constant_generation[0]; ++d->constant_generation[1];
    }
    d->com.cls->methods[67]();
}
CONSTANT_HOOK(gles_constants_reset, 16, 3)
#undef CONSTANT_HOOK

static int gles_constant_hooks(h5r_device *d)
{
    static uint32_t installed;
    if (d->constants_tracked) return 1;
    if (!d->com.cls || d->com.cls->count != 119 || !d->com.cls->vtable) return 0;
    uint32_t vtable = d->com.cls->vtable;
    if (installed != vtable) {
        static const struct { unsigned slot; void_fn fn; } hooks[] = {
            {94, gles_constants_vs_f}, {96, gles_constants_vs_i}, {98, gles_constants_vs_b},
            {109, gles_constants_ps_f}, {111, gles_constants_ps_i}, {113, gles_constants_ps_b},
            {67, gles_constants_tss}, {16, gles_constants_reset}
        };
        for (unsigned i = 0; i < sizeof hooks / sizeof *hooks; ++i)
            void_dispatch_add(MEM32(vtable + 4u * hooks[i].slot), hooks[i].fn);
        installed = vtable;
    }
    ++d->constant_generation[0]; ++d->constant_generation[1];
    d->constants_tracked = 1;
    return 1;
}

static void upload_shader_block(h5r_device *d, gl_program *p, const h5r_lib_shader *shader, unsigned binding)
{
    static uint8_t constants[256 * 16 + 64 * 16];
    if (!G.constant_cache || !d->constants_tracked) {
        upload_block((int)binding, constants, h5r_pack_constants(shader, &d->st, constants, sizeof constants));
        return;
    }
    /* A chunk advance or new device expires all cached ranges. No cache hit
     * can revive an old chunk whose leave fence predates this draw. */
    if (p->constants[binding].size && p->constants[binding].epoch == G.uniform_epoch &&
        p->constants[binding].generation == d->constant_generation[binding]) {
        if (G.constant_bound[binding] == p) return;
    } else {
        uint32_t size = h5r_pack_constants(shader, &d->st, constants, sizeof constants);
        if (!size) return;
        uint32_t at = ring_put(&G.uniforms, constants, size);
        if (at == UINT32_MAX) return;
        p->constants[binding].size = size;
        p->constants[binding].offset = at;
        p->constants[binding].epoch = G.uniform_epoch;
        p->constants[binding].generation = d->constant_generation[binding];
    }
    AUDIT_GL(bind_buffer, "glBindBufferRange", 0, glBindBufferRange(GL_UNIFORM_BUFFER, binding,
        G.uniforms.name, p->constants[binding].offset, p->constants[binding].size));
    G.last_block_size[binding] = 0;
    G.constant_bound[binding] = p;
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

/* ------------------------------------------------- kept vertices of gathered draws */
static uint32_t kept_serials;     /* never starts again: entries outlive a context */

/* `size` bytes that stay, at a multiple of `unit`; UINT32_MAX when the next chunk is still read or there is no memory. */
static uint32_t kept_take(uint32_t size, uint32_t unit)
{
    gl_kept *k = &G.kept;
    gl_ring *r = &k->ring;
    if (!r->name) {
        if (!ring_create(r, GL_ARRAY_BUFFER, KEPT_CHUNK, KEPT_CHUNKS, 16) || !r->ptr) { k->enabled = 0; return UINT32_MAX; }
        k->serial[0] = ++kept_serials;
        k->evict = -1;
        LOGGL("kept vertices of gathered draws: a buffer of %u KiB", r->size >> 10);
    }
    if (size + unit + 16u > r->chunk_size) return UINT32_MAX;
    uint32_t at = (r->used + unit - 1u) / unit * unit;
    if (at + size > (r->chunk + 1u) * r->chunk_size) {
        uint32_t next = (r->chunk + 1u) % r->chunks;
        k->evict = (int)next;
        if (k->serial[next] && k->used[next] > G.completed) return UINT32_MAX;
        k->evict = -1;
        k->serial[next] = ++kept_serials;
        r->chunk = next;
        r->used = next * r->chunk_size;
        at = (r->used + unit - 1u) / unit * unit;
    }
    r->used = at + ((size + 15u) & ~15u);
    k->used[r->chunk] = G.frame;
    return at;
}

/* The draw's vertices and indices from the kept buffer: `*vertex` is a multiple of the stride. They are placed when
 * no page under them was written for two frames and read as long as that stays so. 0: they go through the ring. */
static int kept_place(h5r_device *d, const h5r_draw *draw, uint32_t *vertex, uint32_t *index)
{
    gl_kept *k = &G.kept;
    h5r_gather *e = draw->gathered;
    const h5r_buffer *vb = (const h5r_buffer *)d->st.streams[0];
    if (!k->enabled || !e->runs || !vb || vb->serial != e->buffer || !vb->page_stamps) return 0;
    uint32_t stamp = h5r_gather_newest(e, vb->page_stamps);
    if (!(e->copy_serial && e->copy_serial == k->serial[e->copy_chunk] && e->copy_stamp == stamp && (int)e->copy_chunk != k->evict)) {
        if (stamp != e->stamp) { e->stamp = stamp; e->stamp_frame = d->frame; return 0; }
        if (d->frame - e->stamp_frame < 2u) return 0;
        uint32_t bytes = (draw->up_vertex_bytes + 15u) & ~15u;
        uint32_t at = kept_take(bytes + draw->up_index_bytes, draw->up_stride);
        if (at == UINT32_MAX) return 0;
        /* Indices follow the vertices, on a boundary of four bytes whatever the stride is. */
        uint32_t list = (at + draw->up_vertex_bytes + 3u) & ~3u;
        h5r_gather_copy(k->ring.ptr + at, draw->up_vertices, draw->up_vertex_order, draw->up_vertex_bytes / draw->up_stride, draw->up_stride);
        memcpy(k->ring.ptr + list, draw->up_indices, draw->up_index_bytes);
        e->copy_serial = k->serial[k->ring.chunk];
        e->copy_chunk = k->ring.chunk;
        e->copy_stamp = stamp;
        e->copy_vertex = at;
        e->copy_index = list;
    } else {
        /* the draw layer counted them as uploaded */
        d->upload_bytes -= draw->up_vertex_bytes + draw->up_index_bytes;
        d->upload_stream -= draw->up_vertex_bytes + draw->up_index_bytes;
        d->upload_sparse_vertices -= draw->up_vertex_bytes;
        d->upload_sparse_indices -= draw->up_index_bytes;
        ++d->gather_placed_draws;
        if (h5r_pool_mode >= 2) {          /* debug.homm5.h5r_pool = 2: the copy against the guest's vertices of now */
            for (uint32_t i = 0; i < e->unique; ++i)
                if (memcmp(k->ring.ptr + e->copy_vertex + (size_t)i * e->stride, draw->up_vertices + (size_t)e->order[i] * e->stride, e->stride)) {
                    ++d->pool_mismatch;
                    LOGGL("pool mismatch: kept vertex %u of %u differs from the guest's (frame %u)", i, e->unique, d->frame);
                    break;
                }
        }
    }
    k->used[e->copy_chunk] = G.frame;
    *vertex = e->copy_vertex;
    *index = e->copy_index;
    return 1;
}

/* The renumbered indices of a mesh whose vertices are new in every frame, from the kept buffer. 0: through the ring. */
static int shape_place(h5r_device *d, const h5r_draw *draw, uint32_t *index)
{
    gl_kept *k = &G.kept;
    h5r_shape *e = draw->shape;
    if (!k->enabled) return 0;
    if (!(e->copy_serial && e->copy_serial == k->serial[e->copy_chunk] && (int)e->copy_chunk != k->evict)) {
        uint32_t at = kept_take(draw->up_index_bytes, 16u);
        if (at == UINT32_MAX) return 0;
        memcpy(k->ring.ptr + at, draw->up_indices, draw->up_index_bytes);
        e->copy_serial = k->serial[k->ring.chunk];
        e->copy_chunk = k->ring.chunk;
        e->copy_index = at;
    } else {
        d->upload_bytes -= draw->up_index_bytes;      /* the draw layer counted them as uploaded */
        d->upload_stream -= draw->up_index_bytes;
        d->upload_sparse_indices -= draw->up_index_bytes;
        if (h5r_pool_mode >= 2 && memcmp(k->ring.ptr + e->copy_index, draw->up_indices, draw->up_index_bytes)) {
            ++d->pool_mismatch;
            LOGGL("pool mismatch: the kept indices of a moving mesh differ (frame %u)", d->frame);
        }
    }
    k->used[e->copy_chunk] = G.frame;
    *index = e->copy_index;
    return 1;
}

/* The draw's vertices in the stream ring. A gathered list is drawn by the shadow's pass and again by the picture's: when
 * its vertices are still the ones gathered in this frame, the second draw reads the first one's copy. A chunk the ring
 * has left waits for the end of its frame (fence_frame) with the worker, for a fence before this draw without one: then
 * the copy must lie in the current chunk. Never in the next one: the draw's indices may enter it. */
static uint32_t ring_vertices(h5r_device *d, const h5r_draw *draw)
{
    const h5r_buffer *vb = (const h5r_buffer *)d->st.streams[0];
    h5r_ring_copy *c = !G.twice || !vb || !vb->page_stamps ? NULL : draw->gathered ? &draw->gathered->ring : draw->shape ? &draw->shape->ring : NULL;
    uint64_t first = 0;
    uint32_t stamp = 0;
    if (c && draw->gathered && !draw->gathered->runs) c = NULL;
    if (c) {
        first = (uint64_t)((const uint8_t *)draw->up_vertices - (const uint8_t *)GPTR(vb->shadow));
        stamp = draw->gathered ? h5r_gather_newest(draw->gathered, vb->page_stamps)
                               : h5r_gather_newest_of(vb->page_stamps, vb->size, first, first + (uint64_t)draw->shape->span * draw->up_stride - 1u);
        const gl_ring *r = &G.stream;
        if (c->turn && c->turn == r->turn[c->chunk] && (h5q_active ? c->chunk != (r->chunk + 1u) % r->chunks : c->chunk == r->chunk) &&
            c->frame == (uint32_t)G.frame && c->stamp == stamp && c->first == first && c->buffer == vb->serial && c->stride == draw->up_stride) {
            d->upload_bytes -= draw->up_vertex_bytes;     /* the draw layer counted them as uploaded */
            d->upload_stream -= draw->up_vertex_bytes;
            d->upload_sparse_vertices -= draw->up_vertex_bytes;
            ++d->gather_twice_draws;
            if (h5r_pool_mode >= 2 && G.stream.ptr)
                for (uint32_t i = 0; i < draw->up_vertex_bytes / draw->up_stride; ++i)
                    if (memcmp(G.stream.ptr + c->at + (size_t)i * draw->up_stride,
                               (const uint8_t *)draw->up_vertices + (size_t)draw->up_vertex_order[i] * draw->up_stride, draw->up_stride)) {
                        ++d->pool_mismatch;
                        LOGGL("pool mismatch: vertex %u of an earlier pass differs from the guest's (frame %u)", i, d->frame);
                        break;
                    }
            if (c->chunk != r->chunk) {                   /* read after it was left: busy again, until this chunk's fence */
                G.stream.cover[c->chunk] = (uint8_t)r->chunk;
                G.stream.fence_frame[c->chunk] = G.frame;
            }
            return c->at;
        }
        c->turn = 0;
    }
    uint32_t at = ring_put_ordered(&G.stream, draw->up_vertices, draw->up_vertex_bytes, draw->up_vertex_order, draw->up_stride,
                                   G.base_vertex ? draw->up_stride : 0);
    if (c && at != UINT32_MAX) *c = (h5r_ring_copy){G.stream.turn[G.stream.chunk], G.stream.chunk, (uint32_t)G.frame, at, stamp, vb->serial, draw->up_stride, first};
    return at;
}

/* Every input location of the vertex half from its declaration element; `up` the UP data's offset in `up_buffer`. */
static void setup_vertices(h5r_device *d, const h5r_draw *draw, int32_t base_shift, GLuint up_buffer, uint32_t up)
{
    uint32_t wanted = 0;
    uint32_t inputs = draw->vs ? draw->vs->input_mask : H5R_FF_INPUTS;
    for (uint32_t loc = 0; inputs && loc < 16; ++loc, inputs >>= 1) {
        if (!(inputs & 1u)) continue;
        const d3d_vertex_element *e = h5r_input_element(d, draw->vs, loc);
        if (!e) continue;
        GLint size; GLenum type; GLboolean norm;
        if (!gl_vertex_format(e->type, &size, &type, &norm)) continue;
        GLuint buffer;
        uint32_t stride;
        uintptr_t offset;
        if (draw->up_vertices) {
            if (e->stream) continue;
            buffer = up_buffer;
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
    for (uint32_t loc = 0; change && loc < 16; ++loc, change >>= 1) {
        if (!(change & 1u)) continue;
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
    uint32_t remaining = (ps_mask & 0xFFFFu) | (vs_mask << 16);
    for (uint32_t i = 0; remaining; ++i, remaining >>= 1) {
        if (!(remaining & 1u)) continue;
        uint32_t stage = i;
        int pixel = i < 16;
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
    int has_color, int has_depth, uint32_t discard_allowed)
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
        uint32_t full = h5r_gl_full_clear(flags & discard_allowed, has_color, has_depth,
            x0, y0, x1, y1, G.target_w, G.target_h);
        if (void_verbose && G.pass.active) h5r_gl_pass_clear(&G.pass.current, flags, full);
        AUDIT_GL(clear, "glClear", 0, glClear(bits));
    }
    gl_check("clear");
}

static void gl_clear(h5r_device *d, uint32_t count, const int32_t *rects, uint32_t flags, uint32_t color, float z,
    uint32_t stencil)
{
    own_thread();
    h5r_target c[4], zt;
    gl_depth_replaced(d, count, flags);
    bind_targets(d, c, &zt);
    if (flags & 1) G.color_fresh = 0;
    if (flags & 2 && zt.img) gl_dead_depth((gl_tex *)zt.img->backend, 1);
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
    /* A larger attached depth surface has pixels outside this FBO's area.
     * Those pixels survive this clear and must not be invalidated. */
    uint32_t discard_allowed = 1u | (zt.img && zt.img->width == G.target_w && zt.img->height == G.target_h ? 6u : 0u);
    clear_rects(flags, clipped, n, color, z, stencil, c[0].img != NULL, zt.img != NULL, discard_allowed);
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
    clear_rects(1, r, 1, color, 1.0f, 0, 1, 0, 1);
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
    if (G.constant_cache && !d->constants_tracked) gles_constant_hooks(d);
    h5r_target c[4], zt;
    bind_targets(d, c, &zt);
    gl_program *p = program_get(d, draw);
    if (!p) return;
    gles_loading.sparse += draw->geometry_class == 2;
    int measure = h5r_gles_geometry_sample && draw->geometry_class;
    if (h5r_gles_geometry_sample) {
        gles_geometry_producer.prepare_ns += draw->geometry_prepare_ns;
        if (!h5r_gles_compact_pool) gles_geometry_producer.sample_ns += draw->geometry_prepare_ns;
        /* A capacity/validation fallback during a gather trial is incomparable. */
        if (h5r_gles_compact_pool && draw->geometry_class == 2 && !draw->up_vertices)
            gles_geometry_producer.invalid = 1;
    }
    hold_ring_fences = 1;
    if (G.cur_program != p->name) { AUDIT_GL(program, "glUseProgram", 0, glUseProgram(p->name)); G.cur_program = p->name; }
    uint32_t up = 0, up_index = 0;
    int32_t up_base = 0;          /* the first streamed vertex in strides, when the attributes start at offset 0 */
    GLuint up_buffer = G.stream.name, index_buffer = 0;       /* 0: the same */
    int kept = 0;
    uint64_t copy_start = measure ? h5r_gles_geometry_cpu_ns() : 0;
    if (draw->gathered && kept_place(d, draw, &up, &up_index)) { kept = 1; up_buffer = G.kept.ring.name; }
    else if (draw->up_vertices || draw->up_indices) {
        if (draw->up_vertices) up = ring_vertices(d, draw);
        if (draw->up_index_placed) up_index = draw->up_index_at;
        else if (up != UINT32_MAX && draw->shape && shape_place(d, draw, &up_index)) index_buffer = G.kept.ring.name;
        else if (up != UINT32_MAX && draw->up_indices) up_index = ring_put(&G.stream, draw->up_indices, draw->up_index_bytes);
        if (up == UINT32_MAX || up_index == UINT32_MAX) {
            static int logged;
            if (logged++ < 8) LOGGL("draw of %u vertex and %u index bytes is larger than a stream chunk: skipped",
                draw->up_vertex_bytes, draw->up_index_bytes);
            held_fence_flush();
            gles_geometry_producer.invalid = 1;
            return;
        }
    }
    if (measure) gles_geometry_producer.prepare_ns += h5r_gles_geometry_cpu_ns() - copy_start;
    if (G.base_vertex && draw->up_vertices && draw->up_stride) { up_base = (int32_t)(up / draw->up_stride); up = 0; }
    if (gl_audit.frames && draw->up_vertices && !kept) {
        ++gl_audit.counts[GL_AUDIT_stream_vertex];
        gl_audit.amounts[GL_AUDIT_stream_vertex] += draw->up_vertex_bytes;
    }
    setup_vertices(d, draw, 0, up_buffer, up);
    if (draw->vs) upload_shader_block(d, p, draw->vs, 0);
    if (draw->ps) upload_shader_block(d, p, draw->ps, 1);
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
    if (G.raster.depth_test || G.raster.stencil_test) gl_dead_depth(zt_gl, 0);
    if (G.color_fresh) {
        G.color_fresh = 0;
        if (G.target_load_new && gl_quad_replaces(d, draw, &c[0], &port)) {
            gl_pass_discard(1);
            ++G.pass.replaced_color;
            target_load_logged(2, G.target_w, G.target_h);
        }
    }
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
            ebo = index_buffer ? index_buffer : up_buffer;
            type = draw->up_index32 ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT;
            isize = draw->up_index32 ? 4u : 2u;
            offset = up_index;
            base = draw->base_vertex + up_base;   /* base_vertex: 0 for UP data; the pool's streamed indices keep theirs */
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
            if (measure) { h5q_geometry_draw_kind = draw->geometry_class; h5q_geometry_draw_span = draw->pool_index_span; }
            /* GL takes raw indices, before base_vertex. The verified pool range is
             * [lo, hi] on resident draws and [0, unique - 1] after a gather. */
            uint64_t end = (uint64_t)draw->min_index + draw->num_vertices;
            if (draw->range_valid &&
                (!base || G.gles_minor >= 2) && draw->num_vertices && end <= (uint64_t)UINT32_MAX + 1u) {
                if (base) AUDIT_GL(draw, "glDrawRangeElementsBaseVertex", (GLsizei)per,
                    glDrawRangeElementsBaseVertex(prim, draw->min_index, (GLuint)(end - 1u), (GLsizei)per, type, at, base));
                else AUDIT_GL(draw, "glDrawRangeElements", (GLsizei)per,
                    glDrawRangeElements(prim, draw->min_index, (GLuint)(end - 1u), (GLsizei)per, type, at));
            }
            else if (base) AUDIT_GL(draw, "glDrawElementsBaseVertex", (GLsizei)per, glDrawElementsBaseVertex(prim, (GLsizei)per, type, at, base));
            else AUDIT_GL(draw, "glDrawElements", (GLsizei)per, glDrawElements(prim, (GLsizei)per, type, at));
            if (measure) h5q_geometry_draw_kind = 0;
        }
    } else {
        GLint first = draw->up_vertices ? up_base : (GLint)draw->start;
        for (int part = 0; part < parts; ++part) {
            if (part) { h5r_port_block_part(draw, part, &port); upload_block(3, &port, sizeof port); }
            AUDIT_GL(draw, "glDrawArrays", (GLsizei)per, glDrawArrays(prim, first + (GLint)(part * per), (GLsizei)per));
        }
    }
    if (void_verbose && G.pass.active) {
        h5r_gl_pass_use(&G.pass.current, (c[0].img ? 1u : 0u) |
            (zt.img && d->st.rs[7] ? 2u : 0u) | (zt.img && d->st.rs[52] ? 4u : 0u));
        ++G.pass.current.draws;
    }
    held_fence_flush();
    ++d->backend_draws;
    if (h5r_trace_frame) gl_check("draw");
}

/* ------------------------------------------------------------- copies */
static int gl_blit(h5r_device *d, const h5r_target *src, const uint32_t *sr, const h5r_target *dst, const uint32_t *dr, int linear)
{
    (void)d;
    own_thread();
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
    if (void_verbose) ++G.pass.blits;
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
    gl_tex *t = (gl_tex *)img->backend;
    if (!t || !t->name || t->compressed || t->depth) return 0;
    own_thread();
    if (void_verbose) ++G.pass.reads;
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
    h5gl_geometry_dirty = 1;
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
    if (void_verbose) h5r_route_drawn();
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
    uint64_t geometry_workload = d->frame_prims + 64ull * d->frame_draws;
    /* Cache bookkeeping stays on the renderer producer; GL calls use h5q. */
    static time_t cache_report_at;
    time_t cache_now = time(NULL);
    if (cache_now - cache_report_at >= 5) { h5pc_report(); cache_report_at = cache_now; }
    /* Present N waits for swap N-1 before this frame's fence replies, so the
     * swap stall is not buried in those replies and swap N stays in flight. */
    if (h5q_active) h5q_retire_open_swap();
    follow_window();
    gles_loading_frame(d);
    h5r_image *shown = h5r_present_image(d);
    if (G.surface == EGL_NO_SURFACE || !shown || !shown->backend) {
        gles_geometry_frame(geometry_workload > UINT32_MAX ? UINT32_MAX : (uint32_t)geometry_workload);
        frames_close();
        AUDIT_GL(flush, "glFlush", 0, glFlush());
        void_blocking_begin();
        usleep(16000);
        void_blocking_end();
        gl_pass_report();
        gl_audit_frame(0);
        return;
    }
    static EGLint window_w, window_h;           /* the last answer for this window */
    if (!void_android_window_size_due || void_android_window_size_due(G.window_serial) || window_w <= 0 || window_h <= 0) {
        window_w = ANativeWindow_getWidth(G.window); window_h = ANativeWindow_getHeight(G.window);
        if (void_android_display_presented) void_android_display_presented(G.window_serial, window_w, window_h);
    }
    const EGLint sw = window_w, sh = window_h;
    gl_tex *bb = (gl_tex *)shown->backend;
    /* Discard the same final depth as before, while its last interval is still
     * bound. Creating the plain FBO first can store it; reopening it afterwards
     * cannot undo that store and may create another implicit MSAA interval. */
    if (G.early_depth_discard && d->auto_depth && d->auto_depth->has_gpu &&
        d->backbuffer && shown == &d->backbuffer->img) {
        gl_tex *z = (gl_tex *)d->auto_depth->img.backend;
        int discarded = 0;
        for (int i = 0; z && i < G.fbo_count; ++i) {
            if (h5r_gl_final_depth(G.cur_fbo, G.fbos[i].fbo, G.fbos[i].color, bb->name,
                G.fbos[i].depth_rb, z->rb, G.fbos[i].face, G.fbos[i].level)) {
                gl_pass_discard(6);
                discarded = 1;
                break;
            }
        }
        if (void_verbose) {
            G.pass.early_discards += discarded;
            G.pass.skipped_reopens += !discarded;
        }
    }
    GLuint src = fbo_for(bb->name, GL_TEXTURE_2D, 0, 0, 0, 0);
    if (!G.early_depth_discard && d->auto_depth && d->auto_depth->has_gpu &&
        d->backbuffer && shown == &d->backbuffer->img) {
        gl_tex *z = (gl_tex *)d->auto_depth->img.backend;
        GLuint with_depth = fbo_for(bb->name, GL_TEXTURE_2D, 0, 0, z->rb, z->samples == bb->samples ? bb->samples : 0);
        AUDIT_GL(framebuffer, "glBindFramebuffer", with_depth, glBindFramebuffer(GL_FRAMEBUFFER, with_depth));
        gl_pass_discard(6);
    }
    /* The sampler also fences/flushes: discard final depth before it can
     * close the tile interval, in either attachment-policy mode. */
    gles_geometry_frame(geometry_workload > UINT32_MAX ? UINT32_MAX : (uint32_t)geometry_workload);
    int32_t x, y, w, h;
    h5r_fit(bb->width, bb->height, (uint32_t)sw, (uint32_t)sh, &x, &y, &w, &h);
    AUDIT_GL(framebuffer, "glBindFramebuffer", src, glBindFramebuffer(GL_READ_FRAMEBUFFER, src));
    AUDIT_GL(framebuffer, "glBindFramebuffer", 0, glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0));
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    if (w != sw || h != sh) { glClearColor(0, 0, 0, 1); AUDIT_GL(clear, "glClear", 0, glClear(GL_COLOR_BUFFER_BIT)); }
    /* the image is stored top-down; the window's rows go up: flip once */
    if (!gamma_present(d, bb, x, y, w, h)) {
        if (void_verbose) ++G.pass.blits;
        AUDIT_GL(blit, "glBlitFramebuffer", 0, glBlitFramebuffer(0, 0, (GLint)bb->width, (GLint)bb->height, x, y + h, x + w, y, GL_COLOR_BUFFER_BIT,
            abs(w - (int32_t)bb->width) <= 1 && abs(h - (int32_t)bb->height) <= 1 ? GL_NEAREST : GL_LINEAR));
    }
    route_present(x, y, w, h, sw, sh);
    int black = 0, black_late = 0;
    static int black_waits = -1; /* 1: the marker black-guard-original, the frame waits for its own sample */
    if (black_waits < 0) {
        black_waits = gles_pool_marker("black-guard-original");
        LOGGL("black-frame guard original=%d", black_waits);
    }
    if (!black_waits) {
        if (!G.black_guard.done && (G.black_guard.started || d->frame_draws)) {
            gl_black_probe args = { x, y, w, h, 0, G.black_guard.frames + 1 >= 600 };
            args.start = !args.stop && h5r_gl_black_due(&G.black_guard, d->frame_draws) && d->frame_draws && w > 0 && h > 0;
            black_late = 1;
            black = atomic_exchange(&gl_black_late, -1);
            if (black == -2) { black_waits = 1; black = -1; LOGGL("black-frame guard: the window cannot be copied; its samples wait"); }
            if (h5q_active) {
                gl_black_probe *p = h5q_begin(gl_black_probe_run, sizeof *p);
                *p = args;
                h5q_end(p, 0);
            } else gl_black_probe_run(&args);
        }
    } else if (h5r_gl_black_due(&G.black_guard, d->frame_draws) && d->frame_draws && w > 0 && h > 0) {
        gl_black_read args = { x, y, w, h, &black };
        if (h5q_active) {
            gl_black_read *p = h5q_begin(gl_black_read_run, sizeof *p);
            *p = args;
            h5q_end(p, 1);
        } else gl_black_read_run(&args);
    }
    /* A slot's image waits in the queue: at interval 0 the next one would replace it. */
    int swap = h5r_slots_queue() || (d->pp[13] != 0x80000000u && void_port_vsync_paced());
    if (swap != G.swap_applied && eglSwapInterval(G.display, swap)) G.swap_applied = swap;
    frames_close();
    if (!(G.frame & 63)) buffers_trim();
    if (h5q_active) {
        /* Queues swap N and returns. Its EGL error is applied at present N+1. */
        AUDIT_GL_RESULT(EGLBoolean, swap, "eglSwapBuffers", 0, eglSwapBuffers(G.display, G.surface));
        gl_audit_frame(1);
        if (black_late ? h5r_gl_black_late(&G.black_guard, d->frame_draws, black) : h5r_gl_black_present(&G.black_guard, d->frame_draws, black)) black_guard_switch(d);
    } else
    {
        const h5r_frame_slot frame = h5r_slots_current();
        gl_slots_before_swap(G.display, G.surface, &frame);
        void_blocking_begin();
        EGLBoolean swapped = AUDIT_GL_RESULT(EGLBoolean, swap, "eglSwapBuffers", 0, eglSwapBuffers(G.display, G.surface));
        void_blocking_end();
        if (swapped) {
            h5r_renderer_presented();
            if (black_late ? h5r_gl_black_late(&G.black_guard, d->frame_draws, black) : h5r_gl_black_present(&G.black_guard, d->frame_draws, black)) black_guard_switch(d);
        }
        else if (eglGetError() == EGL_CONTEXT_LOST) h5r_renderer_failed(1, "eglSwapBuffers: EGL_CONTEXT_LOST");
        if (swapped) gl_slots_after_swap(G.display, G.surface, &frame);
        gl_audit_frame(swapped);
    }
    gl_pass_report();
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
    if (h5q_active && type == 8) {
        q->event = h5q_event_new();
        if (!q->event) h5r_renderer_failed(0, "OpenGL ES event query allocation failed");
    }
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
                AUDIT_GL(flush, "event query flush", 0, h5q_event_issue(q->event));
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
            int ready = h5q_event_ready(q->event);
            if (ready < 0) h5r_renderer_failed(1, "OpenGL ES event query could not establish completion");
            if (!ready) return 0;
            *value = 1;
            return 1;
        }
        if (q->fence) {
            /* The fence was submitted at Issue(END). */
            GLenum r = AUDIT_GL_RESULT(GLenum, wait, "glClientWaitSync", 0, glClientWaitSync(q->fence, 0, 0));
            if (r == GL_TIMEOUT_EXPIRED) return 0;
            if (r == GL_WAIT_FAILED && !h5q_finish_valid())
                h5r_renderer_failed(1, "OpenGL ES event fence wait and finish failed");
        } else if (!h5q_finish_valid()) {
            h5r_renderer_failed(1, "OpenGL ES event fence creation and finish failed");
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

int h5r_gles_query_wait_prepare(h5r_query *hq, h5r_query_wait *wait)
{
    *wait = (h5r_query_wait){0};
    if (!h5q_active || !h5q_event_block_enabled || hq->type != 8 ||
        hq->dev->be != &h5r_gles_backend || !hq->backend) return 0;
    h5q_event *e = ((gl_query *)hq->backend)->event;
    if (!e || !e->issued) return 0;
    uint64_t generation = e->issued; /* Producer fields only while machine-owned. */
    /* Queue-delayed handover must sleep too. Only an explicit capacity refusal
     * retains the old demand commands + 50 us backoff. */
    if (atomic_load_explicit(&e->watch_generation, memory_order_acquire) != generation &&
        atomic_load_explicit(&e->watch_refused_generation, memory_order_acquire) == generation) return 0;
    atomic_fetch_add_explicit(&e->refs, 1, memory_order_relaxed);
    *wait = (h5r_query_wait){e, generation};
    return 1;
}

void h5r_gles_query_wait(h5r_query_wait *wait)
{
    h5q_event *e = wait->event;
    if (!e) return;
    /* No query/backend pointers or mutable producer generation cross the wait. */
    h5q_event_wait_status(&e->completed, &e->failed, &e->watch_generation,
        &e->watch_refused_generation, wait->generation);
    h5q_event_release(e);
    wait->event = NULL;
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
    static const int ps[] = { H5R_BUILTIN_FILTER_CUBIC, H5R_BUILTIN_FILTER_EASU, H5R_BUILTIN_FILTER_RCAS, H5R_BUILTIN_FILTER_SGSR };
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
    int i;
    for (i = 0; i < G.fbo_count && G.fbos[i].fbo != fbo; ++i) {}
    if (G.filter_fbo_check_every_pass || i == G.fbo_count || !G.fbos[i].filter_ok) {
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            if (i < G.fbo_count) G.fbos[i].filter_ok = 0;
            return 0;
        }
        if (i < G.fbo_count) G.fbos[i].filter_ok = 1;
    }
    /* UIFILTER1_DISCARD: only this complete overwrite; UI blend targets retain their colour. */
#ifndef H5R_FILTER_DISCARD
#define H5R_FILTER_DISCARD 1
#endif
#if H5R_FILTER_DISCARD
    gl_pass_discard(1);
#endif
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
    if (void_verbose && G.pass.active) {
        h5r_gl_pass_use(&G.pass.current, 1);
        ++G.pass.current.draws;
    }
    AUDIT_GL(draw, "glDrawArrays", 4, glDrawArrays(GL_TRIANGLE_STRIP, 0, 4));
    glBindSampler(31, 0);
    G.sampler_unit[31] = 0;
    return 1;
}

static int gl_filter(h5r_device *d, h5r_image *src, h5r_image *dst, h5r_image *tmp, int mode, float con)
{
    own_thread();
    gl_tex *s = (gl_tex *)src->backend, *t = (gl_tex *)dst->backend, *m = tmp ? (gl_tex *)tmp->backend : NULL;
    if (!s || !t || s->depth || t->depth || s->compressed || mode < 1 || mode > 3) return 0;
    int kind = mode == 3 ? 3 : mode - 1;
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
        programs, stages, G.sampler_count, G.fbo_count, copies, (G.uniforms.size + G.stream.size) >> 20);
}

static void gl_finish(h5r_device *d)
{
    (void)d;
    own_thread();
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
