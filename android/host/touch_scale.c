/* Native UI virtual coordinates; the renderer and camera keep their resolution. */
#include "host.h"
#include "audio_native.h"
#include "input.h"
#include "touch.h"
#include <math.h>
#include <string.h>

extern int void_android_display_size(int *w, int *h) __attribute__((weak));

static pthread_mutex_t scale_lock = PTHREAD_MUTEX_INITIALIZER;
static int scale_percent = 100;
/* Java publishes physical window/cutout bounds; only the guest UI thread uses
   the applied insets. Nothing changes the D3D viewport, camera or hit-test ABI. */
static struct { int width, height, edge[4]; } safe_pending, safe_current;
static float safe_active[4];
static uint32_t safe_root;
/* The cutout margin (port_settings.c: port_cutout_margin, latched by the frame pump):
   0 none, 1 description screens, 2 every screen. safe_applied: a root other than the
   current one may still hold an inset parent rectangle. */
static int safe_mode = 1, safe_mode_pending = 1, safe_applied;
static uint32_t viewport_scratch;
static struct {
    uint32_t screen, root, type;
    float width, height, actual_x, actual_y;
    float rect[4];
} viewport;
/* The scale the current screen is shown at: the requested one, or less when an
   element of it would not fit on the screen otherwise. */
static struct { uint32_t screen; int requested, percent; } fit;
static struct { uint32_t screen, root; float width, height; } loading_layout;
/* A screen can keep drawing underneath the current screen. Its layout and
   conversion to pixels must use the same canvas until it becomes current again. */
typedef struct {
    uint32_t screen, root, window, type, resource;
    float width, height;
    int requested, percent;
    struct { uint32_t widget, window, placement; float width, height, x, y; } modal;
} scale_layer;
static scale_layer layers[64];
static unsigned resource_check_pump;
static unsigned next_layer, drawing_layer;
static struct { uint32_t method; void_fn original; } layer_draw_hooks[64];

static uint32_t scale_read32(uint32_t address)
{
    return void_vm_readable(address, 4) ? MEM32(address) : 0;
}

static uint32_t scale_virtual_base(uint32_t object, unsigned slot)
{
    uint32_t table = scale_read32(object + 4);
    if (!object || !table || !void_vm_readable(table + slot, 4)) return 0;
    uint32_t base = object + 4 + MEM32(table + slot);
    return void_vm_readable(base, 4) ? base : 0;
}

static uint32_t scale_current_screen(void)
{
    uint32_t screens = scale_read32(0x00FE719Cu);
    if (!screens || !void_vm_readable(screens, 12) ||
        !void_dispatch_find(0x008385A0u) || !void_dispatch_find(0x00D119FCu)) return 0;
    uint32_t interface = void_call_guest(0x008385A0u, 0, NULL, 1);
    uint32_t base = scale_virtual_base(interface, 4);
    if (!base) return 0;
    const uint32_t args[] = {base, 0, 0x00F272C0u, 0x00F323A8u, 0};
    uint32_t screen = void_call_guest(0x00D119FCu, 5, args, 0);
    return void_vm_readable(screen, 0x150) ? screen : 0;
}

static uint32_t scale_root(uint32_t screen, int require_idle)
{
    uint32_t root = scale_read32(screen + 0xA0), table = scale_read32(root);
    uint32_t head = scale_read32(screen + 0x14C);
    /* This is the original CWindowScreen parent-rectangle ABI, not an arbitrary window. */
    return root >= 0xF8 && (!require_idle || (head && scale_read32(head) == head)) &&
           void_vm_readable(root - 0xF8, 0x200) &&
           scale_read32(table + 0x48) == 0x00487990u
#ifndef HOMM5_LEGACY_UI
           && scale_read32(table + 0x4C) == 0x00488330u
#endif
           ? root : 0;
}

static uint32_t scale_screen_root(uint32_t screen)
{
    return scale_root(screen, 1);
}

static int scale_layer_live(const scale_layer *layer)
{
    return layer->screen && scale_read32(layer->screen) == layer->type &&
           scale_root(layer->screen, 0) == layer->root &&
           scale_read32(layer->root + 0xC8) == layer->resource;
}

/* CWindowScreen's native modal owner (the same field used to restrict pointer hits). */
static uint32_t scale_modal_widget(uint32_t root)
{
    return scale_read32(root - 0xF8 + 0x1F4);
}

static void scale_resource_text(uint32_t window, unsigned depth, unsigned *remaining, int inside);

static void scale_draw_in_canvas(void_fn draw, float width, float height, uint32_t root)
{
    const float saved_w = MEMF(0x00F74BE0u), saved_h = MEMF(0x00F74BE4u);
    MEMF(0x00F74BE0u) = width;
    MEMF(0x00F74BE4u) = height;
    ++drawing_layer;
    /* A stock setter can rebuild a covered map's CML using the town/modal
       canvas. Retaining the map's geometry does not retain those glyphs.
       Check immediately before drawing, on this layer's own canvas. */
    void_regs saved;
    void_regs_save(&saved);
    unsigned remaining = 4096;
    if (root) scale_resource_text(root - 0xF8, 0, &remaining, 0);
    void_regs_load(&saved);
    draw();
    --drawing_layer;
    MEMF(0x00F74BE0u) = saved_w;
    MEMF(0x00F74BE4u) = saved_h;
}

static void scale_layer_draw(void)
{
    uint32_t method = scale_read32(scale_read32(g_ecx) + 0x38);
    unsigned hook = 0;
    while (hook < sizeof layer_draw_hooks / sizeof *layer_draw_hooks &&
           layer_draw_hooks[hook].method != method) ++hook;
    if (hook == sizeof layer_draw_hooks / sizeof *layer_draw_hooks || !layer_draw_hooks[hook].original) return;
    void_fn draw = layer_draw_hooks[hook].original;
    for (unsigned i = 0; i < sizeof layers / sizeof *layers; ++i) {
        const scale_layer *layer = &layers[i];
        if (layer->window == g_ecx && layer->width > 0 && scale_layer_live(layer)) {
            scale_draw_in_canvas(draw, layer->width, layer->height, layer->root);
            return;
        }
        if (layer->modal.window == g_ecx && scale_layer_live(layer) &&
            scale_modal_widget(layer->root) == layer->modal.widget) {
            scale_draw_in_canvas(draw, layer->modal.width, layer->modal.height, 0);
            return;
        }
    }
    draw();
}

static uint32_t scale_hook_draw(uint32_t widget)
{
    /* IWindow is the virtual base reached through the complete CWindow's +0x10 table. */
    uint32_t window = scale_virtual_base(widget + 0x0C, 8);
    if (!window) return 0;
    uint32_t method = scale_read32(scale_read32(window) + 0x38);
    if (!method) return 0;
    for (unsigned i = 0; i < sizeof layer_draw_hooks / sizeof *layer_draw_hooks; ++i) {
        if (layer_draw_hooks[i].method == method) return window;
        if (!layer_draw_hooks[i].method) {
            void_fn original = void_dispatch_find(method);
            if (!original || original == scale_layer_draw) return 0;
            layer_draw_hooks[i].method = method;
            layer_draw_hooks[i].original = original;
            void_dispatch_add(method, scale_layer_draw);
            return window;
        }
    }
    return 0;
}

static scale_layer *scale_layer_current(uint32_t screen)
{
    uint32_t root = screen ? scale_root(screen, 0) : 0;
    if (!root) return NULL;
    for (unsigned i = 0; i < sizeof layers / sizeof *layers; ++i) {
        scale_layer *layer = &layers[i];
        if (layer->screen == screen && layer->root == root && scale_layer_live(layer)) return layer;
    }
    uint32_t window = scale_hook_draw(root - 0xF8);
    if (!window) return NULL;
    scale_layer *layer = &layers[next_layer++ % (sizeof layers / sizeof *layers)];
    *layer = (scale_layer){.screen = screen, .root = root, .window = window,
                           .type = scale_read32(screen), .resource = scale_read32(root + 0xC8)};
    return layer;
}

#ifdef HOMM5_LEGACY_UI
/* 1.6/2.1 keep a mutable canvas getter, but their coordinate conversions
   still load fixed constants. Checked generated patches use that same canvas.
   Their IScreen has no ToE Reposition virtual method: reproduce its geometry
   through the original parent-rectangle layout and child binding calls. */
void void_touch_legacy_root_rect(uint32_t root, uint32_t destination)
{
    if (!void_vm_writable(destination, 16)) return;
    (void)root;
    float rect[4] = {0, 0, MEMF(0x00F74BE0u), MEMF(0x00F74BE4u)};
    if (!isfinite(rect[2]) || !isfinite(rect[3]) || rect[2] <= 0 || rect[3] <= 0) return;
    /* The old WindowScreen schema has no ToE HorAlign/VerAlign tail.
       Give its original CWindow::Layout the canvas as parent; the existing
       Placement alignment/margins still decide the root's own geometry. */
    memcpy(GPTR(destination), rect, sizeof rect);
}

void void_touch_legacy_relayout(void)
{
    /* As ToE's original resize/relayout: a shown console would stay pushed, laid out off the screen. */
    void_touch_console_close();
    uint32_t interface = void_call_guest(0x008385A0u, 0, NULL, 1), seen[64];
    unsigned count = 0;
    if (!viewport_scratch) viewport_scratch = void_galloc(16);
    while (interface && viewport_scratch && count < 64) {
        for (unsigned i = 0; i < count; ++i) if (seen[i] == interface) return;
        seen[count++] = interface;
        uint32_t base = scale_virtual_base(interface, 4);
        if (base) {
            const uint32_t args[] = {base, 0, 0x00F272C0u, 0x00F323A8u, 0};
            uint32_t screen = void_call_guest(0x00D119FCu, 5, args, 0);
            uint32_t root = screen ? scale_screen_root(screen) : 0;
            if (root) {
                void_touch_legacy_root_rect(root, viewport_scratch);
                void_call_guest_this(0x00487990u, root, 1, &viewport_scratch);
                void_call_guest_this(0x00488220u, root - 0xF8, 0, NULL);
            }
        }
        interface = void_call_guest_this(0x008384D0u, interface, 0, NULL);
    }
}

