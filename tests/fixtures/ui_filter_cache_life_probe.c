/* The life of the kept interface texels (android/render/h5r_ui_cache.c, the production source) without a GPU: when the
 * atlas is made and freed, what a failure does, how often it is filled. The backend remembers of every atlas pixel which
 * texel of which texture it was filled from, and checks at each read that the quad gets its own; it counts the area on the
 * screen, so that a lost quad or one drawn twice shows. life_probe SCENARIO FILTER; tests/test_ui_filter_cache_life.py. */
#include "h5r_internal.h"
#include "h5r_spec.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

uint8_t arena[64];
int stub_original, void_verbose;
struct stub_limits d3d_gl_limits = { 8192 };
h5r_lib h5r_shader_library;
static int option = 3;
int void_port_filter(int ui) { return ui ? option : 0; }

static h5r_device device;
static char events[4000];
void void_log(const char *format, ...)
{
    char line[400];
    va_list a;
    va_start(a, format);
    vsnprintf(line, sizeof line, format, a);
    va_end(a);
    if (strstr(line, "atlas") && strlen(events) < 3500)
        snprintf(events + strlen(events), sizeof events - strlen(events), "%s\"%u: %s\"", *events ? ", " : "", device.frame, line);
}

/* ------------------------------------------------------------------ objects */
static void *hosts[4096];
static uint32_t host_count = 1;
void *void_com_host(uint32_t guest) { return hosts[guest]; }
static uint32_t host_id(void *p) { hosts[host_count] = p; return host_count++; }

typedef struct { float u, v; uint64_t content; } texel;
static texel *map;
static h5r_texture *atlas;
static int no_memory, asked, made, freed, dead, wrong, lost, dropped, drop_fill, drop_read;
static uint32_t bytes_now, bytes_most;

h5r_texture *h5r_texture_new(h5r_device *d, uint32_t rtype, uint32_t w, uint32_t h, uint32_t depth, uint32_t levels, uint32_t usage,
    uint32_t format, uint32_t pool)
{
    (void)d; (void)rtype; (void)depth; (void)usage; (void)format; (void)pool;
    ++asked;
    if (no_memory == 1) return NULL;
    h5r_texture *t = (h5r_texture *)calloc(1, sizeof *t);
    t->width = w; t->height = h; t->levels = levels; t->rtype = D3DRTYPE_TEXTURE;
    t->has_gpu = no_memory != 2;
    t->img.width = w; t->img.height = h; t->img.render_target = 1;
    if (t->has_gpu) { bytes_now += w * h * 4u; if (bytes_now > bytes_most) bytes_most = bytes_now; }
    ++made;
    atlas = t;
    free(map);
    map = (texel *)calloc((size_t)w * h, sizeof *map);
    return t;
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
    (void)d; (void)elements; (void)fvf;
    h5r_decl *v = (h5r_decl *)calloc(1, sizeof *v);
    v->count = 2;
    v->el[0] = (d3d_vertex_element){ 0, 0, 2, 0, 0 };
    v->el[1] = (d3d_vertex_element){ 0, 12, 1, 5, 0 };
    return host_id(v);
}
void void_com_release(void_com_object *o)
{
    if (!atlas || o != &atlas->com) return;                  /* the declaration */
    if (atlas->has_gpu) bytes_now -= atlas->width * atlas->height * 4u;
    atlas->dead = 1;                                         /* not freed: a later use is counted */
    atlas = NULL;
    ++freed;
}
void h5r_scale_rect(const h5r_device *d, const uint32_t in[4], uint32_t out[4]) { (void)d; memcpy(out, in, 16); }
const uint32_t *h5r_stage_states(h5r_device *d, uint32_t stage, uint32_t scratch[14]) { (void)scratch; return d->st.ss[stage]; }

/* ------------------------------------------------------------------ the backend */
typedef struct { float x, y, z; int16_t u, v; uint32_t color; float pad; } vertex;
typedef struct { float x, y, z, u, v; } fill_vertex;
typedef struct { float x0, y0, x1, y1, u0, v0, u1, v1; } rect;
static rect wanted[256];
static h5r_texture pictures[2], *picture_now = &pictures[0];
#define picture (*picture_now)
static int wanted_count, batch_first;                         /* the quads of this frame, the first one of this batch */
static uint64_t filled, read_pixels, direct_pixels, shown, expected;
static uint32_t fill_frame = UINT32_MAX, fill_frames, fill_draws;

