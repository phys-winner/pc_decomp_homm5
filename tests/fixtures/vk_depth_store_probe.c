/* The automatic depth at Present on Vulkan: production backend and draw path, offscreen. The shims, shaders and helpers are the
 * interface filter's probe; this file plays frames whose picture depends on the depth of an earlier pass, and counts what the
 * depth attachments load, store and drop. Arguments: driver, shader library, data folder, picture file, samples. */
#define main ui_filter_main
#include "ui_filter_cache_vulkan_probe.c"
#undef main

static h5r_surface *side, *side_depth, *side_discard;     /* the second depth as the shadow map's: created with Discard = TRUE */
static FILE *out;
static uint32_t answers[64];
static int answer_count;

static void targets(h5r_surface *color, h5r_surface *z, uint32_t w, uint32_t h)
{
    D->rt[0] = color; D->ds = z;
    D->st.viewport[0] = D->st.viewport[1] = 0; D->st.viewport[2] = w; D->st.viewport[3] = h;
    D->st.scissor[2] = w; D->st.scissor[3] = h;
    D->st.vs_f[10][0] = 2.0f / (float)w; D->st.vs_f[11][1] = -2.0f / (float)h;
    ++D->constant_generation[0];
}

static void make_targets(uint32_t w, uint32_t h, uint32_t samples)
{
    h5r_surface *old = D->backbuffer, *old_depth = depth;
    D->pp[0] = w; D->pp[1] = h; D->pp[4] = samples;
    D->backbuffer = h5r_surface_new(D, w, h, 22, D3DUSAGE_RENDERTARGET, D3DPOOL_DEFAULT, samples);
    D->backbuffer->img.is_backbuffer = 1;
    depth = D->auto_depth = h5r_surface_new(D, w, h, 75, D3DUSAGE_DEPTHSTENCIL, D3DPOOL_DEFAULT, samples);
    if (!D->backbuffer->has_gpu || !depth->has_gpu) { printf("no back buffer\n"); exit(7); }
    if (old) void_com_release(&old->com);
    if (old_depth) void_com_release(&old_depth->com);
    D->be->backbuffer(D);
    targets(D->backbuffer, depth, w, h);
}

/* `n` overlapping quads at depths of a fixed random order: the picture is right only with the right depth buffer. */
static void layers(h5r_texture *t, int n, int seed, uint32_t w, uint32_t h, float near_z, float far_z)
{
    uint32_t keep = rng;
    rng = 777u + (uint32_t)seed * 7919u;
    for (int i = 0; i < n; ++i) {
        float x = (float)(next() % (w - 120)), y = (float)(next() % (h - 100)), z = near_z + (far_z - near_z) * (float)(next() % 1000) / 1000.0f;
        quad(x, y, 60.0f + (float)(next() % 60), 50.0f + (float)(next() % 50), 8, 8, 120, 120, 0xFF000000u | next());
        for (int k = 0; k < 4; ++k) vertices[4 * (quads - 1) + k].z = z;
    }
    rng = keep;
    batch(t, 0);
    h5r_xt_flush(D);
}

static void excursion(h5r_texture *t, int seed)
{
    static uint8_t texels[256 * 256 * 4];
    uint32_t rect[4] = { 0, 0, 256, 256 }, head[3] = { (uint32_t)(5000 + seed), 256, 256 };
    h5r_surface *color = D->rt[0], *z = D->ds;
    targets(side, seed & 1 ? side_discard : side_depth, 256, 256);
    D->be->clear(D, 0, NULL, 3u, 0xFF102030u, 1.0f, 0);
    layers(t, 6, seed, 256, 256, 0.1f, 0.9f);
    if (seed % 3 == 0) {                         /* a readback in between ends the pass, but the depth stays bound: it is needed again */
        if (!D->be->image_read(D, &side->img, 0, 0, rect, texels, 1024)) exit(6);
        layers(t, 6, seed + 99, 256, 256, 0.0f, 1.0f);
        if (!D->be->image_read(D, &side->img, 0, 0, rect, texels, 1024)) exit(6);
        fwrite(head, 4, 3, out); fwrite(texels, 4, 256 * 256, out);
    }
    targets(color, z, color->width, color->height);
}