void void_touch_legacy_resize(uint32_t width, uint32_t height)
{
    if (!width || !height || width > 16384 || height > 16384) return;
    MEMF(0x00F74BF0u) = (float)width;
    MEMF(0x00F74BF4u) = (float)height;
    double aspect = (double)width / height;
    MEMF(0x00F74BE0u) = aspect > (double)1.3333334f ? (float)floor(768.0 * aspect + (double).99f) : 1024;
    MEMF(0x00F74BE4u) = aspect > (double)1.3333334f ? 768 : (float)floor(1024.0 / aspect + (double).99f);
    void_touch_legacy_relayout();
}
#endif

static int scale_viewport_apply(void)
{
    if (!viewport.root || scale_current_screen() != viewport.screen ||
        scale_screen_root(viewport.screen) != viewport.root ||
        !void_dispatch_find(0x00487990u) || !void_dispatch_find(0x00A504B0u) ||
        !void_dispatch_find(0x00488220u)) return 0;
    if (!viewport_scratch) viewport_scratch = void_galloc(16);
    if (!viewport_scratch || !void_vm_writable(viewport_scratch, 16)) return 0;
    memcpy(GPTR(viewport_scratch), viewport.rect, sizeof viewport.rect);
    /* Legacy resource invalidation clears populated lists; their geometry setter already reflows children. */
    void_call_guest_this(0x00487990u, viewport.root, 1, &viewport_scratch);
    if (scale_current_screen() != viewport.screen || scale_screen_root(viewport.screen) != viewport.root) return 0;
#ifndef HOMM5_LEGACY_UI
    void_call_guest_this(0x00A504B0u, viewport.root + 0x14, 0, NULL);
    if (scale_current_screen() != viewport.screen || scale_screen_root(viewport.screen) != viewport.root) return 0;
#endif
    void_call_guest_this(0x00488220u, viewport.root - 0xF8, 0, NULL);
    if (scale_current_screen() != viewport.screen || scale_screen_root(viewport.screen) != viewport.root) return 0;
    viewport.actual_x = MEMF(viewport.root - 0xF8 + 0x64);
    viewport.actual_y = MEMF(viewport.root - 0xF8 + 0x68);
    return isfinite(viewport.actual_x) && isfinite(viewport.actual_y);
}

/* The screens that keep clear of a display cutout. A description screen has the hero
   screen's layout: its root spans the canvas (ALIGN_SCREEN) and a 512-wide page sits at
   its low edge (x 60), the bookmark tabs at x 2..89, where a landscape cutout covers them.
   The ToE classes (primary vtables, their CBaseScreen at offset 0) and their resources; the
   1.6/2.1 contracts map each vtable to the same RTTI class of their engine (the port's
   legacy_widescreen gives their resources the same page layout). */
static int scale_safe_screen(uint32_t screen)
{
    uint32_t type = scale_read32(screen);
    if (!type) return 0;
    static const uint32_t pages[] = {
        0x00E3584Cu, /* CHeroScreen2: hero details and the meeting/exchange (HeroScreen3) */
        0x00E2BF74u, /* CTavernScreen: hire, rumours and thieves' guild (TavernScreen) */
        0x00E3673Cu, /* CHireScreen: creature hire and caravans (HireCreatures) */
        0x00E403BCu, /* CCreatureInfoScreen (CreatureInfo) */
        0x00E2B4F4u, /* CMarketplaceAndMailScreen (MarketplaceAndMail) */
        0x00E2C59Cu, /* CCreatureArtifactsUser: Academy creature artifacts (AcademyCreatureArtifacts) */
        0x00E4094Cu, /* CGhostInfo (GhostInfo) */
        0x00E2B814u, /* CMageGuild2 (MageGuild) */
        0x00E2E24Cu, /* CTownInfoScreen (TownInfo) */
    };
    if (safe_mode <= 0) return 0;
    /* Always: every screen but two. The loading screen lays out its own root before its
       progress draws (void_touch_loading_frame) and has nothing at an edge. The town build
       tree (CTownBuildScreen, TownBuildNew) keeps its native root: its root-owned arrows follow
       the holder only on a zero-origin root (scale_town_holder), and its building icons start
       at x 118, clear of a cutout band. */
    if (safe_mode >= 2) return type != 0x00E34674u && type != 0x00E2D9D4u;
    for (unsigned i = 0; i < sizeof pages / sizeof *pages; ++i)
        if (type == pages[i]) return 1;
    return 0;
}

static void scale_cutout_insets(uint32_t screen, float width, float height, float edge[4])
{
    memset(edge, 0, 4 * sizeof *edge);
    if (!scale_safe_screen(screen) || safe_current.width <= 0 || safe_current.height <= 0) return;
    int w, h;
    void_input_screen_size(&w, &h);
    if (w <= 0 || h <= 0) return;
    double fit_scale = fmin((double)safe_current.width / w, (double)safe_current.height / h);
    double drawn[2] = {w * fit_scale, h * fit_scale};
    double bars[2] = {(safe_current.width - drawn[0]) * .5, (safe_current.height - drawn[1]) * .5};
    for (int i = 0; i < 4; ++i) {
        /* A cutout entirely inside a letterbox bar does not cover game UI. */
        double fraction = fmax(0, safe_current.edge[i] - bars[i % 2]) / drawn[i % 2];
        edge[i] = ceilf((float)fmin(.45, fraction) * (i % 2 ? height : width));
    }
}

static int scale_safe_owner(uint32_t owner)
{
    return safe_root && owner == safe_root && scale_safe_screen(viewport.screen);
}

/* The screen's root keeps the 1024x768 frame its windows are drawn for, anchored at
   the top-left of the screen; scale_anchor then brings every element onto it. */
static int scale_viewport_ready(float width, float height)
{
    uint32_t screen = scale_current_screen(), root = screen ? scale_screen_root(screen) : 0;
    if (!root || !isfinite(width) || !isfinite(height) || width <= 0 || height <= 0) {
        viewport.root = 0;
        return 0;
    }
    float edge[4];
    scale_cutout_insets(screen, width, height, edge);
    if (memcmp(edge, safe_active, sizeof edge)) {
        memcpy(safe_active, edge, sizeof edge);
        viewport.root = 0;
    }
    safe_root = (edge[0] || edge[1] || edge[2] || edge[3]) ? root - 0xF8 : 0;
    if (viewport.screen == screen && viewport.root == root && viewport.type == scale_read32(screen) &&
        viewport.width == width && viewport.height == height) {
        /* Original resize/layout can run between gestures. Restore our parent rectangle once. */
        if (MEMF(root - 0xF8 + 0x64) != viewport.actual_x ||
            MEMF(root - 0xF8 + 0x68) != viewport.actual_y) return scale_viewport_apply();
        return 1;
    }
#ifdef HOMM5_LEGACY_UI
    uint32_t horizontal = 3, vertical = 3;
#else
    uint32_t resource = scale_read32(root + 0xC8);
    if (!resource || !void_vm_readable(resource, 0x104)) return 0;
    uint32_t horizontal = MEM32(resource + 0xFC), vertical = MEM32(resource + 0x100);
    if (horizontal > 3 || vertical > 3) return 0;
#endif
    float canvas_w = fmaxf(width, 1024), canvas_h = fmaxf(height, 768);
    float span_w = horizontal == 3 ? canvas_w : 1024;
    float span_h = vertical == 3 ? canvas_h : 768;
    float base_x = horizontal == 1 ? (canvas_w - 1024) * 0.5f : horizontal == 2 ? canvas_w - 1024 : 0;
    float base_y = vertical == 1 ? (canvas_h - 768) * 0.5f : vertical == 2 ? canvas_h - 768 : 0;
    viewport.screen = screen; viewport.root = root; viewport.type = scale_read32(screen);
    viewport.width = width; viewport.height = height;
    const float frame[4] = {base_x, base_y, base_x + span_w, base_y + span_h};
    const float inner[4] = {edge[0], edge[1], canvas_w - edge[2], canvas_h - edge[3]};
    for (int axis = 0; axis < 2; ++axis) {
        float lo = frame[axis], hi = frame[axis + 2];
        if (hi - lo <= inner[axis + 2] - inner[axis]) {
            /* A 1024x768 frame that fits beside the cutout moves there whole (a centred one
               usually already is): its windows keep their own layout. */
            float shift = lo < inner[axis] ? inner[axis] - lo : hi > inner[axis + 2] ? inner[axis + 2] - hi : 0;
            viewport.rect[axis] = lo + shift; viewport.rect[axis + 2] = hi + shift;
        } else {
            /* A frame spanning the canvas (ALIGN_SCREEN) narrows to the cutout's inner side. */
            viewport.rect[axis] = fmaxf(lo, inner[axis]);
            viewport.rect[axis + 2] = fminf(hi, inner[axis + 2]);
        }
    }
    if (safe_root) safe_applied = 1;
    if (scale_viewport_apply()) {
        if (safe_root)
            VLOG("[touch] ui-safe screen=%08X type=%08X mode=%d root=%.1f,%.1f..%.1f,%.1f edge=%.0f,%.0f,%.0f,%.0f",
                 screen, viewport.type, safe_mode, viewport.rect[0], viewport.rect[1], viewport.rect[2],
                 viewport.rect[3], edge[0], edge[1], edge[2], edge[3]);
        return 1;
    }
    viewport.root = 0;
    return 0;
}

/* Every element of an anchored screen stays on it: there is nothing left to pan to. */
int void_touch_ui_pan(uint32_t screen, float dx, float dy)
{
    (void)screen; (void)dx; (void)dy;
    return 0;
}

/* ------------------------------------------------------------ anchoring */

/* A CWindow's placement (its primary vtable slot +8): the original getters are all
   "mov eax, [ecx+disp32]; ret", read here without a guest call. Fields used, as the
   original layout 0x00A50560 / 0x00A4D630 and IWindow::IsVisible 0x00A4EC70 use them:
   +0x70 visible, +0x88/+0x8C position, +0x94/+0x9C vertical/horizontal mode,
   +0xA4/+0xA8 size, +0xB0/+0xB4 low and +0xBC/+0xC0 high margins. */