static double at(double a, double b, double x0, double x1, double x) { return a + (b - a) * (x - x0) / (x1 - x0); }

static void backend_draw(h5r_device *d, const h5r_draw *draw)
{
    h5r_texture *from = (h5r_texture *)d->st.textures[0], *to = d->rt[0]->container;
    int fill = d->rt[0] != d->backbuffer, read = !fill && from->img.render_target;
    dead += from->dead || (to && to->dead);                  /* freed, or let go by the cache */
    if ((fill && drop_fill) || (read && drop_read)) { ++dropped; return; }
    ++d->backend_draws;
    if (fill) {
        const fill_vertex *v = (const fill_vertex *)draw->up_vertices;
        ++fill_draws;
        if (fill_frame != d->frame) { fill_frame = d->frame; ++fill_frames; }
        for (uint32_t q = 0; q < draw->count / 6u; ++q, v += 6) {
            int x0 = (int)lround(v[0].x + 0.5), y0 = (int)lround(v[0].y + 0.5), x1 = (int)lround(v[5].x + 0.5), y1 = (int)lround(v[5].y + 0.5);
            filled += (uint64_t)(x1 - x0) * (uint64_t)(y1 - y0);
            for (int y = y0; y < y1; ++y) for (int x = x0; x < x1; ++x)
                map[(size_t)y * to->width + (size_t)x] = (texel){ (float)(at(v[0].u, v[5].u, x0, x1, x + 0.5) * from->width),
                    (float)(at(v[0].v, v[5].v, y0, y1, y + 0.5) * from->height), from->content };
        }
        return;
    }
    const vertex *v = (const vertex *)draw->up_vertices;
    for (uint32_t q = 0; q < draw->count / 6u; ++q, v += 6) {
        uint64_t area = (uint64_t)((v[5].x - v[0].x) * (v[5].y - v[0].y) + 0.5f);
        shown += area;
        if (!read) { direct_pixels += area; continue; }
        read_pixels += area;
        const rect *w = NULL;
        for (int i = batch_first; i < wanted_count && !w; ++i) if (wanted[i].x0 == v[0].x && wanted[i].y0 == v[0].y) w = &wanted[i];
        if (!w) { ++wrong; continue; }
        const double sx = d->st.vs_f[16][0] * from->width, sy = d->st.vs_f[16][1] * from->height;
        for (int i = 0; i < 9; ++i) {                        /* the pixel centres lie on whole coordinates */
            double x = ceil(w->x0) + floor((ceil(w->x1) - 1 - ceil(w->x0)) * (i % 3) / 2.0), y = ceil(w->y0) + floor((ceil(w->y1) - 1 - ceil(w->y0)) * (i / 3) / 2.0);
            double ax = at(v[0].u * sx, v[5].u * sx, w->x0, w->x1, x), ay = at(v[0].v * sy, v[5].v * sy, w->y0, w->y1, y);
            const texel *t = &map[(size_t)ay * from->width + (size_t)ax];
            if (t->content != picture.content || fabs(t->u - at(w->u0, w->u1, w->x0, w->x1, x)) > 0.02 || fabs(t->v - at(w->v0, w->v1, w->y0, w->y1, y)) > 0.02) { ++wrong; break; }
        }
    }
}
static const h5r_backend backend = { backend_draw };

/* ------------------------------------------------------------------ the interface */
static vertex vertices[6 * 256];
static int quads, filter;
static h5r_surface screen;