int main(int argc, char **argv)
{
    if (argc < 6) return 2;
    driver = LoadLibraryExA(argv[1], NULL, strpbrk(argv[1], "/\\") ? OWN_FOLDER : 0);
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!driver) { printf("no driver %s\n", argv[1]); return 77; }
    data_folder = argv[3];
    uint32_t samples = (uint32_t)atoi(argv[5]);
    out = fopen(argv[4], "wb");
    if (!out) return 2;
    if (!VirtualAlloc((void *)VOID_GUEST_BASE, 1ull << 32, MEM_RESERVE_, READWRITE_)) return 75;       /* taken by this start: run() starts again */
    h5r_lib_set_folder(argv[2]);
    if (!h5r_lib_load()) return 2;
    D = (h5r_device *)calloc(1, sizeof *D);
    D->be = &h5r_vulkan_backend; D->backend_kind = H5R_BACKEND_VULKAN;
    if (!D->be->init(NULL)) return 77;
    h5r_dev = D;
    window_w = 640; window_h = 360; filter_option = 1;
    D->pp[6] = 1; D->pp[9] = 1; D->pp[10] = 75; D->pp[13] = 0x80000000u;
    vs_ui.lib = entry(0, 0xF2620252B1D9464Aull); vs_ui.major = 1; vs_ui.minor = 1;
    ps_color.lib = entry(1, 0xE694C69233DF84C3ull); ps_texture.lib = entry(1, 0x8C595128655B72BEull);
    ps_color.pixel = ps_texture.pixel = 1; ps_color.major = ps_texture.major = 1; ps_color.minor = ps_texture.minor = 1;
    decl.count = 3; decl.decode_vulkan = -1; decl.dev = D;
    decl.el[0] = (d3d_vertex_element){ 0, 0, 2, 0, 0, 0 };
    decl.el[1] = (d3d_vertex_element){ 0, 12, 6, 0, 5, 0 };
    decl.el[2] = (d3d_vertex_element){ 0, 16, 4, 0, 6, 0 };
    D->st.decl = &decl; D->st.vs = &vs_ui;
    uint32_t *rs = D->st.rs;
    rs[8] = 3; rs[22] = 1; rs[23] = 4; rs[168] = 15; rs[171] = 1; rs[25] = 8; rs[19] = 5; rs[20] = 6; rs[193] = 0xFFFFFFFFu; rs[58] = rs[59] = 0xFFFFFFFFu;
    rs[7] = 1; rs[14] = 1;                       /* depth test and write, LESSEQUAL */
    rs[53] = rs[54] = rs[55] = 1; rs[56] = 8;    /* stencil: keep, always */
    D->st.viewport_z[1] = 1.0f;
    for (int i = 0; i < 16; ++i) D->st.stream_freq[i] = 1;
    D->st.vs_f[10][3] = -1.0f; D->st.vs_f[11][3] = 1.0f; D->st.vs_f[12][2] = 1.0f; D->st.vs_f[13][3] = 1.0f;
    for (int s = 0; s < 20; ++s) { D->st.ss[s][1] = D->st.ss[s][2] = 3; D->st.ss[s][5] = D->st.ss[s][6] = 2; D->st.ss[s][9] = 1; }
    for (int q = 0; q < 256; ++q) for (int i = 0; i < 6; ++i) indices[6 * q + i] = (uint16_t)(4 * q + "\0\1\2\2\1\3"[i]);
    side = h5r_surface_new(D, 256, 256, 21, D3DUSAGE_RENDERTARGET, D3DPOOL_DEFAULT, 0);
    side_depth = h5r_surface_new(D, 256, 256, 75, D3DUSAGE_DEPTHSTENCIL, D3DPOOL_DEFAULT, 0);
    side_discard = h5r_surface_new(D, 256, 256, 75, D3DUSAGE_DEPTHSTENCIL, D3DPOOL_DEFAULT, 0);
    side_discard->img.discard = 1;
    make_targets(640, 360, samples);
    h5r_texture *panel = image(256, 256, 1, 0);
    h5r_query *query = (h5r_query *)calloc(1, sizeof *query);
    query->dev = D; query->type = 9; query->backend = D->be->query_create(D, 9);
    static uint8_t pixels[800 * 450 * 4];
    int plain_drops = 0, plain_loads = 0, plain_stores = 0, plain_frames = 0;
    enum { ROUND = 9, ALL = 10 * ROUND };
    for (int f = 0; f < ALL; ++f) {
        if (f == 5 * ROUND) make_targets(800, 450, samples);         /* Reset */
        uint32_t w = D->backbuffer->width, h = D->backbuffer->height;
        int kind = f % ROUND, drops = vkc_depth_drops, loads = vkc_depth_loads, stores = vkc_depth_stores;
        if (kind == 1) excursion(panel, f);                          /* the shadow map first, then the scene */
        D->be->clear(D, 0, NULL, kind == 8 ? 7u : 3u, 0xFF304060u, 1.0f, 0);
        layers(panel, 24, f, w, h, 0.2f, 0.8f);
        switch (kind) {
        case 2: excursion(panel, f); layers(panel, 24, f + 1000, w, h, 0.0f, 1.0f); break;               /* back to the scene's depth */
        case 3: for (int i = 0; i < 11; ++i) { excursion(panel, f + i); layers(panel, 5, f + 50 * i, w, h, 0.0f, 1.0f); } break;    /* more passes than buffers */
        case 4: {                                                    /* the picture is read in the middle of the frame */
            uint32_t rect[4] = { 0, 0, w, h };
            if (!D->be->image_read(D, &D->backbuffer->img, 0, 0, rect, pixels, w * 4)) return 6;
            layers(panel, 24, f + 2000, w, h, 0.0f, 1.0f);
            break; }
        case 5: {                                                    /* a part of the depth is cleared: later layers show there only */
            int32_t part[4] = { 100, 50, 420, 260 };
            D->be->clear(D, 1, part, 2u, 0, 1.0f, 0);
            layers(panel, 24, f + 3000, w, h, 0.5f, 1.0f);
            break; }
        case 6: case 7: {                                            /* visible samples; in 7 the query spans two passes */
            D->be->query_issue(D, query, 2);
            layers(panel, 12, f + 4000, w, h, 0.0f, 1.0f);
            if (kind == 7) { excursion(panel, f); layers(panel, 12, f + 5000, w, h, 0.0f, 1.0f); }
            D->be->query_issue(D, query, 1);
            break; }
        case 8:                                                      /* stencil within a frame */
            rs[52] = 1; rs[55] = 3; rs[57] = 5; rs[56] = 8;
            layers(panel, 6, f + 6000, w, h, 0.0f, 0.5f);
            rs[52] = 0;
            excursion(panel, f);                                     /* leaves and comes back with a clear of the depth alone: the stencil stays */
            rs[52] = 1;
            D->be->clear(D, 0, NULL, 2u, 0, 1.0f, 0);
            rs[55] = 1; rs[56] = 3;
            layers(panel, 24, f + 7000, w, h, 0.0f, 1.0f);
            rs[52] = 0; rs[56] = 8;
            break;
        default: break;
        }
        /* A readback ends the pass: the frames without one show the drop. Not with a query: the backend's flush resets its slot's queries. */
        if (kind != 6 && kind != 7 && (f % 2 == 0 || kind == 2 || kind == 5)) {
            uint32_t rect[4] = { 0, 0, w, h }, head[3] = { (uint32_t)f, w, h };
            if (f % 2 || f % 4 == 0) {
                if (!D->be->image_read(D, &D->backbuffer->img, 0, 0, rect, pixels, w * 4)) { printf("no picture\n"); return 6; }
                fwrite(head, 4, 3, out); fwrite(pixels, 4, (size_t)w * h, out);
            }
        }
        D->be->present(D);
        if (kind == 6 || kind == 7) {
            uint32_t value = 0;
            for (int i = 0; i < 50 && !D->be->query_result(D, query, &value); ++i) { D->be->finish(D); if (i == 49) printf("no answer in frame %d\n", f); }
            if (answer_count < 64) answers[answer_count++] = value;
        }
        if (f % 4 == 2 || f % 4 == 3) {                              /* after Present: the picture of a frame whose depth was dropped */
            uint32_t rect[4] = { 0, 0, w, h }, head[3] = { (uint32_t)(1000 + f), w, h };
            if (!D->be->image_read(D, &D->backbuffer->img, 0, 0, rect, pixels, w * 4)) { printf("no picture\n"); return 6; }
            fwrite(head, 4, 3, out); fwrite(pixels, 4, (size_t)w * h, out);
            if (kind == 0 || kind == 1) { ++plain_frames; plain_drops += vkc_depth_drops - drops; plain_loads += vkc_depth_loads - loads; plain_stores += vkc_depth_stores - stores; }
        }
        ++D->frame;
    }
    int first_errors = 0;
    for (int i = 0; argc > 6 && i < 4; ++i) {                        /* a Discard depth goes on without a clear, as on a PC driver that keeps it */
        uint32_t rect[4] = { 0, 0, 256, 256 }, head[3] = { (uint32_t)(9000 + i), 256, 256 };
        static uint8_t texels[256 * 256 * 4];
        h5r_surface *color = D->rt[0], *z = D->ds;
        D->be->clear(D, 0, NULL, 3u, 0xFF304060u, 1.0f, 0);
        targets(side, side_discard, 256, 256);
        D->be->clear(D, 0, NULL, 3u, 0xFF102030u, 1.0f, 0);
        layers(panel, 6, 7000 + i, 256, 256, 0.3f, 0.5f);
        targets(color, z, color->width, color->height);
        layers(panel, 6, 7100 + i, color->width, color->height, 0.2f, 0.8f);
        targets(side, side_discard, 256, 256);
        D->be->clear(D, 0, NULL, 1u, 0xFF405060u, 1.0f, 0);
        layers(panel, 12, 7200 + i, 256, 256, 0.1f, 0.9f);
        if (!D->be->image_read(D, &side->img, 0, 0, rect, texels, 1024)) return 6;
        fwrite(head, 4, 3, out); fwrite(texels, 4, 256 * 256, out);
        targets(color, z, color->width, color->height);
        layers(panel, 6, 7300 + i, color->width, color->height, 0.2f, 0.8f);
        D->be->present(D);
        ++D->frame;
        if (!i) { first_errors = vkc_errors; vkc_errors = 0; }
    }
    fclose(out);
    D->be->finish(D);
    char *line = strtok(logged, "\n");
    for (; line; line = strtok(NULL, "\n")) printf("LOG %s\n", line);
    printf("RESULT {\"errors\": %d, \"checks\": %d, \"submits\": %llu, \"secondaries\": %d, \"loads\": %d, \"stores\": %d, \"drops\": %d, "
        "\"plain_frames\": %d, \"plain_loads\": %d, \"plain_stores\": %d, \"plain_drops\": %d, \"counted\": %u, \"first_errors\": %d, \"answers\": [", vkc_errors, vkc_checks, (unsigned long long)vkc_submits,
        vkc_secondaries, vkc_depth_loads, vkc_depth_stores, vkc_depth_drops, plain_frames, plain_loads, plain_stores, plain_drops, D->frame_depth_drops, first_errors);
    for (int i = 0; i < answer_count; ++i) printf("%s%u", i ? ", " : "", answers[i]);
    printf("]}\n");
    return vkc_errors ? 5 : 0;
}
