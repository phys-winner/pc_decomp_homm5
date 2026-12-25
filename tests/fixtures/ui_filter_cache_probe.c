/* The production h5r_ui_cache.c over a small backend on this PC's OpenGL ES (a WGL ES 3.x context): every frame of
 * a scripted interface is drawn twice, through the cache and directly, and the pictures are compared.
 * argv: vertex.glsl color.glsl texture.glsl picture.rgba scenario counting
 * Exit 77: no OpenGL ES context here. Built by test_ui_filter_cache.py. */
#include <windows.h>
#undef GPTR
#define GL_GLES_PROTOTYPES 0
#include <GLES3/gl31.h>
#include "h5r_internal.h"
#include "h5r_spec.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint8_t arena[4 << 20];
int stub_original, void_verbose = 1;
struct stub_limits d3d_gl_limits = { 8192 };
h5r_lib h5r_shader_library;

/* ------------------------------------------------------------------ OpenGL ES */
#define FUNCS(X) X(PFNGLGETSTRINGPROC, glGetString) X(PFNGLCREATESHADERPROC, glCreateShader) X(PFNGLSHADERSOURCEPROC, glShaderSource) \
    X(PFNGLCOMPILESHADERPROC, glCompileShader) X(PFNGLGETSHADERIVPROC, glGetShaderiv) X(PFNGLGETSHADERINFOLOGPROC, glGetShaderInfoLog) \
    X(PFNGLCREATEPROGRAMPROC, glCreateProgram) X(PFNGLATTACHSHADERPROC, glAttachShader) X(PFNGLLINKPROGRAMPROC, glLinkProgram) \
    X(PFNGLGETPROGRAMIVPROC, glGetProgramiv) X(PFNGLUSEPROGRAMPROC, glUseProgram) X(PFNGLGENTEXTURESPROC, glGenTextures) \
    X(PFNGLDELETETEXTURESPROC, glDeleteTextures) X(PFNGLBINDTEXTUREPROC, glBindTexture) X(PFNGLACTIVETEXTUREPROC, glActiveTexture) \
    X(PFNGLTEXSTORAGE2DPROC, glTexStorage2D) X(PFNGLTEXSUBIMAGE2DPROC, glTexSubImage2D) X(PFNGLGENERATEMIPMAPPROC, glGenerateMipmap) \
    X(PFNGLTEXPARAMETERIPROC, glTexParameteri) X(PFNGLGENFRAMEBUFFERSPROC, glGenFramebuffers) X(PFNGLBINDFRAMEBUFFERPROC, glBindFramebuffer) \
    X(PFNGLFRAMEBUFFERTEXTURE2DPROC, glFramebufferTexture2D) X(PFNGLVIEWPORTPROC, glViewport) X(PFNGLCLEARCOLORPROC, glClearColor) \
    X(PFNGLCLEARPROC, glClear) X(PFNGLREADPIXELSPROC, glReadPixels) X(PFNGLENABLEPROC, glEnable) X(PFNGLDISABLEPROC, glDisable) \
    X(PFNGLBLENDFUNCPROC, glBlendFunc) X(PFNGLGENBUFFERSPROC, glGenBuffers) X(PFNGLBINDBUFFERPROC, glBindBuffer) \
    X(PFNGLBUFFERDATAPROC, glBufferData) X(PFNGLBINDBUFFERBASEPROC, glBindBufferBase) X(PFNGLVERTEXATTRIBPOINTERPROC, glVertexAttribPointer) \
    X(PFNGLENABLEVERTEXATTRIBARRAYPROC, glEnableVertexAttribArray) X(PFNGLDISABLEVERTEXATTRIBARRAYPROC, glDisableVertexAttribArray) \
    X(PFNGLDRAWARRAYSPROC, glDrawArrays) X(PFNGLDRAWELEMENTSPROC, glDrawElements) X(PFNGLGENVERTEXARRAYSPROC, glGenVertexArrays) \
    X(PFNGLBINDVERTEXARRAYPROC, glBindVertexArray) X(PFNGLGETERRORPROC, glGetError) X(PFNGLFINISHPROC, glFinish)
#define DECLARE(T, N) static T N;
FUNCS(DECLARE)

static void *gl_proc(const char *name)
{
    void *p = (void *)wglGetProcAddress(name);
    if (!p) p = (void *)GetProcAddress(GetModuleHandleA("opengl32.dll"), name);
    return p;
}