static uint32_t scale_placement(uint32_t window)
{
    uint32_t table = scale_read32(window), getter = table ? scale_read32(table + 8) : 0;
    if (!getter || !void_vm_readable(getter, 7)) return 0;
    const uint8_t *code = (const uint8_t *)GPTR(getter);
    if (code[0] != 0x8B || code[1] != 0x81 || code[6] != 0xC3) return 0;
    uint32_t offset;
    memcpy(&offset, code + 2, 4);
    if (offset > 0x1000 || !void_vm_readable(window + offset, 4)) return 0;
    uint32_t placement = MEM32(window + offset);
    return void_vm_readable(placement, 0xC4) ? placement : 0;
}

/* 0x00A4D630: an element's position on one axis inside its parent's span. */
static float scale_native_position(uint32_t mode, float origin, float span, float position,
                                   float low, float size)
{
    switch (mode) {
    case 1: return origin + truncf((span - truncf(size)) * 0.5f) + position;
    case 2: return origin + span - size + position;
    case 3: return origin + low;
    default: return origin + position;
    }
}

static int scale_near(float a, float b) { return fabsf(a - b) <= 1.5f; }

/* [lo, lo+size) moved inside [0, view), or to 0 when it is larger. */
static float scale_clamp(float lo, float size, float view)
{
    if (size >= view) return 0;
    return roundf(fminf(fmaxf(lo, 0), view - size));
}

/* UI 200% halves the 100% canvas. A dialog centred on that canvas then has its
   centre on the shrunk view's far edge; clamping it to view-size pins the plate
   in the corner. A window that merely sits past the edge still clamps. */
static int scale_centred_on_full(float lo, float size, float view)
{
    float centre = lo + size * 0.5f;
    return size + 2.0f < view && lo < view && lo + size > view && centre >= view - 2.0f;
}

/* The shift that brings [lo, lo+size) of a frame [frame_lo, frame_hi) onto the
   screen's [0, view): to the edge it belongs to (its mode, else where it is drawn
   in the frame), or the centre, and never past an edge when it fits. */
static float scale_anchor_shift(uint32_t mode, float lo, float size, float frame_lo, float frame_hi, float view)
{
    float frame = frame_hi - frame_lo;
    if (frame <= view + 0.5f) {
        /* Self-positioned dialogs may retain their old position after the root has resized. */
        if (mode != 2 && size <= view) {
            if (scale_centred_on_full(lo, size, view)) return (view - size) * 0.5f - lo;
            return scale_clamp(lo, size, view) - lo;
        }
        return 0;
    }
    float centre = (lo + size * 0.5f - frame_lo) / frame, shift;
    if (mode == 2 || (mode != 1 && centre > 0.6f)) shift = view - frame_hi;
    else if (mode == 1 || centre >= 0.4f) shift = (view - frame) * 0.5f - frame_lo;
    else shift = -frame_lo;
    /* Far-edge resources may intentionally overdraw (JogDialBase: +6,+16).
       Clamping that background alone separates it from sibling buttons. */
    if (size <= view) {
        if (lo + shift < 0) shift = -lo;
        if (mode != 2 && lo + shift + size > view) shift = view - size - lo;
    } else if (size > view) {
        shift = -lo;
    }
    return roundf(shift);
}

/* A window's rectangle as IWindow 0xD4 (0x00A4DFF0) gives it to its children. */
static int scale_rect(uint32_t window, float rect[4])
{
    uint32_t placement = scale_placement(window);
    if (!placement || !void_vm_readable(window + 0x64, 8)) return 0;
    rect[0] = MEMF(window + 0x64); rect[1] = MEMF(window + 0x68);
    rect[2] = rect[0] + MEMF(placement + 0xA4); rect[3] = rect[1] + MEMF(placement + 0xA8);
    for (int i = 0; i < 4; ++i) if (!isfinite(rect[i])) return 0;
    return 1;
}

/* A CWindowScreen (its IScreen at +0xF8 is the original root ABI). */
static int scale_is_root(uint32_t window)
{
    uint32_t table = window ? scale_read32(window + 0xF8) : 0;
    return table && scale_read32(table + 0x48) == 0x00487990u
#ifndef HOMM5_LEGACY_UI
           && scale_read32(table + 0x4C) == 0x00488330u
#endif
           ;
}

/* The size an element gets laid out at: margins decide it on a stretched axis. */
static float scale_size(uint32_t mode, float span, float size, float low, float high)
{
    return mode == 3 ? span - low - high : size;
}

static int scale_covers(const float rect[4], const float frame[4])
{
    return rect[2] - rect[0] >= frame[2] - frame[0] - 1 && rect[3] - rect[1] >= frame[3] - frame[1] - 1;
}

static int scale_named(uint32_t placement, const char *expected)
{
    uint32_t name = scale_read32(placement + 0x58), end = scale_read32(placement + 0x5C);
    size_t length = strlen(expected);
    return name && end - name == length && void_vm_readable(name, end - name) && !memcmp(GPTR(name), expected, length);
}

/* CTownBuildScreen creates root-owned arrows from the absolute positions of
   building_x_y windows inside BuildingsHolder (65AAE0; the legacy builders are
   independently mapped). Relayout moves the holder but does not recreate those
   cached positions. Follow its actual motion, not a guessed scale/128px delta. */
static int scale_building_cell(uint32_t placement)
{
    uint32_t begin = scale_read32(placement + 0x58), end = scale_read32(placement + 0x5C);
    if (!begin || end < begin || end - begin < 12 || end - begin > 40 ||
        !void_vm_readable(begin, end - begin)) return 0;
    const char *name = (const char *)GPTR(begin);
    unsigned at = 9, length = end - begin;
    if (memcmp(name, "building_", 9) || name[at] < '0' || name[at] > '9') return 0;
    while (at < length && name[at] >= '0' && name[at] <= '9') ++at;
    if (at + 1 >= length || name[at++] != '_' || name[at] < '0' || name[at] > '9') return 0;
    while (at < length && name[at] >= '0' && name[at] <= '9') ++at;
    return at == length;
}

static uint32_t scale_town_holder(uint32_t window)
{
    if (scale_read32(fit.screen) != 0x00E2D9D4u) return 0;
    uint32_t interface = scale_screen_root(fit.screen), root = interface >= 0xF8 ? interface - 0xF8 : 0;
    uint32_t placement = scale_placement(window);
    if (!root || scale_read32(window + 0x28) != root || !placement ||
        !MEM8(placement + 0x70) || !scale_named(placement, "") ||
        !void_vm_readable(root + 0x64, 8) || MEMF(root + 0x64) != 0 || MEMF(root + 0x68) != 0) return 0;
    /* The original full-screen construction root has zero origin. Do not mix
       its root-absolute arrow offsets with an unknown translated-root ABI. */
    uint32_t begin = scale_read32(window + 0xA4), end = scale_read32(window + 0xA8);
    if (!begin || end < begin || (end - begin) % 4 || end - begin > 4096 ||
        !void_vm_readable(begin, end - begin)) return 0;
    for (uint32_t at = begin; at < end; at += 4) {
        uint32_t child = MEM32(at), own = child && child != window ? scale_placement(child) : 0;
        if (own && scale_read32(child + 0x28) == window && scale_building_cell(own)) return root;
    }
    return 0;
}

static void scale_town_arrows(uint32_t holder, uint32_t root, float dx, float dy)
{
    if (scale_town_holder(holder) != root || !void_dispatch_find(0x00D119FCu)) return;
    unsigned moved = 0;
    for (unsigned i = 0; i < 1024; ++i) {
        /* A native setter can replace vector storage or a COW placement. */
        uint32_t begin = scale_read32(root + 0xA4), end = scale_read32(root + 0xA8);
        if (!begin || end < begin || (end - begin) % 4 || end - begin > 4096 ||
            i >= (end - begin) / 4 || !void_vm_readable(begin, end - begin)) break;
        uint32_t child = MEM32(begin + 4 * i), placement = child ? scale_placement(child) : 0;
        if (!placement || scale_read32(child + 0x28) != root ||
            MEM32(placement + 0x94) || MEM32(placement + 0x9C) ||
            !(scale_named(placement, "arrow_1") || scale_named(placement, "arrow_2") ||
              scale_named(placement, "arrow_3"))) continue;
        float point[2] = {MEMF(placement + 0x88) + dx, MEMF(placement + 0x8C) + dy};
        if (!isfinite(point[0]) || !isfinite(point[1]) || fabsf(point[0]) > 16384 || fabsf(point[1]) > 16384) continue;
        /* Keep the original interface/SetPlacement(x,y,0,0,3) and its COW,
           clipping and child-layout behavior; never edit a shared resource. */
        const uint32_t cast[] = {child, 0, 0x00F2DA88u, 0x00F2DAF4u, 0};
        uint32_t window = void_call_guest(0x00D119FCu, 5, cast, 0);
        uint32_t method = scale_read32(scale_read32(window) + 0x58);
        if (!window || !method || !void_dispatch_find(method)) continue;
        if (scale_town_holder(holder) != root || scale_read32(child + 0x28) != root) return;
        uint32_t args[5] = {0, 0, 0, 0, 3};
        memcpy(args, point, sizeof point);
        void_call_guest_this(method, window, 5, args);
        ++moved;
    }
    VLOG("[touch] ui-town-arrows root=%08X moved=%u delta=%.2f,%.2f", root, moved, dx, dy);
}

/* An element of a screen: a child of its root, or of a container as large as the
   root (the screens' "Main" windows), shown with its ancestors. Gives the root's
   frame, and whether the element is such a container itself. */
