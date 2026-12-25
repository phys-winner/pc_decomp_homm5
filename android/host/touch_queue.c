/* UI threads only record intent; engine callbacks run on the window's guest thread. */
#include "host.h"
#include "touch.h"
#include "session_log.h"
#include <math.h>
#include <stdatomic.h>

extern _Atomic int void_input_live_pending;
void void_input_live_frame(void);

#define TOUCH_QUEUE_CAPACITY 256
static pthread_mutex_t touch_lock = PTHREAD_MUTEX_INITIALIZER;
static void_touch_event touch_queue[TOUCH_QUEUE_CAPACITY];
static uint64_t touch_sequence[TOUCH_QUEUE_CAPACITY], touch_next;
static unsigned touch_head, touch_count;
static int touch_dropping, touch_pumping;
_Atomic unsigned void_touch_events;     /* events queued so far (undo_snapshot_loading.c) */
static _Thread_local unsigned loading_present_depth;
static int pointer_mode_requested;

/* These are explicit commands, not a continuation of a cancelled contact. In particular a
 * dialog's Console button and the physical keyboard do not send a new surface TOUCH_BEGIN. */
static int touch_focus_command(int kind)
{
    return kind == TOUCH_CHEAT_ACTION || kind == TOUCH_CONSOLE_TOGGLE || kind == TOUCH_ARMY_ACTION;
}

static void touch_abort_locked(int preserve_commands)
{
    /* Dialog focus can cancel contacts after its confirmed command was queued. */
    void_touch_event pending[TOUCH_QUEUE_CAPACITY];
    unsigned commands = 0;
    if (preserve_commands) for (unsigned i = 0; i < touch_count; ++i) {
        unsigned at = (touch_head + i) % TOUCH_QUEUE_CAPACITY;
        if (touch_focus_command(touch_queue[at].kind) ||
            (touch_queue[at].kind == TOUCH_MOUSE_BUTTON && !touch_queue[at].dy))
            pending[commands++] = touch_queue[at];
    }
    if (commands == TOUCH_QUEUE_CAPACITY) commands = 0;
    pointer_mode_requested = 0;
    touch_queue[0] = (void_touch_event){ TOUCH_ABORT, 0, 0, 0, 0, 1, 0 };
    touch_sequence[0] = ++touch_next;
    touch_head = 0;
    touch_count = 1;
    touch_dropping = 1;
    for (unsigned i = 0; i < commands; ++i) {
        touch_queue[touch_count] = pending[i];
        touch_sequence[touch_count++] = ++touch_next;
    }
}

void void_touch_enqueue(const void_touch_event *event)
{
    atomic_fetch_add_explicit(&void_touch_events, 1, memory_order_relaxed);
    pthread_mutex_lock(&touch_lock);
    if (!event || event->kind < TOUCH_BEGIN || event->kind > TOUCH_KIND_LAST ||
        !isfinite(event->x) || !isfinite(event->y) || !isfinite(event->dx) ||
        !isfinite(event->dy) || !isfinite(event->scale) || event->scale <= 0 ||
        !isfinite(event->rotation) || fabsf(event->rotation) > 3.141593f) {
        touch_abort_locked(0);
    } else if (event->kind == TOUCH_ABORT || event->kind == TOUCH_POINTER) {
        if (event->kind != TOUCH_POINTER || !pointer_mode_requested) {
            touch_abort_locked(1);
            touch_queue[0].kind = event->kind;
        }
        if (event->kind == TOUCH_POINTER) pointer_mode_requested = 1;
    } else {
        if (event->kind == TOUCH_BEGIN) { touch_dropping = 0; pointer_mode_requested = 0; }
        if (!touch_dropping || event->kind == TOUCH_PAD_CAMERA || event->kind == TOUCH_POINTER_CLICK
            || touch_focus_command(event->kind) || event->kind == TOUCH_COMBAT_CONFIRM
            || event->kind == TOUCH_MOUSE_MOVE || event->kind == TOUCH_MOUSE_BUTTON || event->kind == TOUCH_MOUSE_WHEEL
        ) {
            unsigned last = (touch_head + touch_count - 1) % TOUCH_QUEUE_CAPACITY;
            if (touch_count && event->kind == TOUCH_MOUSE_MOVE && touch_queue[last].kind == TOUCH_MOUSE_MOVE &&
                event->dx == touch_queue[last].dx) {
                if (event->dx) { touch_queue[last].x += event->x; touch_queue[last].y += event->y; }
                else touch_queue[last] = *event;
                touch_sequence[last] = ++touch_next;
            } else if (touch_count == TOUCH_QUEUE_CAPACITY) {
                touch_abort_locked(0);
                if (event->kind == TOUCH_MOUSE_BUTTON && !event->dy) {
                    touch_queue[touch_count] = *event;
                    touch_sequence[touch_count++] = ++touch_next;
                }
            }
            else {
                unsigned index = (touch_head + touch_count++) % TOUCH_QUEUE_CAPACITY;
                touch_queue[index] = *event;
                touch_sequence[index] = ++touch_next;
            }
        }
    }
    pthread_mutex_unlock(&touch_lock);
}