static int gl_open(void)
{
    WNDCLASSA wc = { CS_OWNDC, DefWindowProcA, 0, 0, GetModuleHandleA(NULL), NULL, NULL, NULL, NULL, "h5probe" };
    RegisterClassA(&wc);
    HWND w = CreateWindowA("h5probe", "", WS_POPUP, 0, 0, 8, 8, NULL, NULL, wc.hInstance, NULL);
    HDC dc = GetDC(w);
    PIXELFORMATDESCRIPTOR pfd = { sizeof pfd, 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32 };
    SetPixelFormat(dc, ChoosePixelFormat(dc, &pfd), &pfd);
    HGLRC first = wglCreateContext(dc);
    if (!first || !wglMakeCurrent(dc, first)) return 0;
    typedef HGLRC(WINAPI *create_t)(HDC, HGLRC, const int *);
    create_t create = (create_t)(void *)wglGetProcAddress("wglCreateContextAttribsARB");
    int attributes[] = { 0x2091, 3, 0x2092, 1, 0x9126, 0x00000004, 0 };   /* 3.1, ES2 profile bit */
    HGLRC es = create ? create(dc, NULL, attributes) : NULL;
    if (!es || !wglMakeCurrent(dc, es)) return 0;
#define LOAD(T, N) if (!(N = (T)gl_proc(#N))) { fprintf(stderr, "no %s\n", #N); return 0; }
    FUNCS(LOAD)
    fprintf(stderr, "%s | %s\n", (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION));
    return 1;
}

static char *read_all(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "missing %s\n", path); exit(2); }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *t = (char *)calloc(1, (size_t)n + 1);
    if (fread(t, 1, (size_t)n, f) != (size_t)n) exit(2);
    fclose(f);
    if (size) *size = (size_t)n;
    return t;
}

/* ------------------------------------------------------------------ the renderer's objects */
static void *hosts[4096];
static uint32_t host_count = 1;
void *void_com_host(uint32_t guest) { return hosts[guest]; }
static uint32_t host_id(void *p) { hosts[host_count] = p; return host_count++; }

typedef struct { GLuint name, fbo; } gl_image;
static int dead_draws, live_textures;

static h5r_texture *texture_make(uint32_t w, uint32_t h, uint32_t levels, int target)
{
    h5r_texture *t = (h5r_texture *)calloc(1, sizeof *t);
    gl_image *g = (gl_image *)calloc(1, sizeof *g);
    t->width = w; t->height = h; t->levels = levels; t->rtype = D3DRTYPE_TEXTURE; t->has_gpu = 1;
    t->img.width = w; t->img.height = h; t->img.levels = levels; t->img.render_target = target; t->img.backend = g;
    glGenTextures(1, &g->name);
    glBindTexture(GL_TEXTURE_2D, g->name);
    glTexStorage2D(GL_TEXTURE_2D, (GLsizei)levels, GL_RGBA8, (GLsizei)w, (GLsizei)h);
    if (target) {
        glGenFramebuffers(1, &g->fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, g->fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g->name, 0);
        glViewport(0, 0, (GLsizei)w, (GLsizei)h);
        glClearColor(1, 0, 1, 1);           /* texels nobody filled show */
        glClear(GL_COLOR_BUFFER_BIT);
    }
    ++live_textures;
    return t;
}
h5r_texture *h5r_texture_new(h5r_device *d, uint32_t rtype, uint32_t w, uint32_t h, uint32_t depth, uint32_t levels, uint32_t usage,
    uint32_t format, uint32_t pool)
{
    (void)d; (void)rtype; (void)depth; (void)usage; (void)format; (void)pool;
    return texture_make(w, h, levels, 1);
}
uint32_t h5r_texture_wrap(h5r_texture *t) { return host_id(t); }
uint32_t h5r_texture_surface(h5r_texture *t, uint32_t face, uint32_t level)
{
    (void)face; (void)level;
    h5r_surface *s = (h5r_surface *)calloc(1, sizeof *s);
    s->container = t; s->width = t->width; s->height = t->height;
    return host_id(s);
}
uint32_t h5r_decl_create(h5r_device *d, uint32_t elements, uint32_t fvf)
{
    (void)d; (void)elements;
    if (fvf != 0x102u) { fprintf(stderr, "fvf %X\n", fvf); exit(3); }
    h5r_decl *v = (h5r_decl *)calloc(1, sizeof *v);
    v->count = 2;
    v->el[0] = (d3d_vertex_element){ 0, 0, 2, 0, 0 };
    v->el[1] = (d3d_vertex_element){ 0, 12, 1, 5, 0 };
    return host_id(v);
}
void void_com_release(void_com_object *o) { (void)o; --live_textures; }

