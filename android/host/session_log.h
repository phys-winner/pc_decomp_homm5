/* The player's session log (session_log.c): what the game was doing and how fast, for a log sent in with a
 * complaint. One greppable prefix per kind, key=value pairs: [session], [scene], [perf], [hitch], [total]. */
#ifndef SESSION_LOG_H
#define SESSION_LOG_H
#include <stddef.h>
#include <stdint.h>

/* The game's thread after each present (h5r_present.c). Totals since the start, except draws. */
typedef struct {
    uint64_t now, cpu, wait;             /* monotonic clock, this thread's CPU time, its wait for the machine */
    uint64_t pace, present, query;       /* limiter's sleep, the backend's present, GPU query waits */
    uint64_t gpu, textures;              /* measured GPU time (Vulkan), texture bytes uploaded */
    uint32_t frame, draws, width, height; /* the back buffer */
} void_session_frame_t;
void void_session_frame(const void_session_frame_t *in);
/* The game has no surface and will wait for one: close the interval and write the totals so far. */
void void_session_suspend(void);
/* The process is about to end normally: the last interval and the totals. */
void void_session_finish(void);

/* Guest thread with the machine: which screen is up (BeginScene), and the loading screen's own frames. */
void void_session_scene_poll(void);
void void_session_loading(int entering);
/* Any thread: how many loading pictures were presented so far, with the session log off too. */
unsigned void_session_loading_count(void);
/* Any thread: the screen announced last is a loading picture or a cutscene (never with the session log off). A new
 * screen is announced after its first frame. */
int void_session_between_screens(void);
int void_session_on_map(void); /* the adventure map, also in a computer player's turn; up to half a second late */
/* Guest thread with the machine: one line that names the map of a CWorld, its size and the picture's settings
 * ("maps/scenario/c2m4 176x176x2 1f3c09aa"), also while it is loaded and with the session log off. 0: not known.
 * The settings are asked of the engine, a guest call: a hook has to keep the machine (void_regs_save). */
int void_session_map_line(uint32_t world, char *out, size_t cap);
/* The CWorld behind the CAdventureScreen in the engine's list of screens when `scene`, a CGameView, is what that screen
 * draws now; 0: it is not, or there is none (a new map's screen joins the list only when it is loaded). */
uint32_t void_session_drawn_world(uint32_t scene);
/* ai_turn_native.c: a step of a computer player's turn ended, its length. */
void void_session_ai_time(uint64_t end, uint64_t ns);
/* files.c: a saved game was opened for writing. */
void void_session_saving(void);

/* port_settings.c: the engine registers a variable the profile keeps; its value {float, UTF-16 text}. */
void void_session_variable(uint32_t name, uint32_t fallback, uint32_t level);
uint32_t void_port_variable(const char *name);
/* The renderer's own description: "OpenGL ES", "Mali-T830 / OpenGL ES 3.2 ...". */
void void_session_renderer(const char *api, const char *driver);

/* perf.c: the counters of host work that can stall a frame. */
typedef struct { uint64_t ns, calls, bytes; } void_perf_count;
void void_perf_snapshot(void_perf_count *out);
/* perf_diag.c: what Java last reported; -1 (temperature -100): not yet, or not on this Android. */
typedef struct { float battery_temp; int battery, plugged, thermal, power_save; } void_device_state;
void void_perf_device_state(void_device_state *out);
#endif