void void_touch_pump(void)
{
    uint32_t hwnd = void_window_main();
    if (!hwnd || void_window_thread(hwnd) != void_thread_id() || touch_pumping) return;
    pthread_mutex_lock(&touch_lock);
    unsigned count = touch_count;
    uint64_t cutoff = touch_next;
    pthread_mutex_unlock(&touch_lock);
    void_regs saved;
    void_regs_save(&saved);
    touch_pumping = 1;
    for (unsigned i = 0; i < count; ++i) {
        pthread_mutex_lock(&touch_lock);
        if (!touch_count || touch_sequence[touch_head] > cutoff ||
            !void_touch_engine_ready(touch_queue[touch_head].kind)) {
            pthread_mutex_unlock(&touch_lock);
            break;
        }
        void_touch_event event = touch_queue[touch_head];
        touch_head = (touch_head + 1) % TOUCH_QUEUE_CAPACITY;
        --touch_count;
        pthread_mutex_unlock(&touch_lock);
        /* Native callbacks need the full x87 stack; the interrupted temporaries are saved. */
        g_fp_top = 0;
        void_touch_engine_event(&event);
        void_regs_load(&saved);
    }
    g_fp_top = 0;
    void_port_settings_pump();
    void_regs_load(&saved);
    g_fp_top = 0;
    void_touch_render_pump();
    void_regs_load(&saved);
    g_fp_top = 0;
    void_touch_menu_pump();
    void_regs_load(&saved);
    g_fp_top = 0;
    void_touch_scale_pump();
    void_regs_load(&saved);
    g_fp_top = 0;
    void_touch_ui_pump();
    void_regs_load(&saved);
    g_fp_top = 0;
    void_touch_text_pump();
    void_regs_load(&saved);
    touch_pumping = 0;
}

/* The direct loading draw enters the ordinary Present/BeginScene path.
   Keep its native canvas while the screen manager can still report another
   screen. The generated present call brackets this even if it skips drawing. */
void void_touch_loading_present(int entering)
{
    if (entering) ++loading_present_depth;
    else --loading_present_depth;
    void_session_loading(entering);
}

int void_touch_present_hold(void)
{
    uint32_t hwnd = void_window_main();
    if (!hwnd || void_window_thread(hwnd) != void_thread_id() || touch_pumping || loading_present_depth) return 0;
    void_regs saved;
    void_regs_save(&saved);
    touch_pumping = 1;
    g_fp_top = 0;
    int hold = void_touch_combat_unfitted(void_touch_scale_unfitted());
    void_touch_battle_trace(hold);
    void_regs_load(&saved);
    touch_pumping = 0;
    return hold;
}

void void_touch_render_frame_pump(void)
{
    uint32_t hwnd = void_window_main();
    if (!hwnd || void_window_thread(hwnd) != void_thread_id() || touch_pumping) return;
    void_regs saved;
    void_regs_save(&saved);
    touch_pumping = 1;
    /* Only the BeginScene seam calls this pump; the message pump must not execute
     * developer settings while scene drawing or a loading Present is nested. */
    if (atomic_load_explicit(&void_input_live_pending, memory_order_acquire) && !loading_present_depth) {
        g_fp_top = 0;
        void_input_live_frame();
        void_regs_load(&saved);
    }
    g_fp_top = 0;
    void_port_settings_pump();
    void_regs_load(&saved);
    g_fp_top = 0;
    void_touch_render_pump();
    void_regs_load(&saved);
    g_fp_top = 0;
    if (!loading_present_depth) void_touch_menu_pump();
    void_regs_load(&saved);
    g_fp_top = 0;
    if (!loading_present_depth) void_touch_scale_pump();
    void_regs_load(&saved);
    g_fp_top = 0;
    void_session_scene_poll();
    void_regs_load(&saved);
    touch_pumping = 0;
}