static double view_scale = 1.0;             /* the interface over a smaller scene */
static h5r_surface *screen;
void h5r_scale_rect(const h5r_device *d, const uint32_t in[4], uint32_t out[4])
{
    double k = d->rt[0] == d->backbuffer ? view_scale : 1.0;
    int32_t l = (int32_t)lround((int32_t)in[0] * k), t = (int32_t)lround((int32_t)in[1] * k);
    out[0] = (uint32_t)l; out[1] = (uint32_t)t;
    out[2] = (uint32_t)((int32_t)lround((in[0] + (double)in[2]) * k) - l);
    out[3] = (uint32_t)((int32_t)lround((in[1] + (double)in[3]) * k) - t);
}
const uint32_t *h5r_stage_states(h5r_device *d, uint32_t stage, uint32_t scratch[14]) { (void)scratch; return d->st.ss[stage]; }
void void_log(const char *format, ...) { va_list a; va_start(a, format); vfprintf(stderr, format, a); va_end(a); fputc('\n', stderr); }

/* ------------------------------------------------------------------ the backend */
static char *vs_text, *ps_text[2];
static int counting;
typedef struct { uint64_t key; GLuint name; uint64_t generation; float constants[5][4]; } program;
static program programs[64];
static int program_count;
static GLuint ubo[2], vbo, ebo;

static GLuint shader(GLenum kind, const char *defines, const char *body)
{
    const char *parts[] = { "#version 310 es\n", defines, body };
    GLuint s = glCreateShader(kind);
    glShaderSource(s, 3, parts, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[4000]; glGetShaderInfoLog(s, sizeof log, NULL, log); fprintf(stderr, "%s\n", log); exit(4); }
    return s;
}

static program *program_get(int texture_only, int filter, int alpha_func, int color_mode)
{
    uint64_t key = 1u | (uint64_t)texture_only << 1 | (uint64_t)filter << 4 | (uint64_t)alpha_func << 12 | (uint64_t)color_mode << 16;
    for (int i = 0; i < program_count; ++i) if (programs[i].key == key) return &programs[i];
    char defines[600];
    int n = 0;
    for (int i = 0; i < 16; ++i) n += snprintf(defines + n, sizeof defines - n, "#define H5R_IN_%d %d\n", i, i == 3 ? color_mode : 0);
    snprintf(defines + n, sizeof defines - n, "#define H5R_FOG_DEPTH 0\n");
    GLuint vs = shader(GL_VERTEX_SHADER, defines, vs_text);
    snprintf(defines, sizeof defines, "#define H5R_ALPHA_FUNC %d\n#define H5R_FOG 0\n#define H5R_UI_FILTER %d\n", alpha_func, filter);
    GLuint fs = shader(GL_FRAGMENT_SHADER, defines, ps_text[texture_only]);
    program *p = &programs[program_count++];
    p->key = key; p->generation = ~0ull;
    p->name = glCreateProgram();
    glAttachShader(p->name, vs); glAttachShader(p->name, fs);
    glLinkProgram(p->name);
    GLint ok = 0;
    glGetProgramiv(p->name, GL_LINK_STATUS, &ok);
    if (!ok) { fprintf(stderr, "link\n"); exit(4); }
    return p;
}