static int scale_element(uint32_t window, uint32_t placement, float frame[4], int *container)
{
    uint32_t parent = scale_read32(window + 0x28), root = 0;
    if (!MEM8(placement + 0x70) || !parent) return 0;
    /* StackInfo positions already come from world-to-screen projection. */
    if (scale_named(placement, "StackInfo")) return 0;
    uint32_t own = scale_placement(parent);
    if (!own || !MEM8(own + 0x70)) return 0;
    if (scale_is_root(parent)) {
        root = parent;
    } else {
        uint32_t grand = scale_read32(parent + 0x28), outer = grand ? scale_placement(grand) : 0;
        float rect[4];
        if (!outer || !MEM8(outer + 0x70) || !scale_is_root(grand) || !scale_rect(parent, rect) ||
            !scale_rect(grand, frame) || !scale_covers(rect, frame)) return 0;
        root = grand;
    }
    if (!scale_rect(root, frame)) return 0;
    float rect[4] = {0, 0, MEMF(placement + 0xA4), MEMF(placement + 0xA8)};
    rect[2] = scale_size(MEM32(placement + 0x9C), frame[2] - frame[0], rect[2],
                         MEMF(placement + 0xB0), MEMF(placement + 0xBC));
    rect[3] = scale_size(MEM32(placement + 0x94), frame[3] - frame[1], rect[3],
                         MEMF(placement + 0xB4), MEMF(placement + 0xC0));
    *container = parent == root && scale_covers(rect, frame);
    return (int)root; /* Also identify the actual owner: never inset an unrelated modal/root. */
}

/* Where the original layout 0x00A50560 places an element inside the parent
   rectangle, and the shift that anchors it on the view. */
static void scale_place(uint32_t placement, const float parent[4], const float frame[4], float view_w, float view_h,
                        float position[2], float size[2], float shift[2])
{
    for (int axis = 0; axis < 2; ++axis) {
        uint32_t mode = MEM32(placement + (axis ? 0x94 : 0x9C));
        float span = parent[axis + 2] - parent[axis];
        size[axis] = scale_size(mode, span, MEMF(placement + 0xA4 + 4 * axis),
                                MEMF(placement + 0xB0 + 4 * axis), MEMF(placement + 0xBC + 4 * axis));
        position[axis] = scale_native_position(mode, parent[axis], span, MEMF(placement + 0x88 + 4 * axis),
                                               MEMF(placement + 0xB0 + 4 * axis), size[axis]);
        shift[axis] = scale_anchor_shift(mode, position[axis], size[axis], frame[axis], frame[axis + 2],
                                         axis ? view_h : view_w);
    }
    /* Its border is part of the left-anchored ATB texture, not this text panel. */
    if (scale_read32(viewport.screen) == 0x00E1DA84u && scale_named(placement, "PredictionBox") &&
        frame[2] - frame[0] > view_w + 0.5f)
        shift[0] = -frame[0];
    /* Deployment text must not cover the army after the camera frames it. */
    if (scale_read32(viewport.screen) == 0x00E1DA84u && scale_named(placement, "WindowFadedText"))
        shift[1] = roundf(fminf(50.0f, view_h * .1f) - position[1]);
}

static void scale_place_safe(uint32_t owner, uint32_t placement, const float parent[4], const float frame[4],
                              float view_w, float view_h, float position[2], float size[2], float shift[2])
{
    if (!scale_safe_owner(owner)) {
        scale_place(placement, parent, frame, view_w, view_h, position, size, shift);
        return;
    }
    float inner_parent[4], inner_frame[4];
    for (int i = 0; i < 4; ++i) {
        inner_parent[i] = parent[i] - safe_active[i % 2];
        inner_frame[i] = frame[i] - safe_active[i % 2];
    }
    float inner_view[2] = {view_w - safe_active[0] - safe_active[2], view_h - safe_active[1] - safe_active[3]};
    scale_place(placement, inner_parent, inner_frame, inner_view[0], inner_view[1], position, size, shift);
    for (int axis = 0; axis < 2; ++axis) {
        /* A cutout also activates this pass at UI100. On an unreduced axis the
           root's inset parent rectangle already moves the whole interface away
           from the cutout through the native layout: a full-height structural
           hero page keeps its Y125, and no single window is pulled out of its
           group. Clamping only the windows that overhang the inset (the hero
           tabs, the meeting's left page) moved them off their art and under
           siblings that then took their taps. */
        if (axis ? view_h >= 767.5f : view_w >= 1023.5f) shift[axis] = 0;
        else if ((safe_active[axis] || safe_active[axis + 2]) && size[axis] <= inner_view[axis])
            /* Do not round a fractional far edge back underneath the cutout. */
            shift[axis] = fminf(inner_view[axis] - size[axis], fmaxf(0, position[axis] + shift[axis])) - position[axis];
        position[axis] += safe_active[axis];
    }
}

/* CWindow::Layout(const float parent[4]), thiscall, RET 4, as virtual calls reach
   it (its dispatch entry): a dialog's modal loop lays out its windows while the
   frame pumps wait for it. Above 100% an element of a screen gets its parent's
   rectangle shifted by its anchor, so the original layout places it, its children
   and its text on the smaller view. Subclasses that call it directly are anchored
   by the frame pump (scale_anchor). */
void sub_00A50560(void);

static void scale_layout_window(void)
{
    static uint32_t scratch;
    static unsigned depth;
    uint32_t window = g_ecx, rect = scale_read32(g_esp + 4), placement = 0;
    float view_w = MEMF(0x00F74BE0u), view_h = MEMF(0x00F74BE4u), parent[4], frame[4];
    float position[2], size[2], shift[2];
    int container = 0;
    uint32_t owner = 0;
    int reduced = view_w < 1023.5f || view_h < 767.5f;
    if ((!reduced && !safe_root) || !isfinite(view_w) || !isfinite(view_h) ||
        !rect || !void_vm_readable(rect, 16) || !(placement = scale_placement(window)) ||
        !(owner = (uint32_t)scale_element(window, placement, frame, &container)) || container ||
        (!reduced && !scale_safe_owner(owner))) {
        sub_00A50560();
        return;
    }
    /* A rectangle this file shifted already is laid out as given. */
    if (!scratch) scratch = void_galloc(16 * 8);
    if ((scratch && rect >= scratch && rect < scratch + 16 * 8) || (viewport_scratch && rect == viewport_scratch)) {
        sub_00A50560();
        return;
    }
    memcpy(parent, GPTR(rect), sizeof parent);
    for (int i = 0; i < 4; ++i) {
        if (!isfinite(parent[i])) { sub_00A50560(); return; }
    }
    /* A root's own children are laid out in the rectangle given (a dialog's is the screen's). */
    if (scale_is_root(scale_read32(window + 0x28))) memcpy(frame, parent, sizeof frame);
    scale_place_safe(owner, placement, parent, frame, view_w, view_h, position, size, shift);
    if ((!shift[0] && !shift[1]) || !scratch || !void_vm_writable(scratch, 16 * 8)) {
        sub_00A50560();
        return;
    }
    /* Nested layouts (its children) take the next slot. */
    uint32_t shifted = scratch + 16 * (depth++ % 8);
    float moved[4] = {parent[0] + shift[0], parent[1] + shift[1], parent[2] + shift[0], parent[3] + shift[1]};
    memcpy(GPTR(shifted), moved, sizeof moved);
    MEM32(g_esp + 4) = shifted;
    sub_00A50560();
    --depth;
}

#ifndef HOMM5_LEGACY_UI
static void scale_necromancy_icon_bounds(uint32_t window)
{
    if (scale_read32(fit.screen) != 0x00E42A1Cu || scale_read32(window) != 0x00E2FDB0u ||
        !void_vm_readable(window + 0xDC, 0x11) || !MEM8(window + 0xEC)) return;
    uint32_t placement = scale_placement(window);
    if (!placement || MEM8(placement + 0x70) || MEM32(placement + 0x9C) || MEM32(placement + 0x94) ||
        !scale_named(placement, "icon") || !void_vm_writable(window + 0x64, 8)) return;
    /* Layout defers hidden creature icons, but the drag map hit-tests them, including empty slots. */
    MEMF(window + 0x64) = MEMF(window + 0xDC) + MEMF(placement + 0x88);
    MEMF(window + 0x68) = MEMF(window + 0xE0) + MEMF(placement + 0x8C);
}
#endif

static void scale_layout_override(void)
{
    uint32_t window = g_ecx, root = scale_town_holder(window);
    float before[2] = {0, 0};
    if (root) memcpy(before, GPTR(window + 0x64), sizeof before);
    scale_layout_window();
#ifndef HOMM5_LEGACY_UI
    scale_necromancy_icon_bounds(window);
#endif
    if (!root || !void_vm_readable(window + 0x64, 8)) return;
    float dx = MEMF(window + 0x64) - before[0], dy = MEMF(window + 0x68) - before[1];
    if ((!dx && !dy) || !isfinite(dx) || !isfinite(dy) || fabsf(dx) > 16384 || fabsf(dy) > 16384) return;
    /* Additional original calls must leave CWindow::Layout's native return
       registers, flags and x87/SSE state exactly as the caller received them. */
    void_regs saved;
    void_regs_save(&saved);
    scale_town_arrows(window, root, dx, dy);
    void_regs_load(&saved);
}

typedef struct {
    float view_w, view_h;
    float need_w, need_h;          /* the largest elements: sizes do not change with the scale */
    float combat_left, combat_right;
    int anchor;                    /* move them; else only measure (the original 100% layout) */
    unsigned remaining, moved;
    unsigned stacks, map_army;
    float stack_top, stack_bottom, hud_top, map_top, map_bottom;
} scale_pass;