static void quad(float x, float y, float w, float h, float u, float v, float zoom)
{
    static const uint8_t order[6] = { 0, 1, 2, 2, 1, 3 };
    const rect r = { x - 0.5f, y - 0.5f, x - 0.5f + w, y - 0.5f + h, u, v, u + w / zoom, v + h / zoom };
    wanted[wanted_count++] = r;
    expected += (uint64_t)(w * h + 0.5f);
    for (int i = 0; i < 6; ++i) {
        int c = order[i];
        vertices[6 * quads + i] = (vertex){ c & 1 ? r.x1 : r.x0, c >> 1 ? r.y1 : r.y0, 0.25f,
            (int16_t)((c & 1 ? r.u1 : r.u0) * 8.0f), (int16_t)((c >> 1 ? r.v1 : r.v0) * 8.0f), 0xFFFFFFFFu, 0 };
    }
    ++quads;
}
static void batch(void)
{
    h5r_device *d = &device;
    h5r_draw draw;
    if (!quads) return;
    batch_first = wanted_count - quads;
    memset(&draw, 0, sizeof draw);
    draw.primitive = 4; draw.count = draw.num_vertices = 6u * (uint32_t)quads;
    draw.up_vertices = vertices; draw.up_stride = sizeof vertices[0]; draw.up_vertex_bytes = draw.count * draw.up_stride;
    draw.vs = &h5r_shader_library.shaders[0]; draw.ps = &h5r_shader_library.shaders[2];
    draw.ui_filter = option < 2 ? H5R_UI_OFF : filter == 4 ? H5R_UI_SGSR : filter == 3 ? H5R_UI_EASU : H5R_UI_CUBIC;
    d->st.textures[0] = &picture;
    d->st.vs_f[16][0] = 1.0f / (8.0f * (float)picture.width); d->st.vs_f[16][1] = 1.0f / (8.0f * (float)picture.height);
    if (!h5r_ui_cache_draw(d, &draw)) backend_draw(d, &draw);
    quads = 0;
}
/* `count` quads of w x h, screen `set` of the interface: other texels */
static void show(int set, int count, float w, float h, float zoom)
{
    for (int i = 0; i < count; ++i)
        quad((float)(i * 97 % 800) + (float)(i / 100), (float)(i * 41 % 380) + (float)(i / 100), w, h, (float)(set * 131 % 500 + i * 7), (float)(set * 57 % 300 + i * 5), zoom);
    batch();
}
static void size_of(uint32_t w, uint32_t h)
{
    h5r_device *d = &device;
    screen.width = w; screen.height = h;
    d->st.viewport[2] = w; d->st.viewport[3] = h;
    d->st.vs_f[10][0] = 2.0f / (float)w; d->st.vs_f[11][1] = -2.0f / (float)h;
}

