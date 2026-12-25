/* The whole touch_scale.c on the real window trees (ui_trees.h, from the game's archives) with a
   small model of the original layout around it. Prints where every shown window ends up. */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static const char *void_data_dir(void) { return "missing-test-userdata"; }
static unsigned char memory[0x1100000];
#define MEM32(a) (*(uint32_t *)(memory + (uint32_t)(a)))
#define MEMF(a) (*(float *)(memory + (uint32_t)(a)))
#define MEM8(a) (*(uint8_t *)(memory + (uint32_t)(a)))
#define GPTR(a) (memory + (uint32_t)(a))
typedef int pthread_mutex_t;
#define PTHREAD_MUTEX_INITIALIZER 0
static void pthread_mutex_lock(pthread_mutex_t *m) { (void)m; }
static void pthread_mutex_unlock(pthread_mutex_t *m) { (void)m; }
enum { TOUCH_ABORT = 10 };
typedef struct { int kind; float x, y, dx, dy, scale; } void_touch_event;
typedef void (*void_fn)(void);
static void probe_log(const char *format, ...) { (void)format; }
#define VLOG(...) probe_log(__VA_ARGS__)
#define void_log probe_log
static void void_touch_adventure_frame(uint32_t s, float h, float t, float b) { (void)s; (void)h; (void)t; (void)b; }
static void void_touch_combat_frame(uint32_t s, float w, float h, float hud, float t, float b)
{ (void)s; (void)w; (void)h; (void)hud; (void)t; (void)b; }
static int buffer_width, buffer_height;
static void void_input_screen_size(int *w, int *h) { *w = buffer_width; *h = buffer_height; }
static int void_touch_active_mode(void) { return 0; }
static void void_touch_engine_event(const void_touch_event *e) { (void)e; }
static void void_touch_console_close(void) {}
static void void_audio_loading_frame(void) {}
static uint32_t void_window_main(void) { return 1; }
static uint32_t void_window_thread(uint32_t w) { (void)w; return 7; }
static uint32_t void_thread_id(void) { return 7; }
static int (*void_android_display_size)(int *, int *);
static uint32_t void_module_exe_base(void) { return 0x400000; }
static int void_vm_readable(uint32_t a, uint32_t n) { return a && (uint64_t)a + n <= sizeof memory; }
static int void_vm_writable(uint32_t a, uint32_t n) { return void_vm_readable(a, n); }
static uint32_t void_galloc(uint32_t size) { static uint32_t next = 0x80000; uint32_t at = next; next += (size + 15) & ~15u; return at; }
static uint32_t g_ecx, g_esp;
static int g_fp_top;
typedef struct { uint32_t ecx, esp; } void_regs;
static void void_regs_save(void_regs *r) { r->ecx = g_ecx; r->esp = g_esp; }
static void void_regs_load(const void_regs *r) { g_ecx = r->ecx; g_esp = r->esp; }