/* Anchors (or measures) the shown elements under a screen root or its containers. */
static void scale_anchor(uint32_t parent, unsigned depth, scale_pass *pass)
{
    float rect[4];
    if (depth == 3 || !scale_rect(parent, rect)) return;
    for (unsigned i = 0; pass->remaining; ++i) {
        /* Native layout may change the vector: reread it every time. */
        uint32_t begin = scale_read32(parent + 0xA4), end = scale_read32(parent + 0xA8);
        if (!begin || end < begin || (end - begin) % 4 || (end - begin) / 4 > 1024 ||
            i >= (end - begin) / 4 || !void_vm_readable(begin, end - begin)) break;
        --pass->remaining;
        uint32_t child = MEM32(begin + i * 4), placement = child && child != parent ? scale_placement(child) : 0;
        /* The console owns its off-screen animation; fitting or anchoring it cancels ShowConsole. */
        if (placement && scale_named(placement, "Console")) continue;
        float frame[4], position[2], size[2], shift[2];
        int container = 0;
        if (placement && MEM8(placement + 0x70) && scale_named(placement, "StackInfo")) {
            float y = MEMF(placement + 0x8C), h = MEMF(placement + 0xA8);
            if (!isfinite(y) || !isfinite(h) || y < 0 || y + h > pass->view_h) continue;
            if (isfinite(y) && isfinite(h) && h > 0) {
                pass->stack_top = pass->stacks ? fminf(pass->stack_top, y) : y;
                pass->stack_bottom = pass->stacks ? fmaxf(pass->stack_bottom, y + h) : y + h;
                ++pass->stacks;
            }
        }
        uint32_t owner = 0;
        if (!placement || !void_vm_readable(child, 0xF0) ||
            !(owner = (uint32_t)scale_element(child, placement, frame, &container))) continue;
        if (container) {
            scale_anchor(child, depth + 1, pass);
            continue;
        }
        scale_place_safe(owner, placement, rect, frame, pass->view_w, pass->view_h, position, size, shift);
        if (scale_read32(viewport.screen) == 0x00E1DA84u && MEM32(placement + 0x94) == 2) {
            if ((scale_named(placement, "ATBBar") || scale_named(placement, "PlacementBar")) &&
                MEM32(placement + 0x9C) == 0)
                pass->combat_left = fmaxf(pass->combat_left, MEMF(placement + 0x88) + size[0]);
            if (scale_named(placement, "Jogdial") && MEM32(placement + 0x9C) == 2)
                pass->combat_right = fmaxf(pass->combat_right, size[0] - MEMF(placement + 0x88));
        }
        if (scale_named(placement, "TownHeroPanel")) pass->map_army = 1;
        if (size[0] > 100 && size[1] > 40 && MEM32(placement + 0x94) == 2)
            pass->map_bottom = fminf(pass->map_bottom, position[1] + shift[1]);
        if (size[0] > pass->view_w * .5f && position[1] + shift[1] < 10 && size[1] < pass->view_h * .2f)
            pass->map_top = fmaxf(pass->map_top, position[1] + shift[1] + size[1]);
        /* Deployment's PlacementBar includes the hero portrait and is narrower than the ATB bar. */
        if ((size[0] > pass->view_w * .45f || scale_named(placement, "PlacementBar")) &&
            size[1] > 40 && MEM32(placement + 0x94) == 2)
            pass->hud_top = fminf(pass->hud_top, position[1] + shift[1]);
        float x = MEMF(child + 0x64), y = MEMF(child + 0x68);
        int native = scale_near(x, position[0]) && scale_near(y, position[1]);
        int placed = scale_near(x, position[0] + shift[0]) && scale_near(y, position[1] + shift[1]);
        /* Every shown element is measured, also one its own code repositions (a modal, or an adventure
           dialog such as level-up that centres itself without a modal loop): otherwise fitting
           alternates between scales and aborts every pending click. */
        if (size[0] >= 1 && size[1] >= 1) {
            /* Keep a far-edge inset too, so moving one panel cannot cover its siblings. */
            float inset_x = MEM32(placement + 0x9C) == 2 ? fmaxf(0, -MEMF(placement + 0x88)) : 0;
            float inset_y = MEM32(placement + 0x94) == 2 ? fmaxf(0, -MEMF(placement + 0x8C)) : 0;
            pass->need_w = fmaxf(pass->need_w, size[0] + inset_x);
            pass->need_h = fmaxf(pass->need_h, size[1] + inset_y);
        }
        if (native || placed) {
            if (placed) continue;
        } else {
            /* Windows their own code places (dialogs it centres on 1024x768, tooltips,
               dragged icons) are only kept on the screen, from where that code put them. */
            float left = scale_safe_owner(owner) ? safe_active[0] : 0;
            float top = scale_safe_owner(owner) ? safe_active[1] : 0;
            float right = scale_safe_owner(owner) ? safe_active[2] : 0;
            float bottom = scale_safe_owner(owner) ? safe_active[3] : 0;
            float span_x = pass->view_w - left - right, span_y = pass->view_h - top - bottom;
            float keep_x = scale_centred_on_full(x - left, size[0], span_x)
                               ? left + (span_x - size[0]) * 0.5f
                               : left + scale_clamp(x - left, size[0], span_x);
            float keep_y = scale_centred_on_full(y - top, size[1], span_y)
                               ? top + (span_y - size[1]) * 0.5f
                               : top + scale_clamp(y - top, size[1], span_y);
            if (size[0] < 1 || size[1] < 1 || (keep_x == x && keep_y == y)) continue;
            shift[0] = keep_x - position[0];
            shift[1] = keep_y - position[1];
        }
        if (!pass->anchor) continue;
        uint32_t layout = scale_read32(scale_read32(child) + 0x24);
        if (!layout || !void_dispatch_find(layout) || !viewport_scratch ||
            !void_vm_writable(viewport_scratch, 16)) continue;
        /* The element's own layout, its children and text against a shifted parent. */
        float moved[4] = {rect[0] + shift[0], rect[1] + shift[1], rect[2] + shift[0], rect[3] + shift[1]};
        memcpy(GPTR(viewport_scratch), moved, sizeof moved);
        void_call_guest_this(layout, child, 1, &viewport_scratch);
        ++pass->moved;
    }
}

/* Anchors (or only measures) the shown elements of a screen root (a CWindowScreen).
   Returns the largest scale (100..percent) they fit on the screen at, or 0 when it
   cannot tell. */
static int scale_fits(uint32_t root, int anchor, float width, float height, float base_w, float base_h, int percent)
{
    scale_pass pass = {.view_w = width, .view_h = height, .anchor = anchor, .remaining = 4096, .hud_top = height, .map_bottom = height};
    if (!scale_is_root(root)) return 0;
    /* The canvas is smaller than the 100% one; a cutout-only pass keeps the native camera frames. */
    int enlarged = width < base_w - 0.5f || height < base_h - 0.5f;
    scale_anchor(root, 0, &pass);
    /* Both ends of the combat HUD must fit together, not merely on their own. */
    if (pass.combat_left > 0 && pass.combat_right > 0)
        pass.need_w = fmaxf(pass.need_w, pass.combat_left + pass.combat_right);
    /* The enlarged HUD is compensated as soon as it is measured, before stack labels appear. */
    if (anchor && enlarged && scale_read32(viewport.screen) == 0x00E1DA84u)
        void_touch_combat_frame(viewport.screen, width, height, pass.hud_top, pass.stack_top, pass.stack_bottom);
    if (anchor && enlarged && scale_read32(viewport.screen) == 0x00E230E4u)
        void_touch_adventure_frame(viewport.screen, height, pass.map_army ? pass.map_top : 0,
                                    pass.map_army ? pass.map_bottom : height);
    if (pass.moved) VLOG("[touch] ui-anchor root=%08X moved=%u view=%.0fx%.0f", root, pass.moved, width, height);
    if (scale_safe_owner(root)) {
        base_w *= (width - safe_active[0] - safe_active[2]) / width;
        base_h *= (height - safe_active[1] - safe_active[3]) / height;
    }
    int fits = percent;
    if (pass.need_w > 0) fits = (int)fminf((float)fits, floorf(base_w * 100.0f / pass.need_w));
    if (pass.need_h > 0) fits = (int)fminf((float)fits, floorf(base_h * 100.0f / pass.need_h));
    return fits < 100 ? 100 : fits;
}

/* ------------------------------------------------------------------ text */

static void_fn original_list_layout;
static void_fn original_list_update;
static void scale_refresh_window(uint32_t window, unsigned depth, unsigned *remaining);

/* Filter changes create text without resizing the retained list. */
static void scale_list_update(void)
{
    static unsigned depth;
    uint32_t list = g_ecx >= 0xF8 ? g_ecx - 0xF8 : 0;
    int outer = depth++ == 0;
    original_list_update();
    if (outer && scale_read32(list) == 0x00E94034u) {
        void_regs saved;
        void_regs_save(&saved);
        unsigned remaining = 4096;
        scale_refresh_window(list, 0, &remaining);
        void_regs_load(&saved);
    }
    --depth;
}

/* Native RemoveChild hides a row before deferring its unlink during event traversal. */
static int scale_pending_removal(uint32_t parent, uint32_t child)
{
    uint32_t begin = scale_read32(parent + 0x78), end = scale_read32(parent + 0x7C);
    if (!begin || end < begin || (end - begin) % 4 || end - begin > 16384 ||
        !void_vm_readable(begin, end - begin)) return 0;
    for (uint32_t at = begin; at < end; at += 4)
        if (MEM32(at) == child) return 1;
    return 0;
}

/* Scrollable text rows must grow with wrapped columns before the native list places the next row. */
static int scale_text_rows(uint32_t list)
{
    uint32_t holder = scale_read32(list + 0x15C), begin = scale_read32(holder + 0xA4), end = scale_read32(holder + 0xA8);
    if (!begin || end < begin || (end - begin) % 4 || end - begin > 16384 || !void_vm_readable(begin, end - begin)) return 0;
    int changed = 0;
    for (uint32_t at = begin; at < end; at += 4) {
        uint32_t row = MEM32(at);
        if (scale_pending_removal(holder, row)) continue;
        uint32_t placement = scale_placement(row);
        uint32_t a = scale_read32(row + 0xA4), b = scale_read32(row + 0xA8);
        if (!placement || !MEM8(placement + 0x70) || !a || b <= a || (b - a) % 4 || b - a > 128 ||
            !void_vm_readable(a, b - a)) continue;
        float height = 0;
        int text_only = 1;
        for (uint32_t child = a; child < b; child += 4) {
            uint32_t window = MEM32(child), p = scale_placement(window);
            if (scale_read32(scale_read32(window) + 4) != 0x00B95AC0u || !p || MEM32(p + 0x94) != 0) {
                text_only = 0; break;
            }
            if (!MEM8(p + 0x70)) continue;
            float y = MEMF(p + 0x8C), h = MEMF(p + 0xA8);
            if (!isfinite(y) || !isfinite(h) || y < 0 || h < 0 || y + h > 4096) { text_only = 0; break; }
            height = fmaxf(height, ceilf(y + h));
        }
        if (text_only && height > 0 && height != MEMF(placement + 0xA8) && void_vm_writable(placement + 0xA8, 4)) {
            MEMF(placement + 0xA8) = height;
            changed = 1;
        }
    }
    return changed;
}

