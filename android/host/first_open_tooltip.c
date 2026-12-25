/* A tooltip's text is laid out again only when something about it changed.
 *
 * CWindowTooltip's "set a value in the text" (interface method 0x80: name, value) stores the value and then always makes the
 * window fit its text: the text view gets the greatest width and lays the text out, is narrowed to what the text needs and
 * lays it out again, and once more because its width changed. Under a resting cursor the game sets the same value in every
 * turn of its main loop. On a slow core that is 2.3 ms of every frame, and while a window opens for the first time the loop
 * makes some hundred turns without a frame that wait for the loader: 1.1 of 2.6 s of Heroes V 1.6's first hero screen.
 *
 * The value is stored as before; a new one lays the text out at once, inside the game. The fitting is left out when it can
 * change nothing: the one before started from exactly the state it left (the views, their places, the settings, the scale of
 * the screen), and since then nobody has laid out this text and nothing of that state is different.
 *
 * <data>/tooltip-layout-original = 1: fitted every time (A/B and rollback). tests/test_first_open_tooltip.py */
#include "host.h"
#include "native_mode.h"
#include <string.h>

typedef struct {
    uint32_t set_value;      /* CWindowTooltip, the interface at 0x134, method 0x80 */
    uint32_t store;          /* text holder: thiscall (name, value) */
    uint32_t fit;            /* thiscall on the tooltip: the size after the text */
    uint32_t settings;       /* thiscall on tooltip + 0x100: SWindowTooltip */
    uint32_t lay_out;        /* CWindowTextView, method 4: the text into lines; always called through the table */
    uint32_t screen[6];      /* virtual to real pixels: origin, scale */
} tip_layout;
#ifdef HOMM5_LEGACY_UI
static const tip_layout tip_vanilla = {0x009BBC80u, 0x00411030u, 0x00BD9990u, 0x00BD9DA0u, 0x00B033D0u,
    {0x00F715C4u, 0x00F715C8u, 0x00F07D54u, 0x00F07D58u, 0x00F07D54u, 0x00F07D58u}};
static const tip_layout tip_hof = {0x009FDF30u, 0x00B047A0u, 0x009FD460u, 0x009FD8A0u, 0x00B0B020u,
    {0x0108E2C0u, 0x0108E2C4u, 0x00F24180u, 0x00F24184u, 0x00E2B33Cu, 0x00E2B340u}};
#define TIP_LAYOUT (HOMM5_EDITION[0] == 'v' ? &tip_vanilla : &tip_hof)
#else
static const tip_layout tip_toe = {0x00886C80u, 0x00B29560u, 0x00B96C90u, 0x00B970A0u, 0x00B95AC0u,
    {0x010268C4u, 0x010268C8u, 0x00F74BE0u, 0x00F74BE4u, 0x00F74BF0u, 0x00F74BF4u}};
#define TIP_LAYOUT (&tip_toe)
#endif

enum { STATE = 32 };
static const tip_layout *at;
static void_fn next_set_value, next_lay_out;
static struct { uint32_t tooltip, view, lines, state[STATE]; int touched, settled; } last;

static uint32_t *window_place(uint32_t window, uint32_t *out)
{
    const uint32_t shared = void_call_guest_this(MEM32(MEM32(window) + 8u), window, 0, NULL);
    *out++ = MEM32(shared + 0xA4u); *out++ = MEM32(shared + 0xA8u);        /* width, height */
    return out;
}

static void state_now(uint32_t tooltip, uint32_t view, uint32_t state[STATE])
{
    memset(state, 0, STATE * sizeof *state);
    uint32_t *out = window_place(view, window_place(tooltip, state));
    const uint32_t shared = void_call_guest_this(MEM32(MEM32(view) + 8u), view, 0, NULL);
    *out++ = MEM32(shared + 0x88u); *out++ = MEM32(shared + 0x8Cu);        /* its place in the tooltip, wanted and real */
    *out++ = MEM32(view + 0x64u); *out++ = MEM32(view + 0x68u);
    *out++ = MEM32(view + 0x84u); *out++ = MEM32(view + 0x88u);            /* size of the letters */
    *out++ = MEM32(view + 0x100u);                                          /* its settings */
    *out++ = MEM32(view + 0x10Cu); *out++ = MEM32(view + 0x110u);          /* the text with the names of the values */
    *out++ = MEM32(view + 0x124u);
    *out++ = MEM32(tooltip + 0x11Cu);                                       /* greatest width */
    *out++ = MEM32(tooltip + 0x100u); *out++ = MEM8(tooltip + 0x104u);
    const uint32_t settings = void_call_guest_this(at->settings, tooltip + 0x100u, 0, NULL);
    for (uint32_t i = 0; i < 4u; ++i) *out++ = settings ? MEM32(settings + 0xC8u + 4u * i) : 0;   /* margins */
    for (uint32_t i = 0; i < 6u; ++i) *out++ = MEM32(at->screen[i]);
}

static void lay_out(void)
{
    if (g_ecx == last.view) last.touched = 1;
    next_lay_out();
}

static void set_value(void)
{
    static void_native_mode_cache original = VOID_NATIVE_MODE_CACHE_INIT;
    const uint32_t face = g_ecx - MEM32(g_ecx - 4u), tooltip = face - 0x134u, text = MEM32(face - 0x1Cu);
    if (!text || void_native_mode_get(&original, "tooltip-layout-original", "[tooltip] original=%d")) { next_set_value(); return; }

    const uint32_t value[2] = {MEM32(g_esp + 4u), MEM32(g_esp + 8u)};
    const uint32_t view = text - 0xF8u;                                     /* the tooltip keeps the view's interface at 0xF8 */
    void_call_guest_this(at->store, text + 4u + MEM32(MEM32(text + 4u) + 8u), 2, value);
    uint32_t before[STATE], after[STATE];
    state_now(tooltip, view, before);
    const int as_left = !last.touched && last.tooltip == tooltip && last.view == view && last.lines == MEM32(view + 0x118u) &&
                        !memcmp(before, last.state, sizeof before);
    if (!as_left || !last.settled) {
        void_call_guest_this(at->fit, tooltip, 0, NULL);
        state_now(tooltip, view, after);
        last.settled = as_left && !memcmp(before, after, sizeof before);
        memcpy(last.state, after, sizeof after);
        last.tooltip = tooltip; last.view = view; last.lines = MEM32(view + 0x118u);
        last.touched = 0;
    }
    g_esp += 12u;                                                          /* RET 8 */
}

void void_first_open_tooltip_init(void)
{
    at = TIP_LAYOUT;
    next_set_value = void_dispatch_find(at->set_value);
    next_lay_out = void_dispatch_find(at->lay_out);
    if (!next_set_value || !next_lay_out) return;
    void_dispatch_add(at->lay_out, lay_out);
    void_dispatch_add(at->set_value, set_value);
}