int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    const char *scenario = argv[1];
#define IS(name) (!strcmp(scenario, name))
    filter = option = atoi(argv[2]);
    static h5r_lib_shader library[3];
    library[0].hash = 0xF2620252B1D9464Aull; library[1].hash = 0x8C595128655B72BEull; library[2].hash = 0xE694C69233DF84C3ull;
    for (int i = 1; i < 3; ++i) { library[i].pixel = 1; library[i].major = 1; library[i].minor = 1; library[i].samplers = 1; }
    h5r_shader_library.shaders = library; h5r_shader_library.shader_count = 3;
    h5r_device *d = &device;
    static h5r_decl decl = { .count = 3, .el = { { 0, 0, 2, 0, 0 }, { 0, 12, 6, 5, 0 }, { 0, 16, 4, 6, 0 } } };
    d->be = &backend; d->st.decl = &decl; d->st.stream_freq[0] = 1;
    d->backbuffer = d->rt[0] = &screen;
    d->st.viewport_z[1] = 1.0f;
    d->st.vs_f[10][3] = -1.0f; d->st.vs_f[11][3] = 1.0f; d->st.vs_f[12][2] = 1.0f; d->st.vs_f[13][3] = 1.0f;
    d->st.ss[0][1] = d->st.ss[0][2] = 3; d->st.ss[0][5] = d->st.ss[0][6] = 2;
    size_of(1280, 720);
    for (int i = 0; i < 2; ++i) {
        pictures[i].width = pictures[i].height = 1024; pictures[i].levels = 1; pictures[i].rtype = D3DRTYPE_TEXTURE; pictures[i].has_gpu = 1;
        h5r_ui_cache_written(&pictures[i]);
    }

    int frames = IS("full") || IS("animated") || IS("noisy") ? 900 : IS("screens") ? 1200 : IS("idle") ? 760 : 400;
    if (IS("original")) stub_original = 1;
    if (IS("no-memory")) no_memory = 1;
    if (IS("no-image")) no_memory = 2;
    if (IS("drop-fill")) drop_fill = 1;
    uint32_t alive_frames = 0, first = 0, last = 0, gone = 0, late = 0;
    uint64_t late_filled = 0, late_read = 0, late_direct = 0;
    uint32_t late_fills = 0;
    char alive[1300];
    for (int f = 0; f < frames; ++f) {
        d->frame = 100u + (uint32_t)f;
        wanted_count = 0; shown = expected = 0;
        float zoom = 2.0f;
        int drawn = 1;
        if (IS("plain") || IS("small-work")) zoom = 1.0f;
        if (IS("option") && f == 50) option = 1;
        if (IS("option") && f == 60) option = filter;
        if (IS("hundred") && f >= 50 && f < 300) zoom = 1.0f;
        if (IS("idle") && f >= 50 && f < 720) drawn = 0;
        if (IS("wider") && f == 50) size_of(2400, 1080);
        if (IS("reset") && (f == 50 || f == 90)) h5r_ui_cache_release(d);
        if ((IS("no-memory") || IS("no-image")) && f == 300) h5r_ui_cache_release(d);
        if (IS("drop-read") && f == 20) drop_read = 1;
        if (IS("texels") && f == 50) h5r_ui_cache_written(&picture);
        if (f == frames / 2) { late = d->frame; late_filled = filled; late_read = read_pixels; late_direct = direct_pixels; late_fills = fill_frames; }
        if (IS("full")) show(0, 40, 400, 300, 2.0f);                                     /* 4.8 million pixels, the atlas has 4.2 */
        else if (IS("screens")) show(f / 100, 14, 400, 300, 2.0f);                       /* another screen every 100 frames */
        else if (IS("grows")) {                                                          /* the third screen repacks, then a fourth lies over it */
            show(f < 100 ? 0 : f < 200 ? 1 : 2, 14, 400, 300, 2.0f);
            if (f >= 300) show(3, 18, 400, 300, 2.0f);              /* two more than fit */
        } else if (IS("animated")) show(f / 5, 6, 300, 200, 2.0f);                         /* every quad lives for five frames */
        else if (IS("noisy")) {                                                          /* a still screen, one icon that changes */
            show(0, 6, 300, 200, 2.0f);
            quad(900, 500, 64, 64, (float)(f / 5 % 100 * 4), 700, 2.0f);
            batch();
        } else if (IS("trickle")) {                                                      /* a small new quad every other frame */
            show(0, 4, 200, 150, 2.0f);
            for (int i = 0; i < f / 2 && i < 150; ++i) quad((float)(i % 30 * 40), (float)(i / 30 * 40 + 300), 36, 36, (float)(i % 40 * 20), (float)(400 + i / 40 * 20), 2.0f);
            batch();
        } else if (drawn) {
            show(0, 6, 200, 150, zoom);
            if (IS("small-work")) { quad(900, 600, 40, 40, 600, 600, 2.0f); batch(); }   /* 1600 pixels of 921600 */
        }
        if (IS("freed-texture") && f == 3) {                                            /* freed while its quads wait for their fill */
            h5r_ui_cache_forget(&picture);
            picture.dead = 1;
            picture_now = &pictures[1];
        }
        h5r_ui_cache_frame(d);
        lost += shown != expected;
        int is = atlas && atlas->has_gpu;
        alive_frames += (uint32_t)is;
        if (f < (int)sizeof alive) alive[f] = (char)('0' + is);
        if (is && !first) first = (uint32_t)f + 1u;
        if (is) last = (uint32_t)f;
        if (!is && first && !gone) gone = (uint32_t)f;
    }
    alive[frames] = 0;
    (void)late; (void)last;
    h5r_ui_cache_release(d);
    printf("{\"frames\": %d, \"asked\": %d, \"made\": %d, \"freed\": %d, \"left\": %u, \"bytes_most\": %u, \"alive_frames\": %u, \"first\": %u, \"gone\": %u, "
        "\"dead\": %d, \"wrong\": %d, \"lost\": %d, \"dropped\": %d, \"fill_frames\": %u, \"fill_draws\": %u, \"filled\": %llu, \"read\": %llu, \"direct\": %llu, "
        "\"late\": {\"fill_frames\": %u, \"filled\": %llu, \"read\": %llu, \"direct\": %llu}, \"alive\": \"%s\", \"log\": [%s]}\n",
        frames, asked, made, freed, bytes_now, bytes_most, alive_frames, first, gone, dead, wrong, lost, dropped, fill_frames, fill_draws, (unsigned long long)filled,
        (unsigned long long)read_pixels, (unsigned long long)direct_pixels, fill_frames - late_fills, (unsigned long long)(filled - late_filled),
        (unsigned long long)(read_pixels - late_read), (unsigned long long)(direct_pixels - late_direct), alive, events);
    return 0;
}