static void scale_list_layout(void)
{
    static unsigned depth;
    uint32_t list = g_ecx;
    original_list_layout();
    if (!depth && scale_read32(list) == 0x00E94034u) {
        ++depth;
        void_regs saved;
        void_regs_save(&saved);
        if (!original_list_update) {
            uint32_t update = scale_read32(scale_read32(list + 0xF8) + 0x0C);
            if (update && (original_list_update = void_dispatch_find(update)))
                void_dispatch_add(update, scale_list_update);
        }
        uint32_t bar = scale_read32(list + 0x154), method = scale_read32(scale_read32(bar + 0xF8) + 0x18);
        if (method && void_dispatch_find(method) && !(void_call_guest_this(method, bar + 0xF8, 0, NULL) & 0xFFu) &&
            scale_text_rows(list)) {
            void_call_guest_this(0x008888E0u, list, 0, NULL);
            void_call_guest_this(0x00887BA0u, list, 0, NULL);
        }
        void_regs_load(&saved);
        --depth;
    }
}

static int scale_has_text(uint32_t begin, uint32_t end)
{
    return begin && end > begin && end - begin <= 0x100000u &&
           void_vm_readable(begin, end - begin);
}

static void scale_refresh_window(uint32_t window, unsigned depth, unsigned *remaining)
{
    if (depth == 64 || !*remaining || !void_vm_readable(window, 0xAC)) return;
    --*remaining;
    uint32_t table = scale_read32(window), refresh = scale_read32(table + 4);
    /* These are every CWindow-derived text refresh implementation in original RTTI. */
    if (refresh != 0x00A4E570u && refresh != 0x00B95AC0u && refresh != 0x00ABE980u) return;
    int has_text = 0;
    if (refresh == 0x00A4E570u) {
        uint32_t text = scale_read32(window + 0x70);
        has_text = text && void_vm_readable(text, 120) &&
                   scale_has_text(MEM32(text + 4), MEM32(text + 8));
    } else if (refresh == 0x00B95AC0u && void_vm_readable(window + 0x100, 0x28)) {
        uint32_t format = MEM32(window + 0x100);
        has_text = format && void_vm_readable(format, 250) &&
                   scale_has_text(MEM32(window + 0x10C), MEM32(window + 0x110));
    } else if (refresh == 0x00ABE980u) {
        uint32_t text = scale_read32(window + 0x104), methods = scale_read32(text);
        has_text = text && methods && void_vm_readable(methods, 0x3C);
    }
    if (has_text && void_dispatch_find(refresh))
        void_call_guest_this(refresh, window, 0, NULL);

    /* Native layout may resize a child while rebuilding text: reread the vector. */
    for (unsigned i = 0; *remaining; ++i) {
        uint32_t begin = scale_read32(window + 0xA4), end = scale_read32(window + 0xA8);
        if (!begin || end < begin || (end - begin) % 4 ||
            (end - begin) / 4 > 4096 || i >= (end - begin) / 4 ||
            !void_vm_readable(begin, end - begin)) break;
        uint32_t child = MEM32(begin + i * 4);
        if (child != window && !scale_pending_removal(window, child))
            scale_refresh_window(child, depth + 1, remaining);
    }
    if (table == 0x00E94034u && original_list_layout) {
        void_regs saved;
        void_regs_save(&saved);
        uint32_t bar = scale_read32(window + 0x154), method = scale_read32(scale_read32(bar + 0xF8) + 0x18);
        if (method && void_dispatch_find(method) && !(void_call_guest_this(method, bar + 0xF8, 0, NULL) & 0xFFu) &&
            scale_text_rows(window)) {
            void_call_guest_this(0x008888E0u, window, 0, NULL);
            void_call_guest_this(0x00887BA0u, window, 0, NULL);
        }
        void_regs_load(&saved);
    }
}

/* Resource counts are refreshed independently of CWindow::Layout. The cache
   keys are stamped by the edition's patched CText/UITextView CML builders;
   compare absolute physical/virtual ratios, never multiply existing sizes. */
static void scale_resource_text(uint32_t window, unsigned depth, unsigned *remaining, int inside)
{
    if (depth == 64 || !*remaining || !void_vm_readable(window, 0xAC)) return;
    --*remaining;
    /* inside 2/3: one walk after a screen change. Static-text labels stamp the
       physical backbuffer (ABE860 / B29090), so a town SetText can rebuild
       their glyphs on the town canvas without a ratio mismatch. */
    int force_static = inside >= 2;
    if (force_static) inside -= 2;
    uint32_t placement = scale_placement(window);
    if (placement && (scale_named(placement, "resource-bar") ||
                      scale_named(placement, "PortDailyIncome"))) inside = 1;
    if (inside) {
        uint32_t refresh = scale_read32(scale_read32(window) + 4), keys = 0;
        if (refresh == 0x00A4E570u) {
            uint32_t text = scale_read32(window + 0x70);
            if (text && void_vm_readable(text, 0x78) &&
                scale_has_text(MEM32(text + 4), MEM32(text + 8))) keys = text + 0x68;
        } else if (refresh == 0x00B95AC0u && void_vm_readable(window + 0x100, 0x28) &&
                   scale_has_text(MEM32(window + 0x10C), MEM32(window + 0x110))) {
            keys = window + 0x11C;
        } else if (refresh == 0x00ABE980u && void_vm_readable(window + 0x104, 0x1C)) {
            /* ABE860 compares +0x118/+0x11C with the physical backbuffer
               (B29090). A town SetText rebuilds the glyphs on the town canvas
               and stamps the same backbuffer, so the ratio check never sees it. */
            uint32_t payload = scale_read32(window + 0x104);
            if (force_static && payload && void_vm_readable(payload, 0x40))
                keys = window + 0x118;
        }
        int static_text = refresh == 0x00ABE980u && keys;
        if (keys && (static_text ||
                     MEMF(keys) != (float)(MEMF(0x00F74BF0u) / MEMF(0x00F74BE0u)) ||
                     MEMF(keys + 4) != (float)(MEMF(0x00F74BF4u) / MEMF(0x00F74BE4u)))) {
            scale_refresh_window(window, depth, remaining);
            return;
        }
    }
    for (unsigned i = 0; *remaining; ++i) {
        uint32_t begin = scale_read32(window + 0xA4), end = scale_read32(window + 0xA8);
        if (!begin || end < begin || (end - begin) % 4 || (end - begin) / 4 > 4096 ||
            i >= (end - begin) / 4 || !void_vm_readable(begin, end - begin)) break;
        uint32_t child = MEM32(begin + i * 4);
        if (child != window && !scale_pending_removal(window, child))
            scale_resource_text(child, depth + 1, remaining, inside + (force_static ? 2 : 0));
    }
}

static void scale_refresh_text(void)
{
    if (!void_dispatch_find(0x00D119FCu) || !void_dispatch_find(0x008384D0u)) return;
    uint32_t interface = void_call_guest(0x008385A0u, 0, NULL, 1);
    uint32_t seen[64];
    unsigned count = 0, remaining = 4096;
    while (interface && count < 64 && remaining) {
        for (unsigned i = 0; i < count; ++i) if (seen[i] == interface) return;
        seen[count++] = interface;
        uint32_t base = scale_virtual_base(interface, 4);
        if (base) {
            const uint32_t screen_args[] = {base, 0, 0x00F272C0u, 0x00F323A8u, 0};
            uint32_t screen = void_call_guest(0x00D119FCu, 5, screen_args, 0);
            uint32_t root = screen ? scale_read32(screen + 0xA0) : 0;
            uint32_t window_interface = scale_virtual_base(root, 8);
            if (window_interface) {
                const uint32_t window_args[] = {window_interface, 0, 0x00F2DAF4u, 0x00F2DA88u, 0};
                uint32_t window = void_call_guest(0x00D119FCu, 5, window_args, 0);
                if (window) scale_refresh_window(window, 0, &remaining);
            }
        }
        interface = void_call_guest_this(0x008384D0u, interface, 0, NULL);
    }
}

static int scale_relayout_layer(const scale_layer *layer)
{
    if (!layer || !scale_layer_live(layer)) return 0;
#ifdef HOMM5_LEGACY_UI
    if (!viewport_scratch) viewport_scratch = void_galloc(16);
    if (!viewport_scratch || !void_vm_writable(viewport_scratch, 16)) return 0;
    void_touch_console_close();
    void_touch_legacy_root_rect(layer->root, viewport_scratch);
    void_call_guest_this(0x00487990u, layer->root, 1, &viewport_scratch);
    void_call_guest_this(0x00488220u, layer->root - 0xF8, 0, NULL);
#else
    void_call_guest_this(0x00488330u, layer->root, 0, NULL);
#endif
    unsigned remaining = 4096;
    scale_refresh_window(layer->root - 0xF8, 0, &remaining);
    return 1;
}

/* Modal windows such as JoinFlee are attached to the map's root. The original
   input path already gives them exclusive hits, so the current canvas can be
   the modal's while the map and the modal each draw with their own canvas. */