static uint64_t atlas_draws, screen_draws, atlas_reads, mixed, whole, screen_runs, max_runs;
int void_port_filter(int ui) { (void)ui; return 3; }
static void backend_draw(h5r_device *d, const h5r_draw *draw)
{
    ++d->backend_draws;
    h5r_surface *rt = d->rt[0];
    gl_image *target = (gl_image *)rt->container->img.backend;
    uint32_t view[4];
    if (rt == d->backbuffer) { ++screen_draws; ++screen_runs; atlas_reads += (draw->ui_filter & 7) == H5R_UI_NEAREST; } else ++atlas_draws;
    glBindFramebuffer(GL_FRAMEBUFFER, target->fbo);
    h5r_scale_rect(d, d->st.viewport, view);
    glViewport((GLint)view[0], (GLint)view[1], (GLsizei)view[2], (GLsizei)view[3]);
    const h5r_decl *decl = (const h5r_decl *)d->st.decl;
    int color = 0;
    for (int i = 0; i < decl->count; ++i) color |= decl->el[i].usage == 6;
    program *p = program_get(draw->ps == &h5r_shader_library.shaders[1], draw->ui_filter, draw->alpha_func, color);
    glUseProgram(p->name);
    if (p->generation != d->constant_generation[0]) {       /* the GLES renderer's constant cache */
        p->generation = d->constant_generation[0];
        memcpy(p->constants, d->st.vs_f[10], 64);
        memcpy(p->constants[4], d->st.vs_f[16], 16);
    }
    glBindBuffer(GL_UNIFORM_BUFFER, ubo[0]);
    glBufferData(GL_UNIFORM_BUFFER, sizeof p->constants, p->constants, GL_STREAM_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, ubo[0]);
    float port[7][4] = { { -1.0f, 1.0f / (float)d->st.viewport[2], 1.0f / (float)d->st.viewport[3], 0 }, { draw->alpha_ref } };
    glBindBuffer(GL_UNIFORM_BUFFER, ubo[1]);
    glBufferData(GL_UNIFORM_BUFFER, sizeof port, port, GL_STREAM_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER, 3, ubo[1]);

    const uint8_t *vertices; uint32_t bytes, stride;
    if (draw->up_vertices) { vertices = (const uint8_t *)draw->up_vertices; bytes = draw->up_vertex_bytes; stride = draw->up_stride; }
    else {
        const h5r_buffer *vb = (const h5r_buffer *)d->st.streams[0];
        stride = d->st.stream_stride[0];
        uint32_t skip = d->st.stream_offset[0] + (uint32_t)draw->base_vertex * stride;
        vertices = arena + vb->shadow + skip; bytes = vb->size - skip;
    }
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, bytes, vertices, GL_STREAM_DRAW);
    for (GLuint i = 0; i < 6; ++i) glDisableVertexAttribArray(i);
    for (int i = 0; i < decl->count; ++i) {
        const d3d_vertex_element *e = &decl->el[i];
        GLuint at = e->usage == 0 ? 0u : e->usage == 5 ? 2u : 3u;
        glEnableVertexAttribArray(at);
        const void *offset = (const void *)(uintptr_t)e->offset;
        if (e->type == 4) glVertexAttribPointer(at, 4, GL_UNSIGNED_BYTE, GL_TRUE, (GLsizei)stride, offset);
        else if (e->type == 6) glVertexAttribPointer(at, 2, GL_SHORT, GL_FALSE, (GLsizei)stride, offset);
        else glVertexAttribPointer(at, e->type + 1, GL_FLOAT, GL_FALSE, (GLsizei)stride, offset);
    }
    const h5r_texture *t = (const h5r_texture *)d->st.textures[0];
    if (!t || t->dead) { ++dead_draws; return; }
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D, ((gl_image *)t->img.backend)->name);
    const uint32_t *ss = d->st.ss[0];
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, t->levels > 1 && ss[7] ? (GLint)GL_LINEAR_MIPMAP_LINEAR : (GLint)GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, ss[5] == 1 ? GL_NEAREST : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, ss[1] == 1 ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, ss[2] == 1 ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    if (counting) { glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE); }
    else if (d->st.rs[27]) {
        glEnable(GL_BLEND);
        glBlendFunc(d->st.rs[19] == 2 ? GL_ONE : GL_SRC_ALPHA, d->st.rs[20] == 2 ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA);
    } else glDisable(GL_BLEND);
    if (draw->indexed) {
        const uint8_t *indices = draw->up_indices ? (const uint8_t *)draw->up_indices
            : arena + ((const h5r_buffer *)d->st.indices)->shadow + 2u * draw->start;
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, draw->count * 2u, indices, GL_STREAM_DRAW);
        glDrawElements(GL_TRIANGLES, (GLsizei)draw->count, GL_UNSIGNED_SHORT, NULL);
    } else glDrawArrays(GL_TRIANGLES, (GLint)draw->start, (GLsizei)draw->count);
}
static const h5r_backend backend = { backend_draw };

/* ------------------------------------------------------------------ the interface */
typedef struct { float x, y, z; int16_t u, v; uint32_t color; float pad; } vertex;     /* 24 bytes */
enum { SCREEN_W = 1280, SCREEN_H = 720, VB = 64, VB_QUADS = 256, IB = 200000, BASE = 40, IB_START = 18 };
static h5r_device device;
static h5r_buffer vb = { 0 }, ib = { 0 };
static h5r_decl decl;
static uint32_t rng = 12345;
static uint32_t next(void) { rng = rng * 1664525u + 1013904223u; return rng >> 8; }

static void quad(int q, float x, float y, float w, float h, float u0, float v0, float u1, float v1, uint32_t color)
{
    vertex *v = (vertex *)(arena + VB) + BASE + 4 * q;
    const float xs[2] = { x, x + w }, ys[2] = { y, y + h }, us[2] = { u0, u1 }, vs[2] = { v0, v1 };
    for (int i = 0; i < 4; ++i)
        v[i] = (vertex){ xs[i & 1], ys[i >> 1], 0.25f, (int16_t)(us[i & 1] * 8.0f), (int16_t)(vs[i >> 1] * 8.0f), color, 0 };
}

