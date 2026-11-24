/* The combat route overlay of the native renderers: what the Direct3D 9
 * layer's android/host/d3d9_combat_route.inc draws after its present blit, as
 * batches of quads for shaders/route.vert (the backends draw them in their
 * present). The packet and its checks, the projection, the miters, the
 * footprint, the dashed path (one line or two) and the target arrows follow
 * that file line by line; only the GL calls became H5R_ROUTE blocks.
 *
 * The packet: [0] path kind (0 none, 1 a line, 2 there and back), [1] path
 * points, [2] footprint quads (0, 1 or 4), [3] target arrows, [4..19] the
 * row-major world -> clip matrix, then 3 floats a world point: the path, the
 * footprint corners, the arrows' origin and their targets. The game thread
 * writes it (void_android_combat_overlay) and presents on the same thread. */
#include "h5r_internal.h"
#include <math.h>

typedef struct { unsigned count; float points[COMBAT_ROUTE_FLOATS]; } route_snapshot;
static route_snapshot route_game;

void h5r_combat_route(const float *route, unsigned count)
{
    route_game.count = 0;
    if (!route || count < 23 || count > COMBAT_ROUTE_FLOATS) return;
    for (unsigned i = 0; i < count; ++i) if (!isfinite(route[i])) return;
    if ((route[0] != 0 && route[0] != 1 && route[0] != 2) ||
        route[1] < 0 || route[1] > COMBAT_ROUTE_MAX_POINTS ||
        (route[2] != 0 && route[2] != 1 && route[2] != 4) ||
        route[3] < 0 || route[3] > COMBAT_ROUTE_MAX_TARGETS) return;
    unsigned points = (unsigned)route[1], quads = (unsigned)route[2], arrows = (unsigned)route[3];
    if ((float)points != route[1] || (float)arrows != route[3] ||
        (!!points != (route[0] != 0)) || (!points && quads) || (!points && !arrows) ||
        count != 20 + 3 * (points + 4 * quads + (arrows ? arrows + 1 : 0))) return;
    memcpy(route_game.points, route, count * sizeof(float));
    route_game.count = count;
}

static int route_project(const route_snapshot *route, float xy[][2])
{
    const float *m = route->points + 4, *world = route->points + 20;
    unsigned count = (route->count - 20) / 3;
    for (unsigned i = 0; i < count; ++i) {
        const float *p = world + 3 * i;
        float w = m[12] * p[0] + m[13] * p[1] + m[14] * p[2] + m[15];
        if (!isfinite(w) || w <= 0) return 0;
        float x = .5f * (1 + (m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3]) / w);
        float y = .5f * (1 - (m[4] * p[0] + m[5] * p[1] + m[6] * p[2] + m[7]) / w);
        if (!isfinite(x) || !isfinite(y) || x < -1 || x > 2 || y < -1 || y > 2) return 0;
        xy[i][0] = x; xy[i][1] = y;
    }
    return 1;
}

/* Bounded miters give neighbouring segments the same corners, without spikes on sharp bends. */
static void route_miters(const float points[][2], unsigned count, float miters[][2])
{
    for (unsigned i = 0; i < count; ++i) {
        unsigned a = i ? i - 1 : i, b = i + 1 < count ? i + 1 : i;
        float px = points[i][0] - points[a][0], py = points[i][1] - points[a][1], pl = hypotf(px, py);
        float nx = points[b][0] - points[i][0], ny = points[b][1] - points[i][1], nl = hypotf(nx, ny);
        if (!pl) { px = nx; py = ny; pl = nl; }
        if (!nl) { nx = px; ny = py; nl = pl; }
        float x = -py / pl - ny / nl, y = px / pl + nx / nl;
        float length = hypotf(x, y), divisor = length > .001f ? (x * (-ny / nl) + y * (nx / nl)) : 0;
        float factor = divisor > .001f ? fminf(1 / divisor, 2.5f / length) : 0;
        miters[i][0] = factor ? x * factor : -ny / nl;
        miters[i][1] = factor ? y * factor : nx / nl;
    }
}

typedef struct {
    h5r_route_block *blocks;
    unsigned cap, used;
    h5r_route_block *open;
    float w, h, style[4], tint[4];
} route_out;

static void out_style(route_out *o, float s0, float s1, float s2, float s3)
{
    o->style[0] = s0; o->style[1] = s1; o->style[2] = s2; o->style[3] = s3;
    o->open = NULL;
}

static void out_tint(route_out *o, float r, float g, float b, float a)
{
    o->tint[0] = r; o->tint[1] = g; o->tint[2] = b; o->tint[3] = a;
    o->open = NULL;
}

/* One quad (4 corners) with its metrics into the open batch of the current style and tint. */
static void out_item(route_out *o, const float corners[8], float m0, float m1)
{
    if (!o->open || (unsigned)o->open->target[3] == H5R_ROUTE_BATCH) {
        if (o->used == o->cap) return;
        h5r_route_block *b = &o->blocks[o->used++];
        memset(b, 0, sizeof *b);
        b->target[0] = o->w; b->target[1] = o->h;
        memcpy(b->style, o->style, sizeof b->style);
        memcpy(b->tint, o->tint, sizeof b->tint);
        o->open = b;
    }
    h5r_route_block *b = o->open;
    unsigned item = (unsigned)b->target[3];
    for (unsigned j = 0; j < 4; ++j) {
        b->corners[4 * item + j][0] = corners[2 * j];
        b->corners[4 * item + j][1] = corners[2 * j + 1];
    }
    b->metrics[item][0] = m0; b->metrics[item][1] = m1;
    b->target[3] = (float)(item + 1);
}