static int scale_fit_modal(scale_layer *layer, int requested, float base_w, float base_h)
{
    if (!layer || layer->width <= 0 || requested <= 100) return 0;
    uint32_t widget = scale_modal_widget(layer->root);
    if (!widget) return 0;
    uint32_t placement = scale_placement(widget);
    /* Full-screen modal containers (MissionObjectives) get their fit from the
       fixed pages inside them; the regular screen pass measures those pages. */
    if (placement && MEM32(placement + 0x9C) == 3 && MEM32(placement + 0x94) == 3) return 0;
    uint32_t root = layer->root - 0xF8, owner = scale_read32(widget + 0x28);
    for (unsigned depth = 0; owner && owner != root && depth < 64; ++depth)
        owner = scale_read32(owner + 0x28);
    float frame[4], parent[4];
    if (!placement || !MEM8(placement + 0x70) || owner != root ||
        !scale_rect(root, frame) || !scale_rect(scale_read32(widget + 0x28), parent)) return 0;
    uint32_t layout = scale_read32(scale_read32(widget) + 0x24);
    if (!layout || !void_dispatch_find(layout)) return 0;
    float natural_w = MEMF(placement + 0xA4), natural_h = MEMF(placement + 0xA8);
    if (!isfinite(natural_w) || !isfinite(natural_h) || natural_w < 1 || natural_h < 1) return 0;
    float edge[4];
    scale_cutout_insets(layer->screen, base_w, base_h, edge);
    float available_w = base_w - edge[0] - edge[2], available_h = base_h - edge[1] - edge[3];
    int percent = requested;
    if (MEM32(placement + 0x9C) != 3) percent = (int)fminf((float)percent, floorf(available_w * 100 / natural_w));
    if (MEM32(placement + 0x94) != 3) percent = (int)fminf((float)percent, floorf(available_h * 100 / natural_h));
    if (percent < 100) percent = 100;
    float width = (float)((double)base_w * 100 / percent), height = (float)((double)base_h * 100 / percent);
    uint32_t draw_window = scale_hook_draw(widget);
    if (!draw_window) return 0;
    if (!viewport_scratch) viewport_scratch = void_galloc(16);
    if (!viewport_scratch || !void_vm_writable(viewport_scratch, 16)) return 0;

    if (MEMF(0x00F74BE0u) != width || MEMF(0x00F74BE4u) != height) {
        const void_touch_event abort = {.kind = TOUCH_ABORT, .scale = 1};
        void_touch_engine_event(&abort);
        if (!scale_layer_live(layer) || scale_modal_widget(layer->root) != widget) return 0;
        MEMF(0x00F74BE0u) = width;
        MEMF(0x00F74BE4u) = height;
    }
    if (layer->modal.widget == widget && layer->modal.window == draw_window && layer->modal.placement == placement &&
        layer->modal.width == width && layer->modal.height == height &&
        layer->modal.x == MEMF(widget + 0x64) && layer->modal.y == MEMF(widget + 0x68)) return 1;

    scale_cutout_insets(layer->screen, width, height, edge);
    float pos[2], size[2], shift[2];
    scale_place(placement, parent, frame, width, height, pos, size, shift);
    for (unsigned axis = 0; axis < 2; ++axis) {
        float limit = (axis ? height : width) - edge[axis] - edge[axis + 2];
        shift[axis] = edge[axis] + scale_clamp(pos[axis] + shift[axis] - edge[axis], size[axis], limit) - pos[axis];
    }
    const float moved[4] = {parent[0] + shift[0], parent[1] + shift[1], parent[2] + shift[0], parent[3] + shift[1]};
    memcpy(GPTR(viewport_scratch), moved, sizeof moved);
    void_call_guest_this(layout, widget, 1, &viewport_scratch);
    if (scale_layer_live(layer) && scale_modal_widget(layer->root) == widget) {
        unsigned remaining = 4096;
        scale_refresh_window(widget, 0, &remaining);
        layer->modal.widget = widget;
        layer->modal.window = draw_window;
        layer->modal.placement = scale_placement(widget);
        layer->modal.width = width;
        layer->modal.height = height;
        layer->modal.x = MEMF(widget + 0x64);
        layer->modal.y = MEMF(widget + 0x68);
        VLOG("[touch] ui-modal screen=%08X window=%08X scale=%d%% backdrop=%d%%",
             layer->screen, widget, percent, layer->percent);
    }
    return 1;
}

void void_touch_set_scale(float scale)
{
    if (!isfinite(scale)) return;
    scale = fminf(2.0f, fmaxf(0.5f, scale));
    pthread_mutex_lock(&scale_lock);
    scale_percent = (int)lroundf(scale * 100.0f);
    pthread_mutex_unlock(&scale_lock);
}

/* port_settings.c, when the options page or a profile changes port_cutout_margin. */
void void_touch_set_cutout_margin(int mode)
{
    if (mode < 0 || mode > 2) return;
    pthread_mutex_lock(&scale_lock);
    safe_mode_pending = mode;
    pthread_mutex_unlock(&scale_lock);
}

void void_touch_safe_area(int width, int height, int left, int top, int right, int bottom)
{
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384 ||
        left < 0 || top < 0 || right < 0 || bottom < 0 ||
        left >= width || right >= width - left || top >= height || bottom >= height - top) return;
    pthread_mutex_lock(&scale_lock);
    safe_pending.width = width; safe_pending.height = height;
    safe_pending.edge[0] = left; safe_pending.edge[1] = top;
    safe_pending.edge[2] = right; safe_pending.edge[3] = bottom;
    pthread_mutex_unlock(&scale_lock);
}