/* One batch of the interface, through the cache or directly. */
static void batch(h5r_texture *t, int quads, int filter, int alpha_func, float alpha_ref, int texture_only, int cached)
{
    h5r_device *d = &device;
    if (d->st.textures[0] != t) {                           /* the engine sets what changed, no more */
        d->st.textures[0] = t;
        d->st.vs_f[16][0] = 1.0f / (8.0f * (float)t->width);
        d->st.vs_f[16][1] = 1.0f / (8.0f * (float)t->height);
        ++d->constant_generation[0];
    }
    h5r_draw draw;
    memset(&draw, 0, sizeof draw);
    draw.primitive = 4; draw.indexed = 1; draw.start = IB_START; draw.count = 6u * (uint32_t)quads;
    draw.base_vertex = BASE - 3; draw.num_vertices = 4u * (uint32_t)quads;
    draw.vs = &h5r_shader_library.shaders[0];
    draw.ps = &h5r_shader_library.shaders[texture_only ? 1 : 2];
    draw.ui_filter = filter; draw.alpha_func = alpha_func; draw.alpha_ref = alpha_ref;
    uint64_t before = atlas_reads;
    if (cached && h5r_ui_cache_draw(d, &draw)) { mixed += screen_runs > 1; if (screen_runs > max_runs) max_runs = screen_runs; whole += atlas_reads != before; screen_runs = 0; return; }
    backend_draw(d, &draw);
    screen_runs = 0;
}

static h5r_texture *image(const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t levels, uint32_t source_w, uint32_t source_h, uint32_t sx,
    uint32_t sy, int alpha)
{
    h5r_texture *t = texture_make(w, h, levels, 0);
    uint8_t *p = (uint8_t *)malloc((size_t)w * h * 4);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const uint8_t *s = rgba + 4 * ((size_t)((sy + y) % source_h) * source_w + (sx + x) % source_w);
            uint8_t *o = p + 4 * ((size_t)y * w + x);
            memcpy(o, s, 4);
            if (alpha) {                                    /* round icons with a soft rim, holes, noise */
                float dx = (float)(x % 64) - 31.5f, dy = (float)(y % 64) - 31.5f, r = 30.0f - sqrtf(dx * dx + dy * dy);
                o[3] = (uint8_t)(r <= 0 ? 0 : r >= 3 ? 255 : r * 85.0f);
                if (alpha == 2 && (x * 7 + y * 13) % 29 == 0) o[3] = (uint8_t)(x * 5);
                if (alpha == 3) { for (int c = 0; c < 3; ++c) o[c] = (uint8_t)(o[c] * o[3] / 255); if (!o[3]) o[0] = (uint8_t)(x % 64 < 8 ? 90 : 0); }
            } else o[3] = 255;
        }
    glBindTexture(GL_TEXTURE_2D, ((gl_image *)t->img.backend)->name);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, (GLsizei)w, (GLsizei)h, GL_RGBA, GL_UNSIGNED_BYTE, p);
    if (levels > 1) glGenerateMipmap(GL_TEXTURE_2D);
    free(p);
    h5r_ui_cache_written(t);
    return t;
}

static uint8_t shots[2][SCREEN_W * 2 * SCREEN_H * 2 * 4];

