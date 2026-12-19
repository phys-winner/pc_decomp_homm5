/* Native UI virtual coordinates; the renderer and camera keep their resolution. */
#include "host.h"
#include "audio_native.h"
#include "input.h"
#include "touch.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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
/* Save/load body column moved below its title by scale_load_title: the anchor
   pass must accept that Y as placed, or it lays the column back every pump and
   the Load button jumps away from the finger between delivery and commit. */
static struct { uint32_t window, placement, root; float extra; } load_column[64];
static unsigned load_column_count;
static float scale_load_column_extra(uint32_t child, uint32_t placement, uint32_t root)
{
    for (unsigned i = 0; i < load_column_count; ++i)
        if (load_column[i].window == child && load_column[i].placement == placement &&
            load_column[i].root == root) return load_column[i].extra;
    return 0;
}
static struct {
    uint32_t screen, root, type;
    float width, height, actual_x, actual_y;
    float rect[4];
} viewport;
/* The scale the current screen is shown at: the requested one, or less when an
   element of it would not fit on the screen otherwise. */
static struct { uint32_t screen; int requested, percent; } fit;
/* The lowest fit each screen type reached at a requested scale and canvas: a later visit starts
   there instead of growing again and jumping when the same dialog reappears (main-menu options). */
static struct { uint32_t type; int requested, percent; float base_w, base_h; } fit_memory[16];
static struct { uint32_t screen, root; float width, height; } loading_layout;

/* fit_memory persists in <userdata>/ui_fit.bin: a screen created between the frame pump and
   its first draw is drawn once at the requested scale before the pump fits it, so the first
   visit of a session flashed the unfitted layout (scenario list, Load dialog). The stored
   value is only the starting guess; the next pump still measures and may raise it. */
#define FIT_MEMORY_MAGIC 0x31544655u /* "UFT1" */
static void fit_memory_io(int save)
{
    static int loaded;
    char path[512], temp[520];
    if (!save && loaded) return;
    loaded = 1;
    snprintf(path, sizeof path, "%s/ui_fit.bin", void_data_dir());
    __typeof__(fit_memory) data;
    uint32_t header[2] = {FIT_MEMORY_MAGIC, (uint32_t)sizeof data};
    if (save) {
        snprintf(temp, sizeof temp, "%s.tmp", path);
        FILE *file = fopen(temp, "wb");
        if (!file) return;
        int ok = fwrite(header, sizeof header, 1, file) == 1 && fwrite(fit_memory, sizeof fit_memory, 1, file) == 1;
        ok = fclose(file) == 0 && ok;
        if (!ok || rename(temp, path) != 0) unlink(temp);
        return;
    }
    FILE *file = fopen(path, "rb");
    if (!file) return;
    uint32_t read[2];
    int ok = fread(read, sizeof read, 1, file) == 1 && read[0] == header[0] && read[1] == header[1] &&
             fread(data, sizeof data, 1, file) == 1;
    fclose(file);
    if (!ok) return;
    for (unsigned i = 0; i < sizeof data / sizeof *data; ++i) {
        if (!data[i].type) continue;
        if (data[i].requested <= 100 || data[i].requested > 400 || data[i].percent < 100 ||
            data[i].percent >= data[i].requested || !isfinite(data[i].base_w) || !isfinite(data[i].base_h) ||
            data[i].base_w < 1 || data[i].base_h < 1) return;
    }
    memcpy(fit_memory, data, sizeof data);
    VLOG("[touch] ui-fit memory loaded from %s", path);
}
/* A screen can keep drawing underneath the current screen. Its layout and
   conversion to pixels must use the same canvas until it becomes current again. */
typedef struct {
    uint32_t screen, root, window, type, resource;
    float width, height;
    int requested, percent;
    struct { uint32_t widget, window, placement; float width, height, x, y; } modal;
    unsigned drawn, draw_order; /* composition frame and back-to-front order */
    unsigned prepared_epoch, text_epoch, modal_text_epoch;
    uint32_t fitted_modal;       /* modal identity included in the settled layout */
    int ready, fitted_requested;
    int cap;                    /* recomputed from directed, live composition */
} scale_layer;
static scale_layer layers[64];
/* Counts frame pumps: a layer drawn in the same frame as the current screen's lies under it. */
static unsigned layer_frame, layer_draw_order;
static unsigned canvas_epoch = 1;
/* Observed identity is committed even if fitting fails or takes the modal path. */
static struct { uint32_t screen, root, modal; int requested, cinematic_logged; } canvas_seen;
static unsigned preparing_layer;

static void scale_observe_canvas(uint32_t screen, uint32_t root, uint32_t modal, int requested)
{
    if (canvas_seen.screen == screen && canvas_seen.root == root &&
        canvas_seen.modal == modal && canvas_seen.requested == requested) return;
    static unsigned logs;
    if (logs < 128) {
        ++logs;
        VLOG("[frame-layer] screen=%08X root=%08X modal=%08X request=%d", screen, root, modal, requested);
    }
    if (canvas_seen.screen != screen || canvas_seen.root != root) canvas_seen.cinematic_logged = 0;
    canvas_seen.screen = screen; canvas_seen.root = root;
    canvas_seen.modal = modal; canvas_seen.requested = requested;
    ++canvas_epoch;
}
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
static void scale_scenario_title(uint32_t root);
static void scale_load_title(uint32_t root, float width, float height);
static int scale_relayout_layer(const scale_layer *layer);
static int scale_prepare_layer(const scale_layer *layer);
static void scale_cinematic_text(uint32_t window, unsigned depth, unsigned *remaining);

static int scale_draw_live(const scale_layer *layer, uint32_t window)
{
    return scale_layer_live(layer) && (window == layer->root - 0xF8 ||
           (window == layer->modal.widget && scale_modal_widget(layer->root) == window));
}

/* Native tooltip placement (885CB0 / 9BABD0 / BE5160) tries above, left,
   then right: changing the provider's short/expanded window can change sides.
   Touch uses the same side of the source's native anchor for either window.
   CWindowScreen's tracker is root+8 in all editions; +30 is the cached
   source anchor (centre, half size, exclusion), not the finger position. */
static void scale_touch_tooltip(uint32_t root, float width, float height)
{
    if (!void_touch_active_mode() || !root || !void_vm_readable(root + 8, 0x44) ||
        !isfinite(width) || !isfinite(height) || width <= 0 || height <= 0) return;
    uint32_t shown = scale_read32(root + 8), source = scale_read32(root + 12);
    if (!shown || !source) return;
    int32_t anchor[4]; memcpy(anchor, GPTR(root + 0x38), sizeof anchor);
    if (anchor[0] == INT32_MIN || anchor[1] == INT32_MIN || anchor[2] < 0 || anchor[3] < 0 ||
        fabsf((float)anchor[0]) > width * 4 || fabsf((float)anchor[1]) > height * 4) return;
    uint32_t table = scale_read32(shown), get = scale_read32(table + 0x4C), set = scale_read32(table + 0x54);
    if (!get || !set || !void_dispatch_find(get) || !void_dispatch_find(set)) return;
    if (!viewport_scratch) viewport_scratch = void_galloc(16);
    if (!viewport_scratch || !void_vm_writable(viewport_scratch, 16)) return;
    uint32_t result = void_call_guest_this(get, shown, 1, &viewport_scratch);
    if (!void_vm_readable(result, 16) || scale_read32(root + 8) != shown || scale_read32(root + 12) != source) return;
    int32_t rect[4]; memcpy(rect, GPTR(result), sizeof rect);
    double w = (double)rect[2] - rect[0], h = (double)rect[3] - rect[1];
    if (w <= 0 || h <= 0 || w > width || h > height) return;
    float left = safe_root == root ? safe_active[0] : 0, top = safe_root == root ? safe_active[1] : 0;
    float right = width - (safe_root == root ? safe_active[2] : 0);
    float bottom = height - (safe_root == root ? safe_active[3] : 0);
    /* Pick the side from the source, independently of the tooltip's size.
       Retain the native side alignment: source edge, vertically centred. */
    double x = anchor[0] <= (left + right) * .5f ? (double)anchor[0] + anchor[2]
                                                : (double)anchor[0] - anchor[2] - w;
    double y = (double)anchor[1] - h * .5;
    x = fmax(left, fmin(x, right - w)); y = fmax(top, fmin(y, bottom - h));
    int32_t moved[4] = {(int32_t)x, (int32_t)y, (int32_t)(x + w), (int32_t)(y + h)};
    if (memcmp(rect, moved, sizeof rect)) {
        memcpy(GPTR(viewport_scratch), moved, sizeof moved);
        const uint32_t args[] = {viewport_scratch, 3}; /* native SetRect, including children */
        void_call_guest_this(set, shown, 2, args);
    }
    /* The tracker compares this rectangle next update; avoid a native
       reposition/re-layout every frame after we have moved the window. */
    if (scale_read32(root + 8) == shown && scale_read32(root + 12) == source &&
        void_vm_writable(root + 0x28, 16))
        for (unsigned i = 0; i < 4; ++i) MEMF(root + 0x28 + i * 4) = (float)moved[i];
}

static void scale_draw_in_canvas(void_fn draw, float width, float height, uint32_t window,
                                 scale_layer *owner, unsigned *text_epoch)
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
    ++preparing_layer;
    if (scale_percent > 100 && owner && owner->prepared_epoch != canvas_epoch) {
        if (window == owner->root - 0xF8 && !owner->modal.window && !scale_prepare_layer(owner)) owner->ready = 0;
        if (scale_layer_live(owner)) owner->prepared_epoch = canvas_epoch;
    }
    /* CML may have been built before the final backbuffer/canvas was installed,
       even at UI100. Repair caches once on that transition without relayout.
       Above UI100 retain the resource-only steady check for covered SetText. */
    if (window && (!owner || scale_draw_live(owner, window)) &&
        (scale_percent > 100 || (text_epoch && *text_epoch != canvas_epoch))) {
        unsigned remaining = 4096;
        int full = text_epoch && *text_epoch != canvas_epoch;
        scale_resource_text(window, 0, &remaining, full ? 6 : 0);
        if (text_epoch) *text_epoch = canvas_epoch;
    }
    if (owner && owner->type == 0x00E3E5C4u && scale_draw_live(owner, window))
        scale_scenario_title(window);
    if (owner && (owner->type == 0x00E3261Cu || owner->type == 0x00E3DD4Cu ||
                  owner->type == 0x00E3D1ECu) && scale_draw_live(owner, window)) {
        unsigned remaining = 4096;
        scale_cinematic_text(window, 0, &remaining);
    }
    if (owner && window == owner->root - 0xF8 && scale_draw_live(owner, window))
        scale_touch_tooltip(owner->root, width, height);
    --preparing_layer;
    void_regs_load(&saved);
    /* Guest layout/refresh callbacks may remove the root. Never draw that object. */
    if (!owner || scale_draw_live(owner, window)) draw();
    else g_esp += 8; /* IWindow::Draw(context): RET 4, including a removed root. */
    --drawing_layer;
    MEMF(0x00F74BE0u) = saved_w;
    MEMF(0x00F74BE4u) = saved_h;
}