static int scale_pump(uint32_t screen)
{
    int explicit_screen = screen != 0;
    /* Readiness also prevents applying initial PE defaults before D3D resizes UI. */
    if (drawing_layer || void_module_exe_base() != 0x00400000u ||
        !void_vm_writable(0x00F74BE0u, 8) ||
        !void_vm_readable(0x00F74BE8u, 16) ||
        !void_vm_readable(0x00FE719Cu, 4) ||
#ifndef HOMM5_LEGACY_UI
        !void_dispatch_find(0x0066A4D0u) ||
#endif
        !void_dispatch_find(0x008385A0u)) return 0;
    if (MEMF(0x00F74BE8u) != 1024.0f || MEMF(0x00F74BECu) != 768.0f) return 0;
    static int layout_hooked;
    if (!original_list_layout) {
        original_list_layout = void_dispatch_find(0x008885D0u);
        if (original_list_layout) void_dispatch_add(0x008885D0u, scale_list_layout);
    }
    if (!layout_hooked && void_dispatch_find(0x00A50560u) == (void_fn)sub_00A50560) {
        void_dispatch_add(0x00A50560u, scale_layout_override);
        layout_hooked = 1;
    }
    float physical_w = MEMF(0x00F74BF0u), physical_h = MEMF(0x00F74BF4u);
    float current_w = MEMF(0x00F74BE0u), current_h = MEMF(0x00F74BE4u);
    if (!isfinite(physical_w) || !isfinite(physical_h) ||
        !isfinite(current_w) || !isfinite(current_h) ||
        physical_w < 1 || physical_h < 1 || physical_w > 16384 || physical_h > 16384 ||
        current_w <= 0 || current_h <= 0 || current_w > 16384 || current_h > 16384) return 0;
    int buffer_w, buffer_h;
    void_input_screen_size(&buffer_w, &buffer_h);
    if (buffer_w <= 0 || buffer_h <= 0 ||
        physical_w != (float)buffer_w || physical_h != (float)buffer_h) return 0;
    static int layer_buffer_w, layer_buffer_h;
    if (layer_buffer_w != buffer_w || layer_buffer_h != buffer_h) {
        memset(layers, 0, sizeof layers);
        layer_buffer_w = buffer_w;
        layer_buffer_h = buffer_h;
    }

    pthread_mutex_lock(&scale_lock);
    int requested = scale_percent;
    int safe_changed = memcmp(&safe_current, &safe_pending, sizeof safe_current) != 0;
    safe_current = safe_pending;
    int mode = safe_mode_pending;
    pthread_mutex_unlock(&scale_lock);
    /* Match B295D0's original aspect threshold and integer rounding first. */
    double aspect = (double)buffer_w / (double)buffer_h;
    int display_w, display_h;
    if (void_android_display_size && void_android_display_size(&display_w, &display_h) &&
        display_w > 0 && display_h > 0 && display_w <= 16384 && display_h <= 16384 &&
        fabs((double)buffer_w * display_h - (double)buffer_h * display_w) <= (double)display_w + display_h)
        /* Render-scale rounding must not change the UI's reference canvas.
           A deliberately letterboxed game mode keeps its own original aspect. */
        aspect = (double)display_w / (double)display_h;
    float base_w = 1024.0f, base_h = 768.0f;
    if (aspect > (double)1.3333334f) base_w = (float)floor(768.0 * aspect + (double)0.99f);
    else base_h = (float)floor(1024.0 / aspect + (double)0.99f);

    /* Above 100% the scale is the screen's: a new screen, or a new request, starts
       from the request and anchoring lowers it while an element does not fit. */
    if (!screen) screen = scale_current_screen();
    if (mode != safe_mode) {
        VLOG("[touch] cutout margin %d -> %d", safe_mode, mode);
        safe_mode = mode;
        uint32_t screens = MEM32(0x00FE719Cu);
        if (safe_applied && screens && void_vm_readable(screens, 12)) {
            /* Every inset root returns to its native parent (the original relayout, as for a
               new scale); the current screen takes the new margin below, the others when
               they are shown again. */
            const void_touch_event abort = {.kind = TOUCH_ABORT, .scale = 1};
            void_touch_engine_event(&abort);
            viewport.root = safe_root = 0;
            memset(safe_active, 0, sizeof safe_active);
            memset(layers, 0, sizeof layers);
#ifdef HOMM5_LEGACY_UI
            void_touch_legacy_relayout();
#else
            const uint32_t unused = 0;
            void_call_guest(0x0066A4D0u, 1, &unused, 1);
#endif
            safe_applied = 0;
        }
    }
    int safe_screen = scale_safe_screen(screen);
    if (safe_changed && safe_screen) {
        const void_touch_event abort = {.kind = TOUCH_ABORT, .scale = 1};
        void_touch_engine_event(&abort);
    }
    /* Keep the ordinary UI100 layout fast after leaving the cutout-aware screen. */
    if (!safe_screen) safe_root = 0;
    if (!explicit_screen && scale_read32(screen) != 0x00E34674u) loading_layout.root = 0;
    /* Cinematic viewports and loading artwork keep the native frame instead of cropping at the saved UI scale. */
    if (scale_read32(screen) == 0x00E3261Cu || scale_read32(screen) == 0x00E3DD4Cu ||
        scale_read32(screen) == 0x00E3D1ECu || scale_read32(screen) == 0x00E34674u) requested = 100;
    scale_layer *layer = scale_layer_current(screen);
    if (scale_fit_modal(layer, requested, base_w, base_h)) return 1;
    if (layer) layer->modal.window = 0;
    if (scale_read32(screen) != 0x00E1DA84u && scale_read32(screen) != 0x00E230E4u)
        void_touch_combat_frame(0, 0, 0, 0, 0, 0);
    if (requested <= 100 || fit.screen != screen || fit.requested != requested) {
        fit.screen = screen;
        fit.requested = requested;
        fit.percent = layer && layer->requested == requested ? layer->percent : requested;
    }
    for (int round = 0; round < 2; ++round) {
        int percent = fit.percent;
        double factor = 100.0 / (double)percent;
        float wanted_w = (float)((double)base_w * factor);
        float wanted_h = (float)((double)base_h * factor);
        if (wanted_w < 1 || wanted_h < 1 || wanted_w > 16384 || wanted_h > 16384) return 0;
        /* The original resize path may reset virtual coordinates: compare every pump,
           but relayout only when their actual values differ from the requested pair. */
        if (current_w != wanted_w || current_h != wanted_h ||
            (layer && layer->width > 0 && (layer->width != wanted_w || layer->height != wanted_h))) {
            uint32_t screens = MEM32(0x00FE719Cu);
            if (!screens || !void_vm_readable(screens, 12) ||
                (!explicit_screen && !void_call_guest(0x008385A0u, 0, NULL, 1))) return 0;
            const void_touch_event abort = {.kind = TOUCH_ABORT, .scale = 1};
            void_touch_engine_event(&abort);
            viewport.root = 0;
            MEMF(0x00F74BE0u) = current_w = wanted_w;
            MEMF(0x00F74BE4u) = current_h = wanted_h;
            /* A covered screen already laid out at its own scale keeps that layout. */
            if (!layer || layer->width != wanted_w || layer->height != wanted_h) {
                if (!scale_relayout_layer(layer)) {
                    /* Loading artwork is laid out by void_touch_loading_frame. The global
                       relayout walks every interface and rebuilds the adventure UI on the
                       100% canvas: one ~20 s frame, and dialogs keep that position. */
                    if (scale_read32(screen) != 0x00E34674u) {
#ifdef HOMM5_LEGACY_UI
                        void_touch_legacy_relayout();
#else
                        const uint32_t unused = 0;
                        void_call_guest(0x0066A4D0u, 1, &unused, 1);
#endif
                        safe_applied = 0;
                        /* Fixed-width buttons cache physical glyph geometry across virtual-only resizes. */
                        scale_refresh_text();
                    }
                }
            }
            VLOG("[touch] ui-scale=%d%% (requested %d%%) virtual=%.2fx%.2f backbuffer=%dx%d",
                 percent, requested, wanted_w, wanted_h, buffer_w, buffer_h);
        }
        if (layer) {
            layer->width = wanted_w;
            layer->height = wanted_h;
            layer->requested = requested;
            layer->percent = percent;
        }
        /* Stock/income labels refreshed while a town or dialog covered this screen keep
           that canvas's glyphs, and a retained layout never relays them out: check them
           on this screen's own canvas every 8th pump (cheap key comparison). */
        if (scale_read32(screen) != 0x00E34674u && (++resource_check_pump & 7) == 0) {
            uint32_t root = layer && layer->root ? layer->root : (screen ? scale_read32(screen + 0xA0) : 0);
            if (root >= 0xF8 && void_vm_readable(root - 0xF8, 0xAC)) {
                static uint32_t seen_type, epoch, applied;
                uint32_t type = scale_read32(screen);
                if (type != seen_type) { seen_type = type; ++epoch; }
                int force_static = epoch != applied;
                void_regs saved;
                void_regs_save(&saved);
                unsigned remaining = 4096;
                scale_resource_text(root - 0xF8, 0, &remaining, force_static ? 2 : 0);
                if (force_static) applied = epoch;
                void_regs_load(&saved);
            }
        }
        /* Arm the battle lens before labels or deployment widgets are visible, at every UI scale. */
        if (scale_read32(screen) == 0x00E1DA84u)
            void_touch_combat_frame(screen, wanted_w, wanted_h, wanted_h, 0, 0);
        if (requested <= 100) {
            if (safe_screen &&
                (safe_root || safe_current.edge[0] || safe_current.edge[1] || safe_current.edge[2] || safe_current.edge[3])) {
                uint32_t root = scale_viewport_ready(wanted_w, wanted_h) ? viewport.root : 0;
                /* Removing/letterboxing the cutout restores the native parent too,
                   but must not run small-canvas anchoring on ordinary UI100. */
                if (root && safe_root) (void)scale_fits(root - 0xF8, 1, wanted_w, wanted_h, base_w, base_h, requested);
            }
#ifdef HOMM5_LEGACY_UI
            /* A newly installed legacy adventure root can still have its 1024-wide constructor
               rectangle although B295D0 already set the widescreen canvas. No scale change then
               triggers the resize path above. Lay out that root once, not after the first zoom. */
            if (scale_read32(screen) == 0x00E230E4u)
                (void)scale_viewport_ready(wanted_w, wanted_h);
#endif
            return 1;
        }
        int fits;
        if (percent > 100) {
            uint32_t root = scale_viewport_ready(wanted_w, wanted_h) ? viewport.root : 0;
            if (!root) {
                /* A screen whose root is not the parent-rectangle ABI (the message boxes')
                   keeps its original frame; its elements are still brought onto the view. */
                if (!viewport_scratch) viewport_scratch = void_galloc(16);
                root = screen ? scale_read32(screen + 0xA0) : 0;
                if (root < 0xF8 || !scale_is_root(root - 0xF8)) return 0;
            }
            fits = scale_fits(root - 0xF8, 1, wanted_w, wanted_h, base_w, base_h, requested);
        } else {
            /* Shown at 100% because an element needs it: the original layout, measured
               to see whether it still does. */
            /* The description screens always fall back here (their pages are 768 tall). The
               root takes the cutout inset of this canvas, as at a requested 100%; otherwise
               the layout hook kept the larger scale's inset and moved only the overhanging
               windows. */
            int safe = safe_screen &&
                       (safe_root || safe_current.edge[0] || safe_current.edge[1] ||
                        safe_current.edge[2] || safe_current.edge[3]);
            uint32_t root = safe && scale_viewport_ready(wanted_w, wanted_h) ? viewport.root :
                            screen ? scale_screen_root(screen) : 0;
            if (!root) return 0;
            fits = scale_fits(root - 0xF8, safe && safe_root, wanted_w, wanted_h, base_w, base_h, requested);
        }
        if (!fits || fits == fit.percent) return 1;
        VLOG("[touch] ui-fit screen=%08X %d%% -> %d%%", screen, fit.percent, fits);
        fit.percent = fits;
    }
    return 1;
}

void void_touch_scale_pump(void)
{
    (void)scale_pump(0);
}

static int loading_same(uint32_t screen, uint32_t root, uint32_t hwnd, float width, float height)
{
    int buffer_w, buffer_h;
    void_input_screen_size(&buffer_w, &buffer_h);
    return scale_read32(screen) == 0x00E34674u && scale_root(screen, 0) == root &&
           MEMF(0x00F74BE0u) == width && MEMF(0x00F74BE4u) == height &&
           MEMF(0x00F74BF0u) == (float)buffer_w && MEMF(0x00F74BF4u) == (float)buffer_h &&
           void_window_main() == hwnd && void_window_thread(hwnd) == void_thread_id();
}

/* Progress draws present before the usual frame pump; normalize their own root before creating the draw context. */
void void_touch_loading_frame(uint32_t screen)
{
    static int active;
    uint32_t hwnd = void_window_main(), root;
    if (!hwnd || void_window_thread(hwnd) != void_thread_id() || active ||
        scale_read32(screen) != 0x00E34674u || !(root = scale_root(screen, 0))) return;
    void_audio_loading_frame();
    void_regs saved;
    void_regs_save(&saved);
    active = 1;
    g_fp_top = 0;
    if (!scale_pump(screen)) goto done;
    float width = MEMF(0x00F74BE0u), height = MEMF(0x00F74BE4u);
    if (!loading_same(screen, root, hwnd, width, height) ||
        (loading_layout.screen == screen && loading_layout.root == root &&
         loading_layout.width == width && loading_layout.height == height)) goto done;
    if (!void_dispatch_find(0x00487990u) || !void_dispatch_find(0x00A504B0u) ||
        !void_dispatch_find(0x00488220u)) goto done;
    if (!viewport_scratch) viewport_scratch = void_galloc(16);
    if (!viewport_scratch || !void_vm_writable(viewport_scratch, 16)) goto done;
    /* Cover the last pixel after the background converts to integer bounds. */
    const float rect[4] = {0, 0, width + 1.0f, height};
    memcpy(GPTR(viewport_scratch), rect, sizeof rect);
    void_call_guest_this(0x00487990u, root, 1, &viewport_scratch);
    if (!loading_same(screen, root, hwnd, width, height)) goto done;
#ifndef HOMM5_LEGACY_UI
    void_call_guest_this(0x00A504B0u, root + 0x14, 0, NULL);
    if (!loading_same(screen, root, hwnd, width, height)) goto done;
#endif
    void_call_guest_this(0x00488220u, root - 0xF8, 0, NULL);
    if (!loading_same(screen, root, hwnd, width, height)) goto done;
    unsigned remaining = 4096;
    scale_refresh_window(root - 0xF8, 0, &remaining);
    if (!loading_same(screen, root, hwnd, width, height)) goto done;
    loading_layout.screen = screen; loading_layout.root = root;
    loading_layout.width = width; loading_layout.height = height;
    VLOG("[touch] loading-layout screen=%08X root=%08X virtual=%.2fx%.2f", screen, root, width, height);
done:
    active = 0;
    void_regs_load(&saved);
}