int main(int argc, char **argv)
{
    if (argc < 7) return 2;
    if (!gl_open()) return 77;
    vs_text = read_all(argv[1], NULL); ps_text[0] = read_all(argv[2], NULL); ps_text[1] = read_all(argv[3], NULL);
    size_t picture_size;
    uint8_t *raw = (uint8_t *)read_all(argv[4], &picture_size);
    uint32_t pw, ph; memcpy(&pw, raw, 4); memcpy(&ph, raw + 4, 4);
    const uint8_t *picture = raw + 8;
    int scenario = atoi(argv[5]);
    counting = atoi(argv[6]);
    static h5r_lib_shader library[3];
    library[0].hash = 0xF2620252B1D9464Aull;
    library[1].hash = 0x8C595128655B72BEull; library[2].hash = 0xE694C69233DF84C3ull;
    for (int i = 1; i < 3; ++i) { library[i].pixel = 1; library[i].major = 1; library[i].minor = 1; library[i].samplers = 1; }
    h5r_shader_library.shaders = library; h5r_shader_library.shader_count = 3;
    GLuint vao;
    glGenVertexArrays(1, &vao); glBindVertexArray(vao);
    glGenBuffers(2, ubo); glGenBuffers(1, &vbo); glGenBuffers(1, &ebo);

    /* scenario: ui filter = 2 bicubic, 3 EASU, 5 SGSR; tens: 0 plain, 1 scaled canvas with fractional pixels, 2 = 150 %, 3 no quads over each other */
    int filter = scenario % 10, layout = scenario / 10;
    if (scenario >= 100) { stub_original = 1; layout = 0; }
    view_scale = layout == 1 ? 1.37 : 1.0;
    float zoom = layout == 2 ? 1.5f : 2.0f;
    uint32_t out_w = (uint32_t)lround(SCREEN_W * view_scale), out_h = (uint32_t)lround(SCREEN_H * view_scale);
    h5r_texture *targets[2];
    h5r_surface surfaces[2];
    memset(surfaces, 0, sizeof surfaces);
    for (int i = 0; i < 2; ++i) {
        targets[i] = texture_make(out_w, out_h, 1, 1);
        surfaces[i].container = targets[i]; surfaces[i].width = SCREEN_W; surfaces[i].height = SCREEN_H;
    }
    screen = &surfaces[0];
    h5r_device *d = &device;
    d->be = &backend;
    decl.count = 3;
    decl.el[0] = (d3d_vertex_element){ 0, 0, 2, 0, 0 };
    decl.el[1] = (d3d_vertex_element){ 0, 12, 6, 5, 0 };
    decl.el[2] = (d3d_vertex_element){ 0, 16, 4, 6, 0 };
    d->st.decl = &decl;
    vb.shadow = VB - 0; vb.size = sizeof(vertex) * (BASE + 4 * VB_QUADS);
    ib.shadow = IB; ib.size = 2 * (IB_START + 6 * VB_QUADS); ib.format = 101;
    d->st.streams[0] = &vb; d->st.stream_stride[0] = sizeof(vertex); d->st.stream_freq[0] = 1;
    d->st.indices = &ib;
    uint16_t *index = (uint16_t *)(arena + IB) + IB_START;
    for (int q = 0; q < VB_QUADS; ++q) {
        static const uint8_t order[2][6] = { { 0, 1, 2, 2, 1, 3 }, { 0, 1, 3, 0, 3, 2 } };
        for (int i = 0; i < 6; ++i) index[6 * q + i] = (uint16_t)(3 + 4 * q + order[q % 5 == 4][i]);
    }
    d->st.viewport[2] = SCREEN_W; d->st.viewport[3] = SCREEN_H; d->st.viewport_z[1] = 1.0f;
    d->st.vs_f[10][0] = 2.0f / SCREEN_W; d->st.vs_f[10][3] = -1.0f;
    d->st.vs_f[11][1] = -2.0f / SCREEN_H; d->st.vs_f[11][3] = 1.0f;
    d->st.vs_f[12][2] = 1.0f; d->st.vs_f[13][3] = 1.0f;
    d->st.ss[0][1] = d->st.ss[0][2] = 3; d->st.ss[0][5] = d->st.ss[0][6] = d->st.ss[0][7] = 2;

    h5r_texture *panel = image(picture, 256, 256, 1, pw, ph, 0, ph > 300 ? ph - 256 : 0, 0);
    h5r_texture *icons = image(picture, 512, 256, 1, pw, ph, 100, 40, 2);
    h5r_texture *glow = image(picture, 256, 128, 1, pw, ph, 300, 90, 3);
    h5r_texture *mipped = image(picture, 256, 256, 9, pw, ph, 50, 200, 1);
    h5r_texture *film = NULL, *brief = NULL;

    long long compared = 0, differing = 0, over = 0, total_kept_frames = 0;
    int worst = 0, premultiplied = 0, steady_worst = 0;
    double fetches[2] = { 0, 0 }, steady[2] = { 0, 0 };
    enum { FRAMES = 26 };
    for (int frame = 0; frame < FRAMES; ++frame) {
        d->frame = 100u + (uint32_t)frame;
        if (frame == 9) {                                   /* new texels in the atlas of icons, one icon changed */
            uint8_t patch[24 * 24 * 4];
            for (int i = 0; i < (int)sizeof patch; ++i) patch[i] = (uint8_t)next();
            glBindTexture(GL_TEXTURE_2D, ((gl_image *)icons->img.backend)->name);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 20, 18, 24, 24, GL_RGBA, GL_UNSIGNED_BYTE, patch);
            h5r_ui_cache_written(icons);
        }
        if (frame == 15) { h5r_texture *old = glow; glow = image(picture, 256, 128, 1, pw, ph, 700, 10, 3); old->dead = 1; h5r_ui_cache_forget(old); }
        int shot = frame % 3 != 1 || frame > 20;
        for (int cached = 1; cached >= 0; --cached) {
            uint32_t seed = rng;
            d->backbuffer = d->rt[0] = &surfaces[cached ? 0 : 1];
            glBindFramebuffer(GL_FRAMEBUFFER, ((gl_image *)targets[cached ? 0 : 1]->img.backend)->fbo);
            glClearColor(counting ? 0.0f : 0.2f, counting ? 0.0f : 0.35f, counting ? 0.0f : 0.3f, counting ? 0.0f : 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            uint32_t *rs = d->st.rs;
            /* the game's inset of half a texel where a quad is magnified, positions half a pixel off or not */
            float off = layout == 1 ? 0.0f : -0.5f;
            rs[27] = 0;
            int q = 0;
            for (int i = 0; i < 4; ++i, ++q)
                quad(q, off + (float)(i * 300), off + 560.0f, 256 * zoom * 0.55f, 256 * zoom * 0.3f, 0.5f, 0.5f + 60.0f * (float)i, 140.5f,
                     70.5f + 60.0f * (float)i, 0xFFFFFFFFu);
            if (layout != 3) batch(panel, q, filter, 0, 0, frame & 1 ? 1 : 0, cached);
            /* the sampler's addressing at the edge of a texture, clamped later */
            d->st.ss[0][1] = d->st.ss[0][2] = frame < 12 ? 1 : 3;
            quad(0, off + 20, off + 542, 60, 60, 0, 0, 20, 20, 0xFFFFFFFFu);
            batch(panel, 1, filter, 0, 0, 0, cached);
            d->st.ss[0][1] = d->st.ss[0][2] = 3;
            /* a texture the engine frees in the frame its quad became stable */
            if (frame >= 17 && frame < 20) {
                if (frame == 17 && cached) brief = image(picture, 64, 64, 1, pw, ph, 210, 33, 0);
                quad(0, off + 90, off + 542, 60, 60, 0.5f, 0.5f, 63.5f, 63.5f, 0xFFFFFFFFu);
                batch(brief, 1, filter, 0, 0, 0, cached);
            }
            /* icons: straight alpha, fades, one of them moving, one turned around, one overlapping its neighbour */
            rs[27] = 1; rs[19] = 5; rs[20] = 6;
            q = 0;
            for (int i = 0; i < 32; ++i, ++q) {
                float x = (float)(i % 8 * 140 + 20), y = (float)(i / 8 * 135 + 6), u = (float)(i % 8 * 64), v = (float)(i / 8 % 4 * 64);
                uint32_t fade = i % 5 == 1 ? (uint32_t)(40 + 8 * frame) << 24 | 0xC0E0FFu : 0xFFFFFFFFu;
                if (i == 11 && layout != 3) x += (float)(3 * frame);
                if (i == 12) quad(q, off + x, off + y, 64 * zoom, 64 * zoom, u + 63.5f, v + 0.5f, u + 0.5f, v + 63.5f, fade);
                else quad(q, off + x, off + y, 64 * zoom + (float)(i % 3) - (i == 13 ? (float)frame : 0.0f), 64 * zoom - (float)(i % 2), u + 0.5f, v + 0.5f, u + 63.5f, v + 63.5f, fade);
            }
            batch(icons, q, filter, 0, 0, 0, cached);
            /* a long batch, every third quad new in each frame: more runs than a batch may be split into */
            for (q = 0; q < 90; ++q)
                quad(q, off + (float)(q % 45 * 25), off + 270.0f + (float)(q / 45 * 135), 20.0f + (float)(q % 7) + (q % 3 ? 0.0f : (float)frame * 0.25f),
                     q % 11 == 4 ? 70.0f : 22.0f, 0.5f + (float)(q * 16 % 448), 0.5f, 31.5f + (float)(q * 16 % 448), 15.5f, 0xFFFFFFFFu);
            batch(icons, q, filter, 0, 0, 0, cached);
            /* a cut-out with a fade, then an opaque one */
            quad(0, off + 1130, off + 400, 100, 100, 0.5f, 0.5f, 63.5f, 63.5f, 0x90FFFFFFu);
            if (layout != 3) batch(icons, 1, filter, 7, 128, 0, cached);
            quad(0, off + 1130, off + 505, 100, 100, 64.5f, 0.5f, 127.5f, 63.5f, 0xFFFFFFFFu);
            if (layout != 3) batch(icons, 1, filter, 7, 128, 0, cached);
            /* premultiplied and emissive */
            rs[19] = 2; rs[20] = 6;
            for (q = 0; q < 4; ++q)
                quad(q, off + (float)(200 + 220 * q), off + 580, 64 * zoom * 1.3f, 64 * zoom, 0.5f + 64.0f * (float)q, 0.5f, 63.5f + 64.0f * (float)q,
                     63.5f, q & 1 ? 0xFF808080u : 0xFFFFFFFFu);
            batch(glow, q, filter | 8, 0, 0, 0, cached);
            /* made smaller, with mips: the straight bicubic filter reads through the sampler */
            rs[19] = 5; rs[20] = 6;
            d->st.ss[0][7] = frame < 12 ? 2 : 0;
            quad(0, off + 1180, off + 20, 86, 86, 0, 0, 256, 256, 0xFFFFFFFFu);
            quad(1, off + 1181, off + 121, 86, 86, 0, 0, 256, 256, 0xFFFFFFFFu);
            quad(2, off + 1181, off + 221, 43, 86, 0, 0, 256, 256, 0xFFFFFFFFu);
            quad(3, off + 1180, off + 315, 86, 87, 0, 0, 256, 256, 0xFFFFFFFFu);
            batch(mipped, 4, filter, 0, 0, 0, cached);
            d->st.ss[0][7] = 2;
            /* a picture that is new in every frame */
            if (cached) film = image(picture, 64, 64, 1, pw, ph, (uint32_t)(frame * 31), 60, 0);
            rs[27] = 0;
            quad(0, off + 1110, off + 610, 150, 100, 0.5f, 0.5f, 63.5f, 63.5f, 0xFFFFFFFFu);
            if (layout != 3) batch(film, 1, filter, 0, 0, 0, cached);
            if (cached) {
                if (frame == 19) { brief->dead = 1; h5r_ui_cache_forget(brief); }
                d3d_state before = d->st;
                uint64_t fills = atlas_draws;
                h5r_ui_cache_frame(d);
                if (memcmp(&before, &d->st, sizeof before) || d->rt[0] != d->backbuffer) { printf("state changed by the fill\n"); return 5; }
                total_kept_frames += atlas_draws != fills;
                if (frame == 19) brief->dead = 0;
                rng = seed;
            } else { film->dead = 1; h5r_ui_cache_forget(film); }
        }
        if (glGetError()) { printf("GL error\n"); return 6; }
        if (!shot && !counting) continue;
        for (int i = 0; i < 2; ++i) {
            glBindFramebuffer(GL_FRAMEBUFFER, ((gl_image *)targets[i]->img.backend)->fbo);
            glReadPixels(0, 0, (GLsizei)out_w, (GLsizei)out_h, GL_RGBA, GL_UNSIGNED_BYTE, shots[i]);
        }
        if (counting) {
            for (int i = 0; i < 2; ++i) {
                double sum = 0;
                for (size_t k = 0; k < (size_t)out_w * out_h; ++k) sum += shots[i][4 * k];
                fetches[i] += sum;
                if (frame == FRAMES - 1) steady[i] = sum;
            }
            continue;
        }
        int frame_worst = 0;
        compared += (long long)out_w * out_h * 4;
        for (size_t k = 0; k < (size_t)out_w * out_h * 4; ++k) {
            int delta = abs((int)shots[0][k] - (int)shots[1][k]);
            if (delta) ++differing;
            if (delta > 1) ++over;
            if (delta > frame_worst) frame_worst = delta;
            /* the premultiplied quads, alone in their place in layout 3 */
            size_t row = k / 4 / out_w, column = k / 4 % out_w;
            if (layout == 3 && row >= 575 && row < 715 && column >= 190 && column < 1040 && delta > premultiplied) premultiplied = delta;
        }
        if (frame_worst > worst) worst = frame_worst;
        if (frame == FRAMES - 1) steady_worst = frame_worst;
    }
    if (!counting && argc > 7) {
        FILE *f = fopen(argv[7], "wb");
        fwrite(&out_w, 4, 1, f); fwrite(&out_h, 4, 1, f);
        for (int i = 0; i < 2; ++i) fwrite(shots[i], 4, (size_t)out_w * out_h, f);
        fclose(f);
    }
    printf("{\"apart\": %d, \"compared\": %lld, \"premultiplied\": %d, \"worst\": %d, \"steady_worst\": %d, \"differing\": %lld, \"over_one\": %lld, \"channels\": %lld, \"dead\": %d, \"fill_frames\": %lld, "
           "\"max_runs\": %llu, \"mixed\": %llu, \"from_atlas\": %llu, \"atlas_draws\": %llu, \"screen_draws\": %llu, \"fetches_kept\": %.0f, \"fetches_direct\": %.0f, \"steady_kept\": %.0f, \"steady_direct\": %.0f}\n",
        layout == 3, compared, premultiplied, worst, steady_worst, differing, over, (long long)out_w * out_h * 4, dead_draws, total_kept_frames,
        (unsigned long long)max_runs, (unsigned long long)mixed, (unsigned long long)whole, (unsigned long long)atlas_draws, (unsigned long long)screen_draws, fetches[0], fetches[1], steady[0], steady[1]);
    return 0;
}