/* Run the save/load header pass on the retained layer's own canvas before
   every draw. Native relayout may have restored its descriptors this frame.
   Initial draw preparation repeats the pass after its own relayout below. */
static void scale_load_layer_title(uint32_t root, float width, float height)
{
    if (scale_percent <= 100) return;
    float saved_w = MEMF(0x00F74BE0u), saved_h = MEMF(0x00F74BE4u);
    void_regs saved;
    void_regs_save(&saved);
    MEMF(0x00F74BE0u) = width; MEMF(0x00F74BE4u) = height;
    ++preparing_layer;
    scale_load_title(root, width, height);
    --preparing_layer;
    MEMF(0x00F74BE0u) = saved_w; MEMF(0x00F74BE4u) = saved_h;
    void_regs_load(&saved);
}

static void scale_layer_draw(void)
{
    uint32_t method = scale_read32(scale_read32(g_ecx) + 0x38);
    unsigned hook = 0;
    while (hook < sizeof layer_draw_hooks / sizeof *layer_draw_hooks &&
           layer_draw_hooks[hook].method != method) ++hook;
    if (hook == sizeof layer_draw_hooks / sizeof *layer_draw_hooks || !layer_draw_hooks[hook].original) return;
    void_fn draw = layer_draw_hooks[hook].original;
    /* Layout/refresh callbacks must not recursively prepare the same draw. */
    if (preparing_layer) { draw(); return; }
    for (unsigned i = 0; i < sizeof layers / sizeof *layers; ++i) {
        scale_layer *layer = &layers[i];
        if (layer->window == g_ecx && layer->width > 0 && scale_layer_live(layer)) {
            layer->drawn = layer_frame;
            layer->draw_order = ++layer_draw_order;
            /* Discover an overlay's actual backdrop before its first presented
               draw, not only after presenting one frame at the larger scale. */
            if (scale_percent > 100 && layer->screen == fit.screen) {
                int cap = layer->requested;
                for (unsigned j = 0; j < sizeof layers / sizeof *layers; ++j) {
                    const scale_layer *under = &layers[j];
                    if (under != layer && under->drawn == layer_frame &&
                        under->draw_order < layer->draw_order && under->width > 0 &&
                        under->requested == layer->requested && under->percent >= 100 &&
                        under->percent < cap && scale_layer_live(under)) cap = under->percent;
                }
                if (cap < layer->percent) layer->ready = 0;
                layer->cap = cap;
            }
            scale_load_layer_title(layer->root - 0xF8, layer->width, layer->height);
            scale_draw_in_canvas(draw, layer->width, layer->height, layer->root - 0xF8,
                                 layer, &layer->text_epoch);
            return;
        }
        if (layer->modal.window == g_ecx && scale_layer_live(layer) &&
            scale_modal_widget(layer->root) == layer->modal.widget) {
            scale_load_layer_title(layer->modal.widget, layer->modal.width, layer->modal.height);
            scale_draw_in_canvas(draw, layer->modal.width, layer->modal.height, layer->modal.widget,
                                 layer, &layer->modal_text_epoch);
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

static unsigned resource_layout_epoch;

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

/* A full 1024x768 page counts as covering on a wider or taller canvas too (scales 100..120%):
   otherwise a dialog's transparent backdrop page is measured as an element there, needs 768 px
   and drops the fit to 100% right after a fit to ~114%. */
static int scale_covers(const float rect[4], const float frame[4])
{
    return rect[2] - rect[0] >= fminf(frame[2] - frame[0], 1024.0f) - 1 &&
           rect[3] - rect[1] >= fminf(frame[3] - frame[1], 768.0f) - 1;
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
    /* The game's own relayout of the save/load body column (selection, list
       refresh) keeps it below its title too, so its hit rectangle never returns
       to the unshifted row between this call and the next draw. */
    if (load_column_count) shift[1] += scale_load_column_extra(window, placement, scale_read32(window + 0x28));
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
    ++resource_layout_epoch;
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
    int hidden_dialogs;            /* also measure hidden centred dialogs of the screen */
    unsigned remaining, moved;
    unsigned stacks, map_army, menu_list;
    float hidden_w, hidden_h;      /* what those hidden dialogs need */
    float stack_top, stack_bottom, hud_top, map_top, map_bottom;
    /* Edge-anchored panels (left / right, top / bottom vertical anchor) that must fit side by side. */
    unsigned edges;
    struct { int side, vmode; float width, low, high; } edge[16];
} scale_pass;

/* Scale-independent extents of the native layout (anchored coordinates):
   - a centred child of the root keeps its offset from the centre only on a canvas of
     2 * (|offset| + size / 2) (a dialog title above its panel; clamping it overlaps the panel);
   - a left- and a right-anchored panel with the same vertical anchor and overlapping rows
     must fit next to each other (the single-player setup panel and the menu scroll). */
static void scale_measure_layout(scale_pass *pass, uint32_t placement, unsigned depth, const float size[2])
{
    if (depth > 1) return;
    float px = MEMF(placement + 0x88), py = MEMF(placement + 0x8C);
    uint32_t hmode = MEM32(placement + 0x9C), vmode = MEM32(placement + 0x94);
    if (!isfinite(px) || !isfinite(py) || fabsf(px) > 2048 || fabsf(py) > 2048) return;
    if (depth == 0) {
        float span_w = 2.0f * (fabsf(px) + size[0] * 0.5f), span_h = 2.0f * (fabsf(py) + size[1] * 0.5f);
        if (hmode == 1 && span_w <= 1229.0f) pass->need_w = fmaxf(pass->need_w, span_w);
        /* 12 px each side: a centred header's title glyphs reach above its box (HoF Load dialog). */
        if (vmode == 1 && span_h <= 768.0f) pass->need_h = fmaxf(pass->need_h, fminf(768.0f, span_h + 24.0f));
    }
    if ((hmode != 0 && hmode != 2) || (vmode != 0 && vmode != 2) || size[0] < 64 || size[1] < 32) return;
    float width = (hmode == 0 ? px : -px) + size[0];
    /* Distance from the anchoring edge: a bottom-anchored element sits at H - h + py. */
    float low = vmode == 0 ? py : -py, high = low + size[1];
    if (width <= 0) return;
    for (unsigned i = 0; i < pass->edges; ++i) {
        if (pass->edge[i].side == (int)hmode || pass->edge[i].vmode != (int)vmode ||
            pass->edge[i].high <= low || high <= pass->edge[i].low) continue;
        float together = pass->edge[i].width + width;
        if (together <= 1229.0f) pass->need_w = fmaxf(pass->need_w, together);
    }
    if (pass->edges < 16) {
        pass->edge[pass->edges].side = (int)hmode; pass->edge[pass->edges].vmode = (int)vmode;
        pass->edge[pass->edges].width = width; pass->edge[pass->edges].low = low;
        pass->edge[pass->edges].high = high; ++pass->edges;
    }
}

/* Anchors (or measures) the shown elements under a screen root or its containers. */
/* Diagnostics: with the flag file `ui_dump` in the user-data folder, each new canvas or
   root logs its shown elements once (name, placement and actual position). */
static int scale_dump_enabled(void)
{
    static int state = -1;
    if (state < 0) {
        char path[512];
        snprintf(path, sizeof path, "%s/ui_dump", void_data_dir());
        state = access(path, F_OK) == 0;
    }
    return state;
}

static void scale_dump_element(uint32_t child, uint32_t placement, unsigned depth, const scale_pass *pass)
{
    /* Log an element only when its canvas, position or size changed since its last line. */
    static struct { uint32_t child; float view_w, view_h, x, y, w, h; } seen[1024];
    if (!scale_dump_enabled() || !MEM8(placement + 0x70)) return;
    float x = MEMF(child + 0x64), y = MEMF(child + 0x68), w = MEMF(placement + 0xA4), h = MEMF(placement + 0xA8);
    unsigned slot = (child >> 2) * 2654435761u >> 22;
    if (seen[slot].child == child && seen[slot].view_w == pass->view_w && seen[slot].view_h == pass->view_h &&
        seen[slot].x == x && seen[slot].y == y && seen[slot].w == w && seen[slot].h == h) return;
    seen[slot].child = child; seen[slot].view_w = pass->view_w; seen[slot].view_h = pass->view_h;
    seen[slot].x = x; seen[slot].y = y; seen[slot].w = w; seen[slot].h = h;
    uint32_t name = scale_read32(placement + 0x58), end = scale_read32(placement + 0x5C);
    int length = name && end > name && end - name < 64 && void_vm_readable(name, end - name) ? (int)(end - name) : 0;
    VLOG("[ui-dump] view=%.0fx%.0f d=%u %.*s win=%08X vt=%08X pos=%.0f,%.0f size=%.0fx%.0f mode=%u,%u at=%.0f,%.0f",
         pass->view_w, pass->view_h, depth, length, length ? (const char *)GPTR(name) : "", child, scale_read32(child),
         MEMF(placement + 0x88), MEMF(placement + 0x8C), w, h,
         MEM32(placement + 0x9C), MEM32(placement + 0x94), x, y);
}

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
        if (placement && void_vm_readable(child, 0x70)) scale_dump_element(child, placement, depth, pass);
        /* A centred dialog created hidden with its screen (the main menu's GameOptions) is measured
           too: fitting it only when it appears lowers the whole canvas and moves the backdrop. Full
           1024x768 pages are left out; they fall back to 100% only while shown. */
        if (placement && pass->hidden_dialogs && depth <= 1 && !MEM8(placement + 0x70) &&
            MEM32(placement + 0x94) == 1 && MEM32(placement + 0x9C) == 1) {
            float w = MEMF(placement + 0xA4), h = MEMF(placement + 0xA8);
            if (isfinite(w) && isfinite(h) && w >= 256 && h >= 256 && w < 1000 && h < 760) {
                pass->hidden_w = fmaxf(pass->hidden_w, w);
                pass->hidden_h = fmaxf(pass->hidden_h, h);
            }
            continue;
        }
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
        if (depth <= 1 && scale_named(placement, "MenuPanel")) pass->menu_list = 1;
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
            scale_measure_layout(pass, placement, depth, size);
        }
        float column_extra = load_column_count ? scale_load_column_extra(child, placement, parent) : 0;
        if (column_extra > 0) {
            /* The save/load body column sits below its title: anchor it to that
               same Y, so this pass and scale_load_title never disagree. */
            shift[1] += column_extra;
            if (scale_near(x, position[0] + shift[0]) && scale_near(y, position[1] + shift[1])) continue;
            static unsigned column_logs;
            if (column_logs < 24) {
                ++column_logs;
                VLOG("[touch] save-load-column anchor win=%08X at=%.1f,%.1f target=%.1f,%.1f extra=%.1f",
                     child, x, y, position[0] + shift[0], position[1] + shift[1], column_extra);
            }
        } else if (native || placed) {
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

/* Reserve three town HUD lanes and keep the left dial above the army panel.
   CTownScreen's vtable is mapped by both legacy patch contracts. Draw walks
   children forwards (A4E9D0), hit testing backwards (A4EAE0): move the dial
   after ListBase in the same vector, so visual and input priority agree. */
static float scale_town_lanes(uint32_t root, float width, int anchor)
{
    if (scale_read32(viewport.screen) != 0x00E2A64Cu) return 0;
    uint32_t begin = scale_read32(root + 0xA4), end = scale_read32(root + 0xA8);
    if (!begin || end < begin || (end - begin) % 4 || end - begin > 4096 ||
        !void_vm_readable(begin, end - begin)) return 0;
    uint32_t panel[3] = {0}, place[3] = {0};
    unsigned index[3] = {0};
    const char *names[3] = {"JogDialLeft", "ListBase", "JogDialBase"};
    for (unsigned i = 0; i < (end - begin) / 4; ++i) {
        uint32_t child = MEM32(begin + 4 * i), own = child ? scale_placement(child) : 0;
        if (!own || !MEM8(own + 0x70) || scale_read32(child + 0x28) != root) continue;
        for (unsigned k = 0; k < 3; ++k) if (scale_named(own, names[k])) {
            panel[k] = child; place[k] = own; index[k] = i;
        }
    }
    float rect[4];
    if (!panel[0] || !panel[1] || !panel[2] || !scale_rect(root, rect)) return 0;
    float size[3];
    for (unsigned k = 0; k < 3; ++k) {
        size[k] = MEMF(place[k] + 0xA4);
        if (!isfinite(size[k]) || size[k] < 1 || size[k] > 2048) return 0;
    }
    /* The right dial's positive inset intentionally overdraws the screen edge. */
    float right = fmaxf(0, size[2] - MEMF(place[2] + 0x88));
    float left = fmaxf(0, MEMF(place[0] + 0x88)) + size[0];
    float need = left + size[1] + right;
    if (index[0] < index[1] && void_vm_writable(begin, end - begin)) {
        uint32_t dial = panel[0];
        memmove(GPTR(begin + 4 * index[0]), GPTR(begin + 4 * (index[0] + 1)),
                4 * (index[1] - index[0]));
        MEM32(begin + 4 * index[1]) = dial;
    }
    /* At the fitted canvas preserve Y and move the whole army window with its
       native layout, including children and hit boxes. Never scale it alone. */
    float x = MEMF(panel[0] + 0x64) + size[0];
    if (anchor && width + .01f >= need && fabsf(MEMF(panel[1] + 0x64) - x) > .01f) {
        uint32_t method = scale_read32(scale_read32(panel[1]) + 0x24);
        float px = scale_native_position(MEM32(place[1] + 0x9C), rect[0], rect[2] - rect[0],
                        MEMF(place[1] + 0x88), MEMF(place[1] + 0xB0), size[1]);
        float py = scale_native_position(MEM32(place[1] + 0x94), rect[1], rect[3] - rect[1],
                        MEMF(place[1] + 0x8C), MEMF(place[1] + 0xB4), MEMF(place[1] + 0xA8));
        float dx = x - px, dy = MEMF(panel[1] + 0x68) - py;
        float moved[4] = {rect[0] + dx, rect[1] + dy, rect[2] + dx, rect[3] + dy};
        if (method && void_dispatch_find(method) && viewport_scratch && void_vm_writable(viewport_scratch, 16)) {
            memcpy(GPTR(viewport_scratch), moved, sizeof moved);
            void_call_guest_this(method, panel[1], 1, &viewport_scratch);
        }
    }
    return need;
}

/* A covered HUD may be laid out, but supplies no new battle measurements. */
static void scale_battle_frame(uint32_t screen, float width, float height, float hud, float top, float bottom)
{
    if (canvas_seen.screen == screen && !canvas_seen.modal)
        void_touch_combat_frame(screen, width, height, hud, top, bottom);
}

/* UI100 keeps native geometry but still supplies the real battle HUD height. */
static void scale_measure_native_combat(uint32_t screen, uint32_t root, float width, float height)
{
    scale_pass pass = {.view_w = width, .view_h = height, .remaining = 4096,
                       .hud_top = height, .map_bottom = height};
    scale_anchor(root, 0, &pass);
    scale_battle_frame(screen, width, height, pass.hud_top, pass.stack_top, pass.stack_bottom);
}

/* Anchors (or only measures) the shown elements of a screen root (a CWindowScreen).
   Returns the largest scale (100..percent) they fit on the screen at, or 0 when it
   cannot tell. */
static int scale_fits(uint32_t root, int anchor, float width, float height, float base_w, float base_h, int percent)
{
    scale_pass pass = {.view_w = width, .view_h = height, .anchor = anchor, .remaining = 4096, .hud_top = height, .map_bottom = height};
    if (!scale_is_root(root)) return 0;
    uint32_t type = scale_read32(viewport.screen);
    pass.hidden_dialogs = type != 0x00E230E4u && type != 0x00E1DA84u;
    /* The canvas is smaller than the 100% one; a cutout-only pass keeps the native camera frames. */
    int enlarged = width < base_w - 0.5f || height < base_h - 0.5f;
    scale_anchor(root, 0, &pass);
    pass.need_w = fmaxf(pass.need_w, scale_town_lanes(root, width, anchor));
    /* The settings list replaces the main menu's list over the 3D scene and is hidden while a
       settings page is open: keep the list at the main menu's scale, fit the page when it opens. */
    if (pass.menu_list) pass.hidden_w = pass.hidden_h = 0;
    pass.need_w = fmaxf(pass.need_w, pass.hidden_w);
    pass.need_h = fmaxf(pass.need_h, pass.hidden_h);
    /* Both ends of the combat HUD must fit together, not merely on their own. */
    if (pass.combat_left > 0 && pass.combat_right > 0)
        pass.need_w = fmaxf(pass.need_w, pass.combat_left + pass.combat_right);
    /* The enlarged HUD is compensated as soon as it is measured, before stack labels appear. */
    if (anchor && enlarged && scale_read32(viewport.screen) == 0x00E1DA84u)
        scale_battle_frame(viewport.screen, width, height, pass.hud_top, pass.stack_top, pass.stack_bottom);
    if (anchor && !enlarged && scale_read32(viewport.screen) == 0x00E230E4u)
        void_touch_adventure_frame(viewport.screen, height, 0, height);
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

/* Resource-target discovery cache. No guest calls: a certificate of the live
 * topology lets the ordinary walk prune branches with no resource labels.
 * Validate vectors, including their contents (same-size child replacements),
 * pending unlinks, placement/name identity and in-place relevant name edits.
 * This deliberately still checks topology every frame: dispatch hooks alone
 * cannot observe direct/inlined guest constructors and RemoveChild calls. */
#define RESOURCE_NODES 4096u
#define RESOURCE_EDGES 8192u
typedef struct {
    uint32_t window, table, getter, offset, value, placement, name, name_end;
    uint32_t begin[2], end[2], first[2];
    unsigned depth, visits, target, resource_root;
    int next;
    char name_bytes[15];
} resource_node;
typedef struct {
    uint32_t root;
    unsigned epoch, canvas, count, edges, valid;
    int percent, heads[8192];
    resource_node nodes[RESOURCE_NODES];
    uint32_t pointers[RESOURCE_EDGES];
} resource_targets;
static resource_targets *resource_caches[2], *resource_active;
static unsigned resource_next_cache;

static int resource_vector(resource_targets *cache, resource_node *node, unsigned which, uint32_t offset)
{
    uint32_t begin = scale_read32(node->window + offset), end = scale_read32(node->window + offset + 4);
    node->begin[which] = begin; node->end[which] = end;
    node->first[which] = cache->edges;
    if (!begin && !end) return 1;
    if (!begin || end < begin || (end - begin) % 4 || end - begin > 16384 ||
        !void_vm_readable(begin, end - begin) || (end - begin) / 4 > RESOURCE_EDGES - cache->edges) return 0;
    memcpy(cache->pointers + cache->edges, GPTR(begin), end - begin);
    cache->edges += (end - begin) / 4;
    return 1;
}

static int resource_discover(resource_targets *cache, uint32_t window, unsigned depth)
{
    if (depth == 64 || !void_vm_readable(window, 0xAC)) return 1;
    /* A large mod may exceed the original walk's 4096-node budget. Retain
     * completed certificates for the prefix; ancestors of an unexamined
     * suffix stay unprunable and use the original bounded traversal. */
    if (cache->count == RESOURCE_NODES) return 2;
    unsigned index = cache->count++;
    resource_node *node = &cache->nodes[index];
    memset(node, 0, sizeof *node);
    node->window = window; node->depth = depth; node->visits = 1;
    node->table = scale_read32(window); node->getter = scale_read32(node->table + 8);
    node->offset = UINT32_MAX;
    if (void_vm_readable(node->getter, 7)) {
        const uint8_t *code = GPTR(node->getter);
        if (code[0] == 0x8B && code[1] == 0x81 && code[6] == 0xC3) {
            uint32_t offset = scale_read32(node->getter + 2);
            if (offset <= 0x1000 && void_vm_readable(window + offset, 4)) {
                node->offset = offset; node->value = MEM32(window + offset);
            }
        }
    }
    node->placement = scale_placement(window);
    if (node->placement) {
        node->name = scale_read32(node->placement + 0x58);
        node->name_end = scale_read32(node->placement + 0x5C);
        uint32_t n = node->name_end - node->name;
        if (n == 12 || n == 15) {
            if (!void_vm_readable(node->name, n)) return 0;
            memcpy(node->name_bytes, GPTR(node->name), n);
        }
        node->target = scale_named(node->placement, "resource-bar") || scale_named(node->placement, "PortDailyIncome");
    }
    unsigned bucket = ((window >> 4) ^ depth) & 8191u;
    node->next = cache->heads[bucket]; cache->heads[bucket] = (int)index;
    /* A resource subtree uses the original walk and its own live vectors. */
    if ((node->resource_root = node->target)) return 1;
    if (!resource_vector(cache, node, 0, 0xA4) || !resource_vector(cache, node, 1, 0x78)) return 0;
    unsigned count = (node->end[0] - node->begin[0]) / 4;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t child = cache->pointers[node->first[0] + i];
        if (child == window || scale_pending_removal(window, child)) continue;
        unsigned before = cache->count;
        int discovered = resource_discover(cache, child, depth + 1);
        if (!discovered) return 0;
        if (discovered == 2) { node->target = 1; break; }
        if (cache->count != before) {
            node->target |= cache->nodes[before].target;
            node->visits += cache->nodes[before].visits;
        }
    }
    return 1;
}

static int resource_certificate(const resource_targets *cache)
{
    if (!cache->valid || cache->epoch != resource_layout_epoch || cache->canvas != canvas_epoch ||
        cache->percent != scale_percent) return 0;
    for (unsigned i = 0; i < cache->count; ++i) {
        const resource_node *node = &cache->nodes[i];
        if (!void_vm_readable(node->window, 0xAC) || MEM32(node->window) != node->table ||
            scale_read32(node->table + 8) != node->getter) return 0;
        if (node->offset != UINT32_MAX &&
            (!void_vm_readable(node->window + node->offset, 4) ||
             MEM32(node->window + node->offset) != node->value ||
             (node->value && !!void_vm_readable(node->value, 0xC4) != !!node->placement))) return 0;
        if (node->placement) {
            if (MEM32(node->placement + 0x58) != node->name || MEM32(node->placement + 0x5C) != node->name_end) return 0;
            uint32_t n = node->name_end - node->name;
            if ((n == 12 || n == 15) && (!void_vm_readable(node->name, n) || memcmp(GPTR(node->name), node->name_bytes, n))) return 0;
        }
        /* Discovered target roots did not snapshot their children. */
        for (unsigned v = 0; v < 2; ++v) {
            uint32_t offset = v ? 0x78 : 0xA4, bytes = node->end[v] - node->begin[v];
            if (node->resource_root) continue;
            if (MEM32(node->window + offset) != node->begin[v] || MEM32(node->window + offset + 4) != node->end[v] ||
                (bytes && (!void_vm_readable(node->begin[v], bytes) ||
                 memcmp(GPTR(node->begin[v]), cache->pointers + node->first[v], bytes)))) return 0;
        }
    }
    return 1;
}

static void resource_prepare(uint32_t root)
{
    resource_active = NULL;
    unsigned slot;
    for (slot = 0; slot < 2; ++slot) if (resource_caches[slot] && resource_caches[slot]->root == root) break;
    if (slot == 2) slot = resource_next_cache++ % 2;
    if (!resource_caches[slot]) resource_caches[slot] = calloc(1, sizeof(resource_targets));
    resource_targets *cache = resource_caches[slot];
    if (!cache) return;
    if (cache->root != root || !resource_certificate(cache)) {
        cache->root = root; cache->epoch = resource_layout_epoch; cache->canvas = canvas_epoch;
        cache->percent = scale_percent; cache->valid = cache->count = cache->edges = 0;
        for (unsigned i = 0; i < 8192; ++i) cache->heads[i] = -1;
        if (!resource_discover(cache, root, 0)) return;
        cache->valid = 1;
    }
    resource_active = cache;
}

static int resource_skip(uint32_t window, unsigned depth, unsigned *remaining)
{
    resource_targets *cache = resource_active;
    if (!cache || cache->epoch != resource_layout_epoch) return 0;
    for (int i = cache->heads[((window >> 4) ^ depth) & 8191u]; i >= 0; i = cache->nodes[i].next) {
        const resource_node *node = &cache->nodes[i];
        if (node->window == window && node->depth == depth) {
            if (node->target) return 0;
            *remaining -= node->visits < *remaining ? node->visits : *remaining;
            return 1;
        }
    }
    return 0;
}

/* Resource counts are refreshed independently of CWindow::Layout. The cache
   keys are stamped by the edition's patched CText/UITextView CML builders;
   compare absolute physical/virtual ratios, never multiply existing sizes. */
static void scale_resource_text(uint32_t window, unsigned depth, unsigned *remaining, int inside)
{
    if (!depth) {
        resource_active = NULL;
        if (!inside) resource_prepare(window);
    }
    if (!inside && resource_skip(window, depth, remaining)) return;
    if (depth == 64 || !*remaining || !void_vm_readable(window, 0xAC)) return;
    --*remaining;
    /* Bit 4 checks every visible text; bit 2 also refreshes static labels.
       Bits 0/1 retain the resource-only steady walk. Static-text labels stamp the
       physical backbuffer (ABE860 / B29090), so a town SetText can rebuild
       their glyphs on the town canvas without a ratio mismatch. */
    int full = (inside & 4) != 0, force_static = (inside & 2) != 0;
    inside &= 1;
    uint32_t placement = scale_placement(window);
    if (full && placement && !MEM8(placement + 0x70)) return;
    if (placement && (scale_named(placement, "resource-bar") ||
                      scale_named(placement, "PortDailyIncome"))) inside = 1;
    /* Epoch transitions also repair Close/Hire/Build outside resource-bar. */
    if (full || inside) {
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
            VLOG("[touch] ui-text-refresh window=%08X method=%08X epoch=%u ui=%d cached=%.6fx%.6f wanted=%.6fx%.6f static=%d",
                 window, refresh, canvas_epoch, scale_percent, MEMF(keys), MEMF(keys + 4),
                 MEMF(0x00F74BF0u) / MEMF(0x00F74BE0u),
                 MEMF(0x00F74BF4u) / MEMF(0x00F74BE4u), static_text);
            /* Refresh can execute guest code and replace child vectors. Resume
             * the original live walk for the remainder of this invocation. */
            resource_active = NULL;
            ++resource_layout_epoch;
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
            scale_resource_text(child, depth + 1, remaining, inside | (force_static ? 2 : 0) | (full ? 4 : 0));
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
    if (!scale_layer_live(layer)) return 0;
    void_touch_legacy_root_rect(layer->root, viewport_scratch);
    void_call_guest_this(0x00487990u, layer->root, 1, &viewport_scratch);
    if (!scale_layer_live(layer)) return 0;
    void_call_guest_this(0x00488220u, layer->root - 0xF8, 0, NULL);
#else
    void_call_guest_this(0x00488330u, layer->root, 0, NULL);
#endif
    if (!scale_layer_live(layer)) return 0;
    unsigned remaining = 4096;
    scale_refresh_window(layer->root - 0xF8, 0, &remaining);
    return 1;
}

/* Native reposition restores descriptor geometry. Restore the retained layer's
   anchoring too, without changing the foreground viewport or camera framing. */
static int scale_prepare_layer(const scale_layer *layer)
{
    if (!scale_relayout_layer(layer) || !scale_layer_live(layer)) return 0;
    uint32_t saved_screen = viewport.screen, saved_safe_root = safe_root;
    float saved_edge[4];
    memcpy(saved_edge, safe_active, sizeof saved_edge);
    viewport.screen = layer->screen;
    scale_cutout_insets(layer->screen, layer->width, layer->height, safe_active);
    safe_root = (safe_active[0] || safe_active[1] || safe_active[2] || safe_active[3]) ? layer->root - 0xF8 : 0;
    scale_pass pass = {.view_w = layer->width, .view_h = layer->height,
        .anchor = layer->percent > 100 || safe_root != 0, .remaining = 4096,
        .hud_top = layer->height, .map_bottom = layer->height,
        .hidden_dialogs = layer->type != 0x00E230E4u && layer->type != 0x00E1DA84u};
    scale_anchor(layer->root - 0xF8, 0, &pass);
    if (scale_layer_live(layer)) scale_load_title(layer->root - 0xF8, layer->width, layer->height);
    if (scale_layer_live(layer)) (void)scale_town_lanes(layer->root - 0xF8, layer->width, pass.anchor);
    viewport.screen = saved_screen; safe_root = saved_safe_root;
    memcpy(safe_active, saved_edge, sizeof saved_edge);
    return scale_layer_live(layer);
}

/* A screen pointer alone does not identify a layout: MissionObjectives is
   attached to the existing adventure root, without changing CBaseScreen. */
static int scale_layer_fitted(scale_layer *layer, int prepared)
{
    if (layer && scale_layer_live(layer)) {
        layer->fitted_modal = scale_modal_widget(layer->root);
        layer->ready = 1;
        layer->fitted_requested = canvas_seen.requested;
        if (prepared) layer->prepared_epoch = canvas_epoch;
    }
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
    /* A box opened over a screen that had to be fitted below the request (the
       save list's delete confirmation over Load at 110%) uses the backdrop's
       scale: drawn larger, it covers the backdrop and its buttons leave the screen. */
    if (layer->percent >= 100 && percent > layer->percent) percent = layer->percent;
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
        ++canvas_epoch;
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
        if (!scale_layer_live(layer) || scale_modal_widget(layer->root) != widget) return 0;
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

/* Loading screen (U3): its text keeps the native 1024-wide block (MapDesc 970, progress bar
   971) and stacks 307 px above the bottom (MissionNumber); the artwork shrinks to the rest,
   down to half its height. Within that, follow the requested interface scale. */
#define LOADING_TEXT_W 1010.0
#define LOADING_TEXT_H 313.0
#define LOADING_ART_MIN 240.0
static int loading_percent(int requested, float base_w, float base_h)
{
    if (requested <= 100) return 100;
    double scale = fmin(requested / 100.0, fmin(base_w / LOADING_TEXT_W, base_h / (LOADING_TEXT_H + LOADING_ART_MIN)));
    int percent = (int)floor(scale * 100.0);
    return percent < 100 ? 100 : percent > requested ? requested : percent;
}

/* The artwork ("Logo", centred 640x480 touching the top at 768 px) scaled to the room above
   the text. Placements can be shared templates: keep the native geometry and restore it. */
static void loading_fit_logo(uint32_t parent, float height, unsigned depth)
{
    static struct { uint32_t placement; float w, h, y; } native;
    static float written[3];
    uint32_t begin = scale_read32(parent + 0xA4), end = scale_read32(parent + 0xA8);
    if (depth == 2 || !begin || end < begin || (end - begin) % 4 || (end - begin) / 4 > 256 ||
        !void_vm_readable(begin, end - begin)) return;
    for (uint32_t at = begin; at < end; at += 4) {
        uint32_t child = MEM32(at), placement = child ? scale_placement(child) : 0;
        if (!placement || !void_vm_writable(placement + 0x88, 0x24)) continue;
        if (!scale_named(placement, "Logo")) {
            loading_fit_logo(child, height, depth + 1);
            continue;
        }
        if (MEM32(placement + 0x94) != 1 || MEM32(placement + 0x9C) != 1) return;
        if (native.placement != placement) {
            float w = MEMF(placement + 0xA4), h = MEMF(placement + 0xA8), y = MEMF(placement + 0x8C);
            if (!isfinite(w) || !isfinite(h) || !isfinite(y) || w < 64 || h < 64) return;
            /* A copy of the template we resized is not the native geometry. */
            int ours = native.placement && w == written[0] && h == written[1] && y == written[2];
            native.placement = placement;
            if (!ours) { native.w = w; native.h = h; native.y = y; }
        }
        float w = native.w, h = native.h, y = native.y, room = height - (float)LOADING_TEXT_H;
        if (room < h && room >= 64) {
            w = roundf(w * room / h);
            /* Same top edge as natively: (768 - h) / 2 + y. */
            float top = fmaxf(0.0f, (768.0f - h) / 2.0f + y);
            h = room;
            y = top - (height - h) / 2.0f;
        }
        if (MEMF(placement + 0xA4) != w || MEMF(placement + 0xA8) != h || MEMF(placement + 0x8C) != y)
            VLOG("[touch] loading-logo %.0fx%.0f y=%.0f view-height=%.0f", w, h, y, height);
        MEMF(placement + 0xA4) = written[0] = w; MEMF(placement + 0xA8) = written[1] = h;
        MEMF(placement + 0x8C) = written[2] = y;
        return;
    }
}

#ifdef HOMM5_LEGACY_UI
/* Main is a centred 768-high frame. Preserve the native bar's 53-px bottom
   margin on the actual canvas, rather than moving it above unmeasured text. */
typedef struct { uint32_t placement; float native, written; } loading_shift;
static void loading_shift_y(loading_shift *state, uint32_t placement, float shift, const char *what, float height)
{
    float y = MEMF(placement + 0x8C);
    if (!isfinite(y)) return;
    if (state->placement != placement || y != state->written) { state->placement = placement; state->native = y; }
    if (y != state->native + shift)
        VLOG("[touch] loading-%s y=%.0f -> %.0f view-height=%.0f", what, state->native, state->native + shift, height);
    MEMF(placement + 0x8C) = state->written = state->native + shift;
}

static void loading_fit_bar(uint32_t parent, float height, unsigned depth)
{
    static loading_shift bar;
    float bar_shift = (height - 768.0f) * 0.5f;
    uint32_t begin = scale_read32(parent + 0xA4), end = scale_read32(parent + 0xA8);
    if (depth == 2 || !begin || end < begin || (end - begin) % 4 || (end - begin) / 4 > 256 ||
        !void_vm_readable(begin, end - begin)) return;
    for (uint32_t at = begin; at < end; at += 4) {
        uint32_t child = MEM32(at), placement = child ? scale_placement(child) : 0;
        if (!placement || !void_vm_writable(placement + 0x88, 0x24)) continue;
        if (MEMF(placement + 0xA4) == 971.0f && MEMF(placement + 0xA8) == 39.0f &&
            MEM32(placement + 0x94) == 0 && MEM32(placement + 0x9C) == 0 &&
            scale_read32(placement + 0x58) == scale_read32(placement + 0x5C))
            loading_shift_y(&bar, placement, bar_shift, "bar", height);
        else
            loading_fit_bar(child, height, depth + 1);
    }
}
#endif

/* Private to touch_scale.c. All positions are virtual UI units; CML measures
   are physical pixels. Use the original CML extent API (TextView refresh also
   calls slot 0x34), rather than counting characters or estimating line heights. */
static uint32_t scale_text_child(uint32_t parent, const char *name, float width, float height)
{
    uint32_t begin = scale_read32(parent + 0xA4), end = scale_read32(parent + 0xA8);
    if (!begin || end < begin || (end - begin) % 4 || (end - begin) / 4 > 256 ||
        !void_vm_readable(begin, end - begin)) return 0;
    for (uint32_t at = begin; at < end; at += 4) {
        uint32_t child = MEM32(at), p = child != parent ? scale_placement(child) : 0;
        if (p && MEM8(p + 0x70) && scale_named(p, name) &&
            (!width || MEMF(p + 0xA4) == width) && (!height || MEMF(p + 0xA8) == height)) return child;
    }
    return 0;
}

static int scale_text_extent(uint32_t window, float size[2])
{
    uint32_t refresh = scale_read32(scale_read32(window) + 4);
    if (refresh != 0x00B95AC0u &&
        (refresh != 0x00ABE980u || !scale_named(scale_placement(window), "SubtitlesArea"))) return 0;
    uint32_t field = window + (refresh == 0x00B95AC0u ? 0x118 : 0x104);
    uint32_t cml = scale_read32(field);
    uint32_t measure = scale_read32(scale_read32(cml) + 0x34);
    float sx = MEMF(0x00F74BE0u) / MEMF(0x00F74BF0u);
    float sy = MEMF(0x00F74BE4u) / MEMF(0x00F74BF4u);
    if (!cml || !measure || !void_dispatch_find(measure) ||
        !isfinite(sx) || !isfinite(sy) || sx <= 0 || sy <= 0) return 0;
    uint32_t extent = void_call_guest_this(measure, cml, 0, NULL);
    if (scale_read32(field) != cml || !void_vm_readable(extent, 8)) return 0;
    int32_t w = (int32_t)MEM32(extent), h = (int32_t)MEM32(extent + 4);
    if (w < 0 || h <= 0 || w > 1048576 || h > 1048576) return 0;
    size[0] = (float)w * sx; size[1] = (float)h * sy;
    return 1;
}

static int scale_text_refresh(uint32_t window, uint32_t placement)
{
    if (scale_placement(window) != placement ||
        scale_read32(scale_read32(window) + 4) != 0x00B95AC0u ||
        !void_dispatch_find(0x00B95AC0u)) return 0;
    void_call_guest_this(0x00B95AC0u, window, 0, NULL);
    return scale_placement(window) == placement;
}

/* Reconstruct the ordinary fitted position from the unchanged descriptor, never
   from last frame's moved widget. This is the same placement/anchor calculation
   as scale_anchor, including the native truncation of centred coordinates. */
static int scale_scenario_position(uint32_t window, const float parent[4], const float frame[4],
                                   float native[2], float fitted[2], float size[2])
{
    uint32_t p = scale_placement(window);
    float shift[2];
    if (!p) return 0;
    scale_place(p, parent, frame, MEMF(0x00F74BE0u), MEMF(0x00F74BE4u), native, size, shift);
    for (unsigned axis = 0; axis < 2; ++axis) {
        fitted[axis] = native[axis] + (scale_percent > 100 ? shift[axis] : 0);
        if (!isfinite(native[axis]) || !isfinite(fitted[axis]) ||
            !isfinite(size[axis]) || size[axis] < 0 || size[axis] > 4096) return 0;
    }
    return 1;
}

/* Save/Load, campaign/dialog/replay Load use this same root-owned resource
   family in all editions. HoF's Load header is unnamed. Identify the whole
   layout, not a screen VA or translated title string. The stock header row
   starts at local Y49 (HoF Y59) on the 1024x768 parchment; that passing UI100
   row is our contour-safe reference, without examining engine/font textures.
   A common translation cannot repair the independently clamped paper/header:
   keep the oversized paper at its fitted origin, and translate its title and
   complete body subtrees together. Only the decorative bottom may be clipped.
   The external menu is outside the body column and keeps its fitted position. */
static void scale_load_title(uint32_t root, float width, float height)
{
    if (scale_percent <= 100 || !isfinite(width) || !isfinite(height) || width < 1 || height < 1) return;
    uint32_t list = scale_text_child(root, "saveslist", 0, 0);
    uint32_t paper = list ? scale_text_child(root, "", 1024, 768) : 0;
    uint32_t body = paper ? scale_text_child(root, "", 624, 574) : 0;
    uint32_t title = body ? scale_text_child(root, "header", 625, 0) : 0;
    if (body && !title) title = scale_text_child(root, "", 625, 0);
    float parent[4], text[2];
    if (!title || !scale_rect(root, parent) || !scale_text_extent(title, text)) return;
    uint32_t tp = scale_placement(title), pp = scale_placement(paper), bp = scale_placement(body);
    if (!tp || !pp || !bp || scale_read32(title + 0x28) != root || scale_read32(paper + 0x28) != root ||
        scale_read32(body + 0x28) != root || scale_read32(list + 0x28) != root) return;
    /* A legacy resource that retained absolute placement is a different path. */
    if (MEM32(tp + 0x94) != 1 || MEM32(tp + 0x9C) != 1 ||
        MEM32(bp + 0x94) != 1 || MEM32(bp + 0x9C) != 1) return;
    float tn[2], ts[2], td[2], pn[2], ps[2], pd[2], bn[2], bs[2], bd[2];
    scale_place(tp, parent, parent, width, height, tn, ts, td);
    scale_place(pp, parent, parent, width, height, pn, ps, pd);
    scale_place(bp, parent, parent, width, height, bn, bs, bd);
    for (unsigned axis = 0; axis < 2; ++axis)
        if (!isfinite(tn[axis]) || !isfinite(ts[axis]) || !isfinite(td[axis]) ||
            !isfinite(pn[axis]) || !isfinite(ps[axis]) || !isfinite(pd[axis]) ||
            !isfinite(bn[axis]) || !isfinite(bs[axis]) || !isfinite(bd[axis])) return;
    const float original[4] = {0, 0, 1024, 768};
    float reference[2], extent[2], unused[2], paper_reference[2];
    scale_place(tp, original, original, 1024, 768, reference, extent, unused);
    scale_place(pp, original, original, 1024, 768, paper_reference, extent, unused);
    float top = pn[1] + pd[1] + fmaxf(49.0f, reference[1] - paper_reference[1]);
    float delta = fmaxf(0, top - (tn[1] + td[1]));
    if (!isfinite(delta) || delta > 768 || !isfinite(text[0]) || !isfinite(text[1]) ||
        text[0] > 625 || text[1] > 128 || ts[1] < 1 || ts[1] > 128 ||
        tn[1] >= bn[1] || !isfinite(top)) return;

    uint32_t begin = scale_read32(root + 0xA4), end = scale_read32(root + 0xA8);
    if (!begin || end < begin || (end - begin) % 4 || end - begin > 1024 ||
        !void_vm_readable(begin, end - begin)) return;
    struct { uint32_t window, placement, layout; float dx, dy, y; } moves[256];
    unsigned count = 0, column = 0;
    for (unsigned i = 0; i < load_column_count; ++i)
        if (load_column[i].root != root) load_column[column++] = load_column[i];
    load_column_count = column;
    /* Every reopened Load dialog is a new root and closed ones never report
       back: without eviction the table fills after a few opens, the column is
       no longer recorded and the anchor pass fights this one every frame. */
    if (load_column_count > sizeof load_column / sizeof *load_column / 2) load_column_count = 0;
    /* The delete confirmation is a child of this root too, but scale_fit_modal
       owns its position: shifting it here made the two fight every frame, so the
       box was drawn one body shift lower than its buttons were hit-tested. */
    uint32_t modal = scale_modal_widget(root + 0xF8), modal_path[64];
    unsigned modal_depth = 0;
    for (uint32_t at_modal = modal; at_modal && at_modal != root && modal_depth < 64;
         at_modal = scale_read32(at_modal + 0x28))
        modal_path[modal_depth++] = at_modal;
    for (uint32_t at = begin; at < end; at += 4) {
        uint32_t child = MEM32(at), p = scale_placement(child);
        if (child == paper || !p || !MEM8(p + 0x70) || scale_read32(child + 0x28) != root) continue;
        int modal_child = 0;
        for (unsigned i = 0; i < modal_depth && !modal_child; ++i) modal_child = modal_path[i] == child;
        if (modal_child) continue;
        float native[2], size[2], shift[2];
        scale_place(p, parent, parent, width, height, native, size, shift);
        for (unsigned axis = 0; axis < 2; ++axis)
            if (!isfinite(native[axis]) || !isfinite(size[axis]) || !isfinite(shift[axis]) ||
                size[axis] < 0 || size[axis] > 4096) return;
        /* Select from unchanged resource geometry, never last frame's Y.
           Every following widget in this column follows, including Save's edit. */
        float centre = native[0] + size[0] * .5f;
        if (native[1] < tn[1] || centre < bn[0] || centre > bn[0] + bs[0]) continue;
        float target = native[1] + shift[1] + delta;
        if (!isfinite(target) || target < 0 ||
            (child != body && target + fmaxf(size[1], child == title ? text[1] : 0) > height + .01f) ||
            !void_vm_readable(child + 0x64, 8)) return;
        if (delta > 0 && load_column_count < sizeof load_column / sizeof *load_column) {
            load_column[load_column_count].window = child;
            load_column[load_column_count].placement = p;
            load_column[load_column_count].root = root;
            load_column[load_column_count++].extra = delta;
        }
        if (fabsf(MEMF(child + 0x68) - target) < .01f) continue;
        uint32_t layout = scale_read32(scale_read32(child) + 0x24);
        if (!layout || !void_dispatch_find(layout)) return;
        moves[count].window = child; moves[count].placement = p; moves[count].layout = layout;
        moves[count].dx = MEMF(child + 0x64) - native[0];
        moves[count].dy = target - native[1]; moves[count++].y = target;
    }
    if (count && !viewport_scratch) viewport_scratch = void_galloc(16);
    if (count && (!viewport_scratch || !void_vm_writable(viewport_scratch, 16))) return;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t child = moves[i].window;
        if (scale_read32(root + 0xA4) != begin || scale_read32(root + 0xA8) != end ||
            scale_read32(child + 0x28) != root || scale_placement(child) != moves[i].placement) return;
        float moved[4] = {parent[0] + moves[i].dx, parent[1] + moves[i].dy,
                          parent[2] + moves[i].dx, parent[3] + moves[i].dy};
        memcpy(GPTR(viewport_scratch), moved, sizeof moved);
        void_call_guest_this(moves[i].layout, child, 1, &viewport_scratch);
        if (scale_placement(child) != moves[i].placement || !void_vm_readable(child + 0x68, 4) ||
            fabsf(MEMF(child + 0x68) - moves[i].y) > .1f) return;
    }
    if (count) VLOG("[touch] save-load-title native header=%.1f body-shift=%.1f moved=%u canvas=%.1fx%.1f",
                    top, delta, count, width, height);
}

/* Only CCustomGameCreateScreen calls this. The unnamed 630x39 SelectScenario
   shares Main with the 981x716 parchment and 630x577 left frame. Original
   resource title Y49 minus parchment Y4 = 45. Keep its native CML untouched.
   If independent anchoring closes the header, move ALL following Main children
   using their native layout, so descendants, clipping and pointer hits agree.
   The separate menu to the right of the paper takes the available bottom slack;
   it need not share the paper body's shift to clear this left-hand title. */
static void scale_scenario_title(uint32_t root)
{
    uint32_t main = scale_text_child(root, "Main", 0, 0);
    uint32_t title = main ? scale_text_child(main, "", 630, 39) : 0;
    uint32_t paper = main ? scale_text_child(main, "", 981, 716) : 0;
    uint32_t frame = main ? scale_text_child(main, "", 630, 577) : 0;
    float size[2], parent[4], outer[4];
    if (!title || !paper || !frame || !void_vm_writable(title + 0x64, 8) ||
        !void_vm_readable(paper + 0x64, 8) || !void_vm_readable(frame + 0x64, 8) ||
        !scale_rect(main, parent) || !scale_rect(root, outer) || !scale_text_extent(title, size)) return;
    /* UI100's passing live layout stays byte-for-byte unchanged except for the
       same title centring as before, including windows positioned by scripts. */
    if (scale_percent <= 100) {
        float top = MEMF(paper + 0x68) + 45.0f, bottom = MEMF(frame + 0x68);
        if (bottom - top >= fmaxf(39.0f, size[1]) && size[0] <= 630) {
            float x = MEMF(frame + 0x64) + (630.0f - size[0]) * .5f;
            float y = top + (bottom - top - size[1]) * .5f;
            if (isfinite(x) && isfinite(y)) { MEMF(title + 0x64) = x; MEMF(title + 0x68) = y; }
            return;
        }
    }
    float tn[2], tp[2], ts[2], pn[2], pp[2], ps[2], fn[2], fp[2], fs[2];
    if (!scale_scenario_position(title, parent, outer, tn, tp, ts) ||
        !scale_scenario_position(paper, parent, outer, pn, pp, ps) ||
        !scale_scenario_position(frame, parent, outer, fn, fp, fs) || size[0] > fs[0]) return;
    float top = pp[1] + 45.0f, bottom = fp[1];
    int crowded = bottom - top < fmaxf(39.0f, size[1]);
    /* Same stock art in all editions: the central top-edge tooth ends at Y54.
       Reserve the native 39-unit title row (or a taller native CML) below it. */
    if (crowded) top = pp[1] + 56.0f;
    float shift = crowded ? fmaxf(0, top + fmaxf(39.0f, size[1]) + 2.0f - bottom) : 0;
    bottom += shift;
    float x = fp[0] + (fs[0] - size[0]) * .5f;
    float y = top + fmaxf(0, bottom - (crowded ? 2.0f : 0) - top - size[1]) * .5f;
    if (!isfinite(x) || !isfinite(y) || !isfinite(shift) || y < pp[1]) return;

    uint32_t begin = scale_read32(main + 0xA4), end = scale_read32(main + 0xA8);
    if (!begin || end < begin || (end - begin) % 4 || end - begin > 1024 ||
        !void_vm_readable(begin, end - begin)) return;
    struct { uint32_t window, placement, layout; float dx, dy, y; } moves[256];
    unsigned count = 0;
    for (uint32_t at = begin; at < end; at += 4) {
        uint32_t child = MEM32(at), p = scale_placement(child);
        float native[2], fitted[2], extent[2];
        if (child == title || child == paper || !p || !MEM8(p + 0x70) ||
            scale_read32(child + 0x28) != main) continue;
        if (!scale_scenario_position(child, parent, outer, native, fitted, extent) ||
            !void_vm_readable(child + 0x64, 8)) return;
        /* Identify the body from the original row, not its already moved Y. */
        if (native[1] < tn[1] + ts[1]) continue;
        float target = fitted[1] + shift;
        float centre = fitted[0] + extent[0] * .5f;
        if (centre >= pp[0] && centre <= pp[0] + ps[0]) {
            /* Do not detach any list/panel from its parchment to fit a mod. */
            if (target + extent[1] > fminf(pp[1] + ps[1], MEMF(0x00F74BE4u)) + .01f) return;
        } else {
            /* External menu and its buttons move as one subtree. Split off
               only the shift that would put that separate group off-screen. */
            target = fminf(target, MEMF(0x00F74BE4u) - extent[1]);
        }
        if (target < 0 || !isfinite(target)) return;
        if (fabsf(MEMF(child + 0x68) - target) < .01f) continue;
        uint32_t layout = scale_read32(scale_read32(child) + 0x24);
        if (!layout || !void_dispatch_find(layout)) return;
        moves[count].window = child; moves[count].placement = p; moves[count].layout = layout;
        moves[count].dx = MEMF(child + 0x64) - native[0];
        moves[count].dy = target - native[1]; moves[count++].y = target;
    }
    if (count && !viewport_scratch) viewport_scratch = void_galloc(16);
    if (count && (!viewport_scratch || !void_vm_writable(viewport_scratch, 16))) return;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t child = moves[i].window;
        if (scale_read32(main + 0xA4) != begin || scale_read32(main + 0xA8) != end ||
            scale_read32(child + 0x28) != main || scale_placement(child) != moves[i].placement) return;
        float moved[4] = {parent[0] + moves[i].dx, parent[1] + moves[i].dy,
                          parent[2] + moves[i].dx, parent[3] + moves[i].dy};
        memcpy(GPTR(viewport_scratch), moved, sizeof moved);
        void_call_guest_this(moves[i].layout, child, 1, &viewport_scratch);
        if (scale_placement(child) != moves[i].placement ||
            !void_vm_readable(child + 0x68, 4) || fabsf(MEMF(child + 0x68) - moves[i].y) > .1f) return;
    }
    if (scale_read32(title + 0x28) != main || !void_vm_writable(title + 0x64, 8)) return;
    if (count || fabsf(MEMF(title + 0x64) - x) >= .01f || fabsf(MEMF(title + 0x68) - y) >= .01f)
        VLOG("[touch] scenario-title native extent=%.1fx%.1f header=%.1f..%.1f body-shift=%.1f moved=%u",
             size[0], size[1], top, bottom, shift, count);
    /* CMLTextView draws relative to CWindow's live position. No refresh, font
       cache override, placement/wrap edit or virtual-canvas rebuild is needed. */
    MEMF(title + 0x64) = x; MEMF(title + 0x68) = y;
}

/* Build only this CML at the requested font scale and reading width.
   +84/+88 are fade values, NOT font scale (CML slot +20 writes SFadeValue).
   Suppress the stock auto-height callback during this private measurement;
   preserve the live placement, position and canvas, including on failure. */
static int scale_build_text(uint32_t window, uint32_t placement, int percent, float reading_width)
{
    uint32_t format = scale_read32(window + 0x100);
    if (!format || !void_vm_writable(format + 0xF8, 1) ||
        !void_vm_writable(placement + 0xA4, 8) || !void_vm_writable(window + 0x11C, 8)) return 0;
    float width = MEMF(0x00F74BE0u), height = MEMF(0x00F74BE4u);
    float wrap = MEMF(placement + 0xA4), tall = MEMF(placement + 0xA8);
    float x = MEMF(window + 0x64), y = MEMF(window + 0x68);
    uint8_t resize = MEM8(format + 0xF8);
    float ratio = (float)percent / 100.0f;
    MEMF(0x00F74BE0u) = width / ratio; MEMF(0x00F74BE4u) = height / ratio;
    MEMF(placement + 0xA4) = reading_width / ratio;
    MEM8(format + 0xF8) = 0;
    int ok = scale_text_refresh(window, placement);
    MEMF(0x00F74BE0u) = width; MEMF(0x00F74BE4u) = height;
    MEM8(format + 0xF8) = resize;
    MEMF(placement + 0xA4) = wrap; MEMF(placement + 0xA8) = tall;
    if (!ok) return 0;
    MEMF(window + 0x64) = x; MEMF(window + 0x68) = y;
    /* Its draw-time cache check uses the restored scene canvas. */
    MEMF(window + 0x11C) = MEMF(0x00F74BF0u) / width;
    MEMF(window + 0x120) = MEMF(0x00F74BF4u) / height;
    return 1;
}

static int cinematic_static_build(uint32_t window, uint32_t placement, int percent, uint32_t pixels)
{
    uint32_t payload = scale_read32(window + 0x104);
    uint32_t wrap_method = scale_read32(scale_read32(payload) + 0x38);
    float width = MEMF(0x00F74BE0u), height = MEMF(0x00F74BE4u);
    if (!payload || !void_dispatch_find(wrap_method) || !void_dispatch_find(0x00ABE980u)) return 0;
    MEMF(0x00F74BE0u) = width * 100 / percent;
    MEMF(0x00F74BE4u) = height * 100 / percent;
    void_call_guest_this(0x00ABE980u, window, 0, NULL);
    MEMF(0x00F74BE0u) = width; MEMF(0x00F74BE4u) = height;
    if (scale_placement(window) != placement || scale_read32(window + 0x104) != payload) return 0;
    void_call_guest_this(wrap_method, payload, 1, &pixels);
    return scale_placement(window) == placement;
}

/* Keep the stock physical wrap and screen position. A long translation may
   need a smaller font even on the taller panel. Measure on the restored canvas
   after wrapping; every retry decreases the scale, including at a font-size plateau. */
static void cinematic_fit_text(uint32_t window, uint32_t placement, int percent)
{
    uint32_t refresh = scale_read32(scale_read32(window) + 4);
    if (refresh == 0x00B95AC0u) {
        if (!void_vm_readable(window + 0x100, 0x28) ||
            !scale_has_text(MEM32(window + 0x10C), MEM32(window + 0x110))) return;
    } else if (refresh != 0x00ABE980u || !void_vm_readable(window + 0x104, 0x1C)) return;
    float w = MEMF(placement + 0xA4), h = MEMF(placement + 0xA8);
    if (!isfinite(w) || !isfinite(h) || w <= 0 || h <= 0) return;
    /* The TextView builder rounds its wrap to the nearest physical pixel.
       Supply whole pixels inside the box even at fractional render scales. */
    float sx = MEMF(0x00F74BF0u) / MEMF(0x00F74BE0u);
    float pixels = floorf(w * sx);
    if (!isfinite(pixels) || pixels < 1 || pixels >= 32768) return;
    for (;;) {
        int built = refresh == 0x00B95AC0u ? scale_build_text(window, placement, percent, pixels / sx)
                                            : cinematic_static_build(window, placement, percent, (uint32_t)pixels);
        float size[2];
        if (!built || !scale_text_extent(window, size) ||
            (size[0] <= w && size[1] <= h) || percent == 1) return;
        /* Wrapped height includes both line count and line height. */
        float factor = fminf(.9f, sqrtf(h / size[1]));
        if (size[0] > w) factor = fminf(factor, w / size[0]);
        percent = (int)fmaxf(1, floorf(percent * factor));
    }
}

/* One ordinary log record for the foreground scene, also during its silent
   opening. Read the actual fixed label and background windows after layout. */
static void cinematic_log_layout(uint32_t root, int percent)
{
    float body[4], name[4], panel[4];
    if (scale_rect(scale_text_child(root, "HeroText", 0, 0), body) &&
        scale_rect(scale_text_child(root, "HeroName", 0, 0), name) &&
        scale_rect(scale_text_child(root, "PortDialoguePanel", 0, 0), panel)) {
        void_log("[cine] text scale=%.2f body=%.0f,%.0f,%.0f,%.0f name=%.0f,%.0f,%.0f,%.0f panel=%.0f,%.0f,%.0f,%.0f",
                 percent / 100.0, body[0], body[1], body[2] - body[0], body[3] - body[1],
                 name[0], name[1], name[2] - name[0], name[3] - name[1],
                 panel[0], panel[1], panel[2] - panel[0], panel[3] - panel[1]);
    } else if (scale_rect(scale_text_child(root, "SubtitlesArea", 0, 0), body)) {
        void_log("[cine] text scale=%.2f subtitles=%.0f,%.0f,%.0f,%.0f",
                 percent / 100.0, body[0], body[1], body[2] - body[0], body[3] - body[1]);
    } else if (scale_read32(canvas_seen.screen) == 0x00E3D1ECu) {
        void_log("[cine] video canvas=%.0fx%.0f", MEMF(0x00F74BE0u), MEMF(0x00F74BE4u));
    } else return;
    canvas_seen.cinematic_logged = 1;
}

/* Cinematic viewports stay at UI100. Rebuild on draw because scripts can
   replace the text between pumps, including within the same allocation. */
static void scale_cinematic_text(uint32_t window, unsigned depth, unsigned *remaining)
{
    if (depth == 64 || !*remaining || !void_vm_readable(window, 0xAC)) return;
    --*remaining;
    uint32_t placement = scale_placement(window);
    if (!placement || !MEM8(placement + 0x70)) return;
    int percent = scale_percent < 150 ? 150 : scale_percent;
    if (!depth && !canvas_seen.cinematic_logged && canvas_seen.root == window + 0xF8)
        cinematic_log_layout(window, percent);
    if (scale_named(placement, "HeroText") || scale_named(placement, "HeroName") ||
        scale_named(placement, "SubtitlesArea")) {
        cinematic_fit_text(window, placement, percent);
        return;
    }
    for (unsigned i = 0; *remaining; ++i) {
        uint32_t begin = scale_read32(window + 0xA4), end = scale_read32(window + 0xA8);
        if (!begin || end < begin || (end - begin) % 4 || end - begin > 16384 ||
            i >= (end - begin) / 4 || !void_vm_readable(begin, end - begin)) break;
        uint32_t child = MEM32(begin + 4 * i);
        if (child != window && !scale_pending_removal(window, child))
            scale_cinematic_text(child, depth + 1, remaining);
    }
}

/* MapDesc contains the title and the substituted mission description, with
   ResizeOnTextSet enabled. Ask the stock builder to rewrap at each candidate.
   Keep the largest fitting whole percent; short/native-size text is untouched.
   No progress update, Present, clock or artwork-lifetime changes happen here. */
static void loading_fit_text(uint32_t root, float height)
{
    static struct {
        uint32_t window, placement, hash, cml;
        float canvas, x, y, w, h;
    } state;
    uint32_t main = scale_text_child(root, "Main", 0, 0);
    uint32_t desc = scale_text_child(main ? main : root, "MapDesc", 0, 0);
    uint32_t logo = scale_text_child(main ? main : root, "Logo", 0, 0);
    uint32_t bar = scale_text_child(main ? main : root, "", 971, 39);
    uint32_t p = desc ? scale_placement(desc) : 0;
    if (!p || !bar || !void_vm_writable(desc + 0x64, 0x28) ||
        !void_vm_readable(bar + 0x68, 4)) return;
    uint32_t begin = scale_read32(desc + 0x10C), end = scale_read32(desc + 0x110);
    if (!scale_has_text(begin, end)) return;
    uint32_t hash = 2166136261u;
    for (uint32_t at = begin; at < end; ++at) hash = (hash ^ MEM8(at)) * 16777619u;
    float size[2];
    if (!scale_text_extent(desc, size)) return;
    if (state.window == desc && state.placement == p && state.hash == hash &&
        state.cml == scale_read32(desc + 0x118) && state.canvas == height &&
        state.x == MEMF(desc + 0x64) && state.y == MEMF(desc + 0x68) &&
        state.w == size[0] && state.h == size[1]) return;
    float native_y = MEMF(desc + 0x68);
    float reading_width = MEMF(p + 0xA4);
    if (!scale_build_text(desc, p, 100, reading_width) || !scale_text_extent(desc, size)) return;
    /* Restore the native bar margin; keep an eight-unit reading gap. Only use
       the artwork as a lower limit when the native text already starts below it. */
    float bottom = fminf(height, MEMF(bar + 0x68)) - 8.0f;
    float top = fminf(native_y, fmaxf(0, height - (float)LOADING_TEXT_H) + 8.0f);
    if (logo && void_vm_readable(logo + 0x68, 4)) {
        uint32_t lp = scale_placement(logo);
        top = fminf(top, MEMF(logo + 0x68) + MEMF(lp + 0xA8) + 8.0f);
    }
    top = fmaxf(0, top);
    float room = bottom - top;
    if (!isfinite(room) || room <= 0) return;
    int percent = 100;
    if (size[1] > room) {
        int low = 1, high = 99;
        while (low <= high) {
            int mid = (low + high) / 2;
            if (!scale_build_text(desc, p, mid, reading_width) || !scale_text_extent(desc, size)) return;
            if (size[1] <= room) { percent = mid; low = mid + 1; }
            else high = mid - 1;
        }
        if (percent == 100) percent = 1;
        if (!scale_build_text(desc, p, percent, reading_width) || !scale_text_extent(desc, size)) return;
    }
    float y = fmaxf(0, fminf(native_y, bottom - size[1]));
    if (MEMF(desc + 0x68) != y) {
        MEMF(desc + 0x68) = y;
    }
    state.window = desc; state.placement = p; state.hash = hash;
    state.cml = scale_read32(desc + 0x118); state.canvas = height;
    state.x = MEMF(desc + 0x64); state.y = MEMF(desc + 0x68);
    state.w = size[0]; state.h = size[1];
}


static int scale_pump(uint32_t screen)
{
    int explicit_screen = screen != 0;
    if (!explicit_screen) { ++layer_frame; layer_draw_order = 0; }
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
        ++canvas_epoch;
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
#ifdef VOID_ANDROID_APP
    /* Use the screen already resolved for layout, including at UI 100%.
     * These vtables already have Vanilla/HoF reference-address mappings. */
    if (screen) {
        extern void void_android_firmware_game_state(int, int);
        uint32_t firmware_table = scale_read32(screen);
        int content = firmware_table == 0x00E3261Cu || firmware_table == 0x00E3DD4Cu ||
                      firmware_table == 0x00E3D1ECu;
        void_android_firmware_game_state(firmware_table == 0x00E34674u, content ? 1 : 2);
    }
#endif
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
    /* Cinematic viewports keep the native frame instead of cropping at the saved UI scale.
       The loading screen takes as much of the requested scale as its text block allows. */
    if (scale_read32(screen) == 0x00E3261Cu || scale_read32(screen) == 0x00E3DD4Cu ||
        scale_read32(screen) == 0x00E3D1ECu) requested = 100;
    if (scale_read32(screen) == 0x00E34674u) requested = loading_percent(requested, base_w, base_h);
    scale_layer *layer = scale_layer_current(screen);
    int restore_layer = requested > 100 && layer && layer->width > 0 && fit.screen != screen;
    uint32_t observed_root = layer ? layer->root : (screen ? scale_root(screen, 0) : 0);
    uint32_t modal = observed_root ? scale_modal_widget(observed_root) : 0;
    scale_observe_canvas(screen, observed_root, modal, requested);
    if (layer) layer->ready = 0;
    /* A modal layout can call guest code after it has switched the canvas. */
    if (scale_read32(screen) != 0x00E1DA84u || modal)
        void_touch_combat_frame(0, 0, 0, 0, 0, 0);
    if (scale_fit_modal(layer, requested, base_w, base_h))
        return scale_layer_fitted(layer, 0);
    if (layer) layer->modal.window = 0;
    if (requested <= 100 || fit.screen != screen || fit.requested != requested) {
        fit.screen = screen;
        fit.requested = requested;
        fit.percent = layer && layer->requested == requested ? layer->percent : requested;
        uint32_t type = scale_read32(screen);
        if (requested > 100) fit_memory_io(0);
        for (unsigned i = 0; requested > 100 && i < sizeof fit_memory / sizeof *fit_memory; ++i)
            if (fit_memory[i].type == type && fit_memory[i].requested == requested &&
                fit_memory[i].base_w == base_w && fit_memory[i].base_h == base_h &&
                fit_memory[i].percent < fit.percent) fit.percent = fit_memory[i].percent;
    }
    /* A dialog screen drawn over another screen (a town building's window over the town) takes
       at most that screen's scale: the relayout for a new scale lays out every screen, so a larger
       dialog scale re-laid the town underneath (drawn in its own canvas) and moved its buttons
       until the dialog closed. Only layers drawn in the last frame together with this one count. */
    int stack_cap = layer && layer->requested == requested && layer->cap >= 100 ? layer->cap : requested;
    if (requested > 100 && layer && layer->drawn && layer->drawn + 1 == layer_frame) {
        stack_cap = requested;
        for (unsigned i = 0; i < sizeof layers / sizeof *layers; ++i) {
            const scale_layer *under = &layers[i];
            if (under != layer && under->screen != screen && under->drawn == layer->drawn && under->draw_order < layer->draw_order &&
                under->requested == requested && under->percent >= 100 && under->percent < stack_cap &&
                under->width > 0 && scale_layer_live(under)) stack_cap = under->percent;
        }
    }
    /* A previous foreground is not an underlay when returning to the map.
       Do not keep a lifetime cap after that composition has disappeared. */
    if (layer) layer->cap = stack_cap;
    if (fit.percent > stack_cap) {
        VLOG("[touch] ui-fit screen=%08X %d%% -> %d%% (screen underneath)", screen, fit.percent, stack_cap);
        fit.percent = stack_cap;
    }
    /* A dialog can need several measurements (quest log 200 -> 175 -> 112%): settle in this pump. */
    for (int round = 0; round < 4; ++round) {
        int percent = fit.percent;
        double factor = 100.0 / (double)percent;
        float wanted_w = (float)((double)base_w * factor);
        float wanted_h = (float)((double)base_h * factor);
        if (wanted_w < 1 || wanted_h < 1 || wanted_w > 16384 || wanted_h > 16384) return 0;
        /* The original resize path may reset virtual coordinates: compare every pump,
           but relayout only when their actual values differ from the requested pair. */
        if (restore_layer || current_w != wanted_w || current_h != wanted_h ||
            (layer && layer->width > 0 && (layer->width != wanted_w || layer->height != wanted_h))) {
            uint32_t screens = MEM32(0x00FE719Cu);
            if (!screens || !void_vm_readable(screens, 12) ||
                (!explicit_screen && !void_call_guest(0x008385A0u, 0, NULL, 1))) return 0;
            const void_touch_event abort = {.kind = TOUCH_ABORT, .scale = 1};
            void_touch_engine_event(&abort);
            viewport.root = 0;
            if (current_w != wanted_w || current_h != wanted_h) ++canvas_epoch;
            MEMF(0x00F74BE0u) = current_w = wanted_w;
            MEMF(0x00F74BE4u) = current_h = wanted_h;
            /* A covered screen already laid out at its own scale keeps that layout. */
            if (restore_layer || !layer || layer->width != wanted_w || layer->height != wanted_h) {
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
            restore_layer = 0;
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
        if (requested > 100 && scale_read32(screen) != 0x00E34674u && (++resource_check_pump & 7) == 0) {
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
        if (scale_read32(screen) == 0x00E1DA84u && !modal)
            void_touch_combat_frame(screen, wanted_w, wanted_h, wanted_h, 0, 0);
        if (requested <= 100) {
            if (scale_read32(screen) == 0x00E1DA84u) {
                uint32_t root = scale_root(screen, 0);
                if (root >= 0xF8)
                    scale_measure_native_combat(screen, root - 0xF8, wanted_w, wanted_h);
            }
            /* Drop a map framing measured at a larger scale (no-op unless one is armed). */
            if (scale_read32(screen) == 0x00E230E4u) void_touch_adventure_frame(screen, wanted_h, 0, wanted_h);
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
            return scale_layer_fitted(layer, 1);
        }
        /* The loading screen is laid out by void_touch_loading_frame on this canvas. */
        if (scale_read32(screen) == 0x00E34674u) return scale_layer_fitted(layer, 1);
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
        if (fits > stack_cap) fits = stack_cap;
        if (!fits) return 0;
        if (fits == fit.percent) return scale_layer_fitted(layer, 1);
        VLOG("[touch] ui-fit screen=%08X %d%% -> %d%%", screen, fit.percent, fits);
        fit.percent = fits;
        uint32_t type = scale_read32(screen);
        if (type && type != 0x00E230E4u && type != 0x00E1DA84u && fits < requested) {
            unsigned slot = 0;
            for (unsigned i = 0; i < sizeof fit_memory / sizeof *fit_memory; ++i) {
                if (fit_memory[i].type == type && fit_memory[i].requested == requested &&
                    fit_memory[i].base_w == base_w && fit_memory[i].base_h == base_h) { slot = i; break; }
                if (!fit_memory[i].type) slot = i;
            }
            if (!fit_memory[slot].type || fit_memory[slot].percent > fits || fit_memory[slot].type != type ||
                fit_memory[slot].requested != requested || fit_memory[slot].base_w != base_w ||
                fit_memory[slot].base_h != base_h) {
                fit_memory[slot] = (__typeof__(fit_memory[0])){type, requested, fits, base_w, base_h};
                fit_memory_io(1);
            }
        }
    }
    return 0;
}

void void_touch_scale_pump(void)
{
    (void)scale_pump(0);
}

/* At most three dropped presents per screen/root/modal/request transition.
   Exhaustion stays latched even if measurement never succeeds; settled screens
   never start a fresh hold merely because another pump runs. */
int void_touch_scale_unfitted(void)
{
    static uint32_t held_screen, held_root, held_modal;
    static int held_requested;
    static unsigned holds;
    if (scale_percent <= 100) {
        held_screen = held_root = held_modal = 0; held_requested = 0; holds = 0;
        return 0;
    }
    if (drawing_layer || !fit.screen || void_module_exe_base() != 0x00400000u ||
        !void_vm_readable(0x00FE719Cu, 4)) return 0;
    uint32_t screen = scale_current_screen();
    uint32_t root = screen ? scale_root(screen, 0) : 0;
    uint32_t modal = root ? scale_modal_widget(root) : 0;
    if (held_screen != screen || held_root != root || held_modal != modal || held_requested != scale_percent) {
        held_screen = screen; held_root = root; held_modal = modal;
        held_requested = scale_percent; holds = 0;
    }
    if (!screen) return 0;
    uint32_t type = scale_read32(screen);
    if (type == 0x00E3261Cu || type == 0x00E3DD4Cu || type == 0x00E3D1ECu || type == 0x00E34674u) return 0;
    for (unsigned i = 0; i < sizeof layers / sizeof *layers; ++i) {
        const scale_layer *layer = &layers[i];
        if (layer->screen != screen || !scale_layer_live(layer)) continue;
        if (layer->ready && layer->fitted_requested == scale_percent && layer->fitted_modal == modal &&
            canvas_seen.screen == screen && canvas_seen.root == root && canvas_seen.modal == modal &&
            canvas_seen.requested == scale_percent) {
            holds = 3; /* A settled identity never rearms on a later measurement failure. */
            return 0;
        }
        if (holds >= 3) return 0;
        ++holds;
        VLOG("[touch] ui-fit: hold unsettled screen %08x modal=%08x %u/3", screen, modal, holds);
        return 1;
    }
    /* Unsupported/non-window screens retain the one-present fallback. */
    if (screen == fit.screen || holds) return 0;
    ++holds;
    return 1;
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

/* Diagnostics (flag `ui_dump`): the loading screen never reaches scale_anchor. */
static void loading_dump(uint32_t parent, unsigned depth, scale_pass *pass)
{
    if (depth == 5) return;
    uint32_t begin = scale_read32(parent + 0xA4), end = scale_read32(parent + 0xA8);
    if (!begin || end < begin || (end - begin) % 4 || (end - begin) / 4 > 256 ||
        !void_vm_readable(begin, end - begin)) return;
    for (uint32_t at = begin; at < end && pass->remaining; at += 4, --pass->remaining) {
        uint32_t child = MEM32(at), placement = scale_placement(child);
        if (!placement || !void_vm_readable(child, 0x100)) continue;
        scale_dump_element(child, placement, depth, pass);
        if (MEM8(placement + 0x70)) loading_dump(child, depth + 1, pass);
    }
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
         loading_layout.width == width && loading_layout.height == height)) {
        if (loading_same(screen, root, hwnd, width, height))
            loading_fit_text(root - 0xF8, height);
        goto done;
    }
    if (!void_dispatch_find(0x00487990u) || !void_dispatch_find(0x00A504B0u) ||
        !void_dispatch_find(0x00488220u)) goto done;
    if (!viewport_scratch) viewport_scratch = void_galloc(16);
    if (!viewport_scratch || !void_vm_writable(viewport_scratch, 16)) goto done;
    /* Cover the last pixel after the background converts to integer bounds. */
    const float rect[4] = {0, 0, width + 1.0f, height};
    memcpy(GPTR(viewport_scratch), rect, sizeof rect);
    loading_fit_logo(root - 0xF8, height, 0);
#ifdef HOMM5_LEGACY_UI
    loading_fit_bar(root - 0xF8, height, 0);
#endif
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
    loading_fit_text(root - 0xF8, height);
    if (!loading_same(screen, root, hwnd, width, height)) goto done;
    loading_layout.screen = screen; loading_layout.root = root;
    loading_layout.width = width; loading_layout.height = height;
    VLOG("[touch] loading-layout screen=%08X root=%08X virtual=%.2fx%.2f", screen, root, width, height);
    if (scale_dump_enabled()) {
        scale_pass pass = {.view_w = width, .view_h = height, .remaining = 512};
        loading_dump(root - 0xF8, 0, &pass);
    }
done:
    active = 0;
    void_regs_load(&saved);
}