#define SCREEN 0x22000u
#define FIRST 0x100000u
#define STEP 0x400u
#define WINDOW(i) (FIRST + STEP * (uint32_t)(i))
static uint32_t root_align[2];
static float axis_position(uint32_t mode, float origin, float span, float position, float low, float size)
{
    return mode == 1 ? origin + truncf((span - truncf(size)) * .5f) + position : mode == 2 ? origin + span - size + position :
           mode == 3 ? origin + low : origin + position;
}
static void_fn layout_entry;
static void sub_00A50560(void);
static void layout_call(uint32_t window, const float rect[4])
{
    uint32_t at = g_esp - 0x40, saved = g_esp;
    memcpy(GPTR(at + 0x10), rect, 16);
    MEM32(at + 4) = at + 0x10; g_esp = at; g_ecx = window;
    (layout_entry ? layout_entry : sub_00A50560)();
    assert(g_esp == at + 8);
    g_esp = saved;
}
static void layout_children(uint32_t window)
{
    uint32_t p = MEM32(window + 0x140);
    float r[4] = {MEMF(window + 0x64), MEMF(window + 0x68), 0, 0};
    r[2] = r[0] + MEMF(p + 0xA4); r[3] = r[1] + MEMF(p + 0xA8);
    for (uint32_t at = MEM32(window + 0xA4); at < MEM32(window + 0xA8); at += 4) layout_call(MEM32(at), r);
}
static void sub_00A50560(void)
{
    uint32_t window = g_ecx, p = MEM32(window + 0x140);
    float r[4]; memcpy(r, GPTR(MEM32(g_esp + 4)), sizeof r);
    if (MEM8(p + 0x70)) {
        for (int axis = 0; axis < 2; ++axis) {
            uint32_t mode = MEM32(p + (axis ? 0x94 : 0x9C));
            float span = r[axis + 2] - r[axis];
            if (mode == 3) MEMF(p + 0xA4 + 4 * axis) = span - MEMF(p + 0xB0 + 4 * axis) - MEMF(p + 0xBC + 4 * axis);
            MEMF(window + 0x64 + 4 * axis) = axis_position(mode, r[axis], span, MEMF(p + 0x88 + 4 * axis),
                                                          MEMF(p + 0xB0 + 4 * axis), MEMF(p + 0xA4 + 4 * axis));
        }
        layout_children(window);
    }
    g_esp += 8;
}
/* IScreen's rectangle setter: ToE passes the aligned rectangle, 1.6 / 2.1 the parent of the Placement. */
static void root_rect(const float r[4])
{
#ifdef HOMM5_LEGACY_UI
    layout_call(WINDOW(0), r);
#else
    uint32_t p = MEM32(WINDOW(0) + 0x140);
    MEMF(WINDOW(0) + 0x64) = r[0]; MEMF(WINDOW(0) + 0x68) = r[1];
    MEMF(p + 0xA4) = r[2] - r[0]; MEMF(p + 0xA8) = r[3] - r[1];
    layout_children(WINDOW(0));
#endif
}
static void relayout(void)
{
    float canvas[2] = {MEMF(0xF74BE0), MEMF(0xF74BE4)}, design[2] = {1024, 768}, r[4];
    for (int axis = 0; axis < 2; ++axis) {
        uint32_t mode = root_align[axis];
        r[axis] = mode == 1 ? (canvas[axis] - design[axis]) * .5f : mode == 2 ? canvas[axis] - design[axis] : 0;
        r[axis + 2] = mode == 3 ? canvas[axis] : r[axis] + design[axis];
    }
#ifdef HOMM5_LEGACY_UI
    r[0] = r[1] = 0; r[2] = canvas[0]; r[3] = canvas[1];
#endif
    root_rect(r);
}
static void dummy(void) {}
static void void_dispatch_add(uint32_t va, void_fn fn) { if (va == 0xA50560) layout_entry = fn; }
static void_fn void_dispatch_find(uint32_t a)
{
    if (a == 0xA50560) return sub_00A50560;
    return a == 0x66A4D0 || a == 0x8385A0 || a == 0x8384D0 || a == 0xD119FC || a == 0x487990 || a == 0xA504B0 || a == 0x488220 ? dummy : NULL;
}
static uint32_t void_call_guest(uint32_t va, int n, const uint32_t *args, int pops)
{
    (void)n; (void)pops;
    if (va == 0x8385A0) return 0x20000;
    if (va == 0xD119FC) return args[2] == 0xF272C0 ? SCREEN : 0;
    assert(va == 0x66A4D0); relayout(); return 0;
}
static uint32_t void_call_guest_this(uint32_t va, uint32_t self, int n, const uint32_t *args)
{
    float r[4];
    if (va == 0x487990) { assert(self == WINDOW(0) + 0xF8 && n == 1); memcpy(r, GPTR(args[0]), sizeof r); root_rect(r); }
    else if (va == 0xA50560) { memcpy(r, GPTR(args[0]), sizeof r); layout_call(self, r); }
    else if (va == 0x488330) relayout();
    else assert(va == 0x8384D0 || va == 0xA504B0 || va == 0x488220);
    return 0;
}
#include "touch_scale_impl.h"

typedef struct { int parent; const char *name; int visible; uint32_t mode[2]; float position[2], size[2], low[2], high[2]; } row;
typedef struct { const char *screen; int align[2]; int count; const row *rows; } tree;
#include "ui_trees.h"