unsigned h5r_route_blocks(float width, float height, h5r_route_block *blocks, unsigned cap)
{
    const route_snapshot *route = &route_game;
    static float projected[COMBAT_ROUTE_WORLD_POINTS][2];
    if (!route->count || width <= 0 || height <= 0 || !route_project(route, projected)) return 0;
    route_out o = { blocks, cap, 0, NULL, width, height, { 0 }, { 0 } };
    float scale = fminf(4, fmaxf(.75f, height / 360)), half_width = 1.05f * scale + .5f;
    const float *p = route->points;
    float corners[8];
    unsigned path_count = (unsigned)p[1], footprint_end = path_count + 4 * (unsigned)p[2];
    /* the footprint: each quad a batch of its own (the shader reads corners 0-3) */
    for (unsigned i = path_count; i < footprint_end; i += 4) {
        for (unsigned j = 0; j < 4; ++j) {
            corners[2 * j] = projected[i + j][0] * width; corners[2 * j + 1] = projected[i + j][1] * height;
        }
        out_style(&o, -1, 0, 0, 1.25f * scale);
        out_tint(&o, 240 / 255.0f, 213 / 255.0f, 154 / 255.0f, 184 / 255.0f);
        out_item(&o, corners, -1, 0);
        o.open = NULL;
    }
    static float points[COMBAT_ROUTE_MAX_POINTS][2], miters[COMBAT_ROUTE_MAX_POINTS][2];
    unsigned count = 0;
    for (unsigned i = 0; i < path_count; ++i) {
        float px = projected[i][0] * width, py = projected[i][1] * height;
        if (count && hypotf(px - points[count - 1][0], py - points[count - 1][1]) < .5f) continue;
        points[count][0] = px; points[count++][1] = py;
    }
    if (count > 1) route_miters(points, count, miters);
    float phase = (float)(void_perf_now_ns() % 750000000ull) / 750000000.0f * 15 * scale;
    unsigned lines = p[0] == 2 ? 2 : 1;
    for (unsigned i = 0; i < lines && count > 1; ++i) {
        float offset = lines == 2 ? 3 * scale : 0, direction = i ? -1.0f : 1.0f, travelled = 0;
        out_style(&o, 0, phase, half_width, scale);
        if (i) out_tint(&o, 153 / 255.0f, 215 / 255.0f, 203 / 255.0f, 217 / 255.0f);
        else out_tint(&o, 244 / 255.0f, 219 / 255.0f, 157 / 255.0f, 232 / 255.0f);
        for (unsigned segment = 0; segment + 1 < count; ++segment) {
            unsigned a = i ? count - 1 - segment : segment, b = i ? a - 1 : a + 1;
            float ax = points[a][0] + direction * offset * miters[a][0], ay = points[a][1] + direction * offset * miters[a][1];
            float bx = points[b][0] + direction * offset * miters[b][0], by = points[b][1] + direction * offset * miters[b][1];
            float length = hypotf(bx - ax, by - ay);
            if (length < .5f) continue;
            for (unsigned corner = 0; corner < 4; ++corner) {
                unsigned at = corner == 1 || corner == 2 ? b : a;
                float side = offset + (corner < 2 ? -half_width : half_width);
                corners[2 * corner] = points[at][0] + direction * side * miters[at][0];
                corners[2 * corner + 1] = points[at][1] + direction * side * miters[at][1];
            }
            out_item(&o, corners, length, travelled);
            travelled += length;
        }
    }
    unsigned arrows = (unsigned)p[3];
    out_style(&o, 1, 0, 0, scale);
    out_tint(&o, 1.0f, .62f, .24f, .94f);
    for (unsigned i = 0; i < arrows; ++i) {
        float ax = projected[footprint_end][0] * width, ay = projected[footprint_end][1] * height;
        float bx = projected[footprint_end + 1 + i][0] * width, by = projected[footprint_end + 1 + i][1] * height;
        float dx = bx - ax, dy = by - ay, length = hypotf(dx, dy);
        if (length < 2 * scale) continue;
        dx /= length; dy /= length;
        float gap = fminf(5 * scale, length * .15f), half = fminf(5 * scale, length * .18f);
        ax += dx * gap; ay += dy * gap; bx -= dx * gap; by -= dy * gap;
        for (unsigned j = 0; j < 4; ++j) {
            int end = j == 1 || j == 2;
            float side = j < 2 ? -half : half;
            corners[2 * j] = (end ? bx : ax) - dy * side;
            corners[2 * j + 1] = (end ? by : ay) + dx * side;
        }
        out_item(&o, corners, length - 2 * gap, half);
    }
    return o.used;
}

/* The old layer's run_set_gamma: 16-bit ramp entries to 8 bits, the identity within one step. */
void h5r_gamma_table(h5r_device *d)
{
    int identity = 1;
    uint8_t lut[1024];
    for (int i = 0; i < 256; ++i) {
        for (int c = 0; c < 3; ++c) {
            unsigned v = ((unsigned)d->gamma[c * 256 + i] + 128u) / 257u;
            lut[4 * i + c] = (uint8_t)(v > 255u ? 255u : v);
            if ((int)v - i > 1 || i - (int)v > 1) identity = 0;
        }
        lut[4 * i + 3] = 255;
    }
    if (identity != d->gamma_identity) H5R_LOG("gamma ramp %s", identity ? "identity" : "applied at present");
    if (identity != d->gamma_identity || memcmp(lut, d->gamma_lut, sizeof lut)) {
        memcpy(d->gamma_lut, lut, sizeof lut);
        d->gamma_identity = identity;
        ++d->gamma_serial;
    }
}