static void build(const tree *t)
{
    static const unsigned char getter[] = {0x8B, 0x81, 0x40, 0x01, 0, 0, 0xC3};
    memset(memory + 0x1000, 0, 0xE00000);
    memcpy(GPTR(0x70000), getter, sizeof getter);
    MEM32(0x71008) = 0x70000; MEM32(0x71024) = 0xA50560;
    MEM32(0xA848) = 0x487990; MEM32(0xA84C) = 0x488330;
    MEM32(0x10000) = 1; MEM32(0xFE719C) = 0x10000;
    MEM32(0x20004) = 0x8000; MEM32(0x8004) = 0x20;
    MEM32(SCREEN) = 0x900; MEM32(SCREEN + 0xA0) = WINDOW(0) + 0xF8;
    MEM32(SCREEN + 0x14C) = 0x52000; MEM32(0x52000) = 0x52000;
    uint32_t vector = 0x90000;
    assert(WINDOW(t->count) < 0xE00000);
    for (int i = 0; i < t->count; ++i) {
        const row *r = &t->rows[i];
        uint32_t w = WINDOW(i), p = w + 0x300, name = w + 0x3C4, length = (uint32_t)strlen(r->name);
        MEM32(w) = 0x71000; MEM32(w + 0x140) = p; MEM32(w + 0x28) = i ? WINDOW(r->parent) : 0;
        if (length > 0x3B) length = 0x3B;
        memcpy(GPTR(name), r->name, length); MEM32(p + 0x58) = name; MEM32(p + 0x5C) = name + length;
        MEM8(p + 0x70) = (uint8_t)r->visible;
        MEM32(p + 0x9C) = r->mode[0]; MEM32(p + 0x94) = r->mode[1];
        for (int axis = 0; axis < 2; ++axis) {
            MEMF(p + 0x88 + 4 * axis) = r->position[axis]; MEMF(p + 0xA4 + 4 * axis) = r->size[axis];
            MEMF(p + 0xB0 + 4 * axis) = r->low[axis]; MEMF(p + 0xBC + 4 * axis) = r->high[axis];
        }
        MEM32(w + 0xA4) = vector;
        for (int k = i + 1; k < t->count; ++k) if (t->rows[k].parent == i) { MEM32(vector) = WINDOW(k); vector += 4; }
        MEM32(w + 0xA8) = vector;
    }
    /* The root's IScreen shares the window's block: its table goes where no window field is read. */
    MEM32(WINDOW(0) + 0xF8) = 0xA800; MEM32(WINDOW(0) + 0xF8 + 0xC8) = 0xD000;
    for (int axis = 0; axis < 2; ++axis) {
        root_align[axis] = (uint32_t)(t->align[axis] < 0 ? 0 : t->align[axis]);
        MEM32(0xD0FC + 4 * axis) = root_align[axis];
    }
}

int main(void)
{
    static const struct { int w, h; } displays[] = {{2424, 1080}, {2160, 1080}, {1920, 1080}, {1680, 1264}, {1024, 768}};
    static const int percents[] = {100, 110, 125, 150, 200};
    FILE *out = fopen(OUT_PATH, "w"); assert(out);
    for (unsigned t = 0; t < sizeof trees / sizeof *trees; ++t)
        for (unsigned d = 0; d < sizeof displays / sizeof *displays; ++d)
            for (unsigned s = 0; s < sizeof percents / sizeof *percents; ++s) {
                build(&trees[t]);
                memset(&fit, 0, sizeof fit); memset(fit_memory, 0, sizeof fit_memory); memset(&viewport, 0, sizeof viewport);
                memset(layers, 0, sizeof layers); memset(&canvas_seen, 0, sizeof canvas_seen); safe_root = 0; g_esp = 0x7F000;
                buffer_width = displays[d].w; buffer_height = displays[d].h;
                double aspect = (double)buffer_width / buffer_height;
                MEMF(0xF74BE8) = 1024; MEMF(0xF74BEC) = 768;
                MEMF(0xF74BF0) = (float)buffer_width; MEMF(0xF74BF4) = (float)buffer_height;
                MEMF(0xF74BE0) = aspect > (double)1.3333334f ? (float)floor(768.0 * aspect + (double).99f) : 1024;
                MEMF(0xF74BE4) = aspect > (double)1.3333334f ? 768 : (float)floor(1024.0 / aspect + (double).99f);
                relayout();
                void_touch_set_scale((float)percents[s] / 100);
                for (int pump = 0; pump < 6; ++pump) void_touch_scale_pump();
                fprintf(out, "@ %s %d %d %d %d %.4f %.4f\n", trees[t].screen, displays[d].w, displays[d].h, percents[s], fit.percent,
                        MEMF(0xF74BE0), MEMF(0xF74BE4));
                for (int i = 0; i < trees[t].count; ++i) {
                    int shown = 1;
                    for (int k = i; k >= 0; k = trees[t].rows[k].parent) shown = shown && trees[t].rows[k].visible;
                    if (shown) fprintf(out, "%d %g %g %g %g\n", i, MEMF(WINDOW(i) + 0x64), MEMF(WINDOW(i) + 0x68),
                                       MEMF(WINDOW(i) + 0x3A4), MEMF(WINDOW(i) + 0x3A8));
                }
            }
    fclose(out);
    printf("PASS ui trees %u\n", (unsigned)(sizeof trees / sizeof *trees));
    return 0;
}
